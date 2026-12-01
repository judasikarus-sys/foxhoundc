/* Windows x64 C ABI: RCX stats, RDX input bytes, R8 scratch bytes,
   R9D status. This leaf routine uses only volatile registers. */
.text
.p2align 4
.globl fox_bc7_observe
.def fox_bc7_observe; .scl 2; .type 32; .endef
fox_bc7_observe:
    testq %rcx, %rcx
    je .Ldone
    addq $1, 0(%rcx)
    addq %rdx, 16(%rcx)
    testl %r9d, %r9d
    je .Lpeak
    addq $1, 8(%rcx)
.Lpeak:
    cmpq 24(%rcx), %r8
    jbe .Ldone
    movq %r8, 24(%rcx)
.Ldone:
    ret
