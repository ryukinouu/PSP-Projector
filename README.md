# PSP-Projector

Shows a PSP's screen in a window on a PC and plays its sound, over the USB cable. For Windows,
Linux and macOS. Made for sharing a game on Discord or recording it: the window shows only the
picture, and its controls appear only while the mouse is over it.

It works with retail games (UMD discs and ISO/CSO images) and with homebrew, on a PSP running
the ARK-4 custom firmware.

| Part | File | Runs on |
|---|---|---|
| Plugin | `psp-projector.prx` | PSP with ARK-4 custom firmware (6.60 / 6.61) |
| App | `PSP-Projector.exe` | Windows 10 / 11, 64-bit. One file, nothing to install |
| App | `PSP-Projector-linux-x86_64` | Linux, 64-bit, on X11 and on Wayland. One file, nothing to install |
| App | `PSP-Projector-macos.zip` | macOS 10.15 or newer, Apple silicon and Intel |

The files are on the [Releases](../../releases) page. The app contains the plugin and installs it
for you, so the app for your system is all you need; the separate `.prx` is for installing by
hand. What follows is written for Windows; what differs on the other two is under
[Linux and macOS](#linux-and-macos).

## Setting up

1. **Plugin (once per PSP).** Put the PSP in USB mode (Settings → USB Connection), start
   `PSP-Projector.exe`, right-click its window and choose **Install plugin on PSP…**. This copies
   `SEPLUGINS\psp-projector.prx` to the memory stick and adds two lines to
   `SEPLUGINS\PLUGINS.TXT`:

   ```
   umd, ms0:/SEPLUGINS/psp-projector.prx, on
   homebrew, ms0:/SEPLUGINS/psp-projector.prx, on
   ```

   Nothing else is changed, and the previous `PLUGINS.TXT` is kept as
   `PLUGINS.TXT.psp-projector-backup`. To do it by hand, copy the file and add those lines
   yourself. (On a PSP Go that runs from internal storage, the path is
   `ef0:/SEPLUGINS/psp-projector.prx`.)

   `umd` loads the plugin for retail games, `homebrew` for homebrew apps (ARK's own launcher
   counts as homebrew too). With two lines either can be switched off on its own.
2. **USB driver (once per PC).** While a game runs with the plugin, the PSP appears to Windows as
   the device "PSP Type B", which Windows has no driver for. The app notices and offers to set
   one up: choose **Yes**, then **Yes** again in Windows' permission prompt. It uses WinUSB, the
   USB driver that is part of Windows 10 and 11, so nothing is downloaded. Windows counts each
   USB port as a separate device here, so if you later plug the PSP into another port, the app
   asks once more.

   A PC that was already set up for RemoteJoyLite or with Zadig needs nothing more: the app works
   with both the *libusb-win32* and the *WinUSB* driver. To set the driver up by hand instead,
   open the free tool [Zadig](https://zadig.akeo.ie), choose Options → List All Devices, pick
   "PSP Type B", select WinUSB or libusb-win32 and press Install Driver.
3. **Play.** Leave USB mode, start a game or a homebrew app, and connect the cable. The picture
   appears in the window within a few seconds.

The app is code-signed (publisher: Mahir Hassan), and Windows' permission prompt for the driver
names that publisher. Windows SmartScreen may still say it does not know the app, as it does with
programs that few people have downloaded: choose *More info → Run anyway*.

To remove the plugin, change `on` to `off` on its lines in `PLUGINS.TXT`, or delete the lines
and the file.

### Known issue: black screen when a game starts with the cable connected

On the PSP-3000 used for testing, a game sometimes stays on a black screen while starting and the
PSP switches itself off about 20 seconds later, if the USB cable is connected to the PC while the
game boots. This also happens with no plugin installed at all, so it is not caused by
PSP-Projector. It did not happen in testing when the cable was **connected after the game's first
logo appeared**, so that is the recommended way to start. The stream starts as soon as the cable
is in.

### A game always shows a black screen and turns off

If one game always stays black for about 20 seconds and the PSP then switches itself off, even
without the cable and with plugins skipped (hold START while the game starts), switch off ARK's
*Inferno cache* for that game. Put the PSP in USB mode, open
`PSP\SAVEDATA\ARK_01234\SETTINGS.TXT` on the memory stick, and add a line at the end with the
game's ID:

```
ULUS10336, infernocache, off
```

`ULUS10336` is Crisis Core (USA), which needed this on the test PSP; ARK's own file already has
such lines for a few other games. The ID is printed on the UMD and its case (`ULUS-10336`; write
it without the dash). Other games keep the cache. Whether this also explains the black screen
with the cable connected (above) has not been tested yet.

## Using the app

| | |
|---|---|
| Right-click, or the gear button | All settings |
| `F11`, double-click | Fullscreen |
| `F12` | Save a screenshot to `Pictures\PSP-Projector` |
| `Ctrl+C` | Copy a screenshot |
| `M`, mouse wheel | Mute, volume |
| `1` – `4` | Window size 1× – 4× |

Settings worth knowing:

- **Frame rate** – 30 fps is the default. 60 fps sends twice the data and costs the PSP more time.
- **Picture quality** – *Standard* sends 16-bit colour; *Full colour* sends the game's 32-bit
  picture unchanged, at twice the data.
- **Smoothness** – how much the plugin may compete with the game for processor time.
  *Automatic* starts with the game always going first. If the stream is clearly starved it lets
  the plugin run ahead of the game, watches the game's own frame rate, and goes back for good if
  the game shows fewer pictures for it: a game that needs the whole processor keeps it, and the
  stream skips frames there. If a game's sound stutters in heavy scenes such as cutscenes, choose
  *Game first*: the plugin then never runs ahead of the game.
- **Scaling** – how the picture is enlarged. *Sharp pixels* keeps every pixel crisp and evenly
  sized; *Smooth* blends them. With [Raven Suite Pro](#raven-suite-pro) there are two more:
  *Upscaled* (AMD FidelityFX Super Resolution 1: finer edges, for 3D games) and *Pixel art*
  (rounds off the stair-steps of diagonal lines, for 2D games).
- **Frame generation** (Raven Suite Pro) – a game that shows 30 or 20 pictures a second is shown
  at 60: the pictures in between are made on the PC from the two around them, following what
  moved. Each picture lands on a refresh of the screen. The picture is then seen about a
  sixtieth of a second later, and the sound is held back as long. A cut to another scene gets
  nothing in between.
- **Sound delay** – a longer delay tolerates more hiccups before the sound crackles.
- **Advanced → Let the plugin use game memory** – only for PSPs with little spare memory
  (PSP-1000) when the app reports that there is no memory for video. Off by default.

Command-line options:

- `PSP-Projector.exe --demo` runs the app with a built-in test picture and tone instead of a PSP,
  which is handy for setting up a Discord share.
- `PSP-Projector.exe --log` writes a log to `%APPDATA%\PSP-Projector\log.txt`, useful when
  reporting a problem. The driver setup then writes `driver-setup-log.txt` next to it. Once a
  second the log has a line of the plugin's statistics: how long a copy of the picture took, the
  pictures the game itself showed, and which of the game's threads were busiest.
- `PSP-Projector.exe --uncached-read` has the plugin read the PSP's screen around the processor's
  cache, as versions before 0.3.2 did. It is slower, and there in case a game's picture ever
  comes out wrong. `--compare-reads` switches between the two ways every 15 seconds, so a log
  shows what each costs in a game.
- `PSP-Projector.exe --render-test FOLDER` tries the Pro pictures without a window or a PSP: it
  draws made-up game pictures, saves what came out as PNG files in `FOLDER` and writes
  `report.txt` with how close the pictures made in between are to the true ones. `--warp` uses
  Windows' software renderer instead of the graphics card.

## Raven Suite Pro

*Upscaled*, *Pixel art* and *Frame generation* are part of Raven Suite Pro, the thank-you for
people who support the project. A supporter enters their key once in Raven Suite (the app that
installs PSP-Projector). Raven Suite then keeps a small signed file,
`%APPDATA%\Raven Suite\entitlement.json`, that names this PC and the features and is good for 30
days; Raven Suite renews it while the PC is online now and then.

PSP-Projector only reads that file and checks its signature (Ed25519, with the public key in
[`pc/src/pro.cpp`](pc/src/pro.cpp)): it sends nothing anywhere. Without Pro the window is drawn
exactly as before, with Direct2D. With a Pro picture or frame generation on, it is drawn with
Direct3D 11 (shaders compiled when first used), and the controls on top with Direct2D as
always. If this PC's graphics cannot do that, the app says so and goes back to the plain picture.

For trying the Pro features without an entitlement, the app can be built with
`-e PRO_UNLOCKED=1` (never for a release; the build refuses it for a plain version number).

## Linux and macOS

New in 0.5.0. On these two the app is a second program (`desktop/`, written in Rust) around the
same core as the Windows app: reading the stream, smoothing it, timing the pictures, mixing the
sound and checking Raven Suite Pro are the same source files in both. It has the Windows app's
window, menu, keys and settings, and installs the plugin the same way.

Both are built and tested by GitHub's runners (`.github/workflows/ci.yml`): the tests run on
Linux and on a Mac, and each program is started there once in demo mode. The Linux program was
also run in a container, drawn by Mesa's software renderer with Vulkan and with OpenGL, on an X11
screen (Xvfb, bare and with a window manager) and on a Wayland desktop (sway, with no X11 at
all). There it showed the demo picture and played its sound (recorded and checked for gaps), was
worked with pointer and keys (the bar, the menus, full screen, the window sizes), saved and copied
a screenshot, drew the *Upscaled* and *Pixel art* pictures, and, with no PSP, installed the plugin
on a stand-in memory stick (a FAT volume mounted under `/media`). **Not tried:** a real PSP on
either system (finding it on the cable, the stream itself, the permission step below with a real
password prompt), a real Linux PC (a graphics card, GNOME or KDE, a screen with scaling), frame
generation on Linux with anything faster than the software renderer, which is too slow to make
its pictures in time, and a real Mac: the Mac app has only ever run on GitHub's runner.

What differs from the Windows app:

- **No driver.** macOS needs nothing. Linux needs a permission, once (below).
- **Where things are.** Settings and the log are in `~/.config/PSP-Projector` on Linux
  (`$XDG_CONFIG_HOME` if set) and in `~/Library/Application Support/PSP-Projector` on a Mac;
  screenshots go to the `PSP-Projector` folder in Pictures. Raven Suite Pro's file is read where
  Raven Suite keeps it there: `~/.config/Raven Suite/entitlement.json`, or
  `~/Library/Application Support/Raven Suite/entitlement.json`.
- **Drawing.** Everything is drawn with Vulkan or OpenGL on Linux and with Metal on a Mac. If the
  graphics cannot draw a Pro picture, the app says so and shows the plain one.
- **Frame generation** times its pictures by the computer's clock, 60 a second, not by the
  screen's refreshes (the statistics say "own clock"), so now and then a picture stays on the
  screen for two refreshes.
- **Wayland.** A window there cannot be kept on top or put back where it was (*Always on top* is
  greyed out; the window's size is remembered), and it has no icon of its own, because a Wayland
  desktop takes icons from installed programs and this is one file. Copying a screenshot uses the
  desktop's clipboard protocol for tools (data control), and XWayland where the desktop has
  none.
- **Keys.** `Cmd+C` copies a screenshot on a Mac.
- **Command line.** `--software` draws with the system's software renderer (in the window and in
  `--render-test`, where the Windows app has `--warp`), `--version` prints the version, and
  `--quit-after SECONDS` ends the app by itself, with exit code 0 if pictures reached the window
  (the runners start it that way).

The Pro pictures are the Windows app's shaders written again in WGSL. `--render-test` draws the
same made-up game pictures in both programs, and the files were compared pixel by pixel. On
Windows' software renderer the two programs give the same pictures to the last bit. On a graphics
card (a Radeon RX 9070, with Direct3D 12, Vulkan and OpenGL) and on Mesa's software renderer on
Linux: *Sharp pixels* is the same everywhere; *Smooth* is the same on the card and one step of
255 off in up to 21% of the pixels on Mesa; *Pixel art* is one step off in at most 1% of the
pixels; *Upscaled* is within 3 steps, except on Vulkan and OpenGL at one spot of the test picture,
where 69 of 230,400 pixels are up to 22 steps off; and the pictures made in between differ in up
to 10% of their pixels on the card and up to 28% on Mesa (the renderers round the reduced
pictures that the search for what moved works on differently, and it then settles elsewhere in
places), while being as close to the true picture as Direct3D's: within 0.2 dB in every case.
Metal on a Mac has not been compared; the run on GitHub prints its report.

### Linux

1. Make the file a program and start it:
   `chmod +x PSP-Projector-linux-x86_64 && ./PSP-Projector-linux-x86_64`
   (or **Properties → Allow executing file as program** in the file manager, then double-click).
   It needs a system at least as new as Ubuntu 22.04, ALSA's library (`libasound2`, which
   PipeWire and PulseAudio are reached through) and a graphics driver with Vulkan or OpenGL; a
   desktop has all of them.
2. **Plugin (once per PSP).** Put the PSP in USB mode. The desktop mounts its memory stick (under
   `/media/<you>` or `/run/media/<you>`; one mounted under `/mnt` is found too). Right-click the
   window and choose **Install plugin on PSP…**.
3. **Permission (once per PC).** Linux lets only the administrator talk to a USB device it has
   no driver for. When the PSP is on the cable with a game running and may not be opened, the
   window says so and offers **Allow it**: the system asks for the administrator's password
   once, and one file is written, `/etc/udev/rules.d/70-raven-suite-psp.rules`, which lets the
   person sitting at the computer use the PSP. PSP-Connect and PSP-Controller use the same file.
   To do it by hand, save this text as that file and run
   `sudo udevadm control --reload-rules && sudo udevadm trigger`:

   ```
   # Raven Suite: lets the person at this computer use a PSP over USB (PSP-Projector, PSP-Connect,
   # PSP-Controller), and lets PSP-Controller make its virtual keyboard, mouse and controller.
   SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="01c9", TAG+="uaccess"
   SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0de", TAG+="uaccess"
   SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0df", TAG+="uaccess"
   SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0e0", TAG+="uaccess"
   SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0c1", TAG+="uaccess"
   KERNEL=="uinput", SUBSYSTEM=="misc", TAG+="uaccess", OPTIONS+="static_node=uinput"
   ```
4. **Play**, as on Windows.

### macOS

1. Unzip `PSP-Projector-macos.zip` and move `PSP-Projector.app` to **Applications**.
2. The app is not from the App Store and is not notarized, so the first time macOS refuses to open
   it. Open it once, close the message, then go to **System Settings → Privacy & Security**, and
   by "PSP-Projector was blocked" press **Open Anyway** (and confirm). After that it opens like
   any app.
3. **Plugin (once per PSP).** Put the PSP in USB mode: its memory stick appears in Finder and in
   `/Volumes`. Right-click the window and choose **Install plugin on PSP…**. The first time,
   macOS asks whether PSP-Projector may use files on a removable volume: allow it.
4. **Play**, as on Windows. No driver and no permission is needed.

## How the plugin stays out of the game's way

- It is loaded for games and homebrew only: not for the XMB or PS1 games.
- It allocates its buffers only while the PC app is streaming, never from game memory unless
  asked to, and frees them when the stream stops. If memory is short it sends a half-size
  picture or sound only, and says so.
- It writes to no hardware registers and patches no firmware code. For sound it hooks the
  audio output system calls through the custom firmware's own interface; each hook calls the
  original function first and then copies the samples.
- Every wait has a time limit, so a pulled cable or a stalled PC cannot hold it up.
- The screen is read through the processor's cache, which makes a copy cost about a third of
  the processor time it costs around the cache (measured on a PSP-3000: 7 ms instead of 17 ms
  for a picture). The part of the cache a copy used is written back and cleared before and
  after it, so no stale video memory stays there for the game to find.
- A frame is dropped and captured again if the game put up another picture while it was being
  copied (the game may then have been drawing into it). Only if that keeps happening is one
  sent anyway, so the picture never freezes. A copy that merely took long is kept.
- A picture is copied once: the plugin watches which buffer the game has on the screen, and
  copies only after the game has put up a new one. A game that shows 20 pictures a second costs
  20 copies, not 30, and a copy starts right after a picture appears, when the next is furthest
  away.
- Copying runs behind the game's own work by default. Where the stream asks for it to run ahead
  (*Smoothness*), the plugin rests after every copy for twice as long as the copy took, so the
  stream never takes more than a third of the processor from the game.
- The plugin counts the pictures the game puts up, and the app reads that as the game's own
  frame rate (the statistics overlay shows it). *Automatic* smoothness uses it: if letting the
  copying run ahead makes the game show fewer pictures, that is undone within a few seconds and
  not tried again while the PSP stays connected.

PSP-Connect (online ad hoc play over the same cable) shares the USB port with the plugin: the
PSP then shows up on the PC as one device with a part for each app, and both run at once. When
a game enters its network mode, the picture pauses for a few seconds while PSP-Connect starts
the network.

Limits: games and homebrew that use the USB port themselves (cameras, microphones, GPS, USB
storage modes of file managers and of ARK's launcher) cannot use it while the plugin is loaded; the XMB and PS1 games
are not streamed; controller input from the PC is not implemented. It has been tested on a
PSP-3000 only.

## Building

Everything builds in Docker; no compiler is needed on Windows. From Git Bash in this folder:

```sh
P="$(pwd -W)"    # the project path in C:/... form

# 1. plugin  ->  dist/psp-projector.prx
MSYS_NO_PATHCONV=1 docker run --rm -v "$P:/src:ro" -v "$P/dist:/out" pspdev/pspdev sh /src/build-plugin.sh

# 2. app (embeds the plugin)  ->  dist/PSP-Projector.exe; -e VERSION=0.3.0 sets the version it shows
docker build -t psp-projector-pc -f docker/Dockerfile.pc docker
MSYS_NO_PATHCONV=1 docker run --rm -v "$P:/src:ro" -v "$P/dist:/out" psp-projector-pc sh /src/build-pc.sh

# unit tests (plugin logic and app core, under AddressSanitizer / UBSan)
MSYS_NO_PATHCONV=1 docker run --rm --security-opt seccomp=unconfined -v "$P:/src:ro" psp-projector-pc sh /src/tests/run-tests.sh
```

The program for Linux and macOS is in `desktop/` and builds with Rust (1.95 or newer) and a C++
compiler, on the system it is for; on Linux it also needs ALSA's headers (`libasound2-dev`). It
builds and runs on Windows as well, which is handy for working on it. It takes the plugin from
`dist/psp-projector.prx` (step 1), or from the file `PPJ_PLUGIN` names:

```sh
cd desktop
cargo test                      # its tests
cargo run -- --demo             # the window, with the built-in test picture
cargo build --release           # target/release/PSP-Projector; VERSION=0.5.0 sets the version it shows
sh macos/package.sh ../out      # on a Mac: out/PSP-Projector-macos.zip, for both kinds of Mac
```

`cargo build --features pro-unlocked` is this program's `PRO_UNLOCKED=1`.

The released plugin is built with a fixed `pspdev/pspdev` image (`PSPDEV_IMAGE` in
[the workflow](.github/workflows/ci.yml)); with it the plugin builds byte for byte as released.

## Releasing

GitHub Actions builds the plugin and the apps and runs the unit tests on every push. On Windows it
also tries the plugin installer on a stand-in memory stick and starts the app in demo mode. The
Linux and macOS program is built on those systems with the same plugin, its tests run there, and
it is started once in demo mode (on Linux on an X11 screen without a graphics card). Each run
keeps the files it built.

To release 0.3.0:

1. Write the notes in `release-notes/v0.3.0.md` (the earlier ones show the layout; the checksums
   are added for you) and commit them.
2. Make sure `version` in `desktop/Cargo.toml` says 0.3.0, and after changing it run
   `cargo check` there once, so that `Cargo.lock` says the same (the build of the Linux and macOS
   program stops if the tag says something else).
3. Tag and push:
   ```sh
   git tag -a v0.3.0 -m "PSP-Projector 0.3.0"
   git push origin v0.3.0
   ```

The tag's version goes into the About box and the exe's properties. The release appears in this
repository and, as `project-v0.3.0`, in the public
[raven-suite-releases](https://github.com/ryukinouu/raven-suite-releases), where Raven Suite
installs PSP-Projector from; lines of the notes that link into this repository are left out
there. Publishing there needs the secret `RELEASES_TOKEN`: a fine-grained token with
*Contents: Read and write* on `ryukinouu/raven-suite-releases` only.

## Layout

```
protocol/   the wire format shared by both sides (one header)
plugin/     PSP kernel plugin (C)
pc/         Windows app (C++17, Direct2D, Direct3D 11, WASAPI); pc/src/core is portable and
            unit-tested; pc/res has AMD's FSR 1 shader headers
desktop/    Linux and macOS app (Rust: winit, wgpu, egui, cpal, nusb). pc/src/core is compiled
            into it through desktop/native/ppj_c.h; src/shaders are the Pro pictures' shaders
            in WGSL; macos/ makes PSP-Projector.app
tests/      unit tests; installer_check.cpp exercises the installer on a scratch folder,
            driver_check.cpp the driver setup on a made-up device (needs administrator rights)
tools/      import checker for the plugin, icon generator
release-notes/  the notes of each release
.github/workflows/  build and tests on every push; a v* tag publishes a release
```

## License

Copyright (C) 2026 Mahir Hassan. PSP-Projector is free software: you can share and change it under the GNU General Public License, version 3 or
(at your option) any later version. See [LICENSE](LICENSE).

The licence covers the code, not the Raven Suite name, the raven logo or the apps' names and
icons: see [TRADEMARKS.md](TRADEMARKS.md).

The *Upscaled* picture uses AMD FidelityFX Super Resolution 1 (`pc/res/ffx_a.h`,
`pc/res/ffx_fsr1.h`; © 2021 Advanced Micro Devices, Inc., MIT licence, see
[`pc/res/ffx-license.txt`](pc/res/ffx-license.txt)). The signature check
(`pc/src/core/ed25519.cpp`) is made from TweetNaCl, which is in the public domain.

The Linux and macOS program is built from Rust libraries under the MIT, Apache 2.0, Zlib, ISC,
BSD and similar licences (`desktop/Cargo.lock` lists them all; the main ones are winit, wgpu,
egui, cpal, nusb and arboard), and draws its texts with the fonts that come with egui: Ubuntu
Light (Ubuntu Font Licence 1.0), Hack (MIT, with Bitstream Vera's licence) and egui's own font of
icons.
