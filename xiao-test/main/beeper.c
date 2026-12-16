#include <math.h>
#include "beeper.h"

int beeper_period(float excess, float thr)
{
    float f = (excess - thr) / BEEP_SPAN_DB;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return BEEP_PER_MAX - (int)((BEEP_PER_MAX - BEEP_PER_MIN) * f);
}

bool beeper_step(beeper_t *b, uint32_t t, bool live, float excess, float thr, uint32_t id)
{
    if (!b->started || id != b->id) {           /* target changed: its diff is not comparable yet */
        b->started = true;
        b->id = id;
        b->hold_until = t + BEEP_HOLD_MS;
        b->armed = false;
    }
    if (!live || isnan(excess) || (int32_t)(t - b->hold_until) < 0) b->armed = false;
    else if (excess >= thr) b->armed = true;
    else if (excess < thr - BEEP_HYST_DB) b->armed = false;

    if (b->on && (int32_t)(t - b->off) >= 0) b->on = false;   /* a started beep always finishes, never cut short */
    if (!b->armed) { b->next = t; return b->on; }
    int per = beeper_period(excess, thr);
    if ((int32_t)(t - b->next) >= 0) {
        b->on = true;
        b->off = t + BEEP_LEN_MS;
        b->next = t + per;
    } else if ((int32_t)(b->next - t) > per) b->next = t + per;  /* got stronger: don't wait out a long gap */
    return b->on;
}
