@ gd32dump's dumper: streams the chip's whole flash on the loader's USART, forever.
@ Thumb-1 only (runs on Cortex-M3/M4 and on ARMv8-M baseline such as the M23).
@ It relies on the loader's clock and USART setup, and never uses the stack.
@ The host patches USART (base address) and the two register offsets before upload:
@   word USART at .Lusart; the imm5 fields of the ldr/str marked STAT / DATA.
    .syntax unified
    .thumb
    .text
    .word 0x20000400          @ SP word (never used)
    .word start + 1           @ reset vector
start:
    cpsid   i
    ldr     r0, .Lusart
    ldr     r4, .Lfsz
    ldrh    r4, [r4]          @ flash size in KiB
    lsls    r4, r4, #10
    movs    r5, #8
    lsls    r5, r5, #24       @ r5 = 0x08000000
    adds    r4, r4, r5        @ r4 = end of flash
    movs    r1, r5
loop:
    ldrb    r2, [r1]
    adds    r1, r1, #1
    cmp     r1, r4
    bne     wait
    movs    r1, r5            @ wrap: stream the flash again
wait:
    ldr     r3, [r0, #0]      @ STAT (patched)
    lsls    r3, r3, #24       @ TBE (bit 7) -> N
    bpl     wait
    str     r2, [r0, #4]      @ DATA (patched)
    b       loop
    .balign 4
.Lusart: .word 0x40004400
.Lfsz:   .word 0x1FFFF7E0
