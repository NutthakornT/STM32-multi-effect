# STM32 Guitar Effects Pedal

A digital guitar effects pedal built on an **STM32F767ZI Nucleo-144** board, developed as a group project for a microcontroller applications course. The overall concept and analog front-end design are inspired by ElectroSmash's open-source [Arduino MEGA Guitar Pedal](https://www.hackster.io/electrosmash/arduino-mega-guitar-pedal-2bc87a) (pedalSHIELD MEGA) — this is a from-scratch STM32 implementation built to understand the underlying analog and digital design, not a direct port.


## Overview

Traditional guitar pedals ("stompboxes") are single-purpose and chained together on a pedalboard, each with its own footswitch. Full digital multi-effect units go the opposite direction — any effect can be assigned to any slot and reconfigured at will. This project sits in between: a fixed number of effect **slots**, each running a specific effect assigned at compile time (not user-reconfigurable), controlled with a footswitch (on/off), a pushbutton (cycle through that effect's parameters), and a rotary encoder (adjust the selected parameter). Effects are chained left to right through a single digital signal path.

The tradeoff is explicit: you lose the ability to reassign or reorder effects without reflashing, and the number of effects is capped by the number of slots — in exchange for a much simpler, more predictable firmware architecture than a true multi-effect processor.

## Current Status

The core analog-to-digital-to-analog signal path is built, debugged, and verified working:

- ✅ Analog input conditioning circuit (coupling, biasing, gain stage, anti-alias filtering) built and validated with a multimeter
- ✅ ADC sampling via DMA, verified over serial (Tera Term) and with STM32CubeMonitor
- ✅ Internal DAC output verified with a generated test tone
- ✅ Full live passthrough: guitar in → ADC → DAC → analog output stage → amp, with a clean, unprocessed guitar tone confirmed by ear
- ✅ ADC sampling locked to a precise 48kHz clock via TIM6, rather than free-running
- ⬜ Effect processing (DSP algorithms) — not yet implemented; the current firmware is a direct passthrough
- ⬜ Multi-slot UI (footswitches, parameter-cycle buttons, rotary encoders) — not yet implemented
- ⬜ OLED display for showing the active parameter/value — not yet implemented
- ⬜ Noise reduction — audible buzz is present and under investigation (see [Known Issues](#known-issues))

## Hardware

**Board:** STM32F767ZI Nucleo-144

### Pin Usage

| Pin | Function | Purpose |
|---|---|---|
| PA3 | ADC1_IN3 | Guitar signal input, from the analog conditioning circuit |
| PA4 | DAC_OUT1 | Audio output, into the output filter/buffer stage |
| PB0 | GPIO Output (LD1) | Onboard LED — debug/test use only |
| PB7 | GPIO Output (LD2) | Onboard LED — debug/test use only |
| PB14 | GPIO Output (LD3) | Onboard LED — debug/test use only |
| PD8 | USART3_TX | ST-Link Virtual COM Port — debug output to Tera Term |
| PD9 | USART3_RX | ST-Link Virtual COM Port |

*(Note: TX/RX above have been corrected from the original notes — PD8 is USART3's TX pin and PD9 is its RX pin on this board's default configuration.)*

### Analog Front End

**Input stage:** guitar signal → AC coupling capacitor → resistor bias network (sets the DC operating point for a single-supply op-amp) → RC low-pass filter (~5kHz corner, tames harshness ahead of sampling) → non-inverting gain stage built around a TL972 op-amp, with a trimmer potentiometer for adjustable gain and a small compensation capacitor for stability → final RC low-pass filter immediately before the ADC pin.

**Output stage:** DAC output → series resistor into a two-pole active (Sallen-Key) low-pass filter, smoothing the DAC's zero-order-hold steps into a clean analog waveform → unity-gain op-amp buffer → DC-blocking capacitor → output jack. This reuses the filter/buffer design from the reference project's PWM-based output stage, with the dual-PWM summing network removed since the STM32's internal DAC doesn't need it.

## Firmware / CubeMX Configuration

**System Clock:** 216 MHz

**ADC1:**
- Clock Prescaler: PCLK2 divided by 8
- Resolution: 12-bit (15 cycles)
- External Trigger Source: TIM6 Trigger Out event (Update Event)
- Trigger Edge: Rising edge
- Continuous Conversion Mode: Enabled (just testing for now, will switch to TIM6 trigger later)
- DMA Continuous Requests: Enabled
- Rank 1 — Channel: 3, Sampling Time: 56 cycles
- NVIC: DMA2 Stream0 global interrupt enabled

**DAC1:**
- Output Buffer: Enabled
- Trigger: None — since values written with `HAL_DAC_SetValue()` are latched to the output immediately, with no separate trigger step needed

**DMA (shared pattern for ADC1):**
- Mode: Circular
- Data Width: Half-word (peripheral and memory)
- Memory increment: Enabled

**TIM6:**
- Prescaler: 0
- Period (ARR): 2249
- Trigger Event Selection (TRGO): Update Event
- Result: 108 MHz / (1 × 2250) = **48 kHz** ADC sample rate

### Signal Flow (current firmware)

1. TIM6 generates a hardware trigger every sample period (≈20.8µs at 48kHz).
2. ADC1 converts on each trigger; its DMA channel writes the result directly into a single `adc_value` variable.
3. On every completed conversion, `HAL_ADC_ConvCpltCallback()` fires and immediately calls `HAL_DAC_SetValue()` with that same value, pushing it straight to the DAC.
4. Net effect: a hardware-timed, near-zero-latency passthrough from ADC input to DAC output, with no effect processing yet inserted between steps 2 and 3.

This structure is intentional — the plan is to insert effect processing between the ADC read and the DAC write once the multi-slot architecture is built, without changing the underlying sample-rate timing.

## Known Issues

- **Audible buzz/noise** — louder than typical for a guitar signal chain. Likely contributors under investigation: missing decoupling capacitors near the op-amp and MCU supply pins, breadboard wiring picking up noise from the nearby MCU's digital switching, and grounding not yet consolidated to a single star point. Some baseline hum is also expected from the guitar's single-coil-style pickups regardless of the circuit.
- **Gain trimmer** may need retuning depending on the specific guitar/pickup used, to avoid clipping on hard picking or excessive noise floor on quiet playing.

## Course Requirements

| Requirement | Status |
|---|---|
| Use interrupts from 2 peripheral modules | **Partially met.** TIM6 → ADC1/DMA currently provides one interrupt-driven chain. A second, independent source (EXTI on the footswitches/encoders, once the UI is built) is planned to fully satisfy this. |
| Use 2 of 3: ADC, PWM, LCD | **Partially met.** ADC is implemented and verified. PWM is intentionally not used (the internal DAC replaces it). An OLED display for the "LCD" requirement is planned but not yet implemented. |

## Roadmap

- [ ] Add decoupling capacitors and clean up grounding to address noise
- [ ] Design and implement the fixed-slot effect architecture (compile-time effect assignment per slot, bypass flags, chained processing)
- [ ] Implement per-slot UI: footswitch (EXTI, on/off), pushbutton (cycle parameters), rotary encoder (adjust value)
- [ ] Add OLED display (I2C) showing the active slot/parameter/value
- [ ] Implement first effect algorithm (distortion/overdrive planned as the simplest starting point)
- [ ] Revisit analog front-end component values if the sample rate or gain staging changes
- [ ] Move from breadboard to a proper enclosure once the core design is stable

## Acknowledgments

- Analog front-end concept and overall project inspiration: [ElectroSmash's Arduino MEGA Guitar Pedal (pedalSHIELD MEGA)](https://www.hackster.io/electrosmash/arduino-mega-guitar-pedal-2bc87a)
