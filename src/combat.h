/*
 * combat.h - weapons, damage and heat for mechs built from their MEK loadouts.
 *
 * FROM THE GAME (3dfx MW2.DLL; see ASSUMPTIONS.md):
 *   - weapon behaviour from the simulation's own weapon table (wtable.h): per-weapon state
 *     machine (recycle `refire` ticks -> ready -> volley of `per_volley` projectiles, one
 *     every `interval` ticks), damage and heat per projectile, range = speed x life
 *   - heat (0x10015f50): dissipation from heat sinking, doubled while shut down; warning at 65-80
 *     on a net gain (latched); at 80-100 a shutdown sequence starts and shuts the mech down 1086
 *     ticks later unless overridden, whatever the heat by then; restart at 65 or below 724 ticks after
 *     the shutdown; above 100 not overridden: destroyed 4525 ticks after the sequence began;
 *     overridden: each tick a 3-in-4000 chance of a cook-off - the DOS rule (0x24ec0): the first
 *     slot holding the first ammo bin's item takes a critical, destroyed if there is none (so
 *     within a roll or two); an invulnerable player skips all that
 *   - clock: 182 ticks per second
 * Armour, structure, weapons and their locations come from the MEK records.
 *
 *   - damage (0x100171d0): armour, then that location's structure; no transfer; a hit on the
 *     centre torso is redistributed at random to LT/CT/RT; rear armour (torsos only) when
 *     target heading - shot direction is within +-90 deg (0x10044f60)
 *   - destruction (0x10016640): side torso takes its arm; CT takes both side torsos, both
 *     arms and the head; head or CT = mech destroyed; first leg = immobile, second = destroyed
 *   - hit location from the part struck: OBJL groups; approximated here by each group's
 *     front-view area (mech3d_hit_weights)
 *
 *   - armour / structure are floats (0x100171d0): armour at or below 0 breaches, the rest goes into
 *     the structure; no damage outside locations 1-8
 *   - critical hits (0x100171d0): after a breach that leaves the location standing, rand(5) rolls;
 *     each rand(100) < 20 with entries in the location's item list is a critical: 12 = location
 *     destroyed, otherwise entry rand(count) takes it (0x100167b0) and leaves the list: a weapon is
 *     destroyed, equipment acts (speed -0.1, heat sink -0.000763, jets, cockpit, displays), endo /
 *     ferro pass it to another entry, an ammo bin explodes (its rounds x damage into the structure)
 *   - a destroyed location (0x10016640 -> 0x10016600) gives every entry a silent critical
 *   - ammunition: per-weapon bins drawn down a round at a time (0x10043cc0); the last round spends
 *     the weapon (state -1)
 *   - projectiles: fly at `speed` for `life` ticks (less the volley timer at release, 0x10043cc0) and collide with the target's posed part
 *     geometry; the part's OBJL group is the location (msim.c; engine 0x10044f60 / 0x100103e0)
 *
 * STILL ASSUMED:
 *   - AI aim: the engine has no random scatter (0x100448e0: shots follow the shooter's aim
 *     line); here the AI torso is taken to track instantly within its MGEO twist limit, aiming
 *     at the target's current position (no lead). The GPS "250" values are AI ranges (m), not skill.
 *   - arm actuator / sensor criticals damage the player's cockpit displays (0x1001e670): no HUD yet
 *   - AI heat discipline (engine 0x100232b0): a weapon fires only if current heat + its heat
 *     per projectile < 65 (hold_fire_above = 65 for AI, 0 for a human pilot)
 */
#ifndef MW2_COMBAT_H
#define MW2_COMBAT_H

#include "mek.h"
#include "prj.h"
#include <stdint.h>

#define COMBAT_WEAPON_COUNT 66
#define COMBAT_MAX_WEAPONS 10   /* the loader keeps the first 10 weapons (0x10041410) */
#define COMBAT_MAX_BINS 25      /* ammo bins (0x10041410 stops at 25) */
#define COMBAT_TICKS_PER_S 182.0f

/* weapon states (+0x08): 0 recycling, 1 ready, 2 firing a volley, 3 repeat wait (trigger held on a repeating
 * weapon: refire ticks, then the next volley), -1 destroyed or out of ammunition */
enum { CW_RECYCLE, CW_READY, CW_FIRING, CW_REPEAT };

typedef struct {
    int   weapon;       /* index into mek_weapons / sim_weapons */
    int   location;     /* MEK location index */
    int   state, shots, pulses_due;
    int   ammo;         /* projectiles left; -1 = energy weapon (no ammunition) */
    int   volley_start; /* the next projectile released is the volley's first (plays the sound) */
    int   dos_volley_marker; /* this slot sets the DOS dispatcher's shared first-shot flag */
    uint32_t item;      /* MEK item id of this weapon instance */
    float t;            /* ticks into the current state */
    float t10;          /* slot +0x10 as the release loop finds it: the volley timer before this frame's ticks (0x100437a0) */
    float pulse_age[24];/* each due projectile's t10 at its release (0x10043cc0: its life = table life - this) */
    int   bin_first, bin_n, bin_cur;   /* its ammo bins (+0x34.., +0x30 count, +0x60 current) */
    int   homing;       /* slot +0x18 / +0x1c: the target latched when the volley was triggered (0x100437a0 / 0x10044440 /
                           0x100443a0: the unit's target if the controller was locked, 0x80) - every projectile of the volley
                           homes on it (0x10043cc0 copies it to the projectile's +0x30 / +0x34); -2 none */
    int   dos_mount;    /* DOS slot +0x28 encoded as mount + 1, zero uses location */
    int   dos_disabled; /* slot +0x00 zeroed by critical damage, independently of the spent state */
} combat_weapon;

/* an ammo bin (engine 0x16-byte record, 0x10041410): the ammo item id, the weapon it feeds, rounds left */
typedef struct { uint32_t id; int weapon, rounds; } combat_bin;

typedef struct combat_unit {
    char          loadout[16];
    float         armor[MEK_LOC_COUNT], rear[MEK_LOC_COUNT], internal[MEK_LOC_COUNT];   /* floats, as the engine keeps them */
    int           armor_max[MEK_LOC_COUNT], rear_max[MEK_LOC_COUNT];   /* starting values (HUD damage levels) */
    float         armor_mult;       /* the loader's armour factor (combat_set_armor_mult; 1 until set) */
    int           dropship;         /* stock DropShip loadout */
    uint32_t      dos_shade_scale[2][MEK_LOC_COUNT];  /* side's original armour plus structure, divided by five */
    uint8_t       dos_shade[MEK_LOC_COUNT];           /* largest shade written by a hit to the location */
    int           dos_shade_divisor;                  /* 0x961d8 for the player, 0x961d4 for other units */
    combat_weapon weapons[COMBAT_MAX_WEAPONS];
    int           weapon_count;
    uint8_t       dos_weapon_order[COMBAT_MAX_WEAPONS]; /* player dispatch order by cockpit row */
    uint8_t       dos_masc;        /* controller +0x10c bit 0x10, set when the MEK loads */
    uint8_t       dos_cookoff_warning; /* 0x24f73 plays the heat warning without the alarm before ejection or death */
    int           dos_weapon_order_ready;
    float         heat, sink_per_tick;
    int           shutdown, destroyed, damage_taken;
    int           down_in_update;   /* destroyed inside its own controller update (0x1001a180: heat 0x10015f50 - the
                                     * shutdown timeout, a cook-off; the DOS self-destruct): its case 4 runs the same
                                     * update, before the next frame's input handler moves the camera (msim on_player_down) */
    float         shut_ticks, over_ticks, damage_carry;
    int           heat_warning;   /* one tick: "Heat level critical" (65-80 with a net gain; latched, 0x10015f50; DOS
                                   * 0x24f90: from 66 up, 66-80 or with a sequence pending) */
    int           warn_latch;     /* engine DAT_1024bfd0: the warning was given; cleared below 65 after 724 ticks */
    float         warn_ticks, heat_mark, last_ticks;   /* ticks since the warning; heat after the last tick; last tick's length */
    float         dhdt_net;       /* the last DOS update's heat gain minus dissipation (DOS dH/dT input 0x311f0: controller +0x94 -
                                   * +0x9c x ticks, before the heat is held at 0), summed until the HUD takes it */
    int           auto_shutdown;  /* one tick: the sequence shut the mech down (message 0xd "Shutting down") */
    int           restarted;      /* one tick: the heat restart (state 3 -> 0): the start-up lock runs again (msim.c) */
    int           human;          /* a human pilot: edge-triggered fire, no range check (0x100437a0) */
    uint32_t      fire_held, fire_prev, fire_edge;   /* human: weapons whose trigger is held now / last tick / newly pressed */
    int           dos_group_trigger;  /* any of the DOS controller's group fire inputs is held */
    int           dos_turret;      /* class 3 uses a separate DOS weapon shutdown path */
    int           dos_ai_select_limit; /* weapon-selection attempts for DOS turret controllers */
    unsigned      dos_missing_mounts;  /* turret locations with no DOS projectile origin */
    int           shutdown_pending;  /* engine flag 4: sequence started above 80, shuts down 1086 ticks later */
    int           alarm_latch;       /* engine flag 0x1000: the sequence's alarm was given; cleared at or below 65 with no
                                      * sequence pending (0x10016268; DOS 0x10d bit 0x10, 0x2530a) */
    int           seq_alarm;         /* one tick: a sequence started with the latch clear - message 3 "Shutdown sequence
                                      * initiated" and MECOVHW1 0xe9 (0x10016153..0x1001617c; DOS 0x251c5..0x251f9) */
    int           override;          /* engine flag 8: the pilot overrode the shutdown */
    int           manual_down;       /* SHUTDOWN_MECH shut it down (informational: the heat restart still applies with flag 4) */
    /* Combat Variables (MW2DIF.CFG, engine block DAT_1024ac6c): the player's switches */
    int           unlimited_ammo;    /* +0: shots use no ammunition */
    int           invulnerable;      /* +1: no damage taken (0x10016280) */
    int           no_heat;           /* +4 heat tracking off: heat held at 0 (0x10015f50) */
    int           no_collision_damage;   /* +3 = 0: collision damage off (0x1000c160 / 0x1000c3c0) */
    int           infinite_jets;     /* cheat "mightymouse" (Win95 g_infiniteJumpFuel, 0x10026f30): jetting burns no fuel */
    int           grant_jets;        /* cheat "flygirl" (the steering's grant flag, read by the mech update 0x10026f00): a
                                        mech with no jets gets three, a full tank and three times gravity's thrust */
    float         seq_ticks;         /* ticks since the sequence / shutdown began (engine c[0x23]) */
    unsigned      rng;
    unsigned    (*dos_roll)(void *context, unsigned limit);
    void        (*dos_ammo_boom)(void *context, struct combat_unit *unit, int loc);
    void        (*dos_hit_credit)(void *context, struct combat_unit *unit, int clear);
    void         *dos_roll_context;
    int           ammo_blown;        /* set when an overheat ammo explosion happened (for messages) */
    int           ammo_boom_loc;     /* the location (1-8) of the last bin explosion, 0 none: msim puts explosion 7 there
                                        (0x100167b0 -> 0x10045c30, a damaging effect type) and clears it */
    unsigned      breach_latch;      /* per location (bit l): its armour (front or rear) has been used up (location word
                                        flag 0x4000, 0x100171d0) */
    int           breach_sound;      /* a human pilot, up: a location's armour first used up - MECRDWA1 0xec (0x1001732e);
                                        the front end clears it */
    int           red_flash;         /* set (a human pilot) when the engine asks for the red palette flash (DAT_1024cce0):
                                        an ammunition bin exploding (0x100167b0) or more than 2 points of damage reaching the
                                        head / centre torso structure (0x100171d0); the front end clears it */
    uint32_t      crit_said[8];      /* a human pilot: the items whose critical the engine announces (0x100167b0 ->
                                        0x100318a0 "Critical hit : <part>"; not silent, the weapon still working, a heat sink
                                        still dissipating); the front end says them and clears crit_said_n */
    int           crit_said_n;
    int           display_hits;      /* criticals with a 2 in 10 chance of damaging each display */
    int           display_hits5;     /* criticals with a 5 in 10 chance of damaging each display */
    short         display_damage[26]; /* per-instrument damage levels. DOS uses the first 24. */
    float         throttle_frac;     /* current throttle 0..1 of full, set by the mover: walking heats the mech by
                                        frac/64 x dissipation x 6.4 once per frame (0x1001aac8; 30 fps assumed) */
    float         hold_fire_above;  /* 0 = fire freely (a human pilot); AI: 65 (assumed) */
    int           ai_sel;           /* AI: the selected weapon slot (engine unit +0xac) */
    int           ai_trigger;       /* AI: the fire input as the AI left it (controller +0x25), seen by the next frame's
                                       weapon step (0x1001a180 runs 0x100437a0 before the AI, 0x10011c50) */
    int           ai_latch;         /* AI: the trigger was down at the last weapon step (unit +0x10c bit 1) */
    int           lock_target;      /* set by the sim before a trigger: the unit's target when locked (controller +0x10c
                                       bit 0x80), else -2; a volley started now latches it (combat_weapon.homing) */
    float         hit_w[8];         /* location weights (mech3d_hit_weights); all 0 = unknown */
    uint32_t      slots[8][MEK_SLOTS];  /* the location's item list (MEK slots; a critical removes its entry, 0x100167b0) */
    int           slot_count[8];        /* entries in the list (MEK +0x24; -1 per critical) */
    combat_bin    bins[COMBAT_MAX_BINS];
    int           bin_count;
    int           loc_gone[8];      /* location destroyed (engine flag 0x2000) */
    int           immobile;         /* lost a leg */
    float         speed_gain;       /* engine c[0x2c]: 1.0, -0.1 per leg actuator/hip/engine/gyro critical, floor 0.4 */
    int           no_jump;          /* gyro critical */
    /* jump jets (engine 0x10041410 / 0x1001a180 / 0x10019310) */
    int           tons;             /* MEK tonnage (controller +0xe4) */
    uint16_t      rating;           /* loadout rating, object +0x150 (0x10041c80; group member choice 0x10014920) */
    int           jets;             /* jump MP (c[0x31]) */
    float         jet_ddy;          /* thrust, cm/tick^2: jump MP / walk MP x 0.1184 (c[0x3b]) */
    float         jet_fuel;         /* tank ticks. DOS -2 means absent, -1 means a negative jump rating */
    float         jet_refill_acc;   /* DOS refill (combat_jet_refill_dos): the 30 fps frames not yet taken, in frames */
    int32_t       dos_vel[2];       /* world X and Z, 16.16 cm per tick */
    float         dos_attempted[3]; /* world velocity before movement contacts, cm per tick */
    int           dos_contact_unit; /* last tested unit contact, unit index + 2 */
    float         y, vy;            /* height (cm, absolute) and vertical speed (cm/tick) */
    float         ground;           /* terrain height under the unit (cm), set by the sim each step */
    float         landed_vy;        /* the vertical speed (cm/tick, < 0) it touched down with this step from a fall or jump, else 0 */
    int           wreck_stopped;    /* settled, or frozen by a refused airborne move */
    int           dos_wreck_shattered; /* DOS controller +0x10c bit 0x100 */
    int           blocked;          /* pressing against terrain (cleared by a free move): the contact count / impact-sound latch */
    int           jet_forward;      /* horizontal jet thrust on (input +0x20) */
    int           jet_on;           /* combat_jets this step: the jets fired with fuel left after the burn (0x1001a180: input
                                       +0x1d, state 2, c[0x30] > 0) - the walk keys hold (object +0x80 bit 0 cleared) */
    int           offline;          /* set by the sim: not in controller state 2 (starting up, powered down) - the fire
                                       routine 0x100437a0 runs only in state 2, so no trigger and no queued volley releases */
    /* ejection (controller state 5: EJECT 0x100174f0, automatic ejection 0x100167b0; resolved by 0x10016280) */
    int           ejected;          /* state 5 when 0x10016280 ran: 1 the pilot ejected (breathable planet - end status 2,
                                       a member of the player's group counts at career +0x36 instead of +0x34),
                                       2 automatic ejection aborted by a hostile atmosphere (end status 4, state 4) */
    int           intact_out;       /* state 5 kept: the mech is out of action but stands as it was - no death sequence,
                                       no wreck. The player after an ejection; any unit whose automatic ejection came on
                                       the explosion that had just destroyed it (state 4 -> 5 after 0x10016280 ran) */
} combat_unit;

void combat_weapon_windows(const combat_unit *unit, int windows[COMBAT_MAX_WEAPONS]);
void combat_weapon_panel_order(const combat_unit *unit, uint8_t order[COMBAT_MAX_WEAPONS]);

static inline int combat_weapon_slot(const combat_unit *unit, int index)
{
    return unit->dos_weapon_order_ready ? unit->dos_weapon_order[index] : index;
}

/* The mission's planet (PLNT chunk, engine 0x1003de10): gravity in g, temperature, the jet
 * climb damping divisor, hostile atmosphere. Set before combat_init (dissipation depends on it). */
typedef struct { float gravity_g; int temperature; float jet_damping; int hostile; } combat_planet;
void combat_set_planet(const combat_planet *p);
/* DOS single-player damage is live from mission entry (0x26375).
 * The 3Dfx engine DAT_1024c570: 0 from the mission start (0x1002388d) until the player first comes online (0x1001ac68); while 0,
 * 0x100171d0 applies no damage to anyone (weapon hits, splash, collisions, falls) and 0x10015e10 (BlowAmmo) does nothing.
 * The sim sets it; 1 by default (tools) */
extern int combat_damage_live;
extern int combat_ct_split;
extern int combat_jet_refill_dos;  /* 1: the DOS look's refill - whole ticks >> 2 a 30 fps frame (0x27c63); 0: ticks / 4 */
#ifndef MW2_RELEASE
extern float combat_test_wheat[COMBAT_WEAPON_COUNT];  /* TEST ONLY (MW2_TEST_WHEAT): > 0 replaces a weapon's heat per projectile, as a patched
                                        table (DOSBox: MW2.EXE copy, the large pulse laser's heat 3.5 -> 85 at file 0xb1f24) */
#endif
extern int combat_dos;             /* DOS combat rules and weapon data */
enum titanium_combat { TITANIUM_COMBAT_NONE, TITANIUM_COMBAT_BATTLE, TITANIUM_COMBAT_MERCSW };
extern enum titanium_combat combat_titanium;
extern float combat_jet_fuel_max;   /* the full tank (ticks): 1810 (3Dfx 0x712), DOS 1820 (0x71c) - set by edition before the units load */
/* damage at a location with no weapon (area damage 0x10046700 -> 0x100171d0): front armour, the CT spread as for a hit */
void combat_damage_at(combat_unit *t, float dmg, int loc, unsigned *rng);   /* a CT hit spread over rand(n) locations from 2: 3 (3D editions, default) or 2 (DOS) */
/* TOGGLE_AUTOEJECT (engine DAT_1024bfbc, default off; one switch for every unit): an ammunition explosion (0x100167b0)
 * then puts the unit in state 5 and calls 0x10016280 - the player ejects (hostile planet: aborted, an ordinary death);
 * an AI mech (single player, DAT_1024ffcc == 0) goes on to state 4 there, an ordinary death */
void combat_set_auto_eject(int on);
int  combat_auto_eject(void);
int  combat_init(combat_unit *u, prj_archive *a, const char *loadout);
/* The engine's loadout rating of a MEK (0x10041c80, stored at object +0x150 by 0x10041410). */
uint16_t combat_mek_rating(const mek_def *d);
/* the player's heat dissipation by difficulty (MW2DIF +5; engine 0x10041410): per tick x heat sinking, normal /
 * colder than -30 / hotter than 50: Easy 0.001068 / 0.002136 / 0.001068, Medium 0.000763 / 0.001526 / 0.000687,
 * Hard 0.000687 / 0.001030 / 0.000549 (AI 'Mechs: Medium's) */
void combat_set_player_difficulty(combat_unit *u, int difficulty);
void combat_set_spawn_temperature(combat_unit *u, int temperature, int difficulty);
/* the loader's armour factor (engine 0x10041410 / DOS 0x4c760, by MW2DIF +5 difficulty 0 / 1 / 2): front and rear
 * armour (not structure) x 4 for the player; x 3 / 3 / 4 for a unit of alliance 0 (the player's side); x 1 / 3 / 4
 * for any other (enemy, neutral). combat_armor_mult gives the factor, combat_set_armor_mult applies it once */
float combat_armor_mult(int player, int alliance, int difficulty);
void combat_set_armor_mult(combat_unit *u, float mult);
int combat_dos_damage_level(const combat_unit *u, int loc, int rear, int divisor);
/* Advance weapon cycles, heat and shutdown by dt seconds. DOS heat override uses the whole clock ticks elapsed. */
void combat_tick(combat_unit *u, float dt, int clock_ticks);
/* DOS accounts for gait and jet heat between dispatch and cooling. */
void combat_tick_weapons(combat_unit *u, float dt, int clock_ticks);
uint32_t combat_dos_player_weapons(combat_unit *u, int ticks, uint32_t mask);
void combat_tick_heat(combat_unit *u, float dt, int clock_ticks);
/* trigger ready weapons in range at `target` and resolve projectiles now due.
 * distance in game units (cm). Returns damage dealt (rounded). */
/* Trigger every ready weapon whose range covers `distance` (cm). Projectiles are then
 * released over time by combat_tick; collect them with combat_next_projectile. */
void combat_trigger(combat_unit *u, float distance);
/* As combat_trigger, for the weapons whose bit is set in mask (bit i = weapons[i]). */
uint32_t combat_trigger_mask(combat_unit *u, float distance, uint32_t mask);   /* slots starting a volley */
/* AI fire (engine 0x100232b0): one weapon per decision - starting at the unit's selected weapon, each in turn is
 * tried: in its range window (+0x3c .. +0x40), heat + its heat under 65, ready, ammunition, and a roll of
 * rand(refire / (DOS ? 91 : 90) + 1) == 0; the first that passes fires (and stays selected), else the selection moves on.
 * rng(ctx, n) returns 0..n-1. Returns the weapon slot fired, -1 none */
int  combat_ai_fire(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx);
/* As combat_ai_fire, but only the choice (0x100232b0 with an AI program): the weapon that passes stays selected and is
 * returned (-1 none); nothing fires - the AI then sets its trigger (ai_trigger) and the next combat_ai_trigger starts
 * the volley */
int  combat_ai_select(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx);
int  combat_dos_ai_select_at_tick(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx);
/* The weapon step's trigger (engine 0x100437a0, a unit that is up), before combat_tick: the trigger pressed (ai_trigger
 * set, ai_latch clear) starts the selected weapon's volley if it is ready; released (ai_trigger clear, ai_latch set)
 * moves the selection to the next weapon still there (0x10043f80 with 0) - so an AI fires its weapons in turn, one per
 * press. A repeating weapon whose volley ends with the trigger still down fires again after `refire` while selected */
int combat_ai_trigger(combat_unit *u);   /* weapon ID starting a volley, or -1 */
/* Next projectile released and not yet launched: returns the weapon (sim_weapons index) or -1. */
int  combat_next_projectile(combat_unit *u);
/* As above; *first = 1 for a volley's first projectile (the engine plays the weapon sound then). */
int  combat_next_projectile_ex(combat_unit *u, int *first);
/* as combat_next_projectile_ex, also giving the weapon's MEK location (*loc, may be NULL) */
int  combat_next_projectile_at(combat_unit *u, int *first, int *loc);
/* the same, also giving the target the volley latched at its trigger (combat_weapon.homing; -2 none) */
int  combat_next_projectile_h(combat_unit *u, int *first, int *loc, int *homing);
float combat_weapon_damage(int w);
int  combat_weapon_kind(int w);     /* weapon table +0x00: projectile kind (0-2 lasers, 3 SRM/Narc, 4 LRM/Streak, 5 ballistic, 6 PPC, 7 Gauss/flamer) */
int  combat_weapon_has_object(int w);   /* weapon table +0x14: launches a projectile object (the flamer does not) */   /* damage per projectile (weapon table +0x30) */
int  combat_weapon_sound(int w);    /* SNDS index (+0x24) */
int  combat_weapon_visual(int w);   /* projectile object (+0x04) */
/* A projectile of weapon `w` struck location `loc` (1-8). rel_angle: target heading minus the
 * shot's direction of travel (degrees); within +-90 it strikes from behind (rear armour on
 * torsos). Returns the damage dealt. */
int  combat_hit(combat_unit *t, int w, int loc, float rel_angle, unsigned *rng);
/* Relative impact angle in degrees from the DOS projectile's 16.16 velocity. */
float combat_dos_hit_angle(float heading, const int32_t velocity[3]);
float combat_weapon_speed(int w);   /* cm per tick */
float combat_weapon_range(int w);   /* table +0x40, cm */
int   combat_weapon_min_range(int w);
/* JETTISON_AMMO (DOS 0x52b20, Win95 0x10044220): the selected weapon is marked spent and its ammunition total is zeroed.
 * Returns 1 if there was any. */
int  combat_jettison(combat_unit *u, int wi);
#ifndef MW2_RELEASE
/* a critical on the item of the unit's first ammunition bin that can explode (rounds left, not LRM 20 ammunition;
 * 0x100167b0, not silent). Returns 0 when there is none. (Tests: provokes an ammunition explosion.) */
int  combat_crit_ammo(combat_unit *u);
#endif
/* MASC fitted: a critical slot holding an item 5000..5049 (engine loader 0x1004xxxx sets controller +0x43 bit 0x10) */
int  combat_has_masc(const combat_unit *u);
int   combat_weapon_life(int w);    /* ticks */
extern float combat_last_age;   /* the age (slot +0x10 at release) of the projectile combat_next_projectile_* returned last */
int   combat_weapon_drop(int w);    /* table +0x28: 1 = falls under gravity (MG, Streak, Narc, AMS) */
/* Old instant-hit helper (trigger + resolve with range odds); kept for tests. */
int  combat_fire(combat_unit *u, combat_unit *target, float distance, float rel_angle, unsigned *rng);
/* A detached part may have a negative internal counter. The DOS status
 * record at 0x44d07 reports zero for that location. */
static inline float combat_structure_left(const combat_unit *u, int i)
{
    return u->internal[i] > 0 ? u->internal[i] : 0;
}
int  combat_health(const combat_unit *u);
/* The pilot overrides a pending shutdown (engine flag 8, message "Shutdown sequence overridden"). */
void combat_override(combat_unit *u);
/* Jump jets and vertical motion for dt seconds; `jetting` = jet input held. Gravity 0.0296
 * cm/tick^2; jetting: a = (ddy - g)(1 - 0.0362 vy) while rising; jet heat jets x 3/512 per
 * tick; landing faster than 16.154 cm/tick damages both legs by the excess x 1.5476.
 * Gravity = planet g x 0.0296; the damping divisor is the planet's (not a constant).
 * Returns 1 while airborne. */
int  combat_jets(combat_unit *u, int jetting, float dt, unsigned *rng);
/* the vertical displacement (cm) combat_jets would make this frame - for the 3D move test (engine 0x10019310 ->
 * 0x1000b5e0); nothing is changed */
typedef struct { float dy, vy; int ticks, landed; } combat_motion;
float combat_jets_dy(const combat_unit *u, int jetting, float dt);
int combat_jets_motion(combat_unit *u, int jetting, float dt, unsigned *rng, const combat_motion *motion);
void combat_dos_masc_heat(combat_unit *unit);
/* Predict steering after this frame's fuel burn without changing the tank. */
enum { JETS_OFF, JETS_HELD, JETS_FIRING };
int combat_dos_jet_state(const combat_unit *u, int jetting, int ticks);
int combat_dos_jets(combat_unit *u, int jetting, int ticks);
void combat_apply_dos_motion(combat_unit *u, unsigned *rng, const combat_motion *motion);
/* would combat_jets fire the jets this step (input held, jets fitted and working, fuel left after the step's burn)? */
int   combat_jets_firing(const combat_unit *u, int jetting, float dt);
/* a touch-down at vertical speed vy (cm/tick) as combat_jets lands: fall damage beyond 16.154 cm/tick (Collision Damage on),
 * landed_vy set, y = ground, vy 0 - a harmless 3D impact lands the unit (engine 0x10019c4e -> 0x10019e41) */
int combat_landing_sound(float vy);
/* DOS 0x273d5..0x27406 checks the proposed move before applying leg damage. */
static inline int combat_motion_landing_sound(const combat_unit *u, const combat_motion *motion)
{
    return motion->landed || u->y + motion->dy < u->ground ? combat_landing_sound(motion->vy) : 0;
}
void combat_land(combat_unit *u, float vy, unsigned *rng);
/* Collision speed is in cm/tick. Heading and torso twist are supplied
 * separately in degrees so DOS can compare the bearing in 16.16 units. */
enum { COMBAT_DOS_WALKABLE_NORMAL_Y = 46341 };  /* 16.16, strict comparison */
int32_t combat_dos_collision_damage(int32_t speed);
void combat_collision(combat_unit *u, float speed, const float normal[3], float heading, float twist, unsigned *rng);
/* A unit-unit contact (engine 0x1000c160 -> 0x1000c1f0): dv = the relative speed of the two (cm/tick, 3D); n = the
 * contact normal from the other unit's centre toward this one's (unit length, y up);
 * other_tons scales a hit from above (head). Damages this unit only (each unit's own controller reports its contacts). */
void combat_collision_unit(combat_unit *u, float dv, const float normal[3], float heading, float twist,
                           int other_tons, unsigned *rng);
/* forward jet thrust (input +0x20, 0x10019310): with the jets on, thrust goes along the heading
 * instead of up and the mech glides level (no fall while not climbing). Adds to *hvel (cm/tick)
 * the horizontal speed change for this step. */
void combat_jets_forward(combat_unit *u, int on, float dt, float *hvel);
int   combat_out_of_weapons(const combat_unit *u);   /* 0x10020880 */
float combat_max_range(const combat_unit *u);   /* game units (cm) */

#endif
