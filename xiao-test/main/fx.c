/* LED bar + buzzer on the master ("Geiger counter" feedback), wiring from KB research/2026-12-05-system-polaczen.svg:
 *   LED bar HW-072, 8x WS2812 5050: DIN <- D9 (GPIO8), VCC = +5V step-up, GND common.
 *   Buzzer HW-041 (active, own oscillator, 5 V): I/O <- D0 (GPIO1), VCC = +5V, GND common.
 *
 * Signal = target RSSI on the master (reflector) board, the EMA from duo.c. It grows when the antenna points
 * at the target and when you get closer. Mapped linearly from rmin (0 LEDs, slowest beep) to rmax (8 LEDs, fastest).
 *   - LEDs: number lit = strength, colour green -> red along the bar (blue -> magenta in BLE-only mode),
 *     so the count, not only the colour, carries the information.
 *   - Buzzer: period from 1200 ms (weak) down to 80 ms (strong), beep 30 ms (shorter at the fastest rates).
 *   - No target, or the target not heard by the master for 3 s: LEDs off, buzzer silent.
 * Console: fx [mute] [bri 1-255] [range <rmin> <rmax>] [buz high|low] [test]   (fx alone prints the state)
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "common.h"

#define LED_GPIO   8
#define BUZ_GPIO   1
#define NLED       8
#define TICK_MS    10
#define STALE_MS   3000
#define PER_MAX    1200
#define PER_MIN    80
#define BEEP_MS    30

static rmt_channel_handle_t chan;
static rmt_encoder_handle_t enc;
static volatile bool muted, buz_low, want_test;
static volatile int bri = 24;                   /* 0..255 scale on every colour: keeps current low on the shared +5V */
static volatile float rmin = -90, rmax = -40;
static uint8_t frame[NLED * 3], last_frame[NLED * 3];

static void buz(bool on) { gpio_set_level(BUZ_GPIO, on != buz_low); }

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
    printf("I,%lu,fx test: LEDs 0..8 with beeps\n", (unsigned long)now_ms());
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

static void fx_task(void *arg)
{
    static duo_view_t v;                         /* big (prof + pts): keep off the task stack */
    uint32_t next_beep = 0, beep_off = 0;
    bool on = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        if (want_test) { want_test = false; buz(false); on = false; run_test(); }
        duo_get_view(&v);
        uint32_t t = now_ms();
        bool live = v.has_tgt && !isnan(v.m) && v.m_age < STALE_MS;
        float f = live ? (v.m - rmin) / (rmax - rmin) : 0;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        int lvl = live ? 1 + (int)lroundf(f * (NLED - 1)) : 0;     /* at least 1 LED while the target is heard */
        leds_level(lvl, v.mode == MODE_BLE);                         /* sent only when the frame changes */
        if (on && (int32_t)(t - beep_off) >= 0) { buz(false); on = false; }
        if (!live || muted) { if (on) { buz(false); on = false; } next_beep = t; continue; }
        int per = PER_MAX - (int)((PER_MAX - PER_MIN) * f);
        if ((int32_t)(t - next_beep) >= 0) {
            int len = BEEP_MS < per / 2 ? BEEP_MS : per / 2;
            buz(true);
            on = true;
            beep_off = t + len;
            next_beep = t + per;
        } else if ((int32_t)(next_beep - t) > per) next_beep = t + per;  /* got stronger: don't wait out a long gap */
    }
}

void fx_cmd(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "mute")) muted = !muted;
    else if (argc >= 3 && !strcmp(argv[1], "bri")) { int b = atoi(argv[2]); bri = b < 1 ? 1 : b > 255 ? 255 : b; }
    else if (argc >= 4 && !strcmp(argv[1], "range") && atof(argv[3]) > atof(argv[2])) { rmin = atof(argv[2]); rmax = atof(argv[3]); }
    else if (argc >= 3 && !strcmp(argv[1], "buz")) { buz_low = !strcmp(argv[2], "low"); buz(false); }
    else if (argc >= 2 && !strcmp(argv[1], "test")) want_test = true;
    else if (argc >= 2) { printf("E,fx [mute] [bri 1-255] [range <rmin> <rmax>] [buz high|low] [test]\n"); return; }
    printf("I,%lu,fx muted=%d bri=%d range=%.0f..%.0f buz=active-%s leds=%s\n", (unsigned long)now_ms(), muted, bri,
           rmin, rmax, buz_low ? "low" : "high", chan ? "ok" : "FAIL");
}

void fx_init(void)
{
    gpio_config_t c = {.pin_bit_mask = 1ULL << BUZ_GPIO, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&c);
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
    printf("I,%lu,fx: LED bar D9 (GPIO8) x%d, buzzer D0 (GPIO1) active-high\n", (unsigned long)now_ms(), NLED);
    xTaskCreatePinnedToCore(fx_task, "fx", 3072, NULL, 2, NULL, 1);
}
