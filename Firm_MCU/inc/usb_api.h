#ifndef _USB_API_H_
#define _USB_API_H_

/* [USB_LINK] Interface between mcuapp (ITCM) and mcuusb.bin (D2 SRAM1).
 * mcuusb.bin is linked on its own at USB_API_ADDR and starts with this table.
 * mcuapp reads the file there, checks magic and version, sets usb_api and
 * calls start(). See Firm_MCU/USB-LINK-PLAN.md.
 *
 * Version 2 (U2): start() gets mcuapp's services table (USB_SVC_* order) so
 * mcuusb.bin can read files (under fs_lock) and run its own thread. */

/* Version 3: moved from 0x30040000, which is inside REQBUF (cdc.h:
 * 0x3003F800 + 0x8800): CD-state loads/saves and save data wrote over the
 * USB code and the STM32 hung (os119-os123). Now in SRAM1's gap after the 32
 * CD audio buffers (0x30002000 + 32*2352 = 0x30014600) and before IMGINFO
 * (0x30020000). A version 2 file (linked for 0x30040000) is refused. */
/* Version 4: [HDC] the hard disk controller (FPGA/HARD-DISK-PLAN.md): hd(),
 * called from sirq_task on ST_STAT bit 3, and the SD/FatFS services it needs.
 * The FPGA_CHECK test log moved here from mcuapp too. */
#define USB_API_ADDR    0x30018000
#define USB_API_MAX     0x8000          /* to 0x30020000 (IMGINFO) */
#define USB_API_MAGIC   0x42535553      /* "SUSB" */
#define USB_API_VERSION 4

/* Services table: an array of function pointers, in this order */
#define USB_SVC_F_OPEN       0      /* FatFS (must be called under fs_lock) */
#define USB_SVC_F_READ       1
#define USB_SVC_F_LSEEK      2
#define USB_SVC_F_CLOSE      3
#define USB_SVC_F_OPENDIR    4
#define USB_SVC_F_READDIR    5
#define USB_SVC_F_CLOSEDIR   6
#define USB_SVC_FS_LOCK      7
#define USB_SVC_FS_UNLOCK    8
#define USB_SVC_OS_THREADNEW 9      /* CMSIS-RTOS2 */
#define USB_SVC_OS_DELAY     10
#define USB_SVC_BUILD_DATE   11     /* u32 get_build_date(void) */
#define USB_SVC_SD_READ      12     /* int sd_read_sector(u32 sector, int count, u8 *buf), under fs_lock */
#define USB_SVC_SD_WRITE     13     /* int sd_write_sector(u32 sector, int count, u8 *buf), under fs_lock */
#define USB_SVC_FATFS        14     /* FATFS *: the card's volume (its sector window) */
#define USB_SVC_COUNT        15

typedef struct {
	unsigned int magic;
	unsigned int version;
	void (*start)(void *const *svc);    /* clocks, core, worker thread, connect */
	void (*isr)(void);                  /* called from OTG_FS_IRQHandler */
	void (*puts)(const char *s);        /* queue text for the PC; never blocks, drops when full */
	int  (*getc)(void);                 /* next byte from the PC, or -1 */
	void (*hd)(void);                   /* [HDC] sirq_task: a hard disk command is waiting (blocks until done) */
} USB_API;

extern USB_API *usb_api;
extern void *const usb_svc[USB_SVC_COUNT];     /* mcuapp: saturn_main.c */

#endif
