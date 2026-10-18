#include "params.h"
#include <math.h>

/* Ranges for the four original slot effects come from the display design
 * document; the others follow the same style. Defaults are close to the
 * hardcoded values the effects used before the UI existed. */
const effect_def_t effect_defs[NUM_EFFECTS] = {
    [FX_DISTORTION] = { "DISTORTION", 3, {
        { "GAIN",      "dB",   0.0f,   40.0f, CURVE_LINEAR,      75 },   /* 30 dB     */
        { "TONE",      "Hz", 500.0f, 8000.0f, CURVE_EXPONENTIAL, 50 },   /* 2 kHz     */
        { "LEVEL",     "dB", -20.0f,    6.0f, CURVE_LINEAR,      54 },   /* -6 dB     */
    }},
    [FX_CHORUS] = { "CHORUS", 3, {
        { "RATE",      "Hz",   0.3f,    8.0f, CURVE_EXPONENTIAL, 30 },   /* 0.8 Hz    */
        { "DEPTH",     "ms",   0.1f,    5.0f, CURVE_LINEAR,      69 },   /* 3.5 ms    */
        { "MIX",       "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
    }},
    [FX_DELAY] = { "DELAY", 3, {
        { "TIME",      "ms",  10.0f, 2000.0f, CURVE_EXPONENTIAL, 64 },   /* ~300 ms   */
        { "FEEDBACK",  "%",    0.0f,   95.0f, CURVE_LINEAR,      37 },   /* 35%       */
        { "MIX",       "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
    }},
    [FX_REVERB] = { "REVERB", 3, {
        { "SIZE",      "s",    0.2f,   10.0f, CURVE_EXPONENTIAL, 59 },   /* 2 s decay */
        { "DAMPING",   "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
        { "MIX",       "%",    0.0f,  100.0f, CURVE_LINEAR,      30 },
    }},
    [FX_FUZZ] = { "FUZZ", 2, {
        { "GAIN",      "dB",  20.0f,   50.0f, CURVE_LINEAR,      60 },   /* 38 dB     */
        { "LEVEL",     "dB", -20.0f,    6.0f, CURVE_LINEAR,      54 },   /* -6 dB     */
    }},
    [FX_OVERDRIVE] = { "OVERDRIVE", 2, {
        { "DRIVE",     "dB",   0.0f,   24.0f, CURVE_LINEAR,      50 },   /* 12 dB     */
        { "LEVEL",     "dB", -20.0f,    6.0f, CURVE_LINEAR,      77 },   /* 0 dB      */
    }},
    [FX_NOISE_GATE] = { "NOISE GATE", 2, {
        { "THRESHOLD", "dB", -70.0f,  -20.0f, CURVE_LINEAR,      80 },   /* -30 dB    */
        { "RELEASE",   "ms",  10.0f,  500.0f, CURVE_EXPONENTIAL, 59 },   /* 100 ms    */
    }},
    [FX_PHASER] = { "PHASER", 4, {
        { "RATE",      "Hz",  0.05f,    5.0f, CURVE_EXPONENTIAL, 50 },   /* 0.5 Hz    */
        { "DEPTH",     "%",    0.0f,  100.0f, CURVE_LINEAR,     100 },
        { "FEEDBACK",  "%",    0.0f,   90.0f, CURVE_LINEAR,      56 },   /* 50%       */
        { "MIX",       "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
    }},
    [FX_FLANGER] = { "FLANGER", 4, {
        { "RATE",      "Hz",  0.05f,    2.0f, CURVE_EXPONENTIAL, 44 },   /* 0.25 Hz   */
        { "DEPTH",     "%",    0.0f,  100.0f, CURVE_LINEAR,      80 },
        { "FEEDBACK",  "%",  -90.0f,   90.0f, CURVE_LINEAR,      83 },   /* +60%      */
        { "MIX",       "%",    0.0f,  100.0f, CURVE_LINEAR,      50 },
    }},
    [FX_TREMOLO] = { "TREMOLO", 2, {
        { "RATE",      "Hz",   1.0f,   15.0f, CURVE_EXPONENTIAL, 59 },   /* 5 Hz      */
        { "DEPTH",     "%",    0.0f,  100.0f, CURVE_LINEAR,      60 },
    }},
};

/* Starting layout: the original four, all on. (On/off and the layout will
 * be restored from flash once settings storage exists, Phase 5.) */
static const effect_id_t default_slots[NUM_SLOTS] = {
    FX_DISTORTION, FX_CHORUS, FX_DELAY, FX_REVERB
};

static uint8_t steps[NUM_EFFECTS][MAX_PARAMS];
static effect_id_t slots[NUM_SLOTS];
static bool enabled[NUM_SLOTS];

float params_step_to_value(effect_id_t effect, uint32_t param, uint8_t step)
{
    const param_def_t *d = &effect_defs[effect].param[param];
    float t = (float)step / PARAM_STEPS;

    if (d->curve == CURVE_EXPONENTIAL) {
        return d->min * powf(d->max / d->min, t);
    }
    return d->min + t * (d->max - d->min);
}

uint8_t params_get_step(effect_id_t effect, uint32_t param)
{
    return steps[effect][param];
}

bool params_set_step(effect_id_t effect, uint32_t param, int32_t step)
{
    if (step < 0) step = 0;
    if (step > PARAM_STEPS) step = PARAM_STEPS;
    if ((uint8_t)step == steps[effect][param]) {
        return false;
    }
    steps[effect][param] = (uint8_t)step;
    effects_set_param(effect, param, params_step_to_value(effect, param, (uint8_t)step));
    return true;
}

effect_id_t params_slot_effect(slot_t slot)
{
    return slots[slot];
}

slot_t params_effect_slot(effect_id_t effect)
{
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        if (slots[s] == effect) return (slot_t)s;
    }
    return NUM_SLOTS;
}

void params_assign(slot_t slot, effect_id_t effect)
{
    slot_t other = params_effect_slot(effect);
    if (other == slot) return;

    /* Already in another slot: swap, so every effect stays in at most one
     * slot (each has only one set of buffers) */
    if (other != NUM_SLOTS) {
        slots[other] = slots[slot];
    }
    slots[slot] = effect;
    effects_assign(slots);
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
    for (uint32_t e = 0; e < NUM_EFFECTS; e++) {
        for (uint32_t p = 0; p < effect_defs[e].param_count; p++) {
            steps[e][p] = effect_defs[e].param[p].default_step;
            effects_set_param((effect_id_t)e, p,
                              params_step_to_value((effect_id_t)e, p, steps[e][p]));
        }
    }
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        slots[s] = default_slots[s];
        params_set_enabled((slot_t)s, true);
    }
    effects_init(slots);
}
