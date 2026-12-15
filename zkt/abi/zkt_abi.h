/* The ZKT userspace ABI: shared, unchanged, by the kernel and by
 * userspace (libc). Anything here is a promise to existing binaries;
 * see docs/milestones/M8-userspace.md and M9-libc-shell.md. Usable from
 * assembly too (the constants; not the structures). */
#ifndef ZKT_ABI_H
#define ZKT_ABI_H

/* Every executable carries an ELF note naming the ABI version it was
 * built for: in a PT_NOTE segment, name "ZKT", type ZKT_NOTE_ABI, and a
 * 4-byte descriptor holding the version. The kernel refuses (ENOEXEC)
 * executables without it, or built for a version it doesn't know.
 * New calls may be added under the same version; changing an existing
 * one means a new version, and the kernel goes on giving programs built
 * for an older version what that version promised.
 *   Version 1 (M9): the system calls below.
 *   Version 2 (0.17.1): SYS_SEEK on a pipe fails with ESPIPE. For a
 *   version-1 program it succeeds, as before, moving an offset that
 *   pipe reads ignore. Version 2 also gained, additively (M22):
 *   SYS_UNLINK, SYS_MKDIR, SYS_RMDIR, SYS_RENAME and SYS_FILEATTR, and the
 *   O_CREAT, O_TRUNC and O_EXCL flags SYS_OPEN takes in its mode. A program
 *   built before them never calls them, and an open mode without the
 *   flags means what it always did. SYS_DIAL (0.29.0) is additive too. */
#define ZKT_ABI_VERSION 2
#define ZKT_ABI_VERSION_MIN 1 /* the oldest the kernel still runs */
#define ZKT_NOTE_NAME "ZKT"
#define ZKT_NOTE_ABI 1

/* System calls: `int $0x80` with the number in EAX and up to five
 * arguments in EBX, ECX, EDX, ESI, EDI. The result comes back in EAX: a
 * negated error number (-ENOENT) from -1 to -4095, or else a result.
 * (Addresses above 2 GiB are negative as signed numbers; only that
 * range means failure.) */
#define ZKT_ERRNO_MAX 4095
#define SYS_EXIT    0  /* (int code) -- does not return */
#define SYS_READ    1  /* (int fd, void *buf, uint32_t len) -> bytes */
#define SYS_WRITE   2  /* (int fd, const void *buf, uint32_t len) -> bytes */
#define SYS_OPEN    3  /* (const char *path, int mode) -> fd */
#define SYS_CLOSE   4  /* (int fd) */
#define SYS_SPAWN   5  /* (const char *path, char *const argv[]) -> pid */
#define SYS_WAIT    6  /* (int pid, int *status) -> pid */
#define SYS_GETPID  7  /* () -> pid */
#define SYS_SLEEP   8  /* (uint32_t ms) */
#define SYS_BIND    9  /* (const char *new, const char *old, int flag) */
#define SYS_UNBIND  10 /* (const char *old) */
#define SYS_NSFORK  11 /* () -- give this process a private copy of its namespace */
#define SYS_FSTAT   12 /* (int fd, struct zkt_dirent *out) */
#define SYS_UPTIME  13 /* () -> milliseconds since boot, modulo 2^31 (24.8 days) */
#define SYS_SBRK    14 /* (int32_t increment) -> the previous end of the heap */
#define SYS_CHDIR   15 /* (const char *path) */
#define SYS_GETCWD  16 /* (char *buf, uint32_t len) -> length, without the NUL */
#define SYS_MOUNT   17 /* (const char *dial, const char *old, int flag, const char *aname):
                        * attach to the ZRP server at dial ("udp!A.B.C.D!PORT") and bind
                        * its tree onto old, as SYS_BIND does. aname may be NULL. */
#define SYS_SEEK    18 /* (int fd, int32_t offset, int whence) -> the new offset. A
                        * directory can only be rewound (offset 0, SEEK_SET); a
                        * pipe can't be seeked at all (ESPIPE, ABI version 2). */
#define SYS_POLL    19 /* (struct zkt_pollfd *fds, uint32_t count, int32_t timeout_ms)
                        * -> how many are readable (0: timed out). -1 waits forever. */
#define SYS_PIPE    20 /* (int fds[2]): a connected pair; each write is one message */
#define SYS_DUP     21 /* (int fd) -> the lowest free descriptor, sharing fd's file */
#define SYS_DUP2    22 /* (int fd, int newfd) -> newfd, closing what it held */
#define SYS_REAP    23 /* (int *status) -> pid of an exited child, 0 if none has exited
                        * yet, -ECHILD if there are no children; never waits */
#define SYS_MOUNTFD 24 /* (int fd, const char *old, int flag, const char *aname): as
                        * SYS_MOUNT, with a ZRP server on the other end of pipe fd --
                        * how a userspace program serves files (M12) */
#define SYS_EXPORT  25 /* (const char *path, const char *name): serves the directory
                        * path, in this process's namespace, over ZRP as attach name
                        * `name` until the process exits; a NULL path takes the
                        * export back (M13) */
#define SYS_UNLINK  26 /* (const char *path) -> 0: removes a file */
#define SYS_MKDIR   27 /* (const char *path) -> 0: makes a directory */
#define SYS_RMDIR   28 /* (const char *path) -> 0: removes a directory, which must be empty */
#define SYS_RENAME  29 /* (const char *from, const char *to) -> 0: renames within one
                        * directory; between two directories it is refused (EXDEV), not
                        * done for you */

/* Native FAT modification stamp: low 16 bits time, high 16 bits date,
 * in FAT's local-time encoding. No timezone conversion or invented times.
 * Reading requires a filesystem with metadata support; writes also require
 * a writable filesystem. Existing dirent/STAT ABI stays unchanged. */
#define SYS_FILETIME 30 /* (int fd, uint32_t *stamp, int set [0 or 1]) -> 0 */
#define SYS_FILEATTR 31 /* (const char *path, uint8_t *attr, int set [0 or 1]) -> 0 */
#define SYS_DIAL     32 /* (const char *dial) -> fd: a TCP connection, "tcp!HOST!PORT";
                         * HOST is a name (resolved with DNS) or A.B.C.D. Reads and
                         * writes are a byte stream; closing the last descriptor
                         * closes the connection. Added under version 2 (0.29.0). */
#define SYS_ANNOUNCE 33 /* (const char *addr) -> fd: listens for TCP connections,
                         * addr "tcp!*!PORT" (every address). The descriptor polls
                         * readable while connections wait; closing it stops
                         * listening. EADDRINUSE: something listens there. (0.31.0) */
#define SYS_KILL     35 /* (int pid) -> 0: the process exits (status ZKT_WAIT_KILLED |
                         * ZKT_KILL_VECTOR) as soon as it is back from the kernel;
                         * what it waits on (a read, accept, wait, poll, sleep) gives
                         * up. ESRCH: no such process. (0.31.0) */
#define SYS_ACCEPT   34 /* (int fd, char *remote, uint32_t len) -> fd: waits for a
                         * connection on a listening fd; remote (if not NULL) gets
                         * "A.B.C.D!PORT" of the other end. (0.31.0) */

/* Paths may be relative to the process's current directory ("/" for a
 * program the kernel starts; a child inherits its parent's). They are
 * cleaned lexically, as Plan 9 does: ".." never escapes a bind. */

/* Limits. Descriptors 0-2 are standard input, output and error. */
#define ZKT_FD_MAX     16   /* open descriptors per process */
#define ZKT_ARGS_MAX   16   /* SYS_SPAWN arguments, argv[0] included */
#define ZKT_ARG_BYTES  1024 /* SYS_SPAWN argument strings, NULs included */
#define ZKT_PATH_MAX   255  /* bytes in a path, without the NUL */

/* /dev/kbd bytes (zkt/drivers/input.c): ASCII, with Ctrl+letter as a
 * control character, or one of these for keys ASCII has no code for.
 * A key pressed while Alt is held comes as two bytes, ZKT_KEY_ALT and
 * then the key's own (Alt+Shift+1: ZKT_KEY_ALT, '!'). */
#define ZKT_KEY_UP     0x80
#define ZKT_KEY_DOWN   0x81
#define ZKT_KEY_LEFT   0x82
#define ZKT_KEY_RIGHT  0x83
#define ZKT_KEY_HOME   0x84
#define ZKT_KEY_END    0x85
#define ZKT_KEY_PGUP   0x86
#define ZKT_KEY_PGDN   0x87
#define ZKT_KEY_INSERT 0x88
#define ZKT_KEY_DELETE 0x89
#define ZKT_KEY_VOLDOWN 0x8A /* the volume keys of a laptop or multimedia keyboard */
#define ZKT_KEY_VOLUP   0x8B
#define ZKT_KEY_MUTE    0x8C
#define ZKT_KEY_F1     0x90 /* F1-F10: 0x90-0x99 */
#define ZKT_KEY_ALT    0xA0

/* SYS_SEEK whence. */
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

/* Open modes: the access mode, or'd with flags SYS_OPEN understands too. */
#define OREAD  0
#define OWRITE 1
#define ORDWR  2
#define O_CREAT 0x0200 /* make the file if it isn't there */
#define O_TRUNC 0x0400 /* empty the file (on a directory: EISDIR) */
#define O_EXCL  0x0800 /* with O_CREAT: fail if the file is already there */

/* SYS_BIND flags, as Plan 9's bind: replace, or union with the new
 * directory searched before (-b) or after (-a) the old one. */
#define BIND_FLAG_REPLACE 0
#define BIND_FLAG_BEFORE  1
#define BIND_FLAG_AFTER   2

/* Reading a directory returns whole records of this type; SYS_FSTAT
 * fills one for an open file (name is the last path element). */
#define ZKT_NAME_MAX 63
#define ZKT_TYPE_DIR    0
#define ZKT_TYPE_FILE   1
#define ZKT_TYPE_DEVICE 2
#define ZKT_TYPE_PIPE   3
#ifndef __ASSEMBLER__
#include <stdint.h>
struct zkt_dirent {
	char name[ZKT_NAME_MAX + 1];
	uint32_t type;
	uint32_t size;
};

/* SYS_POLL: the kernel sets `ready` when a read of `fd` would not block
 * (a file on a remote server always counts as ready). */
struct zkt_pollfd {
	int32_t fd;
	uint32_t ready;
};
#endif

/* SYS_WAIT status: an exit code 0-255, or ZKT_WAIT_KILLED plus the CPU
 * exception vector that killed the process. */
#define ZKT_WAIT_KILLED 0x100
#define ZKT_KILL_VECTOR 0xFF /* with ZKT_WAIT_KILLED: by SYS_KILL or ^C (0.31) */
#define ZKT_WAIT_VECTOR(s) ((s) & 0xFF)
#define ZKT_WAIT_CODE(s) ((s) & 0xFF)

/* At process entry, ESP points at argc (uint32_t), followed by argv
 * (char **, a NULL-terminated array). */

/* Error numbers (returned negated). Traditional Unix values. */
#define EPERM         1
#define ENOENT        2
#define ESRCH         3   /* no such process (SYS_KILL) */
#define EINTR         4   /* the waiting process was killed */
#define E2BIG         7
#define ENOEXEC       8
#define EBADF         9
#define ECHILD       10
#define EIO           5
#define ENXIO         6
#define ENOMEM       12
#define EACCES       13  /* authentication failed (ZRP) */
#define EFAULT       14
#define EBUSY        16
#define EEXIST       17
#define EXDEV         18  /* a rename between two directories */
#define ENODEV       19
#define ENOTDIR      20
#define EISDIR       21
#define EINVAL       22
#define EMFILE       24
#define ENOSPC        28  /* the disk is full */
#define EROFS        30
#define ERANGE       34
#define ENAMETOOLONG 36
#define ESPIPE       29  /* a seek on a pipe */
#define EPIPE        32
#define ENOSYS       38
#define ENOTEMPTY    39  /* a directory that isn't empty */
#define EPROTO       71  /* a malformed protocol message (ZRP) */
#define EADDRINUSE   98
#define ENETUNREACH 101
#define ECONNRESET  104  /* the peer reset the connection (TCP) */
#define ETIMEDOUT   110
#define ECONNREFUSED 111 /* nothing listens at that port (TCP) */
#define EHOSTUNREACH 113

#endif
