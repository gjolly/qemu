/*
 * ESP32-S2 HMAC emulation
 *
 * Copyright (c) 2025 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "hw/misc/esp32s2_hmac.h"

static void esp32s2_hmac_class_init(ObjectClass *klass, void *data)
{
    ESPHmacClass *class = ESP_HMAC_CLASS(klass);
    class->date = ESP32S2_HMAC_DATE_REG_VALUE;
}

static const TypeInfo esp32s2_hmac_info = {
    .name = TYPE_ESP32S2_HMAC,
    .parent = TYPE_ESP_HMAC,
    .instance_size = sizeof(ESP32S2HmacState),
    .class_init = esp32s2_hmac_class_init,
    .class_size = sizeof(ESP32S2HmacClass)
};

static void esp32s2_hmac_register_types(void)
{
    type_register_static(&esp32s2_hmac_info);
}

type_init(esp32s2_hmac_register_types)
