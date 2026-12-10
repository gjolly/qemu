/*
 * ESP32-S2 cache / MMU / DPORT register block
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * Two register windows are modelled here:
 *
 *  - DPORT 0x3F4C0000 alias 0x600C0000, 0x000..0xF00: SYSTEM/DPORT clock and
 *    memory glue, mirrored (the flash MMU is not in DPORT on the S2);
 *
 *  - EXTMEM 0x61800000, 0x000..0x1800 (soc/esp32s2/extmem_reg.h): the PRO
 *    I/D-cache controllers and the flash MMU tables, where the ROM
 *    (Cache_MMU_Init writes 0x61801000..0x61801600 with 0x4000 "invalid"
 *    entries) and the IDF cache layer actually touch them:
 *
 *      0x000..0x100  PRO data cache control
 *      0x040..0x100  PRO instruction cache control
 *      0x100..0x200  autoload sections and counters
 *      0x1000..0x1300  PRO instruction MMU (192 entries)
 *      0x1300..0x1600  PRO data MMU (192 entries)
 *
 *    Completion bits (flush/invalidate/preload/lock/unlock/autoload) turn on
 *    immediately; suspend requests read back as IDLE; clock/tag power bits are
 *    stored. Cache contents are not modelled, so invalidate and flush have no
 *    effect beyond the bits.
 *
 * The clock registers the boot path reads (RETENTION_CTRL, SYSCLK_CONF, the
 * clock-enable registers, DATE) get their boot values. Everything else reads
 * back what was written, as on the ESP32-S3 machine's clock device.
 *
 * External memory model, as on silicon:
 *  - DROM (0x3F000000..0x3F400000) uses IBUS2, while IROM
 *    (0x40080000..0x40800000) uses IBUS0/1, with 64KB pages;
 *  - entry = { physical page[13:0], invalid bit 14, flash bit 15,
 *    psram bit 16 } (ESP-IDF esp32s2 ext_mem_defs.h);
 *  - while the window's cache is disabled the window reads as 0xff.
 *
 * The CPU caches IOMMU translations in its soft TLB. Register changes notify
 * both flash views so remapping or disabling the cache takes effect.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "exec/memory.h"
#include "hw/hw.h"
#include "hw/irq.h"
#include "hw/sysbus.h"
#include "hw/misc/esp32s2_cache.h"
#include "sysemu/block-backend.h"

#define CACHE_DEBUG    0
#define CACHE_WARNING  0

#define ESP32S2_MMU_INVALID_BIT BIT(14)
#define ESP32S2_MMU_PSRAM_BIT   BIT(16)
#define ESP32S2_MMU_UNASSIGNED_BASE 0x80000000ULL

static inline bool esp32s2_addr_in_mmu(hwaddr addr)
{
    return addr >= ESP32S2_PRO_IMMU_OFFSET &&
           addr < ESP32S2_PRO_DMMU_OFFSET + ESP32S2_MMU_SIZE;
}

static void esp32s2_mmu_decode(uint32_t entry, hwaddr *phys, bool *is_psram)
{
    *is_psram = (entry & ESP32S2_MMU_PSRAM_BIT) != 0;
    *phys = (hwaddr)(entry & 0x3fff) * ESP32S2_PAGE_SIZE;
}

static bool esp32s2_mmu_entry_valid(uint32_t entry)
{
    return (entry & ESP32S2_MMU_INVALID_BIT) == 0;
}

static uint64_t esp32s2_cache_read(void *opaque, hwaddr addr, unsigned int size)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(opaque);

    if (addr >= sizeof(s->regs)) {
        return 0;
    }

    switch (addr) {
    case A_DPORT_RETENTION_CTRL:
        return s->regs[addr / 4] | R_DPORT_RETENTION_CTRL_BOOT_INIT_MASK;
    case A_DPORT_DATE:
        return 0x20210800;
    case A_DPORT_SYSCLK_CONF:
        /* CLK_XTAL_FREQ[18:12] is a read-only 40 MHz strap; other fields are R/W */
        return (s->regs[addr / 4] & ~(0x7fu << 12)) | (40u << 12);
    case A_DPORT_CPU_PER_CONF:
        return s->regs[addr / 4];
    default:
#if CACHE_WARNING
        warn_report("[DPORT] read 0x%03lx", addr);
#endif
        return s->regs[addr / 4];
    }
}

static void esp32s2_cache_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned int size)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(opaque);

    if (addr >= sizeof(s->regs)) {
        return;
    }

    s->regs[addr / 4] = value;

    switch (addr) {
    case A_DPORT_CPU_PER_CONF:
    case A_DPORT_SYSCLK_CONF:
        qemu_irq_pulse(s->clk_update_irq);
        break;
    case A_DPORT_CPU_INTR_FROM_CPU_0:
    case A_DPORT_CPU_INTR_FROM_CPU_1:
    case A_DPORT_CPU_INTR_FROM_CPU_2:
    case A_DPORT_CPU_INTR_FROM_CPU_3: {
        unsigned int idx = (addr - A_DPORT_CPU_INTR_FROM_CPU_0) / sizeof(uint32_t);
        qemu_set_irq(s->cpu_irqs[idx], (value & 1) ? 1 : 0);
        break;
    }
    default:
        break;
    }
}

static const MemoryRegionOps esp32s2_cache_ops = {
    .read = esp32s2_cache_read,
    .write = esp32s2_cache_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/*
 * Copy a flash page into the mirror the MMU translates to. Pages past the end
 * of the image read as 0xff, like erased flash.
 */
static void esp32s2_mmu_load_page(ESP32S2CacheState *s, hwaddr phys)
{
    static uint8_t page[ESP32S2_PAGE_SIZE];
    uint8_t *mirror;
    int64_t size;
    hwaddr len;

    if (s->flash_blk == NULL) {
        return;
    }
    size = blk_getlength(s->flash_blk);
    if (phys >= (hwaddr) size) {
        return;
    }
    mirror = memory_region_get_ram_ptr(&s->flash_mr);
    len = MIN(ESP32S2_PAGE_SIZE, (hwaddr) size - phys);
    memset(page, 0xff, sizeof(page));
    if (blk_pread(s->flash_blk, phys, ESP32S2_PAGE_SIZE, page, 0) < 0) {
        error_report("[EXTMEM] failed to read flash page at 0x%08x",
                     (uint32_t) phys);
    }
    if (s->xts_aes != NULL) {
        ESP32S2XtsAesClass *xts_aes_class = ESP32S2_XTS_AES_GET_CLASS(s->xts_aes);
        if (xts_aes_class->is_flash_enc_enabled(s->xts_aes)) {
            xts_aes_class->decrypt(s->xts_aes, (uint32_t) phys, page,
                                   ESP32S2_PAGE_SIZE);
        }
    }
    memcpy(mirror + phys, page, len);
}

/* (Re)load every page a valid MMU table maps, then tell the IOMMU. */
static void esp32s2_mmu_reload(ESP32S2CacheState *s, bool is_instr)
{
    const hwaddr base = is_instr ? ESP32S2_PRO_IMMU_OFFSET
                                 : ESP32S2_PRO_DMMU_OFFSET;
    for (int i = 0; i < ESP32S2_MMU_ENTRY_COUNT; i++) {
        uint32_t entry = s->extmem_regs[(base + 4 * i) / 4];

        if (!esp32s2_mmu_entry_valid(entry) ||
            (entry & ESP32S2_MMU_PSRAM_BIT)) {
            continue;
        }
        hwaddr phys;
        bool psram;
        esp32s2_mmu_decode(entry, &phys, &psram);
        esp32s2_mmu_load_page(s, phys);
    }
}

/* Operations requested through a cache's "done" bits complete immediately. */
#define ESP32S2_EXTMEM_OP_DONE_MASK \
    (R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_INVALIDATE_DONE_MASK | \
     R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_FLUSH_DONE_MASK | \
     R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_AUTOLOAD_DONE_MASK | \
     R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_PRELOAD_DONE_MASK | \
     R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_UNLOCK_DONE_MASK | \
     R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_LOCK_DONE_MASK | \
     R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_INVALIDATE_DONE_MASK | \
     R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_FLUSH_DONE_MASK | \
     R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_AUTOLOAD_DONE_MASK | \
     R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_PRELOAD_DONE_MASK | \
     R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_UNLOCK_DONE_MASK | \
     R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_LOCK_DONE_MASK)

static uint64_t esp32s2_extmem_read(void *opaque, hwaddr addr, unsigned int size)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(opaque);
    uint32_t v;

    if (addr >= sizeof(s->extmem_regs)) {
        return 0;
    }
    v = s->extmem_regs[addr / 4];

    switch (addr) {
    case A_EXTMEM_PRO_DCACHE_CTRL:
        v = FIELD_DP32(v, EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_ENABLE,
                       s->dcache_enable);
        v |= ESP32S2_EXTMEM_OP_DONE_MASK;
        break;
    case A_EXTMEM_PRO_ICACHE_CTRL:
        v = FIELD_DP32(v, EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_ENABLE,
                       s->icache_enable);
        /* The PRO cache is always idle, so suspend always completes */
        v = FIELD_DP32(v, EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_IDLE, 1);
        v = FIELD_DP32(v, EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_BUSY, 0);
        v |= ESP32S2_EXTMEM_OP_DONE_MASK;
        break;
    case A_EXTMEM_PRO_ICACHE_LOCK_SIZE:
        /* Lock/unlock of the given address completed */
        v = FIELD_DP32(v, EXTMEM_PRO_ICACHE_LOCK_SIZE, PRO_ICACHE_UNLOCK_FLAG,
                       1);
        break;
    case A_EXTMEM_PRO_CACHE_STATE:
        /* Both cache main FSMs are always idle */
        v = FIELD_DP32(v, EXTMEM_PRO_CACHE_STATE, PRO_ICACHE_STATE, 1);
        v = FIELD_DP32(v, EXTMEM_PRO_CACHE_STATE, PRO_DCACHE_STATE, 1);
        break;
    default:
        break;
    }
    return v;
}

static void esp32s2_mmu_invalidate(ESP32S2CacheState *s)
{
    IOMMUTLBEvent event = {
        .type = IOMMU_NOTIFIER_UNMAP,
        .entry = {
            .target_as = &s->unassigned_as,
            .iova = 0,
            .addr_mask = ESP32S2_EXTMEM_WINDOW_SIZE - 1,
        },
    };

    memory_region_notify_iommu(&s->mmu_i.iommu, 0, event);
    memory_region_notify_iommu(&s->mmu_d.iommu, 0, event);
}

static void esp32s2_extmem_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned int size)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(opaque);
    uint32_t v = value;

    if (addr >= sizeof(s->extmem_regs)) {
        return;
    }

    switch (addr) {
    case A_EXTMEM_PRO_DCACHE_CTRL:
        s->dcache_enable = FIELD_EX32(v, EXTMEM_PRO_DCACHE_CTRL,
                                      PRO_DCACHE_ENABLE);
        /* Flush/invalidate/preload/lock enable -> the operation is done */
        if (FIELD_EX32(v, EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_FLUSH_ENA) ||
            FIELD_EX32(v, EXTMEM_PRO_DCACHE_CTRL, PRO_DCACHE_INVALIDATE_ENA)) {
            esp32s2_mmu_reload(s, false);
            v &= ~(R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_FLUSH_ENA_MASK |
                   R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_INVALIDATE_ENA_MASK);
        }
        v &= ~R_EXTMEM_PRO_DCACHE_CTRL_PRO_DCACHE_AUTOLOAD_DONE_MASK;
        break;
    case A_EXTMEM_PRO_ICACHE_CTRL: {
        bool was_enabled = s->icache_enable;
        s->icache_enable = FIELD_EX32(v, EXTMEM_PRO_ICACHE_CTRL,
                                      PRO_ICACHE_ENABLE);
        if ((!was_enabled && s->icache_enable) ||
            FIELD_EX32(v, EXTMEM_PRO_ICACHE_CTRL, PRO_ICACHE_INVALIDATE_ENA)) {
            esp32s2_mmu_reload(s, true);
            v &= ~R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_INVALIDATE_ENA_MASK;
        }
        v &= ~R_EXTMEM_PRO_ICACHE_CTRL_PRO_ICACHE_AUTOLOAD_DONE_MASK;
        break;
    }
    case A_EXTMEM_PRO_ICACHE_AUTOLOAD_CFG:
    case A_EXTMEM_PRO_DCACHE_AUTOLOAD_CFG:
        /* Starting autoload completes at once */
        if (FIELD_EX32(v, EXTMEM_PRO_ICACHE_AUTOLOAD_CFG, AUTOLOAD_RQST)) {
            v = FIELD_DP32(v, EXTMEM_PRO_ICACHE_AUTOLOAD_CFG, AUTOLOAD_RQST, 0);
            esp32s2_mmu_reload(s, addr == A_EXTMEM_PRO_ICACHE_AUTOLOAD_CFG);
        }
        break;
    default:
        break;
    }
    s->extmem_regs[addr / 4] = v;

    if (esp32s2_addr_in_mmu(addr)) {
        /* Flash MMU table entry: refresh the page the IOMMU serves */
        hwaddr phys;
        bool psram;

        esp32s2_mmu_decode(v, &phys, &psram);
        if (esp32s2_mmu_entry_valid(v) && !psram) {
            esp32s2_mmu_load_page(s, phys);
        }
        esp32s2_mmu_invalidate(s);
    } else if (addr == A_EXTMEM_PRO_ICACHE_CTRL ||
               addr == A_EXTMEM_PRO_DCACHE_CTRL) {
        esp32s2_mmu_invalidate(s);
    }
}

static const MemoryRegionOps esp32s2_extmem_ops = {
    .read = esp32s2_extmem_read,
    .write = esp32s2_extmem_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static IOMMUTLBEntry esp32s2_mmu_translate(IOMMUMemoryRegion *iommu, hwaddr addr,
                                           IOMMUAccessFlags flag, int iommu_idx)
{
    ESP32S2MMUState *mmu = container_of(iommu, ESP32S2MMUState, iommu);
    ESP32S2CacheState *s = mmu->cache;
    const bool is_instr = mmu->is_instr;
    /*
     * IROM starts at IBUS0 page 8 (0x40080000). DROM uses IBUS2,
     * not DBUS: both flash windows are served by the instruction cache.
     * See ESP-IDF esp32s2 mmu_ll_get_entry_id() and ext_mem_defs.h.
     */
    const hwaddr table = ESP32S2_PRO_IMMU_OFFSET;
    const uint32_t index = (is_instr ? 8 : 128) +
                          addr / ESP32S2_PAGE_SIZE;
    const uint32_t entry = index < ESP32S2_MMU_ENTRY_COUNT ?
                          s->extmem_regs[(table / 4) + index] :
                          ESP32S2_MMU_INVALID_BIT;
    const bool enabled = s->icache_enable;
    const hwaddr iova = addr & ~((hwaddr) ESP32S2_PAGE_SIZE - 1);

    IOMMUTLBEntry ret = {
        .target_as = &s->unassigned_as,
        .iova = iova,
        .translated_addr = ESP32S2_MMU_UNASSIGNED_BASE +
                           (is_instr ? 0 : ESP32S2_EXTMEM_WINDOW_SIZE) + iova,
        .perm = (IOMMUAccessFlags) IOMMU_RW,
        .addr_mask = ESP32S2_PAGE_SIZE - 1,
    };

    if (enabled && esp32s2_mmu_entry_valid(entry)) {
        hwaddr phys;
        bool is_psram;

        esp32s2_mmu_decode(entry, &phys, &is_psram);
        if (is_psram) {
            if (s->psram) {
                ret.target_as = &s->psram_as;
                ret.translated_addr = phys;
                ret.perm = (IOMMUAccessFlags) IOMMU_RW;
            }
            /*
             * An external-RAM page backed by nothing is unassigned: it must
             * not be decoded to a flash offset, or it aliases a page of the
             * flash image and the access re-enters this MMU.
             */
        } else if (s->flash_blk) {
            ret.target_as = &s->flash_as;
            ret.translated_addr = phys;
            ret.perm = (IOMMUAccessFlags) IOMMU_RO;
        }
        /* Otherwise keep the unassigned fallback (0xff): a page with no
         * backend must still report IOMMU_RW, not lose PAGE_READ in the TLB
         * fill. */
    }
#if CACHE_DEBUG
    info_report("[MMU] %s 0x%08lx -> 0x%08lx (entry %08x, enabled %d)",
                is_instr ? "I" : "D", (unsigned long) addr,
                (unsigned long) ret.translated_addr, entry, enabled);
#endif
    return ret;
}

static int esp32s2_mmu_attrs_to_index(IOMMUMemoryRegion *iommu, MemTxAttrs attrs)
{
    return 0;
}

static int esp32s2_mmu_notify_flag_changed(IOMMUMemoryRegion *iommu,
                                           IOMMUNotifierFlag old,
                                           IOMMUNotifierFlag new, Error **errp)
{
    return 0;
}

static void esp32s2_cache_reset_hold(Object *obj, ResetType type)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(obj);
    int i;

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->extmem_regs, 0, sizeof(s->extmem_regs));
    /* Reset defaults: SOC clock = PLL, 40 MHz XTAL, 480 MHz PLL, 160 MHz CPU */
    s->regs[A_DPORT_SYSCLK_CONF / 4] = (1u << 0) | (1u << 10) | (40u << 12) | BIT(19);
    s->regs[A_DPORT_CPU_PER_CONF / 4] = (1u << 0) | BIT(2);
    s->icache_enable = false;
    s->dcache_enable = false;

    for (i = 0; i < ESP32S2_CPU_INTR_COUNT; i++) {
        qemu_irq_lower(s->cpu_irqs[i]);
    }

    /* On reset every MMU entry is invalid, as on the ESP32 */
    for (i = 0; i < ESP32S2_MMU_ENTRY_COUNT; i++) {
        s->extmem_regs[(ESP32S2_PRO_IMMU_OFFSET >> 2) + i] =
            ESP32S2_MMU_INVALID_BIT;
        s->extmem_regs[(ESP32S2_PRO_DMMU_OFFSET >> 2) + i] =
            ESP32S2_MMU_INVALID_BIT;
    }

    qemu_irq_pulse(s->clk_update_irq);
}

static void esp32s2_cache_realize(DeviceState *dev, Error **errp)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(dev);

    if (s->flash_blk != NULL) {
        uint64_t size = blk_getlength(s->flash_blk);
        memory_region_init_ram(&s->flash_mr, OBJECT(s), "esp32s2.cache.flash_mr",
                               size, &error_fatal);
        address_space_init(&s->flash_as, &s->flash_mr, "esp32s2.cache.flash_as");
    }

    if (s->psram != NULL) {
        address_space_init(&s->psram_as, &s->psram->data_mr, "esp32s2.cache.psram_as");
    }

    esp32s2_cache_reset_hold(OBJECT(dev), RESET_TYPE_COLD);
}

static void esp32s2_cache_init(Object *obj)
{
    ESP32S2CacheState *s = ESP32S2_CACHE(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &esp32s2_cache_ops, s,
                          TYPE_ESP32S2_CACHE, ESP32S2_DPORT_IO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    for (int i = 0; i < ESP32S2_CPU_INTR_COUNT; i++) {
        sysbus_init_irq(sbd, &s->cpu_irqs[i]);
    }
    qdev_init_gpio_out_named(DEVICE(obj), &s->clk_update_irq, "clk-update", 1);

    /* The flash cache controllers and MMU tables live at 0x61800000 */
    memory_region_init_io(&s->extmem, obj, &esp32s2_extmem_ops, s,
                          TYPE_ESP32S2_CACHE ".extmem", ESP32S2_EXTMEM_IO_SIZE);
    sysbus_init_mmio(sbd, &s->extmem);

    /* Backing store for pages a disabled cache / the MMU does not map */
    /*
     * Pages no flash or PSRAM backs read as 0xff. The mirror is attached at
     * 0x80000000, where the IOMMU maps them: an address space only resolves
     * addresses its root region covers, so the base must match
     * ESP32S2_MMU_UNASSIGNED_BASE.
     */
    memory_region_init_ram(&s->unassigned, obj, "esp32s2.extmem-unassigned",
                           ESP32S2_MMU_VRAM_SIZE, &error_fatal);
    memset(memory_region_get_ram_ptr(&s->unassigned), 0xff, ESP32S2_MMU_VRAM_SIZE);
    memory_region_init_alias(&s->unassigned_root, obj, "esp32s2.extmem-unassigned-root",
                             &s->unassigned, 0, ESP32S2_MMU_VRAM_SIZE);
    MemoryRegion *root = g_new(MemoryRegion, 1);
    memory_region_init(root, obj, "esp32s2.extmem-unassigned-as-root", 0x100000000ULL);
    memory_region_add_subregion(root, ESP32S2_MMU_UNASSIGNED_BASE, &s->unassigned_root);
    address_space_init(&s->unassigned_as, root, "esp32s2.extmem-unassigned-as");

    s->mmu_i.cache = s;
    s->mmu_i.is_instr = true;
    memory_region_init_iommu(&s->mmu_i.iommu, sizeof(s->mmu_i.iommu), TYPE_ESP32S2_MMU,
                             obj, "esp32s2.iommu.i", ESP32S2_EXTMEM_WINDOW_SIZE);
    memory_region_init_alias(&s->icache_window, obj, "esp32s2.icache-window",
                             MEMORY_REGION(&s->mmu_i.iommu), 0, 0x780000);

    s->mmu_d.cache = s;
    s->mmu_d.is_instr = false;
    memory_region_init_iommu(&s->mmu_d.iommu, sizeof(s->mmu_d.iommu), TYPE_ESP32S2_MMU,
                             obj, "esp32s2.iommu.d", ESP32S2_EXTMEM_WINDOW_SIZE);
    memory_region_init_alias(&s->dcache_window, obj, "esp32s2.dcache-window",
                             MEMORY_REGION(&s->mmu_d.iommu), 0, ESP32S2_EXTMEM_WINDOW_SIZE);

}

static void esp32s2_cache_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = esp32s2_cache_reset_hold;
    dc->realize = esp32s2_cache_realize;
}

static void esp32s2_mmu_class_init(ObjectClass *klass, void *data)
{
    IOMMUMemoryRegionClass *imrc = IOMMU_MEMORY_REGION_CLASS(klass);

    imrc->translate = esp32s2_mmu_translate;
    imrc->attrs_to_index = esp32s2_mmu_attrs_to_index;
    imrc->notify_flag_changed = esp32s2_mmu_notify_flag_changed;
}

static const TypeInfo esp32s2_cache_info = {
    .name = TYPE_ESP32S2_CACHE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(ESP32S2CacheState),
    .instance_init = esp32s2_cache_init,
    .class_init = esp32s2_cache_class_init
};

static const TypeInfo esp32s2_mmu_info = {
    .parent = TYPE_IOMMU_MEMORY_REGION,
    .name = TYPE_ESP32S2_MMU,
    .class_init = esp32s2_mmu_class_init,
};

static void esp32s2_cache_register_types(void)
{
    type_register_static(&esp32s2_cache_info);
    type_register_static(&esp32s2_mmu_info);
}

type_init(esp32s2_cache_register_types)
