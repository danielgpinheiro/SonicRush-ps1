/*
 * P13 (SPECIAL.OVL): srLimbDraw (limb_hot.S) for limbs well in front of the camera: the caller knows that no vertex is
 * near enough to need the near-plane and the GPU's 1023 x 511 span checks, so a face costs about half as much.
 * void spLimbDraw(SrLimbDrawArgs *a0): the same arguments and results. The list being nearly full: srLimbDraw itself.
 */
#define RTPT  cop2 0x0280030
#define RTPS  cop2 0x0180001
#define NCLIP cop2 0x01400006

    .set reorder
    .section .text.spLimbDraw, "ax", @progbits
    .global spLimbDraw
    .type spLimbDraw, @function
    .align 2
spLimbDraw:
    lw $t0, 36($a0)             /* used */
    lw $t1, 40($a0)             /* cap */
    lw $t2, 12($a0)             /* nf */
    subu $t1, $t1, $t0
    sll $t3, $t2, 3
    addu $t3, $t3, $t2
    addu $t3, $t3, $t2          /* 10 words a face */
    addiu $t3, $t3, 10
    slt $t1, $t1, $t3
    beqz $t1, .Lroom
    j srLimbDraw
.Lroom:
    addiu $sp, $sp, -48
    sw $ra, 0($sp)
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)
    sw $fp, 36($sp)
    sw $a0, 40($sp)
    lui $s7, 0x1f80

    lw $s1, 0($a0)              /* verts */
    lw $s3, 8($a0)              /* nv */
    move $s2, $s7
    addiu $s3, $s3, -3
    bltz $s3, .Ltail
.Lv3:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 12($s1)
    lwc2 $3, 16($s1)
    lwc2 $4, 24($s1)
    lwc2 $5, 28($s1)
    addiu $s1, $s1, 36
    addiu $s3, $s3, -3
    RTPT                        /* 23 cycles: the loads from memory below are free */
    lhu $t6, 8 - 36($s1)
    lhu $t7, 20 - 36($s1)
    lhu $t8, 32 - 36($s1)
    swc2 $12, 0($s2)
    swc2 $17, 4($s2)            /* the depth has 16 bits; its upper half is the texel's place */
    swc2 $13, 8($s2)
    swc2 $18, 12($s2)
    swc2 $14, 16($s2)
    swc2 $19, 20($s2)
    sh $t6, 6($s2)
    sh $t7, 14($s2)
    sh $t8, 22($s2)
    addiu $s2, $s2, 24
    bgez $s3, .Lv3
.Ltail:
    addiu $s3, $s3, 3
    beqz $s3, .Lfaces
.Lv1:
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    addiu $s3, $s3, -1
    addiu $s1, $s1, 12
    RTPS
    lhu $t6, 8 - 12($s1)
    nop
    sh $t6, 6($s2)
    swc2 $14, 0($s2)
    mfc2 $t3, $19
    sh $t3, 4($s2)
    addiu $s2, $s2, 8
    bgtz $s3, .Lv1

.Lfaces:
    lw $s1, 4($a0)              /* faces */
    lw $s2, 12($a0)             /* nf */
    lw $t0, 28($a0)
    lw $t1, 36($a0)
    sll $s2, $s2, 3
    addu $s2, $s2, $s1          /* the end of the faces */
    sll $t1, $t1, 2
    addu $s3, $t0, $t1          /* the packet to write */
    lw $s5, 32($a0)
    addiu $s5, $s5, 640         /* bucket 160 */
    lw $s4, 52($a0)             /* zShift */
    lw $s0, 56($a0)
    lui $t0, 0x2c00
    or $s0, $s0, $t0            /* a quad's command word */
    lw $fp, 20($a0)             /* clutHi */
    lw $ra, 16($a0)             /* pageHi */
    lw $t0, 24($a0)             /* cull: 0, 1 = keep the negative, 2 = keep the positive */
    lw $a3, 44($a0)             /* prims */
    li $s6, 1                   /* 1 = no cull, 0 / -1 = turn the sign */
    lui $v1, 0x00ff
    ori $v1, $v1, 0xffff
    beqz $t0, .Lset
    li $s6, 0
    li $t1, 1
    beq $t0, $t1, .Lset
    li $s6, -1
.Lset:
    beq $s1, $s2, .Ldone

    /* by hand from here: the delay slots hold work, or a load that does no harm on the other way */
    .set noreorder
.Lface:
    lw $t9, 4($s1)              /* i0..i3 */
    lbu $t4, 0($s1)             /* 3 or 4 */
    sll $t0, $t9, 3
    andi $t0, $t0, 0x7f8
    srl $t1, $t9, 5
    andi $t1, $t1, 0x7f8
    srl $t2, $t9, 13
    andi $t2, $t2, 0x7f8
    or $t0, $t0, $s7
    or $t1, $t1, $s7
    or $t2, $t2, $s7
    lwc2 $12, 0($t0)
    lwc2 $13, 0($t1)
    lwc2 $14, 0($t2)
    addiu $s1, $s1, 8
    addiu $t4, $t4, -4          /* < 0: a triangle */
    NCLIP
    srl $t3, $t9, 21
    andi $t3, $t3, 0x7f8
    bgtz $s6, .Lkeep
    or $t3, $t3, $s7
    mfc2 $v0, $24
    nop
    xor $v0, $v0, $s6
    bltz $v0, .Lkeep
    nop
    bltz $t4, .Lnext
    lwc2 $12, 0($t1)            /* the quad's other half */
    lwc2 $13, 0($t3)
    nop
    nop
    NCLIP
    mfc2 $v0, $24
    nop
    xor $v0, $v0, $s6
    bgez $v0, .Lnext
    nop
.Lkeep:
    lw $a0, 0($t0)
    lw $a1, 0($t1)
    lw $a2, 0($t2)
    lhu $t5, 4($t0)
    and $v0, $a0, $a1
    and $v0, $v0, $a2
    lhu $t6, 4($t1)
    lhu $t7, 4($t2)
    addu $t5, $t5, $t6
    bltz $t4, .Ltri
    addu $t5, $t5, $t7

    lw $t8, 0($t3)
    lhu $t6, 4($t3)
    and $v0, $v0, $t8
    bltz $v0, .Lnext            /* all above the screen */
    sll $v0, $v0, 16
    bltz $v0, .Lnext            /* all left of it */
    addu $t5, $t5, $t6
    srlv $t5, $t5, $s4
    sltiu $v0, $t5, 701
    bnez $v0, .Lb4
    sll $t5, $t5, 2
    li $t5, 700 * 4
.Lb4:
    addu $t5, $t5, $s5
    lw $t7, 0($t5)
    lui $v0, 0x0900
    or $t7, $t7, $v0
    sw $t7, 0($s3)
    and $v0, $s3, $v1
    sw $v0, 0($t5)
    lhu $t4, 6($t0)
    lhu $t5, 6($t1)
    lhu $t6, 6($t2)
    lhu $t7, 6($t3)
    or $t4, $t4, $fp
    or $t5, $t5, $ra
    sw $s0, 4($s3)
    sw $a0, 8($s3)
    sw $t4, 12($s3)
    sw $a1, 16($s3)
    sw $t5, 20($s3)
    sw $a2, 24($s3)
    sw $t6, 28($s3)
    sw $t8, 32($s3)
    sw $t7, 36($s3)
    addiu $s3, $s3, 40
    bne $s1, $s2, .Lface
    addiu $a3, $a3, 1
    b .Ldone
    nop

.Ltri:
    bltz $v0, .Lnext
    sll $v0, $v0, 16
    bltz $v0, .Lnext
    addu $t5, $t5, $t7
    srlv $t5, $t5, $s4
    sltiu $v0, $t5, 701
    bnez $v0, .Lb3
    sll $t5, $t5, 2
    li $t5, 700 * 4
.Lb3:
    addu $t5, $t5, $s5
    lw $t7, 0($t5)
    lui $v0, 0x0700
    or $t7, $t7, $v0
    sw $t7, 0($s3)
    and $v0, $s3, $v1
    sw $v0, 0($t5)
    lhu $t4, 6($t0)
    lhu $t5, 6($t1)
    lhu $t6, 6($t2)
    lui $v0, 0x0800
    xor $v0, $s0, $v0           /* 2C -> 24 */
    or $t4, $t4, $fp
    or $t5, $t5, $ra
    sw $v0, 4($s3)
    sw $a0, 8($s3)
    sw $t4, 12($s3)
    sw $a1, 16($s3)
    sw $t5, 20($s3)
    sw $a2, 24($s3)
    sw $t6, 28($s3)
    addiu $s3, $s3, 32
    addiu $a3, $a3, 1
.Lnext:
    bne $s1, $s2, .Lface
    nop
    .set reorder

.Ldone:
    lw $a0, 40($sp)
    lw $t0, 28($a0)
    lw $t1, 36($a0)             /* old used */
    subu $t2, $s3, $t0
    srl $t2, $t2, 2
    sw $t2, 36($a0)
    lw $t3, 44($a0)
    sw $a3, 44($a0)
    subu $t4, $t2, $t1
    subu $t5, $a3, $t3
    subu $t4, $t4, $t5
    lw $t6, 48($a0)
    addu $t6, $t6, $t4
    sw $t6, 48($a0)
    lw $ra, 0($sp)
    lw $s0, 4($sp)
    lw $s1, 8($sp)
    lw $s2, 12($sp)
    lw $s3, 16($sp)
    lw $s4, 20($sp)
    lw $s5, 24($sp)
    lw $s6, 28($sp)
    lw $s7, 32($sp)
    lw $fp, 36($sp)
    addiu $sp, $sp, 48
    jr $ra
    .size spLimbDraw, .-spLimbDraw

/* void spLimbDrawMixed(SrLimbDrawArgs *a0, const uint32_t *gtePal, uint32_t *last): srLimbDrawMixed the same way (in
 * spLimbDraw's section: it ends in its face loop) */
    .global spLimbDrawMixed
    .type spLimbDrawMixed, @function
spLimbDrawMixed:
    lw $t0, 36($a0)             /* used */
    lw $t1, 40($a0)             /* cap */
    lw $t2, 12($a0)             /* nf */
    subu $t1, $t1, $t0
    sll $t3, $t2, 3
    addu $t3, $t3, $t2
    addu $t3, $t3, $t2
    addiu $t3, $t3, 10
    slt $t1, $t1, $t3
    beqz $t1, .Lsx_room
    j srLimbDrawMixed
.Lsx_room:
    addiu $sp, $sp, -48
    sw $ra, 0($sp)
    sw $s0, 4($sp)
    sw $s1, 8($sp)
    sw $s2, 12($sp)
    sw $s3, 16($sp)
    sw $s4, 20($sp)
    sw $s5, 24($sp)
    sw $s6, 28($sp)
    sw $s7, 32($sp)
    sw $fp, 36($sp)
    sw $a0, 40($sp)
    lui $s7, 0x1f80

    move $s0, $a0
    lw $s1, 0($s0)              /* verts */
    move $s2, $s7               /* dst = Scratchpad */
    lw $s3, 8($s0)              /* nv */
    move $s4, $a1               /* gtePal base (32 B/entry) */
    move $s5, $a2               /* lastPiPtr */
    lw $s6, 0($s5)              /* lastPi */
    beqz $s3, .Lsx_done

.Lsx_loop:
    lhu $t0, 6($s1)             /* vpi */
    beq $t0, $s6, .Lsx_loaded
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

.Lsx_loaded:
    li $t9, 3
    blt $s3, $t9, .Lsx_one
    lhu $t1, 18($s1)            /* vpi of vert 1 */
    bne $t1, $s6, .Lsx_one
    lhu $t2, 30($s1)            /* vpi of vert 2 */
    bne $t2, $s6, .Lsx_one

    /* 3 consecutive verts share bone $s6: transform via RTPT! */
    lwc2 $0, 0($s1)
    lwc2 $1, 4($s1)
    lwc2 $2, 12($s1)
    lwc2 $3, 16($s1)
    lwc2 $4, 24($s1)
    lwc2 $5, 28($s1)
    addiu $s1, $s1, 36
    addiu $s3, $s3, -3
    RTPT                        /* the loads from memory below are free while it works */
    lhu $t6, 8 - 36($s1)
    lhu $t7, 20 - 36($s1)
    lhu $t8, 32 - 36($s1)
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
    addiu $s2, $s2, 24
    bgtz $s3, .Lsx_loop
    b .Lsx_done

.Lsx_one:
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
    bgtz $s3, .Lsx_loop

.Lsx_done:
    sw $s6, 0($s5)
    b .Lfaces
    .size spLimbDrawMixed, .-spLimbDrawMixed
