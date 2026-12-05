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
  store breakpoints). One compare, no code reads (the code check moves to
  the stops and to the slow path: a game that loads new code over old is
  checked at each stop and the table cleared for that range).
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
  is exact. The STATE view and saroo.log show it.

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
frame 514 traps. 12.1 us a trap from the handler's first instruction to
its rte (the 3 us target missed), the worst frame 5.7 ms; the busiest
place the BIOS's interrupt code at 0600091E (SCU registers, about 12 a
frame). The time is mostly the A-bus: the handler's code is fetched again
from cart RAM after the game pushes it out of the cache, and each of the
count's 5 stores writes through to cart RAM (recording needs 1-2). The
cost is acceptable as it is, so step 2 goes ahead without the loop
rebuild of section 3 coming first.

Old states keep loading as now. A state with SHDW and a missed count of 0 is
exact for every register on this list.
