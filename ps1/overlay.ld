/*
 * P03 WP3: the overlay slot (nugget's OVERLAYSCRIPT, read before ps-exe.ld).
 *
 * The overlay's code is linked at a fixed address in the top 256 KiB of RAM, outside .bss: it is copied out of the
 * ELF as Overlay.testovl (nugget's objcopy rule), left out of the EXE, mastered as TEST.OVL and read back into the
 * same address by main.cpp. __heap_base starts the heap at .bss; heapcap.ld stops it at this slot.
 */
__sru_overlay_slot = 0x801C0000;

__heap_base = __bss_end;

SECTIONS {
    .testovl __sru_overlay_slot : {
        __sru_testovl_start = .;
        KEEP(*(.testovl))
        . = ALIGN(4);
        __sru_testovl_end = .;
    }
}
