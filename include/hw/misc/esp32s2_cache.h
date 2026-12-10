/*
 * ESP32-S2 cache / MMU / DPORT register block
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "hw/sysbus.h"
#include "hw/hw.h"
#include "hw/registerfields.h"
#include "hw/misc/ssi_psram.h"
#include "hw/misc/esp32s2_reg.h"
#include "hw/misc/esp32s2_xts_aes.h"

#define TYPE_ESP32S2_CACHE "esp32s2.cache"
#define TYPE_ESP32S2_MMU   "esp32s2.cache.mmu"
#define ESP32S2_CACHE(obj) OBJECT_CHECK(ESP32S2CacheState, (obj), TYPE_ESP32S2_CACHE)
#define ESP32S2_MMU(obj)   OBJECT_CHECK(ESP32S2MMUState, (obj), TYPE_ESP32S2_MMU)

/*
 * DPORT subregions of 0x3F4C0000. The device covers 0x000..0xF00 (clock
 * control); the interrupt matrix at 0x2000 and the rest are separate devices
 * attached by the machine.
 *
 * The S2 keeps its cache controllers and MMU tables in a separate EXTMEM
 * block at 0x61800000 (soc/esp32s2 extmem_reg.h), not in DPORT like the S3:
 *   0x000..0x100  PRO data cache control
 *   0x040..0x100  PRO instruction cache control
 *   0x100..0x200  autoload sections, counters
 *   0x1000..0x1300 instruction MMU, 192 entries
 *   0x1300..0x1600 data MMU, 192 entries
 */
#define ESP32S2_DPORT_IO_SIZE       0xF00
#define ESP32S2_EXTMEM_BASE         0x61800000
#define ESP32S2_EXTMEM_IO_SIZE      0x1800
#define ESP32S2_PRO_IMMU_OFFSET     0x1000
#define ESP32S2_PRO_DMMU_OFFSET     0x1300

/* Three buses per cache, each with 64 entries of 64KB. */
#define ESP32S2_PAGE_SIZE           (64 * 1024)
#define ESP32S2_MMU_ENTRY_COUNT     192
#define ESP32S2_MMU_SIZE            (ESP32S2_MMU_ENTRY_COUNT * 4)
#define ESP32S2_EXTMEM_WINDOW_SIZE  (8 * 1024 * 1024)
/* Backing store for pages not resolved by the MMU (I + D views) */
#define ESP32S2_MMU_VRAM_SIZE       (2 * ESP32S2_EXTMEM_WINDOW_SIZE)

#define ESP32S2_DROM_BASE           0x3F000000
#define ESP32S2_IROM_BASE           0x40080000

/* DPORT / SYSTEM registers used at boot (soc/esp32s2/system_reg.h) */
REG32(DPORT_RETENTION_CTRL, 0x084)
    FIELD(DPORT_RETENTION_CTRL, BOOT_INIT, 29, 1)
REG32(DPORT_DATE, 0x3FC)

/*
 * EXTMEM registers used at boot (soc/esp32s2/extmem_reg.h). The D- and
 * I-cache control registers have the same layout 0x40 apart.
 */
REG32(EXTMEM_PRO_DCACHE_CTRL, 0x000)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_ENABLE, 0, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_FLUSH_ENA, 10, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_FLUSH_DONE, 11, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_INVALIDATE_ENA, 8, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_INVALIDATE_DONE, 9, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_AUTOLOAD_ENA, 18, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_AUTOLOAD_DONE, 19, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_PRELOAD_ENA, 20, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_PRELOAD_DONE, 21, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_UNLOCK_DONE, 23, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_UNLOCK_ENA, 22, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_LOCK_DONE, 25, 1)
    FIELD(EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_LOCK_ENA, 24, 1)
REG32(EXTMEM_PRO_ICACHE_CTRL, 0x040)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_ENABLE, 0, 1)
    /* Suspend requests IDLE and reads back BUSY until the cache drains */
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_IDLE, 10, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_BUSY, 21, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_INVALIDATE_ENA, 8, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_INVALIDATE_DONE, 9, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_FLUSH_ENA, 10, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_FLUSH_DONE, 11, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_AUTOLOAD_ENA, 18, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_AUTOLOAD_DONE, 19, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_PRELOAD_ENA, 20, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_PRELOAD_DONE, 21, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_UNLOCK_DONE, 23, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_UNLOCK_ENA, 22, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_LOCK_DONE, 25, 1)
    FIELD(EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_LOCK_ENA, 24, 1)
REG32(EXTMEM_PRO_DCACHE_CTRL1, 0x004)
REG32(EXTMEM_PRO_ICACHE_CTRL1, 0x044)
REG32(EXTMEM_PRO_ICACHE_LOCK_ADDR, 0x04C)
REG32(EXTMEM_PRO_ICACHE_LOCK_SIZE, 0x050)
    /* operation code in [18:16], set to 1 when the operation completes */
    FIELD(EXTMEM_PRO_ICACHE_LOCK_SIZE, PRO_ICACHE_LOCK_SIZE, 0, 16)
    FIELD(EXTMEM_PRO_ICACHE_LOCK_SIZE, PRO_ICACHE_UNLOCK_FLAG, 16, 3)
REG32(EXTMEM_PRO_ICACHE_AUTOLOAD_CFG, 0x06C)
    FIELD(EXTMEM_PRO_ICACHE_AUTOLOAD_CFG, AUTOLOAD_RQST, 4, 2)
    FIELD(EXTMEM_PRO_ICACHE_AUTOLOAD_CFG, AUTOLOAD_SCT0_ENA, 8, 1)
    FIELD(EXTMEM_PRO_ICACHE_AUTOLOAD_CFG, AUTOLOAD_SCT1_ENA, 9, 1)
/* Cache main-FSM state. 1 means "idle"; Cache_Disable_ICache polls the
 * I-cache half (bits [11:0]) until it reads exactly 1. */
REG32(EXTMEM_PRO_CACHE_STATE, 0x11C)
    FIELD(EXTMEM_PRO_CACHE_STATE, PRO_ICACHE_STATE, 0, 12)
    FIELD(EXTMEM_PRO_CACHE_STATE, PRO_DCACHE_STATE, 12, 12)
REG32(EXTMEM_PRO_DCACHE_AUTOLOAD_CFG, 0x02C)
    FIELD(EXTMEM_PRO_DCACHE_AUTOLOAD_CFG, AUTOLOAD_RQST, 4, 2)
    FIELD(EXTMEM_PRO_DCACHE_AUTOLOAD_CFG, AUTOLOAD_SCT0_ENA, 8, 1)
    FIELD(EXTMEM_PRO_DCACHE_AUTOLOAD_CFG, AUTOLOAD_SCT1_ENA, 9, 1)
REG32(EXTMEM_DCACHE_PRELOAD_ADDR, 0x024)
REG32(EXTMEM_DCACHE_PRELOAD_SIZE, 0x028)
REG32(EXTMEM_ICACHE_PRELOAD_ADDR, 0x064)
REG32(EXTMEM_ICACHE_PRELOAD_SIZE, 0x068)

/* SYSTEM clock & software-IRQ registers that share the DPORT window (alias at 0x60000000) */
REG32(DPORT_CPU_PER_CONF, 0x018)
REG32(DPORT_PERIP_CLK_EN0, 0x040)
REG32(DPORT_PERIP_CLK_EN1, 0x044)
REG32(DPORT_CPU_INTR_FROM_CPU_0, 0x058)
REG32(DPORT_CPU_INTR_FROM_CPU_1, 0x05C)
REG32(DPORT_CPU_INTR_FROM_CPU_2, 0x060)
REG32(DPORT_CPU_INTR_FROM_CPU_3, 0x064)
REG32(DPORT_EXTERNAL_DEVICE_ENCRYPT_DECRYPT_CONTROL, 0x074)
REG32(DPORT_SYSCLK_CONF, 0x08C)

#define ESP32S2_CPU_INTR_COUNT 4

typedef struct ESP32S2CacheState ESP32S2CacheState;

typedef struct ESP32S2MMUState {
    IOMMUMemoryRegion iommu;
    ESP32S2CacheState *cache;
    bool is_instr;
} ESP32S2MMUState;

struct ESP32S2CacheState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    MemoryRegion extmem;

    BlockBackend *flash_blk;
    SsiPsramState *psram;
    ESP32S2XtsAesState *xts_aes;

    bool icache_enable;
    bool dcache_enable;

    /* Instruction and data views of the MMU */
    ESP32S2MMUState mmu_i, mmu_d;
    MemoryRegion icache_window;
    MemoryRegion dcache_window;

    AddressSpace flash_as;
    MemoryRegion flash_mr;
    AddressSpace psram_as;

    /* Pages not resolved by the MMU read as 0xff (0x80000000 + iova) */
    MemoryRegion unassigned;
    MemoryRegion unassigned_root;
    AddressSpace unassigned_as;

    uint32_t regs[ESP32S2_DPORT_IO_SIZE / sizeof(uint32_t)];
    qemu_irq cpu_irqs[ESP32S2_CPU_INTR_COUNT];
    qemu_irq clk_update_irq;
    /* EXTMEM: cache control and the MMU tables; 0x1000..0x1800 is registers */
    uint32_t extmem_regs[ESP32S2_EXTMEM_IO_SIZE / sizeof(uint32_t)];
};

static inline uint32_t esp32s2_cache_get_ext_dev_enc_dec_ctrl(ESP32S2CacheState *s)
{
    return s->regs[A_DPORT_EXTERNAL_DEVICE_ENCRYPT_DECRYPT_CONTROL / sizeof(uint32_t)];
}
