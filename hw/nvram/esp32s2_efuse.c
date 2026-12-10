/*
 * ESP32-S2 eFuse emulation
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * Reuses the generic ESP eFuse controller with ESP32-S2-specific BLOCK0
 * bit positions and WR_DIS protection masks (ESP-IDF soc/esp32s2):
 *
 *  - FLASH_TPUW: bits [31:28] of RD_REPEAT_DATA2 (protected by WR_DIS[18]).
 *    Reset value is 0 (no delay) when no backing file overrides it.
 *  - DIS_DOWNLOAD_MANUAL_ENCRYPT: bit 19 of RD_REPEAT_DATA0 (vs bit 20 on S3).
 *  - BLOCK0 WR_DIS bit mapping differs from ESP32-S3 (notably WR_DIS[2],
 *    WR_DIS[3], WR_DIS[18], WR_DIS[19], WR_DIS[30], and WR_DIS[31]).
 */

#include "qemu/osdep.h"
#include "hw/nvram/esp32s2_efuse.h"

#define ESP32S2_EFUSE_DIS_DOWNLOAD_MANUAL_ENCRYPT_BIT BIT(19)
#define ESP32S2_EFUSE_FLASH_TPUW_MASK                 0xf0000000U

static uint32_t esp32s2_efuse_get_dis_download_man_encrypt(ESPEfuseState *s)
{
    return (s->efuses.blocks.rd_repeat_data0 &
            ESP32S2_EFUSE_DIS_DOWNLOAD_MANUAL_ENCRYPT_BIT) != 0;
}

static uint32_t esp32s2_efuse_get_spi_boot_crypt_cnt(ESPEfuseState *s)
{
    return FIELD_EX32(s->efuses.blocks.rd_repeat_data1,
                      EFUSE_RD_REPEAT_DATA1, SPI_BOOT_CRYPT_CNT);
}

static void esp32s2_efuse_get_block0_protected_mask(uint32_t wr_dis,
                                                    uint32_t *block0_mask)
{
    /*
     * ESP32-S2 WR_DIS bit-to-BLOCK0 word/bitmask mapping
     * (from ESP-IDF soc/esp32s2/register/soc/efuse_reg.h and
     * efuse/esp32s2/esp_efuse_table.c).
     */
    const struct {
        uint32_t index;
        uint32_t mask;
    } protect_map[32] = {
        [0]  = { 1, 0x0000007f }, /* RD_DIS */
        /* Bit 1 unused */
        [2]  = { 1, 0x000eff00 }, /* DIS_ICACHE..DIS_BOOT_REMAP, SOFT/HARD_DIS_JTAG, DIS_DOWNLOAD_MANUAL_ENCRYPT */
        [3]  = { 2, 0x00030070 }, /* VDD_SPI_XPD/TIEH/FORCE, WDT_DELAY_SEL */
        [4]  = { 2, 0x001c0000 }, /* SPI_BOOT_CRYPT_CNT */
        [5]  = { 2, 0x00200000 }, /* SECURE_BOOT_KEY_REVOKE0 */
        [6]  = { 2, 0x00400000 }, /* SECURE_BOOT_KEY_REVOKE1 */
        [7]  = { 2, 0x00800000 }, /* SECURE_BOOT_KEY_REVOKE2 */
        [8]  = { 2, 0x0f000000 }, /* KEY_PURPOSE_0 */
        [9]  = { 2, 0xf0000000 }, /* KEY_PURPOSE_1 */
        [10] = { 3, 0x0000000f }, /* KEY_PURPOSE_2 */
        [11] = { 3, 0x000000f0 }, /* KEY_PURPOSE_3 */
        [12] = { 3, 0x00000f00 }, /* KEY_PURPOSE_4 */
        [13] = { 3, 0x0000f000 }, /* KEY_PURPOSE_5 */
        /* Bit 14 unused */
        [15] = { 3, 0x00100000 }, /* SECURE_BOOT_EN */
        [16] = { 3, 0x00200000 }, /* SECURE_BOOT_AGGRESSIVE_REVOKE */
        /* Bit 17 unused */
        [18] = { 4, 0x07fffff7 }, /* DIS_DOWNLOAD_MODE..SECURE_VERSION (+ FLASH_TPUW in word 3 below) */
        /* Bit 19 unused on ESP32-S2 */
        /* Bits 20..29 protect BLOCK1..BLOCK10 */
        [30] = { 1, 0x1f000000 }, /* USB_EXCHG_PINS, USB_EXT_PHY_ENABLE, USB_FORCE_NOPERSIST, BLOCK0_VERSION */
        /* Bit 31 unused on ESP32-S2 */
    };

    memset(block0_mask, 0, ESP_EFUSE_BLOCK0_WORDS * sizeof(uint32_t));

    for (uint_fast32_t i = 0; i <= 31; i++) {
        if ((i >= 20 && i <= 29) || (wr_dis & BIT(i)) == 0) {
            continue;
        }
        block0_mask[protect_map[i].index] |= protect_map[i].mask;
    }

    if (wr_dis & BIT(18)) {
        /* WR_DIS[18] also protects FLASH_TPUW in rd_repeat_data2[31:28]. */
        block0_mask[3] |= ESP32S2_EFUSE_FLASH_TPUW_MASK;
    }
}

static void esp32s2_efuse_realize(DeviceState *dev, Error **errp)
{
    ESP32S2EfuseClass *klass = ESP32S2_EFUSE_GET_CLASS(dev);

    klass->parent_realize(dev, errp);
}

static void esp32s2_efuse_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ESPEfuseClass *esp_efuse = ESP_EFUSE_CLASS(klass);
    ESP32S2EfuseClass *esp32s2_efuse = ESP32S2_EFUSE_CLASS(klass);

    device_class_set_parent_realize(dc, esp32s2_efuse_realize,
                                    &esp32s2_efuse->parent_realize);
    esp_efuse->get_dis_download_man_encrypt = esp32s2_efuse_get_dis_download_man_encrypt;
    esp_efuse->get_spi_boot_crypt_cnt = esp32s2_efuse_get_spi_boot_crypt_cnt;
    esp_efuse->get_block0_protected_mask = esp32s2_efuse_get_block0_protected_mask;
}

static const TypeInfo esp32s2_efuse_info = {
    .name = TYPE_ESP32S2_EFUSE,
    .parent = TYPE_ESP_EFUSE,
    .instance_size = sizeof(ESP32S2EfuseState),
    .class_init = esp32s2_efuse_class_init,
    .class_size = sizeof(ESP32S2EfuseClass)
};

static void esp32s2_efuse_register_types(void)
{
    type_register_static(&esp32s2_efuse_info);
}

type_init(esp32s2_efuse_register_types)
