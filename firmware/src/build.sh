#!/bin/bash
set -e
cd "$(dirname "$0")"
export PATH=/opt/xtensa/xtensa-lx106-elf/bin:$PATH
CFLAGS="-Os -mlongcalls -mtext-section-literals -ffreestanding -nostdlib -Wall"

build() { # <name> <sources...>
  local name=$1; shift
  xtensa-lx106-elf-gcc $CFLAGS -T linker.ld -o "$name.elf" start.S "$@"
  xtensa-lx106-elf-objcopy -O binary --only-section=.text --only-section=.data "$name.elf" "$name.bin"
  python3 elf2image.py "$name.elf" "$name.img" >/dev/null
  cp "$name.img" ../
  rm -f "$name.elf" "$name.bin" "$name.img"
}

build bios bios.c font.c vga.c
build bars bars.c vga.c
build ddfighter ddfighter.c
build ddfighter_beam ddfighter_beam.c
build ddfighter_beam2 ddfighter_beam2.c
build vga256 vga256.c vga.c
echo "built bios.img + bars.img + ddfighter.img + ddfighter_beam.img + ddfighter_beam2.img + vga256.img (in repo firmware/)"
