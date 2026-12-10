/*
 * ESP32-S2 interrupt matrix
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * The ESP32-S2 interrupt matrix has one core and 71 peripherals. Its
 * PRO_INTR_MAP registers and routing logic are the ESP32-S3 ones
 * (hw/xtensa/esp32s3_intc.c, reused as TYPE_ESP32S3_INTMATRIX), so this
 * device is a container:
 *
 *   0x000..0x11C  PRO_INTR_MAP_x      (S3 intmatrix region, same offsets)
 *   0x11C..0x17C  CPU interrupt 26..31 maps, reserved window
 *   0x17C..0x184  PRO_INTR_STATUS_0..2 (source levels)
 *   0x184..0x200  reserved / date
 *
 * (ESP-IDF 5.5, soc/esp32s2/register/soc/interrupt_reg.h)
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "qemu/bitmap.h"
#include "hw/xtensa/esp32s2_intc.h"

#define INTC_DEBUG 0

static uint64_t esp32s2_intmatrix_read(void *opaque, hwaddr addr, unsigned int size)
{
    Esp32s2IntMatrixState *s = ESP32S2_INTMATRIX(opaque);

    if (addr >= ESP32S2_INTMATRIX_STATUS_OFFSET &&
        addr < ESP32S2_INTMATRIX_STATUS_OFFSET + ESP32S2_INTMATRIX_STATUS_WORDS * 4) {
        const int word = (addr - ESP32S2_INTMATRIX_STATUS_OFFSET) / 4;
        uint32_t status = 0;
        for (int bit = 0; bit < 32; ++bit) {
            if (test_bit(word * 32 + bit, s->parent.irq_levels)) {
                status |= BIT(bit);
            }
        }
        return status;
    }
    return s->regs[addr / 4];
}

static void esp32s2_intmatrix_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned int size)
{
    Esp32s2IntMatrixState *s = ESP32S2_INTMATRIX(opaque);

    s->regs[addr / 4] = value;
}

static const MemoryRegionOps esp32s2_intmatrix_ops = {
    .read = esp32s2_intmatrix_read,
    .write = esp32s2_intmatrix_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void esp32s2_intmatrix_init(Object *obj)
{
    Esp32s2IntMatrixState *s = ESP32S2_INTMATRIX(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &esp32s2_intmatrix_ops, s,
                          TYPE_ESP32S2_INTMATRIX, ESP32S2_INTMATRIX_IO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    object_initialize_child(obj, "s3-intmatrix", &s->parent, TYPE_ESP32S3_INTMATRIX);
}

static void esp32s2_intmatrix_realize(DeviceState *dev, Error **errp)
{
    Esp32s2IntMatrixState *s = ESP32S2_INTMATRIX(dev);
    DeviceState *intc = DEVICE(&s->parent);
    Error *local_err = NULL;

    if (s->parent.cpu[0] == NULL) {
        error_setg(errp, "esp32s2.intmatrix: cpu0 must be set");
        return;
    }
    object_property_set_link(OBJECT(intc), "cpu0", OBJECT(s->parent.cpu[0]),
                             &error_abort);
    qdev_realize(intc, qdev_get_parent_bus(DEVICE(s)), &local_err);
    if (local_err) {
        error_propagate(errp, local_err);
        return;
    }
    /* Forward the external interrupt inputs to the S3 matrix */
    qdev_pass_gpios(intc, DEVICE(s), NULL);

    MemoryRegion *s3 = sysbus_mmio_get_region(SYS_BUS_DEVICE(intc), 0);
    memory_region_init_alias(&s->map_alias, OBJECT(s), "esp32s2.intmatrix.map",
                             s3, 0, ESP32S2_INTMATRIX_STATUS_OFFSET);
    memory_region_add_subregion(&s->iomem, 0, &s->map_alias);
}

static void esp32s2_intmatrix_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = esp32s2_intmatrix_realize;
}

static const TypeInfo esp32s2_intmatrix_info = {
    .name = TYPE_ESP32S2_INTMATRIX,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp32s2IntMatrixState),
    .instance_init = esp32s2_intmatrix_init,
    .class_init = esp32s2_intmatrix_class_init,
};

static void esp32s2_intmatrix_register_types(void)
{
    type_register_static(&esp32s2_intmatrix_info);
}

type_init(esp32s2_intmatrix_register_types)
