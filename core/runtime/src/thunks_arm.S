    .syntax unified
    .thumb
    .fpu neon
    .text

    .macro function name
    .align 2
    .globl \name
    .thumb_func
    .type \name, %function
\name:
    .endm

    .macro scratchpad
    lsr     ip, r0, #14
    cmp     ip, #0x1C000
    bne     1f
    movw    ip, #:lower16:_ZN3ps25g_sprE
    movt    ip, #:upper16:_ZN3ps25g_sprE
    ubfx    r0, r0, #0, #14
    add     ip, ip, r0
    .endm

    .macro outside target, keep
1:  push    {\keep, r3, r4, lr}
    mov     r4, sp
    sub     ip, sp, #192
    bic     ip, ip, #7
    mov     sp, ip
    vstmia  ip!, {d0-d7}
    vstmia  ip, {d16-d31}
    bl      \target
    mov     ip, sp
    vldmia  ip!, {d0-d7}
    vldmia  ip, {d16-d31}
    mov     sp, r4
    pop     {\keep, r3, r4, pc}
    .endm

    function ps2_thunk_ld8
    scratchpad
    ldrb    r0, [ip]
    bx      lr
    outside _ZN3ps28slow_ld8Ej, r1-r2
    function ps2_thunk_ld16
    scratchpad
    ldrh    r0, [ip]
    bx      lr
    outside _ZN3ps29slow_ld16Ej, r1-r2
    function ps2_thunk_ld32
    scratchpad
    ldr     r0, [ip]
    bx      lr
    outside _ZN3ps29slow_ld32Ej, r1-r2
    function ps2_thunk_ld64
    scratchpad
    ldrd    r0, r1, [ip]
    bx      lr
    outside _ZN3ps29slow_ld64Ej, r2
    function ps2_thunk_ld128
    scratchpad
    push    {r2, r3}
    ldrd    r2, r3, [ip]
    strd    r2, r3, [r1]
    ldrd    r2, r3, [ip, #8]
    strd    r2, r3, [r1, #8]
    pop     {r2, r3}
    bx      lr
    outside _ZN3ps210slow_ld128EjRNS_6Reg128E, r1-r2
    function ps2_thunk_st8
    scratchpad
    strb    r1, [ip]
    bx      lr
    outside _ZN3ps28slow_st8Ejh, r1-r2
    function ps2_thunk_st16
    scratchpad
    strh    r1, [ip]
    bx      lr
    outside _ZN3ps29slow_st16Ejt, r1-r2
    function ps2_thunk_st32
    scratchpad
    str     r1, [ip]
    bx      lr
    outside _ZN3ps29slow_st32Ejj, r1-r2
    function ps2_thunk_st64
    scratchpad
    strd    r2, r3, [ip]
    bx      lr
    outside _ZN3ps29slow_st64Ejy, r1-r2
    function ps2_thunk_st128
    scratchpad
    push    {r2, r3}
    ldrd    r2, r3, [r1]
    strd    r2, r3, [ip]
    ldrd    r2, r3, [r1, #8]
    strd    r2, r3, [ip, #8]
    pop     {r2, r3}
    bx      lr
    outside _ZN3ps210slow_st128EjRKNS_6Reg128E, r1-r2
    function ps2_thunk_preempt
    outside _ZN3ps27preemptERNS_3CpuE, r1-r2

    .section .note.GNU-stack,"",%progbits
