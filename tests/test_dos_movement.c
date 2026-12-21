/* DOS controller and movement boundaries, independent of the renderer and game archive. */
#include "msim.h"
#include "dos_trig.h"
#include <assert.h>
#include <stdio.h>

static void landing(void)
{
    /* 0x273de and 0x28c08 use strict thresholds. Damage truncates the
     * division to 16.16 before multiplying by 50 at 0x27421. */
    assert(combat_landing_sound(-0x56276 / 65536.f) == 0);
    assert(combat_landing_sound(-0x56277 / 65536.f) == 230);
    assert(combat_landing_sound(-0x102762 / 65536.f) == 230);
    assert(combat_landing_sound(-0x102763 / 65536.f) == 229);
    combat_damage_live = 1;
    for (int contact = 0; contact < 2; contact++) {
        for (int excess = 32; excess <= 33; excess++) {
            combat_unit u = {0};
            u.armor[6] = u.armor[7] = 100;
            unsigned rng = 0;
            const float vy = -(0x102762 + excess) / 65536.f;
            if (contact) combat_land(&u, vy, &rng);
            else {
                combat_motion motion = {.vy = vy, .dy = -1, .ticks = 1, .landed = 1};
                combat_jets_motion(&u, 0, 0, &rng, &motion);
            }
            assert(u.armor[6] == 100 - (excess == 33 ? 50 / 65536.f : 0));
            assert(u.armor[6] == u.armor[7]);
        }
    }
}

static void jets(void)
{
    /* The tank may run dry while steering still suppresses MASC (0x27f0e). */
    combat_unit u = {.jets = 2, .jet_fuel = 7};
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_FIRING);
    assert(combat_dos_jet_state(&u, 1, 7) == JETS_HELD);
    assert(u.jet_fuel == 7);
    assert(!combat_dos_jets(&u, 1, 7) && u.jet_fuel == 0);
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_HELD);
    assert(combat_dos_jet_state(&u, 0, 6) == JETS_OFF);
    u.infinite_jets = 1;
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_HELD);
    u.jet_fuel = 1;
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_FIRING);
    u.shutdown = 1;
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_OFF);

    /* Flygirl grants a full tank and triples rounded gravity at 0x27b85. */
    combat_planet planet = {.gravity_g = 0.9f};
    combat_set_planet(&planet);
    u = (combat_unit){.grant_jets = 1, .jet_fuel = -1};
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_OFF);
    assert(!combat_dos_jets(&u, 1, 6) && u.jet_fuel == -1);
    u.jet_fuel = -2;
    assert(combat_dos_jet_state(&u, 1, 6) == JETS_FIRING);
    assert(combat_dos_jets(&u, 1, 6) && u.jet_fuel == 1814);
    assert(u.jets == 3 && u.jet_ddy * 65536 == 5238);
}

static void legs(void)
{
    /* Original 0x27c87..0x27d70 with zero gain after leg loss. */
    for (int player = 0; player <= 1; player++) {
        assert(msim_leg_demand(1024, 9999 * 182 / 65536.f, player, 0, 0, 0, 0) == 0);
        assert(msim_leg_demand(1024, 10000 * 182 / 65536.f, player, 0, 0, 0, 0) * 65536 == 5897327);
    }
    /* Ten six-tick controller visits after 0x2583f removes a leg.
     * A running mech coasts. The player can still turn at 1/8 throttle. */
    float throttle = 1, speed = 585 * 182 / 64.f, velocity = speed;
    for (int n = 0; n < 10; n++)
        msim_drive_step(&throttle, &speed, &velocity, 0, 1, 585 * 182 / 64.f, 1, 1, 0, 6);
    assert(throttle * 1024 == 167 && speed == 438174 * (182 / 65536.f));
    throttle = speed = velocity = 0;
    for (int n = 0; n < 10; n++)
        msim_drive_step(&throttle, &speed, &velocity, 0.125f, 1, 585 * 182 / 64.f, 1, 1, 0, 6);
    assert(throttle * 1024 == 105 && speed == 19241 * (182 / 65536.f));

    /* Consecutive original 0x27558 / 0x27d70 samples starting at exactly
     * one degree of twist. The old leg demand still drives the first step. */
    float heading = 71997 / 65536.f, twist = 1, servo = 1776992 / 65536.f, demand = -5637535 / 65536.f;
    assert(msim_dos_align_feet(&heading, &twist, &servo, &demand, 13));
    assert(heading * 65536 == 71427 && twist * 65536 == 66106 && servo * 65536 == -7986 && demand == 55);
    assert(msim_dos_align_feet(&heading, &twist, &servo, &demand, 1));
    assert(msim_dos_align_feet(&heading, &twist, &servo, &demand, 13));
    assert(!msim_dos_align_feet(&heading, &twist, &servo, &demand, 0));
    assert(heading * 65536 == 136926 && twist == 0 && servo == 0 && demand == 0);
}

static void stride(void)
{
    static anim_set keys = {.key_count = 4};
    keys.key_flags[1] = 0x10;
    anim_player p = {.cur = -1, .key = -1};
    anim_player_step(&keys, &p, 0, 2, 70, 1, 1);
    anim_player_step(&keys, &p, 0, 2, 70, 1, 1);
    assert(p.key == 1 && p.dos_drive_slow);
    anim_player_step(&keys, &p, 0, 2, 70, p.left, 1);
    assert(p.key == 2 && !p.dos_drive_slow);

    /* A MASC failure adds a quarter of the accumulated heat. A weapon
     * fired this frame adds its own heat later and escapes the penalty. */
    combat_unit u = {.human = 1, .heat_mark = 60 + 3 / 65536.f, .heat = 65 + 3 / 65536.f};
    combat_dos_masc_heat(&u);
    assert(u.heat_mark == 75 + 3 / 65536.f && u.heat == 80 + 3 / 65536.f);
    combat_tick_heat(&u, 6 / 182.f, 6);
    assert(!u.shutdown_pending && u.dhdt_net == 5);
}

static void restore_full_detail(void)
{
    /* SWISSCN1 Nova. A target lock can restore full detail immediately
     * after landing, before the next animation tick updates the base model. */
    static msim sim;
    static world_actor actor;
    static mech3d reduced;
    mech3d_part hips = {.node = 1};
    int armed = 1;
    unsigned char detail = 1;
    struct msim_dos_hull hulls[2] = {{.unit = -1}, {.unit = 0, .repr = &reduced}};
    sim.actor_count = 1;
    sim.actors = &actor;
    sim.armed = &armed;
    sim.col_repr = &detail;
    sim.dos_hulls = hulls;
    actor.mech.parts = &hips;
    actor.mech.part_count = actor.mech.skel_count = 1;
    actor.mech.skel_index[0] = 1;
    actor.mech.skel_parent[0] = -1;
    actor.mech.skel_offset[0][1] = 673;
    actor.mech.origin[1] = 1480;
    mech3d_pose(&actor.mech, NULL, 0);
    assert(hips.pos[1] == 2153);
    actor.mech.origin[1] = 3177;
    msim_dos_target_display_lod(&sim, 0);
    assert(detail == 0 && hips.pos[1] == 3850);
}

int main(void)
{
    /* DOS animation replay, seed 20261221, track index 1089, step 94. */
    assert(dos_cos(2143029738) == 130232725);
    assert(dos_cos(INT32_MAX - 0x5a0000) == dos_sin(INT32_MAX));
    assert(dos_cos(INT32_MAX - 0x5a0000 + 1) == dos_sin(INT32_MIN));
    msim_set_dos(1);
    landing();
    jets();
    legs();
    stride();
    restore_full_detail();
    puts("DOS movement checks passed");
    return 0;
}
