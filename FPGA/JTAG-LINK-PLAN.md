# JTAG link: PC access to SAROO SDRAM, and a mailbox to the debugger

Plan, 2026-12-07 (revised after a code review the same day). Nothing
here is built yet.

## Why

Every debugger or kernel test today goes: build, copy to the SD card,
move the card to the Saturn, test, move it back, read DEBUG.LOG. The
USB-Blaster on J3 now works (jtagconfig reads 020F10DD, the EP4CE6, with
the Saturn on). A JTAG path from the PC into the SAROO's SDRAM, plus a
few mailbox registers the debugger polls, gives:

- the last-stop record read by the PC and formatted as DEBUG.LOG, no
  card swap;
- a stop requested from the PC, and remote commands while stopped
  (memory and VDP register reads/writes, breakpoints, watch, step,
  resume, state save/load);
- later, a new debugger build sent by the PC and used at the next game
  start, no card swap.

What it can't do: see the VDP2 writes (they are on the B-bus; the FPGA
sits on the A-bus), or reach the SH-2s directly (they have no JTAG). The
debugger stays the one that touches the Saturn's own hardware. PC
access to SDRAM is limited to safe moments (see "SDRAM timing" below):
there is no live view of cart RAM while the game runs.

## What's there now (survey; source = quartus_build\p4a)

- EP4CE6F17C8, Quartus 25.1std Lite. 3,517 of 6,272 LEs, 4 of 30 M9K,
  1 of 2 PLLs, JTAG 0 of 1. mclk (100 MHz) setup slack +0.42 ns at slow
  85C, and the worst paths run from fsmc_addr into port B's request
  registers (memhub busb req_addr/req_wdata); the fsmc_addr to ST_AD
  path is at +0.59 ns, and one extra LUT there already failed once.
- SDRAM: memhub has two cachebus ports, A = Saturn (always first), B =
  STM32 (Saturn-safe slots only, stm_ok, or forced after 2 us). Port B's
  writes update port A's line cache. Even so, port B traffic at Sega
  timing causes Saturn read errors in bursty patterns
  (ABUS_EXP_NOTES.md: 18-27 per 3 ms), which is why SDRAM_LOCK keeps the
  STM32 off the SDRAM during a game (st_lock; port B used only while a
  Saturn command, SS_CMD, is pending).
- SDRAM byte order already equals Saturn byte order (the Saturn path
  swaps the halves of each word), so no swap is needed for the PC.
- Saturn addresses: CS0 0x22000000-0x22FFFFFF -> SDRAM 0x0000000.. as a
  rule, except: the boot mirror (ss_map[0]) maps 0x22000000-0x220FFFFF
  to bank 2; 1 MB RAM-cart mode folds 0x22400000-0x227FFFFF; the AA24
  bank bit (st_reg_ctrl[12] & A24) applies to 0x23000000-0x23FFFFFF
  only. CS1 0x24000000-0x24FEFFFF -> bank 2 (0x2000000-0x2FFFFFF), the
  SAROO's own image. Bank 3 (0x3000000-0x3FFFFFF) has no Saturn mapping.
- SAROO register block (CS2, 0x25807000; repeats every 0x8000 and every
  0x40): offsets 0x1C/0x1E and 0x28-0x3E are free. Existing write
  decodes use SS_ADDR[5:2]. Halfword reads at +2 work only through the
  0x258070xx alias, not 0x258970xx. Register reads assert no FPGA wait.
- The STM32 sets the FPGA up once at boot (IRQ enables, st_lock, ss_map,
  SDRAM type). Its FMC waits on NWAIT with no timeout.
- Host side: System Console (command-line mode) and the JTAG to Avalon
  Master Bridge IP are installed, no OpenCore limit found. Virtual JTAG
  and quartus_stp are the fallback.

## Loading a test FPGA image (stage 0)

A .sof loaded over JTAG goes to the FPGA's RAM only; a power cycle
brings back the flashed image. Nothing is ever written to the flash over
JTAG. But a .sof load restarts the FPGA under a running system: its pins
float while it configures, the SDRAM isn't refreshed (its contents are
lost), and every register is back at its power-up value (no IRQ enables,
st_lock 0, ss_map 0: the SAROO's CS1 window is off). The STM32 doesn't
notice and won't set them again.

So:
- **Link tests that need no Saturn software** (stage 1): load the .sof
  with the Saturn on, then test in bank 3. The rest of the system isn't
  used.
- **Tests with the SAROO running** (stage 2 on): power on, load the
  .sof, reset the STM32 so it sets the FPGA up again (its reset doesn't
  reconfigure the FPGA), then press the Saturn's reset. The STM32's
  reset is the unfitted S1 button (NRST) or SWD on J2 with an ST-Link.
  Stage 0 proves this sequence with the current design built as a .sof
  (no changes): the menu, a game, a save.
- **auto_update=1** is still set in saroocfg.txt (from the step 1c
  recovery): any update/SSMaster.rbf left on the card is flashed at the
  next power-on. Keep update/ empty until the flash step; set it back to
  0 when the tests end.
- **The Blaster at power-off**: if it's a clone that powers its outputs
  from USB, not from pin 4, it back-powers the FPGA's JTAG pins with the
  Saturn off. Check (pin outputs with the Saturn off) or unplug it
  before switching off. System Console has to look the cable's service
  path up again after each power-on or .sof load.

## Design

### FPGA

1. **JTAG to Avalon Master Bridge** (altera_jtag_avalon_master,
   non-experimental version), generated once with qsys-script /
   qsys-generate, master exported as plain ports. Own 50 MHz clock
   (CLK_50M), reset from pll_locked; its master_reset output unused.
2. **jtag_port.v** (new):
   - one Avalon transaction at a time into mclk (request/acknowledge
     handshake);
   - a 32-bit access as two 16-bit operations, each granted separately
     (the STM32 may go between them); byteenable to the active-low mask
     per lane, a halfword with no enables skipped; **no byte swap**;
   - a timeout (about 10 us) that ends a stuck operation, releases port
     B and sets an error bit; NRESET clears it;
   - Avalon map:
     | Avalon address | Goes to |
     |---|---|
     | 0x0000_0000-0x03FF_FFFF | SDRAM, physical byte address |
     | 0x1000_0028-0x1000_003F | mailbox, same offsets as the Saturn's |
     | 0x1000_0040.. | ID/version; status: ss_map, st_reg_ctrl[12], ss_cs0_type, st_lock, st_sd_allow, the SDRAM gate, write-protect state, sticky "refused" and "timeout" bits; JTAG counters |
   - **SDRAM gate**: SDRAM access only while st_lock is 0 (boot, menu,
     a fresh .sof: the STM32's own conditions) or while the Saturn has
     set MB_GATE (the debugger is stopped, below). Otherwise refused,
     flagged.
   - **Write protect**: writes to bank 2 (0x2000000-0x2FFFFFF: the CS1
     image and the boot mirror) refused unless an unlock bit is set.
3. **Port B** (SSMaster.v):
   - register port B's inputs (cs, start pulses, address, mask, write
     data) before the mux: one more clock on STM32 accesses, and the
     present worst path gets shorter, not longer;
   - arbitrate in mclk on the synchronised start pulses (qualified by
     fsmc_addr[24] and st_sd_allow); an STM32 request that comes while a
     JTAG operation runs is latched and replayed to cachebus when it
     ends (none lost);
   - ST_WAIT only from the STM32's own pending or active operation;
     JTAG's busy state never reaches ST_WAIT or ST_AD's path. The
     STM32's worst wait becomes about two port-B operations (up to
     2 x 2 us with b_force), not one cycle.
4. **Mailbox** (Saturn 0x25807028.., decoded with SS_ADDR[5:1]; the
   Saturn uses the 0x258070xx alias):
   | Offset | Name | Saturn | PC |
   |---|---|---|---|
   | 0x28 | MB_REQ | read; write-1-to-clear | set bits |
   | 0x2A | MB_SEQ | read | write |
   | 0x2C | MB_STAT | write (echoes MB_SEQ when done, + result) | read |
   | 0x2E | MB_GATE | write (1 = PC may use SDRAM) | read |
   | 0x30-0x3E | spare | | |
   Request bits set by the PC as the Saturn clears others survive. The
   registers reset only with NRESET, so the debugger clears MB_REQ and
   MB_GATE in mon_install, and clears MB_GATE before it resumes the game.
   SS_IRQ (the CD interrupt line) isn't used.
5. **abusmon**: JTAG operation counters beside the STM32 ones.
6. **SDC**: create_clock for altera_reserved_tck and the bridge clock;
   both asynchronous to mclk, sd_clk_pin and ST_ALE; fix the stale "+180
   degrees" comment (the PLL is at 288).

Cost: the bridge is the unknown (estimate 1,000-1,500 LEs; 2,755 free).
If it doesn't fit or breaks timing, fall back to sld_virtual_jtag with a
small register machine (a few hundred LEs) driven by quartus_stp,
slower.

### SDRAM timing (why the gate)

Saturn reads at Sega timing fail when port B traffic gets in their way.
So the PC touches SDRAM only when the Saturn can take it: at boot or the
menu (SAROO timing, as the STM32 does), or while the debugger is stopped
and has switched CS0 to the SAROO's external-wait timing (the 0x3880
form in ASR0, under which port B traffic gave 0 errors) and set MB_GATE.
On resume it clears MB_GATE, waits for the link to be idle (status), and
puts the game's ASR0 back. Mailbox polling isn't SDRAM traffic and is
always safe.

### Saturn side (debugger, mon.bin)

1. **vbi_entry** (crt.S): after the mon_frames increment, `mov.l` of the
   address and `mov.w @rN` of MB_REQ (r0/r1 only), a test, and a branch
   to a new `entry _pc_stop_entry, 14`. Not inside _mon_vbi_pop .. rte
   (exit_unwind relies on it); literal in reach of the pool. The read is
   an A-bus CS2 cycle (no FPGA wait, but it can wait behind SCU DMA).
   On the flashed FPGA (no mailbox) it reads 0: no effect.
2. **Stop type 14** in mon_stop, decided at each place type 13 is:
   in_debugger deferral, the frame into the game's VBLANK handler, the
   recorded int_pc/int_code, dl notes, rec_end, the stop reason ("PC
   STOP"; also in the stop record and the formatter). While rec_on or
   auto_slot is set or dl_beat runs, the request is left set and taken
   later.
3. **Polling limits**: vbi_entry runs only while the game's VBLANK
   vector points to it (put back at each stop). A game that sets its own
   vector, or masks VBLANK-IN for long, isn't stopped from the PC: the
   tool says "no answer in N frames: press reset". Polling in other
   entries can come later.
4. **ui()**: next to pad_read, each pass reads MB_REQ, runs the command
   from the command block, writes the result, MB_STAT (with MB_SEQ),
   then clears the request bit. It acknowledges before go, step and
   quit to desktop. Commands, first set:
   - stop info (SNAP filled again), registers (mon_frame) read/write;
   - memory read/write by Saturn address through the debugger: the
     readable()/patchable() checks, on-chip I/O (0xFFFFFE00 up) and
     write-only VDP2 registers refused for reads; a VDP2 write goes into
     the shadow (cap_set) and into vregs[] (as state.c does), else
     screen_off puts the old value back;
   - breakpoint add/remove (bp_add/bp_del factored out of ui()), watch,
     step, run;
   - state save/load with the same CD-FIFO guard as the menu (a force
     flag instead of the second press);
   - quit to desktop;
   - SDRAM gate on/off (ASR0 switch + MB_GATE).
5. **Command block** at 0x22358000-0x2235FFFF (32 KB, free while a game
   runs), read and written by the debugger through that cache-through
   address (no purge needed): header (magic, sequence, command,
   arguments, status, length) + data.

### PC tool (tools\saroo_jtag\)

- saroo-jtag.ps1 + saroo.tcl; one system-console --cli process kept open
  (Java start-up is a few seconds), Tcl sent on its stdin; timeouts and
  an abort on every wait.
- Commands: `info` (link ID, status), `stop`, `regs`, `go`, `step`,
  `bp`, `watch`, `peek/poke` and `read/write` by Saturn address (sent as
  debugger commands while stopped), `save/load <slot>`, `log`, and raw
  `rawread/rawwrite` by physical address (bank 3, or the command block
  and staging area while the gate is open; nothing else).
- Values: memory comes back in Saturn byte order; the tool reads
  big-endian u16/u32 itself (System Console's master_read_32 returns
  them byte-reversed).
- `log`: reads SNAP (0x223BF000) through a stop and formats DEBUG.LOG
  with kernel\dbg.c's formatter, refactored to take a buffer with
  RD16/RD32 accessors (native on the Saturn, byte-swapping on the PC;
  strings left as they are), jo_sprintf mapped to snprintf on the PC,
  the magic clear kept Saturn-only. The OS and the tool then share one
  formatter.
- Data that changes while the game runs (counters, the shadow) is taken
  through a stop: a 32-bit word read in two halves can tear.

## Stages, each with tests and a stop for your OK

0. **Bring-up.** The current design as a .sof; the S1/ST-Link reset
   sequence; menu, a game, a save. Card: update/ empty.
1. **Link only.** Bridge, jtag_port, port B arbitration, gate, write
   protect, ID/status, counters; no mailbox, no debugger change.
   - Sim: a new SSMaster-level testbench (FSMC ALE/CS/RD/WR/NWAIT model
     + JTAG traffic + Saturn traffic): no STM32 access lost, its data
     right, ST_WAIT bounded, timeouts recover, refusals flagged.
   - Quartus: timing at every corner, LE count recorded.
   - Hardware (.sof, Saturn on, nothing else running): 1 MB
     write/read/compare in bank 3, throughput; refused writes to bank 2
     seen in status; the gate refusing access with st_lock set.
2. **Mailbox + stop.** Mailbox, vbi_entry poll, type 14, the gate
   command; `info/stop/go/regs/log` in the tool. Uses stage 0's
   sequence.
   - PC tests for the new mon.c code (distest harness) and mutants.
   - Hardware: stop and resume from the PC many times (Metal Slug too:
     no added flicker); DEBUG.LOG over JTAG equal to the OS's; JTAG
     traffic while the debugger serves SS_CMD SDRAM work (a state
     save/load, saroo printf); RAMCART-Stress with the poll in place.
3. **Remote commands.** Memory/VDP/breakpoint/watch/step/state; PC
   tests + mutants; each command on hardware.
4. **Faster test rounds.** The PC stages a new mon.bin (header, version,
   checksum) and the kernel's dbg_install takes it at the next game
   start. Needs a reserved staging area first: none is free in the OS's
   first 4 MB beyond the command block, and the cmem pool can be
   overwritten on the desktop, so this stage starts by choosing one
   (for example a cut in the icon cache) with a kernel build on the card.
5. **Flash** the proven FPGA image through update/SSMaster.rbf, on your
   go-ahead; then auto_update back to 0.

## To settle on the way

- The STM32 reset for stage 0: fit S1 (a small tactile switch on the
  board's pads), or an ST-Link on J2. Your choice.
- Which SDRAM type the STM32's flash config sets (64 MB is the FPGA's
  default): read from status in stage 2.
- The bridge's real LE cost and the USB-Blaster's throughput: stage 1.
- Whether the Blaster back-powers the board when the Saturn is off.
- SignalTap licensing for Cyclone IV E in Lite: not needed here.

## Not changed

DOOM code; the STM32 firmware; the Saturn firmware (ssfirm.bin); the
capture's design; memhub, cacheblk and tsdram. FPGA changes: new files
(bridge, jtag_port.v), port B registering and arbitration, the mailbox
decode, abusmon counters, SDC lines.
