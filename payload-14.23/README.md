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
| `bb_unlock_2k.elf` | unlocked + no-vsync | 2560×1440 (experimental) |
| `bb_unlock_1080p.elf` | unlocked + no-vsync | 1920×1080 |

All three also: skip logos, DLC-save unlock, motion-blur off,
chromatic-aberration off. FPS table = Lance McDonald 60 FPS table
**without** the `1/60` float lock block, plus the old daemon's
No-Vsync writes — frames follow the display (60 Hz → 60, 120 Hz → up
to 120). There is deliberately **no** 120 Hz video-mode shellcode and
**no** pad-button input.

Requirements: Bloodborne **APP_VER 01.09**, title IDs
`CUSA00900 / CUSA00207 / CUSA01363 / CUSA03173 / CUSA03023 / CUSA00208`
(the exact list the old daemon used). The payload verifies APP_VER via
`param.sfo` when readable and refuses other versions; if the SFO cannot
be read it logs a warning and patches on the `eboot.bin` match alone.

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
4. Notifications report progress. Full log: `/data/bb-unlock.log`.
   `FAIL` / `write FAILED` lines show the exact address + errno.
   Resume is issued even on partial failure.

## Build (GitHub only, like BrowserPS5)

Fork → Actions → **Build Bloodborne unlock payload (14.23, sdk-nxg)** →
Run workflow (or push to `main` touching `payload-14.23/**`).
The workflow installs LLVM 20 + sdk-nxg, runs `payload-14.23/build.sh`,
checks `entry==0x0` and size `<120000`, uploads the artifact.

Local build (optional): `PS5_PAYLOAD_SDK=<sdk-nxg install> bash payload-14.23/build.sh ./dist`

## Known limits / honesty notes

- **Not tested on a real 14.23 console yet** — first run is the test.
  Send the log (`/data/bb-unlock.log`) back if it fails.
- 2K/1080p reuse the old daemon's two resolution words
  (`0x055289f8/fc`, originally 1280×720). 2560×1440 is experimental:
  the game/Pro scaler may clamp or fall back. Try native first.
- Offsets are 1.09-only (`NO_ASLR base 0x400000`). Wrong version = refused.
- Process suspend uses the old daemon's mdbg kick (`ARG2_CMD`, cmd=16).
  If the game stays suspended after a crash, reboot — do not resend blindly.
