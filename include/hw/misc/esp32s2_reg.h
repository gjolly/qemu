/*
 * ESP32-S2 register base addresses
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * Taken from ESP-IDF 5.5,
 * components/soc/esp32s2/register/soc/reg_base.h. Only the blocks used by the
 * ESP32-S2 machine are listed.
 */
#pragma once

#define DR_REG_SYSTEM_BASE                      0x3F4C0000
#define DR_REG_SENSITIVE_BASE                   0x3F4C1000
#define DR_REG_INTERRUPT_BASE                   0x3F4C2000
#define DR_REG_DMA_COPY_BASE                    0x3F4C3000
#define DR_REG_EXTMEM_BASE                      0x61800000
#define DR_REG_MMU_TABLE                        0x61801000
#define DR_REG_ITAG_TABLE                       0x61802000
#define DR_REG_DTAG_TABLE                       0x61803000
#define DR_REG_AES_BASE                         0x6003A000
#define DR_REG_SHA_BASE                         0x6003B000
#define DR_REG_RSA_BASE                         0x6003C000
#define DR_REG_HMAC_BASE                        0x6003E000
#define DR_REG_DIGITAL_SIGNATURE_BASE           0x6003D000
#define DR_REG_CRYPTO_DMA_BASE                  0x6003F000
#define DR_REG_UART_BASE                        0x3F400000
#define DR_REG_SPI1_BASE                        0x3F402000
#define DR_REG_SPI0_BASE                        0x3F403000
#define DR_REG_GPIO_BASE                        0x3F404000
#define DR_REG_GPIO_SD_BASE                     0x3F404F00
#define DR_REG_FRC_TIMER_BASE                   0x3F407000
#define DR_REG_RTCCNTL_BASE                     0x3F408000
#define DR_REG_RTCIO_BASE                       0x3F408400
#define DR_REG_SENS_BASE                        0x3F408800
#define DR_REG_RTC_I2C_BASE                     0x3F408C00
#define DR_REG_IO_MUX_BASE                      0x3F409000
#define DR_REG_HINF_BASE                        0x3F40B000
#define DR_REG_I2S_BASE                         0x3F40F000
#define DR_REG_UART1_BASE                       0x3F410000
#define DR_REG_I2C_EXT_BASE                     0x3F413000
#define DR_REG_UHCI0_BASE                       0x3F414000
#define DR_REG_SLCHOST_BASE                     0x3F415000
#define DR_REG_RMT_BASE                         0x3F416000
#define DR_REG_PCNT_BASE                        0x3F417000
#define DR_REG_SLC_BASE                         0x3F418000
#define DR_REG_LEDC_BASE                        0x3F419000
#define DR_REG_EFUSE_BASE                       0x3F41A000
#define DR_REG_BB_BASE                          0x3F41D000
#define DR_REG_TIMERGROUP0_BASE                 0x3F41F000
#define DR_REG_TIMERGROUP1_BASE                 0x3F420000
#define DR_REG_RTC_SLOWMEM_BASE                 0x3F421000
#define DR_REG_SYSTIMER_BASE                    0x3F423000
#define DR_REG_SPI2_BASE                        0x3F424000
#define DR_REG_SPI3_BASE                        0x3F425000
#define DR_REG_SYSCON_BASE                      0x3F426000
#define DR_REG_APB_CTRL_BASE                    0x3F426000
#define DR_REG_I2C1_EXT_BASE                    0x3F427000
#define DR_REG_USB_WRAP_BASE                    0x3F439000
#define DR_REG_APB_SARADC_BASE                  0x3F440000
#define DR_REG_ASSIST_DEBUG_BASE                0x3F4CE000
#define DR_REG_DEDICATED_GPIO_BASE              0x3F4CF000
#define DR_REG_INTRUSION_BASE                   0x3F4D0000
#define DR_REG_USB_BASE                         0x60080000

/* The DPORT (SYSTEM) registers at 0x3F4C0000 are also visible in the
 * 0x60000000 peripheral alias window at 0x600C0000
 * (0x60000000 + (0x3F4C0000 - 0x3F400000)). It must not be 0x60000000: that
 * is UART0's alias (REG_UART_AHB_BASE(0)), and putting the DPORT alias there
 * shadowed the whole low peripheral window. */
#define DR_REG_DPORT_ALIAS_BASE                 0x600C0000

#define ESP32S2_UART_COUNT                      2
