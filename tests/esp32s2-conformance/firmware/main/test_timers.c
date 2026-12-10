/*
 * ESP32-S2 Conformance: Timers (SYSTIMER, TIMG0/1, WDT), Clocks & SW IRQs
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "conformance.h"

#include <inttypes.h>
#include "driver/gptimer.h"
#include "esp_cpu.h"
#include "esp_intr_alloc.h"
#include "esp_private/esp_clk.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/interrupts.h"
#include "soc/rtc.h"
#include "soc/system_reg.h"

static volatile int s_oneshot_fired = 0;
static volatile int s_periodic_count = 0;

static void oneshot_cb(void *arg)
{
    (void)arg;
    s_oneshot_fired++;
}

static void periodic_cb(void *arg)
{
    (void)arg;
    s_periodic_count++;
}

static volatile int s_gptimer_alarm_count = 0;

static bool IRAM_ATTR gptimer_alarm_cb(gptimer_handle_t timer,
                                       const gptimer_alarm_event_data_t *edata,
                                       void *user_ctx)
{
    (void)timer;
    (void)edata;
    (void)user_ctx;
    s_gptimer_alarm_count++;
    return false;
}

typedef struct {
    int idx;
    uint32_t reg;
    volatile int fired;
} sw_irq_ctx_t;

static void IRAM_ATTR sw_irq_handler(void *arg)
{
    sw_irq_ctx_t *ctx = (sw_irq_ctx_t *)arg;
    REG_WRITE(ctx->reg, 0);
    ctx->fired++;
}

static bool test_systimer_and_freertos(void)
{
    const char *S = "timers";
    int64_t t0 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(50));
    int64_t t1 = esp_timer_get_time();
    int64_t dt = t1 - t0;
    CONF_CHECK(dt >= 30000 && dt < 2000000, S,
               "esp_timer_get_time delta out of range: %" PRId64 " us", dt);

    s_oneshot_fired = 0;
    esp_timer_handle_t oneshot = NULL;
    esp_timer_create_args_t oneshot_args = {
        .callback = oneshot_cb,
        .name = "conf_oneshot",
    };
    CONF_CHECK(esp_timer_create(&oneshot_args, &oneshot) == ESP_OK, S,
               "esp_timer_create oneshot failed");
    CONF_CHECK(esp_timer_start_once(oneshot, 15000) == ESP_OK, S,
               "esp_timer_start_once failed");
    vTaskDelay(pdMS_TO_TICKS(60));
    CONF_CHECK(s_oneshot_fired == 1, S,
               "oneshot fired %d times (expected 1)", s_oneshot_fired);
    esp_timer_delete(oneshot);

    s_periodic_count = 0;
    esp_timer_handle_t periodic = NULL;
    esp_timer_create_args_t periodic_args = {
        .callback = periodic_cb,
        .name = "conf_periodic",
    };
    CONF_CHECK(esp_timer_create(&periodic_args, &periodic) == ESP_OK, S,
               "esp_timer_create periodic failed");
    CONF_CHECK(esp_timer_start_periodic(periodic, 10000) == ESP_OK, S,
               "esp_timer_start_periodic failed");
    vTaskDelay(pdMS_TO_TICKS(80));
    esp_timer_stop(periodic);
    esp_timer_delete(periodic);
    CONF_CHECK(s_periodic_count >= 3, S,
               "periodic fired only %d times (expected >= 3)", s_periodic_count);

    return true;
}

static bool test_timg_and_wdt(void)
{
    const char *S = "timers";

    /* Verify slow-clock calibration performed via TIMG during boot. */
    uint32_t slow_cal = esp_clk_slowclk_cal_get();
    CONF_CHECK(slow_cal != 0, S, "esp_clk_slowclk_cal_get returned 0");

    /* Exercise Task WDT (backed by TIMG0 MWDT). */
    esp_err_t wdt_err = esp_task_wdt_add(NULL);
    CONF_CHECK(wdt_err == ESP_OK || wdt_err == ESP_ERR_INVALID_STATE, S,
               "esp_task_wdt_add failed: %d", wdt_err);
    CONF_CHECK(esp_task_wdt_reset() == ESP_OK, S, "esp_task_wdt_reset failed");
    esp_task_wdt_delete(NULL);

    /* Exercise TIMG0/TIMG1 via official gptimer driver (counter + alarm ISR). */
    s_gptimer_alarm_count = 0;
    gptimer_handle_t gpt = NULL;
    gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000, /* 1 MHz = 1 us per tick */
    };
    CONF_CHECK(gptimer_new_timer(&cfg, &gpt) == ESP_OK, S,
               "gptimer_new_timer failed");
    gptimer_event_callbacks_t cbs = {
        .on_alarm = gptimer_alarm_cb,
    };
    CONF_CHECK(gptimer_register_event_callbacks(gpt, &cbs, NULL) == ESP_OK, S,
               "gptimer_register_event_callbacks failed");
    gptimer_alarm_config_t alarm_cfg = {
        .alarm_count = 10000, /* 10 ms */
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    CONF_CHECK(gptimer_set_alarm_action(gpt, &alarm_cfg) == ESP_OK, S,
               "gptimer_set_alarm_action failed");
    CONF_CHECK(gptimer_enable(gpt) == ESP_OK, S, "gptimer_enable failed");
    CONF_CHECK(gptimer_start(gpt) == ESP_OK, S, "gptimer_start failed");

    uint64_t cnt0 = 0, cnt1 = 0;
    CONF_CHECK(gptimer_get_raw_count(gpt, &cnt0) == ESP_OK, S,
               "gptimer_get_raw_count(0) failed");
    vTaskDelay(pdMS_TO_TICKS(50));
    CONF_CHECK(gptimer_get_raw_count(gpt, &cnt1) == ESP_OK, S,
               "gptimer_get_raw_count(1) failed");

    gptimer_stop(gpt);
    gptimer_disable(gpt);
    gptimer_del_timer(gpt);

    CONF_CHECK(s_gptimer_alarm_count >= 2, S,
               "gptimer alarm fired only %d times (cnt0=%" PRIu64 " cnt1=%" PRIu64 ")",
               s_gptimer_alarm_count, cnt0, cnt1);
    return true;
}

static bool test_from_cpu_sw_irqs(void)
{
    const char *S = "timers";
    /*
     * FROM_CPU_INTR0 is owned by FreeRTOS for taskYIELD(); verify it via
     * taskYIELD(), and directly allocate & trigger FROM_CPU_INTR1..3.
     */
    taskYIELD();

    const int sources[3] = {
        ETS_FROM_CPU_INTR1_SOURCE,
        ETS_FROM_CPU_INTR2_SOURCE,
        ETS_FROM_CPU_INTR3_SOURCE,
    };
    const uint32_t regs[3] = {
        DPORT_CPU_INTR_FROM_CPU_1_REG,
        DPORT_CPU_INTR_FROM_CPU_2_REG,
        DPORT_CPU_INTR_FROM_CPU_3_REG,
    };

    for (int i = 0; i < 3; i++) {
        sw_irq_ctx_t ctx = { .idx = i + 1, .reg = regs[i], .fired = 0 };
        intr_handle_t handle = NULL;
        esp_err_t err = esp_intr_alloc(sources[i], ESP_INTR_FLAG_IRAM,
                                       sw_irq_handler, &ctx, &handle);
        CONF_CHECK(err == ESP_OK, S,
                   "esp_intr_alloc FROM_CPU_%d failed: %d", i + 1, err);

        REG_WRITE(regs[i], BIT(0));
        for (int wait = 0; wait < 100 && ctx.fired == 0; wait++) {
            esp_rom_delay_us(100);
        }
        esp_intr_free(handle);
        CONF_CHECK(ctx.fired == 1, S,
                   "FROM_CPU_%d fired %d times (expected 1)", i + 1, ctx.fired);
    }
    return true;
}

static bool test_cpu_clock_scaling(void)
{
    const char *S = "timers";
    rtc_cpu_freq_config_t orig_cfg;
    rtc_clk_cpu_freq_get_config(&orig_cfg);
    CONF_CHECK(orig_cfg.freq_mhz == 160 || orig_cfg.freq_mhz == 240 ||
               orig_cfg.freq_mhz == 80, S,
               "unexpected initial CPU freq: %" PRIu32 " MHz", orig_cfg.freq_mhz);

    const uint32_t freqs[] = { 80, 160, 240 };
    for (size_t i = 0; i < sizeof(freqs) / sizeof(freqs[0]); i++) {
        rtc_cpu_freq_config_t cfg;
        CONF_CHECK(rtc_clk_cpu_freq_mhz_to_config(freqs[i], &cfg), S,
                   "rtc_clk_cpu_freq_mhz_to_config(%" PRIu32 ") failed", freqs[i]);
        rtc_clk_cpu_freq_set_config_fast(&cfg);

        rtc_cpu_freq_config_t readback;
        rtc_clk_cpu_freq_get_config(&readback);
        CONF_CHECK(readback.freq_mhz == freqs[i], S,
                   "CPU freq readback %" PRIu32 " != %" PRIu32,
                   readback.freq_mhz, freqs[i]);

        /* Verify CCOUNT advances while running at the scaled frequency. */
        uint32_t c0 = esp_cpu_get_cycle_count();
        esp_rom_delay_us(500);
        uint32_t c1 = esp_cpu_get_cycle_count();
        uint32_t dc = c1 - c0;
        CONF_CHECK(dc >= freqs[i] * 250, S,
                   "CCOUNT delta %" PRIu32 " too small at %" PRIu32 " MHz",
                   dc, freqs[i]);
    }

    rtc_clk_cpu_freq_set_config_fast(&orig_cfg);
    return true;
}

bool test_timers_clocks(void)
{
    if (!test_systimer_and_freertos()) {
        return false;
    }
    if (!test_timg_and_wdt()) {
        return false;
    }
    if (!test_from_cpu_sw_irqs()) {
        return false;
    }
    if (!test_cpu_clock_scaling()) {
        return false;
    }
    return true;
}
