#include "effects.h"
#include <stdbool.h>
#include <math.h>

#define ADC_BIAS        2048.0f
#define SAMPLE_RATE     48000
#define PI_F            3.14159265f
#define DELAY_MS        300
#define DELAY_SAMPLES   (SAMPLE_RATE * DELAY_MS / 1000)   /* 14400 samples, ~56KB as floats */

/* Chorus delay sweeps CHORUS_CENTER_MS +- CHORUS_SWEEP_MS (10-20 ms at full depth) */
#define CHORUS_CENTER_MS    15
#define CHORUS_SWEEP_MS     5
#define CHORUS_CENTER       ((float)(SAMPLE_RATE * CHORUS_CENTER_MS / 1000))
#define CHORUS_SWEEP        ((float)(SAMPLE_RATE * CHORUS_SWEEP_MS / 1000))
#define CHORUS_SAMPLES      (SAMPLE_RATE * (CHORUS_CENTER_MS + CHORUS_SWEEP_MS) / 1000 + 2)

/* Flanger delay sweeps between FLANGER_MIN_MS and FLANGER_MAX_MS */
#define FLANGER_MIN_MS      0.3f
#define FLANGER_MAX_MS      5
#define FLANGER_MIN         (SAMPLE_RATE * FLANGER_MIN_MS / 1000.0f)
#define FLANGER_MAX         ((float)(SAMPLE_RATE * FLANGER_MAX_MS / 1000))
#define FLANGER_SAMPLES     (SAMPLE_RATE * FLANGER_MAX_MS / 1000 + 2)

/* Phaser notches sweep between these frequencies (exponentially, so the
 * sweep sounds even to the ear) */
#define PHASER_STAGES       4
#define PHASER_MIN_HZ       200.0f
#define PHASER_MAX_HZ       2000.0f

/* ---- Editable parameters -- change these directly while debugging ---- */
static bool  fuzz_enabled       = false;
static float fuzz_gain          = 80.0f;
static float fuzz_level         = 0.5f;

static bool  overdrive_enabled  = false;
static float overdrive_drive    = 1.0f;
static float overdrive_level    = 1.0f;

static bool  distortion_enabled = false;
static float distortion_gain    = 30.0f;
static float distortion_tone    = 0.5f;
static float distortion_level   = 0.6f;

static bool  gate_enabled       = false;
static float gate_threshold     = 0.03f;   /* ~ -30 dBFS; raise until the hiss is cut */
static float gate_release_ms    = 100.0f;

static bool  phaser_enabled     = false;
static float phaser_rate_hz     = 0.5f;
static float phaser_depth       = 1.0f;
static float phaser_feedback    = 0.5f;
static float phaser_mix         = 0.5f;

static bool  flanger_enabled    = false;
static float flanger_rate_hz    = 0.25f;
static float flanger_depth      = 0.8f;
static float flanger_feedback   = 0.6f;
static float flanger_mix        = 0.5f;

static bool  chorus_enabled     = false;
static float chorus_rate_hz     = 0.8f;
static float chorus_depth       = 0.7f;
static float chorus_mix         = 0.5f;

static bool  tremolo_enabled    = false;
static float tremolo_rate_hz    = 5.0f;
static float tremolo_depth      = 0.6f;

static bool  delay_enabled      = false;
static float delay_feedback     = 0.35f;
static float delay_mix          = 0.5f;

static bool  reverb_enabled     = false;
static float reverb_size        = 0.7f;
static float reverb_damp        = 0.5f;
static float reverb_mix         = 0.3f;
/* ------------------------------------------------------------------------ */

static float fuzz_dc_x1 = 0.0f, fuzz_dc_y1 = 0.0f;   /* DC blocker state */
static float dist_hp_x1 = 0.0f, dist_hp_y1 = 0.0f;   /* pre-clip highpass state */
static float dist_lp_y1 = 0.0f;                      /* tone lowpass state */

static float gate_env = 0.0f;       /* envelope of the detection signal */
static float gate_gain = 0.0f;      /* gain currently applied, 0.0 to 1.0 */
static uint32_t gate_hold = 0;      /* samples left before the gate may close */
static bool gate_open = false;

static float phaser_state[PHASER_STAGES];
static float phaser_last = 0.0f;    /* last output, fed back into the input */
static float phaser_phase = 0.0f;

static float flanger_buffer[FLANGER_SAMPLES];
static uint32_t flanger_index = 0;
static float flanger_phase = 0.0f;

static float chorus_buffer[CHORUS_SAMPLES];
static uint32_t chorus_index = 0;
static float chorus_phase = 0.0f;   /* LFO phase, 0.0 to 1.0 */

static float tremolo_phase = 0.0f;

static float delay_buffer[DELAY_SAMPLES];
static uint32_t delay_index = 0;

/* ---- Reverb filters ----
 * Delay lengths are the classic Freeverb tunings (for 44.1 kHz) scaled up to
 * 48 kHz. They're deliberately unrelated to each other so the echoes don't
 * line up and ring at one pitch. Total ~13,900 samples, ~55KB as floats. */
typedef struct {
    float *buf;
    uint16_t len;
    uint16_t index;
    float filter_store;   /* one-pole lowpass state for damping */
} comb_t;

typedef struct {
    float *buf;
    uint16_t len;
    uint16_t index;
} allpass_t;

static float comb_buf_1[1215], comb_buf_2[1293], comb_buf_3[1390], comb_buf_4[1476];
static float comb_buf_5[1548], comb_buf_6[1623], comb_buf_7[1695], comb_buf_8[1760];
static float allpass_buf_1[605], allpass_buf_2[480], allpass_buf_3[371], allpass_buf_4[245];

#define BUF(b) b, (uint16_t)(sizeof(b) / sizeof(b[0]))

static comb_t combs[] = {
    { BUF(comb_buf_1) }, { BUF(comb_buf_2) }, { BUF(comb_buf_3) }, { BUF(comb_buf_4) },
    { BUF(comb_buf_5) }, { BUF(comb_buf_6) }, { BUF(comb_buf_7) }, { BUF(comb_buf_8) },
};

static allpass_t allpasses[] = {
    { BUF(allpass_buf_1) }, { BUF(allpass_buf_2) }, { BUF(allpass_buf_3) }, { BUF(allpass_buf_4) },
};

#define NUM_COMBS       (sizeof(combs) / sizeof(combs[0]))
#define NUM_ALLPASSES   (sizeof(allpasses) / sizeof(allpasses[0]))
#define REVERB_IN_GAIN  0.015f   /* keeps 8 summed combs from overloading */
#define REVERB_OUT_GAIN 3.0f
/* ------------------------------------------------------------------------ */

float sample_to_float(float sample)
{
    return (sample - ADC_BIAS) / ADC_BIAS;
}

uint16_t float_to_sample(float sample)
{
    if (sample > 1.0f)  sample = 1.0f;
    if (sample < -1.0f) sample = -1.0f;
    return (uint16_t)(sample * ADC_BIAS + ADC_BIAS);
}

/* Cubic soft clipper: smoothly flattens the signal above/below +-1.0
 * instead of chopping it off sharply like a hard clip would. */
static float soft_clip(float x)
{
    if (x > 1.0f)  return 2.0f / 3.0f;
    if (x < -1.0f) return -2.0f / 3.0f;
    return x - (x * x * x) / 3.0f;
}

/* Smooth saturation curve (rational approximation of tanh): close to linear
 * for small signals, levels off at +-1.0 for large ones. Much cheaper than
 * calling tanhf() every sample. */
static float saturate(float x)
{
    if (x > 3.0f)  return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

/* ---- LFO helpers. phase runs 0.0 -> 1.0 once per LFO cycle ---- */
static void lfo_advance(float *phase, float rate_hz)
{
    *phase += rate_hz / SAMPLE_RATE;
    if (*phase >= 1.0f) {
        *phase -= 1.0f;
    }
}

/* Triangle wave, -1.0 to +1.0 */
static float lfo_triangle(float phase)
{
    return 4.0f * fabsf(phase - 0.5f) - 1.0f;
}

/* Sine wave, -1.0 to +1.0, from a parabola approximation (error ~0.1%) --
 * plenty accurate for an LFO and much cheaper than sinf(). */
static float lfo_sine(float phase)
{
    float x = 1.0f - 2.0f * phase;          /* sin(2*pi*phase) == sin(pi*x) */
    float y = 4.0f * x * (1.0f - fabsf(x));
    return y + 0.225f * (y * fabsf(y) - y);
}

/* Reads a circular delay buffer `delay` samples behind write_index. The delay
 * is usually a fractional number of samples, so it blends the two neighbouring
 * samples (linear interpolation). Without this a swept delay would jump in
 * whole-sample steps and sound zippery. delay must be >= 2. */
static float delay_read(const float *buf, uint32_t len, uint32_t write_index, float delay)
{
    float read_pos = (float)write_index - delay;
    if (read_pos < 0.0f) {
        read_pos += len;
    }
    uint32_t i0 = (uint32_t)read_pos;
    uint32_t i1 = (i0 + 1 >= len) ? 0 : i0 + 1;
    float frac = read_pos - (float)i0;
    return buf[i0] + frac * (buf[i1] - buf[i0]);
}

float fuzz_process(float input, float gain, float level)
{
    /* Huge gain into an asymmetric clipper: the positive side clips hard,
     * the negative side softer and lower, like a mismatched transistor fuzz.
     * The result is a near-square wave rich in even harmonics. */
    float x = input * gain;
    float y = (x > 0.0f) ? fminf(x, 1.0f) : 0.7f * x / (1.0f - x);

    /* The asymmetry leaves a DC offset -- remove it with a ~40 Hz highpass. */
    float out = y - fuzz_dc_x1 + 0.995f * fuzz_dc_y1;
    fuzz_dc_x1 = y;
    fuzz_dc_y1 = out;

    return out * level;
}

float overdrive_process(float input, float drive, float level)
{
    float driven = input * drive;
    return soft_clip(driven) * level;
}

float distortion_process(float input, float gain, float tone, float level)
{
    /* Cut lows below ~100 Hz before clipping, so heavy gain stays tight
     * instead of turning to mud. */
    const float hp_a = 1.0f / (1.0f + 2.0f * PI_F * 100.0f / SAMPLE_RATE);
    float hp = hp_a * (dist_hp_y1 + input - dist_hp_x1);
    dist_hp_x1 = input;
    dist_hp_y1 = hp;

    float clipped = saturate(hp * gain);

    /* Tone: one-pole lowpass, 800 Hz (dark) to 6 kHz (bright), tames the
     * fizzy high harmonics the clipping creates. */
    float w = 2.0f * PI_F * (800.0f + tone * 5200.0f) / SAMPLE_RATE;
    dist_lp_y1 += (w / (1.0f + w)) * (clipped - dist_lp_y1);

    return dist_lp_y1 * level;
}

float noise_gate_process(float key, float input, float threshold, float release_ms)
{
    /* Peak envelope follower on the detection signal (~20 ms fall time) */
    float level = fabsf(key);
    if (level > gate_env) {
        gate_env = level;
    } else {
        gate_env -= gate_env * (1.0f / (0.020f * SAMPLE_RATE));
    }

    /* Open above the threshold; close only once the envelope drops below
     * half of it AND the hold time has run out. The gap (hysteresis) and the
     * hold stop the gate chattering open/closed on a slowly fading note. */
    if (gate_env > threshold) {
        gate_open = true;
        gate_hold = SAMPLE_RATE / 20;   /* 50 ms */
    } else if (gate_env < threshold * 0.5f) {
        if (gate_hold > 0) {
            gate_hold--;
        } else {
            gate_open = false;
        }
    }

    /* Glide the gain instead of switching it, to avoid clicks: ~1 ms to open,
     * release_ms to close. */
    if (release_ms < 1.0f) {
        release_ms = 1.0f;
    }
    float target = gate_open ? 1.0f : 0.0f;
    float rate = gate_open ? 1.0f / (0.001f * SAMPLE_RATE)
                           : 1.0f / (release_ms * 0.001f * SAMPLE_RATE);
    gate_gain += rate * (target - gate_gain);

    return input * gate_gain;
}

float phaser_process(float input, float rate_hz, float depth, float feedback, float mix)
{
    lfo_advance(&phaser_phase, rate_hz);
    float sweep = depth * (0.5f + 0.5f * lfo_sine(phaser_phase));   /* 0.0 to depth */

    /* Allpass break frequency, swept exponentially from MIN to MAX, then
     * turned into a first-order allpass coefficient. tan(t) ~= t is accurate
     * enough here since t stays small (< 0.14). */
    float freq = PHASER_MIN_HZ * expf(sweep * logf(PHASER_MAX_HZ / PHASER_MIN_HZ));
    float t = PI_F * freq / SAMPLE_RATE;
    float a = (t - 1.0f) / (t + 1.0f);

    /* A chain of allpass filters shifts the phase of different frequencies by
     * different amounts. Mixed back with the dry signal, the frequencies that
     * end up out of phase cancel, making the moving notches you hear. */
    float x = input + feedback * phaser_last;
    for (int i = 0; i < PHASER_STAGES; i++) {
        float y = a * x + phaser_state[i];
        phaser_state[i] = x - a * y;
        x = y;
    }
    phaser_last = x;

    return input * (1.0f - mix) + x * mix;
}

float flanger_process(float input, float rate_hz, float depth, float feedback, float mix)
{
    lfo_advance(&flanger_phase, rate_hz);
    float sweep = depth * (0.5f + 0.5f * lfo_triangle(flanger_phase));   /* 0.0 to depth */
    float delay = FLANGER_MIN + sweep * (FLANGER_MAX - FLANGER_MIN);

    /* Like chorus but with a much shorter delay plus feedback: the delayed
     * copy combs the signal into a series of notches that sweep up and down
     * -- the "jet plane" whoosh. */
    float wet = delay_read(flanger_buffer, FLANGER_SAMPLES, flanger_index, delay);
    flanger_buffer[flanger_index] = input + wet * feedback;

    flanger_index++;
    if (flanger_index >= FLANGER_SAMPLES) {
        flanger_index = 0;
    }

    return input * (1.0f - mix) + wet * mix;
}

float chorus_process(float input, float rate_hz, float depth, float mix)
{
    chorus_buffer[chorus_index] = input;

    /* Triangle LFO -- cheap and sounds smooth for chorus (classic analog
     * chorus pedals use a triangle too). */
    lfo_advance(&chorus_phase, rate_hz);
    float lfo = lfo_triangle(chorus_phase);

    float delay = CHORUS_CENTER + lfo * depth * CHORUS_SWEEP;
    float wet = delay_read(chorus_buffer, CHORUS_SAMPLES, chorus_index, delay);

    chorus_index++;
    if (chorus_index >= CHORUS_SAMPLES) {
        chorus_index = 0;
    }

    return input * (1.0f - mix) + wet * mix;
}

float tremolo_process(float input, float rate_hz, float depth)
{
    /* Rhythmically dip the volume: gain swings between 1.0 and 1.0 - depth */
    lfo_advance(&tremolo_phase, rate_hz);
    float gain = 1.0f - depth * (0.5f + 0.5f * lfo_sine(tremolo_phase));
    return input * gain;
}

float delay_process(float input, float feedback, float mix)
{
    float delayed = delay_buffer[delay_index];
    float output = input + delayed * mix;

    /* Write fresh input plus a scaled-down copy of the old echo back into
     * the same slot -- this is what makes it repeat and decay over time. */
    delay_buffer[delay_index] = input + delayed * feedback;

    delay_index++;
    if (delay_index >= DELAY_SAMPLES) {
        delay_index = 0;
    }

    return output;
}

/* Feedback comb filter with a lowpass in the loop: each echo comes back a
 * little quieter and a little darker, like sound absorbed by room surfaces. */
static float comb_process(comb_t *c, float input, float feedback, float damp)
{
    float output = c->buf[c->index];
    c->filter_store = output * (1.0f - damp) + c->filter_store * damp;
    c->buf[c->index] = input + c->filter_store * feedback;

    if (++c->index >= c->len) {
        c->index = 0;
    }
    return output;
}

/* Allpass filter: passes all frequencies at equal volume but smears them in
 * time, turning the combs' distinct echoes into a dense, smooth tail. */
static float allpass_process(allpass_t *a, float input)
{
    float buffered = a->buf[a->index];
    float output = buffered - input;
    a->buf[a->index] = input + buffered * 0.5f;

    if (++a->index >= a->len) {
        a->index = 0;
    }
    return output;
}

float reverb_process(float input, float size, float damp, float mix)
{
    /* Map the 0-1 knobs onto Freeverb's useful ranges. Feedback stays below
     * 1.0 so the tail always decays. */
    float feedback = 0.7f + size * 0.28f;
    float damping  = damp * 0.4f;

    float in = input * REVERB_IN_GAIN;
    float wet = 0.0f;
    for (uint32_t i = 0; i < NUM_COMBS; i++) {
        wet += comb_process(&combs[i], in, feedback, damping);
    }
    for (uint32_t i = 0; i < NUM_ALLPASSES; i++) {
        wet = allpass_process(&allpasses[i], wet);
    }
    wet *= REVERB_OUT_GAIN;

    return input * (1.0f - mix) + wet * mix;
}

/* Classic pedalboard order:
 *   gain (fuzz -> overdrive -> distortion) -> noise gate
 *   -> modulation (phaser -> flanger -> chorus -> tremolo)
 *   -> time-based (delay -> reverb)
 * Gain effects go first so they distort the clean guitar, not the echoes.
 * Delay and reverb go last so their tails aren't distorted, gated or
 * chopped by the tremolo. */
float process_chain(float input)
{
    float sample = input;

    if (fuzz_enabled)       sample = fuzz_process(sample, fuzz_gain, fuzz_level);
    if (overdrive_enabled)  sample = overdrive_process(sample, overdrive_drive, overdrive_level);
    if (distortion_enabled) sample = distortion_process(sample, distortion_gain, distortion_tone, distortion_level);

    /* The gate sits right after the gain effects to cut the hiss they
     * amplify, but it listens to the clean input to decide when to open.
     * Distortion squashes everything to a similar loudness, so after it a
     * quiet noise floor and a fading note look alike; the clean signal tells
     * them apart much better. */
    if (gate_enabled)       sample = noise_gate_process(input, sample, gate_threshold, gate_release_ms);

    if (phaser_enabled)     sample = phaser_process(sample, phaser_rate_hz, phaser_depth, phaser_feedback, phaser_mix);
    if (flanger_enabled)    sample = flanger_process(sample, flanger_rate_hz, flanger_depth, flanger_feedback, flanger_mix);
    if (chorus_enabled)     sample = chorus_process(sample, chorus_rate_hz, chorus_depth, chorus_mix);
    if (tremolo_enabled)    sample = tremolo_process(sample, tremolo_rate_hz, tremolo_depth);

    if (delay_enabled)      sample = delay_process(sample, delay_feedback, delay_mix);
    if (reverb_enabled)     sample = reverb_process(sample, reverb_size, reverb_damp, reverb_mix);

    return sample;
}
