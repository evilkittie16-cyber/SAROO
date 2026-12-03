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
The reset button stops the game (instead of resetting). With "stop at the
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
  START   twice: quit to the desktop (a reset; the game's sound is stopped)

The game's sound isn't muted while it is stopped: the master volume shares
its SCSP register with the sound RAM's size (MEM4MB) and doesn't read back,
and putting back what was read changed the sound CPU's memory under its
program (games lost their sound, then waited for it when loading a level,
and hung). The sound CPU plays on while the game is stopped. The debugger's screen uses
12 KB of VDP2 RAM and 128 bytes of colour RAM, saved and put back when the
game runs on. TVMD isn't written back unless Z changed it (written back as
read, Metal Slug's levels flickered: it may not read back after all). Most
VDP2 registers can't be read, so
when the reset button is pressed the game runs on for 4 more frames while
the debugger records its writes to them, then stops at the start of its
VBLANK handler. The user break controller's channel B traps each CPU write
(not SCU DMA); the stores just before the trap get a breakpoint, and when
one is reached the debugger takes the exact address and value and does the
store itself. Only those are recorded then. The rest of the time it records in the
background, so a scene's setup, written once, is known too (Metal Slug sets
its screen up only in its VBLANK handler). A game whose VBLANK handler writes
many registers every frame would be slowed enough to spoil its picture: after
3 heavy handlers close together the handler isn't trapped for 64 frames
(those writes come again after the reset button anyway). A trap that came as
the game unmasked interrupts isn't trusted. At a
stop it also looks in work RAM for a copy of them (SGL games keep one).
A store that copies a value from work RAM also tells where the game keeps it,
so registers not written in those frames are read there at the stop. Its own
screen changes up to 34 registers, and only those are put back when the game
runs on: recorded, else from the game's RAM, else guessed from the copy. The
ones only there for looks (sprites, colour effects) are changed only if the
game's value is known. The VDP2 view and DEBUG.LOG say how many of each. The game's VBLANK-IN handler runs at
interrupt level 14 (the user break is level 15) so its writes can be
trapped as they happen. Quitting stops the game's CD audio and sound CPU.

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
