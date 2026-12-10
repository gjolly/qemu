/*
 * ESP32-S2 System Timer
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "hw/resettable.h"
#include "hw/timer/esp32s2_systimer.h"

#define ESP32S2_SYSTIMER_DEFAULT_STEP ((1U << 10) | 80U)
#define ESP32S2_SYSTIMER_DEFAULT_DATE 0x01807160U

static uint64_t esp32s2_systimer_now_ticks(ESP32S2SysTimerState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t elapsed_ns = (now > s->base_ns) ? (uint64_t)(now - s->base_ns) : 0;
    uint64_t ticks = (elapsed_ns / 1000) * ESP32S2_SYSTIMER_CNT_PER_US +
                     ((elapsed_ns % 1000) * ESP32S2_SYSTIMER_CNT_PER_US) / 1000;
    return s->base_value + ticks;
}

static int64_t esp32s2_systimer_ticks_to_ns(uint64_t ticks)
{
    uint64_t us = ticks / ESP32S2_SYSTIMER_CNT_PER_US;
    uint64_t rem = ticks % ESP32S2_SYSTIMER_CNT_PER_US;

    if (us > (uint64_t)(INT64_MAX / 1000) - 1) {
        return INT64_MAX;
    }
    return (int64_t)(us * 1000 +
                     (rem * 1000 + ESP32S2_SYSTIMER_CNT_PER_US - 1) /
                     ESP32S2_SYSTIMER_CNT_PER_US);
}

static void esp32s2_systimer_set_irqs(ESP32S2SysTimerState *s)
{
    for (int i = 0; i < ESP32S2_SYSTIMER_COMP_COUNT; i++) {
        ESP32S2SysTimerComp *comp = &s->comparators[i];
        int level = comp->raw_st && comp->int_enabled;

        if (level != comp->cur_irq_level) {
            comp->cur_irq_level = level;
            qemu_set_irq(comp->irq, level);
        }
    }
}

static void esp32s2_systimer_reprogram(ESP32S2SysTimerComp *comp)
{
    ESP32S2SysTimerState *s = comp->systimer;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t diff_ns;
    int64_t target_ns;

    if (!comp->enabled) {
        timer_del(&comp->qtimer);
        return;
    }

    if (comp->period_mode) {
        if (comp->period == 0) {
            timer_del(&comp->qtimer);
            return;
        }
        diff_ns = esp32s2_systimer_ticks_to_ns(comp->period);
    } else {
        uint64_t count_val = esp32s2_systimer_now_ticks(s);
        int64_t delta = (int64_t)(comp->target - count_val);

        if (delta <= 0) {
            /*
             * Defer slightly so multi-register target updates (HI then LO)
             * complete before the comparator fires.
             */
            diff_ns = 10000;
        } else {
            diff_ns = esp32s2_systimer_ticks_to_ns((uint64_t)delta);
        }
    }

    target_ns = (now <= INT64_MAX - diff_ns) ? now + diff_ns : INT64_MAX;
    comp->expire_time = target_ns;
    timer_mod_ns(&comp->qtimer, target_ns);
}

static void esp32s2_systimer_reprogram_all(ESP32S2SysTimerState *s)
{
    for (int i = 0; i < ESP32S2_SYSTIMER_COMP_COUNT; i++) {
        if (s->comparators[i].enabled) {
            esp32s2_systimer_reprogram(&s->comparators[i]);
        }
    }
}

static void esp32s2_systimer_cb(void *opaque)
{
    ESP32S2SysTimerComp *comp = opaque;
    ESP32S2SysTimerState *s = comp->systimer;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    comp->raw_st = true;
    esp32s2_systimer_set_irqs(s);

    if (comp->enabled && comp->period_mode && comp->period > 0) {
        int64_t period_ns = esp32s2_systimer_ticks_to_ns(comp->period);
        int64_t diff_ns = now - comp->expire_time;
        int64_t target_ns = (now <= INT64_MAX - period_ns) ?
                            now + period_ns : INT64_MAX;

        if (diff_ns > 0 && diff_ns < period_ns) {
            target_ns -= diff_ns;
        }
        comp->expire_time = target_ns;
        timer_mod_ns(&comp->qtimer, target_ns);
    }
}

static uint32_t esp32s2_systimer_get_target_conf(const ESP32S2SysTimerComp *comp)
{
    uint32_t val = comp->period & R_ESP32S2_SYSTIMER_TARGET0_CONF_PERIOD_MASK;

    if (comp->period_mode) {
        val |= R_ESP32S2_SYSTIMER_TARGET0_CONF_PERIOD_MODE_MASK;
    }
    if (comp->enabled) {
        val |= R_ESP32S2_SYSTIMER_TARGET0_CONF_WORK_EN_MASK;
    }
    return val;
}

static void esp32s2_systimer_set_target_conf(ESP32S2SysTimerComp *comp,
                                             uint64_t value)
{
    comp->period = value & R_ESP32S2_SYSTIMER_TARGET0_CONF_PERIOD_MASK;
    comp->period_mode =
        (value & R_ESP32S2_SYSTIMER_TARGET0_CONF_PERIOD_MODE_MASK) != 0;
    comp->enabled =
        (value & R_ESP32S2_SYSTIMER_TARGET0_CONF_WORK_EN_MASK) != 0;
    esp32s2_systimer_reprogram(comp);
}

static uint64_t esp32s2_systimer_read(void *opaque, hwaddr addr,
                                      unsigned int size)
{
    ESP32S2SysTimerState *s = ESP32S2_SYSTIMER(opaque);

    switch (addr) {
    case A_ESP32S2_SYSTIMER_CONF:
        return s->conf;
    case A_ESP32S2_SYSTIMER_LOAD:
        return 0;
    case A_ESP32S2_SYSTIMER_LOAD_HI:
        return (uint32_t)(s->toload >> 32);
    case A_ESP32S2_SYSTIMER_LOAD_LO:
        return (uint32_t)s->toload;
    case A_ESP32S2_SYSTIMER_STEP:
        return s->step;
    case A_ESP32S2_SYSTIMER_TARGET0_HI:
        return (uint32_t)(s->comparators[0].target >> 32);
    case A_ESP32S2_SYSTIMER_TARGET0_LO:
        return (uint32_t)s->comparators[0].target;
    case A_ESP32S2_SYSTIMER_TARGET1_HI:
        return (uint32_t)(s->comparators[1].target >> 32);
    case A_ESP32S2_SYSTIMER_TARGET1_LO:
        return (uint32_t)s->comparators[1].target;
    case A_ESP32S2_SYSTIMER_TARGET2_HI:
        return (uint32_t)(s->comparators[2].target >> 32);
    case A_ESP32S2_SYSTIMER_TARGET2_LO:
        return (uint32_t)s->comparators[2].target;
    case A_ESP32S2_SYSTIMER_TARGET0_CONF:
        return esp32s2_systimer_get_target_conf(&s->comparators[0]);
    case A_ESP32S2_SYSTIMER_TARGET1_CONF:
        return esp32s2_systimer_get_target_conf(&s->comparators[1]);
    case A_ESP32S2_SYSTIMER_TARGET2_CONF:
        return esp32s2_systimer_get_target_conf(&s->comparators[2]);
    case A_ESP32S2_SYSTIMER_UPDATE:
        return s->value_valid ? R_ESP32S2_SYSTIMER_UPDATE_VALUE_VALID_MASK : 0;
    case A_ESP32S2_SYSTIMER_VALUE_HI:
        return (uint32_t)(s->flushed >> 32);
    case A_ESP32S2_SYSTIMER_VALUE_LO:
        return (uint32_t)s->flushed;
    case A_ESP32S2_SYSTIMER_INT_ENA:
        return (s->comparators[0].int_enabled ? BIT(0) : 0) |
               (s->comparators[1].int_enabled ? BIT(1) : 0) |
               (s->comparators[2].int_enabled ? BIT(2) : 0);
    case A_ESP32S2_SYSTIMER_INT_RAW:
        return (s->comparators[0].raw_st ? BIT(0) : 0) |
               (s->comparators[1].raw_st ? BIT(1) : 0) |
               (s->comparators[2].raw_st ? BIT(2) : 0);
    case A_ESP32S2_SYSTIMER_INT_CLR:
        return 0;
    case A_ESP32S2_SYSTIMER_DATE:
        return s->date;
    default:
        return 0;
    }
}

static void esp32s2_systimer_write(void *opaque, hwaddr addr,
                                   uint64_t value, unsigned int size)
{
    ESP32S2SysTimerState *s = ESP32S2_SYSTIMER(opaque);

    switch (addr) {
    case A_ESP32S2_SYSTIMER_CONF:
        s->conf = value & (R_ESP32S2_SYSTIMER_CONF_CLK_FO_MASK |
                           R_ESP32S2_SYSTIMER_CONF_CLK_EN_MASK);
        break;
    case A_ESP32S2_SYSTIMER_LOAD:
        if (value & R_ESP32S2_SYSTIMER_LOAD_TIMER_LOAD_MASK) {
            s->base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            s->base_value = s->toload;
            esp32s2_systimer_reprogram_all(s);
        }
        break;
    case A_ESP32S2_SYSTIMER_LOAD_HI:
        s->toload = (s->toload & 0xffffffffULL) | ((uint64_t)(uint32_t)value << 32);
        break;
    case A_ESP32S2_SYSTIMER_LOAD_LO:
        s->toload = (s->toload & 0xffffffff00000000ULL) | (uint32_t)value;
        break;
    case A_ESP32S2_SYSTIMER_STEP:
        s->step = value & (R_ESP32S2_SYSTIMER_STEP_XTAL_STEP_MASK |
                           R_ESP32S2_SYSTIMER_STEP_PLL_STEP_MASK);
        break;
    case A_ESP32S2_SYSTIMER_TARGET0_HI:
    case A_ESP32S2_SYSTIMER_TARGET1_HI:
    case A_ESP32S2_SYSTIMER_TARGET2_HI: {
        int idx = (addr - A_ESP32S2_SYSTIMER_TARGET0_HI) / 8;
        s->comparators[idx].target =
            (s->comparators[idx].target & 0xffffffffULL) |
            ((uint64_t)(uint32_t)value << 32);
        if (s->comparators[idx].enabled) {
            esp32s2_systimer_reprogram(&s->comparators[idx]);
        }
        break;
    }
    case A_ESP32S2_SYSTIMER_TARGET0_LO:
    case A_ESP32S2_SYSTIMER_TARGET1_LO:
    case A_ESP32S2_SYSTIMER_TARGET2_LO: {
        int idx = (addr - A_ESP32S2_SYSTIMER_TARGET0_LO) / 8;
        s->comparators[idx].target =
            (s->comparators[idx].target & 0xffffffff00000000ULL) |
            (uint32_t)value;
        if (s->comparators[idx].enabled) {
            esp32s2_systimer_reprogram(&s->comparators[idx]);
        }
        break;
    }
    case A_ESP32S2_SYSTIMER_TARGET0_CONF:
        esp32s2_systimer_set_target_conf(&s->comparators[0], value);
        break;
    case A_ESP32S2_SYSTIMER_TARGET1_CONF:
        esp32s2_systimer_set_target_conf(&s->comparators[1], value);
        break;
    case A_ESP32S2_SYSTIMER_TARGET2_CONF:
        esp32s2_systimer_set_target_conf(&s->comparators[2], value);
        break;
    case A_ESP32S2_SYSTIMER_UPDATE:
        if (value & R_ESP32S2_SYSTIMER_UPDATE_UPDATE_MASK) {
            s->flushed = esp32s2_systimer_now_ticks(s);
            s->value_valid = true;
        }
        break;
    case A_ESP32S2_SYSTIMER_INT_ENA:
        for (int i = 0; i < ESP32S2_SYSTIMER_COMP_COUNT; i++) {
            s->comparators[i].int_enabled = (value & BIT(i)) != 0;
        }
        esp32s2_systimer_set_irqs(s);
        esp32s2_systimer_reprogram_all(s);
        break;
    case A_ESP32S2_SYSTIMER_INT_CLR:
        for (int i = 0; i < ESP32S2_SYSTIMER_COMP_COUNT; i++) {
            if (value & BIT(i)) {
                s->comparators[i].raw_st = false;
            }
        }
        esp32s2_systimer_set_irqs(s);
        break;
    case A_ESP32S2_SYSTIMER_DATE:
        s->date = (uint32_t)value;
        break;
    default:
        break;
    }
}

static const MemoryRegionOps esp32s2_systimer_ops = {
    .read = esp32s2_systimer_read,
    .write = esp32s2_systimer_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32s2_systimer_reset_hold(Object *obj, ResetType type)
{
    ESP32S2SysTimerState *s = ESP32S2_SYSTIMER(obj);

    s->conf = 0;
    s->step = ESP32S2_SYSTIMER_DEFAULT_STEP;
    s->date = ESP32S2_SYSTIMER_DEFAULT_DATE;
    s->base_value = 0;
    s->base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->toload = 0;
    s->flushed = 0;
    s->value_valid = false;

    for (int i = 0; i < ESP32S2_SYSTIMER_COMP_COUNT; i++) {
        ESP32S2SysTimerComp *comp = &s->comparators[i];
        timer_del(&comp->qtimer);
        comp->target = 0;
        comp->period = 0;
        comp->enabled = false;
        comp->period_mode = false;
        comp->raw_st = false;
        comp->int_enabled = false;
        comp->expire_time = 0;
        comp->cur_irq_level = 0;
        qemu_irq_lower(comp->irq);
    }
}

static void esp32s2_systimer_init(Object *obj)
{
    ESP32S2SysTimerState *s = ESP32S2_SYSTIMER(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &esp32s2_systimer_ops, s,
                          TYPE_ESP32S2_SYSTIMER, ESP32S2_SYSTIMER_IO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    for (int i = 0; i < ESP32S2_SYSTIMER_COMP_COUNT; i++) {
        s->comparators[i].systimer = s;
        sysbus_init_irq(sbd, &s->comparators[i].irq);
        timer_init_ns(&s->comparators[i].qtimer, QEMU_CLOCK_VIRTUAL,
                      esp32s2_systimer_cb, &s->comparators[i]);
    }
}

static void esp32s2_systimer_class_init(ObjectClass *klass, void *data)
{
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = esp32s2_systimer_reset_hold;
}

static const TypeInfo esp32s2_systimer_info = {
    .name = TYPE_ESP32S2_SYSTIMER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(ESP32S2SysTimerState),
    .instance_init = esp32s2_systimer_init,
    .class_init = esp32s2_systimer_class_init,
};

static void esp32s2_systimer_register_types(void)
{
    type_register_static(&esp32s2_systimer_info);
}

type_init(esp32s2_systimer_register_types)
