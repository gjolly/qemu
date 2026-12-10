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

static void test_s2_periph_reset_defaults(void)
{
    const uint32_t uart0 = 0x3f400000;
    const uint32_t uart1 = 0x3f410000;
    const uint32_t dport_cpu_per_conf = 0x3f4c0018;
    const uint32_t dport_sysclk_conf = 0x3f4c008c;
    const uint32_t aes_base = 0x6003a000;
    const uint32_t sha_base = 0x6003b000;
    const uint32_t rsa_base = 0x6003c000;
    const uint32_t hmac_base = 0x6003e000;
    const uint32_t intmatrix_status1 = 0x3f4c2180;
    QTestState *qts = qtest_init("-machine esp32s2");

    /* Dirty periph_bus and sysbus peripherals and assert UART IRQs */
    qtest_writel(qts, uart0 + 0x14, 0x123u);          /* CLKDIV */
    qtest_writel(qts, uart0 + 0x24, (1u << 31) | 5u); /* CONF1 */
    qtest_writel(qts, uart0 + 0x58, 0x1122u);         /* AT_CMD_CHAR */
    qtest_writel(qts, uart0 + 0x5c, 0x001f0000u);     /* MEM_CONF */
    qtest_writel(qts, uart0 + 0x74, 0xdeadbeefu);     /* DATE */
    qtest_writel(qts, uart0 + 0x0c, 1u << 1);         /* INT_ENA -> IRQ 37 */
    qtest_writel(qts, uart1 + 0x0c, 1u << 1);         /* INT_ENA -> IRQ 38 */
    g_assert_cmphex(qtest_readl(qts, intmatrix_status1) & (3u << 5), ==,
                    3u << 5);

    qtest_writel(qts, dport_cpu_per_conf, 0x6u);
    qtest_writel(qts, dport_sysclk_conf, 0x3u);

    qtest_writel(qts, aes_base + 0x00, 0x12345678u);  /* AES_KEY_0 */
    qtest_writel(qts, aes_base + 0x40, 0x4u);         /* AES_MODE */
    qtest_writel(qts, sha_base + 0x00, 0x2u);         /* SHA_MODE */
    qtest_writel(qts, sha_base + 0x28, 0x1u);         /* SHA_IRQ_ENA */
    qtest_writel(qts, rsa_base + 0x800, 0xabcdef01u); /* RSA_M_PRIME */
    qtest_writel(qts, rsa_base + 0x804, 0x5fu);       /* RSA_MODE */
    qtest_writel(qts, rsa_base + 0x82c, 0x1u);        /* RSA_INTERRUPT_ENA */
    qtest_writel(qts, hmac_base + 0x40, 0x1u);        /* HMAC_SET_START */

    /* Issue QMP system_reset and verify every peripheral reset cleanly */
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");

    g_assert_cmphex(qtest_readl(qts, uart0 + 0x14), ==, 0x2b6u);
    g_assert_cmphex(qtest_readl(qts, uart0 + 0x24), ==, 0x0000c060u);
    g_assert_cmphex(qtest_readl(qts, uart0 + 0x58), ==, 0x0000032bu);
    g_assert_cmphex(qtest_readl(qts, uart0 + 0x5c), ==, 0x000a0012u);
    g_assert_cmphex(qtest_readl(qts, uart0 + 0x74), ==, 0x19031400u);
    g_assert_cmphex(qtest_readl(qts, uart0 + 0x0c), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, uart1 + 0x0c), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, intmatrix_status1) & (3u << 5), ==, 0x0u);

    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf), ==,
                    (1u << 0) | (1u << 2));
    g_assert_cmphex(qtest_readl(qts, dport_sysclk_conf), ==,
                    (1u << 0) | (1u << 10) | (40u << 12) | (1u << 19));

    g_assert_cmphex(qtest_readl(qts, aes_base + 0x00), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, aes_base + 0x40), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, sha_base + 0x00), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, sha_base + 0x28), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, rsa_base + 0x800), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, rsa_base + 0x804), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, rsa_base + 0x82c), ==, 0x0u);
    g_assert_cmphex(qtest_readl(qts, hmac_base + 0x60), ==, 0x0u); /* QUERY_ERROR */
    g_assert_cmphex(qtest_readl(qts, hmac_base + 0x64), ==, 0x0u); /* QUERY_BUSY */

    qtest_quit(qts);
}

static void register_s2_timg_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/timg/esp32s2/calibration", test_s2_calibration);
        qtest_add_func("/esp/timg/esp32s2/uart-and-irq-sources",
                       test_s2_uart_and_irq_sources);
        qtest_add_func("/esp/timg/esp32s2/periph-reset-defaults",
                       test_s2_periph_reset_defaults);
    }
}

ESP_QTEST_SUITE(register_s2_timg_tests)
