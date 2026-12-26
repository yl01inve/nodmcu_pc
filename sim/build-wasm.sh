#!/bin/bash
# Build the WebAssembly core (Xtensa LX106 + ESP8266) from sim.c.
# Requires LLVM/clang with the wasm32 target and wasm-ld (lld).
set -e
cd "$(dirname "$0")"
clang --target=wasm32 -O3 -nostdlib -ffreestanding -fno-builtin \
  -Wl,--no-entry -Wl,--export-all -Wl,--export-memory -Wl,--allow-undefined \
  -Wl,--initial-memory=8388608 -Wl,-z,stack-size=65536 \
  -o sim.wasm sim.c vgamon.c uartmon.c sdmon.c
echo "built sim/sim.wasm ($(wc -c < sim.wasm) bytes)"
