/* lsusb -- list USB host controllers (from /dev/pci).
 *
 * ManiOS has no USB driver yet, so it can see the controllers on the PCI
 * bus but not the devices plugged into them. */
#include <manios.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	int fd = open("/dev/pci", OREAD);
	if (fd < 0) {
		fprintf(stderr, "lsusb: no /dev/pci (this machine has no PCI?)\n");
		return 1;
	}
	char buf[2600];
	long n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n < 0) {
		n = 0;
	}
	buf[n] = '\0';
	int found = 0;
	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
		/* "BB:DD.F VVVV:DDDD CC SS PP IRQ" */
		unsigned cls, sub, pi, irq;
		char slot[16], id[16];
		if (sscanf(line, "%15s %15s %x %x %x %u", slot, id, &cls, &sub, &pi, &irq) != 6) {
			continue;
		}
		if (cls != 0x0c || sub != 0x03) {
			continue;
		}
		const char *kind = pi == 0x00 ? "UHCI (USB 1.1)" : pi == 0x10 ? "OHCI (USB 1.1)"
		                   : pi == 0x20 ? "EHCI (USB 2.0)" : pi == 0x30 ? "xHCI (USB 3.x)" : "USB";
		printf("controller at %s  id %s  %s  irq %u\n", slot, id, kind, irq);
		found++;
	}
	if (!found) {
		printf("no USB controllers found\n");
	} else {
		printf("%d controller%s. ManiOS has no USB driver yet, so devices plugged in are not listed.\n",
		       found, found == 1 ? "" : "s");
	}
	return 0;
}
