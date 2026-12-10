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

#pragma once

#include "hw/misc/esp_hmac.h"

#define TYPE_ESP32S2_HMAC "misc.esp32s2.hmac"
#define ESP32S2_HMAC(obj) OBJECT_CHECK(ESP32S2HmacState, (obj), TYPE_ESP32S2_HMAC)

#define ESP32S2_HMAC_DATE_REG_VALUE 0x20190402

typedef struct ESP32S2HmacState {
    ESPHmacState parent;
} ESP32S2HmacState;

typedef struct ESP32S2HmacClass {
    ESPHmacClass parent_class;
} ESP32S2HmacClass;
