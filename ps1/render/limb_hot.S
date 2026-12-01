/*
 * P06 WP2: transform one limb's vertices once with RTPT and write {sxy, sz} records.  The C
 * reference does the same RTPS sequence; the face loop reads these records either way, so the
 * packets and their order do not depend on the path.  R and TR are already in the GTE.
 *
 * Arguments: a0 records (8 B each), a1 vertices (20 B: x,y,z,pad, n..., u,v), a2 count.
 */
#define RTPT cop2 0x0280030
#define RTPS cop2 0x0180001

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
    lwc2 $2, 8($s1)
    lwc2 $3, 12($s1)
    lwc2 $4, 16($s1)
    lwc2 $5, 20($s1)
    nop
    nop
    RTPT
    mfc2 $t0, $12
    mfc2 $t1, $13
    mfc2 $t2, $14
    mfc2 $t3, $16
    mfc2 $t4, $17
    mfc2 $t5, $18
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
    mfc2 $t1, $18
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
