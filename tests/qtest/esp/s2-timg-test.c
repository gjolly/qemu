/*
 * ESP32-S2 legacy TIMG interrupt/calibration register offsets.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "esp-qtest.h"

static void test_s2_calibration(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");

    /* IDF stops a cycling calibration by setting a short timeout. */
    qtest_writel(qts, 0x3f41f0a8, 1 << 7);
    g_assert_cmphex(qtest_readl(qts, 0x3f41f0a8) & 1, ==, 1);
    qtest_writel(qts, 0x3f41f068, (100 << 16) | (1U << 31));
    g_assert_cmphex(qtest_readl(qts, 0x3f41f068) & (1 << 15), !=, 0);
    g_assert_cmphex(qtest_readl(qts, 0x3f41f06c) >> 7, >, 0);

    qtest_writel(qts, 0x3f41f098, 7);
    g_assert_cmphex(qtest_readl(qts, 0x3f41f098), ==, 7);
    /* The old LACT hole must not alias INT_ENA. */
    qtest_writel(qts, 0x3f41f070, 0);
    g_assert_cmphex(qtest_readl(qts, 0x3f41f098), ==, 7);
    qtest_quit(qts);
}

static void test_s2_uart_and_irq_sources(void)
{
    const uint32_t uart_bases[2] = { 0x3f400000, 0x3f410000 };
    const uint32_t intmatrix_status1 = 0x3f4c2180; /* sources 32..63 */
    QTestState *qts = qtest_init("-machine esp32s2");

    for (unsigned u = 0; u < 2; u++) {
        uint32_t base = uart_bases[u];
        uint32_t irq_bit = 1u << ((37 + u) - 32); /* UART0=37, UART1=38 */

        /* Verify hardware reset defaults immediately after boot (no firmware) */
        g_assert_cmphex(qtest_readl(qts, base + 0x14), ==, 0x2b6u);       /* CLKDIV */
        g_assert_cmphex(qtest_readl(qts, base + 0x24), ==, 0x0000c060u);  /* CONF1 */
        g_assert_cmphex(qtest_readl(qts, base + 0x58), ==, 0x0000032bu);  /* AT_CMD_CHAR */
        g_assert_cmphex(qtest_readl(qts, base + 0x5c), ==, 0x000a0012u);  /* MEM_CONF */
        g_assert_cmphex(qtest_readl(qts, base + 0x60), ==, 0x0u);         /* MEM_TX_STATUS */
        g_assert_cmphex(qtest_readl(qts, base + 0x64), ==, 0x0u);         /* MEM_RX_STATUS */
        g_assert_cmphex(qtest_readl(qts, base + 0x74), ==, 0x19031400u);  /* DATE */

        /* Verify S2 register R/W and that shifted offsets do not alias ESP32 */
        qtest_writel(qts, base + 0x24, (1u << 31) | (10u << 9) | 120u);
        g_assert_cmphex(qtest_readl(qts, base + 0x24), ==,
                        (1u << 31) | (10u << 9) | 120u);
        qtest_writel(qts, base + 0x58, 0x0000052au);
        g_assert_cmphex(qtest_readl(qts, base + 0x58), ==, 0x0000052au);
        qtest_writel(qts, base + 0x5c, (20u << 16) | (1u << 4) | (1u << 1));
        g_assert_cmphex(qtest_readl(qts, base + 0x5c), ==,
                        (20u << 16) | (1u << 4) | (1u << 1));

        /* RO status registers 0x60/0x64 ignore writes and stay 0 while idle */
        qtest_writel(qts, base + 0x60, 0xffffffffu);
        qtest_writel(qts, base + 0x64, 0xffffffffu);
        g_assert_cmphex(qtest_readl(qts, base + 0x60), ==, 0x0u);
        g_assert_cmphex(qtest_readl(qts, base + 0x64), ==, 0x0u);

        /* Enabling TXFIFO_EMPTY_INT_ENA (bit 1) asserts S2 IRQ source 37/38 */
        g_assert_cmphex(qtest_readl(qts, intmatrix_status1) & irq_bit, ==, 0);
        qtest_writel(qts, base + 0x0c, 1u << 1);
        g_assert_cmphex(qtest_readl(qts, intmatrix_status1) & irq_bit, ==, irq_bit);
        qtest_writel(qts, base + 0x0c, 0);
        g_assert_cmphex(qtest_readl(qts, intmatrix_status1) & irq_bit, ==, 0);
    }

    qtest_quit(qts);
}

static void register_s2_timg_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/timg/esp32s2/calibration", test_s2_calibration);
        qtest_add_func("/esp/timg/esp32s2/uart-and-irq-sources",
                       test_s2_uart_and_irq_sources);
    }
}

ESP_QTEST_SUITE(register_s2_timg_tests)
