! Saturn OS game debugger: header and exception entries (public domain).
!
! The OS copies this image to CS0 0x22360000 before it boots a game with the
! debugger on. The SAROO firmware (API level 5) sees the header in read_1st,
! just before the game starts, and calls the install routine (word 2) with the
! game's VBR; mon_install points the exception vectors here.
!
! Each entry saves the CPU state in mon_frame (not on the game's stack, apart
! from the two words the exception pushed and two words for a moment), runs
! mon_main on the debugger's own stack at interrupt level 15 and returns to
! the game with rte, with any registers changed in mon_frame. common sets
! mon_busy and the way out clears it once mon_frame is read: an exception
! that comes while the debugger runs (the reset button, NMI, the only one
! level 15 doesn't hold) returns at once, the reset button noted (mon_nmi)
! for mon_main to take when it's done.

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

	! _ginst_entry (general illegal instruction, also the breakpoints): below
	entry	_sinst_entry, 6		! slot illegal instruction
	entry	_caddr_entry, 9		! CPU address error
	entry	_daddr_entry, 10	! DMA address error
	entry	_nmi_entry, 11		! NMI: the reset button
	entry	_rec_stop_entry, 13	! the frames recorded after the reset button are over (from vbi_entry)
	! user break (watchpoint, a step in ROM, a register write): with the
	! capture on, meas_fast; else first mon_rec_fast (mon.c) on the game's
	! stack, for a write at a PC seen before; it returns 0 for anything else,
	! and the full entry follows. The stack: r0-r15, GBR (mon_rec_fast's
	! array), MACL, MACH, PR, then the exception's PC, SR.
	! A break that came at a PC in the debugger itself: a register store the
	! game made just before an exception the debugger takes (a breakpoint, a
	! step's, a store breakpoint) is let in at that handler's first
	! instructions, before it raises the interrupt level. Taken there it
	! would have been learnt as a game trap in the debugger's own code (store
	! breakpoints planted in it: an endless illegal instruction loop), or
	! rewritten mon_frame under the entry that was saving it. Its flags are
	! cleared, it is counted (mon_cap[9], with the capture on: else it's the
	! watch's) and noted (mon_self, the stack pointer there: mon_main records
	! the store from the breakpoint's registers), and the debugger goes on.
	! With the capture on, the trap of the BIOS dispatcher's last IMS write
	! (held until its rte, at the PC its interrupt came at) is told by the
	! dispatcher's frame below the stack pointer and skipped (mon_cap[14]);
	! the frame is then spoilt, so it is taken once (a frame part written
	! over by an interrupt taken in the dispatcher's last pops is told by the
	! PC that interrupt pushed; VBLANK-IN's level back at 15: also counted
	! as held, mon_cap[11]). A self trap spoils a frame below it the same.
	.global	_ubr_entry
_ubr_entry:
	mov.l	r0, @-r15
	mov.l	r1, @-r15
	mov.l	@(8, r15), r0		! the PC it came at (the stack: r1, r0, PC, SR)
	mov.l	self_m, r1
	and	r1, r0			! (cached or not)
	mov.l	self_lo, r1
	cmp/hs	r1, r0
	bf	2f			! (below the debugger)
	mov.l	self_hi, r1
	cmp/hs	r1, r0
	bt	2f			! (past it)
	mov.l	r2, @-r15
	mov.l	self_brcr, r1
	mov.w	@r1, r0
	mov.l	self_clr, r2
	and	r2, r0
	mov.w	r0, @r1			! the match flags cleared: armed again
	mov	r15, r0			! r0: mon_self, the stack pointer where it came
	add	#20, r0			! (r2, r1, r0, PC, SR on it)
	mov.l	mf_p0, r1		! the capture off (the watch on): not a capture
	mov.l	@r1, r1			! trap, nothing counted (the note still written:
	tst	r1, r1			! mon_stop gives the watch its flag back)
	bt	3f
	mov.l	self_n, r1		! mon_cap[9]
	mov.l	@r1, r2
	add	#1, r2
	mov.l	r2, @r1
	mov	r0, r1			! a BIOS dispatcher's frame below (its held IMS
	add	#-24, r1		! trap back in this entry): its r3 (s-24)
	mov.l	@r1, r2			! spoilt as the skip below does, so a later
	not	r2, r2			! trap at s with these registers isn't taken as
	mov.l	r2, @r1			! the dispatcher's (below r15: nothing in use)
	mov.l	self_f, r1		! only the entry whose code it came in takes the
	mov.l	@r1, r2			! note (mon_stop), not one nested in it from a
	tst	r2, r2			! game interrupt (but a trap from that interrupt's
	bt	3f			! handler's last store, after its rte back in the
	sub	r0, r2			! entry, looks the same: taken as the entry's); a
	mov	#8, r1			! stop counts one left. An older note more than 8
	cmp/hi	r1, r2			! bytes above (an outer entry's, this one nested
	bf	3f			! in it: one entry's are 8 apart at most) or below
	mov.l	self_n, r1		! (left by one nested before) is never taken now:
	add	#-24, r1		! counted (mon_cap[3])
	mov.l	@r1, r2
	add	#1, r2
	mov.l	r2, @r1
3:
	mov.l	self_f, r1
	mov.l	r0, @r1
	mov.l	@r15+, r2
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop
2:
	mov.l	@r15+, r1
	mov.l	mf_p0, r0		! the capture on (mon_mf[0]): meas_fast
	mov.l	@r0, r0
	tst	r0, r0
	bf	12f
	bra	1f
	nop
12:
	mov.l	r1, @-r15		! but first: the BIOS dispatcher's last IMS write,
	mov.l	disp_p0, r1		! held by its ldc to level 15 until its rte, its
	mov.l	@r1, r0			! trap taken at the PC the interrupt came at
	tst	r0, r0			! (mon_cap[15]: its code the BIOS's, mon.c
	bt	4f			! disp_known). Its frame is just below the game's
	mov	r15, r1			! stack pointer s, as it popped it: r2 at s-20,
	add	#-36, r1		! r3 -24, the IMS copy -28 (the BIOS's at
	mov.l	@(32, r1), r0		! 0x06000348 now), r4-r7 -32 .. -44, PR -48,
	cmp/eq	r2, r0			! GBR -52 (r0, r1 at -12, -16 written over by
	bf	4f			! the pushes here; r1: s - 52). r2 and r3 it
	mov.l	@(28, r1), r0		! pops after its ldc: never written over by
	cmp/eq	r3, r0			! an interrupt
	bf	4f
	bra	13f
	mov.l	r2, @-r15		! (over r2 there, checked)
4:
	mov.l	@r15+, r1
	bra	meas_fast
	nop
13:
	mov.l	r3, @-r15		! (over r3 there, checked; r15 s-24; r0-r3 free)
	mov.l	imsc_p0, r2
	mov.l	@r2, r2
	mov.l	@(24, r1), r0
	cmp/eq	r2, r0
	bf	6f
	mov.l	@(20, r1), r0
	cmp/eq	r4, r0
	bf	6f
	mov.l	@(16, r1), r0
	cmp/eq	r5, r0
	bf	6f
	mov.l	@(12, r1), r0
	cmp/eq	r6, r0
	bf	6f
	mov.l	@(8, r1), r0
	cmp/eq	r7, r0
	bf	6f
	sts	pr, r2
	mov.l	@(4, r1), r0
	cmp/eq	r2, r0
	bf	6f
	stc	gbr, r2
	mov.l	@r1, r0
	cmp/eq	r2, r0
	bt	7f
6:					! not whole: an interrupt taken in its last
	mov	r15, r3			! instructions (0600092A-0600093C, before its ldc
	add	#-8, r3			! to level 15) pushed its own over the words it
	mov	#24, r2			! had popped, from its stack pointer s-j (j 24 ..
8:					! 48) down: the PC B it came at, at s-j-8, is
	mov.l	@r3, r0			! B + j = 0x06000954 .. 0x0600095A; the words
	add	r2, r0			! above s-j whole (r2, r3 checked; the IMS copy,
	mov.l	tail_l, r1		! r4-r7, PR as j says). r3: s-j-8, r2: j
	sub	r1, r0
	mov	#6, r1
	cmp/hi	r1, r0
	bf	9f
	add	#4, r2
	mov	#48, r1
	cmp/hi	r1, r2
	bf/s	8b
	add	#-4, r3
	bra	5f			! (none: a game store's trap)
	nop
9:
	tst	#1, r0
	bf	5f
	mov	r15, r1
	add	#-28, r1		! r1: s-52 again
	mov	r1, r2
	add	#16, r2			! the IMS copy (s-28) whole if r3 <= s-36
	cmp/hs	r3, r2
	bf	7f
	mov.l	imsc_p0, r0
	mov.l	@r0, r2
	mov.l	@(24, r1), r0
	cmp/eq	r2, r0
	bf	5f
	mov	r1, r2
	add	#12, r2			! r4 (s-32) whole if r3 <= s-40
	cmp/hs	r3, r2
	bf	7f
	mov.l	@(20, r1), r0
	cmp/eq	r4, r0
	bf	5f
	add	#-4, r2			! r5 (s-36) if r3 <= s-44
	cmp/hs	r3, r2
	bf	7f
	mov.l	@(16, r1), r0
	cmp/eq	r5, r0
	bf	5f
	add	#-4, r2			! r6 (s-40) if r3 <= s-48
	cmp/hs	r3, r2
	bf	7f
	mov.l	@(12, r1), r0
	cmp/eq	r6, r0
	bf	5f
	add	#-4, r2			! r7 (s-44) if r3 <= s-52
	cmp/hs	r3, r2
	bf	7f
	mov.l	@(8, r1), r0
	cmp/eq	r7, r0
	bf	5f
	add	#-4, r2			! PR (s-48) if r3 <= s-56
	cmp/hs	r3, r2
	bf	7f
	sts	pr, r2
	mov.l	@(4, r1), r0
	cmp/eq	r2, r0
	bf	5f
7:
	mov.l	self_brcr, r1		! channel B's match flag alone (not a step's, nor
	mov.w	@r1, r0			! a VDP1 write's)
	tst	#0x80, r0
	bt	5f
	shlr8	r0
	tst	#0x80, r0
	bf	5f
	mov.w	@r1, r0
	mov.l	self_clr, r2
	and	r2, r0
	mov.w	r0, @r1			! the match flags cleared: armed again
	mov.l	vbl_p0, r1		! VBLANK-IN's level back at 15 (the game's, since
	mov.w	@r1, r0			! vbi_hook): its handler ran held, its writes
	not	r0, r0			! merged into this trap, not recorded: counted
	tst	#0xF0, r0		! as held (mon_cap[11])
	bf	10f
	mov.l	disp_p0, r1
	add	#-16, r1
	mov.l	@r1, r0
	add	#1, r0
	mov.l	r0, @r1
10:
	mov.l	disp_p0, r1		! nothing of the game's to record: counted
	add	#-4, r1			! (mon_cap[14]), not in meas_fast's numbers
	mov.l	@r1, r0
	add	#1, r0
	mov.l	r0, @r1
	mov.l	@r15+, r3
	mov	r15, r1			! the frame's r3 (s-24, r15 s-20 here) spoilt:
	add	#-4, r1			! the frame is taken once (a later trap at this
	mov.l	@r1, r0			! stack pointer with these registers is a game
	not	r0, r0			! store's; below the stack pointer, nothing of
	mov.l	r0, @r1			! the game's)
	mov.l	@r15+, r2
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop
5:
	mov.l	@r15+, r3
	mov.l	@r15+, r2
	mov.l	@r15+, r1
	bra	meas_fast
	nop
1:
	mov.l	r1, @-r15		! a watch armed by the way out (mon_arm_b): off
	mov.l	arm_p0, r1		! now, so the pushes below don't match it (the
	mov.l	@r1, r0			! exception's PC, SR and r0, r1 here are on the
	tst	r0, r0			! 16 bytes below the game's stack pointer:
	bt	9f			! mon_stop); its flag stays, and the way out
	mov.l	bbrb_p0, r1		! arms it again (mon_rec_fast returns 0 with
	mov	#0, r0			! the watch on)
	mov.w	r0, @r1
9:
	mov.l	@r15+, r1
	mov.l	@r15+, r0
ubr_old:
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
	mov.l	rec_fast_p0, r1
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
common_in:
	mov	r0, r1			! r1: which exception
	stc	sr, r0			! interrupt level 15 (a breakpoint, a crash keep the game's;
	or	#0xF0, r0		! its interrupts ran in the middle of the debugger, and a
	ldc	r0, sr			! second store breakpoint in one was a hang): only NMI now
	mov.l	busy_p0, r0
	mov.l	@r0, r0
	tst	r0, r0
	bf	ignore			! (the debugger running)
	mov.l	busy_p0, r0
	mov.l	r1, @r0			! mon_busy: which exception, until the way out has read mon_frame
	mov	r1, r0
	mov.l	frame_p0, r1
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
	mov.l	stack_p0, r15
	mov.l	main_p0, r1
	mov.l	frame_p0, r4
	jsr	@r1
	nop

	mov.l	frame_p0, r2		! back to the game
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
	mov.l	r0, @-r15		! mon_frame read: mon_busy cleared (r0, r1 a moment on the game's stack)
	mov.l	r1, @-r15
	mov.l	arm_p0, r0		! a watch (mon_arm_b): channel B armed only now, past
	mov.l	@r0, r0			! this way out's writes to the game's stack (on the
	tst	r0, r0			! 16 bytes below its stack pointer they'd match it,
	bt	30f			! and the game stop again at once at its PC)
	mov.l	bbrb_p0, r1
	mov.w	r0, @r1
30:
	mov.l	busy_p0, r0
	mov	#0, r1
	mov.l	r1, @r0
	! From here an NMI enters again (mon_busy 0) with its PC in this code:
	! mon_main finishes this way out on its frame first (exit_unwind). The
	! stack r1, r0, PC, SR, the game's (r0, r1 used) up to _mon_exit_last.
	.global	_mon_exit_pop
_mon_exit_pop:
	mov.l	nmi_p, r0		! the reset button pressed while the debugger ran: taken now,
	mov.l	@r0, r0			! as if it came at the game's PC
	tst	r0, r0
	bt	_mon_exit_last
	mov.l	@(8, r15), r0		! (unless this goes back into the debugger's own code,
	mov.l	self_m, r1		! where it came: meas_fast takes it at its end)
	and	r1, r0
	mov.l	self_lo, r1
	cmp/hs	r1, r0
	bf	5f
	mov.l	self_hi, r1
	cmp/hs	r1, r0
	bt	5f
	bra	_mon_exit_last
	nop
5:
	bra	common_in		! (the stack as common makes it: r1, r0, PC, SR)
	mov	#11, r0
	.global	_mon_exit_last
_mon_exit_last:
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop

ignore:					! (r1: which exception)
	mov	r1, r0
	cmp/eq	#11, r0
	bf	1f
	mov.l	nmi_p, r0		! the reset button while the debugger runs: taken
	mov.l	r1, @r0			! when it's done (mon_nmi)
1:
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop

! General illegal instruction (the debugger's breakpoints, store breakpoints
! too). 1.00: with the capture on, first mon_sbp_fast (mon.c) on mon_mfstk,
! the game's registers in R[] (mon_mfr) as meas_fast puts them: a store
! breakpoint whose store an earlier hit decoded is done there and the game
! goes on after it through meas_fast's end (_mon_mf_tail: R[] back, the
! reset button taken if it came meanwhile); anything else, the full entry.
! The interrupt level goes to 15 first, as common's: no game interrupt (and
! no capture trap) comes in here after that; one that came before it is
! noted by ubr_entry (mon_self) and mon_sbp_fast leaves it to the full entry.
	.global	_ginst_entry
_ginst_entry:
	mov.l	r0, @-r15
	stc	sr, r0
	or	#0xF0, r0
	ldc	r0, sr
	mov.l	mf_p0, r0		! the capture on (mon_mf[0])
	mov.l	@r0, r0
	tst	r0, r0
	bt	60f
	mov.l	busy_p0, r0		! (the debugger running: the full entry ignores it)
	mov.l	@r0, r0
	tst	r0, r0
	bf	60f
	mov.l	mfr_p0, r0		! R[]
	mov.l	r1, @(4, r0)
	mov.l	r2, @(8, r0)
	mov.l	r3, @(12, r0)
	mov.l	r4, @(16, r0)
	mov.l	r5, @(20, r0)
	mov.l	r6, @(24, r0)
	mov.l	r7, @(28, r0)
	mov.l	r8, @(32, r0)
	mov.l	r9, @(36, r0)
	mov.l	r10, @(40, r0)
	mov.l	r11, @(44, r0)
	mov.l	r12, @(48, r0)
	mov.l	r13, @(52, r0)
	mov.l	r14, @(56, r0)
	mov	r0, r8
	mov.l	@r15, r0
	mov.l	r0, @r8			! R[0]: the pushed r0
	mov	r15, r0
	add	#12, r0
	mov.l	r0, @(60, r8)		! R[15]: as before the exception (r0, PC, SR on it)
	mov	r8, r1
	add	#64, r1
	stc	gbr, r0
	mov.l	r0, @r1			! R[16]: GBR
	mov	r15, r12		! r12: the game's stack (C keeps r8-r14)
	mov.l	mfstk_p0, r15
	sts.l	pr, @-r15
	sts.l	mach, @-r15
	sts.l	macl, @-r15
	mov.l	sbp_fast_p0, r0
	mov	r12, r4
	jsr	@r0
	add	#4, r4			! r4: the game's PC, on its stack
	lds.l	@r15+, macl
	lds.l	@r15+, mach
	lds.l	@r15+, pr
	mov	r12, r15
	tst	r0, r0
	bt	61f
	mov.l	nmi_p, r0		! done: meas_fast's end (r0 mon_nmi)
	bra	_mon_mf_tail
	mov.l	@r0, r0
61:
	mov.l	mfr_p0, r0		! not taken here: R[] back (unchanged), r0 still pushed
	mov.l	@(4, r0), r1
	mov.l	@(8, r0), r2
	mov.l	@(12, r0), r3
	mov.l	@(16, r0), r4
	mov.l	@(20, r0), r5
	mov.l	@(24, r0), r6
	mov.l	@(28, r0), r7
	mov.l	@(32, r0), r8
	mov.l	@(36, r0), r9
	mov.l	@(40, r0), r10
	mov.l	@(44, r0), r11
	mov.l	@(48, r0), r12
	mov.l	@(52, r0), r13
	mov.l	@(56, r0), r14
60:
	bra	common			! the full entry (the stack: r0, PC, SR)
	mov	#4, r0

	.align	2			! (the entries' constants: the pool at the end is too far)
mfr_p0:		.long	_mon_mfr
mfstk_p0:	.long	_mon_mfstk + 192
sbp_fast_p0:	.long	_mon_sbp_fast
mf_p0:		.long	_mon_mf
rec_fast_p0:	.long	_mon_rec_fast
busy_p0:	.long	_mon_busy
frame_p0:	.long	_mon_frame
stack_p0:	.long	_mon_stack + 8192
main_p0:	.long	_mon_main
nmi_p:		.long	_mon_nmi
self_m:		.long	0x1FFFFFFF		! (an address, cached or not)
self_lo:	.long	0x02360000		! the debugger's code and data
self_hi:	.long	_mon_bss_end
self_brcr:	.long	0xFFFFFF78		! BRCR
self_clr:	.long	0x00003F3F		! ~0xC0C0: the four match flags
self_n:		.long	_mon_cap + 9 * 4	! mon_cap[9]: traps inside the debugger
self_f:		.long	_mon_self
arm_p0:		.long	_mon_arm_b
bbrb_p0:	.long	0xFFFFFF68		! BBRB
disp_p0:	.long	_mon_cap + 15 * 4	! mon_cap[15]: the BIOS's dispatcher (14: its traps)
imsc_p0:	.long	0x06000348		! the BIOS's IMS copy
tail_l:		.long	0x06000954		! B + j: the dispatcher's tail (B 0600092A-3C)
vbl_p0:		.long	0x06000A80		! the BIOS's level table, VBLANK-IN's (SR half)

! r1-r14 back from R[] (mon_mfr), r0 back from its push: the stack as
! ubr_entry found it (inline: a bsr would change the game's PR; 16
! instructions, as mf_unwind counts them)
.macro mf_restore
	mov.l	mfr_l, r0
	mov.l	@(4, r0), r1
	mov.l	@(8, r0), r2
	mov.l	@(12, r0), r3
	mov.l	@(16, r0), r4
	mov.l	@(20, r0), r5
	mov.l	@(24, r0), r6
	mov.l	@(28, r0), r7
	mov.l	@(32, r0), r8
	mov.l	@(36, r0), r9
	mov.l	@(40, r0), r10
	mov.l	@(44, r0), r11
	mov.l	@(48, r0), r12
	mov.l	@(52, r0), r13
	mov.l	@(56, r0), r14
	mov.l	@r15+, r0
.endm
! Full capture (CAPTURE-DESIGN.md). Every CPU write to the VDP2, SCU
! (channel B) and VDP1 (channel A) registers from the game's start comes
! here, on the game's stack, with r0 already pushed. Step 1: counted
! (mon_mf: by channel, by frame, by place in mon_mpc hashed on the PC) and
! timed with the FRT (from the first FRC read to the second: the register
! saves and restores around them not included). Step 2: the store is looked
! up by the trap's PC in mon_capt (same hash), the address and value worked
! out from the registers, and a VDP2 register write put in the shadow
! (mon_capv, mon_capw). Kind 3 (no store near the PC: a trap held while the
! game masked interrupts) is only counted. Anything else goes to the full
! entry, cap_learn (mon.c), with the match flags in mon_trap_flags: a PC not
! learnt, or whose code or store changed, a trap without a match flag at a
! learnt store (two stores close together: the full entry records what it
! can work out and counts the rest, store breakpoints on the other stores),
! an address the UBC doesn't watch, the wrong channel's, or not
! aligned, a copy loop's store (cap_t.gen 0x80 | m) whose value isn't the
! word (long) at R[m] - size in work RAM (not a later pass). Each trap taken
! here at the slot's own place (counted, or its write recorded) stamps the
! frame in mon_capu (a place in use keeps its slot from another's learn a
! while). The first trap in a new frame hands the last frame's numbers to
! mon_mf_frame_end. The FRT's TEMP byte (shared by FRC, OCR and FICR's two
! byte accesses) is read first and put back, for a game between the two.
! The game's registers go in R[] (mon_mfr: R[0..15], R[15] as before the
! exception, R[16] = GBR), not on its stack (0.96): only the pushed r0, PC
! and SR are there, 12 bytes. A game's stack may have little room below its
! pointer; 0.94 and 0.95 put R[] there (80 bytes, 116 when the full entry
! took the trap) and games crashed or hung from their first frames.
meas_fast:
	mov.l	mfr_p, r0		! r0: R[]
	mov.l	r1, @(4, r0)
	mov.l	r2, @(8, r0)
	mov.l	r3, @(12, r0)
	mov.l	r4, @(16, r0)
	mov.l	r5, @(20, r0)
	mov.l	r6, @(24, r0)
	mov.l	r7, @(28, r0)
	mov.l	r8, @(32, r0)
	mov.l	r9, @(36, r0)
	mov.l	r10, @(40, r0)
	mov.l	r11, @(44, r0)
	mov.l	r12, @(48, r0)
	mov.l	r13, @(52, r0)
	mov.l	r14, @(56, r0)
	mov	r0, r8			! r8: R[]
	mov.l	@r15, r0
	mov.l	r0, @r8			! R[0]: the pushed r0
	mov	r15, r0
	add	#12, r0
	mov.l	r0, @(60, r8)		! R[15]
	mov	r8, r1
	add	#64, r1
	stc	gbr, r0
	mov.l	r0, @r1			! R[16]
	mov.l	busy_p, r0
	mov.l	@r0, r0
	tst	r0, r0
	bt	0f
	bra	mf_slow			! (the debugger running: as before)
	nop
0:
	mov.w	frt_w, r11		! r11: the FRT
	mov.b	@(3, r11), r0		! FRCL first, with no FRCH read before it: TEMP
	mov	r0, r14			! r14: TEMP, for the game (put back at the end)
	mov.b	@(2, r11), r0		! FRC: the upper byte first (it latches the lower)
	extu.b	r0, r10
	mov.b	@(3, r11), r0
	extu.b	r0, r0
	shll8	r10
	or	r0, r10			! r10: the start
	mov.l	mf_p, r9		! r9: mon_mf
	mov.l	frames_p1, r0
	mov.l	@r0, r12		! r12: this frame (vbi_entry's count)
	mov.l	@(36, r9), r0		! [9] started
	tst	r0, r0
	bf	1f
	mov	#1, r0
	mov.l	r0, @(36, r9)
	mov.l	r12, @(40, r9)		! [10] the first trap's frame
	mov.l	r12, @(4, r9)		! [1] the current frame
1:
	mov.l	@(4, r9), r0
	cmp/eq	r12, r0
	bt	2f
	mov	r15, r13		! a new frame: the last one's numbers (C keeps r8-r14),
	mov.l	mfstk_p, r15		! on the debugger's stack for it (mon_mfstk), not the game's
	sts.l	pr, @-r15
	sts.l	mach, @-r15
	sts.l	macl, @-r15
	mov.l	frame_end_p, r0
	jsr	@r0
	nop
	lds.l	@r15+, macl
	lds.l	@r15+, mach
	lds.l	@r15+, pr
	mov	r13, r15
	mov.l	r12, @(4, r9)
2:
	mov.l	@(8, r9), r0		! [2] this frame's traps
	add	#1, r0
	mov.l	r0, @(8, r9)
	mov.w	brcr_w, r5
	mov.w	@r5, r3			! r3: BRCR
	mov	r3, r0
	shlr8	r0
	tst	#0x80, r0		! channel A's match flag (CMFCA)
	bt	3f
	mov.l	@(20, r9), r0		! [5] channel A (VDP1)
	add	#1, r0
	bra	4f
	mov.l	r0, @(20, r9)
3:
	mov.l	@(16, r9), r0		! [4] channel B (VDP2, SCU)
	add	#1, r0
	mov.l	r0, @(16, r9)
4:
	mov.w	flags_w, r0		! r12: the match flags; none at all: a write
	and	r3, r0			! right after another, whose trap came after
	mov	r0, r12			! that one's flags were cleared
	tst	r0, r0
	bf	5f
	mov.l	@(32, r9), r0		! [8]
	add	#1, r0
	mov.l	r0, @(32, r9)
5:
	mov.w	clr_w, r0
	and	r0, r3
	mov.w	r3, @r5			! both channels' match flags cleared: armed again
	mov.l	@(4, r15), r3		! r3: the trap's PC
	mov.l	lp_p, r0		! 0.98: channel A's trap at a copy loop's exit armed
	mov.l	@r0, r0			! (mon_lp[0], mon_loop_arm): mon_loop_end (mon.c)
	cmp/eq	r3, r0			! puts the loop's words in the shadow, channel B
	bf	40f			! on again
	mov	r12, r0
	shlr8	r0
	tst	#0x80, r0		! (channel A's match flag, CMFCA)
	bt	40f
	mov	r15, r12		! on mon_mfstk (C keeps r8-r14; r12, the match
	mov.l	mfstk_p, r15		! flags, checked)
	sts.l	pr, @-r15
	sts.l	mach, @-r15
	sts.l	macl, @-r15
	mov.l	loop_end_p, r0
	jsr	@r0
	nop
	lds.l	@r15+, macl
	lds.l	@r15+, mach
	lds.l	@r15+, pr
	mov	r12, r15
	mov.l	lp_p, r0		! 0.99: timed apart (r6 0: cap_done adds it to this
	mov.l	@(20, r0), r13		! frame's ticks and to mon_tk, not to the fast
	bra	cap_done		! path's), r13 the loop's slot (mon_lp[5]: its
	mov	#0, r6			! place used now)
40:
	mov	r3, r0
	shlr	r0
	and	#0xFF, r0
	mov	r0, r13			! r13: its hash
	shll2	r0
	shll	r0
	mov.l	mpc_p, r4
	add	r0, r4			! the place's count
	mov.l	@r4, r0
	cmp/eq	r3, r0
	bt	6f
	tst	r0, r0
	bf	7f			! (another place has it)
	mov.l	r3, @r4
6:
	mov.l	@(4, r4), r0
	add	#1, r0
	bra	8f
	mov.l	r0, @(4, r4)
7:
	mov.l	@(28, r9), r0		! [7] traps at places not kept
	add	#1, r0
	mov.l	r0, @(28, r9)
8:
	mov	r13, r0			! the capture: the store learnt for this PC
	shll2	r0
	shll2	r0
	mov.l	capt_p, r4
	add	r0, r4			! r4: its mon_capt entry
	mov.l	@r4, r0
	cmp/eq	r3, r0
	bt	10f
	bra	cap_slow		! (not learnt)
	nop
	.align	2			! (the first loads' constants: the pool at the end
busy_p:		.long	_mon_busy	! is too far for them)
mf_p:		.long	_mon_mf
frames_p1:	.long	_mon_frames
frame_end_p:	.long	_mon_mf_frame_end
mpc_p:		.long	_mon_mpc
mfr_p:		.long	_mon_mfr
mfstk_p:	.long	_mon_mfstk + 192
capt_p:		.long	_mon_capt
lp_p:		.long	_mon_lp
loop_end_p:	.long	_mon_loop_end
frt_w:		.short	0xFE10		! (sign-extended: 0xFFFFFE10, the FRT)
brcr_w:		.short	0xFF78		! 0xFFFFFF78
flags_w:	.short	0x8080		! CMFCA, CMFCB
clr_w:		.short	0x3F3F		! ~0xC0C0: the four match flags
10:
	mov.w	@(4, r4), r0		! the code there, as when it was learnt
	mov	r0, r1
	mov.w	@r3, r0
	cmp/eq	r1, r0
	bt	11f
	bra	cap_slow		! (other code loaded there)
	nop
11:
	mov.b	@(6, r4), r0		! kind: 1 word, 2 long, 3 no store near, 0 not worked out
	mov	r0, r6
	cmp/eq	#3, r0
	bf	19f
	mov.l	cap_p, r7		! mon_cap[8]: no store near (held, or one in a delay
	mov.l	@(32, r7), r0		! slot elsewhere): counted, not recorded
	add	#1, r0
	bra	cap_done
	mov.l	r0, @(32, r7)
19:
	tst	r0, r0
	bt	9f			! (kind 0: the full entry)
	tst	r12, r12		! no match flag: two traps from stores close
	bf	12f			! together (the full entry: recorded or counted)
9:
	bra	cap_slow
	nop
12:
	mov.b	@(14, r4), r0		! the store, at pc + soff * 2: its code as when learnt
	cmp/eq	#-128, r0		! 1.00: soff -128 (mon.c CAP_PR, cap_prput), the store in
	bf	52f			! the delay slot of a jsr @Rn into the function the
	mov.b	@(15, r4), r0		! trap came in, k instructions from its start (gen
	mov	r0, r7			! 0x40 | k << 4 | n): R[n] + 2k must be the trap's
	and	#15, r0			! PC, PR even and in its MB, PR - 4 that jsr; the
	shll2	r0			! store at PR - 2
	mov.l	@(r0, r8), r1		! r1: R[n]
	mov	r7, r0
	shlr2	r0
	shlr	r0
	and	#6, r0			! 2k
	add	r1, r0
	cmp/eq	r3, r0
	bf	9b
	sts	pr, r1			! r1: PR (the game's: meas_fast's frame_end call put it back)
	mov	r1, r0
	xor	r3, r0
	shlr16	r0
	shlr2	r0
	shlr2	r0
	tst	r0, r0
	bf	9b
	mov	r1, r0
	tst	#1, r0
	bf	9b
	mov	r7, r0
	and	#15, r0
	shll8	r0
	mov	#0x40, r5
	shll8	r5
	add	#0x0B, r5
	or	r5, r0			! 0x400B | n << 8: jsr @Rn
	add	#-4, r1
	mov.w	@r1, r5
	extu.w	r5, r5
	cmp/eq	r5, r0
	bf	9b
	mov	r1, r0
	bra	51f
	add	#2, r0			! r0: PR - 2
52:
	shll	r0
	add	r3, r0
51:
	mov.w	@r0, r0
	mov	r0, r1
	mov.w	@(12, r4), r0
	cmp/eq	r1, r0
	bf	9b			! (another store there now)
	mov.b	@(7, r4), r0		! the address: R[base] + add (+ R[xreg])
	shll2	r0
	mov.l	@(r0, r8), r1
	mov.w	@(8, r4), r0
	add	r0, r1
	mov.b	@(11, r4), r0
	cmp/pz	r0
	bf	13f			! (0xFF: no index register)
	shll2	r0
	mov.l	@(r0, r8), r0
	add	r0, r1
13:
	mov.b	@(10, r4), r0		! r2: the value
	shll2	r0
	mov.l	@(r0, r8), r2
	mov	r1, r0			! odd (a word), not on 4 (a long): not this store
	tst	#1, r0
	bf	9b
	mov	r6, r0
	cmp/eq	#2, r0
	bf	14f
	mov	r1, r0
	tst	#2, r0
	bf	9b
14:
	mov.b	@(15, r4), r0		! gen 0x80 | m: a copy loop's store, its value loaded
	cmp/pz	r0			! from @Rm+ (the trap at its top: a later pass only
	bt	24f			! if the value is still at R[m] - size, in work RAM)
	and	#15, r0
	shll2	r0
	mov.l	@(r0, r8), r7
	add	#-2, r7
	mov	r6, r0
	cmp/eq	#2, r0
	bf	25f
	add	#-2, r7			! (a long: R[m] - 4)
25:
	mov.l	wrm_l, r0
	and	r7, r0
	mov.l	wrh_l, r5
	cmp/eq	r5, r0
	bt	26f
	mov.l	wrl_l, r5
	cmp/eq	r5, r0
	bf	9b
26:
	mov	r6, r0
	cmp/eq	#2, r0
	bt	27f
	mov	r7, r0
	tst	#1, r0
	bf	9b
	mov.w	@r7, r0
	extu.w	r0, r0
	extu.w	r2, r5
	cmp/eq	r5, r0
	bf	9b
	bra	24f
	nop
27:
	mov	r7, r0
	tst	#3, r0
	bf	9b
	mov.l	@r7, r0
	cmp/eq	r2, r0
	bf	9b
24:
	mov.l	wbm_l, r0		! channel B's: (a & 0xDFFFFE00) == 0x05F80000 (0.97: VDP2 only)
	and	r1, r0
	mov.l	v2_l, r7
	cmp/eq	r7, r0
	bf	20f
	mov	r12, r0			! (and its match flag)
	tst	#0x80, r0
	bt	9b
	mov.l	v2m_l, r0		! a VDP2 register (0x05F8xxxx)? else the SCU's (0x05FE)
	and	r1, r0
	cmp/eq	r7, r0
	bf	cap_other
	bra	21f
	nop
20:
	bra	9b			! (an address the UBC doesn't watch: not this store;
	nop				! 0.97: channel A no longer watches VDP1's registers)
21:
	mov	r1, r3			! r3: the address (0.99: for a copy loop's arm)
	mov.w	c1fe_w, r0
	and	r1, r0
	mov	r0, r5			! r5: its offset
	mov	r6, r0
	cmp/eq	#2, r0
	bt	cap_long
	mov.w	c120_w, r7
	cmp/hs	r7, r5
	bt	cap_other
	mov.l	capv_p, r7
	mov	r5, r0
	bra	cap_mark
	mov.w	r2, @(r0, r7)
cap_long:
	mov	r5, r0
	add	#2, r0
	mov.w	c120_w, r7
	cmp/hs	r7, r0
	bt	cap_other
	mov.l	capv_p, r7
	mov	r5, r0
	swap.w	r2, r1
	mov.w	r1, @(r0, r7)		! the upper half at the offset
	add	#2, r0
	mov.w	r2, @(r0, r7)		! the lower half after it
	mov.l	capw_p, r7
	shlr	r0
	mov	#1, r1
	mov.b	r1, @(r0, r7)
cap_mark:
	mov.l	capw_p, r7		! written
	mov	r5, r0
	shlr	r0
	mov	#1, r1
	mov.b	r1, @(r0, r7)
	mov.b	@(15, r4), r0		! 0.98: a copy loop's store (gen 0x80 | m, m not
	cmp/pz	r0			! 15) whose exit is known (mon_capx): the loop's
	bt	42f			! other passes skipped. 0.99 here, not a C call
	and	#15, r0			! (mon.c's mon_loop_arm, for the tests, does the
	cmp/eq	#15, r0			! same): 0.98's cost 157 us a trap, the code cold
	bt	42f			! in the cache
	shll2	r0
	mov.l	@(r0, r8), r12		! r12: R[m] (the match flags not needed from here)
	mov.l	lp_l, r7		! r7: mon_lp
	mov.l	@r7, r0
	tst	r0, r0
	bf	42f			! (one armed already)
	mov.l	bgon_l, r0		! (background recording: channel B its own)
	mov.l	@r0, r0
	tst	r0, r0
	bf	42f
	mov.w	bbra_w, r1		! (channel A in use: a step)
	mov.w	@r1, r0
	tst	r0, r0
	bf	42f
	mov.l	capx_l, r1
	mov	r13, r0
	shll2	r0
	mov.l	@(r0, r1), r1		! r1: the exit
	tst	r1, r1
	bt	42f
	mov	r6, r0
	shll	r0			! r0: the size (kind 1: 2, kind 2: 4)
	sub	r0, r12			! r12: this word's source, R[m] - size
	mov.l	r13, @(20, r7)		! [5] the slot
	mov.l	r12, @(24, r7)		! [6] the first word's source
	mov.l	r3, @(28, r7)		! [7] its address
	mov.l	r0, @(32, r7)		! [8] the size
	mov.l	@(8, r7), r0
	add	#1, r0
	mov.l	r0, @(8, r7)		! [2] skips
	mov.l	r1, @r7			! [0] the exit armed
	mov	#0, r0
	mov.w	bbrb_w, r12
	mov.w	r0, @r12		! channel B off
	mov.w	bara_w, r12
	mov.l	r1, @r12		! channel A: the exit's instruction fetch, before it
	mov.l	r0, @(4, r12)		! runs (BAMRA 0; BRCR's PCBA 0: its trap's PC the
	mov	#0x54, r0		! exit)
	mov.w	r0, @(8, r12)		! BBRA
42:
	mov.l	cap_p, r7		! mon_cap[0]: VDP2 writes recorded here
	mov.l	@r7, r0
	add	#1, r0
	bra	cap_done
	mov.l	r0, @r7
cap_other:
	mov.l	cap_p, r7		! mon_cap[1]: writes to the other blocks
	mov.l	@(4, r7), r0
	add	#1, r0
	mov.l	r0, @(4, r7)
cap_done:
	mov.b	@(2, r11), r0		! the time: FRC now, minus the start
	extu.b	r0, r3
	mov.b	@(3, r11), r0
	extu.b	r0, r0
	shll8	r3
	or	r0, r3
	sub	r10, r3
	extu.w	r3, r3
	mov.w	big_w, r0
	cmp/hs	r0, r3
	bt	15f			! (the FRC cleared by a compare match meanwhile)
	mov.b	@(6, r11), r0		! TCR: the FRT's clock, which the game sets;
	and	#3, r0			! in clock/8 ticks
	cmp/eq	#1, r0
	bf	16f
	shll2	r3
16:
	cmp/eq	#2, r0
	bf	17f
	shll2	r3
	shll2	r3
17:
	mov.l	@(12, r9), r0		! [3] this frame's ticks
	add	r3, r0
	mov.l	r0, @(12, r9)
	tst	r6, r6
	bf	44f
	mov.l	tk_l, r7		! 0.99: a copy-loop exit trap (r6 0): mon_tk[0]
	mov.l	@r7, r0			! counted, [1] its ticks
	add	#1, r0
	mov.l	r0, @r7
	mov.l	@(4, r7), r0
	add	r3, r0
	bra	18f
	mov.l	r0, @(4, r7)
44:
	mov.l	@(24, r9), r0		! [6] ticks
	add	r3, r0
	mov.l	r0, @(24, r9)
	mov.l	@(48, r9), r0		! [12] traps timed
	add	#1, r0
	bra	18f
	mov.l	r0, @(48, r9)
15:
	mov.l	@(44, r9), r0		! [11] timings dropped
	add	#1, r0
	mov.l	r0, @(44, r9)
18:
	mov.l	frames_p, r0		! the slot's place used now (mon_capu: a place in use
	mov.l	@r0, r1			! keeps its slot from another's learn a while)
	mov.l	capu_p, r7
	mov	r13, r0
	shll2	r0
	mov.l	r1, @(r0, r7)
	mov	r14, r0			! the FRT's TEMP back (an FRCH write only loads it)
	mov.b	r0, @(2, r11)
	mov.l	nmi_pf, r0		! the reset button came in the debugger's own code
	mov.l	@r0, r0			! (mon_nmi): taken now, at the game's PC; past
	.global	_mon_mf_tail		! here mon_stop finishes this end first (mf_unwind:
_mon_mf_tail:				! 18 instructions to the rte; r1-r14 from mon_mfr)
	tst	r0, r0
	bf	22f
	mf_restore
	.global	_mon_mf_rte
_mon_mf_rte:
	rte
	nop
22:
	mf_restore
	mov.l	r0, @-r15
	bra	common
	mov	#11, r0
cap_slow:
	mov.l	cap_p, r7		! mon_cap[5]: traps to the full entry
	mov.l	@(20, r7), r0
	add	#1, r0
	mov.l	r0, @(20, r7)
	mov.l	flags_p, r7		! the match flags, for cap_learn
	mov.l	r12, @r7
	mov	r14, r0			! TEMP back
	mov.b	r0, @(2, r11)
mf_slow:				! straight to the full entry (0.96: not ubr_old, whose
	mf_restore			! frame and mon_rec_fast call took 104 more bytes of
	mov.l	r0, @-r15		! the game's stack, and mon_rec_fast says 0 with the
	bra	common			! capture on: mon_mf[0] is set, or this isn't run)
	mov	#12, r0

	.align	1
big_w:		.short	0x1000
c1fe_w:		.short	0x01FE
c120_w:		.short	0x0120		! N_VREGS * 2
bbra_w:		.short	0xFF48		! (sign-extended: 0xFFFFFF48, BBRA)
bbrb_w:		.short	0xFF68		! BBRB
bara_w:		.short	0xFF40		! BARA (BAMRA at +4, BBRA at +8)
	.align	2
mfr_l:		.long	_mon_mfr		! (mf_restore's)
lp_l:		.long	_mon_lp
bgon_l:		.long	_mon_bg_on
capx_l:		.long	_mon_capx
tk_l:		.long	_mon_tk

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
	mov.l	lp_v, r1		! 0.98: a copy-loop skip still armed (mon_lp[0]): cut
	mov.l	@r1, r0			! short (mon_lp[1]: the shadow not exact), channel A
	tst	r0, r0			! off, channel B on again (the loop's writes from
	bt	43f			! here trapped as before)
	mov	#0, r0
	mov.l	r0, @r1
	mov.l	@(4, r1), r0
	add	#1, r0
	mov.l	r0, @(4, r1)
	mov.l	bbra_v, r1
	mov	#0, r0
	mov.w	r0, @r1
	mov.l	bbrb_p, r1
	mov	#0x68, r0
	mov.w	r0, @r1
43:
	sts.l	pr, @-r15		! 1.02: the debugger's exception vectors put back
	bsr	vec_chk			! where the game wrote its own (after the pool
	nop				! below: here the code is near its constants' reach)
	lds.l	@r15+, pr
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
vbi_out:				! (vbi_exit's way out too: the stack r1, r0, PC, SR)
	mov.l	nmi_pf, r0		! the reset button came in here (mon_nmi): taken now,
	mov.l	@r0, r0			! at the PC this goes to
	.global	_mon_vbi_pop		! (from the test on, mon_nmi read: mon_stop finishes
_mon_vbi_pop:				! this way out first, as _mon_exit_last's)
	tst	r0, r0
	bf	8f
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop
8:
	bra	common_in
	mov	#11, r0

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
	bra	vbi_out
	nop

	.align	2
lp_v:		.long	_mon_lp
bbra_v:		.long	0xFFFFFF48
capv_p:		.long	_mon_capv
capw_p:		.long	_mon_capw
capu_p:		.long	_mon_capu
cap_p:		.long	_mon_cap
wrm_l:		.long	0xDFF00000		! a copy loop's source: work RAM, either cache area
wrh_l:		.long	0x06000000
wrl_l:		.long	0x00200000
v2m_l:		.long	0xDFFFFE00		! (bit 29: either cache area, as the UBC's masks)
v2_l:		.long	0x05F80000
wbm_l:		.long	0xDFFFFE00		! ~BAMRB (0.97: VDP2's registers only)
nmi_pf:		.long	_mon_nmi
flags_p:	.long	_mon_trap_flags
bg_on_p:	.long	_mon_bg_on
vbi_save_p:	.long	_mon_vbi_save
vbi_p:		.long	_mon_vbi
vbi_exit_p:	.long	_vbi_exit
bbrb_p:		.long	0xFFFFFF68
game_vbi_p:	.long	_mon_game_vbi
rec_fast_p:	.long	_mon_rec_fast
rec_frames_p:	.long	_mon_rec_frames
frames_p:	.long	_mon_frames
frame_p:	.long	_mon_frame
stack_p:	.long	_mon_stack + 8192
main_p:		.long	_mon_main

! 1.02 (from vbi_entry, every VBLANK-IN; r0, r1 already saved, the rest kept):
! each of the debugger's exception vectors the game wrote over (mon.c
! vec_keep: Cotton Boomerang's start-up writes its crash handlers there) put
! back, counted in mon_vec_fix. The same table vec_keep uses.
vec_chk:
	mov.l	r2, @-r15
	mov.l	r3, @-r15
	mov.l	r4, @-r15
	stc	vbr, r0
	mov.l	vec_tab_p, r1
1:
	mov.l	@r1+, r2		! the vector's offset (0: the end)
	tst	r2, r2
	bt	2f
	add	r0, r2
	mov.l	@r2, r4
	mov.l	@r1+, r3		! the debugger's entry
	cmp/eq	r3, r4
	bt	1b
	mov.l	r3, @r2
	mov.l	vec_fix_p, r2
	mov.l	@r2, r4
	add	#1, r4
	bra	1b
	mov.l	r4, @r2
2:
	mov.l	@r15+, r4
	mov.l	@r15+, r3
	rts
	mov.l	@r15+, r2

	.align	2
vec_tab_p:	.long	_mon_vec_tab
vec_fix_p:	.long	_mon_vec_fix
	.global	_mon_vec_tab		! (vec_chk and mon.c vec_keep)
_mon_vec_tab:	.long	4 * 4, _ginst_entry
		.long	6 * 4, _sinst_entry
		.long	9 * 4, _caddr_entry
		.long	10 * 4, _daddr_entry
		.long	11 * 4, _nmi_entry
		.long	12 * 4, _ubr_entry
		.long	0
