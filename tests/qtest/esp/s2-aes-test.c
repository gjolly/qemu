/*
 * ESP32-S2 AES + CRYPTO_DMA known-answer tests (NIST FIPS-197 AES-128 ECB).
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "esp-qtest.h"

#define AES_BASE        0x6003a000
#define AES_AHB_BASE    0x3f43a000
#define CRYPTO_DMA_BASE 0x6003f000

static void test_s2_aes128_pio(void)
{
    static const uint8_t key[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
    };
    static const uint8_t pt[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    };
    static const uint8_t expected[16] = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a,
    };
    QTestState *qts = qtest_init("-machine esp32s2");
    uint8_t actual[16];

    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, AES_BASE + i * 4, ldl_le_p(key + i * 4));
        qtest_writel(qts, AES_BASE + 0x20 + i * 4, ldl_le_p(pt + i * 4));
    }
    qtest_writel(qts, AES_BASE + 0x40, 0); /* AES-128 encrypt */
    qtest_writel(qts, AES_BASE + 0x90, 0); /* PIO mode */
    qtest_writel(qts, AES_BASE + 0x48, 1); /* TRIGGER */
    g_assert_cmphex(qtest_readl(qts, AES_BASE + 0x4c), ==, 0); /* IDLE */

    for (int i = 0; i < 4; i++) {
        stl_le_p(actual + i * 4, qtest_readl(qts, AES_BASE + 0x30 + i * 4));
    }
    g_assert_cmpmem(actual, sizeof(actual), expected, sizeof(expected));

    /* Verify AHB alias returns the same ciphertext */
    for (int i = 0; i < 4; i++) {
        stl_le_p(actual + i * 4, qtest_readl(qts, AES_AHB_BASE + 0x30 + i * 4));
    }
    g_assert_cmpmem(actual, sizeof(actual), expected, sizeof(expected));

    qtest_quit(qts);
}

static void test_s2_aes128_crypto_dma(void)
{
    static const uint8_t key[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
    };
    static const uint8_t pt[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    };
    static const uint8_t expected[16] = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a,
    };
    const uint32_t out_desc = 0x3ffc0000;
    const uint32_t in_desc  = 0x3ffc0020;
    const uint32_t pt_buf   = 0x3ffc0100;
    const uint32_t ct_buf   = 0x3ffc0200;
    QTestState *qts = qtest_init("-machine esp32s2");
    uint8_t actual[16];

    qtest_memwrite(qts, pt_buf, pt, sizeof(pt));
    /* OUT descriptor (RAM -> AES): size=16, len=16, eof=1, owner=1 */
    qtest_writel(qts, out_desc + 0, 16u | (16u << 12) | (1u << 30) | (1u << 31));
    qtest_writel(qts, out_desc + 4, pt_buf);
    qtest_writel(qts, out_desc + 8, 0);
    /* IN descriptor (AES -> RAM): size=16, len=0, eof=1, owner=1 */
    qtest_writel(qts, in_desc + 0, 16u | (1u << 30) | (1u << 31));
    qtest_writel(qts, in_desc + 4, ct_buf);
    qtest_writel(qts, in_desc + 8, 0);

    qtest_writel(qts, CRYPTO_DMA_BASE + 0x64, 0); /* SELECT AES */
    qtest_writel(qts, CRYPTO_DMA_BASE + 0x24, (out_desc & 0xfffff) | (1u << 29));
    qtest_writel(qts, CRYPTO_DMA_BASE + 0x28, (in_desc & 0xfffff) | (1u << 29));

    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, AES_BASE + i * 4, ldl_le_p(key + i * 4));
    }
    qtest_writel(qts, AES_BASE + 0x40, 0); /* AES-128 encrypt */
    qtest_writel(qts, AES_BASE + 0x90, 1); /* DMA enable */
    qtest_writel(qts, AES_BASE + 0x94, 0); /* ECB */
    qtest_writel(qts, AES_BASE + 0x98, 1); /* 1 block */
    qtest_writel(qts, AES_BASE + 0x48, 1); /* TRIGGER */

    g_assert_cmphex(qtest_readl(qts, CRYPTO_DMA_BASE + 0x04) & (1u << 1), !=, 0);
    qtest_memread(qts, ct_buf, actual, sizeof(actual));
    g_assert_cmpmem(actual, sizeof(actual), expected, sizeof(expected));

    qtest_writel(qts, AES_BASE + 0xb8, 0); /* DMA_EXIT */
    qtest_quit(qts);
}

static void register_s2_aes_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/aes/esp32s2/aes128-pio", test_s2_aes128_pio);
        qtest_add_func("/esp/aes/esp32s2/aes128-crypto-dma", test_s2_aes128_crypto_dma);
    }
}

ESP_QTEST_SUITE(register_s2_aes_tests)
