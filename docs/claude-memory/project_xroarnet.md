---
name: Project — xROARnet
description: XRoar fork that gives the Dragon 64 ACIA a virtual TCP modem, so OS-9/terminal programs running on the emulated machine can reach real internet hosts
type: project
originSessionId: a8f2a959-658a-4b06-9ff6-676edfbc5f55
---
**Goal:** Connect the emulated Dragon 64 to the internet authentically, so any vintage comms program can `ATDT host:port` to a real BBS / TCP service.

**Why:** Quick bridges (Becker port + DriveWire server) exist but require patched software. We chose the harder path — a real Hayes modem hanging off the 6551 ACIA — because every original Dragon 64 comms program speaks to that chip unmodified. User explicitly picked option 1 (virtual modem on ACIA) over option 2 (Becker bridge) and option 3 (custom netcart).

**Architecture:**
- `mos6551.c/h` — was a stub returning only TDRE so the ROM probe wouldn't crash. Replaced with a working ACIA: TX path → `signal_tx` delegate, RX FIFO + RDRF, status bits, IRQ generation via `signal_irq` delegate.
- `vmodem.c/h` — virtual Hayes modem. Command/online state machine, AT parser (`ATD/ATDT/ATH/ATZ/ATE/ATQ/ATV/ATI`), TCP socket, `+++` escape with 1 s guard times, minimal Telnet IAC filter (auto-on for port 23, refuses every DO/WILL politely).
- `dragon64.c` — instantiates the modem alongside the ACIA, wires delegates, schedules a 1 ms pump event to drain the socket.
- `dragon.c` — added `aux_firq` to `machine_dragon_common` and ORed it into `MC6809_FIRQ_SET` so the ACIA can interrupt the 6809.
- Build: `--enable-vmodem` (default on), `WANT_VMODEM` define.

**How to apply:** When working on this project, the ACIA is no longer a stub — be careful that changes preserve the delegate wiring. The 1 ms pump event in `dragon64_finish` is what moves bytes between socket and ACIA RX register. Any new emulated machine that wants TCP support should follow the dragon64 pattern: open vmodem, install the four delegates (ACIA tx/irq, vmodem rx/dcd), schedule the pump.

**Repo:** `https://github.com/antxiko/xROARnet` (origin) — forked from `https://github.com/stahta01/xroar.git` (kept as `upstream` remote so updates can be pulled).

**Status as of 2026-04-30 evening:**
- All code merged into a single commit `af3f5714` on `main`, pushed.
- Emulator builds (x86_64 under Rosetta on Apple Silicon).
- ROMs in place at `/Users/fx-media/Documents/xROARnet/roms/` (`d64_1.rom`, `d64_2.rom`, `ddos10.rom`).
- Dragon 64 + DragonDOS + os9.dsk launches without crash, GUI window opens.
- **Not yet verified:** OS-9 actually boots from `BOOT` command, OS-9 telnet client speaks to the ACIA, end-to-end ATDT to a BBS works.
