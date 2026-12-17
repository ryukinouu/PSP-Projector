TARGET = psp-projector
OBJS = main.o usb.o video.o audio.o mem.o ring.o audiopack.o convert.o threads.o game.o sysctrl.o exports.o

CFLAGS = -O2 -G0 -Wall -Wextra -Werror -fno-pic -fno-strict-aliasing -mno-check-zero-division

# `make GAME_REPORT=1` builds the plugin that reports the game (plugin 1.2), whatever
# PPJ_GAME_REPORT says in protocol/pspprojector_proto.h; without it that file decides.
ifdef GAME_REPORT
CFLAGS += -DPPJ_GAME_REPORT=$(GAME_REPORT)
endif

PSP_FW_VERSION = 660

BUILD_PRX = 1
PRX_EXPORTS = exports.exp

USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1

LIBS = -lpspusb_driver -lpspusbbus_driver

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
