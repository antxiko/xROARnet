# xROARnet

XRoar fork that gives the **Dragon 64**'s 6551 ACIA a real, working serial line
bridged to the internet through a virtual Hayes-compatible modem. Type `ATDT
host:port` from any Dragon comms program (terminal, OS-9 telnet, …) and you
land on a real TCP socket.

Upstream: <https://github.com/stahta01/xroar> (mirror of Ciaran Anscomb's XRoar).

## What's new vs. upstream

| File | What it does |
|------|--------------|
| [src/mos6551.c](src/mos6551.c), [src/mos6551.h](src/mos6551.h) | The stock 6551 was a stub that only fooled the Dragon 64 ROM probe. Replaced with a working ACIA: TX/RX paths, RDRF / TDRE / DCD / DSR status bits, IRQ generation, and `signal_tx` / `signal_irq` delegates so external devices can drive the line. |
| [src/vmodem.c](src/vmodem.c), [src/vmodem.h](src/vmodem.h) | Virtual Hayes modem. Parses `AT` commands (`ATD`, `ATDT`, `ATH`, `ATO`, `ATZ`, `ATE`, `ATQ`, `ATV`, `ATI`, `ATS`, `AT&C`, `AT&D`, `AT&K`, `AT&F`), opens a TCP socket on dial, and moves bytes both ways while online. Handles the `+++` escape and Telnet negotiation, so port-23 BBSes work. |
| [src/dragon64.c](src/dragon64.c) | Instantiates the modem alongside the ACIA, wires TX/RX/IRQ/DCD delegates, and schedules a pump event once per character time at the selected baud rate. The pump gives a byte to the ACIA only when DTR is on and the previous byte was read, so no data is lost. |
| [src/dragon.c](src/dragon.c) | Adds `aux_irq` to `machine_dragon_common` and ORs it into the IRQ line, so the ACIA can interrupt the 6809. On the Dragon 64 the ACIA IRQ output goes to the CPU IRQ (as in MAME); OS-9 expects an IRQ. |
| [configure.ac](configure.ac), [src/Makefile.am](src/Makefile.am) | `--enable-vmodem` (default on), `WANT_VMODEM` define. |

## How it fits together

```
6809 ───┬── reads/writes $FF04..$FF07 ──┐
        │                                ▼
        │                      ┌──── MOS6551 ACIA ────┐
        │                      │  status / RX FIFO    │
        │                      │  TX byte ──delegate──┼──► vmodem_tx_byte()
        │                      │  IRQ line ─delegate──┼──► dragon64_acia_irq() ──► aux_irq ──► IRQ_SET
        │                      └──────────────────────┘
        │                                ▲
        │                                │ mos6551_receive_byte()
        │                                │ mos6551_set_dcd()
        │                                │
        ▼                      ┌─── vmodem ────────────┐
                               │ AT parser             │
                               │ command / online FSM  │
                               │ +++ escape + Telnet   │
                               │ TCP socket ───────────┼──► internet
                               └───────────────────────┘
                                         ▲
                                         │ event_queue_dt(one character time)
                                         │
                              dragon64_vmodem_event()
```

## Build (macOS, Apple Silicon, Intel-Homebrew)

This machine has Intel Homebrew at `/usr/local`, so SDL2 is x86_64. Build under
Rosetta:

```sh
brew install autoconf automake          # one-off
./autogen.sh
CFLAGS="-arch x86_64 -g -O2" \
OBJCFLAGS="-arch x86_64 -g -O2" \
LDFLAGS="-arch x86_64" \
  ./configure --without-x
make -C src -j4                          # binary at src/xroar
```

`make` at the top fails on `xroar.info` because `makeinfo` isn't installed —
the binary builds fine; just run `make -C src`.

To verify vmodem is compiled in, look for `WANT_VMODEM 1` in `config.h`.

## Running with OS-9

```sh
cd /Users/fx-media/Documents/xROARnet
arch -x86_64 ./xroar/src/xroar \
    -machine dragon64 \
    -rompath ./roms \
    -cart dragondos \
    -load-fd0 ./os9.dsk
```

ROMs at `../roms/` (relative to the xroar dir):
- `d64_1.rom` — 16 KB — Dragon 64 BASIC (32K mode IC17). The variant we have is the d64plus (`0x60a4634c`); CRC mismatches the canonical `0x84f68bf9` but XRoar tolerates it without `-force-crc-match`.
- `d64_2.rom` — 16 KB — Dragon 64 Extended BASIC (64K mode IC18). CRC `0x17893a42` ✓.
- `ddos10.rom` — 8 KB — DragonDOS 1.0 cartridge.

All three came from the MAME merged set:
- `https://archive.org/download/mame-0.221-roms-merged/dragon32.zip` (extract `d64plus/d64_1.rom`, `d64plus/d64_2.rom`)
- `https://archive.org/download/mame-0.221-roms-merged/dragon_fdc.zip` (extract `ddos10.rom`)

### Booting OS-9 from DragonDOS

At the `OK` prompt, type `BOOT` to read the boot sector of `os9.dsk` and start
OS-9. If the boot loader is in a non-standard place, alternatives:

- `DIR` to inspect the disk
- `LOAD "OS9"` then `EXEC`

(Status as of 2026-04-30: ROMs in place, emulator boots, OS-9 boot from
DragonDOS not yet confirmed. **Resume here.**)

## Trying the modem (any Dragon 64 program that talks to the ACIA)

The modem is always-on once the machine is created. From any program that
writes bytes to `$FF04`:

```
AT<CR>          → OK
ATI<CR>         → "XRoar virtual modem"
ATDT host:port<CR> → opens TCP, returns CONNECT, raises /DCD
+++             → (1 s guard times) returns OK and enters online-command mode
ATO<CR>         → resume online
ATH<CR>         → hang up, drops /DCD, returns OK
AT&C1<CR>       → DCD follows the carrier (default &C0: DCD always on)
AT&D2<CR>       → hang up when DTR drops (&D0 ignore, the default; &D1 command mode)
AT&K4<CR>       → obey XON/XOFF from the computer (default &K0: no flow control)
```

OS-9 drivers send XOFF when their receive queue fills. If the program on the
Dragon cannot keep up with 9600 baud (for example, a terminal on the CoHR
hi-res screen), use `AT&K4`.

Port 23 auto-enables the Telnet IAC filter, which silently refuses every
DO/WILL the server sends so plain text data flows through cleanly.

## Roadmap / known limitations

- [x] NitrOS-9 Level 1 `/T1` works with the modem (interrupt driven). The
      NitrOS-9 side (a fixed `sc6551dragon` driver, a `/T1` descriptor and the
      `dterm` terminal) is in nitros9project/nitros9#535.
- [ ] Optional: real ATA (auto-answer) by listening on a TCP port — would let a
      remote machine "dial in" to the running emulator.
- [ ] Optional: CLI flags `-vmodem-listen-port`, `-vmodem-disable`. Currently
      vmodem is unconditionally on for Dragon 64 when `WANT_VMODEM` is defined.
- [ ] No CRC-correct `d64_1.rom`. The d64plus variant works in practice but
      `-force-crc-match` would refuse it.
- [ ] Other Dragon 64 derivatives (Dragon 200E, Alpha) instantiate the same
      ACIA part; they'd inherit the modem if `vmodem_open()` is called from
      their `_initialise` too. Not done yet.

## Layout reminder

The XRoar source tree lives at `xroar/` inside this directory; the project
ships *only* the diff against upstream. To get the diff:

```sh
git log upstream/main..HEAD
git diff upstream/main..HEAD
```

## Resuming on a different machine

This repo carries a snapshot of the AI session memory under
[docs/claude-memory/](docs/claude-memory/) — user profile, project state,
build quirks, ROM sources, and a "first thing to do on resume" note. To make
the next Claude Code session pick it up automatically:

```sh
# from the cloned repo on your laptop / home machine
DEST="$HOME/.claude/projects/$(pwd | sed 's|/|-|g')/memory"
mkdir -p "$DEST"
cp docs/claude-memory/*.md "$DEST/"
```

(Or just point Claude at `docs/claude-memory/` and ask it to read those files
before continuing — same outcome.)
