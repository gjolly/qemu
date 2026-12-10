/*
 * ESP32-S2 native USB OTG (Synopsys DWC2 Slave-FIFO device mode) + USB/IP server
 *
 * Implements the DWC2 device-mode register set and DFIFO used by both
 * ESP32-S2 ROM USB CDC-ACM download mode and ESP-IDF TinyUSB (dcd_dwc2.c in
 * Slave mode), connected to a Linux host via the USB/IP TCP protocol.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "hw/hw.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/sysbus.h"
#include "hw/usb/esp32s2_usb_otg.h"

/* DWC2 global register offsets */
#define A_GOTGCTL       0x0000
#define A_GOTGINT       0x0004
#define A_GAHBCFG       0x0008
#define A_GUSBCFG       0x000C
#define A_GRSTCTL       0x0010
#define A_GINTSTS       0x0014
#define A_GINTMSK       0x0018
#define A_GRXSTSR       0x001C
#define A_GRXSTSP       0x0020
#define A_GRXFSIZ       0x0024
#define A_DIEPTXF0      0x0028
#define A_GNPTXSTS      0x002C
#define A_GUID          0x003C
#define A_GSNPSID       0x0040
#define A_GHWCFG1       0x0044
#define A_GHWCFG2       0x0048
#define A_GHWCFG3       0x004C
#define A_GHWCFG4       0x0050
#define A_GDFIFOCFG     0x005C
#define A_DIEPTXF_BASE  0x0104

/* DWC2 device register offsets */
#define A_DCFG          0x0800
#define A_DCTL          0x0804
#define A_DSTS          0x0808
#define A_DIEPMSK       0x0810
#define A_DOEPMSK       0x0814
#define A_DAINT         0x0818
#define A_DAINTMSK      0x081C
#define A_DIEPEMPMSK    0x0834

#define A_DIEP_BASE     0x0900
#define A_DOEP_BASE     0x0B00
#define A_EP_STRIDE     0x0020
#define A_PCGCCTL       0x0E00
#define A_DFIFO_BASE    0x1000
#define A_DFIFO_STRIDE  0x1000

/* GAHBCFG */
#define GAHBCFG_GINT        BIT(0)

/* GRSTCTL */
#define GRSTCTL_CSRST       BIT(0)
#define GRSTCTL_RXFFLSH     BIT(4)
#define GRSTCTL_TXFFLSH     BIT(5)
#define GRSTCTL_AHBIDL      BIT(31)

/* GINTSTS / GINTMSK */
#define GINTSTS_OTGINT      BIT(2)
#define GINTSTS_SOF         BIT(3)
#define GINTSTS_RXFLVL      BIT(4)
#define GINTSTS_GINAKEFF    BIT(6)
#define GINTSTS_BOUTNAKEFF  BIT(7)
#define GINTSTS_USBSUSP     BIT(11)
#define GINTSTS_USBRST      BIT(12)
#define GINTSTS_ENUMDNE     BIT(13)
#define GINTSTS_IEPINT      BIT(18)
#define GINTSTS_OEPINT      BIT(19)
#define GINTSTS_WKUINT      BIT(31)

/* GRXSTSP packet status codes */
#define PKTSTS_GLOBAL_OUT_NAK   1
#define PKTSTS_RX_DATA          2
#define PKTSTS_RX_COMPLETE      3
#define PKTSTS_SETUP_DONE       4
#define PKTSTS_SETUP_RX         6

/* DCTL */
#define DCTL_SDIS           BIT(1)
#define DCTL_SGINAK         BIT(7)
#define DCTL_CGINAK         BIT(8)
#define DCTL_SGONAK         BIT(9)
#define DCTL_CGONAK         BIT(10)

/* DSTS */
#define DSTS_ENUMSPD_FS     (3U << 1)

/* DEPCTL */
#define EPCTL_USBAEP        BIT(15)
#define EPCTL_NAKSTS        BIT(17)
#define EPCTL_STALL         BIT(21)
#define EPCTL_CNAK          BIT(26)
#define EPCTL_SNAK          BIT(27)
#define EPCTL_EPDIS         BIT(30)
#define EPCTL_EPENA         BIT(31)

/* DIEPINT / DOEPINT */
#define DEPINT_XFRC         BIT(0)
#define DEPINT_EPDISD       BIT(1)
#define DOEPINT_SETUP       BIT(3)
#define DIEPINT_INEPNE      BIT(6)
#define DIEPINT_TXFE        BIT(7)

/* Hardware configuration constants (Slave-only FS DWC2 rev 3.00a, 7 EPs, 256-word DFIFO) */
#define DWC2_GSNPSID_VAL    0x4F54300AU
#define DWC2_GHWCFG2_VAL    ((1U << 8) | (6U << 10) | (8U << 14) | (1U << 19))
#define DWC2_GHWCFG3_VAL    ((256U << 16) | (1U << 7) | (6U << 4) | 8U)
#define DWC2_GHWCFG4_VAL    ((5U << 26) | (1U << 25))

/* USB/IP protocol constants */
#define USBIP_VERSION       0x0111
#define OP_REQ_DEVLIST      0x8005
#define OP_REP_DEVLIST      0x0005
#define OP_REQ_IMPORT       0x8003
#define OP_REP_IMPORT       0x0003
#define USBIP_CMD_SUBMIT    0x00000001U
#define USBIP_CMD_UNLINK    0x00000002U
#define USBIP_RET_SUBMIT    0x00000003U
#define USBIP_RET_UNLINK    0x00000004U
#define USBIP_SPEED_FULL    2U

#define USBIP_EPIPE         (-32)
#define USBIP_ECONNRESET    (-104)

static void usb_update_irq(ESP32S2UsbOtgState *s);
static void usb_try_deliver_ctrl(ESP32S2UsbOtgState *s);
static void usb_try_deliver_out(ESP32S2UsbOtgState *s, int ep);
static void usb_try_complete_in(ESP32S2UsbOtgState *s, int ep);
static void usbip_disconnect_client(ESP32S2UsbOtgState *s);

static uint16_t ep_mps(const Esp32s2UsbEp *e, int ep)
{
    if (ep == 0) {
        switch (e->ctl & 0x3U) {
        case 0: return 64;
        case 1: return 32;
        case 2: return 16;
        default: return 8;
        }
    }
    uint16_t mps = (uint16_t)(e->ctl & 0x7ffU);
    return mps ? mps : 64;
}

static uint32_t ep_tsiz_bytes(const Esp32s2UsbEp *e, int ep)
{
    return (ep == 0) ? (e->tsiz & 0x7fU) : (e->tsiz & 0x7ffffU);
}

static uint32_t ep_tsiz_pktcnt(const Esp32s2UsbEp *e, int ep)
{
    return (ep == 0) ? ((e->tsiz >> 19) & 0x3U) : ((e->tsiz >> 19) & 0x3ffU);
}

static void ep_tsiz_set(Esp32s2UsbEp *e, int ep, uint32_t bytes, uint32_t pktcnt)
{
    if (ep == 0) {
        e->tsiz = (e->tsiz & ~((0x3U << 19) | 0x7fU)) |
                  ((pktcnt & 0x3U) << 19) | (bytes & 0x7fU);
    } else {
        e->tsiz = (e->tsiz & ~((0x3ffU << 19) | 0x7ffffU)) |
                  ((pktcnt & 0x3ffU) << 19) | (bytes & 0x7ffffU);
    }
}

static void urb_free(Esp32s2UsbUrb *urb)
{
    if (urb) {
        g_free(urb->buf);
        g_free(urb);
    }
}

static bool usb_rx_push(ESP32S2UsbOtgState *s, uint8_t ep, uint8_t pktsts,
                        const uint8_t *data, uint16_t bcnt)
{
    if (s->rx_count >= ESP32S2_USB_RX_QUEUE_CAP) {
        qemu_log_mask(LOG_GUEST_ERROR, "esp32s2.usb-otg: RX queue overflow\n");
        return false;
    }
    Esp32s2UsbRxEvent *ev = &s->rx_q[s->rx_tail];
    ev->ep = ep;
    ev->pktsts = pktsts;
    ev->bcnt = bcnt;
    if (data && bcnt > 0) {
        memcpy(ev->data, data, MIN(bcnt, ESP32S2_USB_PKT_MAX));
    }
    s->rx_tail = (s->rx_tail + 1) % ESP32S2_USB_RX_QUEUE_CAP;
    s->rx_count++;
    return true;
}

static uint32_t usb_grxsts_encode(const Esp32s2UsbRxEvent *ev)
{
    return ((uint32_t)ev->ep & 0xfU) |
           (((uint32_t)ev->bcnt & 0x7ffU) << 4) |
           (((uint32_t)ev->pktsts & 0xfU) << 17);
}

static uint32_t usb_diepint_eff(const ESP32S2UsbOtgState *s, int ep)
{
    uint32_t v = s->in_ep[ep].intr;
    /* TXFE (bit 7) is read-only and always asserted while TX FIFO has space */
    v |= DIEPINT_TXFE;
    return v;
}

static uint32_t usb_daint_calc(const ESP32S2UsbOtgState *s)
{
    uint32_t daint = 0;
    for (int ep = 0; ep < ESP32S2_USB_NUM_EPS; ep++) {
        uint32_t imsk = s->diepmsk;
        if (s->diepempmsk & BIT(ep)) {
            imsk |= DIEPINT_TXFE;
        }
        if (usb_diepint_eff(s, ep) & imsk) {
            daint |= BIT(ep);
        }
        if (s->out_ep[ep].intr & s->doepmsk) {
            daint |= BIT(16 + ep);
        }
    }
    return daint;
}

static uint32_t usb_gintsts_eff(const ESP32S2UsbOtgState *s)
{
    uint32_t v = s->gintsts;
    if (s->rx_count > 0) {
        v |= GINTSTS_RXFLVL;
    } else {
        v &= ~GINTSTS_RXFLVL;
    }
    uint32_t daint = usb_daint_calc(s) & s->daintmsk;
    if (daint & 0xffffU) {
        v |= GINTSTS_IEPINT;
    } else {
        v &= ~GINTSTS_IEPINT;
    }
    if (daint & 0xffff0000U) {
        v |= GINTSTS_OEPINT;
    } else {
        v &= ~GINTSTS_OEPINT;
    }
    if (s->gotgint) {
        v |= GINTSTS_OTGINT;
    } else {
        v &= ~GINTSTS_OTGINT;
    }
    return v;
}

static void usb_update_irq(ESP32S2UsbOtgState *s)
{
    bool active = (s->gahbcfg & GAHBCFG_GINT) &&
                  ((usb_gintsts_eff(s) & s->gintmsk) != 0);
    qemu_set_irq(s->irq, active ? 1 : 0);
}

/* --- USB/IP wire helpers --- */

static bool usbip_write_all(ESP32S2UsbOtgState *s, const void *buf, size_t len)
{
    if (!s->client) {
        return false;
    }
    const uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = qio_channel_write(QIO_CHANNEL(s->client),
                                      (const char *)p, len, NULL);
        if (n <= 0) {
            if (n == QIO_CHANNEL_ERR_BLOCK) {
                continue;
            }
            usbip_disconnect_client(s);
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static void usbip_send_ret_submit(ESP32S2UsbOtgState *s, Esp32s2UsbUrb *urb,
                                  int32_t status)
{
    uint8_t hdr[48];
    memset(hdr, 0, sizeof(hdr));
    stl_be_p(hdr + 0, USBIP_RET_SUBMIT);
    stl_be_p(hdr + 4, urb->seqnum);
    stl_be_p(hdr + 8, 0);
    stl_be_p(hdr + 12, 0);
    stl_be_p(hdr + 16, 0);
    stl_be_p(hdr + 20, (uint32_t)status);
    stl_be_p(hdr + 24, urb->actual_len);
    stl_be_p(hdr + 28, 0);
    stl_be_p(hdr + 32, 0);
    stl_be_p(hdr + 36, 0);

    if (!usbip_write_all(s, hdr, sizeof(hdr))) {
        return;
    }
    if (urb->direction == 1 && urb->actual_len > 0 && urb->buf) {
        usbip_write_all(s, urb->buf, urb->actual_len);
    }
}

static void usbip_send_ret_unlink(ESP32S2UsbOtgState *s, uint32_t seqnum,
                                  int32_t status)
{
    uint8_t hdr[48];
    memset(hdr, 0, sizeof(hdr));
    stl_be_p(hdr + 0, USBIP_RET_UNLINK);
    stl_be_p(hdr + 4, seqnum);
    stl_be_p(hdr + 20, (uint32_t)status);
    usbip_write_all(s, hdr, sizeof(hdr));
}

static void usbip_fill_device_info(uint8_t out[312])
{
    memset(out, 0, 312);
    snprintf((char *)out, 256,
             "/sys/devices/pci0000:00/0000:00:01.0/usb1/1-1");
    snprintf((char *)out + 256, 32, "1-1");
    stl_be_p(out + 288, 1);                 /* busnum */
    stl_be_p(out + 292, 2);                 /* devnum */
    stl_be_p(out + 296, USBIP_SPEED_FULL);  /* speed: USB_SPEED_FULL */
    stw_be_p(out + 300, 0x0000);            /* idVendor (Linux reads real desc via EP0) */
    stw_be_p(out + 302, 0x0000);            /* idProduct */
    stw_be_p(out + 304, 0x0100);            /* bcdDevice */
    out[306] = 0;                           /* bDeviceClass */
    out[307] = 0;                           /* bDeviceSubClass */
    out[308] = 0;                           /* bDeviceProtocol */
    out[309] = 1;                           /* bConfigurationValue */
    out[310] = 1;                           /* bNumConfigurations */
    out[311] = 0;                           /* bNumInterfaces */
}

/* --- Control & endpoint transfer engine --- */

static void usb_finish_ctrl_urb(ESP32S2UsbOtgState *s, int32_t status)
{
    if (!s->ctrl_urb) {
        return;
    }
    Esp32s2UsbUrb *urb = s->ctrl_urb;
    s->ctrl_urb = NULL;
    s->ctrl_stage = CTRL_IDLE;
    usbip_send_ret_submit(s, urb, status);
    urb_free(urb);

    /* Start next queued control URB if any */
    if (!QSIMPLEQ_EMPTY(&s->ctrl_queue)) {
        Esp32s2UsbUrb *next = QSIMPLEQ_FIRST(&s->ctrl_queue);
        QSIMPLEQ_REMOVE_HEAD(&s->ctrl_queue, next);
        s->ctrl_urb = next;
        usb_try_deliver_ctrl(s);
    }
}

static void usb_start_ctrl_urb(ESP32S2UsbOtgState *s, Esp32s2UsbUrb *urb)
{
    if (s->ctrl_urb != NULL) {
        QSIMPLEQ_INSERT_TAIL(&s->ctrl_queue, urb, next);
        return;
    }
    s->ctrl_urb = urb;

    /* Clear any previous EP0 STALL on new SETUP */
    s->in_ep[0].ctl &= ~EPCTL_STALL;
    s->out_ep[0].ctl &= ~EPCTL_STALL;

    uint8_t bm_req_type = urb->setup[0];
    uint16_t w_length = lduw_le_p(urb->setup + 6);
    bool is_in = (bm_req_type & 0x80) != 0;

    usb_rx_push(s, 0, PKTSTS_SETUP_RX, urb->setup, 8);
    usb_rx_push(s, 0, PKTSTS_SETUP_DONE, NULL, 0);

    if (w_length == 0) {
        s->ctrl_stage = CTRL_STATUS_IN;
    } else if (is_in) {
        s->ctrl_stage = CTRL_DATA_IN;
    } else {
        s->ctrl_stage = CTRL_DATA_OUT;
    }
    usb_update_irq(s);
}

static void usb_try_deliver_ctrl(ESP32S2UsbOtgState *s)
{
    if (!s->ctrl_urb) {
        return;
    }
    Esp32s2UsbEp *ep0_out = &s->out_ep[0];

    if (s->ctrl_stage == CTRL_DATA_OUT) {
        if ((ep0_out->ctl & EPCTL_EPENA) && !(ep0_out->ctl & EPCTL_STALL)) {
            uint32_t rem = s->ctrl_urb->transfer_len - s->ctrl_urb->delivered;
            uint32_t mps = ep_mps(ep0_out, 0);
            uint32_t chunk = MIN(rem, mps);
            usb_rx_push(s, 0, PKTSTS_RX_DATA,
                        s->ctrl_urb->buf + s->ctrl_urb->delivered,
                        (uint16_t)chunk);
            usb_rx_push(s, 0, PKTSTS_RX_COMPLETE, NULL, 0);
            s->ctrl_urb->delivered += chunk;
            s->ctrl_urb->actual_len = s->ctrl_urb->delivered;
            if (s->ctrl_urb->delivered >= s->ctrl_urb->transfer_len) {
                s->ctrl_stage = CTRL_STATUS_IN;
            }
            usb_update_irq(s);
        }
    } else if (s->ctrl_stage == CTRL_STATUS_OUT) {
        if (ep0_out->ctl & EPCTL_EPENA) {
            usb_rx_push(s, 0, PKTSTS_RX_DATA, NULL, 0);
            usb_rx_push(s, 0, PKTSTS_RX_COMPLETE, NULL, 0);
            usb_finish_ctrl_urb(s, 0);
            usb_update_irq(s);
        }
    }
}

static void usb_out_timer_cb(void *opaque)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);
    for (int ep = 1; ep < ESP32S2_USB_NUM_EPS; ep++) {
        usb_try_deliver_out(s, ep);
    }
}

static void usb_schedule_out_delivery(ESP32S2UsbOtgState *s)
{
    /* Pace consecutive OUT packets by 150 us so guest polling loops can drain RX */
    if (!timer_pending(&s->out_timer)) {
        timer_mod_ns(&s->out_timer,
                     qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + 150000);
    }
}

static void usb_try_deliver_out(ESP32S2UsbOtgState *s, int ep)
{
    if (ep <= 0 || ep >= ESP32S2_USB_NUM_EPS) {
        return;
    }
    Esp32s2UsbEp *e = &s->out_ep[ep];

    while (!QSIMPLEQ_EMPTY(&e->pending_urbs)) {
        if (e->ctl & EPCTL_STALL) {
            Esp32s2UsbUrb *urb = QSIMPLEQ_FIRST(&e->pending_urbs);
            QSIMPLEQ_REMOVE_HEAD(&e->pending_urbs, next);
            usbip_send_ret_submit(s, urb, USBIP_EPIPE);
            urb_free(urb);
            continue;
        }
        if (!(e->ctl & EPCTL_EPENA) || (e->ctl & EPCTL_NAKSTS)) {
            break;
        }

        Esp32s2UsbUrb *urb = QSIMPLEQ_FIRST(&e->pending_urbs);
        uint32_t mps = ep_mps(e, ep);
        uint32_t guest_rem = ep_tsiz_bytes(e, ep);
        uint32_t guest_pkts = ep_tsiz_pktcnt(e, ep);
        if (guest_pkts == 0) {
            guest_pkts = 1;
        }

        bool guest_done = false;
        while (guest_pkts > 0) {
            uint32_t urb_rem = urb->transfer_len - urb->delivered;
            uint32_t chunk = MIN(mps, MIN(urb_rem, guest_rem));

            if (!usb_rx_push(s, (uint8_t)ep, PKTSTS_RX_DATA,
                             urb->buf ? urb->buf + urb->delivered : NULL,
                             (uint16_t)chunk)) {
                return;
            }
            urb->delivered += chunk;
            urb->actual_len = urb->delivered;
            guest_rem -= chunk;
            guest_pkts--;

            bool short_pkt = (chunk < mps);
            bool urb_done = (urb->delivered >= urb->transfer_len);
            if (short_pkt || guest_rem == 0 || guest_pkts == 0 || urb_done) {
                if (short_pkt || guest_rem == 0 || guest_pkts == 0) {
                    guest_done = true;
                }
                if (urb_done) {
                    QSIMPLEQ_REMOVE_HEAD(&e->pending_urbs, next);
                    usbip_send_ret_submit(s, urb, 0);
                    urb_free(urb);
                    /* If URB ended on exact MPS multiple, still finish guest xfer if it was waiting for this URB */
                    guest_done = true;
                }
                break;
            }
        }

        if (guest_done) {
            usb_rx_push(s, (uint8_t)ep, PKTSTS_RX_COMPLETE, NULL, 0);
            /* Pause further delivery until guest pops RX_COMPLETE and re-enables EP */
            e->ctl &= ~EPCTL_EPENA;
            break;
        }
    }
    usb_update_irq(s);
}

static void usb_try_complete_in(ESP32S2UsbOtgState *s, int ep)
{
    if (ep <= 0 || ep >= ESP32S2_USB_NUM_EPS) {
        return;
    }
    Esp32s2UsbEp *e = &s->in_ep[ep];
    uint32_t mps = ep_mps(e, ep);

    while (!QSIMPLEQ_EMPTY(&e->pending_urbs)) {
        if (e->ctl & EPCTL_STALL) {
            Esp32s2UsbUrb *urb = QSIMPLEQ_FIRST(&e->pending_urbs);
            QSIMPLEQ_REMOVE_HEAD(&e->pending_urbs, next);
            usbip_send_ret_submit(s, urb, USBIP_EPIPE);
            urb_free(urb);
            continue;
        }
        if (QSIMPLEQ_EMPTY(&e->in_ready)) {
            break;
        }

        Esp32s2UsbUrb *urb = QSIMPLEQ_FIRST(&e->pending_urbs);
        bool done = false;
        while (!QSIMPLEQ_EMPTY(&e->in_ready)) {
            Esp32s2UsbInPkt *pkt = QSIMPLEQ_FIRST(&e->in_ready);
            uint32_t space = urb->transfer_len - urb->actual_len;
            uint32_t copy = MIN(space, (uint32_t)pkt->len);
            if (copy > 0 && urb->buf) {
                memcpy(urb->buf + urb->actual_len, pkt->data, copy);
                urb->actual_len += copy;
            }
            bool short_pkt = (pkt->len < mps);
            QSIMPLEQ_REMOVE_HEAD(&e->in_ready, next);
            g_free(pkt);

            if (short_pkt || urb->actual_len >= urb->transfer_len) {
                done = true;
                break;
            }
        }
        if (done) {
            QSIMPLEQ_REMOVE_HEAD(&e->pending_urbs, next);
            usbip_send_ret_submit(s, urb, 0);
            urb_free(urb);
        }
    }
}

static void usb_ep_in_commit(ESP32S2UsbOtgState *s, int ep)
{
    Esp32s2UsbEp *e = &s->in_ep[ep];
    uint32_t total = e->tx_len;
    uint32_t mps = ep_mps(e, ep);

    e->tx_active = false;
    e->tx_len = 0;
    e->tx_expected = 0;
    ep_tsiz_set(e, ep, 0, 0);
    e->ctl &= ~EPCTL_EPENA;
    e->intr |= DEPINT_XFRC;

    if (ep == 0) {
        if (s->ctrl_urb) {
            if (s->ctrl_stage == CTRL_STATUS_IN) {
                usb_finish_ctrl_urb(s, 0);
            } else if (s->ctrl_stage == CTRL_DATA_IN) {
                uint32_t space = s->ctrl_urb->transfer_len - s->ctrl_urb->actual_len;
                uint32_t copy = MIN(space, total);
                if (copy > 0 && s->ctrl_urb->buf) {
                    memcpy(s->ctrl_urb->buf + s->ctrl_urb->actual_len, e->tx_buf, copy);
                    s->ctrl_urb->actual_len += copy;
                }
                if (total < mps || s->ctrl_urb->actual_len >= s->ctrl_urb->transfer_len) {
                    s->ctrl_stage = CTRL_STATUS_OUT;
                    usb_try_deliver_ctrl(s);
                }
            }
        }
    } else {
        if (total == 0) {
            Esp32s2UsbInPkt *pkt = g_new0(Esp32s2UsbInPkt, 1);
            pkt->len = 0;
            QSIMPLEQ_INSERT_TAIL(&e->in_ready, pkt, next);
        } else {
            uint32_t off = 0;
            while (off < total) {
                uint32_t chunk = MIN(mps, total - off);
                Esp32s2UsbInPkt *pkt = g_new0(Esp32s2UsbInPkt, 1);
                pkt->len = (uint16_t)chunk;
                memcpy(pkt->data, e->tx_buf + off, chunk);
                QSIMPLEQ_INSERT_TAIL(&e->in_ready, pkt, next);
                off += chunk;
            }
        }
        usb_try_complete_in(s, ep);
    }

    usb_update_irq(s);
}

/* --- USB/IP TCP server handling --- */

static void usb_clear_all_queues(ESP32S2UsbOtgState *s)
{
    s->rx_head = s->rx_tail = s->rx_count = 0;
    s->cur_rx_valid = false;
    s->cur_rx_pos = 0;

    urb_free(s->ctrl_urb);
    s->ctrl_urb = NULL;
    s->ctrl_stage = CTRL_IDLE;
    while (!QSIMPLEQ_EMPTY(&s->ctrl_queue)) {
        Esp32s2UsbUrb *u = QSIMPLEQ_FIRST(&s->ctrl_queue);
        QSIMPLEQ_REMOVE_HEAD(&s->ctrl_queue, next);
        urb_free(u);
    }

    for (int ep = 0; ep < ESP32S2_USB_NUM_EPS; ep++) {
        s->in_ep[ep].tx_active = false;
        s->in_ep[ep].tx_len = 0;
        s->in_ep[ep].tx_expected = 0;
        while (!QSIMPLEQ_EMPTY(&s->in_ep[ep].in_ready)) {
            Esp32s2UsbInPkt *p = QSIMPLEQ_FIRST(&s->in_ep[ep].in_ready);
            QSIMPLEQ_REMOVE_HEAD(&s->in_ep[ep].in_ready, next);
            g_free(p);
        }
        while (!QSIMPLEQ_EMPTY(&s->in_ep[ep].pending_urbs)) {
            Esp32s2UsbUrb *u = QSIMPLEQ_FIRST(&s->in_ep[ep].pending_urbs);
            QSIMPLEQ_REMOVE_HEAD(&s->in_ep[ep].pending_urbs, next);
            urb_free(u);
        }
        while (!QSIMPLEQ_EMPTY(&s->out_ep[ep].pending_urbs)) {
            Esp32s2UsbUrb *u = QSIMPLEQ_FIRST(&s->out_ep[ep].pending_urbs);
            QSIMPLEQ_REMOVE_HEAD(&s->out_ep[ep].pending_urbs, next);
            urb_free(u);
        }
    }
}

static void usbip_disconnect_client(ESP32S2UsbOtgState *s)
{
    if (s->client_watch) {
        g_source_remove(s->client_watch);
        s->client_watch = 0;
    }
    if (s->client) {
        qio_channel_close(QIO_CHANNEL(s->client), NULL);
        object_unref(OBJECT(s->client));
        s->client = NULL;
    }
    s->client_state = USBIP_CLIENT_NONE;
    s->tcp_rx_len = 0;
    usb_clear_all_queues(s);
}

static void usbip_handle_unlink(ESP32S2UsbOtgState *s, uint32_t seqnum,
                                uint32_t unlink_seqnum)
{
    /* Search ctrl_urb / ctrl_queue / all EP pending queues */
    if (s->ctrl_urb && s->ctrl_urb->seqnum == unlink_seqnum) {
        urb_free(s->ctrl_urb);
        s->ctrl_urb = NULL;
        s->ctrl_stage = CTRL_IDLE;
        usbip_send_ret_unlink(s, seqnum, USBIP_ECONNRESET);
        return;
    }

    for (int ep = 1; ep < ESP32S2_USB_NUM_EPS; ep++) {
        Esp32s2UsbEp *eps[2] = { &s->in_ep[ep], &s->out_ep[ep] };
        for (int d = 0; d < 2; d++) {
            Esp32s2UsbUrb *u;
            QSIMPLEQ_FOREACH(u, &eps[d]->pending_urbs, next) {
                if (u->seqnum == unlink_seqnum) {
                    QSIMPLEQ_REMOVE(&eps[d]->pending_urbs, u,
                                    Esp32s2UsbUrb, next);
                    urb_free(u);
                    usbip_send_ret_unlink(s, seqnum, USBIP_ECONNRESET);
                    return;
                }
            }
        }
    }
    usbip_send_ret_unlink(s, seqnum, 0);
}

static void usbip_process_rx(ESP32S2UsbOtgState *s)
{
    while (s->client && s->tcp_rx_len > 0) {
        if (s->client_state == USBIP_CLIENT_HANDSHAKE) {
            if (s->tcp_rx_len < 8) {
                return;
            }
            uint16_t ver = lduw_be_p(s->tcp_rx + 0);
            uint16_t code = lduw_be_p(s->tcp_rx + 2);
            (void)ver;

            if (code == OP_REQ_DEVLIST) {
                memmove(s->tcp_rx, s->tcp_rx + 8, s->tcp_rx_len - 8);
                s->tcp_rx_len -= 8;

                bool attached = !(s->dctl & DCTL_SDIS);
                uint8_t hdr[12];
                stw_be_p(hdr + 0, USBIP_VERSION);
                stw_be_p(hdr + 2, OP_REP_DEVLIST);
                stl_be_p(hdr + 4, 0);
                stl_be_p(hdr + 8, attached ? 1 : 0);
                usbip_write_all(s, hdr, sizeof(hdr));
                if (attached) {
                    uint8_t dev[312];
                    usbip_fill_device_info(dev);
                    usbip_write_all(s, dev, sizeof(dev));
                }
                /* DEVLIST closes after reply */
                usbip_disconnect_client(s);
                return;
            } else if (code == OP_REQ_IMPORT) {
                if (s->tcp_rx_len < 40) {
                    return;
                }
                char busid[33];
                memcpy(busid, s->tcp_rx + 8, 32);
                busid[32] = '\0';
                memmove(s->tcp_rx, s->tcp_rx + 40, s->tcp_rx_len - 40);
                s->tcp_rx_len -= 40;

                bool attached = !(s->dctl & DCTL_SDIS);
                uint8_t hdr[8];
                stw_be_p(hdr + 0, USBIP_VERSION);
                stw_be_p(hdr + 2, OP_REP_IMPORT);
                if (attached && strcmp(busid, "1-1") == 0) {
                    stl_be_p(hdr + 4, 0);
                    uint8_t dev[312];
                    usbip_fill_device_info(dev);
                    if (!usbip_write_all(s, hdr, sizeof(hdr)) ||
                        !usbip_write_all(s, dev, sizeof(dev))) {
                        return;
                    }
                    s->client_state = USBIP_CLIENT_IMPORTED;
                    /* Trigger USB Bus Reset + EnumDone in guest DWC2 */
                    usb_clear_all_queues(s);
                    s->dsts = DSTS_ENUMSPD_FS;
                    s->gintsts |= GINTSTS_USBRST | GINTSTS_ENUMDNE;
                    usb_update_irq(s);
                } else {
                    stl_be_p(hdr + 4, 1); /* error */
                    usbip_write_all(s, hdr, sizeof(hdr));
                    usbip_disconnect_client(s);
                    return;
                }
            } else {
                usbip_disconnect_client(s);
                return;
            }
        } else if (s->client_state == USBIP_CLIENT_IMPORTED) {
            if (s->tcp_rx_len < 48) {
                return;
            }
            uint32_t cmd = ldl_be_p(s->tcp_rx + 0);
            uint32_t seqnum = ldl_be_p(s->tcp_rx + 4);

            if (cmd == USBIP_CMD_UNLINK) {
                uint32_t unlink_seq = ldl_be_p(s->tcp_rx + 20);
                memmove(s->tcp_rx, s->tcp_rx + 48, s->tcp_rx_len - 48);
                s->tcp_rx_len -= 48;
                usbip_handle_unlink(s, seqnum, unlink_seq);
                continue;
            }
            if (cmd != USBIP_CMD_SUBMIT) {
                usbip_disconnect_client(s);
                return;
            }

            uint32_t direction = ldl_be_p(s->tcp_rx + 12);
            uint32_t ep = ldl_be_p(s->tcp_rx + 16);
            uint32_t xfer_len = ldl_be_p(s->tcp_rx + 24);
            size_t payload = (direction == 0) ? xfer_len : 0;
            size_t frame_len = 48 + payload;
            if (s->tcp_rx_len < frame_len) {
                return;
            }

            Esp32s2UsbUrb *urb = g_new0(Esp32s2UsbUrb, 1);
            urb->seqnum = seqnum;
            urb->devid = ldl_be_p(s->tcp_rx + 8);
            urb->direction = direction;
            urb->ep = ep;
            urb->transfer_flags = ldl_be_p(s->tcp_rx + 20);
            urb->transfer_len = xfer_len;
            memcpy(urb->setup, s->tcp_rx + 40, 8);
            if (xfer_len > 0) {
                urb->buf = g_malloc0(xfer_len);
                if (direction == 0) {
                    memcpy(urb->buf, s->tcp_rx + 48, xfer_len);
                }
            }

            memmove(s->tcp_rx, s->tcp_rx + frame_len, s->tcp_rx_len - frame_len);
            s->tcp_rx_len -= frame_len;

            if (ep == 0) {
                usb_start_ctrl_urb(s, urb);
            } else if (ep < ESP32S2_USB_NUM_EPS) {
                if (direction == 0) {
                    QSIMPLEQ_INSERT_TAIL(&s->out_ep[ep].pending_urbs, urb, next);
                    usb_try_deliver_out(s, (int)ep);
                } else {
                    QSIMPLEQ_INSERT_TAIL(&s->in_ep[ep].pending_urbs, urb, next);
                    usb_try_complete_in(s, (int)ep);
                }
            } else {
                usbip_send_ret_submit(s, urb, USBIP_EPIPE);
                urb_free(urb);
            }
        }
    }
}

static gboolean usbip_client_read_cb(QIOChannel *ioc, GIOCondition cond,
                                     gpointer opaque)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);

    if (cond & (G_IO_HUP | G_IO_ERR)) {
        usbip_disconnect_client(s);
        return G_SOURCE_REMOVE;
    }

    uint8_t tmp[4096];
    ssize_t n = qio_channel_read(ioc, (char *)tmp, sizeof(tmp), NULL);
    if (n == QIO_CHANNEL_ERR_BLOCK) {
        return G_SOURCE_CONTINUE;
    }
    if (n <= 0) {
        usbip_disconnect_client(s);
        return G_SOURCE_REMOVE;
    }

    if (s->tcp_rx_len + (size_t)n > s->tcp_rx_cap) {
        s->tcp_rx_cap = MAX(s->tcp_rx_cap * 2, s->tcp_rx_len + (size_t)n);
        s->tcp_rx = g_realloc(s->tcp_rx, s->tcp_rx_cap);
    }
    memcpy(s->tcp_rx + s->tcp_rx_len, tmp, (size_t)n);
    s->tcp_rx_len += (size_t)n;

    usbip_process_rx(s);
    return s->client ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static void usbip_accept_cb(QIONetListener *listener, QIOChannelSocket *sioc,
                            gpointer opaque)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);

    /* If an old client is connected, replace it cleanly */
    if (s->client) {
        usbip_disconnect_client(s);
    }

    object_ref(OBJECT(sioc));
    qio_channel_set_blocking(QIO_CHANNEL(sioc), false, NULL);
    qio_channel_set_delay(QIO_CHANNEL(sioc), false);
    s->client = sioc;
    s->client_state = USBIP_CLIENT_HANDSHAKE;
    s->tcp_rx_len = 0;
    s->client_watch = qio_channel_add_watch(QIO_CHANNEL(sioc),
                                            G_IO_IN | G_IO_HUP | G_IO_ERR,
                                            usbip_client_read_cb, s, NULL);
}

/* --- DWC2 MMIO handlers --- */

static uint64_t esp32s2_usb_otg_read(void *opaque, hwaddr addr,
                                     unsigned int size)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);

    /* DFIFO read (any EP window reads from shared RX FIFO) */
    if (addr >= A_DFIFO_BASE &&
        addr < A_DFIFO_BASE + ESP32S2_USB_NUM_EPS * A_DFIFO_STRIDE) {
        uint32_t word = 0;
        if (s->cur_rx_valid && s->cur_rx_pos < s->cur_rx.bcnt) {
            for (int i = 0; i < 4; i++) {
                if (s->cur_rx_pos + i < s->cur_rx.bcnt) {
                    word |= ((uint32_t)s->cur_rx.data[s->cur_rx_pos + i]) << (8 * i);
                }
            }
            s->cur_rx_pos += 4;
            if (s->cur_rx_pos >= s->cur_rx.bcnt) {
                s->cur_rx_valid = false;
            }
        }
        return word;
    }

    /* Device IN EP registers */
    if (addr >= A_DIEP_BASE &&
        addr < A_DIEP_BASE + ESP32S2_USB_NUM_EPS * A_EP_STRIDE) {
        int ep = (addr - A_DIEP_BASE) / A_EP_STRIDE;
        hwaddr reg = (addr - A_DIEP_BASE) % A_EP_STRIDE;
        switch (reg) {
        case 0x00: return s->in_ep[ep].ctl;
        case 0x08: return usb_diepint_eff(s, ep);
        case 0x10: return s->in_ep[ep].tsiz;
        case 0x14: return s->in_ep[ep].dma;
        case 0x18: return 64; /* DTXFSTS: 64 32-bit words (256 bytes) free */
        default:   return 0;
        }
    }

    /* Device OUT EP registers */
    if (addr >= A_DOEP_BASE &&
        addr < A_DOEP_BASE + ESP32S2_USB_NUM_EPS * A_EP_STRIDE) {
        int ep = (addr - A_DOEP_BASE) / A_EP_STRIDE;
        hwaddr reg = (addr - A_DOEP_BASE) % A_EP_STRIDE;
        switch (reg) {
        case 0x00: return s->out_ep[ep].ctl;
        case 0x08: return s->out_ep[ep].intr;
        case 0x10: return s->out_ep[ep].tsiz;
        case 0x14: return s->out_ep[ep].dma;
        default:   return 0;
        }
    }

    if (addr >= A_DIEPTXF_BASE && addr < A_DIEPTXF_BASE + 15 * 4) {
        return s->dieptxf[(addr - A_DIEPTXF_BASE) / 4];
    }

    switch (addr) {
    case A_GOTGCTL:   return s->gotgctl;
    case A_GOTGINT:   return s->gotgint;
    case A_GAHBCFG:   return s->gahbcfg;
    case A_GUSBCFG:   return s->gusbcfg;
    case A_GRSTCTL:   return s->grstctl | GRSTCTL_AHBIDL;
    case A_GINTSTS:   return usb_gintsts_eff(s);
    case A_GINTMSK:   return s->gintmsk;
    case A_GRXSTSR:
        if (s->rx_count == 0) {
            return 0;
        }
        return usb_grxsts_encode(&s->rx_q[s->rx_head]);
    case A_GRXSTSP: {
        if (s->rx_count == 0) {
            return 0;
        }
        Esp32s2UsbRxEvent ev = s->rx_q[s->rx_head];
        s->rx_head = (s->rx_head + 1) % ESP32S2_USB_RX_QUEUE_CAP;
        s->rx_count--;

        if (ev.pktsts == PKTSTS_SETUP_RX || ev.pktsts == PKTSTS_RX_DATA) {
            s->cur_rx = ev;
            s->cur_rx_pos = 0;
            s->cur_rx_valid = (ev.bcnt > 0);
            if (ev.pktsts == PKTSTS_RX_DATA && ev.ep < ESP32S2_USB_NUM_EPS) {
                Esp32s2UsbEp *oe = &s->out_ep[ev.ep];
                uint32_t rem = ep_tsiz_bytes(oe, ev.ep);
                uint32_t pkts = ep_tsiz_pktcnt(oe, ev.ep);
                rem = (rem > ev.bcnt) ? (rem - ev.bcnt) : 0;
                pkts = (pkts > 0) ? (pkts - 1) : 0;
                ep_tsiz_set(oe, ev.ep, rem, pkts);
            }
        } else if (ev.pktsts == PKTSTS_SETUP_DONE) {
            s->out_ep[0].intr |= DOEPINT_SETUP;
        } else if (ev.pktsts == PKTSTS_RX_COMPLETE && ev.ep < ESP32S2_USB_NUM_EPS) {
            s->out_ep[ev.ep].intr |= DEPINT_XFRC;
        }
        usb_update_irq(s);
        return usb_grxsts_encode(&ev);
    }
    case A_GRXFSIZ:   return s->grxfsiz;
    case A_DIEPTXF0:  return s->dieptxf0;
    case A_GNPTXSTS:  return 0x00080040U;
    case A_GUID:      return s->guid;
    case A_GSNPSID:   return DWC2_GSNPSID_VAL;
    case A_GHWCFG1:   return 0;
    case A_GHWCFG2:   return DWC2_GHWCFG2_VAL;
    case A_GHWCFG3:   return DWC2_GHWCFG3_VAL;
    case A_GHWCFG4:   return DWC2_GHWCFG4_VAL;
    case A_GDFIFOCFG: return s->gdfifocfg;
    case A_DCFG:      return s->dcfg;
    case A_DCTL:      return s->dctl;
    case A_DSTS:      return s->dsts;
    case A_DIEPMSK:   return s->diepmsk;
    case A_DOEPMSK:   return s->doepmsk;
    case A_DAINT:     return usb_daint_calc(s);
    case A_DAINTMSK:  return s->daintmsk;
    case A_DIEPEMPMSK:return s->diepempmsk;
    case A_PCGCCTL:   return s->pcgcctl;
    default:          return 0;
    }
}

static void esp32s2_usb_otg_write(void *opaque, hwaddr addr,
                                  uint64_t value, unsigned int size)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);
    uint32_t val = (uint32_t)value;

    /* DFIFO write -> push word into IN EP TX buffer */
    if (addr >= A_DFIFO_BASE &&
        addr < A_DFIFO_BASE + ESP32S2_USB_NUM_EPS * A_EP_STRIDE) {
        /* Handled below with stride A_DFIFO_STRIDE */
    }
    if (addr >= A_DFIFO_BASE &&
        addr < A_DFIFO_BASE + ESP32S2_USB_NUM_EPS * A_DFIFO_STRIDE) {
        int ep = (addr - A_DFIFO_BASE) / A_DFIFO_STRIDE;
        Esp32s2UsbEp *e = &s->in_ep[ep];
        if (!e->tx_active) {
            return;
        }
        uint32_t rem = e->tx_expected - e->tx_len;
        uint32_t n = MIN(4U, rem);
        for (uint32_t i = 0; i < n; i++) {
            if (e->tx_len < sizeof(e->tx_buf)) {
                e->tx_buf[e->tx_len++] = (uint8_t)((val >> (8 * i)) & 0xffU);
            }
        }
        uint32_t new_rem = e->tx_expected - e->tx_len;
        uint32_t mps = ep_mps(e, ep);
        uint32_t new_pkts = new_rem ? ((new_rem + mps - 1) / mps) : 0;
        ep_tsiz_set(e, ep, new_rem, new_pkts);
        if (e->tx_len >= e->tx_expected) {
            usb_ep_in_commit(s, ep);
        }
        return;
    }

    /* Device IN EP registers */
    if (addr >= A_DIEP_BASE &&
        addr < A_DIEP_BASE + ESP32S2_USB_NUM_EPS * A_EP_STRIDE) {
        int ep = (addr - A_DIEP_BASE) / A_EP_STRIDE;
        hwaddr reg = (addr - A_DIEP_BASE) % A_EP_STRIDE;
        Esp32s2UsbEp *e = &s->in_ep[ep];
        switch (reg) {
        case 0x00: { /* DIEPCTL */
            uint32_t ctl = val;
            if (ctl & EPCTL_SNAK) {
                ctl |= EPCTL_NAKSTS;
                e->intr |= DIEPINT_INEPNE;
            }
            if (ctl & EPCTL_CNAK) {
                ctl &= ~EPCTL_NAKSTS;
            }
            ctl &= ~(EPCTL_SNAK | EPCTL_CNAK);
            if (ctl & EPCTL_EPDIS) {
                ctl &= ~(EPCTL_EPDIS | EPCTL_EPENA);
                e->tx_active = false;
                e->tx_len = 0;
                e->intr |= DEPINT_EPDISD;
            }
            e->ctl = ctl;
            if (e->ctl & EPCTL_STALL) {
                if (ep == 0 && s->ctrl_urb) {
                    usb_finish_ctrl_urb(s, USBIP_EPIPE);
                } else {
                    usb_try_complete_in(s, ep);
                }
            } else if (e->ctl & EPCTL_EPENA) {
                uint32_t expected = ep_tsiz_bytes(e, ep);
                e->tx_len = 0;
                e->tx_expected = expected;
                e->tx_active = true;
                if (expected == 0) {
                    /* ZLP completes immediately */
                    usb_ep_in_commit(s, ep);
                }
            }
            break;
        }
        case 0x08: /* DIEPINT (W1C except TXFE) */
            e->intr &= ~(val & ~DIEPINT_TXFE);
            break;
        case 0x10:
            e->tsiz = val;
            break;
        case 0x14:
            e->dma = val;
            break;
        default:
            break;
        }
        usb_update_irq(s);
        return;
    }

    /* Device OUT EP registers */
    if (addr >= A_DOEP_BASE &&
        addr < A_DOEP_BASE + ESP32S2_USB_NUM_EPS * A_EP_STRIDE) {
        int ep = (addr - A_DOEP_BASE) / A_EP_STRIDE;
        hwaddr reg = (addr - A_DOEP_BASE) % A_EP_STRIDE;
        Esp32s2UsbEp *e = &s->out_ep[ep];
        switch (reg) {
        case 0x00: { /* DOEPCTL */
            uint32_t ctl = val;
            if (ctl & EPCTL_SNAK) {
                ctl |= EPCTL_NAKSTS;
            }
            if (ctl & EPCTL_CNAK) {
                ctl &= ~EPCTL_NAKSTS;
            }
            ctl &= ~(EPCTL_SNAK | EPCTL_CNAK);
            if (ctl & EPCTL_EPDIS) {
                ctl &= ~(EPCTL_EPDIS | EPCTL_EPENA);
                e->intr |= DEPINT_EPDISD;
            }
            e->ctl = ctl;
            if (ep == 0) {
                if ((e->ctl & EPCTL_STALL) && s->ctrl_urb) {
                    usb_finish_ctrl_urb(s, USBIP_EPIPE);
                } else {
                    usb_try_deliver_ctrl(s);
                }
            } else {
                if (!QSIMPLEQ_EMPTY(&e->pending_urbs)) {
                    usb_schedule_out_delivery(s);
                }
            }
            break;
        }
        case 0x08: /* DOEPINT (W1C) */
            e->intr &= ~val;
            break;
        case 0x10:
            e->tsiz = val;
            break;
        case 0x14:
            e->dma = val;
            break;
        default:
            break;
        }
        usb_update_irq(s);
        return;
    }

    if (addr >= A_DIEPTXF_BASE && addr < A_DIEPTXF_BASE + 15 * 4) {
        s->dieptxf[(addr - A_DIEPTXF_BASE) / 4] = val;
        return;
    }

    switch (addr) {
    case A_GOTGCTL:
        s->gotgctl = val;
        break;
    case A_GOTGINT:
        s->gotgint &= ~val;
        break;
    case A_GAHBCFG:
        s->gahbcfg = val;
        break;
    case A_GUSBCFG:
        s->gusbcfg = val;
        break;
    case A_GRSTCTL:
        if (val & GRSTCTL_CSRST) {
            s->rx_head = s->rx_tail = s->rx_count = 0;
            s->cur_rx_valid = false;
        }
        if (val & GRSTCTL_RXFFLSH) {
            s->rx_head = s->rx_tail = s->rx_count = 0;
            s->cur_rx_valid = false;
        }
        if (val & GRSTCTL_TXFFLSH) {
            int fnum = (val >> 6) & 0x1f;
            for (int ep = 0; ep < ESP32S2_USB_NUM_EPS; ep++) {
                if (fnum == 0x10 || fnum == ep) {
                    s->in_ep[ep].tx_active = false;
                    s->in_ep[ep].tx_len = 0;
                    while (!QSIMPLEQ_EMPTY(&s->in_ep[ep].in_ready)) {
                        Esp32s2UsbInPkt *p = QSIMPLEQ_FIRST(&s->in_ep[ep].in_ready);
                        QSIMPLEQ_REMOVE_HEAD(&s->in_ep[ep].in_ready, next);
                        g_free(p);
                    }
                }
            }
        }
        s->grstctl = (val & ~(GRSTCTL_CSRST | GRSTCTL_RXFFLSH | GRSTCTL_TXFFLSH)) |
                     GRSTCTL_AHBIDL;
        break;
    case A_GINTSTS:
        /* W1C for non-RO status bits */
        s->gintsts &= ~(val & ~(GINTSTS_RXFLVL | GINTSTS_IEPINT |
                                GINTSTS_OEPINT | GINTSTS_OTGINT |
                                GINTSTS_GINAKEFF | GINTSTS_BOUTNAKEFF));
        break;
    case A_GINTMSK:
        s->gintmsk = val;
        break;
    case A_GRXFSIZ:
        s->grxfsiz = val;
        break;
    case A_DIEPTXF0:
        s->dieptxf0 = val;
        break;
    case A_GUID:
        s->guid = val;
        break;
    case A_GDFIFOCFG:
        s->gdfifocfg = val;
        break;
    case A_DCFG:
        s->dcfg = val;
        break;
    case A_DCTL: {
        bool was_disc = (s->dctl & DCTL_SDIS) != 0;
        if (val & DCTL_SGINAK) {
            s->gintsts |= GINTSTS_GINAKEFF;
        }
        if (val & DCTL_CGINAK) {
            s->gintsts &= ~GINTSTS_GINAKEFF;
        }
        if (val & DCTL_SGONAK) {
            s->gintsts |= GINTSTS_BOUTNAKEFF;
        }
        if (val & DCTL_CGONAK) {
            s->gintsts &= ~GINTSTS_BOUTNAKEFF;
        }
        s->dctl = val & ~(DCTL_SGINAK | DCTL_CGINAK | DCTL_SGONAK | DCTL_CGONAK);
        bool now_disc = (s->dctl & DCTL_SDIS) != 0;
        if (!was_disc && now_disc && s->client) {
            usbip_disconnect_client(s);
        }
        break;
    }
    case A_DIEPMSK:
        s->diepmsk = val;
        break;
    case A_DOEPMSK:
        s->doepmsk = val;
        break;
    case A_DAINTMSK:
        s->daintmsk = val;
        break;
    case A_DIEPEMPMSK:
        s->diepempmsk = val;
        break;
    case A_PCGCCTL:
        s->pcgcctl = val;
        break;
    default:
        break;
    }

    usb_update_irq(s);
}

static const MemoryRegionOps esp32s2_usb_otg_ops = {
    .read = esp32s2_usb_otg_read,
    .write = esp32s2_usb_otg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t esp32s2_usb_wrap_read(void *opaque, hwaddr addr,
                                      unsigned int size)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);
    if (addr < sizeof(s->wrap_regs)) {
        return s->wrap_regs[addr / 4];
    }
    return 0;
}

static void esp32s2_usb_wrap_write(void *opaque, hwaddr addr,
                                   uint64_t value, unsigned int size)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(opaque);
    if (addr < sizeof(s->wrap_regs)) {
        s->wrap_regs[addr / 4] = (uint32_t)value;
    }
}

static const MemoryRegionOps esp32s2_usb_wrap_ops = {
    .read = esp32s2_usb_wrap_read,
    .write = esp32s2_usb_wrap_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32s2_usb_otg_reset_hold(Object *obj, ResetType type)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(obj);

    timer_del(&s->out_timer);
    usbip_disconnect_client(s);

    s->gotgctl = 0;
    s->gotgint = 0;
    s->gahbcfg = 0;
    s->gusbcfg = 0x1400U;
    s->grstctl = GRSTCTL_AHBIDL;
    s->gintsts = 0;
    s->gintmsk = 0;
    s->grxfsiz = 0x100;
    s->dieptxf0 = 0x00400100U;
    memset(s->dieptxf, 0, sizeof(s->dieptxf));
    s->guid = 0;
    s->gdfifocfg = (256U << 16) | 256U;

    s->dcfg = 0x3U; /* FS */
    s->dctl = DCTL_SDIS; /* Soft-disconnected until guest firmware attaches */
    s->dsts = DSTS_ENUMSPD_FS;
    s->diepmsk = 0;
    s->doepmsk = 0;
    s->daintmsk = 0;
    s->diepempmsk = 0;
    s->pcgcctl = 0;
    memset(s->wrap_regs, 0, sizeof(s->wrap_regs));

    for (int ep = 0; ep < ESP32S2_USB_NUM_EPS; ep++) {
        s->in_ep[ep].ctl = (ep == 0) ? EPCTL_USBAEP : 0;
        s->in_ep[ep].intr = 0;
        s->in_ep[ep].tsiz = 0;
        s->in_ep[ep].dma = 0;
        s->out_ep[ep].ctl = (ep == 0) ? EPCTL_USBAEP : 0;
        s->out_ep[ep].intr = 0;
        s->out_ep[ep].tsiz = 0;
        s->out_ep[ep].dma = 0;
    }

    qemu_set_irq(s->irq, 0);
}

static void esp32s2_usb_otg_realize(DeviceState *dev, Error **errp)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(dev);

    if (s->usbip_port != 0) {
        g_autofree char *port_str = g_strdup_printf("%u", s->usbip_port);
        SocketAddress addr = {
            .type = SOCKET_ADDRESS_TYPE_INET,
            .u.inet = {
                .host = (char *)"127.0.0.1",
                .port = port_str,
            },
        };
        s->listener = qio_net_listener_new();
        qio_net_listener_set_name(s->listener, "esp32s2-usbip");
        if (qio_net_listener_open_sync(s->listener, &addr, 1, errp) < 0) {
            object_unref(OBJECT(s->listener));
            s->listener = NULL;
            return;
        }
        qio_net_listener_set_client_func(s->listener, usbip_accept_cb, s, NULL);
    }
}

static void esp32s2_usb_otg_init(Object *obj)
{
    ESP32S2UsbOtgState *s = ESP32S2_USB_OTG(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    QSIMPLEQ_INIT(&s->ctrl_queue);
    for (int ep = 0; ep < ESP32S2_USB_NUM_EPS; ep++) {
        QSIMPLEQ_INIT(&s->in_ep[ep].in_ready);
        QSIMPLEQ_INIT(&s->in_ep[ep].pending_urbs);
        QSIMPLEQ_INIT(&s->out_ep[ep].pending_urbs);
    }

    memory_region_init_io(&s->iomem, obj, &esp32s2_usb_otg_ops, s,
                          TYPE_ESP32S2_USB_OTG, ESP32S2_USB_OTG_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    memory_region_init_io(&s->wrap_iomem, obj, &esp32s2_usb_wrap_ops, s,
                          TYPE_ESP32S2_USB_OTG ".wrap", ESP32S2_USB_WRAP_SIZE);
    sysbus_init_mmio(sbd, &s->wrap_iomem);

    sysbus_init_irq(sbd, &s->irq);
    timer_init_ns(&s->out_timer, QEMU_CLOCK_REALTIME, usb_out_timer_cb, s);
}

static Property esp32s2_usb_otg_properties[] = {
    DEFINE_PROP_UINT16("usbip-port", ESP32S2UsbOtgState, usbip_port, 0),
    DEFINE_PROP_END_OF_LIST(),
};

static void esp32s2_usb_otg_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = esp32s2_usb_otg_realize;
    rc->phases.hold = esp32s2_usb_otg_reset_hold;
    device_class_set_props(dc, esp32s2_usb_otg_properties);
}

static const TypeInfo esp32s2_usb_otg_info = {
    .name = TYPE_ESP32S2_USB_OTG,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(ESP32S2UsbOtgState),
    .instance_init = esp32s2_usb_otg_init,
    .class_init = esp32s2_usb_otg_class_init,
};

static void esp32s2_usb_otg_register_types(void)
{
    type_register_static(&esp32s2_usb_otg_info);
}

type_init(esp32s2_usb_otg_register_types)
