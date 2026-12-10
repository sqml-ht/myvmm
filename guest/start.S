/* Entry stub: the VMM jumps here already in 64-bit long mode,
   with RSP pointing at the top of guest RAM. */
    .code64
    .section .text.start
    .global _start
_start:
    xorq %rbp, %rbp
    call guest_main            /* run the C code */
1:  hlt                        /* if main returns, halt forever */
    jmp 1b

    .section .note.GNU-stack,"",@progbits
