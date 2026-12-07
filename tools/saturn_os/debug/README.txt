Saturn OS game debugger
=======================

A small program the OS leaves in cart RAM (CS0 0x22360000) when it boots a
game with the debugger on (Settings, DEBUG tab, or the DEBUG menu). It needs
the SAROO firmware with API level 5: just before the game starts, the firmware
finds the debugger's header and calls it, and the debugger takes the game's
exception vectors (reset button NMI, user break, illegal instruction,
address errors). The header is cleared then, so only that one game gets it.

In a game
---------
The reset button stops the game (instead of resetting). Its NMI also halts
the CPU's DMA (DMAOR NMIF); the debugger clears that at once, so a transfer
under way goes on (Virtua Fighter 2 hung waiting for one in the frames run
after the button, and every stop showed that wait instead of the game). With "stop at the
game's start" on, it also stops at the game's first instruction. A crash
(illegal instruction, address error) stops in the debugger too.

  A       run on
  B       step one instruction
  C       CODE view: breakpoint on/off at the cursor (up to 8, RAM only)
          MEMORY view: watch writes to the 8 bytes at the cursor
  X       go to an address (left/right: digit, up/down: value)
  Y       CODE: back to the PC; MEMORY: the stack (R15)
  L, R    CODE / MEMORY view
  Z       force the picture on (320 or 352 x 224) if the screen stays black
  START   twice: return to the desktop, straight from the game, without
          a console reset. As it booted the game the OS left its kernel,
          the BIOS's RAM and its interrupt set-up in cart RAM (CS0
          0x22010000-0x22084050); the debugger stops the game (slave
          CPU, sound CPU, CD audio and transfers, DMA, SCU DSP), puts
          those back and starts the kernel, whose clock change resets
          the VDPs, the SCU and the slave CPU. The OS reopens its
          desktop as it was (DESKTOP.CFG). An older OS without that
          copy: a reset, as before. Without the debugger the reset
          button resets, and the desktop comes back the same way.

The game's sound isn't muted while it is stopped: the master volume shares
its SCSP register with the sound RAM's size (MEM4MB) and doesn't read back,
and putting back what was read changed the sound CPU's memory under its
program (games lost their sound, then waited for it when loading a level,
and hung). The sound CPU plays on while the game is stopped. The screen shows in the
game's own mode: in 640/704-dot modes and double-density interlace (Virtua
Fighter 2) its layer is zoomed 2x to fit. The debugger's screen uses
12 KB of VDP2 RAM and 128 bytes of colour RAM, saved and put back when the
game runs on. TVMD isn't written back unless Z changed it (written back as
read, Metal Slug's levels flickered: it may not read back after all). Most
VDP2 registers can't be read, so
when the reset button is pressed the game runs on for 4 more frames while
the debugger records its writes to them, then stops at the start of its
VBLANK handler. The user break controller's channel B traps each CPU write
(not SCU DMA); the stores just before the trap get a breakpoint, and when
one is reached the debugger takes the exact address and value and does the
store itself. Only those are recorded. (It used to record in the background
too, the whole time the game ran, but each trap costs time and Metal Slug's
main loop missed frames: every other frame came out stretched, flickering,
before any stop. It's off; rec_bg in mon.c turns it on.) A trap that came as
the game unmasked interrupts isn't trusted. At a
stop it also looks in work RAM for a copy of them (SGL games keep one).
A store that copies a value from work RAM also tells where the game keeps it,
so registers not written in those frames are read there at the stop. Its own
screen changes up to 34 registers, and only those are put back when the game
runs on: recorded, else from the game's RAM, else guessed from the copy. The
ones only there for looks (sprites, colour effects) are changed only if the
game's value is known. The sprites are hidden through VDP1 instead (its RAM
reads back): the first command of its table gets the END bit while the
debugger is up, so a game whose VDP1 draws every frame by itself shows none.
A game that swaps VDP1's two frame buffers itself (Metal Slug) gets them
swapped: the one being drawn is saved in cart RAM (0x22370000, 256 KB),
cleared and shown, and swapped back and put back when the game runs on.
(0.48 set their priorities, guessed: Metal Slug's never came back.) The VDP2 view and DEBUG.LOG say how many of each. The game's VBLANK-IN handler runs at
interrupt level 14 (the user break is level 15) so its writes can be
trapped as they happen. Quitting stops the game's CD audio and sound CPU.

Save states
-----------
The STATE view (L/R) has 4 slots: C saves the stopped game to
/STATE/<game>.S1-S4 on the SD card (make the STATE folder once: the SAROO
creates files, not folders). About 4.2 MB, 5 seconds: both work RAMs, VDP1
RAM and its frame buffers, VDP2 RAM, colour RAM and its registers as far as
they're known, the SCU, SCSP and sound RAM, the sound CPU's registers (its interrupt
vectors point at a small routine at the end of sound RAM for a moment, and
its driver's next timer interrupt goes there; it waits there while the
state is written, then the interrupt is handled as usual. The interrupt
levels, SCILV, are write-only: 0.52-0.64 changed them to catch it and wrote
back the 0s they read, which switched off Virtua Fighter 2's timer
interrupts: no sound, matches never loaded. Now only a driver with no
interrupt on is caught that way. The SCSP's DSP program is paused meanwhile:
Virtua Fighter 2's DSP ring buffer is at the end of sound RAM and wrote over
the routine),the SMPC, the CD block's registers, the backup RAM,
the RAM cart if the SAROO gives the game one (its ID read at 0x24FFFFFF: 1 MB
as two 512 KB banks, or 4 MB; loaded back only if the game has the same
cart then. Metal Slug uses the 1 MB one: loaded from the desktop without it,
over a fresh boot, it froze the whole console a frame later; its loads in
the game had the cart as it was), the CD block's buffer (since 0.89: the
sectors a game read ahead and keeps there, copied out with Get Sector Data,
which leaves them, and put back at a load with Put Sector Data after every
partition is emptied; their FAD and subheader can't be. Metal Slug reads a
stage's next graphics there, 192 sectors before the helicopter, plays its
music and takes them when the helicopter comes: after a load without them
it waited for good; 0.90 read the data port 16 bits at a time and got half
of it, 0.91 reads and writes 32), and since 0.91, on SAROO firmware with
API level 6 (ssfirm.bin and mcuapp.bin from the same build), the whole CD
drive instead: the SAROO's MCU writes it into the state file itself (CDST,
the last section) and puts it back at a load: the buffer with every
sector's FAD and subheader, filters, partitions, sector lengths, the play
range and repeat count, the CD block file system, HIRQ (see
CD-STATE-DESIGN.md; saroo.log's note says CD STATE and its bytes or error),
and the master CPU with its on-chip registers. Not the slave CPU (it keeps
running), nor the registers that can't be read back. The file layout is
described at the top of state.c. Refused while the game has CD data waiting
in the FIFO (a file call would drop it): the word count is shown and
a second C ends that transfer (End Data Transfer, as the game would: the
SAROO's file calls refuse to run with one open) and saves (Virtua Fighter 2 keeps some there in a fight;
a game's own End Data Transfer drops what's left too). Loading says so
on its first Y.

The SAROO's file calls fail now and then (a load once stopped half way:
"READ ERROR: STATE MIXED"), so each read and write is tried 3 times; the
parts of a save are written at their offsets, so a retried one can't land
twice. Each save and load also leaves a line in /SAROO/saroo.log (the
result, the retries, the slave's job), which survives switching off.

Loading from the desktop: select the game in the Games drawer, then DEBUG,
LOAD STATE... lists its slots; a slot boots the game with the debugger (on
for that boot even if it's off) and the slot in the header's flags (bits
8-11, slot + 1). The game first sets itself up (its CD drive, its screen):
vbi_entry counts 300 of its VBLANKs (about 5 seconds), as it counts the
frames after the reset button, then the debugger stops it, shows LOADING
SLOT n FROM THE DESKTOP, loads the slot and runs on (an error stays on the
STATE view). A game that sets its own VBLANK vector instead of the BIOS's
would lose the count: channel B watches that vector until the load and the
debugger hooks it again. The reset button before the load cancels it.
After the 300 it waits (up to 30 seconds more) for a quiet CD drive: its
periodic report says pause, standby or an audio track playing, nothing in
the FIFO. Metal Slug at 300 was still reading the disc (10 sectors in the
CD block's buffers), and its level loaded over that froze the console a
frame later, the reset button too. The buffers are emptied (Reset Selector)
before the load. For a while after a desktop load saroo.log gets notes
(where the game was at 1, 30 and 300 VBLANKs, the reset button, crashes,
the first 16 places the CD block is accessed from, the CD block's state).
0.85 noted the CD block's accesses as they came, for good, and Metal
Slug froze minutes after the load, the reset button too (0.86, with the
watch ended at 300 VBLANKs: the reset button worked; the game sat in its
CD library asking for sectors that never came). Since 0.87 the watch
stays on for writes only and never writes the card: each command (CR1-CR4,
decoded from the store) is kept in the save scratch area (0x223BE000, the
last 128), or, when the trap was held while the game masked interrupts
(Metal Slug's CD library does), the drive's answer read then. They go to
saroo.log with the reset button's note (or a crash's). Since 0.92 the
watch is only on when the load didn't bring the whole CD drive back (no
CDST: firmware below API level 6, or a state saved before 0.91). Each
command is a trap through the debugger's full entry, run from cart RAM;
in 0.91 Metal Slug sent about 20 a frame while its helicopter's sprites
came from the CD block's buffer, and the game crawled until they were in.

Trap cost (0.77, a measurement): the plan is to record every write to the
registers that can't be read back (VDP2, VDP1, the SCU) from the game's
start, and put them all back at a load, instead of guessing from the game's
RAM. First, what would trapping them all cost? From the game's start
channel B traps every CPU write to the VDP2 and SCU registers (one mask),
channel A to VDP1's; each trap is only counted (by block, by frame, by
place) and timed with the FRT, then the game goes on. Paused while the
break unit has another use (a watch, a step in ROM, a load from the desktop
waiting; before 0.95 the frames after the reset button too). DEBUG.LOG's TRAP COST part:
frames, traps by block, per frame (average, most, how many frames by
count), the time, and the 32 busiest places. MEAS in mon.c turns it on;
off since 0.89 (measured, and the space went to the CD buffer in states).
0.93 (full capture, step 1, see CAPTURE-DESIGN.md): on again, every trap
taken by meas_fast in crt.S, in assembly on the game's stack, without the
full entry and without skipping copy loops; DEBUG.LOG gives the time a trap
from its first FRC read to the second (a lower bound: the register saves
and restores around them aren't in it). VDP2 and the SCU are both channel B
there, so they show as "block not known". The frame buffer save area
moved from 0x22370000 to 0x22C00000, so the debugger can grow past 64 KB
(up to the state buffer at 0x223B0000).
0.94 (step 2): every VDP2 register write goes into a shadow, which a stop
puts back over the old ways; meas_fast records the writes at the places it
has learnt, the rest go through the full entry (cap_learn) and store
breakpoints. DEBUG.LOG's CAPTURE part, and where the shadow and the old
ways differ. 0.95 fixes its bugs: a capture trap in the debugger's own
entry (a step or breakpoint just after a register store) planted a store
breakpoint in the debugger (a hang), and with the watch on its write was
no WATCH stop (lost when running on past a breakpoint); store breakpoints
ran at the game's interrupt level (now 15, as every stop), went into
literal pools, were put back over newly loaded code, and stayed for good;
a place was learnt
from a store the trap can't have come from (a branch, a call, a return in
between, a colour RAM store, the second of two stores close together, a
bra from further than 256 bytes into the code, a copy loop's first pass
falling in or called, another way in just before the trap: a branch with
a store before it, a loop's own branch back with a store in its slot, a
join into such a way's code (a while loop entered at its test), a
forward branch in a called function (past its start the call's slot), a
branch back to its start (a loop), a jump through a literal, another
caller, a call whose register the function changed or whose literal was
one way's of two into the call (or a pool word a bra jumps over), a
call's return; a far bra hiding a jump through a literal or a bsr to the
same place; a far branch loaded since the place was scanned), or from a
held trap; the BIOS interrupt dispatcher's last write (SCU IMS, its trap
held to the interrupted PC) recorded the store before that PC again, over
a newer value the game's handler wrote (now told by the dispatcher's
frame below the stack pointer and skipped, also when an interrupt nested
in the dispatcher's last instructions overwrote part of it; with
VBLANK-IN's level set back to 15 the handler's own traps merge into
that one and are counted); a literal pool's last word read as a jump
dropped the next function's first store; a far literal call whose
register the function changed was taken as not known (counted, never
learnt) even with no join between the load and the call; one stray trap made a learnt place
count-only for good, and places sharing a slot threw each other out (now
a learnt place in use keeps it from another's count-only or store
breakpoint entry, and it or a count-only one from another's learn at its
first trap in a frame, not its second, whatever others were refused
meanwhile); two writes to one register near a trap kept the older;
capture stayed off for the session after a desktop load without CDST,
and its being off from the game's start while a desktop load waited was
no pause; the reset button's frames weren't in the shadow; a VDP2 write by a
stepped instruction was undone on run; the reset button during a trap
stopped as USER BREAK, or while the debugger's own code ran was lost or
held until the next trap; the timing changed the FRT's TEMP byte under
the game; a watch on the 16 bytes below the game's stack pointer stopped
at once on the debugger's own writes there (a step in ROM said WATCH:
WRITE, as any step or breakpoint did with the game masking interrupts);
a capture trap in the debugger's own entry was counted with the capture
off; learnt places stayed over a state load; after 255 stops old store
breakpoint marks matched again.
0.96: games crashed (an address error) or froze from their first frames
with the debugger on in 0.94 and 0.95. meas_fast kept the game's
registers on the game's own stack (80 bytes below its stack pointer, and
its way to the full entry, which nearly every trap took, called
mon_rec_fast in C on it: about 116), where a game's data or a slave or
interrupt stack can sit. They are kept in the debugger's memory now
(mon_mfr), its call at the frame's end runs on its own stack (mon_mfstk),
and a trap meas_fast can't record goes straight to the full entry: at
most 24 bytes below the game's stack pointer, the same as 0.93.
0.97: the capture watches VDP2's registers only, no longer the SCU's
(channel B) or VDP1's (channel A). Those writes aren't kept, yet each
trap went to the full entry (the BIOS dispatcher's IMS write at every
interrupt, Virtua Fighter 2's VDP1 and IMS writes: 1214 of 1309 traps).
Virtua Fighter 2's VBLANK handlers let interrupts in (SR 0, the SCU
mask opened while they wait on the SMPC), so with them slower than a
frame each VBLANK nested in the last, about 25 KB deep, until the stack
ran over the game's SMPC command queue (060F9C64): an illegal
instruction or address error at 0605706A. DEBUG.LOG's TRAP COST part
counts VDP2's writes only.
0.98: copy loops into VDP2's registers are skipped. Metal Slug's VBLANK
handler copies about 100 registers from its buffer every frame, a trap a
word (at least 28 us each), which outlasted the VBLANK: its picture broke
when a level loaded. At the first word's trap of a copy loop the capture
has learnt, channel B goes off and channel A breaks at the loop's exit;
there the words copied meanwhile are read from the loop's source into the
shadow, and channel B comes on again: two traps a copy. A skip a VBLANK,
a stop or a change of the break unit cuts short, or whose registers don't
add up at the exit, counts as a pause (SHADOW EXACT: NO). DEBUG.LOG's
capture part has a COPY LOOPS SKIPPED line. Not seen: another interrupt's
VDP2 write while a loop is skipped.
0.99: the skip saved Metal Slug no time on hardware: its traps, no longer
back to back in one loop, found the debugger's code cold in the cache,
157 us each (28 in 0.97), and one line near the top of its picture still
broke. The skip's arm is done in crt.S now, not a C call; at the exit
only the shadow's registers whose value changed are written (cart RAM
writes are slow). DEBUG.LOG times each kind of trap apart: the fast path,
copy-loop exits, full entries and store breakpoint hits (the last two in
mon_main only), to show where a frame's time goes.
1.00: 0.99's numbers on Metal Slug: store breakpoint hits took at least
1.27 ms each, about 8.6 a frame; copy-loop exits 241 us each, about 5 a
frame; one full entry a frame (701 us), for a call's delay-slot store.
Store breakpoint hits now take a short way in crt.S (ginst_entry) and a
small C function (mon_sbp_fast) that does the store from a decode cached
at the first hit, without mon_main. It is not used while a watch, a step,
a recording, a stop request or the debugger's own note is in the way,
for a store near the stack pointer, nor for anything it can't decode.
A store in a jsr's delay slot whose trap lands in the called function's
first instructions is now learnt (at PR - 2) and taken on the fast path.
Copy-loop exits do less work per word. DEBUG.LOG has a STORE BREAKPOINT
HITS ON THE FAST WAY line.
Silently lost before, counted now: a store falling into the VBLANK
handler or into a called function (PR left from an earlier call), a
store on a word a PC-relative load reads, a caller's store before a bt
before its call (now recorded), too many ways into a caller's code, a
held trap at a stop (also with a trap in that entry's first
instructions), a trap in an entry a stop came in nested in, or one a
nested entry's own trap overwrote, a step's ldc or rte letting a held
trap in, a store before the first branch target past a jump (a braf or
jmp table's case, a function called only from further than 4 KB), a
second far bra into the same code.
What is still not recorded (a store in a delay slot past its branch but
an rte's, one on another way into the code just before the trap, a held
trap, a byte store) is counted, and DEBUG.LOG says SHADOW EXACT only with
none of it and no pause (a state load counts as one). Not seen at all: a
jump worked out at run time into the code just before a trap, or between
a call's literal load and the call, and a game
interrupt handler's store just before or in its rte's slot, or held until
its rte (its trap lands at the interrupted PC and is taken as the stores
just before there: those recorded again, the handler's write lost and
not counted), the same for a handler the BIOS's dispatcher runs that
returns with the level raised to 15, and for the dispatcher's own last
write when its code isn't the BIOS's (DEBUG.LOG says), and a game store
skipped as the dispatcher's under a frame of its left from while the
capture was off or paused: see CAPTURE-DESIGN.md, step 2 as built.
Metal Slug (0.78) copies its VDP2 register buffer into the registers every
frame in its VBLANK handler, about 96 words in one loop: a trap each, about
25 us, and its VDP1 frame buffer change after them came too late (a broken
line, leftovers of the last frame). So a trap in a short loop (a backward
bt/bf, no other branch, a store to the watched registers) turns channel B
off and channel A traps after the loop's exit instruction, where channel B
comes on again: two traps a copy. A second trap with no match flag (it came
after the last one cleared them) is counted, not a stop. The time is summed
in clock/8 ticks whatever the game sets the FRT to.

A game hung with interrupts masked never reaches the VBLANK the reset
button's recording waits for: press reset again and it stops at once.

Y twice loads the slot into the stopped game (same game only, checked by
name), about 2 seconds; A then runs it. The slave and sound CPUs are
switched off, the RAMs, VDP1/VDP2 RAM, colour RAM, sound RAM and the SCSP registers that read back written (the
32 slots without key-on, the DSP program; not the write-only common ones,
which read 0: writing those back silenced Metal Slug's sound effects), the sound CPU started at a small routine at the end of
sound RAM that loads its registers and returns where it was caught, the
master's interrupt set-up, FRT and DMA controller (channels not
started, DMAOR's NMI flag cleared: Virtua Fighter 2 froze waiting for a
transfer the NMI had halted) put back and its registers replaced. The
VDP2 registers the state knows are written when the game runs on (TVMD only
if the state's mode is another). Those it has only from the game's own copy
in RAM are written too if that copy agrees with every register the state
knows for sure (at least two): Virtua Fighter 2's does, and its fight loaded
over its menu froze with the menu's VRAM cycle patterns (its CPU DMA into
VRAM stuck); Metal Slug's copy differs from its recorded registers, and
loading it turned the picture black. The debugger's vectors are put back over
the loaded RAM (a state from another debugger build still loads). Not put
back: the backup RAM (the game's saves stay), the SMPC, the CD block (the
drive isn't where it was: a game reading the disc may need a moment or
fail; with CDST it is, play included), the SCU DSP. Without CDST, CD audio is: if the state's drive report says it
was playing an audio track, it's played again from there to the end of
that track, repeating (the game's own end and repeat count aren't known);
if not, audio playing now is paused. With SEGA's sound driver (found by
its code) its CD audio level is put in the SCSP too: it writes it only
when it changes, so loaded over Metal Slug's menu (level 0) the music
was silent. The slave CPU is switched off and restarted from the
game's slave entry in the loaded RAM (left running, Virtua Fighter 2's
slave went on with the old code in its cache and wrecked memory). Restarted,
it waits in its idle loop for a job, so a job the game gave it once that
never ends is given again: found by the game's own hand-over (the slave's
mailbox, a fixed function, the 0x21000000 signal) and a return address into
it on the slave's stack (looked at before the restart, which writes over
it). It isn't handed over through the mailbox: after some loads the slave
sat in its idle loop and never saw the game's signal (0x21000000). The
slave's entry points at a small routine in cart RAM while it starts, which
puts the game's entry back and jumps into the job; if it hasn't run, the
slave is switched off and on again (twice at most; pad reads are ended
before each SMPC command). DEBUG.LOG tells what the last load did. Virtua Fighter 2 starts the slave's command-list
loop at boot and waits each frame for it; without it a loaded state froze.

Breakpoints are an invalid instruction written over the game's code while it
runs. A step puts them on the next instruction(s); code in the BIOS ROM is
stepped with the CPU's user break controller instead, which waits while the
game masks interrupts. Only the master CPU is stopped.

The last stop is kept at 0x223BF000; the OS writes it to DEBUG.LOG at its
next start (DEBUG menu, LAST STOP...).

Build
-----
build.ps1 (jo engine's sh-elf GCC) makes mon.bin and ../kernel/dbgmon.h,
which the kernel embeds. Build it before the kernel when it changes.
