ENTRY(_start)
SECTIONS {
    . = 0x40080000;
    .text : {
        *(.text)
        *(.text.*)
    }
    /* Exception vectors: 2048-byte aligned, own section so the
     * alignment survives regardless of .text ordering. */
    .vectors : {
        . = ALIGN(2048);
        *(.vectors)
    }
    .rodata : {
        *(.rodata)
        *(.rodata.*)
    }
    .data : {
        *(.data)
        *(.data.*)
    }
    .bss : {
        __bss_start = .;
        *(.bss)
        *(.bss.*)
        *(COMMON)
        __bss_end = .;
    }
}
