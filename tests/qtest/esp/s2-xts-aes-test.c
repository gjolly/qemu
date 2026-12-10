/*
 * ESP32-S2 XTS-AES Flash Encryption qtest:
 *  - XTS-AES-128 & XTS-AES-256 manual encryption verified against
 *    `espsecure.py encrypt_flash_data --aes_xts` test vectors;
 *  - Transparent EXTMEM cache decryption (odd vs even SPI_BOOT_CRYPT_CNT:
 *    0, 1, 3, 7);
 *  - RD_DIS-protected BLOCK_KEY1 / BLOCK_KEY2 remaining usable by hardware
 *    XTS-AES while reading as zero from CPU;
 *  - DIS_DOWNLOAD_MANUAL_ENCRYPT enforcement in download boot mode.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "esp-qtest.h"

#define S2_SPI1_BASE                0x3f402000U
#define S2_EFUSE_BASE               0x3f41a000U
#define S2_SYSTEM_BASE              0x3f4c0000U
#define S2_EXTMEM_BASE              0x61800000U
#define S2_DROM_BASE                0x3f000000U
#define S2_XTS_AES_BASE             0x6003a100U
#define S2_XTS_AES_AHB_BASE         0x3f43a100U

/* SYSTEM / DPORT */
#define DPORT_EXT_DEV_ENC_DEC_CTRL  0x074U
#define DPORT_ENA_SPI_MAN_ENC       BIT(0)
#define DPORT_ENA_DL_MAN_ENC        BIT(3)

/* XTS-AES registers */
#define XTS_PLAIN_0_REG             0x000U
#define XTS_LINESIZE_REG            0x040U
#define XTS_DESTINATION_REG         0x044U
#define XTS_PHYS_ADDR_REG           0x048U
#define XTS_TRIGGER_REG             0x04cU
#define XTS_RELEASE_REG             0x050U
#define XTS_DESTROY_REG             0x054U
#define XTS_STATE_REG               0x058U

/* SPI1 (SPI_MEM) registers */
#define SPI_MEM_CMD_REG             0x000U
#define SPI_MEM_ADDR_REG            0x004U
#define SPI_MEM_USER1_REG           0x01cU
#define SPI_MEM_MISO_DLEN_REG       0x028U
#define SPI_MEM_W0_REG              0x058U
#define SPI_MEM_CMD_FLASH_READ      BIT(31)
#define SPI_MEM_CMD_FLASH_WREN      BIT(30)
#define SPI_MEM_CMD_FLASH_PP        BIT(25)

/* EXTMEM cache & MMU registers */
#define EXTMEM_PRO_ICACHE_CTRL      0x040U
#define EXTMEM_PRO_ICACHE_ENABLE    BIT(0)
#define EXTMEM_PRO_ICACHE_INV_ENA   BIT(8)
#define EXTMEM_PRO_IMMU_TABLE       0x1000U

/* eFuse registers */
#define EFUSE_PGM_DATA0_REG         0x000U
#define EFUSE_RD_KEY1_DATA0_REG     0x0bcU
#define EFUSE_RD_KEY2_DATA0_REG     0x0dcU
#define EFUSE_CONF_REG              0x1ccU
#define EFUSE_CMD_REG               0x1d4U
#define EFUSE_OP_CODE_PGM           0x5a5aU
#define EFUSE_OP_CODE_READ          0x5aa5U
#define EFUSE_CMD_READ              BIT(0)
#define EFUSE_CMD_PGM               BIT(1)
#define EFUSE_CMD_BLK_SHIFT         2

/* Key purposes */
#define KP_XTS_AES_256_KEY_1        2U
#define KP_XTS_AES_256_KEY_2        3U
#define KP_XTS_AES_128_KEY          4U

/*
 * Reference vectors generated with:
 *   espsecure.py encrypt_flash_data --aes_xts
 * Plaintext: 128 bytes 0x20..0x9f.
 * XTS-AES-128 key: 32 bytes 0x00..0x1f, address 0x10000.
 * XTS-AES-256 key: 64 bytes 0x10..0x4f, address 0x20000.
 */
static const uint8_t vec_xts128_ct_0x10000[128] = {
    0x64, 0x78, 0x9a, 0xb9, 0x85, 0x2f, 0x6a, 0xec,
    0x0c, 0xd4, 0x76, 0x8b, 0x70, 0xcc, 0x6b, 0x77,
    0x11, 0xcb, 0xaf, 0xbc, 0x17, 0xf7, 0x50, 0x27,
    0xca, 0x74, 0x1f, 0xb8, 0xfb, 0x1a, 0x94, 0x37,
    0xf9, 0x13, 0xab, 0xa4, 0x60, 0x62, 0x7d, 0xce,
    0x82, 0x89, 0x46, 0x3e, 0x30, 0x83, 0x0e, 0x7c,
    0xcf, 0xf5, 0x1e, 0x9b, 0x79, 0xa6, 0xaf, 0x9e,
    0x5b, 0x6f, 0xfc, 0xd1, 0xc2, 0x2f, 0x90, 0xdf,
    0xf3, 0x24, 0x5a, 0x3f, 0x24, 0xce, 0xd3, 0x19,
    0x2b, 0x5c, 0x98, 0x07, 0x98, 0x09, 0xc3, 0xe8,
    0xbe, 0x8a, 0xf6, 0xbc, 0x8c, 0xef, 0x4b, 0xc5,
    0xe3, 0x75, 0x87, 0xbb, 0x5a, 0x6c, 0x50, 0x99,
    0x61, 0x04, 0x4c, 0x24, 0x47, 0x89, 0x8b, 0xcf,
    0x31, 0xc0, 0xe9, 0x6e, 0x75, 0x54, 0xc6, 0xc3,
    0x9e, 0xf4, 0x76, 0xa6, 0x89, 0x6c, 0x79, 0xd1,
    0x89, 0xc2, 0x99, 0xf5, 0xc5, 0x99, 0x17, 0x6c,
};

static const uint8_t vec_xts256_ct_0x20000[128] = {
    0x08, 0x1c, 0xc9, 0x53, 0x18, 0x69, 0xb9, 0x50,
    0x34, 0x50, 0xe3, 0x75, 0x9c, 0x92, 0xe6, 0xa8,
    0x71, 0xcd, 0x97, 0xd1, 0xcd, 0x91, 0x2d, 0x66,
    0xe8, 0x9f, 0x29, 0x99, 0xbf, 0x5f, 0xf4, 0x3f,
    0xbe, 0xfa, 0x32, 0x81, 0x11, 0x90, 0x71, 0xdd,
    0x94, 0x84, 0x2d, 0xc1, 0x7c, 0x79, 0xb3, 0x4a,
    0x07, 0xf4, 0x41, 0x4b, 0x25, 0x87, 0x2c, 0x46,
    0x9d, 0xc0, 0x67, 0x09, 0x4f, 0x4c, 0xd2, 0x54,
    0x24, 0x63, 0x5f, 0xfd, 0xfa, 0x6b, 0xbd, 0x5f,
    0x33, 0x32, 0x72, 0x30, 0xa6, 0xac, 0xcf, 0x57,
    0x12, 0xd4, 0x95, 0x70, 0x62, 0x13, 0x91, 0xed,
    0xfc, 0xd7, 0xb8, 0xbf, 0x96, 0x63, 0xb3, 0x8f,
    0x3e, 0x28, 0x2f, 0xbf, 0xf1, 0xe5, 0xd3, 0x15,
    0x15, 0xed, 0x63, 0xc8, 0xad, 0x83, 0x0c, 0x4a,
    0x47, 0x0e, 0xbb, 0x0b, 0x49, 0x35, 0x24, 0xd7,
    0x4a, 0x49, 0xed, 0x5d, 0x34, 0x4c, 0x7e, 0x7e,
};

static char *create_temp_file(size_t size, uint8_t fill)
{
    char *path = NULL;
    GError *err = NULL;
    int fd = g_file_open_tmp("esp32s2-xts-XXXXXX.bin", &path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(fd, >=, 0);

    uint8_t chunk[4096];
    memset(chunk, fill, sizeof(chunk));
    size_t remaining = size;
    while (remaining > 0) {
        size_t n = MIN(remaining, sizeof(chunk));
        ssize_t w = write(fd, chunk, n);
        g_assert_cmpint(w, ==, (ssize_t)n);
        remaining -= n;
    }
    close(fd);
    return path;
}

static void efuse_program_block(QTestState *qts, uint32_t blk,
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

static void efuse_program_xts_key_block(QTestState *qts, uint32_t blk,
                                        const uint8_t key32[32])
{
    /* XTS-AES keys are stored in reverse byte order in eFuse blocks. */
    uint8_t rev[32];
    uint32_t words[8];
    for (int i = 0; i < 32; i++) {
        rev[i] = key32[31 - i];
    }
    memcpy(words, rev, sizeof(words));
    efuse_program_block(qts, blk, words, 8);
}

static void spi1_read_raw(QTestState *qts, uint32_t flash_addr,
                          uint8_t *out, uint32_t len)
{
    uint32_t off = 0;
    while (off < len) {
        uint32_t chunk = MIN(len - off, 64U);
        esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_USER1_REG, 23U << 26);
        esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_ADDR_REG, flash_addr + off);
        esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_MISO_DLEN_REG,
                       chunk * 8 - 1);
        esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_CMD_REG,
                       SPI_MEM_CMD_FLASH_READ);
        for (uint32_t i = 0; i < chunk; i += 4) {
            uint32_t w = esp_reg_readl(qts, S2_SPI1_BASE, SPI_MEM_W0_REG + i);
            memcpy(out + off + i, &w, MIN(4U, chunk - i));
        }
        off += chunk;
    }
}

static void xts_manual_write_chunk(QTestState *qts, uint32_t xts_base,
                                   uint32_t flash_addr, const uint8_t *pt,
                                   uint32_t size)
{
    uint32_t plain_offs = flash_addr % 64U;
    esp_reg_writel(qts, xts_base, XTS_DESTINATION_REG, 0);
    esp_reg_writel(qts, xts_base, XTS_LINESIZE_REG, size >> 5);
    esp_reg_writel(qts, xts_base, XTS_PHYS_ADDR_REG, flash_addr);
    for (uint32_t i = 0; i < size; i += 4) {
        uint32_t w;
        memcpy(&w, pt + i, 4);
        esp_reg_writel(qts, xts_base, XTS_PLAIN_0_REG + plain_offs + i, w);
    }
    esp_reg_writel(qts, xts_base, XTS_TRIGGER_REG, 1);
    g_assert_cmpuint(esp_reg_readl(qts, xts_base, XTS_STATE_REG), ==, 2);

    esp_reg_writel(qts, xts_base, XTS_RELEASE_REG, 1);
    g_assert_cmpuint(esp_reg_readl(qts, xts_base, XTS_STATE_REG), ==, 3);

    /* Issue WREN + FLASH_PP on SPI1; XTS-AES overrides address and data. */
    esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_CMD_REG, SPI_MEM_CMD_FLASH_WREN);
    esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_ADDR_REG,
                   (flash_addr & 0xffffffU) | (size << 24));
    esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_CMD_REG, SPI_MEM_CMD_FLASH_PP);

    esp_reg_writel(qts, xts_base, XTS_DESTROY_REG, 1);
    g_assert_cmpuint(esp_reg_readl(qts, xts_base, XTS_STATE_REG), ==, 0);
}

static void map_drom_page_and_read(QTestState *qts, uint32_t flash_page,
                                   uint8_t *out, uint32_t len)
{
    /* Map flash_page at DROM entry 128 (0x3F000000) and invalidate icache. */
    esp_reg_writel(qts, S2_EXTMEM_BASE, EXTMEM_PRO_IMMU_TABLE + 128 * 4,
                   flash_page);
    esp_reg_writel(qts, S2_EXTMEM_BASE, EXTMEM_PRO_ICACHE_CTRL,
                   EXTMEM_PRO_ICACHE_ENABLE | EXTMEM_PRO_ICACHE_INV_ENA);
    qtest_memread(qts, S2_DROM_BASE, out, len);
}

static void test_s2_xts_aes_128_manual_and_cache(void)
{
    g_autofree char *flash_path = create_temp_file(4 * 1024 * 1024, 0xff);
    g_autofree char *efuse_path = create_temp_file(4096, 0x00);

    QTestState *qts = qtest_initf(
        "-machine esp32s2 "
        "-drive file=%s,if=mtd,format=raw "
        "-drive file=%s,if=none,format=raw,id=efuse "
        "-global driver=nvram.esp32s2.efuse,property=drive,value=efuse",
        flash_path, efuse_path);

    uint8_t key128[32];
    uint8_t pt128[128];
    for (int i = 0; i < 32; i++) {
        key128[i] = (uint8_t)i;
    }
    for (int i = 0; i < 128; i++) {
        pt128[i] = (uint8_t)(0x20 + i);
    }

    /* Burn KEY1 (BLOCK5) = key128, KEY_PURPOSE_1 = XTS_AES_128_KEY, RD_DIS[1]=1 */
    efuse_program_xts_key_block(qts, 5, key128);
    uint32_t blk0[6] = {
        0,
        BIT(1),                     /* RD_DIS bit 1 -> masks KEY1 from CPU */
        KP_XTS_AES_128_KEY << 28,   /* KEY_PURPOSE_1 in rd_repeat_data1[31:28] */
        0, 0, 0,
    };
    efuse_program_block(qts, 0, blk0, 6);

    /* Verify RD_DIS masks KEY1 from CPU reads. */
    for (int i = 0; i < 8; i++) {
        g_assert_cmphex(esp_reg_readl(qts, S2_EFUSE_BASE,
                                      EFUSE_RD_KEY1_DATA0_REG + i * 4),
                        ==, 0);
    }

    /* Enable SPI manual encryption and encrypt 128 bytes in 16+16+32+64 chunks. */
    esp_reg_writel(qts, S2_SYSTEM_BASE, DPORT_EXT_DEV_ENC_DEC_CTRL,
                   DPORT_ENA_SPI_MAN_ENC);
    xts_manual_write_chunk(qts, S2_XTS_AES_BASE, 0x10000, pt128 + 0, 16);
    xts_manual_write_chunk(qts, S2_XTS_AES_BASE, 0x10010, pt128 + 16, 16);
    xts_manual_write_chunk(qts, S2_XTS_AES_BASE, 0x10020, pt128 + 32, 32);
    xts_manual_write_chunk(qts, S2_XTS_AES_BASE, 0x10040, pt128 + 64, 64);
    esp_reg_writel(qts, S2_SYSTEM_BASE, DPORT_EXT_DEV_ENC_DEC_CTRL, 0);

    /* Raw SPI flash must hold exact espsecure ciphertext. */
    uint8_t raw[128] = { 0 };
    spi1_read_raw(qts, 0x10000, raw, sizeof(raw));
    g_assert_cmpmem(raw, sizeof(raw),
                    vec_xts128_ct_0x10000, sizeof(vec_xts128_ct_0x10000));

    /* SPI_BOOT_CRYPT_CNT = 0 (even) -> cache passthrough (returns ciphertext). */
    uint8_t drom[128] = { 0 };
    map_drom_page_and_read(qts, 1, drom, sizeof(drom));
    g_assert_cmpmem(drom, sizeof(drom),
                    vec_xts128_ct_0x10000, sizeof(vec_xts128_ct_0x10000));

    /* SPI_BOOT_CRYPT_CNT = 1 (odd) -> transparent decryption returns plaintext. */
    uint32_t cnt1[6] = { 0, 0, 1U << 18, 0, 0, 0 };
    efuse_program_block(qts, 0, cnt1, 6);
    map_drom_page_and_read(qts, 1, drom, sizeof(drom));
    g_assert_cmpmem(drom, sizeof(drom), pt128, sizeof(pt128));

    /* SPI_BOOT_CRYPT_CNT = 3 (0b011, even popcount) -> passthrough again. */
    uint32_t cnt3[6] = { 0, 0, 3U << 18, 0, 0, 0 };
    efuse_program_block(qts, 0, cnt3, 6);
    map_drom_page_and_read(qts, 1, drom, sizeof(drom));
    g_assert_cmpmem(drom, sizeof(drom),
                    vec_xts128_ct_0x10000, sizeof(vec_xts128_ct_0x10000));

    /* SPI_BOOT_CRYPT_CNT = 7 (0b111, odd popcount) -> transparent decryption. */
    uint32_t cnt7[6] = { 0, 0, 7U << 18, 0, 0, 0 };
    efuse_program_block(qts, 0, cnt7, 6);
    map_drom_page_and_read(qts, 1, drom, sizeof(drom));
    g_assert_cmpmem(drom, sizeof(drom), pt128, sizeof(pt128));

    qtest_quit(qts);
    unlink(flash_path);
    unlink(efuse_path);
}

static void test_s2_xts_aes_256_rd_dis_and_cache(void)
{
    g_autofree char *flash_path = create_temp_file(4 * 1024 * 1024, 0xff);
    g_autofree char *efuse_path = create_temp_file(4096, 0x00);

    QTestState *qts = qtest_initf(
        "-machine esp32s2 "
        "-drive file=%s,if=mtd,format=raw "
        "-drive file=%s,if=none,format=raw,id=efuse "
        "-global driver=nvram.esp32s2.efuse,property=drive,value=efuse",
        flash_path, efuse_path);

    uint8_t key256[64];
    uint8_t pt128[128];
    for (int i = 0; i < 64; i++) {
        key256[i] = (uint8_t)(0x10 + i);
    }
    for (int i = 0; i < 128; i++) {
        pt128[i] = (uint8_t)(0x20 + i);
    }

    /* Burn KEY1 (BLOCK5) and KEY2 (BLOCK6) with RD_DIS and XTS-AES-256 purposes. */
    efuse_program_xts_key_block(qts, 5, key256);
    efuse_program_xts_key_block(qts, 6, key256 + 32);
    uint32_t blk0[6] = {
        0,
        BIT(1) | BIT(2),                              /* RD_DIS KEY1 & KEY2 */
        (7U << 18) | (KP_XTS_AES_256_KEY_1 << 28),    /* CRYPT_CNT=7, KP1=2 */
        KP_XTS_AES_256_KEY_2,                         /* KP2=3 in data2[3:0] */
        0, 0,
    };
    efuse_program_block(qts, 0, blk0, 6);

    /* Both key blocks must read as zero from CPU. */
    for (int i = 0; i < 8; i++) {
        g_assert_cmphex(esp_reg_readl(qts, S2_EFUSE_BASE,
                                      EFUSE_RD_KEY1_DATA0_REG + i * 4),
                        ==, 0);
        g_assert_cmphex(esp_reg_readl(qts, S2_EFUSE_BASE,
                                      EFUSE_RD_KEY2_DATA0_REG + i * 4),
                        ==, 0);
    }

    /* Encrypt via the 0x3F43A100 AHB alias at 0x20000 in 64+32+16+16 chunks. */
    esp_reg_writel(qts, S2_SYSTEM_BASE, DPORT_EXT_DEV_ENC_DEC_CTRL,
                   DPORT_ENA_SPI_MAN_ENC);
    xts_manual_write_chunk(qts, S2_XTS_AES_AHB_BASE, 0x20000, pt128 + 0, 64);
    xts_manual_write_chunk(qts, S2_XTS_AES_AHB_BASE, 0x20040, pt128 + 64, 32);
    xts_manual_write_chunk(qts, S2_XTS_AES_AHB_BASE, 0x20060, pt128 + 96, 16);
    xts_manual_write_chunk(qts, S2_XTS_AES_AHB_BASE, 0x20070, pt128 + 112, 16);
    esp_reg_writel(qts, S2_SYSTEM_BASE, DPORT_EXT_DEV_ENC_DEC_CTRL, 0);

    uint8_t raw[128] = { 0 };
    spi1_read_raw(qts, 0x20000, raw, sizeof(raw));
    g_assert_cmpmem(raw, sizeof(raw),
                    vec_xts256_ct_0x20000, sizeof(vec_xts256_ct_0x20000));

    uint8_t drom[128] = { 0 };
    map_drom_page_and_read(qts, 2, drom, sizeof(drom));
    g_assert_cmpmem(drom, sizeof(drom), pt128, sizeof(pt128));

    qtest_quit(qts);
    unlink(flash_path);
    unlink(efuse_path);
}

static void test_s2_xts_aes_download_mode_disable(void)
{
    g_autofree char *flash_path = create_temp_file(4 * 1024 * 1024, 0xff);
    g_autofree char *efuse_path = create_temp_file(4096, 0x00);

    /* Boot with BOOT button held (GPIO0 low -> download boot mode). */
    QTestState *qts = qtest_initf(
        "-machine esp32s2,boot-button=on "
        "-drive file=%s,if=mtd,format=raw "
        "-drive file=%s,if=none,format=raw,id=efuse "
        "-global driver=nvram.esp32s2.efuse,property=drive,value=efuse",
        flash_path, efuse_path);

    uint8_t key128[32];
    uint8_t pt16[16];
    for (int i = 0; i < 32; i++) {
        key128[i] = (uint8_t)i;
    }
    for (int i = 0; i < 16; i++) {
        pt16[i] = (uint8_t)(0x20 + i);
    }

    efuse_program_xts_key_block(qts, 5, key128);
    uint32_t blk0[6] = { 0, 0, KP_XTS_AES_128_KEY << 28, 0, 0, 0 };
    efuse_program_block(qts, 0, blk0, 6);

    /* With DIS_DOWNLOAD_MANUAL_ENCRYPT=0, download manual encrypt succeeds. */
    esp_reg_writel(qts, S2_SYSTEM_BASE, DPORT_EXT_DEV_ENC_DEC_CTRL,
                   DPORT_ENA_DL_MAN_ENC);
    xts_manual_write_chunk(qts, S2_XTS_AES_BASE, 0x10000, pt16, 16);

    uint8_t raw[16] = { 0 };
    spi1_read_raw(qts, 0x10000, raw, sizeof(raw));
    g_assert_cmpmem(raw, sizeof(raw), vec_xts128_ct_0x10000, 16);

    /* Burn DIS_DOWNLOAD_MANUAL_ENCRYPT (bit 19 in rd_repeat_data0). */
    uint32_t dis_dl[6] = { 0, BIT(19), 0, 0, 0, 0 };
    efuse_program_block(qts, 0, dis_dl, 6);

    /* Pre-fill SPI1 W0..W3 with a sentinel; XTS-AES must NOT override it. */
    const uint32_t sentinel[4] = {
        0x11223344U, 0x55667788U, 0x99aabbccU, 0xddeeff00U,
    };
    for (int i = 0; i < 4; i++) {
        esp_reg_writel(qts, S2_SPI1_BASE, SPI_MEM_W0_REG + i * 4, sentinel[i]);
    }
    xts_manual_write_chunk(qts, S2_XTS_AES_BASE, 0x10080, pt16, 16);

    spi1_read_raw(qts, 0x10080, raw, sizeof(raw));
    g_assert_cmpmem(raw, sizeof(raw), sentinel, sizeof(sentinel));

    qtest_quit(qts);
    unlink(flash_path);
    unlink(efuse_path);
}

static void register_s2_xts_aes_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/xts-aes/esp32s2/xts128-manual-and-cache",
                       test_s2_xts_aes_128_manual_and_cache);
        qtest_add_func("/esp/xts-aes/esp32s2/xts256-rd-dis-and-cache",
                       test_s2_xts_aes_256_rd_dis_and_cache);
        qtest_add_func("/esp/xts-aes/esp32s2/download-mode-disable",
                       test_s2_xts_aes_download_mode_disable);
    }
}

ESP_QTEST_SUITE(register_s2_xts_aes_tests)
