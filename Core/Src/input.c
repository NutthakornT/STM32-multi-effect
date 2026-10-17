#include "input.h"
#include "tim.h"
#include <stdlib.h>

/* TIM counts per physical click. TIM3 is in TI1+TI2 encoder mode, which
 * counts every edge of both channels: 4 counts per click on a typical EC11.
 * If one click moves the value by more or less than one step, change this. */
#define ENC_COUNTS_PER_DETENT  4

#define BUTTON_DEBOUNCE_MS     20U

/* Turn-speed acceleration, measured as time per click */
#define ACCEL_FAST_MS          20U    /* faster than this: x8 */
#define ACCEL_MEDIUM_MS        50U    /* faster than this: x3 */

typedef struct {
    TIM_HandleTypeDef *tim;     /* NULL = not wired yet */
    bool reverse;               /* set if clockwise turns the value down */
    GPIO_TypeDef *button_port;  /* encoder push switch (active low, pull-up) */
    uint16_t button_pin;

    /* encoder state (main loop only) */
    uint16_t last_count;
    int16_t remainder;          /* counts not yet making up a whole click */
    uint32_t last_move_tick;

    /* button state (SysTick only, except presses which main loop reads) */
    bool raw;
    bool stable;
    uint8_t stable_ms;
    volatile uint8_t presses;   /* incremented by SysTick */
    uint8_t presses_seen;       /* main loop's copy */
} encoder_t;

static encoder_t encoders[NUM_SLOTS] = {
    [SLOT_REVERB] = { .tim = &htim3, .button_port = GPIOB, .button_pin = GPIO_PIN_8 },
};

/* SysTick starts in HAL_Init(), before the GPIO clocks are on. An unclocked
 * port reads as all-low, which looks like every button held down -- so
 * sampling waits until input_init() has run. */
static volatile bool ready = false;

void input_init(void)
{
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        encoder_t *e = &encoders[s];
        if (e->tim != NULL) {
            HAL_TIM_Encoder_Start(e->tim, TIM_CHANNEL_ALL);
            e->last_count = (uint16_t)__HAL_TIM_GET_COUNTER(e->tim);
            e->last_move_tick = HAL_GetTick();
        }
        if (e->button_port != NULL) {
            /* Start from the real level, so a button held at power-on
             * isn't counted as a press */
            e->raw = e->stable = HAL_GPIO_ReadPin(e->button_port, e->button_pin) == GPIO_PIN_RESET;
        }
    }
    ready = true;
}

void input_tick_1ms(void)
{
    if (!ready) return;

    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        encoder_t *e = &encoders[s];
        if (e->button_port == NULL) continue;

        /* Accept a new level only after it has held for BUTTON_DEBOUNCE_MS */
        bool raw = HAL_GPIO_ReadPin(e->button_port, e->button_pin) == GPIO_PIN_RESET;
        if (raw != e->raw) {
            e->raw = raw;
            e->stable_ms = 0;
        } else if (raw != e->stable && ++e->stable_ms >= BUTTON_DEBOUNCE_MS) {
            e->stable = raw;
            if (raw) {
                e->presses++;
            }
        }
    }
}

int32_t input_encoder_steps(slot_t slot)
{
    encoder_t *e = &encoders[slot];
    if (e->tim == NULL) return 0;

    /* 16-bit difference is wrap-safe */
    uint16_t now = (uint16_t)__HAL_TIM_GET_COUNTER(e->tim);
    e->remainder += (int16_t)(now - e->last_count);
    e->last_count = now;

    int32_t clicks = e->remainder / ENC_COUNTS_PER_DETENT;
    e->remainder -= (int16_t)(clicks * ENC_COUNTS_PER_DETENT);
    if (clicks == 0) return 0;
    if (e->reverse) clicks = -clicks;

    /* Faster turning = bigger steps, so the full 0-100 range is a quick
     * spin while slow turns still move one step per click. */
    uint32_t tick = HAL_GetTick();
    uint32_t per_click = (tick - e->last_move_tick) / (uint32_t)abs(clicks);
    e->last_move_tick = tick;
    int32_t multiplier = (per_click < ACCEL_FAST_MS) ? 8 : (per_click < ACCEL_MEDIUM_MS) ? 3 : 1;

    return clicks * multiplier;
}

bool input_encoder_pressed(slot_t slot)
{
    encoder_t *e = &encoders[slot];
    uint8_t presses = e->presses;
    if (presses == e->presses_seen) return false;
    e->presses_seen++;   /* report one press per call */
    return true;
}
