# Project Zero (Fatal Frame) for PS Vita

**v1.2.0 Beta · European edition · `PZEROEU01`**

Explore Himuro Mansion with the Camera Obscura. This unofficial port by
[Anezium](https://github.com/Anezium) runs directly on PS Vita at **960 × 544**.
It builds on [MikuPan](https://github.com/Mikompilation/MikuPan) and
[Himuro](https://github.com/Mikompilation/Himuro) by the Mikompilation team.

[Download v1.2.0 Beta](https://github.com/Anezium/MikuPan-PSVita/releases/tag/v1.2.0-beta) · [Changelog](https://github.com/Anezium/MikuPan-PSVita/blob/v1.2.0-beta/CHANGELOG.md) · [Install](#installation) · [Japanese voices](#japanese-voices-and-movies) · [Controls](#controls) · [Report a problem](#beta-testing)

<p>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png" alt="A spirit caught in the blue ring of the Camera Obscura"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png" alt="Miku shines her flashlight between two suits of armor"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png" alt="Miku beside a torn screen in the Entrance Hall"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png" alt="The final hit in Mission 01 deals 120 damage"></a>
</p>

*Captured on a PS Vita. [View all eight screenshots](https://github.com/Anezium/MikuPan-PSVita/tree/media/screenshots).*

## What’s new

- **Native 960 × 544 + Runtime 3D Resolution (v1.2.0).** The 3D scene fills
  the Vita screen at its native resolution by default using `sceGxm` directly
  (70 compiled shaders: 60 in the VPK + 10 embedded in `eboot.bin`). In
  **Settings → Display → 3D Resolution**, you can switch live between **Native
  (960 × 544)**, **Balanced (768 × 448)**, **Performance (672 × 384)**, and
  **Compact (576 × 320)** while keeping the HUD crisp at 960 × 544.
- **Opt-in Dynamic Shadows (v1.2.0).** Enable Miku's projected silhouette
  shadow in **Settings → Display → Dynamic Shadows** (**Off** / **Low 128px** /
  **High 256px**). Uses a zero-split pre-scene pass (`3` GXM scenes/frame).
- **Mirror, FMV & grading optimizations (v1.2.0).** Half-resolution
  tile-aligned mirror target + dedicated 3-spotlight shaders raise the Night 1
  hallway mirror to **~55.5 FPS** in 60 FPS Experimental mode; GPU YUV420p FMV
  decoding cuts movie VRAM from 5.47 MiB to 2.05 MiB at 59–60 FPS; dedicated
  float32 gamma/brightness/contrast shader and parallel monochrome light
  prepass keep frame pacing smooth.
- **30 FPS by default.** Gameplay targets 60 updates per second at normal
  speed. Try **60 FPS (Experimental)** in **Settings → Display → Frame Rate**.
  It can catch up after a missed refresh. Both modes use the same resolution.
  **Uncapped** ties game speed to frame rate.
- **Gyro aiming.** Enable **Settings → Controls → Gyro Aiming**. Use the
  stick for a quick turn and tilt the Vita to line up a shot. You can adjust
  sensitivity, choose yaw or roll, and invert either axis.
- **Five languages and optional Japanese audio.** Choose English, French,
  German, Italian or Spanish at startup. Your menus and subtitles keep that
  language when you turn on Japanese audio.
- **Exploration and photos.** In **Settings → Game**, try the mini map,
  improved movement collisions, numbered buttons for door puzzles or PNG
  copies of album photos. You can also keep the finder raised during
  apparitions.
- **Performance & stability fixes (v1.1.0).** Unified 3D/2D LRU texture
  eviction keeps VRAM bounded during long sessions and cutscenes, fixing the
  1–5 FPS drop after ~20 minutes. The Night 1 mirror now holds a locked 30 FPS
  at native 960 × 544. The renderer also reuses more of the scene during photo
  review and monochrome transitions, audio mixing stalls less during combat,
  and the upstream room item fix is included.
- **In-game PlayStation auto-updater & borderless LiveArea (v1.1.x).** Checks
  GitHub releases at launch and shows a native Vita update dialog with release
  notes, SHA-256 verification and automatic rollback (toggle in **Settings →
  Special → Check for Updates**). Includes a clean borderless `ad0` LiveArea.
  See [updater guide](https://github.com/Anezium/MikuPan-PSVita/blob/v1.2.0-beta/docs/VITA-UPDATER.md).

## Installation

You need your own European PS2 copy of **Project Zero** (`SLES-50821`).
Only the European edition is supported as the base game. Allow **5 GB** on
the Vita, or **7 GB** with the optional Japanese pack.

**Already playing the EU port?** Back up `ux0:data/MikuPan/` with your saves,
album and settings. If you already have working EU data, install the new VPK
with VitaShell. It keeps your current frame rate selection.

1. Download [Project-Zero-EU-25th.vpk](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.2.0-beta/Project-Zero-EU-25th.vpk)
   for the Vita and [VitaDataKit-EU-25th.zip](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.2.0-beta/VitaDataKit-EU-25th.zip)
   for your computer. The [installation guide](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.2.0-beta/INSTALL.md)
   is available in English and French.
2. Extract the kit and install Python 3.10 or later. A texture tool is included
   for Windows x64. On macOS or Linux, install CMake 3.20+ and a C++17
   compiler and use `python3` in place of `py -3`.
3. Open a terminal in the `VitaDataKit` folder. Choose **one** command and
   substitute the paths to your uncompressed ISOs or extracted disc folders.
   Use a new output folder outside the source folders.

   **European game**

   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --out MikuPan
   ```

   **European game with Japanese audio** · also requires Zero Japan (`SLPS-25074`)

   ```sh
   py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --out MikuPan
   ```

4. Copy the generated **MikuPan** folder into **`ux0:data/`**. Check for
   `ux0:data/MikuPan/IMG_HD.BIN`. If you see two nested `MikuPan` folders,
   move the contents up one level. Leave the ISO on your computer.
5. Install the VPK with VitaShell. Open **Project Zero**, choose your language
   and press **START** during the Wanadoo or Tecmo logo to skip both logos.

The kit checks the prepared files. Keep `IMG_HD.BIN`, `IMG_BD.BIN`,
`IMG_TEX_EU.BIN` and all five movie folders together.

## Japanese dialogue, items and documents

Keep your EU data. The EU transition VPK installs `JapaneseText.bin`
on the first launch if the file is missing. Updated EU data packs also
contain the file. Once installed, it stays in `ux0:data/MikuPan/` when
you update to a later version without the installer. To turn it on, go
to **Settings → Special → Japanese Text**, leave Settings and restart.

If you skipped the transition and have an older data pack, you can
generate the file using Python 3.10+ and your complete **Zero (Japan)**
disc (SLPS-25074). Choose an output directory outside the source tree.

```sh
python tools/make_japanese_text.py "Zero (Japan).iso" --out ../MikuPan
```

An extracted disc directory containing the original executable and both
archives works too. The smaller voice pack lacks the font and messages.

1. If using the extractor, copy `JapaneseText.bin` next to `IMG_HD.BIN`, normally
   `ux0:data/MikuPan/JapaneseText.bin`. Leave the EU archives intact.
2. Select your usual language, open **Settings → Special** and enable
   **Japanese Text**. Leave Settings, close the game and start it again.
3. To switch back, disable the toggle and restart. You can use either
   voice track independently.

The option loads the original Japanese messages, glyphs and compatible
menu labels. It keeps the EU layout and draws eight translated button
prompts with the Japanese disc font. Timed subtitles, the port interface
and entries or images without a verified match keep their usual language.
If the file is absent or invalid, the game keeps the EU text. For an
invalid file, move it aside and generate a new one. The extractor never
overwrites a different file.

For source builds, set `MIKUPAN_VITA_JP_SEED:FILEPATH` to a verified
`JapaneseText.bin` in a build directory outside Git. The default is
empty. Leave the disc data and generated include out of source archives.
The transition window covers EU releases 1.2.1 to 1.2.3. Clear the
setting with `-DMIKUPAN_VITA_JP_SEED:FILEPATH=` when reusing the build
directory for 1.2.4 or later. CMake rejects a stale installer from
SFO version `01.24` onward.

## Japanese voices and movies

1. Prepare both discs with the second command above. If you already have
   the EU data, add only `undub/` and `IMG_TEX_EU_UNDUB.BIN` to
   `ux0:data/MikuPan/`. Keep the original `IMG_TEX_EU.BIN`.
2. From the title screen, open **Settings → Special → Japanese Disc**
   and select **Search**. A successful search enables **Japanese Undub**.
3. Leave Settings, close the game and start it again. Choose your usual
   language. To switch back, turn **Japanese Undub** off and restart.

One switch changes the voices, sound effects, movies and Miku’s model.
Movies without a Japanese replacement use the European version. The
credits stay in your chosen language.

## Controls

| Vita input | Action |
| --- | --- |
| Left stick or D-pad | Move |
| Circle | Raise or lower the Camera Obscura, cancel in menus |
| Right stick | Aim with the Modern layout |
| Cross | Search, confirm or take a photo |
| R | Take a photo with the finder raised |
| Triangle | Open the pause menu |
| START | Pause or skip a cutscene |

Use **Settings → Controls** to choose Hold or Toggle for the camera.
Classic uses the left stick for aiming. **D-Pad Film Swap** assigns up and
down to film changes. For gyro drift, use **Recalibrate Gyro** and rest the
Vita on a flat surface for a moment.

## Beta testing

On a PS Vita at 444 MHz CPU and 222 MHz GPU, a 69-second Doll Room test
averaged **29.97 FPS** at the default setting. A second run averaged
**50.75 FPS** in experimental mode. Both averaged about 60 game updates
per second. These samples used the third-person camera. Results vary by
room and action. For consistent timing, start with **30 FPS**.

**Night 1 mirror & long-session stability.** The original v1.00 release
dropped to 17–20 FPS in front of the hallway mirror and could drop to 1–5 FPS
after ~20 minutes when VRAM filled up. In **v1.2.0**, the [mirror & lighting optimizations](https://github.com/Anezium/MikuPan-PSVita/blob/v1.2.0-beta/docs/V30-PERFORMANCE.md#local-mirror-fix-after-v100-beta)
hold **~55.5 FPS** right against the glass in 60 FPS Experimental mode (locked
30 FPS in default mode), Battle Stage 0 runs at **56.4 FPS**, dynamic shadows
(`High 256px`) + Gamma 1.20 hold locked **30.0 FPS** / **59.9 FPS** with zero
mid-frame scene split, and unified 3D/2D LRU texture eviction keeps VRAM
bounded across long room and FMV loops.

We tested selected rooms, photos and cutscenes on hardware and cleared
Mission 01 in Battle Mode. A full story run is still pending, including
checks of every puzzle, boss, ending and save point. Keep backup saves.

When reporting a problem, include the night, room, language, Japanese audio
setting, frame rate mode and what happened. The log is at
`ux0:data/MikuPan/logs/boot.log`.

## Source and credits

[Download the matching source](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.2.0-beta/Project-Zero-EU-25th-Source.zip) or [browse the release tag](https://github.com/Anezium/MikuPan-PSVita/tree/v1.2.0-beta).
The archive contains the Vita and engine sources, `REBUILD.md`, `CHANGELOG.md`
and the hardware test results in `docs/V30-PERFORMANCE.md`.

Thanks to **Mikompilation** for [Himuro](https://github.com/Mikompilation/Himuro),
the matching PS2 decompilation, and [MikuPan](https://github.com/Mikompilation/MikuPan),
the native engine that made this port possible. [PS Vita port by Anezium](https://github.com/Anezium/MikuPan-PSVita).

[GNU AGPL-3.0](https://github.com/Anezium/MikuPan-PSVita/blob/main/LICENSE) ·
[Attribution notice](https://github.com/Anezium/MikuPan-PSVita/blob/main/NOTICE).
When distributing the VPK, provide the corresponding source, including the
matching engine and build scripts. Game data comes from your own discs.
