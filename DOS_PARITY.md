# DOS parity scorecard

## v2.81 · 21 December 2026

**Burning Chrome.** The headless Timber Wolf test places the player west of Rho after five seconds. The two Kit Foxes woke at 419.96 m and stayed down at 419.97 m. All 1,800 stationary trials matched v2.80 on the recorded wake, targeting, attack, shot, damage and end times and remaining health. This covers 15 distances, three difficulties, ten update rates and four starting phases. At 415 m, 48 of 120 runs took damage. These are comparisons between port builds. They do not measure a complete encounter against DOS.

**Moving target.** A separate fixture moves the player along a prescribed north–south track starting at 20 seconds, up to 95 m each way. At peak speeds of 25, 50 and 75 km/h in both directions, all 2,160 paired trials agreed on first observed shot and first damage times. Five differed in final health, all at 120 simulation updates per second and a 250 m offset. In each, the first recorded difference was a Kit Fox's collision flag after the two enemies touched. The client caps DOS simulation updates at 30 Hz even on a faster display. This synthetic route bypasses player driving, controls and collision response.

At the 250 m offset, all 1,008 additional pairs between 10 and 30 updates per second matched v2.80. Between 105 and 135 updates per second, 32 of 1,488 pairs changed final health (20 higher, 12 lower) and 21 also changed end time. Wake, target, attack, first observed shot and first damage times were unchanged. Both follow-ups used every integer rate, four phases, both directions, peak speeds of 50 and 75 km/h and all three difficulties. These observations do not establish a difficulty change in normal play.

**DOS comparisons.** Three independent seeds (281, 20261223 and 221204) at scale 2,300 passed all 110 groups each, totaling 17,190,579 checks. This used the first local build, before the later collision-state, movement rounding and landing sound changes. The optional floating-point intersection path still differed on 34, 26 and 28 tilted cases respectively. The fixed-point path passed.

- The five-unit sighting fixture now checks heat shutdown, protection orders and the actual wingman pointer returned by 0x221c0 when the player is claimed. All 253,060 checks per seed passed. Star membership and visibility are still supplied. The nearest contact on the port side is inferred from a separate call without a claim.
- All 56 damage snapshots matched per seed with the signed 16.16 structure counters included. DOS 0x2577f allows negative structure on a detached limb, but 0x44d07 reports zero for it. The local tests check repeated hits, including fractional damage, without reducing usable health again.
- The three trial openings share the moving S_1DBRDG drawbridge. Its rotation is still approaching horizontal when the one-shot path ends. In 54 captures starting at tick 168, varying only the update interval reproduced every previously stable pixel in the bridge region (x 100–219, y 125–199) at 18 ticks for AMY_SCN1 and IRENSCN1 and 14 for KIM_SCN1. These intervals were selected after comparison. The original capture timings are unknown. No renderer adjustment was made.

**Mission outcomes.** In release-mode simulations with no objective fallback, 4,598 of 4,602 outcomes matched v2.80 across 59 scenes and 78 requested loadouts, including training and special variants. Some missions override the requested loadout. The pilot can reposition itself, and the runs include starts inappropriate for campaign play. A failed defense or a time limit requires separate investigation.

The local release-mode runs produced 4,400 wins, 69 losses, 77 timeouts and 56 runs that stopped without an outcome. With undefined-behavior and float-to-integer overflow checks enabled, all 4,602 runs repeated the same result and completion time with no sanitizer reports. The hidden Mac client passed 655 main sequences before and after the later movement fixes. Three additional audio cases passed in the first run. The focused OS keyboard case was excluded.

As a cross-check, 472 non-DOS runs (eight requested loadouts across 59 scenes) matched v2.80 on both result and completion time. The Mac release build of the client and map viewer passed the development-switch and test-helper checks. Windows builds are checked separately by the release workflow.

| Scene | Requested loadout | v2.80 | Local | Wins across 16 starting bearings, old → local |
|---|---|---|---|---|
| MAROSCN1 | ELE00STD, ELE00SPC | Won at 302.9 s | Limousine destroyed at 218.7 s | 4 → 1 for ELE00STD |
| SABLSCN1 | JNR00STD | Timed out at 800 s | Won at 670.5 s | 0 → 1 |
| FUCHSCN1 | KTF04STD | Won at 493.9 s | Firebase destroyed at 255.1 s | 10 → 11 |

In MAROSCN1 the first observed difference was at 81.55 s. MAROENS1 fell from 61 to 59 cm with no horizontal movement. DOS 0x1fdb2 checks all three axes and 0x200aa clears the contact after a free move. Restoring the stale flag in a scratch build restored the old outcome. In FUCHSCN1 the first observed health difference was a hit on the destroyed Summoner at 88.9 s. Disabling airborne wreck shattering in isolation restored the previous result. Full DOS escort and defense replays remain open.

## After v2.79 · 21 December 2026

**Cockpit colors.** [KHORG’s Velvet Hammer report](https://www.vogons.org/viewtopic.php?p=1463674#p1463674) reproduced in the DOS renderer at 1920×1080. The port encoded scenery as palette indices to retain pixels across frames. Filtering the HUD over those indices mixed the marker colors. The new path converts the scene to RGB before blending high-resolution overlays. The native 320×200 path still uses the indexed raster.

- Compared pause menus from v2.79 and the patch in all 59 scenes on macOS. CIN2, CIND, HEID, JILL, MARO, MARY and RICO each had 724 tinted pixels in the gray upper bevel sample. All seven fell to zero. The other 52 menu images matched byte for byte at the pixel level. In MARO the sampled weapon labels went from 257 blue fringe pixels to zero.
- A separate 320×200 pass reproduced all 59 rows of the archived opening-view comparison against the original DOS captures. The [regression tests](tests/sequences/run_sequences.py) also check the player damage outline. Original code at 0x257f4 and 0x2580f clears the detachment bit for a destroyed side torso. DOS 0x2f6e6 uses that bit for black. The torso keeps its severe damage color (index 11) and only the detached arm goes black. The signed structure follow-up is recorded above.

**Burning Chrome.** The new `dos_ai_contact_rules` comparison exercises rule merge order and the requested TARGET and ATTACK transitions in the Kit Fox programs. With destroy orders the attack threshold is 350 m. The recon overrides include 250 m checks. The fixture supplies a live, visible player and no pending retaliation, then records state requests before state entry. It does not measure accuracy, squad coordination or time to kill.

- Seed 20261222 at scale 2,400 passed 110 groups and 5,827,980 checks, including 43,236 contact-rule cases. Seed 280 at scale 600 passed 110 groups and 1,461,331 checks, including 10,836 contact-rule cases and two additional objective checks around GREYGOU1.
- In 540 scripted port trials, a Timber Wolf was placed west of Rho at nine distances, three difficulties, ten update rates and two frame schedules. The object center was 5.50 m above the trigger. Both Kit Foxes woke at 419.96 m horizontal separation and stayed down at 419.97 m, as expected for the 420 m sphere. The two boundary positions also matched the original DOS reach function.
- At 415 m, the stationary player took damage in 24 of 60 trials through mission end or 110 seconds. The approach varied with the update schedule. A paired full-encounter replay is still needed to judge difficulty. No AI tuning was applied.

The final hidden Mac client passed all 658 attempted sequences (655 main and three music cases). The focused OS keyboard test was excluded. Windows and legacy OpenGL builds were not run in this pass.

## Historical baseline

**Baseline v2.78 · 94c5826 · 20 December 2026**

The strongest evidence is for isolated simulation decisions, short replayed routes and the opening cockpit. The largest unanswered question is whether an entire battle unfolds the same way with the same inputs. There is no defensible overall game percentage yet. A pixel, a random draw and a mission outcome measure different things.

The opening views, pilot sweep and initial simulation runs use the tagged game. A follow-up run tests the local rotation fix below. The additional tests live in `tools/audit`. The reference is DOS MW2 1.1, MW2.EXE MD5 `51634b60fef53f49dc90d94f560d73c5`. Results exclude Titanium, enhanced graphics and multiplayer.

## Two local fixes after v2.78

With seed 20261221 at scale 3,000, the original code passed 107 of 108 groups. The 146 mismatches among 720,000 synthetic animation steps came from **one** roll track (zero-based index 1089). At step 94, the angle was 2,143,029,738. Adding 5,898,240 for the cosine phase overflowed signed C arithmetic. The DOS instruction at 0x3a8ab wraps to −2,146,039,318 and the cosine returns 130,232,725. Motion timing and pending deltas still agreed. The incorrect matrix persisted through step 239.

[dos_cos](src/dos_trig.h) now adds in unsigned 32-bit arithmetic before converting back. A standalone sanitizer run detected the overflow before the fix and was clean afterward. [Movement regressions](tests/test_dos_movement.c) cover the failing value and the wrap boundary. The expanded suite also checks nine angles directly against DOS.

The corrected port matched **200,160/200,160** steps across three schedules using all 38 ANIM records from the local archive. Each schedule exercised 278 isolated tracks for 240 updates. This includes the first track for records without moving deltas. It does not establish that a stock mission ever reached the synthetic overflow.

A subsequent signed-overflow sweep found six reports in the [distance estimate](src/msim.c#L9023) across GOATSCN1, PROVSCN1 and RUSTSCN1 with JNR00STD. The second fix preserves the signed comparisons and makes the wrap before the arithmetic shift explicit, following DOS 0x5183d. All three affected scenes finished without overflow reports and with unchanged result times. Native AI and movement tests passed, including new distance boundaries. The full differential and Mac suites below were run after the rotation fix and before this second change.

## Where the evidence is strongest

| Comparison | Result | Scope |
|---|---:|---|
| Stock weapon data | 527/527 exact | 31 weapons × 17 mapped fields at native precision. Five other offsets remain outside the comparison |
| Enemy fire decision | 208/208 | Trigger, timer and random call bounds on either side of decision thresholds with a usable weapon and clear path |
| Manoeuvre start | 42/42 | Joint state including queue, timer, jump and random consumption from one invocation |
| Sighting | 132,024/132,024 | Corrected run. Full selected reference and nearest reference in a five-object fixture. Nearest inferred by removing the wingman's claim on the port side |
| Aircraft horizontal position | 947/947 exact | Two Bronze Anvil aircraft and two Umber Wall aircraft, including takeoff and attack. Recorded DOS ticks, centimetre X/Z pairs, parked player |
| Raw damage state before the follow-up | 20/24 exact | Four differences on detached arms. Armor, centre torso totals and breach cues agreed in all 24 |
| Opening cockpit | 3,756,903/3,776,000 exact RGB pixels (99.494%) | One idle view per scene. 15 of 59 frames fully identical |

The aircraft check uses the tracked `bron_dos_flight.txt`, `umber_dos_flight.txt` and `umber_dos_attack.txt` fixtures. A negative control omitted the landing sound's random draw. Umber takeoff fell from 364 to 84 exact pairs, with the first divergence at tick 1594 and a peak error of 24.41 m. The game already makes that draw. Vertical movement and later routes remain open.

Earlier [DOS audit records](docs/AUDIT_DOS.md#L552) report 34,630 matching random draws across 26 driven captures, with exact player X/Z in 25 captures and a 2 cm maximum deviation in BLONSCN1. Those results are historical. This pass did not recapture those drives.

## Mission coverage and opening frames

| Set | Scenes sampled | Scripted wins / distinct pairs | Nodes reaching a result | Exact RGB pixels |
|---|---:|---:|---:|---:|
| Wolf | 16/16 | 217/220 | 245/394 | 99.547% |
| Jade Falcon | 16/16 | 215/220 | 224/348 | 99.623% |
| Training | 12/12 | 12/12 | 215/283 | 98.652% |
| Instant Action | 10/10 | 179/180 | 60/72 | 99.980% |
| Additional archive variants | 5/5 | 90/90 | 10/10 | 99.962% |
| All | 59/59 | 713/722 (98.75%) | 754/1,107 (68.11%) | 99.494% |

**Mission columns measure port coverage only.** Each of 18 requested stock loadouts ran against every scene for 1,062 runs, with 1,053 wins, six losses and three timeouts. Forced player loadouts reduce this to 722 unique scene and spawned-loadout pairs. The pilot teleports, takes no damage, has unlimited ammo and ignores heat. Direct damage fallbacks were disabled. All 18 sweep logs were identical after the rotation fix, excluding the temporary directory header. These runs establish reachability under those rules. They say little about human difficulty or enemy aim.

A node counts once per scene and table-0 index if its final status was ever OK or FAILED. Only six nodes showed both outcomes. Another 353 only showed ACTIVE or waiting. Some nodes are intentionally persistent. Other tables, intermediate transitions, career progression and failure branches need separate coverage.

**Sensitivity to the pilot.** All nine exceptions cleared in separate scratch runs using the same game code. With the initial firing distance changed from 120 m to 40 m, the Jenner IIC cleared BRON, CHED, FUCH and MARO, and the Elemental cleared BRON and CYAN. The Jenner cleared WHIT at 80 m and PUCE at 30 m. SABL needed a different initial bearing in the sampled runs, succeeding at 40 m and 270° instead of 180°. These are search parameters for `clear_bearing`, which can reposition the pilot. Keep the original exceptions in the baseline to avoid selecting only successful runs.

Five warnings in the Timber Wolf sweep warrant script checks. BRON references an unresolved convoy target and an indestructible structure, GOLD has a group without a destroy-class structure, and PUCE and YELL each have an unresolved destroy target. Confirm the DOS result before changing mission interpretation.

### How the visual sample was taken

The [per-scene counts](tools/audit/idle_v278.csv) use the first usable DOS run at 16 wall seconds after launch and a port frame at 10 simulation seconds. DOSBox used the normal core at 22,000 fixed cycles. Both pilots were idle. The Mac port rendered at 320×200 in a 640×480 window. Nearest-neighbour downsampling had to reproduce the original window byte for byte when enlarged again. Each comparison uses all 64,000 RGB pixels without tolerance, alignment or cropping of the HUD.

- Twelve of 118 reference frames were black. Six scenes needed the second run. All 47 scenes with two valid samples had identical DOS frames across runs.
- In those 47 scenes, 2,931,678 pixels stayed constant within each engine across DOS 14/16/18 seconds in both runs and port 8/10/12 seconds. Of those, 2,931,289 matched across engines. This filter removes moving pixels and can hide animation errors.
- Burning Chrome (GREYSCN1) matched 63,999/64,000 pixels. Bronze Anvil was the lowest at 60,654/64,000. Only one of its 53,974 stable pixels differed. AMY, IREN and KIM account for 356 of the 389 stable differences across the sample.
- These frames are not tick-synchronised. A high score can come from a shared cockpit and empty sky. Inspect moving contacts, reticles and projectiles separately.

### Burning Chrome after input

Three additional original-game runs used an explicitly focused virtual display and 60 ms keypresses. The DOS and port captures both show the turret selected after E and a hidden HUD after F11. Repeated F11 taps restored and hid the DOS HUD again. Earlier 250 ms holds left the HUD visible in some captures. Timing and repeat behavior need a controlled check.

The late frames also illustrate the risk of using whole-frame scores. At DOS wall second 24 vs port simulation second 23 the HUD was hidden in both, yet only 7,028 pixels matched the first DOS run exactly. Mean absolute channel error was 7.83 on a 0–255 scale and the largest was 20. Time-of-day palette changes depend on frame timing ([prior trace](docs/AUDIT_DOS.md#L1057)). Verify tick and palette phase before attributing color differences to rendering.

### Timing sensitivity on Instant Action

A separate focused-display pass obtained 49 usable scene pairs after E. The other ten DOS windows could not be focused. GOUDSCN1 showed a contact on DOS and a blank display on the port. Varying only the port input time across 12 fresh runs gave no selection at 10, 11 or 12 seconds, then actor 0 at 13 seconds (1,748.43 m) and 14 seconds. Actor 2 was selected for all seven later samples through 24 seconds. The [ordinary range limit](tools/glview.c#L2176) is 1,750 m. A synchronised replay is needed to establish a target-selection difference. None of the post-input frames contribute to the idle percentage.

## Simulation test inventory

The seed 278 pass at sample scale 500 passed 108/108 groups. The expanded sighting assertion was then checked separately at the same scale. Group assignments in [parity.py](tools/audit/parity.py) count each group once. Counts mix direct DOS calls, derived invariants and checks with stubs or tolerances. They do not estimate branch coverage or overall accuracy.

The corrected build passed **109/109 groups and 7,223,504 checks** at scale 3,000 with seed 20261221. Independent seed 279 at scale 1,000 also passed 109/109 groups and 2,408,278 checks, including 240,000 synthetic animation steps. The animation group passed all 720,000 steps, including the previously divergent suffix. The extra nine checks belong to the new cosine group. The alternate floating-point intersection path differed in 45 tilted cases at this scale. The DOS path passed.

| Area | v2.78 groups | Seed 278 checks | Corrected groups | Seed 20261221 checks |
|---|---:|---:|---:|---:|
| Enemy AI | 26 | 215,802 | 26 | 1,290,802 |
| Weapons, damage and heat | 33 | 331,570 | 33 | 1,982,211 |
| Movement and collision | 25 | 357,319 | 25 | 2,143,625 |
| Objectives and orders | 7 | 8,367 | 7 | 48,367 |
| Rendering and pose | 9 | 175,689 | 9 | 1,053,189 |
| Sound events | 3 | 20,022 | 3 | 120,022 |
| Control inputs | 2 | 75,000 | 2 | 450,000 |
| Shared math and random stream | 3 | 22,779 | 4 | 135,288 |
| Total | 108 | 1,206,548 | 109 | 7,223,504 |

Separately, the Mac regression suite passed 656 of 656 attempted sequences (99.85% of 657 available). Six workers used hidden Cocoa windows and three audio cases used the music fixture. The external structure case passed after building its missing prjtool dependency. The corrected client also passed 656/656 attempted sequences with eight main workers. A scratch script shadowed Python’s numbers module. After renaming it, 128 affected cases passed in fresh processes. The focused OS keyboard test was omitted in both runs. These checks include shell behavior but do not supply a DOS menu agreement score.

## Priorities for the next comparison

1. **Burning Chrome combat.** Record both Kit Fox activations from spawn with identical player inputs and frame ticks. Compare the first tick that differs for each actor's rule, saved target, current target, manoeuvre, weapon, first shot and damage. Several [AI shims](tools/audit/shim_ai.c) use a null or empty rule library. Visibility and star membership in the sighting fixture are supplied. The second reference is checked, and the follow-up above adds a return-pointer check for player claims. Current evidence cannot settle whether the enemies fire too early or hit too often.
2. **Damage after detachment.** DOS stored −8 structure where the v2.80 [port](src/combat.c#L834) clamped to zero after a ten-point hit with two armor left. That clamp was removed after v2.80. Continue with full critical-hit and ejection sequences in live missions.
3. **Mission outcomes.** Replay the nine pilot-sensitive cases and both sides of protect and failure conditions against DOS. Compare internal tables and objective timing. Start with the Mad Dog encounter in Sable Flame.
4. **Visual and control behavior.** Match simulation ticks, isolate the three trial scenes with persistent pixel differences and compare target cycling during combat. Check the fixed 950 cm aim height in [msim.c](src/msim.c#L6434) on short and tall chassis. The alternate floating-point intersection path differed on five tilted cases in the scale-500 run. The DOS fixed-point path passed.
5. **Sound and shell.** Compare actual playback, mixing, timing, menus, briefing transitions and save round trips. Sound event order and random draws do not establish audible parity. Keep live networking and other editions separate.

## Repeating the measurement

### Burning Chrome encounter

Build the [standalone headless probe](tools/audit/grey_encounter.c) from the repository root. Use an isolated settings folder without a custom USERSTAR.BWD. The executable reads the difficulty from MW2DIF.CFG and reports it in the CSV. It never runs as part of the game.

```sh
cc -std=c99 -D_DEFAULT_SOURCE -DMW2_RELEASE -O2 -Isrc tools/audit/grey_encounter.c \
  src/msim.c src/fx.c src/ai.c src/combat.c src/mtbl.c src/anim.c src/mek.c \
  src/mech3d.c src/wtb.c src/bwd.c src/prj.c src/datapath.c -o /tmp/grey-encounter -lm
MW2_INSTALL_DIR=/path/to/settings /tmp/grey-encounter /path/to/MW2.PRJ 30 41500 0 0
```

After the archive path, supply updates per second, distance west of Rho in centimeters, phase and signed peak speed in km/h. Step n ends at floor((1000 × n + phase) / updates per second) milliseconds. Zero speed holds position. Timestamps are milliseconds from mission start, with zero for an unobserved event. Shot time is the first active projectile observed after an update, which can miss a projectile that expires in the same step. The probe stops at mission end or 110 seconds, with a 10-second cap for positions at or beyond 420 m.

The stationary sweep used 12, 18, 20, 24, 30, 45, 60, 90, 120 and 144 updates per second. Phase was zero or one, two or three quarters of the rate rounded down. Distances in centimeters were 25000, 30000, 35000, 37500, 40000, 41000, 41500, 41995 through 42001 and 42500. Moving runs used 25000, 30000, 35000, 40000, 41500 and 41996 with zero and half-rate phases.

### Original executable comparison

Use a private copy of the original DOS executable and assets. Keep the audit libraries separate from shipping builds. The reference runs here used an isolated Linux VM with Unicorn. See the [audit tools](tools/audit/) for the local LE-to-ELF conversion.

```sh
set -e
sh tools/audit/build.sh
MW2_ELF=/path/to/mw2dos.elf python3 tools/audit/simdiff.py -j 3 -n 500 -s 278 >simdiff.log
python3 tools/audit/parity.py simdiff.log
```

To reproduce the larger run, use `-j 4 -n 3000 -s 20261221`. For stock animation data, extract ANIM records with `prjtool extract MW2.PRJ ANIM <name> <output>` into a private directory. Set `MW2_ANIM_RECORD_DIR` to that directory and run only `dos_animation_frames` at `-n 0` for seeds 278, 20261221 and 20261222.

To include the [scripted pilot](tools/sweep_objectives.c), build the sweep utility and supply an installation with the matching archive. Each scene result is checked separately because the pilot can fail missions.

```sh
mkdir -p sweeps
for code in FRM KTF JNR NVA STM MDG HLB RFL SMN TBR GRG WHM MRD WHK DRW ELE TAR BTM
do
    loadout="${code}00STD"
    ./sweep_objectives "$MW2_INSTALL_DIR/MW2.PRJ" -dos -no-fallback -player "$loadout" >"sweeps/$loadout.log" 2>&1 || echo "Inspect $loadout"
done
python3 tools/audit/parity.py simdiff.log --sweeps sweeps --frames tools/audit/idle_v278.csv
```

The example uses the archived v2.78 pixel counts alongside the new simulation results. Use a fresh CSV for a new visual baseline. For privately captured frames, run `python3 tools/audit/parity_frames.py CAPTURE_DIR >idle.csv` with Pillow and NumPy. Supply a whitespace-separated `scene-list`, two DOS runs under `dosframes/<scene><run>/` (runs 1 and 2, files 14.png, 16.png, 18.png) and port captures under `fullframes/<scene>/` (8.png, 10.png, 12.png). Empty fields mean missing evidence. The CSV records counts of matching pixels for each run, DOS repeat agreement, stable pixels and matches among them. Preserve the fixed sample times and record version, seed, failures and exclusions when adding a baseline.
