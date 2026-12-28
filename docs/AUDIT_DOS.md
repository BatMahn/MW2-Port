# DOS MW2.EXE comparison

The port's DOS look is checked against the original DOS MW2.EXE (1.1, md5 51634b60...) in two ways:

- **Emulated sim tests.** The original routines run under the unicorn x86 emulator, and the port's C runs on the same
  inputs. Each test prints PASS or FAIL with the first differences. This is the method the Ghost Bear's Legacy port
  used.
- **Render comparison.** The same mission runs in DOSBox (the BattlePack CD's DOS install) and in the port's DOS look,
  and the frames are put side by side. DOSBox's screenshot key saves the frame as an indexed PNG with the live VGA
  palette, so colours can be compared exactly. The method is in docs/DOSBOX_COMPARISON_METHOD.md.

This file says what was checked, what turned up, and what was not checked.

## Running the sim tests

The executable is game data and is not in the repo. Make its ELF image once, then build the shims and run:

```
python3 tools/audit/le2elf.py MW2.EXE mw2dos.elf
tools/audit/build.sh
MW2_ELF=mw2dos.elf python3 tools/audit/simdiff.py [-n cases] [-s seed] [-j workers] [test ...]
```

Use `-j 8` to run up to eight test groups concurrently. Each worker has its own
emulator and shim state. The suite runs in Linux with Python and Unicorn. Use a
Linux container or VM if macOS terminates Unicorn's JIT.

- `mw2emu.py` loads the image and runs functions with Watcom's register calling convention. It runs the start-up
  maths tables (0x3aa90) first and restores the data segment between cases. A test can stub any callee.
- `shim_*.c` include the port's `combat.c`, `ai.c` and `msim.c` so their static functions can be called. The
  DOS-edition flags are switched on.
- Where a routine draws random numbers, MW2.EXE's `rand` (0x4a070) is stubbed with the port's own generator, so both
  sides see the same numbers. The chooser and missile-warning tests also check that both sides make the same number
  of draws. The random-stream test calls the original initialization and `rand` directly.

## Sim tests and results

For v1.1.49, all 17 tests passed at 100 cases each across seeds 47 and 149. The jump-jet test
found 35 mismatches in v1.1.48 and none in v1.1.49. The geometry test compares DOS projectile
intersections exactly, including edges and corners.

After v2.72, the expanded executable suite passed all 84 groups and 269,036
assertions with 128 generated cases and seed 2711. The port's DOS objective
sweep also completed all 59 scenarios using `-dos -no-fallback`.

The empty-weapon dispatch comparison brings the executable suite to 85
groups and 269,132 passing assertions on the same seed and case count.

| Test | MW2.EXE | Port | Result |
|---|---|---|---|
| heat_state | 0x24f90 (sinking, 66 warning, 81 sequence, shutdown, BlowAmmo, restart) | combat_tick | PASS |
| heat_sink_tiers | 0x4cd7b..0x4ce25 (dissipation by player, difficulty, temperature) | combat_set_player_difficulty | **fixed** (v1.1.39) |
| heat_override_roll | 0x250f0 (rand(500 x ticks)) | combat_tick | PASS (same 15-bit samples and frame tick counts) |
| weapon_parameters | 0x9ee58 (31 weapon records); 0x2ea14 (AI firing-roll divisor) | weapon data and combat_ai_select | **fixed** (v1.1.50) |
| jump_jet_fuel | 0x27ba7..0x27c87 (fuel, heat and effect dispatch) | combat_jets, combat_jets_firing, combat_jets_dy | **fixed** (v1.1.49) |
| ai_nav_turn | 0x229e0 | ai_nav_turn | PASS |
| leg_turn_demand | 0x27c87..0x27d70 | msim_leg_demand | **fixed** (v1.1.39) |
| servo_step | 0x49b80 | drive_servo | PASS |
| dos_drive_servo | 0x49b80 | DOS drive speed servo, including signed sub-threshold values | PASS |
| dos_drive_input_order | 0x27ecf, 0x49b80 | Previous throttle feeds the drive target before movement steps both servos | PASS |
| servo_setup | 0x49b40 (T = chop(s x 182)) | servo T constants | PASS |
| turret_twist | 0x2edc3..0x2ee2a + 0x49b80 | msim_dos_turret_twist | PASS |
| collision_damage | 0x20890 / 0x20a50 -> 0x20930 | collide | PASS |
| manoeuvre_start | 0x2cbf0 (limits, reverse, 11's jet, the +0x17e flag) | start_manoeuvre | **fixed** (v1.1.41) |
| manoeuvre_choose | 0x2c880 (every class, the Elemental table) | choose_manoeuvre | **fixed** (v1.1.41) |
| missile_warning | 0x2e450 (from the shooter test on; see below) | ai_missile_warning | **fixed** (v1.1.41) |
| ai_weapon_pick | 0x2e980..0x2ea63 | combat_ai_select, stock AI weapon groups | PASS |
| torso_inputs | 0x2e930..0x2e971 -> 0x22970 / 0x229a0 / 0x23a40 | dos_twist_q / dos_pitch_q | **fixed** (v1.1.41) |
| patrol_sweep | 0x24710 (runs of 300 frames) | patrol_sweep_dos | PASS (new in v1.1.41) |
| flank_pick | 0x2e6f0 | flank_pick | PASS (new in v1.1.41) |
| seg_poly | 0x1ca00 / 0x1cd60 / 0x1cbb0 | cpoly_in | PASS (new in v1.1.41) |

## Differences found and fixed

### v1.1.51

- The DOS projectile update checks the ground at negative height (0x50b4e..0x50b69). A shot above
  that surface proceeds to the lifetime check and position update (0x50bc6..0x50c1e). The port
  treated any shot below elevation zero as removed. In Golden Spade this discarded live shots
  before impact with the shield generator, whose collider is below elevation zero.
- Original GOLDARE8 data places the TL1SHIEL collision shape (OBJ 3, type 6) under its
  destructible generator (OBJ 2). The strict Golden Spade sweep destroys the generator and then
  the palace with projectiles. Use `sweep_objectives MW2.PRJ -dos -no-fallback GOLDSCN1` to reproduce it.
- The sweep now aims from the permitted firing position after boundary clamping. It probes the world
  collision list to choose firing angles and waits for a clear approach while guarding protected targets.

### v1.1.50

- Compare each weapon's cooldown (+0x44), launch interval (+0x48), lifetime (+0x4c), damage (+0x30),
  heat (+0x34) and ammunition capacity (+0x20) to the DOS table at 0x9ee58. Original consumers include
  0x523a0 / 0x52449 / 0x524a5 (weapon state and heat), 0x52777 / 0x5278b (projectile), and 0x4cbb9 (ammo bins).
  The native comparison found differences for 30 of 31 weapons in v1.1.49. All 31 matched after the fix.
- The DOS circling-object initializer at 0x1b66e converts speed and turn rate with x87 FRNDINT and FISTP.
  Masked overflow stores 0x80000000. The DOS archive's BRO2SCN1 produced a value above INT32_MAX and the
  host cast raised an undefined-behavior diagnostic. The port now handles that value explicitly.
- Use `sweep_objectives MW2.PRJ -dos` to test the campaign with DOS simulation rules. This selects the
  same initialization as the DOS renderer, including the world placement rules needed by the Velvet Hammer escort.

### v1.1.39

- **Hard difficulty in cold weather:** the player's dissipation below -30 degrees is 67 per heat sink point per tick
  in MW2.EXE (0x4cdf7). The port used the 3D-card engine's 67.5.
- **Leg turning when reversing fast:** MW2.EXE clamps the speed term only at the top (+80). The port also clamped
  reverse speeds at -80.

### v1.1.41, sim

- **Jump after a jump.** When an enemy runs out of weapons, the out-of-weapons step forces a jump (4) and sets a flag
  that should make a second jump (5) follow it. In MW2.EXE every manoeuvre start clears that flag (0x2cc00), so the
  5 never comes. The port kept the flag and made the second jump.
- **Missile dodge direction.** The missile warning stores which way to dodge (0x2e6a6). The manoeuvre start copies
  the cleared flag over it (0x2cc11) before the dodge (11) reads it, so in MW2.EXE the dodge always fires the left
  jet. The port dodged forward for some quadrants.
- **A jump with the target off to one side.** The chooser drops a jump (4) when the target is beyond the torso's twist
  limit. MW2.EXE compares the signed bearing (0x230d0), so only a target off to the plus side cancels it. The port
  used the absolute angle.
- **One-row classes still draw a random number.** Aircraft (always 12), dropships (1) and other vehicles (0) have a
  one-row record. MW2.EXE still calls rand(1) for it, and the port now does too, so the unit's later draws line up.
- **The chooser's ground test for 5.** MW2.EXE drops a 5 only on the ground (+0x78). The port also dropped it without
  jets or fuel.
- **The missile warning outside the attack state.** MW2.EXE sets the forced manoeuvre whatever the target's state; it
  waits for the next chooser call. The port ignored the warning unless the target was attacking.
- **Torso aim inputs.** The fire decision writes the torso inputs in steps: the bearing in 1024ths of 180 degrees
  (chopped), the elevation in 1024ths of 60. The port used the exact angles. This applies to turrets and dropships
  as much as mechs.
- **Missile lock.**
  - The timed lock (0x52ea0, for the player and the computer's units) takes 0x16c ticks (364) in MW2.EXE. The port
    used the 3D-card DLL's 362.
  - When the fire decision picks a guided weapon, MW2.EXE also gives the unit an instant lock on a roll:
    rand(range byte + 1) == 0, for range bytes up to 4 (0x2ea99..0x2eab0). The volley fired that frame homes. The
    port had only the timed lock.
- The earlier AI work in this release (manoeuvres 1, 6, 7, 9 and 12, the flank slots, the patrol sweep, the jump
  checks and the rule timings) was ported by reading the disassembly, the GBL port's audit and its `E_sim_unmatched.tsv`
  mapping. The patrol sweep, the flank slot pick and the point-in-polygon rule have emulated tests. The manoeuvre
  steps themselves do not (see below).

### v1.1.41, render

- **Sky-object tree drawn at any distance.** A scene's first shape of kind 0x90 is the sky object. MW2.EXE detaches
  its object tree from the scene and draws it with the far plane at 0x7fffffff and only the frustum test (the
  engine's SecondRender and the frame's draw; demech2's render.c). In Marooned that tree is the city dome, its eight
  struts and its windows. The port culled the struts at the planet's view distance (40,000), so a strut that DOS
  draws across the sky was missing. Only the first such shape counts: GOLD has two, and its second (a walkway) still
  culls.

### v1.1.42

- **Small objects hung on a moving one** (Blade Splint's helicopter running lights: 1 m cubes in the hull). The
  engines draw whole objects in depth order, so the light nearer the eye than the helicopter is drawn over it. The
  port now moves that light toward the eye and scales it by the same factor (the same pixels, in front of the hull).
- **A moving vehicle's small attached pieces** (Blade Splint's car headlight housings: boxes reaching 1 m out of the
  nose from inside it, listed after the body). The engines draw an object's polygons in list order, so they show
  whole. Pieces that share no vertex with the body and are under 2.5 m across, on the eye's side of the body's centre,
  have their vertices moved along their own eye rays by up to 1 m.
- **Turret and dropship pitch** (Sable Flame's Falcon dropships). MW2.EXE takes the elevation between the two
  objects' positions (0x2a210: +0x50..+0x58). The port aims from the eye (v1.1.40), now at the target's centre rather
  than its feet, over the distance from the eye. Not compared frame by frame with DOSBox: the reported shots into the
  ground did not reproduce on flat ground, where both aims hit.
- **Shell briefing** (MW2SHELL.EXE FUN_0001c080, now read from an ELF made of MW2SHELL.EXE): the situation page and
  the text layout, compared with DOSBox. See docs/SHELL.md.

### v1.1.43

- **Both small hung objects in front.** v1.1.42 drew only the light nearer the eye than the helicopter over it. The
  engines' polygon sort key is the farthest corner (0x1002a080), so the hull's big faces go down before both small
  cubes: both are now pulled in front.
- **Moving vehicles' ground-level vertices 8 cm up**, above the roads (S_BSTRTE), which the ground-plane rule lifts 4 cm.
- **MGEO int[0] = 0** (doors, TURRET*): the centre at the base, not the 550 cm default. Used by the target viewer's
  camera (DOS frames the object's position), the contact sphere and the turret / dropship aim at a target.
- **Blade Splint's helicopter searchlight:** see v1.1.44.

### v1.1.44

- **Circling tasks (type 2) in integers, as DOS (parse 0x1b5e0, run 0x1b6ef).** Load: yaw rate and speed in 16.16,
  trunc(360 / s x 65536 + 0.5) and trunc(2 pi r / s x 65536 + 0.5). Each run: dt = (now - last) << 16 / 182; the step
  d = speed x dt, then whole centimetres by sar 16 (floored); MoveObj (0x1dfc0) adds (cos a x d, 0, -sin a x d) >> 29
  (each floored) to the node's local translation; the turn (0x1e140) by yaw x dt; a += turn, remainder of 360.
  Blade Splint's searchlight discs (LIGHTA / B / C, TEALARE3 nodes 10-12) run "1,-30,1": a 1 cm circle backwards, so
  every run steps -1 cm on each axis whose term is negative and the discs creep off in the helicopter's frame without
  end. Measured with dosbox-debug MEMDUMPBIN (the node array at 0x393f7c, the task at 0x411fbc: angle, yaw, speed,
  on, last tick): at tick 5491 the helicopter at -6102, 8200, -15045 and the disc's local offset -771, -8500, -745.
  DOS runs tasks once a frame, so the drift goes with the frame rate; the port runs these steps at a fixed 52 a
  second, which matches the dumps (port at the same tick: helicopter -6096, -15297, disc 814, 752 from it; DOS 796,
  718). The 3D looks keep the float step.

## Later executable comparisons

- The shutdown-above-100 branch (0x25130) allows ammunition to cook off for an invulnerable player. The destruction
  guard at 0x25340 protects the player from the terminal result. Eighteen differential cases compare the critical
  hit, ammunition and sound.
- The DOS renderer draws the sky-object tree before the terrain and scene, following 0x105bd and 0x105f0.
  A separate depth pass preserves depth relationships within the tree and lets the scene cover it.
- All ten configured Instant Action scenarios match the original executable's random draws through tick 10993.
  Cheddar matches all 896 draws after correcting the face selection for zero-distance contacts and the repeated
  rebound when the second movement attempt hits another mech. In Colby, the terrain quadtree's integer midpoint
  keeps a boundary coordinate in the correct child and restores the original footstep timing (888 draws).
  Ricotta matches all 711 draws including the rebounds from scenery. The sequence test compares the corresponding
  positions and animation step.
- In DOS mode, manual weapon selection begins when the reactor is online. The test presses the weapon selector
  twice during startup and once after the mech comes online.
- DOS group selection at 0x52a60 and next-group selection at 0x529d0 scan the cockpit panel from its first row.
  Native selector calls confirm that a fitted empty weapon is eligible and a spent weapon is skipped.
  The Iron Piston Mad Dog replay puts its two pulse lasers in group 2 and checks that the group key
  and the next-group control both choose the left mount first.
  The numbered firing shortcuts run only in reactor state 2 (0x52098). A replay verifies that
  startup and shutdown both leave the selection alone, and that the same key fires the group online.
- DOS uses one trigger latch at 0x52083. The current group takes priority over numbered groups
  in ascending order, followed by single fire. In group mode DOS maps the main trigger to the
  current-group action. Releasing every fire control clears the latch and advances within the
  selected group. Native dispatcher calls and the Iron Piston replay check simultaneous presses,
  a handoff to another held key, release, and re-press.
- At 0x520b2 DOS processes the chain/group toggle only with the reactor online, ahead of the
  trigger in that update. In Iron Piston a simultaneous toggle and main-trigger press changes
  mode before both group members fire. The same replay presses the toggle during startup and shutdown.
- A DOS weapon fitted without ammunition starts its firing cycle on the
  trigger update. Its first release returns at 0x52653 before it consumes
  ammunition, allocates a projectile or adds heat. The dispatcher clears
  the remaining shots and starts recycling on the following update.
  This applies even with Unlimited Ammo. The port now matches four
  consecutive updates for an empty LRM 5, Machine Gun and Gauss Rifle.
  At 0x522a8 a ready empty weapon enters the firing cycle silently.
  The native trigger plays sound 329 for a recycling or spent weapon.
  An initially empty launcher in a custom Timber Wolf displays a green
  zero without a selection frame. The DOS and port green pixel masks
  agree in the 105 × 50 weapon-list crop at 640 × 480.
- The native jettison handler at 0x52b20 marks the selected weapon spent and clears its ammunition total,
  leaving its pending shot counter, bins and the other weapons alone. A successful dump requests sound 179
  before and after posting the original acknowledgement for 364 ticks. The Timber Wolf replay checks both
  sound requests, the acknowledgement, and that a second attempt does nothing.

## MechLab saves

- Paired Wolf Ready Room runs save a stock Timber Wolf, save a second
  copy from stock, then customize that copy and delete two weapons.
  The three DOS and port MEK files match byte for byte at 506, 506, and
  490 bytes. Deleting the selected second ER Large Laser moves selection
  to the first weapon, so a second click deletes the first ER Large Laser.
- The DOS front and rear armor handlers at 0x2fd90 and 0x2fe50 test the
  remaining allocation and the location limit. An up arrow transfers
  a point from the other torso face when the allowance is used up.
  The separate Add control buys half a ton. In a paired save at 230
  allocated points, the center torso changes from 36/9 to 37/8. The
  two resulting 490-byte MEK files match. The armor list reports each
  location's allocation. Clicking the diagram selects the location
  controlled by the arrows. In the paired editor check, clicking the
  Center Torso row leaves Head selected, and clicking the torso on
  the diagram selects Center Torso.
- Buying half a ton and assigning one point raises the editor's displayed
  armor mass from 12.00 to 12.50 tons. The paired 490-byte saves match at
  231 fitted points. On reopen, DOS 0x31460–0x31510 initializes the
  allocation limit from those fitted points and rounds their mass to
  the nearest half-ton. Both MechLabs now show 231 available and fitted
  points, 12.00 tons of armor, and 67.00 tons total.
- Four focused MechLab sequences pass after the armor fix. A release
  shell build passes the development diagnostics check.
- Accepting User Variant #6 in the Wolf MechLab carries the custom Timber
  Wolf into Sable Flame in both versions. The 144-byte `USERSTAR.BWD`
  records differ only in the capitalization of `TBR05USR`. The DOS
  cockpit shows the eight fitted weapons, and the port's simulation
  loads the same eight weapons and the custom armor from that variant.
- Moving the center torso's Endo Steel to the right arm, installing a
  jump jet in the freed torso slot, and adding an LRM 5 with its ammo
  produce identical 506-byte Timber Wolf saves. The save carries the
  new jump rating and links the added ammo bin to the LRM 5.
- Adding a right hand actuator moves the Ferro-Fibrous from its slot to
  the unassigned list. After reassigning it and fitting three MASC
  criticals into the left arm, the DOS and port saves again match all
  506 bytes. All five Bone Machine behavior regressions also passed
  after v2.73.
- Slowing the Timber Wolf from a 375XL to a 300XL queues three additional
  double sinks. Returning to 375XL reclaims those slots. Slowing it again
  and fitting the three sinks produces an identical 506-byte save.
- Converting the same chassis from double to single sinks writes 16
  dissipation points and one external critical with ID 6001. The DOS
  loader interprets that ID as double sinks (0x324db–0x32603) and derives
  a signed sink mass of −2.00 tons. The display and save routines add
  50 hundredths before signed division (0x2c086 and 0x3385d), giving
  nine double sinks and 18 dissipation points. The port now matches
  the displayed count and mass and both 506-byte saves.
- Fitting an XL engine queues displaced criticals from the left torso
  first (0x2d84e–0x2dae2). DOS also moves all criticals belonging to a
  displaced item, including any saved in another section. After
  reassignment, DOS and the port produce identical 506-byte saves
  in both the two-torso test and the split LRM 20 test.
- The DOS delete dialog has Yes and No buttons. No, Escape and Enter
  leave the design selected and the file intact. Confirming deletion
  selects the next variant (0x34f45) or wraps to Primary after the last
  one. Deleting variant #6 and customizing the selected variant #7
  reuses number #6 and produces identical 506-byte saves. The port
  previously displayed one blank button and could delete on Escape.
- The fitted list and weapon catalog share a selection (0x2fab0 and
  0x2faf0). Selecting a fitted ER Medium Laser after a catalog LRM 5
  makes Add Weapon add another ER Medium Laser. Entering Ammo clears
  the selection (0x2d020). The original and port produce identical
  514-byte saves after fitting the added laser. Double-clicking a catalog
  item adds it and double-clicking a fitted item removes it in both
  live MechLabs. The Weapon Info panel now shows the selected fitted
  weapon's instance number and uses the DOS stat formatting.
- The ammo table tops out at ten bins per weapon and 25 per design.
  Adding a launcher at the total limit fits the launcher without a
  bin and displays `ammo 0T/0`. The unassigned table counts items,
  with a separate slot count for each entry (0x2ef73 and 0x2f6a8).
  With 42 double sinks pending, DOS and the port both accept a
  second LRM 5 with its bin. Removing the extra sinks and fitting
  the launcher and ammo produces identical 522-byte saves.

## Render comparison

Sixteen missions were run to about 9 seconds in both, in the cockpit view at 640 x 480: AQUA, BLON, BROW, CYAN, GOLD,
GREE, IREN, JACK, JENN, KIM_, MARO, PINK, PLUM, SABL, TAUP and YELL.

- **Match:** sky and haze bands, ground colours, terrain and buildings, vehicles, the HUD and its palette colours,
  radar, weapon list, heat bars and damage display in all of them except as listed below.
- **Fixed:** MARO's dome strut (above).
- **Timing, not a defect:**
  - TAUP: a convoy truck crosses in front of the player at 9 s in DOSBox and at about 11 s in the port. DOSBox's
    wall-clock time includes its load time.
  - Friendly radar blips and the odd enemy blip sit in different places, because units have moved for different
    lengths of time.
- **Not compared:**
  - JACK: DOS can't start it in this install (it needs en01star.bwd).
  - The first capture batch left out the F-key views. The follow-up below uses `usescancodes=false` on the Xvfb display.
  - External and free-eye views: they have no key in the BattlePack's GAMEKEY.MAP.
- **Fixed:** PINKSCN1 can draw "0 kph" in blue while the mech is stationary. The terrain
  query at 0x1d7d2 can return height zero from an empty leaf and reuse the last collision
  normal, including a box face set at 0x1edbd. The slope correction at 0x2750f adds a signed
  residual to the drive servo while the three world velocity components remain zero.
  The port reproduces the original zero, −1, −2, −3 and −4 corrections on the same
  recorded frames. A cockpit sequence checks the blue text after the startup fade.

v1.1.42 added TEAL (Blade Splint): the start view and a drive to the first crossroads match DOSBox, its fire cards
included (FIR1_2 by the road at the start, FIR1_1 at the crossroads). A reported stray flame at a later crossroads
was not identified.

- In Image Enhancement, Blade Splint's visible flame passes the world-object
  colour check at 0x38c21 with type 0x10 and takes palette index 8. Flame and
  smoke cards retain that scenery colour when drawn with the actor geometry.
- The Image Enhancement material selector at 0x38ae0 returns palette indices
  7, 3 and 11 for the three damage grades, and index 8 for ordinary scenery.
  The DOS face renderer fills the interior with index 0 (0x3cd81). OpenGL
  and Vulkan now use the live palette for those indices. In Pyre Light the
  previous OpenGL build drew 6,114 bright pixels in the measured viewport
  region while the startup palette was still black. Both updated renderers
  measure zero, then use blue (0, 12, 60) and red (16, 0, 0) at the sampled
  fade step. The first Falcon Trial also starts black and reaches its own
  blue (32, 60, 170) through the retained indexed viewport. With enhancement
  on in Cold Crescent, the previous build brightened 681 of 6,400 viewport
  pixels sampled during the Teraformer flash. The updated renderers brighten
  all 6,400 and restore the pre-flash colours. Both backends still match the
  56 archived normal cockpit frames. The integer VFX line rasterizer
  matches 24,641 original lines, including clipped edges.
- The 320 × 200, 640 × 480 and 1024 × 768 Image Enhancement views now draw
  integer fills and outlines from the DOS painter queues. At 0x3ccf0, a
  point or line takes its own drawing path. A polygon fills index 0 first,
  then draws its edges from the later endpoint to the earlier endpoint,
  including the closing edge (0x3bcaa and 0x3bced). The native comparison
  matches all 4,807 operations over layered faces, point and line records,
  clipped edges, and coincident corners. The same raster routines draw the
  DOS target display and Satellite View polygons. The screen presentation
  uses nearest-neighbour sampling to preserve palette markers in OpenGL.
  Replaying the port's projected face queues through the original drawing
  routine matches all 1,157,632 viewport pixels from Pyre Light at 320 × 200,
  the first Falcon Trial at 640 × 480, and Blade Splint at 1024 × 768.
  Four additional SVGA flame scenes match all 1,228,800 raster pixels. DOS writes
  index 8 on the flame edges and index 0 on the adjacent pixels left clear.
  The regression checks the corresponding red and black pixels after presentation.
  The queue dispatch at 0x3d2c0 clips projected corners to −16,384 through
  16,383 (0x3d380) before calling the fill and outline routines. Clipping
  right, left, top and bottom in that order preserves the line phase near
  the viewport. The flat painter advances one chain edge when its row counter
  reaches zero, including at a fold (0x59546 and 0x595ba). Its signed 16.16
  accumulator wraps when a folded edge steps off the range. Two seeded runs
  match all 20,028 draws through the original queue dispatch with the port
  rasterizer built under UndefinedBehaviorSanitizer.
  This comparison covers raster coverage for those queues. The enhancement
  mode still needs paired original mission captures to verify face selection
  and painter order across live play.
- The stock Warhawk's DUMMY root has object type 0 and one point. Image
  Enhancement maps that type to the dark-red scenery index 8 at 0x38c4d.
  All six drawable DUMMY root records in the stock archive have type 0.
  The port now queues index 8 for those points. The Maroon Flower and
  Hazen Arena traces confirm the queued index even where later geometry
  covers the points in the finished frame.
- The DOS weapon and effect pools carry authored polygon pairs with opposite
  windings. In Image Enhancement, the face test at 0x3e25d selects the visible
  winding, and that winding determines the directions used to draw the edges.
  PPC and Gauss cards use the stored projectile pitch and yaw with the original
  whole-centimetre transform (0x3aefc). Effect cards use the active XPLO slot's
  geometry and depth flags, including shapes whose texture has finished animating.
  The native comparison matches all 8,864 pose and facing cases for PPC, Gauss,
  spark and muzzle cards. In the Pyre Light replay, the PPC edge passes through
  (276, 233) and the Gauss edge passes through (154, 309) at their sampled release
  frames. The previous build drew each point one pixel away. Flight rendering
  also supplies the DOS insertion sequence for projectile and debris meshes
  before sorting equal-depth faces.
- The altimeter lets the tape move into its window and clips to the visible
  rows (0x28ed0). It draws the `>200` card before the remaining tape and its
  markers. On Umber Wall's recorded jump, the stock Nova reaches 20,300 cm in
  DOS and the port.

Earlier render checks against DOSBox (v1.1.40): Wolf 3's roof lights and car headlights, the Sable Flame dome's
outline colour and its view distance, the radar arms and power-up colours, Abort Mission's eject camera.

### Cockpit display follow-up

The reference is DOS MW2.EXE 1.1 (`51634b60...`), YELLSCN1, a stock Mad Dog at rest and native 1024 × 768 captures.

- F7 uses the eye position and the legs' rear bearing, with zero pitch (0x30c30–0x30c70). The rear horizon now stays
  level when the cockpit tilts. F8 points straight down from the unit's centre (0x30ad7–0x30b57).
- The DOS insets use zoom 2 over their own viewport width (0x28810), and their haze band uses the full frame width.
  The rear and down cameras use the original near plane for that zoom, and the inset scene joins the
  DOS painter sort at the original display resolutions. In the Mad Dog's rear view at rest, this fixes
  366 terrain pixels at 640 × 480 and 868 at 1024 × 768 on OpenGL. The regression compares the complete
  rear-view frames. It also compares the full Nav Epsilon frames after the Wolf DropShip clears the radar.
  F9 uses the missile's whole-centimetre model position (0x50c1e and 0x50c52). Live missile flight and return to the
  idle display were checked. The weapon camera clips the missile fins in quarter centimetres (0x3de4e) and draws
  the original inclusive spans (0x59e77). A 640 × 480 replay with the stock Timber Wolf checks the resulting fin pixels.
- F10 copies the same integer position and 16.16 bearing from the missile camera record (0x396b0).
  A successful player launch outside weapon kinds 3 and 4 clears the next selection (0x52890).
  The current missile remains tracked until it ends or the player requests a new selection (0x51a00 and 0x51a40).
  The stock Timber Wolf regression fires an LRM volley followed by a laser and checks F9, F10,
  and the behavior of an already active F10 camera. All 195 sampled F10 transforms from five
  launch headings match the original executable's position, bearing and zero pitch and roll.
- The selected Falcon Nova's target view now uses the DOS angle table, integer projection and solid palette pixels.
  In the captured wireframe crop, the overlap divided by the union of the original and port blue pixels rose from
  34% to 92% in that earlier comparison.
- The target display also uses the original face rejection, depth ordering, inclusive flat spans and 32-bit line
  fractions. The executable queues a shape before its children, visiting the newest child first (0x3d200).
  This gives the depth sorter the original input order for tied faces. A paired Falcon Firemoth capture at
  640 × 480 now matches the entire target-display interior byte for byte, including all 827 blue wireframe pixels.
  The Nova interior at the same resolution also matches, including all 920 wireframe pixels.
- The target viewer transforms DOS model vertices with the fixed-point pose and rotates each face normal
  before testing it against the placed first vertex. That restores the Firemoth's 12 differing wireframe pixels
  at 1024 × 768 and preserves the original frame at 640 × 480. The cockpit comparison now checks both
  complete target frames alongside the Nav Epsilon and rear-view frames. All six match pixel for pixel
  on OpenGL and Vulkan, totaling 3,280,896 RGB pixels per renderer.
- The target display and the rotating scenery outlines in Satellite View
  now use the exact 3.29 normal from 0x3a4b9 before rotating it. At
  0x3a658 the original assigns (−1, −1, −1) to a collinear face, then
  tests the posed normal against the eye at 0x3e25d. The previous port
  dropped every collinear face and rounded nonzero normals through float.
  The native facing comparison had 147 differences in 1,212 cases.
  The corrected path matches all 1,212, plus all 6,012 with a second seed.
  The collinear faces in the stock Mad Dog meshes MD1_HEAD and MD2_HEAD
  match in all 64 additional checks across four headings and four eye positions.
- DOS sets the display aspect at 0x148a0. Switching to the cockpit panes at 0x28810 keeps that aspect
  and changes the viewport and zoom. The VGA panes now use the resulting 0xd555 vertical factor.
  The comparison against the DOS pane setup and polygon projection at 0x3dfb7 matches all 1,600
  coordinates at each of 320 × 200, 640 × 480 and 1024 × 768. The earlier VGA projection matched 192.
  The VGA integration test checks the target wireframe's extent and the rear hillside in the same frame.
- The target display clips whole faces before sorting them (0x3e264–0x3e5a5). At 2× zoom the
  near plane is 27, 52 or 83 cm at the three DOS display sizes. In the SVGA crossing case, DOS
  queues four corners at (33, 39), (36, 51), (83, 67) and (88, 59). The previous port queued
  the three authored corners, including a projected point behind the camera. The clipper
  now uses the original integer intersections, viewport rejection and depth keys. The clipping
  routine matches all 14,568 DOS comparisons across two seeds. The full camera-to-queue path
  matches all 14,976 cases across three cockpit panes and eight bearings. Cases cover lines,
  vertices on the near plane, and all three depth modes. OpenGL and Vulkan each pass 46
  related replay tests and match 56 indexed cockpit frames and both Wolf Trial map frames.

### Drive, audio and missile follow-up

- New driven 640 × 480 captures exercise autopilot, target selection, sustained fire,
  manual turns and speed changes. The second Wolf Trial keeps the selector empty
  and steers toward the zero bearing (0x24e2c). Its horizontal positions stay within
  a centimetre of the recorded route. The player fires from the mount posed by
  the current animation update (0x53287). This restores the recorded muzzle
  heights and moves the hillside spark to tick 7231. All 1,671 draws match through
  tick 14679. In Pyre Light, disengaging while obstacle avoidance
  controls throttle hands the pilot's previous throttle back to the controls. All
  757 draws and the recorded horizontal positions match through tick 14679.
  Umber Wall, Rust Heart and Cold Crescent also match their random draws. In Bouk
  Obelisk, an empty combat target cycle leaves autopilot active and lets it
  reselect a nav point (0x24cd3). All 83 draws and every recorded horizontal
  position match through the final paired checkpoint at tick 14660.
- In Bronze Anvil the Wolf Tank's barrel detaches before the wreck changes
  representation (0x2589d and 0x2569b). The turret and remaining hull follow
  the DOS tree order. This restores the left tread bounce at tick 8770 and
  the barrel bounce at tick 8789. The other Wolf Tank reaches 771 cm from
  the wreck inside their 900 cm combined radius (0x203c3). The collision
  shatters the wreck at tick 9055 (0x20b10). DOS then excludes it from area
  damage (0x51807), which removes two extra critical-hit rolls in the port.
  The star's active node 4 assigns a unit sighting to the whole eligible
  star (0x24075 and 0x24103). Both Wolf Gunships get new attack timers on
  tick 9511 (0x22c60). All 4,849 draws match through tick 14679.
- In Aquiline Fire the Mad Dog's detached toe continues to receive its
  gait task's rotations before each debris update (0x1ad9f and 0x2bb48).
  The two updates share the rotation countdown. At tick 10328 the toe now
  reaches the recorded sphere bottom at (80847, 8, -4924) cm and bounces
  on the same update as DOS. The wreck's gait controller retains the last
  request and plays its finishing cue at tick 10366 (0x1f6f9). Its detached
  hips also keep receiving the translation track (0x1adc9), restoring their
  bounce at tick 10841. All 1,564 draws match through tick 13634.
- The eight driven captures above now match every recorded random draw,
  with a maximum horizontal deviation of 1 cm across 6,397 paired route
  samples.
- Four more driven captures extend the comparison. Arkham Bridge and Flame
  Tongue match all 3,552 and 358 draws respectively. The player ranges using
  the current animation at the previous position (0x275e6), then launches
  from the eye's new position (0x532c0). The port now matches the fifth laser's
  aim point at (4452, 1147, 18002) cm in Temper Edge. It misses the Tarantula
  on update 5711, and all 2,437 draws match. In Silver Staff, player shots
  use the selected scenery representation and clear the plant at tick 5426.
  The DOS target display installs the full collision model for the selected
  unit (0x30408). The camera compares each request with its last requested
  detail level (0x37798), so closing the display leaves the full model in use
  until the camera's choice changes. The Wolf Marauder takes the center-torso
  hits at ticks 10461 and 11563, and all 2,918 recorded draws and 733 paired
  route positions match.
- The earlier Blade Splint, Plum Wine, and Golden Spade drives also match
  through tick 11069, with 66, 886, and 3,400 draws respectively. All fifteen
  driven captures in this comparison match all 23,656 recorded draws and
  stay within 1 cm across 11,474 paired route positions.
- Six additional drives bring the comparison to twenty-one of twenty-one
  captures with matching draws. Sable Flame, Mirror Cage, Burning Chrome,
  and Iron Piston match 136, 102, 3,447, and 114 draws respectively. In
  Iron Piston the obstacle controller changes the current throttle while
  the pilot's input stays available for the next update (0x2de82). A turn
  with zero throttle still uses one-eighth drive input (0x27b45). All 819
  horizontal route samples are within 2 cm. In Velvet Hammer, acquiring a
  waypoint already inside its radius advances the selector before steering
  (0x24d50). The route stays within 21 cm. Single-model scenery also starts
  with local collision faces until the camera poses it (0x3cda0). The first
  laser passes the unposed building on tick 5483 and hits terrain at
  (-51902, 1098, -38688) on tick 5540. All 101 draws match. In Silent
  Thunder, DOS rotates the terrain's model-space bounding sphere into world
  space. This restores the Kit Fox's clear line of fire on tick 9644
  (0x2bf20) and its shot on tick 9682, alongside the recorded gait cue.
  The height query also uses integer terrain vertices after placement
  (0x1c090). The floor under the second attacker is 2702 cm on tick 9036
  and 2636 cm on tick 9682. This puts the mech on the floor for its next
  movement update and lets it end the approach at the recorded range of
  11432 cm on tick 10879. All 1,400 draws match.
- Velvet Hammer's DOS player-star node 7 makes the player's own visit to
  Nav Omicron a primary condition even though the node has no display text.
  The Win95 software disc changes the flag from `M` to `O`. With the other
  objectives complete, the original DOS executable (0x16e80 and 0x16190)
  remains unresolved at 10,001 cm and succeeds at 10,000 cm on level ground.
  Substituting the Win95 flag into the DOS fixture lets it succeed before
  the visit. The port replay seeds the other objectives complete and
  verifies that a late visit completes the mission and an early visit
  stays credited through the later objective completion.
- Golden Spade's hidden palace approach (player-star node 33) triggers
  `GOLD004S` once at the 700 m sphere boundary. The original code stays
  pending 1 cm outside, completes at equality, and posts archive sample 169
  through 0x16400. The stock node has no expiry, so its authored failure
  cue has no normal timeout path. The Win95 software disc leaves the reach
  rule intact and clears both authored sound fields. The port replay checks
  that entering the sphere posts the DOS cue once, that leaving and
  re-entering does not post it again, and that the cue waits behind the
  opening transmission before playing.
- All 26 driven captures match their 34,630 recorded random draws.
  The player's horizontal positions match at every sampled update in
  25 captures. In BLONSCN1 the maximum difference is 2 cm across 819
  sampled updates. The first Falcon Trial (CINDSCN1) matches all 628 draws. In Scorching Sand (JENNSCN1),
  fixed-point box placement (0x1ea20) gives the bridge its 2625 cm floor.
  The Mad Dog reaches ground height on tick 2674 and lands with the
  recorded sound on tick 2688. The first aim ray uses the pre-move spawn
  position, keeping convergence at 500 m until a valid target is hit.
  The missile hits at (65503, 929, -30866) on tick 7402 and plays the
  recorded explosion. The player route and all 1,519 draws match.
  In the fourth Falcon Trial (MARYSCN1), the opponent's flank probe
  (0x2e721) leaves its bearing in the player's target state when the
  selector is empty. The no-nav autopilot uses that bearing and the
  earlier gait cue matches. The original collision scan (0x20570)
  tests detached parts on the initial move and again on the rebound.
  The first kick uses the velocity before movement and the second uses
  the reflected velocity before any doubling. Both kicks play on tick
  10993, and the fragment lands on tick 11715. All 938 draws match.
  The first comparison found up to 17 cm of horizontal error at detachment.
  Using the pre-move transform for the detached arm matches the recorded
  position and rotation. This replay and Bone Machine's Firemoth collision
  replay set the original combat options explicitly, with invulnerability off.
  The integer box intersection for player movement (0x1fca0) restores the
  second rebound in HEIDSCN1 and IRENSCN1. DOS rebounds 120 cm along
  negative X on tick 7858 in HEIDSCN1 and 37 cm on tick 6737 in IRENSCN1.
  All 819 player positions match in each scenario. HEIDSCN1 matches
  all 541 draws. In IRENSCN1 the landing cue uses the actor's position
  before movement (0x28be0). That puts the cue beyond hearing range on
  tick 9644. A mech's rebound into a walkable face leaves the face's
  normal for the landing check (0x271d1). This clears the enemy's
  contact on tick 12171 and keeps it in its retreat through the next
  firing decision. All 2,048 draws match.
- Seven additional driven replays match all 6,352 random draws across
  BROWSCN1, JILLSCN1, KIM_SCN1, PUCESCN1, TAN_SCN1, TNJ1SCN1 and TNW1SCN1.
  Each capture includes movement, target selection and firing.
- Bone Machine's northwest turret spawns facing its start marker's heading.
  Its first joint sits at the controller centre even when the centre height is
  zero. DOS uses the BWD's REPR markers to select meshes, so the later gun
  replaces the earlier one in detail level 2. The VGA replay now reproduces the
  Summoner's 15-point hit on the turret's right gun on tick 21348.
  The stationary sweep matches all 49 scenarios in each mode, with 54,946
  random draws at 640 × 480 and 55,805 at 320 × 200.
- Player movement uses the DOS integer sphere test (0x1c579) before the wall
  intersection. A rebound that rounds to zero displacement counts as a failed
  retry (0x1fdc8), which doubles the reflected velocity. The driven Bone Machine
  replay matches all 819 sampled player positions and 2,621 random draws.
- The player reticle ray (0x275e6) runs after the player moves and before
  NPC movement. In BLONSCN1 the allied Kit Fox's ground query then leaves
  its roof normal for the player's next terrain check. All 819 sampled
  positions and headings match in BLONSCN1. The 34 driven replays match
  27,035 sampled player positions and headings and all 43,603 random draws.
  Both stationary sweeps and all 34 driven replays pass again with the
  scenery sphere contact and unarmed attack timing changes.
  Replaying the same 34 captures after the live torso changes also matches
  all 27,035 three-dimensional positions and fixed-point headings. The
  vertical comparison uses the collision-centre height of each loaded hull.
  DOS sphere intersections leave their normal at 0x95abc (0x1c720), and
  falling debris and low projectiles can replace it through 0x1c120.
  An empty terrain leaf can use that state on the next movement update.
  Preserving these writes reduces the speed-servo mismatches from 381 to
  one across the 27,035 samples. At tick 9606 in Jills of Duty, the port
  reads 286753 and DOS reads 286754 in 16.16 units. The positions, headings,
  and random draws still agree in all 34 replays.
  A focused trace at tick 9606 puts the port at (−681, 480, −7701) after
  a clear movement test. The drive servo stays at 286753 during acceleration
  and the ground query selects the flat normal (0, 65695, 0) in 16.16.
  Running the original servo and slope routines with those inputs also
  produces 286753. A forward-facing diagonal normal can add one at 0x2750f.
  The original route capture records the final speed. It lacks the selected
  normal and intermediate servo value needed to identify the source of that unit.
  Its throttle column records the demand at +0x48. The previous throttle
  servo position is at +0x4c.
  Running both posed terrain leaves from the replay through DOS 0x1c120
  confirms that TL1CTCHS claims height zero without writing a normal.
  TL1HEXGA then finds a flat face at the same height. The strict height tie
  preserves the first normal for movement and leaves the second normal in
  scratch. The port's incoming (0, 65695, 0) gives speed 286753. Feeding
  a DOS-normalized diagonal (52428, 0, 52428) into the same geometry gives
  286754. The capture does not identify the last writer to the scratch normal.
  For a ray that hits multiple terrain leaves, DOS 0x1d610 restores the
  nearest clipped segment and leaves the scratch normal from the last hit.
  A two-leaf executable comparison checks both traversal orders.
  Ground queries write the posed polygon normal after shifting it from
  3.29 to 16.16 (0x1c0dd). The executable comparison checks a case where
  recomputing the normal from the float representation changes the low bit.
- Collision damage can detach a part after the animation tasks and before
  the movement controller commits the new root. On the Falcon Trial
  (MARYSCN1), the Firemoth arm detaches at the recorded position
  (−31180, 4903, 36815) on tick 10974 with the same nine integer rotation
  entries. The arm pitch uses the animated eye and joint at the previous
  root and the newly updated convergence distance.
- The cockpit collision representation starts at the player's spawn transform.
  In Aquiline Fire the first reticle ray starts at (127500, 931, 57188) and
  retains the initial 500 m convergence. Both pulse contacts on tick 6804
  match the original.
- DOS sighting selection returns without a target when a star has no active
  mission node (0x22224). In both versions of Cadet Training lesson 2, the
  instructor finishes its route to Navpoint Gamma and coasts to a stop.
  The driven captures now reproduce all 191 random draws in each scenario.
  Both extended runs match 224 draws through the debrief and both result files
  byte for byte.
- DOS turret controllers can make ten selection attempts per update (0x2eb6c).
  A turret aborts a round when the selected gun has no projectile mount
  (0x52646), then clears its trigger latch and recycles the weapon. The small
  turrets in Cadet Training lesson 5 mount the right guns only. The driven
  Jade Falcon and Wolf runs match all 2,856 and 3,371 random draws respectively
  through tick 23970.
- All 49 scenarios in the stationary sweep now have driven comparisons.
  Across five short arena replays (BRO2, CIN2, FUC2, MAR2 and RUS2),
  pressing 0 at the exit prompt reproduces all 565 sampled positions and
  headings through the last complete update. The four available DOS mission
  reports and all five career records match byte for byte. The unmodified
  DOS executable stalls after writing the MAR2 career record in that
  capture. The cleanup-only probe below also recovers a matching report
  from the earlier MAR2 abort.

- The DOS drive servo steps in 16.16 cm/tick and keeps the signed residual when integer division yields zero.
  The movement demand is zero strictly between -32 and 32 as at 0x26ae0. The cockpit readout also includes the
  velocity across the heading after a collision.
- DOS positional audio uses the original integer 3D range calculation (0x2ab60), whole-metre gain and rounded tick
  delay (0x40bc0), and signed sine pan (0x40d10). A differential check matched all 3,954 vectors, including the range
  cutoff, cockpit half volume and vertical-only vectors. NPC jump jets use the last authored nozzle (0x28ae0).
  In an irregular-cadence Temper Edge replay the nozzle is 50,015 cm away at tick 10842 and 49,783 cm at
  10863. The sound starts using the shared RNG at the second update and matches the original delay and pan.
  In the driven Golden Spade capture, the Warhawk's footstep on tick 7573 is
  just past 500 m from the cockpit's current position. The previous frame's
  position is still within range. Refreshing the DOS listener after player
  movement preserves the random sequence and the player's route through tick
  10860. After the Mad Dog is destroyed, its existing walk animation finishes
  on the stop request. At tick 10993, the footstep plays before the wreck's
  spark roll (0x27b5d before 0x28a20). All 3,400 draws match through the last
  complete capture update at tick 11069. The paired Blade Splint and Plum Wine drives match the horizontal
  positions and all 66 and 886 draws respectively through tick 11069.
  The player's Nova requests the cue on all 16 powered updates in the Bronze Anvil jump replay. Its last nozzle
  is (-611, -384, 29) cm relative to the cockpit, with a four-tick propagation delay. The low-fuel warning replaces the jet cue when the countdown crosses 455 ticks (0x28b77).
- DOS uses the reflected vertical speed after a collision forces the feet to the ground (0x271f1 and 0x273db).
  In Temper Edge, the upward reflection at tick 12039 settles the mech without a landing sound. The old extra
  cue shifted the shared random cursor. The irregular replay now matches 2,061 draws before the next difference.
- An upward rebound that meets the floor again removes the detached limb from the collision lists (0x2b9e0).
  The visible part remains for its original lifetime. In the irregular Amethyst replay the enemy can now fire
  past the detached arm. The extended capture matches all 1,767 draws through tick 11483.
- DOS retains the player and torso flags on a lethal impact (0x50a80). On the irregular-cadence
  Golden Spade replay, the missile at tick 6110 uses the cockpit burst, which the effect pool refuses.
  The wreck explosion supplies the sound. All 2,733 recorded draws match through the mission result with the default
  capture's digital driver unavailable. A separate run with the DOS Sound Blaster driver loaded also matches all
  2,175 draws through its ending, including the ambient sound updates.
- DOS player weapon dispatch (0x27836) uses the prior frame's missile lock before the update (0x27a55).
  The sequence test fires on the lock acquisition frame and on the next frame. The first volley flies unguided
  and the next homes.
- The player can trigger the selected unit's dodge with a guided launch or PPC shot. DOS checks whether the
  convergence point and the unit's position project onto the main view, and whether the whole-degree bearing
  off the legs is strictly between -15 and 15. A cockpit glance away suppresses the warning. The emulator
  checks the angle boundaries and the order of random draws. Type 2 computer-controlled shooters skip the
  projection, as seen in the player and AI records from a live PINKSCN1 dump.
- The player outline's front and rear damage levels (0x2f611..0x2f6e4) and message replacement (0x11020)
  each matched 3,000 differential cases. The message comparison used the active or expired status after
  normal message upkeep and the priorities used by the game.
- At v1.1.52 all 20 differential test groups passed across seeds 47 and 149, covering 137,705 assertions.
  One segment case within 2 cm of a boundary remains outside the assertions. The heat override command's
  sampled mean at six ticks per frame was 92 seconds in the port and 99 in DOS.
- ORANSCN1's pump station was inspected at 205 m in the DOS look and rejected in the 3Dfx look. The sequence
  selects the same station in both looks before pressing `i`, so it exercises inspection independently of
  target cycling. All 59 DOS and 54 3Dfx mission objective sweeps succeeded without a fallback.
- The headless OpenGL sequence sweep passed 273 of 279 sequences across the shards and fixture reruns.
  The failures covered reticle convergence at 300 m, the final autopilot heading from the right in
  TNJ4, the zero-time completion log for PROVSCN1 without actors, and three shell screenshot comparisons.
  The three gameplay sequences pass on the current build.

### Heat override follow-up

- DOS weapon heat above 100 with the shutdown overridden rolls a 15-bit value modulo `500 * frame_ticks`
  (0x250f0, 0x4a070). The port uses whole elapsed ticks from the simulator clock. With no elapsed tick or
  player invulnerability, the roll is skipped.
- The differential test supplies the same raw sample to the original table entry and the port's per-unit
  generator. The port still uses its own random sequence. DOS initializes a 127-entry table from the Watcom
  generator at 0x49fe0 and shares the index with other simulation code.

### Cockpit, Satellite View and Aquiline Fire reports

- Live DOS Satellite View keeps the terrain raster on a world pixel grid and scrolls the
  texture at the interpolated camera position. Previously the texture was rebuilt around
  the moving eye and then rounded to a whole screen pixel by the HUD. In 144 Hz replays,
  the sampled city edges now move on all 25 frame transitions in Iron Piston and Velvet
  Hammer, up from two and four. Original sampled DOS terrain and dither rows are checked
  separately at the recorded replay resolution and cadence.
- The Cadet Training outer buildings use `S_BWINDA` and `S_BWINDB`. These windows follow
  the central building's depth-order correction with enough separation for the recessed
  exterior facade. The Wolf and Jade Falcon checks sample the upper glass while panning.

- Ctrl+Z releases the zoom ramp and suppresses zoom input from the reset key until it is released. In a held
  reset test the previous build climbed back to 4×. The reset now holds at 1× and a fresh Z press zooms normally.
- The Mad Dog cockpit's four single-face leg proxies (WTB flags 2, polygon colour 0x7800) are omitted from
  the cockpit draw. The original DOSBox look-down capture showed the struts without the leg panels.
- At tick 812 in the fourth Falcon Trial, the original orders all 24
  visible Firemoth cockpit faces by their clipped depths. The earlier
  crossbar override moved one face ahead of the depth-1176 group and
  changed the order of other faces tied in that group. Sorting the
  authored depths reproduces all 24 positions in the draw list and
  restores 114 palette indices along the two lower struts. Across
  49 Vulkan opening captures, the same change restores 962 indices
  without losing a match, including eight Cadet Training missions.
- A native Tan trace at tick 812 shows detached sky-tree faces spanning
  only a few rows. DOS writes both ends of each scanline, including
  palette index 0xd0 at (133,242) and (165,242). GPU batches now use
  the detached sky's own painter queue and the previous depth mode.
  Ranked faces use the same integer span test as the world queue.
  This restores 82 indices in Tan and 37 in Marooned without losing
  a match in the 49 captured openings.
- The flat rasterizer at 0x59180 can write a one-pixel-wide span even
  when projection puts several corners in the same column. The GPU
  now submits conservative bounds for those ranked flat faces and
  lets its DOS span test choose the pixels. This restores 65 indices
  across the 49 openings without losing a match. That leaves 42 exact
  openings and 103 mismatched indices across the full sweep.
- The DOS satellite background uses palette entry 0xef from the current cockpit palette. Aquiline Fire,
  Pyre Light and Flame Tongue were checked. The 3D map uses the currently installed renderer's ground texture
  average. Destroyed structures and their children draw solid black on the map. The Silver Staff Chemical Plant
  draws in blue throughout the left target display. DOS interpolates per-vertex palette indices
  across terrain and scenery (0x12690). Its altitude range comes from PLNT, with the lower
  limit shifted down by 10 m (0x11632). At 640 × 480 the apron uses RGB (4, 4, 8) in the
  first Wolf Trial and (8, 8, 12) in the second. Centring on the placed cockpit eye (0x119e7)
  also aligns the walls. The overhead camera runs the normal DOS scenery detail selector
  with scale 2.0 (0x12c20 and 0x3cda0). At the 1 km map range it selects each hill's coarser
  WTB mesh. At 500 m it selects the finer mesh. The 16.16 scanlines preserve the original
  two-pixel shade step and alternating dither (0x59e77). DOS draws the view-cone lines behind the compass lettering.
  The overhead camera rounds horizontally and truncates the north offset to two-centimetre
  view units before projecting to pixels (0x3dd5c and 0x12ff0).
  This aligns the first Wolf Trial's wall with its apron. DOS paints the overlapping wall polygons
  from their farthest corners and tests their face normals against the camera at the current
  map altitude (0x3e1de). The view cone includes the first pixel of both lines. At 640 × 480
  the standard OpenGL path matches all 921,600 pixels across the two
  default-range Wolf Trial captures and the first trial at 500 m.
  The previous renderer differed at 133 pixels across the two default-range
  captures. Replaying the port's spans in the captured DOS order restored
  those pixels. The overhead projector at 0x130d8 contributes a zero outcode
  for a reused vertex, so offscreen faces can affect the order of ties.
  A second DOS trace records all 306 object sphere decisions across the two
  Wolf Trials. Testing the spheres against the overhead view reproduces
  each decision in those captures. The external detail selector supplies
  the 17 player faces before the 151 scenery faces, even though the player
  is hidden beneath the deployment ship. Visiting admitted shapes newest
  first, applying the projector's vertex cache, and sorting by farthest
  corner reproduces the order and keys of all 336 entries. One offscreen
  wall face differs by a projected coordinate.
  The normal renderer builds this queue when it rebuilds its terrain
  cache. The interpolated map filters display RGB. Filtering the retained
  viewport's encoded palette colours made some blended pixels decode as
  unrelated colours in Velvet Hammer. Facades move on all 25 sampled
  display transitions at 144 Hz on both city maps, with the largest
  transition under 2.2 times the median in each case. All 23 OpenGL
  sequences in the focused satellite, palette and Bone Machine run pass.
  A Velvet Hammer round trip leaves 18,497 pixels in the top 29 scanlines
  with their previous map index. The first Falcon Trial also leaves
  exposed pixels within the 3D viewport. The replay captures palette index
  98 at (210,173) in the map and then in the cockpit. The RGB map path
  had replaced that pixel with black on returning to the cockpit.
  The port now seeds the cockpit's indexed surface from the previous
  overhead camera when it switches back to a viewport that retains pixels.
  The 70 Hz and 144 Hz Falcon Trial replays match all 18,549 retained
  pixels after the switch. The 70 Hz replay also matches them after Light
  Amplification settles. The selected
  pixel reads RGB (8,12,12) before the palette change and (40,69,20)
  after it settles, matching the original DAC values. The 70 Hz and
  144 Hz cockpit captures match all 307,200 pixels of the completed DOS
  render at tick 812. The trace dumps that image before the next update,
  at tick 826. Using the earlier dump compared the rotating red and green
  object one frame apart and produced an apparent 91-pixel difference.
  The history regression and seven other focused OpenGL sequences pass.
- A subsequent overhead comparison takes default-range, 500 m and
  instruments-hidden captures in both first training lessons, Armor Veil,
  Temper Edge, Iron Piston and Velvet Hammer. The original viewport is
  read at the start of the next update and paired with the port's
  completed render. Remaining errors include the training ramp edges,
  outline placement on live units, Armor Veil terrain near the top edge,
  and fire and smoke in the city maps.
  At tick 1498, DOS submits Iron Piston's fire card from (70,76) to
  (158,141) and its smoke card from (27,0) to (89,55). Turning the
  original vertices to 180° yaw and tilting them 45° from vertical
  reproduces all those corners and the three traced Velvet Hammer quads.
  DOS uses texture column zero on the right and samples inclusive
  fixed-point spans from 0x5b549. In a 500 m capture all 5,326 opaque
  texels sampled outside occluding geometry across five cards match using
  the original animation frames. The port now includes the cards in the
  terrain painter order, which lets foreground buildings cover the flame.
  When paired on the same simulation tick, the 500 m differences drop
  from 6,720 to 99 pixels in Iron Piston and from 6,120 to 184 in Velvet
  Hammer. The three samples of each city gain 15,732 and 13,243 matching
  pixels, respectively. A Temper Edge capture confirms the smaller,
  tilted fire loses its orange palette during Light Amplification and
  regains it when amplification ends.
- In Iron Piston, DOS queues the player's hull at depth 197672 and paints
  the roof at 176000 over it. The port draws unit and object outlines
  from their overhead detail models in the same queue as the terrain.
  This also gives the training complex ramps and outlines their original
  order and uses inclusive DOS spans and lines. At 500 m, Iron Piston
  improves from 99 to 10 differing pixels and Velvet Hammer from 184
  to 14. The first Jade Falcon and Wolf training lessons improve from
  3,548 and 3,574 to 237 and 96, respectively. The Armor Veil default
  range still paints two low, flat terrain faces that DOS rejects.
  All three Wolf Trial captures remain exact. The 22 focused OpenGL
  sequences pass, including city scrolling, target displays and all
  five Bone Machine checks.
- The overhead camera extends its far plane below sea level when the
  adjusted lower altitude bound is negative (0x11a0e). DOS subtracts
  10 m from the loaded bound at 0x11632 before using it for both depth
  clipping and shading. It rejects
  faces with every corner beyond that plane before caching screen
  coordinates (0x3e327). The port now does the same. Armor Veil's two
  low faces disappear at the default range, reducing the paired
  640 × 480 frame from 3,909 differing pixels to 15. At 500 m only
  eight differ. The three paired frames from each city map retain
  their previous results.
- The overhead field-of-view lines intersect the window edges using
  the integer slope calculation at 0x140f0 and 0x14240 and the VFX
  pixel steps at 0x53821. At 640 × 480 in Temper Edge, the native
  segments start at (320, 240) and end at (0, 326) and (384, 480).
  The port draws those inclusive pixel lines in batches. At 500 m,
  Temper Edge improves from 157 to six differing pixels. The three
  paired frames from each of the other five maps keep their
  previous results.
- At native 640 × 480, the overhead view projects north using the
  fixed-point coefficient 67,100,672 and rounds at 0x3de15. At the
  training platform, the native offset of −8,640 cm becomes −4,319
  view units, placing the rear edge on row 349. The old halving
  put it on row 350. Matching the transform reduces the first Wolf
  lesson's 500 m frame from 86 differing pixels to eight. The
  equivalent Jade Falcon capture drops from 226 to 148. Three
  paired Wolf Trial frames still match every pixel.
- At 500 m with instruments hidden, the port's overhead face queue
  previously contained the original 196 Jade Falcon training entries plus 16
  non-drawing hull entries, and the original 206 Wolf entries plus
  26. These extra hulls affect the original quicksort's placement of
  faces with the same depth. Keeping unavailable hulls out of the
  renderer's queue leaves the collision representations intact and
  makes all six paired training frames exact, including the default,
  500 m, and instruments-hidden views for each faction.
- The map's waypoint pass sends the world coordinates through
  0x13130, the same projector used for the terrain. The port now
  projects its waypoints and selected targets on that grid and
  applies the same interpolated scroll as the terrain. At 500 m
  all six sampled maps now match DOS with the instruments visible.
  In Armor Veil, the first differing waypoint pixel was three rows
  too low. The map now draws waypoints when the instruments are
  hidden, restoring the five-pixel cross in each of Armor Veil,
  Temper Edge, Iron Piston, and Velvet Hammer. Visible and hidden
  maps share marker selection and clipping. The widescreen replay
  retains the two-pixel inset on both edges after toggling the HUD.
- In the XGA Armor Veil turning replay, the unselected waypoint remains
  visible with its centre on row 767 at tick 2800. At tick 2814 the
  centre reaches row 768, and the DOS projector rejects it (0x132c4).
  Testing the centre against the drawable bounds removes the stray
  pixel while keeping the selected off-map waypoint inset.
- Armor Veil's default view has two outline faces with consecutive
  corners that project to the same pixel. DOS 0x59180 walks the
  polygon's edge chains through those corners and fills four black
  pixels on the bottom spans. The port now uses the edge walk for
  those fills. All three Armor Veil views match. Across the 18
  focused pairs, 15 match in full. The remaining three differ by
  12 pixels combined.
- The expanded overhead audit captures three stationary SVGA
  frames from each of 49 scenarios. Five short arena openings end
  before the standard capture ticks and use earlier samples. In
  the 44 standard openings, 70 of 132 frames match pixel for pixel,
  including all 36 Cadet Training frames. The five earlier arenas
  still differ in all 15 samples.
- At 500 m in Silent Thunder, mountain polygons cross the map's
  161 cm near plane. DOS rejects polygons fully behind the plane
  and intersects crossing edges in fixed-point camera space
  (0x3e31d and 0x3de4e). The port now clips terrain, outlines and
  effect cards before calculating their sort keys or drawing
  their pixels. The 500 m captures improve from 7,972 and 8,073
  differing pixels to nine each. The other 130 frames from the
  44 standard openings keep their previous results. In the
  144 Hz moving replay, the clipped slope scrolls over all 23
  sampled display transitions across six simulation updates.
- Scorching Sand's largest map difference traces to an 80° mesa.
  A source vertex lands at (−66, 328) in DOS and (−65, 328) with the
  port's former floating-point placement. The one-pixel shift
  changes which shade starts the clipped scanlines. The overhead
  view now uses DOS fixed-point placement for statically rotated
  scenery and performs the front-face test before rounding the
  vertices. Rounding first culls Velvet Hammer's S_1SPIKD face at
  (144, 132) and changes the order of tied faces on V_BCNVYA and
  V_BCOP elsewhere in the frame. Keeping the spike in the queue
  preserves all four pixels. The default map improves from 668
  differing pixels to 205 in BROWSCN1 and from 671 to 208 in
  BRO2SCN1. The other 145 samples keep their previous results.
- The default Bone Machine map queues 1,009 faces in DOS. With the
  adjusted far plane at 1,010 m, the port now matches their projected
  corners, depth keys, and insertion order exactly. The earlier
  1,000 m plane rejected five hull faces and five terrain faces
  below sea level, changing the draw order of overlapping mountain
  and firebase faces. At all three tested zoom and instrument
  settings, the opening map now matches DOS pixel for pixel.
- The port now preserves bit 30 of the native depth key (0x3e501)
  for the map's authored background faces and removes the 3D
  renderer's artificial ground lift. At the early CIN2SCN1 arena
  opening, the 148 hex-floor faces then enter the same queue as
  DOS at their authored height of zero. The default and hidden
  frames match exactly, as do all three standard CINDSCN1 frames.
  All 326 faces in the early capture match in projected corners,
  sort key and insertion order.
- DOS starts drawing weapon names only after each slot's deadline
  (0x2fc4a, table 0x32474). The port was using the Windows timing
  table in DOS mode. The Mad Dog's right LRM 20 now appears after
  tick 758, matching the 770 render in the paired 14-tick replay.
  Four early 500 m samples now match the original LRM 20 label.
  Of 132 standard captures, 120 match pixel for pixel. Eleven of
  the 15 early frames also match at this stage.
- DOS queues the two unnamed building models in Velvet Hammer
  along with the patrol car's class-zero path root. The unnamed
  structures contribute 13 faces. The path root contributes one
  point at its animated position, which changes the order of
  equal-depth faces even though the point has no filled area.
  The port now submits all 720 faces in DOS order and matches
  their corners and depth keys exactly. Velvet Hammer, Silent
  Thunder and Temper Edge (YELLSCN1) now match in all tested map
  settings. Of the 147 paired captures, 136 now match pixel for
  pixel, with 222 differing pixels across the standard frames
  and 934 across the early arena frames.
- The Velvet Hammer arena's dome has OBJ parent -2, so its native
  shape has no owning tree at offset 24. The sky setup at 0x103df
  leaves it in the regular world queue. The campaign dome has an
  owning tree and is detached. Reusing the cockpit renderer's
  sky-root selection retains the arena dome's 17 faces in the
  default map and makes all three early arena captures exact.
- The Scorching Sand mesa TLBMESAK enters the DOS map queue even
  though its authored origin lies 82,276 cm north of the camera.
  Its transformed sphere centre and 45,225 cm radius pass the
  map bounds test. The old preliminary origin test rejected all
  61 of its faces, changing the tie order of other terrain. The
  ranked DOS queue now uses the model sphere directly. That makes
  the remaining Scorching Sand campaign and arena frames exact.
  All 15 early views and 126 of 132 standard views now match
  pixel for pixel. The six standard differences total 17 pixels.
- The native VFX dispatcher (0x3ccf0) draws a queued one-vertex
  light using the low byte of its current material, without
  polygon shading. It uses that same byte for line primitives.
  Rendering these primitives removes the remaining vehicle-light
  differences in Bronze Anvil, Teal and Umber Wall. All 15 early
  frames and 131 of 132 standard frames now match. The two
  remaining pixels are black point faces at two star deployment
  positions in the Hazen Arena trial (JILLSCN1).
- In Hazen Arena the five reserve Warhawks' DUMMY roots remain in the
  native queue after the scenery, even though their inactive hulls
  are omitted. Two roots pass the bounds test in the widest view.
  Submitting the posed roots reproduces the DOS pixels at (590, 67)
  and (51, 71). All 147 paired 640 × 480 opening captures now match
  pixel for pixel.
  The later Trial comparison reproduces all 614,400 RGB pixels of the
  archived JENNSCN1 and AMY_SCN1 openings on both OpenGL and Vulkan.
- The fixed VGA and XGA modes now project and rasterize the map at
  the selected resolution before presenting it. DOS calculates
  centimetres per pixel from the viewport width and the north
  coefficient from its aspect (0x12c20). Its near plane and detail
  scale come from the focal width and display detail (0x3f14a,
  0x3f1c1). Both the scenery mesh and the actor hull use that camera
  scale. At VGA, the zoomed Velvet Hammer map uses the 29-face V_BCOP
  mesh, and Cadet Training uses the coarse entrances and windows.
  All 33 additional paired opening frames at VGA and XGA match pixel
  for pixel. The set covers Hazen Arena, Iron Piston, Velvet Hammer,
  Falcon Cadet Training, Bone Machine, Armor Veil and Silent Thunder.
  All six low-detail captures from Falcon Cadet Training (VGA) and
  Velvet Hammer (SVGA) match as well.
- The overhead view queues live BTHG projectile models with scenery.
  The DOS capture of Golden Spade at tick 2310 shows three laser
  outlines in palette index 0x02. The displayed SVGA frame now
  matches DOS pixel for pixel. In Aquiline Fire the same change
  recovers the projectile outlines, leaving a few unit outline
  pixels in the paired late frames.
- The same overhead queue now submits tumbling XPLO chunks with
  their current rotation. DOS passes their authored flat material
  0x1cb0 unchanged to the span rasterizer. The late Golden Spade
  capture recovers all 17 missing debris pixels at palette index
  0xb0.
- The native-size HUD font samples the atlas with nearest filtering.
  Adreno hardware previously blended glyph edges into the adjacent
  map palette colours. The new filter recovers the exact text and
  startup palette samples in the hardware replays. The native damage
  outline also uses nearest filtering. The two affected outline
  pixels now match at 640 × 480 and 1024 × 768 on Adreno.
- In all 15 paired captures from the five short arena openings, the
  port previously drew a Bearing line under the mission objective
  message. DOS 0x11ad5 skips both map readouts until the powered
  cockpit selects the map layout. In Scorching Sand the renderer
  switches to the map at tick 658, and the readouts appear at tick
  1288 without leaving the map. The original keeps them visible
  after a subsequent shutdown and omits them when the unpowered
  pilot closes and reopens the map. The port now matches this rule
  and retains the readout state in the indexed map used for the
  return to the cockpit. The 15 early captures lose
  2,208 differing pixels combined. The hidden-instruments capture
  in BRO2SCN1 now matches exactly. The 132 standard captures keep
  their previous results.
- The DOS planet loader keeps the PLNT altitude pair whenever either entry is set
  (0x4e6ca). Cadet Training supplies 0 and 40,000 cm. The overhead shade routine
  divides by the signed span before it clamps the palette ramp (0x12790). At 500 m
  the recorded Jade Falcon training platform's face is 4,500 cm high. DOS uses
  palette index 0xce there, with a shifted base of 39,000 cm and a span of −39,000 cm.
  The port now uses that authored range. The paired viewport capture matches 98.82%
  of pixels with instruments hidden, up from 95.73%. The matching Wolf lesson capture
  also reaches 98.82%. At the default map range, paired captures improve to 98.61%
  in configured Colby Instant Action, 98.26% in Puce and 99.61% in Temper Edge.
- DOS palette fades refresh only HUD sprites that are actually drawn, and unchanged palette data skips the world
  texture-table upload. The palette and vision sequences passed. The performance comparison used software OpenGL.
- DOS starts its time-of-day checks after the first two updates (0x14f80). At Umber Wall's
  recorded 14-tick cadence, the first check runs at tick 196 and the next starts the
  195-frame dawn fade at tick 2016. Fade length comes from the trigger frame's tick count
  (0x3e7d0). Each simulation update adds one step of the signed VGA palette delta (0x63b50).
  Light Amplification begins before that update's palette step. Turning it off rechecks
  the current time of day and starts the return fade on the following update.
  The port matches all 768 palette components in 59 recorded dawn updates and all 26
  updates from turning Light Amplification on and off. The VGA trace confirms the dawn
  palette change at tick 2478. The DOSBox screenshot taken at that boundary still shows
  the previous palette.
- DOS mission startup loads PALG slot 16 before fading to the first time-of-day palette
  over 364 ticks at the trigger frame's cadence. In the paired Umber Wall replay, the port
  matches all 768 components of each of the 26 VGA palette writes from ticks 210 to 560.
  The DOSBox screenshots at ticks 420 and 490 still show the preceding palette, while
  the VGA trace records the new values. The cockpit replay also checks ground colors
  from the black frame at tick 196 through the full palette at tick 560.
- The DOS death and hit flashes use PALG slot 17 and leave the gray ramp intact.
  Mode 1 starts its outward fade before the first palette update and passes the
  outward step count as the return duration in ticks (0x3e7d0 and 0x3e7a3).
  The step count for the return is computed at the update that reaches full red.
  In Pyre Light (YELLSCN1), both versions match all 768 VGA palette components in all 14
  death flash updates at a steady 14 ticks per update. They also match all 15 writes
  when the cadence changes from 14 to 6 ticks during the outward fade, which extends
  the return from one update to two.
- OpenGL used bilinear resizing to upload DOS effect textures on power-of-two
  surfaces. That produced 5,308 pixels outside the DOS palette at peak red in
  Pyre Light. The OpenGL renderer keeps the source texels in a padded surface
  and adjusts the texture coordinates. The peak-red frame uses only DOS palette
  colors on both OpenGL and Vulkan.
- DOS mission exit holds the final viewport and fades the palette entries it uses
  over 90 retraces (0x289be and 0x58e0d). The largest component difference determines
  the number of palette writes. In the Pyre Light ejection replay, the port and
  DOS use the same seven entries and match all 364 entry updates across 52 writes.
  The ground and green radio text fade while the gray message bar holds its color.
  In the first Falcon Trial (CINDSCN1), the original executable sets career status 4 in
  the hostile-atmosphere death handler at 0x253b7 and chooses the red palette at 0x28980.
  The DOS comparison uses a controlled cook-off with a Timber Wolf loadout, auto-eject
  enabled with Ctrl+E, and a first ammo bin absent from the slot lists. The port replay
  uses an ammo critical to trigger the same result. Both write mission status 3 and career
  status 4, and the 66 palette entries present in both viewports match at all 63 fade
  updates on OpenGL 1.2 and Vulkan. The scenes still differ in which entries are visible.
  A separate replay uses Ctrl+Alt+E on the unmodified Falcon Trial. Manual ejection
  in the hostile atmosphere leaves the player in the ordinary death state. DOS and
  the port use the black exit palette and write mission status 3 with career status 0.
- DOS checks the exit flag after the last scenery update (0x15de4). With that
  ordering, the Pyre Light cockpit abort shows the DropShip light at index 0x2d
  and uses 52 palette steps, matching DOS. The palette probe uses one sample
  per pixel because an MSAA resolve can mix markers into a spurious index.
  The viewport mask includes all 52 native entries on both Vulkan and OpenGL
  1.2. All 2,704 palette entry updates match on each backend.
  With the rear camera inset running, DOS keeps the cockpit strut's alternating
  indices 0x4d and 0x4c through 53 palette updates. The port restores the
  main actor layer after the inset replaces it, so the strut and exterior
  objects remain drawn in the main viewport while both views fade.
- OpenGL 1.2 now clips cockpit struts at the same 32 cm plane used to sort
  them. It clips their original 16.16 colours before applying the polygon
  shade level, then draws the original inclusive spans. It measures lighting
  from the polygon's first corner and uses the DOS reduced-precision square
  root (0x3e086). With native vertex and normal data, that calculation matches
  all 165 sampled lighting scores. In the 640 × 480 Pyre Light cockpit-abort
  replay, the matches for native pixels in the cockpit's 0x40–0x4f ramp rose
  from 20,814 to 32,362 of 32,533. The missing 0x4d shade appears at 732 of its
  737 original pixels.
- The exact Vulkan renderer uses the same clip plane, colour order and lighting
  calculation. The vertex stage bounds the spans after clipping to the viewport
  and passes common cockpit faces' projected corners to the fragment stage.
  The Pyre Light cockpit ramp matches rose from 27,802 to 32,362 of 32,533.
  The remaining differences are at strut edges. Given the native projected
  polygons, the span walk produces the same pixel endpoints on all 2,152
  traced rows and the same fixed-point edge values on 2,151.
- In the 320 × 200 Pyre Light capture, rendering directly at the VGA raster
  restores its cockpit dither. DOS records focal multipliers 0xa00000 and
  0x855520 after mode scaling. With those projection proportions, the Vulkan
  replay matches 6,887 of 6,946 cockpit ramp pixels, up from 4,533 with the
  640 × 480 picture sampled down. DOS culls back-facing unlit polygons at
  0x3e1de. Applying the same check to the DropShip exhaust removes its stray
  0x12 pixels and restores the 52-step exit fade. The DropShip's running light
  is a single-vertex polygon. DOS writes one pixel at 0x53738, and both port
  backends now put its 0x2d palette entry at (149, 68) in the VGA capture.
  All 52 palette entries and all 2,704 fade updates match at 320 × 200 on
  OpenGL 1.2 and Vulkan. The main view at the original raster sizes clips
  terrain at the DOS plane (0x3f140, half the horizontal focal length plus one
  cm). At 640 × 480, with the sky corrected, this raises OpenGL 1.2's indexed
  frame matches from 244,847 to 294,916 out of 307,200, and Vulkan's from
  291,346 to 294,937. The daytime palette gives the two terrain dither indices
  0xd0 and 0xd1 the same visible colour.
- DOS passes the entire sky band as a quadrilateral to 0x59e77 with a dither
  amount of 0x8000 (0x3cc8b). In Pyre Light, the DOS camera puts the band at
  rows 0–100 in VGA and 40–240 in SVGA. The port uses its integer row, the
  truncated 16.16 shade step and the original checker phase. The horizon
  calculation matches seven original camera samples during the cockpit's
  opening tilt. The rule reproduces all 128,000 background pixels in two
  captures from that tilt, including a band that starts above the viewport.
  Both renderers match all 15,946 shared sky pixels in VGA and all 78,861 in SVGA. VGA matches
  60,648 of 64,000 pixels in the full OpenGL frame and 60,646 on Vulkan. The
  smooth shading option still interpolates the palette colours.
- A remaining Pyre Light VGA texture difference is at (174, 10). DOS draws material
  0x5b1e from a four-vertex span and reads texel 0xc7 at U = 139. The port's triangle
  fan samples texel 0xc9 near U = 148. Both use shade level 11. The original shade maps
  those two texels to 0xc5 and 0xc7 respectively.
- The native texture trace for that face matches all four reciprocal depths, both
  viewport clipping intersections at 0x7496c, 21 row spans and 72 texture blocks.
  The perspective mapper at 0x65c30 walks the clipped polygon's edges in fixed
  point and includes both span endpoints. It corrects perspective in 16-pixel
  blocks, adds half a texel before sampling and carries the rounded UV step into
  the next block. The last partial block uses the right edge's UV and the number
  of pixels left. The traced pixel samples (139, 39).
  An OpenGL prototype for textured quads raises pixel matches to 62,128 of
  64,000 in VGA and 300,486 of 307,200 in SVGA. Both modes match all 2,704 fade
  updates. Its hull exposed an existing running light placement error in SVGA.
  The DropShip's DUMMY point is at the model origin in both archives. The port
  applied the road clearance lift to that point, moving it 8 cm and projecting
  it to (297, 163). The lift now applies to surface vertices. OpenGL and Vulkan
  put the light at the original (297, 164) in SVGA and (149, 68) in VGA.
  Extending the prototype to textured triangles and larger faces raises the
  matching counts to 62,664 in VGA and 302,357 in SVGA, with all fade updates
  still matching.
  A Vulkan prototype gives 62,652 and 302,399 matching pixels in the same
  captures and preserves all 2,704 fade updates at each resolution. A full
  16-pixel block preserves the low four bits of its initial UV. Computing
  a block's start from that invariant reproduces all 72 starts in the native
  trace without walking the preceding blocks.
  With the later lighting and radar fixes, the prototypes match over 99.5%
  of the paired Pyre Light SVGA frame on both backends. At 1024 × 768 in
  Rust Heart, they restore 856 OpenGL and 844 Vulkan matches. In Umber Wall,
  the OpenGL prototype fixes 5,928 pixels and regresses 1,362. The Vulkan
  version fixes 5,842 and regresses 1,464. It also roughly doubles Umber
  Wall's runtime in the 640 × 480 lavapipe benchmark.
  Two Umber Wall terrain faces trace through the type-7 affine mapper at
  0x5b549. It adds half a texel to each edge accumulator and divides the
  horizontal UV step by the distance between inclusive span endpoints.
  It clips the resulting span to the viewport. An isolated OpenGL prototype
  for that path restores 4,045 matches and regresses 843 compared with the
  production frame. The largest changed patch includes a face of TLBMNTNG.
  The native face uses vertex indices 34, 11 and 9 from the 54-face
  `tl2mntng_25000` detail model. The port draws the 122-face
  `tl1mntng_1` model, which splits that part of the slope across two faces.
  Extending the existing detail selector to terrain for rendering selects
  the original model in the paired scene. The prototype retains the
  existing terrain collision mesh and restores 4,592 pixel matches while
  regressing 2,002 with the current texture interpolation.
  Combining terrain detail and affine spans in OpenGL restores 9,502
  pixels and regresses 1,284 in Umber Wall. The paired Rust Heart frame
  is unchanged by those two prototype changes.
  The port now selects the terrain render mesh with the existing DOS detail
  thresholds and samples type-7 materials with screen-linear coordinates
  and the original half-texel bias. Umber Wall uses the 54-face mountain at
  320 × 200 and 640 × 480 and the 122-face model at 1024 × 768. The production
  changes add 1,385, 7,660, and 12,170 matching pixels in the OpenGL captures
  at those sizes, and 1,383, 7,662, and 12,170 on Vulkan. Both backends
  preserve the Rust Heart capture and all 2,704 sampled Pyre Light fade
  updates at each of its two sizes. Terrain movement and projectile traces
  continue to use the full mesh.
  A Vulkan prototype computes each affine triangle's edge slopes at its
  vertices and applies the fixed-point texture step inside its hardware
  coverage. It adds another 164, 359, and 459 matches at the three Umber
  Wall sizes. Two 640 × 480 lavapipe runs took 8.27–8.34 seconds, compared
  with 8.07–8.18 seconds for the production draw. Expanding the triangle to
  cover the complete DOS span raised the same runtime to 12.36–13.50
  seconds. The coverage and texel changes remain under comparison.
  Applying the same coverage rule to the perspective prototype adds 6,496
  matches in the 640 × 480 Pyre Light frame and 7,198 in the 1024 × 768
  Umber Wall frame. It retains all 2,704 Pyre Light fade updates in both
  resolutions. The same shaders compile to SPIR-V and DXIL and generate
  Metal source.
  The production renderers now use those perspective steps at the three
  original raster sizes. OpenGL builds one-pixel spans with precomputed
  edge slopes. Vulkan retains its triangle depth and coverage and applies
  the steps inside the DOS span. Relative to the previous affine-only
  build, the paired Pyre Light captures gain 2,057 VGA and 7,494 SVGA
  matches on OpenGL, and 1,570 VGA and 6,496 SVGA on Vulkan. All 2,704
  palette updates still agree at each size. The VGA replay checks the
  six-pixel texture block on the DropShip hull.
  The type-6 dispatch uses mode 0x491 and the affine routine at 0x67342.
  It sends unweighted UV through the viewport clipper and divides the
  row's UV difference by the inclusive width before adding the half-texel
  bias. A Pyre Light polygon forced through that path reproduced the
  native left endpoint, UV and deltas on all 18 rows spanning 296 pixels.
  Both production renderers use the type-6 span rules at the DOS presets.
  In the 640 × 480 OpenGL replay benchmark, the production spans took
  6.58–6.61 seconds on Pyre Light and 4.27–4.29 on Umber Wall. The previous
  draw took 6.40–6.50 and 4.07 seconds respectively on the same software
  renderer. For type 7, DOS calculates the texture step across the full
  span before clipping it to the viewport. The Umber Wall trace at
  0x5ba22 verifies the clipped start and UV steps on all 169 recorded
  nonzero-width spans from two mountain faces. OpenGL now carries
  unweighted UV through both affine paths, including near-plane clipping.
  Both backends apply the type-7 step at the DOS presets. The Umber Wall
  captures gain another 314, 586, and 1,200 matches on OpenGL and 164, 359,
  and 459 on Vulkan at 320 × 200, 640 × 480, and 1024 × 768 respectively.
  Rust Heart's paired 1024 × 768 frame and all 2,704 sampled Pyre Light
  fade updates at each size are unchanged on both backends. The mountain
  replay checks a seven-pixel scanline segment around a corrected texel
  boundary. In a 640 × 480 Umber Wall replay, the type-7 step raised
  total wall time from 4.27–4.47 to 4.86–4.92 seconds on llvmpipe and
  from 8.50–8.74 to 9.14–9.16 seconds on lavapipe.
- The perspective mapper divides the active camera's zoom times half-width,
  shifted left by 16 bits, by camera depth (0x3bdd7, camera field +0x94).
  At 1× zoom the old fixed numerator matched only the 320 × 200 camera.
  A native 4× zoom capture matches the calculation at all 424 sampled corners.
  The corrected numerator adds 38 and 237 exact Umber Wall pixels on
  OpenGL at 640 × 480 and 1024 × 768, and 37 and 238 on Vulkan. The VGA
  frame is unchanged on both backends. At 4× zoom the SVGA frame gains
  550 matches on OpenGL and 543 on Vulkan. The Umber Wall sequence checks
  one hull sample at each zoom level.
- DOS orders ordinary world faces by their farthest camera-space corner
  (0x3e4d8 and 0x3d040). All 644 recorded polygon keys in Umber Wall,
  Pyre Light and Rust Heart match this rule, including the far-priority
  bit on Rust Heart's sky objects. The port uses one depth per face for
  the DOS rasterization path while retaining geometric depth at the
  near clipping plane. The sky and cockpit retain their separate passes.
  At Umber Wall pixel (151, 139), the hull faces have sort keys 33,982
  and 28,903. Both backends now draw index 0xc2 over 0xc4, matching DOS.
  The change restores a net 593 and 312 indexed pixels on OpenGL and
  Vulkan at 640 × 480, and 1,290 and 744 at 1024 × 768. All eleven sampled
  frames improve on both backends. The Umber Wall sequence verifies the
  overlapping hull faces along with the crest and zoom samples.
- The BWD OBJ draw flags can choose the mean or nearest corner depth
  (0x4e1a2, 0x3e46c and 0x3e4a6). All 2,370 keys traced across ten more
  missions match their authored mode, including 98 mean and 37 nearest
  keys. The port uses those flags for world faces. Aquiline Fire gains
  91 exact OpenGL pixels and 84 Vulkan pixels at 640 × 480. The other
  nine sampled frames are unchanged. Faces with a recessed insignia
  that the port already lifts off its hull use the nearest corner for
  depth. Both of the Hermione's insignia remain visible in the close-up
  sequence on OpenGL and Vulkan.
- DOS computes the projected clip flags from the world rasterizer's row
  origin (0x3e022). The HUD marker origin is one row higher. In
  WHITSCN1, two faces reach row 0 and enter the native sort even though the
  rest of each face is above the screen. Including both restores the
  59-entry queue and its Gouraud order. The Vulkan sweep gains 21
  matching indices in WHITSCN1, with no losses across the 49 SVGA
  openings.
- The DOS scenery detail rule also applies to path-carried models. At the
  SVGA opening of Umber Wall, the Hovertrain uses the middle representation,
  whose side panel reaches (346, 250) and draws index 0x90. The port now
  selects each carriage using its posed centre, the camera depth and the
  authored WTB thresholds. At 320 × 200, 640 × 480 and 1024 × 768, the
  matching pixel counts gain 35, 40 and 49 on OpenGL and 34, 43 and 49
  on Vulkan. The SVGA opening test checks the carriage panel.
- The road-clearance lift raised two corners of a carried Umber Wall ramp
  by 8 cm. At (278, 208), DOS lights the V_BARMC triangle with a cosine
  of −33 and shade level 5, while the lift produced −47 and level 4 in the
  port. The DOS renderer now uses the unlifted vertices for projection,
  face normals and bounds. The SVGA replay checks the restored shade at
  (256, 227). At VGA, SVGA and XGA respectively, the three Umber Wall
  captures gain a net 2, 16 and 34 indexed matches on OpenGL and −1, 1 and
  29 on Vulkan. Two previously matching OpenGL pixels at VGA, one at XGA
  and one Vulkan pixel at VGA differ after the correction.
- A first Wolf Trial wall crosses the viewport with projected rows −3,563
  through 1,774. DOS draws its visible Gouraud spans, including index
  0x61 at (615, 86). OpenGL now walks the viewport rows and clips the
  horizontal runs without rejecting the face by its projected size.
  This restores 10,919 indexed pixels at 640 × 480 and 150,088 at
  1024 × 768 with no lost matches. The VGA frame is unchanged.
- Flat-lit faces use the same reduced-precision lighting routine as
  textured and Gouraud faces (0x3e086). Plum Wine's flat face at (466, 258)
  now draws DOS index 0xd6. The 640 × 480 captures gain a net 2,519
  OpenGL matches and 2,273 Vulkan matches there. Two pixels per backend
  that matched by the previous calculation now differ from the reference.
  The first Falcon Cadet Training capture gains 34 matches on each backend.
  Plum Wine also gains 535 OpenGL and 472 Vulkan matches at 320 × 200, and
  a net 6,615 and 5,920 at 1024 × 768.
- The Hazen Arena facing in the first Falcon Trial starts with four
  corners and has six after viewport clipping. Vulkan now keeps all six
  for the exact perspective mapper, which restores 575 VGA, 5,942 SVGA
  and 7,568 XGA pixels without losing an existing match. The opening
  surface replay checks the Wolf Trial wall, Plum Wine's flat shade and
  the Hazen Arena texels.
- In Blade Splint, both raster paths select shade level 3 for the flame
  card at (217, 232). Resizing its 96 × 84 texture to 128 × 128 changed the
  indexed texels on OpenGL. Drivers that support the original texture
  dimensions now upload them directly. On OpenGL 1.2 the exact scanline
  mapper uses a padded backing and splits spans at the authored repeat
  boundary. Both paths recover 3,604 SVGA pixels with no losses in the
  paired frame. The opening surface replay checks two of the flame texels.
  Mesa forced to OpenGL 1.2 uploads the flame as a 128 × 128 padded
  texture. A separate graphics readback matches 6,912 synthetic texel
  samples per path, including repeats in both directions.
- The DOS flat fill at 0x59180 includes both ends of each scanline. An
  OpenGL probe using those inclusive spans restores 455 pixels in Blade
  Splint and 509 in Hazen Arena. In the latter it also loses 52 matches:
  two faces at (89, 331) share sort key 15,324, and DOS paints 0xc2 over
  0xc1. The probe leaves 0xc1 visible. Using the clipped polygon's farthest
  depth instead of interpolated depth restores that pixel and 38 others.
  It also loses 13 previously correct pixels on the opposite seam, where
  DOS paints 0xc1 over 0xc2, including (492, 306) and (632, 360).
  At depth 15,324 DOS draws the left wall, ceiling, floor and right wall
  in that order, from source faces 0x42b110, 0x42b0ec, 0x42b0a4 and
  0x42b0c8. Replaying the existing 0x3cea0 sort on the complete native
  input queues reproduces all 2,102 output entries, including 1,338
  entries with shared keys across ten SVGA mission captures. Feeding
  those four recorded face ranks into the OpenGL probe restores 538
  Hazen Arena pixels without losing a match against the baseline.
- The native world pass at 0x3cf30 walks the object list newest first
  and queues each object's polygons in mesh order. Outlined polygons
  enter this same queue, even though the port draws their edges
  separately. The four Hazen Arena hex grids account for 148 entries
  with the far-priority bit set. The native representation change for
  the Hellbringer at tick 168 puts its meshes ahead of the unchanged
  Timber Wolves (0x37190 and 0x373a4). The port already retains that
  insertion order for collision when it replaces representations.
  A probe builds the face queue from the live world, then sorts the
  clipped keys and uses the resulting order for equal-depth flat fills.
  The Hazen Arena probe has the original 336 entries and reproduces all
  four overlapping face ranks without recorded face IDs. At 320 × 200,
  640 × 480 and 1024 × 768, OpenGL gains 314, 538 and 1,361 exact
  pixels there. Vulkan gains 312, 536 and 1,355, with zero lost matches
  on either backend in those three captures. Applying the same ordering
  to unclipped flat faces fixes the Cadet Training overlap at (346, 239),
  where both faces have key 18,344. At Wolf Trial pixel (480, 236), a
  distant flat triangle projects all three vertices onto row 236. DOS
  queues it but returns without drawing (0x592b5), leaving the Gouraud
  wall's index 0x61. Both the flat and Gouraud rasterizers now skip these
  zero-height faces (0x592b5 and 0x59f99).
  At the three native resolutions, OpenGL and Vulkan now use the
  original inclusive spans for flat world faces and the live face queue
  to break shared depth keys. In the twelve paired captures, OpenGL
  gains 4,841 exact pixels without losing a match. Vulkan gains 4,819
  exact pixels with zero lost matches after correcting thin Gouraud faces.
  With Mesa software rendering on Hazen Arena, the Vulkan path measures
  a median 70.7 FPS at 640 × 480 with an explicit GPU wait, down from 74 FPS.
  Both versions run at 4.45 FPS at 3840 × 2160 on that setup. OpenGL
  runs at 94 FPS at 1024 × 768 without the explicit wait, down from
  110 FPS. A hardware GPU was unavailable for this comparison.
  A separate probe sharing the ranked depths across all three materials
  gains 28 more exact pixels in the first Wolf Trial over the flat-only
  order, but loses 70 matches overall in Plum Wine. Even with strictly
  monotonic depth slots there, the probe covers (546, 245) with 0xd4
  while the DOS ground remains visible at that pixel. Coverage and
  queue membership still need correction for the mixed-material path.
- The Plum Wine overlap at (546,245) was traced to the terrain tile
  T_1GPLBC. DOS excludes that tile in the object sphere test at 0x3f500
  before its faces reach the sort. Removing it from the mixed-material
  queue restores the ground at the sample. Applying this rejection to
  the shipped flat-face queue alone leaves all twelve captured RGB
  viewports byte-identical on both OpenGL and Vulkan.
- At Cadet Training's 640 × 480 opening view on tick 812, DOS sorts 370
  faces, including 37 authored scrub sprite triangles. Recording the
  sprite triangles and accounting for two collinear Mad Dog head faces
  identifies all 370 port counterparts, with seventeen terrain faces
  differing by up to three units in their projected camera coordinates.
  The insertion order still differs. The native scrub tiles are in
  forward order between two Mad Dog representations and the navpoint
  models follow the terrain. With the whole captured order applied
  before the port's depth sort, OpenGL matches 306,584 of 307,200 pixels,
  gaining 195 matches and losing one against the released flat-face
  queue. In particular, faces 0x48e980 and 0x48e95c share depth 552,068.
  DOS draws them in that order, which leaves palette index 0xd0 at
  (270,205). The port's reconstructed mixed-material queue reverses
  them and leaves 0xd2. The captured-order run supplies the DOS order
  only for diagnosis. The renderer still needs to recreate the live
  ordering when the scene changes.
- The native world list and insertion hooks confirm that a path task or
  camera-facing pose does not move the underlying scenery object to the
  head of the world list. The Cadet Training navpoints stay behind the
  terrain and Plum Wine's DropShip and flame keep their authored positions
  in the list. Hazen Arena's rail targets enter later than their scene
  record position because objects inside terrain blocks are created after
  the scene loads. The flat-face queue now uses that loader order across
  render layers. This restores DOS index 0x0a at (330,233) in Scorching
  Sand on OpenGL. The other eleven OpenGL captures and all twelve Vulkan
  captures keep their existing palette indices.
- The render list is separate from the collision list. A scrub attach
  (0x1fa90) walks the children in reverse record order and inserts each at
  the head, so the renderer sees the children in forward order followed
  by their root. Source logs in Cadet Training show the far Mad Dog's
  representation 2 entering at tick 0, the scrub reattaching after it,
  and the other Mad Dog changing to representation 0 at tick 168 and
  entering ahead of the scrub. The same allocation persists through the
  tick-812 capture. The native LOD pass at 0x37580 uses eye (0,0,0) and
  scale 2.0 at tick 0 in Cadet Training, Scorching Sand and the first
  Falcon Trial. It uses the posed cockpit eye at tick 168. Replaying the
  captured eye and unit positions through the port's LOD selector
  matches all 60 choices across the three missions. Mission load now
  runs the origin pass before the first aim update. This stops the
  training mission from creating the far enemy at full detail and
  reinserting its model after the close enemy. Thirteen gameplay and
  rendering sequences passed on each backend. The first 17 seconds of
  all 49 stationary replay openings match all 6,579 random draws at
  both 320 × 200 and 640 × 480. In the flat-face queue the LOD correction
  gains four OpenGL matches in Falcon Trial captures and two Vulkan
  matches, and loses three OpenGL matches in Cadet Training.
- A live OpenGL mixed-material probe uses the scene loader order, the
  initial unit representations and the scrub subtree insertion order.
  It recreates all 370 entries in the first Falcon training mission
  in the original order from live scene data, including both collinear
  faces, and matches the frame rendered with the recorded list. In six
  640 × 480 captures it gains 472 exact pixels and loses nine against
  v2.42. Across the twelve VGA, SVGA and XGA captures it gains 883 and
  loses 144. The VGA Plum Wine loss is clustered along the DropShip's
  diagonal, and the larger XGA Falcon Trial cluster swaps palette
  ramps 0x6x and 0x7x. The mixed-material path still needs those
  overlaps resolved and verification with moving cameras, terrain
  texture settings and Vulkan.
- The port initially selected scenery detail only for collision meshes
  and terrain. DOS runs the same visual detail selection for static
  objects with other collision shapes. Scorching Sand's S_BCHRC
  buildings and Plum Wine's S_BURBNR now submit their lower-detail
  faces at the original distances while keeping their collision
  shapes. This gains 452 exact pixels on OpenGL and 451 on Vulkan
  across twelve paired captures, with no lost matches. The live
  OpenGL mixed-material probe's VGA Plum Wine queue now has 172
  entries, matching DOS. The lower-detail model removes five
  extra entries, restoring the order of the two DropShip faces at
  key 39,041 and the palette index 0xc1 along their shared diagonal.
- DOS scales the load-time origin pass by the selected resolution.
  Its initial scale is 1.0 in VGA, 2.0 in SVGA and about 3.2 in XGA
  at full detail. A second selection using the port's fallback camera
  could replace models before the first posed frame and change the
  order of equal-depth polygons. The port now uses the selected detail
  scale at load and keeps those representations until the posed
  camera arrives. The captured VGA and XGA inputs match all 90
  original representation selections. In the OpenGL mixed-material
  probe, the two changes recover nine more Scorching Sand pixels in
  VGA and 186 Falcon Trial pixels in XGA, with no lost matches against
  the scenery-detail probe. The mixed probe initially gained 1,486
  exact pixels and lost 32 against v2.42. Its older OpenGL rasterizer
  lacked the zero-height palette span rejection already present in
  the port. Restoring that check recovers 33 exact pixels without
  losing a match. Across the twelve captures, the mixed probe gains
  1,487 exact pixels against v2.42 with no lost matches. The queue
  still needs verification with moving cameras, texture changes and Vulkan.
- In the Vulkan probe using the current geometry, ranking the
  existing queue gains 716 exact pixels and loses 208 across twelve
  captures. Replaying the DOS live placement of scrub and actor
  models, recording authored billboard triangles in the sort, and
  culling by object sphere gains 889 and loses 35 against the same
  baseline. The losses are all on one row of the Falcon Trial XGA
  capture: (332,388) through (366,388) change from index 0x63 to
  0x61. DOS writes 0x63 in the Gouraud span from material 0x4069.
  That triangle projects to (245,389), (370,388) and (240,376)
  and sorts at key 389,460 with other terrain faces. Four additional
  SVGA captures switching off OBJECT or
  TERRAIN textures on Plum Wine and Falcon Trial gain 410 exact
  pixels with no losses. A native trace at 14-tick intervals found
  that the cockpit retains 11/18 of the remaining yaw error per
  sample during the key hold and after release. In the Plum Wine
  replay, its heading is 165.31 degrees at the capture, while the
  port has already centred at 175 degrees. With the original camera
  position and angles applied to both Vulkan probes at readback,
  four moving-view captures gain 542 exact pixels and lose 214.
  Scorching Sand contributes 172 losses, mainly at the left terrain
  edge. Falcon Trial contributes 42, all in one vertical column.
- The Falcon Trial XGA row has two faces with key 389,460. The
  port and DOS sort them in the same order. The later textured
  quad starts at pixel (370,388) in DOS, while Vulkan's projected
  triangle covers pixels farther left. Rejecting pixels outside
  the computed DOS span recovers all 35 samples, but leaves gaps
  where the GPU triangle fails to cover the full span. Giving the
  packed texture faces conservative bounds and letting the
  fragment shader enforce DOS coverage gains 3,194 exact pixels
  without losses across the twelve stationary captures. The same
  change gains 1,605 without losses across the four moving-view
  captures, compared with the ranked probe's hardware coverage.
- The native Scorching Sand and Falcon Trial moving captures each
  put one left-arm polygon into the world sort in addition to the
  cockpit pass. Its keys are 2,096 and 2,098. Keeping the separately
  drawn arm in the world sort restores its effect on equal-depth
  terrain faces. Including the entire cockpit in that sort also
  adds instrument frame polygons that DOS queues only in its
  cockpit pass. With only the arm members, both replays recover
  the affected overlaps. Sampling the native camera before the
  port's detail selection also changes which scenery mesh
  Scorching Sand uses in the replay. Together, the changes gain
  4,048 exact pixels with no losses across the stationary set
  and 2,226 with no losses across the moving set, compared with
  the unranked port captures. In three lavapipe replay pairs,
  enabling the rank and span paths throughout the run added
  roughly 4–8% wall time on average. These are software Vulkan
  timings.
- The SDL GPU renderer now uses ranked world depths at the three
  original DOS raster sizes with original DOS shading. It takes
  the scrub root from the SCRG record and keeps clipped textured
  spans within their original coverage. Using the production path
  repeats the 4,048 stationary and 2,226 moving-view gains, with no
  exact pixel losses against the unranked renderer. Four additional
  captures with OBJECT or TERRAIN textures disabled gain 838 exact
  pixels with no losses. The corresponding OpenGL 1.2 captures
  match the prior renderer byte for byte with the same replay setup.
  The Falcon Trial XGA regression checks the textured edge and the
  neighbouring shaded triangle on both backends. The DOS opening,
  camera inset, effects and Bone Machine checks pass on Vulkan
  with the production queue active.
- The GPU texture fan reader originally accepts triangles and
  quadrilaterals. A probe extending it to six authored corners
  gains 125 matches in the stationary set and 5,634 in the
  moving set, with 53 lost matches in the moving Falcon Trial.
  The affected pixels alternate between texture indices 0x60
  and 0x61. The stationary XGA Falcon Trial still falls back on
  the top terrain face. Its six authored corners project outside
  three sides of the viewport, and clipping can exceed the six
  corners passed directly to the fragment shader. The six-corner
  extension is kept in the probe pending those comparisons.
- Native traces at 0x7496c and 0x75189 show that the perspective
  viewport clipper visits right, top, left, then bottom. Clipping
  each edge rounds the UV and reciprocal depth before the next
  edge, so the order changes texture samples. Both port paths now
  use the original order. OpenGL gains 100 exact pixel matches in
  the moving Falcon Trial and 67 in the Aquiline Fire stationary
  capture. One Aquiline Fire pixel still differs after this change.
  The current Vulkan captures are unchanged by the order alone.
- The Vulkan probe supports the longer polygons by expanding the
  packed texture inputs to eight clipped corners, with shader
  reconstruction for larger results. With the original clip order,
  it recovers all 53 earlier moving Falcon Trial losses and gains
  13,323 stationary and 5,681 moving-view matches overall without
  losing a match in those sets. The Falcon Trial XGA frame matches
  786,430 of 786,432 indices. The terrain-textures-off capture has
  a separate material difference. DOS converts material 0x56dc
  to a flat 0x1061 for the long roof face when terrain textures
  are disabled. Both production renderers now use the authored
  palette ramp and flat spans for those texture switches.
  With the larger polygons enabled, the four Vulkan texture-switch
  captures gain 32,772 exact matches with no losses. The roof and
  XGA span samples are covered by the opening surface test, and
  all 14 Vulkan and 12 OpenGL replay checks pass.
- A separate 49-mission SVGA opening sweep gains 23,769 exact
  indices and loses 811 against the renderer with the clip order
  correction alone. Bronze Anvil contributes 809 losses, largely
  at the transition between material 0x5028 and the sky or other
  faces. OpenGL agrees with the updated Vulkan result on 807 of
  those pixels, which points to remaining behavior shared by both
  span implementations. The fifth Jade Falcon cadet exercise
  contributes the other two losses.
- The Bronze Anvil camera pose and the rotors' camera-space X and
  depth match DOS. The depth-buffered decal offset lowers their
  coplanar vertices from 2,323 and 3,323 cm to 2,320 and 3,320 cm.
  That moves projected corners down a row and changes the samples
  in the original perspective spans. The DOS look now uses the
  authored vehicle positions for vertices, shading and outlines.
  The 3D looks retain the decal offsets and road clearance.
  Both backends gain 1,100 exact indices in the paired opening
  frame without losing any. This recovers 807 of the earlier 809
  losses in Bronze Anvil. The 49-mission Vulkan opening sweep gains
  those same 1,100 matches with no losses. The opening replay tests
  two opaque rotor pixels and a transparent pixel against the DOS frame.
- The type-7 affine mapper at 0x5b549 walks both edges from the last
  top vertex. It skips horizontal edges during setup and advances
  later horizontal edges for one row. In Bronze Anvil a seven-corner
  gunship hull face reaches x=537 on row 211. Skipping its horizontal
  edge ended the span at x=528 and changed the texels across the row.
  Both exact paths now reproduce that edge progression. The edge
  coordinates and UV accumulators match all 42 traced rows in Bronze
  Anvil and the fifth Jade Falcon cadet exercise. Both backends gain
  31 Bronze Anvil matches, including the remaining hull pixels at
  (512,211) and (513,211), which are covered by the opening replay.
  The 49-mission Vulkan sweep gains 34 exact matches and loses one
  at (1,242) in the fifth Jade Falcon cadet exercise. The four
  moving-view captures gain one match and lose none.
- The remaining two earlier losses in the fifth Jade Falcon cadet
  exercise are an equal-depth order difference. DOS sorts the two
  faces at key 17,148 with the five-corner face first. The Vulkan
  queue reverses them. Both use the same projected coordinates and
  affine UVs. The Vulkan queue has 250 entries and the DOS queue
  has 247. Two port-only triangles are exactly edge-on. The later
  native face at that key projects to a line. Rejecting exact-zero
  facing dots in the ranking probe restores the two earlier cadet
  pixels and (1,242), but the same change loses 168 matches in the
  first Jade Falcon lesson. The two faces are collinear in the
  model. MW2.EXE 0x3a658 returns (-1,-1,-1) as their fixed-point
  normal, then rotates it to (1,-1,-1) on this unit. At 0x3e25d
  their facing dot is negative in lesson 1 and positive in lesson 5.
  The production queue now uses that fallback in its facing test.
  The 49-mission Vulkan sweep gains 105 matches over the affine
  correction alone. It recovers the three affected pixels in lesson
  5 and preserves the lesson 1 frame. One sample at (298,313) in
  lesson 5 regresses. A port-only polygon from the distant target's
  TC4TRGUN model sorts at key 289,184. DOS rejects that object's
  sphere before it reaches the queue, with horizontal rejection
  code 6 at 0x3f6cc. The centre is (90,800, 444, -76,320) cm
  in both engines. DOS truncates the radius to 157 cm and the port
  reports 158 cm. The native horizontal plane divides
  (72,446 × 65,536 − 72,141 × 65,536) by 92,681, placing the
  centre 215 cm outside the plane. Removing only that entry in
  the probe restores the sample and six more matches. The Vulkan
  renderer now applies the original side-plane sphere tests
  before sorting and discards the rejected polygons at draw time.
  The calculation matches both 800-entry tables used to normalise
  the planes. The 49-mission SVGA sweep gains those seven matches
  with no losses. The twelve VGA, SVGA and XGA captures and the
  four moving-view captures are byte-identical to their controls.
  The cadet replay checks the restored pixel at (298,313).
- An OpenGL probe using the Vulkan queue and its ranked depths
  gains 35,695 exact indices and loses 508 over the 49 openings.
  It recovers the cadet overlaps and gains 28,543 matches in
  Marooned. Most losses are shared with the current Vulkan
  output. In the Jills of Duty opening, both traces contain all
  twelve faces at key 390,040, but order the two Gouraud faces
  on column 409 differently. The queue agrees on 335 of 339
  native keys, including the first 315 in insertion order.
  The remaining differences are three missing point objects
  and a four-unit depth difference in one face. The points are
  the Warhawks' DUMMY roots. Their X and Z positions match the
  units' starts and their height follows the live root node.
  The point model contains one vertex and produces no pixels.
  Its OBJ class 0 keeps it in the world list, while the
  Summoner's class-0x70 root is excluded. These are actor
  roots even though their locations match NAVP records.
  The Vulkan queue now keeps the posed points at the end of
  its input in reverse placement order. The replay reproduces
  keys 300,368, 301,968 and 395,168 and restores 58 indices.
  This includes all 48 locations lost by the OpenGL ranking
  probe in this frame. In Irenes, it adds 29 matches and exposes
  one remaining Gouraud overlap at (1,350). The Irenes root
  itself matches the native key of 466,524.
- A class-zero DUMMY with a path task also occupies a world-sort
  entry. In Marooned the police car's parent follows the path
  without drawing any pixels. Keeping the posed parent at its
  authored scene position restores the original key of 38,752
  and six palette indices. Class-0x70 path roots are absent
  from the native Bronze Anvil sort. Across the 49 Vulkan
  opening comparisons the change loses no matching indices.
- In the Irenes opening, all 533 retained sort keys agree with DOS.
  At (1,350), DOS writes 0x61 from a Gouraud quad and then 0x60
  from a triangle. Vulkan computes the triangle's span origin at
  column 1, but the floating-point raster geometry first covers
  column 2. The world vertex shader now projects ranked Gouraud
  faces to the same DOS pixel grid as the fragment spans and keeps
  their depth ranks at homogeneous w = 1 through viewport clipping.
  Conservative bounds cover acute corners where the miter reaches
  its length limit. This includes Armor Veil's triangle spanning
  rows 249 and 250, whose bottom edge DOS fills completely.
- Silent Thunder's opening sort includes the DropShip running
  lights, nodes 6 and 7 in PINKDRP1. They are animated point
  polygons on DUMMY models. Queue them at their path-carried
  positions in the scenery order, before the ship's hull faces.
  The port reproduces the native keys of 42,699 exactly and 18,259
  within four depth units. One light's live X position differs by
  one centimetre. Including the two points restores the order of
  the faces at key 338,093 around column 360. The point sprites
  still have their own draw pass.
- The two changes gain 1,510 exact palette indices across 49 SVGA
  openings, 248 at the six VGA and XGA probe frames, and 22 in four
  moving-camera frames, with no losses in those comparisons. The
  Irenes sample matches and Armor Veil's SVGA frame is exact.
- Plum Wine's DropShip hull has a face whose projected corners lie
  on a diagonal at SVGA. At XGA they are (542,166), (528,181),
  (520,189) and (538,171), giving a signed doubled area of 10 square pixels
  in the renderer's y-up coordinates. DOS paints index 0xc1 over the
  flat exhaust at SVGA (325,118) and XGA (520,189). On Vulkan the
  thin face now uses conservative bounds and lets the DOS scanlines
  decide the visible pixels. The bounds apply when the face spans
  several rows and either keeps the front-facing winding or projects
  to a line. Every edge must retain distinct projected endpoints.
  Expanding faces with reversed winding, merged corners or nearly
  horizontal spans changed Wolf Trial and training samples that
  already matched DOS. The final
  comparison restores six Plum Wine pixels across the three modes
  without losing a matching pixel in the other captured frames.
- DOS remaps the lit level for damage at 0x38e38 before dispatching
  flat, Gouraud and textured materials at 0x38e87. Level 15 can darken
  before the texture mapper's full-light bypass. The GPU path now
  applies the same fixed-point remap as OpenGL before shading each
  material. A Vulkan render with all 16 levels, all 16 damage nibbles
  and both damage directions matches all 1,536 palette samples across
  the three materials, compared with 843 differences before the fix.
- Rust Heart's shoreline projects from the authored ground plane. One corner
  of its textured quad has camera coordinates (8444, −3724, 20011) and
  projects to (944, 479) at 1024 × 768. The port's four-centimetre lift put
  that vertex at camera Y −3708. Using the authored height adds a net
  525 OpenGL and 367 Vulkan matches at 1024 × 768 after the reciprocal
  correction, and 182 and 132 at 640 × 480. The first Cadet Training and
  Wolf Trial frames and the Sable Flame frame are unchanged by the height
  correction, and the ORANSCN1 frame gains matches on both backends.
  The Rust Heart sequence checks palette index 0xba at (982, 488).
- The largest terrain shade mismatch in the Pyre Light abort captures came
  from the light calculation at 0x3e086. The triangle that reaches VGA
  (304, 71) and (292, 92) has the same projected corners in both engines.
  DOS lights it at level 6, yielding vertex shades 0xd38000, 0xd23000 and
  0xd07000. The port's Euclidean light gave level 7. The native raster paths
  now use the reduced integer length and the polygon's first world vertex
  for Gouraud lighting. Against the paired frames this fixes 486 VGA and
  2,416 SVGA pixels in OpenGL, and 490 VGA and 2,421 SVGA pixels in Vulkan.
  No previously matching pixels changed, and all 2,704 fade updates still
  match at each size on both backends.
- Textured surfaces also use the polygon light calculation at 0x3e086. In
  Umber Wall at 640 × 480, the triangle covering (202, 210) has the same
  projected vertices and samples the same texel in DOS and the port. DOS
  uses shade level 2 for that face, mapping index 0xde to 0xd2. The port
  previously used level 3 and displayed 0xd3. The new calculation adds 334,
  1,659 and 1,394 matching pixels on OpenGL at 320 × 200, 640 × 480 and
  1024 × 768, with no lost matches in those captures. Vulkan gains a net
  313, 1,571 and 1,290 matches at the same sizes.
- Rust Heart exposes a second rounding step. In the 1024 × 768 capture,
  DOS normalizes the slope's cross product with the reduced-precision
  length at 0x3a4b9. Its light score is 22 and the shade level is 4.
  Normalizing by the full vector length gives score 21 and level 3 even
  with the original light calculation. Using the original face
  normalization restores the shade at (692, 396). The Rust Heart capture
  gains a net 677 matches on OpenGL and 689 on Vulkan. The three sampled
  Umber Wall captures retain their match counts with the same test setup.
  At (309, 122), both engines sample the same crest texel at shade level 5.
  The headless replay originally selected the Wolf texture. With the Jade
  Falcon selection supplied by the campaign shell, the texel matches DOS
  index 0xb3. At 640 × 480, OpenGL matches 306,506 of 307,200 pixels and
  Vulkan matches 305,280. A sequence check covers the crest in both backends.
  The current build reproduces those counts. At 320 × 200 the same Umber
  Wall comparison matches 63,731 of 64,000 indices on OpenGL and 63,223 on
  Vulkan. At 1024 × 768 it matches 784,744 of 786,432 on OpenGL and 782,829
  on Vulkan. The Rust Heart comparison at 1024 × 768 matches 785,072 and
  784,820 respectively.
- During Pyre Light's startup, DOS draws the regular radar geometry once its
  window has finished opening. It draws the range label later, when the other
  instruments come online. The VGA ring uses radii 38 and 32 at (45, 36),
  with cone endpoints at (17, 17) and (74, 17). Applying the vertical pixel
  aspect to the ring and switching to the regular draw on time matches every
  ring and cone pixel at 320 × 200 and 640 × 480 on OpenGL and Vulkan. These
  changes restore another 343 VGA and 900 SVGA pixels in the paired frames.
- Rust Heart's 1024 × 768 haze band is 481 rows tall and begins at row −97.
  The band scaling at 0x14950 divides the authored height by 319 in 16.16,
  multiplies by the full raster width minus one and rounds. The port's
  previous 480-row result inverted the checker phase above the cockpit bar.
  The camera insets use the full frame's band height, as DOS does.
  OpenGL and Vulkan match all 310,348 pixels classified as sky in both the
  renderer and the paired DOS capture.
- A local side-by-side check replayed 16 native DOS frames at 320 × 200,
  640 × 480 and 1024 × 768. OpenGL matches all pixels in nine frames and
  5,623,230 of 5,623,296 palette indices overall. Vulkan on Adreno X1-85
  with Mesa Turnip matches 4,976,389 with the default hardware-interpolation
  workaround enabled. Native Exact uses the original scanline shader,
  which can reset that driver, and was left out of the replay. The largest
  OpenGL difference is a 47-pixel fringe in the first Falcon Trial at
  640 × 480. The framebuffer trace shows background index 0xec exposed
  along both sloping edges. At row 175 the long perspective-textured
  polygon (DOS material 0x52dc) covers columns 220–420 in both
  renderers. The native frame also contains index 0x60 at columns
  217–219 and 421–424. A DOSBox write trace shows those indices can
  outlast the geometry that wrote them. At (217,175) the last change
  is to 0x60 during the cockpit startup motion at tick 336. At (210,173)
  a flat face leaves 0xc1 at tick 350. Both values persist through the
  tick-812 capture. Prefilling all 47 positions with 0xec before that
  native frame leaves every marker intact and makes the full 640 × 480
  capture match OpenGL. The port repaints these positions with its
  background fill. Suppressing its late outline pass leaves the fringe
  unchanged.
- The DOS planet loader at 0x4e698 and 0x4e6aa reads the sky and ground
  fill switches from PLNT payload offsets 60 and 64. A nonzero value
  suppresses the corresponding fill. The Falcon Trial sets sky off
  and ground on. On tick 812 the original horizon pass fills only
  rows 240–479 with 0xef and leaves the upper half in place.
  CINDPLT1, MAROPLT1 and RICOPLT1 use that flag combination across
  seven scenario records in the DOS archive.
- A temporary OpenGL probe keeps the viewport between frames, draws
  only the ground fill, and renders with uniquely marked palette
  indices from startup. In eight paired captures it recovers 96 exact
  pixels without losing any previous matches. The first Falcon Trial
  matches all pixels at 320 × 200, 640 × 480 and 1024 × 768. The 640
  × 480 replays of CIN2SCN1, HEIDSCN1, JILLSCN1, MAROSCN1 and MARYSCN1
  are also exact. RICOSCN1 exits before producing a viewport capture
  in the copied trial install. Production palette presentation and
  Vulkan still need verification.
- A Vulkan presentation probe resolves the retained palette indices
  directly on the GPU. On the local Adreno X1-85, its 640 × 480
  presentation agrees with a CPU conversion at all 307,200 pixels,
  including 114 pixels that contain ordinary RGB instead of a palette
  marker. A sample sky texel changes from RGB (8, 4, 8) to (36, 60, 16)
  under Light Amplification and returns to (8, 4, 8) afterward.
  This validates the palette conversion with the default Adreno
  interpolation path. Native scene coverage and the differences around
  untagged HUD pixels during a palette change still need comparisons.
- The fixed-function OpenGL readback probe reproduces the same eight
  indexed captures. In the 640 × 480 gameplay comparison its RGB
  output matches the existing renderer outside the 47 pixels recovered
  from the previous frames. Its 12-second automated replay runs at
  roughly 50 FPS against 149 FPS on the existing path on this machine.
  The off-screen history alone, without readback and conversion,
  runs at roughly 56 FPS. The existing GL 1.2 target implementation
  saves and restores the full viewport through the drawable, so
  replacing the CPU palette lookup alone cannot recover that cost.
- Using a texture-backed OpenGL framebuffer and resolving the palette
  in a fragment shader preserves the eight exact indexed captures on
  both llvmpipe and the local Adreno GPU through Zink. At 640 × 480 the
  hardware replay measures 114 FPS with the probe and 112 FPS with the
  existing renderer. Two isolated 1024 × 768 replays measure 67–72
  FPS with the probe and 68–81 FPS with the existing renderer.
  With llvmpipe the same probe measures 66–67 FPS at 640 × 480 and
  35–38 FPS at 1024 × 768. The hardware path requires framebuffer
  objects and programmable shaders. The test leaves the Classic Mac
  fixed-function path unverified.
- Small rounding errors can put a palette marker just below an index
  boundary. For example the Adreno hardware interpolation path
  produces (223, 1, 124) near the encoded marker (227, 0, 125). Before
  validating the full marker the mission exit now chooses the nearest
  nibble for each channel. This recognizes ten additional samples of
  index 14 in the Falcon Trial hardware capture and rejects none of
  the previously valid markers. Index 14 was already present elsewhere
  in that frame. All three OpenGL mission-exit palette sequences and
  two Bone Machine behaviour sequences pass. Vulkan passes both
  ejection sequences locally. The Adreno cockpit-strut colours differ
  from DOS in the same pixels with and without the marker change.
- The SDL GPU renderer uses the PLNT flags to retain the DOS viewport
  for missions that suppress either fill. The display palette is
  resolved at presentation, so retained pixels take the current
  palette without a readback each frame. The Falcon Trial regression
  checks a retained pixel through Light Amplification and restoration.
  It passes on the production Vulkan path and fails on the previous
  build. Thirteen Vulkan captures of missions that use both fills are
  byte-identical to their controls. Mission exit, Satellite View,
  the Umber Wall palette schedule and both Bone Machine behaviour
  checks pass in the local Vulkan run.
- The OpenGL backend uses the retained viewport when framebuffer
  objects and programmable shaders are available. The integrated
  path matches all eight native DOS captures on llvmpipe and on the
  local Adreno GPU through Zink. Seven focused OpenGL sequences pass,
  including the Falcon Trial palette regression, the three mission
  exit checks and two Bone Machine behaviour checks. With multitexture
  disabled, the fallback Falcon Trial frame is byte-identical to the
  previous build with the same capability disabled. Classic Mac and
  other fixed-function-only contexts continue to use that fallback.
- The last 17 differences in the original 16-frame OpenGL capture set
  come from fixed-point affine texture sampling. In Plum Wine,
  DOS samples column 31 at U=0x1ffffc, just below column 32.
  The port computes the same coordinate, but the GL line interpolator
  can round it onto column 32. Constant texture axes now use texel
  centres, and samples close to a boundary use the centre selected by
  their integer fixed-point coordinates. The expanded 65-frame
  OpenGL check gains 37 matching pixels with no losses. Sixty-four
  captures match DOS exactly. Five focused sequences pass, including
  the added Plum Wine samples and two Bone Machine checks.
- DOS colour tasks write to the active detail model (0x38950) using
  the polygon count cached on the first run (0x1b3a6). Golden Spade's
  DropShip starts with a two-polygon model and later draws a
  five-polygon model. The task still writes two entries, leaving the
  remaining faces with their authored Gouraud material. The corrected
  port draws palette indices 0xe1, 0xe0 and 0xe1 at (400,191),
  (401,192) and (402,193), matching the original. All 65 OpenGL
  viewport captures now match their DOS reference indices exactly.
- All four OpenGL cockpit-glance replays now also match at 640 × 480.
  In the first Falcon training mission, lifting the windows by 60 cm
  and sorting them by their nearest corner produced 517 different
  pixels. DOS uses the authored window geometry and sorts the
  seven-corner face by its farthest depth (64630 cm in this frame).
  That places it between the neighbouring faces at 65941 cm and
  57215 cm. The DOS face queue now uses the authored window positions.
- Both first Cadet Training maps have paired window checks at 90° and 96°
  from the same cockpit camera. The upper glass spans agree in all four
  captures. The regression compares those spans at 640 × 480. The old count
  at a scaled 960 × 720 viewport expected more glass than DOS draws.
- Ten later 640 × 480 camera checks at tick 2240 cover active
  mission objects and a second glance angle. Iron Piston's boundary
  face matched the projected geometry and shades but had the opposite
  dither phase for 674 pixels. The exact rasterizer now uses the
  original phase relative to the polygon's top row and span origin.
  The interpolation fallback keeps screen-aligned dither.
- The later Falcon training capture's remaining 110 differences used
  the same triangle projections and depth keys as DOS. Computing
  normals from rotated floating-point edges removed two collinear
  instructor faces from the draw queue. Testing for collinearity
  before rotating preserves their original fallback normals and
  restores the native sort order. In Umber Wall, fixed-point scenery
  yaw puts the offscreen corner at x=-668 and restores the two affine
  samples. All 79 sampled OpenGL viewports now match DOS pixel for pixel.
  The 1 km High Display Detail extension later changed these scene
  representations in fixed DOS modes. Keeping that extension on the
  native presets restores the checked Umber Wall terrain samples and
  Irenes edge pixel at 640 × 480 with High Display Detail selected.
  The normal OpenGL build passes both added terrain checks and all
  five Bone Machine regression sequences.
- Six more OpenGL captures at tick 2240 match DOS. They cover the Falcon
  Trial, Wolf Trial and Plum Wine at both 320 × 200 and 1024 × 768. The
  accumulated OpenGL sample now covers 85 viewports and 27,528,192 palette
  indices at the three original resolutions.
- Software Vulkan now keeps the one-row interior horizontal edge used by
  the DOS flat rasterizer at 0x59180. The Falcon Trial VGA face ends at
  (161,66) and also covers (159,66) and (160,66). Those pixels now use the
  original index 0x0f. The same shader path ships on Direct3D 12 and Metal.
- The DOS Gouraud rasterizer at 0x59e77 can draw a one-pixel span even when
  integer projection merges two corners or reverses a narrow face's
  winding. Software Vulkan now gives these ranked faces enough coverage
  for the original span. Measuring reversed faces along their longer
  extent restores the final sky-coloured scanline sample at (400,232)
  during the first Falcon training glance.
- The overlapping flat faces in Mary share DOS sort key 208632. DOS
  paints index 0x0f last at (312,159). Software Vulkan now projects both
  ranked faces with a unit clip-space w, preserving their adjacent depth
  ranks through rasterization. All 85 original-resolution software Vulkan
  viewports match their 27,528,192 DOS indices exactly. Four additional
  views with object or terrain textures disabled match on both OpenGL
  and software Vulkan.
- The original renderer rejects polygons beyond the view distance even when
  their object's bounding sphere overlaps the visible region. MW2.EXE
  0x3e1de rejects a polygon when all its corners exceed the far depth set by
  0x3f1f0. A polygon spanning that depth retains its full shape. Applying
  the same rule on OpenGL and Vulkan restores 59 VGA and 220 SVGA sky pixels
  at Pyre Light's horizon on each backend, with no regressions in either
  paired frame.
- In GREYSCN1, the original uses a fog distance of −190,000 cm. The signed
  division and arithmetic shift at 0x38ee0 increase the shade level. Across
  the 49 SVGA openings on OmarDell, the Grey frame gains 55,384 matches on
  OpenGL and 55,395 on Vulkan. OpenGL gains 55,386 and loses two of its
  previous matches. The other 48 frames are identical to their controls.
  Before applying fog, DOS also truncates the signed lighting division
  toward zero. At (219,110), a light score of −90 gives shade 0 before
  fog and shade 1 after fog. This restores another 557 indices per
  backend, giving 307,181 of 307,200 on OpenGL and an exact frame on
  Vulkan. The surface sequence checks four samples from the Grey frame.
- The Marooned cockpit struts overlap a Gouraud face that crosses the
  near plane. DOS sorts that face at the clipped polygon's depth key,
  using its far portion at 10,600 depth units. OpenGL previously
  interpolated depth into the near portion and covered the struts that
  DOS draws at 6,576 to 7,724 units. Keeping the sorted depth on the
  clipped spans restores 28,536 Marooned indices. Across 49 openings,
  the change gains 31,165 matches and loses one in MAR2SCN1.
- A fresh comparison matches all 56 archived cockpit viewports in both
  OpenGL and Vulkan. The set covers 49 openings at 640 × 480, four keypad
  glances at 640 × 480, two later frames at 320 × 200, and a later Falcon
  Trial frame at 1024 × 768.
- The DOS loading fades at 0x153e7 and 0x3eb78 seed the same accumulator used by
  mission exit (0x58ecd). The port derives the seed from the backdrop and the
  final frame of the loading overlay. In Pyre Light with the mission's LWOCOLM
  artwork, the backdrop uses 242 entries and the overlay composite uses 250 or
  252, depending on the spinner frame. The native indexed loading image matches
  the clipped SHP composition with the backdrop at (1, 1) and the overlay
  hotspot at (351, 1). Vulkan matches all 5,408 palette entry updates in two
  paired cockpit abort captures using the text-only frame and a spinner frame.
  Four OpenGL 1.2 captures match all 10,608 updates to their 51 shared entries.
  The loading screen fades the backdrop in before the overlay starts, then
  holds the last overlay frame during fade-out. Both fades use the original
  60-retrace VGA steps. At 640 × 480, all 99 sampled OpenGL 1.2 frames and all
  55 sampled Vulkan frames match the native indexed artwork and captured
  palette values pixel for pixel, including the fully lit overlay. At 320 × 200
  the port uses the original un-suffixed artwork and DOS placements. After
  removing the 4:3 presentation scaling, all 97 OpenGL 1.2 and 101 Vulkan
  samples match the native 320 × 200 indexed backdrop and palette values.
- Aquiline Fire's wreck in AQUAARE2 uses a colour task on the S_1DUMMY model for the wing light.
  The VCDDROPX debris record has five WTB objects marked 0x2000. Its destruction now launches five independently
  moving fragments and four small chunks. The mission's wreck is named Hermione in the GT record.
- Titanium texture lighting takes the damage nibble of the rendered location. The chase-view test confirmed that
  the damaged arm darkens while the opposite arm retains its colour.

### Crossroads flame, wreck decals and LOD follow-up

- Blade Splint's second crossroads is at the map origin. TEALSHT1 registers eight explosion models there with
  XPLO chunks. The loader now hides such inactive effects. The same view in DOSBox had no flame in the
  crossroads. The four mission fire cards from TEALARE1 still draw at their authored positions.
- The intact Hermione's DOS model uses two pairs of Wolf insignia triangles (0x5814, texture slot 0x14).
  The DOSBox capture shows the emblem, but the port's depth test clipped it where the triangles sat behind
  the hull. The renderer offsets these triangles by 325 cm along their outward normals on V_BDROPX only.
  Both sides were checked in the port. The asset data and collision mesh are unchanged.
- At native 1024 × 768 and 1× zoom, MW2.EXE's LOD scale was 209715 in 16.16 units. Blade Splint's Jenner used
  representation 2 at 449.96 m, and the port selected the same model at 450 m. It has 94 polygons across 15 parts,
  compared with 264 polygons across 15 parts at full detail. The selector at 0x37580 uses 3600, 8500 and 22500 cm times
  the scale, rounded, and ranks nearby units before assigning representations. The port now rounds those
  thresholds and measures from the camera to each unit's centre as DOS does. The page 7 pose, mech and
  settings remain to be matched.
- The DOS camera at 0x3f1c1 derives its detail scale from the raster's focal length. At 1× zoom and high detail,
  the original traces give 65536, 131072 and 209715 at 320 × 200, 640 × 480 and 1024 × 768 respectively.
  Explicit DOS render presets now feed that raster to the camera used for mech collision and scenery selection.
  The Pyre Light Nova uses representation 3 at 299 m in VGA and representation 2 at the same distance in SVGA.
  At 549 m it uses representation 3 at 640 × 480 and representation 2 at 1024 × 768. The VGA replay also
  checks a larger window and a live switch to Enhanced and back while the DOS simulation stays active.
  The repaired differential test harness matches 31,643 DOS mech collision and 4,725 scenery checks.

### Projectile flight

- MW2.EXE 0x506f0 and 0x50750 advance each projectile once per frame using the whole tick delta. The
  position step rounds down to whole centimetres, and the impact check at 0x5091c precedes expiry at
  0x50bc6. The port follows this order in DOS mode and retains the projectile's 16.16 velocity between
  frames. The differential test covers flight and expiry endpoints over varying tick deltas.
- Launch direction (0x527dc), gravity (0x4e62e and 0x52806), missile launch offsets (0x53410), and
  missile steering and proximity (0x50d50) have differential coverage. Launch offsets consume one
  random roll for missiles. Other projectiles consume none in this routine. In the DOS TNJ6 sequence,
  all ten locked LRMs hit the stationary instructor at about 5.4 m above its feet.
- DOS 0x53558 advances a projectile by twice its scaled model radius along its launch direction.
  The port reads each BTHG slot's model and scale from MW2_SHT1 and applies this offset after
  missile spread. The launch comparison includes zero and nonzero model radii.
- DOS reserves projectile slots in BTHG record order (0x4f326). The retail MW2_SHT1 record contains 159
  slots, with a limit of 175 in the loader. The allocator scans for the first free slot of the weapon's
  projectile type (0x52710). The active list is also processed in slot order, including after a slot is
  reused. The career shot count advances even when the pool cannot supply a slot. The flamer's zero
  launch speed exits at 0x526fc before allocating a projectile.
- DOS 0x1c3f0 searches the collision list in order and replaces a hit only with a strictly nearer one.
  World tests use the integer sphere (0x3a745), box clip (0x1ec60), and polygon plane crossing (0x1c7a0).
  The segment uses the octagonal length up through 3,000 cm and the Euclidean length above it. The height
  fallback at 0x50b4e applies to negative endpoints. Ground above zero is covered by the terrain face test.
  Differential checks cover both segment length modes, spheres, boxes and oblique face crossings.
  The bullet impact on a unit uses X and Z from the 100 cm offset calculated at 0x5093c. The impact
  handler at 0x510c1 retains the contact height. Other tested impacts use the contact position.
- Mech pieces use the original integer bounding sphere (0x37f60) and round the transformed centre
  after the 3.29 matrix products (0x3aefc). The port scans current mech representations and scenery
  together. Differential cases exercise tied contacts between two parts and a scenery object, and verify
  the shooter is excluded. Blown-off parts leave the scan. Solid wrecks still block it. Aquiline Fire passes
  the DOSBox damage window with the combined scan in use.
- The reticle and gun convergence pass a fixed 150,000 cm ray from the pilot's eye (0x1d8a0). AI line-of-fire
  and jump sightlines instead use the original octagonal segment length (0x2bf20 and 0x2e150).
  Player and AI avoidance also use that collision scan. Their step endpoints, lateral offsets, and
  velocity-scaled probe range follow 0x2db80 and 0x2df30. The TNJ4 wall-follow sequence covers the resulting
  slowdown, turn, and return to the nav route.
- DOS 0x37580 uses the horizontal and slant lengths from 0x2ab60. The original trigonometry tables depend on
  the x87 control word set by Watcom startup. The emulator now sets that word before building the tables.
  The comparison covers representations around their boundaries, wrecks, the cockpit and external cameras,
  and the order of simultaneous representation changes. Original 0x15da7 calls 0x35870 after projectile upkeep.
  The port now ranks collision hulls from the active draw camera at that point. The ordnance-camera sequence
  follows a missile far enough to switch the player's exterior representation, then returns to the cockpit.
- Representation swaps now retain the posed torso pitch and animation sample. The DOS player also passes the
  current pilot pose to the cockpit and exterior collision meshes.

### AI manoeuvre timing and model damage

- The attack dispatcher at 0x2c210 starts a manoeuvre on one update and runs its movement on following
  updates. The differential test exercises start, movement input, and the ending frame for manoeuvres
  0, 4, 8, 10, and 11 with fixed target geometry. A separate comparison runs manoeuvre 9 with supplied
  sightline results and checks the jet phases, descent brake, steering input, and attack deadline.
  The approach and glide calculations divide by whole elapsed ticks and hold the previous distance on
  updates with zero ticks. The approach end threshold uses the fixed-point scale at 0x2d42f. Comparisons
  exercise approach, weave, and charge inputs with and without an obstacle. The weave still changes
  sign on schedule while deflected. A charge ignores a deflection when its own target is the obstacle,
  and its self-destruct check still runs at 0x2d4e4.
- Additional comparisons exercise the glide at 0x2d7b0, flank steering at 0x2d290 and circling at 0x2d990.
  They cover fuel and heat boundaries, glide thrust direction, the waypoint-to-target steering transition,
  and waypoint advancement after the current steering input. The DOS obstacle avoidance cache now uses an
  absolute tick deadline, so two queries in a single update see the same deadline.
- DOS type 2 missile and PPC warnings use the unit tracked by the shooter's AI state (0x2e4c5)
  separately from the projectile's homing lock. The sweep pilot moves clear of a training instructor's
  firing lane if a protected target is nearby.
- The model shade uses the nibble written by 0x26567 and 0x1e7e0. The MEK loader computes separate
  front and rear scales at 0x4ca25. Hits use the side that took the damage and can only raise the
  recorded shade for that location. The cockpit readout evaluates current values for both sides.
  The differential runs the original MEK scale and hit routines.
- All 41 executable comparison groups passed across seeds 47 and 149 at 100 cases per test. The objective
  sweeps completed 59 DOS and 54 Enhanced scenarios without fallbacks. The DOS sweep also passed with
  AddressSanitizer and UndefinedBehaviorSanitizer. The OpenGL suite reproduced the same 23 failures as
  v1.1.59 after the new ordnance fixture was corrected to select the LRM explicitly. The corrected sequence
  passed with both OpenGL and Vulkan. Aquiline Fire uses a DOSBox timing window because its firing
  sequence varies with the random seed and frame timing.

### Skeletal transforms and flank coordinates

- DOS node update 0x1e400 composes parent and child transforms through 0x3b3c5. The port uses the
  original mode-0 rotation construction (0x3b522), three-product matrix rounding (0x3b20c), and
  whole-centimetre point transform (0x3aefc). The collision sphere reads the resulting matrix before
  conversion to floating point for drawing.
- The skeletal comparison runs the original node update on a three-piece chain. The samples include
  fractional animation poses, mixed yaw and pitch at the torso, gun elevation, and a downstream
  collision point. It supplies the sampled keys to DOS, so the result covers composition from the
  sample through the hierarchy.
- Obstacle probe endpoints (0x2df30) and all 16 flank waypoint slots (0x2d070) match the original
  with the corresponding input yaw matrix. The waypoint test varies the target's origin, heading,
  and offset distance.
- All 43 differential groups passed on seeds 47 and 149. The 59 DOS and 54 Enhanced mission sweeps
  passed without fallbacks, and the DOS sweep also passed with address and undefined-behavior sanitizers.
  OpenGL passed 277 of 300 sequences with the same 23 baseline failures. Three Vulkan smoke tests passed.

### Animation track timing and live matrices

- The DOS track player (0x1aad0) applies a signed integer share of the remaining key delta each frame.
  A transition adds the next key’s delta to any remainder. A held frame drops its elapsed ticks.
- Rotating tracks multiply the previous local matrix by that frame’s rotation (0x1e140 and 0x1e0b0).
  The countdown seeded at node creation (0x1de60) controls normalization of the rows and columns
  (0x3ad00). Collision and rendering use the same accumulated transform through LOD changes.
- The frame comparison executes the original track player, node initialization, normalization and world
  transform. It uses the same initial phase and a moving root on both sides. Setting
  `MW2_ANIM_RECORD_DIR` to a directory of raw ANIM payloads extracted with `prjtool extract MW2.PRJ ANIM <name> <output>`
  also replays each moving track in the 23 DOS gait records, including walk, run, reverse and holds.
  All 63,120 recorded-data frame comparisons matched.
- Instrumented DOSBox runs of YELLSCN1 captured the Mad Dog's animated node updates at 640x480
  and 1024x768. Given the captured starting matrices, countdowns and angular deltas, the port
  matched all 4,626 local and world updates across 514 animation frames, including 31
  normalizations. Replaying the game's tick spacing and gait requests also matched the master
  track's key, sequence, pending delta and timers on all 486 live frames in the 640x480 run.
  A HEIDSCN1 Nova replay also held animation key 15 with 33 ticks left during 20 airborne frames
  and resumed from that key on landing.

### Aircraft routes and leg turns

- Circling aircraft refresh the route after 1,456 ticks if the target is beyond 150 m (0x2d990).
  DOS compacts the existing navigation table (0x233b0) and uses the resulting current waypoint's
  position and 30 m radius for the new square (0x23420). The replay executes the original table
  insertion, removal and selection across route changes. Flank arrival uses the same navigation
  distance as steering (0x2d550).
- The leg servo uses the original integer update (0x49b80, T = 54 ticks) followed by the
  16.16 heading increment (0x27561). The replay compares both after rounds of changing turn demand
  and frame spacing.
- All 46 differential groups passed on seeds 47 and 149. The 59 DOS and 54 Enhanced mission sweeps
  completed without fallbacks, with the DOS sweep also passing under AddressSanitizer and
  UndefinedBehaviorSanitizer. OpenGL passed 277 of 300 sequences with the same 23 baseline failures.
  Three Vulkan smoke tests passed.

### Mission allocation order and movement

- DOS processes BWD includes in place. Its scene node allocation can precede the player in training
  and fall between unit spawns on Golden Spade. Replaying allocation and animation binding from
  DOSBox matched all 240 distinct animated node countdowns across 23 units in HEIDSCN1, YELLSCN1,
  TNJ1SCN1 and GOLDSCN1. The next shared phase after scene loading also matched in all four.
- The first Bronze Anvil update includes 168 loading ticks. A Nova in V-Form
  starts with its centre at 875 cm. Its accepted vertical move places the
  ground probe at 457 cm (0x27342), below the DropShip's 1,792 cm deck.
  The probe selects the floor at 0 cm and the Nova settles at a centre
  height of 675 cm. The port uses that post-move probe for AI units and
  includes the loading interval in their first fall when gameplay starts
  on the live clock.
- The player also samples the accepted centre height at 0x27342.
  At the same DropShip, the previous port snapped a player starting at
  244 cm onto the 1,792 cm deck on the first update. The post-move probe
  settles that ’Mech at floor height. Starting at 1,000 cm still selects
  the deck. Both cases run in the renderer regression.
- The fifth Wolf and Jade Falcon training missions require a successful
  inspection of the Hip Actuators. Calling the original DOS inspection
  handler (0x2a670) for a selected structure sets bit 0x20 while it is
  intact. The destroyed flag 0x04 instead invalidates the selection
  (0x2a4b6), leaving the inspection bit clear. The port now checks
  that flag's equivalent before accepting an inspection, even if
  target upkeep has yet to drop the selection. The regression presses
  Inspect on the first update after destruction in both missions.
- Maroon Flower fails the limousine escort and its player star on the
  same update. Setting the original DOS destroyed flag on the protected
  limousine at tick 392 and destroying the matching unit in the port
  both fail objective 6 on tick 392. A separate port run confirms that
  firing on the intact limousine also triggers the failure.
- The DOS mission evaluator records partial losses on an NPC protection order as state 8
  (`0x16e0c`). A primary order in that state fails the NPC star (`0x16f04`), but a rule
  depending on the node's failure waits for state 6 (`0x1662e`). Bronze Anvil's convoy
  guard stars use this order. `dos_protection_losses` calls the original evaluator and
  compares the node state, timestamps, dependent order and star result on 40 updates.
  It covers partial and total loss, the protection deadline and the immediate player failure.
- DOS 0x16ef1 checks every primary objective's state when deciding the
  star result. An unshown, intact protection goal with no timer remains
  pending until a script resolves it. The port's fallback used to let the
  other completed objectives produce a DOS victory early in that case.
  The executable comparisons also match 60 forced-objective updates across
  both star orders, including attempts to overwrite an already completed
  node. A surviving order can still be selected after a star resolves.
- The DOS objective reach routine at 0x16190 compares squared distances
  in whole centimetres. With a 200 m radius it accepts (20000,0,0)
  but rejects (20000,1,0), which rounded inside in the port. It also
  compares the low 32 bits of the difference at equality. The native
  differential test covers those thresholds and the default radius.
- Manual nav selection and autopilot both compare the horizontal range
  from DOS 0x2ab60. The manual check at 0x2a71e holds a waypoint 134 cm
  across and 2997 cm ahead because the original range is 3000 cm.
  The port's former floating point calculation advanced the selector.
- The inspection branches at 0x2a83b and 0x2a8e3 compare the same
  horizontal range against the target radius plus 200 m. Structure
  selection uses the placed model centre (0x2a5c0). The unit selector
  rejects destroyed targets at 0x2a29e before marking them inspected.
  The native pump station in Outpost is at (89808, 1273, 11379).
  Inspection accepts 21088 cm and rejects 21089 cm from that centre.
- In Cadet Training's Nav Computer lesson, selecting Beta first and
  engaging autopilot visits Beta and Gamma without granting mission
  credit. Both engines cross the two waypoints at the same sampled
  positions and produce the same abort report with Alpha, Beta and
  Gamma unfinished.
- In Aquiline Fire, the Hermione's protection objective fails if the
  wreckage is destroyed before inspection or during the download. The
  original protection node fails on the update that sees the wreck's
  destroyed flag at either point. After the download, the same flag
  completes the destruction objective. Port checks exercise the three
  paths using the normal Inspect action and controlled wreck damage.
- In Golden Spade and Blade Splint, destroying the Palace Complex or
  Power Converter before inspection fails the reconnaissance objective and
  the mission on the destruction update. Inspecting first closes the protection
  order and lets destruction complete its own objective. In Silver Staff,
  losing the warehouses before inspection leaves reconnaissance open. Losing
  them after inspection fails the warehouse defence objective while the mission
  continues. Paired captures verify all six branches. The Blade Splint failure
  also writes the same 2,516-byte mission report as DOS.
- Bronze Anvil's Staff failure requires all four convoy vehicles to be destroyed before
  all four are identified. In the original and port, a partial loss leaves the mission
  running. Destroying the unidentified convoy on tick 2100 runs the failure order on
  that same update. Identifying all four first disables that order and credits the
  destruction objective. The live port replay uses Inspect and controlled damage.
  Its failure debrief matches all 2,516 bytes of the original `MW2MSN.CFG`.
- In the third Cadet Training lesson, the original keeps running when all ten
  stationary spheres are destroyed before their order activates. A single early
  kill from the moving or Gauntlet group fails the corresponding protection order
  and the player star on the same update. The captures set the relevant destruction
  flags before the objective evaluator on tick 2100. The port regression checks all
  six cases across the Wolf and Jade Falcon versions, including the full 2,516-byte
  debrief for the early kills and the subsequent manual abort in the stationary case.
- DOS evaluates the objective before the star deadline (0x16e80). At the exact
  deadline, objective success or failure takes precedence. An objective that
  finishes on a later update leaves the recorded timeout in place. The direct
  executable comparison matched 216 checkpoints around three deadlines.
  The original queues the result at resolution (0x164f0). With a 12-second limit
  substituted in Pyre Light, DOS queues the timeout at tick 2184. The port now
  queues the cue on that update while the opening transmission is playing and
  plays it when the channel clears. The port and DOS debriefs match all 2,516 bytes.
- The original radio allocator at 0x41b30 uses eight slots shared by mission
  lines and cockpit voice messages. A playing line occupies one slot until
  0x41dd0 advances to the next line. Higher priorities advance ahead of lower
  priorities among archive-backed entries, and equal priorities keep posting
  order (0x41d6c). The scan passes existing file-backed entries regardless of
  priority (0x41d21). The port shares those rules across both sources.
  A Pyre Light replay with the opening transmission playing checks bursts
  before and after a standard shutdown announcement and confirms a freed slot
  accepts the next line. A separate replay checks the order of the shutdown
  announcement between equal-priority mission lines.
  In live Pyre Light with Sound Blaster speech enabled, ten standard Autopilot
  toggles during the opening transmission queue the first two announcements.
  Five duplicates then reserve slots without entering the playback list
  (0x41d63), and the last three meet a full pool. After playback the five
  reserved slots remain occupied, leaving three reusable slots. The port
  applies the same rule to repeated archive-backed mission lines, even when
  the matching pending entry came from a different source. The active entry
  is excluded from the scan. The native comparison matched 2,300 insertion
  and reservation cases, including file-backed entries and two-part cockpit
  messages. Pyre Light replays check the reduced capacity after duplicate
  mission lines or Autopilot announcements.
- With voices disabled, DOS 0x41e50 draws the first available caption
  immediately. At the next ordinary update 0x41dd0 releases the active slot
  and passes over pending entries which have no caption before drawing the
  next visible one. The port now admits repeated archived lines through
  the same eight-slot allocator when muted. An original-executable check
  drew five captions across two bursts at ticks 364, 378, 644, 658 and 672,
  leaving five slots reserved by suppressed duplicates. The Pyre Light
  replay checks the same slot pressure and one-update caption spacing. The
  Maroon Flower and Proving Grounds replays still match the reported
  objective captions and end-of-mission behavior.
- On the following simulation update after the player star resolves,
  0x16fd9 calls the radio flush at 0x42080. It drops queued text-only
  entries and archive lines below priority 0x50. Pending loose speech and
  high-priority archive lines survive. The routine interrupts an active
  low-priority archive line, then the next radio update retires the promoted
  successor without starting it. The flush closes the queue when it reaches
  the end of the list. The native and port results matched for 1,300 queue
  states after that update. In the Pyre Light timeout replay, the opening
  transmission continues, shutdown
  speech and the timeout announcement play, and the queued Autopilot
  announcement and a submission after the timeout are dropped.
- The DOS enemy power-up notification goes from 0x2820f through cockpit
  message 0x1a at 0x42340 and into the shared queue. It waits behind active
  mission speech. In the Pyre Light replay the wake notice posts at about
  12.15 seconds and plays at 17.00 seconds when the opening transmission
  clears. The previous port attempted to play it at 12.08 seconds. The
  Enhanced replay still exercises its immediate alert.
- The local verification run completed all 250 selected OpenGL simulation and
  rendering sequences, including the five Bone Machine checks. The original
  executable comparison completed all 81 groups at seed 149, and the DOS
  objective sweep completed all 59 scenes with zero fallbacks.
- The large windows on the outer Cadet Training buildings use `S_BWINDA` and
  `S_BWINDB`. One facade sits roughly 46 cm ahead of its window mesh. A 60 cm
  render offset keeps that glass in front of the facade in both factions' lessons.
  Tests check glass visibility before and during a turn. Satellite View now moves
  the terrain and buildings on the same interpolated camera as the mechs. In the
  144 Hz sample on Iron Piston and Velvet Hammer, facade pixels move on all 25
  successive frame transitions. The v2.55 captures changed on two and four,
  respectively. The regression checks pass on local OpenGL and Adreno Vulkan.
- Configurable `INPUT.MAP` targeting now uses the same selector as `GAMEKEY.MAP`.
  The shared path follows the DOS thing checks at 0x2a460 and the nearest-enemy
  walk at 0x2acf0, including the 1,750 m limit for the nearest-enemy action.
  The replay selects a waypoint, cycles combat targets, takes the nearest enemy,
  requests a friendly target, reselects a waypoint, and resets the selector. The
  previous input path diverges on six of those actions because it retains the
  old waypoint. Both paths now agree at all seven checkpoints.
- Movement integrates signed 16.16 world velocity in fixed game ticks and rounds each displacement
  down to whole centimetres before updating heading (0x26ada–0x275b0). Using the captured controller
  state, pre-contact velocity and displacement matched in 3,099 walking and coasting frames from
  HEIDSCN1 and YELLSCN1, with 245 heading changes committed after integration. The Nova's jump jet
  replay matched 49 lift updates and 79 updates with a directional jet or turn. A turn suppressed
  thrust until the command cleared, even as the leg servo continued turning. Fuel burn, refill and
  jet heat use the frame's actual tick count (0x27be8–0x27c7d).
- Differential tests run the original machine code for horizontal and vertical integration and for
  terrain and unit responses. Live DOS inputs reproduced 297 terrain face rebound velocities and
  218 residual displacements (0x1fee6 and 0x20013) and 36 unit projections and rebounds from training
  (0x2043a). These comparisons feed in the original collision inputs. The port's full contact path
  also tests the projected position a second time and handles contacts reported by earlier movers
  (0x20141 and 0x27109).
- All 50 differential groups passed on seeds 47 and 149. The mission sweeps completed all 59 DOS
  and 54 Enhanced scenes under AddressSanitizer and UndefinedBehaviorSanitizer with zero fallbacks.
  Four Vulkan smoke sequences passed. OpenGL passed 273 of 300 sequences. The 27 failures include
  the previous 23 and four training contact checks: the TNJ1 slide at 30 fps, the TNJ1 frame-rate
  comparison, the TNJ6 slide, and the contact retest comparison between editions.

### Runtime scenery normalization and training state

- The spin task (0x1b55b) takes the elapsed whole ticks since its last run, divides by the task period
  in 16.16, and multiplies each encoded angle by that fraction. It calls the same local matrix update
  (0x1e140) as the rotating joints. In HEIDSCN1, the CINDWLD1 spinner starts with a countdown of 138
  and consumes the first shared normalization period before any unit does. In a replay using the
  original update ticks and observed phase at each reset, all 687 local matrices and countdowns
  matched, including six normalizations. At tick 2,766 the original updated a player joint before
  the scenery task, as the port does.
- In the TNJ1SCN1 DOSBox trace, the instructor receives the player's target reference during startup
  (0x2421f) and then enters attack through an AI rule (0x21750). DOS target search excludes neutral
  candidates (0x22fc1), and an observer with neutral alliance can still select another side. Committing
  the rule clears the saved state at 0x2333f. The script returns the instructor to idle just after its
  startup (0x23c48). The port allows that search and clears the saved state at the rule transition.
  Attack exit clears the steering and both aiming inputs (0x22b0d). The instructor now coasts west
  without turning and the two units reach the recorded collision positions at tick 2411.

### Titanium archive coverage

- The Titanium archive contains 133 MEK records with eight zero bytes after the 50-byte name. All 133
  round-trip byte for byte with the new parser. Using the raw Titanium archive and the same 54 base-game
  scenes as the Enhanced objective sweep, 51 scenes completed without fallbacks, up from 13 with the old
  parser. The follow-up below covers the last three failures in that sweep.
- The 8-bit and 16-bit Titanium discs ship separate Battle binaries with identical combat fields in their
  66 weapon rows. The checks compared ten fields per row against each binary, including fixed-point heat,
  damage, speed, ammunition, refire, projectile interval, and lifetime. The table starts at file offset
  `0xb4ff0` in the 8-bit DLL and `0xb51f8` in the 16-bit DLL. The Mercenaries runtime has a different table
  and a different numeric representation.
- The 8-bit Titanium launcher loads `BATTLE.DLL`. The unpacked 16-bit launcher loads `MERCSW.DLL`
  at `0x401560`. Rendition uses the 16-bit profile. Both original Titanium mission archives have an
  `MWK` directory, and the 16-bit archive has extended explosion frames including `A9EXBR32`.
  Optional Titanium textures on the Enhanced renderer leave its combat profile intact. Graphics
  changes during a mission retain its combat profile. Sound and effect slots follow the game data.
  The Battle controller accumulates whole ticks at `0x100612a4`, using the timer divisor registered at
  `0x1000c909`. The isolated Battle firing loop matched 136 release-count, carry, and heat cases
  with the projectile creation callback stubbed. Live Windows AI and projectile behavior still need
  a paired mission capture. The `MERCSW.DLL` firing loop at `0x1006c455` also adds the whole frame
  ticks. `tools/audit/windiff.py` checks 13 fields per weapon against both tables and compares the
  two firing loops with a stub for projectile creation.

### Verification

- The DOS sweep completed 59 of 59 scenes under AddressSanitizer and UndefinedBehaviorSanitizer with
  zero fallbacks. All 50 executable comparison groups passed. OpenGL passed 296 of the 300 existing
  sequences, and the new instructor state regression passed separately. The four remaining failures
  all cover instructor contact trajectories and timing. The Vulkan selection passed all 24 checks,
  including all 17 Titanium, Rendition and texture switching checks.

### DOS startup and training contact

- The Watcom generator starts at seed zero (0x49fe0). DOS caches its first 127 values and cycles through
  them (0x4a070). In TNJ1SCN1 the player and instructor drew entries 0 and 2 for startup. Their startup
  sounds drew entries 1 and 3 through 0x40d50. The instructor's initial target-state timer, flank choice,
  and flank side drew entries 4–6. The port shares this sequence between startup, AI and missile
  offsets. Damage and effects still have their own generators in the port.
- The original waits until the tick after `0x444 + rand(0x16c)` (0x2817c and 0x2823a). The player made
  its first draw at ticks 167–171 in TNJ1SCN1, TNJ6SCN1, and GOLDSCN1. The port uses tick 168 as the
  initial controller reference. A restart counts from the current game tick. Fixed turrets use the
  same deadline rule (0x2ee85) and consume no startup sound draw. Their reset state passes through
  0x2eed2 even during a REST order. Both Sable Flame dropships make their initial timer draws at
  tick 225. The stationary player's fall and landing also agree frame by frame through tick 674.
- In TNJ1SCN1, the original instructor moved 91 cm west before the player's throttle command at tick
  1750. During contact the Firemoth slid west and pushed the instructor north. In TNJ6SCN1, the Mad Dog
  slid east. The training regressions check these directions, timing, recoil, and armour against the
  instructor's current position. The port limits the DOS update rate to 30 Hz above that display rate
  so both units use the same interval for centimetre rounding and reciprocal contacts.
- The 301 OpenGL sequences passed across the full run and focused reruns. Three Vulkan training
  sequences passed. The 51 executable comparison groups passed, including two complete wraps of the
  DOS random table. The sanitized DOS mission sweep completed all 59 scenes without fallbacks. Its
  scripted player now checks for protected structures behind the target before firing. This keeps
  missed shots from destroying Sable Flame's Sensor Array Dome during the sweep.

### Mission animation order and volley warnings

- The DOSBox traces in HEIDSCN1, TEALSCN1, YELLSCN1, GOLDSCN1, AQUASCN1, CYANSCN1 and
  PLUMSCN1 show the animated AI units in reverse creation order, then the player joints. Golden Spade and Aquiline Fire show several mech skeletons in the same frame.
  The debris pass follows the unit controllers and precedes the scenery task pass.
- Blade Splint's helicopter has three circling tasks on one node. The native task list applies
  its three TSK rotations in reverse record order. All three decrement the same node countdown.
  Circling now follows the DOS simulation frame schedule and rounds each movement step to whole
  centimetres. As a result the searchlight discs' cumulative drift depends on the frame schedule.
- The native debris pass (0x15da2 → 0x2b740 → 0x2b930) rotates active chunks before scenery (0x15da7).
  The port seeds pooled chunks from the type-11 XPLO allocations and keeps their countdowns across
  reuse. A replay of the captured input angles, starting matrices and phase matched 9,748 circling
  updates in Blade Splint and 17,295 chunk rotations across Aquiline Fire, Golden Spade and
  Plum Wine. The replay checks the rotation, countdown and next phase. It excludes the first
  observation of each matrix and any update without a usable previous snapshot.
- Native combat traces in Aquiline Fire and Golden Spade captured flank manoeuvres and live
  volleys. The warning code (0x2e450) rolls before it tests the weapon and reads its target
  reference at the start of the volley. The port now also consumes this draw for ineligible
  weapons or recipients. The executable comparison varied pilot skill, weapon and recipient,
  including handoffs between two units and a missing recipient.


- The DOS Gaussian table (0x49fe0 and 0x4a0b0), initial debris velocity and spin (0x2b3f0),
  and airborne and landing updates (0x2b930) have executable comparisons. The body pass runs
  in physics-slot order. A detached part starts from its world orientation at the break.
- Damage uses the shared DOS uniform stream. The executable comparison checks draw order for
  centre-torso hits and penetrations. The fire decision reads horizontal range (0x2a43d) and
  checks the torso's forward hemisphere before tracing line of fire (0x2bf20).
- In Bronze Anvil, native gunships enter manoeuvre 12 while attacking the moving convoy.
  The first gunship takes the high helicopter listed first in BRONALY1. The port had chosen a
  lower, closer helicopter and calculated pitch from the ground. The regression checks the
  target assignment, changing pitch from flight altitude, and the start of circling.

### Missile lock and weapon selection

- The DOS player and AI lock check shares the original whole-centimetre squared range and
  16.16 bearing and elevation calculations (0x52ea0 and 0x2ab60). Executable comparisons cover
  each guided weapon, both range boundaries, and one increment to either side of the 16-degree cone.
- After a successful weapon selection, the executable checks the guided flag, rolls for an
  immediate lock when the pilot's range byte is at most four, then plays ENEMYFIR for a player
  target (0x2ea63–0x2eae8). The comparison checks the lock bit, warning, and random cursor.
  The caller replaces the temporary pitch additions for weapon IDs 0 and 4 at 0x2e971.
- DOS AI sets the trigger during the decision (0x2e860). The controller dispatches weapons
  during the same update (0x27812 then 0x27836, and 0x2ed2e then 0x2ed44). The port follows that
  order, including ongoing volleys whose target has disappeared. Native frame snapshots show unit
  movement in the first callback pass (0x15d84 → 0x24810), projectile flight at 0x15d8e, and the
  controller in the second callback pass (0x15d9d → 0x24860). The port follows this order and
  evaluates objectives after combat. Shots launched during the controller pass first move on the
  following update.
  When an AI fires, the eye and mounts are resolved from the updated root and servos with the
  previous animation key still active. The rendered pose advances later in the animation pass.

### Live route, contact, and sound comparisons

- Captured DOS frame schedules in Bronze Anvil cover circling and pursuit for both gunships at
  their recorded 30 m and 45 m flight heights. The one-track CHPRANIM sequences have zero pose
  deltas and carry the `0x10` key flag that selects the 91-tick drive servo (0x1b0d5 and 0x27fdf).
  With those keys running, the first pass reduced the horizontal differences to 5.69 m and
  3.12 m. The current controller starts the player first and interleaves one order assignment
  per leader visit with the remaining startup draws. With movement using the previous controller
  inputs, the maximum differences are 1 cm and 5 cm over 327 combined samples. The original
  only permits a level-one class-1 mech to charge after running out of weapons (0x2c72f and
  0x2c56c). Aircraft and vehicles now take the native retreat branch after the same random draws.
- The DOS drive servo uses the previous throttle value (0x27ecf), then movement updates the
  speed and throttle servos (0x26a51 and 0x26a5c). Gait selection also reads the previous throttle,
  and steering reads the previous speed (0x27ce3). Power-up retains the steering input while
  clearing the leg servo demand. Active movement starts on the update after the startup transition.
  The drive comparison matches 3,000 consecutive native frame steps across seven nonzero tick
  intervals. With this order, TNJ6's player and instructor match all 543 horizontal positions on
  the captured schedule. The controller's separate contact-state check (0x1fd0c) applies to both
  player and AI movement. Powered-down targets remain in the scan.
- The TNJ1 replay from the stock mission matches all 597 horizontal player positions. The
  instructor's maximum horizontal difference is 1 cm. It begins startup on the second controller
  visit, and the estimated boot interval accounts for time already on the mission clock.
- In Silver Staff the Chemical Plant's class-7 scenery starts with the last model in each
  object's detail chain (0x383bb). The world bounding sphere is valid from load. The selected
  model's face vertices remain local until it enters the camera's view (0x3f500 and 0x3ce25).
  Native movement queries through the plant returned clear while it was beyond the view range.
  The port keeps those initial faces until the camera is in range, then retains the posed faces.
  On the 359-frame replay the Gargoyle followed the route to within 1 cm and the Dire Wolf
  matched every recorded horizontal position. A nearby player still hits the plant's posed wall.
- An isolated replay of 78 recorded player contacts used the original attempted displacement
  and the recorded target position on each frame. The port reproduced the selected contact
  and final horizontal position to the centimetre in all 78 cases. The full-run divergence
  remains with the state feeding the contact calculation or with cases outside that sample.
- The DOS polygon crossing divides the full signed 64-bit edge product
  before comparing it with the contact coordinate (0x1cb57 and 0x1cb59).
  For a projected edge from (0, 0) to (8193, 8192), the intersection at
  row 8191 rounds down to column 8191. The port's float product had
  rounded it up to 8192, accepting a projectile one centimetre outside
  the triangle. The DOS ground and projectile face queries now use the
  integer quotient. The six added edge cases exercise both windings and
  the neighbouring columns. The expanded native comparison passes
  12,473 face, contact and projectile checks across two seeds.
- Under the irregular Golden Spade update schedule, DOS samples the
  keyboard turn after movement (0x27d70). The movement at tick 3938
  therefore consumes the demand generated on the preceding 11-tick
  update. The port previously used the current 20-tick interval for
  the keyboard ramp, requesting −240 instead of −132 and changing
  the initial heading by an extra 0.238°. Reusing the preceding
  interval matches all 22 sampled fixed-point headings, including
  the held turn and the final movement before releasing the key.
  In the longer paired replays using the same irregular schedule,
  Golden Spade and Aquiline Fire each match all 698 paired positions
  and headings through tick 10435. The height comparison accounts for
  the Mad Dog's 550 cm offset from the feet to the DOS object centre.
  Their combat draws also match through that tick, 3,923 in Golden
  Spade and 984 in Aquiline Fire. The earlier Golden Spade replay
  diverged at draw 1,539.
  Two additional Mad Dog replays use the same cadence in Sable Flame
  and Umber Wall. Each matches all 698 positions and headings through
  tick 10435, including autopilot departure, manual turns and weapon
  fire. The combat stream matches all 100 draws in Sable Flame and
  all 207 in Umber Wall.
  The separate full Sable Flame autopilot replay with a stock Timber
  Wolf matches all 1,448 combat draws through tick 32748 and stops at
  the recorded coordinates (−46103, 48560).
  The post-change executable comparison passes all 84 groups and
  53,815 assertions with seed 593. The production OpenGL build also
  passes the Sable Flame third-wave and Umber Wall Star 2 regressions,
  plus all five Bone Machine sequences.
- Native traces recorded positional sound draws between startup and live AI decisions.
  The positional wrapper (0x40bc0 → 0x40c90) draws a pitch for in-range events before sample
  allocation, even when allocation fails. The one-shot mixer (0x409b0) uses the configured
  sample rate. Scenery loops use the drawn rate after acquiring a channel (0x41016).
  The executable comparisons check gain, pan, propagation delay, rate selection, and the
  shared random cursor. Startup cues follow the timer draw and advance the cursor only in range.
  Footstep events survive from the previous animation task until the controller consumes them
  after weapon dispatch (0x27b5d → 0x1f4f0). The player's gait cue uses the sequence then playing.
  The load-time placement pass leaves DOS sound tasks unstarted. The scenery pass visits each
  placed object in load order (0x35f90) and runs its newest task first (0x17310). In Bronze Anvil,
  the parent path has already placed the helicopter inside audible range at tick 168. The dropship's
  sound task on the moving node reads its position before the path advances. The same ordering
  preserves the final dropship cue in the driven Firemoth replay.
- The original SFLX decoder at 0x41854 and the port produced identical lengths
  and PCM bytes for all 337 SFLX records in the DOS archive and all 51 loose
  `KEATING` clips, totalling 19,780,736 samples with fresh decoder state for
  each clip. All 388 clips begin with a self-contained mode-0 block, so
  their output is independent of the preceding clip's decoder history.
  The other 28 non-empty sound records in the archive are RIFF files. The original loader also rejects those headers at 0x402a3, which
  requires `SFLX`. Live captures in Pyre Light, Maroon Flower and the first
  Cadet Training lesson passed 11,025 Hz to the DOS sample driver. The
  Pyre Light opening line supplied all 177,152 samples to that driver.
  With DOSBox's adaptive host mixer running, one virtual PIC-time trace
  reported completion in 15.246 seconds. Its emulated 1,024-byte Sound
  Blaster blocks arrived every 43.954 ms on average. The mixer adjusts
  sample production per emulated tick to keep the host audio buffer fed.
  With the host callback disabled, traces at both 22,050 and 44,100 Hz
  output measure 46.439 ms per block, matching 1,024 stereo bytes at
  11,025 Hz. The mission retires the opening clip after 16.090 virtual
  seconds and starts the next entry on the same update (tick 3092).
  The expected PCM duration is 16.068 seconds. The port consumes the
  same samples in 16.007 host seconds on SDL's dummy audio device.
  On the recorded DOS update schedule using the port's PCM sample clock,
  Autopilot starts on tick 3087, one update earlier. In the DOS trace,
  346 complete DMA periods elapse between the first interrupt after
  the line was queued and the interrupt that lets the dispatcher
  retire it. In Maroon Flower the 188,416-sample opening line takes
  368 complete periods after that first interrupt. Its next line
  starts at tick 3281 in both DOS and the port on the recorded update
  schedule. The first Jade Falcon Cadet Training instructor clip
  supplies 451,840 samples (40.983 seconds of PCM) and retires after
  41.014 virtual seconds. The queued Autopilot line starts at tick
  7833 in DOS and tick 7828 in the matched port replay. These comparisons
  isolate a handoff timing gap with the correct samples and rate.
- DOS registers the sample completion callback at 0x40420. That callback
  reuses the Miles sample handle for an Autopilot suffix (0x4058a) and
  clears the radio handle after the final part (0x405b5). The game retires
  the entry and starts the next one when its dispatcher sees the cleared
  handle (0x41dd0). With a fixed Sound Blaster 16 mixer clock, both branches
  of the callback ran within 5 ms of a DMA interrupt. The dispatcher
  visited 0.27 to 51.46 virtual ms after the callback across the two
  Pyre Light replays.
  With DOSBox configured for 100,000 cycles, the two queued Autopilot
  announcements switch to each of their parts at mission ticks 3091,
  3306, 3468 and 3687. The frame-dispatched port on the same PCM-clock
  replay started them at 3086, 3301, 3463 and 3677. At 40,000 cycles, the
  corresponding DOS ticks are 3115, 3350, 3513 and 3736, while the port
  started at 3103, 3315, 3479 and 3702. A constant adjustment to the
  reported duration would not reproduce both cadences. A follow-up trace
  separates the callback's reservation from the game thread's first feed.
  Pyre Light reserves the first Autopilot suffix at tick 3307. Temporarily
  withholding the call from 0x43e56 leaves the same handle reserved until
  the feed resumes at tick 3673. No later radio entry passes it. The port
  now reserves the channel in its mixer callback and feeds the suffix on
  the next game update. A direct mixer check exercises the held channel,
  resumed audio, and cancellation before the first feed. The stalled
  Pyre Light regression verifies that the next mission line waits for
  the suffix to finish.
- The DOS main loop services the audio handles at 0x15dc6 before
  dispatching a new radio line at 0x15dcb. The first Pyre Light line
  reserves its handle on tick 161 and feeds on tick 168 at 100,000
  cycles, and reserves at tick 170 and feeds at tick 185 at 40,000
  cycles. The port now runs the dispatcher on simulation updates
  after the feed and keeps a newly reserved head silent until the next
  feed, for both archived and loose-file speech.
- The card interrupt flips the active half in `SB16.DIG` (0x716). Miles
  registers a separate 200 Hz service timer (0x75a8f and 0x7a08d). It polls
  the new half index every 5 ms and refills the opposite half only when
  the index changes (0x792d0). With controlled 512-frame half switches,
  the original routine refilled at 5, 50 and 95 ms for a three-block sample.
  Its completion callback ran on the 95 ms visit. The final half reached
  playback at 139.32 ms on that schedule. The driver asked the card to stop
  after three consecutive refills with no active sample. The game channel
  retires at the refill before the newly filled half plays. The completion
  and idle drain agree across 64 controlled DMA start phases.
  The port now fills alternating 512-frame buffers on those nominal 5 ms
  polls, measured on the audio sample clock. It drains the current half at
  the end of idle playback and cancels the pending pause if a new sound
  starts first. Across 96 controlled schedules it matched 1,871 refills,
  288 original completion callbacks and 8,421,768 ordered channel values,
  including 32 restarts while a card pause was pending. A separate feeder
  comparison matched 36 Autopilot pairs across 1,600 refills and 6,519,278
  channel values. The stock `TRN1_02S` Cadet Training clip matched another
  234 refills and 960,524 channel values. In a live Pyre Light recording
  with a stalled game update, all 89,600 frames of the Autopilot pair match.
  Two live Warhawk recordings also retain four motor copies on the initial
  twist and five on reversal. All 345 OpenGL and 30 focused Vulkan replays
  passed. Absolute phase alignment between SDL and a physical Sound
  Blaster remains unverified.
- DOS 0x40c50 immediately reserves a fixed-pan effect channel. The
  0x407b0 world feeder submits its first buffer, starts DMA if needed,
  and reuses the requested pan on later buffers. A controlled cue at
  tick 168 started DMA on the feeder visit at tick 182. The port uses
  that ordering for indexed DOS cues and skips them on input-only
  updates. Across 72 requests for the stock menu click, startup cue
  and torso motor at three pans and levels, the port matched 2,550
  original DMA refills and 11,057,292 ordered channel values, including
  12 restarts during a pending card pause. Two SDL disk captures each
  recorded 7,168 silent frames before the world feed and then matched
  all 28,672 stereo frames of the two clips at pans 15 and 111 combined.
- DOS pause at 0x43f70 ends effects and scenery at 0x40d70 and holds
  the active speech sample at 0x421c0. The Miles timer keeps running,
  so the bytes already in the two DMA halves finish during the pause.
  The scenery task starts its own sample again at 0x41048. With the
  stock menu click midway through its first audible half, the original
  played 3,320 non-silent stereo frames during pause and was silent
  on resume. The port previously played all 3,320 after resuming. It now
  matches the native stream through pause and resume. Sixteen additional
  schedules with stock speech and a resident scenery loop matched 145
  DMA refills and 609,862 ordered channel values across short pauses
  and pauses long enough for the card to stop.
  The packed five-byte input records at 0x9dca4 map `PAUSE_GAME` to
  action 0x4f and `EXIT_SIM` to 0x50. The latter sets the final-update
  exit flag directly at 0x46092. Action 0x4f runs 0x46ac0, which draws
  the stock PAUSED sprite, requests 0xc6 at level 100, feeds audio on
  each input poll, then requests 0xf1 at level 50. Each request draws
  from the random stream, and 0x409b0 selects the configured sample
  rate. The pause frees the links beyond the first waiting radio line,
  which 0x41dd0 can still dispatch after the active head completes.
  Submitting a nonempty buffer while speech is held can restart its
  Miles sample. Both already-filled buffers keep the sample held, and
  a zero-length end marker leaves the sample's status intact. The
  port reproduces those transitions. Sixteen active Pause schedules
  matched 336 original DMA refills and 1,356,218 ordered channel values.
  The 320×200 banner uses the original integer placement at (126, 51),
  one row below the previous result. Its 739 pixels and the 2,918 pixels
  at each higher fixed resolution match the original sprite placement.
- Capturing the original stereo DMA bytes separately from the
  callbacks shows which differences reach the audio output. In the
  40,000-cycle Pyre Light run the opening transmission and Autopilot
  head are separated by 1,024 silent frames. The engaged suffix follows
  its head after 512 silent frames, and the disengaged suffix follows
  its head with no intervening frames. In the 100,000-cycle run the
  opening, Autopilot head and engaged suffix are contiguous. There is
  no fixed inter-clip silence to copy across the two cadences.
  In both runs, all eight observed speech completion callbacks follow
  the interrupt two DMA blocks before the block containing the final
  sample. Each block contains 512 stereo frames at 11,025 Hz. The
  callback follows that interrupt by 0.32 to 4.95 ms.
  Across the same eight clips the first feed precedes the IRQ that
  generates the first block, with the clip starting at offset zero
  in that block. Its PCM reaches the DMA output two blocks later.
  The port now renders the DOS digital voices in 512-frame blocks at
  11,025 Hz, reports completion as it fills a block, and outputs the
  preceding block. It interpolates between source samples at the SDL
  stream rate. Replaying the captured feed schedule through this mixer
  matches 854,784 stereo sample bytes across both runs, including the
  silence between lines, and reproduces all eight completion events.
  The live block clock follows the host stream. The DOS interrupt
  phase relative to live game updates and host device latency can
  still differ from the captures.
- With Effects muted and Voice full, all 420,608 matched source frames
  from both raw DMA captures equal the original SFLX bytes centered
  at zero, scaled by 101/128 and rounded down to an 8-bit sample.
  The first 50,000 samples each of the half-volume Pyre Light and
  Jade Falcon Cadet Training recordings match the same calculation
  with 51/128. DOS 0x40ad6 rounds 100 times the Voice
  slider to the Miles level, and 0x79159 adds one to any nonzero level.
  DOS mission, instructor and cockpit speech use that gain. An isolated
  line rounds each signed sample down at the digital output.
  A direct comparison of the port mixer with the captured DMA bytes
  matches all 520,608 speech samples in both stereo channels at full
  and half gain, up from 156,309 with the previous unrounded output.
  Changes to the Voice slider also reach speech already playing, as
  in DOS 0x42230.
- With overlapping digital voices, Miles accumulates the gain and pan
  contributions from 0x79110 at 16-bit precision (0x86572). It clips
  the sum to the signed 16-bit range and takes its high byte at
  0x8547b. The port applies that conversion before host interpolation
  and keeps external music outside the DOS digital accumulator.
  An executable comparison with those original routines matches all
  65,536 stereo output bytes across 64 cases with up to eight overlapping
  clips, including speech mixed with effects and saturation in both
  directions. These cases use the Sound Blaster's 11,025 Hz source rate.
- For pitched scenery loops, Miles 0x86974 selects input samples with a
  16.16 step and starts each transfer with a half-sample carry. The
  Sound Blaster 16 trace reads a tolerance of 655 in that fixed-point
  scale around unity. Rates within it advance one input sample per
  output sample. An executable comparison changes rate on each of
  12 consecutive blocks, covers one loop wrap and both near-unity
  cases, and matches all 12,288 stereo output bytes and all 12 source
  positions.
- DOS applies the Effects slider to the requested level at 0x40ad6,
  then clamps the result in Miles at 0x79110. The scenery loop rounds
  the scaled level before dividing by four at 0x40fcb. A positive
  one-shot request reserves a channel even when its scaled level is
  zero. The port reproduces these rules for indexed effects and
  scenery loops. An executable comparison matched 11,700 stereo
  checks against the native gain tables. Three Cadet Training
  collision cues at half Effects volume now match 0.55, 0.54 and 0.54
  in the port's gain trace. The previous build reported 0.50 each.
- DOS 0x41e50 tests bit 1 of the flags word at MW2SND.CFG +0x10
  independently of the Voice slider. With the bit set and raw Voice
  values 0 or 256, Pyre Light started sample 338 at tick 170 and held
  the speech channel while outputting silence. With that bit cleared
  and Voice at full, the same opening line reserved no speech handle.
  The DOS mixer and caption queue now follow the flag, and adjusting
  Voice in the menus synchronizes it with the new slider value.
- All 28 opening samples of Pyre Light's Autopilot Disengaged suffix
  match the unfaded source at the native gain. Applying the port's
  2.5 ms edge fade matches 12 of those samples and changes one by
  38 units on the 8-bit scale. The DOS mixer now plays the clip edges
  at the configured gain. A callback check exercises the transition
  from a silent head to a suffix and restores gain while it is active.
  The voice-flag candidate passes 30 focused OpenGL sequences, including
  all five Bone Machine cases and the Sable Flame third wave. Seven
  radio, training and menu checks also pass after removing the DOS fade.
- The DOS dispatcher (0x41dd0) retires an entry that fails to play and
  visits the next entry immediately. In Pyre Light a trace inserted an
  empty entry ahead of the two-part Autopilot announcement. DOS attempted
  both entries on tick 2928 and started Autopilot on that tick. The port
  now uses one ordered dispatcher for mission and cockpit speech and
  continues until a clip starts or the queue is empty.
- The DOS mixer (0x407b0) feeds a delayed positional one-shot on the first
  simulation update at or after its due tick. Nine executable comparisons
  cover updates just before, exactly at, and stepping past the deadline. The
  port reserves a channel on enqueue and now releases it to the mixer at that
  update. In the Pyre Light replay, two startup cues due at ticks 246 and 269
  start at ticks 252 and 280 on the 14-tick schedule, or at 246 and 269 when
  those updates are present. A direct mixer check confirms the reserved clip
  stays silent across audio callbacks until the update releases it.
  DOS 0x40831 pans the stored bearing against the current camera before each
  buffer feed. Miles accepts the first two buffers on consecutive updates,
  then accepts another when playback frees one. With the genuine motor
  record, the original applies pan 111 at the first feed and pan 15 after the
  simulated listener reverses for the end marker. The port now groups the
  decoded blocks the same way and samples the camera at each feed. In Pyre Light,
  holding Keypad 9 before the two startup sounds arrive changes their first
  and second pans from 22/22 and 15/15 to 89/91 and 62/63, respectively.
  The audio sweep passed 25 OpenGL sequences and the DOS shell audio check.
  The arrival, torso reversal, and camera listener checks passed on Vulkan.
- The Miles mixer holds its current buffer when the other half is empty
  (0x86b05). It resumes at the next sample after the game feeds that half.
  Its readiness check frees the old half only after the mixer switches
  (0x7a810), and its completion callback requires a zero-length end marker
  (0x86b25). The port now waits for those transitions. The original load,
  readiness, and digital mixing routines match 26 controlled runs with
  5,574 feed attempts, 7,008 mixed blocks, and 5,541,250 stereo values
  sampled at the original rate. The runs include the stock torso motor,
  late refills, different callback sizes, and a delayed end marker.
  Two 1× SDL disk captures before the change and two after it played four
  motor copies on the initial Warhawk twist and five on reversal.
  All 345 OpenGL replays and 29 selected Vulkan replays passed with this change.
- Archive and file-backed speech now use the same DOS feeder as positional
  effects. The original suffix callback marks the reused channel ready at
  0x4057d. Samples enter it on a later feeder visit (0x407b0), while the
  original handle remains busy for the radio dispatcher (0x41dd0). The
  port matched the original Autopilot head and suffix across 36 controlled
  schedules, with 1,835 hardware-sized blocks and 1,879,040 stereo values
  matching at the driver rate. In 116 blocks the channel was reserved for
  the suffix while the feeder had yet to supply its samples.
  All 51 loose KEATING clips also matched the original feeder, including
  channel retirement, across 11,803 blocks and 12,086,272 stereo values.
  In a live Pyre Light SDL capture, stalling the game thread for 2.8 seconds
  partway through the head produced 2.531 seconds between the clips. The
  previous port played them contiguously during the same forced stall.
  The 345 OpenGL and 29 focused Vulkan sequences passed, including the
  three shell checks run separately with a current shell binary.
- DOS digital audio now mixes at 11,025 Hz. Miles rounds each scaled channel
  contribution down (0x79218), sums the voices, clamps each channel to signed
  16-bit range, and takes its high byte with an unsigned bias (0x853d4).
  The port holds each DAC value for four 44.1 kHz output frames and adds CD
  music afterward. Pitched scenery loops use the original 16.16 step and
  half-sample starting phase at every 512-frame DMA boundary (0x86a0f and
  0x86aa4). That boundary follows the digital sample count across SDL callbacks.
  Across 144 schedules with up to 16 overlapping clips, all 1,179,648 test
  channel values match in native stereo order. The comparison covers
  clipping, pitched loops, volume, panning, and
  uneven SDL callback sizes. All 89,600 output frames of the Autopilot head
  and suffix in a live 44.1 kHz SDL capture match the original clip bytes
  scaled by 101/128 and quantized at the DAC.
  The original-controlled checks for all 51 loose instructor clips and 26
  positional feeding schedules also pass through the DAC path. The live
  Warhawk capture still plays four motor copies on the first twist and
  five on reversal. The 345 OpenGL and 29 focused Vulkan replays passed.
- `SB16.DIG` returns its format table at 0x40c. Its 8-bit stereo entry selects
  the normal channel order at 0x795c4, and the mixer writes the left byte
  before the right at 0x853d4. Low pan values favour the left speaker and high
  values favour the right. The port's DOS mixer now uses that mapping for
  positional and fixed-pan cues and scenery loops.
  The native positional call and feeder matched the port across 66 schedules
  using three original effects, for 2,990 DMA blocks and 3,061,760 ordered
  channel samples. Four menu clicks recorded through SDL also match the
  original byte pairs at both pan limits, for 57,344 output frames.
  All 345 OpenGL and 30 focused Vulkan replays passed, including the three
  3D audio checks in the OpenGL batch.
  [Creative Sound Blaster Hardware Programming Guide, Figure 3-3](https://pdos.csail.mit.edu/6.828/2018/readings/hardware/SoundBlaster.pdf)
- DOS initializes eight shared one-shot channels for effects and speech
  (0x43e13). The allocator (0x3ffc0) takes the first free channel or replaces
  the last lower-priority effect. Speech is protected from effects and can
  replace an effect when the pool is full. Scenery loops use their own eight
  channels. The port matched 2,000 channel choices against the original
  executable, including full pools, priority ties, and protected speech.

- The animation comparison ran 66,720 checks across all 38 original animation records. The
  DUMBANIM tracks have a loop flag without a matching marker. The executable returns key `-1`
  on that update (0x1b016–0x1b02b) and starts the track again on its next visit.
- The Golden Spade turret's live aim uses the target and turret object centres (0x2a210).
  DOS clears both servo demands while offline (0x2ee36 for turrets and 0x280af for mechs).
  Across 77 paired online turret samples, yaw and pitch differed by at most 0.31 and 0.004 degrees
  respectively. The projectile convergence ray still starts at the model's eye.
- The stationary Aquiline Fire capture puts the first hit on the player's Mad Dog at tick 2887
  (15.86 s). Replaying the same frame boundaries reproduces that tick. The sequence test uses
  the captured schedule for the first hit and six fixed rates for weapon reach, armour distribution,
  and time to destruction.
- All 306 OpenGL sequences passed, including the DOS shell audio and volume preview checks.
  The DOS objective sweep completed all 59 missions without fallbacks under AddressSanitizer and
  UndefinedBehaviorSanitizer. All 62 executable comparison groups and four focused software
  Vulkan sequences passed.

## Gameplay compatibility after v2.0

- In Armor Veil, forcing UserStar objective 12 on DOS tick 1106 wakes
  both Falcon DropShips. Tick 1120 assigns GOTO to both ships. Their
  waypoint references are 0x112 and 0x110, with authored owners 6 and
  7 respectively. The ships belong to stars 7 and 6. The controller
  rejects each foreign waypoint at 0x2a15a, leaving the navigation
  distance and throttle at zero. The port now keeps the GOTO state
  and applies the waypoint ownership check during movement. Both
  ships hold their original positions in the regression replay.
- DOS builds the player's weapon panel at 0x32580 and copies the
  weapon records back in panel order at 0x32971. Group fire visits
  each row left to right. The port uses that dispatch order while
  keeping the loadout slots used by the HUD and saved controls.
  At tick 3990 in Iron Piston the Mad Dog fires its left and right
  pulse lasers, then its left and right LRMs. The four launch
  positions agree with DOS. Through tick 4326 the Iron Piston
  and first Wolf Trial replays match all 216 and 449 random draws
  respectively, including missile spread and the ensuing splash.

- The DOS cockpit shares the heat bar warning labels with the other looks. A rendered sequence
  checks the label while shutdown is pending, after an override, and after cooling.
- The player's projectiles and convergence ray use a signed sphere projection for turret and
  dropship hulls. This lets shots reach off-centre pieces that the original carry rejection
  would skip. A live Sable Flame replay checks hits and destruction with the stock armour.
  Separate 100 m broadside runs with the stock Timber Wolf destroy the two DropShips at about
  36 and 20 seconds under sustained fire. Both runs breach an outer hull section before the
  centre fails. A controlled hit on the first Falcon DropShip in the original DOS mission
  confirms that a group-2 hull breach detaches the group-5 mesh and leaves the ship alive.
  The centre breach later detaches the main hull and destroys the ship. This comparison covers
  the damage routine and breakup order. The sustained-fire timings come from the port replays.
- AI steering retains its avoidance inputs between probes. A DOS ’Mech that keeps colliding
  with a steep terrain face steers along the face and slightly downhill to break the stall.
- The scenery selector matched the executable in 657 checks, including side culling, distance
  thresholds, and retention when culled. The player movement test retains the port's nearby
  wall collision so falling wrecks stop at walls behind the camera. Player projectile and
  aim rays test placed wall faces independently of the active camera.
- The 144 Hz control replay releases and presses a weapon-group trigger between adjacent
  simulation updates. The controller records the press separately from the held state,
  so the second PPC volley reaches the simulation and a short tap cannot leave repeat fire held.

### Edge-case follow-up after v2.1

- All 54 base-game scenes completed in the Enhanced and raw Titanium objective sweeps without
  fallbacks. In raw Titanium, the sweep pilot now reaches Bronze Anvil's live staff before combat
  and takes the Golden Spire firing position near the boundary. Maroon Flower's limousine
  clears the lamp at the final approach to Nav Omicron. Direct 3D routes can now steer along the
  face after repeated slow impacts, then resume steering toward the mission waypoint.
  This brought the raw archive baseline to 127 of 161 scenes before the mixed-archive fixes below.
- The checked-in Bronze Anvil frame schedule captures 327 horizontal positions from the original
  DOS game. The two aircraft were within 1.42 cm and 5 cm of those samples in the current replay.
- The executable's movement contact scan (0x200d0) and the port agreed on the first contact,
  projected position and rebound velocity in 480 overlapping-unit cases, including reciprocal
  contacts and destroyed candidates. The DOS mission AI was also swept for sustained stalls.
  The headless checks ran for up to 180 seconds in all 59 DOS scenes with passive and firing players.
  The only unit still requesting movement after ten seconds without travelling a metre was Rogue
  Chariot's second Kit Fox. Its stock KTF01AFU loadout has zero walking and jump movement points.
- In the nine-tick Silver Staff replay, the Warhammer leaves formation when its
  star assigns it the Rifleman sighting on tick 7845. The original assignment
  runs the FOLLOW exit at 0x22af9 through the transition at 0x232c0. Clearing
  the temporary formation waypoint restores the attack waypoint (116918,
  -6283), the Warhammer's turn and the Rifleman's firing roll on tick 11616.
  All 1,786 draws match through tick 11814.
- Later in that replay the fleeing unit keeps the signed heading from 0x2758d.
  The flee handler (0x2262d) turns the target bearing by 180 degrees, then
  0x229e0 corrects the steering error by one revolution. Using the display
  heading reversed the unit's turn on tick 15909. The unit collided early
  with the attacker and interrupted its firing check. With the original
  turn, all 855 sampled unit positions between ticks 15504 and 16350 match,
  as do all 3,727 draws through tick 16350, including the firing check on
  tick 16053.
- Destruction of the industrial equipment on tick 24738 allocates eight
  additional wreck nodes through 0x503cf. Each takes its normalization period
  from the shared animation phase. DOS then detaches the pieces in reverse
  order through 0x2b640. Advancing the phase at allocation and keeping each
  node's period preserves the Warhammer's hip normalization before it fires
  again on ticks 32208 and 32217. Without those allocations, the first shot's
  eye ray crosses the distant `S_BPRSRA` structure's sphere and moves gun
  convergence from 9,054 cm to 102,588 cm. The sequence checks both original
  convergence distances, 9,054 cm and 8,967 cm.
  At the second collapse, the existing node keeps the period assigned when
  its scene object was loaded. The additional nodes each advance the phase
  one allocation at a time, including all three siblings of the four-piece
  wreck. A pipe fragment begins with the original 112-update countdown.
  Its centre is 1 cm higher at tick 32433, so it rebounds on ticks 32442
  and 32451 after its first landing at 32397. Later, the Mad Dog switches
  to representation 1 when destroyed (0x2569b). Its detached leg starts
  at (100501, 297, −55784) in both versions. The original sphere extends
  197 cm below its centre for terrain checks. The distant representation
  used 162 cm and missed the rebound on tick 58542. The 325-second capture
  matches all 17,054 random draws with the original wreck representation.
- The original debris routine (0x2b930) agreed with the port's flight and landing updates on flat,
  upward-sloping and downward-sloping terrain. A separate regression checks that a limb's
  detachment uses the latest world transform after its root has moved. The live Aquiline Fire
  replay checks when the five wreck fragments appear and follows their initial flight over terrain.
- In live DOS-mode play, switching the player's target during an LRM volley preserves the volley
  target and changes the recipient of the warning on the next launch. Both Sable Flame dropships
  use their elevated eyes to converge PPC and laser fire onto the player in the live regression.

## DOS control bindings and throttle output

- MW2.EXE 0x4812c reads the first condition of a type 0 control as an axis.
  The lookups at 0x478a0 and 0x47950 accept zero-based axis and button
  numbers respectively. GIDDI lists vertical movement before horizontal.
  A numeric button qualifier after an axis uses the button table.
- FLTSTCK.DLL 0x104d4 and MSJSTICK.DLL 0x104f4 return button masks
  1, 2, 4 and 8 for the four individual switches. Flightstick order is
  Trigger, LeftBtn, RightBtn, MiddleBtn. SideWinder order is Trigger,
  RearBtn, TopBtn, BottomBtn. The stock maps and menu driver files
  were checked with a virtual SDL joystick. Across the seven stock
  input maps and five driver STD files, only the six Flightstick and
  two SideWinder conditions affected by the button order changed.
- After signed calibration at 0x10a00 and 0x10a30 respectively, the
  drivers clear the low 12 bits at 0x10508 and 0x10528. This operation
  precedes the sign from the map. For each driver, 25,393 of 65,536
  signed SDL throttle inputs differed before the fix. All now match
  the emulated conversion and output routines using the port's normalized
  input and 81920 scale. This comparison excludes hardware calibration.
- The control table at 0x9d1c4 routes previous_nav, reset_nav, autopilot
  and self_destruct to bytes +0x31, +0x32, +0x42 and +0x43 in the input
  block. The held weapon_fire_group binding feeds +0x27 at 0x5217c.
  The Pyre Light sequences dos_mapped_waypoints_and_group and
  dos_mapped_autopilot_and_self_destruct exercise these bindings with
  only the menu key defined in GAMEKEY.MAP.
- At 0x48ada DOS checks the previous state of each menu binding before
  combining new presses at 0x48aec. Enter takes priority over Escape at
  0x17da0. The input tests cover overlapping keyboard and mouse presses,
  simultaneous presses and buttons held while the menu opens.
  In dos_menu_overlapping_bindings, K backs out of Abort Mission
  and L closes the main menu while K remains held.

## Remaining comparisons

- **Live manoeuvre execution.** The first Umber Wall capture matched 520 horizontal positions
  from eight aircraft through tick 1122. In the longer capture, the player's 194-tick first
  movement hits the floor loudly enough for the positional landing cue `0xe6`. Its pitch draw
  precedes the player's startup timer in the original (0x40d5d before 0x2818c). The port now
  applies gravity on the first player movement and rolls the timer afterward. The two departing
  aircraft match all 112 earlier horizontal positions through tick 1994. The extended replay
  matches all 182 horizontal positions per aircraft through tick 5679 (31 seconds).
  A second Umber Wall capture covers the order to attack the
  hangar at tick 9310. The port had cleared the first order during the wingman's own update, then
  issued both orders again a frame late. The leader now synchronizes the whole star's node
  before assigning targets. Both gunships match all 128 horizontal positions through tick 10983.
  In Bronze Anvil, a passing helicopter pushed the player 2.8 m from the drop site
  during startup. DOS skips unit and scenery collision tests during startup (0x1fd15).
  With the player still at the drop site, both versions pass the tank's 10° firing check
  on tick 1937. Scenery path tasks now use whole DOS ticks and the leg controller uses the
  original fixed-point turn calculation (0x27d16–0x27d55). This keeps the Jenner on the
  recorded heading at the tick 2049 firing check and on the recorded horizontal route
  through tick 2315. On the circling update that rebuilds the route, DOS checks aim and weapon
  range using the new waypoint (0x23420 and 0x2d9e9). The port now does the same and resumes
  aiming at the helicopter on the following update. The first Gauss hit launches 16 fragments
  at tick 2765 (0x509d0, 0x512b3 and 0x51c50). Tanks now aim vertically from object centres
  and the first fragment bounces on tick 2839 in both versions. DOS class-5 aircraft already
  position their skeletons at flight altitude. At tick 2961, the original lead gunship's
  tail sphere centre was at Y=3293 cm. The port added another 3000 cm of MGEO height and
  put the hull in the trailing gunship's laser path. With aircraft height and projectile
  launch offsets corrected, the opening shots agree. When the first convoy helicopter is
  destroyed, DOS makes a star leader idle if a rule tells it to follow its own leader
  (0x2334f). The port now does the same, so the gunship wingman and the BattleMaster
  leader take the next convoy target at tick 4852, and the gunship leader takes it at tick
  4877. At tick 4827 the original allocates eight impact chunks before the five wreck
  fragments. The port used to reverse that order and give the chunks' velocities to the
  wreck. The DOS loader excludes the final placement vertex from the fragment geometry
  (0x500cc) and uses it to place the attached pieces (0x50423). Using those placements,
  the original fragment order, and the rotating sphere centres matches the recorded
  bounce sequence through tick 5784. Entering idle clears throttle immediately (0x22d44).
  The idle update preserves the remaining inputs (0x224d0), so the gunship carries its prior
  steering into the next assignment. It crosses the 350 m threshold and starts a new firing
  timer on the recorded tick 6060 (0x22c60). The port now compacts temporary waypoints in one
  mission-wide table, preserving the DOS rule that skips the entry after each deletion
  (0x233b0 and 0x29d10). Returning to formation after an attack also adds the temporary
  formation slot (0x235e0). On tick 8147 the trailing gunship retains the recorded circling
  waypoint after the route rebuild, and on tick 8173 its torso stays outside the 10° fire cone.
  DOS 0x2dbce preserves the last steering commands between probes when an obstacle is still
  remembered. This keeps the tank outside the firing cone at tick 9359. The extended replay
  matches all 3,632 draws through tick 14747 (81 seconds), including the player's destruction
  and the toe bounce on tick 10989. DOS detaches the arms from the current representation
  (0x2589d), then switches to model 1 for the rest of the wreck (0x2569b). The detachment
  visits newer children and older siblings before their parent (0x2b640).
- **Remaining pose comparisons.** The stationary Golden Spade replay matches the first 24 pooled
  fragments through tick 3422, including two reused body slots. In a second capture, DOS detaches
  the active cockpit arm mesh (0x1e850). Rotating its local collision sphere gives the recorded four
  bounces through tick 4075. Slug impacts emit four fragments on structures and eight on terrain
  (0x512dc). The replay matches the four body allocations at tick 4075. The port now calculates
  pooled fragment spheres on the scaled geometry, matching both native models' centres and radii.
- **Scenery detail changes in live play.** Starting south of the Chemical Plant and driving
  north in Silver Staff reproduces all 903 model selections through tick 3304 at 640 × 480,
  including seven switches from the second to the first model. A separate capture places the camera
  at depths 17,000 and 16,999 cm from three
  plant sections. DOS selects the second model at equality and the first one a centimetre closer.
  The port had used the rounded world-space bounding box midpoint, which put all three sections a
  centimetre farther away. The selector now transforms the original integer model centre into
  world space. The regression checks the silhouette on both sides of the boundary.
- **Cockpit displacement from hits and collisions.** The same drive exposed a separate camera gap.
  At tick 2282 DOS passes the incoming projectile velocity to the jolt routine
  (0x50ab7 → 0x28c70). At ticks 2296 and 2310 the camera moves 6 and then 10 cm
  along X, and 8 and then 13 cm along Z. The posed eye itself agrees with the port
  on those frames. The port now forwards incoming projectile directions and uses
  the integer camera servos at 0x3fc00 and 0x49b80 for DOS jolts. In the paired Sable
  Flame replay the first laser hits at tick 3444. The camera's centimetre offsets
  and pitch rounded to hundredths of a degree match all 13 active frames. The camera
  returns to its original position at tick 3640. The Silver Staff landing starts the camera
  task before it counts the landing frame. Its first transition is one frame sooner than
  a new hit's transition at the same cadence. A second Silver Staff drive reaches the plant
  wall on tick 2254 in both engines. DOS invokes the jolt with the face normal (0, 664, −65748)
  in 16.16 at 0x27313. The port now does the same in cockpit view on the first
  non-walkable wall contact above the DOS speed threshold. The wall jolt starts from the
  difference between the previous rendered camera and the current stride pose at the collision start. Camera
  position and pitch match the next 13 native frames and reset on tick 2436 even while
  the player is still pressing against the wall. Repeating the approach in external orbit
  suppresses the jolt. On returning to the cockpit at tick 2338, the next sustained contact
  starts it at tick 2352. The port uses the last camera mode and a separate DOS contact latch
  so the orbit contact does not consume the cockpit response. The first Jade cadet exercise's
  instructor slide straight along Z does not call the original jolt routine through tick 2663.
  Approaching the same instructor along X from (13200, 9500) triggers three jolts at ticks
  2044, 2240 and 2436. The unit collision test replaces the mover's attempted Z with the
  contacted unit's value before testing the jolt threshold. Sharing the wall contact latch with
  the unit path reproduces the three native impact positions. DOS seeds the jolt from the
  attached eye after applying the current stride's rotation deltas to the previous controller
  pose and before applying the rebound. The port now solves that intermediate pose, removing
  the 11 cm vertical difference from translating the final pose back to the collision start.
  All 28 sampled frames match the DOS camera position and pitch across the three contacts.
  The side contacts request sample 240 at centred pan with volumes 138, 135 and 135 before
  the mixer clamps them. The Silver Staff wall requests sample 200 at volume 101. The DOS
  port now uses the same contact latch and attempted speed for the cue and the camera.
- **External orbit camera.** DOS 0x39800 steps whole centimetres and 16.16-degree angles
  using 91-tick horizontal, 127-tick vertical and 36-tick angular servos. It rounds each
  horizontal projection to 19.13 before shifting to centimetres. These rules remove the
  drift from the float camera interpolation. A separate Silver Staff replay enters orbit
  on tick 2240 and zooms from 1,500 to 750 cm in the original five steps. Keypad 7 pans
  the camera by 28.6° by tick 2660. The port uses the DOS key ramp and normalizes each
  input against the 182 Hz clock before updating the track distance, height and bearing.
  All 47 orbit frames through tick 2884 match camera position to the centimetre, yaw to
  a tenth of a degree and pitch to a hundredth.
  The orbit floor at 0x39aba uses the highest surface at the camera's X and Z
  (0x1c240), with 500 cm of clearance over a positive height and 200 cm otherwise.
  It also leaves the last successful shape's normal in the shared collision
  state. The executable comparison covers overlapping surfaces in both orders,
  positive and negative terrain, and queries outside all shapes.
  The live distance, height and pan sinks (0x9daa4, 0x9db04 and 0x9d9c4) now
  run on the 182 Hz input clock. The original instructions at 0x39248 divide
  by 182, then take whole centimetres for distance and height and keep a
  16.16 angle for pan. At 120, 240 and 600 FPS, the tested 19 ms Z tap now
  moves the orbit 3 or 5 cm, and 55 ms Ctrl+Up and keypad 7 taps match the
  native nine- to eleven-tick increments. OpenGL and Vulkan match the
  captured Silver Staff orbit at its 14-tick cadence. The live optional
  `eyepoint_tilt` binding uses the same clock. Its DOS sink (0x9d944) retains
  0.070° or 0.117° for a three- or four-tick tap. It had dropped the tested
  19 ms tap at 120, 240 and 600 FPS. All twelve 14-tick replay samples match
  the original through an increase, release and reversal. DOS clears the
  ramp on reset before applying the held keys (0x48716). When the keys are
  idle, it accepts a stick sample only when its value has changed (0x48b35).
  The port follows this order. A virtual flight stick confirmed that the
  keyboard adjustment survives release, and the next stick change takes
  effect. The input-map regression covers active and inactive rules bound to
  the same axis control. A custom mouse tilt binding now gives the original
  4° and 8° at offsets of 128 and 256. An 8° demand raises the rendered view
  by 4° at the same camera position and yaw. The mapped and global resets
  recenter the assigned mouse axis. The other mouse axis retains its offset.
  The original allocates separate binding records at 0x47d80 that share
  the same control sink and remember their own previous readings. Two test
  bindings confirm that re-enabling a binding with an unchanged reading keeps
  the shared value. When two bindings change together, the later binding
  takes effect. The port matches that order for DOS external-camera tilt.
  The three orbit delta bindings use the same selection rules as DOS analog
  leg steering. A +0.25 axis produces 900 cm/s for distance and height and
  18°/s for pan in the original input routines. While a key owns a sink, it
  supplies the ramped value. The unchanged axis resumes on key release.
  The port had accepted these three mappings without moving the orbit.
  The live OpenGL comparison now moves each track offset by 4 cm per input
  tick and pans by about 0.099° per tick at 120 and 600 FPS. Recorded 14-tick
  frames apply the corresponding whole-frame steps and all three controls
  stop when the mouse returns to centre.
  The dedicated `eyepoint_pan_reset` and the `RESET_INPUTS` action at 0x466ef
  recenter the mapped pan axis before input sampling. The original pre-pass
  at 0x48970 clears the ramp, then reads the centred mouse or the unchanged
  stick. The original keeps the accumulated orbit angle. A held dedicated
  reset suppresses the axis in the control pass. With one axis binding a
  simultaneous pan key still supplies its first 0.105469°/s step. With two
  bindings the later reset clears that step. The port follows these rules
  and a reset leaves the unassigned mouse axis available to control height.
- **Keyboard control sinks.** The original routine at 0x486e0 updates a held key's signed
  16.16 velocity and value once per DOS game update. The DOS port now uses this step for
  torso pan and tilt, throttle, zoom and orbit tilt. A direct comparison ran 1,000 cases
  covering both keys, immediate reversal, clamps, and varying tick counts. The original torso
  tilt reaches 60° in either direction, giving 30° of cockpit pitch. The port matches all 98
  frames from a Jade training replay that holds tilt through both limits. All 13 camera samples
  from the stock Nova's aimed landing in Bronze Anvil match the original position and pitch.
  Free cockpit look uses elapsed display time.
  With the paced DOS simulation, a separate instructor-contact replay at 600 Hz matched all
  120 sampled 60 Hz game updates for the two mechs' movement and the player's health and combat counters.
  Holding both tilt directions in a separate replay matched position and pitch on all 106 shared updates.
- **Ejection camera.** DOS 0x39cc0 follows the posed eye horizontally and starts climbing
  on the first ejection update. It integrates a 16.16 acceleration of 15,520, truncates each
  height increment to whole centimetres and adds 300 times the ticks since ejection to the
  fixed-point yaw on each update. The start tick carries through mission failure. With
  ejection entry aligned on tick 1834, all 102 Yellow replay samples through tick 3096 match
  camera position to the centimetre, yaw to a tenth of a degree and the straight-down pitch
  on OpenGL and Vulkan. The latter part alternates 5-, 17-, 9- and 14-tick frames. The same
  stationary ejection at 60 and 600 display frames per second matches all 210 shared game
  updates, with constant camera values when multiple display frames share a game update.
  In the moving replay the controller enters the ejection state after movement on tick 1806.
  Drive demand clears for the next movement update, while the intact hull continues the
  normal deceleration and gait passes. The original skips grounded movement for state 4
  at 0x269c5. The camera dispatch at 0x2835c arms its deadline on the first visit and selects
  mode 4 on the following visit, at tick 1834. From camera entry the eye travels another
  130 cm on X and 384 cm on Z. The port matches all 26 sampled hull positions from
  ticks 1778 through 2128 and all 102 moving ejection camera frames through tick 3096.
  The moving replay also matches all 209 shared game updates at 60 and 600 display frames
  per second. In Bronze Anvil, the stock Nova loses jet thrust on the ejection tick (0x26d11),
  coasts upward, and lands as an intact hull. The ejection camera keeps climbing and the hull
  requests its positional landing cue. On both backends all 87 body samples and 80 camera and
  outcome samples agree. DOS sets the failure flag 910 ticks after arming the deadline, on
  tick 2996 in the Nova replay. At Yellow's changing cadence the flag first appears on tick
  2731, after a clear flag on tick 2717.
  When ejection begins from external orbit, DOS 0x39294 waits for the mission end flag
  before substituting automatic pan. The port had started panning on tick 1806, when the
  hull entered the ejected state. Waiting for the end flag matches all 12 orbit and all
  12 ejection samples in the paired replay through tick 1988 on both backends.
- **Mission-wide random ordering.** Startup, AI, damage, missile offsets and positional sounds
  use the DOS table. The original sets an absolute firing deadline when it assigns a target
  (`0x22c56`) and compares it with the current tick in `0x2e860`. The port used to shorten
  the delay by the assigning frame's tick count. With the same disabled mixer and frame schedule,
  Golden Spade agrees on all 594 recorded draws through tick 3572. DOS navigation calls the
  obstacle probe before writing new inputs (0x22560, 0x225c5, 0x225fb, 0x2264d), and a cached hit
  skips both writes. The second attacker now faces the captured 165.6° on tick 3572 and is
  within 1 cm of the recorded horizontal position. In a second stationary capture, the Warhawk
  aims vertically using the object centres (0x2a210) and traces its convergence ray from the
  posed eye. Applying the same elevation to DOS ’Mechs moves the first PPC hit to the recorded
  tick 2754, including its positional sound draw (0x40d5d). Losing the Mad Dog's arm on tick
  3337 runs the instrument damage routine three times, including for silent criticals. DOS draws
  24 values from the mission-wide table per call (0x32f70). The radar, viewport and target display
  reach levels 1, 1 and 2 respectively. The Golden Spade combat replays set the recorded normal
  combat options explicitly. Invulnerability inherited from an install fixture suppresses
  cockpit damage and changes subsequent random draws, volley timing and debris. A separate
  Cold Crescent capture forces both lower displays to level 1. It matches 26 draw values and 13
  visible static states in viewport-first order, including an empty target display (0x30860
  and 0x30220). The port rolls only on a
  simulation update, so extra display refreshes do not move the mission's random cursor.
  Splash damage and effect expiry count whole ticks
  (0x51684 / 0x51871), which retires the first PPC blast before tick 3364. Walking adds heat
  once per controller update (0x28070), so the Warhawk considers its PPCs at tick 3551.
  DOS rounds the displacement from the eye to the convergence point (0x1daa0) and applies half
  the aim pitch to the ’Mech's torso (0x27710). Both changes restore the Warhawk's LRM launch
  position and velocity at tick 3861. Its impact fragment bounces on the recorded tick 4633.
  DOS checks every held trigger when the last pulse leaves a repeating weapon (0x52595).
  At the end of the repeat wait it checks the selected slot and group triggers (0x523d9).
  This restores the Warhawk's pulse volley at ticks 5055 and 5071. Wreck effects run after the
  splash damage pass, and their small explosion roll starts on the destruction frame (0x28267).
  The two shots at tick 5246 hit detached parts. DOS adds the detached spheres to the shot list
  after their first body update (0x2b500). Each takes 16 damage points before breaking on the
  next hit that brings its health below zero (0x2b900). The other Warhawk clears throttle upon
  entering idle and coasts to the recorded position at tick 5841. This keeps it outside the
  structure explosion. The effect pass charges projectiles' impact chunks for their creation
  frame and frees expired chunk slots before the wreck controllers run (0x51ccd and 0x51684).
  This restores the rebound on tick 6104. The full 49-second replay matches all 2,935 draws
  through tick 8919.
  Stationary PINKSCN1, CYANSCN1 and UMBESCN1 captures match their recorded draws for roughly
  38 seconds each. The Aquiline Fire replay uses the boot interval already recorded in the
  DOS clock. Its second attacker reaches the recorded position at tick 3821 and enters the
  same footstep key. The port now moves the active collision pose before checking projectiles
  and avoidance. This restores the recorded avoidance turn at tick 5280. DOS uses the last
  object in the projectile's POLY record, so the machine-gun tracer launches at the muzzle
  and reaches the player on tick 6325. The DOS sphere test's carry check restores both left-arm
  impacts at ticks 6420 and 6432. The simultaneous pulse impacts at tick 6804 are covered by
  the longer Aquiline Fire replay below. In Silver Staff, the patroller starts
  sweeping to the native side (0x24779) and holds the recorded aim when switching from patrol to
  attack. Its replay matches 327 draws.
- **Opening replay coverage.** At 640 by 480, the port matches the tick, table index, raw draw
  and bound in 48 of 49 stationary DOS replay openings through tick 3108 (17.1 seconds). The
  v2.27 baseline matched 36. Of 48 completed extended captures, 43 match through tick 6984
  (38.4 seconds) and four match shorter captures. At v2.27 the same set had 26 full matches
  and four shorter matches. The current stationary run matches all 49 captures through two
  minutes or the end of the capture at 640 × 480, the DOS captures' VESA 0x101 mode.
  The stationary VGA 0x13 sweep also matches 48 of 49 captures through their last
  complete updates. For MAR2SCN1, the DOS run stops advancing after tick 3830 and
  the three recorded draws through tick 3811 match. The DOS collision pass uses
  the representations selected for rendering, so resolution affects the shot and
  movement traces. In the full VGA Silver Staff capture, the Wolf
  Timber Wolf's route differs by one centimetre at tick 5844 and by 48 cm at
  tick 15629. The drift puts its torso just beyond the 10° firing check. The
  scenario navigation query now uses the DOS integer bearing and distance
  (0x22512 and 0x2a670). The unit reaches the recorded route checkpoints and all
  4,848 draws match through tick 21804. In Arkham Bridge (GREESCN1), the collision rebuild now
  keeps the fresh bounds of exposed wrecks and carries forward their rendering
  selection state. This restores the clear autocannon firing line on tick 14204
  (0x2bf20), the structure impact on tick 14318, and the debris bounce on tick 14565
  (0x2ba36). All 4,465 draws match through tick 21823.
  In FUCHSCN1 the eastern turret again enters targeting during its startup
  update on tick 182, as in DOS. The original reserve groups stay in their
  hold orders on the opening updates. The limited-traverse branch (0x2ee08)
  uses the existing yaw demand, which starts at zero. This restores the
  original firing decision on tick 1652. The driven replay matches all 2,621
  draws through tick 14679. DOS chooses the avoidance side using a signed
  16.16 bearing error (0x2e060). The Summoner turns right at tick 21044 and
  matches the firing decision at tick 21120. The sighting check narrows GPS
  ranges to signed 16-bit metres (0x2242f). The Wolf Nova star retains its
  nav order during startup on tick 21158. The later VGA projectile hits
  the northwest turret's right gun on tick 21348 at its DOS pose and detail level.
  In a longer stationary SVGA capture at 14 ticks per update, the reserve
  Firemoth rubs against the firebase wall. The collision at 0x209a6–0x209b9
  uses the heading and torso twist from before the turn. Using the pose
  after the turn sent the hits on ticks 38696 and 38850 into the left arm
  instead of the left torso. The port now uses the previous pose and the
  original integer bearing for the damage location. The left arm breaches
  on tick 39032, and the replay matches all 12,026 draws through tick 39088.
  On tick 39088 the detached arm starts its two physics bodies in
  child-first order (0x2b640). The collision list retains the shapes'
  original order (0x20570 and 0x2b500). The Firemoth kicks body 2 on
  tick 39102 and body 1 on the retry. The port had kicked body 2 twice,
  leaving it in reach for two extra KICKCHNK cues on tick 39172.
  A second wall hit detaches the right arm on tick 41678. DOS detaches
  it inside the collision damage call (0x209f0), using the last placed
  hull. Detaching after updating the hull gave the two parts different
  kicks on tick 41692. Using the collision pose restores both kicks to
  body 0 and its bounce on tick 41860 (0x2ba36). When the Firemoth runs out
  of weapons, DOS clears the previous aiming and steering inputs (0x22b0d)
  and carries its current target into the flee state (0x2c8e2). Keeping
  the scenario target available to the flee controller restores the route
  past the firebase and the other units' recorded decisions. The 245-second
  replay then reaches the firebase objective change. DOS lets the
  unarmed Firemoth take the new order as a follower on tick 43274.
  The follower check at 0x244ac reads the AI record, while the leader
  check at 0x24505 uses the combat record. Preserving that eligibility
  assigns the reserve leader on tick 43288. On tick 43722 the port
  attempted to move the fixed northwest turret and kicked its loose weapon.
  Keeping the turret on its gun servos restores the original sound and
  firing sequence. All 14,501 draws match in the 245-second replay at
  14 ticks per update. The separate 120-second schedule with 19-tick
  updates after startup matches all 4,123 draws.
  Extending the 19-tick schedule at 320 × 200 exposed a false contact with
  the road's `S_BRADRD` sphere on tick 24787. DOS compares the whole-centimetre
  octagonal distance with the sum of the radii (0x20634). The Euclidean distance
  put the Summoner inside the sphere and ended its flank manoeuvre early.
  The original road crossing and subsequent controller decisions now match
  all 12,007 draws in the 245-second capture.
  DOS skips unit-class entries in the scenery pass (0x205b4). The
  executable comparison covers overlapping spheres, radius boundaries,
  coincident centres, and a unit-class entry ahead of a scenery entry.
  All 800 cases match the original contact selection, projected
  point and normal. The build without the class check differs in 147.
  A retry of native `MAR2SCN1` yielded a matching capture through tick 3830,
  where the DOS run hits invalid memory accesses. The fixture has an empty
  EN01STAR.BWD even though the scene targets that star. An earlier abort
  with that fixture hits an invalid scene node (0x5db1168 at 0x1f8a0) on
  tick 1764 with the VGA, SVGA and 1024 × 768 drivers. Supplying the
  populated Instant Action stars reproduces the same fault in all three
  modes. The DOS run writes the career file before the fault. At tick 1764,
  a test-only emulator probe lets the cleanup loop at 0x1fb6c treat its
  out-of-range list head as empty. The frame schedule, player route, random
  draws and hit trace match the unmodified run through that point. The
  original result writer then produces MW2CAR.CFG and MW2MSN.CFG.
  Both match the port byte for byte with the same configured stars and
  abort at 320 × 200, 640 × 480 and 1024 × 768. The port exits cleanly.
  In Scorching Sand the Jenners now apply the descent jet before
  writing the navigation inputs (0x2251b and 0x2dac0). The paired executable test covers both
  velocity thresholds, the altitude ceiling, and the held jet input. DOS terrain-height queries
  divide the signed plane offset before subtracting it from the vertex height (0x3a3aa). This
  restores the footsteps at tick 5673 and all 490 draws in Scorching Sand. In Aquiline Fire,
  fixed-point bearing and the arm-pitch convergence calculation (0x275eb) restore the near-edge
  pulse impact at tick 6167 and all 942 draws on this schedule. DOS updates AI
  landings on the first frame, before the startup rolls. Walkable-face touchdowns use incoming
  speed and ground sparks have a 10% sound chance (0x51585). The second Wolf Trial
  now plays opposing jump-jet cues on the controller update (0x27c15). The gait pauses on the
  same input before the next movement update (0x27c4e), restoring the footstep on tick 6091.
  NPC collisions are silent in DOS (0x2722e). Removing the two added clangs restores the projectile
  impact and the remaining rolls. The second Wolf Trial matches all 809 draws in this capture.
  On the longer schedule, the same trial exhausts the second Jenner's jet tank at tick 10043.
  Movement uses the previous input and fuel level (0x26d01). The controller spends the
  current frame's fuel before playing the jet cue (0x27be8). Separating the two updates
  also restores the landing cue at tick 10347. All 1,442 draws match through tick 10993.
  DOS also rounds opposing jet-steering input to 16.16 before multiplying by 180 (0x27ca9).
  In Scorching Sand this restores the Jenner collision. The DOS torso matrix (0x3b522, mode 1)
  applies pitch around the parent's X axis after setting torso yaw. It restores the pulse
  that strikes the player's right arm at tick 8466. All 881 draws match through tick 10993.
  The first Jade Falcon and Wolf training missions now match all 92 draws through 60 seconds.
  DOS clears the gait request from the shutdown branch (0x2809c), leaving the current key to
  finish while the instructor coasts. This restores the first stopping cue at tick 9473.
- **Longer stationary replays.** Common 60-second captures match in 36 scenarios.
  Recovered schedules match to 60 seconds in HEIDSCN1, JENNSCN1, IRENSCN1 and MAROSCN1.
  Some captures end before 60 seconds. Bronze Anvil matches all 2,847 draws on the
  common schedule. Its Gauss carrier keeps driving the detached mount's pitch before
  the debris update adds spin (0x276a9 and 0x2bb48). This restores the bounce at tick
  10993. The earlier variable-cadence Bronze Anvil capture reached 81 seconds.
  Golden Spade matches all 2,758 draws
  through tick 8922 on the common schedule.
  Aquiline Fire's native aim ray misses the Tombstone model in its selected scenery
  representation. The port now traces that representation for convergence and pitches the
  cockpit arms toward the convergence point. The detached arm inherits the live skeleton's
  rotation countdown and lands at tick 7022. The debris pass keeps a moving chunk after its
  effect expires (0x51742). Its body can still bounce and the next effect on that object
  can reuse its motion slot (0x2b310). This restores the bounce at tick 8751. Formation
  steering takes its waypoint from the leader's last placed pose (0x2b0b0). This restores
  the follower's stopping step at tick 9359. All 1,799 draws match through tick 10993.
  In Iren, an ammo bin plays its direct cue and starts its damaging effect
  before stripping the location (0x25bd9 and 0x25c37). The player then takes instrument
  damage and the critical loop checks its continuation (0x26553). All 1,931 draws match
  through tick 9910 on the first schedule and all 2,463 through tick 10993 on the recovered one.
- **Driven player replays.** The DOS keyboard leg input advances once per simulation update
  using that update's tick count (0x486e0). The first successive demands for a 14-tick update
  are 16.4%, 49.2% and full turn. With paired input updates, Cadet Training, the second Wolf
  Trial and Pyre Light reach the recorded horizontal positions at all four checkpoints through
  tick 4400, including a held turn, a firing interval and a stop. This checks the movement path.
  The MASC check now uses the mission clock and shared DOS random table (0x27f35), following
  the player's weapon update. The controller's gait cue uses the throttle that just advanced
  (0x1f4fd), while the animation task uses the previous request. The native MASC test run
  loaded Firemoth equipment with `MADDANIM`, as confirmed by the full animation key table.
  With the same equipment and animation in the port, all 35 draws agree through tick 4837.
  Loading the numeric Firemoth skeleton as well gives a full Firemoth replay. The controller
  applies the 50% increase to the signed drive demand before the next movement pass
  (0x28006). All 323 sampled positions match, including the landing at tick 5198.
  The same route matches all 78 draws with digital audio inactive and all 188 with the
  Sound Blaster driver active. Ambient tasks use the emitter's placed position from before
  the scene graph moves it (0x40e2a). The dropship loop plays its last update at tick 1694.
  The single-player entry point at 0x15c26 initializes the shared
  random table with seed zero. Three full 127-value cycles through
  0x4a070 yield no result of 12 with a limit of 60, the MASC
  malfunction condition at 0x27f5f. The port uses the same shared
  draw and the Firemoth holds boosted speed until the pilot switches
  MASC off. The differential test interleaves MASC and other
  controller rolls across two complete table cycles.
- **Movement during automatic heat shutdown.** DOS changes the controller state at
  0x2508c after movement. The next movement pass still uses the drive and throttle
  queued before the controller clears them at 0x280a1. The player and NPCs use
  the same power-state test for contacts at 0x1fd0c, so the Mad Dog stops
  rebounding against the hangar wall as soon as it shuts down. The Wolf Trial and
  Iron Piston each match all 380 sampled positions through tick 5488, including
  the shutdown at tick 5390, and match all 753 and 358 random draws respectively.
  The player controller reads walking heat from the throttle servo after movement
  (0x28070), including its decay while powered down. It clears the next gait
  request at 0x2809c and lets the current stride finish. That puts the footstep
  cues back in order. The full captured Iron Piston route matches all 598 samples
  and 684 draws. Mirror Cage matches all 556 samples and 412 draws.
  The offline controller clears reverse at 0x28141 after the queued move.
  Rogue Chariot's coast plays the stop cue on tick 8713 and matches all
  553 draws in the replay that changes to 19-tick updates mid-mission.
- **Cooling on the firing update.** DOS dispatches new weapon volleys at
  0x27836 before updating heat at 0x28160. The port now applies cooling after
  weapon dispatch and the player gait callback. The Heid Nova's cold firing
  update reaches 2.23 heat, and the reactor starts powering back up on tick
  6832. All 767 sampled positions and 665 draws match through tick 10906.
- **Weapon selection during startup.** DOS exits weapon dispatch at 0x52098
  when the reactor is offline. A press and release during power-up leaves the
  current weapon selected. This restores the selected pulse laser's last
  shot on tick 10136. Sable Flame and Armor Veil match all 767 positions
  plus their 260 and 982 draws respectively.
- **Bronze Anvil gunship range.** The circling manoeuvre supplies a waypoint
  to the torso-angle check, then 0x2e8f1 loads the actual target for weapon range
  and line of fire. The pursuing gunship restores its firing draw at tick 2954.
  The driven replay matches the first 1726 draws, through the approach and
  the next wave of fire.
- **Projectile damage to standing wrecks.** DOS 0x50a73 sends hits on the
  remaining parts through the regular damage and career path. A wreck can
  lose more parts before its remaining collision shapes are removed. The
  overheating Wolf Trial now matches all 1296 draws through tick 8540 and
  Golden Spade matches all 2988 through tick 7952.
- **Heat sinks and scenario order.** DOS starts the scenario at 25 C and
  uses the temperature at the point where it creates each mech (0x4ce31).
  Bronze Anvil puts the Mad Dog and enemy stars before its −80 C planet
  record, so the Mad Dog continues to sink 1200 fixed-point units per tick.
  Sable Flame loads the planet first and its Mad Dog sinks 2400. The port now
  follows the in-place include order for heat-sink initialization. The driven
  Bronze Anvil replay matches all 561 positions and 2693 draws through tick
  8022, including the heat shutdown and subsequent coast.
- **Weapon readiness at reactor startup.** At 0x28249 the DOS reactor comes
  online after that update's weapon pass. The following pass reads the
  trigger before advancing recycle states (0x52083, 0x523b5). In the final
  lessons for both clans the grouped press fires four ready guns while the
  LRMs finish rearming. The full driven replays match all 767 positions and
  285 Falcon and 455 Wolf random draws.
- **Queued volleys during shutdown.** The DOS controller clears pending shots
  at 0x28159 through 0x52020. Recycle timers still run. In Rogue Chariot the reactor
  restart no longer releases the remaining shots from the interrupted salvo.
  The driven replay matches all 767 positions and 521 random draws.
- **Debris from overheating.** The cook-off at 0x24f27 detaches damaged limbs
  during the controller pass. Their first movement runs at 0x15da2 on that
  update. In IRENSCN1 and JENNSCN1 the port launched limbs with the original
  positions, velocities and spin, but moved them one update late. Their first
  bounces now occur at ticks 7896 and 7448. Both driven routes match all 598
  positions and 2219 and 1216 random draws, respectively.
- **Stationary collision spheres.** DOS takes the midpoint of the integer
  model bounds at 0x37f60, then places it using the object transform.
  The port now does this for stationary type-6 shapes as well as moving
  ones. In TAN_SCN1 the dropship sphere and the player's first four contacts
  match the original. The driven replay matches all 552 horizontal poses and
  493 random draws. This brings the combat matrix to 44 of 44 exact through
  the captured horizontal routes, headings, and combat draws.
- **Reverse gait request.** The controller copies the input into the next
  gait request at 0x1f594. The animation pass uses the previous request
  (0x15d7f). In the first Falcon training lesson the input arrives just as
  the running Firemoth enters a new key at tick 3794. Its run-to-walk
  transition now waits for the recorded key at tick 3962. Scorching Sand,
  the first Falcon training lesson, KIM_SCN1 and MARYSCN1 match the full
  terrain replay through tick 9814.
- **Gait timing when firing jump jets.** The animation at 0x1ace4 uses the
  jet flag left by the previous update. The Nova in HEIDSCN1 takes its last
  running key at tick 2520 and holds that key when the jets begin to lift it.
  The port now does the same. The terrain replay matches all 689 horizontal
  poses and 460 random draws.
- **Wreck gait cues.** The offline controller clears the reverse input at
  0x28141 and requests a stop at 0x2809c. The sound selector at 0x1f4fd
  still reads the throttle servo's last position as the stride finishes.
  In Aquiline Fire the wreck requests cues 0x119 and 0x12e at ticks 6524
  and 6888. The terrain replays in AQUASCN1, AMY_SCN1 and GOLDSCN1 now
  match all 1184, 1365 and 3563 random draws, respectively.
- **Terrain plane height.** DOS 0x1c090 and 0x3a3aa use the fixed-point
  polygon normal for the height query. The port now reads that normal
  directly. This resolves the one-centimetre differences in the sampled
  MARYSCN1, TAN_SCN1 and CINDSCN1 routes.
- **Corner recovery after an ordinary rebound.** Bouk Obelisk's brief
  wall contact at tick 3962 still has an airborne rebound. The port now
  waits for a full second of stalled contact before its corner recovery
  lets the drive take over. Bouk Obelisk matches all 689 horizontal poses
  and 62 random draws. The three Falcon Trial corner cases still back
  clear at 30 and 60 Hz.
- **Zero-length wall contact.** DOS 0x1fdc8 keeps the prior contact when
  the movement rounds to zero. The retry doubles the existing rebound
  (0x2713b). In BLONSCN1 with heat tracking disabled, this preserves the
  one-centimetre movement at tick 9072 and the full 767-pose route.
- **The alternate debris pool.** Both MW2_SHT records supply the geometry
  of their 32 XPLO chunks. Bouk Obelisk loads MW2_SHT2. The chunk in body
  13 now uses the authored 47 cm sphere and hits the slope on tick 10052.
  With heat tracking disabled, the replay matches all 767 poses and 476
  random draws.
- **Convergence against the current gait.** The animation pass at 0x15d7f
  also moves the collision shapes in the active unit representation. In
  AMY_SCN1 the Jenner's right arm crosses the aim ray at tick 6734. The
  port now measures the 3491 cm contact before it updates weapon convergence.
  The heat-disabled combat replay matches all 767 poses and 1710 draws.
- **Damage outline regions.** DOS normalizes each rectangle against the
  VGA SHP dimensions and rounds its inclusive edges against the selected
  SHP (0x2f2c5 and 0x13510). This restores the full damage tint on the Mad
  Dog's torso in AMY_SCN1 and MAROSCN1 at all three native resolutions.
- **Reactor controls.** The ready update at 0x28249 completes before held
  steering and jet commands reach movement. The manual power switch runs
  after the queued movement and weapon pass and uses the same sound draws
  as DOS even with the mixer disabled. The extended Navigation Computer
  and Armor Veil routes and all 272 and 1672 draws match respectively.
- **Turning with actuator damage.** DOS 0x27b1c scales the requested
  throttle, then 0x27b54 applies the independent turning throttle if the
  result is zero. In MARYSCN1 this restores the gait cue at tick 13328 and
  matches all 1148 poses and 2139 draws.
- **The closing target display.** The DOS cockpit draws the display on
  its final, collapsed frame. Silver Staff still rolls static on tick
  10598. Its extended replay now matches all 2482 draws.
- **Gauges under fire.** The original DOS heat, throttle and fuel filters
  step once per displayed simulation update. The heat-rate bar uses the
  current heat sample at 0x311f0. Additional display frames reuse the sample.
- **Trigger latch across shutdown.** DOS 0x52098 leaves the trigger latch
  alone until the reactor is online. In Sable Flame the port started four
  extra volleys on tick 21448 because it had cleared the latch while the
  reactor was offline. The held trigger now waits for release after restart.
  The extended replay matches all 1619 poses and 409 draws.
- **Finishing a weapon's ammunition.** The last round still leaves the
  barrel, then DOS 0x525df clears the latch when a later shot in the volley
  has no ammunition. Releasing an already unlatched trigger does not
  advance the selected weapon. The final Wolf training lesson's extended
  replay matches all 1619 poses and 812 random draws.
- **AI trigger on a state change.** DOS 0x22a9d clears the weapon input as
  the controller leaves a state. In Aquiline Fire's variable-cadence replay
  a Stormcrow's later repeat shot enters the queue on tick 4077. The final
  target display also rolls static on the first update across its deadline.
  The port now matches all 638 poses and 1641 draws.
- **Collision immediately after a model swap.** The destroyed firebase
  in Flame Tongue enters the draw list on tick 4191. Its replacement
  collision faces are ready for the two missiles that strike on tick 4210.
  The variable-cadence replay matches all 466 poses and 1903 draws.
- **Heat from fires.** DOS 0x51d40 measures from the mech centre to the
  placed fire card's bounding sphere and truncates its fixed-point heat
  calculation before scaling by elapsed ticks. In Maroon Flower the
  running heat total now triggers shutdown on tick 5350. The
  variable-cadence replay matches all 496 poses and 586 draws.
- **Live overhead draw order.** DOS updates the cockpit representations,
  then selects the overhead ones. Hull replacements, active projectiles
  and effects enter the map queue in their world insertion order. This
  restores the Aquiline Fire overlaps and preserves the original unstable
  depth sort. Repeated display frames reuse the overhead model selection,
  and the DOS queue avoids building the HUD's fallback geometry for faces
  it already handles.
  The overhead projection discards impact cards when all three vertices
  fall outside the same viewport edge. The extra off-screen cards had
  changed the order of equal-depth terrain faces in several missions.
  Effect cards also use their authored depth flags. A mode-2 card stays
  in the sort after its last texture frame expires at 0x37b26.
- **Debris that settles on an upward rebound.** DOS 0x2b9e0 removes
  the shape from the world list if it meets the floor again while rising.
  Its effect slot stays occupied through the assigned lifetime. A fragment
  from the tick 2646 impact in Golden Spade left the draw queue on tick
  2800. The 1024 × 768 map at tick 2814 now draws the crossing impact
  cards in the original order.
- **Fragment launch height.** In White Trial, a building fragment's
  draw-only four-centimetre lift delayed its first bounce by one update.
  The fragment now starts at the original physics height. At roughly
  30 simulation updates per second it bounces on tick 7333 and the
  replay matches all 971 poses and 126 combat draws.
- **Static and moving model origins.** DOS applies the block placement
  to the root, then rounds each child position in centimetres. This
  restores the Aquiline Fire DropShip wing's map coordinates. The same
  rounding on animated children restores the arm of the Umber Wall
  vehicle, and the ground view projects skeletal vehicles using their
  fixed-point pose, including the PA4LMENG part in Taupe Sweep. The DOS
  loader also keeps the authored pitch and roll. The bridge in AMY_SCN1
  and the tilted Golden Spade structure match the original position
  and all nine rotation components before their mission updates.
- **The clipped final shaded row.** DOS 0x5a33f draws the last visible
  scanline with the current edge slopes before switching to the next
  segment. In Pyre Light the few carried fractional bits are enough to
  choose the original shade at the bottom of the map. The port now walks
  successive rows with the same edge slopes instead of recalculating them.
- **The first visible polygon row.** The DOS flat and shaded rasterizers
  skip each initial edge whose start is above the viewport and whose end
  is at or above its first row (0x592e9 and 0x59fcd). This skips coincident
  corners before the visible part of the face. At a face that only touches
  the viewport, the projected endpoint can still occupy the first row.
  The flat comparison previously differed on 123 polygons. The corrected
  flat and shaded comparisons each match all 9,995 polygons, including
  6,654 clipped cases. Both paired Wolf Trial map frames still match DOS
  pixel for pixel at 640 × 480.
- **Target and waypoint request timing.** DOS 0x46060 latches
  the cycling commands in the input block. The controller releases
  weapons at 0x27836, reads waypoint requests before combat target
  requests at 0x27850–0x27a43, and updates the lock at 0x27a55.
  Two presses of the same command before the update advance once.
  Reset Targeting at 0x2a080 clears the selector during input dispatch,
  so a queued cycle can still select a target later in the same
  update. The preceding waypoint after a combat target is the last
  waypoint, while an empty selector starts at the first. A custom
  Reset Navpoint binding selects the first waypoint. The original
  arrival check then tests the newly selected waypoint at 0x2a71e.
  The executable fixture starts weapon dispatch with the previous
  selector and confirms a duplicate waypoint key yields one arrival
  cue and advances from Alpha to Beta. The Pyre Light mission replay
  matches all 12 mixed command groups at both 30 and 240 FPS.
  The port prepares the autopilot drive in the frontend. Requests
  that can replace its waypoint or disengage autopilot apply before
  that preparation, matching the dependency at 0x27b05. Weapon
  release keeps the lock from the preceding controller update.
  In the Pyre Light recording, this restores pilot throttle 0.99
  on DOS tick 5255 and the recorded position at tick 5996. HEIDSCN1,
  BLONSCN1, Bone Machine and the Falcon Trial also recover their
  recorded movement and rebound results. All 2,078 sampled selector
  and drive states across those five replays match the preceding
  verified port build. All 355 OpenGL and 53 Vulkan replay cases
  pass with the same selector and steering changes.
- **Autopilot toggle timing.** The Autopilot key at 0x4664d,
  selecting a combat target while active, and manual steering all
  set control byte +0x42. The DOS controller consumes it once at
  0x27a80, after the selector and lock updates. An offline controller
  clears it at 0x28153. Engaging autopilot with a combat target
  takes the first unvisited selectable waypoint at 0x24cd9. The
  executable fixture confirms eleven cases through the route
  update, including A and T in both orders, duplicate A presses,
  manual leg input, and Feet to Torso. The Pyre Light replay
  confirms every transition and announcement at 30, 240 and
  600 FPS and verifies that startup discards the request. After
  matching the simulation updates on which the test inputs arrive,
  each faster replay matches all 179 shared route states at 30 FPS.
  Seven archived DOS route tests preserve all 2,368 sampled drive
  and selector states from the preceding verified build. Single
  and duplicate presses play the same four voice clips at the
  same times. All 361 OpenGL and 57 Vulkan replay cases pass.
- **MASC and fire-mode requests.** DOS action 0x466d4 sets a MASC
  request. The controller callback at 0x28320 runs after the gait
  update and drawing. It retains the request through startup and
  shutdown, then consumes it once at 0x28481 with the reactor online.
  Fire mode uses the input byte set by 0x46659. The weapon pass
  reads it at 0x520b2 before routing a fresh primary press at
  0x52149. The trigger latch at 0x52192 and 0x5229b prevents
  another volley while the primary remains down. The input poll at
  0x48a4d clears the button byte for the next update. The original
  executable fixture verifies both toggle directions, the MASC
  startup queue, fire-mode dispatch and the held-trigger latch.
  The port fires through the selected mode even if the trigger is
  pressed and released between world updates. The regression
  covers 30, 240 and 600 FPS. The Firemoth replay places the
  MASC request on tick 1890, one update before its gait sample,
  and preserves all 320 positions from the preceding verified
  port run, including all four original checkpoints.
  The control changes pass the 363-case OpenGL sweep and all
  59 Vulkan cases across the sweep and isolated follow-up.
  The 600 FPS Vulkan replay uses a shorter scenario to exercise
  the same input sequence within the software renderer's time limit.
  The RNG change passes 470 executable comparison checks and
  the sustained Firemoth replay on both renderers.
- **Jettison and overlapping trigger inputs.** DOS 0x463c9 queues
  the jettison request. The late controller at 0x28469 retains it
  while offline and jettisons the selected weapon's ammunition
  once online. After the input and fire passes, it displays the
  original message and requests cue 0xb3 twice at 0x52b6e and
  0x52bb1. The cockpit panel and reticle show the pre-jettison weapon on
  that update. The executable fixture and Timber Wolf replay both
  release one LRM round before emptying the weapon when the trigger
  and K arrive on the same 14-tick update.
  The original weapon controller at 0x52177–0x5229b chooses the
  selected-group trigger before numbered groups one through three,
  followed by chain fire. Group mode routes primary to the
  selected-group input and replaces the semicolon input. An empty
  numbered group takes the same shared latch. Releasing all active
  buttons advances to the next intact weapon of the selected group
  at 0x52355. The executable fixture checks thirteen combinations,
  including overlaps, an empty group and changes while latched.
  The Warhawk regression confirms those priorities and shared
  release while retaining brief presses between world updates.
  The regression sweeps pass 365 OpenGL and 66 Vulkan
  sequences. The final reticle and message timing pass focused
  replays on both renderers. Five executable comparison groups
  cover 4,280 weapon dispatch, repeat, sound and AI selection checks.
- **Manual weapon selection during firing.** DOS 0x28423
  consumes weapon cycle and 0x28459 consumes next group in the
  late player callback. The commands expire after one game update
  and are accepted only with the reactor online. An executable
  fixture with a simultaneous trigger, cycle, group change and
  jettison fires the original slot, advances the weapon, changes
  group and empties the resulting slot. The Timber Wolf replay
  fires weapon 22 from location 5 at tick 322 with or without a
  simultaneous cycle. At 240 and 600 FPS, mapped and GAMEKEY
  next-group inputs share one request. The reticle retains the
  selection from the current weapon pass until the next update.
  The lock timer at 0x52ea0 runs before the late selection. In
  the paired 30 Hz fixture, selecting the LRM at 1700 ms starts
  acquisition at 1733 ms, and lock completes at 3766 ms. Firing
  on that update uses the prior lock. Firing at 3800 uses the
  newly acquired lock for the entire salvo.
- **Overlapping weapon bindings.** DOS 0x48ada tests the prior
  state of each map record before OR-ing its contribution at
  0x48aec. The executable fixture confirms that a second cycle
  binding advances while the first one is held. DOS weapon
  cycle, next group and toggle-fire-mode mappings now keep those
  per-binding states. The replay uses Enter and keypad Delete
  together and verifies two advances.
  Across the regression runs and focused retests, 367 OpenGL
  and 69 Vulkan sequences pass. The revised fixtures use the
  stock keypad Delete input and the original lock-acquisition
  update. The executable lock comparisons match in all 9,372
  range, timer and aim-window checks.
- **Overlapping nav bindings and inspection order.** DOS 0x48aec
  combines each map record's edge into its command byte. Pyre Light
  now advances from Nav Alpha to Beta when the second binding is
  pressed while the first stays held, at 240 and 600 FPS. The
  mapped reset uses the same first-target command as RESET_TARGET
  (0x278f8), while RESET_TARGETTING clears the selection (0x2a080).
  Next Target and Inspect use the new selection in the same update
  (0x2a7d4), in either key order. Repeated presses and a mapped
  Inspect edge in the same update share the command byte. An input
  poll at 0x48a4d clears those bytes, including requests skipped
  during startup. The port replays verify that those requests expire.
  Nearest Enemy runs an additional inspection at 0x2adaa. Its
  candidate stays inspected if Target Friendly replaces it later in
  the same update. In Maroon Flower, the viewer reports the limousine
  first, and inspecting the Nova afterwards returns result 3.
  In Pyre Light, the two passes against the Nova return result 3 on
  the first combined Nearest Enemy and Inspect press. The broader
  change passed 369 OpenGL and 71 Vulkan replays. After adding the
  nearest-enemy pass, all 17 focused replays passed on both backends.
- **Additional DOS target commands.** DOS consumes Next Objective at
  0x2795e, the three GameThing commands at 0x27981 and the three
  GamePiece commands at 0x279d8, before targeting at the reticle.
  Both maps now drive the same forward, reverse and reset commands.
  The selector at 0x29e90 walks one shared list, using mask 4 for
  structures and 2 for units. In AMY_SCN1 both maps reproduce the
  unit and engagement sphere order, including wraparound, a reverse
  start on an empty selector and simultaneous presses.
  Next Objective uses mask 0x10008. DOS checks unit flag 0x40 at
  0x2a2c5. The structure test at 0x2a4e5 compares a zero or one
  against bit 16, so it accepts any otherwise targetable structure.
  The port cycles all four engagement spheres and clears an empty
  objective selection on Pyre Light.
- **Structure guidance.** The DOS selector at 0x2a61c uses the world
  centre from 0x367f0. The compass at 0x29570 draws guidance for
  structures too. The altitude tape at 0x29022 compares that same
  point with the player’s feet. In AMY_SCN1, selecting sphere 11
  adds red markers to both instruments and Ctrl+T clears both.
- **Heading and heat requests.** The DOS HUD update at 0x32c50 checks
  visibility before consuming either request. PUNCH_IN_AUTO_HDG at
  0x32da8 calls 0x24e80 while online to store the leg heading plus
  torso twist when autopilot is off. In AMY_SCN1 the pilot can hold
  −45° instead of steering toward zero. Shutdown override at 0x32dcd
  follows the heat update. A press can override a sequence on its
  first frame. A press with the HUD hidden waits until the HUD returns.
- **Text timing.** 0x11102 and 0x11130 store and compare tick deadlines.
  DOS uses 182 ticks for a short acknowledgement, 364 for an ordinary
  notice and 1820 for a voice caption (0x41e8a). The time compression
  messages at 0x467bb and 0x467d0 last 2912 ticks on activation and
  364 on deactivation. The Systems Status setter at 0x19b8e writes
  auto-eject directly. The keyboard toggle at 0x46509 posts the notice.
  The viewer at 0x2fcf8 clears an inspection when a different selector
  appears. 0x2fe4a still displays the result on tick 364.
- **Clock switches.** 0x1584f tests compression first and branches past
  expansion when active. The MEEPMEEP switch at 0x45b5a gates the key
  without changing either clock flag. The DOS code checks CIA directly
  after BLORB at 0x45814. LEMMY belongs to the accelerated editions.
- **Control maps and menus.** 0x483b0 and 0x484e0 load separate files.
  0x48090 accepts a control name alone. The format at 0x92fdc consumes
  one sign even when it touches the driver name. A bad condition stops
  parsing that file. EOF at 0x47efe closes the last chord. Analog
  bindings read the axis at 0x481bb before the eight-button limit.
  The DOS menu poll at 0x15d6a runs before dispatch of MAIN_MENU.
  0x17d03 compares the complete key including modifiers. A typed key
  takes priority over a button and 0x17e6d resets both menu axes and
  the repeat timer. 0x48aa1 skips cockpit button history in the menu.
- **Radar input and Satellite View transitions.** DOS 0x12330 and
  0x123d0 write the requested mode. The display update at 0x116d0
  consumes it after command processing. Repeated mode keys in one
  update coalesce, and a pending Satellite View entry takes precedence
  over F2. Zoom and reset at 0x12410 read the active descriptor,
  which holds that display's current, default and limiting ranges.
  The stock cockpit descriptors start at 200,000 cm full width, and
  Satellite View starts at 100,000 cm. Player state flags 2 and 4
  make the map restore its previous drawing callback and play cue
  0xe8. Eleven authored command groups and the loss transition match
  the executable. A further 64 command groups match all radar modes,
  ranges and 25 link cues at both 30 and 240 port frames per second.
  All 349 OpenGL and 43 Vulkan replay cases pass. The Vulkan analog
  torso case timed out in the parallel pass and passed in isolation.
- **Satellite View radar damage.** DOS radar damage supplies a third
  visible instrument-damage effect, alongside SNOWCLR static in the target
  viewer and auxiliary camera. Mode 4 at 0x12950 alternates between intervals
  drawn from the 546-tick DISP/RADAR transition. The damaged draw hides
  the cockpit instruments and readouts. DOS initializes the source
  rectangle on a 320 × 200 grid at 0x13560, corrects its height for video
  aspect, and interpolates each edge between the centered endpoints.
  At 0x12876 it records the reduced window for the VFX driver, which
  point-samples it across the entire screen at 0x10725. The VFX present
  changes the live display while leaving the saved framebuffer intact.
  Executing the original routines at 320 × 200, 640 × 480 and 1024 × 768
  confirmed the source and destination rectangles and random bounds.
  [KHORG’s VOGONS report and captures](https://www.vogons.org/viewtopic.php?p=1463181#p1463181)
- **Satellite View texture uploads.** OpenGL devices with native
  non-power-of-two textures and 32-bit colour use one texture object
  for the map. The renderer uploads into that object as the simulation
  updates and batches the map as a single draw. In three paired local
  Adreno runs through Zink, median wall time for the same scripted
  input fell from 6.72 to 5.95 seconds in Maroon Flower and from
  6.02 to 4.97 in Aquiline Fire. Iron Piston rose from 5.03 to 5.77.
- **Replay coverage.** The combat, terrain, and variable-cadence
  replays each cover 44 scenarios. Across the three profiles, all 84,677
  captured player positions and headings and 113,665 combat random draws
  match DOS. Ten longer replays match another 10,469 positions and headings
  and 12,593 draws. At roughly 30 simulation updates per second, all
  44 faster replays match another 41,033 poses and 26,872 draws.
  At 320 × 200, 640 × 480 and 1024 × 768, the firing and reversing
  map comparisons each match all 396 frames. The forward and turning
  runs match 395 and 394 frames respectively. The three unmatched frames
  differ by one pixel each, in Rust Heart, Blade Splint and Armor Veil.
  The stationary high-detail sweep matches all 264 frames at 320 × 200
  and 1024 × 768. Low detail matches all 396 frames across the three
  resolutions. These six sweeps match 2,241 of 2,244 frames in all.
  The v2.62 follow-up matches the Rust Heart forward replay and, after
  the waypoint clipping fix, all three Armor Veil XGA turning frames.
  In Blade Splint, the overhead draw installs the second mesh of the
  nearby structure (0x3ce25). The next aim ray hits that mesh at 2020 cm
  on tick 2814. The port retained the cockpit mesh, which that ray
  missed. Keeping the overhead selection for ray tests restores the
  2105 cm convergence, the Mad Dog's right-arm position and rotation,
  and the outline at (327, 239). All three Blade Splint turning frames
  match DOS pixel for pixel. The four rerun profiles (forward, turning,
  reversing, and firing) match all 1,584 frames across 44 scenarios
  and the three original resolutions.
  Three additional VGA combat replays open the overhead map during
  live fire, change zoom and instruments, then return to the cockpit.
  Through tick 6972 in Bone Machine, Blade Splint and Sable Flame, all
  1,458 sampled horizontal player poses and headings and all 2,149
  combat random draws match the original.
  The full regression snapshot passed all 570 sequences. The later OpenGL
  upload changes passed eight focused checks and three Adreno smoke checks.
- **Torso reversal and motor audio.** Both the Firemoth training mission and
  the Mad Dog in Velvet Hammer match 149 left-to-right controller samples
  at six ticks per update, within the port trace's 0.005° rounding. The
  motor requests start on tick 2172 and finish on tick 2496 in both engines.
  DOS 0x40c90 requests the positional one-shot throughout that interval.
  The mixer limits TORSLOOP to one active copy and lets the last one finish.
- The Warhawk takes 0.577 seconds to reverse its demand and spends 1.231 seconds
  requesting motor audio when the DOS sink (0x486e0) and servo (0x49b80) run
  once per tick. At six ticks per update, the same inputs take 1.418 and
  1.780 seconds. Live keyboard pan takes its one-tick steps from elapsed
  time before world pacing. It continues those servo steps after release
  until another input takes over. The original routine moves the demand by
  0.20° or 0.33° in three or four ticks. The port now produces those values
  for a 19 ms Warhawk tap at 120 and 600 FPS on OpenGL and Vulkan. Advancing a whole
  world update for that press had moved it 0.69°. The reversal regression
  passes at 30 and 120 FPS on OpenGL and Vulkan. The original recorded
  cadence drives the fixed-tick replays. At the default 0.85 game speed,
  a recording of the port's mixed audio found
  five motor samples over 1.53 seconds, down from seven over 2.14 seconds.
  The DOS player report shows about 1.41 seconds of audio but gives no game
  update cadence. [Warhawk audio comparison](https://www.vogons.org/viewtopic.php?p=1462060#p1462060)
  The original sample is 3,072 bytes and uses the 11,025 Hz default.
  Initializing the original policy table at 0x441b0 and checking its 1,199
  positive IDs found no one-shot rate overrides. Its priorities and playback
  caps match the port for each ID, including the motor's one-copy cap.
  With playback completion supplied at the end of each sample, the DOS
  gate, allocator, and feeder start copies on ticks 12, 63, 114, 165,
  and 216 in the one-tick reference. That gives 1.400 seconds from the
  first start to the last sample's end. The two-tick reference gives
  1.421 seconds. An earlier 1× SDL disk capture of the port played five
  copies over 1.49 seconds with about 23 ms of silence between them.
  The timings from the isolated DOS driver calls depend on the simulated
  completion clock and still need a paired hardware capture.
  At 44,100 Hz, TORSLOOP fills exactly twelve 1,024-frame output buffers.
  The port formerly kept the effect channel busy until it rendered the
  start of the thirteenth buffer, even though all samples had finished.
  Releasing the effect at the end of the twelfth buffer lets the existing
  DOS request start its next copy sooner. A paired five-copy disk capture
  at 1× game speed went from 1.486 to 1.440 seconds. The mixer test checks
  the channel state, that the last output sample is kept, and that a loop
  and a speech suffix continue across the boundary.
  Live motor requests and their positional buffer feed now use the torso's
  input clock. A 120 FPS reversal produces 149 requests while the servo
  catches up. The previous build produced 38 because the controller only
  requested sound on the paced world updates. At 600 FPS the port produces
  225 requests over 1.233 seconds, matching the request count of the original
  one-tick comparison. Recorded replays and other
  positional sounds keep their world update clock. Two five-copy SDL disk
  recordings at 1× both lasted 1.416 seconds. The corresponding preceding
  build recordings lasted 1.416 and 1.486 seconds. The native isolated
  one- and two-tick handoffs above span 1.400 and 1.421 seconds.
- The same live clock drives keyboard torso pitch. The original shift-4
  sink (table 0x9d1c4) requests 0.264° or 0.439° downward in three or
  four ticks. A 19 ms Up tap now produces that demand and continues the
  servo movement after release. Fixed-tick replays still use their
  recorded update cadence.
  With ordinary and inverted torso mouse bindings, holding Control changes
  pan from 22.5° to −22.5°. The original sink (0x9d244) holds −22.5° when
  Control is released because the ordinary binding's reading has not changed
  since it was last active. The port now matches this sequence for pan and
  pitch at 120 and 600 FPS and at the recorded 14-tick cadence. A held pan
  key takes priority, and the mouse takes over again when the key is released
  after new movement. A dedicated pan reset recenters the assigned mouse
  axis and preserves pitch.
- The original zoom sink (table 0x9db64) has shift 6 and range 1× to 4×.
  The original input and range routines (0x486e0 and 0x48b91) produce 1.026×
  after three one-tick updates, 1.044× after four, and 4× after 37 ticks.
  The paced port discarded the tested 17 ms Z tap at 120 and 240 FPS and took
  about 0.47 game seconds to reach 4×. Live zoom uses the same one-tick clock
  as keyboard torso pan. The 14-tick increase, release, and reversal
  match the original executable.
  The optional `zoom_factor` axis now uses the original shared sink.
  Mouse offsets of 128 and 256 map to 2.875× and 3.25×. A held zoom key
  takes priority until release. The stock reset action (0x463d8), cockpit
  return (0x4631a), and a custom `zoom_factor_reset` (0x9dbc4) recenter
  the bound mouse axis, then restore the native 1× setting. An original
  input pre-pass at 0x48970 and the following axis update retain 1× on
  the neutral reading after reset.
- The throttle sink (0x9d2e4) uses shift 6 and returns an integer from 0 to
  1,024. The original produces 9 after three one-tick updates, 15 after four,
  and full throttle on the 37th update. The paced port missed the tested 19 ms
  press at 240 and 600 FPS and took about 0.47 game seconds to reach full.
  The live port now uses the one-tick input clock at 120, 240, and 600 FPS.
  The movement controller continues to consume throttle at its paced updates.
  In the recorded 14-tick replay, pressing 5 while holding = sets the sink to
  452 and clears its velocity (0x4685f and 0x4872c). The next three outputs
  match DOS at 473, 515, and 578. The old port yielded 557, 683, and 830.
  The 19 ms tap and preset replay pass on OpenGL and Vulkan. A steady virtual
  flight stick commands throttle until the numbered preset takes effect.
  A modifier-switched virtual stick now matches DOS on all six sampled
  throttle settings, 784, 240, 240, 452, 452 and 452. The original retains
  240 when an unchanged binding becomes active again. Pressing 5 supplies
  452, which stays in effect when either steady binding is re-enabled.
- The leg steering sink (0x9d304, shift 7) produces 12, 36, 84, 180, 372,
  756 and 1,024 in its first seven one-tick updates. The DOS ground controller
  (0x27c87), 54-tick servo (0x2675c), and heading step (0x27561) turn a
  standing mech by 0.062° or 0.148° after a three- or four-tick tap and coast.
  At 120, 240, and 600 FPS the paced port discarded the 19 ms right tap and
  turned 0.8° left for a 55 ms tap. The live one-tick keyboard steps register
  the right tap and turn 2.2° to 2.6° left in the Firemoth training fixture.
  A 200 ms tap at rest turns 15.5° to 16.0° at 60–600 FPS, including the coast.
  Recorded mission movement still uses its captured intervals. The full
  suite passed 242 OpenGL sequences, and the short-turn check passed on
  Vulkan. A separate run matched 8,754 original DOS steering and servo cases.
  Analog steering shares the same delta value. The original writes 256 for
  a +0.25 axis. A held left key replaces an opposing +0.53125 axis with
  -12, -36, -84, and -180 over four one-tick polls. Releasing the key
  immediately returns the axis's 544. A same-direction key ramps from the
  previous analog value, giving 524 on its first tick from 256.
  In a two-binding comparison, the later binding writes -128 for a -0.125
  axis when eligible, or clears the sink when inactive. This differs from
  absolute bindings, which preserve the previous input when inactive.
  The port now applies those rules to both mouse and stick leg bindings
  on the live input clock and preserves the grouped replay path.
- The DOS pilot pan and tilt sinks (0x9d844 and 0x9d7c4) use shift 5.
  The cockpit camera advances their 36-tick servos at 0x39c82 and
  0x39c98. At 14 ticks per update, six held Ctrl+arrow samples moved the
  original camera 19.97° right and 17.12° down. The port had moved it
  59.7° right and 45° down. The fixed-tick path now matches 30 original
  samples through the initial hold, release, reversal, and approach to
  the 70° and 60° stops. Returning from the external camera clears both
  cockpit look axes. Live Ctrl+arrow input uses one-tick steps from the
  same elapsed game clock as torso aim and zoom. The camera interpolates
  between servo steps. In 19 ms, the original shifts its demand by 0.615°
  or 1.025° horizontally and 0.527° or 0.879° vertically. The live port now
  reproduces the sampled demands at 120 and 240 FPS on OpenGL and Vulkan and
  at 600 FPS on OpenGL. The servos keep slewing toward the demands on
  release. The default paired reset sends both demands to zero, so the
  camera eases back to centre.
  Custom cockpit mouse and stick bindings now follow the original
  absolute-axis rules. Mouse offsets of 128 produce the native 17.5° pan
  and 15° downward tilt demands, which the camera reaches through its
  36-tick servos. A dedicated pan reset recenters only the horizontal
  offset and preserves the 15° tilt. Returning from the orbit recenters
  both. A virtual flight-stick comparison also verified the calibrated
  stick angles, a mouse taking over pan on movement, and the keyboard
  taking over pan while the tilt stays fixed.
  The original joystick driver rounds signed axis values at 0x10660 and
  averages each physical-axis sample with its previous value at 0x10583.
  The port now performs the integer filter once per DOS input poll and
  shares the sample across flight controls. At the recorded 14-tick
  cadence, six full-right virtual-stick polls produce 30.00°, 50.00°,
  63.33°, 72.22°, 78.15°, and 82.10° of torso demand. All twelve sampled
  demands and torso angles through the subsequent reversal match the
  original driver and servo. The previous wall-clock filter held the
  demand at 30.00° by the sixth poll in the same replay.
  All 8,400 signed axis conversion cases match the original FLTSTCK
  routine at 0x10a00. Twelve recorded camera headings also match with
  the torso and cockpit pan bound to the same physical axis. At simulated
  600 FPS the live demands and torso angles match the twelve one-tick
  driver and servo values. The earlier port jumped to 5.00° on the sixth
  poll. The native servo reaches 0.83° on that poll. At simulated 120 FPS,
  all twelve samples also match across alternating one- and two-tick
  updates. Live mouse pan and pitch use the same preceding-demand order.
  A 21 ms mouse pulse between world updates now moves both servos by the
  original one-tick increments with either the default axes or explicit
  bindings. This pass completed 342 OpenGL sequences and three targeted
  Vulkan sequences. The executable comparison at seed 47 passed all 84
  groups and 210,949 checks.
  The DOS-focused sweep after the zoom and pitch changes passed 239
  sequences, including the shell audio check run separately with its
  binary present. The live free-look changes passed 20 focused OpenGL
  checks, four Vulkan checks, and the 40-case Satellite View sweep on OpenGL.
- The 1 km High Detail floor added for modern displays left extra faces in
  the original raster's painter queue. At 640 × 480, this changed the Irenes
  face covering (1, 350) and two mountain texels during the Umber Wall glance.
  The fixed DOS resolutions now use the authored distances. Native mode
  keeps the extended High Detail range. The 640 × 480 opening comparison
  matches all 15,052,800 palette indices across 49 scenarios on OpenGL.
  The previous build matched 41 complete frames and 15,042,053 indices.
  All four paired moving-camera viewports also match on OpenGL.
- Integer projection reverses the screen winding of a thin triangle in
  Irenes and a thin quad during the Jade Falcon training glance. It also
  merges corners of triangles in Rust Heart, Temper Edge and Umber Wall.
  Conservative GPU coverage lets the DOS spans draw the original pixels.
  Wider GPU depth spacing preserves the order of two overlapping faces in
  Mary. Vulkan matches all 49 opening viewports, all four moving-camera
  viewports, and three additional comparison viewports at 320 × 200 and
  1024 × 768.
- The OpenGL sweep before the short-press fix passed 585 headless sequences
  across the DOS-focused sweep, remaining batches and fixture-specific runs.
  The ISO movie check uses the same disc's assets on both sides. All 84
  original-executable differential groups pass with seeds 593 and 20261216,
  totaling 132,514 checks. The 59 DOS objective runs pass under AddressSanitizer
  and UndefinedBehaviorSanitizer with zero fallbacks.
- The later replay sweep passes all 345 OpenGL sequences and 15 focused Vulkan
  sequences, including the Golden Spade damage and Umber Wall flight replays.
  All 102 executable comparison groups pass 76,255 checks with seed 20261217.
  Six collision, debris and outline groups pass another 21,244 checks with seed
  620013. All 59 DOS objective runs pass again under both sanitizers.
- An expanded differential comparison passed 90,446 checks across eight
  groups, including projectile edge contact, positional sound, and leg
  heading. Five tilted faces distinguish the later editions' float test
  from DOS. The DOS fixed-point hit tests match on all 24,006 face cases.
- **High-refresh map motion.** The live map samples unit translations and
  moving scenery halfway between simulation updates when they travel at
  least half a raster pixel. The camera continues to scroll on display
  frames. At 144 Hz in Iron Piston, the largest sampled frame-to-frame
  displacement of the green player outline fell from 1.40 to 0.87 pixels.
  Native high-detail mode draws full hulls and keeps the overhead
  collision representation independent.
- **Dark lines in Pyre Light's live map.** The scrolled terrain texture
  had transparent black in areas that use the map's clear colour.
  Linear filtering darkened the boundary pixels before compositing.
  Seeding the padded texture with palette entry 0xef removes the dark
  outlines in the 1920 × 1080 replay.
- **Cadet Training lower windows.** The lower pane on Wolf building 7
  sits two centimetres ahead of its wall. Native depth lost part of the
  pane from oblique angles at 204 m. The lower outer panes receive a depth
  bias in the unranked draw, with the gantry still in front. The original
  DOS resolutions continue to use the authored painter order.
- **Rotating scenery on the map.** DOS tests a rotated model-space
  normal against the first placed vertex (0x3e209). Deriving the normal
  from rounded world vertices drops a nearly edge-on radar face on Flame
  Tongue. The original face now joins the depth sort and covers the 17
  extra wire pixels in the driven 640×480 comparison.
- **Satellite View edge culling.** DOS checks the horizontal edge at half the
  selected range (0x12c70). For the vertical edge it scales the viewport by
  the truncated centimetres per pixel (0x12c84). The difference used to admit
  part of the Navigation Computer training complex outside the high-detail
  viewport. Across 44 scenarios and three zoom states, the cull change
  resolves all but 48 differing world pixels in 660 stationary comparisons.
- **Low-detail map startup order.** At the original VGA setting the load-time
  and first posed 0x37580 passes use detail scale 65536. The next pass uses
  32768 when low detail is selected. Flame Tongue's two near turrets then
  change models one update after the far pair. The port preserves that order
  in the face queue. The VGA wide frame now matches exactly, and the low-detail
  comparison has 395 exact frames out of 396 with two differing pixels.
- **Satellite View impact cards.** The overhead mode of 0x3b990 builds a
  square around the effect's projected foot. Its size comes from the side
  vertex, and its depth key comes from the closest corner. At 0x513f4 DOS
  restarts the XPLO texture slot, which multiple effects can share. Golden
  Spade's overlapping missile impacts now match the captured frames at
  320 × 200, 640 × 480 and 1024 × 768.
- **Silver Staff targeting.** A unit already engaging its attacker keeps its target
  (0x21b97). An unassigned star mate gives up a sighting response to the unit under attack
  (0x21bba), and the sighting check uses the range of the target it can actually report
  (0x2238b). Switching targets finishes the old manoeuvre (0x22b05) before choosing a new
  one. Entering formation rebuilds its temporary waypoint (0x22d16 and 0x235e0), including after a
  patrol order changes. This removes the stale waypoint and restores the −26° steering demand at
  tick 16845. A stationary NPC collision retry keeps the existing contact and doubles the
  rebound (0x1fdc8 and 0x2713b). The patroller reaches the recorded position at tick 16921 and
  takes the original firing check. The full replay matches 3,623 draws through tick 17852.
- **Sighting range and ties.** The DOS target scan at 0x221c0 compares the
  integer horizontal GPS range from 0x2a210 and rechecks it at 0x2238b. The
  previous floating-point distance could move a target across the sighting limit
  or break a tie. The original executable comparison found 390 differences in
  4,424 cases and matches all 4,424 with the corrected range.
- **Recon followers returning to formation.** The original FRECON rule tests
  whether the leader is more than 300 m away. DOS 0x2304c resolves the leader
  reference from the star table, including the player for star zero. DOS 0x22040
  tests the horizontal GPS distance. The old port could choose another starmate
  and used a floating-point distance. The comparison went from 749 differences
  to zero across 1,808 cases around the threshold.
- **Waypoint approach radii.** DOS converts the authored NAVP radius to
  centimetres at 0x4f55e. The player's arrival check at 0x2a71e reads that
  value directly. Mission objectives use a 200 m fallback for a zero radius
  (0x162fd). AI approach rules and throttle use a 1 m minimum (0x228bd).
  The default within-range rule converts this radius to signed whole metres
  at 0x21e29. The executable comparison of the loader, rules and throttle
  went from 243 differences to zero across 1,214 checks.
  A modified Cadet Training fixture leaves the cockpit selector on a zero-radius
  Nav Alpha after the objective has marked it visited. With the radius set to 1 m,
  manual selection advances at 99 cm and stays on Alpha at 100 cm.
- **Scorching Sand jump attack.** When a Jenner leaves the first phase of manoeuvre 9,
  DOS picks its weapon (0x2d5de) before rolling for the follow-up manoeuvre (0x2d6a9).
  The decision at tick 15553 now starts the recorded missile volley. All 1,992 draws
  match through tick 21823.
- **Umber Wall gunship altitude.** DOS reads the numeric MGDF reference from the skeleton
  (0x4f13e and 0x4bb80). AIRCRFTX uses AIRCRFTB's geometry, which puts the centre at 100 m.
  The gunship clears the roof on its firing check at tick 11829 and fires at tick 11886.
  Objective reach uses the controller's object centre (0x16190), which also delays
  an approaching star's order to the recorded update at tick 15439.
  When the mine assembly fails, DOS creates the detached wrecks in object-table order
  (0x362d0), so the shovel breaks away before the arms. Its first fragment bounces at
  tick 16313. The gunship also applies half its aim pitch to the shared sight and weapon
  pivot (0x27710), putting the pulse impact within 1 cm of (−16865, 4229, 61089).
  Only the original fragment bounces at tick 16712. All 1,748 draws match through tick 21823.
- **Rust Heart convoy collision.** The DOS sphere uses the authored vertices (0x37f60).
  Raising the vehicle's ground details for drawing had raised its collision centre by
  5 cm. The first pulse now misses the convoy car at tick 20417, and the next pulse hits
  at tick 20436. All 786 draws match through tick 21823.
  The longer SVGA capture matches all 3,381 draws through the mission's
  end at tick 41482, including both result files byte for byte.
- **Cold Crescent order dependencies.** The DOS script evaluator visits nodes in table order
  once per update (0x16e80). Three stars receive their attack orders at tick 20588. The
  third star's dependency becomes ready on the following update at tick 20607. The
  lead Mad Dog reaches the recorded position at tick 20550. All 273 draws match through
  tick 21823.
  The evaluator also commits each star's result and selects its current order before
  visiting the next star. A node in a later star can force an earlier node to fail
  immediately, while the earlier star's result and current order are recomputed on its
  next visit. The direct comparison covers both table directions for completion and failure.
- **Cold Crescent Teraformer blast.** DOS applies the entire update at 0x51f50
  while the timer is positive, then subtracts the elapsed ticks. The radius grows
  by 200 cm per tick up to the effect model's limit. The scenery pass at 0x51910
  rounds damage to whole hit points on each update and uses an octagonal distance.
  The detached-object pass at 0x2be00 uses a spherical distance and subtracts the
  rounded value in raw 16.16 hit points, destroying a fragment below zero.
  Ordinary explosion effects visit those two pools even when unit splash damage
  is disabled (0x5165a and 0x5166f).
  All 298 focused checks agree with DOS, including frames that cross blast expiry
  and targets at the exact range boundary. OpenGL and Vulkan reproduce the white
  flash and damage to the vents, ramps and exhausts. The test player 2.3 km from
  the blast keeps its pre-blast health through the end of the effect.
- **Sable Flame autopilot over a ridge.** The DOS steering controller retains its previous
  turn demand while airborne with autopilot engaged (0x27d63). The ground-speed controller
  resumes as the ’Mech descends. The Timber Wolf now matches the recorded positions at
  ticks 2744 and 4818, including the turn over the ridge. The DOS animation task runs
  before movement (0x1ace4), playing the landing sound at tick 2884 and the next footstep
  at 2926. Selecting the Mad Dog requests autopilot disengagement (0x2a065 and 0x27ab4).
  The player continues along its current heading after the selection. The DOS controller
  computes the leg demand directly from the steering input (0x27d16), and takes the
  initial yaw from the placed spawn matrix (0x26890). With a continuous autopilot
  recording, the position, heading and walk velocity match for 910 updates through
  tick 16389. The final waypoint releases autopilot after movement (0x24d50) and leaves
  one queued steering and throttle update (0x24e14). The Timber Wolf coasts to
  (−46103, 48560), the original stopping point. Player and NPC movement clip against
  scenery faces in the original fixed point (0x1c510 and 0x1dbd0). In the replay that
  disengages autopilot, the Timber Wolf's first slope hit leaves it at (−14199, 593, 19045)
  on tick 12855, measured at the unit centre. The Mad Dog's first impact on the hill leaves
  it at (−39211, 560, 10698) on tick 12190. It keeps its attack manoeuvre until the
  original range check on tick 13520. In a separate continuous-autopilot capture,
  all 783 horizontal positions per unit match for the player and the Mad Dog that
  hits the ridge on tick 13121. The regression checks nine positions around that
  first series of rebounds, including the larger rebound on tick 13197.
  When an attacker interrupts navigation, the range check
  resolves the current enemy and keeps the waypoint for the return (0x2164f). Popping the
  temporary target lets the Mad Dog resume steering in the same update (0x22783 and 0x215c4).
  The port's slope recovery waits while the original controller steers away from the
  face and when a rule commits an order change. Reaching weapon range keeps the saved
  navigation point for the attack's return condition at tick 21006. The Mad Dog
  follows the original collision response at tick 21253, and the third wave still
  reaches the dome in the regression. A Mad Dog in the longer replay creeps along
  the slope in one-centimetre steps. The recovery waits while successive steps
  make progress along either axis and gives the original controller time to
  settle after a brief rebound. The Mad Dog matches the original slide and
  escape and plays the footstep at tick 24768. It also reproduces the second
  slope contact and rebound on tick 29309. The DOS patrol sweep updates the
  same torso input used for weapon aim (0x24710). Starting the sweep from that
  input preserves the Mad Dog's torso angle when it resumes its attack and
  fires its pulse laser on tick 32007. The player records the collision as
  an attack at 0x21569. A returning Mad Dog finishes following its saved
  waypoint first (0x21b89), then retaliates on tick 35256. Its previous
  manoeuvre resets on attack exit when the current slot is empty (0x2cfbe),
  preserving the initial manoeuvre selection on tick 35275. Reaching a saved
  patrol waypoint leaves its reference available for the next attack (0x21e56).
  The lead Mad Dog measures 20,115 cm to its original waypoint on tick 35883
  using the DOS integer navigation query (0x2a1b8), returns, and reacquires the
  player in the original order. When another Mad Dog retaliates on tick
  35256, the patrol exit (0x22afe -> 0x233b0) removes the west and east
  points, leaving the south and north points in the shared table. The
  manoeuvre on tick 36814 selects the remaining south point. This restores
  the original turn, acceleration and footstep on tick 37669. The first
  2,241 draws agree. On tick 44908 the Mad Dog has the same position and
  navigation input in both versions before the port's terrain recovery
  takes over. The Mad Dog clears the slope in the port and remains pinned
  through tick 45497 in DOS. The earlier footstep at tick 45174 follows
  from the requested recovery behaviour. With recovery suppressed from
  tick 44908 in a comparison build, all 2,264 draws and all 32 remaining
  position checkpoints for that Mad Dog agree through the end of the capture.
  In a separate variable-cadence replay, the autopilot's cached obstacle
  leaves the pilot's throttle in place at tick 12328. Both versions cast the
  same movement ray into the hill at tick 13072. The DOS integer sphere test
  (0x1c579) rejects its type-7 scenery mesh before the face test. Using that
  test for NPC movement restores the free advance on tick 13072, the rebound
  on tick 13083, and the reverse manoeuvre that follows. DOS reads the
  initial unit heading back from its placement matrix (0x26890). For the
  lead Mad Dog, the 130° spawn becomes 8,519,677 in 16.16 units. The three
  units removed by that conversion cross a whole-degree steering boundary
  on tick 14402. Reading the NPC heading the same way restores the turn,
  the descent, and entry into the 350 m attack range on tick 15477.
  The extended replay matches all 1,336 draws through tick 31205. The
  player and lead Mad Dog also match all 951 recorded horizontal positions
  from tick 15413 to the end of that capture.
  A driven replay with the original Mad Dog loadout matches all 1,324 draws
  through the final complete DOS update at tick 28511. The player and the
  returning Mad Dog also match their recorded positions on 1,435 updates.
  On tick 15857 DOS selects the return waypoint before leaving attack.
  The flank cleanup compacts the shared table, moving its saved reference
  from 0x113 to 0x111 while the new order keeps 0x113. That slot now belongs
  to another Mad Dog. The ownership check rejects it (0x2a138), so the
  original retains the player's bearing and range from the attack. Tracking
  the saved and active slots separately restores the turn on tick 15990
  and the footstep on tick 16598. The replay also maps DOSBox key 50 to Tab.
  During sustained slope contact, DOS computes damage from the velocity
  after applying this update's gravity (0x20a50). Using that attempted
  velocity restores the player’s left torso breach and the critical-hit
  calculation on tick 25015. The fixed-point division truncates before
  the damage is tripled (0x20abe), preserving the armour and structure
  totals across repeated contacts.
  The longer capture agrees on 1,542 draws through tick 31114. All 135
  traced terrain hits through tick 25794 also agree on raw damage, front
  armour and internal structure before the hit. A separate replay with
  firing on both approaches agrees on 921 draws and all eight pulse
  launch updates through tick 24483. DOS samples the held trigger on
  ticks 20436 and 23286.
- **Umber Wall Star 2 retaliation.** Mechs-per-target controls the
  Hovertrain assignment. The order's do-not-disturb value of 1 sets bit
  0x02, while the attacker check at 0x21b4d tests bit 0x01. Either Star 2
  mech can respond first. Both acquire scenario priority (bit 0x40),
  which survives the first mech's switch to the player. At 0x21bd4 that
  bit stops its star mate from taking over the attack, so the second mech
  stays on the Hovertrain. The DOS probes shortened the sleep order and
  supplied the attacker reference with both targets in range. Reversing
  who was attacked first reversed which mech retaliated in the original.
  The port replay shortens the same sleep order and lands a player shot
  on the Dire Wolf or Stormcrow. It checks damage and both assignments
  before and after supplying the second attacker event.
  In a separate stationary SVGA run at 14 ticks per update, the second
  gunship aims at the mine's centre at (−18547, 2281, 58708). DOS rounds
  the transform about the block centre before placing the mine. The
  port combined the translations in floating point, putting the target
  1 cm east. That difference shifted the first torso demand on tick
  11746 and moved the gunship past the 10° firing cutoff on tick 21518.
  Fixed-point block placement carries the match through the firing check.
  On tick 33782 the original measures the second gunship's shot sound
  from its controller centre at 100 m altitude (0x52557), out of the
  500 m audio range. Using the port's ground reference put it just inside
  range and consumed an extra sound pitch roll. Measuring from the same
  centre as DOS carries the match through that shot. Later, clearance added
  for depth-buffered rendering raised the Hovertrain's aiming midpoint by
  5 cm. Using its authored vertices for the DOS target point restores the
  LRM launch pitch on tick 52934 and the fragment bounce on tick 53452
  (0x2ba36). A later gunship collision detaches two pieces from the last
  placed hull on tick 55328 (0x27212). The port had moved the hull 175 cm
  east before detaching them. Detaching during the damage call restores
  both kicks on tick 55426, the bounce from body 4 on tick 55902, and all
  840 Gaussian draws through tick 56126. When the rebound hits another unit,
  DOS uses that contact's normal and velocity for damage (0x27109 and 0x27212).
  It measures the bearing against the mover's last placed torso (0x209a6).
  This restores the right-arm hit on tick 32942 and leaves the gunship's left
  torso armour intact on tick 57316. On tick 61614 the Hovertrain's destruction
  emits eight fragments before its three wreck pieces detach. The missile
  impact emits four more fragments afterward (0x51b70 and 0x50bbc). The additional
  WTB pieces use the common parent's transform (0x503fd and 0x50423), so the
  wreck matches all three recorded launch positions and velocities. Removing
  the early bounce on tick 61740 carries the match through all 15,406 draws in
  the 410-second SVGA capture.
  At 320 × 200 with 19-tick updates after startup, the gunship finishes its
  firing check before rolling to leave the attack after it loses its weapons
  (0x2e892 then 0x2c51f and 0x2c55c). Preserving that order on tick 54560
  matches all 12,343 draws through the end of the alternate capture.
- **Bronze Anvil Gauss mount.** Ground vehicles also use convergence pitch at their
  weapon joint (0x276a9) and half the aim pitch at the sight pivot (0x27710). This puts
  the Wolf Tank's Gauss launch at (−20903, 346, 285) on tick 1960 and brings the impact
  debris onto its original bounce update at tick 2506. A moving unit can also kick
  a detached part out of its path (0x20570 and 0x2bbb0). The Wolf Tank kicks its
  turret on ticks 8884, 8903 and 8922. The first kick plays KICKCHNK before the
  laser impact cue. All 3,605 draws match through tick 10993 with Sound Blaster
  audio enabled.
- **Plum Wine flank jets.** The controller checks the movement waypoint against the
  torso arc (0x2e335). It checks after avoidance and skips the request once the mech
  finishes turning toward the enemy (0x2d350). This releases the jets on tick 8219.
  All 840 draws match through tick 10993.
- **Taupe terrain contact.** DOS keeps the fixed-point face normal built by 0x3a4b9
  and projects the first repair vehicle's collision onto the integer contact. The
  reflected motion uses that shortened ray (0x1dbd0 and 0x1fee6). This reproduces the
  turn away from the steep face. The DOS loader queues the THNG nodes from all
  models (0x4edbb). The repair vehicle contributes no nodes, but its controller
  still takes two from the queue (0x4e540), so the controllers after it drive nodes
  in the next model. Restoring those bindings and the fixed-point aim ray places
  both missile impacts at their recorded coordinates at tick 10366. With irregular
  updates, the Kit Fox lands on a face boundary at tick 11696. The DOS floor query
  tests its vertices in whole centimetres (0x1ca00). This finds the floor at 2,664 cm
  and lets the Kit Fox return to attack on tick 12907. All 2,677 irregular draws match
  through tick 16404. All 1,575 regular draws
  match through tick 10993. A separate ground fallback (0x50b75) clips a projectile segment to
  the floor height sampled at its negative endpoint. Three Taupe missiles now burst at the
  recorded crossing points, restoring the debris bounces on tick 11069. The longer replay matches
  1,997 draws through the next Gauss impact. The DropShip controller's eye sits at its flight
  altitude (0x532c0). Using that position to aim the next model's joint restores the Gauss
  muzzle to (−27557, 2830, 9382) cm at tick 12019 and the bounce at tick 13273. DOS reads the
  slope threshold from the planet record (0x4e6e6). On Temper Edge the setting is 1.0, so a
  carried slope normal adds no drag on the flat approach. The repair vehicle settles at the
  recorded point and the grazing missile bursts at (4493, 0, 19839) on tick 16085.
  All 3,538 draws match through tick 21823.
  On the longer SVGA capture, the repair vehicle loses its centre torso
  on tick 36498. DOS releases the windshield through the head location
  before the remaining centre subtree (0x258cd). Applying the vehicle
  detachment sequence to class 2 assigns the original launch velocities
  to all nine pieces. The windshield bounces on tick 36554. All 7,793
  draws match through tick 40208, and both result files match byte for byte.
- **DOS debriefing records.** Paired ejections in Pyre Light and Cadet Training report the
  failure at 15 seconds. `MW2MSN.CFG` now records the resolution time and leaves it at −1
  on an early exit. In the successful Cadet Training replay, the same throttle preset and
  autopilot route clear Alpha, Beta, Gamma and Delta. The port matches both DOS debrief
  files byte for byte, including the 137-second result, authored objective spacing, and
  deployment totals in `MW2CAR.CFG`. DOS career counters separate mech and vehicle kills,
  and count the removed player mech in the allied total for ejection and destruction.
  The driven second Wolf Trial also matches both files byte for byte, including the
  47-second result and weapon statistics from both sides. Its 815 matching draws include
  a live missile launch warning and the direct cockpit shot sound (0x287f0), which
  uses the same pitch draw as positional shots.
  The DOS damage handler tallies credit before it checks the damage amount and
  location. Losing an individual location through structural damage or a critical
  can return without clearing the owner (0x26503 and 0x26536). The following damage
  call then credits the same projectile. The port now records credit in its damage
  handler so the Aquiline Fire career report includes 56 hits instead of 50. Both
  debrief files match byte for byte in all eleven stationary 640 × 480 captures
  that wrote fresh files. Those captures are AMY_SCN1, AQUASCN1, BRO2SCN1,
  BRONSCN1, CIN2SCN1, FUC2SCN1, GOLDSCN1, IRENSCN1, PINKSCN1, RUS2SCN1 and
  SILVSCN1. At tick 5312 in Aquiline Fire, DOS counts the direct hit and the next
  blast call. At tick 7991 it counts the fatal hit and clears the attribution
  before the wreck's blast. All 56 credit events match their original ticks.
  Both debrief files also match in every 320 × 200 capture that wrote fresh
  files. Those nine are AQUASCN1, BRO2SCN1, BRONSCN1, CIN2SCN1, FUC2SCN1,
  GOLDSCN1, IRENSCN1, PINKSCN1 and RUS2SCN1.
  In the fourth Cadet Training combat replay, the instructor resumes its interrupted
  navigation order when its attacker dies. Detached parts join the collision list
  immediately (0x2b500). The remaining pulse hits the wreck at the original point.
  The next area-damage call counts the hit in the career record (0x509a1 and 0x26351).
  Both files match byte for byte at the 19-second failure. The instructor's
  return order resolves the star's return point (0x172a0). The DOS simulation
  stops before the exit fade, leaving all 1,058 draws matched through the
  simulation's last update.
- **Aquiline Fire's simultaneous pulse hits.** The DOS animation lists run the newest tracks
  first. The rotating torso and weapon tracks share the normalization countdowns even
  when the controller overwrites their displayed orientation (0x1e0b0 and 0x27710).
  With that order preserved, the Gargoyle's sights and both pulse launch vectors match
  exactly. Both shots hit their original locations at tick 6804, and the full variable-cadence
  reference matches all 861 draws through tick 6995.
- **Instant Action attack weaving.** The DOS controller runs a second obstacle check after
  setting its base steering and throttle (0x2c362). An unobstructed forward probe can
  leave an obstacle remembered from the previous scan. The second check then keeps the
  newly written steering without the 450-unit weave bias until the next scan. This
  restores the approach routes in Jill and Mary and both pulses that hit Mary's dome.
  The alternate 60-second replays match all 360 and 432 random draws, respectively.
- **Arkham Bridge pursuit.** DOS chooses the first eligible structure in mission order. The
  Stormcrow clears its reverse command during startup (0x28141) and probes for obstacles while
  the manoeuvre's reverse input is clear (0x2d94e). The moving target's path uses 16.16
  interpolation and whole-centimetre servo steps (0x1bed3 and 0x49b80). Reverse movement reads
  the gait sampled by the previous controller update (0x26a5c). NPC movement checks the camera's
  selected scenery representation. The Stormcrow follows the native path past an offscreen
  building at tick 4647. The 38-second capture matches all 1,095 draws. Later, the broken
  wreck panels take their placement vertices in the parent's frame (0x50423). A destroyed
  building stops contributing its cached collision box during the update that destroys it.
  The segment through a flat pavement uses its authored height for collision (0x1ea20),
  so the pursuer remains at ground level and its later shot hits the recorded point. All
  2,018 draws match through tick 10993. DOS rounds the local bounding centre down before
  transforming it into the world (0x37f60). This restores the Kit Fox's pitch demand at
  tick 13805 and both bounces from the Gauss impact at tick 14071. The extended capture
  matches all 4,465 draws through tick 21823.
- **Live AI warning timing.** The full DOS weapon dispatch loop at `0x52080` matches the port
  when an AI changes targets and starts a second LRM volley while its first is still active.
  Each release retains its slot's original homing reference, and the second warning uses the
  new target. A stock Golden Spade replay matches all 30 launch and warning events through
  tick 2841. The Warhawk's first LRM volley sends its warning to the player at tick 2282.
  The second slot starts releasing on tick 2324 while the first is still firing, and all
  20 LRMs keep the same player lock through tick 2730. The native launch trace reads both
  fields of the lock at `0x52620`, where unit ID zero and kind `0x200` identify the player.
  With a Mad Dog starmate and the player pressing 5 at the opening, the original and the
  port both warn the starmate at ticks 2254 and 2436. All ten missiles from the first slot
  retain their starmate lock. The ten missiles from the second slot fly unguided. All 20
  releases match in order through tick 2884, including updates with one shot from each slot.
  A directed Golden Spade replay uses the same roster and ordinary cockpit controls. The
  player pans left and hits the Warhawk. DOS moves the torso using the previous demand, then
  checks the positional motor sound using the new demand at `0x282af`. Each admitted sound
  request advances the combat random table before the other units update. Matching that
  sequence restores the Warhawk's opening fire and all 18 motor requests in each of two
  paired runs. Both builds match the warning to the player
  on tick 2800 and the two remaining LRM releases on ticks 2814 and 2870. Both LRMs still
  track the starmate. A second timing variant matches the LRM warning to the player at
  tick 2660, after the last round from the earlier slot leaves on tick 2618.
  Separate Golden Spade captures holding Up confirm the same update order for pitch.
  The demand first changes on tick 1694 and the pose first moves on tick 1708, following
  the previous demand by 14/36 of the remaining angle on each captured update. All 189
  demand and pose samples match to 0.01°. Aligning the Up input to the recorded DOS
  keyboard queue in Bronze Anvil preserves all 13 Nova landing camera samples.
- **Dropship aim and projectile convergence.** A paired Sable Flame replay places a stationary
  Mad Dog south of the second DropShip before tick 1512. DOS places the non-animated
  TURRETD rig at its controller centre. Its first articulated node has zero local translation
  in the capture. Applying the same placement in the port moves the sight and mounts
  1,700 cm along the world Z axis. The controller aims from its centre as in Golden Spade,
  and the convergence ray starts 80 cm below it at the posed sight.
  At 0x53366 and 0x527e1 the original fires a PPC on tick 3234 and lasers on ticks 3360
  and 3416. The port now matches the three sight origins and projectile starting positions
  to the centimetre. Applying the original sphere carry check to the turret's shots matches
  the left-arm hitbox and contact heights of the first two laser impacts at ticks 3444 and 3500.
  Sable Flame includes the compact `MW2_SHT2` pool. The first PPC strikes the floor on
  tick 3682, but the original has no slots for that ground effect and consumes no sound-pitch
  draw. The port now loads the mission's pool and its matching animation record, so the next
  laser volley starts at tick 3780. All 644 recorded draws through tick 6986 agree on table
  index, value, and modulus. The deployment landing sound is logged against the preceding
  tick in the port because movement calls it before advancing the simulation clock.
  Cold Crescent includes `MW2_SHT1`, which supplies its scripted nuclear effect.

### Projected collision faces and DOS effects

- DOS scenery collisions at 0x20a50 read the Collision Damage setting before
  applying damage to either the ’Mech or the structure. The handler takes
  the integer octagonal speed, subtracts 200,000 in 16.16 units, and divides
  before tripling the damage and discarding its fractional points for the
  structure. Scenery destruction can consume the retained attack credit
  at 0x51aa0. A collision alone gives no kill credit. All 1,254 focused
  comparisons match, including the first whole point of damage and scenery
  with zero authored hit points.
- DOS 0x20930 compares the contact normal against −56,756 and 46,341 in
  16.16 units. It truncates the tonnage-scaled head damage and shifts the
  damage down before applying it to each leg. All 3,708 focused checks
  match, including the exact threshold values and odd damage amounts.
  The landing check uses the same upper threshold at 0x271d9.
- The DOS collision handler at 0x209a6 reads the 16.16 contact normal,
  heading, and torso twist. Both scenery and unit impacts use the original
  angle table and the last placed torso for players and AI. All 8,610
  focused checks match, including the inclusive arm boundaries and angles
  crossing 180°. In Pyre Light, a turning Firemoth collides with the
  chemical plant. The original executable assigns 149,394 units of 16.16
  damage to the left torso using the measured contact and last placed
  pose. Advancing the turn first sends that hit to the left arm.
- The DOS movement retry at 0x27109 can leave the original unit pointer
  and replace its collision normal with a wall's. At 0x27212 the damage
  uses the original unit's relative speed and the wall's bearing. In
  the straight-on test the wall redirects 105,864 raw damage from the
  left torso to the right torso. A zero-length retry preserves the
  unit's bearing and doubles the rebound at 0x2713b, producing −903,750
  instead of −451,875 raw Z velocity in the test. The full movement
  and damage instructions match 1,608 comparisons for player and AI
  movers, including a clear rebound and a second unit collision.
- If scenery is struck first and the retry contacts a unit, DOS
  0x27205 selects unit damage and 0x272a4 selects cue 240. In the
  fast wall-rebound test, the mover takes 45,369 raw torso damage
  with the structure still at 100 HP. The original port applied
  120,987 raw torso damage, took a point from the structure and played
  cue 200. The below-threshold unit hit plays cue 240 with zero damage.
  The cue volume uses the Z velocity the unit scan wrote into the
  attempted vector. With a sphere as the first contact, both scenery
  outputs at 0x27115 are zero and the mover keeps the projected Z of
  38 cm in the test. All 3,514 player and AI comparisons match across
  both shapes and both Collision Damage settings.
- DOS 0x20570 visits loose wreck parts and solid scenery spheres in
  collision-list order. An earlier solid sphere ends the test without
  moving the loose part. When a loose part comes first, DOS can kick it
  and skips later spheres. The face intersection in 0x1fca0 still runs.
  A stationary overlap skips later spheres without a kick. All 16,064
  movement comparisons match, including both list orders, online and
  wreck controller states, and a wall behind the overlapping spheres.
  The 59 scripted objective runs all succeed under sanitizers with
  zero fallbacks. Disabling only the falling-wreck kicks restores
  nine of the ten changed completion times. In Maroon Flower, the
  trace records a detached part ahead of two solid spheres in the
  collision list before the first changed hit. Letting the later
  spheres block the move again restores the previous 275.4 s finish
  time in the control, compared with 268.4 s using the DOS order.
  In SWISSCN1 the pilot switches to aiming at a Nova's posed parts
  after measuring a 12 m gap from the unit origin.
- On an initial sphere-only impact, DOS 0x269ab initializes the first
  scenery pointer to zero and 0x1fd97 leaves it there. At 0x20a50 the
  mover still takes damage. The scenery damage handler at 0x51b7e
  rejects the null object. In the executable fixture the mover takes
  120,987 raw torso damage and the structure stays at 100 HP. With
  clear flags at address zero the player hears cue 229. The previous
  port took one hit point from the structure and used cue 200.
  All 4,518 checks match across direct sphere, wall and unit contacts.
- The DOS segment fallback at 0x1c720 clips a type-3 scenery sphere at
  its integer projection distance, retains the ray direction, and leaves
  the sphere normal available to subsequent queries. A start inside the
  sphere uses distance 10 and derives its normal from the segment start.
  A zero-distance projection leaves the ray unclipped. The fixture
  matches all 2,504 comparisons, including an overlapping second sphere
  and types 4 and 6, which the movement ray skips. The stock DOS archive
  has no authored type-3 objects, and the Jills of Duty collision list
  contains none during the speed discrepancy.
- When a type-6 scenery sphere is the second contact, DOS 0x1fd97
  leaves the caller's previous scenery pointer in the retry slot.
  Running the original frame dispatch from 0x15d84 through 0x24810
  and both movement callbacks shows the units using the same stack address. A clear
  wall rebound leaves a zero slot for the next unit-to-sphere rebound
  and that unit keeps Z = −40 cm. A wall rebound blocked by a second
  wall leaves its pointer and the next unit restores Z = 0 cm.
  Inserting a turret with an active rotation writes zero from the
  matrix builder at 0x3b4d6 for all tested angles. Inserting an aircraft
  writes an angle-dependent value at 0x3b4c9. At zero angles it writes
  0x20000000 and the second unit restores Z = 0 cm. Both callbacks replace
  the preceding unit's value.
  The port trace of 139 archived mission replays found five sphere
  retries, all on the Summoner in the extended Bone Machine run and all
  returning the same sphere as the initial impact. The replay matches
  all 12,007 recorded DOS random draws with the port's current projection.
  Forcing every sphere retry to stop first changes a draw's range at DOS
  tick 29,404. Forcing a stop at one recorded contact at a time leaves
  the draw sequence intact. The original capture contains no actor pose
  or saved stack value at those contacts, so it cannot resolve each retry.
- The 16-bit Titanium executable's face tests at `0x1001941a`, `0x10019730` and `0x10019a46`
  use a half-open bounds check and visit edges in reverse order. The interpolated crossing
  is compared as a signed floating-point distance. All 20,285 projected-face cases match,
  including concave outlines, corners, edge points and both windings.
- DOS weapon dispatch sets a shared first-shot flag when it visits a fresh volley
  (`0x5242f`). The next successful release consumes it (`0x524bc`), including a release from
  another slot. The differential test covers both slot orders and waiting volleys.
- DOS effect lifetimes come from `0x9f900`. Creation at `0x5137e` adds the creating frame's ticks.
  `0x515c0` visits effect slots in order, applies splash damage, then subtracts the current
  frame's ticks. `0x517c0` visits unit slots in reverse order. At `0x51186` the effect admission
  check uses the integer distance estimate instead of Euclidean distance.
- `0x25740` detaches destroyed locations during the damage call. The port now creates those
  bodies before allocating an impact's effects or moving on to the next splash recipient.
  A skeleton can identify its root as its own parent. The detachment walk no longer revisits
  that root as a sibling of its child. This fixes the stack overflows in the headless
  Iron Piston and Jills of Duty runs. Both finish with zero fallbacks under the sanitizers.
- The objective sweep now computes the scripted pilot's DOS aim from the posed eye offset.
  The fixed body height aimed too high at the small Cadet gauntlet targets after the simulation
  switched to the live eye. Both gauntlets complete in 57 seconds. All 59 scenes complete with
  zero fallbacks under AddressSanitizer and UndefinedBehaviorSanitizer.
- The animation task sets the slow-drive flag before movement. The unit controller reads it at
  `0x27f1a`, after movement, and sets the servo period to 91 ticks. Applying it during the
  animation task slowed a unit one movement update early. The Bronze Anvil and Umber Wall
  replays again match their recorded aircraft positions within their original tolerances.
- In the DOS Maroon Flower sweep, the contact trace showed the waiting pilot blocking the
  limousine as it turned toward Nav Omicron. The sweep pilot now steps aside for protected
  units on a direct route. The convoy finished in 271.1 seconds with zero fallbacks.


### Mixed Titanium archive follow-up

- The raw Titanium archive includes scenes from multiple editions. The BWD loader tries exact-name
  lookup when a packaged ID fails to match or an external include has a packaged default. Apache's
  world loads again. Cali's packaged navs load, but its seven opposing stars require a live roster.
  The ten Mercenaries `MIS0` through `MIS9` templates require `RANDWLD1.BWD` from the original
  generator. The sweep reports the missing world before starting a simulation.
- Thirteen stock MEK records have stale checksums. The reader matches the name, size, checksum pair,
  and payload fingerprint before accepting them. All 19,939 Titanium records verify with that
  compatibility path. Mercenaries loadouts use the weapon entries from Titanium's
  `MERCSW.DLL` (0x68-byte rows, file offset 0x98648), leaving existing base-game weapon entries in place.
- The original objective sweep completed 127 of the 161 entries. The updated sweep reports
  148 successes with its default loadout, including Cali's timed objective with no opposing roster.
  Counting `SPA1SCN1` with the stock `WHK02STD` Gauss loadout and excluding that Cali result
  gives 148 verified objective completions. `ZACKSCN1` still times out. The carrier can be brought
  down with live fire, while `ZACKENS1` and `ZACKENS3` still prevent the defense objective finishing.
  The return objective now uses the scene’s Airlock, `ZACKGOU1`.


### Offline mission follow-up

- The stock fighter records put the model at a large offset above its base. AIRCRF1D stores
  395,000 cm and SHILONEA, CHIPPEWB and STINGRAB store 213,000 cm in MGEO, with the negative
  offset at +8. The simulation now uses those offsets for posing, aiming and hit tests.
  ZACK’s moving class-2 target uses a DUMMY model. Its mission task now follows the authored
  path without drawing a model. ZACK and Station Defense pass with the default Timber Wolf
  and zero fallbacks.
- The original DOS GBL Cali scene includes CALIWLD1, eight start points and eight network
  stars. Titanium omitted the includes while retaining the records. The loader restores the
  packaged terrain and start points and accepts supplied star files. Running
  `sweep_objectives MW2.PRJ -offline-net -no-fallback APACSCN1 CALISCN1` checks one local
  player against one AI opponent in Apache and seven in Cali. Both complete with zero fallbacks.
- World construction, scripted object tasks and building metadata all read the loaded scene
  tree. This includes externally supplied BWDs. The ten Mercenaries templates in the raw-archive
  sweep expect generator output. A local fixture exercised the hand-off path.


### Titanium single-player mission coverage

- The 8-bit and 16-bit `Install/*/MW2SHELL.DLL` files from the original Titanium disc name
  the same 54 distinct scenes for campaign, training, and Instant Action. The two campaign
  tables contribute 32 scenes, training contributes 12, and Instant Action contributes 11,
  with PINKSCN1 shared by the campaign and Instant Action.
- All 54 scene names appear as successful with zero fallbacks in the Titanium objective
  sweep. The ten `MIS0SCN1` through `MIS9SCN1` records appear in the shared PRJ archive but
  are absent from both Titanium single-player shell tables. The 151-of-161 count above
  describes the raw archive sweep. The shipped Titanium single-player campaign, training
  and Instant Action objective coverage is 54 of 54.

### DOS controller and star order checks after v2.77

- The order program overrides equivalent default conditions at 0x21770 and 0x21864. FRECON uses 250 m. The single interrupted-order slot (0x22723, 0x23334) stores unit, structure and waypoint references. After a restore, 0x2160c continues with the next rule in the restored program. Disengage resolves the star's home reference at 0x239c2 and 0x172a0.
- Missile tracking uses the vertical centres from 0x2a210. Of 680 unequal-height checks, 96 differed when measuring from the feet. All agreed after the change. The clear-path test at 0x2bf20 adds one turn before signed division. Normalizing a negative remainder disagreed on 15 of 6,151 cases. The corrected implementation matched all 6,151. The turret traversal comparison now requires exact angular agreement.
- A DOS mech runs its AI at 0x27812 and updates weapons at 0x27836. Jet heat enters the accumulator at 0x27c35 before cooling at 0x28160. Deferring jet heat to the next update kept the Amethyst attacker in manoeuvre 5 one frame too long at 31.803 s. The existing irregular replay again sees both weapon 25 pulses at 43.07 and 43.36 s.
- The initial slope limit at 0x961e8 is 8192 in 16.16, and 0x4e6e6 only replaces it for positive PLNT values. Fourteen stock missions rely on this default. The middle recoil phase lasts 91 ticks while the servo uses 90 (0x3ff40, 0x3fd90). Comparing 545 recoil samples at 14 frame intervals reduced 115 discrepancies to zero.
- The objective sweep now checks class 5 aircraft against the DOS object centre. Umber Wall's eight gunships sit 100 m above their ground reference. The 15 m tolerance is unchanged. The Swiss Nova initially exceeded that tolerance. The follow-up below explains why.

### DOS damage, objectives and scoring follow-up

- At 43.5 seconds in SWISSCN1 the inactive Nova model lagged the collision model by 1,697 cm. The sweep now uses the active parts for both the centre and leg checks. Switching back to full detail via the camera or target display refreshes the pose immediately. The hip height is 3,850 cm on both paths. The sweep keeps the 15 m tolerance.
- DOS limits a mission node to 16 eligible targets after class filtering (0x4d6cf). The limit applies to both objective evaluation and AI assignments. The other editions retain 40 slots. The radio copy at 0x15f00 collapses runs of spaces. Both caption paths use the 51-byte limit at 0x41c5a and 0x41cc4. The campaign report retains its original text.
- 0x52b20 empties a launcher's usable ammunition while preserving the bin count. In an isolated LRM 15 test, dumping three rounds and hitting the bin at 0x25960 reduced internal structure from 19 to 13. The launcher counter went to −3. The next launcher critical still generated voice requests 22 and 0 once. The harness intercepted the secondary explosion, so this measurement covers the immediate damage only.
- The DOS damage routine at 0x26270 applies armor loss even after an arm is detached. 0x264a4 sets the breach bit during shutdown and startup. The audit case `dos_breach_sequence` compares 56 successive states across left and right torso hits, front and rear armor, and both power states. It compares signed 16.16 armor and structure directly. Hits on detached limbs can leave negative structure (0x2577f). Health reports count it as zero, as in the DOS status record at 0x44d07. It also checks the number of 0xec sound requests after each hit.
- The DOS shell sets 53-bit precision at 0x59d11 and truncates the difficulty adjustment at 0x22691 via 0x4a992. On Apple silicon a fused multiply-subtract could reduce the Easy penalty by one point. For a 5,125-point mission the penalty is 1,025. The promotion replay now ends at 5,600 career honor.

### Burning Chrome encounter checks

- GREYSCN1 has separate radii for the visible Nav Rho marker (100 m) and the hidden greyGOU1 trigger (420 m). The replay moves the player from 425 m to 415 m west of Rho after startup. The trigger succeeds and both Kit Fox power-up notices arrive together. The visible nav remains unreached.
- At 30 and 60 FPS the stock Timber Wolf can destroy the northwest panel with group fire. The replay starts at a fixed elevated position, aims by holding Down for 1/15 s and fires with Space. It checks for 25 HP beforehand and the panel's destruction afterward. The array objective remains active. This isolates weapon and objective behavior. The elevated position has not been reached on foot.
- Run the new sequences with `--only dos_burning_chrome_ambush,dos_burning_chrome_array_fire`. The DOS comparison suite also initializes the full DOS mode in the simulation shim so the combat rules and centre-torso split agree with the game.
