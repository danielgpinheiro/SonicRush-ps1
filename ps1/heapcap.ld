/* P03/P11 (EXTRA_LDSCRIPT, read after ps-exe.ld): the heap ends at the shared region under the overlay slot
 * (overlay.ld). */
__stack_start = __sru_low_slot;
ASSERT(__bss_end <= __sru_low_slot, "the image's .bss runs into the shared region");
ASSERT(__sru_bossrtovl_end <= __sru_overlay_slot, "the boss runtime runs into the overlay slot");
ASSERT(__sru_stagework_end <= __sru_overlay_slot, "the stage's work arrays run into the overlay slot");
ASSERT(__sru_testovl_end <= __sru_overlay_slot + 256K, "the test overlay is larger than the 256 KiB slot");
ASSERT(__sru_zonesovl_end <= __sru_overlay_slot + 148K, "ZONES.OVL exceeds its 148 KiB overlay budget (the battle part included)");
ASSERT(__sru_boss1ovl_end <= __sru_overlay_slot + 256K, "boss1 overlay exceeds the 256 KiB slot");
ASSERT(__sru_boss2ovl_end <= __sru_overlay_slot + 256K, "boss2 overlay exceeds the 256 KiB slot");
ASSERT(__sru_boss3ovl_end <= __sru_overlay_slot + 256K, "boss3 overlay exceeds the 256 KiB slot");
ASSERT(__sru_boss4ovl_end <= __sru_overlay_slot + 256K, "boss4 overlay exceeds the 256 KiB slot");
ASSERT(__sru_boss6ovl_end <= __sru_overlay_slot + 256K, "boss6 overlay exceeds the 256 KiB slot");
ASSERT(__sru_boss7ovl_end <= __sru_overlay_slot + 256K, "boss7 overlay exceeds the 256 KiB slot");
ASSERT(__sru_bossfovl_end <= __sru_overlay_slot + 256K, "bossf overlay exceeds the 256 KiB slot");
ASSERT(__sru_bossexovl_end <= __sru_overlay_slot + 256K, "bossex overlay exceeds the 256 KiB slot");
ASSERT(__sru_menusovl_end <= __sru_overlay_slot + 249K, "menus overlay exceeds 249 KiB: the sound bank of the menus takes its tables from the end of the 256 KiB slot (ps1/libc.cpp), without them the menus have no sound");
ASSERT(__sru_cutsceneovl_end <= __sru_overlay_slot + 256K, "cutscene overlay exceeds the 256 KiB slot");
/* the slot past CUTSCENE.OVL (whole sectors) holds the 3D scenes' boss work block (BossPs1Work, at most 36 KiB) */
ASSERT(__sru_specialovl_end + 2K + 32K <= __sru_overlay_slot + 256K, "special overlay leaves no room for the boss work block");
ASSERT(__sru_specialovl_end + 2K + 36K <= __sru_overlay_slot + 256K, "special overlay leaves no room for the boss work block");
ASSERT(__sru_cutsceneovl_end + 2K + 32K <= __sru_overlay_slot + 256K, "cutscene overlay leaves no room for the boss work block");
ASSERT(__sru_cutsceneovl_end + 2K + 36K <= __sru_overlay_slot + 256K, "cutscene overlay leaves no room for the boss work block");
