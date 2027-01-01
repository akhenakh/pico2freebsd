/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RP2350 USB device controller driver providing a polled CDC ACM console.
 * The FreeBSD core owns the controller directly: it handles EP0 enumeration
 * (device/configuration/string descriptors and the CDC class requests) plus
 * the bulk IN/OUT data endpoints used for the console.  No Pico SDK or
 * TinyUSB code runs on core 0.
 */
#include <sys/param.h>
#include <sys/systm.h>

#define	RP2350_USB_DPRAM	((volatile uint8_t *)0x50100000)
#define	RP2350_USB_DPRAM32	((volatile uint32_t *)0x50100000)
#define	RP2350_USB		((volatile uint32_t *)0x50110000)
#define	RP2350_RESETS		((volatile uint32_t *)0x40020000)

/* USB controller register offsets. */
#define	USB_ADDR_ENDP		0x000
#define	USB_MAIN_CTRL		0x040
#define	USB_SIE_CTRL		0x04c
#define	USB_SIE_STATUS		0x050
#define	USB_BUFF_STATUS		0x058
#define	USB_INTR		0x08c
#define	USB_INTE		0x090
#define	USB_MUXING		0x074
#define	USB_PWR			0x078

#define	USB_INTE_MASK		((1u << 4) | (1u << 12) | (1u << 16))

#define	USB_MAIN_CTRL_CONTROLLER_EN	(1u << 0)
#define	USB_SIE_CTRL_EP0_INT_1BUF	(1u << 29)
#define	USB_SIE_CTRL_PULLUP_EN		(1u << 16)
#define	USB_SIE_STATUS_ACK_REC		(1u << 30)
#define	USB_SIE_STATUS_BUS_RESET	(1u << 19)
#define	USB_SIE_STATUS_SETUP_REC	(1u << 17)
#define	USB_MUXING_TO_PHY		(1u << 0)
#define	USB_MUXING_SOFTCON		(1u << 3)
#define	USB_PWR_VBUS_DETECT		(1u << 2)
#define	USB_PWR_VBUS_DETECT_OVER	(1u << 3)

/* DPRAM endpoint control bits. */
#define	EP_CTRL_ENABLE			(1u << 31)
#define	EP_CTRL_INT_PER_BUFFER		(1u << 29)
#define	EP_CTRL_TYPE_SHIFT		26
#define	EP_CTRL_TYPE_BULK		2
#define	EP_CTRL_TYPE_INTERRUPT		3

/* DPRAM buffer control bits (low 16-bit buffer 0 half). */
#define	USB_BUF_CTRL_FULL		(1u << 15)
#define	USB_BUF_CTRL_LAST		(1u << 14)
#define	USB_BUF_CTRL_DATA1		(1u << 13)
#define	USB_BUF_CTRL_SEL		(1u << 12)
#define	USB_BUF_CTRL_AVAIL		(1u << 10)
#define	USB_BUF_CTRL_STALL		(1u << 11)
#define	USB_BUF_CTRL_LEN_MASK		0x3ffu

#define	USB_BUF_STATUS(ep, in)		(1u << ((ep) * 2 + ((in) ? 0 : 1)))

#define	USB_DPRAM_SETUP			0x000
#define	USB_DPRAM_EP_CTRL(ep)		(0x008 + ((ep) - 1) * 8)
#define	USB_DPRAM_EP_BUF_CTRL(ep, in)	(0x080 + (ep) * 8 + ((in) ? 0 : 4))
#define	USB_DPRAM_EP0_BUF		0x100

#define	USB_EP1_IN_ADDR			0x180
#define	USB_EP2_IN_ADDR			0x1c0
#define	USB_EP2_OUT_ADDR		0x200

#define	USB_CDC_NOTIFY_EP		1
#define	USB_CDC_DATA_EP			2

#define	USB_TX_RING			8192
#define	USB_CDC_DATA_MAXPACKET		64

static int usb_inited;
static int usb_configured;
static int usb_attach_reported;
static int usb_attach_message;

static uint8_t usb_tx_ring[USB_TX_RING];
static uint32_t usb_tx_head;
static uint32_t usb_tx_tail;
static int usb_tx_active;
static int usb_dtr;
static uint8_t usb_ep2_in_pid;
static uint8_t usb_ep2_out_pid;

static uint32_t usb_tx_bytes;
static uint32_t usb_tx_dropped;
static uint32_t usb_rx_bytes;
static uint32_t usb_rx_dropped;

/* EP0 control transfer state. */
enum usb_ctrl_state {
	USB_CTRL_IDLE = 0,
	USB_CTRL_IN_DATA,
	USB_CTRL_IN_STATUS,
	USB_CTRL_OUT_DATA,
	USB_CTRL_OUT_STATUS,
};

static enum usb_ctrl_state usb_ctrl_state;
static uint8_t usb_ctrl_data[128];
static uint16_t usb_ctrl_data_len;
static uint16_t usb_ctrl_data_pos;
static uint16_t usb_ctrl_req_len;
static uint8_t usb_ctrl_req_type;
static uint8_t usb_ctrl_request;
static uint16_t usb_ctrl_value;
static uint16_t usb_ctrl_index;
static uint8_t usb_ep0_in_pid;
static uint8_t usb_pending_addr;
static int usb_have_pending_addr;
static int usb_just_configured;

/* Line coding (CDC SET/GET_LINE_CODING). */
static uint8_t usb_line_coding[7] = {
	0x00, 0xc2, 0x01, 0x00,	/* 115200 baud */
	0x00,			/* 1 stop bit */
	0x00,			/* no parity */
	0x08,			/* 8 data bits */
};

extern void rp_console_rx_push(uint8_t c);
void rp_usb_cdc_poll(void);

static const uint8_t usb_device_desc[18] = {
	18, 0x01,		/* bLength, DEVICE */
	0x00, 0x02,		/* bcdUSB 2.00 */
	0x02, 0x02, 0x00,	/* CDC / ACM / no protocol */
	64,			/* bMaxPacketSize0 */
	0x09, 0x12,		/* idVendor 0x1209 */
	0x42, 0x02,		/* idProduct 0x0242 */
	0x00, 0x01,		/* bcdDevice 1.00 */
	1, 2, 3,		/* manufacturer, product, serial strings */
	1,			/* bNumConfigurations */
};

static const uint8_t usb_config_desc[67] = {
	/* Configuration descriptor. */
	9, 0x02, 67, 0, 2, 1, 0, 0x80, 50,
	/* CDC communication interface. */
	9, 0x04, 0, 0, 1, 0x02, 0x02, 0x01, 0,
	/* Header functional descriptor (CDC 1.10). */
	5, 0x24, 0x00, 0x10, 0x01,
	/* Call management functional descriptor. */
	5, 0x24, 0x01, 0x00, 1,
	/* ACM functional descriptor: supports Set/Get_Line_Coding and
	 * Set_Control_Line_State. */
	4, 0x24, 0x02, 0x02,
	/* Union functional descriptor: control 0 -> data 1. */
	5, 0x24, 0x06, 0, 1,
	/* Notification endpoint: EP1 IN interrupt, 8 bytes, 16 ms. */
	7, 0x05, 0x81, 0x03, 0x08, 0x00, 0x10,
	/* CDC data interface. */
	9, 0x04, 1, 0, 2, 0x0a, 0x00, 0x00, 0,
	/* Data OUT endpoint: EP2 OUT bulk, 64 bytes. */
	7, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00,
	/* Data IN endpoint: EP2 IN bulk, 64 bytes. */
	7, 0x05, 0x82, 0x02, 0x40, 0x00, 0x00,
};

static const char *usb_strings[] = {
	"",
	"Pico2BSD",
	"FreeBSD/RP2350 CDC ACM",
	"PICO2BSD",
};

static void
usb_dpram_put(uint32_t off, const uint8_t *src, uint32_t n)
{
	volatile uint8_t *dp = RP2350_USB_DPRAM;

	for (uint32_t i = 0; i < n; i++)
		dp[off + i] = src[i];
}

static void
usb_dpram_get(uint32_t off, uint8_t *dst, uint32_t n)
{
	volatile uint8_t *dp = RP2350_USB_DPRAM;

	for (uint32_t i = 0; i < n; i++)
		dst[i] = dp[off + i];
}

static void
usb_bufctrl_write(int ep, int in, uint32_t val)
{
	volatile uint32_t *p;
	uint32_t off = USB_DPRAM_EP_BUF_CTRL(ep, in);

	p = &RP2350_USB_DPRAM32[off / 4];
	val |= USB_BUF_CTRL_SEL;
	__asm volatile("dsb" ::: "memory");
	if ((val & USB_BUF_CTRL_AVAIL) != 0) {
		/* RP2350 datasheet 4.1.2.5.1: clear AVAIL, wait 12 cycles,
		 * then publish the armed buffer. */
		*p = val & ~USB_BUF_CTRL_AVAIL;
		for (volatile int i = 0; i < 32; i++)
			__asm volatile("nop");
	}
	*p = val;
	__asm volatile("dsb" ::: "memory");
}

static uint32_t
usb_bufctrl_read(int ep, int in)
{
	uint32_t off = USB_DPRAM_EP_BUF_CTRL(ep, in);

	return (RP2350_USB_DPRAM32[off / 4] & 0xffffu);
}

static void
usb_ep0_send_status_in(void)
{
	usb_bufctrl_write(0, 1, USB_BUF_CTRL_FULL | USB_BUF_CTRL_LAST |
	    USB_BUF_CTRL_DATA1 | USB_BUF_CTRL_AVAIL);
	usb_ctrl_state = USB_CTRL_IN_STATUS;
}

static void
usb_ep0_send_chunk(void)
{
	uint16_t rem = usb_ctrl_data_len - usb_ctrl_data_pos;
	uint16_t chunk = rem > 64 ? 64 : rem;
	uint32_t ctrl;

	usb_dpram_put(USB_DPRAM_EP0_BUF, usb_ctrl_data + usb_ctrl_data_pos,
	    chunk);
	ctrl = (uint32_t)chunk | USB_BUF_CTRL_FULL | USB_BUF_CTRL_AVAIL;
	if (usb_ep0_in_pid != 0)
		ctrl |= USB_BUF_CTRL_DATA1;
	if (usb_ctrl_data_pos + chunk >= usb_ctrl_data_len)
		ctrl |= USB_BUF_CTRL_LAST;
	usb_bufctrl_write(0, 1, ctrl);
	usb_ctrl_data_pos += chunk;
	usb_ep0_in_pid ^= 1;
}

static uint16_t
usb_string_desc(const char *s, uint8_t *out, uint16_t cap)
{
	uint16_t n = 0;
	uint16_t slen = 0;

	while (s[slen] != '\0' && slen < 126)
		slen++;
	if (cap < 2)
		return (0);
	out[0] = (uint8_t)(2 + slen * 2);
	out[1] = 0x03;
	n = 2;
	for (uint16_t i = 0; i < slen && n + 2 <= cap; i++) {
		out[n++] = (uint8_t)s[i];
		out[n++] = 0;
	}
	return (n);
}

static void
usb_configure_endpoints(void)
{
	volatile uint32_t *dpw = RP2350_USB_DPRAM32;

	/* EP1 IN interrupt (CDC notification). */
	dpw[USB_DPRAM_EP_CTRL(1) / 4] = EP_CTRL_ENABLE |
	    EP_CTRL_INT_PER_BUFFER |
	    (EP_CTRL_TYPE_INTERRUPT << EP_CTRL_TYPE_SHIFT) |
	    USB_EP1_IN_ADDR;
	/* EP2 IN bulk. */
	dpw[USB_DPRAM_EP_CTRL(2) / 4] = EP_CTRL_ENABLE |
	    EP_CTRL_INT_PER_BUFFER |
	    (EP_CTRL_TYPE_BULK << EP_CTRL_TYPE_SHIFT) |
	    USB_EP2_IN_ADDR;
	/* EP2 OUT bulk. */
	dpw[(USB_DPRAM_EP_CTRL(2) + 4) / 4] = EP_CTRL_ENABLE |
	    EP_CTRL_INT_PER_BUFFER |
	    (EP_CTRL_TYPE_BULK << EP_CTRL_TYPE_SHIFT) |
	    USB_EP2_OUT_ADDR;
	usb_bufctrl_write(USB_CDC_NOTIFY_EP, 1, 0);
	usb_bufctrl_write(USB_CDC_DATA_EP, 1, 0);
	usb_bufctrl_write(USB_CDC_DATA_EP, 0, 0);
	usb_ep2_in_pid = 0;
	usb_ep2_out_pid = 0;
	usb_tx_active = 0;
	usb_configured = 1;
	/* Arm the bulk OUT endpoint for the first host packet (DATA0).  The
	 * device OUT buffer control carries the receive capacity and LAST. */
	usb_bufctrl_write(USB_CDC_DATA_EP, 0,
	    USB_CDC_DATA_MAXPACKET | USB_BUF_CTRL_LAST |
	    USB_BUF_CTRL_AVAIL | (usb_ep2_out_pid ? USB_BUF_CTRL_DATA1 : 0));
}

static void
usb_handle_standard_in(uint8_t req, uint16_t val, uint16_t idx,
    uint16_t len)
{
	(void)idx;

	switch (req) {
	case 6: {	/* GET_DESCRIPTOR */
		uint8_t type = (uint8_t)(val >> 8);
		uint8_t index = (uint8_t)(val & 0xff);

		switch (type) {
		case 1:	/* DEVICE */
			usb_ctrl_data_len = sizeof(usb_device_desc);
			memcpy(usb_ctrl_data, usb_device_desc,
			    sizeof(usb_device_desc));
			break;
		case 2:	/* CONFIGURATION */
			usb_ctrl_data_len = sizeof(usb_config_desc);
			memcpy(usb_ctrl_data, usb_config_desc,
			    sizeof(usb_config_desc));
			break;
		case 3:	/* STRING */
			if (index == 0) {
				usb_ctrl_data[0] = 4;
				usb_ctrl_data[1] = 0x03;
				usb_ctrl_data[2] = 0x09;
				usb_ctrl_data[3] = 0x04;
				usb_ctrl_data_len = 4;
			} else if (index <
			    sizeof(usb_strings) / sizeof(usb_strings[0])) {
				usb_ctrl_data_len = usb_string_desc(
				    usb_strings[index], usb_ctrl_data,
				    sizeof(usb_ctrl_data));
			} else {
				usb_ctrl_data_len = 0;
			}
			break;
		default:
			usb_ctrl_data_len = 0;
			break;
		}
		break;
	}
	case 0:		/* GET_STATUS */
		usb_ctrl_data[0] = 0;
		usb_ctrl_data[1] = 0;
		usb_ctrl_data_len = 2;
		break;
	case 8:		/* GET_CONFIGURATION */
		usb_ctrl_data[0] = usb_configured ? 1 : 0;
		usb_ctrl_data_len = 1;
		break;
	case 10:	/* GET_INTERFACE */
		usb_ctrl_data[0] = 0;
		usb_ctrl_data_len = 1;
		break;
	case 0x21:	/* CDC GET_LINE_CODING */
		memcpy(usb_ctrl_data, usb_line_coding, sizeof(usb_line_coding));
		usb_ctrl_data_len = sizeof(usb_line_coding);
		break;
	default:
		usb_ctrl_data_len = 0;
		break;
	}
	if (usb_ctrl_data_len > len)
		usb_ctrl_data_len = len;
}

static void
usb_handle_setup(void)
{
	uint8_t setup[8];
	uint8_t req_type, req;
	uint16_t val, idx, len;

	usb_dpram_get(USB_DPRAM_SETUP, setup, sizeof(setup));
	req_type = setup[0];
	req = setup[1];
	val = (uint16_t)(setup[2] | ((uint16_t)setup[3] << 8));
	idx = (uint16_t)(setup[4] | ((uint16_t)setup[5] << 8));
	len = (uint16_t)(setup[6] | ((uint16_t)setup[7] << 8));

	usb_ctrl_req_type = req_type;
	usb_ctrl_request = req;
	usb_ctrl_value = val;
	usb_ctrl_index = idx;
	usb_ctrl_req_len = len;
	usb_ctrl_state = USB_CTRL_IDLE;
	usb_ctrl_data_len = 0;
	usb_ctrl_data_pos = 0;
	usb_have_pending_addr = 0;
	usb_just_configured = 0;
	usb_ep0_in_pid = 1;	/* data/status stage starts with DATA1 */

	/* Reset EP0 buffer state for the new transfer. */
	usb_bufctrl_write(0, 1, 0);
	usb_bufctrl_write(0, 0, 0);

	if ((req_type & 0x80) != 0) {
		/* Device-to-host transfer. */
		if (req_type == 0x80)
			usb_handle_standard_in(req, val, idx, len);
		else if (req_type == 0xa1 && req == 0x21)
			usb_handle_standard_in(0x21, val, idx, len);
		else
			usb_ctrl_data_len = 0;
		usb_ctrl_state = USB_CTRL_IN_DATA;
		if (usb_ctrl_data_len == 0 && len > 0) {
			/* Short response: zero-length packet terminates. */
		}
		usb_ep0_send_chunk();
		return;
	}

	/* Host-to-device transfer. */
	if (len > 0) {
		uint32_t cap = len > USB_CDC_DATA_MAXPACKET ?
		    USB_CDC_DATA_MAXPACKET : len;

		usb_ctrl_state = USB_CTRL_OUT_DATA;
		usb_bufctrl_write(0, 0,
		    cap | USB_BUF_CTRL_LAST | USB_BUF_CTRL_AVAIL |
		    USB_BUF_CTRL_DATA1);
		return;
	}

	/* No-data OUT request; apply side effects and complete with IN ZLP. */
	if (req_type == 0x00) {
		switch (req) {
		case 5:		/* SET_ADDRESS */
			usb_pending_addr = (uint8_t)(val & 0x7f);
			usb_have_pending_addr = 1;
			break;
		case 9:		/* SET_CONFIGURATION */
			if (val != 0) {
				usb_configure_endpoints();
				usb_just_configured = 1;
			} else {
				usb_configured = 0;
			}
			break;
		default:
			break;
		}
	} else if (req_type == 0x21 && req == 0x22) {
		/* SET_CONTROL_LINE_STATE: DTR is asserted when a host opens
		 * the tty; until then keep buffering boot output in the TX
		 * ring so an early subscriber can replay the full boot log. */
		usb_dtr = (val & 1) != 0;
	} else if (req_type == 0x01 && req == 11) {
		/* SET_INTERFACE: accept alternate setting 0. */
	}
	usb_ep0_send_status_in();
}

static void
usb_handle_out_data(uint16_t len)
{
	uint8_t data[64];

	if (len > sizeof(data))
		len = sizeof(data);
	usb_dpram_get(USB_DPRAM_EP0_BUF, data, len);
	if (usb_ctrl_request == 0x20 &&
	    usb_ctrl_req_type == 0x21 && len >= 7) {
		memcpy(usb_line_coding, data, sizeof(usb_line_coding));
	}
	usb_ep0_send_status_in();
}

static void
usb_ep0_in_complete(void)
{
	switch (usb_ctrl_state) {
	case USB_CTRL_IN_DATA:
		if (usb_ctrl_data_pos < usb_ctrl_data_len) {
			usb_ep0_send_chunk();
		} else if (usb_ctrl_req_len == 0) {
			usb_ctrl_state = USB_CTRL_IDLE;
		} else {
			/* Wait for the host's OUT zero-length status stage. */
			usb_ctrl_state = USB_CTRL_OUT_STATUS;
			usb_bufctrl_write(0, 0,
			    USB_BUF_CTRL_LAST | USB_BUF_CTRL_AVAIL |
			    USB_BUF_CTRL_DATA1);
		}
		break;
	case USB_CTRL_IN_STATUS:
		if (usb_have_pending_addr) {
			RP2350_USB[USB_ADDR_ENDP / 4] = usb_pending_addr;
			usb_have_pending_addr = 0;
		}
		if (usb_just_configured) {
			usb_just_configured = 0;
			if (!usb_attach_reported) {
				usb_attach_reported = 1;
				usb_attach_message = 1;
			}
		}
		usb_ctrl_state = USB_CTRL_IDLE;
		break;
	default:
		usb_ctrl_state = USB_CTRL_IDLE;
		break;
	}
}

static void
usb_ep0_out_complete(void)
{
	uint16_t len;

	len = (uint16_t)(usb_bufctrl_read(0, 0) & USB_BUF_CTRL_LEN_MASK);
	switch (usb_ctrl_state) {
	case USB_CTRL_OUT_DATA:
		usb_handle_out_data(len);
		break;
	case USB_CTRL_OUT_STATUS:
		usb_ctrl_state = USB_CTRL_IDLE;
		break;
	default:
		usb_ctrl_state = USB_CTRL_IDLE;
		break;
	}
}

static void
usb_cdc_rx_complete(void)
{
	uint8_t data[64];
	uint16_t len;
	uint32_t ctrl;

	ctrl = usb_bufctrl_read(USB_CDC_DATA_EP, 0);
	len = (uint16_t)(ctrl & USB_BUF_CTRL_LEN_MASK);
	if (len > sizeof(data))
		len = sizeof(data);
	usb_dpram_get(USB_EP2_OUT_ADDR, data, len);
	for (uint16_t i = 0; i < len; i++) {
		rp_console_rx_push(data[i]);
		usb_rx_bytes++;
	}
	usb_ep2_out_pid ^= 1;
	usb_bufctrl_write(USB_CDC_DATA_EP, 0,
	    USB_CDC_DATA_MAXPACKET | USB_BUF_CTRL_LAST |
	    USB_BUF_CTRL_AVAIL | (usb_ep2_out_pid ? USB_BUF_CTRL_DATA1 : 0));
}

static void
usb_cdc_tx_next(void)
{
	uint32_t count, off, chunk;
	uint32_t ctrl;

	if (!usb_configured || !usb_dtr || usb_tx_active)
		return;
	count = (usb_tx_tail + USB_TX_RING - usb_tx_head) % USB_TX_RING;
	if (count == 0)
		return;
	chunk = count > 64 ? 64 : count;
	for (uint32_t i = 0; i < chunk; i++) {
		off = (usb_tx_head + i) % USB_TX_RING;
		RP2350_USB_DPRAM[USB_EP2_IN_ADDR + i] = usb_tx_ring[off];
	}
	usb_tx_head = (usb_tx_head + chunk) % USB_TX_RING;
	usb_tx_bytes += chunk;
	ctrl = chunk | USB_BUF_CTRL_FULL | USB_BUF_CTRL_LAST |
	    USB_BUF_CTRL_AVAIL;
	if (usb_ep2_in_pid != 0)
		ctrl |= USB_BUF_CTRL_DATA1;
	usb_bufctrl_write(USB_CDC_DATA_EP, 1, ctrl);
	usb_ep2_in_pid ^= 1;
	usb_tx_active = 1;
}

static void
usb_cdc_reset_state(void)
{
	usb_configured = 0;
	usb_dtr = 0;
	usb_tx_active = 0;
	usb_ctrl_state = USB_CTRL_IDLE;
	usb_have_pending_addr = 0;
	usb_just_configured = 0;
	usb_ep0_in_pid = 1;
	usb_ep2_in_pid = 0;
	usb_ep2_out_pid = 0;
}

void
rp_usb_cdc_poll(void)
{
	uint32_t primask, sie, bs;

	if (!usb_inited)
		return;
	__asm volatile("mrs %0, primask\n\tcpsid i" : "=r" (primask)
	    : : "memory");

	sie = RP2350_USB[USB_SIE_STATUS / 4];
	if ((sie & USB_SIE_STATUS_BUS_RESET) != 0) {
		RP2350_USB[USB_SIE_STATUS / 4] = USB_SIE_STATUS_BUS_RESET;
		usb_cdc_reset_state();
	}

	/* Buffer completions are processed before a pending SETUP request:
	 * the host can issue the next SETUP in the same cycle that it consumes
	 * the previous transfer's status packet. */
	bs = RP2350_USB[USB_BUFF_STATUS / 4];
	if ((bs & USB_BUF_STATUS(0, 1)) != 0) {
		RP2350_USB[USB_BUFF_STATUS / 4] = USB_BUF_STATUS(0, 1);
		usb_ep0_in_complete();
	}
	if ((bs & USB_BUF_STATUS(0, 0)) != 0) {
		RP2350_USB[USB_BUFF_STATUS / 4] = USB_BUF_STATUS(0, 0);
		usb_ep0_out_complete();
	}
	if ((bs & USB_BUF_STATUS(USB_CDC_DATA_EP, 1)) != 0) {
		RP2350_USB[USB_BUFF_STATUS / 4] =
		    USB_BUF_STATUS(USB_CDC_DATA_EP, 1);
		usb_tx_active = 0;
	}
	if ((bs & USB_BUF_STATUS(USB_CDC_DATA_EP, 0)) != 0) {
		RP2350_USB[USB_BUFF_STATUS / 4] =
		    USB_BUF_STATUS(USB_CDC_DATA_EP, 0);
		if (usb_configured)
			usb_cdc_rx_complete();
	}
	if ((bs & USB_BUF_STATUS(USB_CDC_NOTIFY_EP, 1)) != 0)
		RP2350_USB[USB_BUFF_STATUS / 4] =
		    USB_BUF_STATUS(USB_CDC_NOTIFY_EP, 1);

	sie = RP2350_USB[USB_SIE_STATUS / 4];
	if ((sie & USB_SIE_STATUS_SETUP_REC) != 0) {
		RP2350_USB[USB_SIE_STATUS / 4] = USB_SIE_STATUS_SETUP_REC;
		usb_handle_setup();
	}
	if ((sie & USB_SIE_STATUS_ACK_REC) != 0)
		RP2350_USB[USB_SIE_STATUS / 4] = USB_SIE_STATUS_ACK_REC;

	usb_cdc_tx_next();
	__asm volatile("msr primask, %0" : : "r" (primask) : "memory");
}

void
rp_usb_cdc_putc(int c)
{
	uint32_t next;

	next = (usb_tx_tail + 1) % USB_TX_RING;
	if (next == usb_tx_head) {
		/* Keep the most recent console text when no host has opened
		 * the CDC port yet. */
		usb_tx_head = (usb_tx_head + 1) % USB_TX_RING;
		usb_tx_dropped++;
	}
	usb_tx_ring[usb_tx_tail] = (uint8_t)c;
	usb_tx_tail = next;
}

int
rp_usb_cdc_configured(void)
{
	return (usb_configured);
}

int
rp_usb_cdc_take_attach_message(void)
{
	int pending = usb_attach_message;

	usb_attach_message = 0;
	return (pending);
}

void
rp_usb_cdc_init(void)
{
	volatile uint32_t *usb = RP2350_USB;
	volatile uint32_t *dpw = RP2350_USB_DPRAM32;

	/* Assert then release the USB controller reset and wait for done. */
	RP2350_RESETS[0x2000 / 4] = (1u << 28);
	for (volatile int i = 0; i < 100; i++)
		__asm volatile("nop");
	RP2350_RESETS[0x3000 / 4] = (1u << 28);
	for (volatile int i = 0; i < 100000; i++) {
		if ((RP2350_RESETS[0x08 / 4] & (1u << 28)) != 0)
			break;
	}
	__asm volatile("dsb" ::: "memory");

	/* Clear the whole endpoint DPRAM, including setup packet and buffers. */
	for (uint32_t i = 0; i < 4096 / 4; i++)
		dpw[i] = 0;

	/* Route the controller to the on-chip PHY and force VBUS detect. */
	usb[USB_MUXING / 4] = USB_MUXING_TO_PHY | USB_MUXING_SOFTCON;
	usb[USB_PWR / 4] = USB_PWR_VBUS_DETECT | USB_PWR_VBUS_DETECT_OVER;

	usb[USB_MAIN_CTRL / 4] = USB_MAIN_CTRL_CONTROLLER_EN;
	usb[USB_SIE_CTRL / 4] = USB_SIE_CTRL_EP0_INT_1BUF;
	usb[USB_INTE / 4] = USB_INTE_MASK;
	usb[USB_SIE_CTRL / 4] |= USB_SIE_CTRL_PULLUP_EN;
	__asm volatile("dsb\n\tisb" ::: "memory");

	usb_inited = 1;
}

void
rp_usb_cdc_enable_irq(void)
{
	if (!usb_inited)
		return;
	*(volatile uint32_t *)0xe000e100 = (1u << 14);
	__asm volatile("dsb\n\tisb" ::: "memory");
}

void
rp_usb_cdc_irq(void)
{
	rp_usb_cdc_poll();
}

void
rp_usb_cdc_stats(uint32_t *tx, uint32_t *tx_drop, uint32_t *rx,
    int *configured)
{
	if (tx != NULL)
		*tx = usb_tx_bytes;
	if (tx_drop != NULL)
		*tx_drop = usb_tx_dropped;
	if (rx != NULL)
		*rx = usb_rx_bytes;
	if (configured != NULL)
		*configured = usb_configured;
}
