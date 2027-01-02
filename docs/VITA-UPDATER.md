# Project Zero updates on PS Vita

The Vita updater accepts only Project Zero EU packages for `PZEROEU01`.
The first build with this feature is v1.1.0 Beta (Vita version 01.10).
The original v1.00 Beta needs a manual VPK upgrade. Keep the existing
`PZEROEU01` bubble and install the new VPK over it with VitaShell.

## What players see

After launch, the EU build checks the public GitHub releases in the background.
With Wi-Fi off or GitHub unavailable, you can still play. The game only asks
at the title screen. The native Vita dialog shows both versions, the download
size, and a short summary extracted from the GitHub release notes. The prompt
follows the selected game language. System buttons
and the confirmation key follow the Vita's regional settings. Choose **No**
to keep playing, or **Yes** to install and restart. If automatic restart is
unavailable, reopen the game from LiveArea.
The EU build requests the complete borderless LiveArea on the next launch.
If the Vita refuses the layout change, the original page stays intact.
Install the VPK once over the existing bubble with VitaShell to register
the borderless layout. See [LiveArea updates](../vita/LIVEAREA.md).

To disable future checks, turn off **Settings → Special → Check for Updates**.
The setting persists in `mikupan.ini` under `[vita]` as
`disable_update_check=1`. Re-enable it to check on the next launch.
An enabled check contacts GitHub once per launch without an account or token.
No game files, settings or save data are sent.

## Japanese text during an upgrade

The update replaces the application files under the existing title ID.
It preserves the installed `ux0:data/MikuPan/JapaneseText.bin` and the
`japanese_text` value in the `[gameplay]` section of `mikupan.ini`.

EU releases 1.2.1 through 1.2.3 use one VPK with the verified text pack
inside `eboot.bin`. On first launch the installer writes the missing file,
checks the bytes read back from disk, then renames it into place.
Starting with 1.2.4 the VPK keeps the reader and option and drops the
installer. Players who missed the transition can use the updated data
pack or the text-only ZIP. See the [build instructions](../REBUILD.md#japanese-text-in-the-eu-release).

## Release contract

* Use the public [GitHub releases](https://github.com/Anezium/MikuPan-PSVita/releases)
  of this repository, including prereleases. Drafts are ignored.
* Upload exactly one VPK. Keep the exact name `Project-Zero-EU-25th.vpk` and the title ID `PZEROEU01`.
  Publish only compatible EU packages under this name. The API must provide
  a SHA-256 digest and size for the uploaded asset.
* Bump the EU `VITA_VERSION` in `vita/CMakeLists.txt` and the release audit
  expectation together. The two decimal places are one minor and one patch
  digit. For example, `01.02` maps to `v1.0.2-beta` or `v1.02-beta`.
  Both tag formats also work without `-beta`. For a stable `02.00` release,
  use `v2.0.0` (preferred) or `v2.00` and leave the GitHub prerelease flag off.
  **Shipped clients reject `v2.0`** because the compact form requires two
  digits after the decimal point. Never reuse a number. The highest
  compatible version in the ten most recent releases wins.
* Package the approved LiveArea files. Run
  `python3 -B tools/audit_vita_release.py --release-dir ../release` before publishing.
  Clients on `v1.1.0`/`v1.1.1` expect the original 102-file VPK inventory.
  Keep the 60 standalone GXM shaders in the VPK and embed the other 20
  in `eboot.bin` so all 80 programs fit that inventory. Clients from `v1.2.0`
  also validate changes under `shaders/*.gxp`, `resources/**` and
  `sce_sys/livearea/contents/*`.
* Before uploading, run the [offline upgrade test](../REBUILD.md#selected-host-checks)
  with the previous and candidate VPKs to verify installation and rollback.
* Provide matching source with every binary. Keep the game archives and optional
  Japanese audio pack separate. Store listings still depend on each store's own update process.
* Structure every GitHub Release body with two top-level changelog sections:
  start with `## PS Vita Changelog` containing 2–4 concise plain-text bullets
  totaling at most 240 UTF-8 bytes (the updater's `formatReleaseNotes()` stops
  at the next `#` heading and `buildUpdatePrompt()` caps notes at 260 bytes so
  the entire summary fits inside `SceMsgDialog` without `...` truncation),
  followed by `## Full Changelog` for the detailed release notes.

## Installation and recovery

The client validates HTTPS, checks the GitHub asset URL and restricts redirects
to GitHub's release CDN. It verifies the complete VPK against GitHub's SHA-256
before opening the archive. This relies on GitHub and control of the repository.
The digest is not a separate publisher signature.

The maximum download is 32 MiB and the maximum uncompressed size is 64 MiB.
Leave at least 100 MiB free on `ux0:`. The game creates a fresh
`ux0:data/PZEROEU01-update` directory. It checks the archive inventory, title
ID, installed and incoming versions and executable before releasing the
application mount. It changes only the VPK files that differ in
`ux0:app/PZEROEU01`, with the SFO and executable last. Files under
`ux0:data/MikuPan` and the bubble's existing package credentials are outside
the installer.

Keep the Vita charged and the app open during installation. A failed file
move triggers a rollback. If the old version was restored after the game
released its application mount, the game closes when you dismiss the message.
Start it again from LiveArea. A power loss or a second storage failure can
interrupt rollback. In that case, keep any remaining update folder until
you have reinstalled the official VPK over the existing bubble and checked
the game. Back up or move that folder out of the way before retrying.
The updater refuses to overwrite an existing recovery directory.

For build instructions and the offline failure tests, see [Rebuild](../REBUILD.md).

## Pre-release checks on hardware

A private 1.0.1 build offered a local 1.0.2 candidate. Declining returned to
the title screen with all 98 checked files unchanged. Accepting installed
the candidate and restarted into 1.0.2. A separate test build numbered
0.9.9 retrieved the public v1.00 Beta from GitHub over HTTPS, verified its
digest and restarted. Both installations matched all 98 expected files
on independent readback.

The tests used the installed game files and a separate copy of
`param.sfo` to preserve the registered bubble metadata. The host test also
covers the normal SFO path. On Vita, changing one byte in the download
prevented installation. A forced failure after updating a resource and
the isolated SFO restored the original files. The check preference also
survived restart in both states.

## Dependencies

[libcurl](../licenses/curl.txt) uses [Mbed TLS](../licenses/mbedtls.txt)
and [zstd](../licenses/zstd.txt). [JsonCpp](../licenses/jsoncpp.txt) parses
GitHub metadata. [libzip](../licenses/libzip.txt) reads the VPK. SHA-256 uses
the existing FFmpeg libavutil. The selected [Mozilla trust anchors](../vita/update/roots.h)
are distributed under [MPL 2.0](../licenses/MPL-2.0.txt). Refresh them from
[Mozilla's CA bundle](https://curl.se/docs/caextract.html) when GitHub's
certificate chains change.
