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

The game's sound is muted while it is stopped. The debugger's screen uses
12 KB of VDP2 RAM and 128 bytes of colour RAM, saved and put back when the
game runs on. Most VDP2 registers can't be read (only TVMD and RAMCTL), so
the debugger records the game's own writes to them from its start (the user
break controller's channel B traps each CPU write; not SCU DMA). At a stop
it also looks in work RAM for a copy of them (SGL games keep one). Its own
screen changes 34 registers, and only those are put back when the game runs
on: from the recorded writes, else the copy. The VDP2 view and DEBUG.LOG say
how many were recorded. While a watch is set, recording pauses. The user
break is a level-15 interrupt, the level games' VBLANK handlers run at
(where they copy their VDP2 registers), so the debugger runs the game's
VBLANK-IN handler at level 14 instead (nothing else uses 15); otherwise the
traps would wait until the handler ended. A trap at a place seen before is
handled by a short path on the game's stack (the store found there is kept),
so recording slows the game as little as it can.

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
