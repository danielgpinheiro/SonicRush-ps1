/*
 * P06 WP2: GTE limb vertex transform + Scratchpad face emitter.
 * - srLimbTransform: transforms nv vertices with RTPT/RTPS into RAM SrLimbRec[].
 * - srLimbDraw: transforms nv vertices with RTPT/RTPS into Scratchpad (0x1F800000,
 *   8 B/vert: {sxy, uint16 sz, uint16 uv}), runs hardware GTE NCLIP, computes OT
 *   bucket, and emits POLY_FT4 (Z-order) / POLY_FT3 directly into the DMA arena & OT.
 */
#define RTPT  cop2 0x0280030
#define RTPS  cop2 0x0180001
#define NCLIP cop2 0x01400006

    .set reorder
    .section .text.srLimbTransform, "ax", @progbits
    .global srLimbTransform
    .type srLimbTransform, @function

srLimbTransform:
    addiu $sp, $sp, -20
    sw $ra, 0($sp)
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    move $s0, $a0
    move $s1, $a1
    move $s2, $a2
    li $t9, 3
    blt $s2, $t9, 2f
1:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 20($s1)
    lwc2 $3, 24($s1)
    lwc2 $4, 40($s1)
    lwc2 $5, 44($s1)
    nop
    nop
    RTPT
    mfc2 $t0, $12
    mfc2 $t1, $13
    mfc2 $t2, $14
    mfc2 $t3, $17
    mfc2 $t4, $18
    mfc2 $t5, $19
    sw $t0, 0($s0)
    sw $t3, 4($s0)
    sw $t1, 8($s0)
    sw $t4, 12($s0)
    sw $t2, 16($s0)
    sw $t5, 20($s0)
    addiu $s1, $s1, 60
    addiu $s0, $s0, 24
    addiu $s2, $s2, -3
    li $t9, 3
    bge $s2, $t9, 1b
2:
    beqz $s2, 4f
3:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    nop
    nop
    RTPS
    mfc2 $t0, $14
    mfc2 $t1, $19
    sw $t0, 0($s0)
    sw $t1, 4($s0)
    addiu $s1, $s1, 20
    addiu $s0, $s0, 8
    addiu $s2, $s2, -1
    bgtz $s2, 3b
4:
    lw $ra, 0($sp)
    lw $s0, 4($sp)
    lw $s1, 8($sp)
    lw $s2, 12($sp)
    addiu $sp, $sp, 20
    jr $ra
    nop

/* -------------------------------------------------------------------------
 * void srLimbDraw(SrLimbDrawArgs *a0)
 *
 * Args offsets:
 *   0: verts   4: faces   8: nv      12: nf
 *  16: pageHi 20: clutHi 24: cullMode
 *  28: arena  32: ot     36: used    40: cap
 *  44: prims  48: words
 * ------------------------------------------------------------------------- */
    .section .text.srLimbDraw, "ax", @progbits
    .global srLimbDraw
    .type srLimbDraw, @function

srLimbDraw:
    addiu $sp, $sp, -40
    sw $ra, 0($sp)
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)

    move $s0, $a0
    lui $s7, 0x1f80             /* Scratchpad base 0x1F800000 */

    /* --- Pass 1: Transform nv vertices into Scratchpad (8 B/vert) --- */
    lw $s1, 0($s0)              /* verts */
    move $s2, $s7               /* dst = Scratchpad */
    lw $s3, 8($s0)              /* nv */
    li $t9, 3
    blt $s3, $t9, .Lvtail_chk

.Lvloop3:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 20($s1)
    lwc2 $3, 24($s1)
    lwc2 $4, 40($s1)
    lwc2 $5, 44($s1)
    lhu $t6, 14($s1)            /* uv0 (hides COP2 load latency) */
    lhu $t7, 34($s1)            /* uv1 */
    lhu $t8, 54($s1)            /* uv2 */
    RTPT
    mfc2 $t0, $12               /* SXY0 */
    mfc2 $t1, $13               /* SXY1 */
    mfc2 $t2, $14               /* SXY2 */
    mfc2 $t3, $17               /* SZ1 (v0) */
    mfc2 $t4, $18               /* SZ2 (v1) */
    mfc2 $t5, $19               /* SZ3 (v2) */
    sw $t0, 0($s2)
    sh $t3, 4($s2)
    sh $t6, 6($s2)
    sw $t1, 8($s2)
    sh $t4, 12($s2)
    sh $t7, 14($s2)
    sw $t2, 16($s2)
    sh $t5, 20($s2)
    sh $t8, 22($s2)
    addiu $s1, $s1, 60
    addiu $s2, $s2, 24
    addiu $s3, $s3, -3
    bge $s3, $t9, .Lvloop3

.Lvtail_chk:
    beqz $s3, .Lfaces_init
.Lvtail:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lhu $t6, 14($s1)            /* uv0 */
    addiu $s3, $s3, -1
    RTPS
    mfc2 $t0, $14               /* SXY2 */
    mfc2 $t3, $19               /* SZ3 */
    sw $t0, 0($s2)
    sh $t3, 4($s2)
    sh $t6, 6($s2)
    addiu $s1, $s1, 20
    addiu $s2, $s2, 8
    bgtz $s3, .Lvtail

    /* --- Pass 2: Face clipping, NCLIP, OT link, and POLY_FT4/FT3 emit --- */
.Lfaces_init:
    lw $s1, 4($s0)              /* faces */
    lw $s2, 12($s0)             /* nf */
    beqz $s2, .Lret

    lw $t0, 28($s0)             /* arena */
    lw $t1, 36($s0)             /* used */
    lw $t2, 40($s0)             /* cap */
    sll $t3, $t1, 2
    addu $s3, $t0, $t3          /* cur = &arena[used] */
    addiu $t2, $t2, -10
    sll $t2, $t2, 2
    addu $s4, $t0, $t2          /* lim = &arena[cap - 10] */
    lw $s5, 32($s0)             /* ot */
    lw $s6, 24($s0)             /* cullMode */

    lw $a3, 44($s0)             /* prims */
    /* We'll track words delta via (cur - startCur) - prims at exit! */

.Lfloop:
    bgtu $s3, $s4, .Lfdone      /* arena full */
    lbu $t0, 4($s1)             /* i0 */
    lbu $t1, 5($s1)             /* i1 */
    lbu $t2, 6($s1)             /* i2 */
    sll $t0, $t0, 3
    sll $t1, $t1, 3
    sll $t2, $t2, 3
    addu $t0, $t0, $s7          /* p0 */
    addu $t1, $t1, $s7          /* p1 */
    addu $t2, $t2, $s7          /* p2 */

    lhu $t3, 4($t0)             /* sz0 */
    lhu $t4, 4($t1)             /* sz1 */
    lhu $t5, 4($t2)             /* sz2 */
    sltiu $v0, $t3, 16
    bnez $v0, .Lfnext
    sltiu $v0, $t4, 16
    bnez $v0, .Lfnext
    sltiu $v0, $t5, 16
    bnez $v0, .Lfnext

    lw $a0, 0($t0)              /* sxy0 */
    lw $a1, 0($t1)              /* sxy1 */
    lw $a2, 0($t2)              /* sxy2 */
    lbu $t9, 0($s1)             /* n (3 or 4) */

    /* PS1 GPU hardware span guard: keep vertices inside [-350..669] x [-130..369]
     * so maxX-minX < 1020 (<1024) and maxY-minY < 500 (<512) and GPU never wraps/drops! */
    sll $v0, $a0, 16
    sra $v0, $v0, 16
    addiu $v0, $v0, 350
    sltiu $v0, $v0, 1020
    beqz $v0, .Lfnext
    sra $v0, $a0, 16
    addiu $v0, $v0, 130
    sltiu $v0, $v0, 500
    beqz $v0, .Lfnext

    sll $v0, $a1, 16
    sra $v0, $v0, 16
    addiu $v0, $v0, 350
    sltiu $v0, $v0, 1020
    beqz $v0, .Lfnext
    sra $v0, $a1, 16
    addiu $v0, $v0, 130
    sltiu $v0, $v0, 500
    beqz $v0, .Lfnext

    sll $v0, $a2, 16
    sra $v0, $v0, 16
    addiu $v0, $v0, 350
    sltiu $v0, $v0, 1020
    beqz $v0, .Lfnext
    sra $v0, $a2, 16
    addiu $v0, $v0, 130
    sltiu $v0, $v0, 500
    beqz $v0, .Lfnext

    beqz $s6, .Lnocull
    mtc2 $a0, $12               /* SXY0 */
    mtc2 $a1, $13               /* SXY1 */
    mtc2 $a2, $14               /* SXY2 */
    addu $t3, $t3, $t4          /* sz0 + sz1 (hides COP2 load latency) */
    addu $t3, $t3, $t5          /* sz0 + sz1 + sz2 */
    NCLIP
    mfc2 $v0, $24               /* MAC0 */
    li $v1, 1
    beq $s6, $v1, .Lcull_back
    bgtz $v0, .Lcull_done       /* cullFront: pass if cross > 0 */
    li $v1, 4
    bne $t9, $v1, .Lfnext       /* tri failed cullFront */
    lbu $t6, 7($s1)             /* quad: test 2nd triangle (i1, i3, i2) */
    sll $t6, $t6, 3
    addu $t6, $t6, $s7          /* p3 */
    lw $t8, 0($t6)              /* sxy3 */
    mtc2 $a1, $12               /* SXY0 = sxy1 */
    mtc2 $t8, $13               /* SXY1 = sxy3 */
    mtc2 $a2, $14               /* SXY2 = sxy2 */
    lhu $t7, 4($t6)             /* sz3 (hides COP2 load latency) */
    sltiu $v0, $t7, 16
    bnez $v0, .Lfnext
    NCLIP
    mfc2 $v0, $24
    blez $v0, .Lfnext           /* both quad tris culled */
    b .Lquad_have_p3
.Lcull_back:
    bltz $v0, .Lcull_done       /* cullBack: pass if cross < 0 */
    li $v1, 4
    bne $t9, $v1, .Lfnext       /* tri failed cullBack */
    lbu $t6, 7($s1)             /* quad: test 2nd triangle (i1, i3, i2) */
    sll $t6, $t6, 3
    addu $t6, $t6, $s7          /* p3 */
    lw $t8, 0($t6)              /* sxy3 */
    mtc2 $a1, $12               /* SXY0 = sxy1 */
    mtc2 $t8, $13               /* SXY1 = sxy3 */
    mtc2 $a2, $14               /* SXY2 = sxy2 */
    lhu $t7, 4($t6)             /* sz3 (hides COP2 load latency) */
    sltiu $v0, $t7, 16
    bnez $v0, .Lfnext
    NCLIP
    mfc2 $v0, $24
    bgez $v0, .Lfnext           /* both quad tris culled */
    b .Lquad_have_p3

.Lnocull:
    addu $t3, $t3, $t4
    addu $t3, $t3, $t5

.Lcull_done:
    li $v0, 4
    bne $t9, $v0, .Ltri

    /* --- Quad (POLY_FT4, 9 words, already Z-order i0, i1, i2, i3 in MFAC) --- */
    lbu $t6, 7($s1)             /* i3 */
    sll $t6, $t6, 3
    addu $t6, $t6, $s7          /* p3 */
    lhu $t7, 4($t6)             /* sz3 */
    sltiu $v0, $t7, 16
    bnez $v0, .Lfnext
    lw $t8, 0($t6)              /* sxy3 */
.Lquad_have_p3:
    sll $v0, $t8, 16
    sra $v0, $v0, 16
    addiu $v0, $v0, 350
    sltiu $v0, $v0, 1020
    beqz $v0, .Lfnext
    sra $v0, $t8, 16
    addiu $v0, $v0, 130
    sltiu $v0, $v0, 500
    beqz $v0, .Lfnext

    addu $t3, $t3, $t7          /* sz0 + sz1 + sz2 + sz3 */
    lw $v1, 52($s0)             /* zShift (8 for zScale=3; 8+(zScale-3) for high-precision models) */
    srlv $t3, $t3, $v1          /* fine depth resolution in 160..860 */
    addiu $t3, $t3, 160
    slti $v0, $t3, 861
    bnez $v0, .Lq_b_ok
    li $t3, 860
.Lq_b_ok:
    /* Link into ot[b] */
    sll $t3, $t3, 2
    addu $t3, $t3, $s5          /* &ot[b] */
    lw $t7, 0($t3)              /* oldHead */
    lui $v0, 0x00ff
    ori $v0, $v0, 0xffff
    and $t7, $t7, $v0
    lui $v1, 0x0900             /* 9 words */
    or $t7, $t7, $v1
    sw $t7, 0($s3)
    and $t7, $s3, $v0
    sw $t7, 0($t3)

    /* Emit POLY_FT4 payload (i0, i1, i2, i3 directly — already Z-order!) */
    lui $v0, 0x2c80
    ori $v0, $v0, 0x8080
    sw $v0, 4($s3)
    sw $a0, 8($s3)              /* sxy0 */
    lhu $t7, 6($t0)             /* uv0 */
    lw $v1, 20($s0)             /* clutHi */
    or $t7, $t7, $v1
    sw $t7, 12($s3)
    sw $a1, 16($s3)             /* sxy1 */
    lhu $t7, 6($t1)             /* uv1 */
    lw $v1, 16($s0)             /* pageHi */
    or $t7, $t7, $v1
    sw $t7, 20($s3)
    sw $a2, 24($s3)             /* sxy2 */
    lhu $t7, 6($t2)             /* uv2 */
    sw $t7, 28($s3)
    lhu $t7, 6($t6)             /* uv3 */
    sw $t8, 32($s3)             /* sxy3 (already in $t8) */
    sw $t7, 36($s3)
    addiu $s3, $s3, 40
    addiu $a3, $a3, 1
    b .Lfnext

    /* --- Triangle (POLY_FT3, 7 words) --- */
.Ltri:
    addu $t3, $t3, $t5          /* sz0 + sz1 + sz2 + sz2 */
    lw $v1, 52($s0)             /* zShift */
    srlv $t3, $t3, $v1
    addiu $t3, $t3, 160
    slti $v0, $t3, 861
    bnez $v0, .Lt_b_ok
    li $t3, 860
.Lt_b_ok:
    sll $t3, $t3, 2
    addu $t3, $t3, $s5          /* &ot[b] */
    lw $t8, 0($t3)
    lui $v0, 0x00ff
    ori $v0, $v0, 0xffff
    and $t8, $t8, $v0
    lui $v1, 0x0700             /* 7 words */
    or $t8, $t8, $v1
    sw $t8, 0($s3)
    and $t8, $s3, $v0
    sw $t8, 0($t3)

    lui $v0, 0x2480
    ori $v0, $v0, 0x8080
    sw $v0, 4($s3)
    sw $a0, 8($s3)
    lhu $t7, 6($t0)
    lw $v1, 20($s0)             /* clutHi */
    or $t7, $t7, $v1
    sw $t7, 12($s3)
    sw $a1, 16($s3)
    lhu $t7, 6($t1)
    lw $v1, 16($s0)             /* pageHi */
    or $t7, $t7, $v1
    sw $t7, 20($s3)
    sw $a2, 24($s3)
    lhu $t7, 6($t2)
    sw $t7, 28($s3)
    addiu $s3, $s3, 32
    addiu $a3, $a3, 1

.Lfnext:
    addiu $s1, $s1, 8
    addiu $s2, $s2, -1
    bgtz $s2, .Lfloop

.Lfdone:
    /* Write back used, prims, words */
    lw $t0, 28($s0)             /* arena */
    lw $t1, 36($s0)             /* old used */
    subu $t2, $s3, $t0
    srl $t2, $t2, 2             /* new used */
    sw $t2, 36($s0)
    lw $t3, 44($s0)             /* old prims */
    sw $a3, 44($s0)
    subu $t4, $t2, $t1          /* delta total words (headers + payloads) */
    subu $t5, $a3, $t3          /* delta prims (each has 1 header word) */
    subu $t4, $t4, $t5          /* delta payload words */
    lw $t6, 48($s0)
    addu $t6, $t6, $t4
    sw $t6, 48($s0)

.Lret:
    lw $ra, 0($sp)
    lw $s0, 4($sp)
    lw $s1, 8($sp)
    lw $s2, 12($sp)
    lw $s3, 16($sp)
    lw $s4, 20($sp)
    lw $s5, 24($sp)
    lw $s6, 28($sp)
    lw $s7, 32($sp)
    addiu $sp, $sp, 40
    jr $ra
    nop

/* -------------------------------------------------------------------------
 * void srLimbFaces(SrLimbDrawArgs *a0)
 * Same as Pass 2 of srLimbDraw: vertices are already transformed in
 * Scratchpad 0x1F800000 (used for mixed-bone stitching limbs where lfl & 1).
 * Kept in .text.srLimbDraw so the local branch to .Lfaces_init stays intra-section.
 * ------------------------------------------------------------------------- */
    .global srLimbFaces
    .type srLimbFaces, @function

srLimbFaces:
    addiu $sp, $sp, -40
    sw $ra, 0($sp)
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)
    move $s0, $a0
    lui $s7, 0x1f80
    b .Lfaces_init
    nop

/* -------------------------------------------------------------------------
 * void srLimbDrawMixed(SrLimbDrawArgs *a0, const uint32_t *gtePal a1, uint32_t *lastPiPtr a2)
 * Transforms mixed-bone limbs into Scratchpad 0x1F800000 (batching 3 verts
 * via RTPT whenever 3 consecutive vertices share the same bone palette), then
 * branches directly into .Lfaces_init with zero extra call overhead.
 * ------------------------------------------------------------------------- */
    .global srLimbDrawMixed
    .type srLimbDrawMixed, @function

srLimbDrawMixed:
    addiu $sp, $sp, -40
    sw $ra, 0($sp)
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)

    move $s0, $a0
    lui $s7, 0x1f80
    lw $s1, 0($s0)              /* verts */
    move $s2, $s7               /* dst = Scratchpad */
    lw $s3, 8($s0)              /* nv */
    move $s4, $a1               /* gtePal base (32 B/entry) */
    move $s5, $a2               /* lastPiPtr */
    lw $s6, 0($s5)              /* lastPi */
    beqz $s3, .Lmx_done

.Lmx_loop:
    lhu $t0, 6($s1)             /* vpi */
    beq $t0, $s6, .Lmx_loaded
    move $s6, $t0
    sll $t1, $t0, 5
    addu $t1, $t1, $s4          /* &gtePal[vpi][0] */
    lw $t2, 0($t1)
    lw $t3, 4($t1)
    lw $t4, 8($t1)
    lw $t5, 12($t1)
    ctc2 $t2, $0
    ctc2 $t3, $1
    ctc2 $t4, $2
    ctc2 $t5, $3
    lw $t2, 16($t1)
    lw $t3, 20($t1)
    lw $t4, 24($t1)
    lw $t5, 28($t1)
    ctc2 $t2, $4
    ctc2 $t3, $5
    ctc2 $t4, $6
    ctc2 $t5, $7

.Lmx_loaded:
    li $t9, 3
    blt $s3, $t9, .Lmx_one
    lhu $t1, 26($s1)            /* vpi of vert 1 */
    bne $t1, $s6, .Lmx_one
    lhu $t2, 46($s1)            /* vpi of vert 2 */
    bne $t2, $s6, .Lmx_one

    /* 3 consecutive verts share bone $s6: transform via RTPT! */
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 20($s1)
    lwc2 $3, 24($s1)
    lwc2 $4, 40($s1)
    lwc2 $5, 44($s1)
    lhu $t6, 14($s1)
    lhu $t7, 34($s1)
    lhu $t8, 54($s1)
    RTPT
    mfc2 $t0, $12
    mfc2 $t1, $13
    mfc2 $t2, $14
    mfc2 $t3, $17
    mfc2 $t4, $18
    mfc2 $t5, $19
    sw $t0, 0($s2)
    sh $t3, 4($s2)
    sh $t6, 6($s2)
    sw $t1, 8($s2)
    sh $t4, 12($s2)
    sh $t7, 14($s2)
    sw $t2, 16($s2)
    sh $t5, 20($s2)
    sh $t8, 22($s2)
    addiu $s1, $s1, 60
    addiu $s2, $s2, 24
    addiu $s3, $s3, -3
    bgtz $s3, .Lmx_loop
    b .Lmx_done

.Lmx_one:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lhu $t6, 14($s1)
    addiu $s3, $s3, -1
    RTPS
    mfc2 $t0, $14
    mfc2 $t3, $19
    sw $t0, 0($s2)
    sh $t3, 4($s2)
    sh $t6, 6($s2)
    addiu $s1, $s1, 20
    addiu $s2, $s2, 8
    bgtz $s3, .Lmx_loop

.Lmx_done:
    sw $s6, 0($s5)
    b .Lfaces_init
    nop
