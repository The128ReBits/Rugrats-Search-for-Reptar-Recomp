/* Entry from HolyC: I64 (*fp)(I64 *tab): argument on the stack, callee pops it. HolyC needs RBP RSI RDI R10-R15 kept. */
    .section .text.start,"ax"
    .globl _start
_start:
    push %rbp; push %rbx; push %rsi; push %rdi; push %r10; push %r11; push %r12; push %r13; push %r14; push %r15
    mov 88(%rsp), %rdi
    mov %cr4, %rax
    or $0x600, %rax            /* OSFXSR | OSXMMEXCPT: SSE on; TempleOS's task switch already does FXSAVE */
    mov %rax, %cr4
    lea tos_sp(%rip), %rax
    mov %rsp, (%rax)
    pushq $0x1F80
    ldmxcsr (%rsp)
    and $-16, %rsp             /* the loader gave us a big stack (CallStkGrow), so TempleOS's stack check knows it */
    cld
    lea __image_start(%rip), %rsi
    lea __rela_start(%rip), %rdx
    lea __rela_end(%rip), %rcx
1:  cmp %rcx, %rdx             /* R_X86_64_RELATIVE only (checked by tos_build.py): *(base + off) = base + addend */
    jae 2f
    mov (%rdx), %rax
    mov 16(%rdx), %r8
    add %rsi, %r8
    mov %r8, (%rsi,%rax)
    add $24, %rdx
    jmp 1b
2:  call tos_main
    .globl tos_exit_asm
tos_exit_asm:                  /* also reached by exit(): back to HolyC from any depth */
    lea tos_sp(%rip), %rcx
    mov (%rcx), %rsp
    pop %r15; pop %r14; pop %r13; pop %r12; pop %r11; pop %r10; pop %rdi; pop %rsi; pop %rbx; pop %rbp
    ret $8

/* uint64_t hc3(void *holyc_fn, a, b, c): HolyC takes arguments on the stack (first one nearest the return address)
   and pops them itself; it may clobber RBX, which C expects kept. Every callback here has exactly 3 arguments. */
    .globl hc3
hc3:
    push %rbx; push %rbp; mov %rsp, %rbp
    push %rcx; push %rdx; push %rsi
    call *%rdi
    mov %rbp, %rsp; pop %rbp; pop %rbx
    cld
    ret

/* setjmp / longjmp (include/setjmp.h) */
    .globl setjmp
setjmp:
    mov %rbx, (%rdi); mov %rbp, 8(%rdi); mov %r12, 16(%rdi); mov %r13, 24(%rdi); mov %r14, 32(%rdi); mov %r15, 40(%rdi)
    lea 8(%rsp), %rdx; mov %rdx, 48(%rdi)
    mov (%rsp), %rdx; mov %rdx, 56(%rdi)
    xor %eax, %eax
    ret
    .globl longjmp
longjmp:
    mov %esi, %eax
    test %eax, %eax
    jnz 1f
    inc %eax
1:  mov (%rdi), %rbx; mov 8(%rdi), %rbp; mov 16(%rdi), %r12; mov 24(%rdi), %r13; mov 32(%rdi), %r14; mov 40(%rdi), %r15
    mov 48(%rdi), %rsp
    jmp *56(%rdi)

    .bss
    .align 16
tos_sp: .skip 16
