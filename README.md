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
- ✅ ADC and DAC both hardware-timed by timers (TIM6 / TIM7) rather than free-running
- ✅ Ten effects implemented and tested on hardware in `effects.c`: fuzz, overdrive, distortion, noise gate, phaser, flanger, chorus, tremolo, delay and reverb (see [Effects](#effects); parameters hardcoded for now)
- ✅ 6× oversampling (288 kHz ADC, averaged down to 48 kHz output) with block-based DMA processing — verified on hardware, with an audible reduction in noise
- ⬜ Multi-slot UI (footswitches, parameter-cycle buttons, rotary encoders) — not yet implemented
- ⬜ LCD display for showing the active effect/parameter/value — not yet implemented
- 🔄 Noise reduction — audible noise is reduced with gain staging and oversampling; the remaining causes are expected to be fixed by moving to a PCB (see [Known Issues](#known-issues))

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

**Output stage:** DAC output → series resistor into a two-pole active (Sallen-Key) low-pass filter, smoothing the DAC's zero-order-hold steps into a clean analog waveform → unity-gain op-amp buffer → DC-blocking capacitor → volume potentiometer → output jack. This reuses the filter/buffer design from the reference project's PWM-based output stage, with the dual-PWM summing network removed since the STM32's internal DAC doesn't need it. The volume potentiometer is part of the gain-staging approach described in [Known Issues](#known-issues).

## Firmware / CubeMX Configuration

**System Clock:** 216 MHz

**CORTEX_M7:**
- CPU ICache: Enabled (required for real-time headroom, see [Performance](#performance-and-the-crackling-fix))
- CPU DCache: Disabled (the DMA buffers rely on it being off)

**Build:** the Debug configuration uses `-O0` for everything except `Core/Src/effects.c`, which has a per-file override to `-O2`. To change it, right-click the file → Properties → C/C++ Build → Settings → MCU GCC Compiler → Optimization.

**ADC1:**
- Clock Prescaler: PCLK2 divided by 4
- Resolution: 12-bit (15 cycles)
- External Trigger Source: TIM6 Trigger Out event (Update Event)
- Trigger Edge: Rising edge
- Continuous Conversion Mode: Disabled (each conversion is started by a TIM6 trigger)
- DMA Continuous Requests: Enabled
- Rank 1 — Channel: 3, Sampling Time: 56 cycles
- Conversion time: (56 + 12) cycles at 27 MHz ≈ 2.5 µs, inside the 3.47 µs trigger period at 288 kHz. Raising the sampling time to 84 cycles or more would make the ADC overrun at this rate.
- NVIC: DMA2 Stream0 global interrupt enabled

**DAC1:**
- Output Buffer: Enabled
- Trigger: TIM7 Trigger Out event — each TIM7 update latches the next sample to the output and requests the following one from DMA
- NVIC: DMA1 Stream5 global interrupt enabled

**DMA:**

| | ADC1 | DAC1 |
|---|---|---|
| Stream | DMA2 Stream0 | DMA1 Stream5 |
| Direction | Peripheral → memory | Memory → peripheral |
| Mode | Circular | Circular |
| Data width | Half-word | Half-word |
| Memory increment | Enabled | Enabled |

**Timers** (APB1 timer clock = 108 MHz, prescaler 0 on both):

| Timer | Period (ARR) | Rate | Role |
|---|---|---|---|
| TIM6 | 374 | 108 MHz / 375 = **288 kHz** | ADC trigger (6× oversampled input) |
| TIM7 | 2249 | 108 MHz / 2250 = **48 kHz** | DAC trigger (output sample rate) |

Both use TRGO = Update Event. The 2250 / 375 = 6 ratio must match `OVERSAMPLE_RATIO` in `main.c`; change them together.

### Signal Flow (current firmware)

1. TIM6 triggers ADC1 at 288 kHz. DMA writes each conversion into a circular `adc_buf` holding two halves of 32 × 6 = 192 raw samples.
2. Each time a half fills, `HAL_ADC_ConvHalfCpltCallback()` / `HAL_ADC_ConvCpltCallback()` calls `process_block()`.
3. `process_block()` averages every 6 raw samples into one 48 kHz sample (keeping the fractional part for the extra resolution), runs it through `process_chain()` (the effect chain, see [Effects](#effects)), and writes the result into the matching half of a circular `dac_buf` (2 × 32 samples).
4. TIM7 triggers the DAC at 48 kHz, and DMA feeds it from `dac_buf`.

Both timers are zeroed and started back-to-back, so they stay phase-locked at exactly 6:1. When the ADC finishes filling one half, the DAC has just moved on to reading the other half of its buffer, which leaves a full block period (~0.67 ms) to process the half just filled. The DAC buffer starts at mid-scale (2048), so output is silent until the first block is ready.

- **Latency:** about 2 blocks ≈ 1.3 ms. `BLOCK_SIZE` in `main.c` trades latency against how often the interrupt fires.
- **Filtering:** the 6-sample average reduces random (white) ADC noise and acts as a mild low-pass (about −3.8 dB at 24 kHz). It does not remove hum or buzz already present in the audio band.
- **D-cache:** the Cortex-M7 data cache is currently disabled, which this DMA design relies on. If the cache is enabled later, the DMA buffers must be placed in non-cacheable memory (via the MPU) or have cache maintenance applied.

The UART main loop prints a debug line every 100 ms: `adc_value` (the most recent averaged input sample), the peak DSP load and the overrun count, for example `ADC: 2048  DSP peak: 19%  overruns: 0`.

## Effects

All effects live in `Core/Src/effects.c` and work on normalized float samples (−1.0 to +1.0) at 48 kHz. `process_chain()` runs every enabled effect once per sample, in this fixed order:

```
fuzz → overdrive → distortion → noise gate → phaser → flanger → chorus → tremolo → delay → reverb
```

This follows the usual pedalboard order:

- **Gain effects first**, so they distort the clean guitar rather than echoes or modulated sound.
- **Noise gate right after the gain effects**, to cut the hiss they amplify. It decides when to open by listening to the *clean* input, because after distortion a fading note and the noise floor sound about equally loud.
- **Modulation in the middle.**
- **Delay and reverb last**, so their tails aren't distorted, cut off by the gate, or chopped up by the tremolo.

| Effect | How it works | Parameters |
|---|---|---|
| Fuzz | Very high gain into an asymmetric clipper (positive side clips hard, negative side softer), producing a buzzy, near-square wave like a vintage transistor fuzz. A ~40 Hz highpass removes the DC offset the asymmetry creates. | gain (20–200), level |
| Overdrive | Gain into a cubic soft clipper for a smooth, amp-like breakup. | drive (1–8), level |
| Distortion | Cuts bass below ~100 Hz to keep heavy gain tight, then smooth (tanh-style) clipping, then a one-pole tone filter (800 Hz–6 kHz). | gain (10–100), tone (0–1), level |
| Noise gate | Peak envelope follower on the clean input. Opens above the threshold and closes below half of it after a 50 ms hold, so it doesn't flutter on a fading note. Gain fades in over ~1 ms and out over the release time, so there are no clicks. | threshold (linear, 0.03 ≈ −30 dBFS), release (ms) |
| Phaser | Four first-order allpass filters swept exponentially from 200 Hz to 2 kHz by a sine LFO, with feedback, mixed with the dry signal to create moving notches. | rate, depth, feedback (0–0.9), mix |
| Flanger | A very short delay (0.3–5 ms) swept by a triangle LFO, with feedback, for the "jet plane" sweep. Negative feedback gives a hollower sound. | rate, depth, feedback (−0.9–0.9), mix |
| Chorus | A 10–20 ms delay swept by a triangle LFO and mixed with the dry signal, for a shimmering, doubled sound. | rate, depth, mix |
| Tremolo | Volume modulated by a sine LFO. | rate (2–10 Hz), depth (0–1) |
| Delay | 300 ms feedback echo. | feedback (0–0.85), mix |
| Reverb | Freeverb-style: 8 parallel damped comb filters into 4 series allpass filters, with delay lengths scaled to 48 kHz. | size, damp, mix (all 0–1) |

### Configuring effects

Until the UI is built, each effect has an `*_enabled` flag and its parameters in the "Editable parameters" block at the top of `effects.c`. Change them there and reflash. Because `effects.c` is compiled at `-O2`, editing these values live in the debugger may have no effect: nothing in the code writes to them yet, so the compiler is free to treat them as fixed numbers. They will be marked `volatile` when the encoder UI is added (see [Performance](#performance-and-the-crackling-fix)).

### Implementation notes

- **Swept delays:** the chorus and flanger read their delay buffers with linear interpolation between neighbouring samples, so the sweep is smooth rather than "zippery".
- **Cheap maths:** the LFOs use a parabolic sine approximation and the distortion uses a rational tanh approximation instead of `sinf()`/`tanhf()`, to keep per-sample CPU cost low.
- **Memory:** effect buffers take about 115 KB of the 512 KB of RAM, mostly the delay (~56 KB) and the reverb (~55 KB).
- **Levels:** the phaser and flanger resonate at high feedback, boosting some frequencies (up to ~4× at feedback 0.9). With many effects stacked the output can exceed full scale. `float_to_sample()` clamps it, which is heard as clipping, so lower the mix, level or output volume pot if needed.
- **CPU:** there are about 4,500 CPU cycles available per output sample. See [Performance](#performance-and-the-crackling-fix) for how load is measured and kept low.

## Performance and the Crackling Fix

### The problem

Every effect worked on its own and in most combinations, but **chorus + reverb** together produced crackling, distorted-sounding output, which those two effects can't cause by themselves.

### Investigation

1. **Ruled out clipping.** The effect chain was compiled and run on a PC with a simulated plucked-guitar signal near full scale. Chorus + reverb peaked at 0.43, quieter than either effect alone, with no clipped samples. The crackle wasn't a level problem.
2. **Counted the work per sample.** Disassembling `effects.c` at `-O0` showed the reverb at roughly 900 instructions per sample (8 comb filters × ~62 + 4 allpass filters × ~51 + overhead) and the chorus at about 190 more.
3. **Checked the hardware configuration.** The I-cache was off, the flash ART accelerator and prefetch were off, and the code runs from flash with 7 wait states. Each instruction fetch stalled the CPU, so 1,100 instructions cost far more than 1,100 cycles.

### Root cause: running out of CPU time

The DSP runs in blocks of 32 samples, and each block must be finished within one block period (~0.67 ms, about 4,500 CPU cycles per sample). Chorus + reverb in a slow `-O0` build with no I-cache took longer than that. When a block isn't finished in time, the DAC DMA plays a half-buffer that's only partly written, which is heard as crackling. Reverb alone just fit, which is why only the heaviest combination failed.

### The fix

1. **Enabled the instruction cache** (CubeMX → System Core → CORTEX_M7 → CPU ICache). It only caches code, never data, so it's safe with the DMA buffers; the D-cache stays off. This brought the load back under the limit, but with chorus + delay + reverb the peak was still **92%**, too close for comfort.
2. **Compiled `effects.c` at `-O2`** with a per-file override, leaving the rest of the project at `-O0` so it still debugs normally. Optimization keeps values in registers and inlines the small filter functions, so the DSP code becomes several times faster. Peak load dropped to **19%**.

### Measuring DSP load

`process_block()` is timed with the Cortex-M7 DWT cycle counter. These globals can be watched in Live Expressions:

| Variable | Meaning |
|---|---|
| `dsp_cycles_peak` | Worst-case CPU cycles for one block since power-up |
| `dsp_load_peak` | The same, as a percentage of the block's time budget |
| `dsp_overruns` | Number of blocks that took longer than the budget (each one is an audible glitch) |

The peak and overrun count are also printed over UART. As a rule of thumb, keep the peak under about **70–75%** to leave headroom for the UI (encoder, buttons, LCD) and interrupt jitter. The very first blocks after power-up run with a cold I-cache, so they can inflate the peak slightly. Reset `dsp_cycles_peak` and `dsp_load_peak` to 0 in the debugger to see the steady-state value.

### Notes for the encoder UI

- **Mark the parameters `volatile`.** At `-O2` the compiler can treat parameters that the code never writes as constants. Once the encoder writes them this stops being an issue, but marking them `volatile` guarantees the DSP interrupt always reads the latest value written by the encoder interrupt. It also makes live-editing in the debugger work again.
- **Smooth parameter changes.** Sudden jumps in mix, level or delay time can cause clicks or "zipper" noise. Each parameter should glide to its new value over a few milliseconds.
- **No locks needed for single values.** A 32-bit `float` write is atomic on the Cortex-M7, so the DSP can never read a half-written parameter.

## Known Issues

### Audible noise

The output has more noise than is typical for a guitar signal chain. Earlier suspects (missing decoupling capacitors and the guitar's pickups) have been ruled out. Further investigation points to three likely sources:

1. **The ADC / digital section.** Changing the input stage's gain with the trimmer has no effect on the noise level, so the noise must enter *after* the gain stage. The output stage has been tested in isolation and is clean, which leaves the ADC → MCU → DAC section as the most likely point of entry.
2. **Bus grounding instead of star grounding.** The circuit currently shares the breadboard's ground rail. A single-point (star) ground is much less prone to noise, but it can't be implemented properly on a breadboard, so this will have to wait for the move to a PCB.
3. **Jumper wire and breadboard quality.** Long jumpers and breadboard contacts can pick up and couple noise. It's unclear whether this is the smallest contributor or the largest. Like the grounding issue, it should be resolved by moving to a PCB.

### Current mitigation

These are listed in order of impact. Gain staging does most of the work; oversampling gives a smaller but audible improvement on top of it.

- **Gain staging.** The input trimmer is set to the highest gain possible without clipping, so the guitar signal is as large as possible relative to the noise when it reaches the ADC. A volume potentiometer placed after the final DC-blocking capacitor (just before the output jack) then brings the overall level back down. Because the signal was made much larger than the noise first, turning both down together leaves a much better signal-to-noise ratio.
- **6× oversampling** in firmware averages out random ADC noise (see [Signal Flow](#signal-flow-current-firmware)). Verified on hardware: it reduces the noise noticeably, but less than gain staging, as expected since averaging only removes random noise, not hum or buzz in the audio band.
- **Noise gate** effect mutes the remaining hiss between notes (see [Effects](#effects)).
- The gain trimmer may need retuning for a different guitar or pickup to stay just below clipping on hard picking.

## Course Requirements

| Requirement | Status |
|---|---|
| Use interrupts from 2 peripheral modules | **Partially met.** Audio is driven by ADC1's DMA (DMA2 Stream0) interrupts, triggered by TIM6; the DAC side runs on TIM7 + DMA1 Stream5. A second, independent source (EXTI on the footswitches/encoders, once the UI is built) is planned to fully satisfy this. |
| Use 2 of 3: ADC, PWM, LCD | **Partially met.** ADC is implemented and verified. PWM is intentionally not used (the internal DAC replaces it). An LCD display is planned but not yet implemented. |

## Roadmap

- [ ] Move from breadboard to a PCB with a single-point (star) ground to address the remaining noise
- [x] Oversampled, block-based ADC → DSP → DAC pipeline (TIM6/TIM7 + double-buffered DMA)
- [x] Verify oversampling on hardware (noise reduced; gain staging remains the bigger improvement)
- [ ] Design and implement the fixed-slot effect architecture (compile-time effect assignment per slot, bypass flags, chained processing)
- [x] Fix crackling from CPU overrun (I-cache + `-O2` for `effects.c`) and add DSP load measurement
- [ ] Implement per-slot UI: footswitch (EXTI, on/off), pushbutton (cycle parameters), rotary encoder (adjust value), with `volatile` and smoothed effect parameters
- [ ] Add LCD display showing the active slot/parameter/value
- [x] Implement effect algorithms: fuzz, overdrive, distortion, noise gate, phaser, flanger, chorus, tremolo, delay, reverb (hardcoded parameters)
- [ ] Revisit analog front-end component values if the sample rate or gain staging changes
- [ ] Move from breadboard to a proper enclosure once the core design is stable

## Acknowledgments

- Analog front-end concept and overall project inspiration: [ElectroSmash's Arduino MEGA Guitar Pedal (pedalSHIELD MEGA)](https://www.hackster.io/electrosmash/arduino-mega-guitar-pedal-2bc87a)
