/*
 * ESP32-S2 native USB OTG (Synopsys DWC2 device mode) + USB/IP backend
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "hw/sysbus.h"
#include "hw/hw.h"
#include "io/net-listener.h"
#include "io/channel-socket.h"
#include "qemu/queue.h"
#include "qemu/timer.h"

#define TYPE_ESP32S2_USB_OTG "esp32s2.usb-otg"
#define ESP32S2_USB_OTG(obj) \
    OBJECT_CHECK(ESP32S2UsbOtgState, (obj), TYPE_ESP32S2_USB_OTG)

#define ESP32S2_USB_OTG_BASE        0x60080000U
#define ESP32S2_USB_OTG_SIZE        0x40000U
#define ESP32S2_USB_WRAP_BASE       0x3F439000U
#define ESP32S2_USB_WRAP_SIZE       0x1000U

#define ESP32S2_USB_NUM_EPS         7
#define ESP32S2_USB_RX_QUEUE_CAP    256
#define ESP32S2_USB_PKT_MAX         64

typedef struct Esp32s2UsbRxEvent {
    uint8_t ep;
    uint8_t pktsts;
    uint16_t bcnt;
    uint8_t data[ESP32S2_USB_PKT_MAX];
} Esp32s2UsbRxEvent;

typedef struct Esp32s2UsbInPkt {
    uint16_t len;
    uint8_t data[ESP32S2_USB_PKT_MAX];
    QSIMPLEQ_ENTRY(Esp32s2UsbInPkt) next;
} Esp32s2UsbInPkt;

typedef struct Esp32s2UsbUrb {
    uint32_t seqnum;
    uint32_t devid;
    uint32_t direction;     /* 0 = OUT, 1 = IN */
    uint32_t ep;
    uint32_t transfer_flags;
    uint32_t transfer_len;
    uint8_t setup[8];

    uint8_t *buf;
    uint32_t actual_len;
    uint32_t delivered;     /* OUT bytes already pushed to guest */

    QSIMPLEQ_ENTRY(Esp32s2UsbUrb) next;
} Esp32s2UsbUrb;

typedef struct Esp32s2UsbEp {
    uint32_t ctl;
    uint32_t intr;
    uint32_t tsiz;
    uint32_t dma;

    /* Active guest IN TX assembly buffer (from DFIFO writes) */
    uint8_t tx_buf[8192];
    uint32_t tx_len;
    uint32_t tx_expected;
    bool tx_active;

    /* Guest-produced IN packets waiting for host IN URBs */
    QSIMPLEQ_HEAD(, Esp32s2UsbInPkt) in_ready;

    /* Pending USB/IP URBs for this endpoint */
    QSIMPLEQ_HEAD(, Esp32s2UsbUrb) pending_urbs;
} Esp32s2UsbEp;

typedef enum Esp32s2CtrlStage {
    CTRL_IDLE = 0,
    CTRL_DATA_IN,
    CTRL_DATA_OUT,
    CTRL_STATUS_IN,
    CTRL_STATUS_OUT,
} Esp32s2CtrlStage;

typedef enum Esp32s2UsbipClientState {
    USBIP_CLIENT_NONE = 0,
    USBIP_CLIENT_HANDSHAKE,
    USBIP_CLIENT_IMPORTED,
} Esp32s2UsbipClientState;

typedef struct ESP32S2UsbOtgState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    MemoryRegion wrap_iomem;
    qemu_irq irq;

    /* Properties */
    uint16_t usbip_port;

    /* DWC2 global registers */
    uint32_t gotgctl;
    uint32_t gotgint;
    uint32_t gahbcfg;
    uint32_t gusbcfg;
    uint32_t grstctl;
    uint32_t gintsts;
    uint32_t gintmsk;
    uint32_t grxfsiz;
    uint32_t dieptxf0;
    uint32_t dieptxf[15];
    uint32_t guid;
    uint32_t gdfifocfg;

    /* DWC2 device registers */
    uint32_t dcfg;
    uint32_t dctl;
    uint32_t dsts;
    uint32_t diepmsk;
    uint32_t doepmsk;
    uint32_t daintmsk;
    uint32_t diepempmsk;
    uint32_t pcgcctl;

    /* USB_WRAP registers */
    uint32_t wrap_regs[64];

    /* Endpoints */
    Esp32s2UsbEp in_ep[ESP32S2_USB_NUM_EPS];
    Esp32s2UsbEp out_ep[ESP32S2_USB_NUM_EPS];

    /* Shared RX status + data FIFO queue */
    Esp32s2UsbRxEvent rx_q[ESP32S2_USB_RX_QUEUE_CAP];
    uint32_t rx_head;
    uint32_t rx_tail;
    uint32_t rx_count;
    Esp32s2UsbRxEvent cur_rx;
    uint32_t cur_rx_pos;
    bool cur_rx_valid;

    /* EP0 control transfer state */
    Esp32s2UsbUrb *ctrl_urb;
    Esp32s2CtrlStage ctrl_stage;
    QSIMPLEQ_HEAD(, Esp32s2UsbUrb) ctrl_queue;

    /* USB/IP TCP server state */
    QIONetListener *listener;
    QIOChannelSocket *client;
    guint client_watch;
    Esp32s2UsbipClientState client_state;
    uint8_t *tcp_rx;
    size_t tcp_rx_len;
    size_t tcp_rx_cap;

    /* Pacing timer for multi-packet OUT delivery so guest main loops can drain RX */
    QEMUTimer out_timer;
} ESP32S2UsbOtgState;
