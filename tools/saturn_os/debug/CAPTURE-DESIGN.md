# Full capture of the write-only registers (design)

Goal: from the game's first instruction to any stop, save or load, the
debugger knows the value the game last wrote to every register that can't be
read back. A stop puts back exactly those values, a save stores them, and a
load writes them all. No guessing, no "game's copy in RAM", no 4 frames after
the reset button.

Today (0.92) the debugger gets the values in three ways, in order: its
recording of the 4 frames after the reset button (store breakpoints), where
the game copies them from in work RAM (src_of), and a guess (the copy found
by find_copy, the zoom guess). The background recorder (rec_bg) that trapped
every write all the time exists but is off: Metal Slug missed frames.

## 1. What can't be read back

| Block | Registers | Now |
|---|---|---|
| VDP2 | 0x25F80000-0x25F8011F: everything but TVSTAT, VCNT, HCNT (and TVMD's doubtful read) | recorded 4 frames, game's RAM, guessed |
| VDP1 | TVMR, FBCR, PTMR, EWDR, EWLR, EWRR, ENDR (0x25D00000-0x25D0000C) | frame buffer swap handled specially |
| SCU | DMA levels 0-2 (D0R-D2MD), T0C, T1S, T1MD, IMS, ASR0, ASR1, AREF (read back as 0: confirmed in every state) | IMS from the BIOS's copy at 0x06000348; others not restored |
| SCSP | SCILV0-2, MEM4MB (and a few with side effects on read) | only caught for drivers with no interrupt |
| Slave SH-2 | all its CPU registers (its on-chip registers it can read itself) | not saved: restarted at its entry with its job handed over |

Readable and already saved: VDP1/VDP2 RAM, colour RAM, the SCU's status
registers, sound RAM and most SCSP registers, the SMPC, the master's CPU and
on-chip registers, the CD drive (CDST, API level 6).

## 2. Who writes them

1. The master CPU's stores. The SH-2's user break controller (UBC) sees
   them: an exception per write.
2. The slave CPU's stores. Its own UBC, which the master can't program: the
   slave has to set it up itself (section 6).
3. SCU DMA (and DSP DMA) with a destination in a register block. The UBC
   doesn't see DMA. But the DMA's own set-up is a run of SCU register writes
   the master makes, which are trapped: at the write that starts the DMA
   (DxEN with GO, or the factor it waits for) the debugger knows the
   source, destination, count and mode, and reads the source to record what
   lands in the registers. Indirect mode: the table, then each entry.
4. The SH-2's own DMAC to VDP2 registers: the same, from its SAR/DAR/TCR/
   CHCR writes (on-chip, readable, so taken at the start).

## 3. The trap, made cheap

The cost is why rec_bg is off. Per trap today: ubr_entry saves 21 words,
calls mon_rec_fast (C, memo_find's linear search over 32 entries, reading
the code twice to check it, rec_apply, vbi_count), all fetched from cart
RAM. Metal Slug runs in the SH-2's two-way cache mode (CCR 0xC9: 2 KB of
cache, the other 2 KB as RAM), so the debugger's code keeps missing the
cache and every miss is an A-bus read.

New fast path (assembly, in crt.S, as small as it can be, aimed at fitting
in a few cache lines):

- Save only the registers it uses (r0-r3 and the trap PC from the stack).
- Look the trap PC up in a hashed table (256 entries, PC >> 1 & 255): each
  entry is the PC, the store's base, value and index registers, its delta
  and size, made once by the slow path (today's rec_decode / rec_search /
  store breakpoints). One compare, and two code reads (as built: the code
  at the trap and at the store against what was learnt, so a game that
  loads new code over old falls to the slow path; a state load clears the
  table).
- Compute the address, keep it only if it is in a watched block, and put
  the value into the shadow (section 4) at its offset. Clear BRCR's flags
  and rte.
- Anything else (a new PC, a miss, a store the table marks slow): the full
  entry as today, which learns it.

Target: under 3 us a trap (today's full entry about 25 us). Metal Slug's
measured 17 traps a frame with copy loops skipped, 96 more in its VBLANK
copy loop.

Copy loops: today's loop skip (channel A on the loop's exit, channel B off)
loses the values. Kept, but at the exit the loop's writes are rebuilt: the
loop was decoded once (store's base register and its step, the load's
source register and its step, from rec_learn's work), so the debugger
knows the first and last destination and reads the values from the
source buffer, which the loop has just copied from.

Caps go: VBI_CAP / VBI_HEAVY / VBI_OFF / VBI_MAX / VBI_FULL exist only
because the trap was dear. With the fast path every write is taken. A full
entry (new PC) in the VBLANK handler stays slow, but that is once per place
per game.

## 4. The shadow

One table of the last value written to each watched register, kept in cart
RAM beside the debugger:

- VDP2 0x120 words, VDP1 7 words, SCU 0x34 longs (its whole register
  block, so DMA set-up is complete when GO comes), SCSP's write-only words.
- A "written" bit per register: what was never written since the game
  started is at its reset value, or at what the BIOS left (section 7).
- A count of writes the debugger knows it missed (a trap it couldn't
  decode, a DMA it couldn't follow, recording paused): 0 means the shadow
  is exact. The STATE view and saroo.log show it. (Step 2 as built: see
  below for what the counts can and can't say yet.)

A stop restores from the shadow only. A save stores it (a new section,
SHDW). A load writes every register from it, in a fixed safe order (VDP1
and VDP2 display off first, then the rest, then TVMD and the display on;
SCU DMA set-up without GO, IMS last).

## 5. The UBC is shared

Channel B is the only data channel for one address range (with a mask).
VDP2 and SCU registers take one mask (0x25F8xxxx and 0x25FExxxx differ in
two address bits: MEAS 0.77 already did this). VDP1's registers take
channel A. Then the user's watchpoint and a step in ROM have no channel
left.

- A watch: kept on channel B only if it falls in a watched block (rare);
  otherwise recording pauses while the watch is set, and the shadow's
  missed count says so. (Later: a watch on RAM through channel A, with
  VDP1's 7 registers caught at the stops from TVMR/FBCR writes seen in the
  VDP1 command flow; to be measured.)
- A step in ROM: pauses recording for the step only (a few instructions;
  a register write inside it is decoded by the step itself).
- The CD command trace (dl_cd): folded into the same trap (the CD block is
  one more watched range on channel A when VDP1 doesn't need it), or
  dropped now that CDST restores the drive.

## 6. The slave CPU

- Recording its writes: at the slave's entry (the debugger already finds it:
  06000250 -> the game's slave code), a hook runs on the slave first: it
  sets the slave's VBR vectors 12 (user break) to a slave copy of the fast
  path and programs the slave's own UBC the same way. Both CPUs write the
  same shadow; the slave's entries carry a bit so a trap is never taken as
  the master's.
- Saving its state: the master writes the slave's FRT input capture
  (0x21000000), which interrupts the slave; the hook's handler saves its
  registers into cart RAM and waits on a flag. The state gets a SLAV
  section; a load puts them back and lets the slave go on where it was
  instead of restarting it.

## 7. From the first instruction

mon_install runs in read_1st, just before the game's first instruction.
The BIOS has already set VDP1, VDP2 and the SCU by then, untrapped. Options,
to be tested in this order:

1. The fast start's clock change (SMPC CKCHG) resets VDP1, VDP2 and the SCU
   to known values; what the BIOS writes after it is a fixed sequence for a
   given BIOS: recorded once, kept as the shadow's start.
2. If not fixed: the firmware calls the install routine earlier (API level
   7), before the BIOS's set-up after the game's IP is read.

The shadow's "written" bits tell which registers the game set itself; for
a load from the desktop the game boots fresh anyway, so only what it wrote
since matters, and the state's shadow is written over that.

## 8. Room

The debugger is 39064 bytes, 192 bytes free below 0x02370000. The
frame buffer save area (FB_SAVE, 0x22370000, 256 KB) moves past the game's
RAM cart, to 0x22C00000 (free while a game runs: the OS's cmem pool is only
used on the desktop; 0x22800000 holds the CD buffer copy, 0x22820000 the
firmware's break flag). That gives the debugger 0x02360000-0x023AFFFF:
code, the hash table (256 x 16 bytes), the shadow and the slave's copy.

## 9. Steps, each tested on hardware

1. Move FB_SAVE; the fast path in assembly, counting and timing only (the
   MEAS view, from the game's start, no recording). Measure Metal Slug and
   Virtua Fighter 2: traps a frame, us a trap, frames missed (none wanted).
2. VDP2 into the shadow; a stop restores from it; DEBUG.LOG compares the
   shadow with what the old ways would have given.
3. SCU and VDP1 registers; the copy-loop rebuild.
4. SCU DMA and SH-2 DMAC to the registers.
5. SHDW in states; loads write it. The old ways stay as the fallback only
   for states without SHDW.
6. The slave: its writes, then its state (SLAV).
7. The BIOS's writes before the game (section 7).
8. SCSP's write-only registers through the same path.

## Step 1 results (0.93, os110, 2026-12-05)

Metal Slug and Virtua Fighter 2 both ran with every write trapped from
the start, no copy loop skipped: no slowdown or flicker seen in either.
Virtua Fighter 2 (DEBUG.LOG; Metal Slug's was overwritten), 2846 frames:
95284 traps, 33 a frame on average, 2531 frames with 16-31; the worst
frame 514 traps. 12.1 us a trap from the first FRC read to the second (the
log said "first instruction to rte", but about 77 instructions of register
saves and restores fall outside the timed part: a lower bound; the 3 us
target missed), the worst frame 5.7 ms; the busiest
place the BIOS's interrupt code at 0600091E (SCU registers, about 12 a
frame). The time is mostly the A-bus: the handler's code is fetched again
from cart RAM after the game pushes it out of the cache, and each of the
count's 5 stores writes through to cart RAM (recording needs 1-2). The
cost is acceptable as it is, so step 2 goes ahead without the loop
rebuild of section 3 coming first.

## Step 2 as built (0.94; its bugs fixed in 0.95, 0.96, 0.97, 0.98, 0.99 and 1.00)

1.00 (0.99 on hardware, Metal Slug: store breakpoint hits at least 1.27 ms
each, about 8.6 a frame; copy-loop exits 241 us, about 5 a frame; one full
entry a frame, 701 us, for the jsr slot store at 0607BB56 trapping at
0607BC74; 5621 timings over 0x1000 ticks, likely the FRT cleared by its
compare match in long entries). Store breakpoint hits: crt.S's
ginst_entry saves the registers to mon_mfr, switches to mon_mfstk and
calls mon_sbp_fast, which does the store from sbp_d (the decode sbp_hit
caches at the first hit), updates the shadow and the hit counts, and
leaves through mon_mf_tail; anything it can't vouch for falls back to the
old way. Its time goes to mon_tk[7-9], in the snap at q+240 (snap_t.fast,
cap_diff cut to 60). The jsr slot store: cap_prput learns a store at PR - 2
when PR - 4 is jsr @Rn and the trap lands within 4 bytes of R[n] with no
branch, store or Rn change between (soff CAP_PR, gen 0x40|k<<4|n);
meas_fast checks R[n] + 2k, PR and the jsr at run time. mon_loop_end
counts with fixed shifts and writes the shadow inline.

0.99 (0.98 on hardware: 6456 copies skipped, 129024 words rebuilt, none
cut short or failed, the level's picture right but one line near its top
wrong): the fast path's time went from 28 us a trap to 157 us, the
busiest frame 2960 us against 0.97's 2872, so nothing was saved. 0.97's
traps came back to back inside one tiny loop, the debugger's code staying
in the cache; now the game runs between them. Still trapping each frame
in Metal Slug's update (0607BB2E): 5 memcpy16 copies (13, 36, 32, 8, 16
words: 10 traps), two direct stores (0607BB38, 0607BB44) and a jsr slot
store (0607BB56, the full entry at 0607BC74) on store breakpoints, about
6 hits a frame. The arm moved into crt.S (cap_mark: mon_loop_arm stays in
mon.c, under LOOP_ARM_C, as the tests' reference); mon_loop_end writes
only changed shadow entries (cap_upd). Each trap kind timed apart
(mon_tk): copy-loop exits in crt.S (cap_done with r6 0: this frame's
ticks, not the fast path's), full entries and store breakpoint hits in
mon_main (FRC at entry and end, dropped at 0x1000 ticks or more). In the
snap: meas[88-89], slave[5-7] (spare until now), snap_t.tk (0x600 bytes
now, full). The next step follows from those numbers: likely a fast
assembly path for store breakpoint hits, and the jsr slot store learnt.

0.98 (Metal Slug ran on 0.97 but its picture broke when a level loaded,
fine with the debugger off): its VBLANK handler copies about 100 VDP2
registers from its buffer (06028590) with memcpy16 (0607BC70), a trap
each, 28 us at least: about 2.9 ms, longer than the VBLANK. Section 3's
copy-loop rebuild, built: a copy loop's place learnt (cap_t.gen 0x80 |
m, its value loaded from @Rm+) gets its exit (loop_exit, the window's
loop end the same, VDP2 stores only: mon_capx). At its first trap,
recorded as before, mon_loop_arm (C, on mon_mfstk) keeps that word's
source (R[m] - size) and address, turns channel B off and puts channel A
on the exit's instruction fetch (BBRA 0x54, PCBA 0: the trap's PC the
exit itself). There meas_fast calls mon_loop_end: R[] must say the
source and the address moved on together by whole words (at most 256,
the source in work RAM, both ends watched); then each word after the
first is read from the source into the shadow; else the skip counts as
not worked out. Channel A off, channel B on. Two traps a copy instead of
one a word. A skip still armed at a VBLANK-IN (vbi_entry), a stop or a
change of the break unit (ubc_apply, ubc_off) is cut short: channel B on
again, the loop's next pass traps as before and arms a new skip. Not
while a step uses channel A or background recording switches channel B
itself. Cut short and not worked out skips count as pauses in DEBUG.LOG
(SHADOW EXACT: NO); another interrupt's VDP2 write while a loop is
skipped is not seen. A one-word copy (its only trap at the exit) and the
last pass's trap of an unskipped copy still go to the full entry.
Tests: the PC tests (cap_loop, arm, end, cut short, refusals, the snap),
23 more mutants (361, all caught), and the SH-2 interpreter running the
built crt.S and C on memcpy16 (8 and 2 words: 2 traps, every word in the
shadow; a VBLANK in the loop: cut short, armed again; no exit known or
background recording: a trap a word), every trap back with the game's
registers, the deepest write 24 bytes below its stack pointer as before.

0.97 (Virtua Fighter 2 still stopped on 0.96, an illegal instruction
or address error at 0605706A): the UBC watched VDP2, SCU and VDP1
registers, step 1's trap count, and the capture kept only VDP2's. Every
other trap went to the full entry each time (not kept: the BIOS
dispatcher's IMS write, 873 of 1309; VDP1 336; the game's IMS change
96). VF2's VBLANK-IN and VBLANK-OUT handlers set SR to 0, and VBLANK-IN
opens the SCU mask (BIOS 06000344, 0xFFFF8080) while it waits on the
SMPC, so a handler slower than a frame takes the next VBLANK inside it:
the save state showed about 25 KB of nested dispatcher frames, down
over the game's SMPC command queue at 060F9C64. Now channel B watches
0x05F8/0x25F8 0-0x1FF only (BAMRB 0x200001FF), channel A nothing, and
watched() and meas_fast's mask (wbm_l) match. The dispatcher-skip
(section 5) stays for a game's own VDP2 trap held across an interrupt.
SH-2 interpreter (crt7, 0.97's UBC set-up): 181 traps back with every
register, deepest write 24 bytes below the trapped SP; the A/C/E checks
that expect the dispatcher's IMS traps skipped no longer apply.

0.96 (games crashed or froze from their first frames in 0.94 and 0.95,
fine with the debugger off and with step 1's 0.93): meas_fast had put
R[0..15] and GBR on the game's stack (80 bytes below its SP), against
"save only the registers it uses" in section 3, and its way to the full
entry (mf_slow through ubr_old, then mon_rec_fast in C) went deeper,
about 116 bytes; in the logs nearly every trap took that way. Games keep
data, or another CPU's or an interrupt's stack, close below their SP.
Now R[] and GBR are in mon_mfr in the debugger's memory, mon_mf_frame_end
runs on mon_mfstk, mf_slow goes straight to common with only r0 pushed,
and mf_unwind reads r1-r14 from mon_mfr. The game's stack holds only the
CPU's PC and SR, r0, and ubr_entry's own test (r3-r0): at most 24 bytes,
checked on the SH-2 interpreter (crt7: 475 + 166 traps back with every
register, deepest debugger write 24 bytes below the trapped SP; 0.95's
binary 92 there, with its C calls stubbed).

meas_fast looks each trap's PC up in mon_capt (same hash as the count).
An entry is made by cap_learn in the full entry, from the window: the
stores that can have made the trap, each worked out with the registers at
the trap (the instructions since replayed). The trap comes 2-3
instructions after its store, never between a branch and its delay slot.
The window holds:

- the straight code before the trap, back to a call or a jump; after a
  jump only from a branch's target (what follows a jump may be a literal
  pool: a word there that looks like a call, 0x0603 or 0xBxxx, ends the
  code only if a target lies between the jump and it, or PR came from
  it); a store on a word a PC-relative load reads (loads looked at from
  1056 bytes back: most likely a literal's half, yet it may have run) is
  not recorded nor planted, counted, the place never learnt; in the first
  64 instructions of a called function (PR - 4 the call) or of the game's
  VBLANK handler, from the nearer start (in the handler PR is the
  interrupted code's);
- at a called function's first instructions: the caller's call slot and
  the stores before the call (past a bt or bf: the call ran, it fell
  through);
- a short loop's store after the trap, when the trap lands at the loop's
  top (Metal Slug's copy loop).

A store that decodes to an address the UBC doesn't watch is no candidate,
also when only its address decodes (its value's register changed since).
Branches into the code: bt/bf from 256 bytes, bra/bsr from 4 KB (that
scan kept per place until the next stop, and done again before a learn
on a list kept from an earlier trap: code may have been loaded since),
and longs within 4 KB holding an address there (a jmp's literal, a jump
table). The near branches, and far bra into the 5 instructions before
the trap, are kept for each branch (each one's slot and the code before
it matter); a target reached by more far bsr is kept once (from
different places: their slots not known), by more longs once, by more
bra once (a switch's join, from where not known: counted), never one
kind for another (a bra's entry would hide a long's or a bsr's way in;
a long is never folded with a branch); further from the trap more near
branches once, a bsr's only with a bsr's (a branch back to a called
function's start, beside its callers, is walked). A candidate is straight if no
branch goes into the code between it and the trap; the caller's, if none
goes into the function's start up to the trap (nor a long holding the
start, unless the call is known to go there: a bsr, or a jsr or bsrf
whose register a load from a literal set just before; a bsr there sets
PR, so it isn't this trap's way in) nor into the caller's code from the
store to the call, and no code falls into the function's start (not
after a jump's slot, padding nops passed over, nor data: falling in
leaves PR as an earlier call set it). Where a jsr or bsrf went is taken
from that literal (the function may have changed the register since),
if no PC-relative load reads the word and it isn't a pool word after a
jump (a pool a bra jumps over to the call, its last word read as the
load): with no branch into the code between the load and the call from
outside it (a bt or bf between them, both its ways passing the load, is
none), the literal is where the call went, near the trap or not; with
one (a join: the literal may be one way's only; a long, several
branches or a bsr into it count as one), only if the literal is the
register now (GCC's hoisted loop call, the loop's top at the jsr). Else
from the register now; if that isn't near the trap, where the call went
isn't known, and when the code into the trap begins within 4
instructions (not at a call's return, nor at a bt or bf's target from
the code before it: inside a function) it may be that function's start:
a store in the call's slot or just before the call counted, the place
never learnt (another caller's slot store may make a later trap); a way
into the code from there, walked back to where the code begins (at any
distance: that may be the function's start too), looks at the call's
slot and before by its own count (a branch may make it shorter than the
memory from the start). A
loop's store is straight only if, as well, no branch goes into the loop
from the trap on to its slot, the code falling into its top has no store
but to the stack within 5 instructions, no call within 6 and no ldc to SR
in the 2 just before (back to a jump's slot; else the trap may be the
first pass's, the loop's store not run yet; not worked out with the
registers: another first pass may have others), the trap isn't within 4
instructions of a called function's start or the VBLANK handler's with
the code from there running into it (the call's slot, the caller's code,
the interrupted code may have made the first pass's trap) nor at a start
where the call went isn't known (as above), and only a copy's: its value
loaded by mov @Rm+ in the loop and still the word (long) at R[m] - size
in work RAM.

The other ways into the 5 instructions before the trap (and, at a
function's first instructions, into the caller's code before its call):
a branch with a store in its slot or just before it, soon enough before
the trap (one that may have written a watched address, worked out with
the registers at the trap; in the caller's code any store), a loop's own
branch back the same (its slot and the rest of its pass, its own store
aside), and the ways into that branch's code too (a while loop entered
at its test, a join: looked at 2 deep, any store; one from where not
known, a long, several branches or a bsr, counted; a branch back to a
called function's start, a loop's back edge, is such a join), past a
called function's start the call's slot and the caller's code before it
(PR's call), or code that may fall into the start, not the memory before
it (another caller's: never learnt), a long holding an address there (a jump from where not known;
not one holding the start of a function the call is known to go to, or
of the VBLANK handler), in the caller's code more far bsr (their slots
not known) or too many ways in to know, or a call's return (its
function's last instructions, unseen; also one a forward branch makes
short enough; a bsr's function running straight to its rts within 32
instructions is looked at, and with no store but to the stack in its
last instructions soon enough isn't counted): the trap may have come from
there, counted ([3]). Code falling into the VBLANK handler's start, or
into a called function's start (PR may be left from an earlier call):
a store there soon enough before the trap that may have written a
watched address (worked out with the registers at the trap, the code
from it to the trap replayed, straight), or a call there, counted too. A
store that may make a later trap there another way (a branch's store to
work RAM this time, another caller's slot store at a function's first 4
instructions, a bsr or a long into the code, code falling into the start
with a store): the place is never learnt.

One candidate, known (decoded, a word or long, aligned), straight, at a
set place, from a trap with a match flag, not held, no other way in a
later trap's store may come from: learnt (kind 1 word, 2 long; [2]
counts each time). meas_fast then checks the code at the trap
and the store's own code, the channel that matched, the address (watched,
aligned), the match flag and, for a copy loop's store (cap_t.gen 0x80 |
m), its value at R[m] - size; anything else goes to the full entry. Each
trap meas_fast takes at the slot's own place (recorded, or counted)
stamps the slot's frame (mon_capu): a learnt place used in the last 60
frames, or a kind 3 place counted then (its traps would all take the
full entry), keeps its slot from another place's learn at that place's
first trap in a frame ([13] counts those; that store is recorded, no
store breakpoints); the 16 places refused last are remembered with their
frame, so a second trap in the same frame (a hot place) takes the slot
whatever others were refused meanwhile, and the other place takes it
back the same way. Another place's kind 3 or kind 0 entry never takes a
learnt place's slot in use (its store breakpoints are still planted,
once a stop) but takes a kind 3 place's at once, which takes it back at
its next trap. A learnt place stays learnt while its store is in the
window at a full entry (the trap came from another store, or a check
failed): the known straight stores there are recorded; only when a
store there can't be worked out or isn't straight, or another way's
store may have made the trap, is the trap counted ([3]) and the other
stores given store breakpoints, once a stop, not at the trap itself,
whose code meas_fast checks; otherwise it's worked out again. After 255
stops the stop count (sbp_gen) wraps: what holds an
old one (the far branch lists, the places planted, kind 0's) is
forgotten. No candidate:
counted ([8]); kind 3 (meas_fast counts its traps) only if no store near
at all: one that wrote somewhere else this time may write a watched
address the next. Otherwise kind 0: the known straight candidates are
recorded at each full entry ([12]), in the order they ran, and the stores
that can take one get a store breakpoint, once a stop per place (also
when the slot is another place's); [3] counts the traps with a store not
recorded. A store breakpoint records exactly (sbp_hit), stays while it
writes the watched registers, and gives its place in the 32-entry table
to one that hasn't seen a watched write for 60 frames; with none, the new
one is refused ([10]).

Held traps (the game masked interrupts): the trap lands after the ldc to
SR (one or two instructions on), or one instruction after a return
(the BIOS's rts; ldc r1,sr). Seen there ([11]): only known candidates are
recorded (a loop's not), nothing learnt, and never kind 3 while a store
near can't be worked out. The BIOS's interrupt dispatcher raises the
level to 15 before its last write (SCU IMS, put back as it was): that
trap is held until its rte and lands at the PC the interrupt came at,
with the dispatcher's frame just below the game's stack pointer s, as
it popped it (r2 at s-20, r3 -24, the IMS copy -28, r4-r7 -32 .. -44, PR
-48, GBR -52; r2 and r3 are popped at level 15, never overwritten).
crt.S takes a trap whose frame holds the registers now (r2-r7, PR, GBR)
and the BIOS's IMS copy now (0x06000348), with channel B's match flag
alone, as the dispatcher's; also a frame an interrupt nested in the
dispatcher's last instructions overwrote in part (its own frame pushed
over the words already popped, its return address one of the
dispatcher's tail, 0x0600092A-0x0600093C, at the offset that tail
instruction's stack pointer gives): then only the words still whole
are compared. Its flags cleared, counted ([14], not a trap count), the
frame's r3 word spoilt (taken once: a later trap at that stack pointer
with those registers is a game store's; a trap cleared in an entry's
first instructions spoils it too, a dispatcher frame may lie there),
nothing recorded (IMS isn't in the shadow); only while the dispatcher's
code is the BIOS's (its 45 words from 0x060008F4 and its literals,
looked at when the debugger starts, as each stop ends and after a state
or desktop load: [15] = 1). With VBLANK-IN's entry in the BIOS's level
table at 15 (0x06000A80: the debugger sets it to 14 as it hooks the
vector, and again at each stop if the game set it back) the dispatcher runs the handler at level
15, its held traps merged into the dispatcher's: each skip is counted
in [11] too while that entry is 15 (another interrupt's skip as well:
more than needed, the frame doesn't say which). Else ([15] = 0) these
land as any trap at that PC, not seen as held: a store near
whose address can't be worked out gets a store breakpoint (out again
after 8 hits without a watched write); with none near, kind 3; a known
straight store near is recorded again (it ran before the interrupt) and
the trap's own store is lost, not counted (not seen at all, below).

Not recorded, counted in [8], [3] or [11]: a store whose trap lands past
a jump or a return but an rte (rts; mov.w r0,@(4,r1), or a setter's store just
before its rts: the trap is in the caller; Virtua Fighter 2's bra; mov.l
r1,@(16,r3), 2533 traps), code reached by a jump with no branch target
between its start and the trap (a jump table, an interrupt vector of the
game's own other than VBLANK's), and with one, a store before that
target (the code may be entered by a way not seen, a braf or jmp table's
case, a function called only from further than 4 KB; not a store in the
jump's slot, nor on a literal: never planted, the word may be data), a
store on another way into the code
just before the trap (above), a held trap, a trap at a PC the debugger
can't read (cache RAM, [3]), a byte store, a store a
step ran when the step stopped later (a step in ROM waits while the game
masks interrupts). A store breakpoint can't go in a delay slot. Not seen
at all: a jump worked out at run time (braf, jmp @Rn from a computed
register) into the code just before a trap, which can make a store look
straight that didn't run, or into the code between a call's literal
load and the call (the literal then taken as where the call went); a
function start a bt or bf from the code before it also reaches (taken
as inside that code, not as where a pointer call went); a way into a way's code from a branch
further than the targets scanned (t - 160 .. t + 32); a jmp through a
long to a called function's start while PR still holds an earlier call
to it; a game interrupt handler's store (a handler the game put in its
vector itself, not through the BIOS's dispatcher, the VBLANK handler too:
vbi_entry runs it, its own rte returns) whose trap is held until the
handler's rte (it masked interrupts) or comes after it (a store at most
two instructions before the rte, or in its slot): it lands at the
interrupted PC, often a learnt place (an interrupt that comes while
meas_fast runs is taken right after it, there), and is taken as the
stores just before there, which are recorded again (a learnt place's by
meas_fast) while the handler's write is neither recorded nor counted
(routing the game's interrupt returns through the debugger would show
them); the same for a handler run through the BIOS's dispatcher that
returns to it with the level raised to 15 (its last store's trap held
until the dispatcher's rte, taken with the dispatcher's own and skipped
with it, [14]), and with the dispatcher's code not the BIOS's ([15] =
0) for the dispatcher's own last write too, whose trap re-records the
store just before the interrupted PC after the handler's writes (one by
the handler to the same register goes back to the older value); a
dispatcher frame whose trap wasn't taken (the capture off or paused as
it returned) still below the stack pointer, and a later trap there with
r2-r7, PR, GBR and the IMS copy unchanged: skipped as the dispatcher's;
code loaded while the game runs (no stop between) that keeps the
words at a learnt place and at its store but changes the code between, or
adds a far branch into a place whose list was kept and nothing is learnt
there (the lists are scanned again at each stop and before a learn); and
writes while the capture pauses ([6]: the break unit used for something
else, from the game's start too, a desktop load waiting; a state load
counts as one, the shadow then what the state knew). So
[3] = [8] = [11] = 0 with no pause is needed before the shadow can be
called exact (DEBUG.LOG: SHADOW EXACT); the slave CPU (section 6), DMA
(section 4) and the BIOS's writes (section 7) aren't in it yet either.

The debugger's own entries: a capture trap from a game store just before
an exception the debugger takes (a breakpoint, a step) comes in that
entry's first instructions, before it raises the interrupt level: crt.S
clears it, counts it ([9]) and notes the stack pointer there (mon_self),
so only the entry whose code it came in takes it, not one nested in it
from a game interrupt (a nested entry's own trap that overwrites an outer
entry's note, more than 8 bytes away, as one entry's are at most: the
outer one is never taken now, counted, [3]); with the capture off (the
watch on) such a break is the watch's, noted, not counted; mon_main records the store from the breakpoint's
registers (what it can't is counted as at a full entry); at a store
breakpoint the stores also get store breakpoints (which may move the
store breakpoint itself in the table, or put it out: it's looked up
again). A step records the store it ran if it stopped right after it
(else counted); a step whose instruction is no store (an ldc to SR or an
rte letting a held trap in) with such a trap in its entry: counted. A
trap noted in an entry the stop came in nested in, never taken: counted
when stopping. Another entry with a capture trap's match flag set (held
while the game masked interrupts; the stop's clear drops it): counted
([11]), also when a trap came in its first instructions (crt.S cleared
that one's flags: one still set is another). With the watch on (the
capture off) the trap is the watch's break, a write just before that
exception: a WATCH: WRITE stop, also when running on past a breakpoint;
but not on the 16 bytes below the game's stack pointer, where the entry
itself wrote (PC, SR, r0, r1): the way out arms the watch (mon_arm_b)
only after its own writes there, and ubr_entry turns it off again before
it saves the registers, so at any entry (a breakpoint, a step, a step's
break in ROM, running on past a breakpoint; also with the game masking
interrupts, the entry's own pushes' break held, never cleared in its
first instructions) with the watch on those 16 bytes the watch's flag
is the entry's own: a step or a breakpoint, not a WATCH stop (a game
write there, below its own stack pointer, is lost); the watch's own
break (a user break not a step's) still stops as WATCH: WRITE. A
game interrupt taken in an entry's first instructions whose handler's
last store traps after its rte, back in them, comes with the entry's
stack pointer: taken as the entry's own (a gap). A stop nested in an
entry's first instructions puts back the breakpoints that entry came
from: it then stops as an illegal instruction at the game's PC (a gap,
rare). The reset button (NMI,
which level 15 doesn't hold) while the debugger's own code runs is held
in mon_nmi and taken at the
game's PC once that code is done; in the last instructions of meas_fast,
of the way out or of vbi_entry/vbi_exit (from their mon_nmi read on)
mon_stop finishes that code on the frame first. The
end of the reset button's frames (VBLANK-IN) inside one of the
debugger's entries is put off to the next VBLANK. The FRT TEMP byte (FRC,
OCR and FICR's two byte accesses) is kept for the game.

With the capture on, the reset button's frames reach the old ways only
through store breakpoints (sbp_hit): their other writes go to the shadow
alone, so DEBUG.LOG's list of differences compares against the game's
copy, its RAM and a guess for those.

Old states keep loading as now. A state with SHDW and a missed count of 0 is
exact for every register on this list.
