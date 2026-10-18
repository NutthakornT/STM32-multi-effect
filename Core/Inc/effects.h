#ifndef EFFECTS_H
#define EFFECTS_H

#include <stdint.h>
#include <stdbool.h>

/* ---- Slots: the 4 positions in the chain, left to right ----
 * Audio runs through the slots in this order, like pedals on a board. Any
 * effect can be assigned to any slot, but each effect to one slot at most
 * (they share one set of buffers each, e.g. the 192KB delay line). */
typedef enum {
    SLOT_1 = 0,
    SLOT_2,
    SLOT_3,
    SLOT_4,
    NUM_SLOTS
} slot_t;

/* ---- Effects ---- */
typedef enum {
    FX_DISTORTION = 0,
    FX_CHORUS,
    FX_DELAY,
    FX_REVERB,
    FX_FUZZ,
    FX_OVERDRIVE,
    FX_NOISE_GATE,
    FX_PHASER,
    FX_FLANGER,
    FX_TREMOLO,
    NUM_EFFECTS
} effect_id_t;

/* Room reserved per effect. Each effect's actual parameter count is in
 * effect_defs[] (params.c); the display shows them 3 per page. */
#define MAX_PARAMS 8

/* Parameter index within each effect. Values passed to effects_set_param()
 * are in the units shown here (the same units the display uses). */
enum { DIST_GAIN = 0,      DIST_TONE = 1,       DIST_LEVEL = 2 };    /* dB, Hz, dB  */
enum { CHORUS_RATE = 0,    CHORUS_DEPTH = 1,    CHORUS_MIX = 2 };    /* Hz, ms, %   */
enum { DELAY_TIME = 0,     DELAY_FEEDBACK = 1,  DELAY_MIX = 2 };     /* ms, %, %    */
enum { REVERB_SIZE = 0,    REVERB_DAMPING = 1,  REVERB_MIX = 2 };    /* s, %, %     */
enum { FUZZ_GAIN = 0,      FUZZ_LEVEL = 1 };                         /* dB, dB      */
enum { OD_DRIVE = 0,       OD_LEVEL = 1 };                           /* dB, dB      */
enum { GATE_THRESHOLD = 0, GATE_RELEASE = 1 };                       /* dB, ms      */
enum { PHASER_RATE = 0,    PHASER_DEPTH = 1,    PHASER_FEEDBACK = 2,  PHASER_MIX = 3 };   /* Hz, %, %, % */
enum { FLANGER_RATE = 0,   FLANGER_DEPTH = 1,   FLANGER_FEEDBACK = 2, FLANGER_MIX = 3 };  /* Hz, %, %, % */
enum { TREMOLO_RATE = 0,   TREMOLO_DEPTH = 1 };                      /* Hz, %       */

/* Converts a 12-bit ADC/DAC sample (0-4095, centered at 2048) into a
 * normalized float roughly in the range -1.0 to +1.0, for effect processing.
 * Takes a float so an oversampled average can keep its fractional part. */
float sample_to_float(float sample);

/* Converts a normalized float sample back into a 12-bit value (0-4095),
 * clamping first so an overshoot can't wrap around before it reaches the DAC. */
uint16_t float_to_sample(float sample);

/* Sets which effect is in each slot. Call once before audio starts. */
void effects_init(const effect_id_t assignment[NUM_SLOTS]);

/* Runs the whole chain over a block of samples, in place. Called from the
 * ADC DMA interrupt once per block (main.c). Parameter smoothing and
 * coefficient updates happen once per call, so per-sample work stays cheap. */
void effects_process_block(float *samples, uint32_t count);

/* ---- Control interface (main loop / UI only) ---- */

/* Single 32-bit writes the DSP picks up at its next block and glides
 * toward, so changes never click or "zipper". */
void effects_set_param(effect_id_t effect, uint32_t param, float value);
void effects_set_enabled(slot_t slot, bool enabled);

/* Changes the slot assignment (e.g. one slot, or two slots swapping).
 * Every slot whose effect changes fades to dry, its new effect's buffers are
 * cleared, then it fades back in -- no pops. Blocks for ~15 ms while the
 * fade-out runs, so call it from the main loop only, never an interrupt. */
void effects_assign(const effect_id_t assignment[NUM_SLOTS]);

/* Number of samples so far that hit the input or output limit. The UI
 * compares these against the last value it saw to drive the clip LEDs. */
uint32_t effects_input_clip_count(void);
uint32_t effects_output_clip_count(void);

#endif /* EFFECTS_H */
