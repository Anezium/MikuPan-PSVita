#!/usr/bin/env python3
"""Automated PS Vita autotest runner for Project Zero EU.

Drives a networked PS Vita through repeatable multi-scene scenarios using
the in-game autotest hook (vita/platform/vita_autotest.cpp), which is fed
by ux0:data/MikuPan/autotest.cfg.

Transport (set VITA_HOST or pass --host):
  - FTP on port 1337      : upload/delete autotest.cfg, fetch boot.log,
                            list psp2core-* crash dumps, deploy eboot/shader
                            payloads
  - vitacompanion on 1338 : quit all, launch PZEROEU01, press/release
                            buttons and analog sticks
  - imagesnap -d PSVita   : capture screenshots from the Vita's USB UVC
                            video output

Built-in scenarios: prologue, night1, camera_obscura, ghost_depth, big_room,
menu_bench, title_menu. chapters_sweep expands into one scenario per chapter
(mission 0..4). Custom warps via --mission / --room. Every scenario uploads
autotest.cfg, launches the game, waits for the [AUTOTEST] warp completion
marker in boot.log, drives gameplay inputs, captures screenshots, parses
every [perf] window, every vita_sections breakdown line, every [dq] depth
query line and every [AUTOTEST] dq_selftest verdict, then prints a
PASS/FAIL summary.

title_menu is the one scenario that runs without a warp: its autotest.cfg
has no warp_mission/warp_room, so the game cold boots through the Tecmo
logo into the live title screen and stays there. The hook never reaches its
in-game RUNNING state in that case (vita_autotest.cpp only leaves
AUTOTEST_WAIT_DELAY once the player is actually in INGAME_MODE_NOMAL), so
there is no "[AUTOTEST] warp complete" line to wait for; the runner waits
for the "[AUTOTEST] game ready ... (mode=title)" line instead and reports
the WARP column as "n/a (no warp)". The fetched boot.log is archived as
<out_dir>/<scenario>_boot.log at the end of every scenario, next to that
scenario's screenshots. autotest.cfg is always deleted on exit so normal
gameplay is restored.

Before the first device action the runner checks the shared console slot
file (CONSOLE-SHARED-SLOT.md) and refuses to touch the console while another
agent holds the reservation.

Examples:
  python3 tools/vita_autotest.py --scenario prologue
  python3 tools/vita_autotest.py --scenario night1 --scenario camera_obscura
  python3 tools/vita_autotest.py --scenario ghost_depth --room 16
  python3 tools/vita_autotest.py --scenario big_room --room 21
  python3 tools/vita_autotest.py --scenario menu_bench --deploy-gxm
  python3 tools/vita_autotest.py --scenario chapters_sweep
  python3 tools/vita_autotest.py --scenario title_menu
  python3 tools/vita_autotest.py --scenario ghost_depth --wait-online 120
  python3 tools/vita_autotest.py --mission 2 --room 5 --give-camera
  python3 tools/vita_autotest.py --scenario prologue --dry-run
"""

import argparse
import ftplib
import io
import os
import re
import socket
import subprocess
import sys
import time
from dataclasses import dataclass, field, replace
from pathlib import Path

PORT_ROOT = Path(__file__).resolve().parent.parent

DEFAULT_HOST = os.environ.get("VITA_HOST", "")
DEFAULT_FTP_PORT = 1337
DEFAULT_TCP_PORT = 1338
DEFAULT_TITLE_ID = "PZEROEU01"
DEFAULT_OUT_DIR = Path.home() / "vita-j0" / "fatal-frame" / "autotest"
DEFAULT_IMAGESNAP_DEVICE = "PSVita"

CFG_REMOTE_PATH = "/ux0:/data/MikuPan/autotest.cfg"
BOOT_LOG_REMOTE_PATH = "/ux0:/data/MikuPan/logs/boot.log"
UX0_DATA_DIR = "/ux0:/data"

AUTOTEST_WARP_COMPLETE = "[AUTOTEST] warp complete"
AUTOTEST_READY = "[AUTOTEST] ready"
AUTOTEST_CONFIG_LOADED = "[AUTOTEST] config loaded"
# Emitted as "[AUTOTEST] game ready after %d frames (mode=%s)" by
# AutotestFrameUpdate() as soon as the outgame title screen or normal
# in-game play is stable. It is the only boot marker a warp-less config
# ever produces, because the hook then waits for INGAME_MODE_NOMAL and a
# title screen benchmark never gets there.
AUTOTEST_GAME_READY = "[AUTOTEST] game ready"
AUTOTEST_TITLE_READY = "(mode=title)"

# Shared-console coordination (see the file for the protocol).
CONSOLE_SLOT_PATH = Path(os.environ.get("VITA_CONSOLE_SLOT", str(Path.home() / "vita-j0" / "CONSOLE-SHARED-SLOT.md")))
CONSOLE_SLOT_AGENT = "Fatal-Frame-GXM"
EXIT_SLOT_BUSY = 2
EXIT_CONSOLE_OFFLINE = 3

# --wait-online polls both console services so a Vita waking from Wi-Fi
# standby is not reported as missing.
ONLINE_POLL_SECONDS = 5.0
ONLINE_PROBE_TIMEOUT = 3.0
WAIT_ONLINE_BARE_SECONDS = 120.0

# Engine data the room indices come from.
ENGINE_ROOT = PORT_ROOT if (PORT_ROOT / "src" / "data_eu").is_dir() else (PORT_ROOT / "engine" / "MikuPan")
MSN_START_ROOM_HEADER = ENGINE_ROOT / "src" / "data_eu" / "msn_start_room.h"
FREE_DAT_HEADER = ENGINE_ROOT / "src" / "data_eu" / "free_dat.h"
# u_char msn_start_room[] = { 0, 0, 40, 29, 35 };
DEFAULT_MSN_START_ROOM = (0, 0, 40, 29, 35)
# free_dat[] in data_eu/free_dat.h has 39 entries, so the last index is 38.
DEFAULT_FREE_ROOM_COUNT = 39

# GXM payload deployed by --deploy-gxm.
DEFAULT_EBOOT_LOCAL = Path.home() / "vita-j0" / "fatal-frame" / "build" / "vita-eu-gxm" / "eboot.bin"
DEFAULT_SHADER_LOCAL_DIR = PORT_ROOT / "vita" / "shaders"
SHADER_APP_REL_DIR = "shaders"
EBOOT_APP_REL_FILE = "eboot.bin"
MANIFEST_FILE_NAME = "manifest.json"

# Room names come from the R0xx_* entries in engine/MikuPan/sdk/enums.h and the
# positions from data_eu/free_dat.h: 0=R000_GENKAN (entrance hall),
# 16=R016_NAKANIWA (mansion courtyard), 21=R021_URANIWA (back courtyard),
# 26=R026_OYASHIRO (shrine). Indices whose free_dat position is (0,0,0) are
# placeholders with no spawn point (e.g. 32=R032_NAWADONO, the rope hall), so
# they cannot be used as a free-mode warp target.
BIG_ROOM_DEFAULT_ROOM = 16

# ghost_depth target. Camera Obscura occlusion tests only queue a hardware
# depth query where MikuPan_CheckPointDepthKeyed() runs, i.e. on a ghost or a
# furniture spirit/hint point that is inside the viewfinder:
#   - enemy/ene_ctl.cpp   EneInDispChk()      -> KEY_ENEMY_IN_DISPLAY (any mode)
#   - plyr/plyr_ctl.cpp   EneFrameHitChk()    -> KEY_ENEMY_FRAME_HIT (PlyrFinderCtrl)
#   - plyr/plyr_ctl.cpp   FrameInsideChkFurn()-> KEY_FURN_FRAME_POINT (finder only)
#   - plyr/plyr_ctl.cpp   SearchFurnHint()    -> KEY_FURN_HINT (finder only)
# Night 1 floating ghosts are fed from data_eu/fg_ap_dat1.h, which data_eu/fg_ap_dat.h
# maps to both mission 0 and mission 1. Room 0 (r000_genkan) is the Night 1
# start room (data_eu/msn_start_room.h: {0, 0, 40, 29, 35}) and carries three
# ghost placements (room_no 0, cmr_no 6 and 2), plus the indoor furniture that
# drives the hint/spirit-point queries. Rooms 16 (r016_nakaniwa, also three
# placements), 38 (r038_tyoubou) and 8 (r008_kairou) are the fallbacks.
GHOST_DEPTH_DEFAULT_ROOM = 0
GHOST_DEPTH_FALLBACK_ROOMS = (16, 38, 8, 21, 1)

CHAPTERS_SWEEP = "chapters_sweep"

# [perf] lines are emitted every 300 frames as
#   [FFV] perf frame=N fps=F work_avg=F ms draws/f=F verts/f=F copies/f=F | <detail>
# The detail tail carries whatever GXM telemetry exists (currently opf/op/cut/
# spr/oth/sc plus swap/draw/end/up in ms). Fields are parsed generically so new
# counters (bu, tu, tc, rd, lb, mc, ...) are reported without a code change.
PERF_MARKER = "perf frame="
PERF_TOKEN_RE = re.compile(r"([A-Za-z][A-Za-z0-9_/]*)=(-?\d+(?:\.\d+)?)")
PERF_FIELD_ALIASES = {
    "draws_f": "draws",
    "verts_f": "verts",
    "copies_f": "copies",
}
Perf_field_order = (
    ("work_avg", "work"),
    ("swap", "swap"),
    ("draws", "draws"),
    ("verts", "verts"),
    ("copies", "copies"),
    ("bu", "bu"),
    ("tu", "tu"),
    ("tc", "tc"),
    ("rd", "rd"),
    ("lb", "lb"),
    ("mc", "mc"),
)
PERF_FIELDS_IN_MS = {"work_avg", "swap", "draw", "end", "up"}

# The GXM backend prints a second line right after every [perf] window:
#   [FFV] vita_sections frames=300 game=74.10 menu2d=3.20 mesh3d=41.00
#        texslots=2.10 endframe=4.00 other=27.80 room3d=4.18 chara3d=5.86
#        shadow3d=0.89
# MikuPan_VitaSectionStatsConsume() (rendering/mikupan_profiler.cpp) fills it
# and main_vita.cpp emits it through MikuPan_DiagLog(), so it pairs 1:1 with
# the [perf] window above it. Only exists in MIKUPAN_USE_GXM_BACKEND builds.
# room3d/chara3d/shadow3d split mesh3d and are printed last by the engine so
# older parsers keep their fields; listing them here only fixes the order
# this runner prints them in, unknown keys still show up after the known ones.
VITA_SECTIONS_MARKER = "vita_sections frames="
VITA_SECTIONS_FIELD_ORDER = ("game", "menu2d", "mesh3d", "texslots",
                             "endframe", "other", "room3d", "chara3d",
                             "shadow3d")

# Hardware visibility test telemetry from the sceGxm depth-query ring
# (vita/gpu_gxm/mikupan_gpu_gxm.cpp). Printed once per launch, when the first
# submitted batch of visibility points has completed:
#   [dq] first_batch n=4 vis=2 core_sums=3,0,0,0
# n is the request count, vis how many points were visible and core_sums the
# per-attribute-core accumulation, which must be non-zero for a real result.
DQ_FIRST_BATCH_MARKER = "[dq] first_batch"
DQ_FIRST_BATCH_RE = re.compile(
    r"\[dq\] first_batch\s+n=(\d+)\s+vis=(\d+)\s+"
    r"core_sums=(\d+),(\d+),(\d+),(\d+)")

# Deterministic depth-query self test from the autotest hook (dq_selftest=1
# in autotest.cfg, vita/platform/vita_autotest.cpp). Once the player has
# landed and the warp settled, two probe points anchored to the render camera
# are fed to the same sceGxm visibility ring for 15 frames, each with its own
# depth-query key:
#   vis = camera.p + dir * 150    open space, hardware must report visible
#   occ = camera.p + dir * 50000  beyond the room, hardware must occlude it
# The outcome is logged once as:
#   [AUTOTEST] dq_selftest vis=1 occ=0
# A window that closes before both results arrive logs the different
# "[AUTOTEST] dq_selftest pending vis=... occ=..." form, which must not count
# as a result.
DQ_SELFTEST_MARKER = "[AUTOTEST] dq_selftest"
DQ_SELFTEST_RE = re.compile(
    r"\[AUTOTEST\] dq_selftest\s+vis=(-?\d+)\s+occ=(-?\d+)")
# Probe offsets, matching AUTOTEST_DQ_PROBE_NEAR/AUTOTEST_DQ_PROBE_FAR in
# vita/platform/vita_autotest.cpp.
DQ_SELFTEST_VIS_DISTANCE = 150
DQ_SELFTEST_OCC_DISTANCE = 50000

RESERVATION_LINE_RE = re.compile(r"^RESERVED\b", re.IGNORECASE)
RESERVATION_OWNER_RE = re.compile(r"\bby\s+(.+?)(?:\s+for\b|$)", re.IGNORECASE)


@dataclass
class Scenario:
    """One autotest scenario: config plus an input script."""

    name: str
    mission: int
    room: int
    give_camera: bool = False
    log_state: bool = True
    warp_delay_frames: int = 30
    settle_seconds: float = 20.0
    expect_finder: bool = False
    steps: tuple = ()
    description: str = ""
    # --room may retarget this scenario instead of adding a custom warp.
    room_override: bool = False
    # Chapter index for chapters_sweep results, -1 for everything else.
    chapter: int = -1
    # Minimum number of [perf] windows boot.log must show for a PASS.
    expect_perf_windows: int = 0
    # boot.log must show a completed hardware visibility batch ([dq] line).
    expect_depth_query: bool = False
    # autotest.cfg gets dq_selftest=1 so the hook submits its own probes.
    dq_selftest: bool = False
    # boot.log must show the hook's [AUTOTEST] dq_selftest line with vis=1.
    expect_dq_selftest: bool = False
    # autotest.cfg gets no warp_mission/warp_room, so the game cold boots to
    # the title screen and never emits the warp completion marker.
    no_warp: bool = False
    # Every named phase must see at least this many [perf] windows.
    min_phase_windows: int = 0
    # Named perf phases: (phase name, start mark, end mark or None).
    phase_of_marks: tuple = ()


@dataclass
class PerfSample:
    frame: int
    fps: float
    fields: dict


@dataclass
class PerfSummary:
    """Aggregated [perf] windows of one span of boot.log."""

    windows: int = 0
    steady_fps: float = 0.0
    min_fps: float = 0.0
    max_fps: float = 0.0
    first_frame: int = 0
    last_frame: int = 0
    fields: dict = field(default_factory=dict)

    def fps_text(self):
        if self.windows == 0:
            return "n/a"
        return "%.1f" % self.steady_fps


@dataclass
class VitaSectionsWindow:
    """One parsed vita_sections line: frame count plus millisecond fields."""

    frames: int
    fields: dict


@dataclass
class VitaSectionsSummary:
    """Averaged vita_sections breakdown over one span of boot.log."""

    windows: int = 0
    frames: int = 0
    fields: dict = field(default_factory=dict)

    def describe(self):
        if self.windows == 0:
            return "vita_sections: none found (GXM backend only)"
        parts = ["frames=%d" % self.frames]
        for key in VITA_SECTIONS_FIELD_ORDER:
            if key in self.fields:
                parts.append("%s=%.2f" % (key, self.fields[key]))
        for key in sorted(self.fields):
            if key not in VITA_SECTIONS_FIELD_ORDER:
                parts.append("%s=%.2f" % (key, self.fields[key]))
        return "vita_sections %s (%d window(s))" % (" ".join(parts),
                                                    self.windows)


@dataclass
class DepthQueryBatch:
    """One [dq] first_batch line from the sceGxm visibility ring."""

    requests: int
    visible: int
    core_sums: tuple
    raw: str = ""

    def core_sum_total(self):
        return sum(self.core_sums)

    def has_result(self):
        """True when the hardware query really ran and returned a verdict."""
        return self.requests > 0 and self.core_sum_total() > 0

    def describe(self):
        return ("dq: first_batch n=%d vis=%d core_sums=%s total=%d (%s)" % (
            self.requests, self.visible,
            ",".join(str(value) for value in self.core_sums),
            self.core_sum_total(),
            "result" if self.has_result() else "all-zero, no depth result"))


@dataclass
class DepthQuerySelftest:
    """One [AUTOTEST] dq_selftest vis=<V> occ=<O> line from the hook."""

    visible: int
    occluded: int
    raw: str = ""

    def passed(self):
        """True when the hardware agreed with both expected verdicts."""
        return self.visible == 1 and self.occluded == 0

    def describe(self):
        if self.passed():
            verdict = "hardware agrees on both probes"
        elif self.visible != 1:
            verdict = ("vis probe not visible (expected 1): the point %d "
                       "units ahead of the camera was clipped or occluded"
                       % DQ_SELFTEST_VIS_DISTANCE)
        else:
            verdict = ("occ probe not occluded (expected 0): the point %d "
                       "units ahead of the camera was still inside the "
                       "frustum and unoccluded" % DQ_SELFTEST_OCC_DISTANCE)
        return "dq_selftest: vis=%d occ=%d (%s)" % (
            self.visible, self.occluded, verdict)


@dataclass
class ScenarioResult:
    scenario: str
    passed: bool = False
    warp: str = "not attempted"
    fps: str = "n/a"
    screenshots: list = field(default_factory=list)
    crash_dumps: list = field(default_factory=list)
    notes: list = field(default_factory=list)
    mission: int = -1
    room: int = -1
    chapter: int = -1
    perf: PerfSummary = field(default_factory=PerfSummary)
    phase_perf: dict = field(default_factory=dict)
    sections: VitaSectionsSummary = field(default_factory=VitaSectionsSummary)
    depth_queries: list = field(default_factory=list)
    depth_selftests: list = field(default_factory=list)
    boot_log_path: str = ""


@dataclass
class DeployPlan:
    """Files pushed by --deploy-gxm plus the paths they land on."""

    eboot_local: Path
    eboot_remote: str
    shader_remote_dir: str
    files: list = field(default_factory=list)
    warnings: list = field(default_factory=list)


def move_step(seconds, x=128, y=96):
    """Hold the left stick forward for a while (128,128 = neutral)."""
    return ("move", seconds, x, y)


def press_step(button, hold=1.0):
    return ("press", button, hold)


def pause_step(seconds):
    return ("pause", seconds)


def screenshot_step(label, filename=None):
    """Capture a screenshot; ``filename`` overrides the generated name."""
    if filename is None:
        return ("screenshot", label)
    return ("screenshot", label, filename)


def mark_step(name):
    """Record the current [perf] window count under ``name``."""
    return ("mark", name)


def wait_perf_step(count, timeout):
    """Wait for ``count`` additional [perf] windows in boot.log."""
    return ("wait_perf", count, timeout)


def builtin_scenarios():
    return {
        "prologue": Scenario(
            name="prologue",
            mission=0,
            room=0,
            give_camera=False,
            log_state=True,
            settle_seconds=4.0,
            description="Prologue: warp to mission 0 room 0 and walk around.",
            steps=(
                pause_step(1.5),
                screenshot_step("arrival"),
                move_step(2.5, 40, 20),
                pause_step(1.0),
                screenshot_step("after_walk"),
            ),
        ),
        "night1": Scenario(
            name="night1",
            mission=1,
            room=0,
            give_camera=True,
            log_state=True,
            settle_seconds=4.0,
            description="Night 1: warp to mission 1 room 0 with camera.",
            steps=(
                pause_step(1.5),
                screenshot_step("arrival"),
                move_step(2.5, 128, 10),
                move_step(2.0, 20, 128),
                pause_step(1.0),
                screenshot_step("after_walk"),
            ),
        ),
        "camera_obscura": Scenario(
            name="camera_obscura",
            mission=1,
            room=0,
            give_camera=True,
            log_state=True,
            settle_seconds=4.0,
            expect_finder=True,
            description=(
                "Camera Obscura: warp to mission 1 room 0, raise the "
                "viewfinder and fire the shutter."
            ),
            steps=(
                pause_step(1.5),
                screenshot_step("arrival"),
                # Toggle finder (circle in classic profile, rtrigger in shoulder)
                press_step("circle", 0.35),
                pause_step(2.5),
                screenshot_step("viewfinder"),
                # Fire shutter (r / cross)
                press_step("r", 0.35),
                pause_step(1.5),
                press_step("cross", 0.35),
                pause_step(2.5),
                screenshot_step("after_shots"),
            ),
        ),
        "ghost_depth": Scenario(
            name="ghost_depth",
            mission=1,
            room=GHOST_DEPTH_DEFAULT_ROOM,
            give_camera=True,
            log_state=True,
            settle_seconds=10.0,
            room_override=True,
            expect_finder=True,
            expect_depth_query=True,
            dq_selftest=True,
            expect_dq_selftest=True,
            expect_perf_windows=2,
            description=(
                "Ghost depth: warp to Night 1 free-mode room 0 (r000_genkan, "
                "the Night 1 start room; three fg_ap_dat1 ghost placements), "
                "raise the Camera Obscura viewfinder, capture the viewfinder "
                "shot while it is up, sweep it so a floating ghost and the "
                "furniture spirit points enter the frame, fire the shutter, "
                "then require a hardware [dq] visibility batch with a real "
                "result plus the deterministic dq_selftest verdict, and "
                "report the vita_sections breakdown. Use --room to retry "
                "another room (%s)." %
                ", ".join(str(room) for room in GHOST_DEPTH_FALLBACK_ROOMS)
            ),
            steps=(
                pause_step(1.5),
                screenshot_step("arrival"),
                # PlyrFinderModeChk() (plyr_ctl.cpp) raises the viewfinder on
                # CIRCLE_PRESSED() in the classic key profile; the 0.35 s hold
                # is the timing that reaches the finder in the
                # camera_obscura scenario.
                press_step("circle", 0.35),
                pause_step(2.0),
                # Capture the viewfinder immediately: any later step can drop
                # the finder again, which is what left this shot showing
                # third-person Miku instead of the raised Camera Obscura.
                screenshot_step("01_finder", "01_finder.jpg"),
                # Sweep the viewfinder: the depth query is only queued for
                # points that survive OutSightChk()/FrameInsideChk(), so the
                # ghost and the furniture spirit points must cross the frame.
                move_step(3.0, 200, 96),
                move_step(3.0, 52, 96),
                # FloatGhostAppearMain() (ap_fgost.cpp) accumulates ptime*350
                # per frame and spawns ene_wrk[EWRK_GHOST2] once fg_ap >= 950,
                # so a floating ghost appears after roughly 3 s; in
                # PMODE_FINDER it spawns 3000 units in front of the player
                # even when the room has no matching fg_ap_dat entry.
                pause_step(3.0),
                screenshot_step("01_finder_swept", "01_finder_swept.jpg"),
                # Shutter: R1 and CROSS both reach PlyrPhotoChk(), which runs
                # PhotoPointSet() -> PhotoPointChkFurn()/EneFrameHitChk().
                press_step("r", 0.4),
                pause_step(1.5),
                press_step("cross", 0.4),
                pause_step(2.5),
                screenshot_step("02_shot", "02_shot.jpg"),
                # Dismiss the photo-review screen, raise the viewfinder again
                # and give the floating ghost a second appearance window.
                press_step("cross", 0.4),
                pause_step(1.5),
                press_step("circle", 0.35),
                pause_step(1.5),
                move_step(2.5, 200, 96),
                pause_step(3.0),
                press_step("r", 0.4),
                pause_step(2.0),
                screenshot_step("03_shot2", "03_shot2.jpg"),
                wait_perf_step(2, 60.0),
            ),
        ),
        "big_room": Scenario(
            name="big_room",
            mission=1,
            room=BIG_ROOM_DEFAULT_ROOM,
            give_camera=False,
            log_state=True,
            settle_seconds=12.0,
            room_override=True,
            expect_perf_windows=2,
            description=(
                "Big room: warp to the Himuro Mansion courtyard (free-mode "
                "room 16, R016_NAKANIWA) for a heavy multi-mesh draw load, "
                "settle 12 s, then report [perf] FPS with full detail. "
                "Use --room to pick another free-mode room."
            ),
            steps=(
                wait_perf_step(2, 40.0),
                screenshot_step("courtyard"),
            ),
        ),
        "menu_bench": Scenario(
            name="menu_bench",
            mission=1,
            room=0,
            give_camera=True,
            log_state=True,
            settle_seconds=10.0,
            expect_perf_windows=1,
            phase_of_marks=(
                ("gameplay", "gameplay_start", "menu_start"),
                ("menu", "menu_start", "closed_start"),
                ("closed", "closed_start", None),
            ),
            description=(
                "Menu bench: warp to Night 1 room 0, measure gameplay [perf], "
                "open the pause/inventory menu with triangle, hold it 10 s, "
                "close it and compare gameplay vs menu FPS."
            ),
            steps=(
                # Gameplay phase starts at arrival so the baseline window after
                # the settle counts towards it.
                mark_step("gameplay_start"),
                wait_perf_step(1, 40.0),
                screenshot_step("01_gameplay", "01_gameplay.jpg"),
                # ingame.cpp: TRIANGLE_PRESSED() with PMODE_NORMAL opens the menu.
                press_step("triangle", 0.35),
                pause_step(3.0),
                mark_step("menu_start"),
                wait_perf_step(2, 50.0),
                pause_step(10.0),
                screenshot_step("02_menu", "02_menu.jpg"),
                # ig_menu.cpp: TRIANGLE_PRESSED() on the mode select closes it.
                press_step("triangle", 0.35),
                pause_step(4.0),
                mark_step("closed_start"),
                wait_perf_step(1, 40.0),
                screenshot_step("03_closed", "03_closed.jpg"),
            ),
        ),
        "title_menu": Scenario(
            name="title_menu",
            mission=-1,
            room=-1,
            give_camera=False,
            log_state=True,
            no_warp=True,
            settle_seconds=0.0,
            expect_perf_windows=6,
            min_phase_windows=1,
            phase_of_marks=(
                ("title", "title_start", "menu_start"),
                ("main_menu", "menu_start", "options_start"),
                ("options", "options_start", None),
            ),
            description=(
                "Title menu: cold boot with no warp (autotest.cfg carries only "
                "log_state=1) into the Tecmo logo and the live 3D title "
                "screen, measure steady-state title FPS, open the title "
                "select list with start, measure the main menu, then open "
                "the Options / mode select entry and report each phase plus "
                "the vita_sections breakdown."
            ),
            steps=(
                # The title screen is already up: run_scenario() waited for
                # the "[AUTOTEST] game ready ... (mode=title)" line, which
                # the engine logs once OUTGAME_MODE_TITLE is stable (frame
                # ~276 on this build). Wait out the first window so the
                # title phase does not average the boot transient.
                wait_perf_step(1, 40.0),
                mark_step("title_start"),
                wait_perf_step(2, 60.0),
                screenshot_step("01_title", "01_title.jpg"),
                # TitleWaitMode() (outgame/title.cpp) leaves the attract screen
                # on CROSS_PRESSED() or START_PRESSED() and enters
                # TITLE_TITLE_SEL, the start/options list. START is picked
                # because it is the one button both that list and the Tecmo
                # logo screen react to (outgame.cpp: OUTGAME_MODE_LOGO +
                # START_PRESSED()).
                press_step("start", 0.25),
                pause_step(2.5),
                mark_step("menu_start"),
                wait_perf_step(2, 60.0),
                screenshot_step("02_main_menu", "02_main_menu.jpg"),
                # TitleStartSlct(): csr 0 starts the game, csr 1 calls
                # ModeSlctInit(3, 5) and switches to OUTGAME_MODE_MODESEL, the
                # options overlay. DPAD_DOWN moves the cursor to entry 1.
                press_step("down", 0.25),
                pause_step(0.6),
                press_step("cross", 0.25),
                pause_step(2.5),
                mark_step("options_start"),
                wait_perf_step(2, 60.0),
                screenshot_step("03_options", "03_options.jpg"),
            ),
        ),
    }


def load_mission_start_rooms():
    """msn_start_room[] parsed from the engine header, with a safe fallback."""
    try:
        text = MSN_START_ROOM_HEADER.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return dict(enumerate(DEFAULT_MSN_START_ROOM))
    match = re.search(r"\{(.*?)\}", text, re.DOTALL)
    if not match:
        return dict(enumerate(DEFAULT_MSN_START_ROOM))
    values = [int(value) for value in re.findall(r"-?\d+", match.group(1))]
    if len(values) < 5:
        return dict(enumerate(DEFAULT_MSN_START_ROOM))
    return {index: value for index, value in enumerate(values[:5])}


def load_free_room_count():
    """Number of free_dat[] entries, i.e. the valid room index range size."""
    try:
        text = FREE_DAT_HEADER.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return DEFAULT_FREE_ROOM_COUNT
    count = len(re.findall(r"\.floor\s*=", text))
    return count if count > 0 else DEFAULT_FREE_ROOM_COUNT


def max_free_room():
    return load_free_room_count() - 1


def chapter_scenarios():
    """chapters_sweep: one warp per chapter using its own start room."""
    room_limit = max_free_room()
    start_rooms = load_mission_start_rooms()
    scenarios = []
    for mission in range(0, 5):
        room = start_rooms.get(mission, 0)
        clamped = room < 0 or room > room_limit
        if clamped:
            room = 0
        note = ""
        if clamped:
            note = " (start room %d has no free_dat entry, using room 0)" % \
                start_rooms.get(mission, 0)
        scenarios.append(Scenario(
            name="chapter_m%d" % mission,
            mission=mission,
            room=room,
            chapter=mission,
            log_state=True,
            settle_seconds=12.0,
            expect_perf_windows=2,
            description=(
                "Chapters sweep: mission %d, free-mode room %d%s." %
                (mission, room, note)
            ),
            steps=(
                wait_perf_step(2, 40.0),
                screenshot_step("arrival", "chapter_m%d_r%d.jpg" % (mission, room)),
            ),
        ))
    return scenarios


def _strip_markdown(line):
    """Drop list markers/emphasis so the slot protocol still parses."""
    text = line.strip()
    while text[:1] in ("#", "-", "*", ">", "`", "|"):
        text = text[1:].strip()
    return text.rstrip("*`| ").strip()


def _agent_key(name):
    return re.sub(r"[^a-z0-9]", "", (name or "").lower())


def find_open_reservation(slot_text):
    """Return (line, owner) of the first open RESERVED line, else (None, None)."""
    for raw in slot_text.splitlines():
        line = _strip_markdown(raw)
        if not RESERVATION_LINE_RE.match(line):
            continue
        match = RESERVATION_OWNER_RE.search(line)
        owner = match.group(1).strip() if match else ""
        return line, owner
    return None, None


def check_console_slot(slot_path=None, agent=None):
    """Classify the shared console slot: free, self, other or unknown."""
    if slot_path is None:
        slot_path = CONSOLE_SLOT_PATH
    if agent is None:
        agent = CONSOLE_SLOT_AGENT
    try:
        text = Path(slot_path).read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        return "unknown", "cannot read %s (%s)" % (slot_path, exc)
    line, owner = find_open_reservation(text)
    if line is None:
        return "free", "no open reservation in %s" % slot_path
    agent_key = _agent_key(agent)
    owner_key = _agent_key(owner)
    if owner_key and (owner_key == agent_key or agent_key in owner_key):
        return "self", line
    return "other", line


def guard_console_slot(args):
    """Refuse to touch the console while another agent holds the slot."""
    if args.ignore_slot:
        print("console slot: check skipped (--ignore-slot)")
        return
    state, detail = check_console_slot()
    if state in ("free", "self"):
        print("console slot: %s" % detail)
        return
    if args.dry_run:
        print("console slot: %s (%s) - dry-run, not enforced" % (state, detail))
        return

    reason = ("reserved by another agent" if state == "other"
              else "state unknown")
    sys.stderr.write(
        "ERROR: refusing to use the shared PS Vita (%s).\n"
        "  slot file  : %s\n"
        "  detail     : %s\n"
        "The console is shared with other agents; starting now could collide "
        "with their run.\n"
        "Wait until the reservation is released, or pass --ignore-slot if you "
        "know the console is free.\n" % (reason, CONSOLE_SLOT_PATH, detail))
    sys.exit(EXIT_SLOT_BUSY)


def probe_tcp(host, port, timeout=ONLINE_PROBE_TIMEOUT):
    """True when a TCP handshake to host:port succeeds."""
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def wait_for_console(host, tcp_port, ftp_port, wait_seconds,
                     poll_seconds=ONLINE_POLL_SECONDS):
    """Poll the console until it answers, or fail once ``wait_seconds`` run out.

    ``wait_seconds == 0`` probes once and fails immediately, which is the
    default. A larger value keeps retrying every ``poll_seconds`` so a Vita
    waking up from Wi-Fi standby is not reported as unreachable.
    """
    deadline = time.time() + max(wait_seconds, 0.0)
    attempt = 0
    while True:
        attempt += 1
        tcp_ok = probe_tcp(host, tcp_port)
        ftp_ok = probe_tcp(host, ftp_port)
        if tcp_ok and ftp_ok:
            if attempt > 1:
                print("console online after %d attempt(s)" % attempt)
            return True, attempt
        print("console offline: tcp:%d=%s ftp:%d=%s (attempt %d)" % (
            tcp_port, "up" if tcp_ok else "down",
            ftp_port, "up" if ftp_ok else "down", attempt))
        if time.time() + poll_seconds > deadline:
            return False, attempt
        time.sleep(poll_seconds)


def guard_console_online(args):
    """Refuse to run when the console does not answer within --wait-online."""
    if args.dry_run:
        print("console online: check skipped (--dry-run)")
        return
    ok, attempts = wait_for_console(args.host, args.tcp_port, args.ftp_port,
                                    args.wait_online)
    if ok:
        if attempts > 1:
            print("console online: %s answered after %d attempt(s)"
                  % (args.host, attempts))
        return
    sys.stderr.write(
        "ERROR: the PS Vita at %s is not reachable (tcp:%d, ftp:%d).\n"
        "  attempts   : %d over %.0f s\n"
        "It may be asleep or still bringing Wi-Fi back up; retry with "
        "--wait-online 120.\n" % (args.host, args.tcp_port, args.ftp_port,
                                  attempts, args.wait_online))
    sys.exit(EXIT_CONSOLE_OFFLINE)


def build_deploy_plan(title_id, eboot_local=DEFAULT_EBOOT_LOCAL,
                      shader_local_dir=DEFAULT_SHADER_LOCAL_DIR):
    """Resolve the GXM payload and the paths it must land on."""
    app_root = "/ux0:/app/%s" % title_id
    shader_remote_dir = app_root + "/" + SHADER_APP_REL_DIR
    plan = DeployPlan(
        eboot_local=Path(eboot_local),
        eboot_remote=app_root + "/" + EBOOT_APP_REL_FILE,
        shader_remote_dir=shader_remote_dir,
    )
    if not plan.eboot_local.is_file():
        plan.warnings.append("eboot not found: %s" % plan.eboot_local)

    shader_dir = Path(shader_local_dir)
    gxp_files = sorted(shader_dir.glob("*.gxp")) if shader_dir.is_dir() else []
    if not gxp_files:
        plan.warnings.append("no .gxp files in %s" % shader_dir)
    for path in gxp_files:
        plan.files.append((path, shader_remote_dir + "/" + path.name))

    manifest = shader_dir / MANIFEST_FILE_NAME
    if manifest.is_file():
        plan.files.append((manifest, shader_remote_dir + "/" + manifest.name))
    else:
        plan.warnings.append("manifest not found: %s" % manifest)
    return plan


def describe_deploy_plan(plan, verbose=False):
    lines = ["deploy: %s -> %s" % (plan.eboot_local, plan.eboot_remote),
             "deploy: %d shader file(s) -> %s" % (len(plan.files),
                                                  plan.shader_remote_dir)]
    if verbose:
        for local, remote in plan.files:
            lines.append("  %s -> %s" % (local.name, remote))
    for warning in plan.warnings:
        lines.append("  WARNING: %s" % warning)
    return "\n".join(lines)


def _format_number(value):
    if abs(value - round(value)) < 0.05:
        return "%.0f" % value
    return "%.2f" % value


def format_perf_detail(fields):
    """Render a [perf] field dict as ``key=value`` pairs."""
    if not fields:
        return ""
    parts = []
    printed = set()
    for key, label in Perf_field_order:
        if key in fields:
            unit = "ms" if key in PERF_FIELDS_IN_MS else ""
            parts.append("%s=%s%s" % (label, _format_number(fields[key]), unit))
            printed.add(key)
    for key in sorted(fields):
        if key in printed:
            continue
        unit = "ms" if key in PERF_FIELDS_IN_MS else ""
        parts.append("%s=%s%s" % (key, _format_number(fields[key]), unit))
    return " ".join(parts)


def parse_perf_samples(boot_log):
    """Every [perf] window in boot.log, in emission order."""
    samples = []
    if not boot_log:
        return samples
    for line in boot_log.splitlines():
        if PERF_MARKER not in line:
            continue
        fields = {}
        for name, value in PERF_TOKEN_RE.findall(line):
            key = name.lower().replace("/", "_")
            key = PERF_FIELD_ALIASES.get(key, key)
            try:
                fields[key] = float(value)
            except ValueError:
                continue
        frame = fields.pop("frame", None)
        fps = fields.pop("fps", None)
        if frame is None or fps is None:
            continue
        samples.append(PerfSample(frame=int(frame), fps=fps, fields=fields))
    return samples


def summarize_perf(samples):
    """Steady-state FPS plus averaged detail fields over the given windows."""
    summary = PerfSummary()
    if not samples:
        return summary
    fps_values = [sample.fps for sample in samples]
    # The first window includes the settle/load transient; drop it once there
    # are enough windows for the last ones to be steady state.
    steady = samples[1:] if len(samples) >= 3 else samples
    summary.windows = len(samples)
    summary.steady_fps = sum(sample.fps for sample in steady) / len(steady)
    summary.min_fps = min(fps_values)
    summary.max_fps = max(fps_values)
    summary.first_frame = samples[0].frame
    summary.last_frame = samples[-1].frame
    keys = set()
    for sample in samples:
        keys.update(sample.fields)
    for key in keys:
        values = [sample.fields[key] for sample in steady if key in sample.fields]
        if values:
            summary.fields[key] = sum(values) / len(values)
    return summary


def describe_perf(summary):
    if summary.windows == 0:
        return "no [perf] windows found"
    return ("steady %.1f fps over %d window(s) (min %.1f / max %.1f, "
            "frames %d..%d)" % (summary.steady_fps, summary.windows,
                                summary.min_fps, summary.max_fps,
                                summary.first_frame, summary.last_frame))


def parse_vita_section_windows(boot_log):
    """Every vita_sections breakdown line in boot.log, in emission order."""
    windows = []
    if not boot_log:
        return windows
    for line in boot_log.splitlines():
        if VITA_SECTIONS_MARKER not in line:
            continue
        fields = {}
        for name, value in PERF_TOKEN_RE.findall(line):
            try:
                fields[name.lower()] = float(value)
            except ValueError:
                continue
        frames = int(fields.pop("frames", 0.0))
        windows.append(VitaSectionsWindow(frames=frames, fields=fields))
    return windows


def summarize_sections(windows):
    """Average the per-window breakdown, dropping the first (settle) window."""
    summary = VitaSectionsSummary()
    if not windows:
        return summary
    steady = windows[1:] if len(windows) >= 3 else windows
    summary.windows = len(windows)
    summary.frames = sum(window.frames for window in windows)
    keys = set()
    for window in windows:
        keys.update(window.fields)
    for key in keys:
        values = [window.fields[key] for window in steady
                  if key in window.fields]
        if values:
            summary.fields[key] = sum(values) / len(values)
    return summary


def parse_depth_query_batches(boot_log):
    """Every completed hardware visibility batch ([dq] first_batch) line."""
    batches = []
    if not boot_log:
        return batches
    for line in boot_log.splitlines():
        if DQ_FIRST_BATCH_MARKER not in line:
            continue
        match = DQ_FIRST_BATCH_RE.search(line)
        if match is None:
            continue
        groups = [int(value) for value in match.groups()]
        batches.append(DepthQueryBatch(requests=groups[0],
                                       visible=groups[1],
                                       core_sums=tuple(groups[2:6]),
                                       raw=line.strip()))
    return batches


def parse_depth_query_selftests(boot_log):
    """Every completed [AUTOTEST] dq_selftest verdict in boot.log.

    The pending form ("dq_selftest pending vis=.. occ=..") is deliberately
    ignored: it means the probe window closed before the hardware returned
    both verdicts.
    """
    selftests = []
    if not boot_log:
        return selftests
    for line in boot_log.splitlines():
        if DQ_SELFTEST_MARKER not in line:
            continue
        match = DQ_SELFTEST_RE.search(line)
        if match is None:
            continue
        selftests.append(DepthQuerySelftest(visible=int(match.group(1)),
                                            occluded=int(match.group(2)),
                                            raw=line.strip()))
    return selftests


def depth_selftest_passed(selftests):
    """True when the hook reported vis=1 occ=0 for the probes."""
    return any(selftest.passed() for selftest in selftests)


def save_boot_log(out_dir, scenario_name, boot_log):
    """Archive the fetched boot.log next to the scenario screenshots."""
    if not boot_log:
        return None
    path = out_dir / ("%s_boot.log" % scenario_name)
    try:
        path.write_text(boot_log, encoding="utf-8", errors="replace")
    except OSError as exc:
        print("   WARNING: could not save %s: %s" % (path, exc))
        return None
    return path


def perf_sample_count(ftp):
    """Number of [perf] windows currently in boot.log."""
    if ftp is None:
        return 0
    try:
        return len(parse_perf_samples(fetch_boot_log(ftp)))
    except (ftplib.error_perm, OSError, EOFError):
        return 0


def wait_for_perf_windows(ftp, count, timeout_seconds, poll_interval=3.0):
    """Wait until ``count`` new [perf] windows appear in boot.log."""
    base = perf_sample_count(ftp)
    deadline = time.time() + timeout_seconds
    seen = 0
    while time.time() < deadline:
        time.sleep(poll_interval)
        seen = perf_sample_count(ftp) - base
        if seen >= count:
            return True, seen
    return False, max(seen, 0)


class VitaCompanion:
    """vitacompanion TCP control channel (one short-lived connection per cmd)."""

    def __init__(self, host, port, timeout=5.0):
        self._addr = (host, port)
        self._timeout = timeout

    def close(self):
        pass

    def send(self, command):
        with socket.create_connection(self._addr, timeout=self._timeout) as sock:
            sock.settimeout(self._timeout)
            sock.sendall((command + "\n").encode("ascii"))
            try:
                reply = sock.recv(4096).decode("utf-8", errors="replace").strip()
            except OSError:
                reply = ""
        time.sleep(0.05)
        return reply

    def quit_all(self):
        self.send("quit all")

    def launch(self, title_id):
        self.send("launch " + title_id)

    def press(self, button, hold=1.0):
        self.send("press " + button)
        time.sleep(hold)
        self.send("release " + button)

    def hold(self, button):
        self.send("press " + button)

    def release(self, button):
        self.send("release " + button)

    def move_stick(self, x, y, seconds, stick="left-stick"):
        self.send("press %s %d %d" % (stick, x, y))
        time.sleep(seconds)
        self.send("release " + stick)


class VitaFtp:
    """FTP access to ux0: on the console."""

    def __init__(self, host, port, timeout=10.0):
        self._host = host
        self._port = port
        self._timeout = timeout
        self._ftp = None

    def connect(self):
        self._ftp = ftplib.FTP()
        self._ftp.connect(self._host, self._port, timeout=self._timeout)
        self._ftp.login()
        self._ftp.set_pasv(True)

    def close(self):
        if self._ftp is not None:
            try:
                self._ftp.quit()
            except (ftplib.error_perm, OSError):
                self._ftp.close()
            self._ftp = None

    def _ensure(self):
        if self._ftp is None:
            self.connect()

    def upload_text(self, remote_path, text):
        self._ensure()
        data = io.BytesIO(text.encode("ascii"))
        self._ftp.storbinary("STOR " + remote_path, data)

    def upload_file(self, remote_path, local_path):
        self._ensure()
        with open(local_path, "rb") as handle:
            self._ftp.storbinary("STOR " + remote_path, handle)

    def size(self, remote_path):
        self._ensure()
        try:
            return self._ftp.size(remote_path)
        except (ftplib.error_perm, OSError):
            return None

    def ensure_dir(self, remote_dir):
        """Make sure an app subdirectory exists (VPK layout, not a dir tree)."""
        self._ensure()
        parent, _, name = remote_dir.rpartition("/")
        entries = self.list_dir(parent or "/")
        if name in entries:
            return True
        try:
            self._ftp.mkd(remote_dir)
        except ftplib.error_perm as exc:
            raise RuntimeError("cannot create %s: %s" % (remote_dir, exc))
        return True

    def download_text(self, remote_path, missing_ok=False):
        self._ensure()
        data = io.BytesIO()
        try:
            self._ftp.retrbinary("RETR " + remote_path, data.write)
        except ftplib.error_perm as exc:
            if missing_ok and "550" in str(exc):
                return None
            raise
        return data.getvalue().decode("utf-8", errors="replace")

    def delete(self, remote_path, missing_ok=True):
        self._ensure()
        try:
            self._ftp.delete(remote_path)
        except ftplib.error_perm as exc:
            if missing_ok and "550" in str(exc):
                return False
            raise
        return True

    def list_dir(self, remote_dir):
        self._ensure()
        entries = []
        try:
            self._ftp.dir(remote_dir, entries.append)
        except ftplib.error_perm:
            return []
        names = []
        for line in entries:
            fields = line.split()
            if fields:
                names.append(fields[-1])
        return names


def build_config(scenario):
    # warp_mission/warp_room are what set cfg->warp in
    # vita/platform/vita_autotest.cpp, so a no_warp scenario must leave both
    # keys out entirely (writing warp=0 would only log an unknown key) to
    # keep the game on its normal cold boot path into the title screen.
    lines = []
    if not scenario.no_warp:
        lines.extend([
            "warp_mission=%d" % scenario.mission,
            "warp_room=%d" % scenario.room,
            "warp_delay_frames=%d" % scenario.warp_delay_frames,
        ])
    lines.extend([
        "give_camera=%d" % (1 if scenario.give_camera else 0),
        "log_state=%d" % (1 if scenario.log_state else 0),
        "log_interval_frames=60",
        "dq_selftest=%d" % (1 if scenario.dq_selftest else 0),
    ])
    return "\n".join(lines) + "\n"


def capture_screenshot(out_dir, label, scenario, index, device, filename=None):
    if filename is None:
        path = out_dir / ("%s_%02d_%s.jpg" % (scenario, index, label))
    else:
        path = out_dir / filename
    cmd = ["imagesnap", "-d", device, "-w", "0.6", str(path)]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True)
    if proc.returncode != 0:
        return None, "imagesnap failed: %s" % (proc.stderr.strip() or proc.stdout.strip())
    return path, None


def run_steps(steps, companion, out_dir, scenario_name, imagesnap_device,
              ftp=None, marks=None):
    shots = []
    errors = []
    index = 0
    if marks is not None:
        marks.setdefault("arrival", perf_sample_count(ftp))
    for step in steps:
        kind = step[0]
        if kind == "pause":
            time.sleep(step[1])
        elif kind == "press":
            companion.press(step[1], step[2])
        elif kind == "move":
            _, seconds, x, y = step
            companion.move_stick(x, y, seconds)
        elif kind == "screenshot":
            index += 1
            filename = step[2] if len(step) > 2 else None
            path, err = capture_screenshot(out_dir, step[1], scenario_name,
                                           index, imagesnap_device, filename)
            if path is not None:
                shots.append(str(path))
            else:
                errors.append(err)
        elif kind == "mark":
            if marks is not None:
                marks[step[1]] = perf_sample_count(ftp)
        elif kind == "wait_perf":
            count, timeout = step[1], step[2]
            ok, seen = wait_for_perf_windows(ftp, count, timeout)
            if not ok:
                errors.append(
                    "failed to see %d new [perf] window(s) within %.0f s "
                    "(saw %d)" % (count, timeout, seen))
    return shots, errors


def fetch_boot_log(ftp, attempts=2):
    try:
        return ftp.download_text(BOOT_LOG_REMOTE_PATH, missing_ok=True)
    except (ftplib.error_perm, OSError, EOFError):
        ftp.close()
        return None if attempts <= 1 else fetch_boot_log(ftp, attempts - 1)


def wait_for_marker(ftp, marker, timeout_seconds, poll_interval=3.0):
    """Poll boot.log over FTP until the marker appears (or timeout)."""
    deadline = time.time() + timeout_seconds
    tail = ""
    while time.time() < deadline:
        text = fetch_boot_log(ftp)
        if text:
            tail = text
            if marker in text:
                return True, text
        time.sleep(poll_interval)
    return False, tail


def find_psp2core_dumps(ftp):
    names = ftp.list_dir(UX0_DATA_DIR)
    return sorted(n for n in names if n.startswith("psp2core-"))


def title_screen_up(boot_log):
    """True when boot.log shows the live title screen was reached."""
    if not boot_log:
        return False
    for line in boot_log.splitlines():
        if AUTOTEST_GAME_READY in line and AUTOTEST_TITLE_READY in line:
            return True
    return False


def wait_for_title_screen(ftp, companion, timeout_seconds, poll_interval=3.0):
    """Wait for a warp-less cold boot to reach the live title screen.

    Returns (ok, boot_log, skipped_intro). A config without warp keys leaves
    the hook in AUTOTEST_WAIT_DELAY on the title screen, so it logs
    "[AUTOTEST] config loaded" at boot and then "[AUTOTEST] game ready ...
    (mode=title)" once OUTGAME_MODE_TITLE is stable, but never the warp
    completion marker. The Tecmo logo advances on its own after its 240 fade
    frames, so the title normally comes up unprompted; if the marker never
    appears, one START press is sent because that is the button
    OUTGAME_MODE_LOGO checks (outgame/outgame.cpp) and the title screen never
    reacts to it before the marker is up.
    """
    ok, boot_log = wait_for_marker(ftp, AUTOTEST_CONFIG_LOADED,
                                   min(timeout_seconds, 30.0))
    if not ok:
        return False, boot_log, False

    ok, boot_log_ready = wait_for_marker(ftp, AUTOTEST_GAME_READY,
                                        timeout_seconds)
    if ok:
        return True, boot_log_ready or boot_log, False

    print("   title screen not up after %.0f s, pressing start to skip the "
          "intro" % timeout_seconds)
    companion.press("start", 0.3)
    ok, boot_log_ready = wait_for_marker(ftp, AUTOTEST_GAME_READY,
                                        timeout_seconds)
    return ok, boot_log_ready or boot_log, True


def saw_finder_state(boot_log):
    if not boot_log:
        return False
    return re.search(r"\[AUTOTEST\] state .* finder=1", boot_log) is not None


def slice_perf_samples(samples, marks, start_mark, end_mark):
    start = marks.get(start_mark, 0)
    end = marks[end_mark] if end_mark is not None else len(samples)
    if end is None:
        end = len(samples)
    return samples[start:end]


def apply_deploy_plan(ftp, plan):
    """Push eboot.bin plus the shader payload into the installed app."""
    notes = []
    print("   deploying %s" % plan.eboot_local)
    ftp.ensure_dir(plan.shader_remote_dir)
    if plan.eboot_local.is_file():
        ftp.upload_file(plan.eboot_remote, plan.eboot_local)
        uploaded = ftp.size(plan.eboot_remote)
        expected = plan.eboot_local.stat().st_size
        print("     eboot.bin -> %s (%s)" % (plan.eboot_remote, expected))
        if uploaded is not None and uploaded != expected:
            notes.append("eboot size mismatch after upload: remote %d, local %d"
                         % (uploaded, expected))
    for local, remote in plan.files:
        ftp.upload_file(remote, local)
    print("     %d shader file(s) -> %s" % (len(plan.files),
                                           plan.shader_remote_dir))
    for warning in plan.warnings:
        notes.append("deploy: " + warning)
    return notes


def run_scenario(scenario, args, out_dir, deploy_plan=None, deploy_state=None):
    result = ScenarioResult(scenario=scenario.name, mission=scenario.mission,
                            room=scenario.room, chapter=scenario.chapter)
    cfg_text = build_config(scenario)

    print("== scenario %s ==" % scenario.name)
    if scenario.description:
        print("   %s" % scenario.description)
    print("   autotest.cfg:\n%s" % "\n".join(
        "     " + line for line in cfg_text.strip().splitlines()))

    if args.dry_run:
        print("   dry-run: no device commands would be issued")
        result.passed = True
        result.warp = "n/a (no warp)" if scenario.no_warp else "dry-run"
        result.notes.append("dry-run: steps=%s" % (
            ", ".join(s[0] for s in scenario.steps) or "none"))
        if scenario.no_warp:
            result.notes.append(
                "dry-run: no warp marker is awaited, the runner waits for "
                "%s with %s" % (AUTOTEST_GAME_READY, AUTOTEST_TITLE_READY))
        return result

    companion = VitaCompanion(args.host, args.tcp_port, args.command_timeout)
    ftp = VitaFtp(args.host, args.ftp_port, args.ftp_timeout)

    uploaded = False
    # Latest boot.log text seen for this scenario; archived to out_dir in the
    # finally block so every run keeps its log next to the screenshots.
    boot_log_latest = None
    try:
        # Stop any running instance, then stage the config.
        companion.quit_all()
        time.sleep(2.0)

        ftp.delete(CFG_REMOTE_PATH, missing_ok=True)
        ftp.delete(BOOT_LOG_REMOTE_PATH, missing_ok=True)

        if deploy_plan is not None and deploy_state is not None \
                and not deploy_state.get("deployed"):
            try:
                result.notes.extend(apply_deploy_plan(ftp, deploy_plan))
                deploy_state["deployed"] = True
            except (ftplib.error_perm, OSError, RuntimeError) as exc:
                result.notes.append("deploy failed: %s" % exc)
                ftp.close()
                return result

        ftp.upload_text(CFG_REMOTE_PATH, cfg_text)
        uploaded = True
        print("   uploaded autotest.cfg")

        dumps_before = set(find_psp2core_dumps(ftp))

        companion.launch(args.title_id)
        time.sleep(4.0)

        skipped_intro = False
        if scenario.no_warp:
            print("   launched %s, waiting for the title screen (no warp)..."
                  % args.title_id)
            ok, boot_log, skipped_intro = wait_for_title_screen(
                ftp, companion, args.warp_timeout)
            if not ok:
                result.warp = "TIMEOUT waiting for the title screen"
                result.notes.append(
                    "%s with %s not found within %d s and one start press"
                    % (AUTOTEST_GAME_READY, AUTOTEST_TITLE_READY,
                       args.warp_timeout))
            else:
                result.warp = "n/a (no warp)"
        else:
            print("   launched %s, waiting for warp completion..."
                  % args.title_id)
            ok, boot_log = wait_for_marker(ftp, AUTOTEST_WARP_COMPLETE,
                                           args.warp_timeout)
            if not ok:
                # Configs without a warp emit the plain "ready" marker instead.
                ok_ready, boot_log_ready = wait_for_marker(ftp, AUTOTEST_READY,
                                                          5.0)
                if ok_ready:
                    ok = True
                    boot_log = boot_log_ready or boot_log
            if ok:
                result.warp = "completed"
        if not ok:
            if not scenario.no_warp:
                result.warp = "TIMEOUT waiting for %s" % AUTOTEST_WARP_COMPLETE
                result.notes.append("warp marker not found within %d s" %
                                    args.warp_timeout)
            if boot_log:
                boot_log_latest = boot_log
                result.notes.append("boot.log tail:\n%s" % "\n".join(
                    "     " + l for l in boot_log.strip().splitlines()[-12:]))
            return result
        boot_log_latest = boot_log
        if skipped_intro:
            result.notes.append(
                "the intro did not finish on its own: one start press was "
                "sent to leave the Tecmo logo")
        if scenario.no_warp and not title_screen_up(boot_log):
            result.notes.append(
                "%s reported a stable game state without %s, so the measured "
                "phases are not the title screen"
                % (AUTOTEST_GAME_READY, AUTOTEST_TITLE_READY))
        print("   %s, settling %.0f s"
              % ("title screen up" if scenario.no_warp else "warp completed",
                 scenario.settle_seconds))
        time.sleep(scenario.settle_seconds)

        marks = {}
        shots, step_errors = run_steps(scenario.steps, companion, out_dir,
                                       scenario.name, args.imagesnap_device,
                                       ftp=ftp, marks=marks)
        result.screenshots = shots
        result.notes.extend(step_errors)

        boot_log = fetch_boot_log(ftp) or boot_log
        boot_log_latest = boot_log
        samples = parse_perf_samples(boot_log)
        result.perf = summarize_perf(samples)
        result.fps = result.perf.fps_text()
        result.sections = summarize_sections(
            parse_vita_section_windows(boot_log))
        for batch in parse_depth_query_batches(boot_log):
            result.depth_queries.append(batch)
            result.notes.append(batch.describe())
        for selftest in parse_depth_query_selftests(boot_log):
            result.depth_selftests.append(selftest)
            result.notes.append(selftest.describe())
        phase_ok = True
        for phase, start_mark, end_mark in scenario.phase_of_marks:
            summary = summarize_perf(
                slice_perf_samples(samples, marks, start_mark, end_mark))
            result.phase_perf[phase] = summary
            if summary.windows >= scenario.min_phase_windows:
                continue
            phase_ok = False
            if start_mark not in marks:
                reason = "the '%s' mark was never reached" % start_mark
            else:
                reason = "%d [perf] window(s)" % summary.windows
            result.notes.append(
                "phase [%s]: %s, expected at least %d window(s)"
                % (phase, reason, scenario.min_phase_windows))

        if scenario.expect_finder and not saw_finder_state(boot_log):
            result.notes.append("finder=1 state line not observed in boot.log")

        if scenario.expect_depth_query and not result.depth_queries:
            result.notes.append(
                "no [dq] first_batch line in boot.log: either no depth query "
                "batch completed in this room (the visibility ring is only fed "
                "where MikuPan_CheckPointDepthKeyed() runs, i.e. a ghost or a "
                "furniture spirit point inside the viewfinder), or the backend "
                "still prints that line with printf() to stdout instead of "
                "MikuPan_DiagLog(), which is what boot.log captures")

        if scenario.expect_depth_query and result.depth_queries \
                and not any(b.has_result() for b in result.depth_queries):
            result.notes.append(
                "every [dq] first_batch line summed to all-zero core sums, so "
                "sceGxm returned no visibility result")

        if scenario.expect_dq_selftest and not result.depth_selftests:
            result.notes.append(
                "no [AUTOTEST] dq_selftest line in boot.log: the scenario "
                "uploads dq_selftest=1, so either the probe window closed "
                "before the visibility ring returned both verdicts (see the "
                "[AUTOTEST] dq_selftest pending line), or the build is not the "
                "GXM backend")
        elif scenario.expect_dq_selftest \
                and not depth_selftest_passed(result.depth_selftests):
            result.notes.append(
                "dq_selftest verdict wrong: expected vis=1 occ=0, got %s"
                % ", ".join(selftest.describe()
                            for selftest in result.depth_selftests))

        if scenario.expect_perf_windows > result.perf.windows:
            result.notes.append(
                "expected at least %d [perf] window(s), saw %d"
                % (scenario.expect_perf_windows, result.perf.windows))

        dumps_after = set(find_psp2core_dumps(ftp))
        result.crash_dumps = sorted(dumps_after - dumps_before)

        depth_ok = (not scenario.expect_depth_query
                    or any(batch.has_result() for batch in result.depth_queries))
        selftest_ok = (not scenario.expect_dq_selftest
                       or depth_selftest_passed(result.depth_selftests))
        # A no_warp scenario never completes a warp: it is booted straight
        # into the title screen instead, which is what the PASS check needs
        # to accept, together with the title marker that proves it.
        warp_ok = scenario.no_warp or result.warp == "completed"
        title_ok = not scenario.no_warp or title_screen_up(boot_log)
        result.passed = (
            warp_ok
            and title_ok
            and not result.crash_dumps
            and (not scenario.expect_finder or saw_finder_state(boot_log))
            and depth_ok
            and selftest_ok
            and phase_ok
            and result.perf.windows >= scenario.expect_perf_windows
            and all("failed" not in n for n in result.notes)
        )

        print("   perf: %s" % describe_perf(result.perf))
        detail = format_perf_detail(result.perf.fields)
        if detail:
            print("   perf: %s" % detail)
        print("   sections: %s" % result.sections.describe())
        for batch in result.depth_queries:
            print("   %s" % batch.describe())
        for selftest in result.depth_selftests:
            print("   %s" % selftest.describe())
        for phase, summary in result.phase_perf.items():
            print("   perf [%s]: %s" % (phase, describe_perf(summary)))
            phase_detail = format_perf_detail(summary.fields)
            if phase_detail:
                print("   perf [%s]: %s" % (phase, phase_detail))
        return result
    finally:
        try:
            if uploaded and not args.keep_cfg:
                ftp.delete(CFG_REMOTE_PATH, missing_ok=True)
                print("   deleted autotest.cfg (normal play restored)")
        except OSError as exc:
            print("   WARNING: failed to delete autotest.cfg: %s" % exc)
        # Always keep the fetched log next to the screenshots, whatever path
        # this scenario took.
        log_path = save_boot_log(out_dir, scenario.name, boot_log_latest)
        if log_path is not None:
            result.boot_log_path = str(log_path)
            print("   boot.log saved: %s" % log_path)
        companion.close()
        ftp.close()


def print_chapter_table(results):
    chapters = [r for r in results if r.chapter >= 0]
    if not chapters:
        return
    print("")
    print("CHAPTER SWEEP")
    header = "%-12s %-9s %-6s %-8s %-18s %s" % (
        "CHAPTER", "MISSION", "ROOM", "FPS", "CRASH DUMPS", "RESULT")
    print(header)
    print("-" * len(header))
    for result in chapters:
        print("%-12s %-9d %-6d %-8s %-18s %s" % (
            result.scenario, result.mission, result.room, result.fps,
            ", ".join(result.crash_dumps) or "none",
            "PASS" if result.passed else "FAIL"))
    print("-" * len(header))


def print_summary(results):
    print("")
    print("=" * 78)
    print("AUTOTEST SUMMARY")
    print("=" * 78)
    header = "%-16s %-7s %-8s %-18s %-22s %s" % (
        "SCENARIO", "RESULT", "FPS", "CRASH DUMPS", "WARP", "PERF")
    print(header)
    print("-" * len(header))
    failures = 0
    for r in results:
        status = "PASS" if r.passed else "FAIL"
        if not r.passed:
            failures += 1
        perf_column = ("%d win" % r.perf.windows) if r.perf.windows else "none"
        print("%-16s %-7s %-8s %-18s %-22s %s" % (
            r.scenario, status, r.fps,
            ", ".join(r.crash_dumps) or "none", r.warp, perf_column))
    print("-" * len(header))

    for r in results:
        print("perf [%s]: %s" % (r.scenario, describe_perf(r.perf)))
        detail = format_perf_detail(r.perf.fields)
        if detail:
            print("  %s" % detail)
        print("  %s" % r.sections.describe())
        for batch in r.depth_queries:
            print("  %s" % batch.describe())
        for selftest in r.depth_selftests:
            print("  %s" % selftest.describe())
        for phase, summary in r.phase_perf.items():
            print("  %s: %s" % (phase, describe_perf(summary)))
            phase_detail = format_perf_detail(summary.fields)
            if phase_detail:
                print("    %s" % phase_detail)
        gameplay = r.phase_perf.get("gameplay")
        menu = r.phase_perf.get("menu")
        if gameplay is not None and menu is not None and gameplay.windows \
                and menu.windows:
            delta = menu.steady_fps - gameplay.steady_fps
            print("  menu vs gameplay: %.1f fps -> %.1f fps (%+.1f)"
                  % (gameplay.steady_fps, menu.steady_fps, delta))
        title = r.phase_perf.get("title")
        main_menu = r.phase_perf.get("main_menu")
        if title is not None and main_menu is not None and title.windows \
                and main_menu.windows:
            delta = main_menu.steady_fps - title.steady_fps
            print("  main_menu vs title: %.1f fps -> %.1f fps (%+.1f)"
                  % (title.steady_fps, main_menu.steady_fps, delta))

    print_chapter_table(results)

    print("-" * 78)
    for r in results:
        if r.screenshots:
            print("screenshots [%s]:" % r.scenario)
            for shot in r.screenshots:
                print("  %s" % shot)
        if r.boot_log_path:
            print("boot.log [%s]: %s" % (r.scenario, r.boot_log_path))
        for note in r.notes:
            print("notes [%s]: %s" % (r.scenario, note))
    print("=" * 78)
    total = len(results)
    print("%d/%d scenarios passed" % (total - failures, total))
    return failures == 0


def main():
    parser = argparse.ArgumentParser(
        description="Automated PS Vita autotest runner "
                    "(FTP + vitacompanion + imagesnap).")
    parser.add_argument("--host", default=DEFAULT_HOST,
                        help="console IP (default %(default)s)")
    parser.add_argument("--ftp-port", type=int, default=DEFAULT_FTP_PORT,
                        help="FTP port (default %(default)s)")
    parser.add_argument("--tcp-port", type=int, default=DEFAULT_TCP_PORT,
                        help="vitacompanion TCP port (default %(default)s)")
    parser.add_argument("--title-id", default=DEFAULT_TITLE_ID, choices=[DEFAULT_TITLE_ID],
                        help="Project Zero EU title ID")
    parser.add_argument("--scenario", action="append", default=[],
                        choices=sorted(list(builtin_scenarios()) + [CHAPTERS_SWEEP]),
                        help="built-in scenario to run (repeatable); "
                             "chapters_sweep expands to one warp per chapter")
    parser.add_argument("--mission", type=int, choices=range(0, 5),
                        help="custom warp: mission 0=Prologue..4=Night 4")
    parser.add_argument("--room", type=int, choices=range(0, load_free_room_count()),
                        help="custom warp: free-mode room index (0..%d); "
                             "retargets big_room or ghost_depth when one of "
                             "those scenarios is requested" % max_free_room())
    parser.add_argument("--warp-delay-frames", type=int, default=30,
                        help="warp_delay_frames for custom scenarios "
                             "(default %(default)s)")
    parser.add_argument("--give-camera", action="store_true",
                        help="grant Camera Obscura for custom scenarios")
    parser.add_argument("--settle-seconds", type=float, default=None,
                        help="override the per-scenario settle time")
    parser.add_argument("--warp-timeout", type=float, default=180.0,
                        help="seconds to wait for the warp marker")
    parser.add_argument("--command-timeout", type=float, default=5.0,
                        help="vitacompanion socket timeout")
    parser.add_argument("--ftp-timeout", type=float, default=10.0,
                        help="FTP connection timeout")
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR,
                        help="screenshot/log output directory "
                             "(default %(default)s)")
    parser.add_argument("--imagesnap-device", default=DEFAULT_IMAGESNAP_DEVICE,
                        help="imagesnap device name (default %(default)s)")
    parser.add_argument("--deploy-gxm", action="store_true",
                        help="upload eboot.bin and the GXP shader payload to "
                             "the installed app before the first launch")
    parser.add_argument("--no-screenshots", action="store_true",
                        help="skip imagesnap captures")
    parser.add_argument("--keep-cfg", action="store_true",
                        help="do not delete autotest.cfg on exit")
    parser.add_argument("--ignore-slot", action="store_true",
                        help="skip the shared console slot check")
    parser.add_argument("--wait-online", type=float, nargs="?",
                        const=WAIT_ONLINE_BARE_SECONDS, default=0.0,
                        metavar="SECONDS",
                        help="retry the console TCP ping/connect every %.0f s "
                             "for up to SECONDS before failing (default 0 = "
                             "fail immediately, bare flag = %.0f)"
                             % (ONLINE_POLL_SECONDS, WAIT_ONLINE_BARE_SECONDS))
    parser.add_argument("--dry-run", action="store_true",
                        help="print the plan without touching the console")
    args = parser.parse_args()

    guard_console_slot(args)
    guard_console_online(args)

    deploy_plan = None
    if args.deploy_gxm:
        deploy_plan = build_deploy_plan(args.title_id)
        print(describe_deploy_plan(deploy_plan, verbose=args.dry_run))

    room_override_used = bool(args.room is not None and any(
        builtin_scenarios()[name].room_override for name in args.scenario))

    scenarios = []
    for name in args.scenario:
        if name == CHAPTERS_SWEEP:
            scenarios.extend(chapter_scenarios())
            continue
        scenario = builtin_scenarios()[name]
        if args.room is not None and scenario.room_override:
            scenario = replace(scenario, room=args.room)
        scenarios.append(scenario)

    if args.mission is not None or (args.room is not None and not room_override_used):
        scenarios.append(Scenario(
            name="custom",
            mission=args.mission if args.mission is not None else 0,
            room=args.room if args.room is not None else 0,
            give_camera=args.give_camera,
            warp_delay_frames=args.warp_delay_frames,
            settle_seconds=args.settle_seconds if args.settle_seconds else 4.0,
            steps=(
                pause_step(2.0),
                screenshot_step("arrival"),
                move_step(3.0, 128, 96),
                screenshot_step("after_walk"),
            ),
            description="Custom warp.",
        ))
    if not scenarios:
        parser.error("nothing to do: use --scenario and/or --mission/--room")

    out_dir = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)

    for scenario in scenarios:
        if args.no_screenshots:
            scenario.steps = tuple(
                s for s in scenario.steps if s[0] != "screenshot")
        if args.settle_seconds is not None:
            scenario.settle_seconds = args.settle_seconds

    deploy_state = {"deployed": False}
    results = []
    for scenario in scenarios:
        results.append(run_scenario(scenario, args, out_dir,
                                    deploy_plan=deploy_plan,
                                    deploy_state=deploy_state))

    ok = print_summary(results)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
