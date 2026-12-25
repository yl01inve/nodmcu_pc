# ENGINE COMPARISON — full-frame push vs "race the beam" scanline engine

Question asked: does the classic **scanline sprite engine** (compose each line
*against the beam*, one small line buffer, game logic in V-blank — the plan Qwen
outlined) beat the current engine on the *same* hardware (ESP8266, VGA 320x240x8
bit-banged from GPIO, PS/2 keyboard) — at the default **80 MHz** clock *and* at
the supported **160 MHz** overclock?

Short answer: **no, at either clock, and the reason is arithmetic, not style.**
Both engines do *exactly the same total work*; they differ only in **where** the
per-line compose runs, and that decides whether the per-line timing can hold.

All numbers below are measured in the strict simulator (`sim/sim.wasm`) on the
**fight scene** (scene=2), 1 instruction = 1 cycle, monitor model active.  The
monitor takes the CPU clock as a parameter (`sim_set_cpu_hz`), so 80 MHz and
160 MHz are both modelled honestly (the 160 MHz firmware is the same source
built with `LINE_CYCLES=5120`).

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
* **B2 @160 MHz**: same source as B2 built with `LINE_CYCLES=5120`, run with the
  monitor clocked at 160 MHz (the honest version of the earlier "budget test").

## Results (fight scene)

### 80 MHz (default boot clock, scanline budget = 2560 cyc)

| engine | ISR / active line | dominant HSYNC period | stable lines | on-screen image | game fps | `.bss` |
|---|---|---|---|---|---|---|
| **A** full-fb, ISR pushes | ~1044 | **2560 cyc (31.25 kHz)** | **99 %** | **clean, full** (x0..415 y17..240) | **55.6** | 92.7 KB |
| **B** compose→push in ISR | ~4818 | 2560 / 4818 / 9988 (jumps) | 39 % | **broken** (only top HUD row) | 39.2 | 16.2 KB |
| **B2** push→compose in ISR | ~4687 | 2560 / 4687 / 9857 (jumps) | 48 % | broken, unstable sync | 40.0 | 16.3 KB |

### 160 MHz (supported overclock, scanline budget = 5120 cyc)

| engine | dominant HSYNC period | stable lines | on-screen image | game fps | `.bss` |
|---|---|---|---|---|---|
| **A** full-fb, ISR pushes | **5120 cyc (31.25 kHz)** | **99 %** | timing OK * | **146.8** | 92.7 KB |
| **B** compose→push in ISR | 5120 cyc | 62 % | shifted | 56.4 | 16.2 KB |
| **B2** push→compose in ISR | **5120 cyc (31.25 kHz)** | **74 %** | timing OK * | 56.8 | 16.3 KB |

\* At 160 MHz the 320-pixel push (~6 µs) completes in ~1/4 of the 25 µs active
window, so the picture is squeezed into the left of the 640-wide frame until the
push is paced (delay between pixel writes) — a separate firmware change, not a
timing failure.

* **At 80 MHz** engine A's HSYNC period is essentially always 2560 cyc — a
  rock-steady 31.25 kHz, which is why the monitor locks and the picture is whole.
* At 80 MHz, B/B2's active-line ISR (~4700 cyc) **exceeds the 2560 cyc line**, so
  the timer's next tick is already pending when the ISR returns: active lines
  stretch to ~4700 cyc while V-blank lines stay at 2560, and the horizontal rate
  jumps between ~7.8 kHz and ~31 kHz. (The monitor's `locked` flag is a false
  positive there: it only evaluates the period at VSYNC, which is preceded by a
  short V-blank line.)
* **At 160 MHz** the budget doubles to 5120 and the beam ISR finally fits: B2
  becomes stable at 31.25 kHz (74 % of lines; the rest are the heaviest sprite
  rows). **This is the premise Qwen's plan silently depends on: 160 MHz.**
* But **A at 160 MHz is strictly better**: 99 % stable, and it now has ~2.5x
  headroom (146 fps of compute vs the 59.5 Hz display) because its ISR is only
  ~1044 of the 5120-cycle line (~20 %, down from 41 % at 80 MHz).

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
| works at 160 MHz | **yes (99 % stable, ~2.5x headroom)** | yes (74 % stable) |
| tearing | possible (fb written while scanned) | none (compose one line ahead) |
| real-HW risk | ISR reads only DRAM framebuffer | ISR reads tile/game data → **flash-cache stalls can break the 2560-cyc deadline** |

## Conclusions

1. **At 80 MHz the current engine (A) is required.** The per-line compose alone
   (~3450 cyc) is bigger than a scanline (2560), so no "compose against the beam"
   scheme fits; rendering ahead (full frame buffer) is not a hack but the only
   way to meet the deadline. Measured: A = 99 % stable / clean image / 56 fps,
   B/B2 = broken or unstable.
2. **Qwen's plan is valid only at 160 MHz**, where the doubled budget (5120)
   finally swallows the ~4700-cyc compose+push ISR (measured: B2 goes from 48 %
   stable at 80 MHz to 74 % at 160 MHz, and locks). That is the hidden premise.
   But **the same 160 MHz makes engine A strictly better** (99 % stable, 2.5x
   headroom), so 160 MHz is a reason to give *A* more headroom, not to adopt B2.
3. **The beam engine's only concrete win is RAM**: 16 KB vs 93 KB. If RAM were
   the binding constraint (it is not on the 8266 here), that would matter.
4. Both engines hit the **same throughput ceiling** at 80 MHz — the scan-out is
   an irreducible ~41 % of the core; neither can beat the other on raw fps. At
   160 MHz that overhead halves (~20 %) for A because its ISR is short.
5. On real silicon, Engine B2 is additionally fragile: its ISR must read tile /
   palette data every line, and at 160 MHz the flash still runs at 80 MHz, so a
   cache miss costs **twice** as many CPU cycles — fatal against a 32 µs line.
   Engine A's ISR reads only the DRAM frame buffer.

**Recommendation: keep Engine A at 80 MHz (already display-rate limited). If
more headroom is wanted, clock the *same* engine A at 160 MHz (rock-steady timing
+ 2.5x spare) rather than switching to the beam engine, which at 160 MHz is both
less stable and no faster.**

## Reproduce

Artifacts stored next to this file (`firmware/src/`):

* `engine_comparison.json` — the raw measurements for **both clocks** (fps,
  cyc/gameframe, HSYNC period histogram, monitor lock, image bbox, `.bss`).
* `engine_A.png` / `engine_B.png` / `engine_B2.png` — the 80 MHz monitor output
  of each engine at the fight (640x480): A is whole, B/B2 are broken/unstable.

```
# The experiment sources are kept here for the record; they are NOT part of the
# normal build (the beam builds break the timing, so they are not shipped).
# Build the 80 MHz and 160 MHz bodies by hand:
export PATH=/opt/xtensa/xtensa-lx106-elf/bin:$PATH
for b in ddfighter ddfighter_beam ddfighter_beam2; do
  xtensa-lx106-elf-gcc -Os -mlongcalls -mtext-section-literals -ffreestanding \
    -nostdlib -Wall -I. -T linker.ld -o $b.elf start.S $b.c
  python3 elf2image.py $b.elf $b.img                       # 80 MHz (LINE_CYCLES=2560)
  sed -e 's/#define LINE_CYCLES 2560u/#define LINE_CYCLES 5120u/' \
      -e 's/wait_cycles(160)/wait_cycles(320)/' $b.c > ${b}_160.c
  xtensa-lx106-elf-gcc -Os -mlongcalls -mtext-section-literals -ffreestanding \
    -nostdlib -Wall -I. -T linker.ld -o ${b}_160.elf start.S ${b}_160.c
  python3 elf2image.py ${b}_160.elf ${b}_160.img           # 160 MHz
done
bash firmware/src/build.sh            # builds the shipped (working) firmware

# harness: set the modelled CPU clock before/after sim_init with
#   esp.sim_set_cpu_hz(80e6 or 160e6)
# symbol addresses (g / scene) per build, for the harness:
#   A  ddfighter.img        g=0x3fffe854  scene=0x3fffe9f0   .bss 92660
#   B  ddfighter_beam.img   g=0x3ffebd94  scene=0x3ffebf30   .bss 16180
#   B2 ddfighter_beam2.img  g=0x3ffebed8  scene=0x3ffec074   .bss 16504
node /tmp/opencode/mhz_compare.cjs  # 80 vs 160: fps + HSYNC-period histogram + bbox
```

The histogram is the tell: Engine A shows a single spike at the line period
(2560 cyc @80 MHz, 5120 cyc @160 MHz); the beam engines at 80 MHz show spikes at
2560 (V-blank lines) *and* ~4700/9900 (overrunning active lines).
