/* Buzzer timing, no hardware: fx.c calls beeper_step() every 10 ms; the host simulation runs the same code. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint32_t id, hold_until, next, off;
    bool armed, on, started;
} beeper_t;

#define BEEP_HOLD_MS  500    /* new target: stay quiet until its diff has settled */
#define BEEP_HYST_DB  1.5f   /* stops below thr - hyst */
#define BEEP_SPAN_DB  10.0f  /* thr .. thr + span maps slowest .. fastest */
#define BEEP_PER_MAX  1000
#define BEEP_PER_MIN  120
#define BEEP_LEN_MS   30

/* live: the target's diff is fresh; excess: diff above the sky reference (dB); id: target identity.
 * Returns whether the buzzer should sound now. */
bool beeper_step(beeper_t *b, uint32_t t, bool live, float excess, float thr, uint32_t id);
int beeper_period(float excess, float thr);
