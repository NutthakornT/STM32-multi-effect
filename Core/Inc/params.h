#ifndef PARAMS_H
#define PARAMS_H

#include <stdint.h>
#include <stdbool.h>
#include "effects.h"

/* Every parameter is stored as a step 0..PARAM_STEPS (what the encoder moves
 * and what gets saved). This module converts steps into real units for the
 * DSP, holds each effect's parameter table, and tracks which effect is in
 * which slot. Each effect keeps its own settings, so they follow it when it
 * moves to another slot. */
#define PARAM_STEPS 100

typedef enum {
    CURVE_LINEAR,       /* equal steps in real units (dB, %, ms) */
    CURVE_EXPONENTIAL   /* equal *ratios* per step -- for Hz and time values,
                           so the low end gets as much knob travel as the top */
} param_curve_t;

typedef struct {
    const char *label;        /* shown on the display, e.g. "GAIN" */
    const char *unit;         /* e.g. "dB", "Hz", "ms", "%", "s" */
    float min;
    float max;
    param_curve_t curve;
    uint8_t default_step;
} param_def_t;

typedef struct {
    const char *name;         /* e.g. "DISTORTION" (max 12 characters) */
    uint8_t param_count;      /* 1..MAX_PARAMS; the display pages through
                                 them 3 at a time */
    param_def_t param[MAX_PARAMS];
} effect_def_t;

extern const effect_def_t effect_defs[NUM_EFFECTS];

/* Loads the defaults (settings and slot assignment) and sends them to the
 * DSP. Call once before audio starts. */
void params_init(void);

/* ---- Parameters (per effect) ---- */
float params_step_to_value(effect_id_t effect, uint32_t param, uint8_t step);
uint8_t params_get_step(effect_id_t effect, uint32_t param);

/* Sets a step (clamped to 0..PARAM_STEPS) and sends the new value to the
 * DSP. Returns true if the step actually changed (so the UI knows to redraw). */
bool params_set_step(effect_id_t effect, uint32_t param, int32_t step);

/* ---- Slots ---- */
effect_id_t params_slot_effect(slot_t slot);

/* Slot holding `effect`, or NUM_SLOTS if it isn't in any slot */
slot_t params_effect_slot(effect_id_t effect);

/* Puts `effect` in `slot`. If it's already in another slot, the two slots
 * swap effects. Main loop only (blocks ~15 ms for the crossfade). */
void params_assign(slot_t slot, effect_id_t effect);

bool params_get_enabled(slot_t slot);
void params_set_enabled(slot_t slot, bool enabled);

#endif /* PARAMS_H */
