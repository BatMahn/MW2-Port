/* Exercise the AI dispatch paths without a renderer or a game archive.
 * Keep the private helpers inside this test translation unit. */
#include "../src/msim.c"
#include <assert.h>

static msim sim;
static world_actor actors[4];
static combat_unit units[4];
static ai_mind minds[4];
static int armed[4], engage[4], down[4], focus[4], who[4], seen[4], cmd[4], target[4], mate[4];

static void setup(void)
{
    msim_set_dos(1);
    memset(&sim, 0, sizeof sim);
    memset(actors, 0, sizeof actors);
    memset(units, 0, sizeof units);
    sim.actors = actors; sim.actor_count = 3;
    sim.units = units; sim.minds = minds; sim.armed = armed;
    sim.engage = engage; sim.powered_down = down; sim.ai_focus = focus;
    sim.ai_who = who; sim.seen_node = seen; sim.cmd = cmd;
    sim.cmd_target = target; sim.mate_target = mate;
    sim.dos_nav.minds = minds; sim.dos_nav.mind_count = 3; sim.dos_nav.capacity = 12;
    sim.ai.progs[0].state_count = 1;
    sim.ai.progs[0].states[0] = AI_TARGET;
    sim.logic.table_count = 2;
    sim.logic.tables[1].nodes[0].kind = MTBL_K_DESTROY1;
    for (int i = 0; i < 4; i++) {
        ai_init(&minds[i], -1);
        minds[i].dos_nav = &sim.dos_nav;
        armed[i] = engage[i] = 1;
        down[i] = cmd[i] = 0;
        focus[i] = who[i] = -2;
        target[i] = mate[i] = seen[i] = -1;
        actors[i].table = actors[i].alliance = i != 2;
    }
    actors[0].leader = 1;
    sim.player[2] = 10000;
    actors[2].mech.origin[2] = 20000;
}

static void objective_targets(void)
{
    /* Like FUCHARE1, this record has 17 destroy-class structures.
     * An unrelated protect-only entry precedes the first attachment. */
    setup();
    mech3d_part parts[18] = {0};
    mech3d world = {.parts = parts, .part_count = 18};
    struct msim_building buildings[18] = {0};
    sim.world = &world;
    sim.bld = buildings;
    sim.bld_count = 18;
    mtbl_node *n = sim.logic.tables[1].nodes;
    strcpy(n->target, "TESTAREA");
    n->kind = MTBL_K_DESTROY2;
    for (int i = 0; i < 18; i++) {
        strcpy(parts[i].rec, n->target);
        buildings[i].intact = i;
        buildings[i].type = i == 0 ? MTBL_K_PROTECT : MTBL_K_DESTROY1;
        buildings[i].hp = i >= 16;
    }
    int codes[40], ok;
    assert(node_target_list(&sim, n, codes, 40) == 16 && codes[15] == 0x40010);
    assert(cb_targets(&sim, 1, 0, n->kind, n->target, &ok) == 16 && ok == 15);
    buildings[16].hp = 0;
    assert(cb_targets(&sim, 1, 0, n->kind, n->target, &ok) == 16 && ok == 16);
    msim_set_dos(0);
    assert(node_target_list(&sim, n, codes, 40) == 17 && codes[16] == 0x40011);
    assert(cb_targets(&sim, 1, 0, n->kind, n->target, &ok) == 17 && ok == 16);
    msim_set_dos(1);
}

static void interrupted_coverage(void)
{
    setup();
    mech3d_part part = {0};
    mech3d world = {.parts = &part, .part_count = 1};
    struct msim_building building = {.hp = 25, .type = MTBL_K_DESTROY1};
    sim.world = &world;
    sim.bld = &building;
    sim.bld_count = 1;
    mtbl_node *n = sim.logic.tables[1].nodes;
    strcpy(part.rec, "TESTAREA");
    strcpy(n->target, part.rec);
    n->need = 1;
    node_assign(&sim, 1, 0);
    assert(minds[1].state == AI_TARGET && minds[1].node_tgt == 0x40000);
    node_assign(&sim, 1, 0);
    assert(minds[0].state == AI_IDLE);
    /* Retaliation (0x21c0c) shifts the current reference to a unit.
     * The saved building no longer fulfils the node's one-pilot quota. */
    ai_dos_push(&minds[1], -2);
    minds[1].tgt = focus[1] = -1;
    assert(on_target(&sim, 1, 0x20000));
    assert(!on_target(&sim, 1, 0x40000));
    node_assign(&sim, 1, 0);
    assert(minds[0].state == AI_TARGET && minds[0].node_tgt == 0x40000);
    focus[1] = -2;
    assert(ai_dos_pop(&minds[1], 120));
    assert(on_target(&sim, 1, 0x40000));

    /* A heat-disabled pilot can neither cover the task nor take it. */
    minds[0].state = AI_IDLE;
    units[1].shutdown = 1;
    node_assign(&sim, 1, 0);
    assert(minds[0].state == AI_TARGET);
    minds[0].state = minds[1].state = AI_IDLE;
    node_assign(&sim, 1, 0);
    assert(minds[0].state == AI_TARGET && minds[1].state == AI_IDLE);
}

static void heat_shutdown_claims(void)
{
    setup();
    float distance;
    minds[1].state = AI_ATTACK;
    minds[1].tgt = -1;
    minds[1].dos_scenario_order = 1;
    units[1].heat = units[1].heat_mark = 85;
    units[1].shutdown_pending = 1;
    units[1].seq_ticks = 1091;
    combat_tick_heat(&units[1], 1.0f / 182, 1);
    assert(!units[1].shutdown && c7_pick(&sim, 0, &distance) == -2);
    assert(!dos_attacker_handoff(&sim, 0, -1));
    combat_tick_heat(&units[1], 1.0f / 182, 1);
    assert(units[1].shutdown && !down[1]);
    assert(c7_pick(&sim, 0, &distance) == -1);
    assert(dos_attacker_handoff(&sim, 0, -1));
}

static void sighting(void)
{
    float d, x, z, y, face, height;
    int pick;
    setup();
    minds[1].state = AI_ATTACK;
    assert(c7_pick(&sim, 0, &d) == -1); /* no implicit claim */
    minds[1].tgt = -1;
    assert(c7_pick(&sim, 0, &d) == -2);
    down[1] = 1;
    assert(c7_pick(&sim, 0, &d) == -1);
    down[1] = 0;
    sim.logic.tables[1].nodes[0].kind = MTBL_K_PROTECT;
    assert(c7_pick(&sim, 0, &d) == -1);
    /* Slightly nearer by Euclidean distance, tied in DOS centimetres. */
    actors[2].mech.origin[2] = 9999;
    for (int i = 1; i < 142; i++) {
        actors[2].mech.origin[0] = i;
        if (dos_level_distance(i, 9999) == 10000) break;
    }
    assert(dos_level_distance(actors[2].mech.origin[0], 9999) == 10000);
    assert(pick_enemy(&sim, 0, &x, &z, &y, &face, &height, &pick) && pick == -1);
    msim_set_dos(0);
    assert(pick_enemy(&sim, 0, &x, &z, &y, &face, &height, &pick) && pick == 2);
}

static void dispatch(void)
{
    setup();
    units[1].weapon_count = 1;
    units[1].weapons[0].state = -1;
    assert(!assign_ok(&sim, 1, 0));
    units[1].weapon_count = 0;
    assert(assign_ok(&sim, 1, 0)); /* DOS 0x2e240 */
    minds[1].lock_bits = 2;
    assert(!assign_ok(&sim, 1, 0));
    sim.logic.current[1] = 4;
    group_assign(&sim, 1, 0, -1);
    assert(minds[1].state == AI_TARGET && minds[1].tgt == -1);
    setup();
    minds[1].state = AI_PATROL;
    actors[1].mech.origin[0] = 909;
    focus[1] = 2;
    group_assign(&sim, 1, 0, -1);
    assert(dos_assignment(&sim, 1) == -1 && minds[1].dos_saved_pt == 0);
    assert(sim.dos_nav.entry[0].point[0] == 909);
    sim.logic.current[1] = -1;
    assert(dos_attacker_handoff(&sim, 0, -1) && minds[1].state == AI_TARGET);
    sim.logic.current[1] = 0;
    units[1].ai_trigger = 1;
    assert(dos_attacker_handoff(&sim, 0, -1) && minds[1].state == AI_IDLE);
    assert(!units[1].ai_trigger);
}

static void capture_caption(void *user, const char *sound, const char *text)
{
    (void)sound;
    snprintf(user, 96, "%s", text ? text : "");
}

static void objective_captions(void)
{
    setup();
    mtbl_node *n = sim.logic.tables[0].nodes;
    sim.logic.shown[0][0] = 1;
    sim.on_radio = capture_caption;
    char caption[96] = {0};
    sim.shot_user = caption;
    strcpy(n->text, "Destroy Solar Array                at Nav Tau");
    cb_finished(&sim, 0, 0, 1);
    assert(strcmp(caption, "Destroy Solar Array at Nav Tau successful.") == 0);
    assert(strstr(n->text, "  ") != NULL);
    sim.logic.announced[0] = 0;
    strcpy(n->text, "Inspect Dropship Wreckage To    Download Data");
    cb_finished(&sim, 0, 0, 1);
    assert(strcmp(caption, "Inspect Dropship Wreckage To Download Data successf") == 0);
}

static void orders(void)
{
    setup();
    units[0].destroyed = 1;
    minds[1].state = AI_ATTACK;
    minds[1].fled = 1;
    minds[1].tgt = 2; focus[1] = -1; who[1] = -1;
    sync_unit_node(&sim, 1, 0);
    assert(minds[1].state == AI_IDLE && !minds[1].fled);
    assert(dos_assignment(&sim, 1) == -2 && who[1] == -2);
    setup();
    minds[1].state = AI_PATROL;
    ai_waypoint_add(&minds[1], 1, 0, 2);
    sim.logic.tables[1].nodes[0].kind = 0x400;
    sync_unit_node(&sim, 1, 0);
    assert(down[1] && !sim.dos_nav.count);
    setup();
    actors[2].friendly = 1;
    sim.dos_random[0] = 7;
    minds[2].state = AI_ATTACK;
    minds[2].turn = 123;
    minds[2].lock_bits = 2;
    focus[2] = 1;
    assert(msim_command(&sim, 1, MSIM_CMD_ATTACK, 0));
    assert(minds[2].dos_next_fire == 126 && minds[2].turn == 0);
    assert(minds[2].counter && !minds[2].lock_bits && focus[2] == -2);
    assert(msim_command(&sim, 1, MSIM_CMD_ENGAGE, -1));
    assert(dos_assignment(&sim, 2) == 0);
    assert(msim_command(&sim, 1, MSIM_CMD_SHUTDOWN, -1) && down[2]);
    assert(msim_command(&sim, 1, MSIM_CMD_JOIN, -1) && !down[2]);
}

static void star_commands(void)
{
    setup();
    sim.actor_count = sim.dos_nav.mind_count = 4;
    actors[2].friendly = actors[3].friendly = 1;
    actors[3].table = actors[3].alliance = 0;
    actors[3].mech.origin[0] = 16000;
    actors[2].dos_return_target = 0x10003;
    sim.player_nav = 1;
    mech3d_part part = {.pos = {50000, 0, 0}};
    mech3d world = {.parts = &part, .part_count = 1};
    struct msim_building bld = {.hp = 25};
    sim.world = &world;
    sim.bld = &bld;
    sim.bld_count = 1;
    assert(msim_command(&sim, 0, MSIM_CMD_JOIN, -1));
    assert(!order_blocks_retaliation(&sim, 2));
    assert(msim_command(&sim, 1, MSIM_CMD_DEFEND, 3));
    assert(msim_command(&sim, 2, MSIM_CMD_DEFEND, MSIM_TGT_THING(0)));
    assert(!order_blocks_retaliation(&sim, 3));
    assert(msim_command(&sim, 2, MSIM_CMD_ENGAGE, -1));
    assert(!cmd[3] && engage[3] && star_patrol_target(&sim, 3) == MSIM_TGT_THING(0));
    const float *unit = ai_waypoint_first(&minds[2]);
    const float *building = ai_waypoint_first(&minds[3]);
    assert(unit && unit[0] == 6000 && building && building[0] == 25000);

    /* Both pilots are interrupted. Only the first receives a second
     * target, which replaces the unit patrol in its one saved slot. */
    assert(msim_command(&sim, 0, MSIM_CMD_ATTACK, 0));
    assert(order_blocks_retaliation(&sim, 2));
    assert(minds[2].dos_saved.node == 0x20004 && minds[3].dos_saved.node == 0x40000);
    assert(msim_command(&sim, 1, MSIM_CMD_ATTACK, 1));
    assert(dos_assignment(&sim, 2) == 1 && dos_assignment(&sim, 3) == 0);
    assert(ai_dos_pop(&minds[2], 100) && ai_dos_pop(&minds[3], 100));
    assert(minds[2].state == AI_TARGET && minds[2].tgt == 0);
    assert(minds[3].state == AI_PATROL && minds[3].node_tgt == 0x40000);
    assert(!ai_dos_pop(&minds[2], 101));

    /* 0x239c2 uses the star return point even when another nav is selected. */
    assert(msim_command(&sim, 1, MSIM_CMD_DISENGAGE, -1));
    assert(minds[2].state == AI_GODIRECT && minds[2].node_tgt == 0x10003);
    assert(!order_blocks_retaliation(&sim, 2));
    assert(msim_command(&sim, 1, MSIM_CMD_SHUTDOWN, -1));
    assert(order_blocks_retaliation(&sim, 2));

    /* If the restored structure dies before the next tick, the report
     * must already refer to the structure instead of the dead unit. */
    assert(msim_command(&sim, 2, MSIM_CMD_ATTACK, MSIM_TGT_THING(0)));
    assert(msim_command(&sim, 2, MSIM_CMD_ATTACK, 1));
    assert(ai_dos_pop(&minds[3], 110));
    assert(minds[3].state == AI_TARGET && dos_star_target(&minds[3]) == MSIM_TGT_THING(0));

    /* Point 2 is under attack from unit 0. A Protect node bypasses the
     * handoff, and a scenario assignment (0x40) vetoes the response. A
     * direct Attack order (0x11) yields and keeps just the order lock. */
    assert(msim_command(&sim, 1, MSIM_CMD_JOIN, -1));
    assert(msim_command(&sim, 2, MSIM_CMD_ATTACK, 0));
    sim.logic.tables[0].nodes[0].kind = MTBL_K_PROTECT;
    assert(dos_attacker_handoff(&sim, 2, 0) && minds[3].state == AI_TARGET);
    sim.logic.tables[0].nodes[0].kind = MTBL_K_DESTROY1;
    minds[3].dos_scenario_order = 1;
    assert(!dos_attacker_handoff(&sim, 2, 0) && minds[3].state == AI_TARGET);
    minds[3].dos_scenario_order = 0;
    assert(dos_attacker_handoff(&sim, 2, 0) && minds[3].state == AI_IDLE);
    assert(!cmd[3] && target[3] == -1 && mate[3] == -1 && dos_assignment(&sim, 3) == -2);
    assert(!minds[3].counter && minds[3].lock_bits == 1 && order_blocks_retaliation(&sim, 3));
    assert(msim_command(&sim, 2, MSIM_CMD_ENGAGE, -1));
    assert(!order_blocks_retaliation(&sim, 3));
}

static void transitions(void)
{
    setup();
    ai_mind *m = minds;
    ai_view v = {.dos_clock = 200};
    ai_program *p = sim.ai.progs;
    p->states[0] = AI_ATTACK;
    p->rule_count[0] = 1;
    p->rules[0] = (ai_rule){.cond = 6, .action = 3};
    m->random_context = &sim;
    m->random_roll = ms_roll;
    m->counter = m->target = 1;
    m->state = AI_ATTACK;
    m->prev_state = AI_TARGET;
    sim.dos_random[0] = 3;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->target && m->state == AI_TARGET && m->dos_next_fire == 254);
    assert(!m->counter && sim.dos_random_index == 1);

    setup();
    v.has_enemy = 1;
    m->state = AI_ATTACK;
    m->target = m->counter = m->dos_scenario_order = 1;
    m->forced_man = -2;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->state == AI_FLEE && m->lock_bits == 1 && m->target);
    assert(!m->counter && !m->dos_scenario_order);

    /* 0x2e8f1 measures the enemy again after the aircraft's route update.
     * The first waypoint is level, the enemy is above the aircraft. */
    setup();
    m->state = AI_ATTACK;
    m->man = 12;
    m->man_limit = 18200;
    m->random_context = &sim;
    m->random_roll = ms_roll;
    sim.dos_random[0] = 1;
    ai_set_class(m, 5, 80);
    ai_waypoint_add(m, 3000, 0, 20000);
    v.enemy_is_player = 1;
    v.enemy_dist = 20000;
    v.enemy_elev = 15;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->dos_fire_at_waypoint && !m->wants_fire && m->dos_next_fire == 222);
    assert(m->pitch_demand == 15);
}

static void saved_references(void)
{
    setup();
    ai_mind *m = minds;
    m->state = AI_PATROL;
    m->node_tgt = 0x10003;
    ai_dos_push(m, -2);
    m->state = AI_ATTACK;
    m->target = 1;
    m->node_tgt = 0;
    m->tgt = 2;
    /* A second interruption overwrites the sole slot (0x23334). The
     * focus is the player even though the earlier assignment was unit 2. */
    ai_dos_push(m, -1);
    m->tgt = 1;
    m->state = AI_TARGET;
    m->node_tgt = 0x40000;
    assert(ai_dos_pop(m, 42));
    assert(m->state == AI_ATTACK && m->tgt == -1 && m->target && !m->node_tgt);
    assert(!ai_dos_pop(m, 42));

    m->state = AI_GODIRECT;
    m->node_tgt = 0x10003;
    m->target = 0;
    ai_dos_push(m, 2);
    m->node_tgt = 0;
    m->tgt = -1;
    m->target = 1;
    m->state = AI_TARGET;
    assert(ai_dos_pop(m, 60));
    assert(m->node_tgt == 0x10003 && !m->target && m->tgt == -2);
}

static void recon_rules(void)
{
    /* The DOS FRECON program replaces DEFLT's 350 m approach threshold.
     * Its 250 m rule has the same condition and reference (0x21864). */
    setup();
    ai_mind *m = minds;
    ai_program *base = &sim.ai.progs[AIP_DEFLT], *order = &sim.ai.progs[AIP_FRECON];
    base->state_count = 2;
    base->states[0] = AI_TARGET;
    base->states[1] = AI_ATTACK;
    base->rule_count[0] = 1;
    base->rules[0] = (ai_rule){.cond = 3, .cond_ref = 0x40, .range = 350, .next_state = AI_ATTACK, .ref = 0x25};
    *order = *base;
    order->rules[0].range = 250;
    m->progs[1] = AIP_FRECON;
    m->state = AI_TARGET;
    m->target = 1;
    ai_view v = {.enemy_dist = 25000, .has_enemy = 1};
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->state == AI_TARGET);
    v.enemy_dist--;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->state == AI_ATTACK);

    msim_set_dos(0);
    m->state = AI_TARGET;
    v.enemy_dist = 30000;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->state == AI_ATTACK);
}

static void idle_reference(void)
{
    setup();
    ai_mind *m = minds;
    ai_program *p = &sim.ai.progs[AIP_LRECON];
    p->state_count = 1;
    p->states[0] = AI_IDLE;
    p->rule_count[0] = 1;
    p->rules[0] = (ai_rule){.cond = 3, .cond_ref = 0x40, .range = 0, .next_state = AI_IDLE};
    m->progs[1] = AIP_LRECON;
    ai_view v = {.has_enemy = 1, .enemy_dist = 9999};
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(!m->entered && !m->rule_fired);

    /* GREYSCN1 at 250 m. The lead Kit Fox reaches GREYGOE1 on the
     * update that clears its target. The last measurement survives. */
    p->state_count = 2;
    p->states[0] = AI_GODIRECT;
    p->states[1] = AI_IDLE;
    m->state = AI_GODIRECT;
    m->dos_bearing = 6200537;
    v = (ai_view){.has_goal = 1, .goal_dist = 7971, .goal_radius = 8000,
                  .goal_bearing = 6200492 / 65536.0f};
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    dos_warning_bearing(&sim, m, &v);
    assert(m->state == AI_IDLE && m->dos_bearing == 6200492);
}

static void resume_rules(void)
{
    /* After a pop DOS looks up the next rule in the restored state's
     * table. The stale state's second rule would have entered attack. */
    setup();
    ai_mind *m = minds;
    ai_program *p = sim.ai.progs;
    p->state_count = 3;
    p->states[0] = AI_ATTACK;
    p->states[1] = AI_IDLE;
    p->states[2] = AI_TARGET;
    p->rule_count[0] = p->rule_count[1] = 2;
    p->first_rule[1] = 2;
    p->rules[0] = (ai_rule){.cond = 6, .action = 3, .cond_ref = 0x40};
    p->rules[1] = (ai_rule){.cond = 3, .cond_ref = 0x2a, .range = 100, .next_state = AI_ATTACK};
    p->rules[2] = p->rules[1];
    p->rules[3] = (ai_rule){.cond = 7, .cond_ref = 0x4201, .range = 100, .ref = 0x25, .next_state = AI_TARGET};
    ai_dos_push(m, -2);
    m->state = AI_ATTACK;
    m->target = 1;
    ai_view v = {.has_goal = 1, .c7_ok = 1};
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->dos_popped && m->c7_fired && m->state == AI_TARGET);
}

static void approach_first_tick(void)
{
    for (int range = 32768; range <= 32769; range++) {
        setup();
        ai_mind *m = minds;
        m->state = AI_ATTACK;
        m->man = 2;
        m->man_limit = 9100;
        ai_view v = {.has_enemy = 1, .enemy_dist = range, .enemy_is_player = 1};
        ai_step(&sim.ai, m, &v, 1.0f / 182, 1);
        /* The signed low word of -32769 is +32767. */
        assert(m->man == (range == 32768 ? 2 : -1));
    }
}

static void turning_jets(void)
{
    setup();
    ai_mind *m = minds;
    ai_view v = {.has_enemy = 1, .enemy_dist = 12000, .enemy_is_player = 1,
                 .enemy_bearing = 10, .grounded = 1, .pilot_level = 1, .can_jump = 1,
                 .jets_installed = 1, .jet_fuel = 300};
    m->state = AI_ATTACK;
    m->man = 0;
    m->man_limit = 18;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->jet && m->man == 0);
    v.enemy_bearing = 120;
    v.twist_limit = 90;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(!m->jet && m->man == -1);
}

static void unsupported_transition(void)
{
    setup();
    ai_mind *m = minds;
    ai_program *p = &sim.ai.progs[AIP_FDEFEND];
    p->state_count = 1;
    p->states[0] = -1;
    m->progs[1] = AIP_FDEFEND;
    assert(!ai_allows(&sim.ai, m, AI_RECON));
    assert(ai_allows(&sim.ai, m, AI_TARGET));
    assert(!ai_allows(&sim.ai, m, -1));
    m->state = AI_TARGET;
    m->counter = m->target = 1;
    sim.ai.progs[0].rule_count[0] = 1;
    sim.ai.progs[0].rules[0] = (ai_rule){.cond = 4, .next_state = AI_RECON};
    ai_view v = {.has_enemy = 1};
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->rule_fired && !m->entered && m->counter && m->state == AI_TARGET);
}

static void attack_aim(void)
{
    setup();
    ai_mind *m = minds;
    ai_view v = {.has_enemy = 1, .enemy_dist = 20000, .dos_clock = 200, .heading = 175,
                 .enemy_bearing = -175 - 1 / 65536.0f};
    m->state = AI_TARGET;
    m->dos_heading = 175 * 65536;
    m->random_context = &sim;
    m->random_roll = ms_roll;
    /* 0x2e8aa sees a difference one unit inside the ten degree gate.
     * The extra rand(3) check is required for a non-player target. */
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->wants_fire && sim.dos_random_index == 2);
    assert(m->turn == ai_nav_turn(9));
    /* DOS stores +270 even though the rendered heading is -90.
     * Exactly behind, this gives -180 in both 0x229e0 and 0x230d0. */
    m->dos_heading = 270 * 65536;
    v.heading = -90;
    v.enemy_bearing = 90;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->turn < 0 && m->twist_demand == -180);

    /* Manoeuvre 12 can authorize a shot while facing a waypoint. The
     * second gate (0x2bf20) uses the real target and signed leg heading. */
    setup();
    float height = 550;
    sim.centre_h = &height;
    actors[0].mech.heading = 60;
    units[0].weapon_count = 1;
    units[0].weapons[0] = (combat_weapon){.weapon = 22, .state = CW_READY, .ammo = -1};
    v = (ai_view){.has_enemy = 1, .enemy_x = 5000, .enemy_z = -20000,
                  .target_world_height = height, .enemy_dist = 20615};
    m->wants_fire = 1;
    m->dos_heading = -300 * 65536;
    dos_ai_fire_decision(&sim, 0, &v, -1);
    assert(units[0].ai_trigger);
    m->dos_heading = 60 * 65536;
    dos_ai_fire_decision(&sim, 0, &v, -1);
    assert(!units[0].ai_trigger);

    /* A charge (0x2d4a0) steers without aiming, turning on the jets or
     * consuming random numbers, even when it reaches the target. */
    setup();
    m->state = AI_ATTACK;
    m->man = 6;
    m->man_limit = 9100;
    m->random_context = &sim;
    m->random_roll = ms_roll;
    m->twist_demand = 15;
    m->pitch_demand = 12;
    v = (ai_view){.has_enemy = 1, .enemy_dist = 2001, .enemy_bearing = 120,
                  .dos_clock = 200, .grounded = 1, .can_jump = 1, .twist_limit = 90};
    for (; v.enemy_dist >= 2000; v.enemy_dist--) {
        ai_step(&sim.ai, m, &v, 0.05f, 9);
        assert(!m->wants_fire && !sim.dos_random_index && !m->jet);
        assert(m->turn > 0 && m->pitch_demand == 12 && m->twist_demand == 15);
        assert(m->self_destruct == (v.enemy_dist == 2000));
    }
}

static void missile_dodge(void)
{
    /* 0x2e450 with no collision on either side. The shooter's raw
     * unit index leaves +0xd4 unchanged, so all shots originate due
     * north here while the navigation bearing covers all quadrants. */
    const int bearing[] = {0, 90, 180, -90};
    const int slot[] = {4, 8, 12, 0};
    const int x[] = {5000, 0, -5000, 0}, z[] = {0, -5000, 0, 5000};
    for (int i = 0; i < 4; i++) {
        setup();
        ai_mind *m = minds;
        ai_view v = {.has_goal = 1, .goal_dist = 20000, .goal_bearing = bearing[i],
                     .dos_clock = 200, .twist_limit = 90};
        m->state = AI_FOLLOW;
        v.leader_ok = 1;
        v.dos_leader_bearing = bearing[i] * 65536;
        v.goal_bearing = 35;
        ai_step(&sim.ai, m, &v, 0.05f, 9);
        dos_warning_bearing(&sim, m, &v);
        assert(ai_dos_dodge_slot(m->dos_bearing) == slot[i]);
        for (int side = -1; side <= 1; side += 2) {
            float px, pz;
            ai_dos_dodge_point(0, 0, 0, slot[i], side, &px, &pz);
            assert(px == x[i] * side && pz == z[i]);
        }

        sim.ai_ok = 1;
        units[0].jets = 1;
        units[0].jet_fuel = 100;
        m->state = AI_ATTACK;
        m->man = 3;
        m->man_limit = 9100;
        m->weave = -1;
        m->random_context = &sim;
        m->random_roll = ms_roll;
        sim.dos_random[0] = 1;
        missile_warning(&sim, 0, 1, 0, 20000, 1);
        assert(m->forced_man == 11 && sim.dos_random_index == 2);
        /* 0x2c36b uses the overwritten slot as the weave multiplier
         * once, before the queued dodge ends this manoeuvre. */
        v.has_enemy = 1;
        v.enemy_dist = 20000;
        ai_step(&sim.ai, m, &v, 0.05f, 9);
        assert(m->turn == 450 * slot[i] && m->man == -1 && m->forced_man == 11);
    }
    assert(ai_dos_dodge_slot(90 * 65536 - 1) == 4);
    assert(ai_dos_dodge_slot(-1) == 0);

    /* A warning between 0x2cc8d and the first 0x2c265 changes the
     * counter released but still leaves the initial rand(2) slot pick. */
    setup();
    ai_mind *m = minds;
    ai_view v = {.has_enemy = 1, .enemy_dist = 20000, .self_z = 20000,
                 .flank_slots = sim.flank_slots, .can_jump = 1, .dos_clock = 200};
    m->state = AI_ATTACK;
    m->forced_man = 1;
    m->dos_next_fire = 300;
    m->random_context = &sim;
    m->random_roll = ms_roll;
    sim.dos_random[0] = 1;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    ai_dos_missile_react(m, &v, 1, 4, NULL, NULL);
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(sim.dos_random_index == 3 && m->man == -1 && m->forced_man == 11);
    assert(sim.flank_slots[2] == 255 && sim.flank_slots[6] == 0);
}

static void navigation_aim(void)
{
    /* 0x22500 dispatches by state even with a live unit as destination.
     * A direct approach uses the sweep, and never rolls for a shot. */
    for (int state = AI_FLEE; state <= AI_GODIRECT; state++) {
        setup();
        ai_mind *m = minds;
        ai_view v = {.has_enemy = 1, .enemy_is_player = 1, .enemy_bearing = 30,
                     .enemy_dist = 20000, .has_goal = 1, .goal_dist = 20000,
                     .twist_limit = 90, .dos_clock = 200};
        m->state = state;
        ai_set_class(m, 1, 55);
        m->target = 1;
        m->twist_demand = 15;
        m->pitch_demand = 12;
        m->random_context = &sim;
        m->random_roll = ms_roll;
        ai_step(&sim.ai, m, &v, 0.05f, 9);
        assert(!m->wants_fire && !sim.dos_random_index);
        assert(m->pitch_demand == 12);
        assert(m->twist_demand == (state == AI_FLEE ? 15 : 10));
    }
}

static void twist_stops(void)
{
    /* The next controller update can retain the last input, as when
     * Burning Chrome's second Kit Fox switches from TARGET to FOLLOW. */
    for (int sign = -1; sign <= 1; sign += 2) {
        setup();
        float height = 550, radius = 100, limit = 15;
        sim.actor_count = 1;
        sim.centre_h = &height;
        sim.radius = &radius;
        sim.twist_limit = &limit;
        actors[0].unit_class = 1;
        minds[0].twist_demand = sign * 117;
        actor_move(&sim, 0, 1.0f / 182, 1, 0, 0, 0);
        assert(minds[0].twist_demand == sign * 15);
    }
}

static void obstacle_inputs(void)
{
    setup();
    int side = 1;
    float scale = 1, turn = 0, throttle = 0, next = 0;
    sim.avoid_side = &side;
    sim.avoid_len = &scale;
    sim.avoid_turn = &turn;
    sim.avoid_thr = &throttle;
    sim.avoid_next = &next;
    actors[0].unit_class = 1;
    actors[0].mech.heading = 179.5f;
    minds[0].dos_heading = 179 * 65536 + 32768;
    minds[0].throttle = 1;
    /* 0x2dd79 keeps the side and probes again in half a second
     * when the goal is one 16.16 unit outside the one-degree gate. */
    assert(!avoid_obstacles(&sim, 0, minds, -179.5f + 1 / 65536.0f, 1));
    assert(side == 1 && next == 91);
    next = 0;
    assert(!avoid_obstacles(&sim, 0, minds, -179.5f, 1));
    assert(side == 0 && next == 182);

    /* 0x2dbea reads world velocity directly. Projecting into the leg
     * frame and back first can lengthen a fast unit's probe by 1 cm. */
    next = 0;
    float across;
    sim.across = &across;
    actors[0].mech.heading = 9231638 / 65536.0f;
    minds[0].dos_heading = 9231638;
    units[0].dos_vel[0] = -2227551;
    units[0].dos_vel[1] = 2573217;
    msim_dos_project_velocity(units, actors[0].mech.heading, &minds[0].speed, &across);
    assert(!avoid_obstacles(&sim, 0, minds, 0, 1));
    assert(scale == 410268 / 65536.0f);
    assert(dos_probe_length(scale) == 31300);
    assert(dos_probe_length(dos_probe_scale(0, 3500000, 1)) == -30536);
}

static void flank_boundary(void)
{
    /* One 16.16 unit below the 67.5 degree boundary still selects slot 3. */
    for (int i = -1; i <= 0; i++) {
        setup();
        ai_mind *m = minds;
        ai_view v = {.has_enemy = 1, .enemy_heading = -67.5f - i / 65536.0f,
                     .enemy_dist = 20000, .self_z = 20000, .dos_clock = 200};
        m->state = AI_ATTACK;
        m->man = 1;
        m->man_limit = 18200;
        ai_step(&sim.ai, m, &v, 0.05f, 9);
        assert(m->flank_slot == (i ? 3 : 2));
    }
}

static void sweep_resume(void)
{
    setup();
    ai_mind *m = minds;
    ai_view v = {.dos_clock = 200, .twist_limit = 90};
    m->state = AI_FOLLOW;
    ai_set_class(m, 1, 55);
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->twist_demand == -5);
    /* Return from a period without navigation updates. */
    v.dos_clock += 80;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->twist_demand == -10);
    m->sweep_dir = 1;
    ai_dos_attack_exit(m, NULL);
    v.dos_clock += 9;
    ai_step(&sim.ai, m, &v, 0.05f, 9);
    assert(m->twist_demand == -5);
    v.twist_limit = 0;
    v.dos_clock++;
    ai_step(&sim.ai, m, &v, 0.05f, 1);
    assert(m->twist_demand == 0);
}

static void landing_slope(void)
{
    /* A ramp ascending toward +X. The attempted feet finish 1 cm above
     * the surface, inside the forced landing window at 0x271d9. */
    cpoly_t face = {.n = 4, .dos_nrm = {-(1 << 28), 1 << 29, 0},
                    .v = {{0, 0, 0}, {0, 0, 2000}, {2000, 1000, 2000}, {2000, 1000, 0}}};
    qnode_t leaf = {.r = {0, 2000, 0, 1000, 0, 2000}, .np = 1};
    cobj_t tile = {.type = 5};
    int index = 0, stamp = 0;
    cell_t cell = {.idx = &index, .n = 1};
    terrain_t terrain = {.co = &tile, .nco = 1, .ccell = &cell, .stamp = &stamp, .qn = &leaf,
                         .cp = &face, .qidx = &index, .gw = 1, .gh = 1, .cs = 5000.0f};
    setup();
    sim.terrain = &terrain;
    sim.planet.gravity_g = 1.0f;
    sim.dos_slope_limit = 0x2000;
    float drive = 0;
    assert(msim_dos_drive_ground(&sim, 1000, 1000, 1051, 501, 0, 90, 36, &drive) == 500);
    assert(drive == 0);
    assert(msim_dos_drive_ground(&sim, 1000, 1000, 1051, 501, 1, 90, 36, &drive) == 500);
    assert(drive == -182.0f / 65536.0f);

    /* 198 ms yields 36 DOS ticks. Rescaling a 52 cm drop by float dt
     * leaves the feet slightly above zero and misses the slope update. */
    for (int i = 0; i < 4; i++) face.v[i][1] -= 500;
    leaf.r[2] -= 500;
    leaf.r[3] -= 500;
    float height = 550, radius = 100;
    sim.actor_count = 1;
    sim.centre_h = &height;
    sim.radius = &radius;
    actors[0].unit_class = 1;
    actors[0].mech.origin[0] = actors[0].mech.origin[2] = 1000;
    actors[0].mech.heading = 90;
    units[0].y = 52;
    units[0].vy = -0.9f;
    actor_move(&sim, 0, 198 / 1000.0f, 36, 0, 0, 0);
    assert(units[0].y == 0 && minds[0].spd_servo == -182.0f / 65536.0f);
    sim.centre_h = sim.radius = NULL;
    sim.terrain = NULL;
}

static void sphere_centre_rebound(void)
{
    setup();
    int index = 0, stamp = 0;
    cell_t cell = {.idx = &index, .n = 1};
    cobj_t object = {.type = 3, .sph = {500, 550, 500, 200}};
    terrain_t terrain = {.co = &object, .nco = 1, .ccell = &cell, .stamp = &stamp,
                         .gw = 1, .gh = 1, .cs = 2000};
    mech3d_part part = {0};
    mech3d world = {.part_count = 1, .parts = &part};
    sim.world = &world;
    sim.terrain = &terrain;
    /* 0x1c737 uses the start for an inside hit, then 0x1fea9
     * recovers the missing normal from the ten-centimetre clip. */
    assert(!msim_can_move(&sim, 500, 500, 485, 500, 0, 0, 550, 100, 0));
    assert(g_block_n[0] == -1 && g_block_n[1] == 0 && g_block_n[2] == 0);
    assert(terrain.dos_query_normal[0] == 0);
    assert(!msim_can_move(&sim, 501, 500, 485, 500, 0, 0, 550, 100, 0));
    assert(g_block_n[0] == 1 && terrain.dos_query_normal[0] == 1);
    sim.world = NULL;
    sim.terrain = NULL;
}

static void movement_contacts(void)
{
    setup();
    float height = 550, radius = 100;
    sim.actor_count = 1;
    sim.centre_h = &height;
    sim.radius = &radius;
    sim.player_centre_h = height;
    sim.player_radius = radius;
    sim.player[2] = 150;
    actors[0].unit_class = 1;
    /* The unit is projected away from the player. Damage is disabled. */
    actor_move(&sim, 0, 1.0f / 182, 1, 0, 0, 0);
    assert(units[0].blocked && actors[0].mech.origin[2] == -50);
    /* Landing on the other unit clears the previous contact. */
    actors[0].mech.origin[2] = 150;
    units[0].blocked = 1;
    units[0].y = 100;
    units[0].dos_vel[1] = 0;
    actor_move(&sim, 0, 1.0f / 182, 1, 0, 0, 0);
    assert(!units[0].blocked && units[0].y == 0);
    /* Moving straight up into free space clears a previous wall hit. */
    sim.player[2] = 10000;
    units[0].blocked = 1;
    units[0].vy = 3;
    actor_move(&sim, 0, 1.0f / 182, 1, 0, 0, 0);
    assert(!units[0].blocked && units[0].y == 3);
    /* The player's wall rebound counts even with damage disabled. */
    int index = 0, stamp = 0;
    cell_t cell = {.idx = &index, .n = 1};
    cobj_t wall = {.type = 0, .box = {800, 1000, 500, 600, 400, 600},
                   .sph = {900, 550, 500, 150}};
    terrain_t terrain = {.co = &wall, .nco = 1, .ccell = &cell, .stamp = &stamp,
                         .gw = 1, .gh = 1, .cs = 2000};
    mech3d_part part = {0};
    mech3d world = {.part_count = 1, .parts = &part};
    sim.world = &world;
    sim.terrain = &terrain;
    sim.actor_count = 0;
    float x = 800, z = 500, dy = 0, speed = 0, vy = 0;
    int32_t velocity[2] = {10 << 16, 0};
    msim_world_impact3(&sim, 500, 500, &x, &z, 0, &dy, height, radius, 90, &speed, NULL, &vy, velocity, 0);
    assert(sim.player_unit.blocked && x < 800);
    setup();
}

static void landing_pitch(void *user, int sound, const float feet[3])
{
    int32_t bearing;
    int delay;
    assert(sound == 0xe5 && feet[1] == 1);
    *(unsigned *)user = sim.dos_random_index;
    msim_dos_sound_at(&sim, 0, 0, 1000, 0, 1, &bearing, &delay);
}

static void landing_before_criticals(void)
{
    setup();
    const int previous_damage = combat_damage_live;
    combat_damage_live = 1;
    unsigned pitch_index = UINT_MAX;
    float height = 550, radius = 100;
    sim.actor_count = 1;
    sim.centre_h = &height;
    sim.radius = &radius;
    sim.on_sound = landing_pitch;
    sim.shot_user = &pitch_index;
    actors[0].unit_class = 1;
    units[0].dos_roll = ms_roll;
    units[0].dos_roll_context = &sim;
    units[0].y = 1;
    units[0].vy = -18;
    units[0].internal[7] = units[0].internal[6] = 100;
    units[0].slot_count[7] = 1;
    /* 0x40d58 consumes 1 for pitch. If damage goes first, 1 then 12
     * destroys the left leg instead of rolling 12 % 5 then 99. */
    sim.dos_random[0] = 1;
    sim.dos_random[1] = 12;
    sim.dos_random[2] = 99;
    actor_move(&sim, 0, 1.0f / 182, 1, 0, 0, 0);
    assert(pitch_index == 0 && !units[0].loc_gone[7]);
    assert(units[0].internal[7] < 100 && sim.dos_random_index == 5);
    combat_damage_live = previous_damage;
    setup();
}

int main(void)
{
    /* DOS 0x5183d wraps before arithmetic right shift, including NEG of INT_MIN. */
    assert(approx_len3_dos(536870911, 3, 0) == 536870911);
    assert(approx_len3_dos(536870911, 3, 1) == -536870912);
    assert(approx_len3_dos(0, -536870912, 0) == -536870912);
    assert(approx_len3_dos(INT32_MIN, 0, 0) == -536870912);
    objective_targets();
    landing_before_criticals();
    movement_contacts();
    sphere_centre_rebound();
    landing_slope();
    interrupted_coverage();
    heat_shutdown_claims();
    sighting();
    dispatch();
    orders();
    star_commands();
    transitions();
    saved_references();
    recon_rules();
    idle_reference();
    resume_rules();
    objective_captions();
    approach_first_tick();
    turning_jets();
    flank_boundary();
    attack_aim();
    missile_dodge();
    navigation_aim();
    twist_stops();
    obstacle_inputs();
    sweep_resume();
    unsupported_transition();
    puts("DOS AI checks passed");
    return 0;
}
