#include "input.h"
#include "tim.h"
#include <stdlib.h>

/* TIM counts per physical click. The timers are in TI1+TI2 encoder mode, which
 * counts every edge of both channels: 4 counts per click on a typical EC11.
 * If one click moves the value by more or less than one step, change this. */
#define ENC_COUNTS_PER_DETENT  4

#define BUTTON_DEBOUNCE_MS     30U    /* level must hold this long to count */
#define TOGGLE_LOCKOUT_MS      150U   /* on/off buttons: ignore new presses this long after a toggle */
#define LONG_PRESS_MS          2000U  /* hold an encoder this long to open the effect menu */

/* Turn-speed acceleration, measured as time per click */
#define ACCEL_FAST_MS          20U    /* faster than this: x8 */
#define ACCEL_MEDIUM_MS        50U    /* faster than this: x3 */

/* A push button: active low with pull-up, sampled and debounced in SysTick */
typedef struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    bool long_press;            /* true: short presses count on release, and a
                                   hold of LONG_PRESS_MS counts as a long press.
                                   false: presses count as soon as they're down */

    /* SysTick only */
    bool raw;
    bool stable;
    uint8_t stable_ms;
    uint16_t held_ms;
    uint8_t lockout_ms;         /* on/off buttons: time left before another press counts */

    /* EXTI (toggle buttons) */
    volatile bool exti_triggered;

    /* incremented by SysTick/EXTI/TIM2, compared by the main loop */
    volatile uint8_t presses;
    volatile uint8_t long_presses;
    uint8_t presses_seen;
    uint8_t long_presses_seen;
} button_t;

typedef struct {
    TIM_HandleTypeDef *tim;
    bool reverse;               /* set if clockwise turns the value down */
    uint16_t last_count;
    int16_t remainder;          /* counts not yet making up a whole click */
    uint32_t last_move_tick;
} encoder_t;

/* ---- Wiring: slots left to right, same order as the display columns.
 * All encoder timers must be in "Encoder Mode TI1 and TI2" in CubeMX, and
 * every button pin a GPIO input with pull-up. ---- */
static encoder_t encoders[NUM_SLOTS] = {
    [SLOT_1] = { .tim = &htim1 },   /* PE9/PE11  */
    [SLOT_2] = { .tim = &htim3 },   /* PB4/PB5   */
    [SLOT_3] = { .tim = &htim4 },   /* PD12/PD13 */
    [SLOT_4] = { .tim = &htim8 },   /* PC6/PC7   */
};

/* Encoder push switches: short press = next parameter, 2 s hold = effect menu */
static button_t encoder_buttons[NUM_SLOTS] = {
    [SLOT_1] = { GPIOF, GPIO_PIN_13, true },
    [SLOT_2] = { GPIOB, GPIO_PIN_8,  true },
    [SLOT_3] = { GPIOF, GPIO_PIN_14, true },
    [SLOT_4] = { GPIOF, GPIO_PIN_15, true },
};

/* On/off buttons (PE10 is the rightmost) - handled by EXTI interrupt */
static button_t toggle_buttons[NUM_SLOTS] = {
    [SLOT_1] = { GPIOE, GPIO_PIN_15, false },
    [SLOT_2] = { GPIOE, GPIO_PIN_14, false },
    [SLOT_3] = { GPIOE, GPIO_PIN_12, false },
    [SLOT_4] = { GPIOE, GPIO_PIN_10, false },
};

/* SysTick starts in HAL_Init(), before the GPIO clocks are on. An unclocked
 * port reads as all-low, which looks like every button held down -- so
 * sampling waits until input_init() has run. */
static volatile bool ready = false;

/* Long-press timer state (TIM2) */
static volatile uint8_t lp_slot_active = 0xFF;  /* which slot's encoder btn is held */
static volatile uint16_t lp_elapsed_ms = 0;     /* ms since press */

/* Forward declarations for static helpers used in button_tick */
static void encoder_button_pressed(slot_t slot);
static void encoder_button_released(slot_t slot);

/* ---- Buttons ---- */

static bool button_down(const button_t *b)
{
    return HAL_GPIO_ReadPin(b->port, b->pin) == GPIO_PIN_RESET;
}

static void button_init(button_t *b)
{
    /* Buttons are active low: pressed = pin pulled to GND = reads 0. Without
     * a pull-up the pin floats when released and picks up noise that looks
     * like random presses, so make sure the internal pull-up is on even if
     * CubeMX was left at "No pull" (only these button pins are touched). */
    GPIO_InitTypeDef init = {0};
    init.Pin = b->pin;
    init.Mode = GPIO_MODE_INPUT;
    init.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(b->port, &init);
    for (volatile int i = 0; i < 100; i++) { }   /* let the pin settle at its new level */

    /* Start from the real level; a button already held at power-on counts
     * as held "forever", so neither its release nor its hold fires */
    b->raw = b->stable = button_down(b);
    b->held_ms = b->stable ? LONG_PRESS_MS : 0;
    b->exti_triggered = false;
}

static void button_tick(button_t *b)
{
    if (b->lockout_ms > 0) {
        b->lockout_ms--;
    }

    /* Handle EXTI-triggered press (toggle buttons) */
    if (b->exti_triggered) {
        b->exti_triggered = false;
        if (b->lockout_ms == 0) {
            b->presses++;
            b->lockout_ms = TOGGLE_LOCKOUT_MS;
        }
        return;
    }

    /* Accept a new level only after it has held for BUTTON_DEBOUNCE_MS */
    bool raw = button_down(b);
    if (raw != b->raw) {
        b->raw = raw;
        b->stable_ms = 0;
    } else if (raw != b->stable && ++b->stable_ms >= BUTTON_DEBOUNCE_MS) {
        b->stable = raw;
        if (raw) {
            /* Button pressed */
            b->held_ms = 0;
            if (b->long_press) {
                /* Encoder button: start long-press timer */
                encoder_button_pressed((slot_t)(b - encoder_buttons));
            } else if (b->lockout_ms == 0) {
                /* Toggle button (fallback if EXTI missed) */
                b->presses++;
                b->lockout_ms = TOGGLE_LOCKOUT_MS;
            }
        } else {
            /* Button released */
            if (b->long_press) {
                /* Encoder button: stop long-press timer */
                encoder_button_released((slot_t)(b - encoder_buttons));
                if (b->held_ms < LONG_PRESS_MS) {
                    b->presses++;   /* short press */
                }
            }
        }
    }
}

static bool take(volatile uint8_t *count, uint8_t *seen)
{
    if (*count == *seen) return false;
    (*seen)++;   /* report one press per call */
    return true;
}

/* ---- Encoders ---- */

/* Whole clicks turned since the last read (+ = clockwise) */
static int32_t read_clicks(encoder_t *e)
{
    /* 16-bit difference is wrap-safe */
    uint16_t now = (uint16_t)__HAL_TIM_GET_COUNTER(e->tim);
    e->remainder += (int16_t)(now - e->last_count);
    e->last_count = now;

    int32_t clicks = e->remainder / ENC_COUNTS_PER_DETENT;
    e->remainder -= (int16_t)(clicks * ENC_COUNTS_PER_DETENT);
    return e->reverse ? -clicks : clicks;
}

/* ---- Public ---- */

void input_init(void)
{
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        encoder_t *e = &encoders[s];
        HAL_TIM_Encoder_Start(e->tim, TIM_CHANNEL_ALL);
        e->last_count = (uint16_t)__HAL_TIM_GET_COUNTER(e->tim);
        e->last_move_tick = HAL_GetTick();

        button_init(&encoder_buttons[s]);
        button_init(&toggle_buttons[s]);
    }
    ready = true;
}

void input_tick_1ms(void)
{
    if (!ready) return;

    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        button_tick(&encoder_buttons[s]);
        /* toggle buttons handled by EXTI interrupt */
    }
}

/* EXTI callback for toggle buttons (PE10, PE12, PE14, PE15) */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
    slot_t slot = NUM_SLOTS;
    
    switch (GPIO_Pin) {
        case GPIO_PIN_15: slot = SLOT_1; break;
        case GPIO_PIN_14: slot = SLOT_2; break;
        case GPIO_PIN_12: slot = SLOT_3; break;
        case GPIO_PIN_10: slot = SLOT_4; break;
        default: return;
    }
    
    if (slot < NUM_SLOTS) {
        toggle_buttons[slot].exti_triggered = true;
    }
}

/* TIM2 callback for encoder long-press (2000ms) */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
    if (htim->Instance == TIM2) {
        if (lp_slot_active != 0xFF) {
            encoder_buttons[lp_slot_active].long_presses++;
            lp_slot_active = 0xFF;
            lp_elapsed_ms = 0;
            HAL_TIM_Base_Stop_IT(&htim2);
        }
    }
}

/* Called when encoder button is pressed (from SysTick polling) to start long-press timer */
static void encoder_button_pressed(slot_t slot)
{
    lp_slot_active = slot;
    lp_elapsed_ms = 0;
    __HAL_TIM_SET_COUNTER(&htim2, 0);
    HAL_TIM_Base_Start_IT(&htim2);
}

/* Called when encoder button is released (from SysTick polling) to cancel long-press timer */
static void encoder_button_released(slot_t slot)
{
    if (lp_slot_active == slot) {
        lp_slot_active = 0xFF;
        lp_elapsed_ms = 0;
        HAL_TIM_Base_Stop_IT(&htim2);
    }
}

int32_t input_encoder_steps(slot_t slot)
{
    encoder_t *e = &encoders[slot];
    int32_t clicks = read_clicks(e);
    if (clicks == 0) return 0;

    /* Faster turning = bigger steps, so the full 0-100 range is a quick
     * spin while slow turns still move one step per click. */
    uint32_t tick = HAL_GetTick();
    uint32_t per_click = (tick - e->last_move_tick) / (uint32_t)abs(clicks);
    e->last_move_tick = tick;
    int32_t multiplier = (per_click < ACCEL_FAST_MS) ? 8 : (per_click < ACCEL_MEDIUM_MS) ? 3 : 1;

    return clicks * multiplier;
}

int32_t input_encoder_clicks(slot_t slot)
{
    return read_clicks(&encoders[slot]);
}

bool input_encoder_pressed(slot_t slot)
{
    button_t *b = &encoder_buttons[slot];
    return take(&b->presses, &b->presses_seen);
}

bool input_encoder_long_pressed(slot_t slot)
{
    button_t *b = &encoder_buttons[slot];
    return take(&b->long_presses, &b->long_presses_seen);
}

bool input_toggle_pressed(slot_t slot)
{
    button_t *b = &toggle_buttons[slot];
    return take(&b->presses, &b->presses_seen);
}
