/* Minimal setjmp/longjmp for x86-64 (Windows x64 ABI and System V). */
#include "common.h"
#ifdef _WIN32
__asm__(
".text\n.globl vr_setjmp\nvr_setjmp:\n"
"  mov %rbx, 0(%rcx)\n  mov %rbp, 8(%rcx)\n  mov %rdi, 16(%rcx)\n  mov %rsi, 24(%rcx)\n"
"  mov %r12, 32(%rcx)\n  mov %r13, 40(%rcx)\n  mov %r14, 48(%rcx)\n  mov %r15, 56(%rcx)\n"
"  lea 8(%rsp), %rdx\n  mov %rdx, 64(%rcx)\n  mov (%rsp), %rdx\n  mov %rdx, 72(%rcx)\n"
"  movdqu %xmm6, 80(%rcx)\n  movdqu %xmm7, 96(%rcx)\n  movdqu %xmm8, 112(%rcx)\n  movdqu %xmm9, 128(%rcx)\n"
"  movdqu %xmm10, 144(%rcx)\n  movdqu %xmm11, 160(%rcx)\n  movdqu %xmm12, 176(%rcx)\n  movdqu %xmm13, 192(%rcx)\n"
"  movdqu %xmm14, 208(%rcx)\n  movdqu %xmm15, 224(%rcx)\n"
"  xor %eax, %eax\n  ret\n"
".globl vr_longjmp\nvr_longjmp:\n"
"  mov 0(%rcx), %rbx\n  mov 8(%rcx), %rbp\n  mov 16(%rcx), %rdi\n  mov 24(%rcx), %rsi\n"
"  mov 32(%rcx), %r12\n  mov 40(%rcx), %r13\n  mov 48(%rcx), %r14\n  mov 56(%rcx), %r15\n"
"  movdqu 80(%rcx), %xmm6\n  movdqu 96(%rcx), %xmm7\n  movdqu 112(%rcx), %xmm8\n  movdqu 128(%rcx), %xmm9\n"
"  movdqu 144(%rcx), %xmm10\n  movdqu 160(%rcx), %xmm11\n  movdqu 176(%rcx), %xmm12\n  movdqu 192(%rcx), %xmm13\n"
"  movdqu 208(%rcx), %xmm14\n  movdqu 224(%rcx), %xmm15\n"
"  mov 64(%rcx), %rsp\n  mov $1, %eax\n  jmp *72(%rcx)\n");
#else
__asm__(
".text\n.globl vr_setjmp\nvr_setjmp:\n"
"  mov %rbx, 0(%rdi)\n  mov %rbp, 8(%rdi)\n  mov %r12, 32(%rdi)\n  mov %r13, 40(%rdi)\n  mov %r14, 48(%rdi)\n  mov %r15, 56(%rdi)\n"
"  lea 8(%rsp), %rdx\n  mov %rdx, 64(%rdi)\n  mov (%rsp), %rdx\n  mov %rdx, 72(%rdi)\n  xor %eax, %eax\n  ret\n"
".globl vr_longjmp\nvr_longjmp:\n"
"  mov 0(%rdi), %rbx\n  mov 8(%rdi), %rbp\n  mov 32(%rdi), %r12\n  mov 40(%rdi), %r13\n  mov 48(%rdi), %r14\n  mov 56(%rdi), %r15\n"
"  mov 64(%rdi), %rsp\n  mov $1, %eax\n  jmp *72(%rdi)\n");
#endif
