Local changes to jo engine 2026.1 that the Saturn OS kernel is built with.

jo_engine_2026.1_local.diff  core.c, vdp2.c, vdp1_command_pipeline.c, jo/core.h
                             against the original files (kept as *.orig in jo_engine)

1. JO_CLOCK_FIX (on by default; JO_NO_CLOCK_FIX turns it off): after the
   352-mode clock change, wait for the VDPs and write TVMD with the final
   resolution at once. Without it some boots kept a rolling picture.
   jo/conf.h has, before the resolution block:

       #if !defined(JO_NO_CLOCK_FIX) && !defined(JO_CLOCK_FIX)
       # define JO_CLOCK_FIX
       #endif

2. jo_core_set_tv_mode(width, height), opt-in, called before jo_core_init():
   320 or 352 x 224 or 240 in a program built for 352 x 224 (or 320 x 224).
   Picks the pixel clock (also the 320 one, for a restart from a 352 mode),
   the VDP2 TV mode, the VDP1 erase area, system clipping and default windows
   (__jo_tv_width, __jo_tv_height). The VDP1 local origin stays at the
   compiled centre (JO_TV_WIDTH_2, JO_TV_HEIGHT_2). Programs that don't call
   it build to the same register values as before.

Apply from the jo_engine folder with: git apply --unsafe-paths, or by hand.
