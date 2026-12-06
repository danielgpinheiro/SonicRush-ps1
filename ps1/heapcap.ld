/* P03/P11 (EXTRA_LDSCRIPT, read after ps-exe.ld): the heap ends at the overlay slot (overlay.ld). */
__stack_start = __sru_overlay_slot;
ASSERT(__bss_end <= __sru_overlay_slot, "the image's .bss runs into the overlay slot");
ASSERT(__sru_testovl_end <= __sru_overlay_slot + 256K, "the test overlay is larger than the 256 KiB slot");
ASSERT(__sru_zonesovl_end <= __sru_overlay_slot + 144K, "ZONES.OVL exceeds its 144 KiB overlay budget");
