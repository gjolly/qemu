/*
 * ESP32-S2 flash MMU: IDF v5.5 uses IBUS2 for bootloader header reads.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or later.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "esp-qtest.h"

#define MMU_TABLE 0x61801000
#define ICACHE_CTRL 0x61800040

static void test_s2_flash_mmu(void)
{
    static const uint8_t header[] = {
        0xe9, 0x06, 0x02, 0x20, 0xe4, 0x4e, 0x02, 0x40,
        0xee, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    };
    g_autofree char *path = NULL;
    g_autofree char *args = NULL;
    g_autofree uint8_t *flash = g_malloc0(4 * MiB);
    uint8_t actual[sizeof(header)];
    int fd = g_file_open_tmp("esp32s2-mmu-XXXXXX", &path, NULL);
    QTestState *qts;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    memcpy(flash + 0x10000, header, sizeof(header));
    memcpy(flash + 0x23450, header, sizeof(header));
    g_assert_true(g_file_set_contents(path, (char *)flash, 4 * MiB, NULL));
    args = g_strdup_printf("-machine esp32s2 "
                           "-drive file=%s,if=mtd,format=raw -snapshot", path);
    qts = qtest_init(args);

    /* The erased fallback beyond DROM must not hide peripheral stubs. */
    g_assert_cmphex(qtest_readl(qts, 0x3f4c1010), ==, 0);

    /* Bootloader FLASH_READ_VADDR: IBUS2 entry 128 + 0x37. */
    qtest_writel(qts, MMU_TABLE + 183 * 4, 0x8001);
    qtest_writel(qts, ICACHE_CTRL, 1);
    qtest_memread(qts, 0x3f370000, actual, sizeof(actual));
    g_assert_cmpmem(actual, sizeof(actual), header, sizeof(header));

    /* DROM page zero is mapped, not a hardwired flash-page-zero alias. */
    qtest_writel(qts, MMU_TABLE + 128 * 4, 0x8002);
    qtest_memread(qts, 0x3f003450, actual, sizeof(actual));
    g_assert_cmpmem(actual, sizeof(actual), header, sizeof(header));
    qtest_writel(qts, MMU_TABLE + 128 * 4, 0x8001);
    qtest_memread(qts, 0x3f000000, actual, sizeof(actual));
    g_assert_cmpmem(actual, sizeof(actual), header, sizeof(header));

    /* IROM's first visible page is IBUS0 entry 8, not entry zero. */
    qtest_writel(qts, MMU_TABLE + 8 * 4, 0x8002);
    qtest_memread(qts, 0x40083450, actual, sizeof(actual));
    g_assert_cmpmem(actual, sizeof(actual), header, sizeof(header));

    qtest_writel(qts, MMU_TABLE + 183 * 4, 0x4000);
    g_assert_cmphex(qtest_readl(qts, 0x3f370000), ==, 0xffffffff);
    qtest_writel(qts, ICACHE_CTRL, 0);
    g_assert_cmphex(qtest_readl(qts, 0x40083450), ==, 0xffffffff);
    qtest_quit(qts);
    unlink(path);
}

static void test_s2_from_cpu_intr(void)
{
    const uint32_t dport_from_cpu0 = 0x3f4c0058;
    const uint32_t intmatrix_status0 = 0x3f4c217c;
    QTestState *qts = qtest_init("-machine esp32s2");

    for (unsigned i = 0; i < 4; i++) {
        uint32_t reg = dport_from_cpu0 + i * 4;
        uint32_t bit = 1u << (28 + i);

        g_assert_cmphex(qtest_readl(qts, intmatrix_status0) & bit, ==, 0);
        qtest_writel(qts, reg, 1);
        g_assert_cmphex(qtest_readl(qts, intmatrix_status0) & bit, ==, bit);
        qtest_writel(qts, reg, 0);
        g_assert_cmphex(qtest_readl(qts, intmatrix_status0) & bit, ==, 0);
    }

    qtest_quit(qts);
}

static void test_s2_cpu_clock_conf(void)
{
    const uint32_t dport_cpu_per_conf = 0x3f4c0018;
    const uint32_t dport_sysclk_conf = 0x3f4c008c;
    const uint32_t sysclk_default = (1u << 0) | (1u << 10) | (40u << 12) | (1u << 19);
    const uint32_t cpuper_default = (1u << 0) | (1u << 2);
    QTestState *qts = qtest_init("-machine esp32s2");

    /* Boot defaults: PLL 480 MHz, 160 MHz CPU (CPUPERIOD_SEL=1), 40 MHz XTAL */
    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf), ==, cpuper_default);
    g_assert_cmphex(qtest_readl(qts, dport_sysclk_conf), ==, sysclk_default);

    /* 480 MHz PLL (PLL_FREQ_SEL=1): 80 MHz (0), 160 MHz (1), 240 MHz (2) */
    qtest_writel(qts, dport_cpu_per_conf, 0x4u);
    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf) & 0x7u, ==, 0x4u);

    qtest_writel(qts, dport_cpu_per_conf, 0x6u);
    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf) & 0x7u, ==, 0x6u);

    /* 320 MHz PLL (PLL_FREQ_SEL=0): 80 MHz (0) and 160 MHz (1) */
    qtest_writel(qts, dport_cpu_per_conf, 0x0u);
    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf) & 0x7u, ==, 0x0u);

    qtest_writel(qts, dport_cpu_per_conf, 0x1u);
    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf) & 0x7u, ==, 0x1u);

    /* XTAL (SOC_CLK_SEL=0) with PRE_DIV_CNT = 0 (40 MHz), 1 (20 MHz), 3 (10 MHz) */
    for (uint32_t div = 0; div <= 3; div++) {
        qtest_writel(qts, dport_sysclk_conf, div);
        uint32_t v = qtest_readl(qts, dport_sysclk_conf);
        g_assert_cmphex(v & 0x3ffu, ==, div);
        g_assert_cmphex((v >> 10) & 0x3u, ==, 0u);
        g_assert_cmphex((v >> 12) & 0x7fu, ==, 40u);
    }

    /* QMP system_reset must restore both clock registers to reset defaults */
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(qtest_readl(qts, dport_cpu_per_conf), ==, cpuper_default);
    g_assert_cmphex(qtest_readl(qts, dport_sysclk_conf), ==, sysclk_default);

    qtest_quit(qts);
}

static void register_cache_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/cache/esp32s2/flash-mmu", test_s2_flash_mmu);
        qtest_add_func("/esp/cache/esp32s2/from-cpu-intr", test_s2_from_cpu_intr);
        qtest_add_func("/esp/cache/esp32s2/cpu-clock-conf", test_s2_cpu_clock_conf);
    }
}

ESP_QTEST_SUITE(register_cache_tests)
