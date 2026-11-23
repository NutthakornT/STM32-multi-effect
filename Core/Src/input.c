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

/* A push button: active low with pull-up, debounced in SysTick (1 kHz).
 *  - Encoder push switches (long_press = true): short presses count on
 *    release; holding LONG_PRESS_MS (timed by TIM2) is a long press.
 *  - On/off buttons (long_press = false): a press counts as soon as it's
 *    confirmed down. Their pins are EXTI falling-edge interrupts, which wake
 *    the debounce; while idle they cost nothing in SysTick. */
typedef struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    bool long_press;

    /* SysTick only */
    bool raw;
    bool stable;
    uint8_t stable_ms;
    uint8_t lockout_ms;         /* on/off buttons: time left before another press counts */
    bool active;                /* on/off buttons: debouncing (woken by EXTI) */

    volatile bool exti_pending; /* set by EXTI: an edge happened, start debouncing */
    volatile bool long_fired;   /* set by TIM2: this hold already counted as long */

    /* incremented by SysTick/TIM2, compared by the main loop */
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

/* Long-press timer (TIM2, one-shot): which slot's encoder button it's
 * timing. One timer serves the most recently pressed encoder button; holding
 * two at once is not a supported gesture. */
#define NO_SLOT 0xFF
static volatile uint8_t long_press_slot = NO_SLOT;

/* ---- Long-press timer (TIM2) ---- */

/* Sets TIM2 up as a one-shot of exactly LONG_PRESS_MS, from the timer's real
 * input clock. (The CubeMX values assumed a 216 MHz timer clock, but TIM2 is
 * on APB1 at 108 MHz, so 21600 x 20000 counts took 4 s, not 2 s.) */
static void long_press_timer_init(void)
{
    uint32_t clock = HAL_RCC_GetPCLK1Freq();
    if ((RCC->CFGR & RCC_CFGR_PPRE1) != RCC_CFGR_PPRE1_DIV1) {
        clock *= 2;   /* APB1 timers run at twice PCLK1 when APB1 is divided */
    }

    __HAL_TIM_DISABLE_IT(&htim2, TIM_IT_UPDATE);
    __HAL_TIM_DISABLE(&htim2);
    __HAL_TIM_SET_PRESCALER(&htim2, clock / 10000U - 1U);       /* 10 kHz = 0.1 ms per count */
    __HAL_TIM_SET_AUTORELOAD(&htim2, LONG_PRESS_MS * 10U - 1U);
    htim2.Instance->CR1 |= TIM_CR1_OPM;                          /* stop by itself after one period */
    htim2.Instance->EGR = TIM_EGR_UG;                            /* load prescaler/period now */
    __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_UPDATE);               /* ...without a pending interrupt */
}

/* Plain register access rather than HAL_TIM_Base_Start_IT/Stop_IT: these run
 * from SysTick while the TIM2 interrupt can preempt, and the HAL's state
 * machine (htim->State) isn't safe to use from two interrupt levels. */
static void long_press_timer_start(slot_t slot)
{
    __HAL_TIM_DISABLE_IT(&htim2, TIM_IT_UPDATE);
    __HAL_TIM_DISABLE(&htim2);
    long_press_slot = (uint8_t)slot;
    __HAL_TIM_SET_COUNTER(&htim2, 0);
    __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_UPDATE);
    __HAL_TIM_ENABLE_IT(&htim2, TIM_IT_UPDATE);
    __HAL_TIM_ENABLE(&htim2);
}

static void long_press_timer_cancel(slot_t slot)
{
    if (long_press_slot != slot) return;   /* timing another button */
    __HAL_TIM_DISABLE_IT(&htim2, TIM_IT_UPDATE);
    __HAL_TIM_DISABLE(&htim2);
    __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_UPDATE);
    long_press_slot = NO_SLOT;
}

/* TIM2 update: the button has been held for LONG_PRESS_MS. Fires while still
 * held, so the menu opens without waiting for release. */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
    if (htim->Instance == TIM2 && long_press_slot != NO_SLOT) {
        button_t *b = &encoder_buttons[long_press_slot];
        b->long_fired = true;   /* so the release isn't also a short press */
        b->long_presses++;
        long_press_slot = NO_SLOT;
    }
}

/* EXTI (falling edge) on the on/off buttons: wake their debounce */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        if (toggle_buttons[s].pin == GPIO_Pin) {
            toggle_buttons[s].exti_pending = true;
        }
    }
}

/* ---- Buttons ---- */

static bool button_down(const button_t *b)
{
    return HAL_GPIO_ReadPin(b->port, b->pin) == GPIO_PIN_RESET;
}

static void button_init(button_t *b)
{
    /* Buttons are active low: pressed = pin pulled to GND = reads 0. Without
     * a pull-up the pin floats when released and picks up noise that looks
     * like random presses. The on/off pins are set up by CubeMX (EXTI with
     * pull-up); for the encoder push pins make sure the internal pull-up is
     * on even if CubeMX was left at "No pull". */
    if (b->long_press) {
        GPIO_InitTypeDef init = {0};
        init.Pin = b->pin;
        init.Mode = GPIO_MODE_INPUT;
        init.Pull = GPIO_PULLUP;
        HAL_GPIO_Init(b->port, &init);
        for (volatile int i = 0; i < 100; i++) { }   /* let the pin settle at its new level */
    }

    /* Start from the real level; a button already held at power-on counts
     * as held "forever", so neither its release nor a long press fires */
    b->raw = b->stable = button_down(b);
    b->long_fired = b->stable;
    b->active = b->stable;     /* on/off: keep watching until it's released */
    b->exti_pending = false;
}

static void button_tick(button_t *b)
{
    if (b->lockout_ms > 0) {
        b->lockout_ms--;
    }

    /* On/off buttons sleep until an EXTI edge wakes them. An edge alone
     * isn't a press -- contacts bounce on release too, and those bounces
     * are falling edges -- so it only starts the same debounce as before.
     * Edges seen while already debouncing are just part of the bounce. */
    if (!b->long_press) {
        bool edge = b->exti_pending;
        b->exti_pending = false;
        if (!b->active) {
            if (!edge) return;
            b->active = true;
        }
    }

    /* Accept a new level only after it has held for BUTTON_DEBOUNCE_MS */
    bool raw = button_down(b);
    if (raw != b->raw) {
        b->raw = raw;
        b->stable_ms = 0;
    } else if (raw != b->stable && ++b->stable_ms >= BUTTON_DEBOUNCE_MS) {
        b->stable = raw;
        if (raw) {
            /* Pressed */
            if (b->long_press) {
                b->long_fired = false;
                long_press_timer_start((slot_t)(b - encoder_buttons));
            } else if (b->lockout_ms == 0) {
                b->presses++;                   /* on/off: react the moment it's down */
                b->lockout_ms = TOGGLE_LOCKOUT_MS;
            }
        } else {
            /* Released */
            if (b->long_press) {
                long_press_timer_cancel((slot_t)(b - encoder_buttons));
                if (!b->long_fired) {
                    b->presses++;               /* released before 2 s: short press */
                }
            } else {
                b->active = false;              /* on/off: back to sleep until the next edge */
            }
        }
    } else if (!b->long_press && raw == b->stable && !raw && b->stable_ms == 0) {
        b->active = false;   /* woken by a glitch, pin never left "released": back to sleep */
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
    long_press_timer_init();
    ready = true;
}

void input_tick_1ms(void)
{
    if (!ready) return;

    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        button_tick(&encoder_buttons[s]);
        button_tick(&toggle_buttons[s]);   /* returns at once unless EXTI woke it */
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
