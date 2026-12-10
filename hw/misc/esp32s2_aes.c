/*
 * ESP32-S2 AES emulation (with GCM support)
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#include "qemu/osdep.h"
#include "hw/misc/esp32s2_aes.h"

static void esp32s2_aes_class_init(ObjectClass *klass, void *data)
{
    ESP_AES_CLASS(klass)->gcm = true;
}

static const TypeInfo esp32s2_aes_info = {
    .name = TYPE_ESP32S2_AES,
    .parent = TYPE_ESP_AES,
    .instance_size = sizeof(ESP32S2AesState),
    .class_size = sizeof(ESP32S2AesClass),
    .class_init = esp32s2_aes_class_init,
};

static void esp32s2_aes_register_types(void)
{
    type_register_static(&esp32s2_aes_info);
}

type_init(esp32s2_aes_register_types)
