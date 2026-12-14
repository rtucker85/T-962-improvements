/****************************************************************************
 * bootloader/start.S
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The vector table at 0x0000_0000 and the reset entry.  Every exception
 * but reset goes on to the same slot of the firmware's vector table at
 * T962_APP_BASE: the boot loader itself runs with interrupts off and never
 * takes one.  tools/mkimage.py fills in the vector checksum at 0x14.
 *
 ****************************************************************************/

#include "t962_bootloader.h"

	.syntax	unified
	.arm
	.section .vectors, "ax"

	.globl	_vectors
_vectors:
	b	_reset				/* 0x00: Reset */
	b	T962_APP_BASE + 0x04		/* 0x04: Undefined instruction */
	b	T962_APP_BASE + 0x08		/* 0x08: SWI */
	b	T962_APP_BASE + 0x0c		/* 0x0c: Prefetch abort */
	b	T962_APP_BASE + 0x10		/* 0x10: Data abort */
	.long	0				/* 0x14: Vector checksum */
	b	T962_APP_BASE + 0x18		/* 0x18: IRQ */
	b	T962_APP_BASE + 0x1c		/* 0x1c: FIQ */

	.text
	.type	_reset, %function
_reset:
	/* Supervisor mode, IRQ and FIQ off (as after reset) */

	msr	cpsr_c, #0xd3
	ldr	sp, =_stack_top

	/* .data from flash, .bss to zero */

	ldr	r0, =_sdata
	ldr	r1, =_edata
	ldr	r2, =_eronly
1:	cmp	r0, r1
	ldrlo	r3, [r2], #4
	strlo	r3, [r0], #4
	blo	1b

	ldr	r0, =_sbss
	ldr	r1, =_ebss
	mov	r3, #0
2:	cmp	r0, r1
	strlo	r3, [r0], #4
	blo	2b

	ldr	r0, =boot_main
	mov	lr, pc
	bx	r0
3:	b	3b
	.size	_reset, . - _reset

/* void boot_start_app(void): jump to the firmware's reset vector in ARM
 * state, as the boot ROM would have.
 */

	.globl	boot_start_app
	.type	boot_start_app, %function
boot_start_app:
	ldr	r0, =T962_APP_BASE
	bx	r0
	.size	boot_start_app, . - boot_start_app

	.end
