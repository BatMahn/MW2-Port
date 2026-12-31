/*
 * msim.h - a mission running: the MTBL interpreter driving the spawned groups.
 *
 * The engine's AI reads each group's current order node (0x10014520); this is a
 * simplified stand-in for that AI: a group leader turns toward the target of
 * its current "reach"/"leave" order (a nav point) or "destroy" order (another
 * group, or UserStar = the player) and walks at its loadout speed; followers
 * hold their formation slots. No combat, terrain or collision yet. Nav radius
 * defaults to 20,000 units as in the engine (0x10009b80).
 */
#ifndef MW2_MSIM_H
#define MW2_MSIM_H

#include "ai.h"
#include "combat.h"
#include "fx.h"
#include "mech3d.h"
#include "mtbl.h"
#include "prj.h"

#define MSIM_MAX_NAVS 64

/* flying debris (engine 0x10015230 / 0x100152e0 / 0x100156f0): chunks thrown by explosions */
#define MSIM_MAX_DEBRIS 128
#define MSIM_DOS_CHUNK_COUNT 32
typedef struct {
    int     kind;            /* 0 / 1: CHUNKER1 / CHUNKER2; 2: a blown-off part (actor, part); 3: a world debris node (world part) */
    int     object;          /* WTB fragment index for a world debris node */
    int     actor, part;     /* kind 2: actor index (-1 = the player) and its part index */
    const mech3d_part *dos_limb; /* kind 2: shape in the representation active when it detached */
    float   p[3], v[3];      /* cm, cm/tick */
    float   ang[3], spin[3]; /* degrees, degrees/tick */
    int32_t until;           /* visible until this tick; 0 for a hidden DOS chunk */
    int     moving;
    int     dos_hidden;      /* unlinked before the effect slot expires */
    int     dos_draw_seq;    /* world insertion order when a pooled chunk becomes visible */
    int     dos_chunk;       /* pooled chunk index + 1, or zero for unpooled debris */
    int     dos_body;        /* index in the shared physics pool */
    unsigned dos_rot_left;
    int32_t dos_rot[9];
    int32_t dos_mount_pitch;
    int     dos_limb_collidable;
    int     dos_limb_slot;       /* detached object pool, separate from the physics body */
    int     dos_limb_sequence;   /* collision-list sequence of the original representation */
    int     dos_mount_pitch_pending;
    int32_t dos_velocity[3], dos_spin[3], dos_bottom;
    int32_t dos_centre[3];   /* sphere centre relative to the model origin */
    int32_t dos_hit_points;  /* 16.16 detached part durability (DOS 0x2b5ca) */
} msim_debris;

typedef struct {
    char  name[17];          /* the BWD record name (YELLNAV1): what MTBL orders refer to */
    char  label[22];         /* NAVP name ("Nav Epsilon"), 21 chars like the engine (0x1003ee80); "" = unnamed */
    int   shown;             /* NAVP +16 nonzero: a nav the player can reach / see (0x10009b80 tests it) */
    int   selectable;        /* the player can cycle to it: NAVP +16 nonzero and +22 == 0 (3dfx 0x1001cea0) */
    int   team;              /* NAVP +22: the star allowed to navigate to it. */
    float x, y, z, radius;   /* y: the nav point's height (NAVP; the altitude tape's target marker) */
    unsigned cls;            /* NAVP +0x1a: the objective nodes attach it by this class (0x1003ff60) */
    int   visited;           /* the player has reached it (0x10009b80 flag 0x20: scan nodes) */
} msim_nav;

#define MSIM_MAX_SHOTS 768
#define MSIM_DOS_MAX_SHOTS 175

/* a thing (structure, index into msim.bld) as a lock / homing target - the engine's target kind 0x400 (mech +0xdc,
 * missile slot +0x34): player_lock_target, combat_unit.lock_target, msim_shot.homing */
#define MSIM_TGT_THING(b)  (-1000 - (b))
#define MSIM_IS_THING(t)   ((t) <= -1000)
#define MSIM_THING_OF(t)   (-1000 - (t))

typedef struct {
    float x, y, z, vx, vy, vz;   /* cm, cm per tick */
    int32_t dos_vel[3];          /* DOS flight retains the 16.16 components between frames */
    int32_t dos_pitch, dos_yaw; /* Last DOS model rotation in 16.16 degrees. */
    int dos_draw_seq;            /* world insertion order when the projectile is launched */
    int dos_slot;                /* index in the DOS mission's projectile pool */
    float ax, ay, az;            /* acceleration, cm/tick^2 (+0x14..+0x1c): at launch (0, -drop flag x planet gravity, 0);
                                  * a guided missile's is replaced by the guidance each tick, gravity and all (0x10045910) */
    float life;                  /* ticks left */
    int   weapon, owner;         /* owner: actor index, -1 = the player */
    int   homing;                /* guided at this actor (-1 the player, -2 none, MSIM_TGT_THING(b) a thing): engine 0x10045910 */
    float age;                   /* ticks flown (guidance starts after the first, +0xc0) */
    int   prox;                  /* +0x38 bit 0x8000: guidance found it within 1 m of the target's position (0x10045910);
                                  * the next tick it hits the target there (0x10044f60) */
    unsigned id;                 /* serial number, 1.. (shots are not kept in order: the camera follows one by id) */
#ifndef MW2_RELEASE
    float aim_o[3], aim_d[3];    /* TEST ONLY: the player's aim line when it was fired (the eye, the reticle's direction) */
#endif
    int   first;                 /* drawing only: the first projectile of its weapon's volley (combat volley_start) - the
                                  * Titanium engine gives that one a light (mercsw 0x1006c470 / 0x1006cd6c) */
} msim_shot;

/* the engine's integer servo (0x1003b700 set-up, 0x1003b740 step): value += (now - t) x (target - value) / tau in ticks,
 * integer arithmetic, snapped to the target when the step would reach or pass it; t = now on every step */
typedef struct { int32_t t, target, value, tau; } msim_iservo;
/* a unit's aim range (0x10018a20 set-up, 0x10044810 step): range = unit +0xa8 servo (value +0xb0: the aim ray's hit
 * range, drifting back to 50000 with tau 20 s), conv = unit +0x98 servo (value +0xa0, target +0x9c = +0xb0, tau 0.2 s):
 * the shots converge on the aim ray at conv.value (0x100448e0) */
typedef struct { msim_iservo range, conv; int ok; } msim_aim;

typedef struct {
    mtbl_logic   logic;
    world_actor *actors;
    int          actor_count;
    msim_nav     navs[MSIM_MAX_NAVS];
    int          nav_count;
    float        player[3];      /* the player's position (game units) */
    combat_unit *units;          /* one per actor (owned) */
    int         *armed;          /* actor has a loadout */
    combat_unit  player_unit;    /* the player's mech (TBR00STD unless set) */
    float        dos_player_target_bearing; /* retained +0xd4 angle used by autopilot without nav points */
    int          player_attacks; /* 1: the player fires (at player_target, or the nearest enemy in range) */
    uint32_t     player_fire_mask; /* weapons that fire (bit i = weapon i); 0 = all */
    int          player_target;  /* actor index the player aims at, -1 = nearest */
    float        player_heading; /* the start point's facing (degrees) */
    float        player_facing;  /* the player's current heading (updated by the front end) */
    unsigned     rng;
    uint16_t     dos_random[127]; /* Watcom draws, seeded once and reused by DOS rand (0x4a070). */
    unsigned     dos_random_index;
    int          dos_boot_ticks;  /* startup time before the first supplied simulation frame */
    int          dos_frame_ticks;
    int32_t      dos_effect_tick; /* current DOS world tick, even during pre-step player movement */
    int          dos_effect_age_on_spawn; /* elapsed ticks charged in the upcoming effect pass */
    int          dos_listener_ready;  /* DOS assigns the first camera after moving the units. */
    int32_t      dos_gaussian[128];
    unsigned     dos_gaussian_index;
    msim_shot    shots[MSIM_MAX_SHOTS];
    int          shot_count;
    unsigned     dos_chunk_left[MSIM_DOS_CHUNK_COUNT];
    int          dos_chunk_kind[MSIM_DOS_CHUNK_COUNT];
    int32_t      dos_chunk_rot[MSIM_DOS_CHUNK_COUNT][9], dos_chunk_sphere[2][4];
    int          dos_chunk_count;
    unsigned     dos_anim_phase;   /* DOS local-matrix normalization period */
    struct msim_scene_seed *dos_scene_seeds;
    int          dos_scene_seed_count;
    int         *dos_anim_order;   /* actor animation task creation order */
    int          dos_anim_count;
    const mech3d *dos_player_model;
    const anim_set *dos_player_anim_set;
    anim_player *dos_player_anim;   /* player gait prepared by the front end for this frame */
    int          dos_player_anim_seq, dos_player_gait, dos_player_anim_rate, dos_player_anim_held;
    int          dos_player_anim_event, dos_animation_ready;
    int          dos_power_request;  /* pending controller command: -1 shutdown, 1 restart */
    void       (*on_dos_player_targets)(void);  /* selector commands between weapon release and lock */
    void       (*on_dos_player_gait)(void);  /* player gait sounds during the controller pass */
    void       (*on_dos_player_late_controls)(void);  /* weapon selection, jettison and MASC before the power switch */
    void       (*on_dos_world_sound)(void);  /* scenery sound tasks after pooled debris */
    unsigned     dos_player_anim_phase;   /* phase at the player skeleton allocation */
    uint8_t      dos_shot_kinds[MSIM_DOS_MAX_SHOTS];
    int32_t      dos_shot_radius[MSIM_DOS_MAX_SHOTS];
    int          dos_shot_slots;
    mech3d       pl_mech;        /* the player's collision model (Timber Wolf) */
    int          pl_mech_ok;
    float       *height;         /* per actor: model height (cm), for muzzle and aim points */
    int32_t     *wreck_until;    /* per actor (+1 for the player, last): the death sequence's end, ticks */
    float       *twist_limit;    /* per actor: MGEO +0x14 (deg); 361 = turrets turn freely */
    int          hits, misses;   /* projectile statistics */
    ai_library   ai;             /* the AIT programs */
    ai_dos_nav   dos_nav;
    float      (*obstacles)[4];  /* building footprints: min x, max x, min z, max z (cm) - broad phase */
    int         *obstacle_part;  /* world part index for each footprint (faces tested) */
    int         *los_terrain;    /* the terrain-sized world parts (> 300 m: hills, ice walls, mesas) - not footprints, but they
                                  * block a shot's line (los_blocked); with their x / z boxes */
    float      (*los_terrain_box)[4];
    int          los_terrain_count;
    const mech3d *world;         /* the mission's world (not owned; must outlive the sim) */
    int          obstacle_count;
    int          flank_slots[8]; /* attackers per slot around the player */
    float       *avoid_turn, *avoid_thr, *avoid_next;   /* per actor: held avoidance output */
    float       *avoid_len;      /* per actor: the avoidance probe's length factor (engine +0x192), kept while a side is set */
    float       *air_speed;      /* per actor: horizontal speed carried while airborne (cm/s) */
    int         *avoid_side;
    ai_mind     *minds;          /* per actor */
    int          ai_ok;
    combat_planet planet;        /* the mission's PLNT values */
    int32_t      dos_slope_limit; /* PLNT movement threshold in 16.16 */
    /* called for every projectile launched; first = the volley's first (weapon sound) */
    void       (*on_shot)(void *user, int weapon, int owner, int first, float x, float z);
    int        (*dos_warning_view)(void *user, const float convergence[3], const float target[3],
                                  const float shooter[3], float heading);
    int          shot_loc;       /* during a player's on_shot (owner -1): the weapon's MEK location (slot +0x28) */
    /* weapon effects (fx.h): type and position (cm, game coordinates) - impacts on mechs and the
     * ground (engine 0x10045d00), and a mech's death explosion */
    void       (*on_effect)(void *user, int type, const float pos[3]);
    int          fx_player_hit;   /* while on_effect runs for a hit on the player still alive: the effect type's flag 0x4000
                                   * (0x10045557) - its sound is not halved in the cockpit (0x1004643b) */
    float        fx_rot[9];       /* while fx_rot_ok: the orientation of the effect on_effect is starting - a muzzle flash's /
                                   * jet flame's mount node (0x10044a70: the node's world matrix copied to the effect object) */
    int          fx_rot_ok;
    int          fx_refused;      /* set by on_effect when the effect pool refused the effect (0x10045d00: a neighbour of the
                                  * type within 5 m, or no free slot) - then neither the effect nor its chunks */
    void       (*on_sound)(void *user, int sound, const float pos[3]);   /* a positional sound at pos (footsteps ...); -1 = the collision clang; pos NULL = a cockpit sound at volume 0x32 */
    void       (*on_radio)(void *user, const char *sound, const char *text);   /* mission radio and optional DOS text fallback */
    /* the player's death sequence starts (controller case 4's first run, 0x1001a180: 0x1001be40 the death explosion), just
     * before its explosion: the front end moves the camera then, as the engine's player input 0x1001adf0 (state 4:
     * 0x1002df20, camera mode 1) runs before the unit updates in each frame (0x1000908e / 0x10009093) - unless the
     * death came inside the player's own update (combat_unit.down_in_update), whose case 4 runs at once */
    void       (*on_player_down)(void *user);
    void       (*on_player_impact)(void *user, const int32_t direction[3]); /* DOS projectile direction in 16.16 */
    anim_player *anim_pl;         /* per actor: the walk animation's key player (engine 0x1000dec0 / 0x1000b3a0) */
    int         *bump_with;       /* per actor: the mech it is in contact with (+2; 1 = the player), 0 none */
    float      (*contact_frac)[2];   /* per actor: the sub-cm part (x, z) of the last contact projection, added to the next move
                                  * (the engine's positions are floats / 16.16; integer cm lost the slow slide round a mech) */
    float       *across;          /* per actor: the ground velocity across the heading (cm/s, + right) a contact or a wall impact
                                     * left, easing off at 1/45 a tick (engine 0x10019310's one velocity vector) */
    float       *contact_acc;     /* per actor: in contact with a mech or a wall, the time (s) not yet run in 1/30 s moves */
    int         *contact_hold;    /* per actor: 1/30 s moves left in contact mode without a touch (msim_step) */
    int          no_player_muzzle;   /* the viewer's cockpit: the player's own flashes would fill the view */
    void        *shot_user;
    unsigned     player_class;   /* USERSTAR GPS +0x18: UserStar's class for the objective nodes */
    int          player_tex;     /* the player's star's STAR entry +0 (its table, GPS +4): the camo / insignia slot offset,
                                  * as every unit's (mech3d world_actor.tex_offset) */
    char         player_skel[17], player_loadout[17];   /* from USERSTAR.BWD (shell), else Timber Wolf */
    char         player_rec[17];   /* the record holding the player's GPS (USERSTAR, a trial's <xxxx>STAR, TNx#USS1): node targets by that name are the player */
    int32_t      now;            /* ms */
    /* mission end (engine 0x10009f50 / 0x100374e0): the player's star (table 0) result or the player's
     * destruction starts a 1820-tick (10 s) end sequence, then the mission is over */
    int          outcome;        /* 0 running / none, 2 successful, 3 failed, 4 time exceeded */
    int          ending, over, player_lost;
    int          debug_invulnerable;   /* tests only: the player's destruction is ignored */
    /* the cheat codes (Win95 MW2.DLL 0x1004b9f3, glview.c cheat_key) */
    int          hang_around;    /* "hangaround" (DAT_101596c0): a decided mission does not end (0x1000ffa9) - only the
                                  * player's destruction or Ctrl+Q does */
    int          cheat_kill;     /* unit + 1 to destroy on the next step ("gankem" / "enolagay"), 0 none */
    int          cheat_nuke;     /* with it: the nuke at the unit instead ("enolagay", StartNuke) */
    float        nuke_pos[3], nuke_r, nuke_max, nuke_left;   /* the nuke's blast: centre, radius, its limit (cm), ticks left */
    int          lairdo;         /* "lairdo" (Win95 g_lairdoCheat, NextTarget 0x10054043): orders to all points reach every unit on the player's side */
    int32_t      end_at, ended_at;   /* ms */
    /* ejection (player_unit.ejected / intact_out, combat.h): state 5 holds the end back 0x389 ticks - the controller
     * (0x1001adf0) sets the end flag DAT_1024c568 only then, the end sequence (0x100374e0) follows */
    int32_t      eject_at;       /* sim ms the state 5 deadline was armed (0 none, -1 waiting for the DOS controller) */
    int          player_counted; /* the player's own loss is in the career counters (0x10016280: +0x34 / +0x36) */
    unsigned     shot_serial;    /* the last msim_shot id given */
    unsigned     player_last_shot;   /* missile id available for the next weapon camera selection */
    void (*log)(void *user, const char *line);
    void        *log_user;
    int          player_vertical; /* 1: msim_step stands the player on the terrain (headless tools) */
    uint8_t      career[80];   /* MW2CAR.CFG counters */
    int          dos_impact_owner; /* last impact source until a unit takes damage */
    int          music_track;
    int          chunky;       /* Combat Variables CHUNKY EXPLOSIONS (MW2SND.CFG +0x24): debris chunks; 0 = none (ASSUMED meaning) */
    int          collision_damage, difficulty;   /* Combat Variables (MW2DIF.CFG) */  /* the mission's CD track (MUSI -> MUS "trackNN" = "NN 0"), 0 = none */
    msim_debris  debris[MSIM_MAX_DEBRIS];
    int          debris_count;
    void        *terrain;        /* walkable surfaces from the world (types 0 and 5), see msim_ground */
    /* Lancemate orders (engine 0x10014390 / 0x10014290; the 3D edition's COMMAND COMPUTER, 0x10260950..) */
    prj_archive *arch;
    float       *online_at;      /* per actor: sim ms the mech comes online (start-up, engine 0x1001a180 state 0 -> 2) */
    float        player_online_at;
    unsigned    *fly_seen;       /* [actor + 1] (0 the player): the blown-off locations already sent flying (blow_offs) */
    float       *radius;         /* per actor: contact radius, cm (MGEO int[6]; engine 0x1000ba20 touches at r1 + r2) */
    float        player_radius;
    float        player_vel[3];  /* the player's velocity, cm/tick (x, y, z; set by the front end): mech contacts use the
                                  * relative speed (engine 0x1000c160) */
    /* the player's autopilot obstacle avoidance (DOS 0x2db80 / 0x100201c0 on the player's unit record): +0x18a avoid side,
     * +0x182 the object the first blocked probe hit (nonzero: avoiding), +0x186 the next check (ticks), +0x18c the probe
     * length factor */
    int          pav_side, pav_hit;
    float        pav_next, pav_len;
    int          fx_light_ok;
    int        (*unit_flank)[8]; /* per actor: attackers per manoeuvre 1 slot round it (DOS record +0x19c; the player's: flank_slots) */
    int         *ai_focus;       /* per actor: the attacker it turned on (0x10012520): -1 the player, -2 none */
    int         *ai_who;
    int         *powered_down;   /* per actor: shut down by a rest / hold node (states 10 / 11, mech +0xa0 |= 3) */
    int          sd_at_once;     /* the DOS rule for input +0x43 (self-destruct): destroyed at once (MW2.EXE 0x27785 ->
                                    0x265f0); else the 3D editions' state 7, 0x16a ticks first (0x1001a180) */
    int32_t     *sd_at;          /* per actor: the self-destruct's time (sim ms; 0 none) */
    /* the DOS end (MW2.EXE 0x16e80, set by the front end for the DOS look): the player's star resolved, the radio idle -
     * "Press any key to exit..." once more than 3 s (whole seconds, clock / 0xb6) have passed, any key then ends
     * (0x45d80), and the mission ends by itself past 0x14 s; else the 3D editions' CTRL-Q prompt and 0x71c ticks */
    int          dos_end, dos_prompted;
    int32_t      dos_resolved_s;
    int         *seen_node;      /* per actor: the star's node last applied (0x10014520 runs on a change) */         /* per actor: whom it attacks (state 3), -1 the player, -2 none */    /* PLNT payload +0x38 == 0: explosions may take the scene light (0x1003de48 -> DAT_1025a6a8) */
    float       *centre_h;       /* per actor: centre above the feet, cm (MGEO int[0]: the climbable rise) */
    float        player_centre_h;
    float       *draw_lift;      /* per actor: the model hangs this far above the feet (aircraft / dropships: the centre height) */
    int         *cmd;            /* per actor: commanded AI state (2 attack, 5 follow, 7 patrol, 8 godirect, 11 shutdown), 0 none */
    int         *cmd_target;     /* per actor: the commanded actor or MSIM_TGT_THING for attack, -1 none */
    int         *engage;         /* per actor: engine +0x154 "engage at will" (0x100124a0: 0 in the player's star, 1 elsewhere) */
    int         *mate_target;    /* per actor: the enemy it was last fighting (engine condition 6, 0x10013090), -1 none */
    int         *defend_leg;     /* per actor: Defend patrol point 0-3 around the defended mech (0x10013f00), +4 once one is reached */
    int          star_post;      /* a starmate's sighting posted to the player (its leader): target actor + 2, 0 = none */
    int          player_victim;  /* unit the player last hit or bumped in DOS, -1 if none */
    int          radio_busy;     /* set by the front end while mission radio is queued or playing (DAT_1024f6bc) */
    int32_t      end_flush_at;   /* the end sequence's radio flush time (0x10031640, 264 ticks in), ms */      /* a starmate posted a sighting to its leader, the player (0x100141e0), this step */
    int          player_nav;     /* the player's selected nav point (index into navs), -1 = none: Disengage's goal */
    int          star_formation; /* the player's star formation (0..5 echelon left .. wedge), -1 = as spawned */
    int          last_cmd[8];    /* per point (0 = all): the last command's menu index (0x10264468; 7 = "No Cmd") */
    void       (*on_message)(void *user, const char *text, int voice);   /* order acknowledgements (0x10031810) */
    unsigned char *msg_seen;     /* per actor: its death has been announced */
    /* destructible world objects: GT chunks {i16 intact node, i16 destroyed node, .., +16 i16 hit points, +18 type,
     * +20 flags, +24 name[22], +46 sub-name[22]} (engine OBJ/GT handler 0x1003eb5c -> thing table 0x101e0280:
     * +0 flags, +8 hit points; damage 0x10046c20; destroyed: explosion 0x10045c30, swap 0x10046a90) */
    struct msim_building { int intact, destroyed, hp, type, inspected, side, flags; char name[23], sub[23]; float mn[3], mx[3]; } *bld;   /* side: alliance (AFFL team, 0x10019060; 2 none); flags: GT +20 (thing record +0) */
    int          bld_count;
    int          dos_thing0_part; /* world part for the first GT record, -1 if absent */
    int          world_dirty;    /* a building changed: the front end re-uploads the world mesh */
    struct world3d_paths *paths; /* path tasks (PTBL): world parts flagged `moving`, placed every step (NULL: none) */
    char         scene[17];
    int          world_rebuild;  /* the collision surfaces are rebuilt at the next step */
    int          buildings_destroyed;
    uint8_t     *inspected;
    /* missile lock (engine 0x10044560): set by the front end - the selected weapon (player_unit slot) and the aim
     * (torso facing / pitch, degrees); kept here - player_lock: bit 0x8000 target in the 16-degree window and range,
     * 0x40 acquiring, 0x80 locked (after 0x16a ticks) */
    int          player_sel_w, player_lock_target;   /* -1: none; an actor, or MSIM_TGT_THING(b) a structure */
    int          dos_warning_target;                /* target from the previous frame's selection update */
    int          player_aim_free;  /* 1: with no target the player fires along the aim (the front end; missionsim keeps the nearest enemy) */
    float        player_aim_yaw, player_aim_pitch;
    float        player_eye[3];    /* the aim ray's origin: the player's eye object (unit +0x44, the EYEO node - the camera's), */
    float        player_conv;      /* the convergence range the player's shots aim at (unit +0xa0; trace only) */
    int          reticle_actor, reticle_bld;   /* the unit the player's aim ray last struck (0x10044810 -> DAT_1025a664, kept
                                                * while the ray strikes nothing): an actor, or a thing (building); -1 none */
    msim_aim     player_aim;       /* the player's aim range servos (unit +0xa8 / +0x98) */
    /* area damage (0x10046490 -> 0x10046700): live effects of the damaging types (0x1025b180) with their place, radius
     * (the effect object's geometry +0x40) and end tick; Combat Variables SPLASH DAMAGE (MW2DIF +2, DAT_1024ac6c + 2) */
    struct msim_area { int type, dos_slot; float pos[3], r; int32_t end, dos_ticks_left; } area[64];
    int          area_count, splash;
    float        fx_radius[32];
    int          dos_pool_count;
    fx_pool_slot dos_pool[FX_LIVE];
    msim_aim    *aim;              /* per actor: the same (stepped as each projectile leaves, 0x10043e2d) */
    int          player_eye_ok;    /* world cm, set by the front end each frame (0x10044950); 0: the body point pl_h x 0.7 */
    int          player_lock;
    float        player_lock_ticks;
    float       *ai_lock;         /* unused: the AI's missile lock is ai_mind.lock / lock_ticks (engine 0x10044560) */
    float       *provoked;        /* per actor: seconds left of "my group is under attack" (engine 0x10014110 / 0x10012de0) */         /* per actor: ticks its target has been held (AI lock, ASSUMED: the same 2 s) */
    mech3d       pl_pit;          /* the player's cockpit representation (repr 4 on the full skeleton): its collision */
    int          pl_pit_ok;        /* model while the view is the cockpit (player_cockpit) */
    int          player_cockpit;   /* 1: the camera is in the cockpit (mode 0; the front end sets it, default 1) */
    int          player_external;  /* DOS distance-ranked representation in an external camera */
    unsigned char player_col_repr;
    /* levels of detail in the collision list (3Dfx 0x100267d0 -> 0x10026330 -> 0x10026430, DOS 0x37580 -> 0x37060): a unit's
     * pieces are those of the representation it is DRAWN at - picked each frame by its distance from the camera - so shots,
     * probes and the aim ray meet that representation's spheres. cam_*: the render camera (the front end sets it each
     * frame; unset: the player's eye) and its LOD scale camera +0xa0 (2 x zoom / quality at the 640 reference) */
    float        cam_eye[3], cam_a0;
    int          cam_ok;
    unsigned char *col_repr;       /* per actor: the representation 0-3 in the collision list */
    mech3d     (*col_lod)[3];      /* actors, then player: representations 1-3, loaded when first needed */
    unsigned char (*col_lod_ok)[3];
#ifndef MW2_RELEASE
    int          no_col_lod;       /* TEST ONLY (MW2_NO_COL_LOD): representation 0 for every unit, as before */
#endif
    float        player_twist;     /* the player's torso twist, degrees (the front end; poses the collision models) */
    mech3d       pl_shown;        /* the player's mech as drawn (posed with animation and twist): its mounts */
    int          pl_shown_ok;      /* per actor: inspected by the player's side */
    void        *message_user;
    /* the engine's collision list order (0x1000db80 / 0x1000dc60 put every entry at the HEAD of DAT_1024b320): per world
     * part its insertion number - the load's (record includes depth first, OBJ chunks in order; the BLK..ENDB objects
     * after the whole load, 0x10024fe0) or, for a destroyed variant, its swap's (0x10025180 -> 0x10025450); the list
     * runs from the highest. Filled by msim_set_world (clist_order) and building_swap */
    int         *clist_seq;
    int          clist_seq_n, clist_next;
    int          dos_initial_lods_ready; /* the origin pass precedes the first posed camera */
    struct msim_dos_hull {
        const mech3d *repr;
        int unit, sequence;
        unsigned char camera_repr;
    } *dos_hulls;                 /* current collision representations in newest-first order */
    int          dos_map_lods_valid, dos_map_lods_half_z;
    int32_t      dos_map_lods_at;
    float        dos_map_lods_eye[3], dos_map_lods_scale;
} msim;

/* Lancemate orders. point 0 = all points, 1 = Point 2, 2 = Point 3 ... (the lance position, engine object +0xc).
 * order = the AI state the engine commands: MSIM_CMD_*; target = the player's selected target (actor index, MSIM_TGT_THING for an attack, -1 none).
 * Returns 1 if the order was given, 0 if not (no such point, or attack/defend without a target). */
enum { MSIM_CMD_ATTACK = 2, MSIM_CMD_ENGAGE = 3, MSIM_CMD_JOIN = 5, MSIM_CMD_DEFEND = 7, MSIM_CMD_DISENGAGE = 8,
       MSIM_CMD_SHUTDOWN = 11 };
int  msim_command(msim *s, int point, int order, int target);
/* actor index of a lance point (1 = Point 2 ...), -1 if there is none or it is destroyed */
int  msim_point_actor(const msim *s, int point);
/* the COMMAND COMPUTER "Status:" index (engine 0x10064570: AI state + 1; 13 Destroyed), 0 = none */
int  msim_point_status(const msim *s, int point);
/* Change Formation (engine 0x10064540 -> 0x10018c70): 0 echelon left, 1 echelon right, 2 line abreast,
 * 3 line astern, 4 vee, 5 wedge (FORMATNS FTBL echelonl .. wedge). Returns 0 on success. */
int  msim_set_formation(msim *s, int formation);
/* INSPECT_TARGET (engine action 0x12 -> input +0x3a, handled at 0x1001d5xx): the player's side inspects the target -
 * a mech (actor >= 0) or a structure (thing >= 0, index into bld) - when within its radius + 200 m; marks it for the
 * scan objectives (MTBL_K_SCAN). Returns 1 "Inspection successful", 2 "Target is beyond inspection radius", 0 nothing
 * (no target, or already inspected). */
int  msim_inspect(msim *s, int actor, int thing);   /* 1 inspected, 2 out of range, 3 inspected before, 0 no target */
/* the structure nearest the aim line within cone degrees (for TARGET_AT_RETICLE), -1 none */
int  msim_aim_thing(const msim *s, float yaw_deg, float cone_deg, float *distance);
/* the engine's weapon table +0x18: the weapon is guided (LRMs, Streak SRMs, Narc) */
int  msim_weapon_guided(int weapon);
int  msim_dos_masc_failure_roll(msim *s);
/* a thing's lock / homing point (engine 0x100257a0: its object's world position); 0 when gone */
int  msim_thing_point(const msim *s, int b, float p[3]);
/* its bounding sphere (0x10029890), for the target bracket (0x10022ea0); 0 when gone */
int  msim_thing_sphere(const msim *s, int b, float c[3], float *r);
/* tests: damage destructible object b (index into bld) */
void msim_damage_building(msim *s, int b, float dmg);
extern const char *const MSIM_STATUS_TEXT[14];   /* "None " .. "Destroyed " (0x102609e8) */
extern const char *const MSIM_FORMATION_TEXT[7]; /* "Echelon Left" .. "No Formation" (0x10260958) */

/* actors from world3d_actors(); the sim does not own them. */
void msim_set_dos(int dos);   /* select edition rules before loading a mission */
void msim_use_titanium_16bit(int enabled);
int  msim_init(msim *s, prj_archive *a, const char *scene, world_actor *actors, int count);
/* Count whole 182 Hz clock ticks crossed by a frame. */
static inline int msim_dos_frame_ticks(int32_t now, int32_t dt_ms)
{
    return (int)((((int64_t)now + dt_ms) * 182 / 1000) - ((int64_t)now * 182 / 1000));
}
/* Player landings can detonate ammunition before msim_step advances now.
 * 0x5137e still uses this frame's elapsed ticks for these explosions. */
static inline void msim_begin_effects(msim *s, int ticks)
{
    s->dos_frame_ticks = ticks;
    s->dos_effect_tick = msim_dos_frame_ticks(0, s->now) + ticks;
    s->dos_effect_age_on_spawn = ticks;
}
void msim_dos_animate(msim *s, int dos_ticks);
void msim_step(msim *s, int32_t dt_ms);
/* DOS 0x40bc0: obtain the positional sample's volume, bearing and delay and account for its pitch draw. */
int msim_dos_sound_at(msim *s, int32_t x, int32_t y, int32_t z,
                      int half, int account_pitch, int32_t *bearing, int *delay);
int msim_effect_sound(msim *s, int type);
int msim_dos_sound_pitch(msim *s);
/* STARTUP_MECH on a shut-down player (engine 0x1001b011: state 3 -> 0 when flag 4 is clear or overridden, "Powering
 * up..."): the mech is up again and the start-up runs - online 0x43e + rand(0x16a) ticks later (0x1001ab71). Returns 0
 * (nothing done) while a heat shutdown is still pending and not overridden. */
int  msim_player_restart(msim *s);
/* Skip the end-sequence wait (the engine's key during the ending), or abort a running mission. */
void msim_end_now(msim *s);
/* "Mission successful" / "Mission failed" / "Mission time exceeded" / NULL (engine strings). */
const char *msim_outcome_text(const msim *s);
/* MW2MSN.CFG for the shell (engine 0x1000aba0, 0x9d4 bytes): returns 0 on success. */
int  msim_write_results(const msim *s, const char *path);
/* MW2CAR.CFG for the debriefing (DOS engine 0x00051d20: 80 bytes of u16 counters, each a triple enemy / neutral /
 * friendly - engine 0x102441d5 / d7 / d9): +0x07/09/0B mechs the player destroyed, +0x13 the player's shots,
 * +0x15/17/19 the player's hits, +0x1D end status (DAT_102441dd: 1 normal, 2 ejected, 4 automatic ejection aborted
 * by a hostile atmosphere - the shell never reads it; the engine picks its exit palette 0x10 / 0x11 by bit 4),
 * +0x1E/20/22 mechs destroyed by anyone, +0x34 friendly mechs lost (+0x36 their pilots ejected; the player's own
 * loss counts too, 0x10016280), +0x44/46/48 and +0x4A/4C/4E the same two for vehicles. */
int  msim_write_career(const msim *s, const char *path);
void msim_free(msim *s);
/* obstacles for avoidance (engine 0x100201c0): rays are tested against the world's faces;
 * `world` must stay alive while the sim runs */
void msim_set_world(msim *s, const mech3d *world);
/* The player's autopilot obstacle avoidance (DOS 0x2db80 from the autopilot 0x24ca0; 3Dfx 0x100201c0 from 0x10015c00) with
 * the DOS probe's broad phase (0x3a745, see probe_engine): heading (deg), the velocity (cm/s along / across the heading),
 * the throttle input (fraction of full), reverse (input +0x2f), immobile (physics +0x88 == 0), the bearing error to the
 * nav (deg, wrapped), the saved throttle (+0x17a). Returns 1 while the avoidance steers (the autopilot then skips its nav
 * steering 0x229e0); when it wrote new inputs this check *wrote = 1 with *turn (input +0xc, of 1024) and *thr (input +8,
 * fraction of full); between its checks (every 10 ticks) the inputs are held. */
int  msim_player_avoid(msim *s, float heading, float along, float across, float throttle, int reverse, int immobile,
                       float goal_err, float saved_thr, int *wrote, float *turn, float *thr);
#ifndef MW2_RELEASE
void msim_test_power(msim *s, int actor, int up);   /* TEST ONLY: power an actor down (0) / wake it (1) */
/* TEST ONLY: one AI avoidance probe (0x100204e0 -> 0x100103e0) from p0 to p1 for no unit: 0 nothing, 1 a world entry, 2 a
 * unit's piece; (ox, oz) the centre of what it hit */
int  msim_test_probe(const msim *s, const float p0[3], const float p1[3], float *ox, float *oz);
/* TEST ONLY: the units a shot step o..o+dv strikes (the shots' own test): 1 with the unit (-1 the player), the piece's
 * location (0 none) and the step fraction, 0 for none */
int  msim_test_shot(msim *s, const float o[3], const float dv[3], int *unit, int *group, float *t);
int  msim_test_fire_line(msim *s, int k);   /* TEST ONLY: actor k's line of fire to the player - 1 clear, 0 a unit first, -1 the world */
#endif
/* index of the nearest living armed enemy actor within the player's weapon range, -1 if none */
int  msim_nearest_enemy(const msim *s, float *distance);
/* Terrain height under (x, z) for something at height y (engine 0x10010080): over the world's type 5
 * polygon terrain (upward faces) and type 0 boxes (their tops), the highest surface within 10 m of y,
 * else the highest below y, else 0. */
float msim_ground(const msim *s, float x, float z, float y);
/* Is a structure's geometry directly above this point? The sky tree is ignored. */
int msim_roof_overhead(const msim *s, float x, float y, float z, int sky_root);
/* the height actor i's model root is drawn at: the feet, or (aircraft class 5 and dropships class 8) the feet + the MGEO
 * centre height - DOSBox TAUPSCN1: the dropship hovers about 75 m up (DROPA int[0] 7500), UMBE's gunships (AIRCRFTX/Y,
 * ground-level geometry, int[0] 7500 / 5000) fly */
float msim_draw_y(const msim *s, int i);
/* The DOS controller's object position, including the centre above its feet. -1 is the player. */
float msim_dos_object_y(const msim *s, int unit);
/* First world part struck along a shot segment, or -1. */
int msim_shot_obstruction(msim *s, const float from[3], const float to[3]);
/* jump-jet flames for a unit jetting at (x, y, z) facing heading (via on_effect) */
void msim_jet_flames(msim *s, float x, float y, float z, float heading);
/* the same at the mech's jet mounts (POFO slots 6 / 7) when it has them */
void msim_jet_flames_at(msim *s, const mech3d *m, float x, float y, float z, float heading, float sound_origin[3]);
/* As msim_ground, also giving the chosen surface's normal (n[3]; up for boxes and the flat plane). */
float msim_ground_n(const msim *s, float x, float z, float y, float *n);
int32_t msim_dos_camera_min_y(const msim *s, float x, float z);
/* Locomotion (engine 0x10019310): a step from (x0, z0) to (x, z) at height y is refused when steep
 * ground (normal y < 0.707) within 1 m ahead rises more than the step height (1 m), when the ground is
 * outside the window (more than 10 m up / 100 m down), or inside a type 1 obstacle. */
int  msim_can_step(const msim *s, float x0, float z0, float x, float z, float y);
/* Repeat a stationary debris contact, then apply the DOS landing test. */
void msim_dos_retry_debris(msim *s, int actor, const float pos[3], const int32_t velocity[3]);
/* Mech-mech contact (engine 0x1000ba20): every unit is a sphere (MGEO radius, centred centre_h above the feet). A move of
 * unit `self` (-1 the player) from centre p0 to centre p1 touches another unit when the centres come closer than
 * r1 + r2 and closer than before. Returns the unit touched (-1 the player, else an actor; -2 none) with the contact normal
 * n (from its centre toward p1, unit length), its centre c, r1 + r2 (*rr) and its velocity ov (cm/tick). */
/* Returns 1 when a detached part wins the DOS sphere scan. The same move
 * then skips solid spheres and still tests terrain and scenery faces. */
int  msim_dos_kick_debris(msim *s, int actor, const float start[3], const float end[3], const int32_t move_velocity[3]);
int  msim_unit_contact(const msim *s, int self, const float p0[3], const float p1[3], float n[3], float c[3], float *rr, float ov[3]);
/* Movement also shatters wrecks it runs into in DOS mode. */
int  msim_move_unit_contact(msim *s, int self, const float p0[3], const float p1[3], float n[3], float c[3], float *rr, float ov[3]);
int  msim_can_step_hr(const msim *s, float x0, float z0, float x, float z, float y, float H, float R);   /* H centre height, R contact radius (MGEO) */
/* the same in 3D: the move also rises / falls by dy (an airborne unit's frame, combat_jets_dy; engine 0x10019310 ->
 * 0x1000b5e0 tests the whole (x, y, z) segment, extended by (1 - |u.y|) R + |u.y| H) */
int  msim_can_move(const msim *s, float x0, float z0, float x, float z, float y, float dy, float H, float R,
                   int debris_contact);
int  msim_dos_contact_enabled(const combat_unit *mover);
/* the same sphere test without the closing rule, against unit `other` only (-1 the player): is p1 inside its sphere?
 * (the engine's push-out of a unit set down inside another, 0x1000ba20) */
int  msim_unit_inside(const msim *s, int self, int other, const float p1[3], float n[3], float c[3], float *rr, float ov[3]);
/* The second try after a mech-mech contact (engine 0x10019310 -> 0x10019a61): the move from the old centre p0 to the end
 * projected onto the sphere (centre q, r1 + r2 = rr) of the move's end p1 is tested again; the end lies on the sphere, so
 * whether it is "inside" (refused: the velocity doubled, 0x102473d4) is decided by rounding - the engine's own arithmetic
 * emulated here (3D floats ~50 %, DOS whole cm ~12 %, msim_dos_int). 1: refused. */
int  msim_contact_retest(const float p0[3], const float p1[3], const float q[3], float rr);
/* A unit found on the rebound becomes the source of the contact normal and velocity. */
int  msim_dos_unit_impact(msim *s, int self, const float start[3], float height, float radius, int hit,
                          const float centre[3], float normal[3], float combined_radius,
                          const float vel[3], float other[3], float end[3], float bounce[3]);
/* the representation actor k is drawn and collided at (0-3; see col_repr) and its collision model, posed as the unit */
typedef struct {
    float eye[3], yaw, pitch, lod_scale, far_clip;
    int32_t near_clip, focal_x, focal_y;
    int terrain_only;
    int32_t scenery_detail_floor;   /* minimum depth in cm for the first visual LOD switch */
} msim_camera;

void msim_dos_initial_lods(msim *s, float lod_scale);
void msim_camera_lods(msim *s, const msim_camera *camera);
void msim_dos_target_display_lod(msim *s, int actor);
void msim_dos_satellite_lods(msim *s, const float eye[3], float detail_scale, int width, int height);
int  msim_scenery_draw_lods(const msim *s, mech3d *world, const msim_camera *camera);
int  msim_dos_model_lod(const mech3d_part *part, const msim_camera *camera);
int  msim_unit_repr(const msim *s, int k);
const mech3d *msim_unit_hull(const msim *s, int k);
/* A move (x0, z0) -> (*x, *z) refused by msim_can_step_hr (engine 0x1000b5e0 on a world hit, then 0x10019310's second
 * try): the unit ends a quarter of the untravelled distance off the touching point (the hit less the look-ahead R,
 * behind the start when the hit is nearer than R) along the move reflected by the surface (a type 6 sphere: on its
 * surface); if the move there is refused too, it keeps that point when the same object refused it and stays where it
 * was when another did. The velocity (*speed cm/s along heading_deg, signed, and *across cm/s across it, + to the right;
 * across may be NULL: taken as 0 and dropped) becomes the reflected direction x |velocity| x -0.25 (x -0.5 when the
 * second move was refused). n is unused (the hit's own normal is taken). Returns bit 0 when it stayed, bit 1 when the
 * impact is harmless (a climbable face with the feet in the ground window: no damage, no sound, no contact). */
void msim_block_normal(float n[3]);   /* the normal of the surface that refused the last msim_can_step_hr move */
#ifndef MW2_RELEASE
const char *msim_block_what(void);   /* TEST ONLY: the model name of what refused it */
#else
static inline const char *msim_block_what(void) { return 0; }
#endif
int  msim_world_impact(const msim *s, float x0, float z0, float *x, float *z, float y, float H, float R, const float n[3],
                       float heading_deg, float *speed, float *across);
/* the same for a 3D move (msim_can_move): *dy the move's vertical part in, the vertical move made out; *vy the vertical
 * velocity (cm/tick) in (its share of |velocity|), the reflected one out */
int  msim_world_impact3(msim *s, float x0, float z0, float *x, float *z, float y, float *dy, float H, float R,
                        float heading_deg, float *speed, float *across, float *vy, int32_t dos_vel[2], int debris_contact);
/* Inside a type 1 obstacle's XZ box (walls, buildings: engine 0x1000d520, any height)? n = its face normal. */
int  msim_wall_at(const msim *s, float x, float z, float n[3]);
/* Apply damage after a scenery-initiated collision, using the mover's placed torso.
 * Speed is the attempted movement speed in cm/tick. The owner is -1 for the player. */
void msim_world_impact_damage(msim *s, int owner, float speed, const float normal[3], float heading, float twist);
int  msim_impact_sound(const msim *s);
/* the living armed enemy closest to the aim direction (degrees, game yaw) within
 * `cone` degrees and weapon range; -1 if none */
int  msim_aim_target(const msim *s, float aim_yaw, float cone, float *distance);
/* the engine's throttle-to-speed chain (0x1001a180 / 0x100190d0), one frame of `ticks` (182 Hz): *thr = c[0x13] (fraction
 * of full, signed for the player's reverse) servoed toward thr_target; *spd = c[0xb] servoed toward the drive c[10];
 * *vel = the ground velocity along the heading (cm/s) approaching *spd. rev = -0.5 for an AI reversing (input +0x2f),
 * else 1; drive 0 = not up / immobile (c[10] cleared); slow: a walk key flagged 0x10 has run (servo T 90.5 ticks, else
 * 36.2). top = full-throttle speed, cm/s */
/* 1: the DOS edition's integer throttle servo (MW2.EXE 0x49b80: truncating, stalls 5 / 1024 of full short at 30 fps) and
 * servo taus 36 / 91; 0: the 3Dfx DLL's floats (36.2 / 90.5). The front end sets it by edition */
extern int msim_dos_int;
float msim_servo(float cur, float tgt, float T, float ticks);
float msim_dos_len(float x, float y, float z);
int32_t msim_dos_normalize(int32_t v[3]);
float msim_leg_demand(float input, float spd, int player, float gain, int airborne, int autopilot, float prev);   /* DOS 0x27cd4 */
/* Update an airborne wreck with no drive or thrust. Horizontal velocities are cm/s. */
void msim_wreck_step(msim *s, int actor, int32_t origin[3], float vx, float vz, float dt, int dos_ticks);
/* DOS ground approach, directional thrust, and whole-centimetre movement. */
combat_motion msim_dos_lift(const combat_unit *u, const combat_planet *planet, int jet, int ticks, int first_move);
/* A movement floor query applies the DOS slope correction to the settled drive servo. */
float msim_dos_drive_ground(msim *s, float x, float z, float centre_y, float feet_y, int landed,
                           float heading, int ticks, float *drive);
void msim_dos_walk(combat_unit *u, float heading, float drive, float top, int freev, int jet_dir,
                   int ticks, int32_t move[2]);
void msim_dos_project_velocity(const combat_unit *u, float heading, float *along, float *across);
/* DOS 0x49b80: the angle servo uses 16.16 degrees and whole clock ticks. */
float msim_dos_aim_servo(float cur, float demand, int tau, int ticks);
float msim_dos_leg_step(float *servo, float demand, float *heading, int ticks);
int msim_dos_align_feet(float *heading, float *twist, float *servo, float *demand, int ticks);
int32_t msim_dos_turret_twist(int32_t cur, int32_t demand, int tau, int ticks);   /* 0x2edd1, 16.16 degrees */
void msim_drive_step(float *thr, float *spd, float *vel, float thr_target, float rev, float top, int drive, int slow, int masc, float ticks);
/* a mech's full-throttle speed c[0x22] / 64 (cm/s) on a planet of gravity_g, in DOS MW2.EXE's integer steps */
float msim_top_speed(int walk_mp, float gravity_g);
/* the player's throttle preset n (0 = STOP .. 9 = FULL) as a fraction of full: DOS n x 113 / 0x400 */
float msim_throttle_preset(int n);
/* the directional jets' drag coefficients in the DOS edition's integers (DOS 0x26ba2): thrust T (cm/tick^2) and top
 * walking speed (cm/s) in; drag per tick = S x (k S + B) for the drift speed S (cm/tick) */
void msim_jet_drag(float thrust, float top_cm_s, float *k, float *B);

#endif
