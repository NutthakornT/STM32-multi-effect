#ifndef PARAMS_H
#define PARAMS_H

#include <stdint.h>
#include <stdbool.h>
#include "effects.h"

/* Every parameter is stored as a step 0..PARAM_STEPS (what the encoder moves
 * and what gets saved). This module converts steps into real units for the
 * DSP, and holds each parameter's range, curve and default. */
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
    const char *name;         /* e.g. "DISTORT" */
    bool default_enabled;
    param_def_t param[PARAMS_PER_SLOT];
} slot_def_t;

extern const slot_def_t slot_defs[NUM_SLOTS];

/* Loads every default and sends it to the DSP. Call once before audio starts. */
void params_init(void);

/* Step <-> value */
float params_step_to_value(slot_t slot, uint32_t param, uint8_t step);
uint8_t params_get_step(slot_t slot, uint32_t param);

/* Sets a step (clamped to 0..PARAM_STEPS) and sends the new value to the
 * DSP. Returns true if the step actually changed (so the UI knows to redraw). */
bool params_set_step(slot_t slot, uint32_t param, int32_t step);

bool params_get_enabled(slot_t slot);
void params_set_enabled(slot_t slot, bool enabled);

#endif /* PARAMS_H */
