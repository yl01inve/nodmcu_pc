    .section .text.boot,"ax"
    .global _boot
    .type _boot,@function
_boot:                      /* at 0x40100000: ROM entry trampoline */
    j   _start
    .balign 4

    .section .text._start,"ax"
    .literal_position
    .global _start
    .type _start,@function
_start:
    movi    a0, 0
    movi    a1, 0x3FFFFFC0
    movi    a2, _bss_start
    movi    a3, _bss_end
    movi    a4, 0
1:  bgeu    a2, a3, 2f
    s32i    a4, a2, 0
    addi    a2, a2, 4
    j       1b
2:  call0   main
    j       .
