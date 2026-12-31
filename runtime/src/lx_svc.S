// Where the guest's system calls arrive. lx_patch_svc() turns every `svc #0` of a mapped library into a branch to a stub
//
//     stp x16, x30, [sp, #-16]!
//     bl  island                  // island: ldr x16, =lx_svc_entry; br x16
//     ldp x16, x30, [sp], #16
//     b   site + 4
//
// Linux keeps every register but x0 (flags and SIMD included), so that is what happens here too. The frame (LxFrame) has all
// of them: clone() starts the child from it, and signal delivery needs the lot. Like in a kernel, the work is done on a stack
// of its own, because the guest's may be tiny (signal stacks): its top is in libnx's TLS slot 0.
    .text
    .set F_SP,   31*8       // the program's sp
    .set F_PC,   32*8       // where it goes on: the stub's ldp
    .set F_NZCV, 33*8
    .set F_FPSR, 34*8
    .set F_HOW,  36*8
    .set F_V,    38*8
    .set F_SIZE, 38*8 + 32*16
    .set KSTACK, 0x180

    .global lx_svc_entry
    .type lx_svc_entry, %function
lx_svc_entry:
    mrs x16, tpidrro_el0
    ldr x16, [x16, #KSTACK]
    sub x16, x16, #F_SIZE
    stp x0, x1, [x16, #0]
    stp x2, x3, [x16, #16]
    stp x4, x5, [x16, #32]
    stp x6, x7, [x16, #48]
    stp x8, x9, [x16, #64]
    stp x10, x11, [x16, #80]
    stp x12, x13, [x16, #96]
    stp x14, x15, [x16, #112]
    stp x17, x18, [x16, #136]
    stp x19, x20, [x16, #152]
    stp x21, x22, [x16, #168]
    stp x23, x24, [x16, #184]
    stp x25, x26, [x16, #200]
    stp x27, x28, [x16, #216]
    ldp x9, x10, [sp]               // x16 and x30 as the stub saved them
    add x11, sp, #16
    str x9, [x16, #128]
    str x29, [x16, #232]
    stp x10, x11, [x16, #240]
    mrs x12, nzcv
    stp x30, x12, [x16, #F_PC]
    mrs x13, fpsr
    mrs x14, fpcr
    stp x13, x14, [x16, #F_FPSR]
    str xzr, [x16, #F_HOW]
    add x15, x16, #F_V
    stp q0, q1, [x15], #32
    stp q2, q3, [x15], #32
    stp q4, q5, [x15], #32
    stp q6, q7, [x15], #32
    stp q8, q9, [x15], #32
    stp q10, q11, [x15], #32
    stp q12, q13, [x15], #32
    stp q14, q15, [x15], #32
    stp q16, q17, [x15], #32
    stp q18, q19, [x15], #32
    stp q20, q21, [x15], #32
    stp q22, q23, [x15], #32
    stp q24, q25, [x15], #32
    stp q26, q27, [x15], #32
    stp q28, q29, [x15], #32
    stp q30, q31, [x15], #32
    mov sp, x16
    msr fpcr, xzr
    mov x0, sp
    bl  lx_svc_dispatch
    mov x0, sp

// _Noreturn lx_resume(frame): on in the guest. how: 0 through the stub, which pops x16 and x30 from below the guest's sp
// (they are still there, or lx_clone and lx_sigreturn put them there); 1 a jump to pc that loses x16, for the start of a
// function; 2 exact, with the kernel's help: lx_exception fills in x0-x8, x30, sp, pc and the flags
    .global lx_resume
    .type lx_resume, %function
lx_resume:
    add x15, x0, #F_V
    ldp q0, q1, [x15], #32
    ldp q2, q3, [x15], #32
    ldp q4, q5, [x15], #32
    ldp q6, q7, [x15], #32
    ldp q8, q9, [x15], #32
    ldp q10, q11, [x15], #32
    ldp q12, q13, [x15], #32
    ldp q14, q15, [x15], #32
    ldp q16, q17, [x15], #32
    ldp q18, q19, [x15], #32
    ldp q20, q21, [x15], #32
    ldp q22, q23, [x15], #32
    ldp q24, q25, [x15], #32
    ldp q26, q27, [x15], #32
    ldp q28, q29, [x15], #32
    ldp q30, q31, [x15], #32
    ldp x13, x14, [x0, #F_FPSR]
    msr fpsr, x13
    msr fpcr, x14
    ldp x17, x18, [x0, #136]
    ldp x19, x20, [x0, #152]
    ldp x21, x22, [x0, #168]
    ldp x23, x24, [x0, #184]
    ldp x25, x26, [x0, #200]
    ldp x27, x28, [x0, #216]
    ldr x29, [x0, #232]
    ldr x1, [x0, #F_HOW]
    cbnz x1, 1f
    ldp x30, x12, [x0, #F_PC]
    msr nzcv, x12
    ldr x11, [x0, #F_SP]
    sub sp, x11, #16
    ldp x2, x3, [x0, #16]
    ldp x4, x5, [x0, #32]
    ldp x6, x7, [x0, #48]
    ldp x8, x9, [x0, #64]
    ldp x10, x11, [x0, #80]
    ldp x12, x13, [x0, #96]
    ldp x14, x15, [x0, #112]
    ldp x0, x1, [x0]
    ret
1:  cmp x1, #1
    b.ne 2f
    ldp x16, x12, [x0, #F_PC]
    msr nzcv, x12
    ldp x30, x11, [x0, #240]
    mov sp, x11
    ldp x2, x3, [x0, #16]
    ldp x4, x5, [x0, #32]
    ldp x6, x7, [x0, #48]
    ldp x8, x9, [x0, #64]
    ldp x10, x11, [x0, #80]
    ldp x12, x13, [x0, #96]
    ldp x14, x15, [x0, #112]
    ldp x0, x1, [x0]
    br  x16
2:  ldp x9, x10, [x0, #72]
    ldp x11, x12, [x0, #88]
    ldp x13, x14, [x0, #104]
    ldp x15, x16, [x0, #120]
    brk #0x4c58

// what a signal handler returns to
    .global lx_sigreturn_stub
    .type lx_sigreturn_stub, %function
lx_sigreturn_stub:
    mov x8, #139
    stp x16, x30, [sp, #-16]!
    bl  lx_svc_entry
    brk #0

// _Noreturn lx_enter_guest(entry, sp): what execve leaves behind: a stack, a pc and zeroes
    .global lx_enter_guest
    .type lx_enter_guest, %function
lx_enter_guest:
    mov x16, x0
    mov sp, x1
    msr tpidr_el0, xzr
    mov x0, #0
    mov x1, #0
    mov x2, #0
    mov x3, #0
    mov x4, #0
    mov x5, #0
    mov x29, #0
    mov x30, #0
    br  x16

// Horizon comes here with a CPU exception: x0 = type, x1 = info block (x0-x8, lr, sp, pc, pstate, esr, far), all other
// registers as they were. One thread at a time: the kernel makes others wait until svcReturnFromException.
    .global __libnx_exception_entry
    .type __libnx_exception_entry, %function
__libnx_exception_entry:
    cbz x1, 9f
    adrp x2, lx_exc
    add x2, x2, #:lo12:lx_exc
    stp x9, x10, [x2, #0]
    stp x11, x12, [x2, #16]
    stp x13, x14, [x2, #32]
    stp x15, x16, [x2, #48]
    stp x17, x18, [x2, #64]
    stp x19, x20, [x2, #80]
    stp x21, x22, [x2, #96]
    stp x23, x24, [x2, #112]
    stp x25, x26, [x2, #128]
    stp x27, x28, [x2, #144]
    str x29, [x2, #160]
    mrs x3, fpsr
    mrs x4, fpcr
    stp x3, x4, [x2, #176]
    add x3, x2, #192
    stp q0, q1, [x3], #32
    stp q2, q3, [x3], #32
    stp q4, q5, [x3], #32
    stp q6, q7, [x3], #32
    stp q8, q9, [x3], #32
    stp q10, q11, [x3], #32
    stp q12, q13, [x3], #32
    stp q14, q15, [x3], #32
    stp q16, q17, [x3], #32
    stp q18, q19, [x3], #32
    stp q20, q21, [x3], #32
    stp q22, q23, [x3], #32
    stp q24, q25, [x3], #32
    stp q26, q27, [x3], #32
    stp q28, q29, [x3], #32
    stp q30, q31, [x3], #32
    adrp x3, lx_exc_stack + 0x8000
    add x3, x3, #:lo12:(lx_exc_stack + 0x8000)
    mov sp, x3
    mov x19, x2
    bl  lx_exception                // (type, info, regs)
    mov x2, x19
    ldp x3, x4, [x2, #176]
    msr fpsr, x3
    msr fpcr, x4
    add x3, x2, #192
    ldp q0, q1, [x3], #32
    ldp q2, q3, [x3], #32
    ldp q4, q5, [x3], #32
    ldp q6, q7, [x3], #32
    ldp q8, q9, [x3], #32
    ldp q10, q11, [x3], #32
    ldp q12, q13, [x3], #32
    ldp q14, q15, [x3], #32
    ldp q16, q17, [x3], #32
    ldp q18, q19, [x3], #32
    ldp q20, q21, [x3], #32
    ldp q22, q23, [x3], #32
    ldp q24, q25, [x3], #32
    ldp q26, q27, [x3], #32
    ldp q28, q29, [x3], #32
    ldp q30, q31, [x3], #32
    ldp x9, x10, [x2, #0]
    ldp x11, x12, [x2, #16]
    ldp x13, x14, [x2, #32]
    ldp x15, x16, [x2, #48]
    ldp x17, x18, [x2, #64]
    ldp x19, x20, [x2, #80]
    ldp x21, x22, [x2, #96]
    ldp x23, x24, [x2, #112]
    ldp x25, x26, [x2, #128]
    ldp x27, x28, [x2, #144]
    ldr x29, [x2, #160]
    svc #0x28
9:  mov w0, #0xf801
    svc #0x28
    .bss
    .balign 16
    .global lx_exc
lx_exc:       .skip 704
lx_exc_stack: .skip 0x8000
