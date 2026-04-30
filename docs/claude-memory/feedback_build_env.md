---
name: Build environment quirks for xROARnet
description: Build XRoar as x86_64 under Rosetta because Homebrew is Intel-only on this Apple Silicon Mac, and use make -C src not top-level make
type: feedback
originSessionId: a8f2a959-658a-4b06-9ff6-676edfbc5f55
---
**Rule:** Build XRoar with `arch -x86_64`-targeted toolchains and run `make -C src` instead of plain `make`.

**Why:**
- This Mac is Apple Silicon (arm64) but Homebrew lives at `/usr/local/` and ships only x86_64 libs (SDL2, …). The default arm64 compiler can't link against them. Concretely, `cc -o conftest -lSDL2` fails with "found architecture 'x86_64', required architecture 'arm64'". So the entire build has to be x86_64 — the binary then runs under Rosetta.
- `OBJCFLAGS` matters too: the Cocoa UI files (Objective-C) default to arm64 even when CFLAGS is x86_64, and the link step then fails on `_filereq_cocoa_module`. Pass `-arch x86_64` in `OBJCFLAGS` as well.
- Top-level `make` chokes on the `xroar.info` target because `makeinfo` (texinfo) isn't installed. The actual binary lives under `src/`, so `make -C src` skips the docs target and builds cleanly.
- Configure also needs `--without-x` because the Mac has no X11 install, but configure's X11 detection is sticky across reruns; pass `--without-x` explicitly to avoid `sdl2/sdl_x11.c` being scheduled for build (it fails because the SDL2 syswm union has no `x11` member on this build).

**How to apply:** Use this incantation from the xroar source root:
```sh
./autogen.sh
CFLAGS="-arch x86_64 -g -O2" \
OBJCFLAGS="-arch x86_64 -g -O2" \
LDFLAGS="-arch x86_64" \
  ./configure --without-x
make -C src -j4
```
Output binary: `src/xroar`. Run with `arch -x86_64 ./src/xroar …`. The `-ui sdl2` flag warns "module not found"; on macOS the right name is `-ui macosx` (or omit and let the default kick in — same SDL2-backed UI underneath).

If/when the user installs `/opt/homebrew/` with native arm64 SDL2, all of this goes away and a plain native build works.
