/* Flat binary guest, loaded by the VMM at guest-physical 0x10000 */
ENTRY(_start)

stack_top = 0x1000000;     /* must equal the VMM MEM_SIZE (16 MiB) */

SECTIONS
{
    . = 0x10000;
    .text   : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data   : { *(.data .data.*) }
    .bss    : { *(.bss .bss.*) *(COMMON) }

    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
