/*
 * ESP32-S2 RSA / MPI accelerator qtest: DATE/CLEAN/IDLE registers, peripheral
 * and AHB alias access, 3072-bit MODEXP, MODMULT, MULT, and IRQ 54 delivery.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "esp-qtest.h"

#define S2_RSA_BASE                 0x6003c000U
#define S2_RSA_AHB_BASE             0x3f43c000U
#define S2_INTMATRIX_BASE           0x3f4c2000U
#define S2_INTMATRIX_STATUS_WORD1   (S2_INTMATRIX_BASE + 0x17c + 4)
#define S2_RSA_INTR_SOURCE          54

/* RSA memory blocks (512 bytes / 128 words each) */
#define RSA_MEM_M_BLOCK_BASE        0x000
#define RSA_MEM_Z_BLOCK_BASE        0x200
#define RSA_MEM_Y_BLOCK_BASE        0x400
#define RSA_MEM_X_BLOCK_BASE        0x600

/* RSA control/status registers */
#define RSA_M_PRIME_REG             0x800
#define RSA_MODE_REG                0x804
#define RSA_CLEAN_REG               0x808
#define RSA_MODEXP_START_REG        0x80c
#define RSA_MODMULT_START_REG       0x810
#define RSA_MULT_START_REG          0x814
#define RSA_IDLE_REG                0x818
#define RSA_CLEAR_INTERRUPT_REG     0x81c
#define RSA_CONSTANT_TIME_REG       0x820
#define RSA_SEARCH_ENABLE_REG       0x824
#define RSA_SEARCH_POS_REG          0x828
#define RSA_INTERRUPT_ENA_REG       0x82c
#define RSA_DATE_REG                0x830

#define S2_RSA_DATE_EXPECTED        0x20190425U

static void rsa_write_block(QTestState *qts, uint32_t base, uint32_t blk_off,
                            const uint32_t *words, size_t nwords)
{
    for (size_t i = 0; i < nwords; i++) {
        esp_reg_writel(qts, base, blk_off + i * 4, words[i]);
    }
}

static void test_s2_rsa_regs_and_alias(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");

    /* DATE, CLEAN, IDLE via both 0x6003C000 and 0x3F43C000. */
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_DATE_REG),
                    ==, S2_RSA_DATE_EXPECTED);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE, RSA_DATE_REG),
                    ==, S2_RSA_DATE_EXPECTED);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_IDLE_REG), ==, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE, RSA_IDLE_REG), ==, 1);

    /* Write via peripheral window, read back via AHB alias, then verify CLEAN clears all blocks. */
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MEM_M_BLOCK_BASE, 0x11223344U);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MEM_X_BLOCK_BASE, 0x55667788U);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MEM_Y_BLOCK_BASE, 0x99aabbccU);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MEM_Z_BLOCK_BASE, 0xddeeff00U);

    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE, RSA_MEM_M_BLOCK_BASE),
                    ==, 0x11223344U);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE, RSA_MEM_X_BLOCK_BASE),
                    ==, 0x55667788U);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE, RSA_MEM_Y_BLOCK_BASE),
                    ==, 0x99aabbccU);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE, RSA_MEM_Z_BLOCK_BASE),
                    ==, 0xddeeff00U);

    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_CLEAN_REG), ==, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_MEM_M_BLOCK_BASE), ==, 0);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_MEM_X_BLOCK_BASE), ==, 0);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_MEM_Y_BLOCK_BASE), ==, 0);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_MEM_Z_BLOCK_BASE), ==, 0);

    qtest_quit(qts);
}

static void test_s2_rsa_modexp_3072(void)
{
    static const uint32_t expected_z[96] = {
        0x59220cafU, 0x1f9df8d7U, 0x79a738deU, 0x150af5e0U,
        0x56740971U, 0x03a2131aU, 0x87105181U, 0xd872c9e1U,
        0xaac895c2U, 0x88b8bd13U, 0xd65418bfU, 0xe41cf930U,
        0x492d7babU, 0xcfc7c29eU, 0xcb889823U, 0x43e0dd74U,
        0x91677315U, 0x33e6b021U, 0x0c6fb0d1U, 0x3f8a2f89U,
        0xe047e5ccU, 0xe45d7089U, 0xac189bf0U, 0xae0d46feU,
        0x4232c677U, 0x247aceb5U, 0xdc06d85bU, 0x78956e81U,
        0x7a08d828U, 0xbbf8f5feU, 0xe0f75c42U, 0x88146701U,
        0x34fed4e5U, 0x43593f6aU, 0x921721d8U, 0x87dcab9fU,
        0xb92a04a7U, 0x0376c3ceU, 0x3323de44U, 0xf9937accU,
        0x620a15b9U, 0xbfc4d338U, 0x8e8e0531U, 0x21f1e799U,
        0x81b1c67bU, 0x2ebd805bU, 0x6737336aU, 0x45c89e2cU,
        0xe0da8826U, 0xfea1b114U, 0x7399c57bU, 0x16c0fe9bU,
        0xf6a61a75U, 0xcd2cd5c5U, 0xa46d5df2U, 0xbebdffa8U,
        0xae6afeb2U, 0x39965e52U, 0xde5ef1fbU, 0x82a6abdaU,
        0x26468e8cU, 0x6a5a4259U, 0xb02e8750U, 0xf9286deeU,
        0xd2ddfa23U, 0x082293b7U, 0xa4e391f5U, 0xe4872256U,
        0x8e4095d4U, 0xb6dff521U, 0x185acd02U, 0x56d3b136U,
        0x2f785041U, 0x7eefe0fdU, 0x1f3cf91aU, 0xf6bdc241U,
        0xd2b4a780U, 0xb63f06e4U, 0x661525a5U, 0x9c7244d1U,
        0xd8ae848aU, 0x442ecc73U, 0x9ef94baeU, 0x9cd0e4f4U,
        0x1d37c836U, 0x485febc1U, 0x68a57633U, 0x3bad5163U,
        0x49b74166U, 0xa85e5c3bU, 0x3a0c3cf7U, 0xe37bc5a2U,
        0x60490edbU, 0x7dc2c25aU, 0x6b1ca4ccU, 0x3249ad2cU,
    };

    static const uint32_t rb_3072[96] = {
        0x975eb44dU, 0x31aa5e50U, 0x37b934dfU, 0x7f5b42c4U,
        0xe7c3076cU, 0x26d7f6e9U, 0x2281dd93U, 0xd4bb30daU,
        0x962b6652U, 0x07c26474U, 0x600f37ebU, 0x6540f917U,
        0x4c3da253U, 0x441de875U, 0x56cdea8dU, 0x1ebfefc9U,
        0x520e7a60U, 0xe0eb42a4U, 0xba3f3178U, 0xd6282851U,
        0xe30ab72cU, 0x01f7a333U, 0x2a939377U, 0xde0df85aU,
        0x71c34b34U, 0xa753ee3bU, 0xba5131d7U, 0x3d236d90U,
        0xd74f5788U, 0xc1104dc1U, 0x02a3543cU, 0x09fda081U,
        0xe23fcbd1U, 0x629d9facU, 0x53a652e2U, 0x039d50aeU,
        0x7984e40bU, 0xc4840886U, 0x4f6420f1U, 0x146edab3U,
        0xa708cc28U, 0x2b26f07fU, 0xbf4f8ec4U, 0xe9f9faefU,
        0x0023c8ceU, 0xf6a74494U, 0xffe9c5a0U, 0x197092edU,
        0x01427aa4U, 0xc971801eU, 0xcb2971a6U, 0xf99a5ff7U,
        0x2a64ea0aU, 0xfedc7a60U, 0x19268c69U, 0x3f10d538U,
        0x12e0daffU, 0xdd85f213U, 0x4990d97cU, 0xdbba75d8U,
        0xb0f05a78U, 0xe7423baaU, 0x1f74e594U, 0x057f921cU,
        0x4c610480U, 0xe1d08e02U, 0xb4e2da20U, 0xa40a1160U,
        0x8161a8c8U, 0x2b0a35c3U, 0x2ddb55a8U, 0xf239fa22U,
        0x87a57d62U, 0xc938172cU, 0x9ebbe8a0U, 0xcc549734U,
        0xa046ab44U, 0x569c0994U, 0xf90b1f2bU, 0x93f85692U,
        0x7c38a2ddU, 0xa8e5c9dfU, 0xc993ed68U, 0x7ac3dcbaU,
        0x66d72b6bU, 0xf28b34f5U, 0xea892774U, 0x948c4c49U,
        0x3947144eU, 0xd0476e7dU, 0x2068574fU, 0x20549997U,
        0x29fbd05aU, 0x142aad4aU, 0x46c255cbU, 0xef53cfedU,
    };
    const uint32_t mprime_3072 = 0x939fc635U;

    uint32_t n_words[96];
    uint32_t x_words[96];
    uint32_t y_words[96] = { 0 };

    for (uint32_t i = 0; i < 96; i++) {
        n_words[i] = (0x9e3779b9U * (i + 1)) ^ 0xa5a55a5aU;
        x_words[i] = (0x243f6a88U * (i + 1)) ^ 0x5a5aa5a5U;
    }
    n_words[0] |= 1U;
    n_words[95] |= 0x80000000U;
    x_words[95] &= 0x7fffffffU;
    y_words[0] = 65537U;

    QTestState *qts = qtest_init("-machine esp32s2");

    /* Verify 3072-bit sig^e mod N via 0x6003C000 and read result via 0x3F43C000. */
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_CLEAN_REG), ==, 1);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MODE_REG, 96 - 1);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_M_PRIME_REG, mprime_3072);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_M_PRIME_REG),
                    ==, mprime_3072);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_M_BLOCK_BASE, n_words, 96);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_Z_BLOCK_BASE, rb_3072, 96);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_X_BLOCK_BASE, x_words, 96);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_Y_BLOCK_BASE, y_words, 96);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MODEXP_START_REG, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_IDLE_REG), ==, 1);

    for (size_t i = 0; i < 96; i++) {
        g_assert_cmphex(esp_reg_readl(qts, S2_RSA_AHB_BASE,
                                      RSA_MEM_Z_BLOCK_BASE + i * 4),
                        ==, expected_z[i]);
    }

    qtest_quit(qts);
}

static void test_s2_rsa_modmult_mult_and_irq(void)
{
    static const uint32_t m256[8] = {
        0x9b224a21U, 0x1f0f3742U, 0x0c7bbd57U, 0x4d4d1f6eU,
        0x0576d745U, 0xdf6d3313U, 0x652cdb99U, 0x8f74fc6fU,
    };
    static const uint32_t x256[8] = {
        0x915e0b1dU, 0x8967b5b4U, 0xf247b1feU, 0x52eba1c8U,
        0x123e4292U, 0xea8d84e8U, 0x58c60569U, 0x6c76157cU,
    };
    static const uint32_t y256[8] = {
        0x44115981U, 0xdc770200U, 0x886b35edU, 0x37462f6fU,
        0x3c36d439U, 0x30cdf689U, 0xee5bb7faU, 0x2aa44e57U,
    };
    static const uint32_t z256_modmul[8] = {
        0x17aebf60U, 0xdb8f82cbU, 0x524dd621U, 0x588f6832U,
        0xf0b3b3dcU, 0x1e25a435U, 0x8f76ac31U, 0x14e20286U,
    };
    static const uint32_t z512_mul[16] = {
        0x632dae9dU, 0x259a32b9U, 0xfe2cf36fU, 0xfb8cf802U,
        0x1af1b4e0U, 0x29c09792U, 0x87690f64U, 0xdbf6c046U,
        0x8f5e17dcU, 0x3df7b41eU, 0x4df56c9cU, 0xbbf513beU,
        0xd2c8d57fU, 0x005d8447U, 0x65e32ff3U, 0x1210fc5dU,
    };
    static const uint32_t rb_256[8] = {
        0xdf673fccU, 0xcc15019eU, 0xbb3be30dU, 0x071a0025U,
        0x5872d47dU, 0x4a70ccf4U, 0xd789c1f3U, 0x55de83a7U,
    };
    const uint32_t mprime_256 = 0x8c14461fU;
    const uint32_t irq_bit = BIT(S2_RSA_INTR_SOURCE - 32);

    QTestState *qts = qtest_init("-machine esp32s2");

    /* Enable RSA interrupt and confirm IRQ 54 is initially clear. */
    esp_reg_writel(qts, S2_RSA_BASE, RSA_INTERRUPT_ENA_REG, 1);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_INTERRUPT_ENA_REG), ==, 1);
    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STATUS_WORD1) & irq_bit, ==, 0);

    /* 256-bit MODMULT: Z = X * Y mod M (with Montgomery M_PRIME and R^2 mod M) */
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_CLEAN_REG), ==, 1);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MODE_REG, 8 - 1);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_M_PRIME_REG, mprime_256);
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_M_PRIME_REG),
                    ==, mprime_256);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_M_BLOCK_BASE, m256, 8);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_Z_BLOCK_BASE, rb_256, 8);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_X_BLOCK_BASE, x256, 8);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_Y_BLOCK_BASE, y256, 8);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MODMULT_START_REG, 1);

    /* Verify IRQ 54 asserted and clears on RSA_CLEAR_INTERRUPT_REG. */
    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STATUS_WORD1) & irq_bit,
                    ==, irq_bit);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_CLEAR_INTERRUPT_REG, 1);
    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STATUS_WORD1) & irq_bit, ==, 0);

    for (size_t i = 0; i < 8; i++) {
        g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE,
                                      RSA_MEM_Z_BLOCK_BASE + i * 4),
                        ==, z256_modmul[i]);
    }

    /* 256x256 -> 512-bit MULT: X in X_MEM[0..7], Y in Z_MEM[8..15], MODE = 15 */
    g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE, RSA_CLEAN_REG), ==, 1);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MODE_REG, 16 - 1);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_X_BLOCK_BASE, x256, 8);
    rsa_write_block(qts, S2_RSA_BASE, RSA_MEM_Z_BLOCK_BASE + 8 * 4, y256, 8);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_MULT_START_REG, 1);

    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STATUS_WORD1) & irq_bit,
                    ==, irq_bit);
    esp_reg_writel(qts, S2_RSA_BASE, RSA_CLEAR_INTERRUPT_REG, 1);
    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STATUS_WORD1) & irq_bit, ==, 0);

    for (size_t i = 0; i < 16; i++) {
        g_assert_cmphex(esp_reg_readl(qts, S2_RSA_BASE,
                                      RSA_MEM_Z_BLOCK_BASE + i * 4),
                        ==, z512_mul[i]);
    }

    qtest_quit(qts);
}

static void register_s2_rsa_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/rsa/esp32s2/regs-and-alias",
                       test_s2_rsa_regs_and_alias);
        qtest_add_func("/esp/rsa/esp32s2/modexp-3072",
                       test_s2_rsa_modexp_3072);
        qtest_add_func("/esp/rsa/esp32s2/modmult-mult-and-irq",
                       test_s2_rsa_modmult_mult_and_irq);
    }
}

ESP_QTEST_SUITE(register_s2_rsa_tests)
