SAROO-BootTest 1.2
==================
1.2: rebuilt with jo engine's clock change fix (on some boots the picture
     rolled after the 352-pixel mode's clock switch).
1.1: the build's video mode is shown in the title; the help line fits 40
     columns.

The OS phase 1 spike: a homebrew program that lists the games on the SD
card, shows their covers and boots one, through saroo_dev.h 4 (API level 2,
saturn-owned-sdram firmware with the OS calls).

  UP/DOWN  pick a game        L/R  change category (if set up)
  A        boot it: the console resets and the SAROO boots the game as
           its menu would (save, patches, CD timing)
  B        switch to the console's own CD drive; B again switches back and
           checks that the game list and a file read work again

Everything it does is logged to /SAROO/saroo.log.
