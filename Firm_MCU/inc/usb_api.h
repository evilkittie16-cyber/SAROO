#ifndef _USB_API_H_
#define _USB_API_H_

/* [USB_LINK] Interface between mcuapp (ITCM) and mcuusb.bin (D2 SRAM3).
 * mcuusb.bin is linked on its own at USB_API_ADDR and starts with this table.
 * mcuapp reads the file there, checks magic and version, sets usb_api and
 * calls start(). See Firm_MCU/USB-LINK-PLAN.md. */

#define USB_API_ADDR    0x30040000
#define USB_API_MAX     0x8000          /* SRAM3: 32 KB */
#define USB_API_MAGIC   0x42535553      /* "SUSB" */
#define USB_API_VERSION 1

typedef struct {
	unsigned int magic;
	unsigned int version;
	void (*start)(void);                /* clocks, core, connect; enables the IRQ */
	void (*isr)(void);                  /* called from OTG_FS_IRQHandler */
	void (*puts)(const char *s);        /* queue text for the PC; never blocks, drops when full */
	int  (*getc)(void);                 /* next byte from the PC, or -1 */
} USB_API;

extern USB_API *usb_api;

#endif
