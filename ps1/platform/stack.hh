/*
 * The main stack (P03 WP1): an 8 KiB array in .bss, outside the heap.
 *
 * psyqo's allocator hands out memory up to __stack_start (the RAM top the BIOS stack grows down from), so with main()
 * on the BIOS stack malloc never fails while its last free block still overlaps the live stack (the RSDK ports' fix:
 * docs/regression/44 rows CD-092, V4-102). main() here paints the array, runs the application on its top and checks
 * the bottom guard words: psyqo's heap owns everything below the overlay slot and cannot cross this array.
 */
#pragma once

#include <stdint.h>

#include "memplan.h"

extern uint32_t g_ps1Stack[SR_STACK_BYTES / 4];
extern volatile uint32_t g_ps1StackOverflow; /* frames whose check found the bottom guard words overwritten */

int PS1RunOnStack(int (*fn)(), void *top); /* calls fn with $sp = top (8-byte aligned), returns its result */
void PS1StackPaint();                      /* fill the array with the paint word (call before PS1RunOnStack) */
bool PS1StackGuardBroken();                /* the bottom guard words are no longer paint */
uint32_t PS1StackLowWater();               /* lowest address the stack has written (scan; for checkpoints / GDB) */

static inline uint32_t PS1StackFree() {
    return PS1StackLowWater() - (uint32_t)(uintptr_t)g_ps1Stack;
}
