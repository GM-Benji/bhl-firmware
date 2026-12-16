/* Button menu on the master (button SW2 on D3, debounced in button.c).
 *   outside the menu: short press = normal <-> BLE-only mode; hold 2 s = open the menu
 *   in the menu: count clicks; 1 s after the last click the count is taken:
 *     1 click  = sound LOUD <-> QUIET (saved)
 *     2 clicks = sky calibration (point the antenna up until the screen says done)
 *     3 clicks = learn: put every device heard now on the ignore list (was: hold 2 s)
 *   hold again = close; no click for 10 s = close. */
#include <stdio.h>
#include <string.h>
#include "common.h"

#define CLICK_GAP_MS  1000
#define MENU_IDLE_MS  10000
#define MSG_MS        3000

static volatile bool menu_open;
static volatile int clicks;
static volatile uint32_t last_ms, open_ms, msg_until;
static char msg1[22], msg2[22];

static void msg(const char *a, const char *b)
{
    strlcpy(msg1, a, sizeof(msg1));
    strlcpy(msg2, b ? b : "", sizeof(msg2));
    msg_until = now_ms() + MSG_MS;
}

void ui_click(void)
{
    if (!menu_open) { duo_button(); return; }
    clicks++;
    last_ms = now_ms();
}

void ui_hold(void)
{
    if (menu_open) { menu_open = false; clicks = 0; msg("MENU CLOSED", NULL); printf("I,%lu,menu closed\n", (unsigned long)now_ms()); return; }
    menu_open = true;
    clicks = 0;
    open_ms = last_ms = now_ms();
    msg_until = 0;
    fx_chirp(1);
    printf("I,%lu,menu open: 1 click sound %s, 2 clicks calibrate, 3 clicks ignore own devices\n", (unsigned long)now_ms(),
           fx_quiet() ? "LOUD" : "QUIET");
}

void ui_tick(uint32_t t)
{
    if (!menu_open) return;
    if (clicks && t - last_ms >= CLICK_GAP_MS) {
        int n = clicks;
        clicks = 0;
        menu_open = false;
        printf("I,%lu,menu: %d click%s\n", (unsigned long)t, n, n > 1 ? "s" : "");
        if (n == 1) { fx_set_quiet(!fx_quiet()); msg(fx_quiet() ? "SOUND: QUIET" : "SOUND: LOUD", NULL); fx_chirp(1); }
        else if (n == 2) { duo_calibrate(); fx_chirp(2); }     /* progress + result come from the duo view */
        else { duo_learn(); fx_chirp(3); }
    } else if (!clicks && t - open_ms >= MENU_IDLE_MS) {
        menu_open = false;
        msg("MENU CLOSED", NULL);
    }
}

void ui_get(ui_view_t *v)
{
    uint32_t t = now_ms();
    v->menu = menu_open;
    v->clicks = clicks;
    v->quiet = fx_quiet();
    v->msg = msg_until && (int32_t)(msg_until - t) > 0;
    if (v->msg) { strlcpy(v->msg1, msg1, sizeof(v->msg1)); strlcpy(v->msg2, msg2, sizeof(v->msg2)); }
}
