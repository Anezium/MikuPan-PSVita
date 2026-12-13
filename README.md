# Project Zero (Fatal Frame) for PS Vita

**Development branch · v1.0.1 Beta · European edition · `PZEROEU01`**

The download below is still v1.00. This branch adds a fix for the Night 1
mirror and an optional [in-game updater](docs/VITA-UPDATER.md). Install the
first update manually when it is released. Later versions can then be
installed from the title screen.

Explore Himuro Mansion with the Camera Obscura. This unofficial port by
[Anezium](https://github.com/Anezium) runs directly on PS Vita at **960 × 544**.
It builds on [MikuPan](https://github.com/Mikompilation/MikuPan) and
[Himuro](https://github.com/Mikompilation/Himuro) by the Mikompilation team.

[Download v1.00 Beta](https://github.com/Anezium/MikuPan-PSVita/releases/tag/v1.00-beta) · [Install](#installation) · [Japanese voices](#japanese-voices-and-movies) · [Controls](#controls) · [Report a problem](#beta-testing)

<p>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/camera-obscura.png" alt="A spirit caught in the blue ring of the Camera Obscura"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/armor.png" alt="Miku shines her flashlight between two suits of armor"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/himuro.png" alt="Miku beside a torn screen in the Entrance Hall"></a>
  <a href="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png"><img width="49%" src="https://raw.githubusercontent.com/Anezium/MikuPan-PSVita/media/screenshots/final-shot.png" alt="The final hit in Mission 01 deals 120 damage"></a>
</p>

*Captured on a PS Vita. [View all eight screenshots](https://github.com/Anezium/MikuPan-PSVita/tree/media/screenshots).*

## What’s new

- **Native 960 × 544.** The 3D scene now fills the Vita screen at its native
  resolution. The Vita renderer uses `sceGxm` directly. The VPK includes
  all 60 compiled shaders.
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
- **Performance fixes.** The renderer reuses more of the scene during photo
  review and transitions to black and white. Audio mixing blocks the game
  less often during combat. The beta also includes the upstream room item fix.

## Installation

You need your own European PS2 copy of **Project Zero** (`SLES-50821`).
Only the European edition is supported as the base game. Allow **5 GB** on
the Vita, or **7 GB** with the optional Japanese pack.

**Already playing the EU port?** Back up `ux0:data/MikuPan/` with your saves,
album and settings. If you already have working EU data, install the new VPK
with VitaShell. It keeps your current frame rate selection.

1. Download [Project-Zero-EU-25th.vpk](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.00-beta/Project-Zero-EU-25th.vpk)
   for the Vita and [VitaDataKit-EU-25th.zip](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.00-beta/VitaDataKit-EU-25th.zip)
   for your computer. The [installation guide](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.00-beta/INSTALL.md)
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

**Night 1 mirror.** The original v1.00 release dropped to 17–20 FPS in
the hallway. The [mirror fix tested on Vita](docs/V30-PERFORMANCE.md#local-mirror-fix-after-v100-beta)
held 29.97 FPS against the glass with both the EU and Japanese audio packs.
Experimental mode averaged 36.23 FPS there with Japanese audio.

We tested selected rooms, photos and cutscenes on hardware and cleared
Mission 01 in Battle Mode. A full story run is still pending, including
checks of every puzzle, boss, ending and save point. Keep backup saves.

When reporting a problem, include the night, room, language, Japanese audio
setting, frame rate mode and what happened. The log is at
`ux0:data/MikuPan/logs/boot.log`.

## Source and credits

[Download the matching source](https://github.com/Anezium/MikuPan-PSVita/releases/download/v1.00-beta/Project-Zero-EU-25th-Source.zip) or [browse the release tag](https://github.com/Anezium/MikuPan-PSVita/tree/v1.00-beta).
The archive contains the Vita and engine sources, `REBUILD.md` and the
hardware test results in `docs/V30-PERFORMANCE.md`.

Thanks to **Mikompilation** for [Himuro](https://github.com/Mikompilation/Himuro),
the matching PS2 decompilation, and [MikuPan](https://github.com/Mikompilation/MikuPan),
the native engine that made this port possible. [PS Vita port by Anezium](https://github.com/Anezium/MikuPan-PSVita).

[GNU AGPL-3.0](https://github.com/Anezium/MikuPan-PSVita/blob/main/LICENSE) ·
[Attribution notice](https://github.com/Anezium/MikuPan-PSVita/blob/main/NOTICE).
When distributing the VPK, provide the corresponding source, including the
matching engine and build scripts. Game data comes from your own discs.
