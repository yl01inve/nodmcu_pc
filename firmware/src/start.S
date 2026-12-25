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

/* ---- level-1 interrupt handler (timer -> per-scanline VGA output) ----
 * Save the caller-saved regs of the interrupted context, run the C body,
 * restore, and return from interrupt.  Enables the FRC1 timer ISR while the
 * main loop keeps computing the game (espvgax2-style background video). */
    .section .text.isr,"ax"
    .balign 4
    .literal_position
    .global isr_level1
    .type isr_level1,@function
isr_level1:
    addi  a1, a1, -64
    s32i  a0, a1, 0
    s32i  a2, a1, 4
    s32i  a3, a1, 8
    s32i  a4, a1, 12
    s32i  a5, a1, 16
    s32i  a6, a1, 20
    s32i  a7, a1, 24
    s32i  a8, a1, 28
    s32i  a9, a1, 32
    s32i  a10, a1, 36
    s32i  a11, a1, 40
    s32i  a12, a1, 44
    s32i  a13, a1, 48
    s32i  a14, a1, 52
    s32i  a15, a1, 56
    call0 isr_body
    l32i  a0, a1, 0
    l32i  a2, a1, 4
    l32i  a3, a1, 8
    l32i  a4, a1, 12
    l32i  a5, a1, 16
    l32i  a6, a1, 20
    l32i  a7, a1, 24
    l32i  a8, a1, 28
    l32i  a9, a1, 32
    l32i  a10, a1, 36
    l32i  a11, a1, 40
    l32i  a12, a1, 44
    l32i  a13, a1, 48
    l32i  a14, a1, 52
    l32i  a15, a1, 56
    addi  a1, a1, 64
    rfi   1

/* ---- interrupt vector table (VECBASE).  Level-1 vector at +0x10. ---- */
    .section .text.vectors,"ax"
    .balign 1024
    .literal_position
    .global _vectors
_vectors:
    .space 0x10
    j     isr_level1

/* weak default ISR body so firmware that has no interrupts still links;
 * the game (ddfighter.c) provides a strong override. */
    .section .text.isrbody,"ax"
    .weak isr_body
    .type isr_body,@function
isr_body:
    ret
