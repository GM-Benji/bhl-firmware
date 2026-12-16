/* LED bar + buzzer on the master ("Geiger counter" feedback), wiring from KB research/2026-12-05-system-polaczen.svg:
 *   LED bar HW-072, 8x WS2812 5050: DIN <- D9 (GPIO8), VCC = +5V step-up, GND common.
 *   Buzzer HW-041 (active, own oscillator, 5 V): I/O <- D0 (GPIO1), VCC = +5V, GND common.
 *
 * LEDs: target RSSI on the master (reflector) board, rmin..rmax -> 1..8 LEDs (green -> red, BLE-only blue -> magenta).
 * Buzzer (beeper.c): the target's diff above the sky reference (duo cal). Silent below the threshold (duo thr,
 * set by the calibration), from there 1 beep/s up to ~8/s at threshold + 10 dB. The old version beeped on the
 * absolute RSSI of whatever device was the target, so it always beeped and raced when the target switched.
 * Volume: loud = pin fully on; quiet = PWM at `quiet` % duty (default 30) - an active buzzer has no volume input,
 * chopping its supply is the usual trick and how loud 30 % sounds depends on the module (tune: fx quiet, fx pwm).
 * Console: fx [mute] [loud|quiet] [quiet <1-100>] [pwm <Hz>] [bri 1-255] [range <rmin> <rmax>] [buz high|low]
 *          [log 0|1] [test]
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "driver/ledc.h"
#include "nvs.h"
#include "common.h"
#include "beeper.h"

#define LED_GPIO   8
#define BUZ_GPIO   1
#define NLED       8
#define TICK_MS    10
#define STALE_MS   3000                         /* LEDs: target RSSI older than this = off */
#define DIFF_STALE 6000                         /* buzzer: target diff older than this = silent. Was 2500: with hopping a
                                                   Wi-Fi diff is often 2-4 s old, so "+8" on the screen gave no beep */
#define LEDC_RES   LEDC_TIMER_10_BIT

static rmt_channel_handle_t chan;
static rmt_encoder_handle_t enc;
static volatile bool muted, buz_low, want_test, quiet, want_pwm;
static volatile int fx_log, quiet_pct = 30, pwm_hz = 5000;
static volatile int bri = 24;                   /* 0..255 scale on every colour: keeps current low on the shared +5V */
static volatile float rmin = -90, rmax = -40;
static uint8_t frame[NLED * 3], last_frame[NLED * 3];
static bool ledc_ok;

static void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open("xt", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "quiet", quiet);
    nvs_commit(h);
    nvs_close(h);
}

static void settings_load(void)
{
    nvs_handle_t h;
    uint8_t q;
    if (nvs_open("xt", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "quiet", &q) == ESP_OK) quiet = q;
    nvs_close(h);
}

static void pwm_setup(void)
{
    ledc_timer_config_t tc = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_RES, .timer_num = LEDC_TIMER_0,
                              .freq_hz = pwm_hz, .clk_cfg = LEDC_AUTO_CLK};
    ledc_channel_config_t cc = {.gpio_num = BUZ_GPIO, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
                                .timer_sel = LEDC_TIMER_0, .duty = 0, .flags.output_invert = buz_low};
    ledc_ok = ledc_timer_config(&tc) == ESP_OK && ledc_channel_config(&cc) == ESP_OK;
    if (!ledc_ok) printf("E,fx: buzzer PWM init failed (%d Hz)\n", pwm_hz);
}

static void buz(bool on)
{
    if (!ledc_ok) return;
    int full = (1 << LEDC_RES) - 1;
    int duty = !on ? 0 : quiet ? full * quiet_pct / 100 : full;
    if (on && !quiet) duty = full + 1;          /* 100 %: pin stays on, no chopping */
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static void leds_show(void)
{
    if (!chan) return;
    if (!memcmp(frame, last_frame, sizeof(frame))) return;
    rmt_transmit_config_t tc = {.loop_count = 0};
    if (rmt_transmit(chan, enc, frame, sizeof(frame), &tc) == ESP_OK) {
        rmt_tx_wait_all_done(chan, 20);
        memcpy(last_frame, frame, sizeof(frame));
    }
}

/* lvl 0..NLED lit; f = position along the bar 0..1 for the colour */
static void leds_level(int lvl, bool ble)
{
    memset(frame, 0, sizeof(frame));
    for (int i = 0; i < lvl && i < NLED; i++) {
        float f = (float)i / (NLED - 1);
        int r, g, b;
        if (ble) { r = 255 * f; g = 0; b = 255; }                  /* blue -> magenta */
        else { r = f < 0.5f ? 510 * f : 255; g = f < 0.5f ? 255 : 510 * (1 - f); b = 0; }  /* green -> yellow -> red */
        frame[i * 3 + 0] = g * bri / 255;                            /* WS2812 order: G R B */
        frame[i * 3 + 1] = r * bri / 255;
        frame[i * 3 + 2] = b * bri / 255;
    }
    leds_show();
}

static void run_test(void)
{
    printf("I,%lu,fx test: LEDs 0..8 with beeps (%s)\n", (unsigned long)now_ms(), quiet ? "quiet" : "loud");
    for (int l = 0; l <= NLED; l++) {
        leds_level(l, false);
        if (!muted) buz(true);
        vTaskDelay(pdMS_TO_TICKS(60));
        buz(false);
        vTaskDelay(pdMS_TO_TICKS(240));
    }
    for (int l = NLED; l >= 0; l--) { leds_level(l, true); vTaskDelay(pdMS_TO_TICKS(120)); }
    printf("I,%lu,fx test done\n", (unsigned long)now_ms());
}

/* short confirmation chirps for the menu (blocking, called from the fx task) */
static volatile int want_chirp;
void fx_chirp(int n) { want_chirp = n; }

static void fx_task(void *arg)
{
    static duo_view_t v;                         /* big (prof + pts): keep off the task stack */
    static beeper_t bp;
    bool was = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        if (want_pwm) { want_pwm = false; buz(false); pwm_setup(); }
        if (want_test) { want_test = false; buz(false); run_test(); was = false; }
        if (want_chirp) {
            int n = want_chirp;
            want_chirp = 0;
            for (int i = 0; i < n; i++) { buz(true); vTaskDelay(pdMS_TO_TICKS(40)); buz(false); vTaskDelay(pdMS_TO_TICKS(90)); }
            was = false;
        }
        duo_get_view(&v);
        uint32_t t = now_ms();
        bool live_m = v.has_tgt && !isnan(v.m) && v.m_age < STALE_MS;
        float f = live_m ? (v.m - rmin) / (rmax - rmin) : 0;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        leds_level(live_m ? 1 + (int)lroundf(f * (NLED - 1)) : 0, v.mode == MODE_BLE);   /* sent only on change */

        bool live_d = v.has_tgt && !isnan(v.diff) && v.d_age < DIFF_STALE && v.cal_state != 1;
        bool on = beeper_step(&bp, t, live_d, v.diff, v.thr, v.tgt_id) && !muted;
        if (on != was) {
            buz(on);
            if (on && fx_log)
                printf("F,%lu,%s,%+.1f,%.1f,%d\n", (unsigned long)t, v.tgt_name, v.diff, v.thr, beeper_period(v.diff, v.thr));
            was = on;
        }
    }
}

bool fx_quiet(void) { return quiet; }

void fx_set_quiet(bool q)
{
    quiet = q;
    settings_save();
    printf("I,%lu,fx: sound %s\n", (unsigned long)now_ms(), q ? "QUIET" : "LOUD");
}

void fx_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "mute")) muted = !muted;
    else if (argc >= 2 && !strcmp(argv[1], "loud")) fx_set_quiet(false);
    else if (argc == 2 && !strcmp(argv[1], "quiet")) fx_set_quiet(true);
    else if (argc >= 3 && !strcmp(argv[1], "quiet")) { int q = atoi(argv[2]); quiet_pct = q < 1 ? 1 : q > 100 ? 100 : q; }
    else if (argc >= 3 && !strcmp(argv[1], "pwm")) { int h = atoi(argv[2]); pwm_hz = h < 100 ? 100 : h > 40000 ? 40000 : h; want_pwm = true; }
    else if (argc >= 3 && !strcmp(argv[1], "bri")) { int b = atoi(argv[2]); bri = b < 1 ? 1 : b > 255 ? 255 : b; }
    else if (argc >= 4 && !strcmp(argv[1], "range") && atof(argv[3]) > atof(argv[2])) { rmin = atof(argv[2]); rmax = atof(argv[3]); }
    else if (argc >= 3 && !strcmp(argv[1], "buz")) { buz_low = !strcmp(argv[2], "low"); want_pwm = true; }
    else if (argc >= 3 && !strcmp(argv[1], "log")) fx_log = atoi(argv[2]);
    else if (argc >= 2 && !strcmp(argv[1], "test")) want_test = true;
    else if (argc >= 2) {
        printf("E,fx [mute] [loud|quiet] [quiet <1-100>] [pwm <Hz>] [bri 1-255] [range <rmin> <rmax>] [buz high|low] [log 0|1] [test]\n");
        return;
    }
    printf("I,%lu,fx muted=%d sound=%s quiet=%d%% pwm=%dHz bri=%d range=%.0f..%.0f buz=active-%s log=%d leds=%s\n",
           (unsigned long)now_ms(), muted, quiet ? "quiet" : "loud", quiet_pct, pwm_hz, bri, rmin, rmax,
           buz_low ? "low" : "high", fx_log, chan ? "ok" : "FAIL");
}

void fx_init(void)
{
    settings_load();
    pwm_setup();
    buz(false);
    rmt_tx_channel_config_t tx = {
        .gpio_num = LED_GPIO, .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10000000,
        .mem_block_symbols = 256, .trans_queue_depth = 2, .flags.with_dma = true,   /* DMA: no gaps when Wi-Fi IRQs hit */
    };
    rmt_bytes_encoder_config_t bc = {                /* WS2812: 0 = 0.3/0.9 us, 1 = 0.9/0.3 us at 10 MHz */
        .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
        .flags.msb_first = 1,
    };
    esp_err_t e = rmt_new_tx_channel(&tx, &chan);
    if (e == ESP_OK) e = rmt_new_bytes_encoder(&bc, &enc);
    if (e == ESP_OK) e = rmt_enable(chan);
    if (e != ESP_OK) { printf("E,fx: LED RMT init failed: %s\n", esp_err_to_name(e)); chan = NULL; }
    memset(last_frame, 0xff, sizeof(last_frame));     /* force the first (all off) frame out */
    leds_level(0, false);
    printf("I,%lu,fx: LED bar D9 (GPIO8) x%d, buzzer D0 (GPIO1) active-high, sound %s\n", (unsigned long)now_ms(), NLED,
           quiet ? "quiet" : "loud");
    xTaskCreatePinnedToCore(fx_task, "fx", 3072, NULL, 2, NULL, 1);
}
