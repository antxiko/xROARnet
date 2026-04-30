---
name: Project — resume point
description: Where the xROARnet session left off Friday 2026-04-30; first thing to do on the next session
type: project
originSessionId: a8f2a959-658a-4b06-9ff6-676edfbc5f55
---
Last action: launched the emulator successfully with
```
arch -x86_64 ./xroar/src/xroar -machine dragon64 -rompath ./roms \
    -cart dragondos -load-fd0 ./os9.dsk
```
Window opened, BASIC + DragonDOS prompt visible. User went home before testing the next step.

**Why:** The user was wrapping up Friday and asked to leave a clean handover so the weekend session can resume without re-deriving state.

**How to apply — first things on resume:**
1. Confirm `BOOT` (or whichever command) actually loads OS-9 from `os9.dsk`. If `BOOT` says `?WHAT`, try `DIR` to see filenames, then `LOAD "OS9"` + `EXEC`.
2. Once at the OS-9 shell, find the telnet client (probably under `/CMDS`) and figure out which serial device descriptor it uses (`/T1`, `/T2`).
3. Point the telnet client at the ACIA. The vmodem will see `ATDT host:port`, dial, and bridge.
4. First smoke target: `ATDT bbs.fozztexx.com:23` or any current SDF/BBS on port 23.

**Known to work / known unknowns:**
- ACIA + vmodem code is committed and built. No test against a live socket yet — `vmodem_pump` runs every 1 ms but until the ACIA is poked, no socket activity happens.
- `d64_1.rom` is the d64plus variant (CRC `0x60a4634c`, not the canonical `0x84f68bf9`). XRoar warns but loads it. If anything weird happens with the BASIC, suspect ROM mismatch first.
- Telnet IAC filter only auto-enables on port 23. Custom-port BBSes get raw TCP — usually fine, but if echo / line endings look broken, force telnet mode.
- 5 zombie `xroar -ui null` processes were killed at end of session; the live one (PID was 48303) may or may not still be running by the time you resume.
