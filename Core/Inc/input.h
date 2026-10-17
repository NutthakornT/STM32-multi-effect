#ifndef INPUT_H
#define INPUT_H

#include <stdint.h>
#include <stdbool.h>
#include "effects.h"

/* Rotary encoders (hardware timer encoder mode) and buttons (sampled at
 * 1 kHz from SysTick, debounced). Each encoder belongs to one slot.
 *
 * Currently wired: one encoder on TIM3 (PB4/PB5) with its push switch on
 * PB8, controlling the Reverb slot. Encoders 1-3 and the 4 on/off buttons
 * are added in Phase 3. */

/* Starts the encoder timers. Call once, after MX_TIMx_Init(). */
void input_init(void);

/* Call from SysTick_Handler (1 kHz): samples and debounces the buttons. */
void input_tick_1ms(void);

/* Encoder steps for `slot` since the last call, with turn-speed acceleration
 * applied (+ = clockwise). 0 if no encoder is wired to that slot yet. */
int32_t input_encoder_steps(slot_t slot);

/* True once per press of the slot's encoder push switch. */
bool input_encoder_pressed(slot_t slot);

#endif /* INPUT_H */
