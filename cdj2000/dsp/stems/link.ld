/* The stems program (dsp/stems): code and data in the SDRAM stock leaves
   unused, from 0xC0100000; its stack below 0xC0800000, where the shared
   page buffers start (dsp/stems/shared.h). */
ENTRY(_start)
SECTIONS
{
    . = 0xC0100000;
    .text : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.* .const .const.*) }
    .data : { *(.data .data.* .neardata .neardata.* .fardata .fardata.*) }
    . = ALIGN(8);
    __bss_start = .;
    .bss (NOLOAD) : { *(.bss .bss.* .nearbss .far .far.* COMMON) }
    . = ALIGN(8);
    __bss_end = .;
    /DISCARD/ : { *(.c6xabi.exidx* .c6xabi.extab* .comment .note*) }
}
