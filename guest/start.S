/* Entry stub: the VMM jumps here already in 64-bit long mode. */
    .code64
    .section .text.start
    .global _start
_start:
    movq $stack_top, %rsp      /* set up the stack */
    xorq %rbp, %rbp
    call guest_main            /* run the C code */
1:  hlt                        /* if main returns, halt forever */
    jmp 1b

    .section .note.GNU-stack,"",@progbits
