#ifndef EFFECTS_H
#define EFFECTS_H

#include <stdint.h>
#include <stdbool.h>

/* ---- Slots: the 4 user-controlled effects, in chain order ---- */
typedef enum {
    SLOT_DISTORTION = 0,
    SLOT_CHORUS,
    SLOT_DELAY,
    SLOT_REVERB,
    NUM_SLOTS
} slot_t;

#define PARAMS_PER_SLOT 3

/* Parameter index within each slot. Values passed to effects_set_param()
 * are in the units shown here (the same units the display uses). */
enum { DIST_GAIN = 0,    DIST_TONE = 1,       DIST_LEVEL = 2 };    /* dB, Hz, dB  */
enum { CHORUS_RATE = 0,  CHORUS_DEPTH = 1,    CHORUS_MIX = 2 };    /* Hz, ms, %   */
enum { DELAY_TIME = 0,   DELAY_FEEDBACK = 1,  DELAY_MIX = 2 };     /* ms, %, %    */
enum { REVERB_SIZE = 0,  REVERB_DAMPING = 1,  REVERB_MIX = 2 };    /* s, %, %     */

/* Converts a 12-bit ADC/DAC sample (0-4095, centered at 2048) into a
 * normalized float roughly in the range -1.0 to +1.0, for effect processing.
 * Takes a float so an oversampled average can keep its fractional part. */
float sample_to_float(float sample);

/* Converts a normalized float sample back into a 12-bit value (0-4095),
 * clamping first so an overshoot can't wrap around before it reaches the DAC. */
uint16_t float_to_sample(float sample);

/* Runs the whole effect chain over a block of samples, in place.
 * Called from the ADC DMA interrupt once per block (main.c). Parameter
 * smoothing and coefficient updates happen once per call, so the per-sample
 * work stays cheap. */
void effects_process_block(float *samples, uint32_t count);

/* ---- Control interface (called from the UI / main loop) ----
 * Safe to call at any time: each call is a single 32-bit write that the DSP
 * picks up at the start of its next block and glides toward, so changes
 * never click or "zipper". */
void effects_set_param(slot_t slot, uint32_t param, float value);
void effects_set_enabled(slot_t slot, bool enabled);

/* Number of samples so far that hit the input or output limit. The UI
 * compares these against the last value it saw to drive the clip LEDs. */
uint32_t effects_input_clip_count(void);
uint32_t effects_output_clip_count(void);

/* ---- Extra effects ----
 * Not part of the 4-slot UI. They stay in the chain (in pedalboard order)
 * behind hardcoded *_enabled flags at the top of effects.c, all off. */

/* Fuzz: extreme gain into an asymmetric clipper, giving a buzzy, near-square
 * wave like a vintage transistor fuzz.
 * gain:  how hard it's pushed (try 20 to 200)
 * level: output volume (try 0.3 to 0.7 -- fuzz is loud) */
float fuzz_process(float input, float gain, float level);

/* Simple soft-clipping overdrive.
 * drive: how hard the signal is pushed into clipping (try 1.0 to 8.0)
 * level: output volume compensation after clipping (try 0.3 to 1.0) */
float overdrive_process(float input, float drive, float level);

/* Noise gate: mutes `input` while `key` (the signal it listens to) is below
 * the threshold, cutting hiss/hum between notes.
 * key:        detection signal (the chain passes the clean guitar input)
 * threshold:  open level, linear (0.01 ~ -40 dBFS, 0.03 ~ -30 dBFS)
 * release_ms: how long the gate takes to fade out once closed (try 20 to 300) */
float noise_gate_process(float key, float input, float threshold, float release_ms);

/* Phaser: 4 swept allpass stages mixed with the dry signal.
 * rate_hz 0.1-2.0, depth 0-1, feedback 0-0.9, mix 0-1 (0.5 = deepest notches) */
float phaser_process(float input, float rate_hz, float depth, float feedback, float mix);

/* Flanger: very short (0.3-5 ms) swept delay with feedback.
 * rate_hz 0.1-1.0, depth 0-1, feedback -0.9-0.9, mix 0-1 */
float flanger_process(float input, float rate_hz, float depth, float feedback, float mix);

/* Tremolo: rhythmic volume modulation.
 * rate_hz 2-10, depth 0-1 (1 = dips all the way to silence) */
float tremolo_process(float input, float rate_hz, float depth);

#endif /* EFFECTS_H */
