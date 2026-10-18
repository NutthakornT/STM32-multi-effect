#include "effects.h"
#include "main.h"
#include <math.h>
#include <string.h>

#define ADC_BIAS        2048.0f
#define SAMPLE_RATE     48000
#define PI_F            3.14159265f

/* Delay: up to 2 s, stored as 16-bit samples (192KB) -- floats would need
 * 384KB, which doesn't fit next to everything else. 16-bit is still finer
 * than the 12-bit ADC, so the difference is inaudible. */
#define DELAY_MAX_MS        2000
#define DELAY_SAMPLES       (SAMPLE_RATE * DELAY_MAX_MS / 1000 + 2)

/* Chorus: delay sweeps CHORUS_BASE_MS +- depth (depth up to 5 ms) */
#define CHORUS_BASE_MS      10
#define CHORUS_MAX_DEPTH_MS 5
#define CHORUS_BASE         ((float)(SAMPLE_RATE * CHORUS_BASE_MS / 1000))
#define CHORUS_SAMPLES      (SAMPLE_RATE * (CHORUS_BASE_MS + CHORUS_MAX_DEPTH_MS) / 1000 + 2)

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

/* Smoothing / ramp times */
#define PARAM_SMOOTH_S      0.020f   /* most parameters glide over ~20 ms */
#define DELAY_TIME_SMOOTH_S 0.200f   /* delay time glides slower, like a tape delay */
#define BYPASS_FADE_S       0.010f   /* on/off and effect-swap crossfade */
#define STARTUP_FADE_S      0.050f   /* fade-in after power-up */
#define ASSIGN_TIMEOUT_MS   100U     /* max wait for a slot to fade out */

#define CLIP_LEVEL          0.98f    /* input this close to full scale counts as clipping */

/* ======================= Shared helpers and state ======================= */

/* A value that moves linearly from its current value to a new target over
 * one block, one small step per sample. Used for anything that multiplies
 * the signal (gains, mixes, crossfades), where a sudden jump would click. */
typedef struct {
    float value;
    float step;
    float target;   /* where the last block's ramp ended */
} ramp_t;

static void ramp_to(ramp_t *r, float target, uint32_t count, bool snap)
{
    /* Start exactly where the last ramp was meant to end: adding `step` up
     * `count` times can leave tiny rounding errors (a fade-out ending at
     * 1e-9 instead of 0), and they'd otherwise build up block after block. */
    r->value = snap ? target : r->target;   /* snap: freshly assigned effect */
    r->target = target;
    r->step = (target - r->value) / (float)count;
}

static inline float ramp_next(ramp_t *r)
{
    r->value += r->step;
    return r->value;
}

/* Moves `current` toward `target` by at most `max_step` (for fixed-time fades) */
static float approach(float current, float target, float max_step)
{
    if (current < target) return fminf(current + max_step, target);
    return fmaxf(current - max_step, target);
}

static float db_to_gain(float db)
{
    return powf(10.0f, db / 20.0f);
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
static inline float wrap_phase(float phase)
{
    return (phase >= 1.0f) ? phase - (float)(int)phase : phase;
}

/* Triangle wave, -1.0 to +1.0 */
static inline float lfo_triangle(float phase)
{
    return 4.0f * fabsf(phase - 0.5f) - 1.0f;
}

/* Sine wave, -1.0 to +1.0, from a parabola approximation (error ~0.1%) --
 * plenty accurate for an LFO and much cheaper than sinf(). */
static inline float lfo_sine(float phase)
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

/* Same as delay_read(), for the 16-bit delay buffer */
static float delay_read16(const int16_t *buf, uint32_t len, uint32_t write_index, float delay)
{
    float read_pos = (float)write_index - delay;
    if (read_pos < 0.0f) {
        read_pos += len;
    }
    uint32_t i0 = (uint32_t)read_pos;
    uint32_t i1 = (i0 + 1 >= len) ? 0 : i0 + 1;
    float frac = read_pos - (float)i0;
    float a = (float)buf[i0], b = (float)buf[i1];
    return (a + frac * (b - a)) * (1.0f / 32767.0f);
}

/* ============================== Effects =================================
 * Each effect has three functions:
 *   reset   -- clears its buffers and state. Main loop only (may be slow,
 *              e.g. the 192KB delay line), never while the effect is running.
 *   update  -- once per block: turns the smoothed parameters (real units,
 *              see effects.h) into the coefficients `process` uses. All the
 *              expensive maths (powf, expf) lives here. `snap` is true for
 *              the first block after the effect was assigned.
 *   process -- once per sample. `clean` is the chain's unprocessed input,
 *              which the noise gate listens to. */

/* ---- Distortion: low cut before clipping (keeps heavy gain tight instead
 * of muddy), smooth clipping, then a one-pole tone lowpass that tames the
 * fizzy harmonics the clipping creates. ---- */
static float dist_hp_x1, dist_hp_y1, dist_lp_y1;
static ramp_t dist_gain, dist_level;
static float dist_tone_k;

static void distortion_reset(void)
{
    dist_hp_x1 = dist_hp_y1 = dist_lp_y1 = 0.0f;
}

static void distortion_update(const float *v, uint32_t count, bool snap)
{
    ramp_to(&dist_gain, db_to_gain(v[DIST_GAIN]), count, snap);
    ramp_to(&dist_level, db_to_gain(v[DIST_LEVEL]), count, snap);
    float w = 2.0f * PI_F * v[DIST_TONE] / SAMPLE_RATE;
    dist_tone_k = w / (1.0f + w);
}

static float distortion_process(float x, float clean)
{
    (void)clean;
    const float hp_a = 1.0f / (1.0f + 2.0f * PI_F * 100.0f / SAMPLE_RATE);
    float hp = hp_a * (dist_hp_y1 + x - dist_hp_x1);
    dist_hp_x1 = x;
    dist_hp_y1 = hp;

    float clipped = saturate(hp * ramp_next(&dist_gain));
    dist_lp_y1 += dist_tone_k * (clipped - dist_lp_y1);
    return dist_lp_y1 * ramp_next(&dist_level);
}

/* ---- Chorus: mixes in a copy of the signal through a short delay swept by
 * a triangle LFO (classic analog chorus pedals use a triangle too). ---- */
static float chorus_buffer[CHORUS_SAMPLES];
static uint32_t chorus_index;
static float chorus_phase, chorus_phase_inc, chorus_depth;
static ramp_t chorus_mix;

static void chorus_reset(void)
{
    memset(chorus_buffer, 0, sizeof(chorus_buffer));
    chorus_index = 0;
    chorus_phase = 0.0f;
}

static void chorus_update(const float *v, uint32_t count, bool snap)
{
    chorus_phase_inc = v[CHORUS_RATE] / SAMPLE_RATE;
    chorus_depth = v[CHORUS_DEPTH] * (SAMPLE_RATE / 1000.0f);
    ramp_to(&chorus_mix, v[CHORUS_MIX] * 0.01f, count, snap);
}

static float chorus_process(float x, float clean)
{
    (void)clean;
    chorus_buffer[chorus_index] = x;

    chorus_phase = wrap_phase(chorus_phase + chorus_phase_inc);
    float delay = CHORUS_BASE + lfo_triangle(chorus_phase) * chorus_depth;
    float wet = delay_read(chorus_buffer, CHORUS_SAMPLES, chorus_index, delay);

    if (++chorus_index >= CHORUS_SAMPLES) {
        chorus_index = 0;
    }
    return x + ramp_next(&chorus_mix) * (wet - x);
}

/* ---- Delay: feedback echo. Mix sets the echo level on top of the full dry
 * signal, like a delay pedal's E.Level knob. The read position follows the
 * smoothed delay time, so turning Time glides the echoes (a tape delay's
 * pitch bend) instead of jumping and clicking. ---- */
static int16_t delay_buffer[DELAY_SAMPLES];
static uint32_t delay_index;
static ramp_t delay_length;         /* delay time, in samples */
static float delay_feedback;
static ramp_t delay_mix;

static void delay_reset(void)
{
    memset(delay_buffer, 0, sizeof(delay_buffer));
    delay_index = 0;
}

static void delay_update(const float *v, uint32_t count, bool snap)
{
    float length = v[DELAY_TIME] * (SAMPLE_RATE / 1000.0f);
    length = fminf(fmaxf(length, 2.0f), (float)(DELAY_SAMPLES - 2));
    ramp_to(&delay_length, length, count, snap);
    delay_feedback = v[DELAY_FEEDBACK] * 0.01f;
    ramp_to(&delay_mix, v[DELAY_MIX] * 0.01f, count, snap);
}

static float delay_process(float x, float clean)
{
    (void)clean;
    float delayed = delay_read16(delay_buffer, DELAY_SAMPLES, delay_index,
                                 ramp_next(&delay_length));

    /* Write fresh input plus a scaled-down copy of the old echo -- this is
     * what makes it repeat and decay. Clamp so it can't wrap as int16. */
    float write = x + delayed * delay_feedback;
    if (write > 1.0f)  write = 1.0f;
    if (write < -1.0f) write = -1.0f;
    delay_buffer[delay_index] = (int16_t)(write * 32767.0f);

    if (++delay_index >= DELAY_SAMPLES) {
        delay_index = 0;
    }
    return x + delayed * ramp_next(&delay_mix);
}

/* ---- Reverb (Freeverb-style): 8 parallel damped combs into 4 series
 * allpasses. Comb lengths are the classic Freeverb tunings (for 44.1 kHz)
 * scaled to 48 kHz; they're deliberately unrelated so the echoes don't line
 * up and ring at one pitch. ~13,900 samples, ~55KB. ---- */
typedef struct {
    float *buf;
    uint16_t len;
    uint16_t index;
    float filter_store;   /* one-pole lowpass state for damping */
    float feedback;       /* set from the decay time, once per block */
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
#define REVERB_REF_NORM 0.5426f  /* sqrt(1 - 0.84^2), Freeverb's typical comb feedback */

static float reverb_damping;
static float reverb_norm = 1.0f;   /* loudness correction for the decay time */
static ramp_t reverb_mix;

static void reverb_reset(void)
{
    for (uint32_t i = 0; i < NUM_COMBS; i++) {
        memset(combs[i].buf, 0, combs[i].len * sizeof(float));
        combs[i].index = 0;
        combs[i].filter_store = 0.0f;
    }
    for (uint32_t i = 0; i < NUM_ALLPASSES; i++) {
        memset(allpasses[i].buf, 0, allpasses[i].len * sizeof(float));
        allpasses[i].index = 0;
    }
}

static void reverb_update(const float *v, uint32_t count, bool snap)
{
    /* Decay time (seconds to fall 60 dB) -> per-comb feedback. A loop of L
     * samples repeats fs/L times per second; to lose 60 dB in T seconds each
     * pass must scale by 10^(-3 * L / (fs * T)), always < 1. */
    float decay_s = fmaxf(v[REVERB_SIZE], 0.1f);
    float g_sum = 0.0f;
    for (uint32_t i = 0; i < NUM_COMBS; i++) {
        combs[i].feedback = powf(10.0f, -3.0f * combs[i].len / (SAMPLE_RATE * decay_s));
        g_sum += combs[i].feedback;
    }
    /* Longer decays let more energy pile up in the combs (gain ~ 1/sqrt(1-g^2)),
     * which would make Size act like a volume knob. Scale it back so loudness
     * stays about the same at every Size. */
    float g = g_sum / NUM_COMBS;
    reverb_norm = sqrtf(1.0f - g * g) * (1.0f / REVERB_REF_NORM);
    reverb_damping = v[REVERB_DAMPING] * 0.01f * 0.4f;   /* Freeverb's range */
    ramp_to(&reverb_mix, v[REVERB_MIX] * 0.01f, count, snap);
}

/* Feedback comb with a lowpass in the loop: each echo comes back a little
 * quieter and a little darker, like sound absorbed by room surfaces. */
static inline float comb_process(comb_t *c, float input, float damp)
{
    float output = c->buf[c->index];
    c->filter_store = output * (1.0f - damp) + c->filter_store * damp;
    c->buf[c->index] = input + c->filter_store * c->feedback;
    if (++c->index >= c->len) {
        c->index = 0;
    }
    return output;
}

/* Allpass: passes all frequencies at equal volume but smears them in time,
 * turning the combs' distinct echoes into a dense, smooth tail. */
static inline float allpass_process(allpass_t *a, float input)
{
    float buffered = a->buf[a->index];
    float output = buffered - input;
    a->buf[a->index] = input + buffered * 0.5f;
    if (++a->index >= a->len) {
        a->index = 0;
    }
    return output;
}

static float reverb_process(float x, float clean)
{
    (void)clean;
    float in = x * REVERB_IN_GAIN;
    float wet = 0.0f;
    for (uint32_t i = 0; i < NUM_COMBS; i++) {
        wet += comb_process(&combs[i], in, reverb_damping);
    }
    for (uint32_t i = 0; i < NUM_ALLPASSES; i++) {
        wet = allpass_process(&allpasses[i], wet);
    }
    wet *= REVERB_OUT_GAIN * reverb_norm;
    return x + ramp_next(&reverb_mix) * (wet - x);
}

/* ---- Fuzz: huge gain into an asymmetric clipper -- the positive side clips
 * hard, the negative side softer and lower, like a mismatched transistor
 * fuzz. The result is a near-square wave rich in even harmonics. ---- */
static float fuzz_dc_x1, fuzz_dc_y1;
static ramp_t fuzz_gain, fuzz_level;

static void fuzz_reset(void)
{
    fuzz_dc_x1 = fuzz_dc_y1 = 0.0f;
}

static void fuzz_update(const float *v, uint32_t count, bool snap)
{
    ramp_to(&fuzz_gain, db_to_gain(v[FUZZ_GAIN]), count, snap);
    ramp_to(&fuzz_level, db_to_gain(v[FUZZ_LEVEL]), count, snap);
}

static float fuzz_process(float x, float clean)
{
    (void)clean;
    float d = x * ramp_next(&fuzz_gain);
    float y = (d > 0.0f) ? fminf(d, 1.0f) : 0.7f * d / (1.0f - d);

    /* The asymmetry leaves a DC offset -- remove it with a ~40 Hz highpass */
    float out = y - fuzz_dc_x1 + 0.995f * fuzz_dc_y1;
    fuzz_dc_x1 = y;
    fuzz_dc_y1 = out;
    return out * ramp_next(&fuzz_level);
}

/* ---- Overdrive: gentle cubic soft clipping, an amp-like breakup ---- */
static ramp_t od_drive, od_level;

static void overdrive_reset(void)
{
}

static void overdrive_update(const float *v, uint32_t count, bool snap)
{
    ramp_to(&od_drive, db_to_gain(v[OD_DRIVE]), count, snap);
    ramp_to(&od_level, db_to_gain(v[OD_LEVEL]), count, snap);
}

static float overdrive_process(float x, float clean)
{
    (void)clean;
    return soft_clip(x * ramp_next(&od_drive)) * ramp_next(&od_level);
}

/* ---- Noise gate: mutes the signal while the *clean* input is below the
 * threshold. It listens to the clean guitar rather than its own input,
 * because after distortion a fading note and the noise floor sound about
 * equally loud; the clean signal tells them apart. ---- */
static float gate_env, gate_gain;
static uint32_t gate_hold;
static bool gate_open;
static float gate_threshold, gate_release_rate;

static void noise_gate_reset(void)
{
    gate_env = gate_gain = 0.0f;
    gate_hold = 0;
    gate_open = false;
}

static void noise_gate_update(const float *v, uint32_t count, bool snap)
{
    (void)count;
    (void)snap;
    gate_threshold = db_to_gain(v[GATE_THRESHOLD]);
    gate_release_rate = 1.0f / (fmaxf(v[GATE_RELEASE], 1.0f) * 0.001f * SAMPLE_RATE);
}

static float noise_gate_process(float x, float clean)
{
    /* Peak envelope follower on the clean input (~20 ms fall time) */
    float level = fabsf(clean);
    if (level > gate_env) {
        gate_env = level;
    } else {
        gate_env -= gate_env * (1.0f / (0.020f * SAMPLE_RATE));
    }

    /* Open above the threshold; close only once the envelope drops below
     * half of it AND the hold time has run out. The gap (hysteresis) and the
     * hold stop the gate chattering open/closed on a slowly fading note. */
    if (gate_env > gate_threshold) {
        gate_open = true;
        gate_hold = SAMPLE_RATE / 20;   /* 50 ms */
    } else if (gate_env < gate_threshold * 0.5f) {
        if (gate_hold > 0) {
            gate_hold--;
        } else {
            gate_open = false;
        }
    }

    /* Glide the gain instead of switching it, to avoid clicks: ~1 ms to
     * open, the release time to close. */
    float target = gate_open ? 1.0f : 0.0f;
    float rate = gate_open ? 1.0f / (0.001f * SAMPLE_RATE) : gate_release_rate;
    gate_gain += rate * (target - gate_gain);
    return x * gate_gain;
}

/* ---- Phaser: a chain of allpass filters shifts the phase of different
 * frequencies by different amounts. Mixed back with the dry signal, the ones
 * that end up out of phase cancel, making moving notches. The sweep
 * position is computed once per block (it needs expf) and ramped across it;
 * at LFO rates of a few Hz that's indistinguishable from per-sample. ---- */
static float phaser_state[PHASER_STAGES];
static float phaser_last;            /* last output, fed back into the input */
static float phaser_phase;
static float phaser_feedback;
static ramp_t phaser_coef, phaser_mix;

static void phaser_reset(void)
{
    memset(phaser_state, 0, sizeof(phaser_state));
    phaser_last = 0.0f;
    phaser_phase = 0.0f;
}

/* First-order allpass coefficient for the sweep position at `phase`.
 * tan(t) ~= t is accurate enough here since t stays small (< 0.14). */
static float phaser_coefficient(float phase, float depth)
{
    float sweep = depth * (0.5f + 0.5f * lfo_sine(phase));
    float freq = PHASER_MIN_HZ * expf(sweep * logf(PHASER_MAX_HZ / PHASER_MIN_HZ));
    float t = PI_F * freq / SAMPLE_RATE;
    return (t - 1.0f) / (t + 1.0f);
}

static void phaser_update(const float *v, uint32_t count, bool snap)
{
    float depth = v[PHASER_DEPTH] * 0.01f;
    if (snap) {
        phaser_coef.target = phaser_coefficient(phaser_phase, depth);   /* ramp starts here */
    }
    phaser_phase = wrap_phase(phaser_phase + v[PHASER_RATE] * count / SAMPLE_RATE);
    ramp_to(&phaser_coef, phaser_coefficient(phaser_phase, depth), count, false);
    phaser_feedback = v[PHASER_FEEDBACK] * 0.01f;
    ramp_to(&phaser_mix, v[PHASER_MIX] * 0.01f, count, snap);
}

static float phaser_process(float x, float clean)
{
    (void)clean;
    float a = ramp_next(&phaser_coef);
    float y = x + phaser_feedback * phaser_last;
    for (int i = 0; i < PHASER_STAGES; i++) {
        float out = a * y + phaser_state[i];
        phaser_state[i] = y - a * out;
        y = out;
    }
    phaser_last = y;
    return x + ramp_next(&phaser_mix) * (y - x);
}

/* ---- Flanger: like chorus but with a much shorter delay plus feedback.
 * The delayed copy combs the signal into notches that sweep up and down --
 * the "jet plane" whoosh. Negative feedback gives a hollower sound. ---- */
static float flanger_buffer[FLANGER_SAMPLES];
static uint32_t flanger_index;
static float flanger_phase, flanger_phase_inc, flanger_depth, flanger_feedback;
static ramp_t flanger_mix;

static void flanger_reset(void)
{
    memset(flanger_buffer, 0, sizeof(flanger_buffer));
    flanger_index = 0;
    flanger_phase = 0.0f;
}

static void flanger_update(const float *v, uint32_t count, bool snap)
{
    flanger_phase_inc = v[FLANGER_RATE] / SAMPLE_RATE;
    flanger_depth = v[FLANGER_DEPTH] * 0.01f;
    flanger_feedback = v[FLANGER_FEEDBACK] * 0.01f;
    ramp_to(&flanger_mix, v[FLANGER_MIX] * 0.01f, count, snap);
}

static float flanger_process(float x, float clean)
{
    (void)clean;
    flanger_phase = wrap_phase(flanger_phase + flanger_phase_inc);
    float sweep = flanger_depth * (0.5f + 0.5f * lfo_triangle(flanger_phase));
    float delay = FLANGER_MIN + sweep * (FLANGER_MAX - FLANGER_MIN);

    float wet = delay_read(flanger_buffer, FLANGER_SAMPLES, flanger_index, delay);
    flanger_buffer[flanger_index] = x + wet * flanger_feedback;

    if (++flanger_index >= FLANGER_SAMPLES) {
        flanger_index = 0;
    }
    return x + ramp_next(&flanger_mix) * (wet - x);
}

/* ---- Tremolo: rhythmic volume dips; gain swings between 1 and 1 - depth ---- */
static float tremolo_phase, tremolo_phase_inc;
static ramp_t tremolo_depth;

static void tremolo_reset(void)
{
    tremolo_phase = 0.0f;
}

static void tremolo_update(const float *v, uint32_t count, bool snap)
{
    tremolo_phase_inc = v[TREMOLO_RATE] / SAMPLE_RATE;
    ramp_to(&tremolo_depth, v[TREMOLO_DEPTH] * 0.01f, count, snap);
}

static float tremolo_process(float x, float clean)
{
    (void)clean;
    tremolo_phase = wrap_phase(tremolo_phase + tremolo_phase_inc);
    float depth = ramp_next(&tremolo_depth);
    return x * (1.0f - depth * (0.5f + 0.5f * lfo_sine(tremolo_phase)));
}

/* ---- Module table ---- */
typedef struct {
    void (*reset)(void);
    void (*update)(const float *v, uint32_t count, bool snap);
    float (*process)(float x, float clean);
} module_t;

static const module_t modules[NUM_EFFECTS] = {
    [FX_DISTORTION] = { distortion_reset, distortion_update, distortion_process },
    [FX_CHORUS]     = { chorus_reset,     chorus_update,     chorus_process     },
    [FX_DELAY]      = { delay_reset,      delay_update,      delay_process      },
    [FX_REVERB]     = { reverb_reset,     reverb_update,     reverb_process     },
    [FX_FUZZ]       = { fuzz_reset,       fuzz_update,       fuzz_process       },
    [FX_OVERDRIVE]  = { overdrive_reset,  overdrive_update,  overdrive_process  },
    [FX_NOISE_GATE] = { noise_gate_reset, noise_gate_update, noise_gate_process },
    [FX_PHASER]     = { phaser_reset,     phaser_update,     phaser_process     },
    [FX_FLANGER]    = { flanger_reset,    flanger_update,    flanger_process    },
    [FX_TREMOLO]    = { tremolo_reset,    tremolo_update,    tremolo_process    },
};

/* ============================ Chain control ============================= */

/* Written by the main loop, read once per block by the DSP */
static volatile float param_target[NUM_EFFECTS][MAX_PARAMS];
static volatile bool snap_pending[NUM_EFFECTS];  /* effect was just (re)assigned */
static volatile effect_id_t slot_effect[NUM_SLOTS];
static volatile bool slot_enabled[NUM_SLOTS];
static volatile bool slot_mute[NUM_SLOTS];       /* fade out for an effect swap */

/* Written by the DSP */
static volatile bool slot_idle[NUM_SLOTS];       /* faded out; effect not running */
static volatile uint32_t input_clips = 0;
static volatile uint32_t output_clips = 0;

/* DSP-only state */
static float param_smooth[NUM_EFFECTS][MAX_PARAMS];   /* block-rate smoothed copy */
static ramp_t slot_mix[NUM_SLOTS];                    /* 0 = dry, 1 = effect fully in */
static ramp_t slot_input[NUM_SLOTS];                  /* effect's input level, faded in after a swap */
static ramp_t master_gain;                            /* startup fade-in */
static bool slot_active[NUM_SLOTS];                   /* snapshot for this block */
static effect_id_t slot_fx[NUM_SLOTS];                /* snapshot for this block */
static bool first_block = true;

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

void effects_set_param(effect_id_t effect, uint32_t param, float value)
{
    if (effect < NUM_EFFECTS && param < MAX_PARAMS) {
        param_target[effect][param] = value;
    }
}

void effects_set_enabled(slot_t slot, bool enabled)
{
    if (slot < NUM_SLOTS) {
        slot_enabled[slot] = enabled;
    }
}

uint32_t effects_input_clip_count(void)  { return input_clips; }
uint32_t effects_output_clip_count(void) { return output_clips; }

void effects_init(const effect_id_t assignment[NUM_SLOTS])
{
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        slot_effect[s] = assignment[s];
    }
    for (uint32_t e = 0; e < NUM_EFFECTS; e++) {
        modules[e].reset();
    }
    first_block = true;
}

void effects_assign(const effect_id_t assignment[NUM_SLOTS])
{
    bool changed[NUM_SLOTS];
    bool any = false;

    /* 1. Fade every slot whose effect changes to dry */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        changed[s] = (assignment[s] != slot_effect[s]);
        if (changed[s]) {
            slot_mute[s] = true;
            any = true;
        }
    }
    if (!any) return;

    /* 2. Wait for the DSP to report them faded out and stopped (~10-15 ms) */
    uint32_t start = HAL_GetTick();
    for (;;) {
        bool all_idle = true;
        for (uint32_t s = 0; s < NUM_SLOTS; s++) {
            if (changed[s] && !slot_idle[s]) all_idle = false;
        }
        if (all_idle || HAL_GetTick() - start >= ASSIGN_TIMEOUT_MS) break;
    }

    /* 3. Nothing is running those effects now: clear their buffers (old echoes
     * and reverb tails would otherwise play out of the new position), assign,
     * and let them start from their current settings without gliding */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        if (changed[s]) {
            modules[assignment[s]].reset();
            snap_pending[assignment[s]] = true;
            slot_effect[s] = assignment[s];
        }
    }

    /* 4. Fade back in */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        if (changed[s]) {
            slot_mute[s] = false;
        }
    }
}

/* ========================== Block processing ============================ */

/* Runs once per block: smooths every parameter toward its target, updates
 * the crossfades, and lets each running effect compute its coefficients. */
static void update_block(uint32_t count)
{
    const float block_s = (float)count / SAMPLE_RATE;
    const float k_fast = 1.0f - expf(-block_s / PARAM_SMOOTH_S);
    const float k_slow = 1.0f - expf(-block_s / DELAY_TIME_SMOOTH_S);
    const float fade_step = block_s / BYPASS_FADE_S;

    /* Slots: on/off and swap crossfades. A slot asked to fade out for a swap
     * is marked idle once it reaches 0, and its effect stops running so the
     * main loop can safely clear and replace it. */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        bool mute = slot_mute[s];
        float target = (slot_enabled[s] && !mute) ? 1.0f : 0.0f;
        float now = first_block ? target : slot_mix[s].target;   /* exact level right now */
        if (mute && now <= 0.0f) {
            slot_idle[s] = true;
        } else if (!mute) {
            slot_idle[s] = false;
        }
        slot_active[s] = !slot_idle[s];
        slot_fx[s] = slot_effect[s];
        ramp_to(&slot_mix[s], approach(now, target, fade_step), count, first_block);
    }

    /* Parameters: one-pole smoothing at block rate */
    bool snap[NUM_EFFECTS];
    for (uint32_t e = 0; e < NUM_EFFECTS; e++) {
        snap[e] = first_block || snap_pending[e];
        for (uint32_t p = 0; p < MAX_PARAMS; p++) {
            float target = param_target[e][p];
            if (snap[e]) {
                param_smooth[e][p] = target;
            } else {
                float k = (e == FX_DELAY && p == DELAY_TIME) ? k_slow : k_fast;
                param_smooth[e][p] += k * (target - param_smooth[e][p]);
            }
        }
    }

    /* Coefficients for the effects that are running. A freshly assigned
     * effect also has its *input* faded in: its buffers start empty, so
     * feeding it full-level signal at once would make the first echo (or
     * chorus/flanger copy) start mid-waveform -- a click, one delay time
     * later. */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        if (slot_active[s]) {
            effect_id_t e = slot_fx[s];
            modules[e].update(param_smooth[e], count, snap[e]);
            snap_pending[e] = false;
            if (snap[e]) {
                slot_input[s].target = 0.0f;
            }
            ramp_to(&slot_input[s], approach(slot_input[s].target, 1.0f, fade_step), count, false);
        }
    }

    ramp_to(&master_gain, approach(master_gain.target, 1.0f, block_s / STARTUP_FADE_S), count, false);
    first_block = false;
}

/* One sample through the 4 slots, left to right. Each slot crossfades
 * between its input (dry) and its effect's output, for on/off and swaps.
 * Effects keep running while switched off, so the CPU load doesn't depend on
 * which are on -- the DSP load counter always shows the worst case for the
 * current assignment. */
static float process_sample(float input)
{
    float x = input;

    if (fabsf(input) >= CLIP_LEVEL) {
        input_clips++;
    }

    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        float mix = ramp_next(&slot_mix[s]);
        float in_level = ramp_next(&slot_input[s]);
        if (slot_active[s]) {
            float wet = modules[slot_fx[s]].process(x * in_level, input);
            x += mix * (wet - x);
        }
    }

    x *= ramp_next(&master_gain);

    if (fabsf(x) > 1.0f) {
        output_clips++;
    }
    return x;
}

void effects_process_block(float *samples, uint32_t count)
{
    if (count == 0) {
        return;
    }
    update_block(count);
    for (uint32_t i = 0; i < count; i++) {
        samples[i] = process_sample(samples[i]);
    }
}
