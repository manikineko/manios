/* reboot -- stops the other processes, then resets the machine (through
 * /dev/power). reboot -f skips stopping them. */
#include <power.h>
#include <string.h>

int main(int argc, char **argv)
{
	if (!(argc > 1 && !strcmp(argv[1], "-f"))) {
		power_stop_others();
	}
	return power_now(POWER_REBOOT, "reboot");
}
