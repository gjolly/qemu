/*
 * ESP32-S2 Conformance: eFuse Controller & HMAC-SHA256 Peripheral
 * Uses official esp_efuse_* and esp_hmac_calculate APIs.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "conformance.h"

#include <string.h>
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_hmac.h"
#include "mbedtls/md.h"

static const uint8_t TEST_HMAC_KEY0[32] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
};

static const uint8_t TEST_USER_KEY1[32] = {
    0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x11, 0x22,
    0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00,
    0xde, 0xad, 0xbe, 0xef, 0xca, 0xfe, 0xba, 0xbe,
    0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0,
};

static bool sw_hmac_sha256(const uint8_t *key, size_t key_len,
                           const uint8_t *msg, size_t msg_len,
                           uint8_t out[32])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) {
        return false;
    }
    return mbedtls_md_hmac(md, key, key_len, msg, msg_len, out) == 0;
}

static bool verify_hmac_vectors(const char *suite)
{
    /* Test messages: 0-byte, short single-block, exact 64-byte aligned, 200-byte multi-block */
    const uint8_t msg_short[] = "The quick brown fox jumps over the lazy dog";
    uint8_t msg_64[64];
    uint8_t msg_200[200];
    for (size_t i = 0; i < sizeof(msg_64); i++) {
        msg_64[i] = (uint8_t)(i ^ 0xA5u);
    }
    for (size_t i = 0; i < sizeof(msg_200); i++) {
        msg_200[i] = (uint8_t)((i * 13u + 7u) & 0xFFu);
    }

    const struct {
        const char *label;
        const uint8_t *data;
        size_t len;
    } cases[] = {
        { "empty", (const uint8_t *)"", 0 },
        { "short", msg_short, sizeof(msg_short) - 1 },
        { "64B-aligned", msg_64, sizeof(msg_64) },
        { "200B-multiblock", msg_200, sizeof(msg_200) },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t hw_mac[32] = { 0 };
        uint8_t sw_mac[32] = { 0 };
        esp_err_t err = esp_hmac_calculate(HMAC_KEY0, cases[i].data, cases[i].len, hw_mac);
        CONF_CHECK(err == ESP_OK, suite,
                   "esp_hmac_calculate(%s) failed: 0x%x", cases[i].label, err);
        CONF_CHECK(sw_hmac_sha256(TEST_HMAC_KEY0, sizeof(TEST_HMAC_KEY0),
                                  cases[i].data, cases[i].len, sw_mac),
                   suite, "sw_hmac_sha256(%s) failed", cases[i].label);
        CONF_CHECK(memcmp(hw_mac, sw_mac, 32) == 0, suite,
                   "HMAC-SHA256 mismatch on %s", cases[i].label);
    }
    return true;
}

bool test_efuse_and_hmac(void)
{
    const char *S = "efuse_hmac";

    /* 1. Burn KEY0 with HMAC_UP purpose (esp_efuse_write_key sets RD_DIS + WR_DIS) */
    esp_err_t err = esp_efuse_write_key(EFUSE_BLK_KEY0,
                                        ESP_EFUSE_KEY_PURPOSE_HMAC_UP,
                                        TEST_HMAC_KEY0, sizeof(TEST_HMAC_KEY0));
    CONF_CHECK(err == ESP_OK, S, "esp_efuse_write_key(KEY0, HMAC_UP) failed: 0x%x", err);

    /* 2. Verify purpose readback and RD_DIS/WR_DIS enforcement */
    CONF_CHECK(esp_efuse_get_key_purpose(EFUSE_BLK_KEY0) == ESP_EFUSE_KEY_PURPOSE_HMAC_UP,
               S, "KEY0 purpose readback mismatch");
    CONF_CHECK(esp_efuse_get_key_dis_read(EFUSE_BLK_KEY0), S,
               "KEY0 RD_DIS not set after write_key");
    CONF_CHECK(esp_efuse_get_key_dis_write(EFUSE_BLK_KEY0), S,
               "KEY0 WR_DIS not set after write_key");

    /* Software read of RD_DIS-protected KEY0 MUST return all zeros */
    uint8_t key_readback[32];
    memset(key_readback, 0xCC, sizeof(key_readback));
    CONF_CHECK(esp_efuse_read_field_blob(ESP_EFUSE_KEY0, key_readback, 256) == ESP_OK,
               S, "read_field_blob(KEY0) failed");
    uint8_t zeros[32] = { 0 };
    CONF_CHECK(memcmp(key_readback, zeros, 32) == 0, S,
               "RD_DIS violation: software read non-zero bytes from KEY0");

    /* Negative: writing KEY0 again must fail (WR_DIS / already used) */
    err = esp_efuse_write_key(EFUSE_BLK_KEY0, ESP_EFUSE_KEY_PURPOSE_HMAC_UP,
                              TEST_USER_KEY1, sizeof(TEST_USER_KEY1));
    CONF_CHECK(err != ESP_OK, S, "WR_DIS violation: second write to KEY0 succeeded");

    /* 3. HMAC-SHA256 upstream mode using RD_DIS-protected KEY0 */
    if (!verify_hmac_vectors(S)) {
        return false;
    }

    /* 4. Negative HMAC checks: wrong purpose (KEY1 = USER) and unprogrammed (KEY2) */
    err = esp_efuse_write_key(EFUSE_BLK_KEY1, ESP_EFUSE_KEY_PURPOSE_USER,
                              TEST_USER_KEY1, sizeof(TEST_USER_KEY1));
    CONF_CHECK(err == ESP_OK, S, "esp_efuse_write_key(KEY1, USER) failed: 0x%x", err);

    uint8_t mac[32];
    err = esp_hmac_calculate(HMAC_KEY1, (const uint8_t *)"abc", 3, mac);
    CONF_CHECK(err != ESP_OK, S,
               "HMAC with wrong key purpose (USER) unexpectedly succeeded");

    err = esp_hmac_calculate(HMAC_KEY2, (const uint8_t *)"abc", 3, mac);
    CONF_CHECK(err != ESP_OK, S,
               "HMAC with unprogrammed KEY2 unexpectedly succeeded");

    /* 5. RS-coded block (BLOCK3 / USER_DATA) + WR_DIS enforcement */
    uint8_t b0 = 0x5A;
    CONF_CHECK(esp_efuse_write_block(EFUSE_BLK_USER_DATA, &b0, 0, 8) == ESP_OK,
               S, "write USER_DATA 0x5A failed");
    uint8_t b_rd = 0;
    CONF_CHECK(esp_efuse_read_block(EFUSE_BLK_USER_DATA, &b_rd, 0, 8) == ESP_OK &&
               b_rd == 0x5A, S,
               "USER_DATA readback mismatch: got 0x%02x (expected 0x5A)", b_rd);

    /* ESP-IDF forbids re-writing a non-empty RS-coded block */
    uint8_t b1 = 0xA5;
    CONF_CHECK(esp_efuse_write_block(EFUSE_BLK_USER_DATA, &b1, 0, 8) != ESP_OK,
               S, "RS-coded USER_DATA unexpectedly allowed second write");

    /* Lock USER_DATA with WR_DIS and verify subsequent write to unused byte fails */
    CONF_CHECK(esp_efuse_set_write_protect(EFUSE_BLK_USER_DATA) == ESP_OK, S,
               "set_write_protect(USER_DATA) failed");
    uint8_t b2 = 0x33;
    CONF_CHECK(esp_efuse_write_block(EFUSE_BLK_USER_DATA, &b2, 8, 8) != ESP_OK,
               S, "WR_DIS violation: write to write-protected USER_DATA succeeded");
    uint8_t b2_rd = 0xAA;
    CONF_CHECK(esp_efuse_read_block(EFUSE_BLK_USER_DATA, &b2_rd, 8, 8) == ESP_OK &&
               b2_rd == 0x00, S,
               "write-protected USER_DATA byte 1 changed to 0x%02x", b2_rd);

    /* 6. Sticky 1-way bits on BLOCK0 (ESP_EFUSE_SECURE_VERSION monotonic counter) */
    size_t sv = 0;
    CONF_CHECK(esp_efuse_write_field_cnt(ESP_EFUSE_SECURE_VERSION, 1) == ESP_OK,
               S, "write SECURE_VERSION +1 (first) failed");
    CONF_CHECK(esp_efuse_read_field_cnt(ESP_EFUSE_SECURE_VERSION, &sv) == ESP_OK &&
               sv == 1, S, "SECURE_VERSION after first burn = %zu (expected 1)", sv);
    CONF_CHECK(esp_efuse_write_field_cnt(ESP_EFUSE_SECURE_VERSION, 1) == ESP_OK,
               S, "write SECURE_VERSION +1 (second) failed");
    CONF_CHECK(esp_efuse_read_field_cnt(ESP_EFUSE_SECURE_VERSION, &sv) == ESP_OK &&
               sv == 2, S, "SECURE_VERSION after second burn = %zu (expected 2)", sv);

    return true;
}

bool test_efuse_persist_check(void)
{
    const char *S = "efuse_persist_check";

    /* Verify KEY0 RD_DIS, purpose, and HMAC digest persisted across QEMU restart */
    CONF_CHECK(esp_efuse_get_key_purpose(EFUSE_BLK_KEY0) == ESP_EFUSE_KEY_PURPOSE_HMAC_UP,
               S, "persisted KEY0 purpose mismatch");
    CONF_CHECK(esp_efuse_get_key_dis_read(EFUSE_BLK_KEY0), S,
               "persisted KEY0 RD_DIS lost");

    uint8_t key_readback[32];
    memset(key_readback, 0xCC, sizeof(key_readback));
    CONF_CHECK(esp_efuse_read_field_blob(ESP_EFUSE_KEY0, key_readback, 256) == ESP_OK,
               S, "read KEY0 failed");
    uint8_t zeros[32] = { 0 };
    CONF_CHECK(memcmp(key_readback, zeros, 32) == 0, S,
               "persisted KEY0 RD_DIS violated");

    if (!verify_hmac_vectors(S)) {
        return false;
    }

    uint8_t b_rd = 0;
    CONF_CHECK(esp_efuse_read_block(EFUSE_BLK_USER_DATA, &b_rd, 0, 8) == ESP_OK &&
               b_rd == 0x5A, S,
               "persisted USER_DATA byte 0 mismatch: 0x%02x", b_rd);

    size_t sv = 0;
    CONF_CHECK(esp_efuse_read_field_cnt(ESP_EFUSE_SECURE_VERSION, &sv) == ESP_OK &&
               sv == 2, S,
               "persisted SECURE_VERSION mismatch: %zu (expected 2)", sv);

    return true;
}

bool test_efuse_security_fields(void)
{
    const char *S = "efuse_security_fields";

    /*
     * Exercise S2-specific security eFuse fields (run with a fresh disposable
     * efuse backing file so burning DIS_DOWNLOAD_MODE / SECURE_BOOT_EN does
     * not affect other tests).
     */
    CONF_CHECK(esp_efuse_write_field_cnt(ESP_EFUSE_SPI_BOOT_CRYPT_CNT, 1) == ESP_OK,
               S, "write SPI_BOOT_CRYPT_CNT failed");
    size_t crypt_cnt = 0;
    CONF_CHECK(esp_efuse_read_field_cnt(ESP_EFUSE_SPI_BOOT_CRYPT_CNT, &crypt_cnt) == ESP_OK &&
               crypt_cnt == 1, S, "SPI_BOOT_CRYPT_CNT readback %zu != 1", crypt_cnt);

    CONF_CHECK(esp_efuse_write_field_bit(ESP_EFUSE_HARD_DIS_JTAG) == ESP_OK,
               S, "write HARD_DIS_JTAG failed");
    CONF_CHECK(esp_efuse_read_field_bit(ESP_EFUSE_HARD_DIS_JTAG),
               S, "HARD_DIS_JTAG readback false");

    CONF_CHECK(esp_efuse_write_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE) == ESP_OK,
               S, "write DIS_DOWNLOAD_MODE failed");
    CONF_CHECK(esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE),
               S, "DIS_DOWNLOAD_MODE readback false");

    CONF_CHECK(esp_efuse_write_field_bit(ESP_EFUSE_SECURE_BOOT_AGGRESSIVE_REVOKE) == ESP_OK,
               S, "write SECURE_BOOT_AGGRESSIVE_REVOKE failed");
    CONF_CHECK(esp_efuse_read_field_bit(ESP_EFUSE_SECURE_BOOT_AGGRESSIVE_REVOKE),
               S, "SECURE_BOOT_AGGRESSIVE_REVOKE readback false");

    CONF_CHECK(esp_efuse_write_field_bit(ESP_EFUSE_SECURE_BOOT_EN) == ESP_OK,
               S, "write SECURE_BOOT_EN failed");
    CONF_CHECK(esp_efuse_read_field_bit(ESP_EFUSE_SECURE_BOOT_EN),
               S, "SECURE_BOOT_EN readback false");

    /* Program XTS_AES_256_KEY_1/2 and SECURE_BOOT_DIGEST0 purposes */
    CONF_CHECK(esp_efuse_set_key_purpose(EFUSE_BLK_KEY2,
                                         ESP_EFUSE_KEY_PURPOSE_XTS_AES_256_KEY_1) == ESP_OK,
               S, "set KEY_PURPOSE_2 failed");
    CONF_CHECK(esp_efuse_set_key_purpose(EFUSE_BLK_KEY3,
                                         ESP_EFUSE_KEY_PURPOSE_XTS_AES_256_KEY_2) == ESP_OK,
               S, "set KEY_PURPOSE_3 failed");
    CONF_CHECK(esp_efuse_set_key_purpose(EFUSE_BLK_KEY4,
                                         ESP_EFUSE_KEY_PURPOSE_SECURE_BOOT_DIGEST0) == ESP_OK,
               S, "set KEY_PURPOSE_4 failed");

    CONF_CHECK(esp_efuse_get_key_purpose(EFUSE_BLK_KEY2) == ESP_EFUSE_KEY_PURPOSE_XTS_AES_256_KEY_1,
               S, "KEY_PURPOSE_2 mismatch");
    CONF_CHECK(esp_efuse_get_key_purpose(EFUSE_BLK_KEY3) == ESP_EFUSE_KEY_PURPOSE_XTS_AES_256_KEY_2,
               S, "KEY_PURPOSE_3 mismatch");
    CONF_CHECK(esp_efuse_get_key_purpose(EFUSE_BLK_KEY4) == ESP_EFUSE_KEY_PURPOSE_SECURE_BOOT_DIGEST0,
               S, "KEY_PURPOSE_4 mismatch");

    return true;
}
