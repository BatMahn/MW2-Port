# DOS AI controller audit

These checks cover successive AI updates. They use the DOS edition, with the
original game data supplied locally. The live captures and experimental
multi-controller harness stayed outside the source tree.

## Repeatable checks

Run the controller regressions from the project root. For the machine-code
comparisons, prepare the DOS ELF and Python dependencies as described in
[the DOS audit](../../docs/AUDIT_DOS.md).

```sh
make build/test-dos-ai
./build/test-dos-ai
tools/audit/build.sh
MW2_ELF=/path/to/mw.elf python3 tools/audit/simdiff.py -n 250 -s 452 \
  turret_twist dos_flank_waypoints dos_ai_fire_arc dos_ai_contact_rules \
  dos_nav_approach_range dos_sighting_range
```

A broader run with 28 groups, seed 732 and 500 iterations passed
379,942 checks. The turret group now compares the raw signed 16.16 position after each
update. All 50,000 samples matched. DOS 0x2edd9 wraps the correction.
The servo position itself can cross 180 degrees, and 0x2e8aa uses the
literal difference for the firing test.

## Continuous controller runs

A private Unicorn harness ran 0x21510 with the stock AI programs and six
controllers sharing waypoint slots and one random table per simulation.
Each side initialized its own table once per run. Each controller retained
its state, deadline, manoeuvre, flank reservations and torso servo feedback.
The runs compared both simulations after each controller visit, including
the random cursor and draw count, waypoint owners and coordinates, firing,
jets, throttle and steering. Steering allowed four counts of a 16.16
unit in absolute error (4/65536) for float conversion.

With 16 initial conditions and 750 frames each, all 72,000 controller visits
and 38,482 random draws passed these checks. The harness supplied scripted
poses, targets and elapsed ticks, with obstacle, visibility and trigger
helpers stubbed. The results cover controller logic under those inputs.

A separate scripted run used 20 initial conditions, six controllers and
1,100 frames. Four initial conditions previously diverged after shared
waypoints moved in the list. DOS 0x2d0ba puts a signed heading in the middle
coordinate of an attack waypoint. This can affect gunship pitch when a
compacted slot is reused. Preserving that coordinate fixed all four cases.

## Live DOSBox comparisons

The replay supplied frame ticks and player inputs to a separate headless
port process. Both games evolved their own actor state and random stream.
Selected measurements during the audit follow. Visits compare common
tick and actor pairs for position, heading, state, manoeuvre, fire deadline
and torso twist. Draws compare the random cursor, limit and value in order.

| Trace | Matching visits | Matching draws | Change exercised |
| --- | ---: | ---: | --- |
| BRONSCN1, saved state | 18,210 | 5,748 | Keep active rules across a node change until the next state entry |
| BRONSCN1, foreign nav | 16,249 | 5,410 | Retain the last measured bearing on an invalid nav |
| BROWSCN1 | 23,686 | 2,979 | Keep jets active one centimetre above ground, with the attack recovery fix |
| BRONSCN1, one AI wingman | 14,879 | 7,552 | Use standard AI convergence after promotion |
| BRONSCN1, second wingman run | 13,584 | 6,819 | Compare the surviving pilot's shots at 0x50750 |
| BROWSCN1, one AI wingman | 13,272 | 2,302 | Formation under fire |
| FUCHSCN1 | 33,776 | 14,418 | Skip the initial walker blast on a turret wreck |
| ORANSCN1, full throttle | 38,502 | 4,499 | Draw turret startup delays in controller order after a group wakes |
| SILVSCN1 | 16,920 | 8,213 | Sample after the attacker handoff |
| GREYSCN1, 19,000 cycles and 115 ticks right | 19,844 | 11,036 | Keep patrol sweep timing after losing a leg |
| GREYSCN1, 27,000 cycles and 95 ticks right | 27,863 | 12,338 | Preserve the out-of-range enemy measurement when a nav lookup fails |
| GREYSCN1, independent run at the same settings | 22,924 | 10,289 | Same Summoner order after player death, with a different tick sequence |
| GREYSCN1, 34,000 cycles and 115 ticks right | 39,754 | 15,672 | Resume a queued weapon volley during REST |
| GREYSCN1, 42,000 cycles and 95 ticks right | 47,971 | 14,373 | Resume an LRM volley after turret startup |
| GREYSCN1, one AI wingman, 22,000 cycles | 11,304 | 4,724 | Wingman refreshes its shared formation waypoint |
| GREYSCN1, one AI wingman, 15,000 cycles | 14,688 | 10,260 | Wingman keeps Follow on promotion after player loss |
| GREYSCN1, two AI wingmen, 15,000 cycles | 15,028 | 10,598 | New leader assigns the mission target to the second wingman |

Some GREY runs include sound draws delivered at different ticks. The
27,000-cycle run previously diverged in heading at tick 26066. In the independent run,
condition 7 measured the dropship at tick 23267, outside its sighting range.
DOS 0x223aa still left the range and bearing for navigation. The corrected
controller produced steering 33404518 and throttle 963 in DOS input units.

At tick 11485 in ORANSCN1 a group wake reset four turret controllers.
The port immediately rolled each startup delay. DOS 0x22bff resets the
state and leaves the draw to 0x2eea0, after that controller's AI pass.
The target roll now consumes 12356 before the four delays. This corrects
241 fire deadlines and 576 torso samples in that capture.

In the 19,000-cycle GREY run a Kit Fox lost a leg and could no longer
walk. Its throttle command still shortened the patrol sweep interval at
0x2471d. Preserving that command while the speed multiplier remains zero
corrected 92 torso samples starting at tick 26704.

The DropShip turret resets during REST after player loss. At 0x2ee85
its controller restarts even while the order stays unchanged. Two runs
previously lost projectiles queued before that reset. The 34,000-cycle
run missed a ground impact at tick 30907 and the 42,000-cycle run missed
an LRM launch at 30024. Both now match every random draw including ticks.

The same 34,000-cycle trace initially had 325 different projectile
velocity triples, including 13 samples from one laser. The turret's
root matrix retained its authored 120-degree placement. Reading back
the controller heading at 0x26890 yields 7864317 in 16.16, three units
below that placement. Using the original root angle for the shot pose
matched all 14,846 sampled velocity triples. Two further captures at
the same settings matched all 391 and 540 sampled launches respectively
for eye position, ray, mount, convergence and direction before
normalization. The latter also matched all nine components of the
turret eye matrix in 678 samples at 0x53381.

The wingman runs added copies of the player's Timber Wolf GPS record
to USERSTAR.BWD with the AI flag set. DOS 0x235e0 refreshes the entry
after steering. It places the FTBL slot yaw in Y, or the unit's own
heading if it now leads. In the two-wingman trace three sampled Y values
differed by one 16.16 count at headings outside the exact float range.
The raw turret servo value was compared before float conversion. Offline
turrets clear both aim inputs at 0x2ee55 and 0x2ee61. The independent
run previously had 1,595 stale aim samples and now has none.

On BRONSCN1, the promoted wingman kept the eye adjustment used when
the player leads. This changed the ray and lost the impact sound at
tick 21895. Removing that adjustment after player loss restored
the random sequence. In a second capture all 38 sampled projectile velocity
triples from the surviving wingman matched DOS. Previously all 38 differed.

At tick 27800 in FUCHSCN1, a turret started its wreck timer. DOS 0x2eee3
sets the timer before calling 0x289f0. Walkers call the same routine at
0x28278 with the timer still clear, triggering a blast and sound. Applying
that blast to the turret consumed an extra pitch draw before the debris
roll. The corrected run matched all 14,418 draws including their ticks.

These measurements do not establish complete parity. The comparison
does not require transient throttle or steering inputs to match for
stationary turrets or for units still in startup. At 0x215a2 the DOS
sample precedes the attacker handoff, while the corresponding port sample
follows it. Fresh FUCHSCN1 and SILVSCN1 captures in the table also
sampled at 0x21609, after the handoff. The state mismatches at the
earlier sample (two and five respectively) disappeared at that point.
Other runs still showed differences in timing, waypoint order or simulation
state. The table describes specific captures taken during integration.
