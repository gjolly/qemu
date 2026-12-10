/*
 * ESP32-S2 SoC and Machine
 *
 * Copyright (c) 2023-2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * Derived from hw/xtensa/esp32s3.c. The ESP32-S2 is a single-core LX7 with a
 * smaller internal address map, its flash cache and MMU in a separate EXTMEM
 * block at 0x61800000 (hw/misc/esp32s2_cache.c) and no GDMA.
 *
 * Address map (ESP-IDF 5.5, soc/esp32s2):
 *   ROM          0x40000000  instruction only, vector table + ROM code
 *   IRAM/DRAM    0x40020000 / 0x3FFB0000 (same 320KB SRAM, two views)
 *   RTC data     0x3FF9E000  + 0x50000000 alias
 *   IROM/DROM    0x40080000 / 0x3F000000 through the 64KB-page MMU
 *   DPORT        0x3F4C0000  (clock control), alias 0x60000000
 *   EXTMEM       0x61800000  (flash cache control, MMU tables)
 *   peripherals  0x3F400000.. (register addresses)
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "qemu/memalign.h"
#include "exec/exec-all.h"
#include "exec/memory.h"
#include "hw/hw.h"
#include "hw/boards.h"
#include "hw/loader.h"
#include "hw/sysbus.h"
#include "hw/misc/unimp.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "qemu/datadir.h"
#include "sysemu/sysemu.h"
#include "sysemu/reset.h"
#include "sysemu/cpus.h"
#include "sysemu/runstate.h"
#include "sysemu/blockdev.h"
#include "sysemu/block-backend.h"
#include "elf.h"

#include "target/xtensa/cpu.h"
#include "core-esp32s2/core-isa.h"

#include "hw/misc/esp32s2_reg.h"
#include "hw/misc/esp32s2_rtc_cntl.h"
#include "hw/misc/esp32s2_cache.h"
#include "hw/nvram/esp32s2_efuse.h"
#include "hw/misc/esp32s3_rng.h"
#include "hw/dma/esp32s2_crypto_dma.h"
#include "hw/misc/esp32s2_aes.h"
#include "hw/misc/esp32s2_xts_aes.h"
#include "hw/misc/esp32s3_sha.h"
#include "hw/misc/esp32s2_rsa.h"
#include "hw/misc/esp32s2_hmac.h"
#include "hw/xtensa/esp32s2_intc.h"
#include "hw/ssi/esp32s2_spi.h"
#include "hw/char/esp32s2_uart.h"
#include "hw/gpio/esp32s2_gpio.h"
#include "hw/timer/esp32s3_timg.h"
#include "hw/timer/esp32s2_systimer.h"
#include "hw/usb/esp32s2_usb_otg.h"

#include "cpu_esp32s3.h"

#define TYPE_ESP32S2_MACHINE MACHINE_TYPE_NAME("esp32s2")
#define TYPE_ESP32S2_SOC "xtensa.esp32s2"
#define ESP32S2_SOC(obj) OBJECT_CHECK(Esp32s2SocState, (obj), TYPE_ESP32S2_SOC)

#define TYPE_ESP32S2_CPU XTENSA_CPU_TYPE_NAME("esp32s2")

#define MB (1024 * 1024)
#define ESP32S2_UART_COUNT 2

/* S2 window sizes, from esp-idf soc/esp32s2/include/soc/soc.h */
#define ESP32S2_RTC_DATA_SIZE   0x2000

/* Resets: only the PRO CPU and the digital peripherals exist */
#define ESP32S2_SOC_RESET_PROCPU 0x1
#define ESP32S2_SOC_RESET_PERIPH 0x4
#define ESP32S2_SOC_RESET_DIG    (ESP32S2_SOC_RESET_PROCPU | ESP32S2_SOC_RESET_PERIPH)
#define ESP32S2_SOC_RESET_ALL    (0x8 | ESP32S2_SOC_RESET_DIG)

#define ESP32S2_IO_WARNING 0

/**
 * The boot code polls the I2C/BBPLL analog registers waiting for the PLL to
 * report calibrated. They are not modelled; report calibration as done so the
 * ROM proceeds. This is the same shortcut the ESP32-S3 machine takes.
 */
#define ESP32S2_I2C_MST_ANA_CONF0_REG  0x6000E040
#define ESP32S2_I2C_MST_BBPLL_CAL_DONE BIT(24)
#define ESP32S2_APB_CTRL_PERI_CALI_CFG_REG 0x3F426150

/*
 * The ESP32 ROM reads a small parameter table stored next to its reset vector
 * (0x40000400 + 16*n, filled by the ROM build) for the ROM data move and the
 * interrupt handler base. The espressif/esp-rom-elfs image starts at the reset
 * vector, so those words are not part of the blob.
 *
 * Only the words this ROM actually consumes are set here, with the values
 * encoded in the ROM instructions themselves (the l32r literals at
 * 0x40000404..0x4000043c and the data moves it performs):
 *   - table 1 holds the cache-attribute words and the witlb loop bound;
 *   - table 2 holds the ROM data start/end that drive the unpack loop.
 * Everything else keeps the ROM's own stored value.
 */
static const struct {
    hwaddr addr;
    uint32_t value;
} esp32s2_rom_params[] = {
    { 0x40000404, 0x0000abab },     /* ROM literals under table 0 */
    { 0x40000408, 0x7fffffff },
    { 0x4000040c, 0x40000000 },     /* vecbase */
    { 0x40000410, 0x2222211f },     /* cache attributes */
    { 0x40000414, 0xe0000000 },     /* cache-attr window mask */
    { 0x40000418, 0x400004b3 },     /* witlb loop bound */
    { 0x4000041c, 0x00000000 },     /* optional ROM hook */
};

typedef struct Esp32s2SocState {
    /*< private >*/
    DeviceState parent_obj;

    /*< public >*/
    XtensaCPU cpu;
    Esp32s2IntMatrixState intmatrix;
    ESP32S2UARTState uart[ESP32S2_UART_COUNT];
    ESP32S2GPIOState gpio;
    Esp32s3RngState rng;
    ESP32S2CryptoDmaState crypto_dma;
    ESP32S2AesState aes;
    ESP32S2XtsAesState xts_aes;
    ESP32S3ShaState sha;
    ESP32S2RsaState rsa;
    ESP32S2HmacState hmac;

    Esp32s2RtcCntlState rtc_cntl;
    BusState rtc_bus;
    BusState periph_bus;

    MemoryRegion cpu_specific_mem;
    MemoryRegion periph_mem;
    MemoryRegion extmem_mem;
    MemoryRegion iomem;

    ESP32S2SpiState spi1;
    ESP32S2CacheState cache;
    ESP32S2EfuseState efuse;
    ESP32S3TimgState timg[2];
    ESP32S2SysTimerState systimer;
    ESP32S2UsbOtgState usb_otg;

    uint32_t requested_reset;
    bool cpu_stall_level;
} Esp32s2SocState;

static void esp32s2_update_runstall(Esp32s2SocState *s)
{
    CPUXtensaState *env = &s->cpu.env;

    if (s->cpu_stall_level == env->runstall) {
        return;
    }
    if (!s->cpu_stall_level) {
        cpu_reset_interrupt(CPU(&s->cpu), CPU_INTERRUPT_HALT);
    }
    xtensa_runstall(env, s->cpu_stall_level);
}

static void esp32s2_dig_reset(void *opaque, int n, int level)
{
    Esp32s2SocState *s = ESP32S2_SOC(opaque);

    if (level) {
        s->requested_reset = ESP32S2_SOC_RESET_DIG;
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

static void esp32s2_cpu_reset(void *opaque, int n, int level)
{
    Esp32s2SocState *s = ESP32S2_SOC(opaque);

    if (level) {
        s->requested_reset = ESP32S2_SOC_RESET_PROCPU;
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

static void esp32s2_cpu_stall(void *opaque, int n, int level)
{
    Esp32s2SocState *s = ESP32S2_SOC(opaque);

    s->cpu_stall_level = level;
    esp32s2_update_runstall(s);
}

static void esp32s2_clk_update(void *opaque, int n, int level)
{
    Esp32s2SocState *s = ESP32S2_SOC(opaque);
    uint32_t sysclk, cpuper, soc_clk_sel, pre_div_cnt, cpuperiod_sel;
    bool pll_480m;
    uint32_t cpu_clk_freq = 40000000;

    if (!level) {
        return;
    }

    sysclk = s->cache.regs[A_DPORT_SYSCLK_CONF / 4];
    cpuper = s->cache.regs[A_DPORT_CPU_PER_CONF / 4];
    soc_clk_sel = (sysclk >> 10) & 3;
    pre_div_cnt = sysclk & 0x3ff;
    cpuperiod_sel = cpuper & 3;
    pll_480m = (cpuper & BIT(2)) != 0;

    if (soc_clk_sel == 0) {
        /* XTAL 40 MHz / (DPORT_PRE_DIV_CNT + 1) */
        cpu_clk_freq = 40000000u / (pre_div_cnt + 1u);
    } else if (soc_clk_sel == 1) {
        /*
         * PLL: DPORT_PLL_FREQ_SEL=1 -> 480 MHz PLL (80/160/240 MHz);
         * DPORT_PLL_FREQ_SEL=0 -> 320 MHz PLL (80/160 MHz).
         */
        if (pll_480m) {
            static const uint32_t pll480_freqs[] = {
                80000000, 160000000, 240000000, 240000000
            };
            cpu_clk_freq = pll480_freqs[cpuperiod_sel];
        } else {
            static const uint32_t pll320_freqs[] = {
                80000000, 160000000, 160000000, 160000000
            };
            cpu_clk_freq = pll320_freqs[cpuperiod_sel];
        }
    }

    clock_update_hz(s->cpu.clock, cpu_clk_freq);
}

static void esp32s2_soc_add_periph_device(MemoryRegion *dest, void *dev,
                                          hwaddr base_addr)
{
    MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 0);
    memory_region_add_subregion_overlap(dest, base_addr, mr, 0);
}

static void esp32s2_init_spi_flash(Esp32s2SocState *ms, BlockBackend *blk)
{
    DeviceState *spi_master = DEVICE(&ms->spi1);
    BusState *spi_bus = qdev_get_child_bus(spi_master, "spi");
    const char *flash_model = NULL;
    const int64_t image_size = blk_getlength(blk);

    switch (image_size) {
    case 2 * MB:
        flash_model = "w25x16";
        break;
    case 4 * MB:
        flash_model = "gd25q32";
        break;
    case 8 * MB:
        flash_model = "gd25q64";
        break;
    case 16 * MB:
        flash_model = "is25lp128";
        break;
    default:
        error_report("Drive size error: only 2, 4, 8, and 16MB images are supported");
        return;
    }

    /* Same flash models as the ESP32-S3 machine */
    DeviceState *flash_dev = qdev_new(flash_model);
    qdev_prop_set_drive(flash_dev, "drive", blk);
    qdev_realize(flash_dev, spi_bus, &error_fatal);
    qdev_connect_gpio_out_named(spi_master, SSI_GPIO_CS, 0,
                                qdev_get_gpio_in_named(flash_dev, SSI_GPIO_CS, 0));
}

static void esp32s2_soc_realize(DeviceState *dev, Error **errp)
{
    Esp32s2SocState *s = ESP32S2_SOC(dev);
    DeviceState *intmatrix_dev = DEVICE(&s->intmatrix);
    MemoryRegion *sys_mem = get_system_memory();

    MemoryRegion *ram = g_new(MemoryRegion, 1);
    MemoryRegion *rtcslow = g_new(MemoryRegion, 1);
    MemoryRegion *rtcalias = g_new(MemoryRegion, 1);
    MemoryRegion *irom = g_new(MemoryRegion, 1);

    /* Internal SRAM, seen as data (3FFB0000) and instructions (40020000) */
    memory_region_init_ram(ram, NULL, "esp32s2.dram", 0x50000, &error_fatal);
    memory_region_add_subregion(sys_mem, 0x3FFB0000, ram);
    {
        /*
         * IRAM is the same 320 KiB of SRAM as DRAM, seen through the
         * instruction port at 0x40020000. Alias offset 0: the previous
         * 0x50000 offset pointed past the end of the region, so every write
         * the ROM's loader made to e.g. 0x4004A000 was rejected
         * (LoadStorePIFAddrError).
         */
        MemoryRegion *iram = g_new(MemoryRegion, 1);
        memory_region_init_alias(iram, OBJECT(s), "esp32s2.iram", ram,
                                 0, 0x50000);
        memory_region_add_subregion(sys_mem, 0x40020000, iram);
    }

    /* RTC slow memory (RTC data + RTC code), also aliased at 50000000 */
    memory_region_init_ram(rtcslow, NULL, "esp32s2.rtcslow", ESP32S2_RTC_DATA_SIZE,
                           &error_fatal);
    memory_region_add_subregion(sys_mem, 0x3FF9E000, rtcslow);
    memory_region_init_alias(rtcalias, OBJECT(s), "esp32s2.rtcslow-alias", rtcslow,
                             0, ESP32S2_RTC_DATA_SIZE);
    memory_region_add_subregion(sys_mem, 0x50000000, rtcalias);

    /* Instruction ROM: vectors at 0x40000000, ROM code at 0x40000400 */
    /*
     * RAM: the ROM image is loaded with rom_add_file_fixed_as() like on the
     * ESP32-S3 machine, who patches its flat image into the same way.
     */
    memory_region_init_ram(irom, NULL, "esp32s2.rom", 0x20000, &error_fatal);
    /* Above the system-view alias (priority 1) */
    memory_region_add_subregion_overlap(&s->cpu_specific_mem, 0x40000000, irom, 1);

    /*
     * Internal ROM 1 (the 64KB at 0x40010000) is also visible on the data bus
     * at 0x3FFA0000..0x3FFAFFFF (TRM 1.3.2.2: "addresses 0x3FFA_0004 and
     * 0x4001_0004 access the same word"). The ROM itself reads it there: the
     * reset parameter table it builds in DRAM (0x40000420) moves 0x4001c600,
     * and boot_prepare() memcpy()s ROM constants from 0x3ffacb94. This is a
     * read-only alias of the ROM, not extra RAM.
     */
    {
        MemoryRegion *rom1_data = g_new(MemoryRegion, 1);
        memory_region_init_alias(rom1_data, OBJECT(s), "esp32s2.rom1-data", irom,
                                 0x10000, 0x10000);
        memory_region_add_subregion(sys_mem, 0x3FFA0000, rom1_data);
    }

    qdev_realize(DEVICE(&s->cpu), NULL, &error_fatal);

    /* The interrupt matrix covers 0x3F4C2000..0x3F4C21C4 (S2 size) */
    s->intmatrix.parent.cpu[0] = &s->cpu;
    qdev_realize(DEVICE(&s->intmatrix), &s->periph_bus, &error_fatal);

    qdev_realize(DEVICE(&s->rtc_cntl), &s->rtc_bus, &error_fatal);
    esp32s2_soc_add_periph_device(sys_mem, &s->rtc_cntl, DR_REG_RTCCNTL_BASE);
    qdev_connect_gpio_out_named(DEVICE(&s->rtc_cntl), ESP32S3_RTC_DIG_RESET_GPIO, 0,
                                qdev_get_gpio_in_named(dev, ESP32S3_RTC_DIG_RESET_GPIO, 0));
    qdev_connect_gpio_out_named(DEVICE(&s->rtc_cntl), ESP32S3_RTC_CLK_UPDATE_GPIO, 0,
                                qdev_get_gpio_in_named(dev, ESP32S3_RTC_CLK_UPDATE_GPIO, 0));
    qdev_connect_gpio_out_named(DEVICE(&s->rtc_cntl), ESP32S3_RTC_CPU_RESET_GPIO, 0,
                                qdev_get_gpio_in_named(dev, ESP32S3_RTC_CPU_RESET_GPIO, 0));
    qdev_connect_gpio_out_named(DEVICE(&s->rtc_cntl), ESP32S3_RTC_CPU_STALL_GPIO, 0,
                                qdev_get_gpio_in_named(dev, ESP32S3_RTC_CPU_STALL_GPIO, 0));

    for (int i = 0; i < ESP32S2_UART_COUNT; ++i) {
        const hwaddr uart_base[] = { DR_REG_UART_BASE, DR_REG_UART1_BASE };
        qdev_realize(DEVICE(&s->uart[i]), &s->periph_bus, &error_fatal);
        esp32s2_soc_add_periph_device(sys_mem, &s->uart[i], uart_base[i]);
        /*
         * Also reachable through the 0x60000000 peripheral alias: the ROM's
         * uart_tx_one_char writes the data byte to 0x60000000 (offset 0),
         * not the AHB FIFO at 0x3F400000 (it only reads UART_STATUS at
         * 0x3F40001C). Without this alias those bytes were dropped and UART0
         * stayed silent. The alias maps at 0x60000000 + (base - 0x3F400000).
         */
        {
            MemoryRegion *mr = sysbus_mmio_get_region(
                SYS_BUS_DEVICE(&s->uart[i]), 0);
            MemoryRegion *alias = g_new(MemoryRegion, 1);
            memory_region_init_alias(alias, OBJECT(s), "esp32s2.uart-alias",
                                     mr, 0, memory_region_size(mr));
            memory_region_add_subregion_overlap(&s->periph_mem,
                                                uart_base[i] - 0x3F400000,
                                                alias, 2);
        }
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->uart[i]), 0,
                           qdev_get_gpio_in(intmatrix_dev,
                                            ESP32S2_ETS_UART0_INTR_SOURCE + i));
    }

    /* Interrupt matrix window (0x3F4C2000) */
    esp32s2_soc_add_periph_device(sys_mem, &s->intmatrix, DR_REG_INTERRUPT_BASE);

    /*
     * DPORT: MMU tables and cache control plus system clock registers, at
     * 0x3F4C0000 and aliased at 0x60000000. External memory windows are
     * attached below, after the cache device exists.
     */
    {
        s->cache.xts_aes = &s->xts_aes;
        sysbus_realize(SYS_BUS_DEVICE(&s->cache), &error_fatal);
        for (int i = 0; i < ESP32S2_CPU_INTR_COUNT; i++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(&s->cache), i,
                               qdev_get_gpio_in(DEVICE(&s->intmatrix),
                                                ESP32S2_ETS_FROM_CPU_INTR0_SOURCE + i));
        }
        qdev_connect_gpio_out_named(DEVICE(&s->cache), "clk-update", 0,
                                    qdev_get_gpio_in_named(DEVICE(s),
                                                           ESP32S3_RTC_CLK_UPDATE_GPIO, 0));
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->cache), 0);
        memory_region_add_subregion_overlap(sys_mem, DR_REG_SYSTEM_BASE, mr, 0);
        MemoryRegion *mr_alias = g_new(MemoryRegion, 1);
        memory_region_init_alias(mr_alias, OBJECT(s), "esp32s2.dport-alias", mr, 0,
                                 memory_region_size(mr));
        memory_region_add_subregion_overlap(sys_mem, DR_REG_DPORT_ALIAS_BASE, mr_alias, 3);

        /* External memory windows (after the flash device exists) */
        /*
         * These are the views the CPU cache attaches to, not things the CPU
         * addresses: the CPU sees the flash through the CPU-local windows
         * added in esp32s2_machine_init(), so the plain system address space
         * gets them below the peripheral windows (overlap priority -1).
         * DROM ends at 0x3F400000. The rest of the current data window is
         * an erased fallback, which must be below even unimplemented
         * peripheral devices (priority -1000), not hide their zero reads.
         */
        memory_region_add_subregion_overlap(sys_mem,
                                            0x3F000000,
                                            &s->cache.dcache_window, -1001);
        memory_region_add_subregion_overlap(sys_mem, 0x40080000,
                                            &s->cache.icache_window, -1);

    }

    /*
     * SPI0/SPI1 flash controller (the flash itself is attached by the machine).
     *
     * The S2 has two register views onto the same flash pins: SPI0 at
     * 0x3F403000 (cache/CS-timing config) and SPI1 at 0x3F402000 (the ROM's
     * low-level SPIRead data path: it writes SPI_MEM_CMD at 0x3F402000 and
     * reads the W0..W15 buffer at 0x3F402058). Both must reach the same
     * controller and flash, so the single device is mapped at SPI1 and
     * aliased at SPI0. Mapping it only at SPI0 left every SPIRead returning
     * zeros and the ROM rejected the flash image header.
     */
    {
        s->spi1.xts_aes = &s->xts_aes;
        sysbus_realize(SYS_BUS_DEVICE(&s->spi1), &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->spi1), 0);
        memory_region_add_subregion_overlap(sys_mem, DR_REG_SPI1_BASE, mr, 0);
        MemoryRegion *mr_alias = g_new(MemoryRegion, 1);
        memory_region_init_alias(mr_alias, OBJECT(s), "esp32s2.spi0-alias", mr,
                                 0, memory_region_size(mr));
        memory_region_add_subregion_overlap(sys_mem, DR_REG_SPI0_BASE, mr_alias, 0);
    }

    /* eFuses */
    {
        sysbus_realize(SYS_BUS_DEVICE(&s->efuse), &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->efuse), 0);
        memory_region_add_subregion_overlap(sys_mem, DR_REG_EFUSE_BASE, mr, 0);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->efuse), 0,
                           qdev_get_gpio_in(intmatrix_dev,
                                            ESP32S2_ETS_EFUSE_INTR_SOURCE));
    }

    /* GPIO */
    {
        sysbus_realize(SYS_BUS_DEVICE(&s->gpio), &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->gpio), 0);
        memory_region_add_subregion_overlap(sys_mem, DR_REG_GPIO_BASE, mr, 0);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->gpio), 0,
                           qdev_get_gpio_in(intmatrix_dev,
                                            ESP32S2_ETS_GPIO_INTR_SOURCE));
    }

    /* RNG */
    {
        qdev_realize(DEVICE(&s->rng), &s->periph_bus, &error_fatal);
        /* S2 WDEV_RND_REG differs from the S3's 0x6003507c. */
        esp32s2_soc_add_periph_device(sys_mem, &s->rng, 0x60035110);
    }

    /* CRYPTO_DMA (0x6003F000 / 0x3F43F000) shared by AES and SHA */
    {
        object_property_set_link(OBJECT(&s->crypto_dma), "soc_mr", OBJECT(sys_mem),
                                 &error_abort);
        sysbus_realize(SYS_BUS_DEVICE(&s->crypto_dma), &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->crypto_dma), 0);
        memory_region_add_subregion(&s->periph_mem, 0x3f000, mr);
        MemoryRegion *dma_ahb = g_new(MemoryRegion, 1);
        memory_region_init_alias(dma_ahb, OBJECT(s), "esp32s2.crypto-dma-ahb",
                                 mr, 0, ESP32S2_CRYPTO_DMA_REGS_SIZE);
        memory_region_add_subregion_overlap(sys_mem, 0x3f43f000, dma_ahb, 0);
    }

    /* AES accelerator (0x6003A000 / 0x3F43A000) with GCM and CRYPTO_DMA */
    {
        s->aes.parent.gdma = ESP_GDMA(&s->crypto_dma);
        qdev_realize(DEVICE(&s->aes), &s->periph_bus, &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->aes), 0);
        memory_region_add_subregion(&s->periph_mem, 0x3a000, mr);
        MemoryRegion *aes_ahb = g_new(MemoryRegion, 1);
        memory_region_init_alias(aes_ahb, OBJECT(s), "esp32s2.aes-ahb",
                                 mr, 0, ESP_AES_REGS_SIZE);
        memory_region_add_subregion_overlap(sys_mem, 0x3f43a000, aes_ahb, 0);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->aes), 0,
                           qdev_get_gpio_in(intmatrix_dev, ESP32S2_ETS_AES_INTR_SOURCE));
    }

    /* XTS-AES External Memory Encryption (DR_REG_AES_BASE + 0x100: 0x6003A100 / 0x3F43A100) */
    {
        s->xts_aes.efuse = ESP_EFUSE(&s->efuse);
        s->xts_aes.cache = &s->cache;
        s->xts_aes.gpio = &s->gpio;
        qdev_realize(DEVICE(&s->xts_aes), &s->periph_bus, &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->xts_aes), 0);
        memory_region_add_subregion(&s->periph_mem, 0x3a100, mr);
        MemoryRegion *xts_ahb = g_new(MemoryRegion, 1);
        memory_region_init_alias(xts_ahb, OBJECT(s), "esp32s2.xts-aes-ahb",
                                 mr, 0, ESP32S2_XTS_AES_REGS_SIZE);
        memory_region_add_subregion_overlap(sys_mem, 0x3f43a100, xts_ahb, 0);
    }

    /*
     * S2 and S3 share the SHA register layout (PIO + DMA).
     * Map both the 0x6003B000 peripheral window and its 0x3F43B000 AHB alias.
     */
    {
        s->sha.parent.gdma = ESP_GDMA(&s->crypto_dma);
        qdev_realize(DEVICE(&s->sha), &s->periph_bus, &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->sha), 0);
        memory_region_add_subregion(&s->periph_mem, 0x3b000, mr);
        MemoryRegion *sha_ahb = g_new(MemoryRegion, 1);
        memory_region_init_alias(sha_ahb, OBJECT(s), "esp32s2.sha-ahb",
                                 mr, 0, ESP_SHA_REGS_SIZE);
        memory_region_add_subregion_overlap(sys_mem, 0x3f43b000, sha_ahb, 0);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->sha), 0,
                           qdev_get_gpio_in(intmatrix_dev, ESP32S2_ETS_SHA_INTR_SOURCE));
    }

    /* RSA accelerator (0x6003C000 / 0x3F43C000) */
    {
        qdev_realize(DEVICE(&s->rsa), &s->periph_bus, &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->rsa), 0);
        memory_region_add_subregion(&s->periph_mem, 0x3c000, mr);
        MemoryRegion *rsa_ahb = g_new(MemoryRegion, 1);
        memory_region_init_alias(rsa_ahb, OBJECT(s), "esp32s2.rsa-ahb",
                                 mr, 0, memory_region_size(mr));
        memory_region_add_subregion_overlap(sys_mem, 0x3f43c000, rsa_ahb, 0);
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->rsa), 0,
                           qdev_get_gpio_in(intmatrix_dev, ESP32S2_ETS_RSA_INTR_SOURCE));
    }

    /* HMAC accelerator (0x6003E000 / 0x3F43E000) */
    {
        s->hmac.parent.efuse = ESP_EFUSE(&s->efuse);
        qdev_realize(DEVICE(&s->hmac), &s->periph_bus, &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->hmac), 0);
        memory_region_add_subregion(&s->periph_mem, 0x3e000, mr);
        MemoryRegion *hmac_ahb = g_new(MemoryRegion, 1);
        memory_region_init_alias(hmac_ahb, OBJECT(s), "esp32s2.hmac-ahb",
                                 mr, 0, ESP_HMAC_REGS_SIZE);
        memory_region_add_subregion_overlap(sys_mem, 0x3f43e000, hmac_ahb, 0);
    }

    /* Timer groups */
    {
        const hwaddr bases[] = { DR_REG_TIMERGROUP0_BASE, DR_REG_TIMERGROUP1_BASE };
        const int irqs[] = {
            ESP32S2_ETS_TG0_T0_LEVEL_INTR_SOURCE,
            ESP32S2_ETS_TG1_T0_LEVEL_INTR_SOURCE,
        };
        for (int g = 0; g < 2; g++) {
            ESP_TIMG(&s->timg[g])->legacy_register_layout = true;
            sysbus_realize(SYS_BUS_DEVICE(&s->timg[g]), &error_fatal);
            MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->timg[g]), 0);
            memory_region_add_subregion_overlap(sys_mem, bases[g], mr, 0);
            qdev_connect_gpio_out_named(DEVICE(&s->timg[g]), ESP32S3_T0_IRQ_INTERRUPT, 0,
                                        qdev_get_gpio_in(intmatrix_dev, irqs[g]));
            qdev_connect_gpio_out_named(DEVICE(&s->timg[g]), ESP32S3_T1_IRQ_INTERRUPT, 0,
                                        qdev_get_gpio_in(intmatrix_dev, irqs[g] + 1));
            qdev_connect_gpio_out_named(DEVICE(&s->timg[g]), ESP32S3_WDT_IRQ_INTERRUPT, 0,
                                        qdev_get_gpio_in(intmatrix_dev, irqs[g] + 2));
        }
    }

    /* System timer */
    {
        sysbus_realize(SYS_BUS_DEVICE(&s->systimer), &error_fatal);
        MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->systimer), 0);
        memory_region_add_subregion_overlap(sys_mem, DR_REG_SYSTIMER_BASE, mr, 0);
        for (int i = 0; i < ESP32S2_SYSTIMER_IRQ_COUNT; i++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(&s->systimer), i,
                               qdev_get_gpio_in(intmatrix_dev,
                                                ESP32S2_ETS_SYSTIMER_TARGET0_INTR_SOURCE + i));
        }
    }

    /* Native USB OTG (DWC2 device mode at 0x60080000) + USB_WRAP (0x3F439000 / 0x60039000) */
    {
        sysbus_realize(SYS_BUS_DEVICE(&s->usb_otg), &error_fatal);
        MemoryRegion *otg_mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->usb_otg), 0);
        memory_region_add_subregion_overlap(&s->periph_mem, 0x80000, otg_mr, 1);

        MemoryRegion *wrap_mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->usb_otg), 1);
        memory_region_add_subregion_overlap(sys_mem, ESP32S2_USB_WRAP_BASE, wrap_mr, 0);
        MemoryRegion *wrap_periph = g_new(MemoryRegion, 1);
        memory_region_init_alias(wrap_periph, OBJECT(s), "esp32s2.usb-wrap-periph",
                                 wrap_mr, 0, ESP32S2_USB_WRAP_SIZE);
        memory_region_add_subregion_overlap(&s->periph_mem, 0x39000, wrap_periph, 1);

        sysbus_connect_irq(SYS_BUS_DEVICE(&s->usb_otg), 0,
                           qdev_get_gpio_in(intmatrix_dev,
                                            ESP32S2_ETS_USB_INTR_SOURCE));
    }

    /* Unimplemented peripherals: they log their first access. */
    create_unimplemented_device("esp32s2.iomux", DR_REG_IO_MUX_BASE, 0x1000);
    create_unimplemented_device("esp32s2.rtcio", DR_REG_RTCIO_BASE, 0x400);
    create_unimplemented_device("esp32s2.sens", DR_REG_SENS_BASE, 0x400);
    create_unimplemented_device("esp32s2.apbctrl", 0x3F426000 + 0x1000, 0x3000);
    create_unimplemented_device("esp32s2.i2c0", 0x3F413000, 0x1000);
    create_unimplemented_device("esp32s2.i2c1", DR_REG_I2C1_EXT_BASE, 0x1000);
    create_unimplemented_device("esp32s2.spi2", DR_REG_SPI2_BASE, 0x1000);
    create_unimplemented_device("esp32s2.spi3", DR_REG_SPI3_BASE, 0x1000);
    create_unimplemented_device("esp32s2.i2s", DR_REG_I2S_BASE, 0x1000);
    create_unimplemented_device("esp32s2.ledc", DR_REG_LEDC_BASE, 0x1000);
    create_unimplemented_device("esp32s2.rmt", DR_REG_RMT_BASE, 0x1000);
    create_unimplemented_device("esp32s2.pcnt", DR_REG_PCNT_BASE, 0x1000);
    create_unimplemented_device("esp32s2.frc_timer", DR_REG_FRC_TIMER_BASE, 0x1000);
    create_unimplemented_device("esp32s2.apb_saradc", DR_REG_APB_SARADC_BASE, 0x1000);
    create_unimplemented_device("esp32s2.ds", DR_REG_DIGITAL_SIGNATURE_BASE, 0x1000);
    create_unimplemented_device("esp32s2.sensitive", DR_REG_SENSITIVE_BASE, 0x1000);

}

static void esp32s2_soc_init(Object *obj)
{
    Esp32s2SocState *s = ESP32S2_SOC(obj);
    MemoryRegion *system_memory = get_system_memory();
    char name[16];

    qbus_init(&s->periph_bus, sizeof(s->periph_bus), TYPE_SYSTEM_BUS, DEVICE(s),
              "esp32s2-periph-bus");
    qbus_init(&s->rtc_bus, sizeof(s->rtc_bus), TYPE_SYSTEM_BUS, DEVICE(s),
              "esp32s2-rtc-bus");

    object_initialize_child(obj, "cpu0", &s->cpu, TYPE_ESP32S2_CPU);
    s->cpu.env.ext = qemu_memalign(16, sizeof(CPUXtensaEsp32s3State));
    s->cpu.env.sregs[PRID] = 0;

    memory_region_init(&s->cpu_specific_mem, NULL, "cpu0-mem", UINT32_MAX);
    CPUState *cs = CPU(&s->cpu);
    cs->num_ases = 1;
    cpu_address_space_init(cs, 0, "cpu-memory", &s->cpu_specific_mem);

    MemoryRegion *cpu_view_sysmem = g_new(MemoryRegion, 1);
    memory_region_init_alias(cpu_view_sysmem, NULL, "cpu0-sysmem", system_memory,
                             0, UINT32_MAX);
    /*
     * Use the plain subregion (priority 0) for the system-view alias. With
     * the overlap variant the alias gets the implicit priority (pi/2) and,
     * once the container address space is flattened, it would land above
     * the CPU-local ROM and peripheral regions instead of below them.
     */
    memory_region_add_subregion(&s->cpu_specific_mem, 0, cpu_view_sysmem);
    cs->memory = &s->cpu_specific_mem;

    for (int i = 0; i < ESP32S2_UART_COUNT; ++i) {
        snprintf(name, sizeof(name), "uart%d", i);
        object_initialize_child(obj, name, &s->uart[i], TYPE_ESP32S2_UART);
        qdev_prop_set_chr(DEVICE(&s->uart[i]), "chardev", serial_hd(i));
    }

    object_initialize_child(obj, "intmatrix", &s->intmatrix, TYPE_ESP32S2_INTMATRIX);
    object_initialize_child(obj, "rtc_cntl", &s->rtc_cntl, TYPE_ESP32S2_RTC_CNTL);
    object_initialize_child(obj, "cache", &s->cache, TYPE_ESP32S2_CACHE);
    object_initialize_child(obj, "spi1", &s->spi1, TYPE_ESP32S2_SPI);
    object_initialize_child(obj, "efuse", &s->efuse, TYPE_ESP32S2_EFUSE);
    object_initialize_child(obj, "gpio", &s->gpio, TYPE_ESP32S2_GPIO);
    object_initialize_child(obj, "rng", &s->rng, TYPE_ESP32S3_RNG);
    object_initialize_child(obj, "crypto_dma", &s->crypto_dma, TYPE_ESP32S2_CRYPTO_DMA);
    object_initialize_child(obj, "aes", &s->aes, TYPE_ESP32S2_AES);
    object_initialize_child(obj, "xts_aes", &s->xts_aes, TYPE_ESP32S2_XTS_AES);
    object_initialize_child(obj, "sha", &s->sha, TYPE_ESP32S3_SHA);
    object_initialize_child(obj, "rsa", &s->rsa, TYPE_ESP32S2_RSA);
    object_initialize_child(obj, "hmac", &s->hmac, TYPE_ESP32S2_HMAC);
    object_initialize_child(obj, "timg0", &s->timg[0], TYPE_ESP32S3_TIMG);
    object_initialize_child(obj, "timg1", &s->timg[1], TYPE_ESP32S3_TIMG);
    object_initialize_child(obj, "systimer", &s->systimer, TYPE_ESP32S2_SYSTIMER);
    object_initialize_child(obj, "usb-otg", &s->usb_otg, TYPE_ESP32S2_USB_OTG);

    qdev_init_gpio_in_named(DEVICE(s), esp32s2_dig_reset, ESP32S3_RTC_DIG_RESET_GPIO, 1);
    qdev_init_gpio_in_named(DEVICE(s), esp32s2_cpu_reset, ESP32S3_RTC_CPU_RESET_GPIO, 1);
    qdev_init_gpio_in_named(DEVICE(s), esp32s2_cpu_stall, ESP32S3_RTC_CPU_STALL_GPIO, 1);
    qdev_init_gpio_in_named(DEVICE(s), esp32s2_clk_update, ESP32S3_RTC_CLK_UPDATE_GPIO, 1);
}


static void esp32s2_soc_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = esp32s2_soc_realize;
}

static const TypeInfo esp32s2_soc_info = {
    .name = TYPE_ESP32S2_SOC,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(Esp32s2SocState),
    .instance_init = esp32s2_soc_init,
    .class_init = esp32s2_soc_class_init
};

static void esp32s2_soc_register_types(void)
{
    type_register_static(&esp32s2_soc_info);
}

type_init(esp32s2_soc_register_types)

/*
 * Fallback for I/O reads that no device answers: the BBPLL calibration is
 * reported as done and everything else reads as zero, as on the ESP32-S3
 * machine.
 */
static uint64_t esp32s2_io_read(void *opaque, hwaddr addr, unsigned int size)
{
    if (256 * 1024 * 1024 + addr == ESP32S2_I2C_MST_ANA_CONF0_REG ||
        256 * 1024 * 1024 + addr == ESP32S2_APB_CTRL_PERI_CALI_CFG_REG) {
        return ESP32S2_I2C_MST_BBPLL_CAL_DONE;
    }
#if ESP32S2_IO_WARNING
    warn_report("[ESP32-S2] Unsupported read to $%08lx, size = %i",
                0x60000000 + addr, size);
#endif
    return 0;
}

static void esp32s2_io_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned int size)
{
#if ESP32S2_IO_WARNING
    warn_report("[ESP32-S2] Unsupported write $%08lx = %08lx",
                0x60000000 + addr, value);
#endif
}

static const MemoryRegionOps esp32s2_io_ops = {
    .read = esp32s2_io_read,
    .write = esp32s2_io_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

OBJECT_DECLARE_SIMPLE_TYPE(Esp32s2MachineState, ESP32S2_MACHINE)

struct Esp32s2MachineState {
    MachineState parent;

    Esp32s2SocState esp32s2;
    DeviceState *flash_dev;

    /* Host-controlled active-low BOOT button wired to board pin GPIO0 */
    bool boot_button;
    qemu_irq boot_pin;
};

static bool esp32s2_machine_get_boot_button(Object *obj, Error **errp)
{
    Esp32s2MachineState *ms = ESP32S2_MACHINE(obj);
    return ms->boot_button;
}

static void esp32s2_machine_set_boot_button(Object *obj, bool value,
                                            Error **errp)
{
    Esp32s2MachineState *ms = ESP32S2_MACHINE(obj);
    ms->boot_button = value;
    if (ms->boot_pin) {
        /* Active-low: pressed (true) drives GPIO0 low (0); released drives high (1) */
        qemu_set_irq(ms->boot_pin, !value);
    }
}

static uint64_t translate_phys_addr(void *opaque, uint64_t addr)
{
    XtensaCPU *cpu = opaque;

    return cpu_get_phys_page_debug(CPU(cpu), addr);
}

/*
 * Reset the SoC peripherals and PRO CPU, selecting the S2 static vector 1
 * (0x40000400). GPIO_STRAP_REG samples the board BOOT pin at reset.
 */
static void esp32s2_start_cpu(void *opaque)
{
    Esp32s2SocState *s = ESP32S2_SOC(opaque);

    /* Reset the SoC-owned buses alongside the default system bus. */
    bus_cold_reset(&s->periph_bus);
    bus_cold_reset(&s->rtc_bus);

    /* Re-synchronize CPU clock with the reset DPORT clock configuration */
    esp32s2_clk_update(s, 0, 1);

    xtensa_select_static_vectors(&s->cpu.env, true);
    cpu_reset(CPU(&s->cpu));
    xtensa_select_static_vectors(&s->cpu.env, true);
}

static void esp32s2_machine_init(MachineState *machine)
{
    DriveInfo *dinfo = drive_get(IF_MTD, 0, 0);
    BlockBackend *blk = NULL;
    Esp32s2MachineState *ms = ESP32S2_MACHINE(machine);
    MemoryRegion *sys_mem = get_system_memory();

    object_initialize_child(OBJECT(ms), "soc", &ms->esp32s2, TYPE_ESP32S2_SOC);
    Esp32s2SocState *ss = ESP32S2_SOC(&ms->esp32s2);

    if (dinfo) {
        blk = blk_by_legacy_dinfo(dinfo);
    }
    ss->cache.flash_blk = blk;

    /*
     * Peripherals. The ESP32-S2 reaches every peripheral through two
     * windows: the "AHB" window at 0x3F400000 (where the register headers
     * and the ROM use them) and its alias at 0x60000000. The container holds
     * the whole 1MB window - the block bases go up to 0x600F0000 - and the
     * AHB alias covers the RTC/GPIO/UART part at 0x3F400000..0x3F407FFF.
     */
    memory_region_init(&ss->periph_mem, OBJECT(ss), "esp32s2.periph", 0x100000);
    memory_region_add_subregion(sys_mem, 0x60000000, &ss->periph_mem);

    MemoryRegion *ahb = g_new(MemoryRegion, 1);
    memory_region_init_alias(ahb, OBJECT(ss), "esp32s2.ahb", &ss->periph_mem,
                             0, 0x8000);
    memory_region_add_subregion(sys_mem, 0x3F400000, ahb);

    /* Fallback for gaps in the peripheral window: reads as 0, logs on request */
    memory_region_init_io(&ss->iomem, OBJECT(&ss->cpu), &esp32s2_io_ops, NULL,
                          "esp32s2.iomem", 0x100000);
    memory_region_add_subregion(&ss->periph_mem, 0, &ss->iomem);

    qdev_realize(DEVICE(ss), NULL, &error_fatal);

    /* Wire host-controlled active-low BOOT button to board pin GPIO0 */
    ms->boot_pin = qdev_get_gpio_in(DEVICE(&ss->gpio), 0);
    qemu_set_irq(ms->boot_pin, !ms->boot_button);

    /*
     * EXTMEM holds the cache controllers and the flash MMU tables at
     * 0x61800000. It is its own bus window (0x40000000 above the system
     * blocks), not part of the peripheral container at 0x60000000 that the
     * AHB window aliases.
     */
    {
        MemoryRegion *extmem =
            sysbus_mmio_get_region(SYS_BUS_DEVICE(&ss->cache), 1);
        memory_region_init_alias(&ss->extmem_mem, OBJECT(ss), "esp32s2.extmem",
                                 extmem, 0, memory_region_size(extmem));
        memory_region_add_subregion(sys_mem, DR_REG_EXTMEM_BASE,
                                    &ss->extmem_mem);
    }

    if (blk) {
        esp32s2_init_spi_flash(ss, blk);
    }

    /*
     * On the ESP32-S2 the ROM and ESP-IDF live at 0x40000000 with the
     * static/relocated vectors (vector 1, reset vector 0x40000400). Vector
     * 0 is 0x50000000, an unmapped region of the chip, so select vector 1
     * before the CPU reset.
     */
    xtensa_select_static_vectors(&ss->cpu.env, true);
    cpu_reset(CPU(&ss->cpu));
    xtensa_select_static_vectors(&ss->cpu.env, true);

    /*
     * Start the run at the reset vector, before anything (including an ELF
     * loaded below) can execute. register_reset() resets the CPU and runs the
     * reset handlers before the VM loop starts, so the final reset is a
     * cpu_reset plus the TLB flush that comes with it; without starting the
     * vCPU here it can run with a stale translation of the ROM image.
     */
    qemu_register_reset(esp32s2_start_cpu, ss);


    const char *load_elf_filename = machine->firmware;
    if (machine->kernel_filename) {
        load_elf_filename = machine->kernel_filename;
    }

    if (load_elf_filename) {
        /* Direct ELF load (-bios / -kernel): diagnostics only. */
        uint64_t elf_entry;
        uint64_t elf_lowaddr;
        g_autofree char *elf_file = g_strdup(load_elf_filename);
        int size = load_elf(load_elf_filename, NULL, translate_phys_addr,
                            &ss->cpu, &elf_entry, &elf_lowaddr,
                            NULL, NULL, 0, EM_XTENSA, 0, 0);
        if (size < 0) {
            error_report("Error: could not load ELF file '%s'", elf_file);
            exit(1);
        }
        if (elf_entry != XCHAL_RESET_VECTOR_PADDR) {
            uint8_t p[4];
            memcpy(p, &elf_entry, 4);
            uint8_t boot[] = {
                0x06, 0x01, 0x00,         /* j    1 */
                0x00,                     /* .literal_position */
                p[0], p[1], p[2], p[3],   /* .literal elf_entry */
                0x01, 0xff, 0xff,         /* l32r a0, elf_entry */
                0xa0, 0x00, 0x00,         /* jx   a0 */
            };
            rom_add_blob_fixed_as("boot", boot, sizeof(boot),
                                  XCHAL_RESET_VECTOR_PADDR, CPU(&ss->cpu)->as);
            ss->cpu.env.pc = XCHAL_RESET_VECTOR_PADDR;
        }
    } else {
        g_autofree char *rom_binary = qemu_find_file(QEMU_FILE_TYPE_BIOS,
                                                     "esp32s2_rev0_rom.bin");
        if (rom_binary == NULL) {
            error_report("Error: -bios argument not set, and ROM code binary not found");
            exit(1);
        }
        int size = load_image_targphys_as(rom_binary, 0x40000000, 0x20000,
                                          CPU(&ss->cpu)->as);
        if (size < 0) {
            error_report("Error: could not load ROM binary '%s'", rom_binary);
            exit(1);
        }
        /* Parameter table the ROM expects next to its reset vector */
        for (size_t i = 0; i < ARRAY_SIZE(esp32s2_rom_params); i++) {
            address_space_write(CPU(&ss->cpu)->as, esp32s2_rom_params[i].addr,
                                MEMTXATTRS_UNSPECIFIED, &esp32s2_rom_params[i].value, 4);
        }
    }
}

static void esp32s2_machine_class_init(ObjectClass *oc, void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Espressif ESP32S2 machine";
    mc->init = esp32s2_machine_init;
    mc->max_cpus = 1;
    mc->default_cpus = 1;
    mc->default_ram_size = 0;

    object_class_property_add_bool(oc, "boot-button",
                                   esp32s2_machine_get_boot_button,
                                   esp32s2_machine_set_boot_button);
    object_class_property_set_description(oc, "boot-button",
                                          "Active-low BOOT button on GPIO0 (true=pressed/low, false=released/high)");
}

static const TypeInfo esp32s2_info = {
    .name = TYPE_ESP32S2_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Esp32s2MachineState),
    .class_init = esp32s2_machine_class_init,
};

static void esp32s2_machine_type_init(void)
{
    type_register_static(&esp32s2_info);
}

type_init(esp32s2_machine_type_init);
