/*
 * ESP32-S2 RSA accelerator
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "hw/misc/esp_rsa.h"

#define TYPE_ESP32S2_RSA "misc.esp32s2.rsa"
#define ESP32S2_RSA(obj) OBJECT_CHECK(ESP32S2RsaState, (obj), TYPE_ESP32S2_RSA)

#define ESP32S2_RSA_GET_CLASS(obj) OBJECT_GET_CLASS(ESP32S2RsaClass, obj, TYPE_ESP32S2_RSA)
#define ESP32S2_RSA_CLASS(klass) OBJECT_CLASS_CHECK(ESP32S2RsaClass, klass, TYPE_ESP32S2_RSA)

#define ESP32S2_RSA_MEM_BLK_SIZE    512
#define ESP32S2_RSA_DATE_REG_VALUE  0x20190425

typedef struct ESP32S2RsaState {
    ESPRsaState parent;
} ESP32S2RsaState;

typedef struct ESP32S2RsaClass {
    ESPRsaClass parent_class;
} ESP32S2RsaClass;
