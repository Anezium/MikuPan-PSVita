# Updating the EU LiveArea

A VitaShell installation over the existing EU bubble registers the
borderless layout included in the VPK. Keep the existing game data, saves
and settings. On a console originally set up with the silver **Start**
button, a file-only upgrade can leave the old layout registered.

For builds with EU artwork, startup checks a receipt at
`ux0:data/MikuPan/config/livearea-pzeroeu01.sha256`. The receipt covers
`template.xml`, `bg.png` and `startup.png` in that order. The round home
icon is separate. A matching receipt skips the artwork and service calls.

On a missing or stale receipt the game verifies the files against their
build-time hashes, stages them in a new directory under its own data root,
and requests a synchronous replacement for `PZEROEU01`. The original VPK
files stay in place. Passing the running game's `app0:` mount directly to
the service caused subsequent resource opens to fail on a test console.

If the service rejects the borderless layout with `0x80101000`, the game
checks the installed content revision. Only a confirmed revision 1 is
eligible for a second request using the original central button with the
two new PNGs. This preserves the silver frame on those installations.
The fallback template exists only in the temporary directory.
A failed attempt leaves the receipt unchanged and the game can start.

The integration uses [VitaSDK's title-specific LiveArea API](https://github.com/vitasdk/vita-headers/blob/c00157c2abd6dfa05c126e7f2f4efb29e8431ba6/include/psp2/livearea.h).
Older SDKs can generate the missing import in the build tree. There is
no plugin, manual database edit or write to the system artwork cache
from the game.

## Verification

Run `python3 -B tools/test_vita_livearea.py` on a Linux host with a C++20
compiler. The harness exercises missing or mismatched files, colliding
staging paths, module ownership, a rejected request, both sides of the
revision check, cleanup and repeated launches. It uses synthetic data.

For a hardware check, compare the page after the game closes, then
relaunch. A successful first refresh logs `[LiveArea] updated content`.
Subsequent launches with the same receipt skip the update. A build
without the EU artwork leaves the page alone.
