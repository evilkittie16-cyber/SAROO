# Saturn OS: to do

## Later

- **Save states with the console's own CD drive** (games from a real disc).
  The SAROO's emulated drive is saved exactly since 0.91 (CDST, firmware
  API level 6). The real CD block's RAM can't be read, so its state would
  be rebuilt through CD block commands:
  - Save:
    - the buffered sectors (Get Sector Data, which leaves them), each
      sector's FAD, file, channel, submode and coding info (Get Sector
      Info), and each partition's count and sector size;
    - every filter and connection (the Get Filter ... / Get CD Device
      Connection commands);
    - the drive's report: position, status, repeat count.
  - Load: set the filters back, and fill the buffer by reading the same
    FAD runs from the disc again through temporary filters, so each sector
    keeps its real FAD and subheader (Put Sector Data can't set them). Then
    set the game's own filters, restart audio at the saved position, and
    Change Directory again for the CD block file system.
  - Can't be restored exactly: the end of a Play range, a read or play in
    progress, the sector length setting (inferred from the sectors), HIRQ
    bits (the Saturn can only clear them), the rest of the SH-1's state.
    Needs the same disc in the drive; copy-protection status survives
    only without a reset or a disc swap.
  - Write a design first (as CD-STATE-DESIGN.md).
