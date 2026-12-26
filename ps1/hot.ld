/* P19 (--section-ordering-file): routines that run in turn sit next to each other. The instruction cache is 4 KiB,
 * direct-mapped: two routines whose addresses agree modulo 4 KiB throw each other out at every turn. */
.text : {
    /* a model's faces */
    *(.text._ZN12_GLOBAL__N_1L16emitCurrentModel*)
    *limb_hot.o(.text*)
    /* a joint of a pose */
    *(.text._ZN2sr8mtx43MulEPlPKlS2_S2_)
    *(.text._ZN12_GLOBAL__N_1L14propagateJoint*)
    *(.text._ZN12_GLOBAL__N_1L15daniSampleJoint*)
    /* an object's picture */
    *(.text.obj_draw2d_ex)
    *(.text._ZN12_GLOBAL__N_1L12drawObjSprAt*)
    *(.text._ZN12_GLOBAL__N_1L11emitQuadFT4*)
    /* the ground under the player */
    *(.text.dcp_probe)
    *(.text.dcp_probe_long)
    /* the ground under an object */
    *(.text.get_tile)
    *(.text.colmap_probe_for_obj)
    /* the objects' turn */
    *(.text.obj_main_body)
    *(.text.rect_check_all)
}
