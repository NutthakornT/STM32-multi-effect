#ifndef EFFECTS_H
#define EFFECTS_H

#include <stdint.h>

/* Converts a 12-bit ADC/DAC sample (0-4095, centered at 2048) into a
 * normalized float roughly in the range -1.0 to +1.0, for effect processing.
 * Takes a float so an oversampled average can keep its fractional part. */
float sample_to_float(float sample);

/* Converts a normalized float sample back into a 12-bit value (0-4095),
 * clamping first so an overshoot can't wrap around before it reaches the DAC. */
uint16_t float_to_sample(float sample);

/* Simple soft-clipping overdrive/distortion effect.
 * drive: how hard the signal is pushed into clipping (try 1.0 to 8.0)
 * level: output volume compensation after clipping (try 0.3 to 1.0) */
float overdrive_process(float input, float drive, float level);

/* Feedback delay/echo effect.
 * feedback: how many times the echo repeats before dying out
 *           (0.0 to ~0.85 -- keep it below 1.0 or the echo grows forever)
 * mix: how loud the echo is relative to the dry signal (0.0 to 1.0) */
float delay_process(float input, float feedback, float mix);

/* Runs the full chain (overdrive into delay) in one call -- this is what
 * the ADC callback in main.c should call once per sample. */
float process_chain(float input);

#endif /* EFFECTS_H */
