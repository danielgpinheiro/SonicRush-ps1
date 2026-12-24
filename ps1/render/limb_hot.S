/*
 * P06 WP2: GTE limb vertex transform + Scratchpad face emitter.
 * - srLimbTransform: transforms nv vertices with RTPT/RTPS into RAM SrLimbRec[].
 * - srLimbDraw: transforms nv vertices with RTPT/RTPS into Scratchpad (0x1F800000,
 *   8 B/vert: {sxy, uint16 sz, uint16 uv}), runs hardware GTE NCLIP, computes OT
 *   bucket, and emits POLY_FT4 (Z-order) / POLY_FT3 directly into the DMA arena & OT.
 * A vertex is 12 bytes: int16 x, y, z, uint16 palette index, uint8 u, v, 2 bytes unused (pm1.hh kVtxBytes).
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
    lwc2 $2, 12($s1)
    lwc2 $3, 16($s1)
    lwc2 $4, 24($s1)
    lwc2 $5, 28($s1)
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
    addiu $s1, $s1, 36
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
    addiu $s1, $s1, 12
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
    lwc2 $2, 12($s1)
    lwc2 $3, 16($s1)
    lwc2 $4, 24($s1)
    lwc2 $5, 28($s1)
    lhu $t6, 8($s1)            /* uv0 (hides COP2 load latency) */
    lhu $t7, 20($s1)            /* uv1 */
    lhu $t8, 32($s1)            /* uv2 */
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
    addiu $s1, $s1, 36
    addiu $s2, $s2, 24
    addiu $s3, $s3, -3
    bge $s3, $t9, .Lvloop3

.Lvtail_chk:
    beqz $s3, .Lfaces_init
.Lvtail:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lhu $t6, 8($s1)            /* uv0 */
    addiu $s3, $s3, -1
    RTPS
    mfc2 $t0, $14               /* SXY2 */
    mfc2 $t3, $19               /* SZ3 */
    sw $t0, 0($s2)
    sh $t3, 4($s2)
    sh $t6, 6($s2)
    addiu $s1, $s1, 12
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
    addu $t3, $t3, $t7          /* sz0 + sz1 + sz2 + sz3 (frees $t4, $t5, $t7, $t9) */

    /* Exact PS1 GPU bounds + screen cull + span guard for quad (a0, a1, a2, t8):
     * x in [-1020..1020], y in [-510..510], maxX-minX < 1020, maxY-minY < 508,
     * and overlaps [0..319] x [0..239]. Never drops valid large floor quads! */
    sll $t4, $a0, 16
    sra $t4, $t4, 16            /* minX = x0 */
    move $t5, $t4               /* maxX = x0 */
    sll $v0, $a1, 16
    sra $v0, $v0, 16            /* x1 */
    slt $v1, $v0, $t4
    beqz $v1, .Lqx1a
    move $t4, $v0
.Lqx1a:
    slt $v1, $t5, $v0
    beqz $v1, .Lqx1b
    move $t5, $v0
.Lqx1b:
    sll $v0, $a2, 16
    sra $v0, $v0, 16            /* x2 */
    slt $v1, $v0, $t4
    beqz $v1, .Lqx2a
    move $t4, $v0
.Lqx2a:
    slt $v1, $t5, $v0
    beqz $v1, .Lqx2b
    move $t5, $v0
.Lqx2b:
    sll $v0, $t8, 16
    sra $v0, $v0, 16            /* x3 */
    slt $v1, $v0, $t4
    beqz $v1, .Lqx3a
    move $t4, $v0
.Lqx3a:
    slt $v1, $t5, $v0
    beqz $v1, .Lqx3b
    move $t5, $v0
.Lqx3b:
    bltz $t5, .Lfnext           /* maxX < 0 */
    slti $v0, $t4, 320
    beqz $v0, .Lfnext           /* minX >= 320 */
    addiu $v0, $t4, 1020
    bltz $v0, .Lfnext           /* minX < -1020 */
    slti $v0, $t5, 1021
    beqz $v0, .Lfnext           /* maxX > 1020 */
    subu $v0, $t5, $t4
    sltiu $v0, $v0, 1020
    beqz $v0, .Lfnext           /* maxX - minX >= 1020 */

    sra $t4, $a0, 16            /* minY = y0 */
    move $t5, $t4               /* maxY = y0 */
    sra $v0, $a1, 16            /* y1 */
    slt $v1, $v0, $t4
    beqz $v1, .Lqy1a
    move $t4, $v0
.Lqy1a:
    slt $v1, $t5, $v0
    beqz $v1, .Lqy1b
    move $t5, $v0
.Lqy1b:
    sra $v0, $a2, 16            /* y2 */
    slt $v1, $v0, $t4
    beqz $v1, .Lqy2a
    move $t4, $v0
.Lqy2a:
    slt $v1, $t5, $v0
    beqz $v1, .Lqy2b
    move $t5, $v0
.Lqy2b:
    sra $v0, $t8, 16            /* y3 */
    slt $v1, $v0, $t4
    beqz $v1, .Lqy3a
    move $t4, $v0
.Lqy3a:
    slt $v1, $t5, $v0
    beqz $v1, .Lqy3b
    move $t5, $v0
.Lqy3b:
    bltz $t5, .Lfnext           /* maxY < 0 */
    slti $v0, $t4, 240
    beqz $v0, .Lfnext           /* minY >= 240 */
    addiu $v0, $t4, 510
    bltz $v0, .Lfnext           /* minY < -510 */
    slti $v0, $t5, 511
    beqz $v0, .Lfnext           /* maxY > 510 */
    subu $v0, $t5, $t4
    sltiu $v0, $v0, 508
    beqz $v0, .Lfnext           /* maxY - minY >= 508 */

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
    lw $v0, 56($s0)             /* tintRgb (0x00BBGGRR, default 0x00808080) */
    lui $v1, 0x2c00
    or $v0, $v0, $v1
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
    addu $t3, $t3, $t5          /* sz0 + sz1 + sz2 + sz2 (frees $t4, $t5, $t6, $t7, $t8) */

    /* Exact PS1 GPU bounds + screen cull + span guard for triangle (a0, a1, a2) */
    sll $t4, $a0, 16
    sra $t4, $t4, 16            /* minX = x0 */
    move $t5, $t4               /* maxX = x0 */
    sll $v0, $a1, 16
    sra $v0, $v0, 16            /* x1 */
    slt $v1, $v0, $t4
    beqz $v1, .Ltx1a
    move $t4, $v0
.Ltx1a:
    slt $v1, $t5, $v0
    beqz $v1, .Ltx1b
    move $t5, $v0
.Ltx1b:
    sll $v0, $a2, 16
    sra $v0, $v0, 16            /* x2 */
    slt $v1, $v0, $t4
    beqz $v1, .Ltx2a
    move $t4, $v0
.Ltx2a:
    slt $v1, $t5, $v0
    beqz $v1, .Ltx2b
    move $t5, $v0
.Ltx2b:
    bltz $t5, .Lfnext
    slti $v0, $t4, 320
    beqz $v0, .Lfnext
    addiu $v0, $t4, 1020
    bltz $v0, .Lfnext
    slti $v0, $t5, 1021
    beqz $v0, .Lfnext
    subu $v0, $t5, $t4
    sltiu $v0, $v0, 1020
    beqz $v0, .Lfnext

    sra $t4, $a0, 16            /* minY = y0 */
    move $t5, $t4               /* maxY = y0 */
    sra $v0, $a1, 16            /* y1 */
    slt $v1, $v0, $t4
    beqz $v1, .Lty1a
    move $t4, $v0
.Lty1a:
    slt $v1, $t5, $v0
    beqz $v1, .Lty1b
    move $t5, $v0
.Lty1b:
    sra $v0, $a2, 16            /* y2 */
    slt $v1, $v0, $t4
    beqz $v1, .Lty2a
    move $t4, $v0
.Lty2a:
    slt $v1, $t5, $v0
    beqz $v1, .Lty2b
    move $t5, $v0
.Lty2b:
    bltz $t5, .Lfnext
    slti $v0, $t4, 240
    beqz $v0, .Lfnext
    addiu $v0, $t4, 510
    bltz $v0, .Lfnext
    slti $v0, $t5, 511
    beqz $v0, .Lfnext
    subu $v0, $t5, $t4
    sltiu $v0, $v0, 508
    beqz $v0, .Lfnext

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

    lw $v0, 56($s0)             /* tintRgb (0x00BBGGRR) */
    lui $v1, 0x2400
    or $v0, $v0, $v1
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
    lhu $t1, 18($s1)            /* vpi of vert 1 */
    bne $t1, $s6, .Lmx_one
    lhu $t2, 30($s1)            /* vpi of vert 2 */
    bne $t2, $s6, .Lmx_one

    /* 3 consecutive verts share bone $s6: transform via RTPT! */
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 12($s1)
    lwc2 $3, 16($s1)
    lwc2 $4, 24($s1)
    lwc2 $5, 28($s1)
    lhu $t6, 8($s1)
    lhu $t7, 20($s1)
    lhu $t8, 32($s1)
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
    addiu $s1, $s1, 36
    addiu $s2, $s2, 24
    addiu $s3, $s3, -3
    bgtz $s3, .Lmx_loop
    b .Lmx_done

.Lmx_one:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lhu $t6, 8($s1)
    addiu $s3, $s3, -1
    RTPS
    mfc2 $t0, $14
    mfc2 $t3, $19
    sw $t0, 0($s2)
    sh $t3, 4($s2)
    sh $t6, 6($s2)
    addiu $s1, $s1, 12
    addiu $s2, $s2, 8
    bgtz $s3, .Lmx_loop

.Lmx_done:
    sw $s6, 0($s5)
    b .Lfaces_init
    nop

/*
 * unsigned srLimbCodes(unsigned nv, uint8_t *code): what srLimbDraw's points in the scratchpad say about their faces
 * (boss_ps1.cpp nearFaces), one byte a point, all of them together returned:
 *   1 left of the view, 2 right, 4 above, 8 below; 32 x outside -340..679 or y outside -133..373: a face can be larger
 *   than the GPU draws; 16 alone: sz below 16, the point has no place on the screen.
 */
    .section .text.srLimbDraw, "ax", @progbits
    .global srLimbCodes
    .type srLimbCodes, @function

srLimbCodes:
    lui $a2, 0x1f80
    li $a3, 319
    li $t8, 239
    li $v0, 0
    li $t7, 16
1:
    lw $t0, 0($a2)
    lhu $t1, 4($a2)
    addiu $a0, $a0, -1
    sll $t2, $t0, 16
    sra $t2, $t2, 16            /* x */
    sra $t3, $t0, 16            /* y */
    li $t4, 16
    slt $t5, $t1, $t7
    bnez $t5, 2f
    srl $t4, $t2, 31
    slt $t5, $a3, $t2
    sll $t5, $t5, 1
    or $t4, $t4, $t5
    srl $t5, $t3, 31
    sll $t5, $t5, 2
    or $t4, $t4, $t5
    slt $t5, $t8, $t3
    sll $t5, $t5, 3
    or $t4, $t4, $t5
    addiu $t5, $t2, 340
    sltiu $t5, $t5, 1020
    addiu $t6, $t3, 133
    sltiu $t6, $t6, 507
    and $t5, $t5, $t6
    bnez $t5, 2f
    ori $t4, $t4, 32
2:
    sb $t4, 0($a1)
    or $v0, $v0, $t4
    addiu $a1, $a1, 1
    addiu $a2, $a2, 8
    bgtz $a0, 1b
    jr $ra
