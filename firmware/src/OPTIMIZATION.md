# DDFIGHTER — performance optimisation record

Goal: run the game as fast as possible on the **same hardware** (ESP8266 @ 80 MHz,
VGA via 3-bit GPIO DAC + HSYNC/VSYNC, PS/2 keyboard), without changing the video
mode.  All numbers below are measured inside the strict simulator (`sim.wasm`)
by counting `g.frame` over a fixed 80 MHz cycle budget; the strict VGA monitor
stays **locked** at 31.25 kHz / 59.5 Hz throughout.

## Hardware / timing budget

* CPU 80 MHz, 1 instruction = 1 cycle (model).
* One video frame = 525 lines × 2560 cycles = **1 344 000 cycles → 59.5 Hz**.
* VGA is bit-banged: the timer ISR pushes 320 pixels/line to `GPIO_OUT`
  (FRC1 auto-reload, 2560 cyc).  This scan-out costs ~1044 cyc/line →
  **~41 % of the CPU is permanently spent on output**, ~59 % is available to
  the foreground game loop.

So the achievable game rate is `fps ≈ 80e6 × 0.59 / (game cycles per frame)`.

## Baseline (commit `07a0c0c`, before this work)

Fight scene: **16.0 fps** (5 000 000 cycles per game frame).

Profiling (variant builds, ISR disabled to isolate the foreground cost):

| component (title scene) | cycles/frame |
|---|---|
| `bgLine` background decode | ~2 160 000 |
| sprites / HUD | ~500 000 |
| overhead (framebuffer clear + PS/2 polling) | ~350 000 |
| total | ~2 963 000 |

`bgLine` decoded every tile from CHR on every scanline, with a per-pixel
palette indirection, a per-pixel bounds test and two `ps2_poll()` calls per
tile (64/line).

## Optimisations applied (this commit)

1. **`bgLine` fast path** — precompute a per-scene palette table `bgLUT[p*4+v]`
   (folds `ddf_nesMap` + palette), drop the per-pixel bounds test (the 256-wide
   background is always fully on-screen), and move the PS/2 polling out of the
   hot loop.
   *game cost 2 963k → 1 702k.*

2. **Static background, packed once** — the background is identical every frame,
   so decode the whole scene **once** into a 2 bit/pixel buffer
   (`bgpack[240][64]`, 15 KB) when the scene/character changes, and re-expand it
   through `bgLUT` each frame.  Built once, amortised over all following frames.
   *fight cost 1 702k → ~1 420k (no-ISR).*

3. **PS/2 sampled in the ISR** — the scan-out ISR now polls PS/2 once per
   scanline (~2560 cyc), which is far denser than the main loop can manage while
   the ISR steals time; fixes dropped keystrokes at the normal 30 000 cyc/bit
   clock.

4. **Cheap framebuffer clear** — only the 32-px side borders are cleared
   (the background covers x = 32..289), not the whole 320-px row.
   *saves ~340 000 cyc/frame.*

5. **HUD early-out** — `drawHUD()` returns immediately unless the current
   scanline is in the HUD bands (rows 16..39 / 64..71), so its setup
   (`barTiles`, name text, ~40 tile calls) only runs where it draws.
   *saves ~200 000 cyc/frame.*

`linker.ld` DRAM region grew 0x14000 → 0x17000 to hold the 15 KB packed
background (fits real ESP8266 user RAM; ~4 KB stack remains).

## Results

| build | game compute (no ISR) | game fps (with ISR) | video |
|---|---|---|---|
| baseline `07a0c0c` | 2 963k | **16.0 fps** | 59.5 Hz |
| + bgLine fast path | 1 702k | 27.3 fps | 59.5 Hz |
| + packed background | ~1 420k | 32.3 fps | 59.5 Hz |
| + cheap clear + HUD early-out | **830k** | **56.0 fps** | 59.5 Hz |

**Net: 16.0 → 56.0 fps (≈3.5×)** at the same 80 MHz / same VGA mode, monitor
locked.  At 56 fps the game updates nearly every video field (59.5 Hz), i.e.
it is now essentially display-rate limited.

## Remaining floor

* The bit-banged VGA scan-out is an irreducible ~41 % of the CPU at this
  resolution/line-rate; it does not cap fps directly but is the reason the
  foreground only gets ~59 % of the core.
* Sprites/HUD (~0.6 M) are now the largest single foreground cost; the
  background is down to ~0.35 M.  Further gains would need dirty-rectangle
  sprite updates (redraw only the rows a sprite touched) rather than a full
  per-line render.

## How the numbers were measured

Node harness over `sim/sim.wasm`: load `firmware/ddfighter.img`, hold START
twice to reach the fight, then count `g.frame` increments over a fixed cycle
budget (`firmware/src` symbol `g` + offset 56).  ISR-on gives wall-clock fps;
ISR-off variants isolate pure foreground cost.  Profiling variants disable
`bgLine` / the sprite draws to attribute cost.
