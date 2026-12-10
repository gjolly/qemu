/*
 * ESP32-S2 AES emulation (with GCM support)
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "hw/misc/esp_aes.h"

#define TYPE_ESP32S2_AES "misc.esp32s2.aes"
#define ESP32S2_AES(obj) OBJECT_CHECK(ESP32S2AesState, (obj), TYPE_ESP32S2_AES)

typedef struct ESP32S2AesState {
    ESPAesState parent;
} ESP32S2AesState;

typedef struct ESP32S2AesClass {
    ESPAesClass parent_class;
} ESP32S2AesClass;
