Local changes to jo engine that the Saturn OS kernel is built with.

From kernel 0.19J on, the kernel builds with jo engine 2026.8
(Projects/SaturnOS-Kernel inside it). Kernels up to 0.19 built with 2026.1.

jo_engine_2026.8_local.diff  core.c, vdp2.c, jo/core.h, jo/conf.h
jo_engine_2026.1_local.diff  core.c, vdp2.c, vdp1_command_pipeline.c, jo/core.h
                             (against the original files, kept as *.orig in jo_engine)

1. JO_CLOCK_FIX (on by default; JO_NO_CLOCK_FIX turns it off): after the
   352-mode clock change, wait for the VDPs and write TVMD with the final
   resolution at once. Without it some boots kept a rolling picture. In
   2026.8, jo/conf.h defines it itself (in 2026.1 that line was added by
   hand, before the resolution block).

2. jo_core_set_tv_mode(width, height), opt-in, called before jo_core_init():
   the screen mode to start in, chosen at run time, including the clock
   family (320/640 or 352/704), also for a restart from the other family.
   2026.8: it sets jo's own runtime screen (__jo_screen), which the VDP1,
   VDP2 and 3D code already follow; jo_core_set_screen_resolution() can then
   change the mode inside that family while running. The VDP1 origin is the
   centre of the mode in use.
   2026.1: it sets __jo_tv_width / __jo_tv_height, the VDP2 TV mode, the VDP1
   erase area, system clipping and default windows; the VDP1 origin stays at
   the compiled centre.
   Programs that don't call it build to the same register values as before.

3. JO_NO_FS_INIT (2026.8, opt-in): jo_core_init() doesn't start jo's CD file
   system. The kernel compiles the file system module only because jo's
   audio stream sits in it; its files come from the hard disk through FatFs.

Apply from the jo_engine folder with: git apply --unsafe-paths, or by hand.
