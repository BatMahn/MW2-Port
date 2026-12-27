/* combat.c - see combat.h (what is from the game and what is assumed is listed there). */
#include "development.h"
#include "combat.h"
#include "dos_trig.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "wtable.h"

static unsigned rnd(unsigned *s) { *s = *s * 1103515245u + 12345u; return (*s >> 16) & 0x7FFF; }
static float frand(unsigned *s) { return (float)rnd(s) / 32768.0f; }

static combat_planet g_planet = {1.0f, 0, 100000.0f, 0};

void combat_set_planet(const combat_planet *p) { g_planet = *p; if (g_planet.jet_damping <= 0) g_planet.jet_damping = 100000.0f; }

static float heat_sink_per_point(int temperature, int difficulty)
{
    /* 0x10041410: per-point dissipation in 16.16 units for temperate, cold and hot maps. */
    static const float rates[3][3] = {{70, 140, 70}, {50, 100, 45}, {45, 67.5f, 36}};
    const int tier = temperature < -30 ? 1 : temperature > 50 ? 2 : 0;
    if (difficulty < 0 || difficulty > 2) difficulty = 1;
    /* DOS 0x4cdf7 uses 67 on Hard below -30. */
    if (combat_dos && difficulty == 2 && tier == 1) return 67.0f / 65536.0f;
    return rates[difficulty][tier] / 65536.0f;
}

static int g_auto_eject;   /* DAT_1024bfbc */
void combat_set_auto_eject(int on) { g_auto_eject = on != 0; }
int  combat_auto_eject(void) { return g_auto_eject; }

static int rand_n(unsigned *s, int n) { return n > 0 ? (int)(rnd(s) % (unsigned)n) : 0; }   /* engine 0x1003d910: table[i] % n */

static int damage_roll(const combat_unit *u, unsigned *fallback, int limit)
{
    return limit > 0 && u->dos_roll ? (int)u->dos_roll(u->dos_roll_context, (unsigned)limit) : rand_n(fallback, limit);
}

static inline sim_weapon weapon_spec(int w)
{
    sim_weapon spec = sim_weapons[w];
    if (combat_dos && w < 31) {
        const dos_weapon_values *dos = &dos_weapons[w];
        spec.refire = dos->refire;
        spec.interval = dos->interval;
        spec.life = dos->life;
        spec.damage = (float)dos->damage;
        spec.heat = (float)dos->heat16 / 65536.0f;
        spec.ammo_per_ton = dos->ammo_per_ton;
    } else if (combat_titanium) {
        const titanium_weapon_values *ti = combat_titanium == TITANIUM_COMBAT_MERCSW
                                          ? &mercsw_weapons[w] : &battle_weapons[w];
        spec.repeat = ti->repeat;
        spec.per_volley = ti->per_volley;
        spec.speed = ti->speed;
        spec.damage = ti->damage;
        spec.heat = ti->heat;
        spec.target_heat = ti->target_heat;
        spec.ammo_per_ton = ti->ammo_per_ton;
        spec.refire = ti->refire;
        spec.interval = ti->interval;
        spec.life = ti->life;
        spec.range = ti->range;
        spec.field3c = ti->min_range;
        spec.drop = ti->drop;
    }
    return spec;
}

static float range_cm(int w) { return (float)weapon_spec(w).range; }

/* The loadout rating (DOS 0x4cf20 -> object +0x14c; 3Dfx 0x10041c80 -> +0x150, called by 0x10041410 on the MEK
 * record): a 16-bit sum (wrapping), starting at the tonnage. For each of the 8 locations in turn: every
 * critical-slot id above 5000 counts in the band of the highest threshold below it (5000, 5050, .. 5900 in steps of
 * 50; 6000, 7000, 8000, 9000; table DOS 0x4c6d0 / 3Dfx built on the stack, same values); the running band counts
 * (never reset between locations) then add, for bands 0..20, count x mult x tonnage (mult >= 0) or count x -mult
 * (mult < 0); plus the running total of those slots (doubled once band 21, > 8000, has one), the running sum of
 * (armour + rear) x slot count, and the structure. Then, for the first item_count (at most 10) items, the short
 * table DOS 0x9eb2c / 3Dfx 0x10259f60 [id / 100]. The DOS rule is kept: the 3Dfx DLL reads the MEK's integer armour
 * and structure with flds before converting them (fildl after the call), so there those two terms are 0. */
static const short rating_mult[21] = { 1, 1, -60, -60, -50, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 0, 2, 3, 2, 1, 1 };
static const short rating_weapon[32] = {   /* 0x10259f60 */
    183, 137, 91, 46, 51, 34, 17, 74, 49, 25, 2, 228, 42, 82, 123, 157,
    74, 144, 247, 329, 4, 228, 166, 51, 21, 177, 74, 16, 50, 40, 0, 0 };
static int rating_band_min(int b) { return b <= 18 ? 5000 + 50 * b : 6000 + 1000 * (b - 19); }
uint16_t combat_mek_rating(const mek_def *d)
{
    int count[23] = {0}, total = 0, l, k, b, n;
    int32_t armor_sum = 0;
    int16_t r = (int16_t)d->tonnage, tons = (int16_t)d->tonnage;
    for (l = 0; l < MEK_LOC_COUNT; l++) {
        const mek_loc *L = &d->loc[l];
        int16_t nslots = (int16_t)L->slot_count;
        if (nslots > 0) {
            armor_sum += (int32_t)(L->armor + L->rear_armor) * nslots;
            for (k = 0; k < nslots && k < MEK_SLOTS; k++)
                for (b = 22; b >= 0; b--)
                    if (rating_band_min(b) < (int)L->slots[k]) { count[b]++; total++; break; }
        }
        for (b = 20; b >= 0; b--)
            if (count[b]) r = (int16_t)(rating_mult[b] < 0 ? r - rating_mult[b] * count[b] : r + rating_mult[b] * count[b] * tons);
        r = (int16_t)(r + (count[21] ? total * 2 : total));
        r = (int16_t)(r + (int16_t)armor_sum + (int16_t)L->internal);
    }
    n = d->item_count < 10 ? d->item_count : 10;
    for (k = 0; k < n; k++) {
        unsigned idx = d->items[k].id / 100;
        r = (int16_t)(r + (idx < 32 ? rating_weapon[idx] : 0));
    }
    return (uint16_t)r;
}

/* DOS MEK load 0x4ca25: pack each side's original total into a denominator of 0..15. */
static uint8_t dos_shade_scale(int armor, int internal)
{
    int scale = (armor + internal) / 5;
    return scale < 1 ? 0 : scale > 15 ? 15 : (uint8_t)scale;
}

static int is_masc(uint32_t id) { return id >= 5000 && id < 5050; }

int combat_init(combat_unit *u, prj_archive *a, const char *loadout)
{
    mek_def d;
    int i, l, k, j;
    memset(u, 0, sizeof *u);
    snprintf(u->loadout, sizeof u->loadout, "%s", loadout);
    u->speed_gain = 1.0f;
    u->rng = 0x9E3779B9u;
    u->armor_mult = 1.0f;
    u->dos_shade_divisor = 1;
    u->lock_target = -2;
    if (mek_load(a, loadout, &d) != 0) return -1;   /* the archive, else a user design MEK\\<name>.MEK */
    if (mw2_development_env("MW2_DEBUG_LOADOUT")) fprintf(stderr, "loadout %s: %d items, %d ammo bins, '%s'\n", loadout, d.item_count, d.link_count, d.config_name);
    u->dropship = strcasecmp(loadout, "TUR00DRP") == 0 || strcasecmp(loadout, "TUR01DRP") == 0 ||
                  strcasecmp(loadout, "DRP00RED") == 0 || strcasecmp(loadout, "DRP00SPC") == 0;
    /* engine 0x10041410: the MEK locations copied as they are (armour, rear, structure made floats; the item
     * list and its count +0x24 kept) */
    for (l = 0; l < MEK_LOC_COUNT; l++) {
        u->armor[l] = (float)d.loc[l].armor;
        u->rear[l] = (float)d.loc[l].rear_armor;
        u->internal[l] = (float)d.loc[l].internal;
        u->armor_max[l] = (int)d.loc[l].armor;
        u->rear_max[l] = (int)d.loc[l].rear_armor;
        if (u->dropship) {
            /* The four-bit DOS baseline hid damage on thick DropShip hulls until
             * a section was nearly breached. Use the full authored baseline. */
            u->dos_shade_scale[0][l] = (uint32_t)(((uint64_t)d.loc[l].armor + d.loc[l].internal) / 5);
            u->dos_shade_scale[1][l] = (uint32_t)(((uint64_t)d.loc[l].rear_armor + d.loc[l].internal) / 5);
        } else {
            u->dos_shade_scale[0][l] = dos_shade_scale((int)d.loc[l].armor, (int)d.loc[l].internal);
            u->dos_shade_scale[1][l] = dos_shade_scale((int)d.loc[l].rear_armor, (int)d.loc[l].internal);
        }
        u->slot_count[l] = d.loc[l].slot_count <= MEK_SLOTS ? d.loc[l].slot_count : MEK_SLOTS;
        for (k = 0; k < MEK_SLOTS; k++) {
            u->slots[l][k] = d.loc[l].slots[k];
            if (combat_dos && is_masc(u->slots[l][k])) u->dos_masc = 1;   /* 0x4c9d9 */
        }
    }
    u->sink_per_tick = (float)d.heat_sinking * heat_sink_per_point(g_planet.temperature, 1);
    u->rating = combat_mek_rating(&d);
    u->tons = (int)d.tonnage;   /* controller +0xe4 (MEK +0x00): the head-hit ratio in 0x1000c1f0 */
    u->jets = (int32_t)d.jump_mp;
    u->jet_fuel = u->jets > 0 ? combat_jet_fuel_max : 0;
    if (combat_dos) {
        /* 0x4ce37 distinguishes an absent jet system from a depleted one.
         * A negative jump rating installs no jets with a separate -1 marker. */
        if (u->jets <= 0) {
            u->jet_fuel = u->jets == 0 ? -2.0f : -1.0f;
            u->jets = 0;
        } else if (d.walk_mp > 0) {
            int64_t ratio = (int64_t)u->jets * 65536 / d.walk_mp;
            u->jet_ddy = (float)((ratio * 7760 + 32768) >> 16) / 65536.0f;
        }
    } else u->jet_ddy = d.walk_mp ? (float)d.jump_mp / (float)d.walk_mp * 0.1184f : 0;
    /* engine 0x10041410: the first 10 items are the weapons; for each, in order, every ammo link naming it becomes a
     * bin (at most 25) of per_volley x ammo_per_ton rounds, and the weapon's count is the sum (-1: no ammunition) */
    for (i = 0; i < d.item_count && u->weapon_count < COMBAT_MAX_WEAPONS; i++) {
        uint32_t id = d.items[i].id;
        unsigned wi = id / 100;
        combat_weapon *cw;
        int loc = MEK_CT;
        if (id % 100 == 0 || wi >= COMBAT_WEAPON_COUNT) continue;
        sim_weapon sw = weapon_spec(wi);
        /* 0x4cb20 loads the zero-damage Narc launcher like any other weapon. */
        if ((sw.damage <= 0 && sw.target_heat <= 0 && !(combat_dos && wi == 28)) || sw.per_volley <= 0) continue;
        /* 0x4cc6b scans all twelve slots of each location, retaining the
         * last match for a multi-location weapon. */
        for (l = 0; l < MEK_LOC_COUNT; l++)
            for (k = 0; k < MEK_SLOTS; k++)
                if (d.loc[l].slots[k] == id) {
                    loc = l;
                    if (!combat_dos) l = MEK_LOC_COUNT;
                    break;
                }
        cw = &u->weapons[u->weapon_count];
        if (combat_dos) {
            /* 0x4cc58 gives explicit mount indices priority. For example,
             * TUR01DRP's lasers share critical slots but use five muzzles.
             * Only the inferred mounts fold legs into side torsos. */
            int mount = d.items[i].linked_id;
            if (mount < 0 || mount >= MEK_LOC_COUNT)
                mount = loc == MEK_RL ? MEK_RT : loc == MEK_LL ? MEK_LT : loc;
            cw->dos_mount = mount + 1;
        }
        cw->weapon = wi;
        cw->item = d.items[i].id;
        cw->ammo = sw.ammo_per_ton != -1 ? 0 : -1;
        cw->location = loc;
        cw->state = CW_READY;
        cw->homing = -2;
        cw->bin_first = u->bin_count;
        for (j = d.item_count; j < d.item_count + d.link_count && j < MEK_MAX_ITEMS; j++) {
            combat_bin *b;
            if (u->bin_count >= COMBAT_MAX_BINS) break;
            if (d.items[j].linked_id != (int32_t)cw->item) continue;
            b = &u->bins[u->bin_count++];
            b->id = d.items[j].id;
            b->weapon = u->weapon_count;
            b->rounds = (int)(short)(sw.per_volley * sw.ammo_per_ton);
            if (cw->ammo != -1) cw->ammo += b->rounds;
            cw->bin_n++;
        }
        u->weapon_count++;
    }
    return 0;
}

static int weapon_mount(const combat_weapon *cw)
{
    return combat_dos && cw->dos_mount ? cw->dos_mount - 1 : cw->location;
}

/* the weapon list's window per weapon (engine 0x1001dcc0), by its mount location (slot +0x28: the MEK location, a leg
 * folded into its side torso - 0x10041410): locations 5 / 3 (left arm / left torso) fill windows 3-7 (the left column) in
 * weapon order, 4 / 1 (right arm / right torso) windows 8-12 (the right column), each running on into the other column when
 * full; centre torso
 * and head weapons alternate between the two columns' next free windows */
void combat_weapon_windows(const combat_unit *pu, int windows[COMBAT_MAX_WEAPONS])
{
    int k, L = 3, R, nright = 0, b = 1, n = pu->weapon_count;
    int ty[COMBAT_MAX_WEAPONS];
    for (k = 0; k < n; k++) {
        int loc = weapon_mount(&pu->weapons[k]);
        ty[k] = loc == MEK_RL ? MEK_RT : loc == MEK_LL ? MEK_LT : loc;
        windows[k] = 3 + (k % 2) * 5 + k / 2;
        if (ty[k] == MEK_RA || ty[k] == MEK_RT) nright++;
    }
    R = 8 + nright;
    for (k = 0; k < n; k++) if (ty[k] == MEK_LA || ty[k] == MEK_LT) { windows[k] = L++; if (L == 8) L = R; }
    R = 8;
    for (k = 0; k < n; k++) if (ty[k] == MEK_RA || ty[k] == MEK_RT) { windows[k] = R++; if (R > 12) R = L; }
    for (k = 0; k < n; k++) {
        int nl = L, nr = R;
        if (ty[k] != MEK_CT && ty[k] != MEK_HEAD) continue;
        if (b && L < R) { if (R == 13) nl = L + 1; else { nr = R + 1; L = R; } b = 0; }
        else { if (L == 8) { L = R; nr = R + 1; } else nl = L + 1; b = 1; }
        windows[k] = L;
        L = nl; R = nr;
    }
    for (k = 0; k < n; k++) {
        if (windows[k] < 3) windows[k] = 3;
        if (windows[k] > 12) windows[k] = 12;
    }
}

void combat_weapon_panel_order(const combat_unit *u, uint8_t order[COMBAT_MAX_WEAPONS])
{
    int windows[COMBAT_MAX_WEAPONS], ranks[COMBAT_MAX_WEAPONS];
    combat_weapon_windows(u, windows);
    /* DOS 0x32580 lays out the two columns, then 0x32971 copies the
     * weapon records back in row order, left before right. */
    for (int i = 0; i < u->weapon_count; i++) {
        const int window = windows[i];
        ranks[i] = 2 * ((window - 3) % 5) + (window >= 8);
        int j = i;
        for (; j > 0 && ranks[order[j - 1]] > ranks[i]; j--)
            order[j] = order[j - 1];
        order[j] = (uint8_t)i;
    }
}

static void destroy_location(combat_unit *t, int loc);
static void crit_item(combat_unit *t, int loc, int idx, int silent);
static void cook_off(combat_unit *u);

/* engine 0x10043cc0: one round leaves the weapon's count and its current bin (an empty bin moves the pointer on to
 * the next without taking a round); the count reaching 0 marks the weapon spent (state -1) and that projectile
 * still flies but adds no heat. Returns 0 then. Unlimited ammunition (Combat Variables +0) takes nothing. */
static int take_round(combat_unit *u, combat_weapon *cw)
{
    if (cw->ammo == -1 || u->unlimited_ammo) return 1;
    cw->ammo--;
    if (cw->bin_n > 0) {
        combat_bin *b = &u->bins[cw->bin_first + cw->bin_cur];
        if (b->rounds == 0) { if (cw->bin_cur + 1 < cw->bin_n) cw->bin_cur++; }
        else b->rounds--;
    }
    if (cw->ammo == 0) { cw->state = -1; return 0; }
    return 1;
}

/* engine 0x100437a0, state 2: release every projectile due (`interval` ticks apart, the time carried over) */
static void release_due(combat_unit *u, combat_weapon *cw)
{
    const sim_weapon spec = weapon_spec(cw->weapon), *sw = &spec;
    /* DOS 0x5242f sets the unit's flag even when a freshly started
     * volley has yet to accumulate enough ticks to release a round. */
    if (combat_dos && cw->shots == sw->per_volley) cw->dos_volley_marker = 1;
    while (cw->state == CW_FIRING && cw->shots > 0 && cw->t >= (float)sw->interval) {
        if (combat_dos && (cw->ammo == 0 || (u->dos_missing_mounts & (1u << weapon_mount(cw))))) {
            /* Both failures at 0x52646 and 0x52653 return zero. 0x525df
             * clears the latch and shot count, preserving the shared sound
             * marker and elapsed time. 0x52424 starts recycle next update. */
            u->ai_latch = 0;
            u->fire_prev = 0;
            cw->shots = 0;
            break;
        }
        int ok = take_round(u, cw);
        /* 0x100437a0 calls the spawn (0x10043cc0) before it takes the interval off: the projectile's life is the
         * table's +0x4c less slot +0x10 as it stands - the volley timer before this frame's ticks for the first
         * release of the frame, the remainder after the last release for the next (DOS 0x52757: the same) */
        if (cw->pulses_due < 24) cw->pulse_age[cw->pulses_due] = cw->t10;
        cw->pulses_due++;
        if (!ok) {
            /* The final round still flies. DOS clears the trigger latch at
             * 0x525df before advancing to the next weapon. */
            if (combat_dos) {
                u->ai_latch = 0;
                u->fire_prev = 0;
            }
            if (cw->shots == sw->per_volley) cw->volley_start = 0;
            cw->shots = 0;
            break;
        }
        cw->t -= (float)sw->interval;
        cw->t10 = cw->t;
        cw->shots--;
        float heat = sw->heat;
#ifndef MW2_RELEASE
        if (combat_test_wheat[cw->weapon] > 0) heat = combat_test_wheat[cw->weapon];
#endif
        u->heat += heat;
        int repeat_trigger = combat_dos ? u->fire_held != 0 || u->dos_group_trigger
                                        : (u->fire_held & (1u << (cw - u->weapons))) != 0;
        if (cw->shots == 0 && sw->repeat && repeat_trigger) {
            /* DOS 0x52595 tests the trigger inputs even when the active slot changed mid-volley. */
            cw->state = CW_REPEAT;
            cw->shots = sw->per_volley;
            cw->t = 0;
            break;
        }
    }
}

/* engine 0x100437a0 / 0x10044440: every trigger path starts the volley with the weapon's timer at 0, and the release
 * loop runs in the same frame - the first projectile leaves once `interval` ticks have passed, counting this frame */
static void start_volley(combat_unit *u, combat_weapon *cw, int release_now)
{
    cw->state = CW_FIRING;
    cw->shots = weapon_spec(cw->weapon).per_volley;
    cw->t = release_now ? u->last_ticks : 0;
    cw->t10 = 0;   /* the trigger sets +0x10 = 0; the release loop adds this frame's ticks to it */
    cw->volley_start = 1;
    cw->homing = u->lock_target;   /* 0x100437a0: slot +0x18 / +0x1c = the target if locked, at the trigger */
    if (release_now) release_due(u, cw);
}

static float combat_elapsed_ticks(float dt, int clock_ticks)
{
    /* DOS 0x52436, BATTLE.DLL 0x100610a4 and MERCSW.DLL 0x1006c47d
     * use the whole clock ticks crossed by this frame. */
    return combat_dos || combat_titanium ? (float)clock_ticks : dt * COMBAT_TICKS_PER_S;
}

static void begin_weapon_tick(combat_unit *u, float ticks)
{
    u->last_ticks = ticks;
    /* DOS 0x52098 skips the trigger latch until the player is online. */
    u->fire_edge = 0;
    if (!combat_dos || !u->human || (!u->shutdown && !u->offline)) {
        u->fire_edge = u->fire_held & ~u->fire_prev;
        u->fire_prev = u->fire_held;
    }
    u->heat_warning = 0;
    u->dos_cookoff_warning = 0;
    u->seq_alarm = 0;
    u->auto_shutdown = 0;
    u->restarted = 0;
}

static void advance_weapons(combat_unit *u, float ticks)
{
    const int down = u->shutdown || u->offline;
    for (int i = 0; i < u->weapon_count; i++) {
        const int slot = combat_weapon_slot(u, i);
        combat_weapon *cw = &u->weapons[slot];
        cw->dos_volley_marker = 0;
        if (cw->state < 0) continue;   /* destroyed by a critical hit, or out of ammunition */
        /* DOS 0x2808d..0x28159 calls 0x52020 for every offline mech.
         * Turret controllers skip this reset (0x2ee36..0x2ee69).
         * Weapons in recycle keep their recovery timer. */
        if (down && combat_dos && !u->dos_turret && (cw->state == CW_FIRING || cw->state == CW_REPEAT)) {
            cw->state = CW_READY;
            continue;
        }
        const int refire = weapon_spec(cw->weapon).refire;
        /* 0x100437a0 runs only while the mech is up (state 2): a volley's timer stands still while shut down; the
         * recycle and repeat waits are measured from a start time, so they run on */
        if (down && cw->state == CW_FIRING) continue;
        cw->t10 = cw->t;
        cw->t += ticks;
        if (down) continue;
        if (cw->state == CW_RECYCLE && cw->t >= (float)refire) { cw->state = CW_READY; cw->t = 0; }
        else if (cw->state == CW_REPEAT && cw->t >= (float)refire) {
            /* DOS 0x523d9 restarts a selected weapon or one waiting while any group trigger is held. */
            int repeat = combat_dos ? u->ai_sel == slot || u->dos_group_trigger : (u->fire_held & (1u << slot)) != 0;
            if (repeat) { cw->state = CW_FIRING; cw->volley_start = 1; } else cw->state = CW_READY;
            cw->t = 0;
        }
        else if (cw->state == CW_FIRING) {
            if (cw->shots < 1) { cw->state = CW_RECYCLE; cw->shots = 0; cw->t = 0; continue; }   /* the frame after the last */
            release_due(u, cw);
        }
    }
}

void combat_tick_heat(combat_unit *u, float dt, int clock_ticks)
{
    if (u->destroyed) return;
    const float ticks = combat_elapsed_ticks(dt, clock_ticks);
    if ((!u->shutdown || combat_dos) && u->throttle_frac > 0) {
        if (combat_dos) {
            /* DOS 0x28070 adds walking heat once per controller update.
             * The throttle is in 1024ths and still adds heat as it eases
             * down after shutdown, for AI and player alike. */
            const int throttle = (int)lroundf(u->throttle_frac * 1024.0f);
            const int dissipation = (int)lroundf(u->sink_per_tick * 65536.0f);
            u->heat += (float)((int64_t)throttle * dissipation / 10240) / 65536.0f;
        } else {
            /* 0x1001aac8: account for the 3D editions' nominal 30 Hz updates. */
            u->heat += u->throttle_frac * 0.015625f * u->sink_per_tick * 6.4f * (dt * 30.0f);
        }
    }
    /* DOS 0x24fdd clears heat while tracking is off. The shutdown and
     * warning checks at 0x2506b and 0x252e2 still use elapsed game time
     * when the pilot turns tracking back on. */
    if (combat_dos || !u->no_heat) {
        u->seq_ticks += ticks;
        u->warn_ticks += ticks;
    }
    /* engine 0x10015f50 */
    if (u->no_heat) {
        u->heat = u->heat_mark = 0.0f;
        /* 0x311f0 samples the cleared gain minus normal dissipation. */
        u->dhdt_net = combat_dos ? -u->sink_per_tick * ticks : 0.0f;
        return;
    }
    const float net = (u->heat - u->heat_mark) - u->sink_per_tick * (u->shutdown ? 2.0f : 1.0f) * ticks;
    if (combat_dos) u->dhdt_net = (u->heat - u->heat_mark) - u->sink_per_tick * ticks;   /* 0x311f0 */
    u->heat = u->heat_mark + net;
    if (u->heat < 0) u->heat = 0;
    if (combat_dos) {
        /* DOS MW2.EXE 0x24f90: the heat's whole part (16.16 >> 16) against 0x64 / 0x50 / 0x41, one branch a frame in
         * this order. Unlike the 3Dfx DLL, a sequence starts at 81 whatever the heat above it (a jump past 100 with
         * flag 4 clear starts one, with message 3 and MECOVHW1, 0x25162..0x251f9), and the 66 warning (message 0 and
         * MECOVHW1 0xe9, 0x25205..0x25267) is reached at any heat from 66 up once flag 4 is set - not only 66-80 */
        int h = (int)u->heat;
        if (u->shutdown_pending && !u->override && !u->shutdown && u->seq_ticks > 1092.0f) {   /* 0x2504e: > 0x444 */
            u->shutdown = 1;
            u->seq_ticks = 0;
            u->auto_shutdown = u->human;   /* message 0xd "Shutting down", nothing else that frame */
        } else if (h > 100 && u->override) {
            if (!u->invulnerable && clock_ticks > 0) {   /* 0x250c0 (the player's invulnerability 0x250e1) */
                /* 0x250f0: one 15-bit draw modulo 500 times this frame's whole ticks. */
                if (damage_roll(u, &u->rng, 500 * clock_ticks) == 0) {
                    cook_off(u);
                    if (u->destroyed) u->down_in_update = 1;
                }
            }
        } else if (h > 100 && u->shutdown) {
            /* 0x25130: shut down above 100 for more than 0x71c ticks since the shutdown: BlowAmmo every frame */
            if (u->seq_ticks > 1820.0f) { cook_off(u); if (u->destroyed) u->down_in_update = 1; }
        } else if (h > 80 && !u->shutdown_pending) {
            u->shutdown_pending = 1; u->seq_ticks = 0;
            if (u->human && !u->alarm_latch) { u->alarm_latch = 1; u->seq_alarm = 1; }   /* 0x251a6: latch 0x10d bit 0x10 */
        } else if (h > 65) {
            if (u->human && !u->warn_latch && net > 0) { u->warn_latch = 1; u->warn_ticks = 0; u->heat_warning = 1; }   /* DAT_000961e0 */
        } else if (!u->shutdown_pending) {
            if (u->warn_latch && u->warn_ticks > 728.0f) u->warn_latch = 0;   /* 0x2d8 */
            u->alarm_latch = 0;   /* 0x2530a */
        } else {
            if (u->shutdown && u->seq_ticks > 728.0f) { u->shutdown = 0; u->shutdown_pending = 0; u->restarted = 1; u->manual_down = 0; }   /* 0x2528e */
            if (u->override) { u->override = 0; u->shutdown_pending = 0; }   /* 0x252cb */
        }
        u->heat_mark = u->heat;
        return;
    }
    /* flag 4 set and not overridden: shut down 1086 ticks after the sequence began, whatever the heat now */
    if (u->shutdown_pending && !u->override && !u->shutdown && u->seq_ticks > 1086.0f) {
        u->shutdown = 1;
        u->seq_ticks = 0;
        u->auto_shutdown = 1;              /* message 0xd "Shutting down" */
    }
    if (u->heat > 100.0f) {
        if (!u->invulnerable) {            /* an invulnerable player skips this branch */
            if (!u->override) {
                if (u->seq_ticks > 4525.0f) u->destroyed = u->down_in_update = 1;
            } else if (ticks > 0) {
                /* a roll per frame: 3D 0x100160c9 rand(4000 / dt) < 3 (3 in 4000 per tick); DOS 0x25115 rand(500 x dt)
                 * == 0, which depends on the frame rate (no fixed per-tick rate to port) - the 3Dfx rate is kept */
                u->rng = u->rng * 1103515245u + 12345u;
                if ((float)((u->rng >> 16) & 0x7FFF) / 32768.0f < 3.0f * ticks / 4000.0f) { cook_off(u); if (u->destroyed) u->down_in_update = 1; }
            }
        }
    } else if (u->heat > 80.0f) {
        if (!u->shutdown_pending) {   /* flag 4 */
            u->shutdown_pending = 1; u->seq_ticks = 0;
            /* the message and the alarm only with the 0x1000 latch clear: a sequence that starts again before a frame at
             * or below 65 without one (a re-heat straight after an override or a restart) is silent */
            if (!u->alarm_latch) { u->alarm_latch = 1; u->seq_alarm = 1; }
        }
    } else if (u->heat > 65.0f) {
        /* "Heat level critical": once, when this frame's net gain is positive; latched */
        if (!u->warn_latch && net > 0) { u->warn_latch = 1; u->warn_ticks = 0; u->heat_warning = 1; }
    } else if (!u->shutdown_pending) {
        if (u->warn_latch && u->warn_ticks > 724.0f) u->warn_latch = 0;
        u->alarm_latch = 0;   /* 0x10016268 (DOS 0x2530a) */
    } else {
        /* restart 724 ticks after c[0x23] (flag 4 cleared only here or by an override cooling down). Any shutdown
         * counts, a SHUTDOWN_MECH one too: the engine has no separate manual state (0x10015f50 tests flag 4 and state
         * 3 only), so a mech the pilot shut down during a sequence comes back up by itself - STARTUP_MECH is refused
         * while flag 4 is set without flag 8 (0x1001adf0), so nothing else could restart it */
        if (u->shutdown && u->seq_ticks > 724.0f) { u->shutdown = 0; u->shutdown_pending = 0; u->restarted = 1; u->manual_down = 0; }
        if (u->override) { u->override = 0; u->shutdown_pending = 0; }
    }
    u->heat_mark = u->heat;
}

void combat_tick_weapons(combat_unit *u, float dt, int clock_ticks)
{
    if (u->destroyed) return;
    const float ticks = combat_elapsed_ticks(dt, clock_ticks);
    begin_weapon_tick(u, ticks);
    advance_weapons(u, ticks);
}

void combat_tick(combat_unit *u, float dt, int clock_ticks)
{
    combat_tick_weapons(u, dt, clock_ticks);
    combat_tick_heat(u, dt, clock_ticks);
}

/* An overridden overheat blows ammunition (DOS 0x24ec0, "BlowAmmo"; the 3Dfx DLL's 0x10015e10 differs, see below):
 * the first entry, in a standing location, holding the item id of the unit's FIRST ammo bin record (bins +6) takes a
 * critical (0x25960: the bin explodes if it still has rounds); no such entry left (or no bins at all): the mech is
 * destroyed (0x25340). So the second roll at the latest - more if that ammunition fills several slots - kills it
 * (DOSBox: overridden at full heat, the Timber Wolf blew up seconds later). The 3Dfx DLL instead takes the first ammo
 * entry whose weapon still has rounds and destroys the mech only once none is left, which with several ammo slots
 * (and bins already spent) lets an overridden mech run hot for minutes. */
static void cook_off(combat_unit *u)
{
    int l, k;
    if (u->bin_count > 0)
        for (l = 0; l < 8; l++) {
            if (u->loc_gone[l]) continue;
            for (k = 0; k < u->slot_count[l]; k++)
                if (u->slots[l][k] == u->bins[0].id) { crit_item(u, l + 1, k, 0); return; }
        }
    if (combat_dos && u->human) u->dos_cookoff_warning = 1;   /* 0x24f73 */
    /* DOS MW2.EXE 0x24ec0 (BlowAmmo): with bins (+0x5c set) but none of them still in a location, a computer-run unit -
     * or the player with automatic ejection on (0x961d0) - goes to state 5, then 0x25340 as an ejection (0x24f3d..0x24f53).
     * Without bins it is simply destroyed */
    if (combat_dos && u->bin_count > 0 && (g_auto_eject || !u->human) && !(u->human && u->invulnerable)) {
        u->ejected = g_planet.hostile ? 2 : 1;
        u->intact_out = u->human && !g_planet.hostile;
    }
    if (!(combat_dos && u->human && u->invulnerable)) u->destroyed = 1;
}

/* engine location numbers 1-8 -> MEK index 0-7 (same order) */
static void destroy_location(combat_unit *t, int loc)   /* 1-8, engine 0x10016640 */
{
    int n;
    if (loc < 1 || loc > 8 || t->loc_gone[loc - 1]) return;
    t->loc_gone[loc - 1] = 1;
    t->internal[loc - 1] = 0;            /* only the structure is zeroed; the armour stays (display) */
    /* 0x10016600: every item in the list takes a silent critical (always entry 0: each one removes itself) */
    for (n = t->slot_count[loc - 1]; n > 0 && t->slot_count[loc - 1] > 0; n--) crit_item(t, loc, 0, 1);
    switch (loc) {
    case 2: destroy_location(t, 5); return;
    case 4: destroy_location(t, 6); return;
    case 5: case 6: return;
    case 3:
        destroy_location(t, 5); destroy_location(t, 2); destroy_location(t, 4); destroy_location(t, 6);
        destroy_location(t, 1);
        break;
    case 7: case 8:
        if (!t->immobile) { t->immobile = 1; t->speed_gain = 0; return; }   /* first leg: c[0x2c] = 0 */
        destroy_location(t, 1);
        destroy_location(t, 3);
        break;
    default:
        break;
    }
    if (!(combat_dos && t->human && t->invulnerable)) t->destroyed = 1;
}

static void display_critical(combat_unit *t, int chance)
{
    if (combat_dos) {
        /* DOS 0x32f70 applies to the player, including silent criticals during location loss.
         * The 24 rolls use the mission's random table before the damage loop continues. */
        if (!t->human) return;
        for (int i = 0; i < 24; i++)
            if (damage_roll(t, &t->rng, 10) < chance) t->display_damage[i]++;
    }
    if (chance == 2) t->display_hits++;
    else t->display_hits5++;
}

/* engine 0x100167b0: entry `idx` of location `loc`'s item list takes a critical (silent: a location being destroyed);
 * the entry is then removed from the list */
static void crit_item(combat_unit *t, int loc, int idx, int silent)
{
    int i = loc - 1, k;
    if (loc < 1 || loc > 8) return;
    for (;;) {
        uint32_t id, cls, eq;
        if (idx < 0 || idx >= t->slot_count[i]) return;
        id = t->slots[i][idx];
        cls = id / 100;
        if (cls < 50) {                                       /* a weapon (or an empty entry): that instance is gone */
            for (k = 0; k < t->weapon_count; k++)
                if (t->weapons[k].item == id) {
                    combat_weapon *cw = &t->weapons[k];
                    /* 0x25a17 tests slot +0x00, not +0x08. Firing the last round
                     * (0x526f5) or dumping it (0x52bc2) leaves the weapon intact. */
                    if (!silent && t->human && t->crit_said_n < 8 &&
                        (combat_dos ? !cw->dos_disabled : cw->state >= 0))
                        t->crit_said[t->crit_said_n++] = id;
                    cw->state = -1;
                    if (combat_dos) cw->dos_disabled = 1;   /* 0x25ac4: missiles already launched stay in flight */
                    else cw->shots = cw->pulses_due = 0;
                    break;
                }
            break;
        }
        if (cls > 100) {                                      /* ammunition (LRM 20 ammo, 10001-10099, is not: 0x1001680a) */
            int b;
            for (b = 0; b < t->bin_count; b++) {
                combat_bin *bn = &t->bins[b];
                combat_weapon *cw;
                if (bn->id != id) continue;
                cw = &t->weapons[bn->weapon];
                /* DOS 0x25b2a subtracts even after a dump. 0x25b4f checks
                 * the individual bin, which may still have explosive rounds. */
                if (!combat_dos && cw->ammo < 1) break;
                cw->ammo -= bn->rounds;                        /* its rounds leave the weapon */
                if (cw->ammo == 0) {
                    cw->state = -1;
                    if (combat_dos) cw->dos_disabled = 1;   /* 0x25b42 */
                    else cw->shots = 0;
                }
                if (!silent && bn->rounds != 0) {
                    if (combat_dos && t->dos_ammo_boom) t->dos_ammo_boom(t->dos_roll_context, t, loc);
                    else t->ammo_boom_loc = loc;
                    /* the bin explodes: rounds x per-round damage (bin +10 = table +0x30) into this location's structure */
                    const float blast = (float)bn->rounds * combat_weapon_damage(cw->weapon);
                    t->internal[i] -= blast;
                    if (mw2_development_env("MW2_DAMAGE_LOG"))   /* TEST ONLY */
                        fprintf(stderr, "damage ammo %s %s loc %d %.3f\n", t->human ? "player" : "ai", t->loadout, loc, (double)blast);
                    t->ammo_blown = 1;
                    if (t->human) t->red_flash = 1;   /* 0x10016b11: the player's bin - DAT_1024cce0 (the red flash) */
                    if (t->internal[i] < 0) {
                        t->internal[i] = 0;
                        t->slots[i][idx] = 0;
                        destroy_location(t, loc);
                    }
                    if (g_auto_eject || (combat_dos && !t->human)) {
                        /* DOS MW2.EXE 0x25c7d..0x25c9f: after the explosion's damage a computer-run unit ALWAYS goes to state 5
                         * and 0x25340 - every AI 'Mech whose ammunition explodes is out at once - the player only with
                         * automatic ejection on (0x961d0); the 3D editions only with automatic ejection.
                         * automatic ejection (0x100167b0, after the explosion's damage): state 5, then 0x10016280.
                         * Already destroyed by this explosion: 0x10016280 returns at once and the unit stays in state
                         * 5 - out of action, no death sequence. Else breathable: the player keeps state 5 (ejected),
                         * an AI mech is set to state 4 (an ordinary death, its pilot counted as ejected); hostile
                         * atmosphere: state 4 (the player: end status 4). Invulnerable player: 0x10016280 returns. */
                        if (t->destroyed) t->intact_out = 1;
                        else if (!(t->human && t->invulnerable)) {
                            t->ejected = g_planet.hostile ? 2 : 1;
                            t->intact_out = t->human && !g_planet.hostile;
                            t->destroyed = 1;
                        }
                    }
                }
                bn->rounds = 0;
            }
            break;
        }
        eq = (id / 10) * 10;                                   /* equipment */
        if (!silent && t->human && t->crit_said_n < 8 &&      /* announced (0x100167b0): not MASC, the cockpit or endo / ferro */
            ((eq >= 5300 && eq <= 5900 && eq % 50 == 0 && eq != 5750)
             || (eq == 7000 && (!combat_dos || t->jet_fuel != 2))   /* 0x25e28 */
             || (eq == 6000 && t->sink_per_tick != 0)))
            t->crit_said[t->crit_said_n++] = id;
        if (eq == 5500 || eq == 5550 || eq == 5600 || eq == 5650 || eq == 5800 || eq == 5850) {
            t->speed_gain -= 0.100006103515625f;               /* hip, leg actuators, gyro, engine */
            if (t->speed_gain < 0) t->speed_gain = 0;
            if (eq == 5800) { t->jet_fuel = -2; t->jet_ddy = 0; t->jets = 0; t->no_jump = 1; }   /* gyro: no jets */
        } else if (eq == 6000) {
            /* heat sink: 0.000763 less dissipation while it is positive (it can go below 0), else 0 */
            if (t->sink_per_tick > 0) t->sink_per_tick -= 0.000762939453125f; else t->sink_per_tick = 0;
        } else if (eq == 5750) t->destroyed = 1;              /* cockpit */
        else if (eq == 5900) { if (g_planet.hostile) t->destroyed = 1; }   /* life support */
        else if (eq == 7000) {                                 /* jump jet */
            if (t->jets < 1) t->jet_ddy = 0;
            else if (combat_dos) {
                /* 0x25e68 divides the 16.16 thrust by the old count.
                 * Keep the indivisible remainder on the surviving jets. */
                int32_t thrust = (int32_t)lroundf(t->jet_ddy * 65536.0f);
                t->jet_ddy = (float)(thrust - thrust / t->jets) / 65536.0f;
            } else t->jet_ddy -= t->jet_ddy / (float)t->jets;
            if (t->jets > 0) t->jets--;
            if (t->jets == 0) t->jet_fuel = -2;
        }
        else if (eq >= 5300 && eq <= 5450 && (!combat_dos || eq % 50 == 0)) display_critical(t, 2);
        else if (eq == 5700) display_critical(t, 5);
        else if ((eq == 8000 || eq == 9000) && !silent) {      /* endo steel / ferro: another entry takes it, silently */
            idx = damage_roll(t, &t->rng, t->slot_count[i]);
            silent = 1;
            continue;
        }
        const float floor_gain = combat_dos ? 0x6666 / 65536.0f : 0.4f;   /* DOS 0x26222 */
        if (fabsf(t->speed_gain) >= 1e-7f && t->speed_gain < floor_gain) t->speed_gain = floor_gain;
        break;
    }
    if (t->slot_count[i] <= 0) return;                          /* already emptied (the location went with it) */
    for (k = idx; k < t->slot_count[i] - 1; k++) t->slots[i][k] = t->slots[i][k + 1];
    t->slots[i][k] = 0;
    t->slot_count[i]--;
}

static int hit_location(const combat_unit *t, unsigned *rng)
{
    float total = 0, r;
    int l;
    for (l = 0; l < 8; l++) total += t->hit_w[l];
    if (total <= 0) {
        static const float fallback[8] = {2, 14, 26, 14, 10, 10, 12, 12};   /* unknown geometry */
        int i;
        float ft = 0;
        for (i = 0; i < 8; i++) ft += fallback[i];
        r = frand(rng) * ft;
        for (i = 0; i < 8; i++) { if (r < fallback[i]) return i + 1; r -= fallback[i]; }
        return 3;
    }
    r = frand(rng) * total;
    for (l = 0; l < 8; l++) { if (r < t->hit_w[l]) return l + 1; r -= t->hit_w[l]; }
    return 3;
}

static void apply_damage_at(combat_unit *t, float dmg, int rear, int loc, unsigned *rng);

static void apply_damage(combat_unit *t, float dmg, int rear, unsigned *rng)
{
    apply_damage_at(t, dmg, rear, hit_location(t, rng), rng);
}

int combat_damage_live = 1;
/* the full jet tank, c[0x30] (controller +0xc0) in ticks: 3Dfx 0x712 = 1810 (0x10041beb at load, 0x1001a5ad / 0x1001a63c,
 * the Jets bar 0x1001c783); DOS MW2.EXE 0x71c = 1820 everywhere (0x4ce84 at load, 0x27b84 / 0x27c57 / 0x27c7d, the bar
 * 0x314b9). The front end sets it by edition */
float combat_jet_fuel_max = 1810.0f;
/* the refill with the jets released, both 0x1001a5ad (3Dfx) and DOS 0x27c63: below the full tank c[0x30] += the frame's
 * whole ticks >> 2 (no cap that frame), else = full. The 3D looks keep ticks / 4 (unchanged); the DOS look takes the
 * DOS rule at the agreed 30 fps: 182 / 30 = 6.07 ticks a frame - the clock's whole ticks 6 or 7, >> 2 = 1 a frame,
 * 30 a second (ticks / 4 is 45.5). The front end sets it by edition */
int combat_jet_refill_dos = 0;
int combat_ct_split = 3;   /* 3: the 3D editions' CT spread, 2: DOS's (the front end sets it by edition) */
#ifndef MW2_RELEASE
float combat_test_wheat[COMBAT_WEAPON_COUNT];   /* TEST ONLY */
#endif
int combat_dos = 0;   /* combat rules and weapon data for the DOS edition */
enum titanium_combat combat_titanium = TITANIUM_COMBAT_NONE;
#ifndef MW2_RELEASE
static const char *combat_damage_src = "weapon";   /* TEST ONLY: what the next damage is, for MW2_DAMAGE_LOG */
#define DAMAGE_SOURCE(label) (combat_damage_src = (label))
#else
#define DAMAGE_SOURCE(label) ((void)0)
#endif

int combat_dos_damage_level(const combat_unit *u, int loc, int rear, int divisor)
{
    const int64_t scale = u->dos_shade_scale[rear][loc];
    if (!scale || divisor <= 0) return 0;
    int64_t armor = (int64_t)((rear ? u->rear[loc] : u->armor[loc]) * 65536.0f) / divisor;
    int64_t structure = (int64_t)(combat_structure_left(u, loc) * 65536.0f);
    int level = 15 - (int)(3 * (armor + structure) / (scale * 65536));
    return level > 0 && level < 16 ? level : 0;
}

/* DOS 0x26567 uses the side that actually took damage. 0x1e7e0 only raises the model's shade. */
static void record_dos_shade(combat_unit *u, int loc, int rear)
{
    if (!combat_dos) return;
    int level = combat_dos_damage_level(u, loc, rear, u->dos_shade_divisor);
    if (level > u->dos_shade[loc]) u->dos_shade[loc] = (uint8_t)level;
}

/* DOS 0x26270 normally clears the projectile owner after updating the damage
 * display (0x265d6). A location breaking off can return before that write. */
static int damage_location(combat_unit *t, float dmg, int rear, int loc, unsigned *rng)
{
    int i, r, n;
    float *arm;
    /* a CT hit is spread: the 3D editions rand(3) -> 2 / 3 / 4 (0x10017264); DOS rand(2) -> 2 / 3 (MW2.EXE 0x263c8) -
     * DOSBox AQUASCN1 H T A L: one side torso and the CT take every hit, the other side torso none */
    if (loc == 3) loc = 2 + damage_roll(t, rng, combat_ct_split == 2 ? 2 : 3);
    i = loc - 1;
    t->damage_taken += (int)dmg;
    /* DOS splash (0x518c9) still hits all eight locations. 0x26454
     * wears down remaining armor even on an arm lost with its torso.
     * destroy_location separately prevents duplicate equipment loss. */
    if (!combat_dos && t->loc_gone[i]) return t->destroyed;
    rear = rear && (loc == 2 || loc == 3 || loc == 4);
    arm = rear ? &t->rear[i] : &t->armor[i];
    *arm -= dmg;
    if (*arm >= 1e-7f) { record_dos_shade(t, i, rear); return 1; }
    /* 0x264a4 sets the shared front/rear latch even when 0x26487
     * skips the alert during startup or shutdown. */
    const int alert = t->human && !t->shutdown && !t->destroyed && (!combat_dos || !t->offline);
    if (!(t->breach_latch & (1u << i))) {
        t->breach_latch |= 1u << i;
        if (alert) t->breach_sound = 1;
    }
    /* breached (armour at or below 0): the rest into this location's structure */
    t->internal[i] += *arm;
    *arm = 0;
    /* 0x10017383: the player's head (1) or centre torso (3, after the CT remap) breached by a hit of more than 2 points,
     * not yet destroyed (state 4): the red flash (DAT_1024cce0) */
    if (t->human && (loc == 1 || loc == 3) && !t->destroyed && dmg > 2.0f) t->red_flash = 1;
    if (t->internal[i] < 1e-7f) {
        /* 0x2577f returns before zeroing the structure of a detached
         * part. Later hits can drive its raw counter negative. A stripped
         * side torso stays attached (0x257f4 / 0x2580f), so it resets again. */
        if (loc == 2 || loc == 4) t->internal[i] = 0;
        destroy_location(t, loc);
        return t->destroyed;
    }
    /* critical hits: rand(5) rolls (re-drawn each pass); rand(100) < 20 with items in the list is one: 12 destroys the
     * location, else rand(count) picks the entry */
    for (n = 0; n < damage_roll(t, rng, 5); n++) {
        r = damage_roll(t, rng, 100);
        if (r < 20 && t->slot_count[i] > 0) {
            if (r == 12) { destroy_location(t, loc); return t->destroyed; }
            crit_item(t, loc, damage_roll(t, rng, t->slot_count[i]), 0);
            /* DOS 0x26553 returns to the loop condition even if the critical
             * destroys the location or triggers an automatic ejection. */
            if (!combat_dos && (t->destroyed || t->loc_gone[i])) return 1;
        }
    }
    record_dos_shade(t, i, rear);
    return 1;
}

static void apply_damage_at(combat_unit *t, float dmg, int rear, int loc, unsigned *rng)
{
#ifndef MW2_RELEASE
    static int dlog = -1;
    if (MW2_DEVELOPMENT_LOGS && dlog < 0) dlog = mw2_development_env("MW2_DAMAGE_LOG") != NULL;
    if (MW2_DEVELOPMENT_LOGS && dlog && combat_damage_live && !t->invulnerable && dmg > 1e-7f)
        fprintf(stderr, "damage %s %s %s loc %d%s %.3f\n", combat_damage_src, t->destroyed ? "wreck" : t->human ? "player" : "ai", t->loadout, loc, rear ? "r" : "", (double)dmg);
#endif
    if (t->invulnerable) return;
    if (t->dos_hit_credit) t->dos_hit_credit(t->dos_roll_context, t, 0);
    /* DOS records hit credit before checking damage and location. */
    if (!combat_damage_live || !(dmg > 1e-7f) || loc < 1 || loc > 8) return;
    if (damage_location(t, dmg, rear, loc, rng) && t->dos_hit_credit)
        t->dos_hit_credit(t->dos_roll_context, t, 1);
}

int combat_fire(combat_unit *u, combat_unit *t, float distance, float rel_angle, unsigned *rng)
{
    int rear;
    while (rel_angle > 180.0f) rel_angle -= 360.0f;
    while (rel_angle < -180.0f) rel_angle += 360.0f;
    rear = rel_angle > -90.0f && rel_angle < 90.0f;
    int i, dealt = 0;
    if (u->destroyed || t->destroyed) return 0;
    for (i = 0; i < u->weapon_count; i++) {
        combat_weapon *cw = &u->weapons[i];
        const sim_weapon spec = weapon_spec(cw->weapon), *sw = &spec;
        float range = range_cm(cw->weapon), p;
        /* trigger */
        if (cw->state == CW_READY && !u->shutdown && !u->loc_gone[cw->location] && distance <= range &&
            !(u->hold_fire_above > 0 && u->heat > u->hold_fire_above)) {
            start_volley(u, cw, 1);
        }
        /* projectiles released since the last call (assumed: instant hit, range-based odds) */
        p = 0.85f - 0.35f * (distance / range);
        if (distance > range) p = 0;
        while (cw->pulses_due > 0) {
            cw->pulses_due--;
            if (frand(rng) < p) {
                apply_damage(t, sw->damage, rear, rng);
                dealt += (int)(sw->damage + 0.5f);
                t->heat += sw->target_heat;   /* PPC / flamer heat the target (engine 0x10044f60) */
            }
            if (t->destroyed) { cw->pulses_due = 0; break; }
        }
    }
    return dealt;
}

void combat_override(combat_unit *u)
{
    if (u->shutdown_pending && !u->shutdown) u->override = 1;
}

int combat_health(const combat_unit *u)
{
    int l;
    float h = 0;
    for (l = 0; l < MEK_LOC_COUNT; l++) h += u->armor[l] + u->rear[l] + combat_structure_left(u, l);
    return (int)h;
}

int combat_out_of_weapons(const combat_unit *u)
{
    /* 0x10020880: 1 only when the unit HAS weapon slots (+0xa8 != 0) and none is usable (slot +8 != -1 and +0x20 != 0;
     * expending the last round sets state -1). An unarmed unit (a vehicle with no weapons, MARO's limousine) is not
     * "out of weapons" - it never takes the forced flee (0x1001ea40) */
    int i;
    if (u->weapon_count <= 0) return 0;
    /* DOS 0x2e24d checks both fields. DOR00MGU's four weapons
     * are marked ready at load, although no bin feeds any of them. */
    for (i = 0; i < u->weapon_count; i++)
        if (u->weapons[i].state != -1 && (!combat_dos || u->weapons[i].ammo != 0)) return 0;
    return 1;
}

float combat_max_range(const combat_unit *u)
{
    int i;
    float r = 0;
    for (i = 0; i < u->weapon_count; i++) if (range_cm(u->weapons[i].weapon) > r) r = range_cm(u->weapons[i].weapon);
    return r;
}

void combat_trigger(combat_unit *u, float distance) { combat_trigger_mask(u, distance, 0xFFFFFFFFu); }

static uint32_t trigger_mask(combat_unit *u, float distance, uint32_t mask, int release_now)
{
    int i;
    uint32_t started = 0;
    if (u->destroyed || u->shutdown || u->offline) return 0;
    /* a human pilot (0x100437a0 / 0x10044440): a weapon fires on the press of its trigger, not while it is held (a
     * repeating weapon re-fires from the volley's end, see release_due), and with no range check */
    if (u->human) mask &= u->fire_edge;
    /* A stock DOS Elemental starts with zero internal structure in its weapon locations.
     * A location is disabled when damage marks it gone. */
    for (i = 0; i < u->weapon_count; i++) {
        const int slot = combat_weapon_slot(u, i);
        combat_weapon *cw = &u->weapons[slot];
        if (slot < 32 && !(mask & (1u << slot))) continue;
        /* DOS checks ammunition at release, after latching the volley. */
        if (cw->state == CW_READY && (combat_dos || cw->ammo != 0) && !u->loc_gone[cw->location] &&
            (u->human || distance <= range_cm(cw->weapon)) &&
            /* AI (0x100232b0): fire a weapon only if heat + its heat stays under 65 */
            !(u->hold_fire_above > 0 && u->heat + weapon_spec(cw->weapon).heat >= u->hold_fire_above)) {
            start_volley(u, cw, release_now);
            if (slot < 32) started |= 1u << slot;
        }
    }
    return started;
}

uint32_t combat_trigger_mask(combat_unit *u, float distance, uint32_t mask)
{
    return trigger_mask(u, distance, mask, 1);
}

uint32_t combat_dos_player_weapons(combat_unit *u, int ticks, uint32_t mask)
{
    begin_weapon_tick(u, (float)ticks);
    /* 0x52083 samples the trigger first. A weapon that recycles at
     * 0x523b5 in the same update cannot start from that press. */
    const uint32_t started = trigger_mask(u, 0, mask, 0);
    advance_weapons(u, (float)ticks);
    return started;
}

/* 0x10043f80: the selection moves to the next weapon that is still there */
static void ai_next_weapon(combat_unit *u)
{
    int k, n = u->weapon_count, i = u->ai_sel;
    for (k = 1; k <= n; k++) {
        int j = (i + k) % n;
        if (u->weapons[j].state >= 0 && !u->loc_gone[u->weapons[j].location]) { u->ai_sel = j; break; }
    }
}

/* engine 0x100232b0: the weapon that passes stays selected (+0xac), returned; -1 none */
static int ai_choose(combat_unit *u, float distance, float heat, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    int tries, n = u->weapon_count;
    const int attempts = combat_dos && u->dos_ai_select_limit > 0 ? u->dos_ai_select_limit : n;
    /* DOS 0x2e980 and 0x52af0 can select during startup or shutdown. The weapon update
     * waits until the unit comes online before it consumes the trigger. */
    if (u->destroyed || (!combat_dos && (u->shutdown || u->offline)) || n <= 0) return -1;
    if (u->ai_sel < 0 || u->ai_sel >= n) u->ai_sel = 0;
    for (tries = 0; tries < attempts; tries++) {
        int i = u->ai_sel;
        combat_weapon *cw = &u->weapons[i];
        const sim_weapon sw = weapon_spec(cw->weapon);
        int usable = cw->state >= 0 && !u->loc_gone[cw->location];
        /* 0x100151a0: 3 inside the minimum range (+0x3c), 2 inside the range, 1 at it, 0 beyond: fires on 1-2 */
        if (usable && distance >= (float)sw.field3c && distance <= range_cm(cw->weapon) &&
            sw.heat + heat < 65.0f && cw->state == CW_READY && cw->ammo != 0 &&
            rng(ctx, (unsigned)(sw.refire / (combat_dos ? 91 : 90) + 1)) == 0)
            return i;
        ai_next_weapon(u);
    }
    return -1;
}

int combat_ai_fire(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    int i = ai_choose(u, distance, u->heat, rng, ctx);
    if (i >= 0 && !u->shutdown && !u->offline) start_volley(u, &u->weapons[i], 1);
    return i;
}

int combat_ai_select(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    return ai_choose(u, distance, u->heat, rng, ctx);
}

/* DOS 0x2e9db checks +0x98. Damage and nearby fire add to +0x94
 * (0x50a48, 0x51e65), which the heat update folds in at 0x24ffc. */
int combat_dos_ai_select_at_tick(combat_unit *u, float distance, unsigned (*rng)(void *ctx, unsigned n), void *ctx)
{
    return ai_choose(u, distance, u->heat_mark, rng, ctx);
}

int combat_ai_trigger(combat_unit *u)
{
    /* engine 0x100437a0 (unit state 2), a unit other than the player: no group triggers (+0x27..+0x2a), so +0x25 alone:
     * pressed with the latch (+0x10c bit 1) clear - latch, and the selected weapon (+0xac) starts its volley if ready
     * (state 1: +0x24 = per volley, state 2, +0x10 = 0; the release loop then counts this frame's ticks, combat_tick);
     * released with the latch set - unlatch and 0x10043f80(0): the next weapon is selected */
    int n = u->weapon_count, started = -1;
    if (u->destroyed || u->shutdown || u->offline || n <= 0) return -1;
    if (u->ai_sel < 0 || u->ai_sel >= n) u->ai_sel = 0;
    if (u->ai_trigger) {
        if (!u->ai_latch) {
            combat_weapon *cw = &u->weapons[u->ai_sel];
            u->ai_latch = 1;
            if (cw->state == CW_READY) {
                cw->state = CW_FIRING;
                cw->shots = weapon_spec(cw->weapon).per_volley;
                cw->t = 0;
                cw->volley_start = 1;
                cw->homing = u->lock_target;
                started = cw->weapon;
            }
        }
    } else if (u->ai_latch) {
        u->ai_latch = 0;
        ai_next_weapon(u);
    }
    /* The volley checks the trigger when it releases its last shot. Once a DOS
     * weapon enters the repeat wait, it checks the selection at the end. */
    u->fire_held = u->ai_trigger ? 1u << u->ai_sel : 0;
    return started;
}

int combat_next_projectile_ex(combat_unit *u, int *first) { return combat_next_projectile_at(u, first, NULL); }
int combat_next_projectile_at(combat_unit *u, int *first, int *loc) { return combat_next_projectile_h(u, first, loc, NULL); }
float combat_last_age;
int combat_next_projectile_h(combat_unit *u, int *first, int *loc, int *homing)
{
    int dos_first = 0;
    for (int i = 0; i < u->weapon_count; i++) {
        const int slot = combat_weapon_slot(u, i);
        combat_weapon *cw = &u->weapons[slot];
        dos_first |= cw->dos_volley_marker;
        if (cw->pulses_due > 0) {
            int volley_start = cw->volley_start;
            if (combat_dos) {
                /* DOS 0x524bc consumes the flag on the next successful release
                 * in slot order, including a release from a different volley.
                 * The last ammunition round flies without consuming it. */
                volley_start = dos_first && (cw->state >= 0 || cw->pulses_due > 1);
                if (volley_start)
                    for (int k = 0; k <= i; k++) u->weapons[combat_weapon_slot(u, k)].dos_volley_marker = 0;
            }
            combat_last_age = cw->pulse_age[0];   /* first due, first out */
            for (int k = 1; k < cw->pulses_due && k < 24; k++) cw->pulse_age[k - 1] = cw->pulse_age[k];
            cw->pulses_due--;
            if (first) *first = volley_start;
            cw->volley_start = 0;
            if (loc) *loc = weapon_mount(cw);
            if (homing) *homing = cw->homing;
            return cw->weapon;
        }
    }
    return -1;
}

int combat_next_projectile(combat_unit *u) { return combat_next_projectile_ex(u, NULL); }
int combat_weapon_kind(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? sim_weapons[w].type : -1; }
int combat_weapon_has_object(int w) { return w >= 0 && w < COMBAT_WEAPON_COUNT && !(sim_weapons[w].type == 7 && sim_weapons[w].visual < 0); }   /* +0x14: 0 only for the flamer (3D edition table) */
float combat_weapon_damage(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? weapon_spec(w).damage : 0; }
int combat_weapon_sound(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? sim_weapons[w].sound : 0; }
int combat_weapon_visual(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? sim_weapons[w].visual : -1; }

void combat_damage_at(combat_unit *t, float dmg, int loc, unsigned *rng)
{
#ifndef MW2_RELEASE
    const char *was = combat_damage_src;
    combat_damage_src = "area";
#endif
    apply_damage_at(t, dmg, 0, loc, rng);
#ifndef MW2_RELEASE
    combat_damage_src = was;
#endif
}

float combat_dos_hit_angle(float heading, const int32_t velocity[3])
{
    /* 0x509e7..0x50a23 uses the current velocity, including guidance.
     * Keep the subtraction and wrap in 16.16 so one unit either side
     * of a broadside still selects the correct torso armour. */
    int32_t angle = (int32_t)lrintf(heading * 65536.0f) - dos_atan2(velocity[0], velocity[2]);
    angle %= 360 * 65536;
    if (angle > 180 * 65536) angle -= 360 * 65536;
    if (angle < -180 * 65536) angle += 360 * 65536;
    return angle / 65536.0f;
}

int combat_hit(combat_unit *t, int w, int loc, float rel_angle, unsigned *rng)
{
    int rear;
    /* DOS 0x50a73 sends any unit part struck by the projectile to 0x26270.
     * A wreck keeps taking hits until its remaining parts leave collision. */
    if ((!combat_dos && t->destroyed) || w < 0 || w >= COMBAT_WEAPON_COUNT) return 0;
    while (rel_angle > 180.0f) rel_angle -= 360.0f;
    while (rel_angle < -180.0f) rel_angle += 360.0f;
    rear = rel_angle > -90.0f && rel_angle < 90.0f;
    const sim_weapon spec = weapon_spec(w);
    apply_damage_at(t, spec.damage, rear, loc, rng);
    t->heat += spec.target_heat;
    return (int)(spec.damage + 0.5f);
}

#ifndef MW2_RELEASE
int combat_crit_ammo(combat_unit *u)
{
    int l, k, b;
    if (u->destroyed) return 0;
    for (b = 0; b < u->bin_count; b++) {
        if (u->bins[b].id / 100 <= 100 || u->bins[b].rounds < 1) continue;   /* LRM 20 ammunition never explodes (0x1001680a) */
        for (l = 0; l < 8; l++) {
            if (u->loc_gone[l]) continue;
            for (k = 0; k < u->slot_count[l]; k++)
                if (u->slots[l][k] == u->bins[b].id) { crit_item(u, l + 1, k, 0); return 1; }
        }
    }
    return 0;
}
#endif

int combat_jettison(combat_unit *u, int wi)
{
    combat_weapon *cw;
    if (!u || wi < 0 || wi >= u->weapon_count) return 0;
    cw = &u->weapons[wi];
    if (weapon_spec(cw->weapon).per_volley <= 0 || cw->ammo <= 0) return 0;   /* an energy weapon (-1) or empty */
    /* DOS 0x52bb6 and Win95 0x10044220 zero the weapon's ammo and mark it spent.
     * Its bins retain their counters, which DOS still uses on a critical. */
    cw->ammo = 0;
    cw->state = -1;
    if (!combat_dos) cw->shots = 0;
    return 1;
}

int combat_has_masc(const combat_unit *u)
{
    int l, k;
    /* 0x28495 reads the load-time flag even after a critical removes the slot. */
    if (combat_dos) return u->dos_masc;
    for (l = 0; l < 8; l++) for (k = 0; k < MEK_SLOTS; k++) if (is_masc(u->slots[l][k])) return 1;
    return 0;
}

int combat_weapon_min_range(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? weapon_spec(w).field3c : 0; }
float combat_weapon_range(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? range_cm(w) : 0; }
float combat_weapon_speed(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? (float)weapon_spec(w).speed : 0; }
int   combat_weapon_life(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? weapon_spec(w).life : 0; }
int   combat_weapon_drop(int w) { return (w >= 0 && w < COMBAT_WEAPON_COUNT) ? weapon_spec(w).drop : 0; }

static int jets_held(const combat_unit *u, int jetting)
{
    return jetting && u->jets > 0 && u->jet_fuel >= 0 &&
           !u->no_jump && !u->offline && !u->shutdown && !u->destroyed;
}

void combat_jets_forward(combat_unit *u, int on, float dt, float *hvel)
{
    u->jet_forward = on;
    if (jets_held(u, on) && u->jet_fuel > 0) *hvel += u->jet_ddy * dt * COMBAT_TICKS_PER_S;
}

void combat_dos_masc_heat(combat_unit *unit)
{
    if (unit->no_heat) return;
    /* 0x27fbb shifts accumulated 16.16 heat (+0x98). The current
     * frame's weapon heat (+0x94) is added at 0x24ffc. */
    const float add = (float)((int32_t)lrintf(unit->heat_mark * 65536.0f) >> 2) / 65536.0f;
    unit->heat += add;
    unit->heat_mark += add;
}

/* 0x27b6a: -2 (absent) can receive jets, -1 (disabled) cannot. */
static int combat_jet_grant_pending(const combat_unit *u)
{
    return u->grant_jets && (u->jet_fuel == -2 || (u->jets <= 0 && (!combat_dos || u->jet_fuel >= 0)));
}

int combat_dos_jet_state(const combat_unit *u, int jetting, int ticks)
{
    /* 0x27b6a grants jets before steering checks the tank at 0x27ba7. */
    const int grant = combat_jet_grant_pending(u);
    if (grant) {
        if (!jetting || u->offline || u->shutdown || u->destroyed) return JETS_OFF;
    } else if (!jets_held(u, jetting)) return JETS_OFF;
    const float tank = grant ? combat_jet_fuel_max : u->jet_fuel;
    return tank > (u->infinite_jets ? 0 : ticks) ? JETS_FIRING : JETS_HELD;
}

static int jet_charge(combat_unit *u, int jetting, float ticks, float dt, int dos)
{
    /* engine 0x1001a58a: with the input held (and the mech up) the tank only drains - to 0, never refilling while
     * held; it refills a quarter tick per tick only with the input released; thrust (and jet heat) only while the
     * tank holds fuel after this frame's burn. A tank at -2 (no jets: gyro / last jet lost) does neither */
    int held, jet;
    if (combat_jet_grant_pending(u)) {   /* "flygirl": tank -2 (no jets) -> 0x712, 3 jets, thrust 3 g */
        u->jet_fuel = combat_jet_fuel_max; u->jets = 3; u->no_jump = 0;
        /* 0x27b85 triples PLNT gravity after rounding it to 16.16 at 0x4e62e. */
        if (combat_dos) {
            const int64_t g = (int32_t)lrintf(g_planet.gravity_g * 65536.0f);
            u->jet_ddy = (float)(3 * ((g * 0x794 + 32768) >> 16)) / 65536.0f;
        } else u->jet_ddy = 3.0f * (0.0296f * g_planet.gravity_g);
    }
    held = jets_held(u, jetting);
    if (u->jets > 0 && u->jet_fuel >= 0) {
        if (held) {
            if (!u->infinite_jets) u->jet_fuel -= ticks;   /* Win95 0x10026f30: the cheat skips the burn */
            if (u->jet_fuel <= 0) u->jet_fuel = 0;
        } else if (dos) {   /* 0x27c57: the signed whole-tick quarter, capped on the next update */
            if (u->jet_fuel < combat_jet_fuel_max) u->jet_fuel += (float)((int)ticks / 4);
            else u->jet_fuel = combat_jet_fuel_max;
        } else if (combat_jet_refill_dos) {   /* standalone callers that have no DOS frame clock */
            int n;
            u->jet_refill_acc += dt * 30.0f;
            n = (int)u->jet_refill_acc;
            u->jet_refill_acc -= (float)n;
            while (n-- > 0) {
                if (u->jet_fuel < combat_jet_fuel_max) u->jet_fuel += (float)((int)(COMBAT_TICKS_PER_S / 30.0f) >> 2);   /* 6 >> 2 = 1 (7 >> 2 too) */
                else u->jet_fuel = combat_jet_fuel_max;
            }
        } else if (u->jet_fuel < combat_jet_fuel_max) {
            u->jet_fuel += ticks * 0.25f;
            if (u->jet_fuel > combat_jet_fuel_max) u->jet_fuel = combat_jet_fuel_max;
        }
    }
    jet = held && u->jet_fuel > 0;
    u->jet_on = jet;   /* 0x1001a180 (0x1001a679 / 0x1001a688): firing with fuel left clears object +0x80 bits 2 / 0 - the walk keys hold */
    if (jet) {
        u->heat += ticks * (float)u->jets * 0.005859375f;           /* 3/512 per jet per tick */
        if (u->no_heat) u->heat = 0;
    }
    return jet;
}

int combat_dos_jets(combat_unit *u, int jetting, int ticks)
{
    return jet_charge(u, jetting, (float)ticks, 0.0f, 1);
}

/* DOS 0x273de and 0x28c08 compare signed 16.16 centimetres per tick.
 * The exact hard-landing threshold is also used for leg damage. */
#define DOS_HARD_LANDING (-0x102762 / 65536.0f)
int combat_landing_sound(float vy)
{
    if (vy >= (combat_dos ? -0x56276 / 65536.0f : -5.384f)) return 0;
    return vy < (combat_dos ? DOS_HARD_LANDING : -16.154f) ? 0xe5 : 0xe6;
}

static float fall_damage(float vy)
{
    if (!combat_dos) return (vy + 16.154f) * -1.5476f;
    /* 0x27421 divides in fixed point before multiplying by 50. */
    const int32_t excess = (int32_t)lrintf(vy * 65536.0f) + 0x102762;
    return (float)((int64_t)excess * 65536 / -0x204ec4) * (50.0f / 65536.0f);
}

static int jet_move(combat_unit *u, int jet, float ticks, unsigned *rng, const combat_motion *motion)
{
    u->landed_vy = 0;
    /* standing / walking (engine 0x10019310 -> 0x10019e28): the unit stands only with its feet at or under the ground
     * (asked at its centre height, 0x10010080: the highest surface within 10 m of the centre, else the highest below) -
     * walked up a slope it is set on it; off anything lower, a downhill step too, it is airborne (+0x78 clear, 0x10019dde)
     * and falls at the planet's gravity until its feet reach the ground: no snap-down */
    if (motion) {
        u->y += motion->dy;
        u->vy = motion->vy;
    } else {
        if (!jet && fabsf(u->vy) < 1e-7f && u->y <= u->ground) { u->y = u->ground; u->vy = 0; return 0; }
        const float g = 0.0296f * g_planet.gravity_g;
        float a = -g;
        if (jet) a = u->jet_ddy - g + (u->vy > 1e-7f ? (g - u->jet_ddy) / g_planet.jet_damping * u->vy * 3620.0f : 0);
        if (jet && u->jet_forward) a = u->vy > 1e-7f ? -g : 0;   /* forward thrust: no lift, level glide */
        u->y += (0.5f * a * ticks + u->vy) * ticks;
        u->vy += a * ticks;
    }
    /* DOS keeps the attempted velocity if the feet reach exactly floor height. */
    if (motion ? motion->landed || u->y < u->ground : u->y <= u->ground) {
        if (combat_landing_sound(u->vy) == 0xe5 && !u->no_collision_damage && !u->destroyed) {   /* fall damage to both legs (0x10019310: only with
                                                                          * Collision Damage on, DAT_1024ac6c + 3; a wreck lands
                                                                          * first - state 4 -> 0x1000c4d0 and return, 0x10019e71) */
            float dmg = fall_damage(u->vy);
            DAMAGE_SOURCE("fall");
            apply_damage_at(u, dmg, 0, 8, rng);
            apply_damage_at(u, dmg, 0, 7, rng);
            DAMAGE_SOURCE("weapon");
        }
        u->landed_vy = u->vy;   /* the touch-down (0x10019e28..: sound and camera jolt when faster than 5.384 cm/tick) */
        u->y = u->ground;
        u->vy = 0;
        return 0;
    }
    return u->y > u->ground;
}

void combat_apply_dos_motion(combat_unit *u, unsigned *rng, const combat_motion *motion)
{
    jet_move(u, 0, (float)motion->ticks, rng, motion);
}

int combat_jets_motion(combat_unit *u, int jetting, float dt, unsigned *rng, const combat_motion *motion)
{
    const float ticks = motion ? (float)motion->ticks : dt * COMBAT_TICKS_PER_S;
    const int jet = jet_charge(u, jetting, ticks, dt, motion != NULL);
    return jet_move(u, jet, ticks, rng, motion);
}

int combat_jets(combat_unit *u, int jetting, float dt, unsigned *rng)
{
    return combat_jets_motion(u, jetting, dt, rng, NULL);
}

void combat_land(combat_unit *u, float vy, unsigned *rng)
{
    /* combat_jets' touch-down at vertical speed vy (cm/tick): fall damage to both legs beyond 16.154 cm/tick with Collision
     * Damage on, the landing speed kept for the sound (0x10019e54..0x10019ee0), stood on the ground */
    if (combat_landing_sound(vy) == 0xe5 && !u->no_collision_damage && !u->destroyed) {
        float dmg = fall_damage(vy);
        if (mw2_development_env("MW2_FALL_TRACE")) fprintf(stderr, "fall: landed at %.2f cm/tick, %.1f damage a leg\n", (double)vy, (double)dmg);   /* TEST ONLY */
        DAMAGE_SOURCE("fall");
        apply_damage_at(u, dmg, 0, 8, rng);
        apply_damage_at(u, dmg, 0, 7, rng);
        DAMAGE_SOURCE("weapon");
    }
    u->landed_vy = vy;
    u->y = u->ground;
    u->vy = 0;
}

int combat_jets_firing(const combat_unit *u, int jetting, float dt)
{
    float burn = u->infinite_jets ? 0.0f : dt * COMBAT_TICKS_PER_S;
    return jets_held(u, jetting) && u->jet_fuel > burn;
}

float combat_jets_dy(const combat_unit *u, int jetting, float dt)
{
    /* combat_jets' vertical move for this frame without making it (engine 0x10019310: the move 0x1000b5e0 gets
     * (v + a ticks / 2) ticks in y with the x / z parts) - the same fuel, thrust and standing rules */
    const float g = 0.0296f * g_planet.gravity_g;
    float ticks = dt * COMBAT_TICKS_PER_S, a;
    int jet = combat_jets_firing(u, jetting, dt);
    if (!jet && fabsf(u->vy) < 1e-7f && u->y <= u->ground) return 0.0f;
    a = -g;
    if (jet) a = u->jet_ddy - g + (u->vy > 1e-7f ? (g - u->jet_ddy) / g_planet.jet_damping * u->vy * 3620.0f : 0);
    if (jet && u->jet_forward) a = u->vy > 1e-7f ? -g : 0;
    return (0.5f * a * ticks + u->vy) * ticks;
}

/* DOS 0x20916 / 0x20abe calculate the fixed-point damage before splitting it
 * across the unit's locations or truncating it to whole scenery hit points. */
int32_t combat_dos_collision_damage(int32_t speed)
{
    if (speed <= 200000) return 0;
    return (int32_t)((int64_t)(speed - 200000) * 65536 / 1300000) * 3;
}

/* engine 0x1000c1f0: where a collision lands, by the contact normal (pointing from what was struck toward the unit, y up):
 * normal y below -0.866 (struck from above: the unit ran up into it) - the head, the damage x max(1, 2 x the other's
 * tonnage / its own) when the other is a unit; normal y above 0.7071 (ground-like, or on top of a unit) - half to each
 * leg; else by the bearing of the struck surface from the torso's facing: 45-135 degrees to a side that arm, else that
 * side's torso */
static void collide(combat_unit *u, float speed, const float normal[3], float heading, float twist,
                    int other_tons, int latch, unsigned *rng)
{
    const float ny = normal[1];
    const int32_t fixed = combat_dos ? combat_dos_collision_damage((int32_t)(speed * 65536.0f)) : 0;
    const int32_t normal_y = combat_dos ? (int32_t)lrintf(ny * 65536.0f) : 0;
    float dmg = combat_dos ? fixed / 65536.0f : (speed - 3.0693676f) * 0.050123077f * 3.0f;
    if (latch) u->blocked = 1;   /* terrain (0x10019d84 -> 0x1000c3c0) and a unit (0x10019d77 -> 0x1000c160) alike: every contact
                                  * frame - the impact cuts the velocity to a quarter (msim_world_impact), so pressing on stays
                                  * under the threshold; blocked = the contact (the player's impact-sound latch 0x1007c338) */
    if (dmg <= 0 || u->destroyed || u->invulnerable || u->no_collision_damage || mw2_development_env("MW2_NO_COLLISION_DAMAGE")) return;   /* Combat Variables */
    if (combat_dos ? normal_y < -56756 : ny < -0.8660254f) {   /* from above: the head */
        if (other_tons > 0) {
            const int own_tons = u->tons > 0 ? u->tons : 1;
            if (combat_dos) {
                /* 0x2095f truncates the weight-scaled damage before applying it. */
                const int64_t scaled = (int64_t)fixed * 4 * other_tons / own_tons;
                if (scaled > fixed) dmg = (float)scaled / 65536.0f;
            } else {
                const float k = 2.0f * (float)other_tons / (float)own_tons;
                if (k > 1.0f) dmg *= k;
            }
        }
        apply_damage_at(u, dmg, 0, 1, rng);
        return;
    }
    if (combat_dos ? normal_y > COMBAT_DOS_WALKABLE_NORMAL_Y : ny > 0.70710677f) {
        const float each = combat_dos ? (fixed >> 1) / 65536.0f : dmg * 0.5f;
        apply_damage_at(u, each, 0, 7, rng);
        apply_damage_at(u, each, 0, 8, rng);
        return;
    }
    int loc;
    if (combat_dos) {
        /* 0x209a6 uses the 16.16 contact normal and the last placed torso,
         * then adjusts the angle by one revolution at 0x209bb. */
        int32_t bearing = dos_atan2(-(int32_t)lrintf(normal[0] * 65536.0f),
                                   -(int32_t)lrintf(normal[2] * 65536.0f));
        bearing -= (int32_t)lrintf(heading * 65536.0f) + (int32_t)lrintf(twist * 65536.0f);
        if (bearing < -180 * 65536) bearing += 360 * 65536;
        else if (bearing > 180 * 65536) bearing -= 360 * 65536;
        const int32_t angle = bearing < 0 ? -bearing : bearing;
        const int arm = angle >= 45 * 65536 && angle <= 135 * 65536;
        loc = bearing > 0 ? (arm ? 5 : 2) : (arm ? 6 : 4);
    } else {
        float bearing = atan2f(-normal[0], -normal[2]) * 57.29578f - (heading + twist);
        while (bearing > 180.0f) bearing -= 360.0f;
        while (bearing < -180.0f) bearing += 360.0f;
        const float angle = fabsf(bearing);
        const int arm = angle > 45.0f && angle < 135.0f;
        loc = bearing >= 0 ? (arm ? 5 : 2) : (arm ? 6 : 4);
    }
    apply_damage_at(u, dmg, 0, loc, rng);
}

void combat_collision(combat_unit *u, float speed, const float normal[3], float heading, float twist, unsigned *rng)
{
    DAMAGE_SOURCE("terrain");
    collide(u, speed, normal, heading, twist, 0, 1, rng);
    DAMAGE_SOURCE("weapon");
}

void combat_collision_unit(combat_unit *u, float dv, const float normal[3], float heading, float twist,
                           int other_tons, unsigned *rng)
{
    DAMAGE_SOURCE("unit");
    collide(u, dv, normal, heading, twist, other_tons, 0, rng);
    DAMAGE_SOURCE("weapon");
}

float combat_armor_mult(int player, int alliance, int difficulty)
{
    /* engine 0x10041410 (0x1004144a..: DAT_1024bfc4 the player's, DAT_1024bfc0 another alliance's, local the player's
     * side's; applied at 0x100419b8..), DOS 0x4c760 (DAT_000961d8 / DAT_000961d4 / local): by Combat Variables
     * difficulty (DAT_1024ac6c + 5) 0 / 1 / 2. Another value leaves the statics as they were (4 / 4 as loaded): taken as 2 */
    static const float SIDE[3] = {3.0f, 3.0f, 4.0f}, OTHER[3] = {1.0f, 3.0f, 4.0f};
    if (difficulty < 0 || difficulty > 2) difficulty = 2;
    if (player) return 4.0f;
    return alliance == 0 ? SIDE[difficulty] : OTHER[difficulty];   /* 0x10019040: the unit's star's alliance */
}

void combat_set_armor_mult(combat_unit *u, float mult)
{
    /* engine 0x10041410 / DOS 0x4c760: after the MEK copy, armour and rear armour x the factor (16.16 in DOS);
     * the structure is not scaled. The damage display level is a ratio to the starting value (armor_max) */
    int l;
    for (l = 0; l < MEK_LOC_COUNT; l++) {
        u->armor[l] *= mult;
        u->rear[l] *= mult;
        u->armor_max[l] = (int)((float)u->armor_max[l] * mult);
        u->rear_max[l] = (int)((float)u->rear_max[l] * mult);
    }
    u->armor_mult *= mult;
}

void combat_set_player_difficulty(combat_unit *u, int difficulty)
{
    u->sink_per_tick = u->sink_per_tick / heat_sink_per_point(g_planet.temperature, 1) *
                       heat_sink_per_point(g_planet.temperature, difficulty);
}

void combat_set_spawn_temperature(combat_unit *u, int temperature, int difficulty)
{
    const float level_rate = heat_sink_per_point(g_planet.temperature, difficulty);
    const float spawn_rate = heat_sink_per_point(temperature, difficulty);
    if (level_rate != spawn_rate) u->sink_per_tick = u->sink_per_tick / level_rate * spawn_rate;
}
