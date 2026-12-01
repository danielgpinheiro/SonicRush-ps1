/*
 * P06 WP2: the face's screen/near test over the limb's records.  C and assembly paths call the
 * same routine, so LIMB_ASM=1/0 have identical drop decisions.
 *
 * a0 records, a1 face indices (u8), a2 count -> 1 draw, 0 drop.
 */
    .set reorder
    .section .text.srFaceClip, "ax", @progbits
    .global srFaceClip
    .type srFaceClip, @function

srFaceClip:
    move $v0, $zero
1:
    beqz $a2, 9f
    lbu $t0, 0($a1)
    sll $t0, $t0, 3
    addu $t0, $a0, $t0
    lw $t1, 4($t0)              /* sz */
    slti $t2, $t1, 1024
    bnez $t2, 8f                /* near: drop */
    lw $t1, 0($t0)              /* sxy */
    sll $t2, $t1, 16
    sra $t2, $t2, 16            /* x */
    sra $t3, $t1, 16            /* y */
    addiu $t4, $t2, 64
    sltiu $t4, $t4, 448         /* x in -64..383 */
    beqz $t4, 2f
    addiu $t5, $t3, 64
    sltiu $t5, $t5, 368         /* y in -64..303 */
    beqz $t5, 2f
    li $v0, 1
2:
    addiu $a1, $a1, 1
    addiu $a2, $a2, -1
    b 1b
    nop
8:
    move $v0, $zero
9:
    jr $ra
    nop
