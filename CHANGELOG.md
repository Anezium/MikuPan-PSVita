# Changelog

All notable changes to **Project Zero (Fatal Frame) for PS Vita** (`PZEROEU01`) are documented here.

## v1.1.1 Beta (`APP_VER 01.11`)

- **New borderless LiveArea ("Affiche pure" `ad0`):** Replaces the default Sony silver frame (`a1`) with a clean full-bleed cinema background and a centered clickable **Project ZERO** logo that launches the game directly (`psla:eboot`). Validated on PS Vita firmware 3.74.
- Includes all fixes and features from **v1.1.0 Beta** (3D/2D LRU VRAM eviction fixing the 1–5 FPS slowdown, Night 1 mirror 30 FPS fix, and native PlayStation auto-updater).

### Upgrade notes (`a1` → `ad0` LiveArea)

- **Updating from v1.00 Beta (or v1.1.0 Beta):** Install `Project-Zero-EU-25th.vpk` with **VitaShell** over the existing `PZEROEU01` bubble. Switching LiveArea style from `a1` to `ad0` requires VPK promotion (`ScePromoterUtil`) so the PS Vita refreshes `ur0:shell/db/app.db` and removes the old silver frame.
- No changes to `ux0:data/MikuPan/` (`data.zip`, `IMG_TEX_EU.BIN`, saves, album photos, settings, or the optional Japanese audio pack) are required.
- Future code, shader, and resource updates (`v1.1.2+`) install directly from the title screen via the PlayStation auto-updater.

## v1.1.0 Beta (`APP_VER 01.10`)

- **Fixed permanent 1–5 FPS slowdown after ~20 minutes / cutscenes:** Added unified LRU texture eviction across the 3D and 2D GPU texture caches with proactive, stall-free CDRAM/LPDDR headroom management and strong CDRAM preference for render/depth targets. Prevents VRAM exhaustion and `sceGxmFinish` sync-stall loops during long sessions, room transitions, and FMVs in both 30 FPS and 60 FPS (Experimental) modes.
- **Fixed Night 1 mirror slowdown:** Optimized lighting evaluation and mirror rendering so the mirror scene holds a locked 30 FPS at native 960 × 544 resolution (and ~45 FPS in 60 FPS Experimental mode) while keeping the reflection and lighting intact.
- **Native PlayStation in-game auto-updater:** Checks public GitHub releases at launch and presents a native Vita dialog (`sceMsgDialog`) showing version, download size, and a short summary of release notes before downloading, verifying SHA-256, installing with automatic rollback on failure, and restarting. Can be toggled off in **Settings → Special → Check for Updates**.

### Upgrade notes

- Players on **v1.00 Beta** need to install this VPK manually once over the existing `PZEROEU01` bubble using VitaShell.
- No changes to `ux0:data/MikuPan/` (`data.zip`, `IMG_TEX_EU.BIN`, or the optional Japanese audio pack) are required. Saves, album photos, and settings are preserved.
- Future updates (`v1.1.1+`) can be installed directly from the title screen.

## v1.00 Beta (`APP_VER 01.00`)

- Initial public European release (`PZEROEU01`) at native 960 × 544 using the `sceGxm` backend.
- Locked 30 FPS default mode plus **60 FPS (Experimental)** and **Uncapped** options.
- Gyro aiming, five EU languages (EN/FR/DE/IT/ES), optional Japanese audio pack with timed subtitles, mini map, and exploration quality-of-life options.
