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
build ddfighter_fs ddfighter_fs.c
# dogshow needs dog_data.h (30 dog pictures, 864 KB, 3bpp). It is kept gzipped in
# the repo; regenerate it from firmware/dogs/*.png with:
#   python3 convert_dogs.py ../dogs dog_data.h
[ -f dog_data.h ] || gunzip -kf dog_data.h.gz
build dogshow dogshow.c
build serial serial.c font.c
# bsd needs vmprogs.h (bytecode program images for /bin/echo,cat,ls).
python3 asm_progs.py >/dev/null
build bsd bsd.c font.c
build vga256 vga256.c vga.c
echo "built bios.img + bars.img + ddfighter.img + ddfighter_fs.img + dogshow.img + serial.img + bsd.img + vga256.img (in repo firmware/)"
