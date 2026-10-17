#include "effects.h"
#include <math.h>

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
#define BYPASS_FADE_S       0.010f   /* on/off crossfade */
#define STARTUP_FADE_S      0.050f   /* fade-in after power-up */

#define CLIP_LEVEL          0.98f    /* input this close to full scale counts as clipping */

/* ---- Extra effects: not in the UI, hardcoded, all off ---- */
static bool  fuzz_enabled       = false;
static float fuzz_gain          = 80.0f;
static float fuzz_level         = 0.5f;

static bool  overdrive_enabled  = false;
static float overdrive_drive    = 1.0f;
static float overdrive_level    = 1.0f;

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

static bool  tremolo_enabled    = false;
static float tremolo_rate_hz    = 5.0f;
static float tremolo_depth      = 0.6f;
/* ------------------------------------------------------------------------ */

/* ---- Slot control: written by the UI, read once per block by the DSP ---- */
static volatile float param_target[NUM_SLOTS][PARAMS_PER_SLOT];
static volatile bool  slot_enabled[NUM_SLOTS];

static float param_smooth[NUM_SLOTS][PARAMS_PER_SLOT];   /* block-rate smoothed copy */
static bool  first_block = true;

static volatile uint32_t input_clips = 0;
static volatile uint32_t output_clips = 0;

/* A value that moves linearly from its current value to a new target over
 * one block, one small step per sample. Used for anything that multiplies
 * the signal (gains, mixes, crossfades), where a sudden jump would click. */
typedef struct {
    float value;
    float step;
} ramp_t;

static void ramp_to(ramp_t *r, float target, uint32_t count)
{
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

static ramp_t bypass_mix[NUM_SLOTS];   /* 0 = bypassed (dry), 1 = fully on */
static ramp_t master_gain;             /* startup fade-in */

/* ---- Effect state ---- */
static float fuzz_dc_x1 = 0.0f, fuzz_dc_y1 = 0.0f;   /* DC blocker state */

static float dist_hp_x1 = 0.0f, dist_hp_y1 = 0.0f;   /* pre-clip highpass state */
static float dist_lp_y1 = 0.0f;                      /* tone lowpass state */
static ramp_t dist_gain, dist_level;
static float dist_tone_k;                            /* tone lowpass coefficient */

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
static float chorus_phase_inc;      /* LFO phase step per sample */
static float chorus_depth;          /* sweep depth, in samples */
static ramp_t chorus_mix;

static float tremolo_phase = 0.0f;

static int16_t delay_buffer[DELAY_SAMPLES];
static uint32_t delay_index = 0;
static ramp_t delay_length;         /* delay time, in samples */
static float delay_feedback;
static ramp_t delay_mix;

/* ---- Reverb filters ----
 * Delay lengths are the classic Freeverb tunings (for 44.1 kHz) scaled up to
 * 48 kHz. They're deliberately unrelated to each other so the echoes don't
 * line up and ring at one pitch. Total ~13,900 samples, ~55KB as floats. */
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

/* ---- Control interface ---- */
void effects_set_param(slot_t slot, uint32_t param, float value)
{
    if (slot < NUM_SLOTS && param < PARAMS_PER_SLOT) {
        param_target[slot][param] = value;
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

static float db_to_gain(float db)
{
    return powf(10.0f, db / 20.0f);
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

/* ===================== Extra effects (not in the UI) ===================== */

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

float tremolo_process(float input, float rate_hz, float depth)
{
    /* Rhythmically dip the volume: gain swings between 1.0 and 1.0 - depth */
    lfo_advance(&tremolo_phase, rate_hz);
    float gain = 1.0f - depth * (0.5f + 0.5f * lfo_sine(tremolo_phase));
    return input * gain;
}

/* ============================ Slot effects ============================== */

/* Distortion: cut lows below ~100 Hz before clipping (keeps heavy gain
 * tight instead of muddy), smooth clipping, then a one-pole tone lowpass
 * that tames the fizzy harmonics the clipping creates. */
static float distortion_sample(float input)
{
    const float hp_a = 1.0f / (1.0f + 2.0f * PI_F * 100.0f / SAMPLE_RATE);
    float hp = hp_a * (dist_hp_y1 + input - dist_hp_x1);
    dist_hp_x1 = input;
    dist_hp_y1 = hp;

    float clipped = saturate(hp * ramp_next(&dist_gain));
    dist_lp_y1 += dist_tone_k * (clipped - dist_lp_y1);

    return dist_lp_y1 * ramp_next(&dist_level);
}

/* Chorus: mixes in a copy of the signal through a short delay swept by a
 * triangle LFO (classic analog chorus pedals use a triangle too). */
static float chorus_sample(float input)
{
    chorus_buffer[chorus_index] = input;

    chorus_phase += chorus_phase_inc;
    if (chorus_phase >= 1.0f) {
        chorus_phase -= 1.0f;
    }
    float delay = CHORUS_BASE + lfo_triangle(chorus_phase) * chorus_depth;
    float wet = delay_read(chorus_buffer, CHORUS_SAMPLES, chorus_index, delay);

    chorus_index++;
    if (chorus_index >= CHORUS_SAMPLES) {
        chorus_index = 0;
    }

    float mix = ramp_next(&chorus_mix);
    return input + mix * (wet - input);
}

/* Delay: feedback echo. Mix sets the echo level on top of the full dry
 * signal, like a delay pedal's E.Level knob. The read position follows the
 * smoothed delay time, so turning the Time knob glides the echoes (a tape
 * delay's pitch bend) instead of jumping and clicking. */
static float delay_sample(float input)
{
    float delayed = delay_read16(delay_buffer, DELAY_SAMPLES, delay_index,
                                 ramp_next(&delay_length));

    /* Write fresh input plus a scaled-down copy of the old echo -- this is
     * what makes it repeat and decay. Clamp so it can't wrap as int16. */
    float write = input + delayed * delay_feedback;
    if (write > 1.0f)  write = 1.0f;
    if (write < -1.0f) write = -1.0f;
    delay_buffer[delay_index] = (int16_t)(write * 32767.0f);

    delay_index++;
    if (delay_index >= DELAY_SAMPLES) {
        delay_index = 0;
    }

    return input + delayed * ramp_next(&delay_mix);
}

/* Feedback comb filter with a lowpass in the loop: each echo comes back a
 * little quieter and a little darker, like sound absorbed by room surfaces. */
static float comb_process(comb_t *c, float input, float damp)
{
    float output = c->buf[c->index];
    c->filter_store = output * (1.0f - damp) + c->filter_store * damp;
    c->buf[c->index] = input + c->filter_store * c->feedback;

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

/* Reverb (Freeverb-style): 8 parallel damped combs into 4 series allpasses */
static float reverb_sample(float input)
{
    float in = input * REVERB_IN_GAIN;
    float wet = 0.0f;
    for (uint32_t i = 0; i < NUM_COMBS; i++) {
        wet += comb_process(&combs[i], in, reverb_damping);
    }
    for (uint32_t i = 0; i < NUM_ALLPASSES; i++) {
        wet = allpass_process(&allpasses[i], wet);
    }
    wet *= REVERB_OUT_GAIN * reverb_norm;

    float mix = ramp_next(&reverb_mix);
    return input + mix * (wet - input);
}

/* ========================== Block processing ============================ */

/* Runs once per block: smooths every parameter toward the UI's target and
 * turns it into the coefficients the per-sample code uses. All the
 * expensive maths (powf, expf) lives here, ~1,500 times per second instead
 * of 48,000. */
static void update_block(uint32_t count)
{
    /* One-pole smoothing at block rate, time constant PARAM_SMOOTH_S */
    const float block_s = (float)count / SAMPLE_RATE;
    const float k_fast = 1.0f - expf(-block_s / PARAM_SMOOTH_S);
    const float k_slow = 1.0f - expf(-block_s / DELAY_TIME_SMOOTH_S);

    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        for (uint32_t p = 0; p < PARAMS_PER_SLOT; p++) {
            float target = param_target[s][p];
            if (first_block) {
                param_smooth[s][p] = target;   /* start at the saved values, no glide */
            } else {
                float k = (s == SLOT_DELAY && p == DELAY_TIME) ? k_slow : k_fast;
                param_smooth[s][p] += k * (target - param_smooth[s][p]);
            }
        }
    }

    const float (*v)[PARAMS_PER_SLOT] = param_smooth;

    /* Distortion: dB -> linear gains; tone frequency -> lowpass coefficient */
    ramp_to(&dist_gain, db_to_gain(v[SLOT_DISTORTION][DIST_GAIN]), count);
    ramp_to(&dist_level, db_to_gain(v[SLOT_DISTORTION][DIST_LEVEL]), count);
    float w = 2.0f * PI_F * v[SLOT_DISTORTION][DIST_TONE] / SAMPLE_RATE;
    dist_tone_k = w / (1.0f + w);

    /* Chorus: Hz -> phase step, ms -> samples, % -> fraction */
    chorus_phase_inc = v[SLOT_CHORUS][CHORUS_RATE] / SAMPLE_RATE;
    chorus_depth = v[SLOT_CHORUS][CHORUS_DEPTH] * (SAMPLE_RATE / 1000.0f);
    ramp_to(&chorus_mix, v[SLOT_CHORUS][CHORUS_MIX] * 0.01f, count);

    /* Delay: ms -> samples, clamped to what the buffer holds */
    float length = v[SLOT_DELAY][DELAY_TIME] * (SAMPLE_RATE / 1000.0f);
    length = fminf(fmaxf(length, 2.0f), (float)(DELAY_SAMPLES - 2));
    if (first_block) {
        delay_length.value = length;
    }
    ramp_to(&delay_length, length, count);
    delay_feedback = v[SLOT_DELAY][DELAY_FEEDBACK] * 0.01f;
    ramp_to(&delay_mix, v[SLOT_DELAY][DELAY_MIX] * 0.01f, count);

    /* Reverb: decay time (seconds to fall 60 dB) -> per-comb feedback.
     * A loop of L samples repeats fs/L times per second; to lose 60 dB in T
     * seconds each pass must scale by 10^(-3 * L / (fs * T)), always < 1. */
    float decay_s = fmaxf(v[SLOT_REVERB][REVERB_SIZE], 0.1f);
    float g_sum = 0.0f;
    for (uint32_t i = 0; i < NUM_COMBS; i++) {
        combs[i].feedback = powf(10.0f, -3.0f * combs[i].len / (SAMPLE_RATE * decay_s));
        g_sum += combs[i].feedback;
    }
    /* Longer decays let more energy pile up in the combs (gain ~ 1/sqrt(1-g^2)),
     * which would make Size act like a volume knob. Scale it back so loudness
     * stays about the same at every Size, matching Freeverb's typical setting
     * (feedback 0.84) at the reference point. */
    float g = g_sum / NUM_COMBS;
    reverb_norm = sqrtf(1.0f - g * g) * (1.0f / REVERB_REF_NORM);
    reverb_damping = v[SLOT_REVERB][REVERB_DAMPING] * 0.01f * 0.4f;   /* Freeverb's range */
    ramp_to(&reverb_mix, v[SLOT_REVERB][REVERB_MIX] * 0.01f, count);

    /* Bypass crossfades (fixed BYPASS_FADE_S) and the startup fade-in */
    const float bypass_step = block_s / BYPASS_FADE_S;
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        float target = slot_enabled[s] ? 1.0f : 0.0f;
        if (first_block) {
            bypass_mix[s].value = target;
        }
        ramp_to(&bypass_mix[s], approach(bypass_mix[s].value, target, bypass_step), count);
    }
    ramp_to(&master_gain, approach(master_gain.value, 1.0f, block_s / STARTUP_FADE_S), count);

    first_block = false;
}

/* One sample through the whole chain, in pedalboard order:
 *   fuzz -> overdrive -> [DISTORTION] -> noise gate -> phaser -> flanger
 *   -> [CHORUS] -> tremolo -> [DELAY] -> [REVERB]
 * Slots in [brackets] are the 4 UI effects. All 4 always run, and on/off
 * crossfades between their input (dry) and output, so the CPU cost is the
 * same whether they're on or off -- the DSP load counter always shows the
 * worst case. The extra effects are skipped entirely while disabled. */
static float process_sample(float input)
{
    float x = input;
    float wet;

    if (fabsf(input) >= CLIP_LEVEL) {
        input_clips++;
    }

    if (fuzz_enabled)      x = fuzz_process(x, fuzz_gain, fuzz_level);
    if (overdrive_enabled) x = overdrive_process(x, overdrive_drive, overdrive_level);

    wet = distortion_sample(x);
    x += ramp_next(&bypass_mix[SLOT_DISTORTION]) * (wet - x);

    /* The gate sits after the gain effects to cut the hiss they amplify,
     * but listens to the clean input to decide when to open: after
     * distortion a fading note and the noise floor sound about equally loud. */
    if (gate_enabled)      x = noise_gate_process(input, x, gate_threshold, gate_release_ms);

    if (phaser_enabled)    x = phaser_process(x, phaser_rate_hz, phaser_depth, phaser_feedback, phaser_mix);
    if (flanger_enabled)   x = flanger_process(x, flanger_rate_hz, flanger_depth, flanger_feedback, flanger_mix);

    wet = chorus_sample(x);
    x += ramp_next(&bypass_mix[SLOT_CHORUS]) * (wet - x);

    if (tremolo_enabled)   x = tremolo_process(x, tremolo_rate_hz, tremolo_depth);

    wet = delay_sample(x);
    x += ramp_next(&bypass_mix[SLOT_DELAY]) * (wet - x);

    wet = reverb_sample(x);
    x += ramp_next(&bypass_mix[SLOT_REVERB]) * (wet - x);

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
