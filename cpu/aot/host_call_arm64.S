// void bbcpu_aot_host_call(GuestState *state, void *fn)
// GuestState's GPR and XMM offsets are pinned in guest_state.h.
// Move registers directly between guest state and AAPCS64. The first two
// guest stack slots fill x6/x7; the following eight stay on the host stack.
    .text
    .globl bbcpu_aot_host_call
    .hidden bbcpu_aot_host_call
    .type bbcpu_aot_host_call, %function
    .p2align 4
bbcpu_aot_host_call:
    .cfi_startproc
    stp x29, x30, [sp, #-32]!
    .cfi_def_cfa_offset 32
    .cfi_offset x29, -32
    .cfi_offset x30, -24
    mov x29, sp
    .cfi_def_cfa_register x29
    str x19, [sp, #16]
    .cfi_offset x19, -16
    mov x19, x0
    mov x16, x1
    ldr x9, [x19, #64] // RSP
    sub sp, sp, #64
    ldp x10, x11, [x9, #24]
    stp x10, x11, [sp, #0]
    ldp x10, x11, [x9, #40]
    stp x10, x11, [sp, #16]
    ldp x10, x11, [x9, #56]
    stp x10, x11, [sp, #32]
    ldp x10, x11, [x9, #72]
    stp x10, x11, [sp, #48]
    ldp x6, x7, [x9, #8]
    ldp q0, q1, [x19, #448]
    ldp q2, q3, [x19, #480]
    ldp q4, q5, [x19, #512]
    ldp q6, q7, [x19, #544]
    ldp x1, x0, [x19, #80] // RSI, RDI
    ldp x3, x2, [x19, #40] // RCX, RDX
    ldp x4, x5, [x19, #96] // R8, R9
    // A SysV large-structure return passes its address in RDI. AAPCS64 uses x8.
    mov x8, x0
    blr x16
    str x0, [x19, #32] // RAX
    str x1, [x19, #48] // RDX
    stp q0, q1, [x19, #448]
    mov sp, x29
    ldr x19, [sp, #16]
    .cfi_restore x19
    ldp x29, x30, [sp], #32
    .cfi_def_cfa sp, 0
    .cfi_restore x29
    .cfi_restore x30
    ret
    .cfi_endproc
    .size bbcpu_aot_host_call, .-bbcpu_aot_host_call

// Fixed scalar/pointer ABI with at most six arguments and one scalar result.
    .globl bbcpu_aot_host_call_words
    .hidden bbcpu_aot_host_call_words
    .type bbcpu_aot_host_call_words, %function
    .p2align 4
bbcpu_aot_host_call_words:
    .cfi_startproc
    stp x29, x30, [sp, #-32]!
    .cfi_def_cfa_offset 32
    .cfi_offset x29, -32
    .cfi_offset x30, -24
    mov x29, sp
    .cfi_def_cfa_register x29
    str x19, [sp, #16]
    .cfi_offset x19, -16
    mov x19, x0
    mov x16, x1
    ldp x1, x0, [x19, #80] // RSI, RDI
    ldp x3, x2, [x19, #40] // RCX, RDX
    ldp x4, x5, [x19, #96] // R8, R9
    blr x16
    str x0, [x19, #32] // RAX
    ldr x19, [sp, #16]
    .cfi_restore x19
    ldp x29, x30, [sp], #32
    .cfi_def_cfa sp, 0
    .cfi_restore x29
    .cfi_restore x30
    ret
    .cfi_endproc
    .size bbcpu_aot_host_call_words, .-bbcpu_aot_host_call_words
    .section .note.GNU-stack,"",%progbits
