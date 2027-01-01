# Bloodborne 1.09 FPS-unlock payload — PS5 FW 14.23 (sdk-nxg, v3)

One-shot payload: send ONE `.elf` to the console (elfldr on port 9021),
launch Bloodborne 1.09, and the payload applies the FPS-unlock patch as
the game starts. No daemon, no game-file changes. Frames are unlocked
(not locked to 60) — Lance McDonald's table without the 1/60 lock block.

This fork was cleaned: the old libhijacker daemon tree (which cannot run
on 14.23) was removed. What remains is the modern sdk-nxg payload in
`payload-14.23/` plus the GitHub Actions build. Original project:
illusionyy/libhijacker-game-patch (see LICENSE.txt). Patch tables come
from that project (DoPatch_Bloodborne109) and, for 1440p, from Kyo via
gasb07/NeoEnabler.

## Why v3

- v1: game never found on 14.23 (broken PID enumeration).
- v2: detection worked and writes landed, then the game crashed
  (SIGSEGV) on return — v2 wrote blindly, with no byte verification.
- v3: fps60-style patcher (eladharels/ps5-60fps, tested on FW 13.60)
  adapted to 14.23 via sdk-nxg: patch applies at game start, every
  write is preceded by a read-before logged to `/data/bb-unlock.log`,
  already-patched lines are skipped, and strict gates (ELF magic at
  module base + param.sfo APP_VER 01.09) must pass before any write.

Ready-made 13.60 payloads cannot be used on 14.23: fps60.elf (448KB),
NeoEnabler (359KB) and ps-patch-system (1.7-7.9MB) all exceed the 14.23
elfldr transfer limit (~120000 bytes) and are not confirmed on 14.23.

## Build (GitHub Actions only)

Push to `main` (or run the workflow manually) builds all variants with
sdk-nxg and uploads artifact `Bloodborne-109-unlock-14.23`:
https://github.com/kaledjohani09-netizen/libhijacker-game-patch/actions

## Variants

- `bb_unlock.elf` — FPS table only. **Try this first** (isolation test).
- `bb_unlock_full.elf` — full native patch (skip logos + DLC unlock,
  motion-blur off, chromatic-aberration off, no-vsync), native resolution.
- `bb_unlock_2k.elf` — full + Kyo 1440p resolution patch. Note: that
  patch was written for PS4 Pro mode presentation; first run on PS5
  back-compat is the test.
- `bb_unlock_1080p.elf` — FPS + 1920x1080 two-word resolution change.

Supported title IDs: CUSA00900, CUSA00207, CUSA00208, CUSA00299,
CUSA01363, CUSA03014, CUSA03023, CUSA03173, CUSA03179 (game ver 01.09).

## Usage on 14.23

1. Jailbreak with NexHEN (elfldr-nxg listening on 9021 + kstuff).
2. Send ONE elf from the artifact, raw TCP to PS5_IP:9021 (same sender
   as BrowserPS5).
3. Launch Bloodborne within 180s (title screen is a good moment).
   The payload waits for the game to start, verifies, then patches.
4. Watch notifications. Full log: `/data/bb-unlock.log` — send the
   last `bb-unlock v3` block if anything fails.

Not yet tested on real 14.23 hardware — the first run is the test.
If the game crashes after patching, reboot the console and try
`bb_unlock.elf` (fps-only) next time.
