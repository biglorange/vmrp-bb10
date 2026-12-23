/*
 * ARM assembly harness for the vmrp_native_arm_call() regression test.
 *
 * The entry point uses Linux EABI syscalls so the freestanding test binary
 * can be executed by qemu-arm-static on the x86_64 host.  Guest code runs in
 * ARM state and returns through the trampoline's label 1.
 */

    .syntax unified
    .arch armv7-a
    .arm
    .text
    .align 2

    .global _start
    .type _start, %function
_start:
    bl      c_main
    mov     r4, r0
    cmp     r4, #0
    bne     1f
    mov     r0, #1
    ldr     r1, =pass_msg
    mov     r2, #5
    mov     r7, #4
    svc     #0
    b       2f
1:
    mov     r0, #1
    ldr     r1, =fail_msg
    mov     r2, #5
    mov     r7, #4
    svc     #0
2:
    mov     r0, r4
    mov     r7, #1
    svc     #0
    .ltorg
pass_msg:
    .ascii  "PASS\n"
fail_msg:
    .ascii  "FAIL\n"

    .align 2
    .global test_guest_set_regs
    .type test_guest_set_regs, %function
test_guest_set_regs:
    mov     r0, #0x10
    mov     r1, #0x21
    mov     r2, #0x32
    mov     r3, #0xF0000000
    msr     cpsr_f, r3
    mov     r3, #0x43
    mov     r4, #0x54
    mov     r5, #0x65
    mov     r6, #0x76
    mov     r7, #0x87
    mov     r8, #0x98
    mov     r9, #0xA9
    mov     r10, #0xBA
    mov     r11, #0xCB
    mov     r12, #0xDC
    bx      lr

    .align 2
    .global test_call_wrapper
    .type test_call_wrapper, %function
test_call_wrapper:
    push    {r4-r11, lr}
    sub     sp, sp, #8
    str     r2, [sp]
    mov     r4, #0x44
    mov     r5, #0x55
    mov     r6, #0x66
    mov     r7, #0x77
    mov     r8, #0x88
    mov     r9, #0x99
    mov     r10, #0xAA
    mov     r11, #0xBB
    mov     r3, sp
    str     r3, [sp, #4]
    bl      vmrp_native_arm_call
    mov     r3, sp
    ldr     r2, [sp]
    str     r3, [r2, #0]
    ldr     r1, [sp, #4]
    str     r1, [r2, #4]
    str     r4, [r2, #8]
    str     r5, [r2, #12]
    str     r6, [r2, #16]
    str     r7, [r2, #20]
    str     r8, [r2, #24]
    str     r9, [r2, #28]
    str     r10, [r2, #32]
    str     r11, [r2, #36]
    add     sp, sp, #8
    pop     {r4-r11, pc}
