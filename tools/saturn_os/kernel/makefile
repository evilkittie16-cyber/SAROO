# Saturn OS kernel: started from the SAROO hard disk by the boot loader.
# Built with jo engine 2026.8 (Projects/SaturnOS-Kernel), with the local
# changes in tools/saturn_os/jo_patch.

JO_GAME_TITLE = SATURN OS
JO_GAME_PERIPHERALS = J

JO_COMPILE_WITH_VIDEO_MODULE = 0
JO_COMPILE_WITH_BACKUP_MODULE = 0
JO_COMPILE_WITH_TGA_MODULE = 0
# jo's sound: the 68000 driver (tones, the PCM stream of the WAV player). Its
# stream is compiled with the file system module, which the OS doesn't start
# (JO_NO_FS_INIT): files come from the hard disk through FatFs.
JO_COMPILE_WITH_AUDIO_MODULE = 1
JO_COMPILE_WITH_AUDIO_DRIVER_MODULE = 1
JO_COMPILE_WITH_AUDIO_DSP_MODULE = 0
JO_COMPILE_WITH_FS_MODULE = 1
CCFLAGS += -DJO_NO_FS_INIT
JO_COMPILE_WITH_3D_MODULE = 0
JO_COMPILE_WITH_PSEUDO_MODE7_MODULE = 0
JO_COMPILE_WITH_EFFECTS_MODULE = 0
JO_COMPILE_WITH_DUAL_CPU_MODULE = 0
JO_COMPILE_WITH_RAM_CARD_MODULE = 0
JO_DEBUG = 1
JO_NTSC = 1
SRCS=main.c cmem.c snd.c dbg.c cd.c wav.c pic.c midi.c mod.c diskio.c ff.c ffunicode.c
JO_ENGINE_SRC_DIR=../../jo_engine
COMPILER_DIR=../../Compiler
include $(COMPILER_DIR)/COMMON/jo_engine_makefile
