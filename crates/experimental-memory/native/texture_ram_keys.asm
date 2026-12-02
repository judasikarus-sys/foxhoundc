/* SPDX-License-Identifier: AGPL-3.0-only
   Benchmark candidate. Windows x64 leaf, unaligned inputs, SSE2 baseline. */
.text
.p2align 4
.globl fox_texture_keys_equal
.def fox_texture_keys_equal; .scl 2; .type 32; .endef
fox_texture_keys_equal:
    movdqu 0(%rcx), %xmm0
    movdqu 16(%rcx), %xmm1
    movdqu 0(%rdx), %xmm2
    movdqu 16(%rdx), %xmm3
    pcmpeqb %xmm2, %xmm0
    pcmpeqb %xmm3, %xmm1
    pand %xmm1, %xmm0
    pmovmskb %xmm0, %eax
    cmp $65535, %eax
    sete %al
    movzbl %al, %eax
    ret
