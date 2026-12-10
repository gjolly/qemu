/*
 * ESP32-S2 eFuse emulation
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "esp_efuse.h"

#define TYPE_ESP32S2_EFUSE "nvram.esp32s2.efuse"
#define ESP32S2_EFUSE(obj) OBJECT_CHECK(ESP32S2EfuseState, (obj), TYPE_ESP32S2_EFUSE)
#define ESP32S2_EFUSE_GET_CLASS(obj) OBJECT_GET_CLASS(ESP32S2EfuseClass, obj, TYPE_ESP32S2_EFUSE)
#define ESP32S2_EFUSE_CLASS(klass) OBJECT_CLASS_CHECK(ESP32S2EfuseClass, klass, TYPE_ESP32S2_EFUSE)

typedef struct ESP32S2EfuseState {
    ESPEfuseState parent;
} ESP32S2EfuseState;

typedef struct ESP32S2EfuseClass {
    ESPEfuseClass parent_class;
    DeviceRealize parent_realize;
} ESP32S2EfuseClass;
