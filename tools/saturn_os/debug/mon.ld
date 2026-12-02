/* Saturn OS game debugger: linked to run in CS0 cart RAM (cache-through),
   from the header at 0x22360000. The snapshot for the OS is at 0x223BF000,
   so everything (with the BSS) must end below it (build.ps1 checks). */
OUTPUT_FORMAT("elf32-sh")
ENTRY(_mon_header)
SECTIONS
{
    . = 0x22360000;
    .text : { *(.text.head) *(.text*) *(.rodata*) }
    .data : { *(.data*) }
    . = ALIGN(4);
    _mon_bss_start = .;
    .bss : { *(.bss*) *(COMMON) }
    . = ALIGN(4);
    _mon_bss_end = .;
    /DISCARD/ : { *(.comment) }
}
