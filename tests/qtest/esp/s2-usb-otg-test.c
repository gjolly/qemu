/*
 * ESP32-S2 native USB OTG (DWC2 device mode) + USB/IP qtest.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "esp-qtest.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#define S2_USB_BASE         0x60080000U
#define S2_USB_WRAP_BASE    0x3F439000U
#define S2_INTMATRIX_BASE   0x3F4C2000U
#define S2_INTMATRIX_STS1   (S2_INTMATRIX_BASE + 0x180) /* sources 32..63 */
#define S2_USB_INTR_BIT     (48U - 32U)

#define A_GAHBCFG           (S2_USB_BASE + 0x0008)
#define A_GRSTCTL           (S2_USB_BASE + 0x0010)
#define A_GINTSTS           (S2_USB_BASE + 0x0014)
#define A_GINTMSK           (S2_USB_BASE + 0x0018)
#define A_GRXSTSP           (S2_USB_BASE + 0x0020)
#define A_GSNPSID           (S2_USB_BASE + 0x0040)
#define A_GHWCFG2           (S2_USB_BASE + 0x0048)
#define A_GHWCFG3           (S2_USB_BASE + 0x004C)
#define A_DCTL              (S2_USB_BASE + 0x0804)
#define A_DIEPMSK           (S2_USB_BASE + 0x0810)
#define A_DAINTMSK          (S2_USB_BASE + 0x081C)
#define A_DIEPCTL0          (S2_USB_BASE + 0x0900)
#define A_DIEPINT0          (S2_USB_BASE + 0x0908)
#define A_DIEPTSIZ0         (S2_USB_BASE + 0x0910)
#define A_DIEPCTL1          (S2_USB_BASE + 0x0920)
#define A_DIEPINT1          (S2_USB_BASE + 0x0928)
#define A_DIEPTSIZ1         (S2_USB_BASE + 0x0930)
#define A_DOEPCTL0          (S2_USB_BASE + 0x0B00)
#define A_DOEPTSIZ0         (S2_USB_BASE + 0x0B10)
#define A_DOEPCTL1          (S2_USB_BASE + 0x0B20)
#define A_DOEPTSIZ1         (S2_USB_BASE + 0x0B30)
#define A_DFIFO0            (S2_USB_BASE + 0x1000)
#define A_DFIFO1            (S2_USB_BASE + 0x2000)

static int tcp_connect_localhost(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_cmpint(fd, >=, 0);
    struct sockaddr_in sa = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
    };
    inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    g_assert_cmpint(connect(fd, (struct sockaddr *)&sa, sizeof(sa)), ==, 0);
    return fd;
}

static void send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        g_assert_cmpint(n, >, 0);
        p += n;
        len -= (size_t)n;
    }
}

static void recv_all(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        g_assert_cmpint(n, >, 0);
        p += n;
        len -= (size_t)n;
    }
}

static uint16_t pick_free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    g_assert_cmpint(fd, >=, 0);
    struct sockaddr_in sa = {
        .sin_family = AF_INET,
        .sin_port = 0,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    g_assert_cmpint(bind(fd, (struct sockaddr *)&sa, sizeof(sa)), ==, 0);
    socklen_t slen = sizeof(sa);
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)&sa, &slen), ==, 0);
    uint16_t port = ntohs(sa.sin_port);
    close(fd);
    return port;
}

static void wait_gintsts(QTestState *qts, uint32_t mask)
{
    for (int i = 0; i < 200; i++) {
        if (qtest_readl(qts, A_GINTSTS) & mask) {
            return;
        }
        g_usleep(5000);
    }
    g_assert_true((qtest_readl(qts, A_GINTSTS) & mask) != 0);
}

static void test_s2_usb_otg_usbip(void)
{
    uint16_t port = pick_free_port();
    QTestState *qts = qtest_initf(
        "-machine esp32s2 -global driver=esp32s2.usb-otg,property=usbip-port,value=%u",
        port);

    /* 1. Verify DWC2 identity, Slave-only arch, GRSTCTL, and USB_WRAP R/W */
    g_assert_cmphex(qtest_readl(qts, A_GSNPSID), ==, 0x4F54300AU);
    g_assert_cmphex((qtest_readl(qts, A_GHWCFG2) >> 3) & 3U, ==, 0U); /* Slave-only */
    g_assert_cmphex((qtest_readl(qts, A_GHWCFG3) >> 16) & 0xffffU, ==, 256U);
    g_assert_cmphex(qtest_readl(qts, A_GRSTCTL) & (1U << 31), !=, 0U); /* AHBIDL */
    qtest_writel(qts, A_GRSTCTL, 1U); /* CSRST self-clears */
    g_assert_cmphex(qtest_readl(qts, A_GRSTCTL) & 1U, ==, 0U);
    qtest_writel(qts, S2_USB_WRAP_BASE, 0x12345678U);
    g_assert_cmphex(qtest_readl(qts, S2_USB_WRAP_BASE), ==, 0x12345678U);

    /* Enable global IRQ + USBRST/ENUMDNE/RXFLVL/IEPINT masks */
    qtest_writel(qts, A_GAHBCFG, 1U);
    qtest_writel(qts, A_GINTMSK, (1U << 12) | (1U << 13) | (1U << 4) | (1U << 18));
    qtest_writel(qts, A_DIEPMSK, 1U);
    qtest_writel(qts, A_DAINTMSK, 0x00030003U);

    /* 2. DEVLIST while soft-disconnected (DCTL.SDIS=1) reports 0 devices */
    int fd = tcp_connect_localhost(port);
    uint8_t devlist_req[8] = { 0x01, 0x11, 0x80, 0x05, 0, 0, 0, 0 };
    uint8_t devlist_rep[12];
    send_all(fd, devlist_req, sizeof(devlist_req));
    recv_all(fd, devlist_rep, sizeof(devlist_rep));
    g_assert_cmphex(lduw_be_p(devlist_rep + 2), ==, 0x0005);
    g_assert_cmpuint(ldl_be_p(devlist_rep + 8), ==, 0U);
    close(fd);

    /* 3. Guest clears DCTL.SDIS -> DEVLIST reports 1 device ("1-1") */
    qtest_writel(qts, A_DCTL, 0U);
    fd = tcp_connect_localhost(port);
    send_all(fd, devlist_req, sizeof(devlist_req));
    recv_all(fd, devlist_rep, sizeof(devlist_rep));
    g_assert_cmpuint(ldl_be_p(devlist_rep + 8), ==, 1U);
    uint8_t devinfo[312];
    recv_all(fd, devinfo, sizeof(devinfo));
    g_assert_cmpstr((char *)devinfo + 256, ==, "1-1");
    close(fd);

    /* 4. IMPORT "1-1" triggers USBRST + ENUMDNE + INTMATRIX bit 48 */
    fd = tcp_connect_localhost(port);
    uint8_t import_req[40] = { 0x01, 0x11, 0x80, 0x03, 0, 0, 0, 0 };
    memcpy(import_req + 8, "1-1", 4);
    send_all(fd, import_req, sizeof(import_req));
    uint8_t import_rep[8 + 312];
    recv_all(fd, import_rep, sizeof(import_rep));
    g_assert_cmphex(lduw_be_p(import_rep + 2), ==, 0x0003);
    g_assert_cmpuint(ldl_be_p(import_rep + 4), ==, 0U);

    wait_gintsts(qts, (1U << 12) | (1U << 13));
    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STS1) & (1U << S2_USB_INTR_BIT),
                    !=, 0U);
    qtest_writel(qts, A_GINTSTS, (1U << 12) | (1U << 13));

    /* 5. EP0 GET_DESCRIPTOR via USBIP_CMD_SUBMIT -> guest answers via DWC2 DFIFO */
    uint8_t submit[48];
    memset(submit, 0, sizeof(submit));
    stl_be_p(submit + 0, 1);    /* USBIP_CMD_SUBMIT */
    stl_be_p(submit + 4, 100);  /* seqnum */
    stl_be_p(submit + 12, 1);   /* direction = IN */
    stl_be_p(submit + 16, 0);   /* ep = 0 */
    stl_be_p(submit + 24, 18);  /* transfer_buffer_length = 18 */
    /* SETUP: GET_DESCRIPTOR(Device, 18 bytes) */
    uint8_t setup_pkt[8] = { 0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 18, 0 };
    memcpy(submit + 40, setup_pkt, 8);
    send_all(fd, submit, sizeof(submit));

    wait_gintsts(qts, 1U << 4); /* RXFLVL */
    uint32_t grx1 = qtest_readl(qts, A_GRXSTSP);
    g_assert_cmpuint((grx1 >> 17) & 0xfU, ==, 6U); /* SETUP_RX */
    g_assert_cmpuint((grx1 >> 4) & 0x7ffU, ==, 8U);
    uint32_t s0 = qtest_readl(qts, A_DFIFO0);
    uint32_t s1 = qtest_readl(qts, A_DFIFO0);
    g_assert_cmphex(s0, ==, ldl_le_p(setup_pkt));
    g_assert_cmphex(s1, ==, ldl_le_p(setup_pkt + 4));
    uint32_t grx2 = qtest_readl(qts, A_GRXSTSP);
    g_assert_cmpuint((grx2 >> 17) & 0xfU, ==, 4U); /* SETUP_DONE */

    /* Guest writes 18-byte generic test device descriptor (VID 0x1234, PID 0x5678) to EP0 IN */
    uint8_t dev_desc[20] = {
        18, 1, 0x10, 0x02, 0, 0, 0, 64,
        0x34, 0x12, 0x78, 0x56, 0x00, 0x01, 1, 2, 3, 1, 0, 0
    };
    qtest_writel(qts, A_DIEPTSIZ0, (1U << 19) | 18U);
    qtest_writel(qts, A_DIEPCTL0, (1U << 31) | (1U << 26) | (1U << 15));
    for (int i = 0; i < 5; i++) {
        qtest_writel(qts, A_DFIFO0, ldl_le_p(dev_desc + i * 4));
    }
    g_assert_cmphex(qtest_readl(qts, A_DIEPINT0) & 1U, ==, 1U); /* XFRC */
    qtest_writel(qts, A_DIEPINT0, 1U);

    /* Guest arms EP0 OUT for status ZLP */
    qtest_writel(qts, A_DOEPTSIZ0, (1U << 19) | 0U);
    qtest_writel(qts, A_DOEPCTL0, (1U << 31) | (1U << 26) | (1U << 15));
    uint32_t grx3 = qtest_readl(qts, A_GRXSTSP);
    g_assert_cmpuint((grx3 >> 17) & 0xfU, ==, 2U); /* RX_DATA (ZLP) */
    g_assert_cmpuint((grx3 >> 4) & 0x7ffU, ==, 0U);
    uint32_t grx4 = qtest_readl(qts, A_GRXSTSP);
    g_assert_cmpuint((grx4 >> 17) & 0xfU, ==, 3U); /* RX_COMPLETE */

    /* Verify USB/IP host received the exact 18-byte guest descriptor */
    uint8_t ret_hdr[48];
    uint8_t ret_buf[18];
    recv_all(fd, ret_hdr, sizeof(ret_hdr));
    g_assert_cmpuint(ldl_be_p(ret_hdr + 0), ==, 3U);    /* USBIP_RET_SUBMIT */
    g_assert_cmpuint(ldl_be_p(ret_hdr + 4), ==, 100U);  /* seqnum */
    g_assert_cmpint((int32_t)ldl_be_p(ret_hdr + 20), ==, 0);
    g_assert_cmpuint(ldl_be_p(ret_hdr + 24), ==, 18U);
    recv_all(fd, ret_buf, sizeof(ret_buf));
    g_assert_cmpmem(ret_buf, 18, dev_desc, 18);

    /* 6. Bulk OUT + Bulk IN echo on EP1 */
    qtest_writel(qts, A_DOEPTSIZ1, (1U << 19) | 64U);
    qtest_writel(qts, A_DOEPCTL1, (1U << 31) | (1U << 26) | (2U << 18) | (1U << 15) | 64U);

    uint8_t out_submit[48 + 4];
    memset(out_submit, 0, sizeof(out_submit));
    stl_be_p(out_submit + 0, 1);    /* SUBMIT */
    stl_be_p(out_submit + 4, 101);  /* seqnum */
    stl_be_p(out_submit + 12, 0);   /* OUT */
    stl_be_p(out_submit + 16, 1);   /* ep 1 */
    stl_be_p(out_submit + 24, 4);   /* 4 bytes */
    memcpy(out_submit + 48, "PING", 4);
    send_all(fd, out_submit, sizeof(out_submit));

    wait_gintsts(qts, 1U << 4);
    uint32_t grx_out = qtest_readl(qts, A_GRXSTSP);
    g_assert_cmpuint(grx_out & 0xfU, ==, 1U);
    g_assert_cmpuint((grx_out >> 4) & 0x7ffU, ==, 4U);
    uint32_t payload = qtest_readl(qts, A_DFIFO0);
    g_assert_cmphex(payload, ==, ldl_le_p("PING"));
    (void)qtest_readl(qts, A_GRXSTSP); /* RX_COMPLETE */
    recv_all(fd, ret_hdr, sizeof(ret_hdr));
    g_assert_cmpuint(ldl_be_p(ret_hdr + 4), ==, 101U);
    g_assert_cmpuint(ldl_be_p(ret_hdr + 24), ==, 4U);

    /* Host submits EP1 IN URB, guest responds "PONG" */
    memset(submit, 0, sizeof(submit));
    stl_be_p(submit + 0, 1);
    stl_be_p(submit + 4, 102);
    stl_be_p(submit + 12, 1);   /* IN */
    stl_be_p(submit + 16, 1);   /* ep 1 */
    stl_be_p(submit + 24, 64);
    send_all(fd, submit, sizeof(submit));

    qtest_writel(qts, A_DIEPTSIZ1, (1U << 19) | 4U);
    qtest_writel(qts, A_DIEPCTL1, (1U << 31) | (1U << 26) | (2U << 18) | (1U << 15) | 64U);
    qtest_writel(qts, A_DFIFO1, ldl_le_p("PONG"));
    recv_all(fd, ret_hdr, sizeof(ret_hdr));
    g_assert_cmpuint(ldl_be_p(ret_hdr + 4), ==, 102U);
    g_assert_cmpuint(ldl_be_p(ret_hdr + 24), ==, 4U);
    uint8_t in_buf[4];
    recv_all(fd, in_buf, 4);
    g_assert_cmpmem(in_buf, 4, "PONG", 4);

    /* 7. Soft-disconnect closes the USB/IP client connection */
    qtest_writel(qts, A_DCTL, 1U << 1); /* SDIS = 1 */
    uint8_t eof_byte;
    g_assert_cmpint(recv(fd, &eof_byte, 1, 0), ==, 0);
    close(fd);

    qtest_quit(qts);
}

static void register_s2_usb_otg_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/usb/esp32s2/dwc2-usbip",
                       test_s2_usb_otg_usbip);
    }
}

ESP_QTEST_SUITE(register_s2_usb_otg_tests)
