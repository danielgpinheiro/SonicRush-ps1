/* P03 WP1 (EXTRA_LDSCRIPT, read after ps-exe.ld): the heap ends at the overlay slot (overlay.ld). */
__stack_start = __sru_overlay_slot;
ASSERT(__bss_end <= __sru_overlay_slot, "the image's .bss runs into the overlay slot");
ASSERT(__sru_testovl_end <= __sru_overlay_slot + 256K, "the overlay is larger than the 256 KiB slot");
