/* shim_combat.c - the port's combat.c with its statics reachable, for tools/audit/simdiff.py (ctypes) */
#include "../../src/combat.c"

combat_unit *shim_unit_new(void) { combat_unit *u = calloc(1, sizeof *u); return u; }
void shim_unit_free(combat_unit *u) { free(u); }
void shim_set_dos(int on) { combat_dos = on; }

void shim_titanium_weapon(int profile, int weapon, float values[13])
{
    combat_titanium = (enum titanium_combat)profile;
    sim_weapon spec = weapon_spec(weapon);
    const float fields[] = {
        spec.repeat, spec.per_volley, spec.speed, spec.drop, spec.field3c, spec.range,
        spec.ammo_per_ton, spec.refire, spec.interval, spec.life, spec.damage, spec.heat, spec.target_heat,
    };
    memcpy(values, fields, sizeof fields);
}

void shim_titanium_volley(int profile, int weapon, int age, int ticks, int shots, float values[3])
{
    combat_titanium = (enum titanium_combat)profile;
    combat_unit unit = {.weapon_count = 1};
    combat_weapon *slot = &unit.weapons[0];
    slot->weapon = weapon;
    slot->ammo = -1;
    slot->state = CW_FIRING;
    slot->shots = shots;
    slot->t = (float)age;
    combat_tick(&unit, 0.0f, ticks);
    values[0] = (float)slot->pulses_due;
    values[1] = slot->t;
    values[2] = unit.heat;
}

int shim_dos_volley_sounds(const int weapons[2], const int ages[2], const int shots[2], int ticks, int output[16])
{
    combat_unit unit = {.weapon_count = 2};
    int count = 0, first, weapon;
    for (int i = 0; i < 2; i++) {
        unit.weapons[i] = (combat_weapon){.weapon = weapons[i], .state = CW_FIRING, .ammo = -1,
                                        .shots = shots[i], .t = (float)ages[i]};
    }
    combat_tick(&unit, 0.0f, ticks);
    while ((weapon = combat_next_projectile_ex(&unit, &first)) >= 0)
        if (first) output[count++] = combat_weapon_sound(weapon);
    return count;
}

void shim_dos_pulse_repeat(int state, int age, int shots, int selected, int single, int group,
                           int ticks, int result[4])
{
    combat_unit unit = {.weapon_count = 1, .ai_sel = selected,
                        .fire_held = single ? 1u << selected : 0, .dos_group_trigger = group};
    combat_weapon *slot = &unit.weapons[0];
    *slot = (combat_weapon){.weapon = 27, .state = state, .ammo = -1, .shots = shots, .t = (float)age};
    combat_tick(&unit, 0.0f, ticks);
    result[0] = slot->state;
    result[1] = (int)slot->t;
    result[2] = slot->shots;
    result[3] = slot->pulses_due;
}

void shim_dos_empty_weapon_release(int weapon, int unlimited, const int ticks[4], int output[20])
{
    combat_unit unit = {.weapon_count = 1, .human = 1, .unlimited_ammo = unlimited};
    combat_weapon *slot = &unit.weapons[0];
    *slot = (combat_weapon){.weapon = weapon, .state = CW_READY, .ammo = 0};
    for (int frame = 0; frame < 4; frame++) {
        unit.fire_held = frame == 0;
        combat_dos_player_weapons(&unit, ticks[frame], 1);
        output[frame * 5 + 0] = slot->state;
        output[frame * 5 + 1] = slot->ammo;
        output[frame * 5 + 2] = slot->shots;
        output[frame * 5 + 3] = slot->pulses_due;
        output[frame * 5 + 4] = (int)(unit.heat * 65536);
    }
}

int shim_dos_damage_shade(const int base[3], const int remaining[3], int divisor,
                          int previous, int damage, int rear, int loc)
{
    combat_unit unit = {.dos_shade_divisor = divisor};
    int i = loc - 1;
    unit.armor[i] = (float)remaining[0] / 65536.0f;
    unit.rear[i] = (float)remaining[1] / 65536.0f;
    unit.internal[i] = (float)remaining[2] / 65536.0f;
    unit.dos_shade_scale[0][i] = dos_shade_scale(base[0], base[2]);
    unit.dos_shade_scale[1][i] = dos_shade_scale(base[1], base[2]);
    unit.dos_shade[i] = (uint8_t)previous;
    unsigned seed = 1;
    apply_damage_at(&unit, (float)damage / 65536.0f, rear, loc, &seed);
    return unit.dos_shade[i];
}

static unsigned record_weapon_roll(void *ctx, unsigned bound)
{
    *(unsigned *)ctx = bound;
    return 0;
}

void shim_weapon_parameters(int w, int out[18])
{
    const sim_weapon sw = weapon_spec(w);
    combat_unit u = {0};
    unsigned bound = 0;
    u.weapon_count = 1;
    u.weapons[0].weapon = w;
    u.weapons[0].ammo = -1;
    u.weapons[0].state = CW_READY;
    u.weapons[0].location = MEK_CT;
    u.internal[MEK_CT] = 1.0f;
    combat_ai_select(&u, 10000.0f, record_weapon_roll, &bound);
    /* DOS table order, with both heat values in 16.16 units. */
    out[0] = combat_weapon_kind(w);
    out[1] = combat_weapon_visual(w);
    out[2] = sw.repeat;
    out[3] = combat_weapon_has_object(w);
    out[4] = sw.per_volley;
    out[5] = sw.ammo_per_ton;
    out[6] = combat_weapon_sound(w);
    out[7] = combat_weapon_drop(w);
    out[8] = (int)combat_weapon_speed(w);
    out[9] = (int)combat_weapon_damage(w);
    out[10] = (int)lroundf(sw.heat * 65536.0f);
    out[11] = (int)lroundf(sw.target_heat * 65536.0f);
    out[12] = combat_weapon_min_range(w);
    out[13] = (int)combat_weapon_range(w);
    out[14] = sw.refire;
    out[15] = sw.interval;
    out[16] = combat_weapon_life(w);
    out[17] = (int)bound;
}

struct weapon_rolls { const unsigned *values; unsigned *bounds; int used; };
static unsigned scripted_weapon_roll(void *ctx, unsigned bound)
{
    struct weapon_rolls *r = ctx;
    int i = r->used++;
    r->bounds[i] = bound;
    return r->values[i] % bound;
}

int shim_ai_weapon_pick(int n, int sel, int distance, int starting, float heat, const int (*slots)[3],
                        const unsigned *rolls, unsigned *bounds, int *end_sel)
{
    combat_unit u = {0};
    struct weapon_rolls r = {rolls, bounds, 0};
    u.weapon_count = n;
    u.ai_sel = sel;
    u.offline = starting;
    u.heat = heat;
    u.internal[MEK_CT] = 1.0f;
    for (int i = 0; i < n; i++) {
        u.weapons[i].weapon = slots[i][0];
        u.weapons[i].state = slots[i][1];
        u.weapons[i].ammo = slots[i][2];
        u.weapons[i].location = MEK_CT;
    }
    int picked = combat_ai_select(&u, (float)distance, scripted_weapon_roll, &r);
    *end_sel = u.ai_sel;
    return picked;
}

void shim_jet_step(int fuel, int held, int power, int infinite, int out[5])
{
    combat_unit u = {0};
    const float dt = 6.0f / COMBAT_TICKS_PER_S;
    unsigned rng = 1;
    combat_jet_fuel_max = 1820;
    combat_jet_refill_dos = 1;
    u.jets = fuel < 0 ? 0 : 3;
    u.jet_fuel = (float)fuel;
    u.jet_refill_acc = 0.5f;  /* the six-tick step crosses a 30 Hz recharge boundary */
    u.jet_ddy = 0.12f;
    u.offline = power < 2;
    u.shutdown = power == 3;
    u.infinite_jets = infinite;
    out[3] = combat_jets_firing(&u, held, dt);
    out[4] = combat_jets_dy(&u, held, dt) > 0.0f;
    combat_jets(&u, held, dt, &rng);
    out[0] = (int)lroundf(u.jet_fuel);
    out[1] = u.jet_on;
    out[2] = (int)(u.heat * 65536.0f);
}

/* heat: one frame - `add` heat (16.16) arrives, `ticks` whole ticks pass (the DOS frame) */
typedef struct {
    int heat16, sink16, ticks, add16;
    int shutdown, pending, override, latch, warn_latch, destroyed;
    int msg_warn, msg_seq, msg_down, restarted;
    float seq_ticks, heat;
} shim_heat;
void shim_heat_setup(combat_unit *u, int sink16, int human, int seed)
{
    memset(u, 0, sizeof *u);
    u->sink_per_tick = (float)sink16 / 65536.0f;
    u->human = human;
    u->rng = (unsigned)seed;
    u->hold_fire_above = human ? 0 : 65;
}
void shim_heat_frame(combat_unit *u, shim_heat *h)
{
    u->heat += (float)h->add16 / 65536.0f;
    u->override = h->override;
    u->heat_warning = u->seq_alarm = u->auto_shutdown = u->restarted = 0;
    combat_tick(u, (float)h->ticks / COMBAT_TICKS_PER_S, h->ticks);
    h->heat = u->heat;
    h->shutdown = u->shutdown; h->pending = u->shutdown_pending; h->override = u->override;
    h->latch = u->alarm_latch; h->warn_latch = u->warn_latch; h->destroyed = u->destroyed;
    h->msg_warn = u->heat_warning; h->msg_seq = u->seq_alarm; h->msg_down = u->auto_shutdown; h->restarted = u->restarted;
    h->seq_ticks = u->seq_ticks;
}
void shim_set_seq(combat_unit *u, float t) { u->seq_ticks = t; }
/* the unit's dissipation per tick (16.16 units x heat sinking) as combat_init and combat_set_player_difficulty set it */
float shim_unit_sink(int heat_sinking, int player, int difficulty, int temperature)
{
    combat_unit u; combat_planet p = {1.0f, temperature, 100000.0f, 0};
    combat_set_planet(&p);
    memset(&u, 0, sizeof u);
    u.sink_per_tick = (float)heat_sinking * (g_planet.temperature < -30 ? 0.00152587890625f : g_planet.temperature > 50 ? 0.0006866455078125f : 0.000762939453125f);
    if (player) combat_set_player_difficulty(&u, difficulty);
    return u.sink_per_tick;
}
/* Try one heat override roll, returning bit 0 for a cook-off and bit 1 for a random draw. */
int shim_override_roll(int ticks, unsigned seed, int invulnerable)
{
    combat_unit u;
    memset(&u, 0, sizeof u);
    u.human = 1;
    u.rng = seed;
    u.override = 1;
    u.shutdown_pending = 1;
    u.invulnerable = invulnerable;
    u.heat = u.heat_mark = 105.0f;
    combat_tick(&u, (float)ticks / COMBAT_TICKS_PER_S, ticks);
    return u.destroyed | ((u.rng != seed) << 1);
}

void shim_shutdown_cookoff(int invulnerable, int rounds, int elapsed, int out[4])
{
    combat_unit u = {0};
    u.human = 1;
    u.invulnerable = invulnerable;
    u.shutdown = 1;
    u.shutdown_pending = 1;
    u.heat = u.heat_mark = 105.0f;
    u.seq_ticks = (float)(elapsed - 6);
    u.internal[MEK_CT] = 65.0f;
    if (rounds > 0) {
        u.weapon_count = u.bin_count = u.slot_count[MEK_CT] = 1;
        u.weapons[0] = (combat_weapon){.weapon = 10, .location = MEK_CT, .ammo = rounds, .state = CW_READY};
        u.bins[0] = (combat_bin){.id = 11001, .rounds = rounds};
        u.slots[MEK_CT][0] = 11001;
    }
    combat_tick(&u, 6.0f / COMBAT_TICKS_PER_S, 6);
    out[0] = u.destroyed;
    out[1] = u.weapons[0].ammo;
    out[2] = (int)u.internal[MEK_CT];
    out[3] = u.ammo_blown;
}
/* collision damage: armour taken from each location (out[8]) for a collide() at the given speed / normal / bearing */
void shim_collision_at_pose(int unit, int32_t speed, const int32_t normal[3], int32_t heading, int32_t twist,
                            int own_tons, int other_tons, int32_t out[8])
{
    combat_unit mover = {.tons = own_tons};
    unsigned rng = 1;
    float n[3];
    for (int axis = 0; axis < 3; axis++) n[axis] = normal[axis] / 65536.0f;
    for (int i = 0; i < 8; i++) mover.armor[i] = mover.armor_max[i] = 256;
    const float yaw = heading / 65536.0f, torso = twist / 65536.0f;
    if (unit) combat_collision_unit(&mover, speed / 65536.0f, n, yaw, torso, other_tons, &rng);
    else combat_collision(&mover, speed / 65536.0f, n, yaw, torso, &rng);
    for (int i = 0; i < 8; i++) out[i] = (int32_t)((256.0f - mover.armor[i]) * 65536.0f);
}
