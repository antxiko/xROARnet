---
name: xROARnet — paths and external resources
description: GitHub repos, ROM sources, local file layout for the xROARnet project
type: reference
originSessionId: a8f2a959-658a-4b06-9ff6-676edfbc5f55
---
**Local layout (Mac):**
- Workspace root: `/Users/fx-media/Documents/xROARnet/`
  - `xroar/` — XRoar source tree (the git repo). Origin = `Antxiko/xROARnet`, upstream = `stahta01/xroar`.
  - `roms/` — required ROMs (`d64_1.rom`, `d64_2.rom`, `ddos10.rom`). Pass `-rompath ./roms` to xroar.
  - `os9.dsk` — OS-9 boot disk supplied by the user; loaded via `-load-fd0`.
  - `dragon32.zip`, `dragon_fdc.zip` — original ROM zips downloaded from archive.org, kept for re-extraction.

**GitHub:**
- Personal fork: `https://github.com/antxiko/xROARnet` — `origin`, push target.
- Upstream we forked from: `https://github.com/stahta01/xroar.git` — `upstream`, pull from for updates.
- Original XRoar (Ciaran Anscomb): `https://www.6809.org.uk/xroar/` and the equivalent git mirror.

**ROM sources (MAME 0.221 merged set on archive.org):**
- Dragon 64 BASIC: extract `d64plus/d64_1.rom` and `d64plus/d64_2.rom` from `https://archive.org/download/mame-0.221-roms-merged/dragon32.zip`.
- DragonDOS cart: extract `ddos10.rom` from `https://archive.org/download/mame-0.221-roms-merged/dragon_fdc.zip`.

**XRoar ROM CRCs we expect (from `dragon64.c`):**
- `crc_combined = 0x84f68bf9` (canonical Dragon 64 BASIC IC17). The d64plus we use is `0x60a4634c` — XRoar warns but tolerates.
- `crc_altbas = 0x17893a42` (Dragon 64 Extended BASIC IC18). Matches exactly.

**Useful BBS targets for ATDT smoke tests:**
- `bbs.fozztexx.com:23`
- `caverns.bbs.io:23`
- For raw TCP echo testing without telnet IAC, any local `nc -l 8080` on a non-23 port works.
