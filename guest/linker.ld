/* Flat binary guest, loaded by the VMM at guest-physical 0x10000.
   The VMM sets the stack pointer to the top of guest RAM before starting us. */
ENTRY(_start)

SECTIONS
{
    . = 0x10000;
    .text   : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data   : { *(.data .data.*) }
    .bss    : { *(.bss .bss.*) *(COMMON) }

    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
