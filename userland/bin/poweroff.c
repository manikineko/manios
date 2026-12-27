/* poweroff -- stops the other processes, then turns the machine off (ACPI,
 * through /dev/power). poweroff -f skips stopping them. */
#include <power.h>
#include <string.h>

int main(int argc, char **argv)
{
	if (!(argc > 1 && !strcmp(argv[1], "-f"))) {
		power_stop_others();
	}
	return power_now(POWER_OFF, "poweroff");
}
