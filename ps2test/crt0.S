    .set noreorder
    .set noat
    .section .text.start,"ax",@progbits
    .globl _start
    .ent _start
_start:
    lui     $4, %hi(_gp)
    addiu   $4, $4, %lo(_gp)
    li      $5, -1
    li      $6, 0x20000
    lui     $7, %hi(start_args)
    addiu   $7, $7, %lo(start_args)
    lui     $8, %hi(finish)
    addiu   $8, $8, %lo(finish)
    li      $3, 60              # SetupThread
    syscall
    move    $29, $2
    lui     $4, %hi(_end)
    addiu   $4, $4, %lo(_end)
    li      $5, -1
    li      $3, 61              # SetupHeap
    syscall
    nop
    lui     $2, %hi(__bss_start)
    addiu   $2, $2, %lo(__bss_start)
    lui     $3, %hi(_end)
    addiu   $3, $3, %lo(_end)
1:  sltu    $1, $2, $3
    beqz    $1, 2f
    nop
    sq      $0, 0($2)
    b       1b
    addiu   $2, $2, 16
2:  ei
    jal     main
    nop
finish:
    li      $3, 4               # Exit
    syscall
    nop
    b       finish
    nop
    .end _start

    .globl vblank_handler
    .ent vblank_handler
vblank_handler:
    lui     $4, %hi(vblank_sema)
    lw      $4, %lo(vblank_sema)($4)
    li      $3, -0x43           # iSignalSema
    syscall
    nop
    jr      $31
    move    $2, $0
    .end vblank_handler

    .bss
    .align 4
start_args: .space 512
