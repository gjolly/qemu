/*
 * ESP32-S2 HMAC-SHA256 peripheral qtest: DATE/AHB alias, eFuse RD_DIS key
 * lookup, single-block / multi-block / 64-byte-aligned (SET_MESSAGE_END)
 * known-answer vectors, sub-word accesses, and key-purpose error checking.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "esp-qtest.h"

#define S2_EFUSE_BASE              0x3f41a000U
#define S2_HMAC_BASE               0x6003e000U
#define S2_HMAC_AHB_BASE           0x3f43e000U

/* eFuse registers */
#define EFUSE_PGM_DATA0_REG        0x000
#define EFUSE_RD_KEY1_DATA0_REG    0x0bc
#define EFUSE_CONF_REG             0x1cc
#define EFUSE_CMD_REG              0x1d4
#define EFUSE_OP_CODE_PGM          0x5a5aU
#define EFUSE_OP_CODE_READ         0x5aa5U
#define EFUSE_CMD_READ             BIT(0)
#define EFUSE_CMD_PGM              BIT(1)
#define EFUSE_CMD_BLK_SHIFT        2

/* HMAC registers */
#define HMAC_SET_START_REG         0x040
#define HMAC_SET_PARA_PURPOSE_REG  0x044
#define HMAC_SET_PARA_KEY_REG      0x048
#define HMAC_SET_PARA_FINISH_REG   0x04c
#define HMAC_SET_MESSAGE_ONE_REG   0x050
#define HMAC_SET_MESSAGE_ING_REG   0x054
#define HMAC_SET_MESSAGE_END_REG   0x058
#define HMAC_SET_RESULT_FINISH_REG 0x05c
#define HMAC_QUERY_ERROR_REG       0x068
#define HMAC_QUERY_BUSY_REG        0x06c
#define HMAC_WR_MESSAGE_0_REG      0x080
#define HMAC_RD_RESULT_0_REG       0x0c0
#define HMAC_SET_MESSAGE_PAD_REG   0x0f0
#define HMAC_ONE_BLOCK_REG         0x0f4
#define HMAC_DATE_REG              0x1fc

#define HMAC_PURPOSE_UP            8U
#define HMAC_PURPOSE_DOWN_DS       7U
#define S2_HMAC_DATE_EXPECTED      0x20190402U

static void efuse_burn_block(QTestState *qts, uint32_t blk,
                             const uint32_t *words, int count)
{
    for (int i = 0; i < 8; i++) {
        esp_reg_writel(qts, S2_EFUSE_BASE, EFUSE_PGM_DATA0_REG + i * 4,
                       i < count ? words[i] : 0);
    }
    esp_reg_writel(qts, S2_EFUSE_BASE, EFUSE_CONF_REG, EFUSE_OP_CODE_PGM);
    esp_reg_writel(qts, S2_EFUSE_BASE, EFUSE_CMD_REG,
                   EFUSE_CMD_PGM | (blk << EFUSE_CMD_BLK_SHIFT));
    qtest_clock_step(qts, 200000);

    esp_reg_writel(qts, S2_EFUSE_BASE, EFUSE_CONF_REG, EFUSE_OP_CODE_READ);
    esp_reg_writel(qts, S2_EFUSE_BASE, EFUSE_CMD_REG, EFUSE_CMD_READ);
    qtest_clock_step(qts, 200000);
}

static void hmac_write_block_words(QTestState *qts, uint32_t base,
                                   const uint8_t block[64])
{
    for (int i = 0; i < 16; i++) {
        esp_reg_writel(qts, base, HMAC_WR_MESSAGE_0_REG + i * 4,
                       ldl_le_p(block + i * 4));
    }
    esp_reg_writel(qts, base, HMAC_SET_MESSAGE_ONE_REG, 1);
}

static void hmac_read_result_words(QTestState *qts, uint32_t base,
                                   uint8_t out[32])
{
    for (int i = 0; i < 8; i++) {
        stl_le_p(out + i * 4,
                 esp_reg_readl(qts, base, HMAC_RD_RESULT_0_REG + i * 4));
    }
}

static void hmac_compute(QTestState *qts, uint32_t base, uint32_t key_id,
                         const uint8_t *msg, size_t len, uint8_t out[32])
{
    esp_reg_writel(qts, base, HMAC_SET_START_REG, 1);
    esp_reg_writel(qts, base, HMAC_SET_PARA_PURPOSE_REG, HMAC_PURPOSE_UP);
    esp_reg_writel(qts, base, HMAC_SET_PARA_KEY_REG, key_id);
    esp_reg_writel(qts, base, HMAC_SET_PARA_FINISH_REG, 1);
    g_assert_cmphex(esp_reg_readl(qts, base, HMAC_QUERY_BUSY_REG), ==, 0);
    g_assert_cmphex(esp_reg_readl(qts, base, HMAC_QUERY_ERROR_REG), ==, 0);

    if (len + 1 + 8 <= 64) {
        /* Single-block software-padded path via HMAC_ONE_BLOCK_REG. */
        uint8_t block[64] = { 0 };
        if (len > 0) {
            memcpy(block, msg, len);
        }
        block[len] = 0x80;
        stq_be_p(block + 56, (uint64_t)len * 8 + 512);
        hmac_write_block_words(qts, base, block);
        esp_reg_writel(qts, base, HMAC_ONE_BLOCK_REG, 1);
    } else if (len % 64 == 0) {
        /* 64-byte-aligned path via HMAC_SET_MESSAGE_END_REG. */
        size_t blocks = len / 64;
        for (size_t i = 0; i < blocks; i++) {
            hmac_write_block_words(qts, base, msg + i * 64);
            if (i + 1 < blocks) {
                esp_reg_writel(qts, base, HMAC_SET_MESSAGE_ING_REG, 1);
            }
        }
        esp_reg_writel(qts, base, HMAC_SET_MESSAGE_END_REG, 1);
    } else {
        /* Multi-block non-aligned path via ING + PAD. */
        size_t full_blocks = len / 64;
        size_t rem = len % 64;
        for (size_t i = 0; i < full_blocks; i++) {
            hmac_write_block_words(qts, base, msg + i * 64);
            if (i + 1 < full_blocks) {
                esp_reg_writel(qts, base, HMAC_SET_MESSAGE_ING_REG, 1);
            }
        }

        uint8_t block[64] = { 0 };
        if (rem >= 56) {
            memcpy(block, msg + full_blocks * 64, rem);
            block[rem] = 0x80;
            if (full_blocks > 0) {
                esp_reg_writel(qts, base, HMAC_SET_MESSAGE_ING_REG, 1);
            }
            hmac_write_block_words(qts, base, block);
            memset(block, 0, sizeof(block));
        } else {
            memcpy(block, msg + full_blocks * 64, rem);
            block[rem] = 0x80;
        }
        stq_be_p(block + 56, (uint64_t)len * 8 + 512);
        esp_reg_writel(qts, base, HMAC_SET_MESSAGE_PAD_REG, 1);
        hmac_write_block_words(qts, base, block);
    }

    hmac_read_result_words(qts, base, out);
    esp_reg_writel(qts, base, HMAC_SET_RESULT_FINISH_REG, 1);
}

static void fill_pattern(uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)((i * 7 + 3) & 0xff);
    }
}

static void setup_key1_hmac_up(QTestState *qts)
{
    /* Burn key 0x00..0x1f into BLOCK_KEY1 (BLOCK5). */
    uint8_t key[32];
    uint32_t key_words[8];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)i;
    }
    for (int i = 0; i < 8; i++) {
        key_words[i] = ldl_le_p(key + i * 4);
    }
    efuse_burn_block(qts, 5, key_words, 8);

    /*
     * Set KEY_PURPOSE_1 = HMAC_UP (8) in rd_repeat_data1[31:28],
     * KEY_PURPOSE_0 = HMAC_DOWN_DS (7) in rd_repeat_data1[27:24],
     * and RD_DIS bit 1 (hides BLOCK_KEY1 from CPU reads).
     */
    const uint32_t blk0[6] = {
        0,
        BIT(1), /* RD_DIS bit 1 -> BLOCK5 (KEY1) */
        (HMAC_PURPOSE_UP << 28) | (HMAC_PURPOSE_DOWN_DS << 24),
        0, 0, 0,
    };
    efuse_burn_block(qts, 0, blk0, 6);
}

static void test_s2_hmac_date_and_purpose_error(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");

    /* HMAC_DATE_REG readable via both peripheral (0x6003E000) and AHB (0x3F43E000). */
    g_assert_cmphex(esp_reg_readl(qts, S2_HMAC_BASE, HMAC_DATE_REG),
                    ==, S2_HMAC_DATE_EXPECTED);
    g_assert_cmphex(esp_reg_readl(qts, S2_HMAC_AHB_BASE, HMAC_DATE_REG),
                    ==, S2_HMAC_DATE_EXPECTED);

    setup_key1_hmac_up(qts);

    /* Unused key (KEY2, purpose 0) must report QUERY_ERROR == 1 for HMAC_UP. */
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_START_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_PURPOSE_REG, HMAC_PURPOSE_UP);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_KEY_REG, 2);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_FINISH_REG, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_HMAC_BASE, HMAC_QUERY_ERROR_REG), ==, 1);

    /* Wrong purpose (KEY0 has purpose 7 != 8) must report QUERY_ERROR == 1. */
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_START_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_PURPOSE_REG, HMAC_PURPOSE_UP);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_KEY_REG, 0);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_FINISH_REG, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_HMAC_BASE, HMAC_QUERY_ERROR_REG), ==, 1);

    /* Matching purpose (KEY1 has purpose 8 == HMAC_UP) must report QUERY_ERROR == 0. */
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_START_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_PURPOSE_REG, HMAC_PURPOSE_UP);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_KEY_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_FINISH_REG, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_HMAC_BASE, HMAC_QUERY_ERROR_REG), ==, 0);

    qtest_quit(qts);
}

static void test_s2_hmac_vectors_and_rd_dis(void)
{
    static const struct {
        size_t len;
        uint8_t expected[32];
    } vectors[] = {
        {
            0,
            { 0xd3, 0x8b, 0x42, 0x09, 0x6d, 0x80, 0xf4, 0x5f,
              0x82, 0x6b, 0x44, 0xa9, 0xd5, 0x60, 0x7d, 0xe7,
              0x24, 0x96, 0xa4, 0x15, 0xd3, 0xf4, 0xa1, 0xa8,
              0xc8, 0x8e, 0x3b, 0xb9, 0xda, 0x8d, 0xc1, 0xcb },
        },
        {
            37,
            { 0x4a, 0x98, 0x39, 0xf7, 0x27, 0xf3, 0xce, 0x88,
              0x2d, 0xce, 0x7e, 0x46, 0xc4, 0xa2, 0x7d, 0x48,
              0x55, 0x2d, 0xe1, 0x6d, 0x95, 0xaf, 0xb9, 0x5b,
              0x7c, 0xb3, 0x3b, 0x61, 0xd9, 0xd0, 0x8d, 0x40 },
        },
        {
            56,
            { 0xb2, 0x72, 0x70, 0x65, 0x10, 0x19, 0x57, 0xbf,
              0x27, 0xce, 0x9b, 0x50, 0x10, 0x4c, 0x60, 0x62,
              0xe0, 0xc3, 0x76, 0xb7, 0x1d, 0xf3, 0x6c, 0xb3,
              0x36, 0xd2, 0x69, 0x48, 0x10, 0x3a, 0xfd, 0x3b },
        },
        {
            64,
            { 0xb4, 0x6f, 0xf2, 0x12, 0xa3, 0xa0, 0x75, 0x83,
              0xc8, 0xdd, 0x50, 0xc6, 0x74, 0xc6, 0xcf, 0xf3,
              0x55, 0x8e, 0x6f, 0x7b, 0x5b, 0x97, 0x08, 0x1f,
              0x7c, 0x73, 0x10, 0x1a, 0x2b, 0x00, 0x86, 0xfb },
        },
        {
            100,
            { 0x40, 0x1e, 0x2c, 0x63, 0x84, 0xc7, 0x22, 0x5e,
              0x31, 0xde, 0x18, 0xcd, 0xc2, 0x66, 0x26, 0x7e,
              0x9f, 0x1e, 0xfe, 0xbf, 0xbd, 0xf0, 0x9b, 0x60,
              0x73, 0x74, 0x3f, 0xc2, 0x1f, 0x3c, 0xb6, 0xc3 },
        },
        {
            128,
            { 0x32, 0x58, 0x0b, 0xd1, 0x13, 0x59, 0x54, 0x50,
              0xae, 0xaa, 0x29, 0x1c, 0xe4, 0xdb, 0x3d, 0xb6,
              0xb5, 0x29, 0x20, 0x6e, 0x7b, 0x04, 0xe1, 0x6b,
              0xd0, 0x40, 0x82, 0x24, 0xe2, 0x9d, 0x61, 0xb6 },
        },
    };

    QTestState *qts = qtest_init("-machine esp32s2");
    setup_key1_hmac_up(qts);

    /* Confirm CPU reads of RD_DIS-protected BLOCK_KEY1 return 0. */
    for (int i = 0; i < 8; i++) {
        g_assert_cmphex(esp_reg_readl(qts, S2_EFUSE_BASE,
                                      EFUSE_RD_KEY1_DATA0_REG + i * 4),
                        ==, 0);
    }

    uint8_t msg[128];
    uint8_t actual[32];
    fill_pattern(msg, sizeof(msg));

    for (size_t i = 0; i < ARRAY_SIZE(vectors); i++) {
        hmac_compute(qts, S2_HMAC_BASE, 1, msg, vectors[i].len, actual);
        g_assert_cmpmem(actual, sizeof(actual),
                        vectors[i].expected, sizeof(vectors[i].expected));
    }

    /* Also verify computing through the AHB alias produces the exact digest. */
    hmac_compute(qts, S2_HMAC_AHB_BASE, 1, msg, 64, actual);
    g_assert_cmpmem(actual, sizeof(actual),
                    vectors[3].expected, sizeof(vectors[3].expected));

    qtest_quit(qts);
}

static void test_s2_hmac_subword_access(void)
{
    static const uint8_t expected_37[32] = {
        0x4a, 0x98, 0x39, 0xf7, 0x27, 0xf3, 0xce, 0x88,
        0x2d, 0xce, 0x7e, 0x46, 0xc4, 0xa2, 0x7d, 0x48,
        0x55, 0x2d, 0xe1, 0x6d, 0x95, 0xaf, 0xb9, 0x5b,
        0x7c, 0xb3, 0x3b, 0x61, 0xd9, 0xd0, 0x8d, 0x40,
    };

    QTestState *qts = qtest_init("-machine esp32s2");
    setup_key1_hmac_up(qts);

    uint8_t block[64] = { 0 };
    fill_pattern(block, 37);
    block[37] = 0x80;
    stq_be_p(block + 56, 37ULL * 8 + 512);

    /* 1-byte writes to HMAC_WR_MESSAGE_* and 1-byte reads from HMAC_RD_RESULT_*. */
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_START_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_PURPOSE_REG, HMAC_PURPOSE_UP);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_KEY_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_FINISH_REG, 1);
    for (int i = 0; i < 64; i++) {
        qtest_writeb(qts, S2_HMAC_BASE + HMAC_WR_MESSAGE_0_REG + i, block[i]);
    }
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_MESSAGE_ONE_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_ONE_BLOCK_REG, 1);

    uint8_t digest_b[32];
    for (int i = 0; i < 32; i++) {
        digest_b[i] = qtest_readb(qts, S2_HMAC_BASE + HMAC_RD_RESULT_0_REG + i);
    }
    g_assert_cmpmem(digest_b, sizeof(digest_b), expected_37, sizeof(expected_37));

    /* 2-byte reads on the same result must match as well. */
    uint8_t digest_w[32];
    for (int i = 0; i < 16; i++) {
        stw_le_p(digest_w + i * 2,
                 qtest_readw(qts, S2_HMAC_BASE + HMAC_RD_RESULT_0_REG + i * 2));
    }
    g_assert_cmpmem(digest_w, sizeof(digest_w), expected_37, sizeof(expected_37));
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_RESULT_FINISH_REG, 1);

    /* 2-byte writes to HMAC_WR_MESSAGE_* must match 32-bit word accesses. */
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_START_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_PURPOSE_REG, HMAC_PURPOSE_UP);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_KEY_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_PARA_FINISH_REG, 1);
    for (int i = 0; i < 32; i++) {
        qtest_writew(qts, S2_HMAC_BASE + HMAC_WR_MESSAGE_0_REG + i * 2,
                     lduw_le_p(block + i * 2));
    }
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_MESSAGE_ONE_REG, 1);
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_ONE_BLOCK_REG, 1);

    uint8_t digest_l[32];
    hmac_read_result_words(qts, S2_HMAC_BASE, digest_l);
    g_assert_cmpmem(digest_l, sizeof(digest_l), expected_37, sizeof(expected_37));
    esp_reg_writel(qts, S2_HMAC_BASE, HMAC_SET_RESULT_FINISH_REG, 1);

    qtest_quit(qts);
}

static void register_s2_hmac_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/hmac/esp32s2/date-and-purpose-error",
                       test_s2_hmac_date_and_purpose_error);
        qtest_add_func("/esp/hmac/esp32s2/vectors-and-rd-dis",
                       test_s2_hmac_vectors_and_rd_dis);
        qtest_add_func("/esp/hmac/esp32s2/subword-access",
                       test_s2_hmac_subword_access);
    }
}

ESP_QTEST_SUITE(register_s2_hmac_tests)
