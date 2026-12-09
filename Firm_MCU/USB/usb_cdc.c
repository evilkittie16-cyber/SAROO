/* [USB_LINK] U1: minimal USB CDC-ACM (virtual COM port) device on the
 * STM32H750's OTG2_FS core (PA11 D-, PA12 D+), slave mode (no DMA).
 *
 * Built on its own as mcuusb.bin, linked at 0x30018000 (D2 SRAM1, usb_api.h), loaded by
 * mcuapp. No C library, no RTOS calls. All data is initialised (built with
 * -fno-zero-initialized-in-bss) so the state is valid as soon as the file is
 * read, before start() runs.
 *
 * Rules: lowest interrupt priority; never block; drop output when the PC isn't
 * reading. VBUS isn't wired on the SAROO (D7 not fitted): VBUS sensing is off
 * and B-session valid is forced.
 *
 * U2 (API 2): read-only file link. A USB packet starting 02 'S' 'L' is a
 * command for the worker thread (below), which reads files through mcuapp's
 * FatFS, one chunk at a time under fs_lock, and replies with
 * 'SLR1' header + data + CRC32 + 'E' trailer. printk text is held back
 * (dropped and counted) while a reply is on its way.
 */

#include <stm32h7xx.h>
#include <cmsis_os2.h>
#include "ff.h"
#include "usb_api.h"

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef unsigned long long u64;

/******************************************************************************/

#define UBASE    USB2_OTG_FS_PERIPH_BASE
#define G        USB2_OTG_FS
#define DEV      ((USB_OTG_DeviceTypeDef *)(UBASE + USB_OTG_DEVICE_BASE))
#define INEP(n)  ((USB_OTG_INEndpointTypeDef *)(UBASE + USB_OTG_IN_ENDPOINT_BASE + (n)*USB_OTG_EP_REG_SIZE))
#define OUTEP(n) ((USB_OTG_OUTEndpointTypeDef *)(UBASE + USB_OTG_OUT_ENDPOINT_BASE + (n)*USB_OTG_EP_REG_SIZE))
#define FIFO(n)  (*(volatile u32 *)(UBASE + USB_OTG_FIFO_BASE + (n)*USB_OTG_FIFO_SIZE))
#define PCGCCTL  (*(volatile u32 *)(UBASE + USB_OTG_PCGCCTL_BASE))

#define EPENA    USB_OTG_DIEPCTL_EPENA
#define EPDIS    USB_OTG_DIEPCTL_EPDIS
#define CNAK     USB_OTG_DIEPCTL_CNAK
#define SNAK     USB_OTG_DIEPCTL_SNAK
#define STALL    USB_OTG_DIEPCTL_STALL
#define USBAEP   USB_OTG_DIEPCTL_USBAEP
#define SD0PID   USB_OTG_DIEPCTL_SD0PID_SEVNFRM

#define PKTCNT(n) ((u32)(n) << 19)
#define STUPCNT3  (3u << 29)

#define TXN 4096            /* PC-bound ring (boot log fits) */
#define RXN 256             /* PC-to-board ring */

/******************************************************************************/
/* State. Everything is initialised data (in the file), see the header note.   */

static volatile u8  tx_ring[TXN] = {1};     /* {1}: force into the file even if the  */
static volatile u32 tx_head = 0;             /* compiler ignores the bss flag; slot 0  */
static volatile u32 tx_tail = 0;             /* is overwritten before it is ever sent  */
static volatile u8  rx_ring[RXN] = {1};
static volatile u32 rx_head = 0;
static volatile u32 rx_tail = 0;

static volatile u8  configured = 0;
static volatile u8  ep2_busy = 0;
static volatile u8  rx_armed = 0;
static volatile u8  ep0_state = 0;           /* 0 idle, 1 IN data, 2 OUT data expected */
static u8  setup[8] = {1};
static u8  line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };   /* 115200 8N1 */
static u8  ep0_buf[72] = {1};
static u32 started = 0;

/* U2 link */
static u8  cmd_buf[64] = {1};
static volatile u8  cmd_pending = 0;         /* set by the IRQ, cleared by the worker */
static volatile u8  link_busy = 0;           /* a reply is being sent: hold printk back */
static volatile u32 dropped = 0;             /* printk bytes held back meanwhile */
static void *const *svc = 0;

/* [REMOTE] R1 (os147): the remote desktop viewer's input, from 02 'S' 'L' 'V'
 * packets (handled in the interrupt, never queued for the worker): 'H' hello,
 * 'B' bye, 'I' pointer + buttons + typed keys, 'C' a command. Collected by the
 * Saturn's LINK POLL (disk controller command 8). */
#define RV_KEYS 16
static volatile u8  rv_on = 0;              /* a viewer is there */
static volatile u16 rv_x = 0, rv_y = 0, rv_btn = 0, rv_pt = 0;  /* rv_pt: pointer given */
static volatile u8  rv_key[RV_KEYS] = {1};
static volatile u32 rv_kh = 0, rv_kt = 0;   /* typed keys: a ring */
static volatile u32 rv_cmd = 0, rv_arg = 0; /* a command not yet collected (0 none) */

static void rv_packet(const u8 *p)
{
	u32 i, n;

	switch(p[4]){
	case 'H':
		rv_kh = rv_kt = 0;
		rv_btn = rv_pt = 0;
		rv_cmd = 0;
		rv_on = 1;
		break;
	case 'B':
		rv_on = 0;
		rv_btn = rv_pt = 0;
		break;
	case 'I':
		rv_on = 1;
		rv_btn = p[12] | (p[13] << 8);
		if(p[15] & 1){
			rv_x = p[8] | (p[9] << 8);
			rv_y = p[10] | (p[11] << 8);
			rv_pt = 1;
		}
		n = p[14];
		for(i=0; i<n && i<RV_KEYS && 16+i<64; i++){
			u32 nh = (rv_kh + 1) & (RV_KEYS-1);
			if(nh == rv_kt)
				break;
			rv_key[rv_kh] = p[16+i];
			rv_kh = nh;
		}
		break;
	case 'C':
		rv_on = 1;
		rv_cmd = p[8];
		rv_arg = p[12] | (p[13] << 8) | (p[14] << 16) | ((u32)p[15] << 24);
		break;
	}
}

/******************************************************************************/
/* Descriptors                                                                 */

static const u8 dev_desc[18] = {
	18, 1, 0x00, 0x02,          /* USB 2.0 */
	0x02, 0x02, 0x00,           /* CDC device, as ST's VCP: Windows binds usbser */
	64,                         /* EP0 max packet */
	0x83, 0x04, 0x40, 0x57,     /* VID 0483 PID 5740 (test ID, see the plan) */
	0x00, 0x01,                 /* bcdDevice 1.00 */
	1, 2, 0,                    /* strings: manufacturer, product, no serial */
	1                           /* one configuration */
};

static const u8 cfg_desc[67] = {
	9, 2, 67, 0, 2, 1, 0, 0xC0, 50,         /* 2 interfaces, self-powered (the Saturn) */
	/* interface 0: CDC control */
	9, 4, 0, 0, 1, 0x02, 0x02, 0x01, 0,
	5, 0x24, 0x00, 0x10, 0x01,              /* header, CDC 1.10 */
	5, 0x24, 0x01, 0x00, 0x01,              /* call management */
	4, 0x24, 0x02, 0x02,                    /* ACM: line coding + control line state */
	5, 0x24, 0x06, 0x00, 0x01,              /* union: 0 master, 1 slave */
	7, 5, 0x81, 0x03, 8, 0, 16,             /* EP1 IN interrupt, 8 bytes */
	/* interface 1: CDC data */
	9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
	7, 5, 0x02, 0x02, 64, 0, 0,             /* EP2 OUT bulk */
	7, 5, 0x82, 0x02, 64, 0, 0              /* EP2 IN bulk */
};

static const char *const str_ascii[3] = { 0, "SAROO", "SAROO USB serial" };

/******************************************************************************/

static u32 irq_off(void)
{
	u32 pm = __get_PRIMASK();
	__disable_irq();
	return pm;
}

static void irq_restore(u32 pm)
{
	__set_PRIMASK(pm);
}

static void spin(u32 n)
{
	while(n--)
		__NOP();
}

static void fifo_write(int ep, const volatile u8 *src, u32 len, u32 mask, u32 pos)
{
	/* mask/pos let it read from a ring (mask=TXN-1) or a flat buffer (mask=~0) */
	u32 i, w;
	for(i=0; i<len; i+=4){
		w  = src[(pos+i  )&mask];
		w |= (i+1<len)? (u32)src[(pos+i+1)&mask]<<8  : 0;
		w |= (i+2<len)? (u32)src[(pos+i+2)&mask]<<16 : 0;
		w |= (i+3<len)? (u32)src[(pos+i+3)&mask]<<24 : 0;
		FIFO(ep) = w;
	}
}

static void flush_tx(u32 num)
{
	while(!(G->GRSTCTL & USB_OTG_GRSTCTL_AHBIDL));
	G->GRSTCTL = USB_OTG_GRSTCTL_TXFFLSH | (num << USB_OTG_GRSTCTL_TXFNUM_Pos);
	while(G->GRSTCTL & USB_OTG_GRSTCTL_TXFFLSH);
}

static void flush_rx(void)
{
	G->GRSTCTL = USB_OTG_GRSTCTL_RXFFLSH;
	while(G->GRSTCTL & USB_OTG_GRSTCTL_RXFFLSH);
}

/******************************************************************************/
/* EP0                                                                         */

static void ep0_out_arm(void)
{
	OUTEP(0)->DOEPTSIZ = STUPCNT3 | PKTCNT(1) | 64;
	OUTEP(0)->DOEPCTL |= CNAK | EPENA;
}

static void ep0_send(const u8 *buf, u32 len)
{
	u32 pk = len? (len+63)/64 : 1;
	INEP(0)->DIEPTSIZ = PKTCNT(pk) | len;
	INEP(0)->DIEPCTL |= CNAK | EPENA;
	if(len)
		fifo_write(0, buf, len, 0xffffffff, 0);
}

static void ep0_data(const u8 *buf, u32 len, u32 wlen)
{
	if(len > wlen)
		len = wlen;
	ep0_state = 1;              /* status OUT armed when the IN data completes */
	ep0_send(buf, len);
}

static void ep0_status_in(void)
{
	ep0_state = 0;
	ep0_send(0, 0);
}

static void ep0_stall(void)
{
	ep0_state = 0;
	INEP(0)->DIEPCTL  |= STALL;
	OUTEP(0)->DOEPCTL |= STALL;
}

static void rx_arm(void)
{
	OUTEP(2)->DOEPTSIZ = PKTCNT(1) | 64;
	OUTEP(2)->DOEPCTL |= CNAK | EPENA;
	rx_armed = 1;
}

static u32 rx_free(void)
{
	return (rx_tail - rx_head - 1) & (RXN-1);
}

static void kick(void);

static void set_config(int cfg)
{
	if(cfg==0){
		configured = 0;
		return;
	}
	INEP(1)->DIEPCTL  = USBAEP | (3u<<18) | (1u<<22) | SD0PID | 8;   /* interrupt, FIFO 1 */
	INEP(2)->DIEPCTL  = USBAEP | (2u<<18) | (2u<<22) | SD0PID | 64;  /* bulk, FIFO 2 */
	OUTEP(2)->DOEPCTL = USBAEP | (2u<<18) | SD0PID | 64;
	DEV->DAINTMSK |= (1u<<1) | (1u<<2) | (1u<<(16+2));
	ep2_busy = 0;
	configured = 1;
	rx_arm();
	kick();
}

static void do_setup(void)
{
	u32 bm   = setup[0];
	u32 req  = setup[1];
	u32 wval = setup[2] | (setup[3]<<8);
	u32 wlen = setup[6] | (setup[7]<<8);
	u32 i, n;

	if((bm & 0x60) == 0x20){
		/* CDC class requests */
		switch(req){
		case 0x20:                          /* SET_LINE_CODING: 7 bytes follow */
			ep0_state = 2;
			ep0_out_arm();
			return;
		case 0x21:                          /* GET_LINE_CODING */
			ep0_data(line_coding, 7, wlen);
			return;
		case 0x22:                          /* SET_CONTROL_LINE_STATE */
		case 0x23:                          /* SEND_BREAK */
			ep0_status_in();
			return;
		}
		ep0_stall();
		return;
	}
	if((bm & 0x60) != 0){
		ep0_stall();
		return;
	}

	switch(req){
	case 0x00:                              /* GET_STATUS */
		ep0_buf[0] = (bm & 0x1f)==0 ? 1 : 0;    /* device: self-powered */
		ep0_buf[1] = 0;
		ep0_data(ep0_buf, 2, wlen);
		return;
	case 0x01:                              /* CLEAR_FEATURE */
	case 0x03:                              /* SET_FEATURE */
	case 0x0B:                              /* SET_INTERFACE */
		ep0_status_in();
		return;
	case 0x05:                              /* SET_ADDRESS: set before the status stage */
		DEV->DCFG = (DEV->DCFG & ~USB_OTG_DCFG_DAD) | ((wval & 0x7f) << USB_OTG_DCFG_DAD_Pos);
		ep0_status_in();
		return;
	case 0x06:                              /* GET_DESCRIPTOR */
		switch(wval>>8){
		case 1:
			ep0_data(dev_desc, sizeof(dev_desc), wlen);
			return;
		case 2:
			ep0_data(cfg_desc, sizeof(cfg_desc), wlen);
			return;
		case 3:
			i = wval & 0xff;
			if(i==0){
				ep0_buf[0] = 4; ep0_buf[1] = 3; ep0_buf[2] = 0x09; ep0_buf[3] = 0x04;
				ep0_data(ep0_buf, 4, wlen);
				return;
			}
			if(i<3){
				const char *s = str_ascii[i];
				for(n=0; s[n]; n++){
					ep0_buf[2+n*2] = s[n];
					ep0_buf[3+n*2] = 0;
				}
				ep0_buf[0] = 2+n*2;
				ep0_buf[1] = 3;
				ep0_data(ep0_buf, 2+n*2, wlen);
				return;
			}
			break;
		}
		ep0_stall();                        /* device qualifier etc.: full speed only */
		return;
	case 0x08:                              /* GET_CONFIGURATION */
		ep0_buf[0] = configured;
		ep0_data(ep0_buf, 1, wlen);
		return;
	case 0x09:                              /* SET_CONFIGURATION */
		set_config(wval & 0xff);
		ep0_status_in();
		return;
	case 0x0A:                              /* GET_INTERFACE */
		ep0_buf[0] = 0;
		ep0_data(ep0_buf, 1, wlen);
		return;
	}
	ep0_stall();
}

/******************************************************************************/
/* Bulk data                                                                   */

static void kick(void)
{
	/* call with interrupts off, or from the USB interrupt */
	u32 t, n, pk;

	if(!configured || ep2_busy)
		return;
	t = tx_tail;
	n = (tx_head - t) & (TXN-1);
	if(n==0)
		return;
	if(n > 256)
		n = 256;
	if((n & 63)==0)
		n -= 1;                 /* never end on a full packet: no ZLP needed */
	pk = (n+63)/64;

	ep2_busy = 1;
	INEP(2)->DIEPTSIZ = PKTCNT(pk) | n;
	INEP(2)->DIEPCTL |= CNAK | EPENA;
	fifo_write(2, tx_ring, n, TXN-1, t);
	tx_tail = (t+n) & (TXN-1);
}

static void read_rx_fifo(u32 ep, u32 bcnt)
{
	u8 pkt[64];
	u32 i, w = 0;

	/* pop the whole packet first (full speed: at most 64 bytes) */
	for(i=0; i<bcnt; i++){
		if((i&3)==0)
			w = FIFO(0);
		if(i<64)
			pkt[i] = w >> ((i&3)*8);
	}
	if(bcnt > 64)
		bcnt = 64;

	if(ep==0){
		if(ep0_state==2)
			for(i=0; i<bcnt && i<sizeof(line_coding); i++)
				line_coding[i] = pkt[i];
		return;
	}
	if(ep!=2)
		return;

	/* U2: a link command is one whole packet starting 02 'S' 'L' */
	if(bcnt>=16 && pkt[0]==0x02 && pkt[1]=='S' && pkt[2]=='L'){
		if(pkt[3] == 'V' && bcnt == 64){    /* [REMOTE] viewer input: at once */
			rv_packet(pkt);
			return;
		}
		if(!cmd_pending){
			for(i=0; i<64; i++)
				cmd_buf[i] = (i<bcnt)? pkt[i] : 0;
			cmd_pending = 1;
		}
		return;
	}

	for(i=0; i<bcnt; i++){
		u32 h = rx_head;
		u32 nh = (h+1) & (RXN-1);
		if(nh == rx_tail)
			break;
		rx_ring[h] = pkt[i];
		rx_head = nh;
	}
}

/******************************************************************************/
/* Interrupt                                                                   */

static void bus_reset(void)
{
	int i;

	configured = 0;
	ep2_busy = 0;
	rx_armed = 0;
	ep0_state = 0;

	DEV->DCTL &= ~USB_OTG_DCTL_RWUSIG;
	flush_tx(0x10);
	for(i=0; i<3; i++){
		INEP(i)->DIEPINT  = 0xFB7F;
		INEP(i)->DIEPCTL &= ~STALL;
		OUTEP(i)->DOEPINT = 0xFB7F;
		OUTEP(i)->DOEPCTL &= ~STALL;
		if(i){
			INEP(i)->DIEPCTL  = (INEP(i)->DIEPCTL  & EPENA)? (EPDIS|SNAK) : 0;
			OUTEP(i)->DOEPCTL = (OUTEP(i)->DOEPCTL & EPENA)? (EPDIS|SNAK) : 0;
		}
	}
	DEV->DAINTMSK = 0x00010001;
	DEV->DOEPMSK  = USB_OTG_DOEPMSK_STUPM | USB_OTG_DOEPMSK_XFRCM;
	DEV->DIEPMSK  = USB_OTG_DIEPMSK_XFRCM;
	DEV->DCFG    &= ~USB_OTG_DCFG_DAD;
	OUTEP(0)->DOEPTSIZ = STUPCNT3 | PKTCNT(1) | 24;
}

static void usb_isr(void)
{
	u32 s = G->GINTSTS & G->GINTMSK;
	u32 d, v, ep;

	if(s & USB_OTG_GINTSTS_USBRST){
		G->GINTSTS = USB_OTG_GINTSTS_USBRST;
		bus_reset();
	}

	if(s & USB_OTG_GINTSTS_ENUMDNE){
		G->GINTSTS = USB_OTG_GINTSTS_ENUMDNE;
		INEP(0)->DIEPCTL &= ~USB_OTG_DIEPCTL_MPSIZ;        /* 64 bytes */
		DEV->DCTL |= USB_OTG_DCTL_CGINAK;
		G->GUSBCFG = (G->GUSBCFG & ~USB_OTG_GUSBCFG_TRDT) | (6u << USB_OTG_GUSBCFG_TRDT_Pos);
	}

	while(G->GINTSTS & USB_OTG_GINTSTS_RXFLVL){
		v = G->GRXSTSP;
		ep = v & USB_OTG_GRXSTSP_EPNUM;
		u32 bcnt = (v & USB_OTG_GRXSTSP_BCNT) >> USB_OTG_GRXSTSP_BCNT_Pos;
		u32 sts  = (v & USB_OTG_GRXSTSP_PKTSTS) >> USB_OTG_GRXSTSP_PKTSTS_Pos;
		if(sts==6 && bcnt==8){                      /* SETUP data */
			u32 w0 = FIFO(0);
			u32 w1 = FIFO(0);
			setup[0]=w0; setup[1]=w0>>8; setup[2]=w0>>16; setup[3]=w0>>24;
			setup[4]=w1; setup[5]=w1>>8; setup[6]=w1>>16; setup[7]=w1>>24;
		}else if(sts==2 && bcnt){                   /* OUT data */
			read_rx_fifo(ep, bcnt);
		}else if(bcnt){                             /* anything else: drain */
			read_rx_fifo(99, bcnt);
		}
	}

	if(s & USB_OTG_GINTSTS_OEPINT){
		d = (DEV->DAINT & DEV->DAINTMSK) >> 16;
		if(d & 1){
			v = OUTEP(0)->DOEPINT;
			OUTEP(0)->DOEPINT = v;
			if(v & USB_OTG_DOEPINT_STUP){
				ep0_state = 0;
				do_setup();
				if(!(OUTEP(0)->DOEPCTL & EPENA))
					OUTEP(0)->DOEPTSIZ = STUPCNT3 | PKTCNT(1) | 24;
			}else if((v & USB_OTG_DOEPINT_XFRC) && ep0_state==2){
				ep0_status_in();                    /* line coding received */
			}
		}
		if(d & 4){
			v = OUTEP(2)->DOEPINT;
			OUTEP(2)->DOEPINT = v;
			if(v & USB_OTG_DOEPINT_XFRC){
				rx_armed = 0;
				if(configured && rx_free() >= 64)
					rx_arm();                       /* else getc re-arms: NAK = flow control */
			}
		}
	}

	if(s & USB_OTG_GINTSTS_IEPINT){
		d = DEV->DAINT & DEV->DAINTMSK & 0xffff;
		if(d & 1){
			v = INEP(0)->DIEPINT;
			INEP(0)->DIEPINT = v;
			if((v & USB_OTG_DIEPINT_XFRC) && ep0_state==1){
				ep0_state = 0;
				ep0_out_arm();                      /* status stage OUT */
			}
		}
		if(d & 2){
			v = INEP(1)->DIEPINT;
			INEP(1)->DIEPINT = v;
		}
		if(d & 4){
			v = INEP(2)->DIEPINT;
			INEP(2)->DIEPINT = v;
			if(v & USB_OTG_DIEPINT_XFRC){
				ep2_busy = 0;
				kick();
			}
		}
	}

	if(s & USB_OTG_GINTSTS_USBSUSP)
		G->GINTSTS = USB_OTG_GINTSTS_USBSUSP;
}

/******************************************************************************/
/* API                                                                         */

static void usb_puts(const char *s)
{
	u32 pm = irq_off();
	u32 h = tx_head;

	if(link_busy){              /* U2: keep text out of a binary reply (checked with */
		irq_restore(pm);        /* interrupts off, so no thread switch between)      */
		while(*s++)
			dropped++;
		return;
	}

	while(*s){
		u32 nh = (h+1) & (TXN-1);
		if(nh == tx_tail)
			break;                  /* full: drop the rest */
		tx_ring[h] = *s++;
		h = nh;
	}
	tx_head = h;
	if(started)
		kick();
	irq_restore(pm);
}

static int usb_getc(void)
{
	int c;
	u32 t = rx_tail;

	if(t == rx_head)
		return -1;
	c = rx_ring[t];
	rx_tail = (t+1) & (RXN-1);

	if(!rx_armed && configured && rx_free() >= 64){
		u32 pm = irq_off();
		if(!rx_armed && configured)
			rx_arm();
		irq_restore(pm);
	}
	return c;
}

/******************************************************************************/
/* U2: file link worker (a thread; may block)                                  */

typedef FRESULT (*f_open_t)(FIL *, const TCHAR *, BYTE);
typedef FRESULT (*f_read_t)(FIL *, void *, UINT, UINT *);
typedef FRESULT (*f_lseek_t)(FIL *, FSIZE_t);
typedef FRESULT (*f_close_t)(FIL *);
typedef FRESULT (*f_opendir_t)(DIR *, const TCHAR *);
typedef FRESULT (*f_readdir_t)(DIR *, FILINFO *);
typedef FRESULT (*f_closedir_t)(DIR *);
typedef void (*void_fn)(void);
typedef osThreadId_t (*thnew_t)(osThreadFunc_t, void *, const osThreadAttr_t *);
typedef osStatus_t (*delay_t)(uint32_t);
typedef u32 (*u32_fn)(void);

#define SVC(i, t)   ((t)svc[i])
#define LOCK()      SVC(USB_SVC_FS_LOCK, void_fn)()
#define UNLOCK()    SVC(USB_SVC_FS_UNLOCK, void_fn)()
#define TICK_MS     10              /* mcuapp's RTX runs at OS_TICK_FREQ 100 */
#define DELAY(t)    SVC(USB_SVC_OS_DELAY, delay_t)(t)    /* t in ticks of TICK_MS */

#define LINK_VERSION 1
#define CHUNK        4096           /* bytes read per fs_lock hold */
#define READ_MAX     0x100000       /* longest READ reply */

#define ST_OK        0              /* else a FatFS FRESULT, or: */
#define ST_TRUNC     0x80           /* LIST: buffer full, list cut short */
#define ST_BADREQ    0xFE

static u64 wstack[384] = {1};       /* 3 KB worker stack */
static u32 chunk[CHUNK/4] = {1};
static u32 crc_tab[256] = {1};
static u32 crc = 0;
static FIL rfil = {0};              /* READ keeps its file open between commands */
static char rpath[48] = {1};
static u8  rfil_open = 0;
static FILINFO finfo = {0};
static DIR dir = {0};
static u32 up_ms = 0;               /* about how long the worker has run (counts only its idle waits: a lower bound) */

static void crc_init(void)
{
	u32 i, k, c;
	for(i=0; i<256; i++){
		c = i;
		for(k=0; k<8; k++)
			c = (c>>1) ^ (0xEDB88320 & (0u - (c&1)));
		crc_tab[i] = c;
	}
}

static u32 crc_upd(u32 c, const u8 *p, u32 n)
{
	while(n--)
		c = crc_tab[(c ^ *p++) & 0xff] ^ (c>>8);
	return c;
}

static int tx_write(const u8 *p, u32 n)
{
	/* blocking copy into the TX ring; interrupts off for at most 256 bytes */
	u32 idle = 0;

	while(n){
		u32 pm = irq_off();
		u32 h = tx_head;
		u32 free = (tx_tail - h - 1) & (TXN-1);
		u32 m = (n < free)? n : free;
		if(m > 256)
			m = 256;
		for(u32 i=0; i<m; i++)
			tx_ring[(h+i) & (TXN-1)] = p[i];
		tx_head = (h+m) & (TXN-1);
		kick();
		irq_restore(pm);

		p += m;
		n -= m;
		if(m){
			idle = 0;
		}else{
			if(!configured || ++idle > 2000/TICK_MS)
				return -1;          /* PC gone or not reading for 2 s */
			DELAY(1);
		}
	}
	return 0;
}

static int reply_begin(u8 cmd, u8 tag, u8 status, u32 len)
{
	u8 h[12] = { 'S','L','R','1', cmd, tag, status, 0,
	             (u8)len, (u8)(len>>8), (u8)(len>>16), (u8)(len>>24) };
	link_busy = 1;
	crc = 0xffffffff;
	return tx_write(h, 12);
}

static int reply_data(const void *p, u32 n)
{
	crc = crc_upd(crc, (const u8 *)p, n);
	return tx_write((const u8 *)p, n);
}

static void reply_end(u8 status)
{
	u32 c = ~crc;
	u8 t[8] = { (u8)c, (u8)(c>>8), (u8)(c>>16), (u8)(c>>24), 'E', status, 0, 0 };
	tx_write(t, 8);
	link_busy = 0;

	if(dropped){
		char s[48] = "\r\n[usb: ";
		char d[12];
		u32 v = dropped, i = 8, k = 0;
		dropped = 0;
		do { d[k++] = '0' + v%10; v /= 10; } while(v);
		while(k)
			s[i++] = d[--k];
		const char *e = " log bytes dropped]\r\n";
		while(*e && i < sizeof(s)-1)
			s[i++] = *e++;
		s[i] = 0;
		usb_puts(s);
	}
}

static void put32(u8 *p, u32 v)
{
	p[0] = v; p[1] = v>>8; p[2] = v>>16; p[3] = v>>24;
}

static void rfil_close(void)
{
	if(rfil_open){
		LOCK();
		SVC(USB_SVC_F_CLOSE, f_close_t)(&rfil);
		UNLOCK();
		rfil_open = 0;
	}
}

static int same_path(const char *a, const char *b)
{
	while(*a && *a == *b){ a++; b++; }
	return *a == *b;
}

static void cmd_read(u8 tag, const char *path, u32 off, u32 len)
{
	FRESULT r = FR_OK;
	u32 size, done, i;

	if(!rfil_open || !same_path(path, rpath)){
		rfil_close();
		LOCK();
		r = SVC(USB_SVC_F_OPEN, f_open_t)(&rfil, path, FA_READ);
		UNLOCK();
		if(r){
			reply_begin('R', tag, r, 0);
			reply_end(r);
			return;
		}
		for(i=0; i<sizeof(rpath)-1 && path[i]; i++)
			rpath[i] = path[i];
		rpath[i] = 0;
		rfil_open = 1;
	}

	size = f_size(&rfil);
	if(off >= size)
		len = 0;
	else if(len > size-off)
		len = size-off;
	if(len > READ_MAX)
		len = READ_MAX;

	if(reply_begin('R', tag, ST_OK, len))
		goto abort;
	for(done=0; done<len; ){
		u32 n = len-done;
		UINT got = 0;
		if(n > CHUNK)
			n = CHUNK;
		if(r==FR_OK){
			LOCK();
			r = SVC(USB_SVC_F_LSEEK, f_lseek_t)(&rfil, off+done);
			if(r==FR_OK)
				r = SVC(USB_SVC_F_READ, f_read_t)(&rfil, chunk, n, &got);
			UNLOCK();
			if(r==FR_OK && got!=n)
				r = FR_INT_ERR;
		}
		if(r!=FR_OK){
			/* keep the promised length: zeros, and the trailer says why */
			for(i=0; i<CHUNK/4; i++)
				chunk[i] = 0;
		}
		if(reply_data(chunk, n))
			goto abort;
		done += n;
		DELAY(1);                   /* let the disk task have the lock */
	}
	reply_end(r);
	if(r)
		rfil_close();
	return;

abort:
	link_busy = 0;
	rfil_close();
}

static void cmd_list(u8 tag, const char *path)
{
	u8 *b = (u8 *)chunk;
	u32 n = 0;
	u8 st = ST_OK;
	FRESULT r;

	LOCK();
	r = SVC(USB_SVC_F_OPENDIR, f_opendir_t)(&dir, path);
	UNLOCK();
	if(r){
		reply_begin('L', tag, r, 0);
		reply_end(r);
		return;
	}
	for(;;){
		LOCK();
		r = SVC(USB_SVC_F_READDIR, f_readdir_t)(&dir, &finfo);
		UNLOCK();
		if(r || finfo.fname[0]==0)
			break;
		u32 k = 0;
		while(finfo.fname[k] && k < 255)
			k++;
		if(n + 6 + k > CHUNK){
			st = ST_TRUNC;
			break;
		}
		put32(b+n, (u32)finfo.fsize);
		b[n+4] = finfo.fattrib;
		b[n+5] = k;
		for(u32 j=0; j<k; j++)
			b[n+6+j] = finfo.fname[j];
		n += 6 + k;
	}
	LOCK();
	SVC(USB_SVC_F_CLOSEDIR, f_closedir_t)(&dir);
	UNLOCK();
	if(r)
		st = r;

	if(reply_begin('L', tag, st, n) || reply_data(b, n)){
		link_busy = 0;
		return;
	}
	reply_end(st);
}

/******************************************************************************/
/* [HDC] Hard disk controller (FPGA/HARD-DISK-PLAN.md)                         */
/*                                                                            */
/* At start the worker maps /SAROO/DISK.VHD: every cluster must follow the    */
/* last (exFAT "no FAT chain" files pass at once; others are walked), so an   */
/* image sector is just first + lba. Then HD_SECT tells the Saturn the fast   */
/* path is there. A Saturn command (ST_STAT bit 3) comes to hd_do() through   */
/* sirq_task: up to 16 sectors between the card and the FPGA's 8 KB buffer,   */
/* 8 at a time through 4 KB of AXI SRAM (the SD DMA can't reach this module's */
/* SRAM), fs_lock held per 8 sectors so CD audio keeps playing. No FatFS      */
/* calls per command; after a raw write the FatFS sector window is dropped if */
/* it held one of the written sectors (FF_FS_TINY: file data passes through   */
/* it too).                                                                   */

#define FREG(o)     (*(volatile u16 *)(0x60000000 + (o)))
#define HD_ID       FREG(0x40)
#define HD_LBA_H    FREG(0x44)
#define HD_LBA_L    FREG(0x46)
#define HD_COUNT    FREG(0x48)
#define HD_CMD      FREG(0x4A)
#define HD_STAT     FREG(0x4C)
#define HD_SECT_H   FREG(0x50)
#define HD_SECT_L   FREG(0x52)
#define HD_BUF      ((volatile u32 *)0x60800000)
#define HD_AXI      ((u32 *)0x24001000)     /* free: sdbuf is 0x24000000-0FFF, the sector buffers start at 0x24002000 */
#define HD_MAX      16                      /* sectors per command (the 8 KB buffer) */
#define HD_HALF     8                       /* os137: sectors per half (cmd 5: 7 + its trailer) */
#define HD_PART     8                       /* sectors per card access (4 KB) */

#define HD_R_OK     0
#define HD_R_BAD    1                       /* bad command, count or range */
#define HD_R_IO     2                       /* SD error */
#define HD_R_NOMAP  3                       /* no mapped DISK.VHD */

typedef int (*sdio_t)(u32, int, u8 *);

static u32 hd_first = 0;                    /* card sector of image sector 0 */
static u32 hd_sect = 0;                     /* image sectors; 0 = not mapped */
static FIL hfil = {0};

static void log_num(const char *a, u32 v, int hex, const char *b)
{
	char s[16];
	int k = 0;
	usb_puts(a);
	if(hex){
		for(int i=28; i>=0; i-=4)
			s[k++] = "0123456789ABCDEF"[(v>>i)&15];
	}else{
		char d[12];
		int n = 0;
		do { d[n++] = '0' + v%10; v /= 10; } while(v);
		while(n)
			s[k++] = d[--n];
	}
	s[k] = 0;
	usb_puts(s);
	usb_puts(b);
}

static void hd_map(void)
{
	FATFS *fs;
	FRESULT r;
	u32 size, bcs, ncl, sclust, k;
	int ok;

	if(HD_ID != 0x4844)
		return;                             /* not this FPGA: nothing to offer */
	HD_SECT_H = 0;
	HD_SECT_L = 0;

	LOCK();
	r = SVC(USB_SVC_F_OPEN, f_open_t)(&hfil, "/SAROO/DISK.VHD", FA_READ);
	if(r){
		UNLOCK();
		log_num("[hd] no /SAROO/DISK.VHD (", r, 0, "): disk calls stay on the CD channel\r\n");
		return;
	}
	fs = hfil.obj.fs;
	size = (f_size(&hfil) > 0xffffffffu)? 0 : (u32)f_size(&hfil);
	bcs = (u32)fs->csize * 512;
	sclust = hfil.obj.sclust;
	ncl = (size + bcs - 1) / bcs;
	ok = (size >= 512 && sclust >= 2);
	for(k=1; ok && k<ncl; k++){
		/* one byte into cluster k: f_lseek follows the chain from where it is */
		r = SVC(USB_SVC_F_LSEEK, f_lseek_t)(&hfil, k*bcs + 1);
		if(r || hfil.clust != sclust + k)
			ok = 0;
		if((k & 255) == 0){                 /* let the CD and disk tasks in */
			UNLOCK();
			LOCK();
		}
	}
	hd_first = fs->database + (sclust - 2) * fs->csize;
	SVC(USB_SVC_F_CLOSE, f_close_t)(&hfil);
	UNLOCK();

	if(!ok){
		log_num("[hd] DISK.VHD is in pieces on the card (at cluster ", k-1, 0,
		        "): disk calls stay on the CD channel; copy it to a card with room in one piece\r\n");
		return;
	}
	hd_sect = size / 512;
	HD_SECT_H = hd_sect >> 16;
	HD_SECT_L = hd_sect;
	log_num("[hd] DISK.VHD mapped: ", hd_sect, 0, " sectors");
	log_num(" from card sector ", hd_first, 1, "\r\n");
}

/* [HDC] os130: end-to-end check. A tagged command (seq != 0) of up to 15
 * sectors has a trailer in the buffer's last sector (offset 0x1E00), four
 * big-endian words as the Saturn reads them: magic "HDT1", LBA,
 * seq<<16 | cmd<<8 | count, and the sum of the data words (as the Saturn
 * sees them, i.e. byte-swapped here). Writes: the Saturn's trailer must match
 * the command and the data before anything reaches the card (else result 4).
 * Reads: written after the data, the Saturn checks it. Untagged commands
 * (HDTest's old-protocol test) work as in os128. */
#define HD_TRL       (HD_BUF + 0x1E00/4)
#define HD_MAGIC     0x48445431u
#define HD_R_CHECK   4                      /* write trailer or sum didn't match */

static u32 hd_rejects = 0;                  /* writes refused by the check (logged by the worker) */

/* [HDC] os131: the card side checked too. HDTest 1.2 saw one read in 6000
 * come back wrong with a good trailer and sum: the data was already wrong in
 * the 4 KB AXI buffer, i.e. an SD read that said OK without the data landing
 * (the os128 fault: the previous command's sector). So before every read the
 * buffer is filled with a pattern that changes per call; a sector still
 * holding it afterwards is read again (counted). After every write the
 * sectors are read back into a poisoned buffer and compared with the FPGA
 * buffer's copy; a mismatch writes again (counted). Up to 3 tries each. */
static u32 hd_sd_stale = 0, hd_wr_bad = 0, hd_pz = 0x2545F491u;

static u32 pz_word(u32 i) { return (hd_pz + i * 0x9E3779B1u) ^ 0xA5C35AFEu; }

static void pz_fill(u32 *a, u32 n)
{
	u32 i;
	hd_pz = hd_pz * 1664525u + 1013904223u;
	for(i=0; i<n*128; i++)
		a[i] = pz_word(i);
}

/* 1 if any sector still holds 4 or more pattern words */
static int pz_left(const u32 *a, u32 n)
{
	u32 k, i, c;
	for(k=0; k<n; k++){
		for(c=0, i=k*128; i<k*128+128; i++)
			if(a[i] == pz_word(i))
				c++;
		if(c >= 4)
			return 1;
	}
	return 0;
}

/* [HDC] os136: where a read's time goes, in 400 MHz CPU cycles (the
 * Cortex-M7 cycle counter): card reads, the pattern fill + check, and the
 * copy into the FPGA buffer (with the sum). Command 4 reports the last
 * read's figures (SAROO-HDTest 1.8). */
#define DWT_DEMCR    (*(volatile u32 *)0xE000EDFCu)
#define DWT_CTRL     (*(volatile u32 *)0xE0001000u)
#define DWT_CYCCNT   (*(volatile u32 *)0xE0001004u)
static u32 tm_sd, tm_pz, tm_fmc, tm_all, tm_n;
/* os143: the whole read command: hd_do's entry to the register reads done
 * (pre), the wait for fs_lock (lock, inside sd's time before), the trailer
 * + result written (post), entry to exit (do) */
static u32 tm_pre, tm_lock, tm_post, tm_do;
/* os140: the last write's steps: the trailer check (sum over the FPGA
 * buffer), the copy out of the FPGA buffer, the card write, the read-back
 * (sd_read_checked), the compare (against the FPGA buffer again) */
static u32 tw_n, tw_all, tw_chk, tw_cp, tw_wr, tw_rb, tw_cmp;
/* os141: a checked write is copied out of the FPGA buffer once, while its
 * sum is checked, into this staging copy (module RAM, D2 SRAM: fast, but
 * the SD card's DMA can't reach it, so each part still goes through HD_AXI);
 * the card writes and the read-back compares use it, not the FPGA buffer. */
static u32 hd_stage[(HD_MAX-1)*128];

static inline u32 cyc(void)
{
	if((DWT_CTRL & 1) == 0){
		DWT_DEMCR |= 1u << 24;              /* TRCENA */
		DWT_CTRL |= 1;                      /* CYCCNTENA */
	}
	return DWT_CYCCNT;
}

static int sd_read_checked(u32 s, u32 n, u32 *a)
{
	int t, r = -1;
	u32 c0;
	for(t=0; t<3; t++){
		c0 = cyc();
		pz_fill(a, n);
		tm_pz += cyc() - c0;
		c0 = cyc();
		LOCK();
		tm_lock += cyc() - c0;
		c0 = cyc();
		r = SVC(USB_SVC_SD_READ, sdio_t)(s, n, (u8 *)a);
		UNLOCK();
		tm_sd += cyc() - c0;
		if(r)
			continue;
		c0 = cyc();
		r = pz_left(a, n);
		tm_pz += cyc() - c0;
		if(!r)
			return 0;
		hd_sd_stale++;
		r = -1;
	}
	return r;
}

/* a holds the data (a copy of f); written, read back, compared with f. os141:
 * f is the staging copy in the module's RAM for checked writes (fast), the
 * FPGA buffer only for the old untagged protocol. */
static int sd_write_verified(u32 s, u32 n, u32 *a, const volatile u32 *f)
{
	FATFS *fs = (FATFS *)svc[USB_SVC_FATFS];
	int t, r = -1;
	u32 i;
	u32 c0;
	for(t=0; t<3; t++){
		c0 = cyc();
		for(i=0; i<n*128; i++)
			a[i] = f[i];
		tw_cp += cyc() - c0;
		c0 = cyc();
		LOCK();
		r = SVC(USB_SVC_SD_WRITE, sdio_t)(s, n, (u8 *)a);
		if(fs->winsect >= s && fs->winsect < s + n)
			fs->winsect = (LBA_t)0 - 1;
		UNLOCK();
		tw_wr += cyc() - c0;
		if(r)
			continue;
		c0 = cyc();
		r = sd_read_checked(s, n, a);
		tw_rb += cyc() - c0;
		if(r == 0){
			c0 = cyc();
			for(i=0; i<n*128; i++)
				if(a[i] != f[i])
					break;
			tw_cmp += cyc() - c0;
			if(i == n*128)
				return 0;
		}
		hd_wr_bad++;
		r = -1;
	}
	return r;
}

/* [HDC] os132: HDTest 1.3 saw a command time out (-4) on both protocols:
 * one FMC register access that went wrong (the os127 FPGA_CHECK kind). So
 * the registers are read until two reads agree, and the result is read back
 * and written again until it shows (busy clear, this tag and result). An
 * interrupt with no command pending (busy clear: a resend that was already
 * done) is ignored. Counted: register re-reads, result rewrites, ignored. */
static u32 hd_fmc_reread = 0, hd_fmc_rewrite = 0, hd_spurious = 0;

static u32 reg_stable(volatile u16 *r)
{
	u32 a = *r, b, k;
	for(k=0; k<6; k++){
		b = *r;
		if(a == b)
			return a;
		hd_fmc_reread++;
		a = b;
	}
	return a;
}

/* [HDC] os135: diagnostic command 3 (SAROO-HDTest 1.7). The STM32 reads
 * FPGA registers that never change HD_DIAG_N times each and counts the
 * reads that come back different: ID 0x5253, version 0x1206, HD_ID 0x4844,
 * and ST_CTRL (only the STM32 writes it; os127's FPGA_CHECK saw it misread)
 * against its first read. Results in the buffer as big-endian words (as the
 * Saturn reads them): "DIAG", N, then per register: bad count, first bad
 * value (0xFFFFFFFF if none), expected value. Takes well under the Saturn's
 * 0.4 s resend time. */
#define HD_DIAG_N    200000u

static void hd_diag(void)
{
	static const u16 off[4] = { 0x00, 0x02, 0x40, 0x04 };
	u32 want[4] = { 0x5253, 0x1206, 0x4844, 0 };
	u32 r, i, v, bad, first;

	want[3] = FREG(0x04);
	HD_BUF[0] = __builtin_bswap32(0x44494147u);     /* "DIAG" */
	HD_BUF[1] = __builtin_bswap32(HD_DIAG_N);
	for(r=0; r<4; r++){
		bad = 0;
		first = 0xFFFFFFFFu;
		for(i=0; i<HD_DIAG_N; i++){
			v = FREG(off[r]);
			if(v != want[r]){
				if(bad == 0)
					first = v;
				bad++;
			}
		}
		HD_BUF[2 + r*3] = __builtin_bswap32(bad);
		HD_BUF[3 + r*3] = __builtin_bswap32(first);
		HD_BUF[4 + r*3] = __builtin_bswap32(want[r]);
	}
}

/* [REMOTE] R1 (os147): the remote desktop link through the buffer's halves.
 * Command 7, LINK SEND: LBA bytes (at most 3.5 KB) in the half, trailer in the
 * half's last sector ("HDT1", the length, seq<<16 | 7<<8 | 1, the sum of the
 * words). They go to the PC as one 'SLR1' reply, command 'V', tag = seq, then
 * the CRC32 and 'E', written straight into the TX ring here: never waiting,
 * so the result is BUSY when there's no room yet (the Saturn tries again
 * later) or NOPC when no viewer has said hello. Command 8, LINK POLL: the
 * viewer's input since the last poll into the half: "RIN1", seq<<16 | 8<<8 | 1,
 * flags (1 viewer there, 2 pointer given), x<<16 | y, buttons (JO_KEY_ bits),
 * command, its argument, the number of typed keys, 16 key bytes, and the
 * counts of packets sent and refused for room. */
#define HD_R_BUSY   5
#define HD_R_NOPC   6
#define LINK_MAX    ((HD_HALF-1)*512)
static u32 rv_sent = 0, rv_full = 0;

static u32 link_send(volatile u32 *hb, volatile u32 *ht, u32 len, u32 seq)
{
	u32 i, k, w, nw = (len + 3) / 4, sum = 0, h, c = 0xffffffff, pm;
	u8 hd[12] = { 'S','L','R','1','V', (u8)seq, 0, 0, (u8)len, (u8)(len>>8), 0, 0 }, t[8];

	if(len == 0 || len > LINK_MAX || __builtin_bswap32(ht[0]) != HD_MAGIC || __builtin_bswap32(ht[1]) != len
	   || __builtin_bswap32(ht[2]) != ((seq<<16) | (7u<<8) | 1u))
		return HD_R_BAD;
	if(!rv_on || !configured)
		return HD_R_NOPC;
	if(link_busy)                           /* a file reply is on its way */
		return HD_R_BUSY;
	if(((tx_tail - tx_head - 1) & (TXN-1)) < 12 + len + 8){
		rv_full++;
		return HD_R_BUSY;
	}
	link_busy = 1;                          /* printk text held back: nothing else moves tx_head */
	h = tx_head;
	for(i=0; i<12; i++){
		tx_ring[h] = hd[i];
		h = (h+1) & (TXN-1);
	}
	for(i=0; i<nw; i++){                    /* the bytes as the Saturn wrote them */
		w = hb[i];
		sum += __builtin_bswap32(w);
		for(k=0; k<4 && i*4+k < len; k++){
			u8 b = (u8)(w >> (8*k));
			tx_ring[h] = b;
			h = (h+1) & (TXN-1);
			c = crc_tab[(c ^ b) & 0xff] ^ (c >> 8);
		}
	}
	if(sum != __builtin_bswap32(ht[3])){    /* not published: tx_head never moved */
		link_busy = 0;
		hd_rejects++;
		return HD_R_CHECK;
	}
	c = ~c;
	t[0] = (u8)c; t[1] = (u8)(c>>8); t[2] = (u8)(c>>16); t[3] = (u8)(c>>24);
	t[4] = 'E'; t[5] = 0; t[6] = 0; t[7] = 0;
	for(i=0; i<8; i++){
		tx_ring[h] = t[i];
		h = (h+1) & (TXN-1);
	}
	pm = irq_off();
	tx_head = h;
	kick();
	irq_restore(pm);
	link_busy = 0;
	rv_sent++;
	return HD_R_OK;
}

static u32 link_poll(volatile u32 *hb, u32 seq)
{
	u32 i, n = 0, kw[4] = { 0, 0, 0, 0 }, pm, on, pt, x, y, b, cm, ar;

	pm = irq_off();
	on = rv_on && configured;
	pt = rv_pt;
	x = rv_x;
	y = rv_y;
	b = rv_btn;
	cm = rv_cmd;
	ar = rv_arg;
	rv_pt = 0;
	rv_cmd = 0;
	while(rv_kt != rv_kh && n < RV_KEYS){
		kw[n/4] |= (u32)rv_key[rv_kt] << (24 - 8*(n%4));
		rv_kt = (rv_kt + 1) & (RV_KEYS-1);
		n++;
	}
	irq_restore(pm);
	hb[0] = __builtin_bswap32(0x52494E31u);     /* "RIN1" */
	hb[1] = __builtin_bswap32((seq<<16) | (8u<<8) | 1u);
	hb[2] = __builtin_bswap32(on | (pt << 1));
	hb[3] = __builtin_bswap32((x << 16) | y);
	hb[4] = __builtin_bswap32(b);
	hb[5] = __builtin_bswap32(cm);
	hb[6] = __builtin_bswap32(ar);
	hb[7] = __builtin_bswap32(n);
	for(i=0; i<4; i++)
		hb[8+i] = __builtin_bswap32(kw[i]);
	hb[12] = __builtin_bswap32(rv_sent);
	hb[13] = __builtin_bswap32(rv_full);
	return HD_R_OK;
}

static void hd_do(void)
{
	u32 lba, cnt, cmd, seq, c16, k, c0, c_all = 0, c_in = cyc();
	u32 res = HD_R_OK, done, n, i, s, sum = 0;
	u32 *a = HD_AXI;
	volatile u32 *hb = HD_BUF, *ht = HD_TRL;   /* os137: buffer + trailer (half for cmd 5) */
	int trl;

	if((reg_stable(&HD_STAT) & 0x8000) == 0){   /* nothing pending */
		hd_spurious++;
		return;
	}
	lba = (reg_stable(&HD_LBA_H) << 16) | reg_stable(&HD_LBA_L);
	cnt = reg_stable(&HD_COUNT);
	c16 = reg_stable(&HD_CMD);
	cmd = c16 & 0xff;
	seq = (c16 >> 12) & 15;                 /* the Saturn's tag, echoed in the result (os129) */
	trl = (seq != 0);

	if(cmd == 3 || cmd == 4){               /* os135: diagnostic; os136: 4 = last read's timing */
		if(cmd == 3)
			hd_diag();
		else{
			HD_BUF[0] = __builtin_bswap32(0x54494D45u);   /* "TIME" */
			HD_BUF[1] = __builtin_bswap32(tm_n);
			HD_BUF[2] = __builtin_bswap32(tm_all);
			HD_BUF[3] = __builtin_bswap32(tm_sd);
			HD_BUF[4] = __builtin_bswap32(tm_pz);
			HD_BUF[5] = __builtin_bswap32(tm_fmc);
			HD_BUF[6] = __builtin_bswap32(400000000u);   /* cycles per second */
			HD_BUF[7] = __builtin_bswap32(tw_n);         /* os140: the last write */
			HD_BUF[8] = __builtin_bswap32(tw_all);
			HD_BUF[9] = __builtin_bswap32(tw_chk);
			HD_BUF[10] = __builtin_bswap32(tw_cp);
			HD_BUF[11] = __builtin_bswap32(tw_wr);
			HD_BUF[12] = __builtin_bswap32(tw_rb);
			HD_BUF[13] = __builtin_bswap32(tw_cmp);
			HD_BUF[14] = __builtin_bswap32(tm_pre);       /* os143: the last read, whole */
			HD_BUF[15] = __builtin_bswap32(tm_lock);
			HD_BUF[16] = __builtin_bswap32(tm_post);
			HD_BUF[17] = __builtin_bswap32(tm_do);
		}
		for(k=0; k<6; k++){
			HD_STAT = seq << 4;
			if((reg_stable(&HD_STAT) & 0x80ff) == (seq << 4))
				break;
			hd_fmc_rewrite++;
		}
		return;
	}

	/* os137: command 5 reads into half (CMD bits 11-8) of the buffer, up to 7
	 * sectors, with its trailer in the half's last sector (0x0E00 / 0x1E00), so
	 * the Saturn can copy one half out while the other fills (overlapped reads;
	 * the buffer is true dual-port RAM). os141: command 6 writes from a half the
	 * same way, so the Saturn fills one half while the other is written. */
	if(cmd == 5 || cmd == 6 || cmd == 7 || cmd == 8){
		hb = HD_BUF + ((c16 >> 8) & 1) * (HD_HALF*128);
		ht = hb + (HD_HALF-1)*128;
	}
	if(cmd == 7 || cmd == 8){               /* [REMOTE] R1: needs no DISK.VHD */
		res = trl ? (cmd == 7 ? link_send(hb, ht, lba, seq) : link_poll(hb, seq)) : HD_R_BAD;
		for(k=0; k<6; k++){
			HD_STAT = (seq << 4) | res;
			if((reg_stable(&HD_STAT) & 0x80ff) == ((seq << 4) | res))
				break;
			hd_fmc_rewrite++;
		}
		return;
	}
	if(hd_sect == 0)                       /* also before start(): svc not set yet */
		res = HD_R_NOMAP;
	else if((cmd != 1 && cmd != 2 && cmd != 5 && cmd != 6) || cnt == 0
	        || cnt > ((cmd == 5 || cmd == 6) ? HD_HALF-1 : trl ? HD_MAX-1 : HD_MAX)
	        || ((cmd == 5 || cmd == 6) && !trl) || lba >= hd_sect || cnt > hd_sect - lba)
		res = HD_R_BAD;
	else if((cmd == 2 || cmd == 6) && trl){
		/* check the whole write before any of it reaches the card */
		tw_cp = tw_wr = tw_rb = tw_cmp = 0;     /* os140 timing */
		tw_n = cnt;
		c_all = cyc();
		for(i=0; i<cnt*128; i++){           /* os141: checked and copied in one pass */
			u32 w = hb[i];
			hd_stage[i] = w;
			sum += __builtin_bswap32(w);
		}
		if(__builtin_bswap32(ht[0]) != HD_MAGIC || __builtin_bswap32(ht[1]) != lba
		   || __builtin_bswap32(ht[2]) != ((seq<<16) | (cmd<<8) | cnt) || __builtin_bswap32(ht[3]) != sum){
			res = HD_R_CHECK;
			hd_rejects++;
		}
		tw_chk = cyc() - c_all;
		sum = 0;
	}
	if((cmd == 1 || cmd == 5) && res == HD_R_OK){         /* os136 timing */
		tm_sd = tm_pz = tm_fmc = tm_lock = 0;
		tm_n = cnt;
		c_all = cyc();
		tm_pre = c_all - c_in;
	}
	if(res == HD_R_OK) for(done=0; done<cnt; done+=n){
		volatile u32 *f = hb + done*128;
		n = cnt - done;
		if(n > HD_PART)
			n = HD_PART;
		s = hd_first + lba + done;
		if(cmd == 1 || cmd == 5){
			if(sd_read_checked(s, n, a)){
				res = HD_R_IO;
				break;
			}
			c0 = cyc();
			for(i=0; i<n*128; i++){
				u32 w = a[i];
				f[i] = w;
				sum += __builtin_bswap32(w);
			}
			tm_fmc += cyc() - c0;
		}else{
			if(sd_write_verified(s, n, a, trl ? (const volatile u32 *)(hd_stage + done*128) : f)){
				res = HD_R_IO;
				break;
			}
		}
	}
	if((cmd == 1 || cmd == 5) && trl && res == HD_R_OK){
		ht[0] = __builtin_bswap32(HD_MAGIC);
		ht[1] = __builtin_bswap32(lba);
		ht[2] = __builtin_bswap32((seq<<16) | (cmd<<8) | cnt);
		ht[3] = __builtin_bswap32(sum);
		ht[4] = __builtin_bswap32((hd_wr_bad << 16) | (hd_sd_stale & 0xffff));  /* os131: the card-side counts */
		ht[5] = __builtin_bswap32((hd_fmc_rewrite << 24) | ((hd_spurious & 0xff) << 16) | (hd_fmc_reread & 0xffff));  /* os132 */
		tm_all = cyc() - c_all;
	}
	if((cmd == 2 || cmd == 6) && trl)
		tw_all = cyc() - c_all;
	for(k=0; k<6; k++){                     /* the result + the tag; clears busy */
		HD_STAT = (seq << 4) | res;
		if((reg_stable(&HD_STAT) & 0x80ff) == ((seq << 4) | res))
			break;
		hd_fmc_rewrite++;
	}
	if((cmd == 1 || cmd == 5) && trl && res == HD_R_OK){
		tm_do = cyc() - c_in;
		tm_post = tm_do - tm_pre - tm_all;
	}
}

/* [FPGA_CHECK] (os127, a test; moved here from mcuapp's led_task). Every 2 s:
 * if ST_CTRL doesn't read the SDRAM lock bit (set at start-up) or the ID isn't
 * "SR", log what came instead: CTRL, ID, CTRL again, VER. */
static u32 chk_on = 2, chk_bad = 0;

static void fpga_check(void)
{
	u16 c, id, c2, ver;

	if(chk_on == 2)
		chk_on = (FREG(0x04) & 0x8000)? 1 : 0;     /* this mcuapp sets the lock before start() */
	if(chk_on == 0)
		return;
	c  = FREG(0x04);
	id = FREG(0x00);
	if((c & 0x8000) && id == 0x5253)
		return;
	c2  = FREG(0x04);
	ver = FREG(0x02);
	chk_bad++;
	log_num("FPGACHK ", chk_bad, 0, "");
	log_num(" ", c, 1, "");
	log_num(" ", id, 1, "");
	log_num(" ", c2, 1, "");
	log_num(" ", ver, 1, "\r\n");
}

/******************************************************************************/

static void link_worker(void *arg)
{
	u8 c[64];
	u32 i, idle = 0, tick = 0;
	(void)arg;

	crc_init();
	hd_map();                                       /* [HDC] */
	for(;;){
		if(++tick >= 2000/TICK_MS){                 /* [FPGA_CHECK] every 2 s */
			static u32 rej_logged = 0;
			tick = 0;
			fpga_check();
			if(hd_rejects != rej_logged){           /* [HDC] os130 */
				rej_logged = hd_rejects;
				log_num("[hd] writes refused by the check: ", rej_logged, 0, "\r\n");
			}
			{                                       /* [HDC] os131 */
				static u32 st_logged = 0, wb_logged = 0, fm_logged = 0;
				u32 fm = hd_fmc_reread + hd_fmc_rewrite + hd_spurious;
				if(hd_sd_stale != st_logged || hd_wr_bad != wb_logged || fm != fm_logged){
					st_logged = hd_sd_stale;
					wb_logged = hd_wr_bad;
					fm_logged = fm;
					log_num("[hd] card reads that didn't land: ", st_logged, 0, "");
					log_num(", writes that didn't verify: ", wb_logged, 0, "");
					log_num("; FPGA register re-reads: ", hd_fmc_reread, 0, "");
					log_num(", result rewrites: ", hd_fmc_rewrite, 0, "");
					log_num(", interrupts with nothing pending: ", hd_spurious, 0, "\r\n");
				}
			}
		}
		if(!cmd_pending){
			DELAY(1);                  /* one tick: 10 ms */
			up_ms += TICK_MS;
			if(++idle == 2000/TICK_MS) /* 2 s quiet: let READ's file go */
				rfil_close();
			continue;
		}
		idle = 0;
		for(i=0; i<64; i++)
			c[i] = cmd_buf[i];
		cmd_pending = 0;
		c[63] = 0;

		u8 cmd = c[3], tag = c[4];
		u32 off = c[8]  | (c[9]<<8)  | (c[10]<<16) | ((u32)c[11]<<24);
		u32 len = c[12] | (c[13]<<8) | (c[14]<<16) | ((u32)c[15]<<24);
		const char *path = (const char *)c + 16;

		switch(cmd){
		case 'P': {
			u8 p[16];
			put32(p,   USB_API_VERSION);
			put32(p+4, LINK_VERSION);
			put32(p+8, SVC(USB_SVC_BUILD_DATE, u32_fn)());
			put32(p+12, up_ms);
			if(reply_begin('P', tag, ST_OK, 16) || reply_data(p, 16)){
				link_busy = 0;
				break;
			}
			reply_end(ST_OK);
			break;
		}
		case 'S': {
			/* size by open (f_stat isn't linked in mcuapp) */
			u8 p[4];
			FRESULT r;
			rfil_close();
			LOCK();
			r = SVC(USB_SVC_F_OPEN, f_open_t)(&rfil, path, FA_READ);
			if(r==FR_OK){
				put32(p, (u32)f_size(&rfil));
				SVC(USB_SVC_F_CLOSE, f_close_t)(&rfil);
			}
			UNLOCK();
			if(reply_begin('S', tag, r, r? 0 : 4) || (!r && reply_data(p, 4))){
				link_busy = 0;
				break;
			}
			reply_end(r);
			break;
		}
		case 'L':
			cmd_list(tag, path);
			break;
		case 'R':
			cmd_read(tag, path, off, len);
			break;
		default:
			reply_begin(cmd, tag, ST_BADREQ, 0);
			reply_end(ST_BADREQ);
			break;
		}
	}
}

static void link_start(void)
{
	osThreadAttr_t a;
	u8 *p = (u8 *)&a;
	for(u32 i=0; i<sizeof(a); i++)
		p[i] = 0;
	a.name       = "usblink";
	a.stack_mem  = wstack;
	a.stack_size = sizeof(wstack);
	a.priority   = osPriorityBelowNormal;   /* CD, disk and Saturn command threads first */
	SVC(USB_SVC_OS_THREADNEW, thnew_t)(link_worker, 0, &a);
}

/******************************************************************************/

static void usb_start(void *const *s)
{
	u32 i;

	if(started)
		return;
	svc = s;

	/* Clocks. The bootloader already did these; repeat the harmless ones.
	 * PWR->CR3 (USB regulator) is left alone: it holds write-once bits. */
	RCC->CR |= RCC_CR_HSI48ON;
	while(!(RCC->CR & RCC_CR_HSI48RDY));
	RCC->D2CCIP2R = (RCC->D2CCIP2R & ~RCC_D2CCIP2R_USBSEL) | (3u << RCC_D2CCIP2R_USBSEL_Pos);   /* HSI48 */
	RCC->AHB1ENR |= RCC_AHB1ENR_USB2OTGFSEN;
	RCC->APB1HENR |= RCC_APB1HENR_CRSEN;
	(void)RCC->APB1HENR;

	/* CRS: trim HSI48 to the PC's start-of-frame (USB2 SOF = 3) */
	CRS->CR &= ~CRS_CR_CEN;
	CRS->CFGR = (CRS->CFGR & ~CRS_CFGR_SYNCSRC) | (3u << CRS_CFGR_SYNCSRC_Pos);
	CRS->CR |= CRS_CR_AUTOTRIMEN | CRS_CR_CEN;

	/* PA11/PA12: alternate function 10, very high speed */
	u32 pm = irq_off();
	GPIOA->MODER   = (GPIOA->MODER   & ~(0xFu<<22)) | (0xAu<<22);
	GPIOA->OSPEEDR |= (0xFu<<22);
	GPIOA->AFR[1]  = (GPIOA->AFR[1]  & ~(0xFFu<<12)) | (0xAAu<<12);
	irq_restore(pm);

	/* Core: embedded full-speed PHY, soft reset, transceiver on */
	NVIC_DisableIRQ(OTG_FS_IRQn);
	G->GAHBCFG &= ~USB_OTG_GAHBCFG_GINT;
	G->GUSBCFG |= USB_OTG_GUSBCFG_PHYSEL;
	while(!(G->GRSTCTL & USB_OTG_GRSTCTL_AHBIDL));
	G->GRSTCTL |= USB_OTG_GRSTCTL_CSRST;
	while(G->GRSTCTL & USB_OTG_GRSTCTL_CSRST);
	spin(10000);
	G->GCCFG |= USB_OTG_GCCFG_PWRDWN;

	/* Device mode */
	G->GUSBCFG = (G->GUSBCFG & ~(USB_OTG_GUSBCFG_FHMOD | USB_OTG_GUSBCFG_FDMOD)) | USB_OTG_GUSBCFG_FDMOD;
	for(i=0; i<5000000 && (G->GINTSTS & USB_OTG_GINTSTS_CMOD); i++);
	spin(1000000);              /* the core needs ~25 ms after a mode change (runs uncached: slow loop) */

	/* No VBUS on this board: sensing off, B-session valid forced */
	DEV->DCTL |= USB_OTG_DCTL_SDIS;                 /* stay disconnected until ready */
	G->GCCFG &= ~USB_OTG_GCCFG_VBDEN;
	G->GOTGCTL |= USB_OTG_GOTGCTL_BVALOEN | USB_OTG_GOTGCTL_BVALOVAL;
	PCGCCTL = 0;

	DEV->DCFG = (DEV->DCFG & ~USB_OTG_DCFG_DSPD) | 3u;   /* full speed, internal PHY */

	/* FIFOs (words): RX 128 | EP0 TX 64 | EP1 TX 16 | EP2 TX 128 = 336 of 1024 */
	G->GRXFSIZ = 128;
	G->DIEPTXF0_HNPTXFSIZ = (64u<<16) | 128;
	for(i=0; i<15; i++)
		G->DIEPTXF[i] = 0;
	G->DIEPTXF[0] = (16u<<16)  | 192;               /* EP1 */
	G->DIEPTXF[1] = (128u<<16) | 208;               /* EP2 */
	flush_tx(0x10);
	flush_rx();

	DEV->DIEPMSK = 0;
	DEV->DOEPMSK = 0;
	DEV->DAINTMSK = 0;
	for(i=0; i<9; i++){
		INEP(i)->DIEPCTL  = (INEP(i)->DIEPCTL  & EPENA)? (i? (EPDIS|SNAK) : SNAK) : 0;
		INEP(i)->DIEPTSIZ = 0;
		INEP(i)->DIEPINT  = 0xFB7F;
		OUTEP(i)->DOEPCTL  = (OUTEP(i)->DOEPCTL & EPENA)? (i? (EPDIS|SNAK) : SNAK) : 0;
		OUTEP(i)->DOEPTSIZ = 0;
		OUTEP(i)->DOEPINT  = 0xFB7F;
	}

	G->GINTMSK = 0;
	G->GINTSTS = 0xBFFFFFFF;
	G->GINTMSK = USB_OTG_GINTMSK_RXFLVLM | USB_OTG_GINTMSK_USBRST | USB_OTG_GINTMSK_ENUMDNEM |
	             USB_OTG_GINTMSK_IEPINT  | USB_OTG_GINTMSK_OEPINT | USB_OTG_GINTMSK_USBSUSPM;

	started = 1;
	NVIC_SetPriority(OTG_FS_IRQn, 15);              /* lowest: CD, SD, audio come first */
	NVIC_EnableIRQ(OTG_FS_IRQn);
	G->GAHBCFG |= USB_OTG_GAHBCFG_GINT;

	spin(100000);
	DEV->DCTL &= ~USB_OTG_DCTL_SDIS;                /* connect: D+ pull-up on */

	link_start();                                   /* U2 worker thread */
}

/******************************************************************************/

__attribute__((section(".usb_api"), used))
const USB_API usb_header = {
	USB_API_MAGIC,
	USB_API_VERSION,
	usb_start,
	usb_isr,
	usb_puts,
	usb_getc,
	hd_do,          /* [HDC] API 4 */
};
