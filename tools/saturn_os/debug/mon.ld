/* Saturn OS game debugger: linked to run in CS0 cart RAM through the cache
   (0x02360000: the header the OS writes at 0x22360000, the same RAM; run
   cache-through it was too slow to trap every VDP2 register write). The state buffer is at 0x223B0000 and the
   snapshot for the OS at 0x223BF000, so everything (with the BSS) must end below 0x223B0000 (build.ps1 checks). */
OUTPUT_FORMAT("elf32-sh")
ENTRY(_mon_header)
SECTIONS
{
    . = 0x02360000;
    .text : { *(.text.head) *(.text*) *(.rodata*) }
    .data : { *(.data*) }
    . = ALIGN(4);
    _mon_bss_start = .;
    .bss : { *(.bss*) *(COMMON) }
    . = ALIGN(4);
    _mon_bss_end = .;
    /DISCARD/ : { *(.comment) }
}
