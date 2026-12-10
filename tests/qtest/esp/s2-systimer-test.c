/*
 * ESP32-S2 SYSTIMER snapshot, virtual-time progression, load, and alarm regression.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "esp-qtest.h"

#define S2_SYSTIMER_BASE         0x3f423000U
#define S2_SYSTIMER_LOAD         (S2_SYSTIMER_BASE + 0x04)
#define S2_SYSTIMER_LOAD_HI      (S2_SYSTIMER_BASE + 0x08)
#define S2_SYSTIMER_LOAD_LO      (S2_SYSTIMER_BASE + 0x0c)
#define S2_SYSTIMER_TARGET0_HI   (S2_SYSTIMER_BASE + 0x14)
#define S2_SYSTIMER_TARGET0_LO   (S2_SYSTIMER_BASE + 0x18)
#define S2_SYSTIMER_TARGET0_CONF (S2_SYSTIMER_BASE + 0x2c)
#define S2_SYSTIMER_UPDATE       (S2_SYSTIMER_BASE + 0x38)
#define S2_SYSTIMER_VALUE_HI     (S2_SYSTIMER_BASE + 0x3c)
#define S2_SYSTIMER_VALUE_LO     (S2_SYSTIMER_BASE + 0x40)
#define S2_SYSTIMER_INT_ENA      (S2_SYSTIMER_BASE + 0x44)
#define S2_SYSTIMER_INT_RAW      (S2_SYSTIMER_BASE + 0x48)
#define S2_SYSTIMER_INT_CLR      (S2_SYSTIMER_BASE + 0x4c)

static uint64_t s2_read_latched(QTestState *qts)
{
    uint64_t hi = qtest_readl(qts, S2_SYSTIMER_VALUE_HI);
    uint64_t lo = qtest_readl(qts, S2_SYSTIMER_VALUE_LO);
    return (hi << 32) | lo;
}

static void test_s2_systimer_snapshot(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");

    /* Load a known 64-bit value with nonzero high word to test hi/lo consistency. */
    qtest_writel(qts, S2_SYSTIMER_LOAD_HI, 0x00000002U);
    qtest_writel(qts, S2_SYSTIMER_LOAD_LO, 0x10000000U);
    qtest_writel(qts, S2_SYSTIMER_LOAD, 1U << 31);

    /* Trigger first snapshot (bit 31) and verify VALUE_VALID (bit 30). */
    qtest_writel(qts, S2_SYSTIMER_UPDATE, 1U << 31);
    g_assert_cmphex(qtest_readl(qts, S2_SYSTIMER_UPDATE), ==, 1U << 30);

    uint64_t snap1 = s2_read_latched(qts);
    g_assert_cmpuint(snap1, ==, 0x0000000210000000ULL);

    /* Arm comparator 0 for +1 ms (+80,000 ticks at 80 MHz). */
    uint64_t alarm = snap1 + 80000ULL;
    qtest_writel(qts, S2_SYSTIMER_TARGET0_HI, (uint32_t)(alarm >> 32));
    qtest_writel(qts, S2_SYSTIMER_TARGET0_LO, (uint32_t)alarm);
    qtest_writel(qts, S2_SYSTIMER_INT_ENA, 1U);
    qtest_writel(qts, S2_SYSTIMER_TARGET0_CONF, 1U << 31);

    /* Advance virtual time by 500 us (40,000 ticks at 80 MHz) without a new snapshot. */
    qtest_clock_step(qts, 500000);
    /* Latched value must stay stable until the next snapshot; alarm not fired yet. */
    g_assert_cmpuint(s2_read_latched(qts), ==, snap1);
    g_assert_cmphex(qtest_readl(qts, S2_SYSTIMER_INT_RAW), ==, 0);

    /* Second snapshot must observe the 80 MHz progression. */
    qtest_writel(qts, S2_SYSTIMER_UPDATE, 1U << 31);
    g_assert_cmphex(qtest_readl(qts, S2_SYSTIMER_UPDATE), ==, 1U << 30);
    uint64_t snap2 = s2_read_latched(qts);
    g_assert_cmpuint(snap2, ==, snap1 + 40000ULL);

    /* Advance another 500 us to reach the comparator 0 alarm and verify IRQ raw/clear. */
    qtest_clock_step(qts, 500000);
    g_assert_cmphex(qtest_readl(qts, S2_SYSTIMER_INT_RAW), ==, 1U);
    qtest_writel(qts, S2_SYSTIMER_INT_CLR, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_SYSTIMER_INT_RAW), ==, 0);

    qtest_quit(qts);
}

static void register_s2_systimer_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/systimer/esp32s2/snapshot",
                       test_s2_systimer_snapshot);
    }
}

ESP_QTEST_SUITE(register_s2_systimer_tests)
