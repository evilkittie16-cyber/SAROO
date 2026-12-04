! Saturn OS game debugger: header and exception entries (public domain).
!
! The OS copies this image to CS0 0x22360000 before it boots a game with the
! debugger on. The SAROO firmware (API level 5) sees the header in read_1st,
! just before the game starts, and calls the install routine (word 2) with the
! game's VBR; mon_install points the exception vectors here.
!
! Each entry saves the CPU state in mon_frame (not on the game's stack, apart
! from the two words the exception pushed and two words for a moment), runs
! mon_main on the debugger's own stack and returns to the game with rte, with
! any registers changed in mon_frame. An exception that comes while the
! debugger runs (a second press of the reset button) returns at once.

	.section .text.head, "ax"
	.global	_mon_header
_mon_header:
	.long	0x53444247		! 'SDBG'
	.long	1			! version
	.long	_mon_install		! called by the firmware: void mon_install(u32 vbr)
	.long	0			! flags, set by the OS: 1 = break at the game's first instruction
	.space	32			! the game's name, set by the OS
	.long	_mon_bss_end		! the end of the debugger in CS0
	.long	0, 0, 0

	.text
	.align	2

.macro entry name code
	.global	\name
\name:
	mov.l	r0, @-r15
	bra	common
	mov	#\code, r0
.endm

	entry	_ginst_entry, 4		! general illegal instruction (also the breakpoints)
	entry	_sinst_entry, 6		! slot illegal instruction
	entry	_caddr_entry, 9		! CPU address error
	entry	_daddr_entry, 10	! DMA address error
	entry	_nmi_entry, 11		! NMI: the reset button
	entry	_rec_stop_entry, 13	! the frames recorded after the reset button are over (from vbi_entry)
	! user break (watchpoint, a step in ROM, a VDP2 register write): first
	! mon_rec_fast (mon.c) on the game's stack, for a write at a PC seen
	! before; it returns 0 for anything else, and the full entry follows.
	! The stack: r0-r15, GBR (mon_rec_fast's array), MACL, MACH, PR, then
	! the exception's PC, SR.
	.global	_ubr_entry
_ubr_entry:
	sts.l	pr, @-r15
	sts.l	mach, @-r15
	sts.l	macl, @-r15
	stc.l	gbr, @-r15
	add	#-4, r15		! r15, below
	mov.l	r14, @-r15
	mov.l	r13, @-r15
	mov.l	r12, @-r15
	mov.l	r11, @-r15
	mov.l	r10, @-r15
	mov.l	r9, @-r15
	mov.l	r8, @-r15
	mov.l	r7, @-r15
	mov.l	r6, @-r15
	mov.l	r5, @-r15
	mov.l	r4, @-r15
	mov.l	r3, @-r15
	mov.l	r2, @-r15
	mov.l	r1, @-r15
	mov.l	r0, @-r15
	mov	r15, r0
	add	#88, r0
	mov.l	r0, @(60, r15)		! r15 as it was before the exception
	mov	r15, r5
	add	#80, r5
	mov.l	@r5, r5			! PC
	mov.l	rec_fast_p, r1
	jsr	@r1
	mov	r15, r4
	tst	r0, r0			! T = 1: not handled here
	mov.l	@r15+, r0
	mov.l	@r15+, r1
	mov.l	@r15+, r2
	mov.l	@r15+, r3
	mov.l	@r15+, r4
	mov.l	@r15+, r5
	mov.l	@r15+, r6
	mov.l	@r15+, r7
	mov.l	@r15+, r8
	mov.l	@r15+, r9
	mov.l	@r15+, r10
	mov.l	@r15+, r11
	mov.l	@r15+, r12
	mov.l	@r15+, r13
	mov.l	@r15+, r14
	add	#4, r15
	ldc.l	@r15+, gbr
	lds.l	@r15+, macl
	lds.l	@r15+, mach
	lds.l	@r15+, pr
	bt	ubr_full
	rte
	nop
ubr_full:
	mov.l	r0, @-r15
	bra	common
	mov	#12, r0

common:
	mov.l	r1, @-r15		! the game's stack: r1, r0, PC, SR
	mov.l	busy_p, r1
	mov.l	@r1, r1
	tst	r1, r1
	bf	ignore
	mov.l	frame_p, r1
	mov.l	r2, @(8, r1)
	mov.l	r3, @(12, r1)
	mov.l	r4, @(16, r1)
	mov.l	r5, @(20, r1)
	mov.l	r6, @(24, r1)
	mov.l	r7, @(28, r1)
	mov.l	r8, @(32, r1)
	mov.l	r9, @(36, r1)
	mov.l	r10, @(40, r1)
	mov.l	r11, @(44, r1)
	mov.l	r12, @(48, r1)
	mov.l	r13, @(52, r1)
	mov.l	r14, @(56, r1)
	mov	r1, r2
	mov.l	@r15+, r3		! r1
	mov.l	r3, @(4, r2)
	mov.l	@r15+, r3		! r0
	mov.l	r3, @r2
	mov	r15, r4
	add	#8, r4
	mov.l	r4, @(60, r2)		! r15 as it was before the exception
	add	#64, r2
	mov.l	@r15, r3
	mov.l	r3, @r2			! PC
	mov.l	@(4, r15), r3
	mov.l	r3, @(4, r2)		! SR
	sts	pr, r3
	mov.l	r3, @(8, r2)
	stc	gbr, r3
	mov.l	r3, @(12, r2)
	stc	vbr, r3
	mov.l	r3, @(16, r2)
	sts	mach, r3
	mov.l	r3, @(20, r2)
	sts	macl, r3
	mov.l	r3, @(24, r2)
	mov.l	r0, @(28, r2)		! which exception
	mov.l	stack_p, r15
	mov.l	main_p, r1
	mov.l	frame_p, r4
	jsr	@r1
	nop

	mov.l	frame_p, r2		! back to the game
	mov.l	@(60, r2), r15
	add	#-8, r15
	mov	r2, r1
	add	#64, r1
	mov.l	@r1, r3
	mov.l	r3, @r15		! PC
	mov.l	@(4, r1), r3
	mov.l	r3, @(4, r15)		! SR
	mov.l	@(8, r1), r3
	lds	r3, pr
	mov.l	@(12, r1), r3
	ldc	r3, gbr
	mov.l	@(20, r1), r3
	lds	r3, mach
	mov.l	@(24, r1), r3
	lds	r3, macl
	mov.l	@(56, r2), r14
	mov.l	@(52, r2), r13
	mov.l	@(48, r2), r12
	mov.l	@(44, r2), r11
	mov.l	@(40, r2), r10
	mov.l	@(36, r2), r9
	mov.l	@(32, r2), r8
	mov.l	@(28, r2), r7
	mov.l	@(24, r2), r6
	mov.l	@(20, r2), r5
	mov.l	@(16, r2), r4
	mov.l	@(12, r2), r3
	mov.l	@(4, r2), r1
	mov.l	@r2, r0
	mov.l	@(8, r2), r2
	rte
	nop

ignore:
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop

! The game's VBLANK-IN handler, run at interrupt level 14 instead of 15. The
! user break is a level-15 interrupt, so while a game's VBLANK handler (level
! 15, where games copy their VDP2 registers) runs it can't come in, and its
! traps for those writes land after the handler, too late to find the store.
! Nothing else on the Saturn is at level 15, so 14 changes nothing else. A
! frame (the game's handler, SR with I=14) is built on the stack above the
! one the interrupt pushed, and rte goes to the handler; its own rte then
! returns from the interrupt. mon_vbi_hook (mon.c) keeps the vector here.
	.global	_vbi_entry
_vbi_entry:
	mov.l	r0, @-r15		! after the reset button, a few frames recorded:
	mov.l	r1, @-r15		! counted here, then the stop (mon.c: type 13)
	mov.l	frames_p, r1		! (every VBLANK-IN counted: mon_frames, the trap count's frames)
	mov.l	@r1, r0
	add	#1, r0
	mov.l	r0, @r1
	mov.l	rec_frames_p, r0
	mov.l	@r0, r1
	tst	r1, r1
	bt	1f
	dt	r1
	bf/s	1f
	mov.l	r1, @r0
	mov.l	@r15+, r1		! (the interrupt's PC, SR left as they are)
	mov.l	@r15+, r0
	bra	_rec_stop_entry
	nop
1:
	mov.l	bg_on_p, r0		! background recording: the handler's rte
	mov.l	@r0, r0			! goes to vbi_exit, and channel B is on in
	tst	r0, r0			! it unless mon.c turned it off for a while
	bt	2f
	mov.l	vbi_p, r1		! mon_vbi: [0] in the handler, [1] frames,
	mov.l	@r1, r0			! [2] frames left with channel B off in it,
	tst	r0, r0			! [3] one waiting, [4] how many waited
	bt	6f
	mov.l	@(12, r1), r0		! a VBLANK in the handler (slowed by the
	tst	r0, r0			! traps): it waits, as it would at level 15,
	bf	7f			! and vbi_exit runs it (a second: run, its
	mov	#1, r0			! return left alone; the first may never end)
	mov.l	r0, @(12, r1)
	mov.l	@(16, r1), r0
	add	#1, r0
	mov.l	r0, @(16, r1)
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop
7:
	mov	#0, r0
	mov.l	r0, @(12, r1)
	bra	2f
	mov.l	r0, @r1
6:
	mov	#0, r0
	mov.l	r0, @(12, r1)
	mov	#1, r0
	mov.l	r0, @r1			! (mon.c: a game that writes its registers
	mov.l	@(4, r1), r0		! every frame); else its writes are trapped
	add	#1, r0
	mov.l	r0, @(4, r1)
	mov.l	@(8, r1), r0
	tst	r0, r0
	bt	4f
	add	#-1, r0
	mov.l	r0, @(8, r1)
	mov.l	bbrb_p, r1
	mov	#0, r0
	mov.w	r0, @r1
4:
	mov.l	vbi_save_p, r1
	mov.l	@(8, r15), r0		! the interrupted PC and SR, kept
	mov.l	r0, @r1
	mov.l	@(12, r15), r0
	mov.l	r0, @(4, r1)
	mov.l	vbi_exit_p, r0
	mov.l	r0, @(8, r15)		! (SR as it was)
2:
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	add	#-8, r15		! room for the frame: PC, SR
	mov.l	r0, @-r15
	mov.l	r1, @-r15		! r1, r0, PC, SR, then the interrupt's PC, SR
	stc	sr, r0
	and	#0x0F, r0		! I = 0 (S, T kept)
	or	#0xE0, r0		! I = 14
	mov.l	r0, @(12, r15)
	mov.l	game_vbi_p, r0
	mov.l	@r0, r0
	mov.l	r0, @(8, r15)
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop

! the game's VBLANK handler returns here (background recording): channel B
! on again, and back to where the interrupt came
_vbi_exit:
	add	#-8, r15
	mov.l	r0, @-r15
	mov.l	r1, @-r15
	mov.l	vbi_save_p, r1
	mov.l	@r1, r0
	mov.l	r0, @(8, r15)
	mov.l	@(4, r1), r0
	mov.l	r0, @(12, r15)
	mov.l	vbi_p, r1		! out of the handler
	mov	#0, r0
	mov.l	r0, @r1
	mov.l	bg_on_p, r1
	mov.l	@r1, r0
	tst	r0, r0
	bt	3f
	mov.l	bbrb_p, r1
	mov	#0x68, r0		! CPU, data, write
	mov.w	r0, @r1
3:
	mov.l	vbi_p, r1		! a VBLANK came while it ran: now its turn,
	mov.l	@(12, r1), r0		! as if it came now (at level 15, as an
	tst	r0, r0			! interrupt would)
	bt	5f
	mov	#0, r0
	mov.l	r0, @(12, r1)
	stc	sr, r0
	or	#0xF0, r0
	ldc	r0, sr
	mov.l	@r15+, r1
	bra	_vbi_entry
	mov.l	@r15+, r0
5:
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop

	.align	2
bg_on_p:	.long	_mon_bg_on
vbi_save_p:	.long	_mon_vbi_save
vbi_p:		.long	_mon_vbi
vbi_exit_p:	.long	_vbi_exit
bbrb_p:		.long	0xFFFFFF68
game_vbi_p:	.long	_mon_game_vbi
rec_fast_p:	.long	_mon_rec_fast
rec_frames_p:	.long	_mon_rec_frames
frames_p:	.long	_mon_frames
busy_p:		.long	_mon_busy
frame_p:	.long	_mon_frame
stack_p:	.long	_mon_stack + 8192
main_p:		.long	_mon_main
