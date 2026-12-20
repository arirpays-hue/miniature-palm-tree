BLOCKSDS      ?= /opt/wonderful/thirdparty/blocksds/core
BLOCKSDSEXT   ?= /opt/wonderful/thirdparty/blocksds/external

NAME          := MetalSlugDS
GAME_TITLE    := Metal Slug DS
GAME_SUBTITLE := Operation Iron Storm
GAME_AUTHOR   := A.R. Games
GAME_ICON     := icon.bmp

SOURCEDIRS    := source
INCLUDEDIRS   := source
NITROFSDIR    := nitrofiles

LIBS          := -lnds9 -lm

include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile
