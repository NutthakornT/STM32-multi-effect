#include "effects.h"

#define ADC_BIAS        2048.0f
#define SAMPLE_RATE     48000
#define DELAY_MS        300
#define DELAY_SAMPLES   (SAMPLE_RATE * DELAY_MS / 1000)   /* 14400 samples, ~56KB as floats */

/* ---- Editable parameters -- change these directly while debugging ---- */
static float overdrive_drive  = 5.0f;
static float overdrive_level  = 1.0f;
static float delay_feedback   = 0.35f;
static float delay_mix        = 0.5f;
/* ------------------------------------------------------------------------ */

static float delay_buffer[DELAY_SAMPLES];
static uint32_t delay_index = 0;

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

float overdrive_process(float input, float drive, float level)
{
    float driven = input * drive;
    return soft_clip(driven) * level;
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

float process_chain(float input)
{
    float sample = input;
    //sample = overdrive_process(sample, overdrive_drive, overdrive_level);
    sample = delay_process(sample, delay_feedback, delay_mix);
    return sample;
}
