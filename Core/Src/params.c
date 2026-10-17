#include "params.h"
#include <math.h>

/* Ranges from the display design document. Defaults are close to the
 * hardcoded values the effects used before the UI existed. */
const slot_def_t slot_defs[NUM_SLOTS] = {
    [SLOT_DISTORTION] = { "DISTORT", false, {
        { "GAIN",     "dB",   0.0f,   40.0f, CURVE_LINEAR,      75 },   /* 30 dB      */
        { "TONE",     "Hz", 500.0f, 8000.0f, CURVE_EXPONENTIAL, 50 },   /* 2 kHz      */
        { "LEVEL",    "dB", -20.0f,    6.0f, CURVE_LINEAR,      54 },   /* -6 dB      */
    }},
    [SLOT_CHORUS] = { "CHORUS", false, {
        { "RATE",     "Hz",   0.3f,    8.0f, CURVE_EXPONENTIAL, 30 },   /* 0.8 Hz     */
        { "DEPTH",    "ms",   0.1f,    5.0f, CURVE_LINEAR,      69 },   /* 3.5 ms     */
        { "MIX",      "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
    }},
    [SLOT_DELAY] = { "DELAY", false, {
        { "TIME",     "ms",  10.0f, 2000.0f, CURVE_EXPONENTIAL, 64 },   /* ~300 ms    */
        { "FEEDBACK", "%",    0.0f,   95.0f, CURVE_LINEAR,      37 },   /* 35%        */
        { "MIX",      "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
    }},
    [SLOT_REVERB] = { "REVERB", true, {
        { "SIZE",     "s",    0.2f,   10.0f, CURVE_EXPONENTIAL, 59 },   /* 2 s decay  */
        { "DAMPING",  "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
        { "MIX",      "%",    0.0f,  100.0f, CURVE_LINEAR,      30 },
    }},
};

static uint8_t steps[NUM_SLOTS][PARAMS_PER_SLOT];
static bool enabled[NUM_SLOTS];

float params_step_to_value(slot_t slot, uint32_t param, uint8_t step)
{
    const param_def_t *d = &slot_defs[slot].param[param];
    float t = (float)step / PARAM_STEPS;

    if (d->curve == CURVE_EXPONENTIAL) {
        return d->min * powf(d->max / d->min, t);
    }
    return d->min + t * (d->max - d->min);
}

uint8_t params_get_step(slot_t slot, uint32_t param)
{
    return steps[slot][param];
}

bool params_set_step(slot_t slot, uint32_t param, int32_t step)
{
    if (step < 0) step = 0;
    if (step > PARAM_STEPS) step = PARAM_STEPS;
    if ((uint8_t)step == steps[slot][param]) {
        return false;
    }
    steps[slot][param] = (uint8_t)step;
    effects_set_param(slot, param, params_step_to_value(slot, param, (uint8_t)step));
    return true;
}

bool params_get_enabled(slot_t slot)
{
    return enabled[slot];
}

void params_set_enabled(slot_t slot, bool on)
{
    enabled[slot] = on;
    effects_set_enabled(slot, on);
}

void params_init(void)
{
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        for (uint32_t p = 0; p < PARAMS_PER_SLOT; p++) {
            steps[s][p] = slot_defs[s].param[p].default_step;
            effects_set_param((slot_t)s, p, params_step_to_value((slot_t)s, p, steps[s][p]));
        }
        params_set_enabled((slot_t)s, slot_defs[s].default_enabled);
    }
}
