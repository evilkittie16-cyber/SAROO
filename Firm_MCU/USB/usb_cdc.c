/* [USB_LINK] U1: minimal USB CDC-ACM (virtual COM port) device on the
 * STM32H750's OTG2_FS core (PA11 D-, PA12 D+), slave mode (no DMA).
 *
 * Built on its own as mcuusb.bin, linked at 0x30040000 (D2 SRAM3), loaded by
 * mcuapp. No C library, no RTOS calls. All data is initialised (built with
 * -fno-zero-initialized-in-bss) so the state is valid as soon as the file is
 * read, before start() runs.
 *
 * Rules: lowest interrupt priority; never block; drop output when the PC isn't
 * reading. VBUS isn't wired on the SAROO (D7 not fitted): VBUS sensing is off
 * and B-session valid is forced.
 */

#include <stm32h7xx.h>
#include "usb_api.h"

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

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
	u32 i, w = 0;

	for(i=0; i<bcnt; i++){
		if((i&3)==0)
			w = FIFO(0);
		u8 b = w >> ((i&3)*8);
		if(ep==2){
			u32 h = rx_head;
			u32 nh = (h+1) & (RXN-1);
			if(nh != rx_tail){
				rx_ring[h] = b;
				rx_head = nh;
			}
		}else if(ep==0){
			if(i<8 && ep0_state==2 && i<sizeof(line_coding))
				line_coding[i] = b;
		}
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

static void usb_start(void)
{
	u32 i;

	if(started)
		return;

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
};
