# Bloodborne 1.09 — FPS Unlock payload for PS5 14.23

One-shot payload (NOT the old libhijacker daemon). Built with the modern
`ps-payload-dev/sdk-nxg` — the same toolchain as NexHEN/elfldr-nxg and
this user's BrowserPS5 `boot.elf` — because the old daemon cannot run on
14.23 (kernel offsets stop at FW 4.51, old CRT crashes before `main()`,
and `daemon.elf` exceeds the 14.23 elfldr ~130–147 KB transfer limit).

## What you get (GitHub Actions artifact `Bloodborne-109-unlock-14.23`)

| File | FPS | Resolution |
|---|---|---|
| `bb_unlock.elf` | unlocked (no 60 cap) + no-vsync | native (untouched) |
| `bb_unlock_2k.elf` | unlocked + no-vsync | 2560×1440 (Kyo full patch, v2) |
| `bb_unlock_1080p.elf` | unlocked + no-vsync | 1920×1080 |

All three also: skip logos, DLC-save unlock, motion-blur off,
chromatic-aberration off. FPS table = Lance McDonald 60 FPS table
**without** the `1/60` float lock block, plus the old daemon's
No-Vsync writes — frames follow the display (60 Hz → 60, 120 Hz → up
to 120). There is deliberately **no** 120 Hz video-mode shellcode and
**no** pad-button input.

## v2 (fixes the "game not found" field failure)

The v1 test on a real 14.23 console showed the payload starting but
never finding the game while Bloodborne was running (29.95 fps on
screen). v1 listed PIDs with raw `mdbg PROCESS_LIST` (no authid raise)
and called `kernel_dynlib_handle()` for every PID, skipping failures
silently. v2 uses the detection proven by modern payloads
(`eladharels/ps5-60fps` + the sdk-nxg `list_processes` sample):
`sysctl KERN_PROC` for pid + process name (`eboot.bin`),
`sceKernelGetAppInfo()` for the title id, the SystemService
foreground big-app title as fallback, and the sole `eboot.bin`
process as last resort. Writes go straight through
`kernel_proc_copyin` (no suspend kick, like fps60). The log now
records the foreground app, every `eboot.bin` process, all modules
of the candidate, and the first 16 bytes at the module base — if
detection still fails, the log says exactly why.

The 2K variant no longer writes only the two resolution words. It
applies Kyo's full 1440p patch (67 fixed writes + 5 pattern-masked
writes found by scanning the module) as shipped in
`gasb07/NeoEnabler` (`xml/Bloodborne_CUSA00900.xml`, "1440p (PS4 Pro
mode)" entry, AppVer 01.09, titles incl. CUSA00900/CUSA03173). That
patch was written for PS4-Pro presentation; on PS5 back-compat the
first run is the test — the log shows each mask found/not-found.
The `param.sfo` APP_VER reader was also fixed to the real SFO
layout (magic `0x46535000`).

Requirements: Bloodborne **APP_VER 01.09**, title IDs
`CUSA00900 / CUSA00207 / CUSA00208 / CUSA00299 / CUSA01363 /
CUSA03014 / CUSA03023 / CUSA03173 / CUSA03179`
(old daemon list + NeoEnabler XML list). The payload verifies
APP_VER via `param.sfo` when readable and refuses other versions;
if the SFO cannot be read it logs a warning and patches on the
title match alone.

## How to use on 14.23

1. Boot NexHEN (elfldr-nxg on 9021 + kstuff). This payload only *asks*
   the loader via `kernel_proc_copyin` — it never loads kstuff itself.
2. Send ONE elf to the console, e.g. with the same sender as BrowserPS5:
   `tools/start-all.sh`-style raw TCP to `PS5_IP:9021`
   (`sendall` in Python / `TcpClient` in PowerShell). Each elf is
   ~116 KB, under the 120000-byte 14.23 limit; the workflow enforces it
   plus `entry == 0x0`.
3. Within 180 s, launch Bloodborne (the payload waits and notifies
   "launch Bloodborne now"). Or launch the game first, then send —
   either order works. Do not send while the game is mid-load if you
   can avoid it; title screen is ideal.
4. Notifications report progress. Full log: `/data/bb-unlock.log`
   (appended each run — check the last `bb-unlock v2 starting` block).
   `write FAILED` lines show the exact address + errno.

## Build (GitHub only, like BrowserPS5)

Fork → Actions → **Build Bloodborne unlock payload (14.23, sdk-nxg)** →
Run workflow (or push to `main` touching `payload-14.23/**`).
The workflow installs LLVM 20 + sdk-nxg, runs `payload-14.23/build.sh`,
checks `entry==0x0` and size `<120000`, uploads the artifact.

Local build (optional): `PS5_PAYLOAD_SDK=<sdk-nxg install> bash payload-14.23/build.sh ./dist`

## Known limits / honesty notes

- v1 **was** tested on a real 14.23 console: payload ran, detection
  failed, nothing was patched (game stayed at 29.95 fps). v2 fixes
  detection and has **not** been run on hardware yet — first v2 run
  is the test. Send the log (`/data/bb-unlock.log`) back if it fails.
- The 1440p patch expects PS4-Pro presentation semantics. If the
  image looks wrong or the game misbehaves, use `bb_unlock.elf`
  (native) and send the log.
- Offsets are 1.09-only (`NO_ASLR base 0x400000`). Wrong version = refused.
