# Bloodborne Patch — PS5 FW 14.23

This repository's GitHub Actions workflow builds one file, `bb_unlock.elf`, and uploads it in the artifact **`Bloodborne Patch`**. The supported game version is Bloodborne 1.09; the payload uses the existing FPS-unlock table only. It changes runtime memory and does not modify game files on disk.

## Scope and validation

- The source includes title-ID and game-version checks before writes. A failed safety gate refuses the patch; do not bypass it.
- The only documented hardware report is FPS-only v5 on one PS5 (FW 14.23, CUSA03173, game 1.09). The current v7 output is not thereby validated on another device or title ID.
- No permanent audio fix is verified. The v6 15-second delay was removed in v7 after a reported crash/repatch loop; that does not prove the audio issue is fixed.
- No resolution or anti-aliasing patch is included. The 1440p table was not confirmed in the tested PS5 back-compat mode, and the 1080p option was not verified on 14.23. The researched TAA preset uses ReShade with shadPS4, not a native PS5 ELF.
- Runtime crashes remain possible. Use offline only and do not expose the ELF-loader port to the public internet.

## Build (GitHub Actions only)

Run the `Build Bloodborne Patch (PS5 14.23)` workflow by pushing a relevant change to `main` or using manual dispatch. The artifact contains only `bb_unlock.elf`. The build checks entry point `0x0` and size below 120,000 bytes. Local builds are deliberately refused.

## Use and logs

1. Confirm FW 14.23, Bloodborne 1.09, and that the title ID is supported in `bb_unlock.c`.
2. With NexHEN/elfldr-nxg listening on port 9021 and kstuff loaded, send only `bb_unlock.elf` to `PS5_IP:9021` using your usual raw-TCP sender.
3. Launch the game. v7 is intended to apply its FPS table at game start and watch for later launches; send it once per console boot.
4. Check notifications and `/data/bb-unlock.log`. If the game crashes, reboot to clear the in-memory patch and save the last log block for diagnosis.

Rebooting clears the runtime patch. Treat every device/title combination not listed in the field report as unverified.
