/* power.h -- stopping the machine (ManiOS 1.0 Preview). */
#ifndef POWER_H
#define POWER_H

#define POWER_OFF 0
#define POWER_REBOOT 1

/* Stops every process but this one and the ones that started it (the shell,
 * the desktop), by proc_kill: ManiOS has no signals, so it is a hard stop.
 * Returns how many were stopped. Disk writes are write-through, so nothing is
 * waiting to be flushed. */
int power_stop_others(void);
/* Writes /dev/power; only returns when that failed (prints why). */
int power_now(int how, const char *who);

#endif
