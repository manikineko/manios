#ifndef ZKT_ARCH_I386_CPUINFO_H
#define ZKT_ARCH_I386_CPUINFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Describes the CPU in one line: its brand string where it has one
 * ("QEMU Virtual CPU version 2.5+"), else CPUID's vendor, family and
 * model, else "486" or "386" for CPUs without CPUID. */
void cpu_describe(char *buf, size_t size);

/* Whether the CPU says it runs under a hypervisor (CPUID leaf 1, ECX
 * bit 31): a virtual machine. False on CPUs without CPUID. */
bool cpu_hypervisor(void);

/* The TSC's low 32 bits, or 0 without one (random.c's mixing). */
uint32_t cpu_cycles_low(void);

#endif
