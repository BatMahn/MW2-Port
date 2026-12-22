/* Exercise DOS weapon state transitions without an archive or renderer. */
#include "combat.h"
#include <assert.h>
#include <stdio.h>

static unsigned always_ready(void *ctx, unsigned bound)
{
    assert(bound != 0);
    (*(int *)ctx)++;
    return 0;
}

static void offline_controller(void)
{
    for (int turret = 0; turret <= 1; turret++) {
        combat_unit u = {.dos_turret = turret, .offline = 1, .weapon_count = 3};
        u.weapons[0] = (combat_weapon){.weapon = 0, .state = CW_FIRING, .shots = 3, .t = 5};
        u.weapons[1] = (combat_weapon){.weapon = 25, .state = CW_REPEAT, .t = 5};
        u.weapons[2] = (combat_weapon){.weapon = 0, .state = CW_RECYCLE, .t = 5};
        combat_tick(&u, 0, 12);
        assert(u.weapons[0].state == (turret ? CW_FIRING : CW_READY));
        assert(u.weapons[0].pulses_due == 0);
        assert(u.weapons[1].state == (turret ? CW_REPEAT : CW_READY));
        assert(u.weapons[2].state == CW_RECYCLE && u.weapons[2].t == 17);
    }
}

static void shutdown_selection(void)
{
    int draws = 0;
    combat_unit u = {.shutdown = 1, .ai_trigger = 1, .weapon_count = 1};
    u.weapons[0] = (combat_weapon){.weapon = 0, .state = CW_READY, .ammo = 20};
    assert(combat_ai_select(&u, 7500, always_ready, &draws) == 0 && draws == 1);
    assert(combat_ai_trigger(&u) == -1 && !u.ai_latch && u.weapons[0].state == CW_READY);
    combat_dos = 0;
    assert(combat_ai_select(&u, 7500, always_ready, &draws) == -1 && draws == 1);
    combat_dos = 1;
}

static void rejected_volley(void)
{
    for (int missing = 0; missing <= 1; missing++) {
        combat_unit u = {.dos_turret = 1, .dos_missing_mounts = missing, .ai_latch = 1, .weapon_count = 2};
        u.weapons[0] = (combat_weapon){.weapon = 0, .state = CW_FIRING, .shots = 20, .ammo = 5 * missing};
        u.weapons[1] = (combat_weapon){.weapon = 0, .state = CW_FIRING, .shots = 2, .ammo = 5, .location = 1};
        combat_tick(&u, 0, 11);
        assert(!u.ai_latch && u.weapons[0].state == CW_FIRING && u.weapons[0].shots == 0);
        assert(u.weapons[0].t == 11 && u.weapons[0].ammo == 5 * missing);
        int first = 0, loc = 0;
        assert(combat_next_projectile_at(&u, &first, &loc) == 0 && first && loc == 1);
        combat_tick(&u, 0, 4);
        assert(u.weapons[0].state == CW_RECYCLE && u.weapons[0].t == 0);
    }
}

static void heat_announcements(void)
{
    for (int human = 0; human <= 1; human++) {
        combat_unit u = {.human = human, .heat = 66};
        combat_tick(&u, 0, 1);
        assert(u.heat_warning == human && u.warn_latch == human);
        u.heat = 81;
        combat_tick(&u, 0, 1);
        assert(u.shutdown_pending && u.seq_alarm == human && u.alarm_latch == human);
        combat_tick(&u, 0, 1093);
        assert(u.shutdown && u.auto_shutdown == human);
    }
}

static void landing(void)
{
    unsigned seed = 1;
    combat_unit u = {.ground = -10, .vy = -20};
    u.armor[6] = u.armor[7] = 50;
    combat_damage_live = 1;
    assert(combat_landing_sound(-0x56276 / 65536.0f) == 0);
    assert(combat_landing_sound(-0x56277 / 65536.0f) == 0xe6);
    assert(combat_landing_sound(-0x102762 / 65536.0f) == 0xe6);
    assert(combat_landing_sound(-0x102763 / 65536.0f) == 0xe5);
    combat_land(&u, -0x102762 / 65536.0f, &seed);
    assert(u.armor[6] == 50 && u.armor[7] == 50);
    combat_land(&u, -20, &seed);
    assert(u.landed_vy == -20 && u.y == -10 && u.vy == 0);
    assert(u.armor[6] == 50 - 390050 / 65536.0f && u.armor[7] == u.armor[6]);
    u.no_collision_damage = 1;
    combat_land(&u, -25, &seed);
    assert(u.landed_vy == -25 && u.armor[6] == 50 - 390050 / 65536.0f);
}

static void heat_budget(void)
{
    int draws = 0;
    combat_unit u = {.weapon_count = 1, .heat_mark = 63, .heat = 66.5f};
    u.weapons[0] = (combat_weapon){.weapon = 0, .state = CW_READY, .ammo = 20};
    assert(combat_dos_ai_select_at_tick(&u, 8000, always_ready, &draws) == 0);
    combat_tick_heat(&u, 0, 1);
    assert(combat_dos_ai_select_at_tick(&u, 8000, always_ready, &draws) == -1);
    assert(draws == 1);
}

static unsigned one_critical(void *ctx, unsigned bound)
{
    int *draw = ctx;
    return (*draw)++ == 0 && bound == 5;
}

static void launcher_criticals(void)
{
    unsigned seed = 1;
    for (int dump = 0; dump <= 1; dump++) {
        int draw = 0;
        combat_unit u = {.human = 1, .weapon_count = 1, .bin_count = 1,
                         .dos_roll = one_critical, .dos_roll_context = &draw};
        combat_weapon *cw = &u.weapons[0];
        *cw = (combat_weapon){.weapon = 1, .item = 101, .state = CW_READY, .ammo = 3, .bin_n = 1};
        u.bins[0] = (combat_bin){.id = 10101, .rounds = 3};
        u.internal[4] = 20;
        u.slot_count[4] = 3;
        u.slots[4][0] = 10101;
        u.slots[4][1] = u.slots[4][2] = 101;
        if (dump) assert(combat_jettison(&u, 0));
        combat_damage_at(&u, 1, 5, &seed);
        assert(u.ammo_blown && u.bins[0].rounds == 0 && u.internal[4] == 13);
        assert(cw->state == -1 && cw->ammo == (dump ? -3 : 0));
        /* Only a bin hit taking the total to exactly zero disables the
         * launcher. Its own critical can still be announced once after a dump. */
        for (int j = 0; j < 2; j++) {
            draw = 0;
            combat_damage_at(&u, 1, 5, &seed);
            assert(cw->dos_disabled && u.crit_said_n == dump);
        }
    }
    int draw = 0;
    combat_unit u = {.human = 1, .weapon_count = 1, .dos_roll = one_critical, .dos_roll_context = &draw};
    u.weapons[0] = (combat_weapon){.weapon = 1, .item = 101, .state = CW_FIRING, .ammo = 3, .shots = 3};
    u.internal[4] = 20;
    u.slot_count[4] = 1;
    u.slots[4][0] = 101;
    combat_tick_weapons(&u, 0, 18);
    combat_damage_at(&u, 1, 5, &seed);
    assert(u.weapons[0].state == -1 && u.crit_said_n == 1);
    assert(combat_next_projectile(&u) == 1);
    combat_tick_weapons(&u, 0, 18);
    assert(combat_next_projectile(&u) == -1);
}

static void equipment_damage(void)
{
    unsigned seed = 1;
    int draw = 0;
    combat_unit u = {.human = 1, .offline = 1, .jets = 3, .jet_fuel = 2, .jet_ddy = 7760 / 65536.0f,
                     .dos_roll = one_critical, .dos_roll_context = &draw};
    u.internal[6] = 10;
    u.slot_count[6] = 1;
    u.slots[6][0] = 7000;
    combat_damage_at(&u, 1, 7, &seed);
    assert(u.breach_latch == (1u << 6) && !u.breach_sound && !u.crit_said_n);
    assert(u.jets == 2 && u.jet_ddy == 5174 / 65536.0f);
    u.offline = 0;
    u.slot_count[6] = 1;
    u.slots[6][0] = 5500;
    u.speed_gain = 0.45f;
    draw = 0;
    combat_damage_at(&u, 1, 7, &seed);
    assert(!u.breach_sound && u.breach_latch == (1u << 6));
    assert(u.speed_gain == 0x6666 / 65536.0f);
    u.internal[7] = 10;
    combat_damage_at(&u, 1, 8, &seed);
    assert(u.breach_sound && u.breach_latch == ((1u << 6) | (1u << 7)));
    u.breach_sound = 0;
    combat_damage_at(&u, 1, 8, &seed);
    assert(!u.breach_sound);
}

static void side_torso_hits(void)
{
    for (int side = 2; side <= 4; side += 2) {
        for (int rear = 0; rear <= 1; rear++) {
            unsigned seed = 1;
            const int torso = side - 1, arm = side == 2 ? 4 : 5;
            combat_unit u = {.human = 1, .weapon_count = 2};
            for (int i = 0; i < 8; i++) {
                u.armor[i] = 4;
                u.rear[i] = 6;
                u.internal[i] = 3;
            }
            for (int i = 0; i < 2; i++) {
                const int loc = i ? arm : torso;
                u.weapons[i] = (combat_weapon){.weapon = 1, .item = 101 + i, .state = CW_READY, .location = loc};
                u.slot_count[loc] = 1;
                u.slots[loc][0] = 101 + i;
            }
            const float first = rear ? 0 : 180, opposite = rear ? 180 : 0;
            float *remaining = rear ? u.armor : u.rear;
            combat_hit(&u, 11, side, first, &seed);
            assert(u.loc_gone[torso] && u.loc_gone[arm] && !u.destroyed);
            assert(u.weapons[0].state == -1 && u.weapons[1].state == -1);
            assert(!u.slot_count[torso] && !u.slot_count[arm]);
            assert(remaining[torso] == (rear ? 4 : 6) && u.internal[torso] == 0);
            combat_hit(&u, 0, side, opposite, &seed);
            assert(remaining[torso] == (rear ? 2 : 4));
            combat_hit(&u, 11, side, opposite, &seed);
            combat_hit(&u, 0, side, first, &seed);
            assert(!u.armor[torso] && !u.rear[torso] && !u.internal[torso]);
            assert(u.armor[2] == 4 && u.rear[2] == 6 && u.internal[2] == 3);
            u.breach_sound = 0;
            combat_hit(&u, 0, arm + 1, first, &seed);
            assert(u.armor[arm] == 2 && !u.breach_sound);
            combat_hit(&u, 11, arm + 1, first, &seed);
            assert(!u.armor[arm] && u.internal[arm] == -16 && u.breach_sound);
            int health = combat_health(&u);
            assert(combat_structure_left(&u, arm) == 0);
            u.breach_sound = 0;
            combat_hit(&u, 0, arm + 1, first, &seed);
            assert(!u.breach_sound && u.armor[2] == 4);
            assert(u.internal[arm] == -18 && combat_health(&u) == health);
            combat_damage_at(&u, 0.25f, arm + 1, &seed);
            assert(u.internal[arm] == -18.25f && combat_health(&u) == health);
            assert(!u.destroyed && !u.crit_said_n && seed == 1);
        }
    }
}

static void stock_mounts(const char *path)
{
    char error[128];
    prj_archive *archive = prj_open(path, error, sizeof error);
    assert(archive);
    combat_unit u;
    assert(combat_init(&u, archive, "TUR01DRP") == 0 && u.weapon_count == 10);
    static const int mounts[5] = {4, 5, 1, 3, 2};
    for (int i = 0; i < u.weapon_count; i++) {
        int loc = -1;
        u.weapons[i].pulses_due = 1;
        assert(combat_next_projectile_at(&u, NULL, &loc) >= 0);
        assert(loc == mounts[i % 5]);
    }
    assert(combat_init(&u, archive, "DOR00MGU") == 0 && combat_out_of_weapons(&u));
    assert(combat_init(&u, archive, "BTM00STD") == 0 && u.weapon_count >= 8);
    assert(u.jets == 0 && u.jet_fuel == -2 && u.jet_ddy == 0);
    assert(u.weapons[7].location == MEK_LT && u.weapons[7].dos_mount == MEK_HEAD + 1);
    combat_dos = 0;
    assert(combat_init(&u, archive, "BTM00STD") == 0 && !u.weapons[7].dos_mount && u.jet_fuel == 0);
    combat_dos = 1;
    prj_close(archive);
}

int main(int argc, char **argv)
{
    combat_dos = 1;
    offline_controller();
    shutdown_selection();
    rejected_volley();
    heat_announcements();
    landing();
    heat_budget();
    equipment_damage();
    launcher_criticals();
    side_torso_hits();
    if (argc > 1) stock_mounts(argv[1]);
    puts("DOS combat checks passed");
    return 0;
}
