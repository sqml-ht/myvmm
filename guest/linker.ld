/* Flat binary guest, loaded by the VMM at guest-physical 0x10000 */
ENTRY(_start)

stack_top = 0x400000;      /* must equal the VMM's MEM_SIZE (4 MiB) */

SECTIONS
{
    . = 0x10000;
    .text   : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data   : { *(.data .data.*) }
    .bss    : { *(.bss .bss.*) *(COMMON) }

    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
