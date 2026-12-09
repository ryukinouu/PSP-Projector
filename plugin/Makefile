TARGET = psp-projector
OBJS = main.o usb.o video.o audio.o mem.o ring.o audiopack.o convert.o threads.o exports.o

CFLAGS = -O2 -G0 -Wall -Wextra -Werror -fno-pic -fno-strict-aliasing -mno-check-zero-division

PSP_FW_VERSION = 660

BUILD_PRX = 1
PRX_EXPORTS = exports.exp

USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1

LIBS = -lpspsystemctrl_kernel -lpspusb_driver -lpspusbbus_driver

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
