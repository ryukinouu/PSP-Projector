# Cross-build of PSP-Projector.exe with MinGW-w64 (see docker/Dockerfile.pc).
CXX     = x86_64-w64-mingw32-g++-posix
WINDRES = x86_64-w64-mingw32-windres

CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -Werror \
           -DUNICODE -D_UNICODE -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
           -I../protocol -Isrc
LDFLAGS  = -static -mwindows -municode -s
# For trying the Pro features without an entitlement: never for a release.
ifdef PRO_UNLOCKED
CXXFLAGS += -DPPJ_PRO_UNLOCKED
endif
LIBS     = -lsetupapi -lole32 -lshell32 -luuid -luser32 -lgdi32

SRCS = src/app.cpp src/session.cpp src/usb_link.cpp src/demo_link.cpp src/audio_out.cpp src/settings.cpp \
       src/installer.cpp src/driver_setup.cpp src/log.cpp src/core/parser.cpp src/core/pixels.cpp src/core/mixer.cpp src/core/util.cpp \
       src/core/smooth.cpp src/core/ed25519.cpp src/core/entitlement.cpp src/core/pacing.cpp \
       src/gfx.cpp src/render_test.cpp src/pro.cpp src/ticker.cpp
OBJS = $(SRCS:.cpp=.o) res/app.res.o

PSP-Projector.exe: $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

src/app.o: src/version.h

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

src/gfx.o: src/shaders.h src/gfx.h src/resource.h

res/app.res.o: res/app.rc res/app.manifest res/app.ico res/psp-projector.prx res/ffx_a.h res/ffx_fsr1.h \
               src/resource.h src/version.h
	$(WINDRES) -Isrc -Ires --codepage=65001 -O coff -o $@ res/app.rc

clean:
	rm -f $(OBJS) PSP-Projector.exe
