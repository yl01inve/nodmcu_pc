ENTRY(_boot)
MEMORY {
  iram (rx) : ORIGIN = 0x40100000, LENGTH = 0x8000
  dram (rw) : ORIGIN = 0x3FFE8000, LENGTH = 0x17000
  irom (rx) : ORIGIN = 0x40200000, LENGTH = 0x100000
}
SECTIONS {
  .text   : { *(.text.boot) *(.text._start) *(.literal*) *(.text*) } > iram
  .data   : { *(.data*) } > iram
  .rodata : { *(.rodata*) } > irom
  .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(COMMON) _bss_end = .; } > dram
}
