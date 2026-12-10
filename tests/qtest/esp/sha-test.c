/*
 * ESP32-S2 programmed-I/O SHA-256 known-answer test.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "esp-qtest.h"

static void test_s2_sha256(void)
{
    static const uint8_t expected[] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    QTestState *qts = qtest_init("-machine esp32s2");
    uint8_t block[64] = { 'a', 'b', 'c', 0x80 };
    uint8_t actual[32];

    block[63] = 24;
    qtest_writel(qts, 0x6003b000, 2); /* SHA2_256 */
    for (int i = 0; i < sizeof(block) / 4; i++) {
        qtest_writel(qts, 0x6003b080 + i * 4, ldl_le_p(block + i * 4));
    }
    qtest_writel(qts, 0x6003b010, 1);
    g_assert_cmphex(qtest_readl(qts, 0x6003b018), ==, 0);
    for (int i = 0; i < sizeof(actual) / 4; i++) {
        stl_le_p(actual + i * 4, qtest_readl(qts, 0x6003b040 + i * 4));
    }
    g_assert_cmpmem(actual, sizeof(actual), expected, sizeof(expected));
    for (int i = 0; i < sizeof(actual) / 4; i++) {
        stl_le_p(actual + i * 4, qtest_readl(qts, 0x3f43b040 + i * 4));
    }
    g_assert_cmpmem(actual, sizeof(actual), expected, sizeof(expected));
    qtest_quit(qts);
}

static void register_sha_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/sha/esp32s2/sha256-pio", test_s2_sha256);
    }
}

ESP_QTEST_SUITE(register_sha_tests)
