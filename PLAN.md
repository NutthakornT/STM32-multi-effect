# UI Merge Plan: LCD + Rotary Encoders into MAD_Project

This plan merges the `display_test` demo (ILI9341 LCD + rotary encoder) into MAD_Project. It follows the display design document, with the corrections and decisions listed below.

**Guiding rules**

- Fix every software and design bug found during the merge.
- Effect processing performance comes first. The UI is allowed to be slow.
- The final hardware has 4 rotary encoders (with push switches) and 4 external toggle buttons.

---

## 1. Control scheme (confirmed)

There are 4 fixed slots, left to right: **Distortion, Chorus, Delay, Reverb**. Each slot has:

| Control | Action |
|---|---|
| Rotary encoder (turn) | Edits the slot's selected parameter: ~100 steps (0–100), 3-level acceleration, clamped at both ends |
| Encoder push switch | Cycles the slot's parameters 1 → 2 → 3 → 1 |
| External button | Toggles the effect on/off |

- Each column has its own selected parameter, so 4 selection markers are visible at once. This replaces the demo's single 16-stop cycle.
- Selection persists until that encoder is pushed again, and resets to parameter 1 at boot.
- **Design change from the doc:** buttons have no physical position, unlike toggle switches. On/off is therefore **saved with the other settings**, instead of "the switches decide at boot".

**Noise gate:** stays in `effects.c` and in the chain, but is **disabled** (`gate_enabled = false`) and not shown in the UI. To be revisited later.

The other effects (fuzz, overdrive, phaser, flanger, tremolo) also stay in `effects.c` and in the chain in pedalboard order, disabled by hardcoded flags and not shown in the UI, for future slot assignment. At `-O2` the disabled effects are compiled out, so they cost no CPU.

---

## 2. Bugs to fix during the merge

### Software bugs (from `display_test`)

| # | Bug | Fix |
|---|---|---|
| 1 | Negative Level values ("-20.0 dB", 5 characters) put the unit past the column edge (x+82 > x+80); the character background erases the divider line, which is never redrawn | Check the value + unit width; show whole dB below −10 dB |
| 2 | Button pin PB8 is `GPIO_NOPULL`, though the code assumes a pull-up, so the input can float | Internal pull-up on all button pins |
| 3 | TIM3 is in `TIM_ENCODERMODE_TI1` (one channel), but `ENC_COUNTS_PER_DETENT = 4` assumes `TI12` | Use `TI12` on all encoders (both channels, better noise rejection); verify the counts per click |
| 4 | LCD driver uses 1 ms SPI timeouts; HAL fails the transfer if the 1 ms tick advances, which will happen randomly once the audio interrupt preempts it | Raise the timeouts (or use `HAL_MAX_DELAY`) |
| 5 | SPI5 prescaler /2 gives 54 Mbit/s on MAD_Project's 108 MHz APB2, far above the ILI9341's rating | Prescaler /4 → 27 Mbit/s |
| 6 | Debug `printf` on every encoder move blocks on UART | Remove |
| 7 | LCD init waits ~1.5 s (`HAL_Delay(1000)` + 200 + 200 + 120 ms) | Reduce to datasheet minimums (~150 ms total) |
| 8 | Demo enables ETH and USB OTG from the Nucleo template | Don't copy them over (the touchscreen pins are kept by choice) |
| 9 | `ILI9341_Draw_Colour_Burst()` sized its buffer as `Size` bytes instead of `Size × 2`: odd pixel counts garbled colours (black/white hide it) and wrote 1 byte past a stack buffer (found in Phase 2) | Rewritten with a fixed, even-sized buffer |
| 10 | `ILI9341_SPI_Init()` re-ran `MX_GPIO_Init()` and `MX_SPI5_Init()`, re-configuring every pin (found in Phase 2) | Removed; CubeMX init is used as-is |
| 11 | `ILI9341_Fill_Screen()` addressed one row and column past the edge (found in Phase 2) | Uses width − 1 / height − 1 |
| 12 | Text drawn one pixel at a time, each with its own address window (found in Phase 2) | Each character sent as one burst |
| 13 | Buttons sampled from SysTick would read unclocked GPIO (all low = "pressed") before `MX_GPIO_Init()` runs (found in Phase 2) | Sampling starts only after `input_init()`, from the real pin level |

### Design issues (from the design doc)

| # | Issue | Fix |
|---|---|---|
| 1 | Only Time and Rate use an exponential curve; with a linear 500 Hz–8 kHz Tone, ~80% of the knob's travel sits above 2 kHz | Exponential curve for every Hz or seconds parameter: Tone, Rate, Time, Size |
| 2 | Erasing a flash sector takes hundreds of ms, and the single-bank F767 can't fetch code from flash during the erase; the audio interrupt runs from flash, so saving would cause **audio dropouts** | Dual-bank flash (option byte `nDBANK`), settings stored in bank 2 (read-while-write); rotating save slots so erases are rare |
| 3 | On/off was going to come from the switches at boot, but buttons have no physical state | Save on/off with the other settings |
| 4 | Level up to +6 dB can clip the output, but the header only shows input clipping | Add an output clip indicator next to the input one |
| 5 | With Size as a decay time, long decays pile up energy in the reverb's comb filters, so Size also acts as a volume knob (found while testing Phase 1) | Scale the reverb output by sqrt(1 − g²) relative to Freeverb's typical setting; loudness now varies only ~6 dB across 0.2–10 s |

---

## 3. Audio parameters

| Slot | Parameter | Range | Curve | DSP conversion |
|---|---|---|---|---|
| Distortion | Gain | 0–40 dB | linear in dB | → ×1 to ×100 |
| | Tone | 500 Hz–8 kHz | exponential | one-pole lowpass coefficient |
| | Level | −20 to +6 dB | linear in dB | → linear gain |
| Chorus | Rate | 0.3–8 Hz | exponential | LFO phase increment |
| | Depth | 0.1–5 ms | linear | sweep ± depth around a fixed 10 ms base delay |
| | Mix | 0–100% | linear | |
| Delay | Time | 10–2000 ms | exponential | read position, smoothed slowly (~200 ms) |
| | Feedback | 0–95% | linear | |
| | Mix | 0–100% | linear | |
| Reverb | Size | 0.2–10 s (decay time) | exponential | per-comb feedback = 10^(−3·L / (fs·T)), always < 1 |
| | Damping | 0–100% | linear | |
| | Mix | 0–100% | linear | |

- Each parameter is stored as a step index 0–100 (`uint8_t`). A table converts it to real units for the DSP and to text for the display. With 100 steps, the exponential Time curve moves about 5.4% per click.
- **Delay buffer:** 2 s = 96,000 samples, stored as **16-bit integers (192 KB)** instead of floats (384 KB, doesn't fit). 16-bit is still finer than the 12-bit ADC, so the difference is inaudible.
- **RAM:** about 260 KB of 512 KB for the effects in total.

---

## 4. Real-time design (effect processing first)

### Priorities

| Task | Where | Priority |
|---|---|---|
| Audio (ADC/DAC DMA, effects) | DMA interrupt | 0 (highest) |
| Button sampling + debounce, 8 buttons | 1 kHz in SysTick handler | 15 (lowest), a few cycles each |
| Encoder counting | Hardware timer encoder mode | No CPU time |
| LCD drawing, parameter conversion, saving | Main loop | Never delays audio |

### DSP side

- **Expensive maths once per block, not per sample.** Conversions that need `powf`/`expf` (dB to gain, seconds to comb feedback, Hz to coefficients) run once per 32-sample block, or only when a value changes. The per-sample loop stays as cheap as it is now.
- **UI → DSP handoff:**
  - The UI writes target values into a `volatile` table.
  - The DSP smooths toward them with a ~20 ms time constant (delay time slower, ~200 ms).
  - Gains and mixes ramp across each block to avoid zipper noise.
  - No locks are needed, because single 32-bit writes are atomic on the Cortex-M7.
- **Bypass:** a 10 ms dry/wet crossfade per slot. All 4 effects always run, so CPU load is the same with effects on or off, and the DSP load counter always shows the worst case.
- **Target:** DSP peak load below 70% with all 4 slots running.

### UI side

- **Dirty flags:** input marks what changed; the main loop redraws only those regions, at most 30 times per second. A fast encoder spin becomes one redraw instead of dozens.
- **Blocking SPI is acceptable:** it only slows the UI, never the audio. SPI DMA (DMA2 Stream 4 or 6, no clash with the ADC on Stream 0) is optional and comes last. The D-cache is off, so DMA needs no cache maintenance.
- **Faster text (optional):** the driver sends text one pixel at a time (an address window per pixel). Drawing each character as one burst makes text roughly 10× faster.

---

## 5. Pin allocation (proposal)

To be checked against the Nucleo-144 user manual (UM1974) for solder bridges and onboard connections before wiring.

| Function | Pins | Notes |
|---|---|---|
| LCD SPI5 | PF7 SCK, PF8 MISO, PF9 MOSI | Same as the demo, prescaler /4 |
| LCD control | PC8 CS, PC9 DC, PC10 RST | Same as the demo |
| Encoder 1 (Distortion) | TIM1: PE9 CH1 / PE11 CH2 | Encoder mode TI12, input filter |
| Encoder 2 (Chorus) | TIM3: PB4 CH1 / PB5 CH2 | Same as the demo |
| Encoder 3 (Delay) | TIM4: PD12 CH1 / PD13 CH2 | |
| Encoder 4 (Reverb) | TIM8: PC6 CH1 / PC7 CH2 | |
| Encoder push switches | Distortion PF13, Chorus PB8, Delay PF14, Reverb PF15 | Input, pull-up (PB8 kept from the demo) |
| On/off buttons | Slot 1 PE15, Slot 2 PE14, Slot 3 PE12, Slot 4 PE10 | Input, pull-up |

No clashes with the existing project: audio uses PA3 (ADC), PA4 (DAC), TIM6, TIM7, DMA2 Stream0 and DMA1 Stream5; the debug UART uses PD8/PD9.

**CubeMX:** the pins and timers above are configured in CubeMX by hand (hand-editing `.ioc` files is risky). All code goes inside `USER CODE` sections so regeneration keeps it.

---

## 6. File structure

| File | Contents |
|---|---|
| `Core/Src/effects.c` | DSP: the effects, the 4-slot chain, smoothing, bypass crossfades, per-block coefficient updates |
| `Core/Src/params.c` | Parameter table: ranges, curves, step index ↔ real units, text formatting |
| `Core/Src/ui.c` | Screen layout, drawing, dirty-region tracking, 30 Hz redraw limit |
| `Core/Src/input.c` | Encoder reading with acceleration, button debounce |
| `Core/Src/storage.c` | Flash save/restore, checksum, rotating slots (phase 5) |
| `Core/Src/ili9341.c` | LCD driver from the demo (MIT), trimmed and with the fixes above. Kept in `Core/` so no project include paths need changing |

---

## 7. Phases

Each phase is testable on its own before the next one starts.

### Phase 1: DSP restructure (no UI yet) — done, tested on hardware

- 4-slot parameter table in real units; per-block coefficient updates; smoothing.
- Bypass crossfades.
- 2 s 16-bit delay; reverb decay time in seconds; chorus depth in ms.
- Input and output clip detection (flags for the UI).
- Boot: output muted until ready, then a 50 ms fade-in.
- Noise gate kept in the chain, disabled.
- **Check:** DSP peak load with all 4 slots running stays below 70%.

### Phase 2: LCD + UI with one encoder — done, tested on hardware

- Move the ILI9341 driver and the UI into MAD_Project with the software fixes from section 2.
- Use the existing TIM3 encoder only, to check the merge before adding hardware. It drives the Reverb slot (always on); the other 3 columns are drawn but not editable yet.
- The input/output clip indicators (planned for Phase 4) are already in, since they were only a few lines.
- **Check:** audio stays clean (no overruns) while the screen redraws.

### Phase 3: 4 encoders + 8 buttons — done, tested on hardware

- On/off buttons register on press-down (instant, like a footswitch) and keep working while the effect menu is open.

- All 4 effects start ON at power-up (until Phase 5 restores the saved state).
- Parameter paging for effects with more than 3 parameters (up to 8 per effect): the display shows 3 per page, the encoder push moves to the next page after the last visible parameter, and an "n OF m" indicator appears at the bottom of the column. All current effects have 3, so no indicator shows yet.

- Configure TIM1/3/4/8 and the 8 button pins in CubeMX.
- Per-column selection via encoder pushes; on/off via the external buttons.

### Phase 3b: Assignable slots (effect menu) — done, tested on hardware

Scope expansion: any of the 10 effects can be placed in any slot.

- **Menu:** hold a slot's encoder for 2 s (timed by TIM2) → full-screen list of all effects (CURRENT / SWAP SLOT n tags, CANCEL at the bottom). Turn to move (no acceleration), push to choose. Short presses now register on release, so the start of a long press doesn't also change the parameter selection.
- **One effect per slot:** each effect has one set of buffers (the delay line alone is 192 KB), so choosing an effect that's in another slot swaps the two slots.
- **Chain order = slot order** (left to right), like a pedalboard; the noise gate still listens to the clean input wherever it's placed.
- **DSP:** each effect is a module (reset / once-per-block update / per-sample process); slots run whichever module they hold. Phaser's per-sample `expf` moved to block rate. Fuzz, overdrive, noise gate, phaser, flanger and tremolo got real parameters (phaser and flanger have 4, so they use the page indicator).
- **Swap without pops:** the slot fades to dry (10 ms), the main loop clears the new effect's buffers once the DSP reports the slot idle, then the slot fades back in with the effect's *input* also faded in (so delay-based effects don't start their first echo mid-waveform). Tested on PC with simulated audio running during the swap: ~12 ms per swap, no added clicks.
- **Settings follow the effect** to its new slot; the slot assignment will be saved in Phase 5.
- CPU (PC measurement, relative): the heaviest combinations cost within ~2% of the default chain.

### Phase 3c: Interrupt-driven buttons — done, tested on hardware

- On/off buttons moved to EXTI (falling edge, EXTI15_10, priority 5). The edge only wakes the 30 ms debounce; a toggle counts once the press is confirmed, so release bounce can't toggle a second time.
- Encoder long press timed by TIM2 as a 2 s one-shot (priority 6), configured in code from `LONG_PRESS_MS` and the real 108 MHz APB1 timer clock. Bugs fixed on the way: the EXTI flag was never consumed, the CubeMX TIM2 values gave 4 s instead of 2 s, and the release after a long press also counted as a short press (closing the menu immediately).

### Phase 4: UI polish — mostly done

- Done: dirty-region redraws, the 30 Hz redraw limit, faster text, input/output clip indicators.
- Not done: SPI DMA for the LCD; the "SAVED" tag waits for Phase 5.


- Dirty-region redraws, the 30 Hz redraw limit, faster text.
- Input/output clip indicators and the "SAVED" tag in the header.

### Phase 5: Settings storage + boot — not started

- Dual-bank flash, settings in bank 2, rotating slots with a checksum.
- Auto-save ~2 s after the last change; restore at boot (including on/off).
- Factory reset: hold Slot 1's encoder push at power-on.
- Full boot sequence: black screen first, muted output, optional splash, 50 ms fade-in.

---

## 8. Open items

| Item | Status |
|---|---|
| Noise gate | Resolved: one of the 10 assignable effects (Phase 3b) |
| Pin allocation | Final; wired on the PCB. Push switches PF13/PB8/PF14/PF15, on/off buttons PE15/PE14/PE12/PE10 (see README) |
| Input/output level | Hardware trim pot for now; software gain / master volume later (doc Q12) |
| Future ideas | Unchanged from the design doc (long-press actions, zoom view, presets, tap tempo, etc.) |
