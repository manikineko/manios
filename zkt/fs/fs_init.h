#ifndef ZKT_FS_FS_INIT_H
#define ZKT_FS_FS_INIT_H

struct device;

/* Builds the kernel namespace and gives it to the calling thread: a
 * ramfs root with /dev (devfs), /boot (the boot archive) with its bin/
 * bound at /bin, and every FAT volume found on a block device mounted
 * at /n/<device>. Threads created afterwards
 * inherit it. Needs the drivers. */
void fs_init(void);

/* Mounts the file system on `d` (FAT, or ISO 9660) at /n/<device> in the
 * calling thread's namespace, replacing what was there. 0, or why not. */
int fs_mount_device(struct device *d);

/* /dev/disks (1.0): reading lists the block devices ("NAME KIB"); writing
 * "rescan DISK" reads DISK's partition table again and mounts what its
 * partitions hold, in the writer's namespace (install, after it has
 * written the disk, puts the packages onto the new data partition). */
void disks_register(void);

#endif
