# Cross-build of PSP-Projector.exe with MinGW-w64 (see docker/Dockerfile.pc).
CXX     = x86_64-w64-mingw32-g++-posix
WINDRES = x86_64-w64-mingw32-windres

CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -Werror \
           -DUNICODE -D_UNICODE -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
           -I../protocol -Isrc
LDFLAGS  = -static -mwindows -municode -s
RCFLAGS  = -Isrc -Ires
LIBS     = -lsetupapi -lole32 -lshell32 -luuid -luser32 -lgdi32

SRCS = src/app.cpp src/session.cpp src/usb_link.cpp src/demo_link.cpp src/audio_out.cpp src/settings.cpp \
       src/installer.cpp src/driver_setup.cpp src/log.cpp src/hub.cpp src/core/parser.cpp src/core/pixels.cpp src/core/mixer.cpp src/core/util.cpp \
       src/core/smooth.cpp src/core/presence.cpp

# The Pro version: where its folder is beside this one, its part is built in.
PRO = $(wildcard ../pro/pc)
ifneq ($(PRO),)
CXXFLAGS += -DRAVEN_PRO -I$(PRO)/src
RCFLAGS  += -DRAVEN_PRO -I$(PRO)/src -I$(PRO)/res
SRCS     += $(wildcard $(PRO)/src/*.cpp $(PRO)/src/core/*.cpp)
PRO_DEPS  = $(wildcard $(PRO)/src/*.h $(PRO)/src/core/*.h $(PRO)/res/*)
# For trying the Pro features without an entitlement: never for a release.
ifdef PRO_UNLOCKED
CXXFLAGS += -DPPJ_PRO_UNLOCKED
endif
endif

OBJS = $(SRCS:.cpp=.o) res/app.res.o

PSP-Projector.exe: $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

src/app.o: src/version.h $(PRO_DEPS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

res/app.res.o: res/app.rc res/app.manifest res/app.ico res/psp-projector.prx \
               src/resource.h src/version.h $(PRO_DEPS)
	$(WINDRES) $(RCFLAGS) --codepage=65001 -O coff -o $@ res/app.rc

clean:
	rm -f $(OBJS) PSP-Projector.exe
