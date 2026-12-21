# Nestopia JG for the Pandory DX

Upstream: **Nestopia JG 2.0.0**, https://gitlab.com/jgemu/nestopia, tag 2.0.0, from the source archive `nestopia-2_0_0.zip`
(sha256 `60608e3db6a5c1e9c71bbd35d778e86a78f951f078f943cef80bd90584dfe594`). The archive carries no git history, so there is
no commit hash to name: the release tag is the reference. `nestopia-pandory.patch` applies to exactly the unpacked archive
(`cd nestopia-2.0.0 && patch -p1 < nestopia-pandory.patch`).

The release is a Jolly Good API module (`jg.cpp`). This port leaves `jg.cpp` out of the build and adds a small SDL2 front end,
`ports/pandory/main.cpp`, that drives the core directly, plus a `CMakeLists.txt`. The core in `src/` is untouched.

## Build

    git clone --depth 1 https://github.com/Poligraf/pandorydx-toolchain.git
    git clone --depth 1 --branch release-2.0.7 https://github.com/libsdl-org/SDL
    cmake -S . -B build/pandory -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PWD/ports/pandory/linaro_armhf.cmake \
          -DNESTOPIA_PANDORY_SDK=/path/to/pandorydx-toolchain -DNESTOPIA_SDL2_INCLUDE=/path/to/SDL/include \
          -DCMAKE_BUILD_TYPE=Release
    cmake --build build/pandory

Output: `build/pandory/bin/pandory/nestopia/nestopia`. Without `NESTOPIA_PANDORY_SDK` a PC build is made.
Tests (PC, no device): `sh ports/pandory/tests/buttons_test.sh` (every cabinet button through the game's input path, plus mutants that
must fail), `sh ports/pandory/tests/scaling_test.sh` (the picture at 640x480, 1280x720, 1024x600, 384x224, 336x240).
Unit test of the Start keys: `cd ports/pandory/tests && g++ -std=c++11 -I.. startfilter_test.cpp && ./a.out`.

## Design

* Threads: main (window, GL context, events, upload/present, menus), emulator (core, audio ring, fast forward / slow
  motion pacing, save states), SDL's audio callback. Pictures go through a triple buffer.
* No GL context handover: everything that touches SDL's renderer stays on the main thread (playbook 6.2).
* Pacing: frames are spaced by the clock (the audio card takes sound in 1024-sample steps, which made frames come in bursts 0.3 ms and 22 ms
  apart); the sound ring level, averaged, trims the frame time by at most 1%. The `profile:` line shows the frame interval and how many were uneven.
* No frame skip: every picture is drawn; only fast forward draws every third. No rewind (removed after a device test).
* Sound: the core reports how many samples it wrote (about 798.7 a frame) and writes no more than `length[0]` next time, so
  `length[0]` is reset after every frame and the samples are pushed from the unlock callback (as upstream's jg.cpp does).
* Picture size: the game draws at 256x224 into one streaming texture and the GPU scales it. 640x480 keeps the pixel-correct 8:7
  fit; other output sizes get a whole-number factor (nearest) when the picture would fill at least 60% of the height
  (`NESTOPIA_SCALE=integer|fit|stretch` overrides). No CPU scaling.
* Sound: the launcher sets `AUDIODEV=internal`; the game retries a failed open and then tries the default device.
* The NTSC filter is compiled in the core but never selected: it is the costliest option.
* `ports/pandory/zlib/` holds zlib 1.2.3's headers only, for reading .zip games; the device's libz.so.1 is linked.
* Self test (headless, e.g. under qemu), `NESTOPIA_SELFTEST=300 SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy nestopia game.nes`.
