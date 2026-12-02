Saturn OS (phase 2)
===================
An Amiga Workbench-style OS for the Sega Saturn on a SAROO (saturn-owned-sdram
firmware, API level 2). Plan: see the "Saturn OS on the SAROO" plan doc.

mkdisk.py   PC tool: creates DISK.VHD (fixed VHD that Windows mounts, MBR,
            FAT16 with 32 KB clusters) and copies files into its root.
boot/       BOOT@200000.BIN: started from the SAROO menu's BIN list
            (/SAROO/BIN/), loads KERNEL.BIN from the disk to 0x06004000.
kernel/     the kernel (jo engine + FatFs R0.15): mounts the disk, counts
            boots in BOOTS.TXT, lists the files.

Build: boot\build.ps1; the kernel is a jo engine project (make), its
cd/0.bin is KERNEL.BIN:
  python mkdisk.py create DISK.VHD
  python mkdisk.py put DISK.VHD KERNEL.BIN <kernel>\cd\0.bin
Copy DISK.VHD to /SAROO/ and BOOT@200000.BIN to /SAROO/BIN/ on the SD card.

Auto-boot (phase 3, ssfirm with API level 2 + auto-boot): /SAROO/autoboot.txt
holding the line BOOT@200000.BIN makes power-on and every reset start the OS.
Hold START at power-on or reset for the SAROO menu; delete the file to turn
auto-boot off.
