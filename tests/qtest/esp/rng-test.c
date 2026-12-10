/*
 * ESP32-S2 WDEV_RND_REG must reach the RNG, not the zero peripheral fallback.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "esp-qtest.h"

static void test_s2_rng(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");
    uint32_t bits = 0;

    for (int i = 0; i < 16; i++) {
        bits |= qtest_readl(qts, 0x60035110);
    }
    g_assert_cmphex(bits, !=, 0);
    qtest_quit(qts);
}

static void register_rng_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/rng/esp32s2/wdev-register", test_s2_rng);
    }
}

ESP_QTEST_SUITE(register_rng_tests)
