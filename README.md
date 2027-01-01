# Bloodborne 1.09 FPS-Unlock — PS5 Firmware 14.23 — Complete Reference

> **النسخة العربية الكاملة من هذا المرجع:** [README-AR.md](README-AR.md)

> **Status: WORKING.** `bb_unlock.elf` (v5, FPS-only) was confirmed running at a
> stable 60 FPS on a real PS5 on firmware **14.23**, game title **CUSA03173**,
> on 2027-01-01. This README is the full reference: what this is, how the
> 14.xx firmware series differs, why each version (v1–v5) failed or succeeded,
> exactly what to do in every situation ("if X happens, do Y because Z"), and
> how to add a new patch or a whole new payload app to this fork.

> **v6 update (2027-01-01, field fixes):** the payload is now a **persistent
> watcher** — send it **once per console boot** and it auto-patches **every**
> Bloodborne launch (no resending after closing the game). It also waits
> **15 seconds after detecting the game** before writing anything, so the
> game's audio finishes initializing first. This fixes the known Lance-patch
> side effect where applying during audio init makes hit/roll/footstep
> sounds go missing. See Troubleshooting rows "Sound effects missing" and
> "Must resend after closing the game".

> **v7 update (2027-01-01, crash-loop fix):** v6's 15-second audio delay caused an infinite crash loop on the test console (log proof: 128/128 writes OK, game exited immediately after every apply, watcher re-patched each relaunch). v7 removes the delay (applies at game start, the proven v5 timing), keeps the persistent watcher (send once per boot), and adds a crash guard: if the game dies within 60 seconds of a successful apply, auto-patch turns itself OFF for that boot instead of looping. **v6 is deprecated — do not use it.**

---

## Table of Contents

1. [What this project is](#1-what-this-project-is)
2. [The 14.xx firmware series — and 14.23 specifically](#2-the-14xx-firmware-series--and-1423-specifically)
3. [Why the old project could not work on 14.23](#3-why-the-old-project-could-not-work-on-1423)
4. [Why ready-made 13.60 payloads cannot be used on 14.23](#4-why-ready-made-1360-payloads-cannot-be-used-on-1423)
5. [How the working payload works (v5 architecture)](#5-how-the-working-payload-works-v5-architecture)
6. [Version history v1 → v5: what happened and why](#6-version-history-v1--v5-what-happened-and-why)
7. [The files in this fork](#7-the-files-in-this-fork)
8. [Variants you can download](#8-variants-you-can-download)
9. [How to use it on your console](#9-how-to-use-it-on-your-console)
10. [Troubleshooting: if this happens → do that, because…](#10-troubleshooting-if-this-happens--do-that-because)
11. [How to add a new patch (step by step)](#11-how-to-add-a-new-patch-step-by-step)
12. [How to add a whole new payload app](#12-how-to-add-a-whole-new-payload-app)
13. [The build system (GitHub Actions only)](#13-the-build-system-github-actions-only)
14. [Limits, safety, and honesty notes](#14-limits-safety-and-honesty-notes)
15. [Credits and sources](#15-credits-and-sources)

---

## 1. What this project is

This fork contains a **one-shot PS5 payload** (a single small `.elf` file) that
unlocks the frame rate of **Bloodborne version 1.09** while the game runs in
memory. It does **not** modify any game files on disk: every change exists only
in RAM and disappears when the console reboots or the game closes.

- Send one `.elf` file to the console's ELF loader on TCP port **9021**.
- Launch Bloodborne within 180 seconds.
- The payload finds the game process, verifies it (the right game, the right
  version 01.09, the right executable base), then writes the FPS-unlock patch
  into the game's memory — exactly once, at game start.
- Frames are **unlocked** (the game's internal 30 FPS cap is removed), not
  locked to a fixed 60. On a 60 Hz display it runs at a stable 60.
- Log file: `/data/bb-unlock.log` on the console. On-screen notifications
  mirror the important steps.

Original upstream project: `illusionyy/libhijacker-game-patch`. Its patch
tables (Lance McDonald's FPS table etc.) are reused here; its daemon
application is not — see section 3 for why.

---

## 2. The 14.xx firmware series — and 14.23 specifically

### 2.1 What "14.xx" means

PS5 system software versions look like `14.23`: `14` is the major series,
`23` is the revision inside that series. The 14 series (14.00, 14.10, 14.20,
14.22, 14.23, 14.40, 14.42 …) came after the well-known 13.60. Every firmware
revision changes kernel internals — structure offsets, security checks,
memory protections — so homebrew that worked on 13.60 does **not**
automatically work on 14.23, even if it still "loads".

### 2.2 What changed that matters for payloads like this one

Four concrete changes on 14.xx (observed/used during this project):

1. **Kernel offsets moved.** Payloads that read kernel structures (process
   lists, module lists) use hardcoded offsets per firmware. The old
   libhijacker project only had offsets up to **FW 4.51** — on 14.23 it reads
   garbage and fails silently. The modern `sdk-nxg` ships ready offsets for
   the whole 14.x line (14.00 through 14.42), which is why this payload is
   built with it.
2. **Code pages became execute-only from 14.00.** On 14.00+ you generally
   cannot *read* a game's code pages directly; reads/writes go through the
   kernel debugger interface (`mdbg`) with a direct-map fallback. The SDK
   function `kernel_proc_copyin` / `kernel_proc_copyout` handles exactly
   this, which is why the payload uses them instead of raw memory access.
3. **The ELF loader transfer limit is small on 14.23.** Payloads are sent to
   elfldr (port 9021) through a limited-size transfer; in practice files must
   stay **under ~120,000 bytes**. This project's builds are 115,952 bytes and
   `build.sh` refuses anything ≥ 120,000. This single limit rules out most
   ready-made 13.60 tools (section 4).
4. **Entry point must be 0.** On 14.23 the loader jumps to entry `0x0` of the
   received image. The SDK's default link order puts the C runtime start
   (`_start`) *after* your code, so `main` lands at 0 and the console crashes
   before any of your code runs. The fix used here: compile to an object file
   and link manually with `crt1.o` **first**. `build.sh` verifies
   `entry == 0x0` for every variant and fails the build otherwise.

### 2.3 Where 14.23 sits

- 14.23 is jailbreakable in this setup via **NexHEN** (elfldr-nxg listening on
  9021 + kstuff), the same delivery family as the user's BrowserPS5 payload.
- It is **newer** than 13.60, so tools "tested on 13.60" are unproven here —
  and, due to the size limit, most cannot even be transferred.
- Some projects claim 14.42 support (e.g. NeoEnabler's header line), but
  claims are not tests: NeoEnabler is *tested* on 13.20/13.60 only, and its
  14.xx offsets exist for 14.42, not 14.23. Treat any "supports 14.xx" claim
  as unproven until someone runs it on that exact firmware.

---

## 3. Why the old project could not work on 14.23

The original `libhijacker-game-patch` is a large daemon project built on the
old `ps5-payload-sdk v0.50`. On 14.23 it fails at three independent layers —
any one of them is fatal:

| Layer | Problem on 14.23 | Consequence |
|---|---|---|
| Kernel offsets | Hardcoded offsets stop at FW 4.51 | Process/module enumeration reads wrong addresses → finds nothing |
| C runtime (CRT) | Old CRT crashes before `main()` on 14.23 | Payload dies instantly, no notification, no log |
| Size | `daemon.elf` is ~130–147 KB | Exceeds the 14.23 elfldr limit → transfer fails/truncates |

This is why the fix was **not** "update a few offsets" but a rewrite as a
small one-shot payload on the modern `sdk-nxg`, following the same build
pattern as the user's BrowserPS5 boot payload (crt1 first, entry 0x0).

---

## 4. Why ready-made 13.60 payloads cannot be used on 14.23

All of these were checked against their official READMEs/releases:

| Project | Official firmware statement | Binary size | Verdict for 14.23 |
|---|---|---|---|
| `eladharels/ps5-60fps` (fps60) | "Firmware up to 13.60 works with the Relapse exploit" | `fps60.elf` = 448,008 bytes | ❌ Too big for 14.23 elfldr; 13.60-only |
| `gasb07/NeoEnabler` | Tested on 13.20 and 13.60; 14.xx offsets only for 14.42 | `neo-manager.elf` = 359,208 bytes | ❌ Too big; 14.23 unproven |
| `illusionyy/ps-patch-system` | "Confirmed working: PS5 3.00 – 12.70" | loader 1,760,360 / bundle 7,966,784 bytes | ❌ Far too big; old firmware range |

**But their methods are gold.** fps60's *patcher method* (resolve every
address first, read-before-log every line, apply at game start, pattern-scan
for masked writes) is exactly what v3+ adopted — reimplemented inside our
115,952-byte payload, which fits 14.23 and uses sdk-nxg's 14.xx offsets.
NeoEnabler contributed the real Kyo 1440p table for the 2K variant.

---

## 5. How the working payload works (v5 architecture)

```
send elf ──► payload starts ──► notify "v5 started", open /data/bb-unlock.log
     │
     ▼
watcher polls every 100 ms (180 s budget):
  sysctl KERN_PROC  → pid + process name (ki_comm)
  sceKernelGetAppInfo(pid) → title id        ┐
  sceSystemServiceGetAppIdOfRunningBigApp()  ├─► identify Bloodborne process
  sceSystemServiceGetAppTitleId(id)          ┘   (fallbacks: sole eboot.bin)
     │
     ▼  game process found AND its eboot.bin module is loaded
module base = kernel_dynlib_handle/mapbase (manual dynlib walk fallback)
     │
     ▼
GATE 1: bytes at base start with "/libexec/ld-elf." AND module size sane
GATE 2: APP_VER == "01.09"  (param.sfo via appmeta paths, else /app0 fallback)
     │  any gate fails → REFUSE all writes, notify, exit. Nothing is written.
     ▼
apply tables line by line (fps60 style):
  read current bytes → log them → skip if already patched
  → write → log result → STOP table immediately on any failure
     │
     ▼
notify success/failure + full log in /data/bb-unlock.log
```

Key details, because each one was learned from a real failure (section 6):

- **Detection** uses `sysctl` + `sceKernelGetAppInfo` + the SystemService
  "running big app" title, with "the only `eboot.bin` process" as last
  resort. It never trusts one signal alone.
- **Base address**: PS5 `eboot.bin` modules begin with the interpreter string
  `/libexec/ld-elf.so.1` at mapbase — the ELF header is *after* it. On the
  test console: base `0x400000`, size `0x56d4000`. Checking for ELF magic at
  offset 0 is therefore **wrong** (that was the v3 bug).
- **Addresses in tables** are stored relative to the classic no-ASLR base
  `0x400000`; the real address is `text_base + (table_offset − 0x400000)`.
- **Writes** go through `kernel_proc_copyin` (mdbg first, direct-map
  fallback for 14.00+ execute-only pages). No process suspend/kick is used —
  fps60 writes directly too.
- **Idempotent**: a line already holding the patch bytes is skipped, so
  re-sending the payload against a running, already-patched game is safe.
- **Title IDs** (all regions, game ver 01.09): CUSA00900, CUSA00207,
  CUSA00208, CUSA00299, CUSA01363, CUSA03014, CUSA03023, **CUSA03173**
  (the confirmed test unit), CUSA03179.
  Note: `sceKernelGetAppInfo` returns only the numeric part (e.g. `03173`);
  the full `CUSA03173` form comes from SystemService. The code handles both.

---

## 6. Version history v1 → v5: what happened and why

### v1 — "game not found" (detection broken)

- **Symptom on console:** payload started (`Bloodborne unlock payload
  started`), then forever `game not found - launch Bloodborne, then resend`,
  while Bloodborne was visibly running at 29.95 FPS.
- **Cause:** v1 enumerated PIDs with a raw `mdbg PROCESS_LIST` call *without*
  raising the caller's authid first (the SDK's own helpers temporarily raise
  authid; v1's raw call didn't), then asked `kernel_dynlib_handle` per PID
  and silently skipped failures. On 14.23 it matched nothing.
- **Lesson:** never enumerate processes with raw syscalls that need
  privileges you haven't raised; use the proven sysctl/AppInfo method.

### v2 — detection fixed, but blind writes crashed the game

- **Symptom:** `Bloodborne: FPS unlocked + patches applied (v2)` appeared,
  then the game died with SIGSEGV (`fault address: 0x148`) when returning to
  it. All three variants (native / 2K / 1080p) crashed the same way.
- **What v2 did right:** sysctl + AppInfo + big-app detection (copied from
  fps60 and the sdk-nxg `list_processes` sample) found the game instantly.
- **What v2 did wrong:** wrote every table line blindly — no read-before, no
  verification that the base was correct, no "already patched" skip, and the
  version gate only *warned* when SFO couldn't be read. The log later proved
  the base was actually correct (`0x400000`), so the crash came from writing
  that table set onto a long-running game with no per-line evidence.
- **Lesson:** a patcher must prove, per line, what it overwrote — otherwise
  a crash is undebuggable. This produced v3's design.

### v3 — safety gates, but the ELF gate itself was wrong

- **Symptom:** `BB unlock v3: safety gate refused` before any write (no
  crash — the gate saved the game).
- **Cause:** v3's Gate 1 demanded ELF magic (`\x7fELF`) at module base 0.
  On PS5, offset 0 of `eboot.bin` is the string `/libexec/ld-elf.so.1`.
  The log line `eboot first16: 2f 6c 69 62 65 78 65 63 2f 6c 64 2d 65 6c 66 2e`
  (= `/libexec/ld-elf.`) proved the base was right and the check was wrong.
- **Lesson:** verify against the *platform's real* module layout, not the
  generic ELF layout you expect from a PC.

### v4 — ld-elf gate fixed, but SFO reader still broken (two bugs)

- **Symptom:** Gate 1 passed (`gate1 OK: ld-elf interpreter…`), then
  `sfo CUSA03173 APP_VER=? rc=-1` → refused. Nothing written, no crash.
- **Cause 1:** the `/app0` fallback reader existed in code but was **never
  called** — the gate returned failure right after the appmeta attempt.
- **Cause 2:** both SFO readers indexed the entry table at `buf + 0x20`.
  The real SFO header is **20 bytes (0x14)**: magic@0, key-table offset@8,
  data-table offset@12, entry count@16, then 16-byte entries from +20.
  (fps60's parser confirms: `buf + 20 + i*16`.) With the wrong offset every
  parse misses APP_VER → `rc=-1` forever, on every path.
- **Lesson:** a fallback that isn't wired in doesn't exist; and parse
  offsets must be checked against a reference parser, not memory.

### v5 — both SFO bugs fixed → WORKING on real 14.23 hardware

- Index offset corrected to `buf + 20` in both readers; `/app0/sce_sys/param.sfo`
  fallback actually invoked.
- **Result (confirmed by the user on hardware):** gates pass, FPS table
  applies, Bloodborne runs at a stable **60 FPS**. This is the current
  `main`.
- Cross-check done the same day: our 128-line FPS table is **identical**
  (addresses and values) to Lance McDonald's "60 FPS (With Deltatime)" entry
  in NeoEnabler's Bloodborne XML — 0 missing, 0 extra, 0 differing.

### About "FPS unlocked" vs "locked to 60"

The table removes the game's 30 FPS cap (and the original 1/60 float-lock
block was deliberately excluded). What you *see* is bounded by your display:
60 Hz TV → stable 60. The `full` variant additionally removes VSync, which
can allow >60 on a 120 Hz display but carries game-speed/physics risks
(Bloodborne ties some logic to frame rate; Lance's notes warn about a
softlock in Laurence's cinematic — disable the patch to pass it). The
proven-safe point is the FPS-only build at stable 60.

---

## 7. The files in this fork

```
README.md                      ← you are here (full reference)
LICENSE.txt                    ← upstream license (keep it)
.github/workflows/
  build-bb-unlock.yml          ← builds all variants on push to main / manual run
  cmake.yml                    ← leftover upstream workflow (does nothing useful now)
payload-14.23/
  bb_unlock.c                  ← the payload source (v5, ~820 lines)
  build.sh                     ← builds 4 variants, enforces entry==0x0 and <120000 bytes
  README.md                    ← short copy of the top-level summary
```

The old libhijacker daemon tree (daemon, libhijacker, include, extern,
shellcode, spawner, stubber, ftp, crt, test_elf, data, old build scripts)
was **deleted** in v3: it cannot run on 14.23 (section 3) and only confused
contributors. Git history still contains it if ever needed.

---

## 8. Variants you can download

From the GitHub Actions artifact **`Bloodborne-109-unlock-14.23`**:

| File | Contents | When to use |
|---|---|---|
| `bb_unlock.elf` | FPS table only (128 writes) | **Default. Proven on 14.23.** Start here. |
| `bb_unlock_full.elf` | + skip-logos/DLC unlock, motion-blur off, chromatic-aberration off, no-VSync | Want the extras; native resolution. No-VSync = >60 possible on 120 Hz, with softlock/physics caveats |
| `bb_unlock_2k.elf` | full + Kyo 1440p table (67 fixed writes + 5 pattern-scanned) | Want 2560×1440. That patch was written for PS4-Pro-mode presentation — first run is the test; if the picture breaks, reboot and use `bb_unlock.elf` |
| `bb_unlock_1080p.elf` | FPS table + two-word 1920×1080 change | Middle ground if 2K misbehaves |

All four: 115,952 bytes, entry `0x0`, built by GitHub Actions from this repo.

---

## 9. How to use it on your console

1. Jailbreak with **NexHEN** (elfldr-nxg listening on port 9021, kstuff loaded).
2. Send **one** `.elf` from the artifact to `PS5_IP:9021` — raw TCP, same
   sender you use for BrowserPS5 (e.g. Payload Manager or `socat`).
3. **Then launch Bloodborne** (within 180 s). The payload is a watcher: it
   waits for the game to *start* and patches once at startup. Sending it
   while the game already runs also works (it detects the running process),
   but launch-after-send is the tested path.
4. Watch notifications: `v5 started` → `waiting... launch Bloodborne` →
   `FPS unlocked + patches applied (v5)` (or a refusal/error message).
5. Full evidence trail: `/data/bb-unlock.log`. Each run appends a block
   starting with `bb-unlock v5 starting …`. If anything goes wrong, send
   the **last** such block — it contains the detected process, base, gate
   results, and the before-bytes of every single write.

Rebooting the console removes all patches (memory only). Re-send the elf
after each boot if you want it again.

---

## 10. Troubleshooting: if this happens → do that, because…

| Symptom | Cause | Do this |
|---|---|---|
| Nothing happens at all on send (no notification) | elfldr not listening, wrong IP/port, or file ≥120000 bytes / entry ≠ 0 (can't happen with our builds — `build.sh` rejects them) | Confirm NexHEN is up and you sent to port 9021; re-download from the artifact, don't rename/recompress the file |
| `waiting... launch Bloodborne now` forever | Game not launched within 180 s, or launched a different title | Launch Bloodborne 1.09 (title screen is fine); if it times out, re-send the elf and launch again |
| `game not found` / timeout | Detection failed: game version ≠ 01.09, different region title not in list, or game still loading when watcher gave up | Check the log's `scan:` line (process count, big-app title, eboot count); update game to 1.09; launch from title screen and wait a few seconds before judging |
| `safety gate refused` | A gate failed → **nothing was written** (by design). Log says which: ld-elf string mismatch, implausible module size, or APP_VER ≠ 01.09/unreadable | Read the `GATE FAIL:` line. Wrong version → update game to 1.09. Unreadable SFO → send the log block; do **not** bypass the gate by editing it out without understanding why it fired |
| `patched with errors` / table aborted at line N | Read-before failed or a write failed at that line; later lines were **not** written | Send the log block. The `was=` bytes at the failing line usually reveal why (wrong version → bytes differ everywhere; protected page → read/write errno) |
| Game crashes right after patch notification | A write in the applied set is bad for this exact build/region (the v2 failure mode) | Reboot console (clears patch). Re-try with `bb_unlock.elf` (smallest table). Send the log block — read-before bytes show exactly what was overwritten |
| FPS still 30 after "applied" | Patch applied but game reads its frame setting before our write on this boot, or display is 30 Hz | Restart the **game** (close → launch) with payload sent first; check TV refresh settings |
| Picture broken / wrong resolution after 2K | Kyo 1440p patch expects PS4-Pro-mode presentation; on plain back-compat it may misbehave | Reboot, use `bb_unlock.elf` or `bb_unlock_1080p.elf`. The 2K table is the least-proven piece — treat first run as a test, at the title screen |
| Softlock in Laurence cinematic / QTE chapter (full variant) | Known Lance-patch side effect at unlocked FPS | Close game, reboot, use FPS-only build to pass that part (notes travel with the patch upstream) |
| Log missing / empty | Payload never got to open `/data/bb-unlock.log` (crashed very early, or send failed) | Check notifications first; if `v5 started` never appeared, the elf never ran — go back to row 1 |

| Sound effects missing / quiet (hits, rolls, footsteps) with patch on | Known Lance-patch side effect: applying the table while the game is still initializing audio breaks event SFX. Works fine without patch | Use **v6** (15s audio-init delay). If SFX still break: one clean boot **without** patch → load save → quit to main menu → close game **normally** (don't force-kill) → then patched boot. Changing audio language in settings also forces audio reload |
| Must resend payload after closing/reopening the game | v5 exited after one apply (one-shot). Fixed in v6 | Use **v6**: send **once per console boot**, keep it resident. It re-arms automatically on every launch. Don't send it twice |

| Game crashes right after patch (v6 crash loop) | v6's 15s audio delay moved writes into mid-gameplay (hot code); game died after 128/128 good writes and the watcher re-patched every relaunch | Use **v7**: no delay, applies at game start like proven v5. Crash guard: if the game dies <60s after a good apply, auto-patch turns OFF for that boot (reboot + resend to retry). Always launch game from title screen right after sending |

General rule: **the log block is the diagnosis.** Notifications tell you
*that* something happened; the log tells you *what*, line by line.

---

## 11. How to add a new patch (step by step)

Use this when you already have patch bytes (e.g. from an upstream XML in
`illusionyy/PS-Game-Patch`, or your own reverse-engineering) and want them
in this payload.

1. **Get the exact bytes and addresses.** From the upstream XML entry for
   your title/version, note every `<Line Type="bytes" Address="…" Value="…"/>`.
   Addresses there use the no-ASLR convention (base `0x400000`) — same as our
   tables. `mask` lines become pattern-scan entries (see step 3).
2. **Add a table in `bb_unlock.c`** next to the existing ones, same shape:
   ```c
   static const bb_patch_t g_my_patch[] = {
       { 0x01234567, (const unsigned char[]){0xeb,0x16}, 2 },
       /* …one entry per line… */
   };
   static const unsigned g_my_patch_count = sizeof(g_my_patch)/sizeof(g_my_patch[0]);
   ```
   `{ offset, bytes, length }` — length must match the byte array exactly.
3. **Pattern (mask) lines**, if any: follow the `g_maskN_pat/wild/val`
   pattern in the 1440p section — pattern bytes, wildcard mask (0 = must
   match), replacement value, and the `Offset` from the XML. The existing
   `scan_pattern`/`apply_masks_checked` machinery handles the rest.
4. **Wire it into `main()`** in the variant chain, *after* the FPS table,
   using the checked applier so it inherits read-before logging and
   abort-on-failure:
   ```c
   else if (apply_table_checked(target, text_base, g_my_patch, g_my_patch_count, "my-patch") != 0) rc = 1;
   ```
   Keep the `else if` chain: tables apply in order and stop at the first
   failure, so a bad new table can't corrupt state silently.
5. **Decide which variant(s) include it.** FPS-only (`BB_RES_MODE=0`) must
   stay minimal — it's the proven safe fallback. Put new/risky tables in
   `full`/`2k` first; promote only after a hardware test.
6. **Mind the size budget.** Current build: 115,952 / <120,000 bytes. A big
   new table (the 736-byte 1440p write is the cautionary example) can push
   you over. `build.sh` will fail loudly — that's the signal to slim down
   (e.g. store repeated `0x90` runs as separate 1-byte lines like the FPS
   table does, instead of long arrays).
7. **Commit and push to `main`** (or run the workflow manually). GitHub
   Actions builds all variants; download the artifact and test on hardware.
8. **Test order:** (a) title screen, FPS-only unaffected; (b) your new
   variant; (c) check `/data/bb-unlock.log` — every line should show
   plausible `was=` bytes and `write=0`. If a line's `was=` looks like
   garbage, your address/base assumption is wrong for that build — stop
   and fix the table, don't ship-and-hope.
9. **Update this README's variant table** with what you added and its
   test status. Honesty in the table is what makes the next person's
   debugging fast (see v1–v4 above).

For a brand-new *game* (not Bloodborne): also add its title IDs to
`is_bb_title()` (rename appropriately), confirm the no-ASLR base convention
for its `eboot.bin`, and re-check Gate 1 expectations (module name is still
`eboot.bin` for PS4 titles; native PS5 titles differ — the watcher finds
`eboot.bin` specifically).

---

## 12. How to add a whole new payload app

Use this when you want a new standalone tool (not just a patch table) —
e.g. a settings app, a different game's unlocker, or a utility.

1. **Create `payload-14.23/<name>.c`** (or a new folder `payload-14.23/<app>/`
   if it grows). Start from `bb_unlock.c` as the template: it already has
   the proven skeleton — notify, log file, sysctl process list, AppInfo,
   module-base resolution, strict gates, checked writes.
2. **Keep the non-negotiables:**
   - Entry `0x0` via manual link (crt1 first) — copy the link step from
     `build.sh`; don't use plain `prospero-clang` linking.
   - Size < 120,000 bytes; strip the binary.
   - Link libs: `-lc -lkernel_web -lSceLibcInternal -lSceNet`, plus
     `-lSceSystemService` if you use big-app detection.
   - Log everything important to `/data/<your-name>.log`; notify start and
     result. Future-you debugging a crash needs that log.
3. **Add a `build_one` line** (or a `build.sh` block) producing
   `<name>.elf`, and add it to the `sha256sum` line.
4. **Update `.github/workflows/build-bb-unlock.yml`** only if paths change;
   it already triggers on `payload-14.23/**` pushes to `main` and uploads
   the whole dist folder as the artifact. New files in `dist/` are picked
   up automatically (`path: ${{ runner.temp }}/dist/*`).
5. **Build via GitHub Actions** (push to `main` or manual workflow run),
   download the artifact, verify entry/size, then hardware-test:
   title-screen first, log review second, gameplay third.
6. **Document it here**: add a section under "Variants" (or its own
   section) — what it does, firmware tested, game version required, known
   risks, and the exact log path. Undocumented payloads become v1-style
   mysteries within a month.
7. **Version your changes in the source header comment** (like v1→v5 above):
   what changed, what symptom it fixes, what evidence proved it. This
   changelog-in-code is the single most valuable debugging asset this
   project has — the v5 fix was found by reading it.

Common pitfalls for new apps on 14.23 (all learned the hard way here):
raw syscalls without authid (v1), assuming ELF magic at module base (v3),
unwired fallbacks and wrong parse offsets (v4), blind writes (v2), and
exceeding the elfldr size limit (section 4).

---

## 13. The build system (GitHub Actions only)

- Trigger: push to `main` touching `payload-14.23/**` or the workflow, or
  manual *Run workflow* (`workflow_dispatch`).
- Runner installs LLVM 20, clones `ps-payload-dev/sdk-nxg`, installs it with
  `NO_SETENV=1 make ps5 clean install`, then runs
  `bash payload-14.23/build.sh "$RUNNER_TEMP/dist"`.
- `build.sh` compiles `bb_unlock.c` four times with different
  `-DBB_RES_MODE` values, links each with `crt1.o` first, strips, and
  **fails the build** if entry ≠ `0x0` or size ≥ 120,000.
- Artifact: `Bloodborne-109-unlock-14.23` (the 4 elfs + `SHA256SUMS.txt`),
  retention 90 days.
- Local builds are possible for *checking* (`PS5_PAYLOAD_SDK=<sdk> bash
  payload-14.23/build.sh`), but the deliverable is always the GitHub
  artifact — hashes differ by build path, and the artifact is the
  reproducible, shareable truth.

---

## 14. Limits, safety, and honesty notes

- **Hardware-tested:** FPS-only variant on one real PS5, FW 14.23,
  CUSA03173, Bloodborne 1.09 → stable 60 FPS (2027-01-01).
- **Not yet hardware-tested:** `full`, `2k`, and `1080p` variants on 14.23.
  They share the proven detection/gate/write machinery, but their extra
  tables are first-run tests. The 2K table additionally assumes
  PS4-Pro-mode presentation semantics.
- **Memory-only:** nothing on disk changes; reboot = clean state. Worst
  realistic outcome of a bad patch is a game crash → reboot console.
- **Offline play only.** Modifying a running game's memory during online
  play can flag accounts. Don't.
- **Your network:** the ELF loader on 9021 is reachable by anything on your
  LAN. Don't port-forward it.
- **Firmware truth:** "supports 14.xx" claims by other projects are not
  evidence. This project claims exactly what was tested: **14.23** (the
  sdk-nxg offsets it uses cover the 14.x line, but only 14.23 was run).

---

## 15. Credits and sources

- **illusionyy/libhijacker-game-patch** — upstream project; FPS/preamble
  patch tables (`DoPatch_Bloodborne109`), Lance McDonald's FPS table.
- **eladharels/ps5-60fps** — the patcher method adopted in v3+ (resolve-all,
  read-before, apply-at-start, pattern scan) and SFO/title-path references;
  tested there on FW 13.60.
- **gasb07/NeoEnabler** — Kyo's 1440p resolution table for the 2K variant;
  cross-check source for the FPS table.
- **ps-payload-dev/sdk-nxg** — modern SDK with 14.xx kernel offsets; build
  toolchain for this payload and for the user's BrowserPS5 boot payload.
- **NexHEN / elfldr-nxg + kstuff** — the 14.23 jailbreak and ELF loader this
  payload is delivered through (port 9021).
