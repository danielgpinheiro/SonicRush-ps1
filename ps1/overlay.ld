/*
 * P03/P11: the overlay slot (nugget's OVERLAYSCRIPT, read before ps-exe.ld).
 *
 * Two sibling overlays share the fixed top-of-RAM slot at 0x801C0000:
 *   .testovl   P03 boot self-test overlay (TEST.OVL), executed once during boot.
 *   .zonesovl  P11 Zones 2..7 object + player-gimmick code/data/bss (ZONES.OVL),
 *              loaded by coreStart() right after TEST.OVL finishes (~110 KiB),
 *              leaving the remaining ~146 KiB of OverlaySlot for resident
 *              Z*SPR.PAK + Z*GMK.PAK + transient VRAM/SPU upload scratch.
 *
 * __heap_base starts the heap at __bss_end; heapcap.ld stops it at __sru_overlay_slot.
 */
__sru_overlay_slot = 0x801C0000;

__heap_base = __bss_end;

SECTIONS {
    OVERLAY __sru_overlay_slot : NOCROSSREFS {
        .testovl {
            __sru_testovl_start = .;
            KEEP(*(.testovl))
            . = ALIGN(4);
            __sru_testovl_end = .;
        }
        .zonesovl {
            __sru_zonesovl_start = .;
            *obj_water.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pwater.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_mirage.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pmirage.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_carnival.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pcarnival.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_crisis.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pcrisis.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_altitude.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_paltitude.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_deadline.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pdeadline.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_zonesovl_end = .;
        }
    }
}
