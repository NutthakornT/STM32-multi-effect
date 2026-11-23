# STM32 Guitar Multi-Effect Pedal

A digital guitar multi-effect pedal built on an **STM32F767ZI Nucleo-144** board, developed as a group project for a microcontroller applications course. The overall concept and analog front-end design are inspired by ElectroSmash's open-source [Arduino MEGA Guitar Pedal](https://www.hackster.io/electrosmash/arduino-mega-guitar-pedal-2bc87a) (pedalSHIELD MEGA). This is a from-scratch STM32 implementation built to understand the underlying analog and digital design, not a direct port.

## Overview

Traditional guitar pedals ("stompboxes") are single-purpose and chained together on a pedalboard, each with its own footswitch. Full digital multi-effect units go the other way: any effect in any slot, in any order. This project sits in between, with a pedalboard-like layout and the flexibility to swap effects:

- **4 effect slots**, chained left to right, like four pedals on a board.
- **10 effects** to choose from: distortion, chorus, delay, reverb, fuzz, overdrive, noise gate, phaser, flanger and tremolo. Any effect can go in any slot.
- **Per slot:** a rotary encoder to adjust the selected parameter, the encoder's push switch to step through parameters (or hold it to change the slot's effect), and a separate on/off button.
- **A 320×240 colour LCD** shows all four slots, their settings, and input/output clip indicators.

Audio runs entirely in interrupts at the highest priority, so the display and controls can never cause a glitch in the sound.

## Status

The project is complete and running on a soldered PCB.

- ✅ Analog input conditioning and output stages (gain stage, anti-alias and reconstruction filters, output volume)
- ✅ Hardware-timed audio: ADC at 288 kHz (6× oversampled), DAC at 48 kHz, double-buffered DMA, about 1.3 ms latency
- ✅ Ten effects with real-unit parameters (dB, Hz, ms, %, s), smoothed so changes never click
- ✅ Four assignable slots: hold an encoder for 2 s to choose any effect for that slot; effects swap between slots without pops
- ✅ ILI9341 LCD user interface: four effect columns, parameter paging, clip indicators, full-screen effect menu
- ✅ Four rotary encoders (hardware timer encoder mode) with push switches, and four on/off buttons (EXTI interrupts)
- ✅ DSP load measurement (DWT cycle counter): about 29% peak with all four slots running
- ✅ Moved from breadboard to a soldered PCB
- ⚠️ Audible background noise remains on the PCB; gain staging keeps it low (see [Noise](#noise))
- ⬜ Settings are not saved between power cycles yet (see [Roadmap](#roadmap))

## How to Use

| Control | Action |
|---|---|
| Turn a slot's encoder | Change the highlighted parameter. Turning faster moves in bigger steps |
| Short press the encoder | Highlight the next parameter. Effects with more than 3 parameters show "1 OF 2" and move to the next page |
| Hold the encoder for 2 s | Open the effect menu for that slot. Turn to choose, press to confirm. Choosing an effect that is already in another slot swaps the two slots. CANCEL (or choosing the current effect) leaves without a change |
| Press a slot's on/off button | Switch that slot on or off (10 ms crossfade, no pop). Works even while the menu is open |

At power-up the slots hold **Distortion, Chorus, Delay and Reverb**, all switched on, with default settings. Each effect keeps its own settings when moved to another slot; on/off belongs to the slot.

The **IN** and **OUT** boxes in the screen header light red for 300 ms whenever the input or output clips. Use IN to set the input gain trimmer, OUT to spot settings that are too loud.

## Hardware

**Board:** STM32F767ZI Nucleo-144 (Cortex-M7, 216 MHz, 2 MB flash, 512 KB RAM)

**Display:** ILI9341 320×240 colour LCD over SPI

**Controls:** 4 EC11-style rotary encoders with push switches, 4 push buttons (on/off)

### Pin Usage

All buttons are active low (pressed = connected to GND) with internal pull-ups. A printable version of these tables is in [`Pin_Assignments.pdf`](Pin_Assignments.pdf).

**Audio**

| Pin | Function | Purpose |
|---|---|---|
| PA3 | ADC1_IN3 | Guitar input, from the analog input stage |
| PA4 | DAC_OUT1 | Audio output, into the analog output stage |

**LCD (SPI5)**

| Pin | Function | Purpose |
|---|---|---|
| PF7 | SPI5_SCK | 27 Mbit/s |
| PF8 | SPI5_MISO | |
| PF9 | SPI5_MOSI | |
| PC8 | GPIO output | CS (chip select) |
| PC9 | GPIO output | DC (data/command) |
| PC10 | GPIO output | RST (reset) |

**Encoders and buttons** (slots left to right)

| Slot | Encoder timer | CLK / A | DT / B | Push switch | On/off button |
|---|---|---|---|---|---|
| 1 | TIM1 | PE9 | PE11 | PF13 | PE15 |
| 2 | TIM3 | PB4 | PB5 | PB8 | PE14 |
| 3 | TIM4 | PD12 | PD13 | PF14 | PE12 |
| 4 | TIM8 | PC6 | PC7 | PF15 | PE10 |

Encoder modules are powered from 3V3, not 5V, so their pull-up resistors can't put 5 V on the STM32 inputs.

**Debug and unused**

| Pin | Function | Purpose |
|---|---|---|
| PD8 / PD9 | USART3_TX / RX | ST-Link virtual COM port, 115200 baud (debug output) |
| PA13 / PA14 | SWDIO / SWCLK | Programming and debugging |
| PB0, PB7, PB14 | GPIO output | Onboard LEDs LD1–LD3; configured, not used |
| PE2–PE6 | GPIO | Touchscreen pins (T_IRQ, T_CLK, T_MISO, T_MOSI, T_CS); configured, not used |

### Analog Front End

**Input stage:** guitar signal → AC coupling capacitor → resistor bias network (sets the DC operating point for a single-supply op-amp) → RC low-pass filter (~5 kHz corner, tames harshness ahead of sampling) → non-inverting gain stage built around a TL972 op-amp, with a trimmer potentiometer for adjustable gain and a small compensation capacitor for stability → final RC low-pass filter immediately before the ADC pin.

**Output stage:** DAC output → series resistor into a two-pole active (Sallen-Key) low-pass filter, smoothing the DAC's zero-order-hold steps into a clean analog waveform → unity-gain op-amp buffer → DC-blocking capacitor → volume potentiometer → output jack. This reuses the filter/buffer design from the reference project's PWM-based output stage, with the dual-PWM summing network removed since the STM32's internal DAC doesn't need it. The volume potentiometer is part of the gain-staging approach described in [Noise](#noise).

## Firmware Architecture

### Source files

| File | What it does | Runs in |
|---|---|---|
| `main.c` | Start-up, audio buffers, `process_block()` (6× averaging, calls the effect chain), DSP load meter, UART debug line | Start-up, audio interrupt, main loop |
| `effects.c` / `.h` | The 10 effects, the 4-slot chain, parameter smoothing, on/off crossfades, effect swapping | Audio interrupt (swaps start from the main loop) |
| `params.c` / `.h` | Parameter table (names, units, ranges, curves, defaults), 0–100 knob steps, slot assignment | Main loop |
| `input.c` / `.h` | Encoders, push switches, on/off buttons, debouncing, long-press timer, EXTI/TIM2 callbacks | SysTick, EXTI, TIM2 interrupts, main loop |
| `ui.c` / `.h` | Screen layout, drawing, number formatting, effect menu, clip indicators | Main loop |
| `ili9341.c` / `.h`, `5x5_font.h` | LCD driver: SPI commands, rectangles, text | Main loop |
| `stm32f7xx_it.c` | Interrupt handlers (CubeMX); SysTick calls `input_tick_1ms()` | Interrupts |
| `tim.c`, `adc.c`, `dac.c`, `dma.c`, `gpio.c`, `spi.c`, `usart.c` | Peripheral setup generated by CubeMX from `MAD_Project.ioc` | Start-up |

Hand-written code in CubeMX-generated files sits inside `/* USER CODE BEGIN */ ... /* USER CODE END */` blocks, so regenerating from the `.ioc` keeps it.

### Interrupts

Lower number = higher priority. Audio can interrupt everything else; the main loop (display) runs only when no interrupt needs the CPU.

| Interrupt | Priority | ISR → callback | What it does |
|---|---|---|---|
| DMA2 Stream0 (ADC DMA) | 0 | `DMA2_Stream0_IRQHandler` → `HAL_ADC_ConvHalfCpltCallback` / `HAL_ADC_ConvCpltCallback` (`main.c`) | Half of the ADC buffer is full: run `process_block()` |
| DMA1 Stream5 (DAC DMA) | 0 | `DMA1_Stream5_IRQHandler` | Enabled by CubeMX; no callback is used |
| EXTI15_10 (PE10/12/14/15) | 5 | `EXTI15_10_IRQHandler` → `HAL_GPIO_EXTI_Callback` (`input.c`) | Falling edge on an on/off button: wakes its debounce |
| TIM2 | 6 | `TIM2_IRQHandler` → `HAL_TIM_PeriodElapsedCallback` (`input.c`) | Encoder button held for 2 s: long press |
| SysTick (1 kHz) | 15 | `SysTick_Handler` → `input_tick_1ms()` (`input.c`) | HAL millisecond tick and button debouncing |

The main loop and the interrupts share data without locks: the main loop writes 32-bit target values (atomic on the Cortex-M7) that the audio code reads once per block, and button interrupts only increment counters that the main loop compares against its own copy.

### Start-up sequence

1. MPU and instruction cache, HAL, 216 MHz clock, CubeMX peripheral init.
2. Start the DWT cycle counter (DSP load budget: 216 MHz / 48 kHz × 32 = 144,000 cycles per block).
3. `params_init()`: default settings for all 10 effects, default slot layout, all slots on.
4. `ui_init()`: LCD reset (~250 ms) and full screen draw.
5. `input_init()`: start the encoder timers, read button levels, set up TIM2 as the long-press timer.
6. Fill the DAC buffer with mid-scale (silence), start ADC and DAC DMA, then zero and start TIM7 and TIM6 back to back.
7. Main loop: `ui_task()` as often as possible, and a UART debug line every 500 ms.

The first audio block fades in over 50 ms, so power-up doesn't pop.

## Audio Signal Flow

1. TIM6 triggers ADC1 at 288 kHz. DMA writes each conversion into a circular `adc_buf` of two halves, 32 × 6 = 192 raw samples each.
2. Each time a half fills, `HAL_ADC_ConvHalfCpltCallback()` / `HAL_ADC_ConvCpltCallback()` calls `process_block()`.
3. `process_block()` averages every 6 raw samples into one 48 kHz sample (keeping the fractional part for the extra resolution), converts to floats in −1.0 to +1.0, runs `effects_process_block()` over the 32 samples, and writes the result into the matching half of a circular `dac_buf` (2 × 32 samples), clamped to the 12-bit range.
4. TIM7 triggers the DAC at 48 kHz, and DMA feeds it from `dac_buf`.

Both timers are zeroed and started back to back, so they stay phase-locked at exactly 6:1. When the ADC finishes filling one half, the DAC has just moved on to the other half of its buffer, which leaves a full block period (~0.67 ms) to process the half just filled.

- **Latency:** about 2 blocks ≈ 1.3 ms. `BLOCK_SIZE` in `main.c` trades latency against how often the interrupt fires.
- **Filtering:** the 6-sample average reduces random ADC noise by about √6 (≈ 8 dB) and acts as a mild low-pass (about −3.8 dB at 24 kHz). It does not remove hum or buzz already in the audio band.
- **UART debug line** (every 500 ms): the latest averaged ADC value, peak DSP load and overrun count, for example `ADC: 2048  DSP peak: 29%  overruns: 0`.

## Effect Chain

### Slots and effect modules

Each effect is a module of three functions, and each slot runs whichever module it holds:

| Function | When | Job |
|---|---|---|
| `reset()` | Main loop, only while the effect isn't running | Clear its buffers (the delay line alone is 192 KB) |
| `update()` | Once per 32-sample block | Turn smoothed parameters into coefficients; all `powf`/`expf` maths lives here |
| `process()` | Once per sample | Produce one output sample, as cheaply as possible |

For every sample, each of the four slots crossfades between its input and its effect's output: `x += mix * (wet - x)`, where `mix` ramps between 0 (off) and 1 (on) over 10 ms. Switched-off effects keep running, so CPU load doesn't depend on what's on, and a delay or reverb switched back on still has its tail.

### Smoothing

- **Parameter smoothing:** once per block, every parameter moves toward the target the UI set, with a 20 ms time constant (200 ms for delay time, so turning Time glides the echoes like a tape delay).
- **Ramps:** gains, mixes and crossfades change a little every sample across the block, so nothing jumps between two samples (no clicks or "zipper" noise). Each ramp starts exactly where the previous one was meant to end, so rounding errors can't build up.

### Swapping effects

`effects_assign()` changes a slot's effect without pops or race conditions:

1. The main loop asks the audio code to fade the slot to dry (10 ms).
2. The audio code marks the slot idle and stops running its effect.
3. The main loop clears the new effect's buffers, assigns it, and lets it start directly at its saved settings.
4. The slot fades back in, and the new effect's *input* fades in too, so a freshly cleared delay, chorus or flanger doesn't start its first echo mid-waveform.

A swap takes about 12 ms. Each effect has one set of buffers, so an effect can be in only one slot; choosing an effect that is in another slot swaps the two slots.

### The ten effects

Parameters marked *exp* use an exponential knob curve (equal ratios per step), which suits Hz and time values because ears hear ratios.

| Effect | How it works | Parameters (range, default) |
|---|---|---|
| **Distortion** | 100 Hz high-pass (keeps heavy gain tight) → gain → smooth clipping with a rational tanh approximation → one-pole tone low-pass → level | Gain 0–40 dB (30) · Tone 500 Hz–8 kHz exp (2 kHz) · Level −20…+6 dB (−6) |
| **Chorus** | A copy delayed 10 ms ± depth, swept by a triangle LFO, read with linear interpolation, crossfaded with the dry signal | Rate 0.3–8 Hz exp (0.8) · Depth 0.1–5 ms (3.5) · Mix 0–100% (50) |
| **Delay** | 2 s circular buffer of 16-bit samples (192 KB); echo read with interpolation; input + feedback × echo written back; output = dry + mix × echo | Time 10–2000 ms exp (≈300) · Feedback 0–95% (35) · Mix 0–100% (50) |
| **Reverb** | Freeverb: 8 parallel damped comb filters (25–37 ms) into 4 series allpass filters. Size is the decay time: each comb's feedback is `10^(−3L / (fs·T))`, and the output is scaled by `√(1−g²)` so Size changes length, not loudness | Size 0.2–10 s exp (2) · Damping 0–100% (50) · Mix 0–100% (30) |
| **Fuzz** | Very high gain into an asymmetric clipper (positive side hard, negative side softer and lower), like mismatched transistors; a ~40 Hz DC blocker recentres the signal | Gain 20–50 dB (38) · Level −20…+6 dB (−6) |
| **Overdrive** | Gain into a cubic soft clipper `x − x³/3` for a warm, amp-like breakup | Drive 0–24 dB (12) · Level −20…+6 dB (0) |
| **Noise Gate** | Listens to the *clean* input wherever it sits in the chain. Opens above the threshold, closes below half of it after a 50 ms hold (no flutter on fading notes); opens in ~1 ms, fades closed over the release time | Threshold −70…−20 dB (−30) · Release 10–500 ms exp (100) |
| **Phaser** | 4 first-order allpass filters swept 200 Hz–2 kHz by a sine LFO, with feedback, mixed with the dry signal. The coefficient (needs `expf`) is computed per block and ramped across it | Rate 0.05–5 Hz exp (0.5) · Depth 0–100% (100) · Feedback 0–90% (50) · Mix 0–100% (50) |
| **Flanger** | A 0.3–5 ms delay swept by a triangle LFO, with feedback (negative = hollower), mixed with the dry signal for the "jet plane" sweep | Rate 0.05–2 Hz exp (0.25) · Depth 0–100% (80) · Feedback −90…+90% (+60) · Mix 0–100% (50) |
| **Tremolo** | Volume modulated by a sine LFO: `gain = 1 − depth × (0.5 + 0.5·sine)` | Rate 1–15 Hz exp (5) · Depth 0–100% (60) |

The LFOs use a parabolic sine approximation (within ~0.1% of `sinf()`) to keep per-sample cost low.

### Adding a parameter

1. Add its entry to the effect in `effect_defs[]` (`params.c`) and raise `param_count` (up to 8).
2. Add its index to that effect's enum in `effects.h`.
3. Use it in the effect's `update()` in `effects.c`.

The display picks it up automatically, including page "1 OF 2" when there are more than 3.

## User Interface

### Screen layout (320×240)

| Area | Contents |
|---|---|
| Header (top 24 px) | IN and OUT clip indicators |
| 4 columns, 80 px each | One per slot: effect name (in its own colour, grey when off), ON/OFF, then 3 parameter blocks |
| Parameter block | Label, large value with unit, 64 px bar. The selected parameter has a coloured marker |
| Bottom of column | "1 OF 2" page indicator, only for effects with more than 3 parameters |

### How the UI works

- **Input every pass, drawing at most 30 times a second.** Changes set dirty flags; `redraw_dirty()` redraws only what changed, so a fast encoder spin becomes a few redraws instead of dozens.
- **No flicker:** text is drawn over the old text with its own background, and only the leftover strip is cleared.
- **Number formatting by hand** (newlib-nano has no `%f`): about 3 significant digits, Hz → kHz above 1000, whole percentages, at most one decimal for dB, and decimals dropped until value and unit fit the 80 px column.
- **Effect menu:** full-screen list of the 10 effects plus CANCEL, tagged CURRENT / SWAP SLOT n. Other encoders are ignored while it's open; on/off buttons still work. Audio keeps running.

### Input handling

- **Encoders** count in hardware (timer encoder mode, input filter 8), so no turn is ever missed. 4 counts = 1 click. Acceleration: 1 step per click when slow (≥ 50 ms per click), 3 when medium, 8 when fast (< 20 ms). The menu uses raw clicks with no acceleration.
- **Debouncing:** a button's level must hold for 30 ms before it counts.
- **Encoder push switches** are debounced in SysTick. A short press counts on release, so the start of a long hold doesn't also move the selection.
- **Long press:** TIM2 runs as a one-shot timer of exactly 2.000 s (10 kHz count, 20,000 counts), configured in code from `LONG_PRESS_MS` and the real 108 MHz timer clock. When it fires, the release that follows is not also counted as a short press. TIM2 is started and stopped with direct register access, because the HAL's `Start_IT`/`Stop_IT` state isn't safe across two interrupt levels.
- **On/off buttons** are EXTI falling-edge interrupts. An edge only wakes the debounce; a toggle counts once the press is confirmed, followed by a 150 ms lockout. This stops release bounce (also falling edges) from toggling an effect a second time.

### LCD driver (`ili9341.c`)

Based on Matej Artnak's MIT-licensed ILI9341 STM32 driver, trimmed to what the UI needs. Drawing sets an address window (`0x2A`, `0x2B`, `0x2C`) and streams RGB565 pixels over SPI5 at 27 Mbit/s; each text character is sent as one window, roughly 10× faster than per-pixel drawing. Start-up takes about 250 ms. Bugs fixed compared with the original demo driver:

- The colour-burst buffer was half the needed size: odd pixel counts gave garbled colours and a 1-byte stack overrun.
- Its init re-ran `MX_GPIO_Init()` and `MX_SPI5_Init()`, reconfiguring every pin.
- Fill-screen addressed one row and column past the edge.
- 1 ms SPI timeouts failed whenever the audio interrupt paused a transfer (now 100 ms).
- About 1.5 s of start-up delays, cut to the datasheet values.

## Firmware / CubeMX Configuration

**System clock:** 216 MHz from HSI through the PLL. APB1 = 54 MHz (timers 108 MHz), APB2 = 108 MHz (timers 216 MHz).

**CORTEX_M7:**
- CPU ICache: Enabled (required for real-time headroom, see [Performance](#performance-and-the-crackling-fix))
- CPU DCache: Disabled (the DMA buffers rely on it being off)

**Build:** the Debug configuration uses `-O0` for everything except `Core/Src/effects.c`, which has a per-file override to `-O2`. To change it, right-click the file → Properties → C/C++ Build → Settings → MCU GCC Compiler → Optimization.

**ADC1:**
- Clock prescaler: PCLK2 / 4 (27 MHz), 12-bit
- External trigger: TIM6 TRGO (update event), rising edge; continuous conversion disabled
- DMA continuous requests: enabled
- Rank 1: channel 3, sampling time 56 cycles. Conversion time (56 + 12) cycles at 27 MHz ≈ 2.5 µs, inside the 3.47 µs trigger period. Raising the sampling time to 84 cycles or more would make the ADC overrun at 288 kHz.

**DAC1:** output buffer enabled, trigger TIM7 TRGO.

**DMA:**

| | ADC1 | DAC1 |
|---|---|---|
| Stream | DMA2 Stream0 | DMA1 Stream5 |
| Direction | Peripheral → memory | Memory → peripheral |
| Mode | Circular | Circular |
| Data width | Half-word | Half-word |
| NVIC priority | 0 | 0 |

**Timers:**

| Timer | Mode / setting | Role |
|---|---|---|
| TIM6 | Period 374 → 108 MHz / 375 = **288 kHz**, TRGO update | ADC trigger |
| TIM7 | Period 2249 → 108 MHz / 2250 = **48 kHz**, TRGO update | DAC trigger |
| TIM1, TIM3, TIM4, TIM8 | Encoder mode, input filter 8 | Rotary encoders, slots 1–4 |
| TIM2 | Internal clock, update interrupt (priority 6). Prescaler and period are overwritten in `input.c` | 2 s long-press one-shot |

The TIM6/TIM7 ratio (6) must match `OVERSAMPLE_RATIO` in `main.c`.

**SPI5:** full-duplex master, 8-bit, prescaler /4 (27 Mbit/s).

**GPIO:** PC8/PC9/PC10 outputs (LCD CS/DC/RST); PE10/PE12/PE14/PE15 EXTI falling edge with pull-up (EXTI15_10, priority 5); PB8/PF13/PF14/PF15 inputs with pull-up.

**USART3:** 115200 baud, ST-Link virtual COM port.

## Performance and the Crackling Fix

### The problem

Every effect worked on its own and in most combinations, but **chorus + reverb** together produced crackling, distorted-sounding output, which those two effects can't cause by themselves.

### Investigation

1. **Ruled out clipping.** The effect chain was compiled and run on a PC with a simulated plucked-guitar signal near full scale. Chorus + reverb peaked at 0.43, quieter than either effect alone, with no clipped samples.
2. **Counted the work per sample.** Disassembling `effects.c` at `-O0` showed the reverb at roughly 900 instructions per sample and the chorus at about 190 more.
3. **Checked the hardware configuration.** The I-cache was off, the flash ART accelerator and prefetch were off, and the code runs from flash with 7 wait states. Each instruction fetch stalled the CPU.

### Root cause: running out of CPU time

Each 32-sample block must be finished within one block period (~0.67 ms, about 4,500 CPU cycles per sample). Chorus + reverb in a slow `-O0` build with no I-cache took longer than that, so the DAC DMA played a half-buffer that was only partly written, heard as crackling.

### The fix

1. **Enabled the instruction cache** (CubeMX → System Core → CORTEX_M7 → CPU ICache). It only caches code, never data, so it's safe with the DMA buffers. This brought the load under the limit, but chorus + delay + reverb still peaked at **92%**.
2. **Compiled `effects.c` at `-O2`** with a per-file override. Peak load dropped to **19%** at the time. With the final four-slot chain (all four slots always running) it measures about **29%**.

### Measuring DSP load

`process_block()` is timed with the Cortex-M7 DWT cycle counter. These globals can be watched in Live Expressions:

| Variable | Meaning |
|---|---|
| `dsp_cycles_peak` | Worst-case CPU cycles for one block since power-up |
| `dsp_load_peak` | The same, as a percentage of the block's time budget |
| `dsp_overruns` | Blocks that took longer than the budget (each one is an audible glitch) |

Keep the peak under about **70–75%** to leave headroom for the UI and interrupt jitter. The first blocks after power-up run with a cold I-cache and can inflate the peak slightly; reset the two peak variables to 0 in the debugger to see the steady-state value.

### Memory

| What | Size |
|---|---|
| Delay line (2 s of 16-bit samples) | 192 KB |
| Reverb buffers | 55 KB |
| Chorus and flanger buffers | 4 KB |
| **Total RAM** | **≈ 250 KB of 512 KB** |
| Program (flash) | ≈ 48 KB of 2 MB |

## Noise

The output has more noise than is typical for a guitar signal chain, and it is still present on the finished PCB.

### Findings

On the breadboard prototype, missing decoupling capacitors and the guitar's pickups were ruled out, and investigation pointed to three likely sources:

1. **The ADC / digital section.** Changing the input stage's gain with the trimmer had no effect on the noise level, so the noise entered *after* the gain stage. The output stage was tested in isolation and was clean, leaving the ADC → MCU → DAC section as the most likely point of entry.
2. **Bus grounding instead of star grounding.** The circuit shared the breadboard's ground rail; a single-point (star) ground is much less prone to noise.
3. **Jumper wire and breadboard quality.** Long jumpers and breadboard contacts can pick up and couple noise.

Points 2 and 3 were the reason for moving to a PCB. **The move did not remove the noise**, so breadboard wiring and contacts were not the main cause. That leaves the ADC → MCU → DAC section (point 1) as the leading suspect.

### Mitigation

Listed in order of impact. Gain staging does most of the work; oversampling adds a small improvement on top.

- **Gain staging.** The input trimmer is set to the highest gain possible without clipping, so the guitar signal is as large as possible relative to the noise when it reaches the ADC. A volume potentiometer after the final DC-blocking capacitor then brings the overall level back down, leaving a much better signal-to-noise ratio. Use the **IN** clip indicator to find the highest clean setting.
- **6× oversampling** averages out random ADC noise. Verified on hardware: a small but audible improvement, much less than gain staging, since averaging doesn't remove hum or buzz in the audio band.
- **Noise Gate** effect (selectable in any slot) mutes the remaining hiss between notes.

### Possible next steps

Not tried yet. These target the ADC / digital section, since the layout change ruled out the wiring:

- **Cleaner analog supply and reference.** On the Nucleo board the ADC and DAC reference (VREF+/VDDA) shares the digital 3.3 V supply, so switching noise from the MCU can ride straight into every conversion. Filtering VDDA or using a separate low-noise reference would test this.
- **External audio codec.** A dedicated codec over I2S/SAI (typically 16–24-bit, with its own analog supply) instead of the internal 12-bit ADC and DAC. This is the usual fix in commercial digital pedals.

## Known Limitations

- **Settings are not saved.** Every power-up starts from the defaults. Saving to flash needs dual-bank flash (or external storage): erasing a sector of the single-bank flash the code runs from would stall the audio for hundreds of milliseconds.
- **Encoder modes differ in CubeMX.** TIM3 is set to "Encoder Mode TI1 and TI2" while TIM1, TIM4 and TIM8 are "TI1". `input.c` assumes 4 counts per click. If knobs 1, 3 and 4 ever feel half as responsive as knob 2, set them to "TI1 and TI2" too.
- **One long-press timer.** TIM2 times the most recently pressed encoder button; holding two encoders at once opens the menu only for the last one.
- **Background noise.** Audible noise remains on the PCB; see [Noise](#noise).
- **Loud settings can clip.** Level up to +6 dB and high phaser/flanger feedback can push the output past full scale. It's clamped safely and the OUT indicator shows it.
- **Unused configuration:** the touchscreen pins and onboard LEDs are configured but not used.

## Course Requirements

| Requirement | Status |
|---|---|
| Use interrupts from 2 peripheral modules | **Met.** DMA (ADC/DAC audio, priority 0), EXTI (on/off buttons, priority 5), TIM2 (long press, priority 6) and SysTick (debouncing). See [Interrupts](#interrupts). |
| Use 2 of 3: ADC, PWM, LCD | **Met.** ADC (guitar input, 288 kHz, DMA) and LCD (ILI9341 over SPI5). PWM is intentionally not used; the internal DAC replaces it. |

## Development History

| Stage | What changed |
|---|---|
| Passthrough | ADC → DAC passthrough, timer-triggered at 48 kHz |
| Oversampling | 6× oversampling, block-based double-buffered DMA |
| Effects | Ten effects with hardcoded parameters |
| Crackling fix | I-cache, `-O2` for `effects.c`, DSP load measurement |
| Phase 1 | DSP restructured into slots with real-unit parameters, smoothing, crossfades, 2 s delay, reverb decay time, clip detection |
| Phase 2 | ILI9341 LCD UI with one encoder (driver fixed and sped up) |
| Phase 3 | Four encoders, on/off buttons, parameter paging, assignable slots with the effect menu |
| Interrupts | On/off buttons on EXTI, long press on TIM2 (2 s), with fixes for debounce, timing and release handling |
| PCB | Moved from breadboard to a soldered PCB; the noise level did not change |

`PLAN.md` records the detailed merge plan, design decisions and the bugs found along the way.

## Roadmap

- [x] Oversampled, block-based ADC → DSP → DAC pipeline
- [x] Ten effect algorithms
- [x] Fix crackling from CPU overrun and add DSP load measurement
- [x] Four-slot effect chain with smoothed parameters and pop-free on/off
- [x] LCD UI with four encoders and four on/off buttons
- [x] Assignable slots (effect menu)
- [x] EXTI and timer interrupts for the buttons
- [x] Move from breadboard to a PCB
- [ ] Reduce the remaining noise (filtered analog supply/reference, or an external audio codec; see [Noise](#noise))
- [ ] Save settings, on/off states and slot layout to flash (dual-bank), with a factory reset (hold slot 1's encoder at power-on)
- [ ] SPI DMA for the LCD (frees the main loop during redraws)
- [ ] Move into a proper enclosure
- [ ] Ideas: presets, tap tempo, more parameters per effect (the UI already supports up to 8)

## Acknowledgments

- Analog front-end concept and overall project inspiration: [ElectroSmash's Arduino MEGA Guitar Pedal (pedalSHIELD MEGA)](https://www.hackster.io/electrosmash/arduino-mega-guitar-pedal-2bc87a)
- LCD driver based on Matej Artnak's ILI9341 STM32 driver (MIT License)
- Reverb based on the Freeverb algorithm by Jezar at Dreampoint
