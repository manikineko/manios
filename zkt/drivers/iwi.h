/* Intel PRO/Wireless 2200BG (ipw2200) Wi-Fi adapter. */
#ifndef ZKT_DRIVERS_IWI_H
#define ZKT_DRIVERS_IWI_H

/* Finds the adapter and registers it with /dev/wifi. Touches no hardware
 * beyond mapping it; the firmware is loaded at the first scan. */
void iwi_probe(void);

#endif
