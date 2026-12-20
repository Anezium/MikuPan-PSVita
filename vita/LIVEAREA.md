# Project Zero EU LiveArea (`PZEROEU01`)

To get the blue Project Zero logo without the silver **Start** button,
install the EU VPK **over your existing PZEROEU01 bubble** in VitaShell.
You can keep your data, settings, photos and saves. Do not delete the
bubble first. The round home icon is separate.

An in-game update replaces the application files. The Vita can still
show the layout it registered when the application was first installed.
On the next launch, the EU build can ask the system to apply the complete
borderless page. If the original layout stays visible, use the one-time
VitaShell installation above. After that, continue updating in the game.

## What the game does

The Vita port supports only Project Zero EU. CMake looks for optional
artwork in `eu/` under `MIKUPAN_VITA_LIVEAREA_DIR`. Without a complete
set, the VPK uses the system bubble. Refresh requires the borderless
`ad0` template, its background and its launch logo. The game verifies
the three files against their build-time hashes, stages them in a new
directory under its data folder and requests one synchronous replacement
for `PZEROEU01`. The service receives the private copy because passing
the running game's `app0:` mount directly disrupted access to resources
on a test console.

The game records the outcome for this exact set of files in
`ux0:data/MikuPan/config/livearea-pzeroeu01.status`. The digest covers
`template.xml`, `bg.png` and `startup.png` in that order.

- `ad0` records a successful request.
- `vpk` records a refusal with `0x80101000` and a confirmed installed
  revision of 1. The original page remains in place. VitaShell registers
  the new layout directly when it installs the VPK over the bubble.

Either record skips further requests for the same files. Changed artwork
gets another attempt. Other errors leave the game playable and allow
a retry at the next launch. The game never substitutes a framed template
or promotes its own package.

The integration uses [VitaSDK's title-specific LiveArea API](https://github.com/vitasdk/vita-headers/blob/c00157c2abd6dfa05c126e7f2f4efb29e8431ba6/include/psp2/livearea.h).
Older SDKs can generate the missing import in the build tree. No system
plugin, database edit or direct write to the system artwork cache is
required.

## Verification

Run `python3 -B tools/test_vita_livearea.py` on a Linux host with a C++20
compiler. The harness uses synthetic data and checks the submitted
template, file validation, staging collisions, module ownership, failure
and retry behavior, cleanup, and subsequent launches.

A VitaShell upgrade over a disposable revision 1 installation on a
physical Vita displayed the blue logo without the silver button. The
background, logo and XML read back from that installation matched the EU
package. The separate file-only experiment on the same legacy layout
rejected the change to `ad0`. The former workaround put a stretched logo
inside the old button and has been removed.
