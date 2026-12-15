#ifndef ZKT_DRIVERS_MBR_H
#define ZKT_DRIVERS_MBR_H

#include "device.h"

/* Reads an MBR partition table from `disk`, if there is one, and
 * registers each primary partition as a block device named
 * "<disk>p1".."<disk>p4". Extended partitions are skipped for now. */
void mbr_scan(struct device *disk);

/* Reads `disk`'s partition table again (an installer has just written
 * one): new partitions are registered, ones that moved or grew are
 * updated, ones that are gone get no blocks. Returns how many partitions
 * the table has. */
int mbr_rescan(struct device *disk);

#endif
