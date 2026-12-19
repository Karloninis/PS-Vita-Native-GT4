    .syntax unified
    .thumb
    .fpu neon
    .section .text.hot.ps2_thunks, "ax", %progbits

    .equ    SP_LOW, 464
    .equ    SP_HIGH, 468
    .equ    RA_LOW, 496
    .equ    RA_HIGH, 500
    .equ    PC, 548
    .equ    BUDGET, 552
    .equ    CALLS, 0x18000
    .equ    PAD, 0x6000

    .macro function name
    .align 2
    .globl \name
    .thumb_func
    .type \name, %function
\name:
    .endm

    .macro address reg, symbol
    movw    \reg, #:lower16:\symbol
    movt    \reg, #:upper16:\symbol
    .endm

    .macro out
    str     r9, [r11, #BUDGET]
    sub     ip, r8, r10
    str     ip, [r11, #SP_LOW]
    asr     ip, ip, #31
    str     ip, [r11, #SP_HIGH]
    .endm
    .macro in
    ldr     ip, [r11, #SP_LOW]
    ldr     r9, [r11, #BUDGET]
    add     r8, r10, ip
    .endm

    function ps2_enter
    push    {r3-r11, lr}
    vpush   {d8-d15}
    address r11, _ZN3ps25g_cpuE
    address r10, _ZN3ps25g_ramE
    mov     r2, r0
    in
    mov     r0, r1
    blx     r2
    out
    vpop    {d8-d15}
    pop     {r3-r11, pc}

    function ps2_enter_with
    push    {r3-r11, lr}
    vpush   {d8-d15}
    mov     r11, r2
    mov     r10, r3
    mov     r2, r0
    in
    mov     r0, r1
    blx     r2
    out
    vpop    {d8-d15}
    pop     {r3-r11, pc}

    function ps2_call
    ubfx    r2, r0, #3, #11
    sub     r3, r10, #CALLS
    add     r3, r3, r2, lsl #3
    ldrd    r2, r3, [r3]
    cmp     r2, r0
    bne     1f
    mov     r0, r1
    bx      r3
1:  push    {r0, r1, r3, lr}
    mov     r1, r10
    bl      ps2_call_miss
    mov     r3, r0
    pop     {r0, r1, r2, lr}
    cbz     r3, 2f
    mov     r0, r1
    bx      r3
2:  str     r1, [r11, #RA_LOW]
    asr     r1, r1, #31
    str     r1, [r11, #RA_HIGH]
    movs    r1, #0
    b       ps2_bail

    function ps2_jump
    push    {r0, lr}
    bl      ps2_function_run
    mov     r3, r0
    pop     {r0, lr}
    cbz     r3, 1f
    ldr     r0, [r11, #RA_LOW]
    bx      r3
1:  b       ps2_unwind

    function ps2_unwind
    orr     r0, r0, #1
    str     r0, [r11, #PC]
    movs    r0, #1
    bx      lr

    .macro whole name, target
    function \name
    push    {r3, lr}
    out
    mov     r2, r11
    bl      \target
    in
    pop     {r3, pc}
    .endm
    whole ps2_bail, ps2_interpret_from
    whole ps2_syscall, ps2_syscall_c
    whole ps2_stop, ps2_stop_c

    .macro device name
    function \name
    push    {r3, lr}
    str     r9, [r11, #BUDGET]
    address ip, _ZN3ps25g_cpuE
    cmp     ip, r11
    beq     1f
    push    {r0-r3}
    address r0, \name\()_c
    mov     r1, sp
    mov     r2, r11
    bl      ps2_device_beside
    ldrd    r0, r1, [sp]
    add     sp, sp, #16
    ldr     r9, [r11, #BUDGET]
    pop     {r3, pc}
1:  bl      \name\()_c
    ldr     r9, [r11, #BUDGET]
    pop     {r3, pc}
    .endm
    device ps2_dev_ld8
    device ps2_dev_ld16
    device ps2_dev_ld32
    device ps2_dev_ld64
    device ps2_dev_ld128
    device ps2_dev_st8
    device ps2_dev_st16
    device ps2_dev_st32
    device ps2_dev_st64
    device ps2_dev_st128

    function ps2_timeup
    push    {r1-r5, ip, lr}
    mov     r4, sp
    sub     r5, sp, #192
    bic     r5, r5, #7
    mov     sp, r5
    vstmia  r5!, {d0-d7}
    vstmia  r5, {d16-d31}
    str     r9, [r11, #BUDGET]
    mov     r0, r11
    bl      _ZN3ps27preemptERNS_3CpuE
    uxtb    r0, r0
    ldr     r9, [r11, #BUDGET]
    mov     r5, sp
    vldmia  r5!, {d0-d7}
    vldmia  r5, {d16-d31}
    mov     sp, r4
    pop     {r1-r5, ip, pc}

    function ps2_far_pointer
    sub     r0, r0, #0x70000000
    add     r0, r0, #0x1000
    cmp     r0, #0x6000
    bhs     1f
    add     r0, r0, r10
    sub     r0, r0, #(PAD + 0x1000)
    bx      lr
1:  push    {r1, r2}
    add     r0, r0, #0x70000000
    sub     r0, r0, #0x1000
    lsrs    r1, r0, #28
    subs    r1, r1, #2
    cmp     r1, #2
    bhs     2f
    bic     r0, r0, #0xF0000000
    cmp     r0, #0x02000000
    bhs     2f
    add     r0, r0, r10
    pop     {r1, r2}
    bx      lr
2:  movs    r0, #0
    pop     {r1, r2}
    bx      lr

    function ps2_any_pointer
    sub     r0, r0, #0x70000000
    cmp     r0, #0x4000
    bhs     2f
    add     r0, r0, r10
    sub     r0, r0, #PAD
    bx      lr
2:  add     r0, r0, #0x70000000
    push    {r1, r2, r3, lr}
    mov     r3, r0
    bl      ps2_far_pointer
    cbnz    r0, 1f
    address r1, ps2_lost
    ldr     r2, [r1, #8]
    adds    r2, r2, #1
    str     r2, [r1, #8]
    str     r3, [r1]
    ldr     r2, [sp, #12]
    str     r2, [r1, #4]
    address r0, ps2_nowhere
    add     r0, r0, #0x10000
    and     r3, r3, #63
    add     r0, r0, r3
1:  pop     {r1, r2, r3, pc}

    .section .note.GNU-stack,"",%progbits
