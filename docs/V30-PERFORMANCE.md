# V30 performance measurements on PS Vita

Project Zero EU on a PS Vita, 11–13 December 2026 UTC. Reference V29 uses port `df8ff08` and engine `3327e5e`. This beta ships **EU only**. Some development tests used a separate headless build with US data. All measurements on Vita use the EU game.

## Local mirror fix after v1.00 Beta

The test VPK has SHA-256 `bbc44564b9062fef8da2fe0781a34b757d5b307d65676bb5422b81efb27e5f6e`.
The public beta results below still describe the original release.

On 13 December we walked Miku from (22243, 0, 8563) in Night 1 room 002,
around the obstruction and up to the mirror with the Camera Obscura down.
We kept pushing toward the glass until Z stopped at 14924. The camera
showed Miku's reflection in every retained contact shot. A wall stop or a
direct warp to the mirror can miss the slowdown. The runs used the same
960 × 544 scene and viewport at 444/222/222/166 MHz. Position samples
were 15 frames apart. The precise angle and horizontal position varied.

| EU build and setting | X at glass | Approach FPS | At glass FPS | Updates/s at glass | Late at glass / total |
| --- | ---: | ---: | ---: | ---: | ---: |
| Beta, 30, JP | 22530 | 20.28 | 23.66 | 23.66 | 104 / 195 |
| Reflection batching only, 30, JP | 22657 | 20.72 | 26.25 | 26.30 | 68 / 240 |
| Batching and lighting, 30, JP | 22397 | 29.97 | 29.97 | 59.94 | 0 / 270 |
| Batching and lighting, 30, EU | 22474 | 29.97 | 29.97 | 59.94 | 0 / 270 |
| Batching and lighting, experimental 60, JP | 22275 | 37.39 | 36.23 | 59.94 | 0 / 330 |

JP uses the optional Japanese pack with gamma 1.20. EU uses the original
assets at gamma 1.00. The approach starts at the last near stop and ends
at the first sample of the final stationary position. Late means a gap of
more than two display refreshes in every row, including the experimental
mode. That mode still misses its one-refresh target. The two fixed 30 FPS
runs held normal speed throughout the approach and contact, with no gaps
over two refreshes across 555 JP and 510 EU intervals. The moving and
stationary intervals are contiguous. No trace records were dropped.

The slowest sustained point in the beta was slightly **before** the glass.
For 90 intervals near Z 13818, the beta displayed 17.02 FPS. Batching
compatible geometry brought reflected draws from 294 to 206 and buffer
uploads across the frame from 437 to 104, but reached only 17.13 FPS.
The GPU interval between the end of the reflection and the end of the
next scene was still 43.08 ms at the median. Using fixed light indices and
vector arithmetic in the three-spot fragment shaders brought that interval
to 18.37 ms and the display to 29.97 FPS. The reflection itself took about
5 ms in all three cases. Its dimensions and update rate are unchanged.

A separate diagnostic build replayed eight opaque samples and eight
repeat controls. Of 2,184,836 pixel comparisons, 59,943 differed by at
most one RGB step out of 255. Alpha matched throughout. The controls
matched exactly. These samples do not cover cutout pixels. The two shader
paths share the lighting formula. Only the cutout shader discards pixels.

The first view of the mirror earlier in the corridor still had a single
50 ms display interval in each 30 FPS run, including the beta. The first
frame of that view uploaded 427–439 buffers in the two fixed runs. The
long view containing the final approach had zero late frames over 1,373
JP and 1,287 EU intervals. These longer windows include the measurements
above. Other mirrors and later chapters need separate playtests.

## 25th anniversary EU beta v1.00

### Release build

The EU VPK has SHA-256 `7757b4188e5e577c2e4557c97f905739ad8a2a57876cdd7d3fb83a07110adfe5`.
The only code change since the preceding candidate was the title credit layout.
The same physical Vita ran a fresh Battle Mode stage 0 launch for each setting,
at 444/222/222/166 MHz. Both traces confirm a 960 × 544 scene and a 960 × 544
viewport. All effects were enabled. The camera stayed down for this test.

| Target | First 600 updates, FPS | Full sample, FPS | Game updates/s | Displayed frames | Updates |
| --- | ---: | ---: | ---: | ---: | ---: |
| 30 FPS | 29.97 | 29.97 | 59.94 | 2,075 | 4,150 |
| 60 FPS (Experimental) | 56.04 | 50.75 | 59.95 | 3,514 | 4,150 |

Each sample starts 100 updates after the first full 3D scene and lasts about
69 seconds. At the default setting, all 2,075 frames took two refreshes.
In experimental mode, 2,878 frames took one refresh and 636 took two.
The extra updates kept the simulation close to its normal rate. Neither run
needed the variable-speed fallback. The extended default window also had
zero missed targets across 2,169 intervals. It overlaps the shorter sample.

These are measurements from the Vita's display callbacks. The USB recording
can miss frames. Raising the Camera Obscura, taking a photo and loading a
room each exercise different paths. The samples below cover more of those
cases. Enemy movement varies even when the player stands still.

### Night 1 mirror in room 002

A player took the release build from the Entrance Hall through room 002 to
room 003 on 13 December. This run used the Japanese pack, native resolution
and **60 FPS (Experimental)**. With the mirror in view,
the visible counter read **16–21 FPS** for about five seconds, then briefly
**19–20 FPS** as the camera angle changed. The player could continue
through the next door. These short readings were sampled every half second
from the on-screen counter. They are separate from frame timing tests. The
300-frame log windows ending at frames 5,700 and 6,000 report 58 and 200
mirror draws per frame respectively, and 79 and 314 buffer updates.
Multiple camera angles contribute to each window. They show where to profile
next but do not establish which individual operation causes the slowdown.

We then tested **30 FPS** on the same console with the unchanged EU VPK.
We started in room 002 at (22243, 0, 8563), walked along the same corridor
with the camera down and stopped twice with Miku visible in the mirror.
Each row covers 90 consecutive display intervals at rest. The runs used
the same stick commands, but movement and the precise stopping points
differed. Use these samples to identify the slowdown. The camera angles
differ too much to compare the cost of the two models.

| Assets | Position (X, Z) | Trace frames | Display FPS | Game updates/s | Gaps over two refreshes |
| --- | --- | --- | ---: | ---: | ---: |
| EU | 22243, 8563 | 1103–1192 | 29.97 | 59.93 | 0 |
| EU | 22330, 13526 | 1718–1807 | 20.13 | 23.04 | 87 |
| EU | 22386, 13758 | 1913–2002 | 17.51 | 17.51 | 90 |
| EU with Japanese pack | 22243, 8563 | 1054–1143 | 29.97 | 59.95 | 0 |
| EU with Japanese pack | 22331, 13616 | 1744–1833 | 19.06 | 21.82 | 90 |
| EU with Japanese pack | 22379, 13811 | 1954–2043 | 17.40 | 17.40 | 90 |

At the closer stop both runs advanced only once per displayed frame for
all 90 frames. This affects game speed in both frame rate modes. There
were about 293 draws in the reflection and 432–436 buffer uploads across
each complete frame. Both traces have zero dropped records and confirm
a 960 × 544 scene and full viewport. An earlier diagnostic start at
(22250, 0, 14500) had a different camera and cache history and held the
target. The slowdown remains in v1.00 Beta.

### Previous candidate and additional routes

These measurements use the EU candidate immediately before the title credits
were arranged on four lines. Its package
has SHA-256 `118d5ab2aa9511b131d8084d0ea4348de88f2f07d301ee7d236d2269ef2ba27d`.
The Vita reported 444/222/222/166 MHz. The scene and display both measured
960 × 544 with a full-screen viewport. All effects were enabled. The traces
record the Vita's display callbacks independently of the USB video feed.

Battle Mode stage 0 starts here 100 game updates after the first full 3D
scene. The opening covers 600 updates. The longer window includes the opening
and ends on the last complete frame within 4,150 updates. Enemy movement and
attack timing differ between runs. Each row represents a separate launch.

| Target | Opening FPS | Longer window FPS | Game updates/s | Frames | Updates |
| --- | ---: | ---: | ---: | ---: | ---: |
| 30, run 1 | 29.97 | 29.97 | 59.94 | 2,075 | 4,150 |
| 30, run 2 | 29.97 | 29.97 | 59.94 | 2,075 | 4,150 |
| 60 experimental, run 1 | 55.24 | 48.05 | 59.94 | 3,326 | 4,149 |
| 60 experimental, run 2 | 55.24 | 49.11 | 59.94 | 3,400 | 4,149 |

The 30 FPS default kept the same pace across both extended samples from
warp +360 through +2,528. All 2,169 frame intervals in each run lasted two
refreshes. The cloth sequence from warp +250 for 1,130 intervals and the
courtyard for 970 intervals also held this cadence. No sample switched to
variable speed. This coverage is limited to the tested routes.

The experimental setting ran two updates on 823 and 749 frames respectively
in the longer battle samples. This kept gameplay near normal speed while the
display rate varied. The default is recommended for consistent frame timing.

In the first hall, the 30 FPS mode delivered every interval on time in two
400-frame samples, one with the camera down and one with the finder raised.
Experimental mode reached 59.94 FPS down and 58.77 FPS raised, with 59.94 game
updates per second in both samples. Position was fixed within each run. Two
earlier attempts were excluded because the finder closed immediately or the
character was still moving when the test recorded its starting position.

Each release run took one photo with PNG export off. Of 154 frames during
each photo, one interval at entry lasted 33.36 ms in default mode and 50.05 ms
in experimental mode. The remaining frames took one refresh each, including
129 preview frames and the 20-frame fade. The in-memory photo commit used
12.48 and 12.50 ms of CPU time. These samples exclude writing an album to
storage.

## Earlier builds and experiments

Development builds before the linear-stride texture fix could display
incorrect or black video frames. Their timings below describe those builds
only. Use the release measurements above for the current performance target.

### Native 30 and experimental 60 FPS on 13 December

The first EU candidate with both settings (`EXP7`, VPK SHA-256 `74d66110ba250370887d86f5ca5ede64e9bcef11ea8d2fbe4767395262ef36ea`) used 960 × 544 for the scene, depth surface and display. The first viewport covered the full screen. The clocks were 444/222/222/166 MHz. All effects were enabled. These tests used the black finder surround, the EU soundtrack and no gyroscope.

For Battle Mode stage 0 the comparison starts 100 updates after the first full 3D scene, identified by six or more passes and over 290 draws after warp + 210. The longer window ends at the last complete frame before the next 4,150 updates have elapsed. Experimental mode had one fewer update at the boundary. Enemy timing varies between attempts. FPS use display callbacks and updates/s use the game loop clock.

| Setting | Window | Frames | Updates | Display FPS | Updates/s |
| --- | --- | ---: | ---: | ---: | ---: |
| 30, run 1 | Opening | 300 | 600 | 29.97 | 59.94 |
| 30, run 2 | Opening | 300 | 600 | 29.97 | 59.94 |
| 60 experimental, run 1 | Opening | 563 | 600 | 56.24 | 59.92 |
| 60 experimental, run 2 | Opening | 555 | 600 | 55.44 | 59.97 |
| 30, run 1 | About 70 seconds | 2,075 | 4,150 | 29.86 | 59.72 |
| 30, run 2 | About 70 seconds | 2,075 | 4,150 | 29.85 | 59.70 |
| 60 experimental, run 2 | About 70 seconds | 2,931 | 4,149 | 42.18 | 59.73 |

With the 30 FPS target, 15 and 17 frames took a third refresh. Most delays were concentrated in the same attack. Neither run fell back to variable speed. In experimental mode, 1,722 frames lasted one refresh, 1,184 lasted two and 25 lasted three. The game used 1,218 additional updates to keep up. Heavy effects can still consume the entire frame budget.

In the first hall, the 30 FPS setting delivered all 400 intervals with the camera down and all 400 with it up on time. Experimental mode reached 59.94 FPS down and 52.81 FPS up. Both runs reached 59.94 updates/s in these windows. Of 154 frames during a photo, three were late in 30 mode and four in experimental mode. Both completed all 129 preview frames and the in-memory photo commit on time. The commit used 13.0 and 12.45 ms of CPU time respectively. A timed photo here does not exercise saving an album to storage.

### Seventh hardware session, effects and lighting

The later test build (`YP7`) still used a 960 × 544 scene and window. In the
same 4,150-update battle window it presented 2,075 frames at 29.97 FPS
and 59.94 updates/s. Every frame spanned two refreshes. Extending the
check to warp +360 through +2,528 gave 0 late frames out of 2,169,
compared with 15 and 17 on EXP7. These ranges overlap. The enemy took
different paths, so the two builds did not draw identical images.

One separate uncapped run of YP7 reached 57.12 display FPS and 57.11
updates/s across 1,500 frames. This sample did not include the heavy
attack seen in the longer test. It cannot establish a sustained 60 FPS.

The light programs process a pair of spotlights together. On the same
Vita executable, swapping the four light programs raised the first
600-frame uncapped result from 55.93 to 58.29 FPS. Comparison passes
found a maximum RGB difference of one level out of 255 relative to the
generic path. Alpha was identical. The selected heat variants keep both
texture reads. They matched the reference in all four channels on the
captured combat and cloth samples. The full negative effect and the
black fade also matched. A more general negative variant had a channel
discrepancy and was discarded. Timed comparison passes cause intentional
GPU waits and are excluded from the gameplay rates.

Texture preload now defers a bounded number of reads when a large game
read is in progress. This only happens after a full 64 KiB title read
has finished in less than 16 ms. Pending uploads still run. Storage
speed and the start time of disc requests vary between launches.

## How to read the rates

The frame trace measures the start of one frame to the start of the next. The last selected frame needs the next frame as its endpoint. The game loop can advance once or twice in that time. The 30 FPS option targets 60 game updates per second by running an undisplayed tick before the visible one. Heavy scenes can trigger a fallback to one tick. Counting just pictures would reward frequent fallback.

Run `python3 tools/parse_frametrace.py frametrace.bin --from-frame 1304 --to-frame 1903 --summary-only` for the fixed part of the first V30 standard Battle Mode run. Choose the frame range for the trace being inspected. Deltas from the display callback measure missed refreshes separately. The GPU notification timestamp includes queuing and observation delay.

For V2 traces, `python3 tools/analyze_vita_run.py frametrace.bin --start 1304 --count 600` returns the complete interval statistics in JSON. A run directory with `frametrace.bin`, `parameters.json` and `anchors.json` selects the benchmark windows automatically. For example, a battle run with `{"scene":"battle","limit":2160}` and `{"warp":1004}` selects 1304–1603, 1304–1903 and 1364–2863. The trace needs both the previous callback and the following frame. The tool rejects missing intervals, incomplete scene records, gate timeouts and changes of finder state inside a finder window.

These windows overlap. Keep their rates separate. Eight-scene samples and the six-scene attack signature help compare CPU work within a run. Their frame counts can vary with ghost behaviour. The reported rate always uses a contiguous window.

## First hardware session

Clocks were 444/222/222/166 MHz. The standard scene used 672×384, with 960×544 output, black finder surround and the original grain setting. Motion controls and undub were off. Frame tracing and scene markers were on throughout. Each run used a fresh launch, the same EU language selection and a scripted warp. No diagnostic suppression was active in the standard or compact results.

### Battle Mode, stage 0

Each fixed sample covers 600 frame intervals, from warp +300 through +899. The log shows room 10 and player position (22494, 0, 16172) throughout this range. Ghost poses and timing can still vary. Paired CPU time covers frame start through submit on two-tick frames only. The hidden column is the median first tick on those frames. V29 spent most of this test in fallback, so its paired sample is small.

| Build and frame-rate option | Frames/s | Ticks/s | Median paired CPU | Median hidden | Paired frames | Fallback frames |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| V29 uncapped | 31.43 | 31.43 | — | — | 0 | 0 |
| V30 standard uncapped | 33.75 | 33.75 | — | — | 0 | 0 |
| V29 at 30 | 30.38 | 31.70 | 44.98 ms | 13.37 ms | 26 | 574 |
| V30 first pass, timers on, at 30 | 25.44 | 42.45 | 39.91 ms | 9.12 ms | 401 | 199 |
| V30 first pass, timers off, at 30 | 26.29 | 44.64 | 38.02 ms | 8.98 ms | 419 | 181 |
| V30 standard at 30 | 25.65 | 49.34 | 36.15 ms | 7.21 ms | 554 | 46 |
| V30 compact at 30 | 26.80 | 46.59 | 36.22 ms | 7.26 ms | 443 | 157 |


The standard build improved game speed while making the displayed cadence less regular in this fight. Its 95th percentile frame interval was 50.02 ms versus 36.57 ms for V29. A 30 FPS lock needs a frame roughly every 33.37 ms. Neither build sustained the target here.

In the longer, overlapping range from warp +360 through +1859, V29 and V30 standard measured 28.47 and 30.39 frames/s uncapped. With the 30 FPS option they measured 28.54 and 26.38 frames/s, advancing 29.29 and 38.59 ticks/s. Fallback occurred on 1,461 and 806 frames respectively. This range includes diverging ghost movements and camera changes. Treat it as a gameplay check.

### Night 1 entrance hall, room 0

The route moves away from the spawn point before raising the camera. Each window starts 120 frames after observing a stable player position and finder state and covers 400 complete frame intervals. The player stayed still within each run. Stick timing gave slightly different positions across runs. Fallback remained off.

| Build | Camera | Frames/s | Ticks/s | Late displays / 400 |
| --- | --- | ---: | ---: | ---: |
| V29 | Down | 29.97 | 59.94 | 0 |
| V30 standard | Down | 29.97 | 59.94 | 0 |
| V29 | Raised | 24.92 | 49.85 | 163 |
| V30 standard | Raised | 26.00 | 52.01 | 122 |
| V30 compact | Down | 29.97 | 59.94 | 0 |
| V30 compact | Raised | 29.97 | 59.94 | 0 |

Compact mode draws the 3D scene at 576×320, with 28.6% fewer scene pixels. The output stays at 960×544. The picture is softer. The compact run at (23126, 0, 7951) hit the display target in this finder window. In the battle sample, median paired CPU time stayed above budget even with the smaller scene.

On the first pass with timers off, the finder ran at 25.08 frames/s with all effects. Removing only the HUD, grain or contrast gave 26.58, 25.16 and 25.84 frames/s respectively. These diagnostic runs do not establish an additive cost. No effect was removed from the delivered builds.

The standard build's fixed-colour shader handled two draws per raised frame. It reuses the clear fragment program with the regular untextured vertex shader, keeps depth and blending, and falls back to the original fragment program if patching fails. The standard run and the profiled first pass both reached (23099, 0, 8020), with 143 room meshes, 59 sprite draws and no scene copies in the steady finder log. The runs used different timing instrumentation.

### What changed

- Skip projection matrices unused by Vita skinning. Keep the coordinate layout and world matrices.
- Defer model uniform updates until a bounding box survives clipping. Keep the debug overlay path.
- On hidden ticks, preserve gameplay, animation, bone matrices, texture-list processing and loading fades. Keep preparing mesh data when the fade logic needs to observe cache inserts.
- Preserve random-number consumption and deformation state. Skip unused projection and use row/column iteration for triangle emission.
- Remove redundant clock calls and duplicate light uploads. Fine timers are optional. Coarse sections and frame traces still work.
- Correct the grain palette size, guard the missing-room sentinel, and fix unaligned or invalid host memory accesses exposed by the sanitizer run.

## Second hardware session

The A2 build keeps the 672×384 scene, 960×544 output, lighting, grain, deformation, negative effect and frame-rate policy. It adds NEON clipping and skinning, a shared indexed 33×25 deformation grid, two-light and sprite cutout shaders, a negative-only postprocess program, and selective link-time optimization. The indexed draw transforms 825 points and submits 4,608 indices. On a hidden tick the effect still consumes its random values in order.

### Battle Mode

In the uncapped stage 0 run, the same 600-interval window at the starting position with eight scenes per frame ran at **38.70 FPS**, up from **31.43** on V29. A2 measured 38.67 FPS over the longer 1,500 intervals. That longer run had fewer attack frames than V29.

The 30 FPS results below cover warp +360 through +1859, including attacks. The display column measures the 95th percentile of the interval between consecutive display callback exits. A missed target means a gap of more than two display refreshes, even if the game requested one refresh while in fallback.

| Run | Frames/s | Ticks/s | Median paired CPU | Display p95 | Fallback frames |
| --- | ---: | ---: | ---: | ---: | ---: |
| V29 | 28.54 | 29.29 | 46.70 ms | 50.05 ms | 1,461 |
| V30 standard, first session | 26.38 | 38.59 | 36.27 ms | 50.08 ms | 806 |
| V30 U | 29.22 | 58.43 | 33.40 ms | 50.01 ms | 0 |
| V30 A2, run 1 | 29.71 | 59.42 | 31.01 ms | 33.43 ms | 0 |
| V30 A2, run 2 | 29.78 | 59.56 | 31.41 ms | 33.43 ms | 0 |

U used the new geometry and lighting paths before enabling link-time optimization and the negative shader. Its display missed the two-refresh target 77 times. A2 missed it 20 and 15 times. The three runs included 232, 235 and 236 frames respectively with six scenes and one draw in the third scene. This pattern occurs during the ghost attack. Across that subset the median gap between the last two fragment observations went from 8.70 ms on U to 2.04 ms in the first A2 run. The two builds differ in several ways, and the gap includes queue time.

A separate A2 stage 1 run measured 30.74 FPS and 59.66 ticks/s over 1,200 intervals from warp +180. It included 1,129 two-tick frames and 71 single-tick frames outside fallback. Four frames missed the two-refresh target.

### Entrance hall, a controlled shader comparison

Two launches of the same EU executable reached (23095, 0, 8038) in room 0. Both kept the same camera options and effects. The controls were released before checking the pose at warp +540. Each sample covers 400 complete intervals beginning 120 frames after confirming the state. The camera-down control held 29.97 FPS and 59.94 ticks/s in both runs.

| Raised finder | Frames/s | Ticks/s | Missed targets | Median paired CPU |
| --- | ---: | ---: | ---: | ---: |
| General programs, diagnostic mask 0xc0 | 25.73 | 51.45 | 132 / 400 | 10.92 ms |
| Specialized programs, default | 29.97 | 59.94 | 0 / 400 | 10.60 ms |
| Two-light specialization only, mask 0x80 | 29.97 | 59.94 | 0 / 400 | 10.66 ms |

The last row reached a slightly different position (23097, 0, 8016). Of 143 mesh programs prepared per frame in the stable raised view, 140 used two lights and only one of those had specular highlights. The default run also used the simple cutout program for 27 sprites per frame. With the two-light program alone the same display target was already reachable. The cap limits how much additional improvement this test can show.

The first two captures aligned with no spatial shift. Mean absolute RGB differences on a 0–255 scale were 0.011 on the finder frame and 3.049 in the scene, falling to 0.541 for 32×32 block averages in the scene. The captures have different grain and animation timing. These comparisons check for visible changes and cannot establish pixel identity.

### Limits

This is a set of scene measurements, with one run per row unless stated. It does not cover the full game, gyro aiming, taking and saving a photo, every ghost, or a full save and load cycle. The US hardware path is untested. The Mac US null-renderer test checks engine execution and memory safety during the run. The local EU host fixture only reaches the data setup screen.

## Third hardware session

### Measuring the audio stalls

Instrumented EU builds timed the game thread while it waited for the audio locks. They recorded each tick separately. The probes use spare trace fields in benchmark builds only. Normal packages contain no such probes.

The initial run with the A2 mixer spent more than 2 ms waiting on 557 of 1,500 frames. Batching the mixer reduced this to 318. The later LP0 and LP2 comparison holds batching, rendering, timing probes and clocks constant. LP2 stages pitch and left/right volume together. The game gets immediate register readback. The mixer takes a coherent snapshot before decoding. Address changes, note starts and stops remain synchronous.

| Warp +360 to +1859 | Wait over 2 ms | Mean wait | Wait p95 | Hidden tick p95 | Display gaps over two refreshes |
| --- | ---: | ---: | ---: | ---: | ---: |
| LP0, mixer lock | 204 / 1,500 | 0.567 ms | 3.088 ms | 8.114 ms | 1 |
| LP2, staged controls | 3 / 1,500 | 0.021 ms | 0.018 ms | 6.342 ms | 1 |

Both runs measured 29.94 FPS and 59.88 updates/s. The ghost moved differently after the first attack. For a closer CPU comparison, the eight-scene frames with 584 draws in the first 300-interval window gave a CPU p95 of 33.26 ms on LP0 (239 frames) and 31.78 ms on LP2 (231 frames). There were 16 waits over 2 ms on LP0 and zero on LP2 in this subset. This change mainly recovered headroom.

A separate probe around SDL audio binding found a second source of delay on the first use of some sound effects. In LP0 six bindings took 2.73–14.29 ms during the long window. The corresponding disk command measurements stayed below 2 ms. This evidence concerns the tested battle sequence only.

Prebinding effect streams 24–31 at startup removed five mid-run binds in the NP2 / NPW2 pair. The long windows had one and two missed targets respectively. The experiment shows where the binding work went. It does not by itself establish an improvement in frame rate.

### Combat at the original 672×384 scene resolution

The uncapped test uses 600 consecutive intervals starting at warp +300. All three samples stayed at (22494, 0, 16172) with eight scene submissions per frame. The ghost animation and draw counts can still vary. Uncapped mode advances one tick per frame.

| EU build | Frames and ticks/s | CPU median | CPU p95 |
| --- | ---: | ---: | ---: |
| V29 | 31.43 | 31.849 ms | 33.429 ms |
| A2 | 38.70 | 25.733 ms | 27.633 ms |
| R3 | 42.81 | 23.418 ms | 23.895 ms |

R3 sustained 36.2% more uncapped frames per second than V29 in this window. At the 30 FPS setting the main benefit was how much simulation advanced. The following windows cover 1,500 complete intervals starting at warp +360, including attacks. CPU times include every frame, even when the game dropped to one tick.

| EU build | Frames/s | Ticks/s | CPU p95 | Frames in fallback | Display gaps over two refreshes |
| --- | ---: | ---: | ---: | ---: | ---: |
| V29 | 28.54 | 29.29 | 39.079 ms | 1,461 | 224 |
| A2 run 1 | 29.71 | 59.42 | 36.398 ms | 0 | 20 |
| A2 run 2 | 29.78 | 59.56 | 36.230 ms | 0 | 15 |
| R3 run 1 | 29.97 | 59.94 | 28.312 ms | 0 | 0 |
| R3 run 2 | 29.94 | 59.88 | 28.828 ms | 0 | 3 |

R3 run 1 contained 1,084 eight-scene frames. Run 2 contained 807 and reached the defeat sequence in the window. Their different action timelines matter when interpreting the slowest frames. The controlled subset below compares only eight-scene, 584-draw frames from the first 300 intervals starting at warp +300. Frame rates cannot be calculated from this disjoint subset.

| Step | Matching frames | CPU median | CPU p95 |
| --- | ---: | ---: | ---: |
| LP2, audio probe enabled | 231 | 30.536 ms | 31.775 ms |
| M3, reuse raw pad and window queries within one frame | 280 | 28.686 ms | 29.811 ms |
| O3, indexed ghost aura and stream wrap handling | 267 | 27.763 ms | 28.658 ms |
| Q3, prebind audio and check a prefix of animated streams | 282 | 27.423 ms | 28.027 ms |
| R3, first run | 275 | 27.343 ms | 28.002 ms |
| R3, second run | 279 | 27.450 ms | 27.904 ms |

The controls still process edges and button remapping on each game tick. Only the raw readings are shared between the two ticks of one displayed frame. The mesh prefix test can prove that data changed. It cannot suppress an upload on its own. The original full check still runs when the prefix matches.

With the camera raised in the entrance hall, R3 held 29.97 FPS and 59.94 ticks/s over 400 intervals with zero missed targets. The camera-down interval had the same rates. Stage 1 measured 30.82 FPS and 59.85 ticks/s over 1,200 intervals, with two missed targets on 1,130 paired frames and no fallback.

### Transition costs and correctness checks

The defeat sequence loads two 512×512 images about 93 displayed frames apart. The second arrives just after the room switches to monochrome. The APB run spent 140.6 ms on the second image's frame, then 43.0 ms in frame preparation four frames later when retired buffers were reclaimed. R3 run 2 measured 42.9 ms and 0.3 ms respectively, with 45.2 ms still spent on the preceding frame. These individual transitions involve different visible geometry. They identify remaining stalls and cannot establish the isolated speedup of a single change.

The later code refreshes baked colours for static geometry. It still recalculates lighting, invalidates a model on reload, and preserves the insertion counter used by the loading screen. Comparing every reused buffer to a full reconstruction on the same tick matched 76,428 buffers across 31 valid US room starts and 17,682 more with four mirror views. The host test forced six monochrome changes per start under the address and undefined-behaviour sanitizers. It checks submitted data, while the actual GPU and display are tested separately.

The experimental H4 build kept CPU copies of selected animated streams in a 384 KiB ring. Exact matches could reuse the previous full hash. Tests covered wraparound, resizing, misalignment, changing content and allocation failure. The hardware comparison below led to its removal in E4. The PS2-to-host packet conversion still runs for cloth, facial animation and other mutable vertices.

The regional builds also retain the original Vita conversion of negative collision heights. A signed intermediate tested during development changed two object intersections on the US map. That variant was discarded. Water lighting now uses initialized matrices, and the mirror path tests both endpoints when clipping, including points exactly on a plane. These fixes can affect visible water and mirror edges.

## Checks before the fourth hardware session

The H4 candidate combines the following changes. The counts in this section measure work submitted or compared on the host. They cannot predict the console's frame rate.

- The engine caches two animation endpoints and the axes and angles between them. The lookup compares the complete rotation, scale and translation records. A repeated interpolation rate also permits a copy of the previous local pose. Aiming and accessory code can still modify the destination on every tick. With the US data, 270,532 complete coordinate structures in three scenes matched the original calculation byte for byte. Of 520,500 endpoint rotations, 459,917 were reusable. A proposed shortcut at interpolation rate zero changed 5,423 of 8,073 tested bone matrices in the hall, so the code still normalizes the axes and recomputes the cross product.
- The Vita 4×4 multiplication loads both inputs before storing any output. Symbolic checks of the linked EU and US instructions matched the original operand and accumulation order for all 16 results over 1,090 overlapping and disjoint layouts. The routine uses 29 instructions, down from 85 plus the body of `memset`. ARM64 stress tests matched with the Vita floating-point settings. A forced ARM64 variant with default-NaN mode disabled could produce different NaN payloads. The optimized path targets ARM32.
- Room shadows can share a previously calculated world matrix for consecutive nodes with the same parent and bit-identical local transforms. Furniture caches only its orientation. The current position is always written, even when two objects share a model. Host comparisons covered 683,384 shadow nodes and 171,469 furniture orientations across 34 US runs. Of 658 adjacent same-parent pairs in 22 US room models, 639 had equal matrices. A synthetic hierarchy with unequal matrices on every sibling made the comparisons slower. Reuse is limited to the room shadow pass.
- Water grids preserve the original triangle order, use a 16-bit index stream on Vita, and expand on failure to reserve stream space. In 8,192 generated cases, 11,060,235 expanded vertices matched including depth, winding, fog and colour. Combined vertex and index bytes fell from 530,891,280 to 162,713,382. Two fallback modes and the desktop path preserved the same output. A separate set of 1,167,360 clipping masks covered the three grid widths. Equal wave phases share a height before ripples are added. The new path avoids range reduction modulo 360, which would change the original sine approximation.

### Running the host checks

Run these commands from the port root with the engine submodule and pinned dependencies present. The motion test uses cglm and spdlog under `FFV_DEPS_DIR`. The audio test uses the host SDL3 library and its dummy playback device. The mock GPU tests exercise allocation failures, pressure and retirement. None of these commands needs a game image or access to a console.

```sh
python3 -B -m unittest discover -s tools -p 'test_*.py'
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_motion.sh
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_cloth.sh
MIKUPAN_SANITIZE=address,undefined python3 -B tools/test_vita_rigid.py
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_light.sh
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_heap.sh
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_textures.sh
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_audio.sh
MIKUPAN_SANITIZE=thread bash tools/test_vita_audio.sh
MIKUPAN_SANITIZE=address,undefined bash tools/test_vita_photo.sh
MIKUPAN_SANITIZE=thread bash tools/test_vita_photo.sh
MIKUPAN_SANITIZE=address,undefined python3 -B tools/test_vita_photo_fade.py
bash tools/test_jp_subtitle_timing.sh
```

The larger scene comparisons above used a separate headless build, the owner's US media and temporary diagnostic instrumentation. They are distinct from these portable regression tests.

## Fourth hardware session

The fourth session used the same EU console and display settings. Diagnostic builds varied one operation within a run. Their frame rates include the measurement work. The release comparison uses separate packages without the probes.

### Keeping and rejecting optimizations

- **Animated stream snapshots, rejected.** D4 alternated a 384 KiB CPU copy cache off, on, on and off in 40-frame blocks. The comparison used the 32 central frames per block, grouping them by scene count, total draws and first-pass draws and excluding texture uploads. All 16 matched adjacent eight-scene comparisons were slower with snapshots. The median penalty was 0.509 ms. The six complete matched groups of four blocks gave the same result. E4 removes the snapshots and retains the prefix check and normal hash policy.
- **Animation, retained.** MX4 checked 2,368 and 5,280 local bone matrices and their update flags on the device. All matched a fresh calculation. It then cycled through the original path, pose reuse, both changes and the new 4×4 product alone, reversing the sequence every four blocks. Each run covered 80 blocks of 20 frames. The table uses only groups of four blocks with the same dominant signature (ticks, eight scenes, draws, first-pass draws), at least 17 matching frames in each block and no texture upload. The savings are medians of differences within groups.
- **Indexed 512×512 images, retained.** On each of the two defeat images, D4 compared all output bytes and both alpha flags. It ran four conversions per path into the same allocation. Image 1616 took 9.264 ms with the old conversion and 4.374 ms with the fused one. Image 3223 took 7.556 and 3.677 ms. The extra conversions and checks deliberately stall the diagnostic run. They are excluded from the release results.

| MX4 control | Matched groups | CPU saving from both changes | Time saved in pose evaluation |
| --- | ---: | ---: | ---: |
| One tick per frame | 6 | 0.375 ms | 0.302 ms |
| Two ticks per frame | 5 | 0.748 ms | 0.574 ms |

### Monochrome and reflections

D4 requested 32 alternating colour changes, 24 frames apart in the same courtyard pose. Eight transitions per direction used a full mesh flush and eight preserved static geometry. The forced change happens outside the measured CPU frame, so the estimate below counts the request once and sums the excess over the next eight frames against each group's stable frames. It includes the cost of reclaiming retired buffers. The figures are medians.

| Direction | Mesh policy | Lighting precomputation | Following frame, CPU | Buffer uploads | Total excess CPU |
| --- | --- | ---: | ---: | ---: | ---: |
| To monochrome | Flush | 24.98 ms | 22.37 ms | 938 | 41.99 ms |
| To monochrome | Refresh | 25.21 ms | 19.96 ms | 592 | 37.90 ms |
| To colour | Flush | 26.70 ms | 22.21 ms | 938 | 43.27 ms |
| To colour | Refresh | 27.03 ms | 19.41 ms | 592 | 39.13 ms |

The courtyard sustained 29.97 FPS and 59.94 ticks/s without a display gap over two refreshes in 990 frames. The forced change can occupy time otherwise spent waiting for presentation. In combat the change occurs inside a game tick and can miss the target. A separate diagnostic start in room 2, with a reflection visible in the hallway mirror, also held the target over 660 frames. CPU p95 was 27.40 ms in that view.

### E4 on hardware

The EU package used for all seven E4 launches had SHA-256 `4ff17e6cfd2358068c2ad8d9d9ca3cd8525f2ceb201da6a5f94665bd964d5d36`. A clean build reproduced all 79 EU and 74 US archive entries byte for byte. Draw timers and experimental switches were off. All the captures use the standard scene resolution.

| Stage 0, uncapped | Frames and ticks per second | CPU p50 | CPU p95 |
| --- | ---: | ---: | ---: |
| V29, first 600 | 31.43 | 31.85 ms | 33.43 ms |
| R3, first 600 | 42.81 | 23.42 ms | 23.90 ms |
| H4, first 600 | 44.33 | 22.56 ms | 23.21 ms |
| E4, first 600 | 45.76 | 21.86 ms | 22.43 ms |
| E4, long 1,500 | 45.66 | 21.83 ms | 22.60 ms |

All four short samples have the same room and fixed player position, with eight recorded scenes on all 600 frames. The 45.6% increase from V29 to E4 measures rendering throughput with one update per frame. Uncapped mode still runs below the intended game speed in this scene.

| 30 FPS option | Frames/s | Ticks/s | CPU p50 | CPU p95 | Two-tick frames | Gaps over two refreshes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Stage 0, run 1 | 29.97 | 59.94 | 23.33 ms | 25.74 ms | 1,500 / 1,500 | 0 |
| Stage 0, run 2 | 29.96 | 59.92 | 24.22 ms | 26.38 ms | 1,500 / 1,500 | 1 |
| Stage 1 | 30.83 | 59.85 | 21.12 ms | 22.95 ms | 1,130 / 1,200 | 1 |
| Hall, camera down | 29.97 | 59.94 | 10.84 ms | 11.17 ms | 400 / 400 | 0 |
| Hall, finder raised | 29.97 | 59.94 | 7.33 ms | 7.54 ms | 400 / 400 | 0 |
| Room 23, water | 29.97 | 59.94 | 16.87 ms | 17.37 ms | 910 / 910 | 0 |
| Room 22, water | 29.97 | 59.94 | 17.25 ms | 17.68 ms | 910 / 910 | 0 |

Neither long stage 0 run fell back to a single update. In stage 1 the game explicitly requested one update on 70 frames. The two hall samples held position (23099, 0, 8027). This is close to the earlier shader test and has a slightly different view. The camera test ends before the shutter input.

Both water rooms held the same positions across M4 and E4. M4 recorded 19.77 and 22.52 ms median CPU in rooms 23 and 22. E4 submitted about 195 and 267 KiB of buffers per frame in those rooms, versus 301 and 334 KiB in M4. Other rendering and animation changes also separate these builds.

The second defeat image falls 14 frames beyond the end of the first long sample. Extending both runs from warp +360 to +2528 (2,169 intervals each) includes the complete transition in both and still yields zero and one late presentations respectively. The lighting change and the next frame used 44.01 and 40.61 ms of CPU in run 1, then 45.30 and 44.28 ms in run 2. The second frame uploaded 881 and 945 buffers respectively. Four frames later the preparation cost was below 1 ms in both cases. Long CPU frames can fit in the queued display work, but the second run shows the remaining risk.

### Taking a photo

The hall test also pressed the shutter once after both stable windows. The photo went through the normal in-memory album path with optional PNG export disabled and no game save. The finder counter went from 30 to 29. The snapshot, review and return to the finder were captured over USB.

E4 requested 154 consecutive one-tick frames at the shutter. This segment targets one refresh per frame. It ran at 32.63 frames and ticks per second with 106 presentations later than one refresh. The two initial frames used 57.50 and 86.43 ms of CPU. The 129 frames before the album commit included 291 copy scenes. The commit frame used 318.70 ms of CPU, with a 300.28 ms display gap. The next 20 frames uploaded 19 MiB of textures at a median CPU cost of 34.23 ms. No claim about the time to export a PNG follows from this test.

## Checks before the fifth hardware session

The new combat samples separate four cumulative changes. G5 indexes the GXM resource tables. F5 adds indexed effect grids and reuses the sine values shared by each row or column. R5 groups compatible opaque room draws and S5 does the same for compatible shadow draws. The comparisons keep triangle order, texture state and lighting boundaries. Transparent effects and changing vertices have separate paths.

The palette change preserves complete geometry when only lighting changes. Preset colour buffers are regenerated, including on the way back from monochrome. Room replacement still invalidates the old arena. Host replays in 31 rooms and four mirror views compared 80,053 lighting blocks against the original calculation. All 66,752,380 bytes agreed with floating-point contraction disabled to reproduce the Vita arithmetic. That check covers the data submitted by the engine. A hardware comparison is needed for draw time and the final pixels.

### Measuring the shutter

Run `python3 tools/analyze_vita_run.py RUN_DIRECTORY --shutter` on an ordinary entrance hall capture. This requires the recorded input marker, a stable finder pose and one complete sequence of 154 single-update frames. The first two frames enter the photo, 129 draw the review, one commits the album data, 20 fade out and two return to gameplay. The last 13 review frames are also reported as a subset. The tool locates these phases from the tick sequence so that removing a stall cannot move the measurement window.

The GPU can display the preview while the CPU waits for the capture to become available. Album compression can then run during the review. The slot is published on the game thread at the normal commit. A changed capture or a failed submission forces the relevant synchronous path. A separate render target holds the fade until it ends, even when the review overlay is already gone.

An early experiment skipped a write of 573,440 bytes to the memory shared by effects and events. A second photo exposed changes in the reserved album bytes. The current path retains that write at the original point in the game and can prepare the source image early when the draw state matches. The scalar and optimized codecs produce identical scratch and slot buffers in all 187 test cases. The controller checks also exercise delayed completion, missing textures, failed draws and repeated photos. These tests use synthetic pixels. They do not establish the cost of the device readback.

The optional PNG export uses a separate copy of the filename and holds the preview pixels until the worker has finished. The game joins the worker before reusing those pixels or shutting down. An interrupted write uses a temporary name. Tests compare decoded pixels, existing filenames and interruptions, including a simulated suspend while writing. Export stays disabled in the initial device timing comparison to match E4.

## Fifth hardware session

### Uncapped combat

Each row uses the first 600 frames beginning 300 frames after the same warp in Battle Mode stage 0. All state samples in the window reported 22494,0,16172. All 600 frames per row used eight render scenes with one game update per image. The inner resolution stayed at 672×384. These measurements include presentation waits in the frame rate and exclude them from CPU time.

| Build | Cumulative change | Frames/s | CPU median (ms) | CPU P95 (ms) |
| --- | --- | ---: | ---: | ---: |
| V29 | Original release | 31.43 | 31.85 | 33.43 |
| E4 | Fourth session | 45.76 | 21.86 | 22.43 |
| G5 | Direct GXM resource lookup | 48.64 | 20.60 | 21.15 |
| F5 | Indexed combat effects | 49.52 | 20.16 | 20.69 |
| R5 | Compatible room draws | 50.26 | 19.89 | 20.48 |
| S5 | Compatible shadow draws | 50.71 | 19.73 | 20.28 |

These are single launches of separate builds. Enemy movement and the effect workload can vary. The cumulative gain is clear. Small differences between neighbouring builds are less certain.

A separate instrumented run tried paired skinning, grouped vertex gathers and predictions for intermediate hash values. The control matched 39,900 positions, 40,580 normals, 489,840 copies and 1,457 hashes on the console. Only two of five forward and reverse sequences supported a full workload-matched comparison of all changes together. The measured CPU savings were −0.08 and +0.14 ms. The release path keeps the earlier implementations.

### Switching between monochrome and colour

The courtyard diagnostic toggled lighting 48 times, once every 18 frames after the initial transfer tests. It alternated four combinations of cache and arithmetic paths in forward and reverse order. Each median below uses six observations per direction and combination. The toggle ran before the timed game update. Its cost and the following CPU frame are separate.

| Direction | Geometry reuse | Optimized lighting | Lighting (ms) | Next CPU frame (ms) | Buffer uploads |
| --- | --- | --- | ---: | ---: | ---: |
| To monochrome | No | No | 28.79 | 23.73 | 575 |
| To monochrome | Yes | No | 28.73 | 15.24 | 175 |
| To monochrome | No | Yes | 26.41 | 21.61 | 575 |
| To monochrome | Yes | Yes | 26.41 | 15.16 | 175 |
| To colour | No | No | 27.11 | 18.59 | 575 |
| To colour | Yes | No | 26.93 | 14.89 | 175 |
| To colour | No | Yes | 28.11 | 18.62 | 575 |
| To colour | Yes | Yes | 28.06 | 14.97 | 175 |

Reusing geometry reduced uploads from 502 to 197 KiB. The arithmetic change improved the monochrome direction in all three cycles and slowed down the colour direction in all three.

### Combat at full game speed

KN5 delivered 51.30 frames/s on the first uncapped 600-frame window (19.52 ms median CPU and 20.08 ms P95). The longer 1,500-frame window averaged 49.91 frames/s. On the same uncapped measures V29 averaged 31.43 and 28.47 frames/s. Only the short window fixes the scene count and player position throughout.

In the 30 FPS mode, two separate KN5 launches each ran at 29.97 frames/s and 59.94 game ticks/s for all 2,169 measured frames starting at warp + 360. Neither run showed a fallback or a presentation later than two display refreshes. Each included the defeat transition. The two CPU peaks of 41.66 and 41.22 ms occurred one frame before the second 1 MiB texture upload. On the upload frames the CPU totals were 24.1 and 23.5 ms. The queue covered both peaks in these recordings. The first 1,500 frames had CPU medians of 20.77 and 21.15 ms and P95s of 24.07 and 23.56 ms.

### The first photo

Three runs in the Night 1 hall used the same shutter sequence with PNG export off. Each entrance position was stable for both 400-frame windows in its run. The stopping positions differed slightly across launches. We measured the same 154 single-update frames in each capture.

| Build | Review rate (129 frames) | Late review frames | Total late frames | Commit CPU (ms) | Display gap at commit (ms) | Texture uploads (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| E4 | 36.41 | 84 | 106 | 318.70 | 300.28 | 21.75 |
| O5 | 41.57 | 57 | 58 | 12.63 | 16.68 | 0 |
| LO5 | 42.02 | 54 | 56 | 43.85 | 33.34 | 0 |

O5 used the prefetched crop and required no forced GPU finish. LO5 tried linear LPDDR surfaces and recorded a copy at commit and a GPU finish. Its faster isolated reads did not translate into a faster commit here. O5 kept all 154 CPU submissions below 13 ms, yet the GPU still missed many single-refresh deadlines in the review. The next comparison targets this display pass.

The BN5 diagnostic run performed extra reads and recompression. The captured preview, the entire 98,320-byte album buffer and all 573,440 bytes of shared work memory matched the controls. All six sampled black backgrounds were opaque black. This run also exposed a difference in the four-band negative effect. On each of the three 960×544 comparisons, 4,655 pixels differed. The maximum colour difference was 3 levels, 293 channels exceeded 1 level and all alpha values matched. Display timing from this instrumented run is excluded.

KN5 subsequently ran the same shutter sequence with the four-band effect and a check for redundant draws on the black background. With PNG export still off it reached 59.95 frames/s over 154 frames. All 154 frames arrived within one display interval, including 129 review frames. Submission peaked at 12.84 ms. The album commit took 12.59 ms of CPU and presented after 16.71 ms. The initial paired windows with the viewfinder lowered and raised had 0 late frames out of 400 each. The four-band rendering difference above still applies to this timing result.

A separate battle diagnostic tried to raise the finder before the introduction had finished. It never entered the finder and consumed no film. It provides no evidence about the speed or correctness of a battle photo.

In the second-night cloth sequence, KN5 needed more than two display intervals once in 1,200 frames. The first paired frame after the introduction, warp + 250, took 93.19 ms of CPU and presented after 100.12 ms. E4 had the same stall at the same offset (94.07 ms and 100.11 ms). Both uploaded 684 KiB of textures at this point. In this window 70 frames requested a single update by design and there was no pacing fallback.

KN5 also produced 29.97 frames/s and 59.94 updates/s over 910 consecutive frames in each of rooms 022 and 023, with no pacing fallback. CPU medians were 16.71 and 16.21 ms respectively. The two fixed poses did not exercise a reflected view.

J6 tested adjacent character meshes on the same 600-frame uncapped opening as KN5. Mean draw count fell to 414.57 and median CPU time to 19.27 ms. Frame production reached 51.77 frames/s and the display callbacks averaged 51.75 frames/s. The run did not include the full defeat sequence. J6 also contained the optional PNG worker (disabled here) and an indexed effect for defeated ghosts. The small change in throughput merits a repeat with a paired control.

## Checks before the sixth hardware session

### Native resolution and timing

A 960×544 scan-out can contain a scaled scene. The native build allocates both colour and depth at 960×544, or 522,240 pixels each, compared with 258,048 at 672×384. The logical size (normally 791×448) controls placement. Auto aspect previously rounded the destination down to 960×543. The native build recognizes this rounding error and keeps the full 960×544 viewport. Forced aspect modes retain their intended borders. Feedback history and the screen negative now copy the entire physical surface. Crops for the original photo and pause effects still use their own dimensions.

The native check requires the scene allocation and the first presentation rectangle in the startup log. An executable built for the correct size can still present with scaling. The standard test uses the same clocks, effects, scene anchors and capture settings as KN5. It compares 600 uncapped combat frames from warp + 300, then 2,169 consecutive frames of two-tick combat from warp + 360 through + 2,528, including the defeat transition. The fixed hall view has separate 400-frame samples with the finder down and up. The cloth sequence includes its first paired frame.

`tools/analyze_vita_run.py` now reports a `presentation` section. It measures the elapsed time between the last display callback before the sample and the final one inside it. Frame production still uses frame beginnings with the following frame as endpoint. A missed refresh counts each extra scan period. A late frame counts once even when several refreshes passed. Always report simulation ticks, pacing fallback and the refresh histogram alongside average throughput. Scene completion notifications are polled on the CPU and include queue delays.

### Work moved out of the first playable frame

During the mission title, texture preparation reads up to 64 KiB or submits one bounded upload per step. The queue retains identifiers. Normal requests can adopt a prepared texture after checking the backing data, dimensions and format. The player setup still finishes outstanding mandatory work before the reveal. Optional textures have a separate lifetime and are discarded after the load settles, when a new title starts or at shutdown. Battle introductions use 32 KiB reads for the selected enemy roster. The pause surface used behind READY is prepared early when possible. A failed allocation can be retried on demand.

On the US host replay, all 20 stage openings completed texture preparation before use. The title test checked 1,313 owners and 65,662,976 bytes. The selected enemy test covered 454 owners and 20,560,512 bytes. In four combat replays, 116 conversions of indexed 2D textures produced the same 22,241,280 bytes as the general decoder. Unsupported layouts use the decoder. A pair of effects sometimes started on different frames even between runs of the same original executable, so we compare the first uploads independently of the later distortion effects.

### Character and lighting checks

Adjacent character draws only share a submission inside a compatible sequence of mesh, texture and material records. The engine still processes the original DMA tags. The first draw can fall back to individual submissions if a grouped allocation fails. A host comparison against individual sources checked 80,784,752 vertices after direct staging. Rigid groups compare all staged bytes and invalidate the scratch range on overlap. The regression test includes signed zero, repeated values, hidden updates, scratch reuse and refused allocations.

The 60-step cloth warm-up batches the initial work and keeps the ordinary per-tick simulation. The collision loops now check the five-element bound before reading a contact. The light prepass processes four vertices together under compatible floating-point modes and retains the scalar path for unsupported data. A host comparison covering 31 rooms and four mirror scenarios checked 210 lighting transitions, 80,053 meshes and 66,752,380 bytes of colours, plus the matrices and working registers. These tests establish output equivalence for the sampled inputs. Console timing is measured separately.

### Optional PNG export

The export worker reads an immutable preview until completion. The main thread waits before reusing that storage or exiting. Temporary filenames are reserved exclusively. The game publishes completed files without overwriting an existing export and retries interrupted work after resuming. Tests covered worker startup failure, filename collisions, partial files and suspension. The ordinary timing runs keep export disabled. The hardware export test uses a dedicated destination and checks the decoded RGB pixels against the captured preview before cleanup.

## Sixth hardware session

### Native combat and game speed

All rates below come from the EU game on the shared Vita at 444/222/222/166 MHz. These runs used the black finder surround, the same full-screen Auto aspect and no draw skips. Both PZ6 and ZX6 recorded a 960×544 colour and depth allocation and a first 960×544 presentation at (0, 0) on a 960×544 display. The menu and photo coordinates still use 791×448. Run `python3 tools/analyze_vita_run.py --require-native RUN_DIRECTORY` to check the allocation and first viewport before reporting timings. Older captures without both log markers cannot pass this check.

PZ6 was the native reference. ZX6 added bounds on static meshes for rejecting out-of-range spotlights, specialised light programs, partial screen-copy updates after a deformation grid and read-only depth handling. The uncapped opening covers 600 consecutive intervals starting at warp + 300. The three runs have matching settings, stage and player pose at ten checkpoints. The earlier J6 build includes different CPU code, so its comparison with PZ6 does not isolate resolution. Display FPS use callback endpoints. CPU time ends at submission.

| Build | Scene | Display FPS | CPU median / p95 (ms) | One / two refreshes |
| --- | --- | ---: | ---: | ---: |
| J6 | 672×384 | 51.75 | 19.27 / 19.86 | 505 / 95 |
| PZ6 | 960×544 | 38.22 | 17.05 / 17.76 | 259 / 341 |
| ZX6 | 960×544 | 55.08 | 17.70 / 18.37 | 547 / 53 |

In uncapped mode each displayed image advances the simulation once. Across 900 consecutive intervals from the same start ZX6 displayed 53.15 FPS, including 49.67 in the last 300. The GPU had work queued when the first scene was submitted throughout the 600-frame ZX6 window. Median CPU time also exceeded the 16.68 ms budget. The data do not establish sustained 60 FPS.

The 30 FPS mode requests two ticks per frame during normal gameplay. The stage 0 window spans 2,169 intervals from warp + 360 through +2,528. Stage 1 with cloth starts at +250, including the first playable frame. Finder samples contain 400 intervals each after settling. Late here counts presentations taking over two refreshes. The fallback column counts frames the engine spent in variable-speed recovery.

| Run | Display FPS | Ticks/s | Late | Fallback |
| --- | ---: | ---: | ---: | ---: |
| PZ6 stage 0 | 29.01 | 55.62 | 178 | 180 |
| ZX6 stage 0, first launch | 29.89 | 59.79 | 11 | 0 |
| ZX6 stage 0, second launch | 29.80 | 59.60 | 25 | 0 |
| PZ6 stage 1 | 29.26 | 58.52 | 54 | 0 |
| ZX6 stage 1 | 29.96 | 59.91 | 1 | 0 |
| PZ6 finder down / raised | 29.97 | 59.94 | 0 / 0 | 0 |
| ZX6 finder down / raised | 29.97 | 59.94 | 0 / 0 | 0 |

All 4,338 stage 0 intervals on ZX6 had two simulation ticks. The remaining 36 delays took three refreshes each. Different attack trajectories changed the view and visible mesh count between launches. The slowest continuous 90-frame windows on the two ZX6 runs displayed 28.85 and 27.95 FPS. The second launch included 13 delays during an attack with six GPU scenes. Timing of scene-completion notifications includes queueing and polling, so reported spans are unsuitable for exact per-shader timings.

### Loading and camera

In stage 0, at warp + 1 in uncapped mode, J6 and PZ6 each submitted 359 draws and 1,474 buffer uploads. Preloading reduced texture bytes on that frame from 2,820,096 to 16,384. Its display interval dropped from 300.34 to 33.32 ms. In the 30 FPS mode, the same frame fell from 283.64 ms on KN5 to 33.36 ms on PZ6. The full window from warp − 295 through +270 transferred the same 8,174,848 bytes of textures over 10.36 and 10.01 seconds respectively. A separate delay of about 100 ms remains during the mission title, around warp − 177. In stage 1 the first playable frame at warp + 250 took 100.12 ms on KN5 and 33.37 ms on ZX6.

The ordinary hall photo uses one update per frame. With PNG export disabled and the gyro off, PZ6 displayed 53.98 FPS over 154 intervals with 16 late presentations. ZX6 displayed 58.80 FPS with three delays, one near the shutter and two in the fade. All 129 review frames and the album commit met their deadlines in both runs. The finder positions differ slightly between launches.

### Isolated GPU controls

- The spotlight trials replayed identical geometry into scratch targets after the clean timing windows. The bounds check alone matched the reference on all 4,305,737 compared pixels across the two views. The fastest colour shaders changed 23,808 of 1,729,928 pixels in combat and 16,601 of 2,575,809 in the finder. Each changed RGB component differed by at most one 8-bit level. Alpha matched everywhere. A variant retaining the cone branch reduced the counts to 74 and 2,484 but was slower in the finder.
- Each of four vertex variants matched all 1,479,279 compared pixels on five replays, including separate ambient, diffuse and specular groups. With only the vertex variants enabled, the 600-frame opening displayed 36.70 FPS. Their contribution in the combined build needs a separate control.
- The grid tests matched ten colour captures and twelve pairs of depth checks. The trial avoided 28.816% of the copy pixels and omitted 3,753 of 3,765 depth stores with zero forced reopens. These intrusive comparisons include GPU waits and are excluded from the gameplay rates above.

### Photo, export and lighting checks

Three 960×544 scratch replays per photo shader tested the review window at different times during a shot. The one-pass photo program matched the original full-screen shader on all 1,566,720 pixels. Reusing the original UV transform with four bands left 999 pixels different by one RGB level at most. The older four-band path changed 16,065 pixels with a worst difference of three. Both clipped-centre variants changed 994,635 pixels each, so neither qualified. The reference replay matched itself and all seven arms preserved alpha. The scratch passes include readbacks and cannot be used to calculate gameplay FPS.

Two independent tests used 672×384 internal rendering.

- The PNG export test used a unique temporary path checked for absence before launch. The worker started in 0.581 ms and wrote the 295,256-byte file in 148.279 ms. Two reads, PNG structure and checksums, and the decoded 384×256 RGB hash against the on-device source all passed. The driver removed only this test image after verification. The live photo interval contained 154 single-tick frames at 59.94 FPS with no late presentation.
- In the courtyard, 48 monochrome transitions rotated through six arms. Comparing the N9B baseline to the vectorised path with reset and exact upload, the median paired reduction in lighting work was 5.59 ms entering monochrome and 5.56 ms returning to colour. The two separate checks with the Vita floating-point settings compared 452 blocks, 405,056 bytes and 16,880 vertices per direction. No blocks differed or were missed.

### Battle replay through victory

A separate instrumented EU test at 672×384 drove the pad through stage 0. Four photos consumed four film units and dealt 90, 90, 100 and 20 damage. The ghost reached zero HP on frame 1,815. The stage reported victory on frame 2,189 with player HP at 500. The indexed path handled 648 grid submissions with no fallback. All 162 displayed intervals of the disappearance from frames 1,992 through 2,153 met their deadlines. The preceding frame still spent 48.96 ms on the CPU. The first playable frame took 83.50 ms to display on this older loading path. Frame timing for this mixed sequence must account for single-tick photos within double-tick combat.
