#include "fs_init.h"
#include "bootfs.h"
#include "devfs.h"
#include "device.h"
#include "fat.h"
#include "iso9660.h"
#include "kerrno.h"
#include "kstring.h"
#include "mbr.h"
#include "kprintf.h"
#include "namespace.h"
#include "panic.h"
#include <stdbool.h>
#include "ramfs.h"
#include "zkt_abi.h"
#include "sched.h"

static struct vnode *root; /* the ramfs at / */

int fs_mount_device(struct device *d)
{
	struct vnode *fs_root;
	char desc[64], dir[8 + DEVICE_NAME_MAX], path[8 + DEVICE_NAME_MAX], label[32];
	const char *kind = "fat";
	if (d->class != DEVICE_BLOCK) {
		return -ENOTDIR;
	}
	if (d->block_ops->check_media) {
		kind = "iso9660";
		if (iso9660_mount_removable(d, &fs_root) != 0) {
			return -EINVAL;
		}
		strlcpy(desc, "the disc in the drive", sizeof(desc));
	} else if (!d->block_count) {
		return -ENXIO;
	} else if (fat_mount(d, &fs_root, desc, sizeof(desc)) != 0) {
		kind = "iso9660";
		if (iso9660_mount(d, &fs_root, desc, sizeof(desc)) != 0) {
			return -EINVAL;
		}
	}
	ksnprintf(dir, sizeof(dir), "n/%s", d->name);
	ksnprintf(path, sizeof(path), "/n/%s", d->name);
	ksnprintf(label, sizeof(label), "%s:%s", kind, d->name);
	ramfs_mkdir(root, dir); /* there already, after a rescan */
	int rc = vfs_mount(fs_root, label, path, BIND_REPLACE);
	if (rc == 0) {
		kprintf("%s: %s, mounted at %s\n", d->name, desc, path);
	}
	return rc;
}

static long disks_read(struct device *dev, uint32_t offset, void *buf, size_t len)
{
	(void)dev;
	char text[640];
	int n = 0;
	for (struct device *d = device_next(0); d && n < (int)sizeof(text) - 40; d = device_next(d)) {
		if (d->class == DEVICE_BLOCK) {
			n += ksnprintf(text + n, sizeof(text) - (size_t)n, "%s %lu\n", d->name,
			               (unsigned long)((uint64_t)d->block_count * d->block_size / 1024));
		}
	}
	if (offset >= (uint32_t)n) {
		return 0;
	}
	if (len > (size_t)n - offset) {
		len = (size_t)n - offset;
	}
	memcpy(buf, text + offset, len);
	return (long)len;
}

static long disks_write(struct device *dev, uint32_t offset, const void *buf, size_t len)
{
	(void)dev;
	(void)offset;
	char cmd[48];
	size_t n = len < sizeof(cmd) - 1 ? len : sizeof(cmd) - 1;
	memcpy(cmd, buf, n);
	cmd[n] = '\0';
	while (n && (cmd[n - 1] == '\n' || cmd[n - 1] == ' ')) {
		cmd[--n] = '\0';
	}
	if (strncmp(cmd, "rescan ", 7)) {
		return -EINVAL;
	}
	struct device *disk = device_find(cmd + 7);
	if (!disk || disk->class != DEVICE_BLOCK || disk->block_ops->check_media) {
		return -ENODEV;
	}
	mbr_rescan(disk);
	for (int i = 1; i <= 4; i++) {
		char name[DEVICE_NAME_MAX];
		ksnprintf(name, sizeof(name), "%sp%d", disk->name, i);
		struct device *p = device_find(name);
		if (p) {
			fs_mount_device(p); /* an unformatted one stays unmounted */
		}
	}
	return (long)len;
}

static const struct char_device_ops disks_ops = { .pread = disks_read, .pwrite = disks_write };
static struct device disks_device = { .name = "disks", .class = DEVICE_CHAR, .char_ops = &disks_ops };

void disks_register(void)
{
	device_register(&disks_device);
}

void fs_init(void)
{
	root = ramfs_create();
	if (!root || ramfs_mkdir(root, "dev") || ramfs_mkdir(root, "n")
	    || ramfs_mkdir(root, "boot") || ramfs_mkdir(root, "bin") || ramfs_mkdir(root, "mnt/term")) {
		panic("fs_init: cannot build the root directory");
	}
	/* dosrun processes share the B800 text page through this one RAM file.
	 * Keep the root read-only apart from this explicitly provisioned file. */
	if (ramfs_add_mutable_file(root, "dos-screen.bin")) {
		panic("fs_init: cannot create the DOS screen backing file");
	}
	struct namespace *ns = ns_create(root);
	if (!ns) {
		panic("fs_init: cannot create the kernel namespace");
	}
	thread_set_namespace(ns);
	ns_unref(ns); /* the thread's reference keeps it */

	if (vfs_mount(devfs_root(), "devfs", "/dev", BIND_REPLACE) != 0) {
		panic("fs_init: cannot bind devfs at /dev");
	}

	/* The boot archive at /boot, and its programs at /bin -- as a bind,
	 * so a disk's bin/ can later be unioned in front or behind. */
	struct vnode *boot = bootfs_create();
	if (!boot || vfs_mount(boot, "bootfs", "/boot", BIND_REPLACE) != 0
	    || vfs_bind("/boot/bin", "/bin", BIND_REPLACE) != 0) {
		panic("fs_init: cannot mount the boot archive");
	}

	/* Each disk's file system at /n/NAME: FAT, or ISO 9660. A drive with
	 * removable media (a CD drive) gets a root that follows its disc.
	 * The roots keep the reference the mount returned, so they stay
	 * alive even if the mount is later unbound. */
	for (struct device *d = device_next(0); d; d = device_next(d)) {
		if (d->class == DEVICE_BLOCK) {
			fs_mount_device(d);
		}
	}

	/* Installed packages (pkg, 0.29.0): the first disk holding
	 * manios/pkg/bin has its commands added after the boot archive's. */
	for (struct device *d = device_next(0); d; d = device_next(d)) {
		char bin[24 + DEVICE_NAME_MAX];
		struct file *f;
		if (d->class != DEVICE_BLOCK) {
			continue;
		}
		ksnprintf(bin, sizeof(bin), "/n/%s/manios/pkg/bin", d->name);
		if (vfs_open(bin, OREAD, &f) != 0) {
			continue;
		}
		bool dir = vfs_type(f) == VNODE_DIR;
		vfs_close(f);
		if (dir && vfs_bind(bin, "/bin", BIND_AFTER) == 0) {
			kprintf("pkg: %s added to /bin\n", bin);
			break;
		}
	}
	disks_register();
}
