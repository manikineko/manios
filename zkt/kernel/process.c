#include "process.h"
#include "zrp.h"
#include <stdbool.h>
#include "context.h"
#include "cpu.h"
#include "elf.h"
#include "heap.h"
#include "kerrno.h"
#include "kprintf.h"
#include "kstring.h"
#include "memlayout.h"
#include "namespace.h"
#include "pmm.h"
#include "sched.h"
#include "timer.h"
#include "vmm.h"
#include "zkt_abi.h"

#define EXEC_SIZE_MAX (4 * 1024 * 1024)

struct process {
	uint32_t pid;
	char name[32];
	struct address_space *as;
	struct file *fds[PROC_FD_MAX];
	struct process *parent; /* NULL: a kernel thread waits for it */
	bool orphaned;          /* parent exited first: nobody will wait */
	bool exited;
	bool waited_on;
	bool killed;            /* 0.31: kill -- it exits on its way back to user mode */
	int status;
	struct waitq exited_wq;
	uintptr_t entry;
	uintptr_t user_sp;
	uintptr_t brk_start, brk; /* the heap: [brk_start, brk), grown by sbrk */
	char cwd[VFS_PATH_MAX + 1]; /* absolute and cleaned */
	uint32_t abi;               /* the ABI version it was built for (zkt_abi.h) */
	uintptr_t image_start;      /* the program image: [image_start, brk_start) */
	uint32_t cpu_ticks;         /* timer ticks it was running for */
	struct thread *thread;      /* its one thread; gone once it has exited */
	struct process *next;
};

static uintptr_t page_up(uintptr_t addr)
{
	return (addr + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
}

static struct process *processes;
static uint32_t next_pid = 1;

struct process *process_current(void)
{
	return thread_process();
}

uint32_t process_abi(const struct process *p)
{
	return p->abi;
}

uint32_t process_pid(const struct process *p)
{
	return p->pid;
}

struct file *process_fd(struct process *p, int fd)
{
	return (fd >= 0 && fd < PROC_FD_MAX) ? p->fds[fd] : 0;
}

int process_fd_install(struct process *p, struct file *f)
{
	for (int fd = 0; fd < PROC_FD_MAX; fd++) {
		if (!p->fds[fd]) {
			p->fds[fd] = f;
			return fd;
		}
	}
	return -EMFILE;
}

int process_fd_install_at(struct process *p, int fd, struct file *f)
{
	if (fd < 0 || fd >= PROC_FD_MAX) {
		return -EBADF;
	}
	struct file *old = p->fds[fd];
	p->fds[fd] = f;
	if (old) {
		vfs_close(old);
	}
	return fd;
}

int process_fd_close(struct process *p, int fd)
{
	struct file *f = process_fd(p, fd);
	if (!f) {
		return -EBADF;
	}
	p->fds[fd] = 0;
	vfs_close(f);
	return 0;
}

static void unlink_process(struct process *p)
{
	struct process **link = &processes;
	while (*link != p) {
		link = &(*link)->next;
	}
	*link = p->next;
}

static int read_executable(const char *path, uint8_t **image, size_t *size)
{
	struct file *f;
	int rc = vfs_open(path, OREAD, &f);
	if (rc) {
		return rc;
	}
	uint32_t len = vfs_size(f);
	enum vnode_type type = vfs_type(f);
	if (type != VNODE_FILE || len == 0 || len > EXEC_SIZE_MAX) {
		vfs_close(f);
		return type == VNODE_DIR ? -EISDIR : -ENOEXEC;
	}
	uint8_t *buf = kmalloc(len);
	if (!buf) {
		vfs_close(f);
		return -ENOMEM;
	}
	uint32_t got = 0;
	while (got < len) {
		long n = vfs_read(f, buf + got, len - got);
		if (n <= 0) {
			break;
		}
		got += (uint32_t)n;
	}
	vfs_close(f);
	if (got != len) {
		kfree(buf);
		return -EIO;
	}
	*image = buf;
	*size = len;
	return 0;
}

/* Maps the stack in the active address space and lays out the entry
 * state (zkt_abi.h): argc, then argv, pointing at copied strings. */
static int setup_stack(int argc, char *const argv[], uintptr_t *sp_out)
{
	uintptr_t bottom = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE;
	for (uintptr_t page = bottom; page < USER_STACK_TOP; page += PAGE_SIZE) {
		uintptr_t frame = pmm_alloc_frame();
		if (!frame || vmm_map_page(page, frame, VMM_WRITABLE | VMM_USER) != 0) {
			if (frame) {
				pmm_free_frame(frame);
			}
			return -ENOMEM;
		}
		memset((void *)page, 0, PAGE_SIZE);
	}

	uintptr_t sp = USER_STACK_TOP;
	uintptr_t user_argv[SPAWN_ARGS_MAX + 1];
	for (int i = argc - 1; i >= 0; i--) {
		size_t len = strlen(argv[i]) + 1;
		sp -= len;
		memcpy((void *)sp, argv[i], len);
		user_argv[i] = sp;
	}
	user_argv[argc] = 0;
	sp &= ~(uintptr_t)3;
	sp -= (argc + 1) * sizeof(uintptr_t);
	memcpy((void *)sp, user_argv, (argc + 1) * sizeof(uintptr_t));
	uintptr_t argv_ptr = sp;
	sp -= sizeof(uintptr_t);
	*(uintptr_t *)sp = argv_ptr;
	sp -= sizeof(uintptr_t);
	*(uintptr_t *)sp = (uintptr_t)argc;
	*sp_out = sp;
	return 0;
}

static void user_thread_start(void *arg)
{
	struct process *p = arg;
	arch_enter_user(p->entry, p->user_sp);
}

static const char *basename(const char *path)
{
	const char *base = path;
	for (const char *c = path; *c; c++) {
		if (*c == '/' && c[1]) {
			base = c + 1;
		}
	}
	return base;
}

static int spawn(const char *path, int argc, char *const argv[], struct process *parent,
                 int depth);

/* A script: "#!INTERPRETER [ARG]" on its first line. The interpreter (an
 * executable, not another script) runs with argv INTERPRETER [ARG] PATH
 * followed by the script's own arguments, as on Unix. */
static int spawn_script(const char *path, const uint8_t *image, size_t size, int argc,
                        char *const argv[], struct process *parent)
{
	char line[VFS_PATH_MAX + 64];
	size_t n = 0;
	for (size_t i = 2; i < size && image[i] != '\n'; i++) {
		if (n + 1 >= sizeof(line)) {
			return -ENOEXEC;
		}
		line[n++] = image[i] == '\r' ? ' ' : (char)image[i];
	}
	line[n] = 0;
	char *interp = line;
	while (*interp == ' ' || *interp == '\t') {
		interp++;
	}
	char *arg = interp;
	while (*arg && *arg != ' ' && *arg != '\t') {
		arg++;
	}
	if (*arg) {
		*arg++ = 0;
		while (*arg == ' ' || *arg == '\t') {
			arg++;
		}
		char *end = arg + strlen(arg);
		while (end > arg && (end[-1] == ' ' || end[-1] == '\t')) {
			*--end = 0;
		}
	}
	if (!*interp) {
		return -ENOEXEC;
	}
	char *nargv[SPAWN_ARGS_MAX];
	int nargc = 0;
	nargv[nargc++] = interp;
	if (*arg) {
		nargv[nargc++] = arg;
	}
	nargv[nargc++] = (char *)path;
	for (int i = 1; i < argc; i++) {
		if (nargc == SPAWN_ARGS_MAX) {
			return -E2BIG;
		}
		nargv[nargc++] = argv[i];
	}
	return spawn(interp, nargc, nargv, parent, 1);
}

int process_spawn(const char *path, int argc, char *const argv[], struct process *parent)
{
	return spawn(path, argc, argv, parent, 0);
}

static int spawn(const char *path, int argc, char *const argv[], struct process *parent,
                 int depth)
{
	if (argc < 1 || argc > SPAWN_ARGS_MAX) {
		return -E2BIG;
	}
	uint8_t *image;
	size_t size;
	int rc = read_executable(path, &image, &size);
	if (rc) {
		return rc;
	}
	if (size >= 2 && image[0] == '#' && image[1] == '!') {
		rc = depth ? -ENOEXEC : spawn_script(path, image, size, argc, argv, parent);
		kfree(image);
		return rc;
	}

	struct process *p = kmalloc(sizeof(*p));
	if (!p) {
		kfree(image);
		return -ENOMEM;
	}
	memset(p, 0, sizeof(*p));
	p->exited_wq = (struct waitq)WAITQ_INIT;
	p->parent = parent;
	strlcpy(p->name, basename(path), sizeof(p->name));
	strlcpy(p->cwd, parent ? parent->cwd : "/", sizeof(p->cwd));
	p->as = vmm_as_create();
	if (!p->as) {
		kfree(image);
		kfree(p);
		return -ENOMEM;
	}

	/* Fill the new address space from inside it. The spawning thread
	 * stays there across preemption, so the loader always writes into
	 * the child, never into whichever space was active before. */
	struct address_space *own = thread_address_space();
	thread_set_address_space(p->as);
	uintptr_t image_end;
	rc = elf_load(image, size, &p->entry, &p->image_start, &image_end, &p->abi);
	p->brk_start = p->brk = page_up(image_end);
	if (rc == 0) {
		rc = setup_stack(argc, argv, &p->user_sp);
	}
	if (rc) {
		vmm_as_clear_user();
	}
	thread_set_address_space(own);
	kfree(image);
	if (rc) {
		vmm_as_destroy(p->as);
		kfree(p);
		return rc;
	}

	if (parent) {
		for (int fd = 0; fd < 3; fd++) {
			if (parent->fds[fd]) {
				p->fds[fd] = vfs_dup(parent->fds[fd]);
			}
		}
	} else if (vfs_open("/dev/cons", ORDWR, &p->fds[0]) == 0) {
		p->fds[1] = vfs_dup(p->fds[0]);
		p->fds[2] = vfs_dup(p->fds[0]);
	}

	uint32_t flags = cpu_irq_save();
	p->pid = next_pid++;
	p->next = processes;
	processes = p;
	cpu_irq_restore(flags);

	/* Until the store, /dev/ps (process_list) shows it as "new". */
	p->thread = thread_create_in(p->name, user_thread_start, p, p->as, p);
	if (!p->thread) {
		flags = cpu_irq_save();
		unlink_process(p);
		cpu_irq_restore(flags);
		for (int fd = 0; fd < PROC_FD_MAX; fd++) {
			if (p->fds[fd]) {
				vfs_close(p->fds[fd]);
			}
		}
		thread_set_address_space(p->as);
		vmm_as_clear_user();
		thread_set_address_space(own);
		vmm_as_destroy(p->as);
		kfree(p);
		return -ENOMEM;
	}
	return (int)p->pid;
}

int process_reap(struct process *parent, int *status)
{
	uint32_t flags = cpu_irq_save();
	bool children = false;
	struct process *p = processes;
	for (; p; p = p->next) {
		if (p->parent == parent && !p->orphaned && !p->waited_on) {
			children = true;
			if (p->exited) {
				break;
			}
		}
	}
	if (!p) {
		cpu_irq_restore(flags);
		return children ? 0 : -ECHILD;
	}
	unlink_process(p);
	cpu_irq_restore(flags);
	int pid = (int)p->pid;
	*status = p->status;
	kfree(p);
	return pid;
}

int process_wait(struct process *parent, int pid, int *status)
{
	uint32_t flags = cpu_irq_save();
	struct process *p = processes;
	while (p && ((int)p->pid != pid || p->parent != parent || p->orphaned || p->waited_on)) {
		p = p->next;
	}
	if (!p) {
		cpu_irq_restore(flags);
		return -ECHILD;
	}
	p->waited_on = true;
	while (!p->exited && !thread_interrupted()) {
		waitq_sleep(&p->exited_wq);
	}
	if (!p->exited) {
		p->waited_on = false; /* the waiter was killed: someone may wait again */
		cpu_irq_restore(flags);
		return -EINTR;
	}
	unlink_process(p);
	cpu_irq_restore(flags);

	*status = p->status;
	kfree(p);
	return pid;
}

__attribute__((noreturn)) void process_exit(int status)
{
	struct process *p = process_current();

	/* What it exported goes with it (SYS_EXPORT). */
	zrp_unexport_owner(zrp_main_server(), p);
	for (int fd = 0; fd < PROC_FD_MAX; fd++) {
		if (p->fds[fd]) {
			vfs_close(p->fds[fd]);
			p->fds[fd] = 0;
		}
	}
	vmm_as_clear_user();
	thread_set_address_space(0);
	vmm_as_destroy(p->as);
	p->as = 0;

	uint32_t flags = cpu_irq_save();
	/* Children lose their waiter; those already finished go now. */
	for (struct process **link = &processes; *link;) {
		struct process *c = *link;
		if (c->parent == p) {
			c->parent = 0;
			c->orphaned = true;
			if (c->exited) {
				*link = c->next;
				kfree(c);
				continue;
			}
		}
		link = &c->next;
	}
	p->status = status;
	p->exited = true;
	p->thread = 0;       /* it is about to go (thread_exit) */
	thread_leave_process(); /* and its ticks from now on are nobody's */
	if (p->orphaned) {
		unlink_process(p);
		kfree(p); /* nothing reads it after this: the thread only exits */
	} else {
		waitq_wake_all(&p->exited_wq);
	}
	cpu_irq_restore(flags);
	thread_exit();
}

int process_kill(uint32_t pid)
{
	uint32_t flags = cpu_irq_save();
	struct process *p = processes;
	while (p && (p->pid != pid || p->exited)) {
		p = p->next;
	}
	if (!p) {
		cpu_irq_restore(flags);
		return -ESRCH;
	}
	p->killed = true;
	if (p->thread) {
		thread_interrupt(p->thread);
	}
	cpu_irq_restore(flags);
	return 0;
}

bool process_killed(const struct process *p)
{
	return p && p->killed && !p->exited;
}

void process_account_tick(void *process)
{
	((struct process *)process)->cpu_ticks++;
}

size_t process_list(struct process_info *out, size_t max)
{
	size_t n = 0;
	uint32_t flags = cpu_irq_save();
	for (struct process *p = processes; p && n < max; p = p->next, n++) {
		struct process_info *i = &out[n];
		i->pid = p->pid;
		i->ppid = p->parent ? p->parent->pid : 0;
		strlcpy(i->name, p->name, sizeof(i->name));
		i->state = p->exited ? "exited" : p->thread ? thread_state_name(p->thread) : "new";
		i->cpu_ms = p->cpu_ticks * (1000 / TIMER_HZ);
		/* What it has mapped: image and heap, and the stack. */
		i->mem_kib = p->exited ? 0
		           : (uint32_t)((page_up(p->brk) - p->image_start) / 1024
		                        + USER_STACK_PAGES * PAGE_SIZE / 1024);
	}
	cpu_irq_restore(flags);
	return n;
}

const char *process_cwd(const struct process *p)
{
	return p->cwd;
}

int process_chdir(struct process *p, const char *path)
{
	struct file *f;
	int rc = vfs_open(path, OREAD, &f);
	if (rc) {
		return rc;
	}
	enum vnode_type type = vfs_type(f);
	vfs_close(f);
	return type == VNODE_DIR ? vfs_clean_path(path, p->cwd) : -ENOTDIR;
}

/* Runs in the process's own address space (a system call), so the heap
 * pages are mapped where the program sees them. */
long process_sbrk(struct process *p, int32_t increment)
{
	uintptr_t old = p->brk, new_brk;
	if (increment >= 0) {
		if ((uint32_t)increment > USER_IMAGE_TOP - old) {
			return -ENOMEM;
		}
		new_brk = old + (uint32_t)increment;
	} else {
		uint32_t decrement = 0u - (uint32_t)increment;
		if (decrement > old - p->brk_start) {
			return -EINVAL;
		}
		new_brk = old - decrement;
	}

	uintptr_t top = page_up(old), new_top = page_up(new_brk);
	for (uintptr_t page = top; page < new_top; page += PAGE_SIZE) {
		uintptr_t frame = pmm_alloc_frame();
		if (!frame || vmm_map_page(page, frame, VMM_WRITABLE | VMM_USER) != 0) {
			if (frame) {
				pmm_free_frame(frame);
			}
			for (uintptr_t undo = top; undo < page; undo += PAGE_SIZE) {
				vmm_unmap_page(undo, &frame);
				pmm_free_frame(frame);
			}
			return -ENOMEM;
		}
		memset((void *)page, 0, PAGE_SIZE);
	}
	for (uintptr_t page = new_top; page < top; page += PAGE_SIZE) {
		uintptr_t frame;
		vmm_unmap_page(page, &frame);
		pmm_free_frame(frame);
	}
	p->brk = new_brk;
	return (long)old;
}

__attribute__((noreturn)) void process_kill_current(uint32_t vector, const char *what,
                                                    uint32_t fault_addr)
{
	struct process *p = process_current();
	cpu_enable_interrupts(); /* from here it is ordinary kernel work */
	if (vector == 14) {
		kprintf("%s[%lu]: killed: %s at 0x%08lx\n", p->name, p->pid, what, fault_addr);
	} else {
		kprintf("%s[%lu]: killed: %s\n", p->name, p->pid, what);
	}
	process_exit(ZKT_WAIT_KILLED | (int)vector);
}
