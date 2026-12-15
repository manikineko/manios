/* lspci -- list the PCI devices the kernel found (from /dev/pci). */
#include <manios.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
	int fd = open("/dev/pci", OREAD);
	if (fd < 0) {
		fprintf(stderr, "lspci: no /dev/pci (this machine has no PCI?)\n");
		return 1;
	}
	char buf[2600];
	long n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0) {
		printf("no PCI devices\n");
		return 0;
	}
	buf[n] = '\0';
	printf("slot    id        class sub if irq\n");
	fputs(buf, stdout);
	return 0;
}
