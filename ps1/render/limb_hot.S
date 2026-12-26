/*
 * P06 WP2: GTE limb vertex transform + Scratchpad face emitter.
 * - srLimbTransform: transforms nv vertices with RTPT/RTPS into RAM SrLimbRec[].
 * - srLimbDraw: transforms nv vertices with RTPT/RTPS into Scratchpad (0x1F800000,
 *   8 B/vert: {sxy, uint16 sz, uint16 uv}), runs hardware GTE NCLIP, computes OT
 *   bucket, and emits POLY_FT4 (Z-order) / POLY_FT3 directly into the DMA arena & OT.
 *   P19: a limb wholly inside the view needs no test a face; of any other each point gets a code (srLimbCodes), a limb
 *   wholly outside is left there, and only faces with a point near the camera or far out take the GPU's size check.
 * limb_win.S takes srLimbDraw from here a second time as srLimbDrawWin (LIMB_WIN): each packet with a texture window.
 * A vertex is 12 bytes: int16 x, y, z, uint16 palette index, uint8 u, v, 2 bytes unused (pm1.hh kVtxBytes).
 */
#ifdef LIMB_WIN
#define srLimbDraw srLimbDrawWin
#define PRE 4                   /* a packet's own words start one later: the window comes first, its reset last */
#define ROOM 12
#define SPENT lui $v0, 0xe200
#define WINDOW(at) sw $ra, 4($s3); sw $v0, at($s3)
#define MOVE(uv) addu uv, uv, $a1
#else
#define PRE 0
#define ROOM 10
#define SPENT
#define WINDOW(at)
#define MOVE(uv)
#endif

#define RTPT  cop2 0x0280030
#define RTPS  cop2 0x0180001
#define NCLIP cop2 0x01400006
#define RTV0TR cop2 0x0480012

#define CODE  0x200             /* a point's code in the scratchpad, from its record */
#define ALL   0x00ef013f        /* (239 << 16 | 319) - sxy: bits 15 / 31 are set right of / below the view */

    .set reorder
#ifndef LIMB_WIN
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

#endif

/* -------------------------------------------------------------------------
 * void srLimbDraw(SrLimbDrawArgs *a0)
 *
 * Args offsets:
 *   0: verts   4: faces   8: nv      12: nf
 *  16: pageHi 20: clutHi 24: cullMode
 *  28: arena  32: ot     36: used    40: cap
 *  44: prims  48: words  52: zShift  56: tintRgb
 *  60: near   64: left (out)             68: window, 72: uv (srLimbDrawWin)
 *  76: list (out)
 * ------------------------------------------------------------------------- */
    .section .text.srLimbDraw, "ax", @progbits
    .global srLimbDraw
    .type srLimbDraw, @function

srLimbDraw:
    addiu $sp, $sp, -40
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)
    sw $fp, 36($sp)
    move $s0, $a0
    lui $s7, 0x1f80             /* Scratchpad base 0x1F800000 */
#ifdef LIMB_WIN
    sw $ra, 0($sp)
    lw $ra, 68($s0)             /* the window's command word */
    lw $a1, 72($s0)             /* how far the texels are on */
#endif

    /* --- Pass 1: Transform nv vertices into Scratchpad (8 B/vert) ---
     * a3 collects bit 15 / 31 of sxy and of ALL - sxy: 0 = every point is on the screen. A triple's own are added while
     * the next one is in the GTE. */
    lw $s1, 0($s0)              /* verts */
    lw $s3, 8($s0)              /* nv */
    move $s2, $s7               /* dst = Scratchpad */
    li $v1, ALL
    li $a3, 0
    li $t0, 0
    li $t1, 0
    li $t2, 0
    addiu $s3, $s3, -3
    bltz $s3, .Lvtail_chk

.Lvloop3:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 12($s1)
    lwc2 $3, 16($s1)
    lwc2 $4, 24($s1)
    lwc2 $5, 28($s1)
    subu $t3, $v1, $t0          /* (hides COP2 load latency) */
    or $a3, $a3, $t0
    RTPT                        /* 23 cycles: the loads from memory below are free */
    or $a3, $a3, $t3
    lhu $t6, 8($s1)             /* uv0 */
    lhu $t7, 20($s1)            /* uv1 */
    lhu $t8, 32($s1)            /* uv2 */
    subu $t3, $v1, $t1
    or $a3, $a3, $t1
    or $a3, $a3, $t3
    subu $t3, $v1, $t2
    or $a3, $a3, $t2
    or $a3, $a3, $t3
    addiu $s1, $s1, 36
    addiu $s3, $s3, -3
    MOVE($t6)
    MOVE($t7)
    MOVE($t8)
    mfc2 $t0, $12               /* SXY0 */
    mfc2 $t1, $13               /* SXY1 */
    mfc2 $t2, $14               /* SXY2 */
    swc2 $17, 4($s2)            /* SZ1 (v0); uv goes over its upper half */
    swc2 $18, 12($s2)           /* SZ2 (v1) */
    swc2 $19, 20($s2)           /* SZ3 (v2) */
    sw $t0, 0($s2)
    sh $t6, 6($s2)
    sw $t1, 8($s2)
    sh $t7, 14($s2)
    sw $t2, 16($s2)
    sh $t8, 22($s2)
    addiu $s2, $s2, 24
    bgez $s3, .Lvloop3

.Lvtail_chk:
    addiu $s3, $s3, 3
    beqz $s3, .Lclass
.Lvtail:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lhu $t6, 8($s1)             /* uv0 */
    addiu $s3, $s3, -1
    RTPS
    subu $t3, $v1, $t0
    or $a3, $a3, $t0
    or $a3, $a3, $t3
    addiu $s1, $s1, 12
    MOVE($t6)
    mfc2 $t0, $14               /* SXY2 */
    swc2 $19, 4($s2)            /* SZ3 */
    sw $t0, 0($s2)
    sh $t6, 6($s2)
    addiu $s2, $s2, 8
    bgtz $s3, .Lvtail

    /* --- the limb's class --- */
.Lclass:
    subu $t3, $v1, $t0
    or $a3, $a3, $t0
    or $a3, $a3, $t3
    subu $t3, $v1, $t1
    or $a3, $a3, $t1
    or $a3, $a3, $t3
    subu $t3, $v1, $t2
    or $a3, $a3, $t2
    or $a3, $a3, $t3
.Lclassed:
    li $t3, 0x80008000
    and $a3, $a3, $t3
    lw $t4, 60($s0)             /* near: a point may be behind the camera's plane */
    lw $t9, 8($s0)              /* nv */
    or $a3, $a3, $t4
    sw $zero, 64($s0)           /* left */
    beqz $a3, .Linside

    /* a code a point: 1 left of the view, 2 right, 4 above, 8 below; 32 x outside -340..679 or y outside -133..373: a
     * face can be larger than the GPU draws; 16 alone: sz below 16, the point has no place on the screen */
.Lcodes:
    beqz $t9, .Lret
    move $a2, $s7
    li $v0, 0                   /* any */
    li $v1, 15                  /* all */
    li $s1, ALL
    li $s2, 0x80008000
.Lcode:
    lw $t2, 0($a2)              /* most points are inside, also of a limb that is not */
    lhu $t1, 4($a2)
    subu $t3, $s1, $t2
    or $t3, $t3, $t2
    and $t3, $t3, $s2
    sltiu $t5, $t1, 16
    or $t3, $t3, $t5
    bnez $t3, .Lcoding
    sb $zero, CODE($a2)
    addiu $t9, $t9, -1
    addiu $a2, $a2, 8
    li $v1, 0
    bgtz $t9, .Lcode
    b .Lcodes_done
.Lcoding:
    lh $t2, 0($a2)              /* x */
    lh $t3, 2($a2)              /* y */
    li $t4, 16
    sltiu $t5, $t1, 16
    bnez $t5, .Lcoded
    srl $t4, $t2, 31
    slti $t5, $t2, 320
    xori $t5, $t5, 1
    sll $t5, $t5, 1
    or $t4, $t4, $t5
    srl $t5, $t3, 31
    sll $t5, $t5, 2
    or $t4, $t4, $t5
    slti $t5, $t3, 240
    xori $t5, $t5, 1
    sll $t5, $t5, 3
    or $t4, $t4, $t5
    addiu $t5, $t2, 340
    sltiu $t5, $t5, 1020
    addiu $t6, $t3, 133
    sltiu $t6, $t6, 507
    and $t5, $t5, $t6
    bnez $t5, .Lcoded
    ori $t4, $t4, 32
.Lcoded:
    sb $t4, CODE($a2)
    or $v0, $v0, $t4
    and $v1, $v1, $t4
    addiu $t9, $t9, -1
    addiu $a2, $a2, 8
    bgtz $t9, .Lcode
.Lcodes_done:
    bnez $v1, .Lret             /* the whole limb is outside one side */
    move $a3, $v0

    /* --- Pass 2: NCLIP, OT link, and POLY_FT4/FT3 emit --- */
.Linside:
    lw $s2, 12($s0)             /* nf */
    lw $s1, 4($s0)              /* faces */
    beqz $s2, .Lret
    lw $t0, 28($s0)             /* arena */
    lw $t1, 36($s0)             /* used */
    lw $t2, 40($s0)             /* cap */
    sll $s2, $s2, 3
    addu $s2, $s2, $s1          /* the end of the faces */
    sll $t1, $t1, 2
    addu $s3, $t0, $t1          /* cur = &arena[used] */
    addiu $t2, $t2, -ROOM
    sll $t2, $t2, 2
    addu $s4, $t0, $t2          /* lim = &arena[cap - 10 (a window: 12)] */
    bgtu $s3, $s4, .Lret        /* arena full */
    lw $s5, 32($s0)             /* ot */
    lw $a0, 20($s0)             /* clutHi */
    lw $a1, 16($s0)             /* pageHi */
    lw $a2, 56($s0)             /* tintRgb (0x00BBGGRR, default 0x00808080) */
    lui $t0, 0x2c00
    or $a2, $a2, $t0            /* a quad's command word */
    lw $fp, 52($s0)             /* zShift */
    lui $v1, 0x00ff
    ori $v1, $v1, 0xffff
    lw $t0, 24($s0)             /* cullMode */
    lui $t9, 0x8000
    li $s6, 0
    beqz $t0, .Lcull_set
    li $t9, 0
    addiu $t0, $t0, -1
    beqz $t0, .Lcull_set
    li $s6, -1
.Lcull_set:
    move $t0, $a3
    lw $a3, 44($s0)             /* prims */
    bnez $t0, .LfB

.LfA:
    lw $t4, 4($s1)              /* i0..i3 */
    lbu $t8, 0($s1)             /* 3 or 4 */
    sll $t0, $t4, 3
    andi $t0, $t0, 0x7f8
    srl $t1, $t4, 5
    andi $t1, $t1, 0x7f8
    srl $t2, $t4, 13
    andi $t2, $t2, 0x7f8
    srl $t3, $t4, 21
    andi $t3, $t3, 0x7f8
    addiu $t8, $t8, -4          /* < 0: a triangle, its fourth point is the third */
    or $t0, $t0, $s7
    or $t1, $t1, $s7
    or $t2, $t2, $s7
    or $t3, $t3, $s7
    bgez $t8, .LpA
    move $t3, $t2
.LpA:
    lwc2 $12, 0($t0)            /* SXY0..2: the packet's words come from there too */
    lwc2 $13, 0($t1)
    lwc2 $14, 0($t2)
    lhu $t4, 4($t0)             /* sz0 (hides the COP2 load latency) */
    lhu $t5, 4($t1)
    NCLIP
    lhu $t6, 4($t2)
    lhu $t7, 4($t3)
    addu $t4, $t4, $t5
    addu $t4, $t4, $t6
    addu $t4, $t4, $t7          /* the sum of the depths, a triangle's third twice */
    mfc2 $v0, $24
    nop
    xor $v0, $v0, $s6           /* cullBack: drawn if cross < 0; cullFront: the sign turned */
    subu $v0, $v0, $s6
    or $v0, $v0, $t9            /* no cull: always negative */
    bgez $v0, .LsecondA
.LdrawA:
    srlv $t4, $t4, $fp          /* zShift: 8, 8 + (zScale - 3) for high-precision models */
    addiu $t4, $t4, 160
    slti $v0, $t4, 861
    beqz $v0, .LfarA
.LzA:
    sll $t4, $t4, 2
    addu $t4, $t4, $s5          /* &ot[b] */
    lw $t5, 0($t4)              /* oldHead */
    and $v0, $s3, $v1
    sw $v0, 0($t4)
    and $t5, $t5, $v1
    lhu $t6, 6($t0)             /* uv0 */
    lhu $t7, 6($t1)             /* uv1 */
    lhu $t0, 6($t2)             /* uv2 */
    or $t6, $t6, $a0            /* clutHi */
    or $t7, $t7, $a1            /* pageHi */
    bltz $t8, .LtriA
    lui $v0, 0x0900 + PRE * 0x80             /* 9 words, i0..i3 already in Z-order */
    or $t5, $t5, $v0
    lw $t1, 0($t3)              /* sxy3 */
    lhu $t2, 6($t3)             /* uv3 */
    sw $t5, 0($s3)
    sw $a2, 4 + PRE($s3)
    swc2 $12, 8 + PRE($s3)
    sw $t6, 12 + PRE($s3)
    swc2 $13, 16 + PRE($s3)
    sw $t7, 20 + PRE($s3)
    swc2 $14, 24 + PRE($s3)
    sw $t0, 28 + PRE($s3)
    sw $t1, 32 + PRE($s3)
    sw $t2, 36 + PRE($s3)
    SPENT
    WINDOW(44)
    addiu $s3, $s3, 40 + PRE * 2
    addiu $a3, $a3, 1
    bgtu $s3, $s4, .Lfdone      /* arena full */
.LnA:
    addiu $s1, $s1, 8
    bne $s1, $s2, .LfA
    b .Lfdone
.LtriA:
    lui $v0, 0x0700 + PRE * 0x80             /* 7 words */
    or $t5, $t5, $v0
    lui $v0, 0x0800
    xor $v0, $a2, $v0           /* 2C -> 24 */
    sw $t5, 0($s3)
    sw $v0, 4 + PRE($s3)
    swc2 $12, 8 + PRE($s3)
    sw $t6, 12 + PRE($s3)
    swc2 $13, 16 + PRE($s3)
    sw $t7, 20 + PRE($s3)
    swc2 $14, 24 + PRE($s3)
    sw $t0, 28 + PRE($s3)
    SPENT
    WINDOW(36)
    addiu $s3, $s3, 32 + PRE * 2
    addiu $a3, $a3, 1
    bgtu $s3, $s4, .Lfdone
    addiu $s1, $s1, 8
    bne $s1, $s2, .LfA
    b .Lfdone
.LsecondA:
    bltz $t8, .LnA
    lwc2 $12, 0($t1)            /* the quad's second triangle (i1, i3, i2) */
    lwc2 $13, 0($t3)
    nop
    nop
    NCLIP
    mfc2 $v0, $24
    nop
    xor $v0, $v0, $s6
    subu $v0, $v0, $s6
    bgez $v0, .LnA            /* both turned away */
    lwc2 $12, 0($t0)
    lwc2 $13, 0($t1)
    b .LdrawA
.LfarA:
    li $t4, 860
    b .LzA

.LfB:
    lw $t4, 4($s1)              /* i0..i3 */
    lbu $t8, 0($s1)             /* 3 or 4 */
    sll $t0, $t4, 3
    andi $t0, $t0, 0x7f8
    srl $t1, $t4, 5
    andi $t1, $t1, 0x7f8
    srl $t2, $t4, 13
    andi $t2, $t2, 0x7f8
    srl $t3, $t4, 21
    andi $t3, $t3, 0x7f8
    addiu $t8, $t8, -4          /* < 0: a triangle, its fourth point is the third */
    or $t0, $t0, $s7
    or $t1, $t1, $s7
    or $t2, $t2, $s7
    or $t3, $t3, $s7
    bgez $t8, .LpB
    move $t3, $t2
.LpB:
    lbu $t4, CODE($t0)
    lbu $t5, CODE($t1)
    lbu $t6, CODE($t2)
    lbu $t7, CODE($t3)
    and $v0, $t4, $t5
    and $v0, $v0, $t6
    and $v0, $v0, $t7
    andi $v0, $v0, 15
    bnez $v0, .LnB              /* all its points outside the same side */
    or $t4, $t4, $t5
    or $t4, $t4, $t6
    or $t4, $t4, $t7
    andi $t4, $t4, 48
    bnez $t4, .Lguard
.Lguarded:
    lwc2 $12, 0($t0)            /* SXY0..2: the packet's words come from there too */
    lwc2 $13, 0($t1)
    lwc2 $14, 0($t2)
    lhu $t4, 4($t0)             /* sz0 (hides the COP2 load latency) */
    lhu $t5, 4($t1)
    NCLIP
    lhu $t6, 4($t2)
    lhu $t7, 4($t3)
    addu $t4, $t4, $t5
    addu $t4, $t4, $t6
    addu $t4, $t4, $t7          /* the sum of the depths, a triangle's third twice */
    mfc2 $v0, $24
    nop
    xor $v0, $v0, $s6           /* cullBack: drawn if cross < 0; cullFront: the sign turned */
    subu $v0, $v0, $s6
    or $v0, $v0, $t9            /* no cull: always negative */
    bgez $v0, .LsecondB
.LdrawB:
    srlv $t4, $t4, $fp          /* zShift: 8, 8 + (zScale - 3) for high-precision models */
    addiu $t4, $t4, 160
    slti $v0, $t4, 861
    beqz $v0, .LfarB
.LzB:
    sll $t4, $t4, 2
    addu $t4, $t4, $s5          /* &ot[b] */
    lw $t5, 0($t4)              /* oldHead */
    and $v0, $s3, $v1
    sw $v0, 0($t4)
    and $t5, $t5, $v1
    lhu $t6, 6($t0)             /* uv0 */
    lhu $t7, 6($t1)             /* uv1 */
    lhu $t0, 6($t2)             /* uv2 */
    or $t6, $t6, $a0            /* clutHi */
    or $t7, $t7, $a1            /* pageHi */
    bltz $t8, .LtriB
    lui $v0, 0x0900 + PRE * 0x80             /* 9 words, i0..i3 already in Z-order */
    or $t5, $t5, $v0
    lw $t1, 0($t3)              /* sxy3 */
    lhu $t2, 6($t3)             /* uv3 */
    sw $t5, 0($s3)
    sw $a2, 4 + PRE($s3)
    swc2 $12, 8 + PRE($s3)
    sw $t6, 12 + PRE($s3)
    swc2 $13, 16 + PRE($s3)
    sw $t7, 20 + PRE($s3)
    swc2 $14, 24 + PRE($s3)
    sw $t0, 28 + PRE($s3)
    sw $t1, 32 + PRE($s3)
    sw $t2, 36 + PRE($s3)
    SPENT
    WINDOW(44)
    addiu $s3, $s3, 40 + PRE * 2
    addiu $a3, $a3, 1
    bgtu $s3, $s4, .Lfdone      /* arena full */
.LnB:
    addiu $s1, $s1, 8
    bne $s1, $s2, .LfB
    b .Lfdone
.LtriB:
    lui $v0, 0x0700 + PRE * 0x80             /* 7 words */
    or $t5, $t5, $v0
    lui $v0, 0x0800
    xor $v0, $a2, $v0           /* 2C -> 24 */
    sw $t5, 0($s3)
    sw $v0, 4 + PRE($s3)
    swc2 $12, 8 + PRE($s3)
    sw $t6, 12 + PRE($s3)
    swc2 $13, 16 + PRE($s3)
    sw $t7, 20 + PRE($s3)
    swc2 $14, 24 + PRE($s3)
    sw $t0, 28 + PRE($s3)
    SPENT
    WINDOW(36)
    addiu $s3, $s3, 32 + PRE * 2
    addiu $a3, $a3, 1
    bgtu $s3, $s4, .Lfdone
    addiu $s1, $s1, 8
    bne $s1, $s2, .LfB
    b .Lfdone
.LsecondB:
    bltz $t8, .LnB
    lwc2 $12, 0($t1)            /* the quad's second triangle (i1, i3, i2) */
    lwc2 $13, 0($t3)
    nop
    nop
    NCLIP
    mfc2 $v0, $24
    nop
    xor $v0, $v0, $s6
    subu $v0, $v0, $s6
    bgez $v0, .LnB            /* both turned away */
    lwc2 $12, 0($t0)
    lwc2 $13, 0($t1)
    b .LdrawB
.LfarB:
    li $t4, 860
    b .LzB

    /* A face with a point near the camera or far out: exact PS1 GPU bounds + screen cull + span guard (t0..t3):
     * x in [-1020..1020], y in [-510..510], maxX-minX < 1020, maxY-minY < 508,
     * and overlaps [0..319] x [0..239]. Never drops valid large floor quads! */
.Lguard:
    lhu $t4, 4($t0)
    lhu $t5, 4($t1)
    lhu $t6, 4($t2)
    lhu $t7, 4($t3)
    sltiu $t4, $t4, 16
    sltiu $t5, $t5, 16
    sltiu $t6, $t6, 16
    sltiu $t7, $t7, 16
    or $t4, $t4, $t5
    or $t4, $t4, $t6
    or $t4, $t4, $t7
    bnez $t4, .Lleft
    .irp k, 0, 2                /* x, y */
    lh $t4, \k($t0)             /* min */
    move $t5, $t4               /* max */
    .irp q, $t1, $t2, $t3
    lh $v0, \k(\q)
    slt $t6, $v0, $t4
    slt $t7, $t5, $v0
    beqz $t6, 1f
    move $t4, $v0
1:
    beqz $t7, 1f
    move $t5, $v0
1:
    .endr
    bltz $t5, .Lleft              /* max < 0 */
    .if \k == 0
    slti $v0, $t4, 320
    beqz $v0, .Lleft
    addiu $v0, $t4, 1020
    bltz $v0, .Lleft
    slti $v0, $t5, 1021
    beqz $v0, .Lleft
    subu $v0, $t5, $t4
    sltiu $v0, $v0, 1020
    beqz $v0, .Lleft
    .else
    slti $v0, $t4, 240
    beqz $v0, .Lleft
    addiu $v0, $t4, 510
    bltz $v0, .Lleft
    slti $v0, $t5, 511
    beqz $v0, .Lleft
    subu $v0, $t5, $t4
    sltiu $v0, $v0, 508
    beqz $v0, .Lleft
    .endif
    .endr
    b .Lguarded
.Lleft:                         /* a face for whoever cuts it (boss_ps1.cpp nearFaces): its number */
    lw $t4, 4($s0)
    lw $t5, 64($s0)
    subu $t4, $s1, $t4
    srl $t4, $t4, 3
    addu $t6, $t5, $s0
    sb $t4, 76($t6)
    addiu $t5, $t5, 1
    sw $t5, 64($s0)
    b .LnB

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
    lw $s0, 4($sp)
    lw $s1, 8($sp)
    lw $s2, 12($sp)
    lw $s3, 16($sp)
    lw $s4, 20($sp)
    lw $s5, 24($sp)
    lw $s6, 28($sp)
    lw $s7, 32($sp)
    lw $fp, 36($sp)
#ifdef LIMB_WIN
    lw $ra, 0($sp)
#endif
    addiu $sp, $sp, 40
    jr $ra
    nop

#ifndef LIMB_WIN
/* -------------------------------------------------------------------------
 * void srLimbFaces(SrLimbDrawArgs *a0): srLimbDraw's second half, for points that are in the scratchpad already (every
 * record is looked at, whatever nv says).
 * ------------------------------------------------------------------------- */
    .global srLimbFaces
    .type srLimbFaces, @function

srLimbFaces:
    addiu $sp, $sp, -40
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)
    sw $fp, 36($sp)
    move $s0, $a0
    lui $s7, 0x1f80             /* Scratchpad base 0x1F800000 */
    li $t9, 64
    b .Lcodes

/* -------------------------------------------------------------------------
 * void srLimbDrawMixed(SrLimbDrawArgs *a0, const uint32_t *gtePal a1, uint32_t *lastPiPtr a2)
 * Transforms mixed-bone limbs into Scratchpad 0x1F800000 (batching 3 verts
 * via RTPT whenever 3 consecutive vertices share the same bone palette), then
 * goes on as srLimbDraw.
 * ------------------------------------------------------------------------- */
    .global srLimbDrawMixed
    .type srLimbDrawMixed, @function

srLimbDrawMixed:
    addiu $sp, $sp, -40
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)
    sw $fp, 36($sp)
    move $s0, $a0
    lui $s7, 0x1f80             /* Scratchpad base 0x1F800000 */
    lw $s1, 0($s0)              /* verts */
    move $s2, $s7               /* dst = Scratchpad */
    lw $s3, 8($s0)              /* nv */
    move $s4, $a1               /* gtePal base (32 B/entry) */
    move $s5, $a2               /* lastPiPtr */
    lw $s6, 0($s5)              /* lastPi */
    li $v1, ALL
    li $a3, 0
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
    addiu $s1, $s1, 36
    addiu $s3, $s3, -3
    RTPT
    lhu $t6, 8 - 36($s1)
    lhu $t7, 20 - 36($s1)
    lhu $t8, 32 - 36($s1)
    mfc2 $t0, $12
    mfc2 $t1, $13
    mfc2 $t2, $14
    swc2 $17, 4($s2)
    swc2 $18, 12($s2)
    swc2 $19, 20($s2)
    sw $t0, 0($s2)
    sh $t6, 6($s2)
    sw $t1, 8($s2)
    sh $t7, 14($s2)
    sw $t2, 16($s2)
    sh $t8, 22($s2)
    subu $t3, $v1, $t0
    or $a3, $a3, $t0
    or $a3, $a3, $t3
    subu $t3, $v1, $t1
    or $a3, $a3, $t1
    or $a3, $a3, $t3
    subu $t3, $v1, $t2
    or $a3, $a3, $t2
    or $a3, $a3, $t3
    addiu $s2, $s2, 24
    bgtz $s3, .Lmx_loop
    b .Lmx_done

.Lmx_one:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lhu $t6, 8($s1)
    addiu $s3, $s3, -1
    RTPS
    mfc2 $t0, $14
    swc2 $19, 4($s2)
    sw $t0, 0($s2)
    sh $t6, 6($s2)
    subu $t3, $v1, $t0
    or $a3, $a3, $t0
    or $a3, $a3, $t3
    addiu $s1, $s1, 12
    addiu $s2, $s2, 8
    bgtz $s3, .Lmx_loop

.Lmx_done:
    sw $s6, 0($s5)
    b .Lclassed
    nop

/*
 * unsigned srLimbCodes(unsigned nv, uint8_t *code): what srLimbDraw has found of the points in the scratchpad (above), one
 * byte a point, all of them together returned (boss_ps1.cpp nearFaces). Only after a limb whose `left` is not 0.
 */
    .section .text.srLimbDraw, "ax", @progbits
    .global srLimbCodes
    .type srLimbCodes, @function

srLimbCodes:
    lui $a2, 0x1f80
    li $v0, 0
1:
    lbu $t4, CODE($a2)
    addiu $a0, $a0, -1
    addiu $a2, $a2, 8
    sb $t4, 0($a1)
    or $v0, $v0, $t4
    addiu $a1, $a1, 1
    bgtz $a0, 1b
    jr $ra

/* -------------------------------------------------------------------------
 * void srLimbRun(SrLimbRun *a0)
 *
 * The limbs of a boss model that need nothing special, one after another (boss_ps1.cpp boss_ps1_model_draw_ex, which
 * does every other one itself): hidden or out of the view (its ball), or of a material whose look is kept. Stops at the
 * first limb that needs more (`le` points at it), or after one with faces for nearFaces (`split`, `le` is past it).
 * It stands next to srLimbDraw so that the two do not push each other out of the instruction cache at every limb.
 *
 *   0: le      4: end     8: ball   12: gtePal  16: reach   20: vis
 *  24: lastPi 28: looks  32: da     36: verts   40: faces   44: np
 *  48: camH   52: ofx    56: sideX  60: ofy     64: sideY
 *  68: planeL 72: planeR 76: planeU 80: planeD  84: split   88: matReach  92: nm
 * ------------------------------------------------------------------------- */
    .global srLimbRun
    .type srLimbRun, @function

srLimbRun:
    addiu $sp, $sp, -56
    sw $ra, 52($sp)
    sw $s0, 24($sp)
    sw $s1, 28($sp)
    sw $s2, 32($sp)
    sw $s3, 36($sp)
    sw $s4, 40($sp)
    sw $s5, 44($sp)
    sw $s6, 48($sp)
    move $s0, $a0
    lw $s1, 0($s0)              /* le */
    lw $s2, 4($s0)              /* end */
    lw $s3, 8($s0)              /* ball */
    lw $s4, 24($s0)             /* lastPi */
    beq $s1, $s2, .Lr_out
.Lr_limb:
    lw $t0, 4($s1)              /* points | first face << 16 */
    lw $t1, 8($s1)              /* faces | material << 16 | visibility node << 24 */
    andi $t2, $t0, 0xffff
    beqz $t2, .Lr_next
    andi $t2, $t1, 0xffff
    beqz $t2, .Lr_next
    lw $t3, 20($s0)             /* vis */
    srl $t2, $t1, 24
    li $t4, 0xff
    beq $t2, $t4, .Lr_shown
    beqz $t3, .Lr_default
    sltiu $t4, $t2, 64
    beqz $t4, .Lr_shown
    addu $t3, $t3, $t2
    lbu $t3, 0($t3)
    beqz $t3, .Lr_next
    b .Lr_shown
.Lr_default:
    lbu $t3, 12($s1)
    beqz $t3, .Lr_next
.Lr_shown:
    lbu $t2, 13($s1)            /* flags: points of several matrices, painted */
    lhu $s5, 0($s1)             /* pi */
    andi $t2, $t2, 3
    bnez $t2, .Lr_out
    lw $t3, 44($s0)
    lhu $t4, 6($s3)             /* the ball's radius */
    sltu $t3, $s5, $t3
    beqz $t3, .Lr_out
    li $t5, 0xffff
    beq $t4, $t5, .Lr_out
    beq $s5, $s4, .Lr_loaded
    lw $t0, 12($s0)
    sll $t1, $s5, 5
    addu $t1, $t1, $t0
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
    move $s4, $s5
.Lr_loaded:
    lw $t0, 16($s0)
    addu $s6, $t0, $s5          /* &reach[pi] */
    lbu $t1, 0($s6)
    bnez $t1, .Lr_reach
    lw $t0, 12($s0)
    lw $t9, 88($s0)
    sll $a0, $s5, 5
    addu $a0, $a0, $t0
    jalr $t9
    move $t1, $v0
    sb $t1, 0($s6)
.Lr_reach:
    lwc2 $0, 0($s3)
    lwc2 $1, 4($s3)             /* (the radius is in its upper half: the GTE takes 16 bits) */
    lhu $t4, 6($s3)
    nop
    RTV0TR
    lw $t6, 48($s0)             /* H */
    mult $t4, $t1
    mflo $t4
    srl $t4, $t4, 4
    addiu $t4, $t4, 4           /* r */
    mfc2 $t0, $25               /* x */
    mfc2 $t2, $27               /* z */
    mfc2 $t1, $26               /* y */
    addu $t3, $t2, $t4
    bltz $t3, .Lr_next
    mult $t0, $t6
    lw $t7, 52($s0)             /* ofx */
    lw $t8, 68($s0)             /* planeL */
    mflo $t0                    /* x * H */
    mult $t2, $t7
    mflo $t3
    addu $t3, $t3, $t0
    mult $t4, $t8
    lw $t7, 56($s0)             /* sideX */
    lw $t8, 72($s0)             /* planeR */
    mflo $t5
    subu $t5, $zero, $t5
    slt $t3, $t3, $t5
    bnez $t3, .Lr_next
    mult $t2, $t7
    mflo $t3
    subu $t3, $t0, $t3
    mult $t4, $t8
    mflo $t5
    slt $t3, $t5, $t3
    bnez $t3, .Lr_next
    mult $t1, $t6
    lw $t7, 60($s0)             /* ofy */
    lw $t8, 76($s0)             /* planeU */
    mflo $t1                    /* y * H */
    mult $t2, $t7
    mflo $t3
    addu $t3, $t3, $t1
    mult $t4, $t8
    lw $t7, 64($s0)             /* sideY */
    lw $t8, 80($s0)             /* planeD */
    mflo $t5
    subu $t5, $zero, $t5
    slt $t3, $t3, $t5
    bnez $t3, .Lr_next
    mult $t2, $t7
    mflo $t3
    subu $t3, $t1, $t3
    mult $t4, $t8
    mflo $t5
    slt $t3, $t5, $t3
    bnez $t3, .Lr_next
    /* in the view: its material's look */
    lbu $t0, 10($s1)
    lw $t1, 92($s0)             /* nm */
    lw $a0, 32($s0)             /* da */
    sltu $t1, $t0, $t1
    beqz $t1, .Lr_out
    lw $t1, 28($s0)
    sll $t3, $t0, 3
    sll $t0, $t0, 2
    addu $t0, $t0, $t3
    addu $t0, $t0, $t1
    lw $t3, 0($t0)              /* page | cull << 16 | kind << 24 */
    lw $t5, 4($t0)              /* clutHi */
    srl $t1, $t3, 24
    beqz $t1, .Lr_out
    addiu $t1, $t1, -1
    la $t9, srLimbDraw
    beqz $t1, .Lr_look
    addiu $t1, $t1, -1
    beqz $t1, .Lr_next
    lbu $t7, 13($s1)            /* a moving texture: the limb's place in its repeat, the texture's shift */
    lw $t9, 100($s0)
    beqz $t7, .Lr_out
    sll $t1, $t1, 3
    addu $t9, $t9, $t1
    lhu $t1, 14($s1)
    lhu $t7, 6 - 8($t9)
    lhu $t8, 4 - 8($t9)
    addu $t1, $t1, $t7
    and $t1, $t1, $t8
    lw $t7, 0 - 8($t9)
    lw $t9, 96($s0)
    sw $t1, 72($a0)
    sw $t7, 68($a0)
.Lr_look:
    lw $t7, 8($t0)              /* tint */
    sll $t1, $t3, 16
    srl $t3, $t3, 16
    andi $t3, $t3, 0xff
    sw $t1, 16($a0)
    sw $t5, 20($a0)
    sw $t3, 24($a0)
    sw $t7, 56($a0)
    /* no point behind the camera, no face larger than half of what the GPU can draw */
    subu $t2, $t2, $t4          /* z - r */
    slti $t3, $t2, 16
    bnez $t3, .Lr_near
    mult $t4, $t6
    sll $t2, $t2, 7
    mflo $t5
    slt $t3, $t2, $t5
.Lr_near:
    sw $t3, 60($a0)
    move $s6, $t3
    lhu $t0, 2($s1)             /* first point */
    lhu $t1, 6($s1)             /* first face */
    lw $t2, 36($s0)
    lw $t3, 40($s0)
    sll $t4, $t0, 3
    sll $t0, $t0, 2
    addu $t0, $t0, $t4          /* 12 bytes a point */
    addu $t0, $t0, $t2
    sll $t1, $t1, 3
    addu $t1, $t1, $t3
    lhu $t2, 4($s1)
    lhu $t3, 8($s1)
    sw $t0, 0($a0)
    sw $t1, 4($a0)
    sw $t2, 8($a0)
    sw $t3, 12($a0)
    jalr $t9
    addiu $s1, $s1, 16
    addiu $s3, $s3, 8
    beqz $s6, .Lr_on
    lw $a0, 32($s0)
    lw $t0, 64($a0)
    nop
    bnez $t0, .Lr_split
.Lr_on:
    bne $s1, $s2, .Lr_limb
    b .Lr_out
.Lr_next:
    addiu $s1, $s1, 16
    addiu $s3, $s3, 8
    bne $s1, $s2, .Lr_limb
    b .Lr_out
.Lr_split:
    li $t0, 1
    sw $t0, 84($s0)
.Lr_out:
    sw $s1, 0($s0)
    sw $s3, 8($s0)
    sw $s4, 24($s0)
    lw $ra, 52($sp)
    lw $s0, 24($sp)
    lw $s1, 28($sp)
    lw $s2, 32($sp)
    lw $s3, 36($sp)
    lw $s4, 40($sp)
    lw $s5, 44($sp)
    lw $s6, 48($sp)
    addiu $sp, $sp, 56
    jr $ra
#endif

#ifndef LIMB_WIN
/* -------------------------------------------------------------------------
 * void srMenuLimb(SrMenuLimbArgs *a0) (limb_hot.hh): a limb of a front-end figure (pm1MenuDrawOrtho has the same in C,
 * for the host). The points in the scratchpad, 16 B each: sxy, sz, uv, shade (0: not made yet;
 * the first face in sight that needs it makes it: half the faces look away).
 *   0 verts   4 faces    8 nv     12 nf     16 pageHi  20 clutHi  24 cull | semi << 25  28 w (in / out)
 *  32 wEnd   36 otBase  40 otRange  44 prims (in / out)  48 ambient, below 0: no light  52 full (out)
 *  56 the points, made already (a limb with more matrices), or 0
 * ------------------------------------------------------------------------- */
#define RTV0 cop2 0x0480012
#define LIGHT cop2 0x04ae412        /* the light matrix * V1, IR limited to 0 */
#define SHADE(q, out) \
    lw out, 12(q); \
    subu $v0, q, $s7; \
    bnez out, 9f; \
    srl $v1, $v0, 2; \
    subu $v0, $v0, $v1; \
    addu $v0, $v0, $s1; \
    lw $v1, 4($v0);                 /* the normal's x: bits 24-31 */ \
    lw $v0, 8($v0);                 /* y: 16-23, z: 24-31 */ \
    sra $v1, $v1, 24; \
    andi $v1, $v1, 0xffff; \
    sra out, $v0, 24; \
    mtc2 out, $3; \
    sll $v0, $v0, 8; \
    sra $v0, $v0, 24; \
    sll $v0, $v0, 16; \
    or $v1, $v1, $v0; \
    mtc2 $v1, $2; \
    nop; \
    nop; \
    LIGHT; \
    mfc2 out, $9; \
    nop; \
    addu out, out, $t7; \
    sltiu $v0, out, 129; \
    bnez $v0, 8f; \
    li out, 128; \
8:  sll $v0, out, 8; \
    or $v0, $v0, out; \
    sll $v1, out, 16; \
    or out, $v0, $v1; \
    lui $v1, 0x0100; \
    or out, out, $v1; \
    sw out, 12(q); \
9:
#define OUTSIDE \
    andi $v1, $ra, 1; \
    beqz $v1, 7f; \
    subu $v0, $zero, $v0; \
7:

    .section .text.menusovl, "ax", @progbits
    .global srMenuLimb
    .type srMenuLimb, @function
srMenuLimb:
    addiu $sp, $sp, -40
    sw $s0, 0($sp)
    sw $s1, 4($sp)
    sw $s2, 8($sp)
    sw $s3, 12($sp)
    sw $s4, 16($sp)
    sw $s5, 20($sp)
    sw $s6, 24($sp)
    sw $s7, 28($sp)
    sw $fp, 32($sp)
    sw $ra, 36($sp)
    move $s0, $a0
    lw $s7, 56($s0)
    lw $s1, 0($s0)
    bnez $s7, .Lmpoints
    lui $s7, 0x1f80
    lw $t3, 8($s0)
    move $a1, $s1
    beqz $t3, .Lmdone
    sll $t3, $t3, 4
    addu $t3, $t3, $s7
    move $a0, $s7
.Lmpoint:
    lwc2 $0, 0($a1)
    lwc2 $1, 4($a1)
    addiu $a0, $a0, 16
    addiu $a1, $a1, 12
    RTV0
    lhu $t0, -4($a1)
    sw $zero, -4($a0)
    sw $t0, -8($a0)
    mfc2 $t0, $25
    mfc2 $t1, $26
    mfc2 $t2, $27
    sra $t0, $t0, 8
    sra $t1, $t1, 8
    andi $t0, $t0, 0xffff
    sll $t1, $t1, 16
    or $t0, $t0, $t1
    sra $t2, $t2, 8
    sw $t0, -16($a0)
    sw $t2, -12($a0)
    bne $a0, $t3, .Lmpoint
.Lmpoints:
    lw $s2, 4($s0)
    lw $s3, 12($s0)
    lw $t8, 16($s0)
    sll $s3, $s3, 3
    addu $s3, $s3, $s2
    lw $t9, 20($s0)
    lw $ra, 24($s0)
    lw $s4, 28($s0)
    lw $s5, 32($s0)
    lw $s6, 36($s0)
    lw $fp, 40($s0)
    lw $t6, 44($s0)
    lw $t7, 48($s0)
    beq $s2, $s3, .Lmdone
.Lmface:
    lw $t0, 4($s2)
    lbu $t5, 0($s2)
    addiu $s2, $s2, 8
    sll $a0, $t0, 4
    andi $a0, $a0, 0x3f0
    addu $a0, $a0, $s7
    srl $a1, $t0, 4
    andi $a1, $a1, 0x3f0
    addu $a1, $a1, $s7
    srl $a2, $t0, 12
    andi $a2, $a2, 0x3f0
    addu $a2, $a2, $s7
    andi $v1, $ra, 3
    addiu $t5, $t5, -4              /* 0: four corners */
    beqz $v1, .Lmseen
    lwc2 $12, 0($a0)
    lwc2 $13, 0($a1)
    lwc2 $14, 0($a2)
    srl $a3, $t0, 20
    andi $a3, $a3, 0x3f0
    NCLIP
    addu $a3, $a3, $s7
    mfc2 $v0, $24
    nop
    OUTSIDE
    bltz $v0, .Lmseen
    bnez $t5, .Lmnext
    lwc2 $12, 0($a1)
    lwc2 $13, 0($a3)
    lwc2 $14, 0($a2)
    nop
    nop
    NCLIP
    mfc2 $v0, $24
    nop
    OUTSIDE
    bgez $v0, .Lmnext
.Lmseen:
    srl $a3, $t0, 20
    andi $a3, $a3, 0x3f0
    addu $a3, $a3, $s7
    beqz $t5, 1f
    move $a3, $a2
1:  lw $t0, 4($a0)
    lw $t1, 4($a1)
    lw $t2, 4($a2)
    lw $t3, 4($a3)
    addu $t0, $t0, $t1
    addu $t0, $t0, $t2
    addu $t0, $t0, $t3
    sra $t0, $t0, 2
    bgez $t0, 1f
    move $t0, $zero
1:  slt $v0, $fp, $t0
    beqz $v0, 1f
    move $t0, $fp
1:  sll $t0, $t0, 2
    addu $t4, $t0, $s6              /* its bucket */
    bltz $t7, .Lmflat

    /* with light: 12 words, or 9 */
    li $t3, 12
    beqz $t5, 1f
    li $t3, 9
1:  sll $v0, $t3, 2
    addu $v0, $v0, $s4
    addiu $v0, $v0, 4
    sltu $v1, $s5, $v0
    bnez $v1, .Lmfull
    SHADE($a0, $t0)
    SHADE($a1, $t1)
    SHADE($a2, $t2)
    lw $v0, 0($a0)
    lw $v1, 8($a0)
    sw $v0, 8($s4)
    or $v1, $v1, $t9
    sw $v1, 12($s4)
    sw $t1, 16($s4)
    lw $v0, 0($a1)
    lw $v1, 8($a1)
    sw $v0, 20($s4)
    or $v1, $v1, $t8
    sw $v1, 24($s4)
    sw $t2, 28($s4)
    lw $v0, 0($a2)
    lw $v1, 8($a2)
    sw $v0, 32($s4)
    sw $v1, 36($s4)
    lui $t2, 0x3300
    bnez $t5, 1f
    SHADE($a3, $t1)
    lw $v0, 0($a3)
    lw $v1, 8($a3)
    sw $t1, 40($s4)
    sw $v0, 44($s4)
    sw $v1, 48($s4)
    lui $t2, 0x3b00
1:  addu $t2, $t2, $t0              /* (+ the 1 of the shade's bit 24) */
    b .Lmlink

.Lmflat:
    li $t3, 9
    beqz $t5, 1f
    li $t3, 7
1:  sll $v0, $t3, 2
    addu $v0, $v0, $s4
    addiu $v0, $v0, 4
    sltu $v1, $s5, $v0
    bnez $v1, .Lmfull
    lw $v0, 0($a0)
    lw $v1, 8($a0)
    sw $v0, 8($s4)
    or $v1, $v1, $t9
    sw $v1, 12($s4)
    lw $v0, 0($a1)
    lw $v1, 8($a1)
    sw $v0, 16($s4)
    or $v1, $v1, $t8
    sw $v1, 20($s4)
    lw $v0, 0($a2)
    lw $v1, 8($a2)
    sw $v0, 24($s4)
    sw $v1, 28($s4)
    li $t2, 0x24808080
    bnez $t5, .Lmlink
    lw $v0, 0($a3)
    lw $v1, 8($a3)
    sw $v0, 32($s4)
    sw $v1, 36($s4)
    li $t2, 0x2c808080
.Lmlink:
    lui $v1, 0x0200
    and $v1, $v1, $ra               /* see-through */
    or $t2, $t2, $v1
    sw $t2, 4($s4)
    lw $v0, 0($t4)
    sll $v1, $t3, 24
    sll $v0, $v0, 8
    srl $v0, $v0, 8
    or $v0, $v0, $v1
    sw $v0, 0($s4)
    sll $v1, $s4, 8
    srl $v1, $v1, 8
    sw $v1, 0($t4)
    sll $t3, $t3, 2
    addu $s4, $s4, $t3
    addiu $s4, $s4, 4
    addiu $t6, $t6, 1
.Lmnext:
    bne $s2, $s3, .Lmface
    b .Lmout
.Lmfull:
    li $v0, 1
    sw $v0, 52($s0)
.Lmout:
    sw $s4, 28($s0)
    sw $t6, 44($s0)
.Lmdone:
    lw $s0, 0($sp)
    lw $s1, 4($sp)
    lw $s2, 8($sp)
    lw $s3, 12($sp)
    lw $s4, 16($sp)
    lw $s5, 20($sp)
    lw $s6, 24($sp)
    lw $s7, 28($sp)
    lw $fp, 32($sp)
    lw $ra, 36($sp)
    addiu $sp, $sp, 40
    jr $ra
#endif
