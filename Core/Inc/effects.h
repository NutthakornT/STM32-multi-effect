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

/* Fuzz: extreme gain into an asymmetric clipper, giving a buzzy, near-square
 * wave like a vintage transistor fuzz.
 * gain:  how hard it's pushed (try 20 to 200)
 * level: output volume (try 0.3 to 0.7 -- fuzz is loud) */
float fuzz_process(float input, float gain, float level);

/* Distortion: harder and more aggressive than overdrive, with a low cut
 * before clipping (keeps it tight) and a tone control after it.
 * gain:  amount of distortion (try 10 to 100)
 * tone:  0.0 = dark, 1.0 = bright
 * level: output volume (try 0.3 to 1.0) */
float distortion_process(float input, float gain, float tone, float level);

/* Noise gate: mutes `input` while `key` (the signal it listens to) is below
 * the threshold, cutting hiss/hum between notes.
 * key:        detection signal (process_chain passes the clean guitar input)
 * threshold:  open level, linear (0.01 ~ -40 dBFS, 0.03 ~ -30 dBFS)
 * release_ms: how long the gate takes to fade out once closed (try 20 to 300) */
float noise_gate_process(float key, float input, float threshold, float release_ms);

/* Phaser: 4 swept allpass stages mixed with the dry signal, giving moving
 * notches -- the swirly "whoosh" of a Phase 90.
 * rate_hz:  sweep speed (try 0.1 to 2.0)
 * depth:    sweep range (0.0 to 1.0)
 * feedback: resonance, more = more pronounced (0.0 to ~0.9)
 * mix:      dry/wet balance (0.5 gives the deepest notches) */
float phaser_process(float input, float rate_hz, float depth, float feedback, float mix);

/* Flanger: like chorus but with a very short (0.3-5 ms) swept delay plus
 * feedback -- the metallic "jet plane" sweep.
 * rate_hz:  sweep speed (try 0.1 to 1.0)
 * depth:    sweep range (0.0 to 1.0)
 * feedback: resonance (-0.9 to 0.9; negative gives a hollower sound)
 * mix:      dry/wet balance (0.5 gives the deepest notches) */
float flanger_process(float input, float rate_hz, float depth, float feedback, float mix);

/* Tremolo: rhythmic volume modulation.
 * rate_hz: speed (try 2 to 10)
 * depth:   0.0 = no effect, 1.0 = volume dips all the way to silence */
float tremolo_process(float input, float rate_hz, float depth);

/* Feedback delay/echo effect.
 * feedback: how many times the echo repeats before dying out
 *           (0.0 to ~0.85 -- keep it below 1.0 or the echo grows forever)
 * mix: how loud the echo is relative to the dry signal (0.0 to 1.0) */
float delay_process(float input, float feedback, float mix);

/* Chorus: mixes in a copy of the signal through a short delay (10-20 ms)
 * whose length is swept by a slow LFO, giving a shimmering, doubled sound.
 * rate_hz: LFO speed (try 0.2 to 3.0)
 * depth:   how far the delay sweeps (0.0 to 1.0)
 * mix:     dry/wet balance (0.0 = dry only, 0.5 = classic chorus, 1.0 = wet only) */
float chorus_process(float input, float rate_hz, float depth, float mix);

/* Reverb (Freeverb-style): 8 parallel damped comb filters into 4 series
 * allpass filters, simulating the many reflections of a room.
 * size: room size / decay time (0.0 to 1.0)
 * damp: how quickly high frequencies die out (0.0 = bright, 1.0 = dark)
 * mix:  dry/wet balance (0.0 = dry only, 1.0 = wet only) */
float reverb_process(float input, float size, float damp, float mix);

/* Runs the full chain in one call, skipping any effect that's disabled --
 * this is what main.c calls once per sample. Order:
 *   fuzz -> overdrive -> distortion -> noise gate -> phaser -> flanger
 *   -> chorus -> tremolo -> delay -> reverb */
float process_chain(float input);

#endif /* EFFECTS_H */
