# CD drive state in save states: firmware design

Status: built 2026-12-05 (debugger 0.91, Saturn OS 0.91), not yet tested
on hardware. Written the same day after debugger 0.90.

## As built

- **MCU:** `Firm_MCU/Saturn/cdstate.c`, SSCMD_CDSAVE 0x0060 / SSCMD_CDLOAD
  0x0061 in `ss_cmd_handle`. ITCM was full: the unused menu GIF decoder
  (`tinygif.c`) is compiled out, and cdstate.c is built for size
  (`minsize`). About 200 bytes of the 64 KB are left.
- **The record differs from the layout below:** the `cdb` fields are saved
  as whole byte ranges of the struct (less code), so a record only loads
  on firmware with the same `CDBLOCK` layout. Its size is in the header and
  checked (-2 otherwise), with the disc's TOC checksum.
- **Save pauses the drive** (as LOADDISC does), so the snapshot falls
  between two sectors, then resumes it as it was.
- **Not restored by the MCU:** HMSK (only the Saturn writes it) and the
  report registers (the MCU can't read SSCR1-4 back: it reads the Saturn's
  CR1-4 there). The report is made again from the restored drive
  (`set_report`). HIRQ is read back and restored.
- **Saturn firmware:** `cd_state_save` / `cd_state_load` in res_util.c,
  table slots 0x02000F30 / 0x02000F38, API level 6.
- **Debugger 0.91:** CDST on level 6, CDBF on level 5 (now 32-bit data
  port reads and writes). The save still sends End Data Transfer first:
  the SAROO's file calls refuse while a transfer is open.

## Why

The SAROO's CD drive is emulated by the STM32 (MCU) firmware. Its whole
state is one struct, `cdb` (`Firm_MCU/Saturn/cdc.h`), plus the 200 sector
buffers at MCU address 0x2400A000 (2352 bytes each, raw). The Saturn
can only see that state through the CD block's commands. Those were made
for games to use the drive, not to capture and restore it.

Metal Slug shows the gap. Before the helicopter it holds 192 of the 200
sectors in partition 0: the helicopter's graphics, read ahead. It plays
its music and takes the sectors when the helicopter comes. A save state
without them freezes there, after both kinds of load (in the game and
from the desktop).

The debugger's own copy (0.89, 0.90) goes through the CD commands and
the data port:

- Put Sector Data can't set a sector's FAD, file/channel number,
  submode or coding information. A game that checks them with Get Sector
  Info would still go wrong.
- Settings the game wrote can't be read back:
  - the get/put sector length (Set Sector Length);
  - the end and repeat count of a Play;
  - the CD block file system's current directory (Change Directory,
    Read Directory);
  - an open transfer.
  The debugger guesses some of these (the music: "to the end of the
  track, repeating") and can't restore others.
- About 400 KB goes through the FIFO a word at a time. The FIFO is
  shared with the SD card file calls, so the order of steps is delicate
  (0.89 and 0.90 each got it wrong once). It must also be read 32 bits
  at a time: 0.90 read 16-bit words and got half the data.

The MCU has all of this in its own memory. So the fix is two firmware
calls: the MCU writes its CD state into the state file itself, and reads
it back. That's how emulators do save states: each part saves its own
state.

## Scope

- **In:** the emulated CD drive. That is its buffer (the sectors and what
  each one is), filters and partitions, connections, sector lengths, the
  drive's position and play range, the periodic report and HIRQ, and the
  CD block file system's state.
- **Out:** everything else stays in the debugger: work RAMs, VDP1/VDP2,
  SCU, SCSP/sound RAM, SMPC, RAM cart, master CPU. MPEG isn't emulated, so
  there's nothing to save for it.
- **Normal play doesn't change.** These calls run only when the debugger
  asks, with the game stopped. "The firmware just boots the OS" still
  holds, apart from this one service.

## Interface

### MCU commands (Firm_MCU)

Two new SS commands, next to SSCMD_FILERD/FILEWR. The request goes
through the FIFO as FILERD's does (`blk_recv_req`), and the answer is a
block stream end (`blk_end(retv, aux)`).

| Command | Number | Request payload (big-endian) | Answer |
|---|---|---|---|
| SSCMD_CDSAVE | 0x0060 | offset, max size, flags, file name | retv 0 / -error, aux = bytes written |
| SSCMD_CDLOAD | 0x0061 | offset, size, flags, file name | retv 0 / -error, aux = bytes read |

The MCU opens the file and writes or reads the record at that offset
itself (FatFs, as `blk_file_write` does). No record data goes through
the FIFO.

### Saturn firmware calls (Firm_Saturn, res_util.c)

```c
int cd_state_save(char *name, int offset);            /* bytes written, or < 0 */
int cd_state_load(char *name, int offset, int size);  /* 0, or < 0 */
```

- Built like `read_file`: `blk_req` / `blk_send` / `blk_wait_turn` /
  `blk_recv`.
- Function table slots: none are free. Every long from 0x02000F04 to
  0x02000F3C is used, and 0x02000F40 holds 'SR05'. Two options:
  - Reuse 0x02000F30 (the menu's `bios_cd_cmd`) and 0x02000F38 (its
    `sci_init`, Firm_Saturn/main.c:1059-1061). That's how 0x02000F24 and
    0x02000F34 were taken over at levels 3 and 4: the menu's functions
    there are dead once a program runs. First check that nothing running
    under a game calls either of them.
  - Or add a second table after 0x02000F40, with its own magic. First
    check what uses that RAM.
- API level 6 at 0x02000F18. The debugger uses the calls only when the
  level is 6 or more. Otherwise it falls back to its own copy (see
  "Before the firmware").

## The record

One versioned blob. Pointers are saved as indices.

```
'CDST', version 1, total bytes
disc: the loaded image's index and path hash, the track count, a TOC checksum
drive: status, fad, options, repcnt, ctrladdr, track, index, iflag,
       play_type, play_fad_start, play_fad_end, max_repeat, old_fad,
       play_wait, play track (number, not the pointer), scan_dir
report: SSCR1-SSCR4 (the last report), HIRQ, HMSK
lengths: sector_size, put_sector_size, actsize
selectors: cddev_filter, last_buffer,
           filter[24] (every field), part[24] {size, numblocks}
file system: cdir_lba, cdir_size, dir_filter, cdir_drend, rdir_state,
             cdir_pfid, cdir_pfnum, root_lba, root_size, fi[256]
auth: saturn_auth, mpeg_auth
subcode: subrw_wp, subrw_rp, has_subrw
blocks in use: block_free, then for each partition in order, for each
               block: size, fad, cn, fn, sm, ci, 2352 bytes of data
```

The largest record is about 200 × 2364 + 5 KB, roughly 480 KB.

## What the MCU does

### Save (SSCMD_CDSAVE)

1. **Pause the disk task,** as SSCMD_LOADDISC does (`pause_request`,
   `wait_pause_ok`), but remember whether it was playing and where.
2. **Transfers:** if one is open with data still in the FIFO, refuse
   with -1. The debugger already refuses to save then. If one is open
   but fully read, save it as closed, so the restored drive has no
   transfer open.
3. **Write the record** to the file at the offset. Each partition's
   blocks are saved in list order, with their data and per-sector
   information.
4. **Resume the disk task** as it was, so the game carries on unchanged
   after the save.

### Load (SSCMD_CDLOAD)

1. **Check the record:** read and check its header and disc identity.
   On a different disc, refuse without changing anything (-2).
2. **Pause the disk task.** End any transfer and reset the FIFO.
3. **Clear the buffer:** free all blocks and reset every partition.
4. **Rebuild the buffer:** for each saved block, `alloc_block`, copy its
   data and information, and link it into its partition. Set
   `block_free`.
5. **Restore the settings:** filters, connections, lengths, file system
   state and drive fields.
6. **Restore the report and interrupt flags:** SSCR1-SSCR4 and HMSK.
   For HIRQ, set the saved bits and clear the rest. Check how the FPGA
   registers do this: HIRQ vs HIRQ_CLR.
7. **Restart play:** if the saved drive was playing, set `play_type`,
   the FAD range, repeat count and track as saved, and wake the disk
   task. This replaces the debugger's guessed music restart. Otherwise
   leave it paused, or in standby as saved.

## Debugger changes

- **Save:** write the debugger's sections as now, then call
  `cd_state_save(name, end of file)`. Add a CDST section with the size
  it returns, and rewrite the header at offset 0. CDST is the last
  section, so nothing else moves.
- **Load:** after the debugger's last file read, call
  `cd_state_load(name, offset, size)`. That replaces three things: the
  Reset Selector, `st_cdbuf_put`, and `st_cd` (the music restart). The
  desktop load's wait for a quiet drive stays.
- **Notes:** the save and load notes in saroo.log give the CDST result:
  bytes, and the error if any.
- **Old states:** a state without CDST loads as today. The 0.90 CDBF
  section is used on API level 5 firmware, after the 32-bit read fix.

## Edge cases

- **Saved while the drive seeks or is busy:** save the target and
  restore it as a seek to the same place, then the same play.
- **CD block file reads in progress** (Read File, PLAYTYPE_FILE):
  `play_type` and the file range are in the record, so the read
  continues after a load.
- **Repeat counts:** `repcnt` is saved, so a track that was going to
  stop after N repeats still stops.
- **Time:** about 480 KB to or from the SD card, well under a second.
- **Space:** the debugger gains the CDST calls and loses the
  CDBF/put code, so it gets smaller.

## Testing

1. **Metal Slug:** save before the helicopter, load in the game and from
   the desktop, and play through the helicopter. The music should match
   the save.
2. **Virtua Fighter 2:** save in a fight and at the menu, and load
   across them. Nothing should change, as VF2 doesn't keep sectors
   buffered.
3. **Round trip:** save, load at once, save again. The two CDST records
   should be identical, apart from the FAD having moved on. A PC tool
   can compare them (stage 4).
4. **A game using the CD block file system:** Read File / Change
   Directory, if one is found.

## Work, in order

1. **MCU:** a new `cdstate.c` (save and load as above), the two commands
   in `ss_cmd_handle`, and a version constant. Build mcuapp.bin.
2. **Saturn firmware:** `cd_state_save` / `cd_state_load` in res_util.c,
   the table slots, API level 6. Build ssfirm.bin.
3. **`saroo_dev.h`:** the two calls and the level check, for any
   program.
4. **Debugger:** as above.
5. **Flash and test.** Flash mcuapp.bin and ssfirm.bin together; both
   are needed for level 6.

## Before the firmware

0.91 can make the debugger's own copy work: read the data port 32 bits
at a time, and write it that way too. That probably gets Metal Slug past
the helicopter, unless it checks sector information. It's also the
fallback for level 5 firmware.
