/*
 * ESP32-S2 GPIO controller emulation
 *
 * Models GPIO0..46 output/enable/input registers, board-level external pin
 * inputs (e.g., active-low BOOT on GPIO0), reset-time strapping latch in
 * GPIO_STRAP_REG, and per-pin edge/level interrupts routed to PRO CPU.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/gpio/esp32s2_gpio.h"

#define A_GPIO_OUT          0x0004
#define A_GPIO_OUT_W1TS     0x0008
#define A_GPIO_OUT_W1TC     0x000C
#define A_GPIO_OUT1         0x0010
#define A_GPIO_OUT1_W1TS    0x0014
#define A_GPIO_OUT1_W1TC    0x0018
#define A_GPIO_ENABLE       0x0020
#define A_GPIO_ENABLE_W1TS  0x0024
#define A_GPIO_ENABLE_W1TC  0x0028
#define A_GPIO_ENABLE1      0x002C
#define A_GPIO_ENABLE1_W1TS 0x0030
#define A_GPIO_ENABLE1_W1TC 0x0034
#define A_GPIO_STRAP        0x0038
#define A_GPIO_IN           0x003C
#define A_GPIO_IN1          0x0040
#define A_GPIO_STATUS       0x0044
#define A_GPIO_STATUS_W1TS  0x0048
#define A_GPIO_STATUS_W1TC  0x004C
#define A_GPIO_STATUS1      0x0050
#define A_GPIO_STATUS1_W1TS 0x0054
#define A_GPIO_STATUS1_W1TC 0x0058
#define A_GPIO_PCPU_INT     0x005C
#define A_GPIO_PCPU_INT1    0x0068
#define A_GPIO_PIN0         0x0074

#define GPIO_PIN_INT_TYPE_SHIFT  7
#define GPIO_PIN_INT_TYPE_MASK   0x7U
#define GPIO_PIN_INT_ENA_SHIFT   13
#define GPIO_PIN_INT_ENA_PCPU    BIT(0)

#define GPIO_INTR_DISABLE   0
#define GPIO_INTR_POSEDGE   1
#define GPIO_INTR_NEGEDGE   2
#define GPIO_INTR_ANYEDGE   3
#define GPIO_INTR_LOW_LEVEL 4
#define GPIO_INTR_HIGH_LEVEL 5

#define GPIO_HIGH_MASK      ((1ULL << (ESP32S2_GPIO_NUM_PINS - 32)) - 1)

static bool esp32s2_gpio_pin_level(const ESP32S2GPIOState *s, int pin)
{
    uint64_t bit = 1ULL << pin;
    if (s->enable & bit) {
        return (s->out & bit) != 0;
    }
    if (s->ext_driven & bit) {
        return (s->ext_level & bit) != 0;
    }
    return (s->pullup & bit) != 0;
}

static uint64_t esp32s2_gpio_in_all(const ESP32S2GPIOState *s)
{
    uint64_t driven_in = (s->ext_level & s->ext_driven) |
                         (s->pullup & ~s->ext_driven);
    return (s->out & s->enable) | (driven_in & ~s->enable);
}

static uint64_t esp32s2_gpio_pcpu_int_all(const ESP32S2GPIOState *s)
{
    uint64_t enabled = 0;
    for (int i = 0; i < ESP32S2_GPIO_NUM_PINS; i++) {
        uint32_t int_ena = (s->pin_reg[i] >> GPIO_PIN_INT_ENA_SHIFT) & 0x1fU;
        if (int_ena & GPIO_PIN_INT_ENA_PCPU) {
            enabled |= (1ULL << i);
        }
    }
    return s->status & enabled;
}

static void esp32s2_gpio_update_irq(ESP32S2GPIOState *s)
{
    /* Re-evaluate level-triggered interrupts */
    for (int i = 0; i < ESP32S2_GPIO_NUM_PINS; i++) {
        uint32_t int_type = (s->pin_reg[i] >> GPIO_PIN_INT_TYPE_SHIFT) &
                            GPIO_PIN_INT_TYPE_MASK;
        bool level = esp32s2_gpio_pin_level(s, i);
        if ((int_type == GPIO_INTR_LOW_LEVEL && !level) ||
            (int_type == GPIO_INTR_HIGH_LEVEL && level)) {
            s->status |= (1ULL << i);
        }
    }
    qemu_set_irq(s->irq, esp32s2_gpio_pcpu_int_all(s) != 0);
}

static void esp32s2_gpio_eval_transition(ESP32S2GPIOState *s, int pin,
                                         bool old_level, bool new_level)
{
    uint32_t int_type = (s->pin_reg[pin] >> GPIO_PIN_INT_TYPE_SHIFT) &
                        GPIO_PIN_INT_TYPE_MASK;
    bool trigger = false;

    switch (int_type) {
    case GPIO_INTR_POSEDGE:
        trigger = (!old_level && new_level);
        break;
    case GPIO_INTR_NEGEDGE:
        trigger = (old_level && !new_level);
        break;
    case GPIO_INTR_ANYEDGE:
        trigger = (old_level != new_level);
        break;
    case GPIO_INTR_LOW_LEVEL:
        trigger = !new_level;
        break;
    case GPIO_INTR_HIGH_LEVEL:
        trigger = new_level;
        break;
    default:
        break;
    }

    if (trigger) {
        s->status |= (1ULL << pin);
    }
}

static void esp32s2_gpio_in_handler(void *opaque, int pin, int level)
{
    ESP32S2GPIOState *s = ESP32S2_GPIO(opaque);

    if (pin < 0 || pin >= ESP32S2_GPIO_NUM_PINS) {
        return;
    }

    bool old_level = esp32s2_gpio_pin_level(s, pin);
    uint64_t bit = 1ULL << pin;
    s->ext_driven |= bit;
    if (level) {
        s->ext_level |= bit;
    } else {
        s->ext_level &= ~bit;
    }
    bool new_level = esp32s2_gpio_pin_level(s, pin);

    esp32s2_gpio_eval_transition(s, pin, old_level, new_level);
    esp32s2_gpio_update_irq(s);
}

static uint64_t esp32s2_gpio_read(void *opaque, hwaddr addr, unsigned int size)
{
    ESP32S2GPIOState *s = ESP32S2_GPIO(opaque);

    switch (addr) {
    case A_GPIO_OUT:
        return (uint32_t)s->out;
    case A_GPIO_OUT1:
        return (uint32_t)((s->out >> 32) & GPIO_HIGH_MASK);
    case A_GPIO_ENABLE:
        return (uint32_t)s->enable;
    case A_GPIO_ENABLE1:
        return (uint32_t)((s->enable >> 32) & GPIO_HIGH_MASK);
    case A_GPIO_STRAP:
        return s->strap_mode;
    case A_GPIO_IN:
        return (uint32_t)esp32s2_gpio_in_all(s);
    case A_GPIO_IN1:
        return (uint32_t)((esp32s2_gpio_in_all(s) >> 32) & GPIO_HIGH_MASK);
    case A_GPIO_STATUS:
        return (uint32_t)s->status;
    case A_GPIO_STATUS1:
        return (uint32_t)((s->status >> 32) & GPIO_HIGH_MASK);
    case A_GPIO_PCPU_INT:
        return (uint32_t)esp32s2_gpio_pcpu_int_all(s);
    case A_GPIO_PCPU_INT1:
        return (uint32_t)((esp32s2_gpio_pcpu_int_all(s) >> 32) & GPIO_HIGH_MASK);
    default:
        if (addr >= A_GPIO_PIN0 &&
            addr < A_GPIO_PIN0 + ESP32S2_GPIO_NUM_PINS * 4) {
            return s->pin_reg[(addr - A_GPIO_PIN0) / 4];
        }
        return 0;
    }
}

static void esp32s2_gpio_write(void *opaque, hwaddr addr,
                               uint64_t value, unsigned int size)
{
    ESP32S2GPIOState *s = ESP32S2_GPIO(opaque);
    uint32_t val = (uint32_t)value;

    switch (addr) {
    case A_GPIO_OUT:
        s->out = (s->out & ~0xffffffffULL) | val;
        break;
    case A_GPIO_OUT_W1TS:
        s->out |= (uint64_t)val;
        break;
    case A_GPIO_OUT_W1TC:
        s->out &= ~(uint64_t)val;
        break;
    case A_GPIO_OUT1:
        s->out = (s->out & 0xffffffffULL) |
                 (((uint64_t)val & GPIO_HIGH_MASK) << 32);
        break;
    case A_GPIO_OUT1_W1TS:
        s->out |= ((uint64_t)val & GPIO_HIGH_MASK) << 32;
        break;
    case A_GPIO_OUT1_W1TC:
        s->out &= ~(((uint64_t)val & GPIO_HIGH_MASK) << 32);
        break;
    case A_GPIO_ENABLE:
        s->enable = (s->enable & ~0xffffffffULL) | val;
        break;
    case A_GPIO_ENABLE_W1TS:
        s->enable |= (uint64_t)val;
        break;
    case A_GPIO_ENABLE_W1TC:
        s->enable &= ~(uint64_t)val;
        break;
    case A_GPIO_ENABLE1:
        s->enable = (s->enable & 0xffffffffULL) |
                    (((uint64_t)val & GPIO_HIGH_MASK) << 32);
        break;
    case A_GPIO_ENABLE1_W1TS:
        s->enable |= ((uint64_t)val & GPIO_HIGH_MASK) << 32;
        break;
    case A_GPIO_ENABLE1_W1TC:
        s->enable &= ~(((uint64_t)val & GPIO_HIGH_MASK) << 32);
        break;
    case A_GPIO_STATUS:
        s->status = (s->status & ~0xffffffffULL) | val;
        break;
    case A_GPIO_STATUS_W1TS:
        s->status |= (uint64_t)val;
        break;
    case A_GPIO_STATUS_W1TC:
        s->status &= ~(uint64_t)val;
        break;
    case A_GPIO_STATUS1:
        s->status = (s->status & 0xffffffffULL) |
                    (((uint64_t)val & GPIO_HIGH_MASK) << 32);
        break;
    case A_GPIO_STATUS1_W1TS:
        s->status |= ((uint64_t)val & GPIO_HIGH_MASK) << 32;
        break;
    case A_GPIO_STATUS1_W1TC:
        s->status &= ~(((uint64_t)val & GPIO_HIGH_MASK) << 32);
        break;
    default:
        if (addr >= A_GPIO_PIN0 &&
            addr < A_GPIO_PIN0 + ESP32S2_GPIO_NUM_PINS * 4) {
            s->pin_reg[(addr - A_GPIO_PIN0) / 4] = val;
        }
        break;
    }

    esp32s2_gpio_update_irq(s);
}

static const MemoryRegionOps esp32s2_gpio_ops = {
    .read = esp32s2_gpio_read,
    .write = esp32s2_gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32s2_gpio_reset_hold(Object *obj, ResetType type)
{
    ESP32S2GPIOState *s = ESP32S2_GPIO(obj);

    s->out = 0;
    s->enable = 0;
    s->pullup = BIT_ULL(0); /* GPIO0 has internal pull-up on reset */
    s->status = 0;
    memset(s->pin_reg, 0, sizeof(s->pin_reg));

    /*
     * Latch GPIO_STRAP_REG bit 3 from the board GPIO0 pin level at reset:
     *   GPIO0 == 1 (BOOT released) -> 0x8 (SPI_FAST_FLASH_BOOT)
     *   GPIO0 == 0 (BOOT held low) -> 0x0 (DOWNLOAD(USB/UART0/1/SPI))
     */
    if (esp32s2_gpio_pin_level(s, 0)) {
        s->strap_mode = ESP32S2_STRAP_MODE_FLASH_BOOT;
    } else {
        s->strap_mode = ESP32S2_STRAP_MODE_DOWNLOAD;
    }
    qemu_set_irq(s->irq, 0);
}

static void esp32s2_gpio_init(Object *obj)
{
    ESP32S2GPIOState *s = ESP32S2_GPIO(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    s->pullup = BIT_ULL(0);
    s->strap_mode = ESP32S2_STRAP_MODE_FLASH_BOOT;

    memory_region_init_io(&s->iomem, obj, &esp32s2_gpio_ops, s,
                          TYPE_ESP32S2_GPIO, 0x1000);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);

    qdev_init_gpio_in(DEVICE(s), esp32s2_gpio_in_handler,
                      ESP32S2_GPIO_NUM_PINS);
}

static void esp32s2_gpio_class_init(ObjectClass *klass, void *data)
{
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = esp32s2_gpio_reset_hold;
}

static const TypeInfo esp32s2_gpio_info = {
    .name = TYPE_ESP32S2_GPIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(ESP32S2GPIOState),
    .instance_init = esp32s2_gpio_init,
    .class_init = esp32s2_gpio_class_init,
};

static void esp32s2_gpio_register_types(void)
{
    type_register_static(&esp32s2_gpio_info);
}

type_init(esp32s2_gpio_register_types)
