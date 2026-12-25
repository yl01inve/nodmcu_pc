# ENGINE COMPARISON — full-frame push vs "race the beam" scanline engine

Question asked: does the classic **scanline sprite engine** (compose each line
*against the beam*, one small line buffer, game logic in V-blank — the plan Qwen
outlined) beat the current engine on the *same* hardware (ESP8266 @ 80 MHz,
VGA 320x240x8 bit-banged from GPIO, PS/2 keyboard)?

Short answer: **no — not at 80 MHz, and the reason is arithmetic, not style.**
Both engines do *exactly the same total work*; they differ only in **where** the
per-line compose runs, and that decides whether the per-line timing can hold.

All numbers below are measured in the strict simulator (`sim/sim.wasm`) on the
**fight scene** (scene=2), 1 instruction = 1 cycle, monitor model active.

## The one number that decides everything

| quantity | cycles | source |
|---|---|---|
| one scanline budget (80 MHz) | **2560** | 32 µs x 80 MHz |
| push 320 pixels to GPIO | **~1044** | ISR of engine A |
| compose one line (bgLine + sprites + HUD) | **~3450** | engine A foreground 830k / 240 lines |
| compose + push one line | **~4500** | sum above |

> **compose-one-line (3450) is already larger than a whole scanline (2560).**
> Therefore an engine that must *compose a line inside that line's own time slot*
> cannot work at 80 MHz — it overruns, however it is arranged. You have to render
> **ahead** of the beam, which is exactly what the full frame buffer does.

## Engines tested

* **A — current (`ddfighter.c`)**: render the whole 320x240 frame into a frame
  buffer in the foreground; the timer ISR only *pushes* one line (1044 cyc, fits
  the 2560 budget).
* **B — naive race-the-beam (`ddfighter_beam.c`)**: single 320-byte line buffer;
  the ISR *composes then pushes* the line; game logic gated to V-blank.
* **B2 — double-buffer race-the-beam (`ddfighter_beam2.c`)**: two line buffers;
  the ISR *pushes the line composed last time, then composes the NEXT line* (the
  faithful form of "compose next line in H-blank"); game logic in V-blank.
* **B2 @160 MHz budget**: same code as B2 but `LINE_CYCLES=5120` (the doubled
  budget a 160 MHz core gives; instruction counts / ISR lengths are unchanged).

## Results (fight scene, 80 MHz)

| engine | ISR / active line | dominant HSYNC period | stable lines | on-screen image | game fps | `.bss` |
|---|---|---|---|---|---|---|
| **A** full-fb, ISR pushes | ~1044 | **2560 cyc (31.25 kHz)** | **99 %** | **clean, full** (x0..415 y17..240) | **56.0** | 92.7 KB |
| **B** compose→push in ISR | ~4818 | 2560 / 4818 / 9988 (jumps) | 39 % | **broken** (only top HUD row) | 39.3 | 16.2 KB |
| **B2** push→compose in ISR | ~4687 | 2560 / 4687 / 9857 (jumps) | 48 % | correct shape, unstable sync | 40.0 | 16.3 KB |
| **B2 @160 MHz budget** | ~4687 | **5120 cyc** (= 31.25 kHz @160 MHz) | 79 % | correct | (budget test) | 16.3 KB |

* Engine A's HSYNC period is essentially always 2560 cyc — a rock-steady
  31.25 kHz, which is why the monitor locks and the picture is whole.
* Engine B/B2's active-line ISR (~4700 cyc) **exceeds the 2560 cyc line**, so the
  timer's next tick is already pending when the ISR returns: the active lines
  stretch to ~4700 cyc while the V-blank lines stay at 2560. The horizontal rate
  therefore jumps between ~7.8 kHz and ~31 kHz. (The monitor model's `locked`
  flag is a false positive here: it only evaluates the period at VSYNC, which is
  preceded by a short V-blank line.)
* Give the same code a 160 MHz budget (5120) and the ~4700-cyc ISR fits → the
  timing becomes stable at 31.25 kHz and the picture is correct. **This is the
  point Qwen's plan silently depends on: 160 MHz.**

## Why the fps is *lower* for the beam engine, not higher

Total CPU work per frame is identical in A and B2 (same bg decode, same sprites,
same 320-pixel pushes). A spends it as 240x3450 (foreground compose) + 525x1044
(ISR push) ≈ 1.38 M cyc/frame. B2 spends the same ~1.38 M — but because its ISR
blows the line budget, the *video* line rate collapses to ~42 Hz, so the game is
clocked slower, not faster. Same work, worse timing.

## Trade-offs that are real

| | Engine A (current) | Engine B2 (beam) |
|---|---|---|
| RAM (`.bss`) | 92.7 KB (full frame + bgpack) | **16.3 KB** |
| racing-the-beam constraint | none (compose in foreground) | ISR must fit one line |
| works at 80 MHz | **yes (99 % stable)** | no (~4700 > 2560) |
| works at 160 MHz | yes | yes (~4700 < 5120, 79 % stable) |
| tearing | possible (fb written while scanned) | none (compose one line ahead) |
| real-HW risk | ISR reads only DRAM framebuffer | ISR reads tile/game data → **flash-cache stalls can break the 2560-cyc deadline** |

## Conclusions

1. **At 80 MHz the current engine (A) is required.** The per-line compose alone
   (~3450 cyc) is bigger than a scanline (2560), so no "compose against the beam"
   scheme fits; rendering ahead (full frame buffer) is not a hack but the only
   way to meet the deadline. Measured: A = 99 % stable / clean image / 56 fps,
   B/B2 = broken or unstable.
2. **Qwen's plan is valid only at 160 MHz**, where the doubled budget (5120)
   finally swallows the ~4700-cyc compose+push ISR. That is the hidden premise.
3. **The beam engine's only concrete win is RAM**: 16 KB vs 93 KB. If RAM were
   the binding constraint (it is not on the 8266 here), that would matter.
4. Both engines hit the **same throughput ceiling** — the scan-out is an
   irreducible ~41 % of the core; neither can beat the other on raw fps.
5. On real silicon, Engine B2 is additionally fragile: its ISR must read tile /
   palette data every line, and an ESP8266 flash-cache miss costs tens of µs —
   fatal against a 32 µs line. Engine A's ISR reads only the DRAM frame buffer.

**Recommendation: keep Engine A at 80 MHz. If 160 MHz is adopted, the beam
engine becomes *possible* and saves ~76 KB of RAM, at the cost of a much tighter
(and flash-sensitive) worst-case per-line deadline — but it buys no extra fps.**

## Reproduce

Artifacts stored next to this file (`firmware/src/`):

* `engine_comparison.json` — the raw measurements (fps, cyc/gameframe, HSYNC
  period histogram, monitor lock, image bbox, `.bss`).
* `engine_A.png` / `engine_B.png` / `engine_B2.png` — the monitor output of each
  engine at the fight (640x480): A is whole, B/B2 are broken/unstable.

```
# The experiment sources are kept here for the record; they are NOT part of the
# normal build (the beam builds break the timing, so they are not shipped).
# Build them by hand if you want to reproduce:
export PATH=/opt/xtensa/xtensa-lx106-elf/bin:$PATH
for b in ddfighter_beam ddfighter_beam2; do
  xtensa-lx106-elf-gcc -Os -mlongcalls -mtext-section-literals -ffreestanding \
    -nostdlib -Wall -I. -T linker.ld -o $b.elf start.S $b.c
  python3 elf2image.py $b.elf $b.img
done
bash firmware/src/build.sh            # builds the shipped (working) firmware

# symbol addresses (g / scene) per build, for the harness:
#   A  ddfighter.img        g=0x3fffe854  scene=0x3fffe9f0   .bss 92660
#   B  ddfighter_beam.img   g=0x3ffebd94  scene=0x3ffebf30   .bss 16180
#   B2 ddfighter_beam2.img  g=0x3ffebed8  scene=0x3ffec074   .bss 16504
node /tmp/opencode/beam_all.cjs     # fps + HSYNC-period histogram + image bbox
```

The histogram is the tell: Engine A shows a single spike at 2560 cyc; the beam
engines show spikes at 2560 (V-blank lines) *and* ~4700/9900 (active lines).
