# Changelog

## v2.90 (2026-12-31)

### DOS mode

- In TAUPSCN1, landing on a Kit Fox no longer makes it switch targets after ground contact clears the collision. Active bumps still provoke retaliation.
- In Bronze Anvil, let the gunship steer toward its restored navigation point on the same update it stops targeting an enemy.
- In TEALSCN1, use the last accepted contact normal when debris hits a surface again. A later rejected collision no longer changes the rebound.
- In Umber Wall, preserve the signed vehicle heading and the pose just before a landing impact when a wreck breaks apart. Stationary wrecks now use the same rotation for their fragments.
- Play the player’s jump-jet cue after incoming damage on the same update. This keeps the random draws in DOS order during combat.
- Position footsteps and motor sounds at the moved chassis. Use the earlier cockpit position for distant landing sounds so that a landing outside the 500 m range does not change the next AI decision.

### Tests

- Add eight DOS replay checks for TAUPSCN1, TEALSCN1, Umber Wall, BROWSCN1, Bronze Anvil and Golden Spade.
- Compare the keyboard driver map count against the same CD without the custom map. This allows discs that also supply joystick and mouse maps.

## v2.89 (2026-12-29)

### DOS mode

- Use the current cockpit stride and impact shake when deciding whether distant shots and footsteps are audible. This keeps weapon timing in sync with DOS in RICOSCN1 and Golden Spade.
- In Silver Staff, preserve a grounded Nova’s steering when a new order cuts thrust. Disable contact as a rest order takes effect so the Nova can coast to its stopping point.
- In Sable Flame, keep direct waypoint steering during a stall and leave sighting dispatch with the designated leader. Finish the current step before rolling a new startup delay.
- Let a destroyed ’Mech finish its animation keys. Use the wreck model when it breaks apart and retain flying debris during the end camera. On a second leg loss the head comes off before the arms.
- Clear the old ground offset when a vehicle follows a path. This restores the placement and bounce of transport fragments in Umber Wall.

### Tests

- Add 13 recorded DOS input sequences covering sound range, mission orders, movement and wreck debris.

## v2.88 (2026-12-28)

### DOS mode

- Let a destroyed ’Mech finish its pending step while the standing wreck holds its pose. This restores the last footstep and the surviving Kit Fox’s route in TEALSCN1.
- Use the wreck model’s collision sphere for a head knocked off an enemy ’Mech. This restores the bounce and subsequent combat timing in Silver Staff.
- Keep the current enemy bearing and distance when a returning pilot’s waypoint has disappeared. This fixes the Stormcrow’s turn in Silver Staff.
- Use the DOS distance calculation on both sides of Golden Spade’s shield. This stops the Warhawk from walking through the dome while letting defenders leave from inside.

## v2.87 (2026-12-28)

### DOS mode

- Release the jump jets when a new mission order interrupts an attack. This fixes the Falcon Nova landing late in Silver Staff.
- Use the current cockpit walking pose to check the range of other mechs’ footsteps. This restores the DOS sound timing and the Kit Fox’s route in TEALSCN1.
- Preserve forward wall rebounds in Garstedt. Reverse still lets a stalled ’Mech back out of a Falcon Trial corner.

## v2.86 (2026-12-28)

### DOS mode

- Fix a one-frame error in reverse movement after limb loss. The damaged mech now follows the recorded DOS path in MARYSCN1.
- Fix a Silver Staff collision where the Gargoyle stopped against a building after bumping the Dire Wolf. AI mechs now use the same scenery checks for the rebound as for the initial move.

### Tests

- Report a missing or incomplete audio fixture in test_port before reading track data.

## v2.85 (2026-12-27)

### DOS mode

- Correct formation positions, follow orders and leadership changes after a pilot dies. Surviving wingmen now aim from their own formation after taking command.
- Match more of the original attack turns, obstacle checks and jump decisions. Turrets finish pending volleys when they come back online.
- Fix proximity damage and hit credit, prevent extra shots after a killing hit, and correct detached limb collisions and wreck motion.
- Restore the original timing of scenery destruction and explosion effects, including the extra blast definitions in TEAL.
- Make Cold Crescent’s gates slide and settle like the DOS gates. Moving scenery now uses its last displayed model for obstruction checks.
- Correct cockpit and wreck camera positions used for positional audio. Footsteps and scenery sounds near the audible range limit now have the correct effect on combat randomness.
- Match keyboard repeat timing for weapon groups while retaining continuous fire for held driver controls.

### Verification

- Add regression tests for combat, formation changes, moving scenery, sound timing and controls. See [the AI audit](https://github.com/BatMahn/MW2-Port/blob/v2.85/tools/audit/AI_PARITY.md) for the scope of the DOS comparisons.

## v2.84 (2026-12-27)

### DOS mode

- W and L now toggle image enhancement and light amplification independently. Switch off wireframe to see the amplified view if L is still on.
- Restore the elapsed clock on F12 for missions without a time limit. Correct VGA objective spacing, title underlines and status alignment.
- Use the original menu frames and volume controls for each DOS resolution. At 320×200 the frame now fits the menu text.
- Select front or rear armour using the original projectile angle near broadside. Keep the Fire Moth’s MASC control available after a critical hit destroys its equipment slot.
- Let heat warnings and shutdown timers advance while Coldmiser is active. Correct the heat-rate gauge, the final overheating warning and residual movement heat as an AI mech coasts after shutdown.
- Match more of the original AI’s aiming, firing, flanking, obstacle avoidance and missile dodging decisions. Apply torso traverse limits to the next steering input.
- Use the original scenery geometry for collisions and target brackets. Handle a second obstacle after a rebound, contacts with intact ejected mechs and the ground slope beneath falling wrecks.
- Update the Burning Chrome comparison to account for cockpit damage consuming random numbers. Add regressions for combat, movement, AI, menus and objectives.
- Fix the input test’s math library link and verify both keyboard-only and mixed-device DOS control maps. Use the original CD database for the DOS title audio test when available.

## v2.83 (2026-12-27)

- Close the missing west end of the projecting section on Silver Staff’s isolated tower in non-DOS editions. The repair uses the adjoining panel’s material and leaves collision geometry and original archives unchanged. Thanks to KHORG for the [VOGONS report](https://www.vogons.org/viewtopic.php?t=112997&start=280).
- Add a rendering regression test for the opening. DOS mode retains the original geometry verified in DOSBox.

## v2.82 (2026-12-27)

Mission corrections for non-DOS editions, based on [KHORG's reports on VOGONS](https://www.vogons.org/viewtopic.php?t=112997&start=280). DOS retains the original mission behavior. No game archives are modified.

- Silver Staff now shows and activates the two secondary destruction objectives at mission start.
- Velvet Hammer’s Nova and Mad Dog can each attack the Hoverlimo as soon as their own hangar door is destroyed. The Hellbringer engages at the ambush trigger. The hidden waypoint is optional and the objective spelling is corrected.
- Golden Spade announces Nav Alpha at dustoff. Both clans’ final training missions spell “Veteran” correctly.
- Rogue Chariot’s two bridge Kit Foxes use standard Kit Fox walking speed with their original weapons.
- Extend the Wolf Trials’ view distance by 25% in editions that use the original limit. Modern already extends it.

Windows builds now always select release mode, including local builds. Both Windows packages retain the checks for debug data and symbols.

## v2.81 (2026-12-21)

- Fix DOS pilots counting an interrupted building attack as active while retaliating against another mech. Pilots shut down by heat also stop claiming enemies and receiving mission assignments.
- Match the DOS F6 armor display at different resolutions, including fractional damage, the front and rear torso bars, and the colors for stripped torsos and detached arms.
- Preserve DOS internal damage counters on repeated hits to detached parts. Destroyed locations still contribute zero health.
- Apply slope resistance on landing, preserve whole-centimeter vertical movement and clear stale collision state after a free vertical move.
- Restore the DOS order of landing sounds and damage rolls, which can change leg critical hits after a hard landing.
- Break apart falling wrecks on impact and recover the rebound direction when movement starts at the center of a spherical obstacle.
- Match DOS rounding for collision damage and 32-bit arithmetic at extreme fall and jump-jet velocities.

## v2.80 (2026-12-21)

- Fix purple HUD lettering edges and discolored menu borders in high-resolution DOS missions that retain sky or ground pixels, including Velvet Hammer. Thanks to [KHORG](https://www.vogons.org/viewtopic.php?p=1463674#p1463674) for the report.
- Show destroyed side torsos in red on the DOS player damage outline while the detached arm turns black.
- Compare Burning Chrome’s Kit Fox combat rules and the approach to its hidden ambush trigger with DOS.

## v2.79 (2026-12-20)

- Preserve DOS 32-bit distance arithmetic for extreme inputs found in three Jenner IIC mission sweeps.
- Match DOS angle wrap when large animation rotations cross the signed 32-bit boundary. A synthetic replay exposed the difference.
- Add a [DOS parity scorecard](DOS_PARITY.md) and expand the audit checks for enemy fire, sighting, manoeuvre startup, weapon data and angle wrap.

## v2.78 (2026-12-20)

- Restore the DOS recon approach distance, rule priority and timing when pilots change orders, enter combat or resume a patrol.
- Keep a pilot's interrupted target or waypoint through a counterattack. A second interruption replaces the saved order as it does in DOS.
- Let starmates defend selected structures, retain patrols when engagement changes and return to the star's home point on Disengage. Correct which pilot responds when a hostile attacks a teammate.
- Use object centres for player and AI missile locks. Match DOS turret rotation across 180 degrees and the firing arc at the wrap point.
- Correct weapon mount assignment on the BattleMaster and DropShip turret, empty-ammo checks, interrupted volleys, and the difference between offline mechs and powered turrets.
- Use the prior heat reading for AI fire decisions and MASC penalties. Keep cockpit heat alerts local to the player and correct breach and critical damage handling.
- Restore feet-to-torso alignment, coasting after leg loss and jump-jet steering on the final ticks of fuel. Distinguish absent jet equipment from disabled equipment.
- Read the DOS default slope threshold on maps without a positive override, including Burning Chrome. Match the timing of stride changes, landing damage, positional sound and cockpit recoil.
- Initialize the first frame's model and collision detail from the drawable window size. Pin camera-dependent screenshot tests to the Mad Dog used for the reference frames.
- Refresh the full-detail mech pose when the target display or camera switches models. This fixes a one-frame position error after landings.
- Match DOS armor loss on a stripped side torso and its detached arm. Record a breach while powered down so it stays silent after startup.
- Keep launched missiles in flight after a launcher critical. Track launcher damage separately from ammo exhaustion and preserve the DOS risk of a bin explosion after dumping ammo.
- Limit DOS objective and AI target lists to 16 eligible objects. Remove padding from radio captions and apply the original 51-character limit.
- Correct a one-point Easy difficulty honor error on Apple silicon that could affect promotion.
- Add standalone AI, combat and movement tests and two Burning Chrome replays covering the Kit Fox ambush and solar panel damage.
- Fix compilation of the legacy OpenGL renderer on macOS with both SDL2 and SDL3.
- Exclude simulation probes, the scripted replay runner, weapon and audio test helpers, and trace data from release builds. Check for leftover test symbols in binaries that retain a symbol table.

## v2.77 (2026-12-20)

This release includes 30 DOS compatibility fixes covering cockpit controls, targeting, HUD guidance, menus and simulation timing.

- Restore the DOS Flightstick Pro and SideWinder button assignments. Firing no longer cycles weapons on the Flightstick, and cycling weapons no longer selects a target on the SideWinder. The Flightstick menu buttons now confirm and cancel separately.
- Match the final throttle steps from the DOS Flightstick and SideWinder drivers. Read numeric axis and button entries in the original driver order.
- Restore five custom DOS INPUT.MAP bindings for previous waypoint, reset waypoint, current weapon group fire, autopilot and self-destruct. Existing custom self-destruct bindings now take effect.
- Track each mission menu button separately. Holding one confirm or cancel button no longer blocks another binding for the same action.
- Restore separate DOS unit and structure cycling in both control maps. Custom NEXT_OBJECTIVE keys follow the original target filters and request order.
- Show selected structures on the DOS compass and altitude tape. Compass guidance now uses the original fixed-point angles and target heights.
- Restore PUNCH_IN_AUTO_HDG for manual heading entry and process shutdown override after the heat update when the DOS HUD is active.
- Match DOS HUD notice and voice-caption lifetimes. Systems Status toggles auto-eject silently. Inspection text lasts through its final tick and clears when the viewer changes targets.
- Preserve DOS time compression when slow motion is also active or the shortcut is disabled. Shorten the compression-off notice and keep the combined LEMMY code exclusive to the 3D editions.
- Let each control map work when the other is empty. In DOS menus, give typed keys priority over mapped buttons, recentre the menu axes on keyboard input and resume cockpit button polling on exit.
- Keep modified shortcuts separate from menu selections and prevent a shared menu button from opening Abort Mission on the same press.
- Accept compact INPUT.MAP signs, control names on their own line, a final binding at end of file and eight button conditions after an axis. Stop at a malformed chord so a missing modifier cannot activate a partial binding.

## v2.76 (2026-12-20)

- Connect or reconnect a joystick during a mission when joystick controls are configured. Connecting a second stick keeps the active one in control. Unplugging the active stick clears its axis filters and selects the next available stick.

## v2.75 (2026-12-18)

- Fix KHORG’s DOS Satellite View report. Radar damage temporarily hides the cockpit instruments and stretches a low-resolution map across the whole screen, making the lines blocky. [VOGONS report](https://www.vogons.org/viewtopic.php?p=1463181#p1463181)
- Restore DOS control timing for torso twist, pitch, leg steering, throttle, cockpit zoom and free-look, and the external camera. Brief inputs register between world updates, and mouse and joystick bindings use the original response and reset rules.
- Apply DOS targeting, waypoint, radar, autopilot and MASC requests in the original update order. MASC uses the shared DOS random table, and zoom and reset act on the active radar display.
- Apply weapon cycling, next group and ammo jettison after the current firing update. Fix F9 and F10 selection after switching between missiles and lasers.
- Match DOS collisions against terrain, structures and other ’Mechs, including impact direction, damage thresholds and rebounds. A ’Mech falling under the Bronze Anvil DropShip no longer snaps up onto its deck.
- Restore the Cold Crescent Teraformer blast’s original range, final damage update and rounding. Apply explosion damage to scenery and wreckage independently of the ’Mech splash damage setting.
- Match the original AI sighting ranges, waypoint arrival radii and 300 m recon formation threshold. Keep the external camera above the terrain and structures beneath it.
- Fix DOS clipping and draw order in Satellite View, the target display and the cockpit camera panes. Restore the VGA pane proportions and use the active palette and original shapes in Image Enhancement.
- Use the current camera angle when positional sound buffers are filled. Refill the Sound Blaster buffers on the original 200 Hz cadence, and let queued audio finish during Pause without replaying old effects on resume.
- Ship the Windows x64 and x86 Legacy packages with development diagnostics disabled. The binary audit also checks for the new positional-audio trace.

## v2.74 (2026-12-18)

- Restore DOS MechLab weapon-list selection and double-click behavior. Deleting a user variant now asks for confirmation, moves the selection correctly, and makes its number available again.
- Match DOS XL engine critical placement, heat-sink rounding when reopening a design, and the way the editor counts unassigned critical slots. Verify actuator, MASC, and ammunition placement and deploy a custom variant in Sable Flame.
- A weapon fitted without ammunition now starts and recycles its firing cycle as in DOS. The initial press is silent, and the HUD shows a green zero without the selection frame.
- Select the first eligible weapon in cockpit display order when entering a fire group. Numbered group keys and the chain/group toggle now respect reactor state. A simultaneous toggle and trigger press uses the new mode.
- Restore the shared DOS trigger latch. Current-group fire takes priority, followed by numbered groups and then single fire. Releasing every fire control advances the weapon selection and allows another press.
- Match the DOS ammo jettison sound cues, HUD acknowledgement, and selected weapon state.
- Ship stripped Windows x64 and x86 Legacy builds with development diagnostics disabled. The release workflow checks the packaged executables and SDL libraries for debug metadata and COFF symbols.

## v2.73 (2026-12-17)

- Restore thin edges and one-pixel spans in the DOS renderer, including horizontal joins, narrow faces and overlapping flat polygons. OpenGL and software Vulkan matched the original DOS game pixel for pixel in 85 cockpit views across all three original resolutions.
- Restore DOS MechLab armor allocation. The front and rear torso arrows transfer points between faces when the allowance is used up. The separate Add button buys half a ton, and reopening a saved variant recalculates its allowance and displayed armor weight from the fitted points.
- Select armor locations by clicking the MechLab diagram, as in DOS. Clicking a row in the armor list leaves the current location selected.
- Ship stripped Windows x64 and x86 Legacy builds with development diagnostics disabled. Verify the packaged executables and bundled SDL libraries for debug metadata and COFF symbol tables.

## v2.72 (2026-12-17)

- Start DOS mission radio clips on the next simulation audio update. A clip waiting to start reserves the radio channel, so queued mission and cockpit announcements stay in order.
- Reproduce the DOS Sound Blaster digital mixer. Sound effects and speech are mixed in 512-sample blocks at 11,025 Hz, with the original signed sample rounding and output clipping. Restore the fixed-point pitch steps used by scenery sound loops.
- Preserve the original scenery detail transitions at the fixed DOS resolutions of 320 × 200, 640 × 480, and 1024 × 768. Native resolution still uses the extended high-detail distances.
- Ship stripped Windows x64 and x86 Legacy builds with development diagnostics disabled. Release checks inspect both the executables and the bundled SDL libraries for debug metadata and COFF symbol tables.

## v2.71 (2026-12-17)

- Match the original DOS timing for two-part cockpit announcements. When the first clip ends, the radio channel stays reserved until the next simulation update starts the second clip. Queued speech waits for both parts to finish.
- Ship stripped Windows x64 and x86 Legacy builds with development diagnostics disabled. Release checks inspect the executables and bundled SDL libraries for debug metadata and COFF symbol tables.

## v2.70 (2026-12-17)

- Fix the HUD reticle jitter introduced in v2.69. In DOS missions, the reticle now follows the same interpolated hull and torso angles as the cockpit camera. Collision and weapon aim still use the simulation pose.
- Match the original DOS radar damage effect in Satellite View. Damaged maps flicker between roughly half and 15% of the screen size, with working and damaged intervals under three seconds. Leaving and reopening Satellite View preserves the damage cycle.
- Sharpen high-detail Native Satellite View on larger displays. The ranked map raster now scales up to DOS XGA density for buildings, covered hulls, and projectiles while retaining the original overhead model selection. The Pyre Light chemical plant keeps its simpler model at 500 m.
- Ship stripped Windows x64 and x86 Legacy packages with development diagnostics disabled. Audit the packaged executables and SDL libraries for debug metadata and COFF symbols.

## v2.69 (2026-12-16)

- Smooth cockpit rotation during hull turns, torso twists, and torso pitch in DOS missions. The camera and cockpit shell draw intermediate poses between simulation updates. Collision and weapon aim still use the simulation pose.
- Draw full moving ’Mech and vehicle outlines in high-detail Native Satellite View at smaller window sizes, including 640 × 480. Their positions update between simulation ticks while the terrain keeps its cached DOS raster.
- Run DOS missions at real-time speed by default. Saved speed settings are honored. Existing configurations with `speed=0.85` can use `speed=1.00` to match the DOS clock. Stock Warhawk torso angles and motor-sound requests were checked against the original DOS game at two update rates.
- Check the Satellite View damage effect through actual Jenner left-torso damage and verify Iron Piston’s wall dithering against DOS on OpenGL and Vulkan.
- Ship stripped Windows x64 and x86 Legacy builds with development diagnostics disabled. Release checks inspect the packaged executables and SDL libraries for debug metadata and COFF symbols.

## v2.68 (2026-12-15)

- Add first-run disc import on Windows, Linux and modern macOS. Choose a BIN/CUE or ISO of the original DOS CD. Setup copies the game data into a per-user folder, creates writable settings, and remembers the import for later launches.
- When a BIN/CUE has CD audio, setup can rip the tracks to numbered stereo WAV files, play them from the disc image, or skip CD music.
- Draw exposed ’Mech and vehicle outlines at display resolution in native high-detail Satellite View. Interpolate their positions between simulation updates while keeping the DOS terrain raster cached.
- Restore the intermittent shrinking map when the radar takes instrument damage in DOS Satellite View.

## v2.67 (2026-12-14)

- The Windows x64 and 32-bit Legacy releases use miniaudio for file decoding only. This removes its unused WASAPI and WinMM device backends and their diagnostic messages from `mw2.exe`. SDL still handles CD music playback.
- The Windows release audit now rejects `mw2.exe` if those device diagnostics are present. Both packages still check for debug metadata and COFF symbols, and the 32-bit package checks its imports for Windows XP compatibility.

## v2.66 (2026-12-13)

- Compile the remaining MT-32 debug traces out of release builds. Windows release builds limit SDL diagnostic output to warnings and errors.
- Verify the Windows SDL downloads against the upstream SHA-256 digests before building. Check the packaged executables for development diagnostics and check all Windows binaries for debug metadata and symbol tables.

## v2.65 (2026-12-12)

- On modern builds, High Display Detail keeps DOS scenery at its most detailed level until at least 1 km. This moves Blade Splint's close-range transitions farther out and preserves later transitions, including Garstedt's mountain detail. Low Display Detail retains the original behavior. The change affects flight rendering and preserves the authored sight limit, collision meshes, and Satellite View.
- Adding armor in the MechLab buys the next half-ton when available points run out. Armor and total weight update immediately. Saved variants retain the weight required for their fitted armor.
- Non-DOS renderers show MASC ON or MASC OFF beside the speed instruments on ’Mechs equipped with MASC.
- Includes the DOS keyboard steering, collision, cockpit announcement, and audio fixes from v2.64 and the Satellite View fixes from the preceding releases.
- Build with development diagnostics disabled. Check the Windows executables and bundled SDL libraries for debug metadata and COFF symbols.

## v2.64 (2026-12-12)

- Match DOS keyboard steering when simulation updates arrive at uneven intervals. The turn ramp uses the preceding update's duration, restoring the recorded player route and combat rolls in Golden Spade, Aquiline Fire, Sable Flame, and Umber Wall.
- Use the DOS integer edge test for terrain and projectile collision. A ray that falls just outside a polygon no longer counts as a hit because of floating-point rounding.
- Keep both parts of DOS cockpit announcements on one speech channel. Skip unreadable mission and cockpit clips and advance to the next playable line on the same update.
- Restore DOS Voice slider gain and the separate speech enable flag. Enabled clips still occupy the radio channel when their output is silent. Combat Variables and the in-game Audio menu save the flag when Voice changes and preserve it when editing other settings.
- Restore DOS sound-effect levels. Apply the Effects slider before capping loud cues, use the original rounding for scenery loops, and play clip edges without an added fade. The half-volume Cadet Training collision cues now match DOS.
- Verify all five Bone Machine cases and six reconnaissance outcomes across Golden Spade, Blade Splint, and Silver Staff. The Blade Splint failure debrief matches all 2,516 bytes from DOS.
- Build release packages with development diagnostics disabled. Validate the Windows executables and SDL libraries for debug directories, sections, and COFF symbol tables.

## v2.63 (2026-12-12)

- Keep the DOS Satellite View scenery model active for line-of-fire checks on the next simulation update. In Blade Splint, the aim ray now hits the same structure as in DOS and sets the arm convergence correctly.
- Clip unselected Satellite View waypoints as soon as their center leaves the drawable area. Selected waypoints still use the inset marker when off-screen.
- Skip mission and cockpit speech that cannot play and start the next playable line on the same update. Both sources share the DOS queue order.
- Compare 1,584 paired Satellite View frames across 44 scenarios at all three original resolutions. All sampled frames match DOS pixel for pixel. Three extended combat replays also match all 1,458 sampled player poses and 2,149 combat random draws.
- Disable development diagnostics in release builds and check both Windows packages for debug metadata and COFF symbol tables.

## v2.62 (2026-12-12)

- Stabilize the large lower windows on the Wolf and Jade Falcon Cadet Training buildings. The panes stay visible during turns beyond 180 m, and foreground gantries still cover the glass. The original 640 × 480 draw order matches the previous build pixel for pixel in the training replay.
- Restore the Cadet Training door animation and sound when selecting a lesson.
- Keep Velvet Hammer in the selected widescreen layout when rendering at native resolution.
- Smooth ’Mechs, DropShips and moving vehicles in live DOS Satellite View while keeping full hull detail in the native high-detail mode. Remove the dark terrain outlines caused by filtering in Pyre Light.
- Restore the DOS torso-twist motor sound timing in flight. The motor plays continuously through a reversal and the last sample finishes when twisting stops.
- Build release packages with development diagnostics disabled. Check both Windows packages for debug metadata and COFF symbol tables.

## v2.61 (2026-12-12)

- Match DOS reactor startup, shutdown and restart timing. Weapon dispatch now checks the reactor and trigger on the original update, and group fire follows cockpit panel order. Interrupted salvos, final ammunition, weapon recycling and heat dissipation now follow the DOS sequence.
- Restore DOS movement and collision timing through reversals, jump jets, actuator damage and power loss. Use the original fixed-point terrain normals for height checks. Brief wall rebounds finish normally, and stalled ’Mechs can still back out of Falcon Trial corners.
- Check the actual target for weapon range and line of fire when AI pilots flank or circle. In Armor Veil, both Falcon DropShips receive their scripted orders and hold position because their waypoints belong to different stars, as in DOS. Recheck Bone Machine turret and firebase behavior and Sable Flame LRM hits against the DropShip hull.
- Keep standing wrecks damageable and update their collision shapes as parts detach. Match the original launch heights, movement and draw order for debris, including heat cook-offs and the Golden Spade and White Trial impacts.
- Restore DOS Satellite View placement, clipping and depth order for scenery, active projectiles, impact effects and detached parts. Apply the original model orientations and child rounding, preserve low-detail startup timing, and use the original palette sampling for HUD text and damage outlines.
- Reuse shaded polygon edge calculations and upload the DOS map as one texture on supported OpenGL drivers. Local Adreno benchmarks improved in Maroon Flower and Aquiline Fire. Iron Piston still took longer in the paired test.
- Compare combat, terrain and variable-cadence replays against the original DOS executable across 44 scenarios. The sampled player poses and combat random draws agree. Satellite View matches 2,241 of 2,244 paired frames, with one differing pixel in each remaining frame.
- Build Windows packages with development diagnostics disabled and check the packaged executables and SDL libraries for debug metadata and COFF symbols.

## v2.60 (2026-12-11)

- Keep the Velvet Hammer trial arena’s dome in the DOS Satellite View draw order. Its dome edges now match the original at the tested map zoom levels.
- Use transformed scenery bounds for DOS Satellite View culling. Scorching Sand’s large mesa now enters the depth sort at the same distance as in DOS, restoring the surrounding terrain’s draw order.
- Draw DOS Satellite View point lights and line primitives with their original palette colors. This restores vehicle lights in the tested openings of Bronze Anvil, Teal, and Umber Wall.
- Verify 147 paired DOS Satellite View captures at 640 × 480. Of those, 146 match pixel for pixel. The remaining Hazen Arena capture differs by two pixels at deployment points.

## v2.59 (2026-12-11)

- Match DOS Satellite View placement for rotated scenery and preserve edge-on faces in the depth sort. The Scorching Sand mesa edge and Velvet Hammer spike render at their original positions.
- Use the original lower altitude bound and background depth priority on the map. Below-sea-level terrain and ’Mech hulls keep their place in the draw order, and the Falcon arena’s hex floor stays behind overlapping scenery.
- Include unnamed structures and vehicle path points in the DOS map’s draw order. The tested Bone Machine, Velvet Hammer, Silent Thunder, and Temper Edge openings now match DOS at each of the three checked map settings.
- Restore DOS startup timing for weapon labels and the map’s Range and Bearing readouts. An open map keeps its readouts through shutdown, and reopening the map while powered down hides them.

## v2.58 (2026-12-10)

- Match DOS Satellite View terrain depth clipping. Low ground in Armor Veil and nearby mountains in Silent Thunder now appear and disappear at the original camera boundaries.
- Restore the DOS map's field-of-view lines and fixed-point north projection. Waypoint and target markers use the same projection and smooth scrolling as the terrain, and waypoints stay visible when the instruments are hidden.
- Correct depth ties and outline fills on the overhead map. Small roof edges and overlapping scenery in Cadet Training and Armor Veil draw in the original order.
- Expand Satellite View regression coverage for zooming, instrument visibility, clipped terrain, and widescreen markers. All 36 paired Cadet Training captures match DOS pixel for pixel at 640 × 480.

## v2.57 (2026-12-10)

- Smooth DOS Satellite View scrolling between simulation updates. Terrain, buildings and ’Mechs now follow the same camera at high refresh rates, including on Iron Piston and Velvet Hammer.
- Draw DOS Satellite View terrain, hull outlines, fire and smoke in their original depth order. Roofs can cover ’Mech outlines and effects, and the overhead map uses the original fire and smoke sprites.
- Restore DOS cockpit and scenery rendering details, including sky and ground switches, fixed-point texture and dither sampling, live model palette changes, and the map-to-cockpit transition.
- Stabilize the large windows on the Cadet Training complex's outer buildings. The windows remain visible in front of the facades during turns in both factions' lessons.
- Match DOS mission evaluation for hidden protection objectives, partial convoy losses, early kills in Cadet Training and objectives completed on the deadline. Queue the mission result when the player star resolves.
- Match DOS radio capacity, duplicate handling, priority, muted captions and end-of-mission cleanup. Queue the enemy power-up announcement behind active speech, and restore DOS timing for positional and ’Mech motor sounds.
- Make configurable combat and nav targeting use the same selection rules as the stock DOS bindings, including the nearest-enemy range limit.
- Add the macOS Game Mode keys to the game bundle.
- Disable development diagnostics in release builds. Check both Windows ZIPs' executables and SDL libraries for debug metadata and symbol tables.
- Use SDL's OpenGL declarations on Windows so the legacy build can load optional framebuffer and shader support when its driver provides it.

## v2.56 (2026-12-10)

- Superseded by v2.57 after the legacy Windows package failed to compile.

## v2.55 (2026-12-08)

- Add the Modern renderer for Vulkan, Direct3D 12 and Metal. It combines the original ATi textures with higher-resolution Matrox copies where available, PowerVR mission fog and Enhanced lighting. Perspective-correct texture mapping, trilinear filtering with up to 8× anisotropy and up to twice the original scenery draw distance improve visibility and reduce texture shimmer.
- With anti-aliasing enabled in Modern, supersample the main scene at display resolutions up to 4096 × 2160 when GPU memory allows. Multisample the HUD and camera insets at display resolution, and smooth the edges of the original cockpit lettering, including weapon names.
- In the 3D simulation, steer locked missiles toward a live DropShip hull section on final approach. In Burning Chrome, a stock Timber Wolf's full LRM volley hit the hull at 900 m in replays at 30 and 120 FPS. Missiles retain their authored flight time and collide with intervening terrain.
- Improve 3D ’Mech recovery when repeated slope contact or a tight avoidance loop prevents progress. A pinned Mad Dog resumed its attack and moved more than 30 m in the recovery replay. The exact three-enemy stall reported in Burning Chrome remains unconfirmed.
- Build all release packages with development diagnostics disabled. Check both Windows packages for debug directories, debug sections and COFF symbol tables.

## v2.54 (2026-12-08)

- Check the full final flight update before expiring projectiles in the 3D simulation, as the original engine did. Locked LRMs can now register hits on Sable Flame’s Falcon DropShip when they reach its hull on that update. The weapon’s authored lifetime and lock range still apply.

## v2.53 (2026-12-08)

- Restore Golden Spade's darker PowerVR opening. The renderer honors the mission's zero ambient light and skips its unused ground plane.
- Compute PowerVR fog and background colors from the original texture averages. Golden Spade's fog RGB and density now match the values the original Win95 simulator sends to SGL.

## v2.52 (2026-12-08)

- Use the original model colors for cockpit struts and other shaded surfaces in 3Dfx, ATi Rage, S3 ViRGE, Matrox Mystique, and Enhanced. The Stormcrow's struts are blue-gray again.
- Restore the default wireframe targeting display in 3Dfx, ATi Rage, S3 ViRGE, and Matrox Mystique with their original textures. F4 still switches to the textured target view.
- Use the original mission light and per-vertex shading in 3Dfx, ATi Rage, S3 ViRGE, and Matrox Mystique. Terrain slopes and vehicle undersides stay in shadow when they face away from the light.
- Correct PowerVR's surface lighting and sky haze. The haze plane now reflects ambient light and uses the original hardware's opacity steps. Fog retains each mission's own density.

## v2.51 (2026-12-08)

- Restore PowerVR's square cockpit camera panes, target camera framing, and target name and range placement. Locked installations use the solid target display in PowerVR mode.
- Use each mission's original PowerVR light direction for the cockpit and scene, with a separate light for the targeting display.
- Restore the PowerVR cockpit struts' original RGB materials from the model files.
- Use the original PowerVR sky plane and ground texture scale instead of the shared 3Dfx environment geometry.

## v2.50 (2026-12-08)

- Match DOS power-up controls. Light Amplification is available during startup, and Image Enhancement becomes available once the ’Mech is online.
- Anchor the Satellite View range and bearing readouts to the left in the widescreen HUD layout.
- Place Satellite View off-screen target markers two pixels inside the visible map edges.
- Disable the port's development camera and fog shortcuts in release builds, including access through the `hangaround` cheat. Exclude test-only loading, intro, and voice text overrides from release binaries.

## v2.49 (2026-12-07)

- Draw the detached DOS sky in its original painter order on GPU renderers, restoring thin scanlines and overlaps in Tan and Marooned.
- Render DOS flat-shaded faces that collapse to thin screen spans on GPU, restoring scenery details in Bronze Anvil, Scorching Sand, and Cadet Training.
- Match the original centimetre-precision reach check for mission objectives that use navpoints, units, or structures.
- Use the original DOS distance for manually selected navpoints so they advance at the same boundary as autopilot.
- Match DOS inspection range against the selected target's actual position and reject a mech destroyed immediately before inspection.
- Reduce CPU time spent shading DOS Satellite View terrain by advancing the dither ramp once per pixel pair.
- Use the DOS face order for the Firemoth’s lower cockpit struts, restoring the original shading where they meet the crossbar.
- Smooth DOS Satellite View scrolling between simulation updates on high-refresh displays.
- Query DOS terrain height after applying AI units’ vertical motion, including their first fall during mission loading. Bronze Anvil’s V-Form starmates now settle on the original opening update.
- Update starmate formation from the player's previous DOS simulation pose. Starmates begin moving on the original tick, preserving the timing of their footsteps and nearby combat decisions.
- Enable collision checks for AI ’Mechs as soon as they finish powering up. In Colb, the enemy's opening position, PPC impact and splash damage now match DOS.
- Reject inspection of a destroyed structure even while it is still selected. Destroying the Hip Actuators before inspection leaves the fifth Cadet Training objective unresolved.
- Play queued DOS mission speech as soon as the preceding clip finishes and preserve it through mission end. With voice enabled, Proving Grounds opens without the extra completion banners. With voice muted or audio unavailable, its mission end clears pending text-only captions in the original order.

## v2.48 (2026-12-07)

- Skip offscreen outlines and redundant cockpit scenery work in DOS Satellite View. This reduces the rendering load on Iron Piston.
- Preserve fractional dither shading at the clipped edges of Iron Piston's boundary walls as the camera pans.
- Start Bronze Anvil's Falcon DropShip at its scripted heading and keep V-Form starmates beneath the parked ship on the ground.
- Draw the Cadet Training complex windows in front of the walls and suppress generic nav objective banners during training. Instructor speech still plays.
- Keep the Firemoth cockpit crossbar behind its forward uprights as the cockpit bobs.
- Restore the DOS sound-effects level at the mixer, including the ’Mech power-up sound.

Special thanks to KHORG on the Vogons forums for their extensive play-testing.

## v2.47 (2026-12-06)

- Reuse the DOS Satellite View terrain between simulation updates, skip offscreen faces before sorting, and skip the 3D actor upload when no viewport uses it.
- Keep the DOS dither pattern on Iron Piston's boundary wall aligned to the framebuffer as the player looks around.
- Draw the Mech Lab grid in front of the Mission Briefing clip's surround in both Ready Rooms, so the overlapping corner continues to animate.
- Verified the Iron Piston opening against DOS and passed 11 targeted Satellite View and Ready Room regression sequences on OmarDell.

## v2.46 (2026-12-05)

- **Armor Veil.** Match DOS when UserStar objective 12 succeeds. Both friendly DropShips power up and activate their scripted GOTO orders, then hold their starting positions.

## v2.45 (2026-12-05)

- Add project metadata for recomp.board with the port's release status, platforms, and game data requirements.
- Use the original signed heading when a fleeing ’Mech chooses which way to turn. In Silver Staff this prevents an early collision and restores the nearby attacker's firing check.
- Give DOS wreck pieces their original animation normalization periods, including reused scenery nodes and models with more than two pieces. This restores the Warhammer's later pulse convergence and the timing of the industrial wreck's rebounds in Silver Staff.
- Switch destroyed DOS ’Mechs to the wreck model detail level before detaching the remaining pieces. The Silver Staff Mad Dog's detached leg now uses the original collision bounds and rebounds on the recorded frame.
- Apply signed DOS fog distances and truncate the signed lighting calculation as DOS does. GREYSCN1 now brightens distant surfaces with the original shade levels.
- Preserve the DOS face depth when OpenGL clips Gouraud polygons near the camera. Marooned's cockpit struts now draw in front of the clipped faces behind them.
- Draw the original DOS sky object's tree beyond the normal view distance. This restores distant scenery in Tan, Marooned and Blonde, and selects Gold's sky object without drawing its distant sidewalk over the horizon.
- Apply live DOS palette changes to scenery outlines, including the Falcon Trial floor grid when Light Amplification is enabled.
- Place cockpit geometry with the original DOS fixed-point transforms. This restores the correct strut edges and alternating shades in Tan and corrects cockpit pixels in Kim and Bronze Anvil.
- Draw the DOS Falcon Trial floor grid at its authored height with the original pixel lines and draw priority, so the arena covers the lines where it should.
- Clip oversized projected DOS faces before shading their pixel spans. This restores the Falcon Trial roof colours on OpenGL and Vulkan.
- Use the authored affiliation for DOS scenery and vehicles that have a structure record. The Falcon gunships in Bronze Anvil now wear their original camouflage colours.
- Calculate DOS cockpit lighting from the original model normals and their fixed-point rotation. This restores the cockpit shades in Falcon Cadet Training, Jills and Taupe.
- Match DOS rounding when clipping texture coordinates at the viewport edge. Transparent texture details at the top of Aqua and Pink now sample the original pixels.
- Draw DOS perspective textures with the original scanline edge timing. Vulkan now uses those spans for scenery outside the Object and Terrain texture controls, restoring texture details in Aqua, Cyan and Wolf Cadet Training.
- Draw DOS scrub billboards with their original pixel bounds, texture samples and foreground ordering on the GPU renderer. Plum Wine's opening viewport matches the DOS captures at 320 × 200 and 640 × 480.
- Preserve the original DOS wall geometry and clip its shaded spans at the viewport. This restores wall edges and colours in Scorching Sand and the other Wolf Trials.
- Use the original DOS world draw order and scrub bitmap spans on OpenGL. Running lights, overlapping terrain and sprites now take their original places in the sort.
- Select the original DOS detail level for decorative scenery and keep vehicle attachments at their authored depths in the DOS draw list. This restores the terrain overlaps and texture detail in Bronze Anvil.
- Restore the DOS objective and mission result text when speech is unavailable. Muted radio messages appear in their original order, and the exit prompt preserves the first objective message.
- Apply DOS shade levels after near-plane clipping so the terrain keeps the original palette bands in Pyre Light.
- Move the DOS scene light with the object assigned by the mission. This restores the changing cockpit shades in Teal.
- Use the original world draw flags for the separate cockpit and sky passes. This restores the overlapping struts in Aqua, Blonde and Fuchsia and the dome shading in Marooned.
- Keep the player's DOS radar marker visible when a contact overlaps it.
- Use the original DOS keypad glance timing when turning and returning to center. Draw intermediate angles between simulation updates on high-refresh displays.
- Clip oversized DOS textured polygons before computing perspective coordinates. The Falcon Trial floor stays visible and samples the original texture when the cockpit pans.
- Wait for the DOS startup sequence before recording scripted waypoint visits. Cold Crescent shows the starting waypoint as unvisited while the ’Mech powers up.
- Use the original DOS angles and vertex rounding for moving scenery. The departing DropShip in Temper Edge banks at its original angles and preserves the edge of its hull.
- **Replay verification.** On OmarDell, all 34 driven replays match 27,035 route samples and 43,603 original random draws. The 59-mission objective sweep completed under AddressSanitizer and UndefinedBehaviorSanitizer. Four moving cockpit captures match pixel for pixel on OpenGL. The 49 SVGA opening captures include 45 exact OpenGL frames and 25 exact Vulkan frames.
- **Windows packages.** Both Windows editions build with development switches disabled. Packaging checks the executables and SDL libraries for debug directories, debug sections and COFF symbol tables.

## v2.44 (2026-12-04)

- **Bone Machine.** Keep fixed turrets on their gun servos and aim at the original vehicle bounds. The Summoner uses the DOS sphere-contact calculation when it crosses the road by the firebase, so a false collision no longer interrupts its flanking manoeuvre.
- **Umber Wall orders.** Keep the assigned scenario target when a ’Mech flees, preserve follower eligibility for scripted objectives, and finish the gunship's firing check before it changes course after losing its weapons. The Star 2 regression exercises retaliation with live player fire.
- **DOS impacts and wrecks.** Use the rebound contact for collision damage and detach NPC limbs from the last placed hull. Place the Hovertrain's wreck pieces from their shared parent transform and create destruction fragments before the projectile impact effect. Unit-class bodies are handled by unit collision, so scenery sphere checks cannot displace them a second time.
- **Taupe repair vehicle.** Detach the windshield before the rest of the centre torso so each piece gets its original launch velocity and bounce timing. The full replay and both saved reports match DOS.
- **Silver Staff.** Clear the Warhammer's formation waypoint when its star assigns it a sighted target. It now turns toward the original attack waypoint, restoring the Rifleman's firing decision on the recorded update. An extended replay with player invulnerability enabled still differs at a later firing check.
- **DOS world rendering.** Restore the position of running lights in the draw order and the coverage of thin Gouraud faces. Include world faces that touch the top row and retain the invisible parent of Marooned's path-driven police car in the sort.
- **Replay verification.** All 49 stationary captures match the original at both 320 × 200 and 640 × 480. All 34 driven replays match 27,035 sampled positions and headings. Bone Machine and Umber Wall match their longer captures in both resolutions. Rust Heart matches through the mission result, including both saved reports.
- **Windows packages.** Both Windows editions build with development switches disabled. The release workflow checks the packaged executables and SDL libraries for debug directories, debug sections and COFF symbol tables.

## v2.43 (2026-12-04)

- **DOS model detail at mission start.** Select the initial model representations before the first simulation updates. Use the original VGA, SVGA and XGA detail scales, and keep the initial selections until the posed camera is available. Select scenery detail independently of collision shape so buildings use the original visual models. This restores details and face ordering in Scorching Sand and Plum Wine.
- **DOS world draw order.** Preserve scenery insertion order when models move between render layers. Vulkan now sorts flat, Gouraud and textured world faces together at the original raster sizes, including moving objects, scrub and cockpit arms where they take part in the world sort. Use the original facing rule for collinear faces. Keep invisible actor root points in the sort using their live positions, which restores terrain shading along a seam in Jills of Duty.
- **DOS texture rendering.** Clip perspective textures in the original viewport edge order and support larger polygons. Follow the original affine mapper's horizontal edges, and use the authored palette ramps when Object Textures or Terrain Textures are switched off. This restores the Falcon Trial terrain and roof at XGA and corrects gunship hull pixels in Bronze Anvil.
- **Bronze Anvil gunships.** Use authored vehicle geometry in the DOS renderer so rotor transparency and texture samples line up with the original. The depth-buffered 3D looks retain their decal offsets and road clearance.
- **DOS object visibility on Vulkan.** Cull objects outside the original horizontal and vertical view planes before sorting and drawing. This corrects a distant target's effect on overlapping faces in Jade Falcon cadet lesson five.
- **Replay verification.** Added checks for the Falcon Trial roof, Bronze Anvil gunships, Jills of Duty terrain and Jade Falcon cadet draw order. The 49-mission opening comparison and the moving-camera captures are recorded in the DOS audit. The Bone Machine replays continue to pass.
- **Windows packages.** Build both Windows editions with development switches disabled. Verify that the packaged executables and SDL libraries have no debug directories, debug sections or COFF symbol tables.

## v2.42 (2026-12-04)

- **Ready Rooms.** Play the opening Mech Lab animation once in both Wolf and Jade Falcon Ready Rooms, then switch to the looping clip.
- **3D cockpit view.** Advance landing jolts using elapsed time at high refresh rates so the cockpit returns to its original aim after a fall. Centre-view works again after landing.
- **Cockpit damage.** Hide a detached arm from the cockpit model as soon as it breaks off. The separate arm still flies away and remains visible outside the cockpit.
- **Falcon Trials.** Show the lowest floor's hexagonal outlines in red in Image Enhancement on OpenGL and Vulkan. The normal view retains the blue outlines.
- **Mech Lab variants.** Customize a stock or existing user variant to create a copy in the next free User Variant slot. Detect existing variants in long install paths and protect them from being overwritten.
- **Mech Lab weapon selection.** After deleting a weapon, select the weapon at the top of the remaining list. Clear the selection when no weapons remain.
- **Windows packages.** Build with development switches disabled and check the packaged executables and SDL libraries for debug directories, debug sections and COFF symbol tables.

## v2.41 (2026-12-03)

- **DOS world rendering.** Draw flat world faces using the original inclusive pixel spans at 320 × 200, 640 × 480 and 1024 × 768 on OpenGL and Vulkan. Use the original object insertion and depth-sort order to resolve overlapping flat faces at equal depth. Skip faces that project to zero height.
- **Thin surfaces on Vulkan.** Keep thin diagonal Gouraud faces visible where DOS paints their scanlines, including the DropShip hull in Plum Wine.
- **DOS damage lighting.** Apply the Vulkan damage shade after lighting and fog select the palette level. Use the same shade calculation for flat, Gouraud and textured faces, including when a fully lit texture darkens from damage.
- **Windows packages.** Build with development switches disabled and check the packaged executables and SDL libraries for debug directories, debug sections and COFF symbol tables.

## v2.40 (2026-12-03)

- **Cadet Training speech.** Find the original CD beside the selected `install/` folder, so instructor voices in `cd/keating/` play even when the port remembers the install directory instead of the parent game folder. An explicitly configured disc or ISO still takes precedence.
- **Windows packages.** Build with development switches disabled and check the packaged executables and SDL libraries for debug directories, debug sections and COFF symbol tables.

## v2.39 (2026-12-03)

- **Bone Machine.** Restore the northwest turret's spawn heading, joint placement and gun collision detail. The Wolf Summoner now hits the right gun on the original VGA update. Use the DOS integer sphere test for player movement and recover the original rebound when the first retry rounds down to no movement. The driven firebase route matches all 819 sampled positions.
- **Cockpit aim and collision.** Run the reticle ray before NPC movement, initialize the cockpit collision model at the spawn point and preserve the initial 500 m convergence. This restores the pulse hits in Aquiline Fire and the timing of a ground contact in Iron Piston. Detached limbs keep the pose from the original animation and movement update, including the Firemoth arm on the first Falcon Trial.
- **Cadet Training.** In both factions' second lesson, the instructor completes its patrol and coasts to a halt at Navpoint Gamma. In lesson five, turrets can cycle back to an installed gun and cancel a round if the selected gun has no projectile mount.
- **DOS world rendering.** Use the original zoom and resolution in perspective texture mapping. Order world faces by their authored farthest, mean or nearest depth. Select Hovertrain carriage detail at the posed camera distance and render road surfaces at their authored heights. Restore the cockpit and outside objects during the exit fade when an inset camera has been running.
- **DOS rasterization.** Match the original lighting for flat faces on OpenGL and Vulkan. OpenGL draws Gouraud spans that cross the viewport even when the projected face is much larger than the display. Vulkan preserves all six clipped corners of textured polygons. OpenGL preserves the original dimensions and repeat period for textures such as the flame cards on Blade Splint, including on OpenGL 1.2.
- **Replay verification.** All 49 stationary mission captures match the original random draws at 320 × 200 and 640 × 480 through the last complete captured update. The 34 driven replays match all 27,035 sampled positions and headings and 43,603 random draws. The audit records the native MAR2 crash and the test-only cleanup probe used to recover both matching result files.
- **Windows packages.** Both release builds have development switches disabled. The release workflow checks each shipped executable and SDL DLL for debug directories, debug sections and COFF symbol tables.

## v2.38 (2026-12-03)

- **Bone Machine.** Restore autonomous Falcon turret targeting during the DEFEND order and the original behavior of their limited-traverse mounts. Use DOS fixed-point obstacle bearings so the Wolf Summoner turns the correct way around the firebase. Resolve the reserves' alert ranges as DOS does so the Wolf Nova star follows its navigation order during startup.
- **Umber Wall AI.** Restore Star 2's original retaliation priority while it attacks the hovertrain. The first ’Mech struck can switch to the player and the other continues its mission. Restore group target sharing and preserve the assigned order when a ’Mech resumes an interrupted patrol.
- **MASC and cockpit instruments.** Restore MASC malfunctions during sustained use. The DOS random table alone never produces the required result, so the port continues the original generator for the malfunction check while preserving the shared draw. The altimeter continues scrolling past 180 and shows `>200` above 200 metres. Large flame and smoke effects appear red in Image Enhancement.
- **DOS movement and autopilot.** Restore zero-bearing steering with an empty selector, throttle handoff when disengaging during obstacle avoidance, waypoint advancement inside the arrival radius, and the original turn and rebound calculations. The Sable Flame and Wolf Trial replays cover patrol resumption, collisions and autopilot disengagement.
- **DOS combat, wrecks and audio.** Match muzzle and sight placement during the animation update, keep flare and impact sounds tied to the simulation position, and restore the collision bounds of exposed wrecks. Detached parts inherit the active animation and take kicks at the original point in each movement or rebound. Shattered wrecks leave the area-damage scan.
- **DOS terrain and rendering.** Apply the original face normals and integer light calculations to textured surfaces in OpenGL and Vulkan. Use the selected scenery detail for convergence and the full collision model for the displayed target until the camera requests a different detail level. Restore placement and collision details in Scorching Sand, Silent Thunder, Silver Staff and Arkham Bridge.
- **Replay verification.** The stationary random-draw sweep matches all 49 captured scenarios at 640 × 480 and 48 of 49 at 320 × 200. The remaining VGA difference is a projectile impact near the end of Bone Machine. Its driven replay matches all 2,621 draws. The audit documents routes and firing decisions at the recorded frame cadences.
- **Windows packages.** Both Windows release jobs disable development switches and check the packaged executables and SDL libraries for debug directories, debug sections and COFF symbol tables.

## v2.37 (2026-12-02)

- **DOS ejection.** Match the original climb, spin and mission-failure timing. A moving ’Mech coasts while the camera follows its eye. An airborne ’Mech cuts thrust, falls and plays its landing sound. Ejecting from external orbit preserves the previous camera heading until the ejection view takes over.
- **DOS cockpit and external controls.** Restore the original keyboard throttle, zoom, torso and orbit steps, including the full torso tilt range. Match the cockpit jolts and positional sounds when a shot lands, the ’Mech touches down, or it contacts a wall or another unit. Extra display frames do not advance the DOS camera or movement updates.
- **DOS terrain and scenery detail.** Use the authored detail thresholds at 320 × 200, 640 × 480 and 1024 × 768. Terrain can change its rendered detail while keeping the full collision mesh. The mission's DOS detail scale continues to apply when switching renderers during play.
- **DOS rendering.** Restore the original fixed-point texture steps for perspective blocks and affine spans, the cockpit near-plane clipping and lighting, the sky band and haze dither, and the radar ring's shape and startup timing. Correct far-distance polygon rejection at the skyline. Paired Pyre Light and Umber Wall captures show closer agreement on both OpenGL and Vulkan.
- **Sable Flame and Cold Crescent.** Restore the second DropShip's turret placement, PPC and laser convergence, and hit locations. Load each mission's authored effect pool so effects and positional sounds occur on the original updates. Cold Crescent retains its scripted nuclear effect. Bone Machine's Falcon turrets and reserve units still follow their scripted orders.
- **Legacy Windows build.** Resolve the OpenGL renderer's compile error caused by the Windows headers' `near` and `far` macros.
- **Release verification.** All 59 DOS mission objective sweeps completed with zero fallbacks, and all 77 simulation comparison tests passed. Both Windows packages build with development switches disabled and are checked for debug directories, debug sections and COFF symbol tables.

## v2.36 (2026-12-02)

- The legacy Windows build failed. The fixes from this tag ship in v2.37.

## v2.35 (2026-12-02)

- **In-flight renderer selection.** Open **Esc → Graphics → Renderer** to switch between DOS, Enhanced and Titanium during a mission. The flight keeps its current simulation and collisions, and the selected look is saved for the next launch. The menu offers additional looks when their game data is available.
- **Ultrawide cockpit.** Centre the cockpit and instruments in a 16:9 area at wider native resolutions. External cameras and Satellite View still use the full display width.
- **DOS loading screen.** Restore the original indexed fades, spinner placement and fade timing. The 320 × 200 mode now uses its own launch artwork. Sampled launch fade frames at 320 × 200 and 640 × 480 match DOS on OpenGL and Vulkan.
- **DOS mission exit.** Carry the VGA fade state from the launch screen into the cockpit exit fade. Determine the exit palette from the original indexed viewport colours, even when the player has multisampling enabled.
- **Windows packages.** Build both editions with development switches disabled. Check shipped executables and SDL DLLs for debug directories, debug sections and COFF symbol tables.

## v2.34 (2026-12-02)

- **DOS damage and death flashes.** Use the mission's VGA palette for the red flash and preserve the gray message bar. Calculate the return fade at the frame that reaches full red, as DOS does. The recorded Pyre Light death flash matches all 256 palette entries at every update under both constant and changing frame cadence.
- **DOS mission exit.** Finish the last simulation update before freezing the viewport, so scenery animations and lights reach their final frame. Fade the VGA colors used in that viewport over 90 retraces. Normal exits fade to black and ejections aborted by a hostile atmosphere fade to red. The Pyre Light ejection replay matches 364 original palette entry updates, including the radio text fade and steady gray message bar.
- **DOS OpenGL effects.** Preserve source texels when padding effects to power-of-two texture sizes. This keeps fire and other effects within the DOS palette, including at peak red during the Pyre Light death flash.
- **Windows packages.** Build both editions with development switches disabled and check every shipped EXE and SDL DLL for debug directories, debug sections, and COFF symbol tables.

## v2.33 (2026-12-02)

- **DOS mission startup.** Use the mission's VGA palette for the fade from black. The cockpit and terrain take their colors from the same palette, which advances on simulation updates independently of display refresh. All 26 startup palette updates in the recorded Umber Wall replay match DOS.
- **DOS day and night lighting.** Start time-of-day checks after the first two simulation updates and use the original signed palette steps. Light Amplification suspends the cycle. Turning it off immediately checks the current time of day and fades back to the appropriate palette. In paired Umber Wall replays, all 59 sampled dawn updates and all 26 Light Amplification updates match the original VGA palette.
- **DOS Satellite View terrain shading.** Honor the altitude ranges authored in the planet data, including reversed ranges. This restores the original overhead shading on the Cadet Training platforms and improves the paired captures for Colby, Puce, and Temper Edge.
- **Release packages.** Build both Windows editions with development switches disabled. Packaging checks the executables and bundled SDL DLLs for debug directories, debug sections, and COFF symbol tables. Maintainers can also start the package builds manually for an existing version tag.

## v2.32 (2026-12-02)

- **Mission debrief and Aftermath.** Restore the original introduction and closing text, separate objective time, type, description and status columns, and show DNF for unfinished objectives. Display direct and total ’Mech and vehicle kills, including zero counts. Preserve the full final objective caption in Pyre Light. Missions with an Aftermath story now open it on a separate scrollable page with Exit on the left.
- **DOS mission clock.** Start the countdown from the original mission timestamp so time limits expire at the correct second. The F12 objectives screen displays the final outcome and its finish time.
- **Temper Edge DropShip.** Eliminate the duplicate flight-height offset so the departing Wolf DropShip appears in the target display. Use each DOS unit’s object centre when showing range and selecting the nearest enemy. The DropShip’s displayed range matches DOS at all 17 sampled updates in the paired replay.
- **Satellite View geometry and collision.** Draw Hazen Arena’s floor and entrance apron when their mesh origins are offscreen. Keep the Cadet Training ramps and platforms visible and use the authored overhead detail levels for structures such as Bone Machine’s firebase. Apply the overhead camera’s collision detail in DOS mode, restoring the recorded Bronze Anvil tank hit to the player’s left leg.
- **Satellite View and cockpit interfaces.** F11 keeps the map, range and bearing visible while hiding the cockpit instruments. Radio messages persist when returning to the cockpit. Pause and Graphics menus remain visible with the instruments hidden. Draw shaded target and rear-camera insets over the map, including at 320 × 200. Ejection and destruction close the map so the end camera takes over. The unarmed Cadet Training Fire Moth now shows the original yellow inoperative reticle.
- **DOS palettes and effects.** Apply the active palette to the Umber Wall Hovertrain’s alternating point lights and to fires and other effects in Satellite View. Restore each mission’s nuclear flash palette, including white in Cold Crescent and black in Pyre Light. The palette fades on simulation updates independently of the 60-second blast.
- **Satellite View performance.** Keep cached terrain when moving scenery is outside the map raster. In a 1280 × 720 software Vulkan destruction replay, median texture and buffer uploads fell from 1.87 MB to 231 KB per frame during the explosion. Paired OpenGL and Vulkan captures were pixel-identical across the tested views.
- **Release verification.** The four-hour playtest covered 59 scenario openings and all 12 training launches in the stripped Linux build. All 410 regression sequences passed, including dedicated media and renderer checks. Both Windows packages use release builds with development switches disabled. Packaging checks the executables and bundled SDL DLLs for debug directories, debug sections and COFF symbol tables.

## v2.31 (2026-12-02)

- **Umber Wall.** Centre the gunships in the target display using their posed models. Render the two alternating red and blue point lights on the first Hovertrain carriage. Keep the Stormcrow on its assigned mission when it takes fire.
- **Release metadata.** Use the release tag for Windows and macOS binary versions. Replace the stale v2.4 status label in the README with a link to the latest release. Check the version resource in both Windows packages and install only the cross-compiler for each package’s architecture.

## v2.30 (2026-12-02)

- **DOS renderer on Adreno.** Make indexed texture and palette samples explicit and skip unused mipmaps on DOS models and effects. Shade damaged textured parts from the same palette without breaking up their draw batches. Use the lighter world shader for smoke and explosions. On Adreno X1 with Mesa Turnip, DOS uses hardware-interpolated shades with palette dithering at all preset resolutions. The **Native Exact** setting still selects the original scanline path and can trigger a driver reset on that GPU.
- **DOS renderer performance.** In the same destruction replay on Adreno X1-85, median GPU frame time went from 34.8 ms to 1.6 ms at 640 × 480 and from 9.6 ms to 1.8 ms at 1080p. The missing cockpit geometry and smoke and the corrupt HUD elements from the original captures are restored. Runs at 320 × 200, 640 × 480, 1024 × 768 and native 1080p completed with the inset view open.
- **DOS Satellite View and target display.** Use the placed cockpit eye, original overhead projection, scenery detail selection, polygon ordering and palette dither. The Wolf Trial walls and aprons align with the original map. The first Wolf Trial at 500 m and the paired Firemoth and Nova target-display interiors at 640 × 480 match their original captures pixel for pixel.
- **DOS autopilot and AI.** Restore the airborne steering demand, animation and movement order, and queued input after reaching the final waypoint. Apply the original fixed-point face response for slope collisions and keep interrupted navigation targets for resumption. For Sable Flame, the driven Timber Wolf matches the recorded ridge turn, landing, disengagement on target selection and final stop during sustained autopilot. The third wave still reaches the dome.
- **DOS combat, wrecks and audio.** Restore the authored collision centres and firing pivots for ground vehicles and aircraft, the ground fallback for missile impacts, and the ordering of wreck creation, detached-part collisions and kicks. Match the jump-jet sound origin, distance cutoff and low-fuel cue timing, and suppress the extra landing sound after an upward rebound. Evaluate scenario order dependencies in the original update order.
- **DOS verification.** At the recorded cadence, all 48 stationary scenario captures outside Bone Machine match the original random draws through two minutes or the end of the capture. Bone Machine retains the requested turret and reserve behavior. Later Sable Flame combat and additional driven routes and frame schedules remain open. NetMech remains out of scope.
- **Release packages.** Add the Linux AArch64 download for ARM PCs. Build in release mode with development switches disabled. Strip the bundled SDL library on Linux and remove its debug symbols on macOS. Windows packages retain their checks for debug sections, debug directories and symbol tables.

## v2.29 (2026-12-01)

- **Windows legacy build.** Fix a name collision with the MinGW Windows headers so the 32-bit OpenGL renderer builds with DOS missile-camera clipping. This release carries forward the [v2.28 DOS parity changes](https://github.com/BatMahn/MW2-Port/releases/tag/v2.28).

## v2.28 (2026-12-01)

- **DOS AI and formations.** Preserve target assignments when a squadmate is already engaging the attacker, resume interrupted navigation orders when a target is destroyed, and steer from the formation leader's last placed position. Restore patrol torso sweeps, obstacle memory, attack weaving, reverse movement, and the timing of descent and flank jets. These fixes cover the approaches in Silver Staff, Plum Wine, Bronze Anvil, Arkham Bridge, and Instant Action.
- **DOS movement and terrain.** Match the original integer terrain heights, tile boundaries, wall contact distances and rebound normals. When a rebounding ’Mech hits another unit, both motion calculations now use the original contact data. Fix ground contact, jet fuel use, footsteps and landing cues, including the recorded contacts in Cheddar, Colby, Ricotta, Scorching Sand, Taupe, and the second Wolf Trial.
- **Player controls and MASC.** Advance the DOS keyboard turn ramp once per simulation update and apply MASC to the signed drive demand using the mission clock. Weapon selection begins after the reactor comes online. Restore the blue stationary speed readout in Pink at the recorded startup frames.
- **Weapons, aiming and damage.** Use the original arm and torso aiming order, active scenery geometry for convergence, missile launch orientation, and repeating-weapon trigger timing. Restore grazing pulse hits, missile warnings, and the pitch draws for cockpit and positional sounds. Resolve ammunition-bin explosions in the original order and allow ammunition cookoff during an invulnerable player's heat shutdown while preserving protection from terminal damage.
- **Wrecks and effects.** Preserve motion and collision data when limbs, weapon mounts, and hull pieces detach. Restore the original order of armour loss, wreck effects, flying-part hits, debris bounces, and projectile and debris slot reuse. Destroyed scenery stops blocking movement on the destruction frame.
- **Cockpit rendering.** Draw the sky-object tree behind the scene. The F9 missile camera uses the projectile's fixed-point pose and draws its clipped fins with the original DOS spans on OpenGL and GPU backends. The target display uses DOS face visibility, depth order, solid fills, and edge rasterization to hide rear edges.
- **Mission results and debriefing.** Stop the DOS simulation before the exit fade. Write the mission resolution time, authored objective spacing, deployment totals, separate ’Mech and vehicle kills, and ejection and destruction statistics in the original debrief files.
- **Release builds.** Compile frame-timing probes and the Classic Mac performance log out of production builds. Audit macOS binaries before bundling, alongside the existing Linux and Windows release checks. Windows packages verify that the executables and bundled SDL DLLs are stripped of debug directories, sections, and symbol tables.

All ten configured Instant Action replays match the original DOS random draws through 60 seconds. The extended Bronze Anvil and Golden Spade captures match all 3,632 and 2,935 draws across 81 and 49 seconds, respectively. Both debrief files match byte for byte in the recorded Cadet Training and Wolf Trial runs. All 59 DOS objective sweeps completed under sanitizers with zero fallbacks. Bone Machine retains the requested turret and reserve behavior. NetMech remains outside this audit.

## v2.27 (2026-12-01)

- **Classic Mac startup.** Request fullscreen at 640 × 480 and use a letterboxed desktop drawable if AGL cannot switch modes. Update the PowerPC folder picker and OpenGL loader for Mac OS X.
- **Classic Mac menus and missions.** Use the original-style bitmap menu fonts. Stream faction movies from extracted folders, update only the parts of the clan screen that change, and reuse Combat Variables artwork. Run training, Instant Action and campaign flights inside the app and restore the shell when they return. Menu music uses QuickTime.
- **Classic Mac rendering.** Correct byte order for textures and colours on PowerPC, including DropShip and loading-screen art. Reduce the work needed for DOS dithered terrain, clip offscreen 3D triangles earlier, and skip the extra frame copy when the selected resolution already matches the display. Set `MW2_GL12_TIMING=1` for frame timings in `MW2-Perf.log`.
- **DOS mission parity.** Keep temporary routes in a mission-wide waypoint table and restore formation slots when AI returns from an attack. Bronze Anvil's trailing gunship now keeps the recorded circling waypoint. Restore the original convergence rounding and half-pitch torso aiming for the Warhawk's LRM in Golden Spade, including its impact fragment's bounce timing.
- **DOS audit.** Extend the Bronze Anvil and Golden Spade replays to 2,613 and 1,529 matching random draws, respectively. Confirm that a DOS Sable Flame DropShip can lose an outer hull section and survive until its centre hull is destroyed.

## v2.26 (2026-12-01)

- **Wolf Trial Satellite View.** Keep the flat walkable apron visible along the inside of the arena walls when the apron mesh's origin lies offscreen. This covers all four Wolf Trials.
- **Falcon Trial wall corners.** A slow 'Mech repeatedly rebounding just above walkable ground can regain drive when steered away from a steep face. This lets the player reverse out of the corner while the normal collision checks still block the wall.
- **Windows release builds.** Disable SDL's verbose GPU device diagnostics in production and expand the release checks for development traces. Verify both 32-bit and 64-bit Windows executables and their SDL DLLs have no PE debug directory, COFF symbol table or debug sections before packaging.

## v2.25 (2026-11-30)

- **DOS cockpit damage.** Apply instrument damage when a critical hit occurs, including silent criticals from losing a limb. The lower viewport and target display now use the original static timing, even with no target selected. Faster screen refreshes leave the mission's random sequence unchanged.
- **DOS combat timing.** Count PPC splash and effect lifetimes in whole DOS ticks, restore the original walking heat calculation, and aim vertically from unit centres where the original does. The Golden Spade replay matches the original through the first Warhawk PPC hit, the Mad Dog's arm loss, and the resulting cockpit damage.
- **DOS debris and wrecks.** Detach limbs using the active model and its collision sphere. Slug impacts throw four fragments from structures and eight from terrain. Impact chunks take their original physics slots before wreck pieces are created. Wreck fragments use the original placement vertices.
- **DOS AI.** Clear steering and aim when an AI unit leaves attack mode. The Cadet Training instructor now reaches the recorded collision positions to the centimetre. Bronze Anvil's leaders take the next convoy target after the first helicopter is destroyed, and both Falcon DropShips in Sable Flame start their power-up timers while under REST orders.
- **Disc media.** Load shell movies, Mech Lab turntables, and mission launch artwork from configured ISO images or extracted disc folders, including folders with lowercase names.

The OpenGL suite passed 353 sequences. Vulkan passed 12 focused checks, including Sable Flame's DropShip return fire and Cold Crescent's flash duration and damage radius. All 59 DOS missions passed the objective sweep under sanitizers with zero fallbacks.

## v2.24 (2026-11-30)

- **Pause and cockpit controls.** In DOS and Enhanced modes, opening the in-mission menu now freezes cockpit pan and glance, preserves the selected weapon, and keeps autopilot engaged. Fire, steering, and glance inputs during the pause no longer affect those controls. Normal combat input resumes when the menu closes.
- **Cadet Training instructor audio.** Read the `KEATING/*.SFL` recordings through the shared game-file reader. The instructor's lines now play from ISO disc images and extracted disc folders with lowercase names, including when the disc is set in the port configuration.

## v2.23 (2026-11-30)

- **DOS AI slope recovery.** Let a stalled ’Mech regain horizontal drive during its escape turn when repeated rebounds keep it just above a steep slope. The fix applies across DOS missions.
- **Sable Flame.** The third wave’s Hellbringer and Stormcrow clear the hill and approach the sensor dome after receiving their scripted attack orders. Verified in DOS-mode replays at 30 and 120 FPS, with a regression test covering both units.

## v2.22 (2026-11-30)

- **Sable Flame DropShip aim.** In DOS mode, DropShips aim using their offset sight position. In the 100 m flank replays, the two Falcon DropShips went from zero hits each to 51 and 29 hits on a stationary Timber Wolf over 22 seconds.
- **DOS projectile collision.** Use signed projection when testing AI projectiles against unit hulls so off-angle shots can register valid hits.
- **DropShip damage feedback.** Use each hull section's full starting armour and structure for DOS damage colours. Image Enhancement and the target display now show damage as it accumulates.
- **High frame rates.** Scripted Sable Flame replays at 120, 600, and 1,000 FPS produced identical hit counts, damage, and heat. The 100 m regression passed on OpenGL and Vulkan. macOS runtime verification and the broader report about ordinary enemy ’Mechs remain open.

## v2.21 (2026-11-30)

- **VSync.** Toggle vertical sync beside Object Textures in Combat Variables, or open Esc → Graphics → VSync during a mission. Accept applies the change immediately in-game. Both menus share the same setting, which defaults to On.
- **Enemy AI.** Restore target acquisition for defending stars outside Bone Machine's scripted Falcon turret group. Sable Flame's dome guards landed hits again in the regression replay. Bone Machine's turrets and reserve stars still follow their scripted orders.
- **Sable Flame investigation.** At 200 m, DOS Image Enhancement kept the Falcon DropShip's hull blue through substantial damage. Replays with repeated heat warnings and shutdowns destroyed both Falcon DropShips in DOS. Two side-on Enhanced replays still had live DropShips after 115 seconds of fire. The reported macOS failure remains open.

## v2.20 (2026-11-30)

- **DOS Native rendering.** At resolutions above 1024×768, Direct3D 12, Vulkan, and Metal use the GPU's rasterizer and interpolated palette shades for cockpit geometry and clipped Gouraud-shaded scenery. The previous path reconstructed DOS scanlines for each affected pixel, which was especially costly on large cockpit surfaces. Native mode keeps the DOS palette and dithering, with differences in some polygon edges and dither patterns. Native Exact and fixed DOS resolutions retain their scanline rendering.
- **DOS horizon.** Draw the fullscreen sky, haze band, and ground fill through the lighter world shader. The fill produces the same palette colours, and both native and fixed-resolution targets prewarm the pipeline during mission loading.
- **Performance and validation.** In the same DOS mission on software Vulkan with anti-aliasing off, the Native geometry change reduced median render time from 39.4 ms to 19.8 ms at 1080p and from 127.1 ms to 66.9 ms at 4K. The 4K Native Exact capture was byte-identical. Seven targeted Vulkan visual sequences passed, including cockpit seams during torso movement, chase-camera terrain clipping, Wolf arena walls, and the Cold Crescent monorail. Hardware frame rates remain unmeasured.

This release also includes the v2.15 and v2.16 fixes. Keyboard cockpit pan and tilt follow elapsed time, joystick look uses full axis resolution, and keypad 7 and 9 slew smoothly. Satellite View shows all four Wolf trial boundaries. Cold Crescent restores the Teraformer flash duration and blast radius, and Bone Machine's Falcon turrets hold fire under their scripted DEFEND order.

## v2.16 (2026-11-30)

- **Cockpit lookaround.** Keyboard pan and tilt advance using elapsed time, so higher refresh rates make the motion smoother at the same speed. Cockpit joystick axes use their full input resolution with the existing dead zones and smoothing.

## v2.15 (2026-11-30)

- **Cockpit controls.** Keypad 7 and 9 sweep quickly to the side and back to center on release.
- **Wolf trials.** Show the arena boundary walls in Satellite View on all four maps.
- **Cold Crescent.** Restore the Teraformer blast's white fade and cap the damage radius at the effect model's range.
- **Bone Machine.** Keep the Falcon turrets from firing under their scripted DEFEND order, including when enemy AI targets them.

## v2.14 (2026-11-29)

- **GPU errors.** Report failed frame submissions and swapchain acquisition with the graphics backend, device, and SDL error in release builds.

## v2.13 (2026-11-29)

- **Jade Falcon Ready Room.** Keep the chair down and the glass open after the entry animation, including when returning from another screen.
- **Register.** Show `RETIRED` for pilots who win the final trial.
- **Bone Machine.** Keep the reserve stars powered down until their scripted orders release them. Scenario DEFEND orders no longer initiate combat. Units can still respond to incoming fire.
- **External camera.** Follow the same posed mech that the renderer draws, preserving the running gait's bounce.
- **DOS rendering.** Stabilize grazing views of Wolf trial arena walls and the Cold Crescent monorail while preserving the original palette. Keep scenery visible on the GPU when the scrub grid recenters.
- **Cold Crescent.** Slide the IFF gates to their authored open and closed positions. Destroying the Teraformer core now starts the delayed blast, which flashes the screen and damages nearby units.

## v2.12 (2026-11-28)

- **DOS simulation.** Run obstacle probes before navigation writes new steering and throttle. Keep those inputs between probes while an obstacle is cached. Golden Spade’s second attacker now reaches the original firing position and heading.
- **Bronze Anvil.** Skip player collisions during DOS startup. The passing helicopter leaves the player at the original drop site and the opening tank firing check matches DOS.
- **DOS steering.** Step scenery paths on whole DOS ticks and use the original fixed-point calculation for leg turns. Bronze Anvil's Jenner follows the recorded approach to the helicopter.
- **DOS aircraft.** Use the new waypoint for the firing check on the frame that rebuilds a circling route. This restores the original gunship firing decision in Bronze Anvil.
- **DOS combat.** Aim tanks from object centres and restore debris bursts when Gauss rounds and autocannon shells hit units.
- **DOS projectiles.** Use each projectile model's diameter for its launch offset. Place gunship models and collision hulls at their flight altitude, fixing the false friendly hit in Bronze Anvil.

## v2.11 (2026-11-28)

- **DOS renderer.** Use interpolated Gouraud shading in native mode for better frame rates and smoother moving outlines. Keep exact scanlines in the original render sizes and Native Exact mode, and reduce the cost of those scanlines on the GPU.

## v2.10 (2026-11-28)

- **Windows release.** Strip debug sections and symbols from the bundled legacy SDL2 runtime and check the legacy executable and DLL before packaging.
- **Direct3D 12.** Fix DOS Gouraud shader pipeline creation under Wine and Proton.
- **Legacy OpenGL.** Speed up DOS rendering by reusing each polygon's fog depth and skipping offscreen Gouraud spans and triangles.
- **Mission simulation.** Index moving objects and collision spheres for ground, movement, and ray queries.
- **World rendering.** Reuse a shared zero buffer for unused Titanium color attributes in other editions.
- **Asset loading.** Index resource names in large PRJ tables while preserving archive listing order.
- **Cinematics.** Reuse repeated rows and avoid per-pixel division when scaling the original movie look.

## v2.9 (2026-11-28)

- **Windows release.** Strip debug sections and symbols from the bundled SDL3 DLL and check the packaged binaries for debug sections.
- **Golden Spade.** Draw the flat-shaded Force Shield over the terrain and sky before drawing structures and mechs.
- **Jade Falcon Ready Room.** Play the original chair and glass animations between the Clan Hall and Ready Room in both directions.
- **Command Computer.** Return to the base Command Computer menu after giving orders or changing formation through the B menu.
- **Mirror Cage.** Center the Wolf dropship's hull and hitboxes among the three repair vehicles.

## v2.8 (2026-11-28)

- The publication run was canceled so the Windows build could ship with a stripped SDL3 DLL in v2.9.

## v2.7 (2026-11-27)

- **Release builds.** Compile out scripted menu traces, combat damage logs, a Titanium lighting test switch, and MIDI emulator diagnostics. Packaging checks for these diagnostics before publishing.

## v2.6 (2026-11-27)

- **Star Configuration.** Each formation moves an occupied bay’s text, Change Mech button, and frame together. The button opens the Mech Lab for the member shown in that bay.
- **Starmate orders.** Attack My Target accepts structures. Starmates aim, fire, and report when the structure is destroyed.
- **Golden Spade.** The Force Shield covers the sky and ground while structures and mechs within render distance remain visible.
- **Combat Variables.** No Collision Damage now shows On when collision damage is disabled.
- **Cold Crescent.** The two doors are excluded from ordinary radar contacts.
- **Silent Thunder.** The Recon Helicopter breaks into five large fragments alongside the small debris. Structure destruction activates only the affected object’s wreckage.

Focused regressions passed on Vulkan and OpenGL. All 59 DOS scenes and 54 Enhanced scenes completed the scripted objective sweep without fallback actions.

## v2.5 (2026-11-26)

- **3D collision.** Use the original projected face test for terrain and object boundaries, including edge hits and the original winding order.
- **Titanium combat.** Select the combat table used by each Titanium launcher. The 8-bit build uses `BATTLE.DLL`, and the 16-bit build and Rendition use `MERCSW.DLL`. Weapon range and projectile gravity now follow the selected table.
- **DOS combat audio.** Preserve the original first-shot sound flag across slots when one volley starts while another releases a round.
- **DOS effects.** Use the DOS effect lifetimes and apply splash damage on the frame an effect expires.
- **DOS aircraft.** Apply the animation-driven servo slowdown after movement so the Bronze Anvil and Umber Wall aircraft follow their recorded routes.
- **DOS mission orders.** Apply the new mission node to the entire star before the leader issues orders. Wingmen retain the first order when a route changes, including the hangar attack in Umber Wall.
- **DOS explosions.** Include the creating frame in the splash lifetime, apply damage in pool order, and use the original distance test for nearby effects. Detach destroyed parts before allocating the impact effect. Golden Spade matches the first 24 recorded debris spawns and physics slots.

Linux verification passed all 321 OpenGL sequences, three focused Vulkan replays for the DOS comparisons, and all 59 DOS objective sweeps under sanitizers. All 54 stock Titanium scenes passed with each original archive. The objective sweep pilot now gives the Maroon Flower limousine room to pass while it waits near Nav Omicron.

## v2.4

- **Release builds.** Compile out the game and map viewer's debug switches, scripted input, and diagnostic output. Strip debug symbols and check the binaries before packaging.
- **DOS combat.** AI units wait until the original mission-clock deadline before deciding whether to fire after acquiring a target. Mechs that stay pinned on a steep face during an escape turn downhill before trying to advance again.
- **Titanium combat.** Missions using Titanium combat take their weapon damage, heat, ammunition, projectile speed, and volley timing from the original single-player Battle DLL. Firing and projectile flight use whole simulation ticks.

## v2.3 (2026-11-25)

- **Titanium coverage.** Both original Titanium single-player shells list the same 54 scenes, and all 54 pass the objective sweep. The raw archive inventory also counts ten Mercenaries templates outside those launch tables.
- **DOS startup and aircraft.** The first touchdown can play before the startup timer draws from the shared random table. Both departing aircraft in Umber Wall stay within 5 cm of their recorded paths over 31 seconds.
- **DOS scenery detail.** The renderer draws the selected detail model for buildings and other face-tested scenery. The world mesh updates when a visible object changes detail.
- **Legacy fixed resolutions.** OpenGL fits the whole cockpit and mission frame inside smaller windows. At sizes below 320×200 it draws the HUD directly into the fitted frame.
- **Rendition rendering.** Fog is interpolated from world and ground vertices. The ground uses the original three depth bands. GPU backends that support RGB565 blend directly into a 16-bit frame.
- **3Dfx and S3 texture caching.** When the two training flag polygons have equal depth, the frame's polygon order chooses how their shared texture is read.
- **Release builds.** Map viewer startup and screenshot diagnostics appear only in development builds.

Linux validation passed 319 OpenGL sequences, 11 focused Vulkan sequences, 66 DOS audit groups, and all 59 DOS mission objective sweeps under sanitizers. Both release viewers ran with development diagnostics disabled.

## v2.2 (2026-11-25)

- **Scripted vehicle routes.** The Titanium limousine in Maroon Flower steers clear of the lamp on its final approach to Nav Omicron and completes its escort route.
- **DOS detached parts.** A limb that breaks off during a move starts from the unit's updated position and heading, using the animation pose at the moment it breaks.
- **Titanium mission loading.** Resolve packaged BWD includes by name when an archived ID is stale or an external include has a packaged default. Restore omitted mission nav references and route ZACK’s return objective to its Airlock. Accept 13 stock MEK records with verified payloads and stale checksums.
- **Titanium combat.** Load the additional Mercenaries weapon IDs used by stock units. The rescued units, convoy defenders, and submarines can fire their original weapons. A hidden protection objective keeps guarding its target until the explicit primary objectives finish.
- **Space combat.** Restore the archived flight altitude for fighters in ZACK and Station Defense. ZACK’s moving marker guides the arriving fighters, and both missions complete with the stock Timber Wolf.
- **External mission data.** Read terrain, object tasks, and building objectives from disk BWD records. Generated mission templates report missing dependencies before launch.
- **Offline NetMech checks.** Restore Cali’s archived terrain and eight start points. Apache and Cali complete an objective sweep with local AI opponents.
- **Objective checks.** The sweep pilot prioritizes live scans, works within 3D mission boundaries, and retries stalled attacks from other bearings. All 54 base-game scenes pass from both the Enhanced and raw Titanium archives with zero fallbacks. The Titanium sweep now identifies missing generated mission worlds.
- **Release builds.** Titanium startup lighting and sky fallback diagnostics appear only in development builds.
- **DOS regression coverage.** Added Bronze Anvil's original gunship replay, overlapping unit contacts, debris on slopes, live target changes during missile volleys, and incoming fire from both Sable Flame dropships.

The updated Titanium checks verified 151 of 161 raw scene entries, including Apache and Cali with local AI opponents. The ten remaining entries require mission files from the original Mercenaries generator. Live network play still needs verification. See [Known Issues](KNOWN_ISSUES.md). Linux validation passed 315 OpenGL sequences, six software Vulkan sequences, 66 DOS audit groups, and all 59 DOS mission objective sweeps under sanitizers.

## v2.1 (2026-11-25)

This release restores DOS gameplay and cockpit behavior affected by the v2.0 parity changes, and fixes menu voice volume and release build switching.

- **Cockpit heat warning.** The DOS HUD shows `Shutdown...` and `Overridden` under the heat bar again.
- **Dropship damage.** Player fire can connect with offset dropship and turret hull pieces from oblique angles in DOS mode.
- **DOS AI obstacle avoidance.** ’Mechs retain their avoidance steering between probes and steer clear after repeated collisions with a steep face. Both Mad Dogs in the Sable Flame regression replay get past the hill.
- **DOS scenery collision.** Player shots and weapon aim use solid scenery regardless of camera direction. Nearby walls still stop moving ’Mechs and falling wrecks when the camera faces away.
- **High-refresh controls.** Quick release-and-repress inputs for the same weapon group reach the DOS simulation even when both happen between updates.
- **Menu audio.** Spoken announcements use the Voice slider. Muting Voice starts the Windows 95 title ambience without waiting for silent narration.
- **Builds.** Switching between release and development builds recompiles the game and viewer with the requested diagnostics setting.

Linux validation passed 311 OpenGL sequences, four software Vulkan sequences, 64 DOS audit groups, and all 59 DOS mission objective sweeps under sanitizers. The release smoke test also confirmed that development traces stay off.

## v2.0 (2026-11-25)

This release brings the DOS mission simulation closer to the original executable, fixes menu audio transitions, and changes how the DOS renderer handles native resolution on macOS.

- **DOS AI and collisions.** Only level-one mech pilots can choose a charge when their weapons run out. DOS movement checks unit contacts for online movers and falling wrecks, while powered-down units can still be hit by other movers.
- **DOS scenery collision.** Distant scenery starts with its original unposed collision model until the camera comes in range. Silver Staff's Gargoyle and Dire Wolf now pass the out-of-view Chemical Plant on their recorded patrol routes.
- **DOS positional audio.** In-range sounds, including startup cues, advance the shared mission random table. Footsteps and gait sounds play during the controller update after weapon dispatch. Scenery loops skip their initialization and draw playback rates from the same table.
- **DOS missile locks and combat order.** Units move, existing projectiles advance, then controllers select weapons, issue warnings, and launch new volleys. Objectives evaluate the updated battlefield after combat.
- **DOS startup and movement.** Controllers start the player first and initialize AI startup timers on the next frame. AI movement uses the previous controller inputs, so TNJ1's instructor takes its opening step on the correct frame. Drives and gait selection read the previous throttle, while AI steering reads the previous speed. The gunships' animation keys switch to the original drive servo rate.
- **DOS mission animation.** Tracks with a loop point but no loop marker leave the current key for one update before restarting. The DUMBANIM vehicle tracks now follow the original sequence.
- **macOS DOS renderer.** Metal draws at full backing resolution by default and uses GPU interpolation for DOS Gouraud polygons, retaining their palette and dithering. The fixed DOS resolutions and `render=full-native` use the original scanline calculations.
- **DOS damage and wrecks.** Armour-hit spread and critical checks use the mission's original random stream. Wreck explosions and debris launch use the separate DOS Gaussian table.
- **DOS debris.** Chunks and detached parts update in shared physics-pool order with fixed-point launch, gravity and bounce. Detached parts keep the world orientation they had when they broke free.
- **DOS AI fire decisions.** Aircraft aim from their flight altitude and take moving convoy targets in mission order. Turrets and dropships use object centres for aim inputs and clear those inputs while offline. AI shots use the eye and mounts after movement. Weapon selection uses the original horizontal range and the line-of-fire check uses the torso's forward arc.
- **Menu audio.** DOS title ambience fades in and Archive model pages start and stop their looping cue. Jade Falcon door animations and sounds play on the original room transitions. The Windows 95 title waits for its voice clip to finish, and the new-pilot training announcement follows the hall doors.
- **Release builds.** Routine renderer, controller-map, and audio startup messages are limited to development builds.

Linux validation covered 306 OpenGL sequences, four software Vulkan sequences, all 59 DOS mission objectives under sanitizers, and 66,720 comparisons across all 38 original animation records. Mac-specific testing was outside this pass. The remaining parity checks are listed in `docs/AUDIT_DOS.md`.

## v1.1.63 (2026-11-25)

- **DOS startup and AI.** Mech startup and AI decisions share the original 127-entry random sequence.
  Startup uses whole game ticks and includes the startup sound's random draw. The TNJ1 instructor
  selects the original opening flank manoeuvre and moves only briefly before the scripted idle order.
- **DOS simulation at high refresh rates.** The player and AI share a 30 Hz game update when
  rendering faster. Training slides keep their direction and jump jets refill at the same rate
  across display refresh rates.
- **DOS mission animation.** AI mech joints update before the player's joints, then scenery and
  pooled debris. Circling scenery and debris use fixed-point rotation and share the DOS normalization
  counter. Multiple rotation tasks on one object update the same matrix in the original order.
- **DOS AI volleys.** Volley startup consumes the warning roll in the original order, including
  when the weapon or its target cannot trigger a reaction.
- **Menu audio.** Combat Variables previews each volume slider and applies music and effects levels
  immediately. Cadet Training starts its ambience on entry, long Archive entries play their
  projector cue, and room-specific audio stops when leaving.

## v1.1.62 (2026-11-25)

- **DOS scenery animation.** Spinning objects use whole game ticks and the original fixed-point rotation.
  Their starting countdowns come from scene allocation order, and their normalizations draw from the
  same counter as mech joints.
- **DOS AI.** Neutral units can acquire hostile targets under the DOS targeting rules. AI rule transitions
  clear the saved state when they commit, so mission scripts can change the unit's orders afterward.
- **DOS autopilot.** Steering to a nav point uses the original fixed-point bearing calculation.
- **Airborne wrecks.** Player and AI wrecks keep their airborne momentum and stop at the last reachable
  position when a wall or another unit blocks their move.
- **Titanium loadouts.** The MEK reader accepts the eight-byte padding on stock Titanium designs and
  preserves it when writing a loadout.
- **Release builds.** Development traces and diagnostic dumps are disabled in packaged builds.

Instructor contact timing and trajectories in TNJ1 and TNJ6 still differ from DOS.

## v1.1.61 (2026-11-24)

- **DOS animation timing.** Animation tracks advance in whole game ticks and carry their remaining movement
  into the next key. Player and AI mechs build each local rotation from the previous frame's matrix and
  periodically normalize it as in DOS. The starting countdowns follow the mission's BWD include order,
  including scenery and pooled nodes allocated between units.
- **DOS skeletal poses.** Torso and weapon rotations and parent transforms use the original fixed-point matrix
  math. Collision spheres use the resulting matrix directly.
- **DOS obstacle and flank coordinates.** Probe endpoints and flank waypoints use the original fixed-point
  transform and whole-centimetre rounding.
- **DOS aircraft and flank AI.** Aircraft refresh their circling route around the selected waypoint after
  pruning old points. Flanking units use the DOS navigation distance to decide when they have arrived.
- **DOS leg turns.** The leg-turn servo and heading increment use whole ticks and the original integer
  arithmetic for the player and AI.
- **DOS movement and jump jets.** Walking and flight carry a single fixed-point world velocity through turns.
  Displacement uses whole centimetres. A turn input suspends directional thrust, which resumes when the input
  ends. Jet lift, fuel, and heat use whole game ticks.
- **DOS impacts.** Terrain face rebounds use the original reflection and remaining-distance calculations.
  Mech contacts use the original integer distance, push-out, and bounce calculations. A mech struck by an
  earlier unit can respond during its own update.

Training instructor contact timing in TNJ1 and TNJ6 still differs from DOS.

## v1.1.60 (2026-11-24)

- **AI targeting.** Mechs use their attacker's position immediately when switching targets in response to an attack.
- **DOS aiming.** Player torso, AI torso, and turret movement update on whole game ticks using the original fixed-point servo calculation.
- **DOS AI manoeuvres.** Attack manoeuvres start and move on separate updates. Approach and weave use whole-tick
  closing speeds. Attacking mechs retain obstacle avoidance steering, and jump attacks use the original sightline,
  jet phase timer, and descent brake. A charging mech keeps steering toward its target when that target blocks its path.
- **DOS AI fire.** Mechs use fixed-point sightlines for firing decisions. A missile or PPC warning goes to the unit
  the shooter is tracking when the volley begins.
- **DOS projectiles.** Shots travel one segment per frame and can hit on the frame they expire. Launch speed, missile offset, gravity, and homing now use the original fixed-point calculations.
- **DOS projectile pool.** Each weapon uses the projectile slots assigned to its type by the game data. Impacts resolve in slot order, and the flamer stops creating a projectile in DOS mode.
- **DOS collisions and aiming.** Projectiles, the reticle, and obstacle probes check scenery and mech parts in one
  collision list. Mech bounds use whole centimetres, and equally near contacts resolve in insertion order, newest first.
  The reticle uses the original 1.5 km aim ray. Autocannon effects on mechs use the original horizontal impact offset.
- **DOS autopilot.** Obstacle probes use the original angles, speed scaling, and side offset when following a wall.
- **DOS collision detail.** The camera ranks hulls in whole centimetres after projectile upkeep. Fully replaced hulls
  enter the collision list in unit order. External cameras rank the player's hull alongside the other units.
- **Mech poses.** Lower-detail models retain torso pitch and walk animation. The DOS player's collision hull uses
  the current pilot pose.
- **DOS movement.** Glide jets obey the original fuel and heat boundaries. Flanking mechs switch from waypoint
  steering to facing their target on the original update. Circling aircraft finish steering for a waypoint before advancing.
- **DOS damage shading.** Mech model shading updates from the armour and structure on the side hit. Cockpit damage readings continue to show current armour and structure.

## v1.1.59 (2026-11-24)

- **Campaign progression.** Unlimited ammunition, invulnerability, and disabled collision damage block campaign
  advancement, honor, and promotions. With heat tracking off, a win unlocks the next mission without awarding
  honor or a promotion.
  The Pilot Register preserves the rank earned in play, including after mission select with `FREEBIRTHTOAD`.
- **Debriefing.** The underweight bonus uses the full star allowance. A solo Warhawk on Golden Spade earns 4,625
  bonus honor. Hard difficulty truncates the fractional honor adjustment, and accuracy earns a bonus from
  70% through 100%. Career Honor appears after every outcome, and starmate losses are deducted only on a win.
- **Campaign launches.** A failed launch or incomplete mission result returns to the briefing. The previous
  flight's statistics cannot carry over.
- **AI fire.** Mechs finish an active volley after losing their target and clear the missile lock. Shutdown
  still pauses the volley.
- **DOS weapons.** Weapon timers, heat updates, and missile lock timers count whole game ticks. Missile locks
  use the target's elevation relative to the shooter's feet and include the exact maximum range. A missile
  or PPC volley gives the target one chance to react when the volley starts.
- **Reticle.** The aim ray uses the closest overlapping hull. Solid wrecks block the ray in DOS mode.
- **DOS target viewer.** Ranges to mechs, installations, and nav points include elevation. Installation names
  use their alliance colors.

## v1.1.58 (2026-11-24)

- **Golden Spade.** Satellite View hides the Shield-Generator, its converters and their wreckage. The Force Shield
  draws as a blue mesh in the cockpit and on the map, so nearby terrain, structures and mechs remain visible through it.
- **Starmate aiming.** Starmates account for the target's height and the movement of their own cockpit as they walk.
  Weapon shots converge at the target's distance, which helps starmates hit low turrets on Golden Spade.
- **Pilot promotions.** Winning the first phase of Wolf Trial 1 earns Star Commander, shown in Aftermath and the Pilot
  Register. A second-phase win earns an additional rank. Older saves that kept the starting title recover one rank
  per completed trial.
- **Ready Room.** Star Config enforces the selected mission's limit and trims oversized formations saved by older builds.
  Add Starmate still clicks when the formation is full.
- **Enemy camouflage.** DOS hull textures use the colors assigned to each star, restoring Garstedt's gray-and-green
  enemy camouflage in Trial of Grievance.
- **Navigation lights.** Distant beacon markers are half their previous apparent width. The wrecked dropship and
  monorail lights stay visible without filling the view with large squares.
- **Damage shading.** DOS shading adjusts the light level before the palette lookup, following the original executable.
  Enhanced and Titanium shading is about half as strong. The GPU DOS renderer approximates shading on some surfaces.

## v1.1.57 (2026-11-23)

- **Mech damage.** Limbs and components darken progressively on the 3D model as damage increases on the
  corresponding cockpit wireframe location. This restores visible damage in the DOS look and keeps it consistent across planets.
- **Aquiline Fire.** Destroying the crashed Wolf dropship sends five separate hull fragments and four smaller
  chunks flying. The 3D editions now use all five fragments, including when Titanium models are active.

## v1.1.56 (2026-11-23)

- **Dire Wolf and Elemental.** The Dire Wolf's right-arm Clan decal clears the armour, and both stock Elemental
  weapons fire with the normal trigger.
- **Cockpit and audio.** Target selection waits until the player's mech is online. The enemy power-up alert plays
  when the contact appears on radar. It pauses any speech already playing, then lets it resume.
- **Golden Spade.** The palace guards stay at their mission-defined positions inside the shield. Satellite View
  hides the Shield-Generator and shows the Force Shield in blue.
- **Starmates and jump jets.** Starmates aim at a target's body, including low turrets. Directional jets keep
  applying thrust while turning in flight.
- **Navigation lights.** The Aquiline Fire wreck beacon and the Cold Crescent monorail and base lights stay legible
  at range with a minimum apparent size that scales with display height.

## v1.1.55 (2026-11-22)

- **Classic Mac on OS X.** Use the native Navigation Services folder picker at startup with matching reply
  records and cleanup. This addresses the folder-picker crash reported on Mac OS X 10.3.9.
- **Classic Mac on OS 9.** Route fullscreen clicks to the game so Combat Variables can open from the menu.
  Automatic fullscreen mission resolution uses 640 × 480. Higher resolutions remain available in Combat Variables.
- **Classic Mac rendering.** Reuse the menu background and texture upload buffer to reduce the work each frame.

## v1.1.54 (2026-11-22)

- **Classic Mac.** Fix the Mac OS X game-folder picker when Navigation Services uses extended dialog and reply
  records. Cache rendered menu text to reduce texture uploads.
- **OpenGL 1.2.** Batch DOS dithered sky and polygon fills and keep small textures such as the DOS palette
  lookup at full colour precision.
- **Blade Splint.** Hide the inactive effect pool so its flame sprite no longer appears in the crossroads.
- **Aquiline Fire.** Draw Wolf Clan decals clear of the crashed dropship's hull so they remain visible.

## v1.1.53 (2026-11-22)

- **Cockpit.** Ctrl+Z resets zoom to 1× and holds it there until the reset key is released. Looking down in
  the Mad Dog no longer exposes the leg panels.
- **Satellite View and target display.** Destroyed structures show as solid black silhouettes. Satellite View
  uses the ground colour of the current renderer. Selected buildings and their attachments share a blue wireframe.
- **Light amplification.** Palette fades update HUD textures when they are drawn and skip redundant DOS world
  palette uploads.
- **Aquiline Fire.** The crashed Wolf dropship has its flashing wing light. Destroying it sends five separate
  fragments and four smaller chunks flying.
- **Combat.** Titanium textures darken on damaged limbs. DOS heat override uses the current frame's whole ticks
  for its cook-off roll.

## v1.1.52 (2026-11-22)

- **DOS cockpit displays.** The rear view stays level as the pilot looks up or down, and the down view looks
  straight down from the mech's centre. The weapon camera follows the missile's position in whole centimetres.
  The target wireframe uses the original integer projection, and off-screen markers handle signed offsets safely.
- **DOS movement and audio.** The drive servo preserves its signed rounding residual. The cockpit speed readout
  includes sideways motion from collisions. Positional sounds use the original distance, volume, pan and delay.
- **DOS missiles.** A volley fired on the frame the lock appears stays unguided. The next volley can track.
  Guided missiles and PPC shots can prompt the selected enemy to dodge when the pilot is looking at it.

## v1.1.51 (2026-11-22)

- **Projectile flight:** Live shots continue below elevation zero until they hit something or expire.
  This fixes shots vanishing on their way to Golden Spade's shield generator and other low targets.
- **Mission sweep:** Recalculate aim from the final firing position and use world collision to find
  clearer firing angles and detect protected structures in the way. The sweep follows the shield's
  object hierarchy to attack its generator first. A stalled attack can be reported with
  `-no-fallback` without applying direct damage.

## v1.1.50 (2026-11-22)

- **DOS weapons:** Use the original DOS projectile lifetimes, launch intervals, cooldowns, damage, heat and
  ammunition capacities. LRM-15 volleys fire at the DOS cadence, SRMs stay in flight longer, and each LRM-5
  ammo bin holds 60 missiles. DOS AI weapon selection uses the original firing-roll divisor.
- **DOS mission objects:** Circling-object tasks now reproduce the original x86 fixed-point conversion when
  a speed or turn rate overflows. The DOS mission record BRO2SCN1 hit undefined behavior in this calculation.
- **Mission audit:** The headless sweep supports `-dos` and shares the game's edition setup, including
  DOS unit placement, terrain physics and weapon data.

## v1.1.49 (2026-11-22)

- **Jump jets:** Jets recharge during startup even when the jet key is held. The infinite-fuel cheat
  keeps movement prediction and steering active with a nearly empty tank. Player and AI jet flames and
  the player's jet sound now follow the controller's thrust state.
- **DOS comparison:** Added 144 cases that run the original DOS jump-jet controller beside the port
  and compare fuel, firing state and heat. The port's movement prediction is checked against the same firing state.

## v1.1.48 (2026-11-22)

- **Mission sweep:** Reports NetMech records as skipped when their original scene data calls for a network roster.
  The single-player sweep previously attempted to run those records with Instant Action lances. A playable mission
  that stalls or fails now produces a nonzero exit status.
- **Aquiline Fire sweep:** The scripted pilot tries a different firing angle and aim height when shots fail to
  damage a structure. It now destroys the dropship wreckage with projectiles and completes the mission without
  a forced kill in the 3D archive sweep.

## v1.1.47 (2026-11-22)

- **Mission launch with anti-aliasing:** The GPU backend selects a sample count supported by both the colour
  and depth buffers before warming up the mission pipelines. An 8× setting falls back on devices that do
  not support it, including the M4 Pro from the crash report.
- **CD soundtrack:** Mixed-mode CUE images use each track's sector size for the disc layout and audio offsets.
  This fixes shifted audio track starts when a disc contains 2048-byte data sectors and 2352-byte audio sectors.
- **Settings:** DOS filenames and the SC-55 ROM folder resolve case-insensitively, with their on-disk spelling.
  The settings writer returns an error if a write fails.
- **Tests:** `make check` builds the game on a clean checkout and accepts fixture paths with spaces.

## v1.1.46 (2026-11-22)

- **Configuration:** Saving settings keeps explicit asset paths alongside `game=` and preserves
  `textures_kind=3dfx`.
- **Cockpit MFDs:** Rear, Down, Weapon and Target Camera keep target brackets aligned in the main cockpit view.
  Target Camera fits the Target Wireframe border and shows only the selected mech or building at full detail
  against a black background.
- **Satellite View:** Powered-down units and units under roofs are hidden. The overhead dome and the unnamed
  hangar doors are also excluded, clearing stray shapes from the Velvet Hammer map.
- **Velvet Hammer:** The Falcon Nova and Mad Dog can shoot their own hangar doors under the existing mission
  orders. Mission completion can proceed when the audio device is unavailable, even if the mission has radio lines.

## v1.1.45 (2026-11-21)

- **GitHub release pages show the changelog.** Each release's notes are now this file's section for its tag; until
  now the release pages had no notes at all.

## v1.1.44 (2026-11-21)

- **Blade Splint: the helicopter's searchlight runs ahead of it, as in DOS.** The light pool hangs under the
  helicopter on a tiny backwards circle (1 cm across). DOS works that circle out in whole centimetres each frame and
  rounds the backwards step down to a full centimetre, so the pool creeps away from under the helicopter all mission
  long and ends up well in front of it. Checked by reading the helicopter's and the light's positions straight out of
  DOSBox's memory: the port now matches them to within a few metres. The helicopter's own flight path follows DOS more
  closely for the same reason (other circling objects too).

## v1.1.43 (2026-11-21)

Fixes from the latest bug report.

- **Blade Splint: the cars' headlight beams lie on the road.** The beam is a flat shape at road level. The roads are
  lifted 4 cm above the ground, and so were the cars' beams, so the two fought and the beam broke up into the road.
  Moving vehicles' ground-level parts now sit 8 cm up, above the roads.
- **Blade Splint: both of the helicopter's running lights stand out.** Since 1.1.42 only the light on your side did;
  the other was sunk into the hull, and the two swapped as the helicopter turned. The original draws polygons by
  their farthest corner, so both small lights end up over the hull's big faces. Both now draw in front of the hull.
- **Scorching Sand: turrets sit in the middle of the target display.** Turrets and doors have their centre at their
  base, but the port read that as "no centre given" and used 5.5 m, so the target display framed the space above the
  turret and drew it at the lower edge. Their centre is now their base, as in the data.

## v1.1.42 (2026-11-20)

Fixes from the latest bug report, each checked against the original DOS game in DOSBox.

- **Mission briefing: SITUATION opens its own page, as in the original.** The briefing page now shows only the
  orders. SITUATION opens a separate page with the BearNet text and the story, with EXIT to go back (and PREV PAGE /
  NEXT PAGE when it runs past one page). The port had put both on one scrolling page, with SITUATION jumping
  half-way down it. That was never intended; it had been that way since the first release.
- **Mission briefing text laid out as in DOS.** The briefing and situation text now use the original's thin font,
  its line breaks (no extra blank line after every line), its tab columns ("Codename:" / "Planet:" values line up)
  and its word wrap. The buttons are grey and turn white under the pointer. The mission's aftermath page uses the
  same text layout.
- **Blade Splint: the helicopters' running lights show.** Each light is a small cube set into the helicopter's hull.
  The original draws whole objects nearest-last, so the light on your side is drawn over the hull. The port's depth
  buffer hid most of it (the green light looked flat, the red one was missing). The light nearer you is now drawn
  in front of the hull, as in DOS.
- **Blade Splint: the cars' headlight housings stand out of the car.** They are boxes that reach out of the nose from
  inside it, listed after the body. The original draws an object's polygons in that order, so they show whole. The
  port showed only the part outside the body. Small pieces attached to a moving vehicle are now drawn over its body
  when they are on your side of it.
- **Sable Flame: the Falcon dropships aim at your torso.** Turrets and turret-class dropships now aim their pitch
  from their eye at your centre, not your feet. Aiming at your feet could put the shots into the ground in front of
  you.

## v1.1.41 (2026-11-20)

A fuller audit of the DOS look against the DOS MW2.EXE, closer to the one done for the Ghost Bear's Legacy port. Six
more emulated tests (16 in all, about 18,500 checks), and a frame-by-frame comparison with DOSBox across 16 missions.
docs/AUDIT_DOS.md lists what was checked, what turned up, and what still isn't covered. All changes are to the DOS
look; the 3D looks are unchanged.

- **Marooned: the city dome's struts show at any distance.** The original draws a scene's sky object (here the dome,
  its struts and windows) with no distance limit. The port hid a strut that crosses the sky from the start position.
- **Enemy AI, from the original's code:**
  - Flanking (manoeuvre 1) picks one of eight slots round its target, 150 m out, and units share the slots out as in
    the original. Manoeuvre 7 now picks a point round the unit itself, as in DOS.
  - The patrol torso sweep runs whether the unit moves or not, at the original's timing.
  - The jump checks use the original's view test, and a turning jump lasts until the landing.
  - A unit just given a target waits for its first fire decision as in the original, and its rules run in more states.
  - A dropship or flanking unit's slot is freed when it stops attacking.
  - When an enemy runs out of weapons and jumps, a second jump no longer follows. The original clears the flag for it.
  - A missile dodge always fires the left jet, as in the original.
  - A jump is cancelled only by a target off to one side of the torso's twist limit, as in the original.
  - The missile warning reaches a unit that isn't attacking yet. Its dodge waits for the next manoeuvre.
- **Turret, dropship and mech aim:** the torso aim moves in the original's steps (1024ths of 180 degrees across, of 60
  up and down).
- **Missile lock:**
  - The timed lock takes the original's 364 ticks (it was 362).
  - A computer pilot of skill up to 3 can also lock at once when it fires a guided weapon, as in the original.
- **Moving scenery:** path-following objects spin and circle at the DOS engine's clock.

## v1.1.40 (2026-11-20)

Fixes from the latest bug report (on 1.1.37). Each one was checked against the original DOS MW2.EXE running in DOSBox.

- **Wolf 3: the cars' headlight beams show.** A car carries its headlight beam on the road surface. In the port's
  depth buffer the road hid it. The beam, and a car's underside, now sit 4 cm above the road.
- **Wolf 3: the cars' yellow headlamps no longer sink into the car.** The lamps sit about a centimetre in front of the
  nose, so the two fought in the depth buffer from some angles. Flat details lying on another face of a moving vehicle
  now stand 3 cm out from it.
- **Wolf 3: roof lights.**
  - They now go out of view with the rest of the scene, at the planet's view distance. Before, you could see them
    across the whole map before the buildings.
  - They are now pinpricks: one pixel of the DOS look's 640 x 480 screen, at any distance. Before, they were 1.2 m
    squares.
- **Sable Flame: the Sensor Array Dome's wireframe is grey.** The DOS models' outline colour was read from the wrong
  bits of the colour word, which made the dome red.
- **Sable Flame: the dome appears at the view distance.** Outlines are now culled like everything else, so the dome
  shows from about 900 m to 1 km, as in DOS, not from 1.3 km and beyond.
- **Sable Flame: the Falcon dropships hit what they aim at.** A dropship's eye, where its aim starts, sits 17 m out on
  its nose. It aimed from its centre, so the shots passed beside you, left or right. Turrets and dropships now aim
  from their eye.
- **Radar:**
  - The view cone's arms reach the circle on wide screens. Their ends were worked out with the whole window's aspect,
    which squashed them short of the circle.
  - While your mech powers up, the radar now uses its normal colours. Before, the circle and arms were a brighter yellow
    until the mech came online.
- **Abort Mission ejects you, as in the original.** The menu's Abort is the eject command: "Ejecting.", the camera
  rising and spinning over your mech, "Mission failed.", then "Press any key to exit...". The port had ended the
  mission at once with a plain fade to black.
- **Shell: no mouse pointer over the movies.** The pointer is hidden while an SMK movie plays and comes back after it.

## v1.1.39 (2026-11-20)

A full emulated comparison of the DOS look's sim against the DOS MW2.EXE, done the way the Ghost Bear's Legacy port
did its own. The original routines run in an x86 emulator next to the port's code on the same inputs (ten tests,
about 20,000 checks: heat, heat sinking, override roll, nav steering, leg turning, servos, turret twist, collision
damage and manoeuvre timings). The tools are in tools/audit, with the results in docs/AUDIT_DOS.md. Two differences
turned up, both now fixed for the DOS look:

- **Heat on Hard in cold weather:** below -30 degrees your heat sinks now shed heat at MW2.EXE's rate (67 in 16.16
  fixed point per sink a tick), not the 3D-card edition's 67.5. That is under 1 % slower.
- **Leg turning while reversing fast:** MW2.EXE limits the speed term of the leg turn only going forward. Reversing
  faster than 80 km/h, the legs now turn less, and past 90 km/h they turn the other way, as in the original. The port
  had treated fast reversing like 80 km/h.

## v1.1.38 (2026-11-20)

Fixes from the Ghost Bear's Legacy port. GBL runs on the same DOS engine. Its port tested GBL's MW2.EXE routines
under emulation and against DOSBox. Each fix below was checked in MechWarrior 2's own DOS MW2.EXE before it went in.
Some of GBL's fixes turned out to be GBL-only and were left out: the -100 degree heat tier, the distant-sound fade,
the CT hit spread, the vehicles' manoeuvres and the cheat codes.

Unless noted, these apply to the DOS look. The 3D looks keep the 3D-card edition's rules.

- **Leg turning eases in and out.** The legs turn through a servo, about 0.3 s each way, for you and the enemy
  (MW2.EXE servo +0x34, T 54 ticks). Before, a turn started and stopped at once. Computer-run units no longer turn
  on the spot. Nothing turns its legs in mid-air without jump jets.
- **Turrets:**
  - They aim at the original's slower rate: 0.8 s on both axes. Their gun tilt had been four times too quick.
  - A turret that can turn all the way round now turns the short way when you circle behind it.
  - Mechs' torso servos use the DOS timings (0.6 s / 0.2 s at 182 Hz).
- **Enemy manoeuvres:**
  - Every manoeuvre's timing is the DOS edition's (182 Hz clock).
  - An enemy backs off a contact only when it isn't already reversing or landing from a jump.
  - It attacks a building or nav point with its plain pattern.
  - A dodge (manoeuvre 11) uses the jet the original picks, from the side the shot came from.
  - Aircraft circle their target 100 m out (manoeuvre 12), dropships use the flanking slots, and other vehicles
    charge straight at you. Elementals use their jumping table. Before, every unit used the mechs' table.
  - Your own missiles and PPCs never make an enemy dodge. Only computer-run pilots' shots trigger a dodge
    (MW2.EXE 0x2e450).
- **Heat:** overriding a shutdown at high heat now risks an ammunition explosion about once every 1.5 minutes, as
  the DOS edition rolls it. The port had used the 3D-card edition's rate, 14 times higher.
- **Ammunition explosions:** an enemy mech whose ammunition explodes is out of the fight at once (MW2.EXE 0x25c7d).
  Before, that only happened with automatic ejection on.
- **Collisions:** ramming and landing on another mech do the DOS damage. The speed is measured the DOS way. Landing
  on a heavier mech's head does 4 x its tonnage ratio, not 2 x. The struck side is worked out from the torso's facing.
- **MASC** boosts speed only while your mech is striding: not standing still or with the jets firing. "MASC" now
  shows left of the kph readout while it is engaged.
- **Damage display:** a location turns yellow and red by its armour and internal structure together, as the
  original works it out (MW2.EXE 0x2f611). It no longer goes red while the structure is still whole. The same levels
  colour the target display and image enhancement.
- **HUD:**
  - When both message lines are busy, a new message replaces the one that would stay up longer. Toggling the
    autopilot no longer wipes "MASC engaged."
  - The heat bar always reads "Heat": the DOS edition has no "Shutdown..." or "Overridden" label.
- **Missile camera (F10 / F9), all looks:** it follows your newest missile. Before, a laser or gun shot fired after
  the missile left it nothing to follow.
- **Flee to DOS** from the in-mission menu sets off your mech's self-destruct, as the DOS edition does. The game
  closes once the mission has ended.
- **Sound:** object loops (machinery, fans) play on their own channels (MW2.EXE 0x40e90). They no longer use up the
  eight channels weapons and footsteps need.
- **Hall of Honor:** pilots with equal rank, honor and missions are listed in the order the original's own sort puts
  them (Watcom's qsort, MW2SHELL.EXE 0x48dc1).
- **All looks:**
  - The fade from black at the start of a mission lasts its full 2 seconds at any frame rate. At 144 fps it had been
    over almost at once.
  - Slow first frames no longer make the start-up jump ahead.
  - The graphics pipelines are built while the drop screen is up, so a new install's first mission doesn't stall.
    A Direct3D 12 driver that can't run the game's shaders now falls back to Vulkan instead of stopping the game.

## v1.1.37 (2026-11-20)

- **Re-release: the GitHub v1.1.36 was built from v1.1.29's sources.** The v1.1.36 commit on GitHub had the
  v1.1.29 files in it, probably because an old extracted folder was copied over the repository. So the v1.1.36
  downloads had none of the fixes from v1.1.30 to v1.1.36: the shell sounds stopping when you leave a screen
  (the title's fire loop), the map viewer, the LOD cap and the rest. This release has them all. No game changes
  beyond v1.1.36.
- Tests: `MW2_SHELL_PUSH` (scripted clicks for a shell running with a window) and a stop entry in the sound log, used to
  confirm that the title's fire loop stops on leaving the title.

## v1.1.36 (2026-11-20)

- **Level-of-detail distances capped at the original's largest screen.** The engine scales its level-of-detail
  distances with the screen size. The original's largest is DOS's 1024 x 768, where mechs switch to simpler
  models at 115 m, 272 m and 720 m. The port kept scaling above that: at 1440 lines a mech kept its second model
  out to 510 m, where DOS already shows its third (user report: DOS at 442 m against the port at 445 m). Larger
  windows now keep the 1024 x 768 distances; smaller ones still scale down as the original does.
- **DOS look: the horizon glow in missions without a horizon record.** Seven missions (Scorching Sand, Trial 1,
  Trial 2, Trial 3, Golden Spade, Trial 4, Arkham Bridge) have no HRZM record. The original then draws its default
  band, 36 lines at 320 wide, graduated from the horizon colour up into the sky. The port drew no band there, so the
  sky was one flat dark colour. Scorching Sand's dusk and pre-dawn skies now glow at the horizon.

## v1.1.35 (2026-11-20)

- **Shell sounds stop when you leave a screen.** The Clan Hall's ambience used to carry on into the Ready Room, the
  Register and cadet training. The title screen's fire loop carried on into the intro, the Register and the Trials
  of Grievance. Each screen's sounds now stop when you leave it, as in the original.
- **Jade Falcon Clan Hall ambience.** The Falcon hall's ambience is the sound track of its ball clip (AJFBALL), looped
  with the clip; it now plays. (The Wolf hall keeps its DATABASE ambience.)
- **Shell at 1920 x 1080: no more black bars on all four sides.** The 640 x 480 shell was only scaled by whole
  numbers, which gave 1280 x 960 on a 1080-line screen. It now fills the height at 4:3 and stays sharp: SDL 3.4's
  pixel-art scaling keeps every pixel the same size. In full screen the mouse pointer is kept on the picture instead
  of going behind the side bars.
- **AI can no longer shoot through hills and mesas.** The AI's line of sight only tested buildings, not the large
  terrain parts (the mesas, ridges and ice shelves). On Burning Chrome, the Mad Dog's and Summoner's LRMs and the turret
  on the ledge fired through rock. Those parts now block line of sight.
- **Sable Falcon dropship turrets aim down.** Turrets and dropship guns worked out their aim from their base, not
  from their gun height. Turrets high on the dropship couldn't depress their guns at a mech close by. They now can.
- **Scorching Sand: Jenners brake their drop with jump jets.** An AI mech with jump jets falling more than 2 m now
  fires its jets to slow its fall, instead of dropping off the mesa at full speed.
- **Wolf 3: the cars' roof lights blink.** Light bars are single-point polygons that cycle their colours; the
  renderer skipped polygons with fewer than three corners. They now draw as small lit dots.
- **Sable Flame: the Sensor Array Dome is see-through in the DOS look.** The DOS models' outline polygons (colour
  type 2) were filled in solid; they are now drawn as outlines, as in the 3D looks, so you can see into the dome and
  through it.
- **Satellite view:**
  - Fires drew as black lines in the DOS look. They now show their flames.
  - Lowering the range with a target outside the map left a red dot on your own mech. The target's marker is now
    placed at the edge of the map, in its direction.
- **Target display: turrets centred.** Scorching Sand's turrets sat at the bottom edge of the target MFD; turrets are
  now framed on their own height.
- **Light amplification: frame rate.** The palette table was uploaded to the GPU every frame while the fade or light
  amp was active. It is now uploaded only when it changes.

## v1.1.34 (2026-11-19)

- **Windows: stripped executables, after an antivirus false positive.** One scanner of 71 on VirusTotal (Microsoft
  Defender's machine-learning verdict `Program:Win32/Wacapew.C!ml`) flagged v1.1.33's `mw2.exe`. The port is not
  malicious; that verdict is a heuristic score that new, unsigned programs often trip. The build had shipped with
  its debugging data left in:
  - the DWARF sections, which have odd names like `/4` and `/19` that scanners tag as "obfuscated";
  - a 1.5 MB symbol table after the code, which they tag as an "overlay".

  The Windows `mw2.exe` (64-bit and legacy) and `mapview.exe` are now stripped. `mw2.exe` drops from 4.9 MB to
  3.0 MB, with no overlay and only the standard sections. Nothing else changes.

## v1.1.33 (2026-11-17)

- **Map viewer: export to Blender.** New keys in the map viewer:
  - **X** exports the selected building or unit as a glTF 2.0 file (.glb). A building comes with its child parts and
    its destroyed variant; a unit comes in its rest pose.
  - **Shift+X** exports the whole map as one .glb. It holds the world, the destroyed variants (in their own group),
    the units on the ground, the nav points (as named empties) and the ground.
  - **T** exports the mission's textures as PNG, with the animated slots' frames and the scrub bitmaps.

  Files go to the game folder's `exports/<SCENE>/`. Every .glb opens in Blender and passes the Khronos glTF
  validator. Every object and material keeps the game's names (record, OBJ node, model, texture slot) in its glTF
  extras, so edited models can later be matched back to the game; loading mods into the port is a later step
  (README "Map viewer").
- **Map viewer: units stand on the ground.** The units were drawn at their spawn records' height, the Stormcrow on
  Wolf 3 50 m up; they now stand on the ground under them, as the simulation puts them. Clicking now picks the
  polygon under the pointer, so tall buildings and the towers behind units can be selected.

## v1.1.32 (2026-11-17)

- **New: the map viewer** (`mapview`; README "Map viewer"). A separate program in the Windows, Linux and macOS
  downloads (macOS: `MW2 Map Viewer.app`) that shows every mission map (campaigns, training, Instant Action) in the 3D editions' look:
  - What it shows: the world as it stands at the start (destroyed variants hidden, the scrub patch, the fire cards
    animated), every star's units on the ground, the nav points and the mission boundary.
  - Two views: a free-flying camera, and a map straight down with north up.
  - Clicking an object, unit or nav point shows its mission data: the record and OBJ node, position and size, a
    building's name, side and hit points; a unit's loadout, group, state table, side, pilot level and alert ranges.
  - It is read-only, uses the game's own folder (mw2port.cfg), and needs the `3d/` files.

## v1.1.31 (2026-11-17)

From a playtest of Wolf Trial 1.

- **Trials never promoted the pilot, and the aftermath read "the rank of 0".** Two faults:
  - **No promotion.** The original raises the pilot's rank title after a won trial (MW2SHELL 0x1000f0d5, added at
    0x1000f3a2): one step per primary objective completed, capped at Khan. It only does this when the mission is a
    trial in the campaign table, heat tracking is on, and none of unlimited ammo, invulnerability or no collision
    damage is set (0x1000dd00). The port never promoted, so every pilot stayed Mechwarrior.
  - **Text codes not replaced.** The trial aftermath texts use the shell's codes (0x10002f00):
    - `\r0` / `\r1` / `\r2`: the rank title, plus 0 / 1 / 2;
    - `\h`: the pilot's honor;
    - `\q`: the debriefing's objectives table.
    The port dropped the backslash and printed the "0". These pages, and the briefings, now show the new rank (Trial 1:
    "Star Commander"), the objectives and the career honor.
- **A mech with a leg shot off could still turn on the spot.** Losing the first leg stopped it walking, but its legs
  kept turning, so it came about to face you wherever you went. Now a legged mech, AI or player, only twists its torso
  within its limits, so you can circle behind it. A turn on the jump jets still works, and Feet-to-Torso does nothing
  with a leg gone. Reported against the original; the engine's rule was not traced.

## v1.1.30 (2026-11-17)

From a follow-up to the v1.1.24 feedback list.

- **Satellite view: enemy buildings were shaded like the ground, not outlined in red.** v1.1.24's satellite view
  colours a structure by its side only when its object's type word has bit 0x200. The engine sets that bit at load on
  each object a GT (thing) record claims. The OBJ records themselves carry 0 or 0xc0, and the port never set the bit,
  so no building ever matched. The port now goes by the GT link: a thing's object is drawn black with its edges in
  its side's colour (enemy red, friendly green, unaligned grey). Seen on Wolf mission 3 (TEAL).

## v1.1.29 (2026-11-17)

From a GitHub report.

- **Satellite view: your mech drawn under a hill.** The view sorted whole objects by their highest point, so a hill
  taller than your mech covered it as you climbed its side. Polygons are now drawn one at a time, lowest first, and
  units always over the ground: seen from straight above, nothing stands over a mech on any map.
- **Falcon mechs wore the Wolf insignia at a distance** (Wolf mission 2's Stormcrow and every other enemy). The
  low-detail copies of a mech take its insignia from the mech's own parts, which were never given their star's
  value. They are now.
- **Mission Briefing clip played full screen.** Like the Archive's holoprojector in v1.1.24, the Ready Room's
  briefing clip now plays in the room at its own place (awobrief / ajfbrief), then the briefing opens.
- **Clip sounds in the shell.** The original plays every clip's own soundtrack. The port dropped it for clips played
  in place, so the holoprojector lost its chime (the "accessing" voice was already there). The holoprojector,
  briefing and Mech Lab holotable clips now play their sound.
- **Ambient sound in the Wolf clan hall and the Cadet Training room.** The hall loops DATABASE sound 0x4f; the
  training room loops 0x4c once its menu panel is in (both at the original's volume 0x32, from the Windows 95 shell).
  The Jade Falcon hall has no ambient loop in the original.
- **Levels of detail now follow the screen resolution.** The engine scales its level-of-detail distances with the
  view's size in pixels (m_detailScale = half-width × fov / 160). The port used the 640 × 480 distances at every
  size, so mechs dropped to their first low-detail model at 72 m. At 1080 lines the switches are now at 162 m,
  382 m and 1 km (2.25× the old distances), at 1440 lines 3×.
- **Trial 1: the second star woke for missiles passing over it.** The port treated the player as attacking whatever
  it had targeted as soon as it fired. The original counts the player as attacking a unit only once a shot hits it
  (RecordAttack on a hit), so a near miss no longer wakes a unit; a hit still does.
- **Sable Flame: the dropships woke at 750 m with "Enemy power-up detected".** Two fixes:
  - A resting unit (a hold node) now runs its rest rule, as the engine does for every AI unit. The rest rule wakes
    it when the player comes within its rest-alert range: 1 km for these dropships. The port had run no rules for a
    powered-down unit, so resting units woke only on their star's next node. This applies in every mission.
  - "Enemy power-up detected" is posted by the mech controller's power-up. Turrets and the turret-class dropships
    power up through the artillery controller, which posts nothing, so they no longer trigger it.
## v1.1.28 (2026-11-16)

- **"Flee to ..." names the system you're on.** The main menu said FLEE TO DOS (from the DOS shell) and the in-game
  menu said Flee to Windows (from the Windows 95 game). Both now say Windows, macOS or Linux, by build (Mac OS on the
  classic Mac build).

## v1.1.27 (2026-11-16)

After v1.1.26, every mission was checked for the same kinds of fault, not only the ones players reported: all 59
scenes (campaign, trials, training, Instant Action). The checks were the objective sweep, in which a scripted player
completes every objective (all 59 missions can be won, DOS data), and a new static audit run on both the DOS and the
3D data, `make audit_missions`. The audit looks for units placed far from their group or outside the mission boundary,
objects drawn at the map origin, destroyed variants shown early, and units left floating or underground once the
simulation settles. The v1.1.26 fixes covered what it found in the data. One more fault came from v1.1.24's turret
change:

- **Doors, aircraft and dropships no longer turn the way turrets do.** v1.1.24 made each unit's first two THNG nodes
  its torso and its pitch object, so turrets would turn. The engine does that only for the unit classes that use its
  mech or artillery controller. Doors (class 7) have their own controller, and their animation was being overridden.
  Where a model's torso and pitch objects are the same node (aircraft, dropships, the Tarantula), the engine applies
  the pitch first and the torso last, so the torso's rotation wins. The port had been adding both.

What the audit flagged but matches the original data:
- **Trial and starting-lance drops:** some trial opponents and lancemates start up to 46 m in the air and drop in at
  the start, as their start points place them.
- **Overlapping Summoners in Blade Splint, DOS look:** the DOS archive's "star" formation has only two follower
  positions (its other slots are 0,0), so the fourth Summoner of its group starts inside the leader. The 3D archives'
  "star" has six.
- **Aerospace and dropship units start outside the boundary:** they fly in.

## v1.1.26 (2026-11-16)

From a GitHub report on Burning Chrome (Wolf mission 7) and the Mech Lab. The first two were older than v1.1.24, not
caused by it; checking them turned up the same faults in other missions.

- **A wrecked dropship stood in the middle of Burning Chrome; you could walk and shoot through it.** A destructible
  object comes in two versions: intact, and the destroyed variant that replaces it when it is destroyed. The engine
  does not create the destroyed variant until then. The port only hid destroyed variants whose models are named SA*,
  so others were drawn from the start. This mission's dropship wreck and three crashed Aerotech fighters stood at the
  map centre. Destroyed variants (and everything attached to them) are now hidden until the swap, whatever they are
  called. Across the 32 campaign missions this hides 413 such pieces. Most are rubble inside the intact buildings.
  The rest are stray wrecks: dropship wrecks in 15 missions (most at the map centre or inside the landed dropship),
  crashed fighters, and wrecked cars at the map centre in Blade Splint (Wolf 3).
- **Four of Burning Chrome's turrets stood hundreds of metres from where they belong, one beyond the ice wall.** A
  formation's first slot is the leader's own, and the engine places every other slot relative to it. The stock
  formations have the leader at 0,0, but a mission can define its own, and Burning Chrome's turret formation gives
  map coordinates. The port ignored the leader's slot, so the followers stood at the leader's position plus the
  map coordinates. Fixed; this also moves turrets in Scorching Sand (Wolf 8, which were 2.6 km out) and Golden
  Spade (Wolf 15).
- **Mech Lab: switching to Endo Steel added the criticals but saved no weight.** The weight only counted Endo Steel
  once its 7 slots were assigned. It now counts as soon as it is chosen, and Ferro-Fibrous armour the same.
- **A weapon destroyed by a critical hit showed red** (as though recycling) instead of dark in the weapon list. The
  list now follows the engine: a destroyed slot is dark whatever else is true of it.

## v1.1.25 (2026-11-15)

- **Music from the original CD in a drive.** Put the disc in any drive (USB included) and the game reads the music
  digitally while it plays, with the disc's own table of contents: Windows XP and newer, Linux and macOS (the classic
  Mac build excepted). It is the last place the game looks, after ripped tracks and a BIN/CUE image. `MW2_CD_DRIVE`
  or `music=cd:E:` picks a drive. A reader thread stays about 3 s ahead of the music; when the game jumps to another
  track, the music waits for the drive to seek, as the original did.
- **BIN/CUE images: more places to put them.** If `cd=` names a disc image file, the game also looks for the `.cue`
  in that file's folder. The README now lists where the files go.
- `cdtool render` waits for a drive that is still reading ahead instead of stopping early.

## v1.1.24 (2026-11-15)

From a long feedback list on GitHub.

- **Sable Flame: groups, power-up order, radar, dropship logos.** The mission's MTBL tables were read by their order in
  the file, not by the table number each one carries. In SABL the two differ, so stars were spawned from the wrong
  tables. This caused the 3-2-3 groups (should be 2-2-4), groups waking in the wrong order and showing on radar early,
  the third group chasing the dropship, and Falcon dropships showing the Wolf insignia. Tables are now looked up by
  number.
- **Sable Flame: the sensor dome was opaque.** Its polygons are colour type 2, which the engine draws as outlines, not
  fills. In the 3D looks those polygons are now drawn as thin unlit lines in their palette colour.
- **Turrets did not turn (Wolf 2, Sable Flame dropships).** Turrets aim with two nodes, twist and pitch, named by the
  model's THNG chunks. The port only turned the twist node of mechs. Both nodes now follow the unit's aim.
- **Wolf Trial 1: the mech pairs started late.** The trial's player record is `jennstar`, not `UserStar`. The port
  matched the player's star by name, so the trial's logic never saw the player. The player's record is now found by
  the record that holds the player's start position.
- **Satellite view (radar mode 2) redone from the engine's map view.** Terrain is shaded by height. Units and buildings
  are drawn black with outlines in their side's colour (your mech included; buildings red). Shots are yellow lines,
  and fires and explosions show as their sprites. The reticle and target brackets are no longer drawn over it.
- **Ctrl+Up / Ctrl+Down looked the wrong way.** The pilot's look now uses the engine's sign: Ctrl+Up looks down, as
  in the original.
- **The reticle felt "floaty".** The view now follows half the torso pitch, as the engine does, while the reticle is
  projected along the weapons' full aim.
- **F5-F8 (lower display).** Each key now shows its display, and pressing it again clears the display, as in the
  original. The MFD cycle key uses the same modes.
- **Zoom (Z) hid the cockpit.** The cockpit frame now stays drawn while zoomed.
- **Light amplification dropped frames when turned on.** Repainting the HUD for the new palette took about 35 ms. The
  readings are now cached per sprite and prepared at mission start, which brings this to about 1 ms.
- **A red line beside the target brackets.** HUD sprites now clamp at their edges instead of wrapping.
- **Visited nav points now dim** in the target display, with the engine's visited emblem and colour.
- **Helicopter rotor missing in the target display.** The wireframe of a building or vehicle now includes its child
  parts (the fuselage and the parts in their own colours).
- **Weapon hits on buildings** now show the structure hit effect instead of the ground splash.
- **Menu cursor.** The shell now draws the game's own cursor (DATABASE.MW2 shape) instead of the system pointer.
- **Holoprojector.** In the clan hall, ARCHIVE now plays the holoprojector clip in place on the projector, as the
  original does, before opening the archive.
- **Original CD audio.** Besides FLAC / MP3 / WAV rips, the music now plays from a BIN/CUE image of the CD (table of
  contents from the cue sheet, pregaps included) and from AIFF tracks (as macOS shows an audio CD's tracks). A cue in
  `music/`, `cd/` or the game folder is found when there are no ripped tracks. Playing a physical drive is not
  supported. See "CD music" in the README.

## v1.1.23 (2026-11-15)

- **PPC ground hits sometimes showed a black square (TEXTURES TITANIUM, reported on GitHub).** A PPC that hits the
  ground plays a 28-frame blue explosion, A9EXP401-428. The Titanium archive stores frames 423-432 as type 0: no alpha
  channel, a blue cloud on solid black. The port took the Titanium frame whenever the archive had one, so the last six
  frames of the explosion were drawn as an opaque black card. Effect frames of type 0 now fall back to the 3D archive's
  frame of the same name, as the frames Titanium lacks already did. In the 3D archive those frames are fully
  transparent, so the explosion fades out as it does in the Win95 editions. The other looks were not affected.

## v1.1.22 (2026-11-15)

- **Jade Falcon mission 3 (Mirror Cage): the dropship could not be hit.** Reported on GitHub: the lasers passed
  straight through it. The dropship is a unit, TURRETE, whose model hangs its hull 93 m off the unit's position (the
  skeleton's OBJ 1: -8382, 1805, 4020). The model is drawn there, and the engine tests a shot against the pieces where
  they are. The port first culled units whose position was more than 20 m from the shot's path, so the hull was never
  tested. The cull now reaches as far as the unit's pieces do. TURRETE is the only unit model built this way.
- **Flickering ground with TEXTURES TITANIUM (same mission, reported on GitHub).** The Titanium terrain tiles have flat
  polygons lying on the ground plane, and they fought the ground fill in the depth buffer as the view moved. The original
  tiles have no such polygons. With Titanium textures the ground fill now writes no depth, so the terrain drawn over it
  always wins. The Titanium engine draws the ground first and has no working depth test of its own.

## v1.1.21 (2026-11-14)

- **Steam Deck: launching a mission could drop back to the Steam UI.** Reported on GitHub; "Resume Game" brought the
  mission back. The shell and the simulation are two processes. The shell hid its window before the simulation opened
  its own, and in that moment the game had no visible window. Under gamescope (the Deck's game mode) that can count as
  the game closing. It happened only some of the time because it was a race. Under gamescope (GAMESCOPE_WAYLAND_DISPLAY
  set, or XDG_CURRENT_DESKTOP=gamescope) the shell's window now stays up, cleared to black, under the simulation's
  fullscreen window, and it is raised again when the mission ends. MW2_KEEP_SHELL_WINDOW=1 or 0 forces either way on
  any system. Elsewhere nothing changes.

## v1.1.20 (2026-11-14)

Checked against the demech2 decompilation of the Windows 95 1.1 and 3Dfx DLLs. It was used as a reference only; none
of its code is in the port.

- **Cheat codes corrected.** Three were wrong in v1.1.17:
  - **`flygirl`** gives a mech with no jump jets three, with a full tank and three times gravity's thrust. Its flag is
    read through the steering record, which a search for the address missed.
  - **`enolagay`** sets off a nuke at the target. The NUKE effect plays, and a blast grows 200 cm a tick out to 4 km
    over twice the effect's life. Every unit inside takes ticks / 16 on each location, the player too.
  - **`lairdo`** widens orders to all points to every unit on the player's side.
- **`gankem`** now counts the kill for the player.
- **`lemmy` added.** It is the 3D editions' code: invulnerability, unlimited ammo, no heat, jets and endless jet fuel at
  once.
- **`dorcs` is the programmers' easter egg.** It was not the VFX1 headset set-up. The full sequence plays:
  - the view breaks into blocks and back;
  - it collapses like an old TV switching off;
  - the two pictures fade in from the `VFX` folder;
  - the "MW2 Programmer Dorcs Page" menu of the 13 programmers opens, each with a page of notes.

  The pictures come from the BattlePack or Mercenaries disc. The texts are read from a Windows 95 `MW2.DLL` in the game
  folder (README, FOLDER_SETUP).
- **Fires heat mechs.** This was missing until now. With heat tracking on, a mech near a fire or smoke card gains heat,
  more the closer it is (HeatMechsNearFires, Win95 0x1006c362 / 3Dfx 0x10046e70). YELLSCN1's burning wreck adds about
  5 heat in 6 s standing in it.
- **Area damage distance.** The 3D editions measure it with the octagonal estimate, as the DOS edition does
  (ApproximateVectorLength, 3Dfx 0x10030330). The port had used the exact distance outside the DOS look.
- **High frame rate bugs.** ReMech2 lists missile self-hits in zero-length frames, jet refill and the overheat random
  table. The port was checked and is not affected by any of them (ASSUMPTIONS §30).

## v1.1.19 (2026-11-13)

- **Wolf mission 2 (Flame Tongue): the targets of opportunity were missing near Nav Gamma.** The camp there, a tent, a
  radar, trucks and a 'Mech loader, is the briefing's tertiary objective. The port stood it at the map's origin, far
  outside the area you play in. The camp is in ORANARE4, which ORANMA03 includes with no BLKX placement of its own. The
  engine then places the camp where its includer is: ORANWLD1 puts ORANMA03 at (320000, -75000). The port only placed a
  record that had its own BLKX. Now an included record without one takes its includer's placement. Across every
  mission and every edition's archive, this is the only record affected.

## v1.1.18 (2026-11-13)

- **Group fire fired the wrong weapons.** Reported on GitHub: with group fire on, the trigger did not fire the weapons
  you expected, and missiles fired without their group being chosen. The port kept its own "current group". It started
  at group 1 and changed only with NEXT_WEAPON_GROUP, so the trigger fired group 1 whichever weapon was selected. Group 1
  is where every weapon starts, so moving lasers to group 2 left the missiles firing.
- **The original has no separate current group** (Win95 MW2.DLL 0x1005dec0 / 0x1005f3c8). In group fire the trigger
  becomes FIRE_WEAPON_GROUP and fires the selected weapon's group. The port now does the same:
  - **Trigger with group fire on, and FIRE_WEAPON_GROUP (;):** fire the group the selected (boxed) weapon is in.
  - **weapon_fire_group_1..3 (NumLock, keypad /, keypad \*):** select a weapon in that group, keeping the selection if
    it is already there, then fire the group (0x1005eec3). An empty group fires nothing. The port used to fire
    everything when the current group was empty.
  - **NEXT_WEAPON_GROUP (') and weapon_cycle_group:** select the first weapon of the next group that has one
    (0x1005ed6b).

## v1.1.17 (2026-11-12)

- **The Windows 95 edition's cheat codes.** MW2.DLL keeps 21 codes, stored XOR 0x1a. In a mission, with Ctrl, Alt and
  Shift held, each key goes into a 15-character buffer, and the end of the buffer is compared with every code in turn
  (0x1004b930 / 0x1004b977 / 0x1004b9f3). The port does the same, with the original's messages. The codes and what they
  do are listed under "Cheat codes" in the README.
  - `blorb`, `cia` and `coldmiser` toggle the Combat Variables switches: invulnerability, unlimited ammo and heat
    tracking. They change the mission only. MW2DIF.CFG is not written.
  - `mightymouse`: jetting burns no fuel (0x10026f30).
  - `zmak`: the frame's time is divided by 4.
  - `meepmeep`: unlocks CRACK_MODE (Ctrl+Alt+F, action 0x92), which multiplies the frame's time by 8.
  - `gankem`: destroys the target.
  - `enolagay`: destroys the target with a blast. The port uses explosion 7 for the blast; the original's own effect
    (0x100620f2) is INFERRED.
  - `icanthackit`: every star succeeds.
  - `hangaround`: a decided mission does not end (0x1000ffa9), and the debug keys work.
  - `idkfa`: shows its message, then ejects (action 0x3b).
  - `xray`: the image enhancement view.
  - `front`: the rear view looks forward.
  - `tinkerbell`: free-eye mode. The port's free camera stands in for it.
  - `flygirl`, `dei`, `dorcs`, `lairdo` and `michelin` only show their messages. In MW2.DLL, `flygirl`'s flag is never
    read, `dorcs` starts the VFX1 headset set-up, `michelin` draws the debug collision spheres, and `lairdo` changes a
    unit search for the blimp.
  - Two rude words get "Freebirth vulgarity will not be tolerated!".

## v1.1.16 (2026-11-12)

- **Menu text over the in-game videos.** A screen's text queued before a video started was drawn over it, for example
  "WOLF CLAN HALL" from the main menu's hovered hotspot over the landing cinematic. Shell text is a layer above the
  picture, and it was not cleared when the video took over. The text layer is now emptied as a video starts. This
  covers the landing, ending, registration and briefing clips and the intro.

## v1.1.15 (2026-11-11)

- **A classic Mac OS build - ALPHA.** A PowerPC Carbon application for Mac OS 9 with CarbonLib and Mac OS X
  10.1-10.4, built with Retro68 (`platform/carbon/`, docs/CARBON.md). It is the same game code with a small SDL3 subset
  over the Mac Toolbox (windows, AGL, the Sound Manager, the File Manager) and the OpenGL 1.2 renderer. The floor is an
  ATI Rage 128: 800 x 600 with 8 MB of video memory, 1024 x 768 with 16 MB. It has 16-bit textures, no SC-55 or MT-32
  emulation, and QuickTime's synthesizer as the fallback menu music. **It has had almost no testing on real
  hardware.** It builds with Retro68 (checked), and its shared code runs on Linux with an EGL stand-in for the Mac layer; treat it as alpha.
  The shared files change only inside `#ifdef MW2_CLASSIC_MAC`, plus `gus_song_open_sink` in `src/gusmid.c`, which the
  other builds don't call. The other builds are unchanged.
- GitHub Actions builds it on every tagged release (`build-classic-mac`, in Retro68's published toolchain image) as
  `MW2-Port-<tag>-classic-mac-ppc-ALPHA.zip`. While the build is new, that job is allowed to fail without holding up
  the other downloads.

## v1.1.14 (2026-11-11)

- **The nav marker and target brackets slid around in the external view.** The 3D looks projected the marker with the
  torso's yaw. The external camera (mode 1) turns after the mech through its servos and looks down at it, so while
  you turned or aimed, the marker left the nav point and moved with the aim. DOSBox keeps it on the point. The
  marker, brackets and off-screen arrows are now projected through the view as drawn: its eye, yaw and pitch. In the
  cockpit nothing changes, except that glances now keep them on the point too. The DOS look already used its own
  projection.

## v1.1.13 (2026-11-09)

- **The player's mech wore the Clan Wolf crest on Jade Falcon missions.** Every unit's insignia (and camouflage) slot
  is offset by its star's STAR value (entry +0 of its table; engine 0x10042000): the 3D editions' slot 0x114 is the
  Wolf crest and 0x115 the Jade Falcon's. The port gave the lancemates and enemies their star's value, but always 0 to
  the player. On the Jade Falcon missions the player's star has value 1 (PINK, GREE, ...). The player's mech now takes
  its own star's value (msim `player_tex`), as every other unit does. This also moves the player's camouflage to its
  star's set, as for the other units.
- **The DOS look drew every unit's crest from slot 0x14, the Wolf.** The DOS decals (colour 0x7814) now add the star
  value too; the DOS texture map holds the crests in the same order. INFERRED: MW2.EXE itself was not available to
  trace. The Mercenaries DOS sim, the same engine, adds the star value (its 0x62bf6 / 0x62e74).

## v1.1.12 (2026-11-09)

- KNOWN_ISSUES.md: the S3 VIRGE items are dropped. The texture-cache eviction and the linear alpha blend can't be
  checked without the real card, so they won't be done. ASSUMPTIONS.md records them as not to be done. No code
  changes.

## v1.1.11 (2026-11-06)

- **The global menu (Esc / right click) showed the screen's text through its panel.** This was seen over the
  briefing. The port draws text as a sharp layer above the 640x480 picture. The original draws its panel into the
  frame over the text, so the text stays visible beside the panel and is hidden under it. Before, the port hid only text
  lying wholly inside the panel. A line crossing it was drawn in full, over the menu. Each area drawn over earlier text
  (the menu's panel, a dialog's box) is now a hole in the text layer: earlier text is clipped to outside it. This
  applies to both renderers and the legacy build. Test hook: `MW2_SHELL_MENU_LIVE=2` with `MW2_SHELL_GRAB`.
- **Black flames with the Titanium textures.** The Titanium archive's effect cards (FIR*, SMO*, JET*, DEATH*) are
  colour kind 7 with light nibble 0xf (0x7fxx). They are the only Titanium models with that nibble. The port lit them
  like any textured polygon, so a fire card facing the eye took only the ambient and burned dark brown. They are now
  unlit, drawn with their texel as it is, as the 3D editions draw the same cards (0x8fxx, light 0xf unlit). INFERRED:
  the Titanium engine's own light-nibble rule is not traced.

## v1.1.10 (2026-11-06)

- FOLDER_SETUP.md: a section on the Windows 95 menu voices. It covers where the Windows 95 CD's `DATABASE.MW2` goes
  (`install/`), how to tell the two editions' files apart by size, two "Common mistakes" rows and a check command.
  No code changes.

## v1.1.9 (2026-11-06)

- **"MechWarrior 2... choose your clan" and "Report to cadet training"** come from the Windows 95 edition. Its
  DATABASE.MW2 is the DOS one plus two WAVs: 0x68 and 0x69. Its shell (MW2SHELL.DLL) plays them, and the port now
  does too when they are there:
  - **0x68 "MechWarrior 2... choose your clan"** plays at volume 0x78 when the main menu opens (0x10005200). The
    menu's background loop (0x4a) starts only after the line ends (0x10005342). It stops when you leave the menu.
  - **0x69 "Report to cadet training"** plays at volume 0x7f in the clan hall after the roster makes a new pilot. The
    roster sets a flag at 0x10018723 and the hall checks it at 0x100047eb. Wolf plays the line at once. Falcon plays it
    after its door clips (ajf8orl1 / ajf8orr1), which the port does not show, so the port plays it at once there too.
  - **To get them:** copy `DATABASE.MW2` from the root of the Windows 95 CD into your `install/` folder. The port
    reads `install/` first. The file is the DOS one with the two WAVs added; all its other entries are byte for byte
    the same. Without it, the menus behave as the DOS game.
- **v1.1.8's logo-clip sound on the main menu is removed.** Neither edition plays that clip's sound track.
- **Shell WAVs read their sample rate from the `fmt` chunk.** It was read from a fixed offset, which is wrong for
  0x68 / 0x69: they carry a LIST chunk first.

## v1.1.8 (2026-11-06)

- **The main menu said "A call to trial... justice by combat".** DATABASE 0x52 is the Trials of Grievance line, not
  "choose your clan". It plays again where the DOS shell plays it: once, on entering Trials of Grievance from the main
  menu (FUN_00029680). This reverts v1.1.7's move.
- **"MechWarrior 2... choose your clan" on the main menu.** No DATABASE sound holds this line. The main menu plays its
  logo clip (amwlogo1, FUN_00039ad0), and the port now plays that clip's own sound track once when the menu opens.
  INFERRED: the line is expected in that track, which has not been checked against the disc's file.
  `MW2_SMK_TRACE=1` logs the track's length when the menu opens.

## v1.1.7 (2026-11-06)

- **"MechWarrior... choose your clan" now plays on the main menu**, once each time the menu opens (DATABASE 0x52, volume
  0x1e). This is a PORT CHOICE made on players' reports. The DOS MW2SHELL.EXE plays the line on entering Trials of
  Grievance from the main menu instead (FUN_00029680), which v1.1.5 followed. Trials of Grievance no longer plays it.
- **The main menu's background loop is quieter.** It plays at the original's volume 0x1e, the voice's level (0x2a4c9),
  instead of half volume, which buried the line.

## v1.1.6 (2026-11-06)

- v1.1.5's notes corrected: the roster's line is "Register SibKo identity". No code changes.

## v1.1.5 (2026-11-06)

- **The menu voices were missing.** Both lines are DATABASE sounds that the original's shell plays. Traced in
  MW2SHELL.EXE:
  - **"MechWarrior... choose your clan"** (DATABASE 0x52) plays once, at volume 0x1e, when Trials of Grievance is
    entered from the main menu (FUN_00029680, 0x29763 / 0x29a2f: the previous screen 8). The port never played it.
  - **"Register SibKo identity"** (DATABASE 0x51) plays on entering the pilot roster (0x384f8). The port played it
    there, but reached the roster on its own only when no pilot was on file. The original keeps a "registered this
    session" flag in its main loop (0x36700). The main menu clears the flag and choosing a pilot in the roster sets it.
    A clan hall entered with the flag clear plays the registration clip and goes to the roster (FUN_0001dbe0). So every
    time a clan is chosen from the main menu, the clip and the line come first, as in the original. Starting the shell
    anywhere else, such as the return from a mission, keeps the pilot on file.

## v1.1.4 (2026-11-06)

- **Jade Falcon dropships wore the Clan Wolf crest** (the 3D editions' textures). The insignia slot is offset by a clan
  value (engine 0x10042000) that the port always left at 0, Wolf. World objects now add the player's clan: the
  campaign's or training's, or Instant Action's friendly clan. The shell passes it to the mission as `MW2_CLAN`. Mechs
  keep the insignia their star gives them. Which value the original uses is INFERRED from the crest the players
  expect; it is not traced.
- **A flat blue sky with Titanium textures** (reported on Vulkan and Direct3D 12). With the Titanium textures, the sky
  is the mission's SKYDOME object from the Titanium archive. When that archive has no SKYDOME, the port drew no sky,
  and only SKYGND.PAR's plain `sky=` colour showed. That happens with an `MW2.PRJ` that is not the 16-bit build's;
  the disc's 8-bit archive has no SKYDOME. The port now falls back to the mission's own cloud sky and logs:
  "titanium: no SKYDOME record ... is titanium= the 16-bit build's MW2.PRJ?". The reporter's exact cause is not
  confirmed.

## v1.1.3 (2026-11-03)

- **Roland SC-55 menu music** (Nuked SC-55 built in): the menus' General MIDI song set - the one the DOS game plays
  through Miles' MPU401.MDI on a Sound Canvas - on an emulated Roland SC-55, as a third music device beside the MT-32
  and the Gravis UltraSound. Bring your own ROM dumps: a `sc55/` folder in the game folder (or `sc55=`), with the file
  names Nuked SC-55 uses (SC-55mk2 v1.01: rom1.bin, rom2.bin, rom_sm.bin, waverom1.bin, waverom2.bin; SC-55: sc55_rom1.bin
  ... sc55_waverom3.bin; also the SC-55st, CM-300 / SCC-1, SCB-55, RLP-3237, SC-155). The model is recognised from the
  files. `menu_music=auto|mt32|sc55|gus` chooses the device; auto (the default) keeps the MT-32 first, then the SC-55,
  then the GUS - nothing changes for an existing setup. In the game: Combat Variables, the entry right of DIFFICULTY
  (MUSIC AUTO / MT-32 / SC-55 / GUS - the devices whose files are there), applied on leaving the screen: the song
  restarts on the chosen device. The emulator runs on its own thread a short queue ahead of the
  sound output and sleeps when no music plays. Not in the Windows legacy build. README "Roland SC-55 (optional)",
  FOLDER_SETUP.md.
- **Licence: the port is now GPL-2.0-or-later** (LICENSE; README "Licences"). The game data stays Activision's; the
  third-party components keep their licences (THIRD_PARTY.md). The release packages carry LICENSE.

## v1.1.2 (unreleased)

- **Movie looks** (a port presentation option): the full-screen movies (intro, landings, endings) can be shown as
  ORIGINAL (the default, unchanged), SMOOTH, SCANLINES, CRT or CURVED CRT, fitted 4:3 (default), FILL or STRETCH -
  Combat Variables (the FMV rows right of OBJECT DENSITY / CHUNKY EXPLOSIONS) or `videos=` / `video_fit=` in
  mw2port.cfg. The filtered looks are drawn at the window's real pixel size (the shell window now uses Retina / high
  pixel density pixels on macOS). Filters adapted from the Mercenaries fork (src/vidfx.c). README "Movie Options".
- **Legacy build for older PCs** (`MW2-Port-<tag>-windows-x86-legacy.zip`): 32-bit, Windows XP SP3 or newer, a
  Pentium 4 / Athlon 64 or newer, an OpenGL 1.2 graphics driver (GeForce 2, Radeon 7000, Intel GMA 900, Voodoo 3 and
  newer). The port is no longer 64-bit only. The game is the same; what differs underneath:
  - **OpenGL 1.2 renderer** (src/rb_gl12.c, src/rb_gl12_world.c; build with `make mw2 RB=gl12`): the renderer interface
    (src/rb.h) on OpenGL 1.2's fixed-function pipeline - the shaders' vertex stage on the CPU, their per-pixel steps as
    texture variants, a fog table texture, triangles split for the Matrox mip bands and cut along the DOS dither's
    iso-lines. Every look matches the normal renderer to within one level per pixel on average (docs/RENDERER_GL12.md).
    It replaces the OpenGL 2.1 renderer that was planned.
  - **SDL2** (`SDL=2`): SDL3 does not run on XP; src/sdlcompat.h maps the port's SDL3 calls onto SDL2 2.0.18+ (the
    release uses SDL2 2.32.10). The normal builds are unchanged (SDL3, SDL_GPU).
  - **Same simulation**: built with SSE2 arithmetic, as the 64-bit builds - all 59 missions' objective sweeps identical
    between a 32-bit and a 64-bit build.
  - Not yet tested on real XP hardware (KNOWN_ISSUES.md).

## v1.1.0 (2026-11-03)

- **SDL3.** The port now uses SDL3 (3.2.0 or newer) instead of SDL2 for its window, input and sound; OpenGL 3.3 is still
  the renderer. The game looks, sounds and plays the same (all checks and picture comparisons identical).
  - Building: macOS `brew install sdl3 pkgconf`, Fedora `SDL3-devel`, Debian 13 / Ubuntu 25.04+ `libsdl3-dev`; older
    Linux: build SDL3 from its release source and `make mw2 SDL3_DIR=<prefix>`. Run `make clean` once after updating.
  - Windows cross build: `make mw2 WINDOWS=1 ... SDL3_DIR=/path/to/SDL3-<version>/x86_64-w64-mingw32`; the zip ships
    `SDL3.dll` (was `SDL2.dll`).
  - The macOS app bundles SDL3 (no sdl2-compat any more); the Linux tarball carries its own `libSDL3.so.0`.
- **New renderer: SDL3's GPU API replaces OpenGL.** Windows draws with Direct3D 12 (default) or Vulkan (Combat
  Variables, the RESOLUTION row's right half, or `gpu=` in mw2port.cfg; the other is used if the chosen one can't
  start), Linux with Vulkan, macOS with Metal. Every look renders as before (the test suite's picture checks are
  unchanged; GL vs Vulkan differences are single-pixel edges and +-1-2 levels of filtering). The menus draw through
  the same API. No OpenGL is linked or used any more.
  - New minimums: Direct3D 12 feature level 11_0 or Vulkan 1.0 (GeForce GTX 600 / Radeon HD 7700 / Intel Haswell
    (D3D12) or Skylake (Vulkan) and newer), Metal on macOS 10.14+. Older cards can't run it; a legacy OpenGL 2.1
    renderer may be added later (the renderer sits behind src/rb.h, docs/RENDERER.md).
  - Linux needs the Vulkan loader and a driver (libvulkan1 / vulkan-loader, mesa-vulkan-drivers or NVIDIA's).
  - Shaders are written once (shaders/, GLSL) and checked in compiled for every API (src/rb_shaders.c);
    `make shaders` regenerates them (glslangValidator, spirv-cross, dxc).
- Fixes found while reviewing the Mercenaries fork, each confirmed in MechWarrior 2's own code:
  - The torso servo sound plays only while the torso lags its aim by more than 2 degrees in the cockpit view; turning
    the legs is silent, as in the original.
  - Sound decoding: half- and quarter-rate sound blocks are expanded exactly as the original does.
  - Instructor voice lines keep the Voice volume when Sound Effects is at 0 (they were silent).
  - An AI mech out of weapons reacts at once even if another manoeuvre was just chosen, and not while fleeing.
  - DOS look: no more sky showing through the joins of the cockpit struts.
  - Mission time limits run out one second before the limit, and the objectives' Time Remaining matches.

## v1.0.2 (2026-10-30)

- **Missing `3d/` folder** (player report: grey sky and ground, untextured models): without the 3D editions' files
  the game now uses the DOS renderer, which draws the DOS data properly, and COMBAT VARIABLES shows RENDERER as
  "DOS - NO 3D FOLDER". Copy `gamedata/3d/` from the repository into your game folder for the 3D renderers
  (FOLDER_SETUP.md).

## v1.0.1 (2026-10-29)

- **Falling through hills fixed** (player report, Silent Thunder): on maps whose hills are stretched versions of a
  model (Silent Thunder, Umber Wall, the PROV mission and the training missions) the ground under you used the
  unstretched hill's slope, so you and the enemies sank into and fell through the hills. The ground now follows the
  drawn hills, as in the original (checked in DOSBox). The DOS look was not affected.
- **Mechs destroyed in mid-air** no longer fly through buildings and hillsides: as in the original, a falling wreck
  that hits a wall stops there (player report: enemies falling through geometry).

## v1.0.0 (2026-10-27)

- **Version 1.0.** The port now covers the whole original game - both campaigns, Instant Action, the shell, every
  renderer look (DOS, ENHANCED, 3DFX, S3, MATROX, ATI, RENDITION, Titanium textures), CD, Gravis and MT-32
  music - checked against the original code and DOSBox throughout. What is left is listed in KNOWN_ISSUES.md: a few
  details of the S3 and Rendition renderers that need the original hardware to check.
- Version numbers: the macOS app and the Windows program now report the release version (was 0.1 / 0.4).

## v0.4.17 (2026-10-26)

- **Missile reticle while reloading** (player report, checked in DOSBox): while the selected launcher fires its volley or
  reloads, the reticle is the plain yellow ring with no lock colours, as in the original. The lock keeps building
  underneath, so the red cross-hair returns the moment the launcher is ready. Releasing the trigger still moves to the
  group's next weapon, as before.

## v0.4.16 (2026-10-26)

- **DOS-look HUD now matches the original pixel for pixel** (the old "won't fix" items): the nav marker and target
  bracket use the original's integer projection; radar blips and the radar's edge use its own top-down view (Nav Alpha
  was 2 px low at the 2 km range); the message bar is clipped exactly as DOS clips it at 640x480 and 1024x768; the
  dH/dT bar reads the original's net heat value; the Wolf Dropship's blip in the first mission sits where DOS puts it.
- **Heat, throttle and jets bars** are smoothed as in the original (each bar moves half the remaining way per frame);
  the heat bar was drawn raw before.
- **Targets, radar and missiles aim at a building's or vehicle's centre**, not its model origin, as the original does.
- **3DFX look**: fire, smoke, flag and other see-through polygons are blended as the 3Dfx card drew them (softer edges,
  drawn farthest first) instead of cut out.
- **Cockpit Controls**: you can type the configuration's name (as in DOS: up to 61 characters, Backspace, Enter / Esc).
- **Joystick / mouse menu files**: the GIDDI\<driver>.STD files are read as the original reads them, so a stick or
  mouse set up there can work the in-mission menu.

## v0.4.15 (2026-10-24)

- **macOS frame rate (found with the new readout)**: the HUD was taking over 100 ms a frame on a Mac once the cockpit
  powered up. It makes about 1,300 small draws a frame, and each one rewrote the same small buffer, so every draw waited
  for the GPU to finish the one before. Apple's OpenGL enforces that wait strictly; Linux and Windows drivers mostly hide
  it. The HUD now writes each draw to a fresh part of a larger buffer. Also, the DOS look's extra shader work is now
  compiled only into the DOS look's shader. No visual change.
- **Performance readout**: start the game with `MW2_PERF=1` to print the frame rate and where each frame's time goes
  (simulation, world draw, HUD, buffer swap), plus the GL driver and drawing size, every 2 seconds. `MW2_PERF=2` also
  times the GPU's world draw.

## v0.4.14 (2026-10-24)

- **macOS frame rate**: since v0.4.12 the renderer could drop to under 20 fps on Macs (Terminal showed "UNSUPPORTED ...
  GLD_TEXTURE_INDEX_BUFFER is unloadable"). The DOS look's polygon buffer was only bound in the DOS look, so in the other
  looks Apple's OpenGL found nothing on that sampler and took its slow path. A small placeholder buffer is now always
  bound. No visual change.

## v0.4.13 (2026-10-23)

- **Controls (player report: controls kept resetting)**: GAMEKEY.MAP and INPUT.MAP are now read from your install
  folder or the disc copy, in any letter case - edited files had been ignored, so the default keys came back every time.
  Both files are read exactly as the original reads them (the first line for a key wins, every keyboard key name incl.
  LeftControl and One..Zero, up to 8 keys per control). Cockpit Controls remembers your current configuration
  (GIDDI/CONFIG00.CPC) and ACCEPT no longer rewrites INPUT.MAP unless you changed devices. The leftover debug keys G
  (free camera) and [ ] (fog) no longer act in missions. See "Customising controls" in the README for a WASD + mouse
  setup.

## v0.4.12 (2026-10-22)

- **3D looks (3DFX, S3, MATROX, ENHANCED)**: fire / smoke cards and decals are textured without perspective correction
  (everything at Display detail Low) as in those editions; the ENHANCED look draws the RUST and TEAL grounds again; fire,
  smoke and jet cards are no longer lit; the 3DFX / S3 TEAL fire card no longer shows as a blue square.
- **DOS-look HUD** at 640x480 and 1024x768 now matches the original pixel for pixel: the selected weapon framed as its
  whole slot, the damage outline centred, the target display (range shown as "1.08k" as in DOS), the heat / jets /
  throttle bars, the rear view, the radar circle and the off-radar nav marker.
- **3DFX / S3 looks**: a texture keeps the format of the first polygon that draws it, as those editions' texture cache
  does - in the Wolf training missions the mechs' plain dark parts show orange-brown, as in the original.
- **Gravis Ultrasound music** follows the original driver exactly: pitch and vibrato in its integer steps, pitch bend
  re-tunes held notes with the bend-range setting, volume changes glide from where the envelope had got to, and samples
  play to their end after the envelope - drums no longer cut off after 3 ms.
- **Won't fix**: a few DOS-look HUD items (on-screen nav marker / target bracket, radar cone end and message line at
  640x480) can sit 1-2 px off the original.

## v0.4.11 (2026-10-22)

- **Dropships and gunships fly**: dropships and aircraft are drawn at their flying height, as in the original - the
  dropship on TEMPER EDGE (TAUP) now hovers about 75 m up and flies away over the hills instead of ploughing through
  them; the gunships on UMBER WALL and the aircraft on BRONSCN1 fly at their heights too.
- **External camera (C)** works as in the original: an orbit camera behind your mech that you steer - Shift+Z / Z out /
  in, Ctrl+grey Up / Down higher / lower, Ctrl+grey Left / Right or Keypad 7 / 9 round the mech; "External camera
  engaged.", HUD kept, no reticle; C again returns to the cockpit.
- **Radar zoom per mode**: the small and large radar each keep their own range (250 m - 2 km); X does nothing with the
  radar off.
- **/ (RESET_INPUTS)** recentres torso, view and mouse like Keypad 5.
- **Nav points without the autopilot**: walking into the selected nav marks it reached and selects the next one.
- **Inspect**: in the DOS look a building can be inspected from 200 m plus its own size, as in DOS.
- **Overheat alarm (DOS look)** follows the DOS heat rules: the alarm with the shutdown sequence, and again with "Heat
  level critical" when heat keeps rising.
- **Looping world sounds** (wind, machinery) start on their second update, at a quarter volume and a random pitch from the
  original's table, as in the original.
- **Shell**: the in-menu Esc / right-click menu now matches the original on every screen (layout, keys, return paths);
  Hall of Honor rebuilt from the original; Yes/No dialogs for exit, delete pilot and replay as in DOS; hover labels and
  button animations in Star Configuration / Mech Lab.
- **Mech Lab**: the variant list shows only the original's standard / alternate configurations plus your designs; header
  and callsign colours, the armour diagram, MASC slots, anti-missile counted as a weapon and the critical-slot texts as
  in DOS.
- **ATi look**: the ground and sky are no longer grainy and sparkling toward the horizon - they use the ATi edition's own
  mip levels (models, terrain and scrub still point-sampled, as the ATi edition draws them).
- **DOS look**: the cockpit struts are now pixel-identical to the original (whole-number projection and the original's
  draw order); distance fog is applied per polygon as DOS does (PROVSCN1's mountains, far terrain); your eye sits at the
  original's height (the MARO start view now lines up).
- **DOS look autopilot and AI** steer to nav points in whole degrees as DOS does - no more brief swerve near TNJ4's Beta.
- **Nav points** are only marked reached the way the original does it (the autopilot, the selected nav, or an objective) -
  walking near one no longer ticks it off.
- **Hit tests** use the model detail level a mech is drawn at (distant mechs are hit on their simpler shape, as in the
  original); mech-to-mech contact slides as long as in DOSBox.
- **Targeting**: unit targeting flags come from the mission data (e.g. the dropship bomb turrets can't be targeted).
- **Red damage flash** is skipped when a palette fade is already running, as in the original.
- **External camera**: the camera tilt control (bindable in Cockpit Controls) and the zoom / height controls also work on
  the death camera.
- **Star Configuration**: click a starmate's name to type a new one, as in the original; Instant Action names come from
  the star records as in DOS.
- **Mech Lab CUSTOMIZE**: ammo bins are numbered as in the original.
- **Gravis Ultrasound music** follows the original driver's volume curve, envelopes and vibrato.
- **Titanium**: animated textures step as Titanium's own engine does.
- **Rendition renderer**: RENDERER RENDITION draws the Titanium edition the way its Rendition Verite plugin
  (zredline.dll) did: Titanium textures, bilinear filtering without mipmaps, fog worked out per vertex, and missile smoke
  drawn as unkeyed squares. Needs the titanium/ folder.
- **ATi look**: the RUST and TEAL grounds are textured again; polygons drawn without transparency show their textures'
  transparent texels as the ATi edition does; fire / smoke cards and decals are textured without perspective correction,
  and everything is with Display detail Low, as in the ATi edition.
- **HUD at 1024x768**: the altitude ladder, compass, reticle and speed readout sit exactly where the original puts them
  (the ladder was 27 px too high); nav arrows are red as in the original; the speed turns blue while reversing.

## v0.4.10 (2026-10-21)

- **Tab no longer restarts the mission**: a leftover model-viewer key (Tab = next mech, reload) was live during missions,
  so Cmd+Tab restarted the mission.
- **Cmd shortcuts on macOS**: while Cmd is held the system gets its shortcuts back (Cmd+Tab, Cmd+Shift+3/4/5
  screenshots), and Cmd+key never reaches the game; Mission Control's Ctrl+arrows stay blocked in a mission.

## v0.4.9 (2026-10-21)

- **Mac app icon**: the small Finder icon (16 / 32 px) is no longer garbled - those sizes are now stored in the classic
  format macOS reads reliably.
- **Mac first launch**: the message for an app opened straight from Downloads now says to move it to Applications (or
  any folder) and asks for the game folder; README / FOLDER_SETUP updated (System Settings > Privacy & Security > Open
  Anyway, or the `xattr` command).

## v0.4.8 (2026-10-21)

- **DOS look shading as the original**: every shaded polygon (cockpit, mechs, buildings) now gets the DOS renderer's
  fine checkerboard between palette steps, at the original brightness (it was half a shade darker). The option is now
  `dos_shading=dithered|smooth` (covers the sky too; `dos_sky=` still works).

## v0.4.7 (2026-10-21)

- **DOS look sky**: the default now matches the original exactly (15 haze steps with the original's fine checkerboard
  between them); new option `dos_sky=smooth` blends them into an even gradient (GRAPHICS page / Combat Variables).
- **Laser range as in the original**: a laser shot loses its weapon's recycle time from its flight time, so medium lasers
  reach about 360 m, not their full table range (player and AI). AQUA's attackers no longer land laser hits from 500 m.
- **Damage display (H T A L)** scaled and ordered as the original: the best-armoured location fills half the window;
  the left / right bars were mirrored.
- **AI holds fire when another mech is in the way**; DOS-look area damage gives the head a quarter, as DOS does.
- **AQUA**: deaths now match the original (median about 43 s vs 45 s in DOSBox).

## v0.4.6 (2026-10-21)

- **macOS app finds your game folder**: it looks next to `MechWarrior 2.app` and, if the folder isn't there, asks for it
  with the system folder picker and remembers it (Windows and Linux ask too). No Terminal launch needed.
- **Wide-screen HUD**: on screens wider than 4:3 the instruments sit in the left and right corners (`hud_layout=original`
  for the centred 4:3 layout).
- **Legs hold still in the air**: the walk animation pauses while airborne (jumping or high drops) and resumes on landing,
  as the original does (player and AI).
- **AI fires its weapons in turn** (one weapon per trigger press, as the original): AQUA's Stormcrow no longer empties
  its AC/20 in seconds; deaths there now spread like DOSBox's.
- **ORANSCN1 trainees** start facing and steering as in the original; AI obstacle probes use the original's length (and
  the DOS look's own probe quirk).
- **World objects use their placement scale**: fires / smoke at the right size and turned to face you (MARO's street
  fire), training mountains and other scaled objects at the original size.

## v0.4.5 (2026-10-20)

- **Autopilot at obstacles**: drives straight, and after bumping into a building or mech turns away, follows the wall
  and carries on, as the original does.
- **Autopilot nav to nav**: walks on from one nav point to the next and stops only after the last one, as in the
  original; disengaging (turning) keeps your throttle.
- **macOS keys**: no accent popup on Z + arrows (text input off during play); Mission Control / Cmd+Tab blocked while a
  mission runs (`system_shortcuts=allow` to keep them).
- **Animated fires and smoke** in every map (bank-1 texture frame groups were not animated or textured).
- **Radar** hides powered-down units and shows the original's flagged things (e.g. MARO's cars).
- **PINKSCN1** ground scrub is back (a placement record with nothing to place was applied anyway).
- **Titanium PPC / gauss** shots tinted as in the original.
- **Mac app icon** replaced.
- Confirmed as the original: E takes the nearest enemy on every press (T cycles); the autopilot voice waits behind
  queued radio messages.

## v0.4.4 (2026-10-20)

Every change below was traced in the original game code and, where possible, checked against the original running in
DOSBox. Details and evidence: ASSUMPTIONS.md. Still open: KNOWN_ISSUES.md.

### Fixes from play reports
- **Static "fire" squares** at the start of the Wolf training missions (and RUST / SABL) are gone: they were flat ground
  patches drawn as standing explosion sprites.
- **Reverse keeps momentum**: the mech keeps its forward drive while the legs change stride (about 1.6 s), then backs
  up at half speed, as in the original.
- **N selects Nav Alpha first**: nothing is selected at mission start, so the first N (or Shift+N) picks the first nav
  point.

### Gameplay
- **Targeting as in the original**: an ordinary building needs Q twice; powered-down mechs are skipped by T / R (Q twice
  takes them); E and F follow the original's side rules.
- **No marker unless something is selected**: no nav marker at mission start or after a kill until you press N or
  engage the autopilot.
- **Jets while turning**: the jets give no lift while the legs turn - they double the turn rate instead (player and AI).
- **AI**: no more 250 m vertical jet climbs (the AI glides on its jets); AI ground jets build up speed; AI reverse keeps
  momentum.
- **Hit detection**: shots hit a mech's parts by their bounding spheres, nearest hit wins (units and buildings alike).
- **Torso easing**: the torso glides to its new twist / pitch over 0.2 s; Keypad 5 eases back to centre.
- **Jet fuel by edition**: the DOS look uses the DOS tank size and its slower whole-tick refill.
- **Airborne impacts**: the velocity after hitting a face uses the frame's end speed; sideways speed is kept in the air.

### Visuals
- **RENDERER = 3DFX**: ground scrub no longer shows as opaque squares with teal borders.
- **TEXTURES OFF** now works for mechs and the affected object classes (a rounding bug made it do nothing); with
  Titanium textures it shows the original's flat shading.
- **Titanium**: PPC and gauss shots use Titanium's own effect models.
- **3D start time of day**: every mission starts as on a fresh engine load, as in the original.

### Sound
- **Heard from the camera**: in chase and outside views, positional sounds come from the camera, with the original's
  left / right swap for combat sounds.
- **Menu sounds** in the in-mission menu at the original's volume and pan.
- **Death sound** is the explosion, halved when the death happens in the cockpit view, as in DOSBox.

### Shell
- **Archive**: the grey topics stay unclickable - confirmed they are not links in the original either.
