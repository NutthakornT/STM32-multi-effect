#ifndef INPUT_H
#define INPUT_H

#include <stdint.h>
#include <stdbool.h>
#include "effects.h"

/* Rotary encoders (hardware timer encoder mode) and buttons (sampled at
 * 1 kHz from SysTick, debounced). Each encoder belongs to one slot.
 *
 * Wiring (slots left to right, same order as the display columns):
 *   Slot 1  TIM1  PE9/PE11   push PF13   on/off PE15
 *   Slot 2  TIM3  PB4/PB5    push PB8    on/off PE14
 *   Slot 3  TIM4  PD12/PD13  push PF14   on/off PE12
 *   Slot 4  TIM8  PC6/PC7    push PF15   on/off PE10 */

/* Starts the encoder timers. Call once, after MX_TIMx_Init(). */
void input_init(void);

/* Call from SysTick_Handler (1 kHz): samples and debounces the buttons. */
void input_tick_1ms(void);

/* Encoder steps for `slot` since the last call, with turn-speed acceleration
 * applied (+ = clockwise). For editing values. */
int32_t input_encoder_steps(slot_t slot);

/* Same, but raw clicks without acceleration. For moving through lists. */
int32_t input_encoder_clicks(slot_t slot);

/* True once per short press of the slot's encoder push switch. Short presses
 * register on release, so holding for a long press doesn't also count one. */
bool input_encoder_pressed(slot_t slot);

/* True once when the push switch has been held for 2 seconds. */
bool input_encoder_long_pressed(slot_t slot);

/* True once per press of the slot's on/off button (registers on press-down,
 * so it reacts instantly, like a footswitch). */
bool input_toggle_pressed(slot_t slot);

#endif /* INPUT_H */
