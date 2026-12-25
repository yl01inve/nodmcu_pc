#!/bin/bash
set -e
cd "$(dirname "$0")"
export PATH=/opt/xtensa/xtensa-lx106-elf/bin:$PATH
CFLAGS="-Os -mlongcalls -mtext-section-literals -ffreestanding -nostdlib -Wall"

build() { # <name> <sources...>
  local name=$1; shift
  xtensa-lx106-elf-gcc $CFLAGS -T linker.ld -o "$name.elf" src/start.S "$@"
  xtensa-lx106-elf-objcopy -O binary --only-section=.text --only-section=.data "$name.elf" "$name.bin"
  python3 tools/elf2image.py "$name.elf" "$name.img" >/dev/null
}

build bios src/bios.c src/font.c
build bars src/bars.c
xtensa-lx106-elf-size bios.elf bars.elf
echo "built bios.img ($(stat -c%s bios.img) B) + bars.img ($(stat -c%s bars.img) B)"
