/* linker.ld - NEBULA-OS, 32-bit x86, loaded at 1 MiB by a Multiboot loader.
 * Exports _kernel_start/_kernel_end (page aligned) so the PMM can reserve the
 * whole kernel image including .bss (stack, PMM bitmaps). */
ENTRY(_start)

SECTIONS
{
    . = 1M;
    _kernel_start = .;

    .multiboot : { KEEP(*(.multiboot)) }

    .text : ALIGN(4) {
        __text_start = .;
        *(.text .text.*)
    }

    .rodata : ALIGN(4) {
        *(.rodata .rodata.*)
        __text_end = .;
    }

    .data : ALIGN(4) { *(.data .data.*) }

    .bss : ALIGN(4096) {
        *(COMMON)
        *(.bss .bss.*)
    }

    . = ALIGN(4096);
    _kernel_end = .;

    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
