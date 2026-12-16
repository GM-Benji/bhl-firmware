/* Button SW2 on D3 (GPIO4) of the master, to GND with a 10k pull-up + 100 nF (KB system-polaczen).
 * Software debounce on top of the RC: sampled every 5 ms, a level counts only after it has been stable for 40 ms.
 * Short press (released within 1.5 s) toggles normal / BLE-only mode.
 * Hold for 2 s: "learn" = every device heard right now goes on the ignore list (our own phones, laptops, router).
 * Do it before the search, away from the rubble, so only the team's own equipment is around. */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "common.h"

#define BTN_GPIO   4
#define SAMPLE_MS  5
#define STABLE_MS  40
#define SHORT_MS   1500
#define LONG_MS    2000

static void button_task(void *arg)
{
    int stable = gpio_get_level(BTN_GPIO), last = stable, same = 0;
    uint32_t down_ms = 0;
    bool long_done = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_MS));
        int l = gpio_get_level(BTN_GPIO);
        uint32_t t = now_ms();
        if (stable == 0 && !long_done && t - down_ms >= LONG_MS) {
            long_done = true;
            printf("I,%lu,button held: learn\n", (unsigned long)t);
            duo_learn();
        }
        if (l != last) { last = l; same = 0; continue; }
        if (same < STABLE_MS / SAMPLE_MS) { same++; continue; }
        if (l != stable) {
            stable = l;
            if (l == 0) { down_ms = t; long_done = false; }
            else if (!long_done && t - down_ms < SHORT_MS) {
                printf("I,%lu,button pressed\n", (unsigned long)t);
                duo_button();
            }
        }
    }
}

void button_init(void)
{
    gpio_config_t c = {.pin_bit_mask = 1ULL << BTN_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&c);
    printf("I,%lu,button: D3 (GPIO4), level now %d (1 = released)\n", (unsigned long)now_ms(), gpio_get_level(BTN_GPIO));
    xTaskCreatePinnedToCore(button_task, "btn", 2560, NULL, 3, NULL, 1);
}
