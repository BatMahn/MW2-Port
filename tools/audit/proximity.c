/* Deterministic guided missile impacts for proximity.py. */
#include "../../src/msim.c"
#include <assert.h>

static void check_effect_clock(void)
{
    static msim s;
    static fx_defs defs;
    static fx_world world;
    const float first[] = {755, 1228, 192824}, wreck[] = {658, 550, 194547};
    /* CHEDSCN1 at 26624. Slot 30 of the DOS pool expires by one tick
     * this frame. Only the later wreck explosion can reuse it. */
    defs.slots[3] = 1;
    int slot = fx_spawn_dos(&world, &defs, 3, first, 26369, 0);
    assert(slot >= 0 && world.e[slot].end == 26623);
    assert(fx_spawn_dos(&world, &defs, 3, wreck, 26624, 0) < 0);
    assert(fx_spawn_dos(&world, &defs, 3, wreck, 26624, 23) == slot);
    assert(world.e[slot].end == 26624 + 277);

    /* PROVSCN1 player impact. The pre-step blast uses 36 ticks even
     * though the preceding frame only took 34. It hits through 16698. */
    s.now = (16228 * 1000 + 181) / 182;
    s.dos_frame_ticks = 34;
    msim_begin_effects(&s, 36);
    assert(s.dos_effect_tick == 16264);
    effect(&s, 7, first, 0);
    assert(s.area_count == 1 && s.area[0].dos_ticks_left == 436);
    const int deltas[] = {36, 40, 36, 37, 33, 36, 36, 37, 35, 37, 36, 35};
    for (unsigned i = 0; i < sizeof deltas / sizeof *deltas; ++i)
        area_damage(&s, (float)deltas[i]);
    assert(s.area_count == 1 && s.area[0].dos_ticks_left == 2);
    area_damage(&s, 36);
    assert(s.area_count == 0);
}

/* PROVSCN1 at 16264. There is no group 2 object, so 0x25bfb asks
 * for group 3. The cockpit hips are a DUMMY above the old root. */
static void check_ammo_centre(void)
{
    static mech3d model;
    static anim_set anim;
    static anim_player player;
    model.skel_count = 3;
    model.skel_parent[0] = -1;
    model.skel_index[1] = 1;
    model.skel_index[2] = 12;
    model.skel_parent[2] = 1;
    model.dos_skel_group[1] = model.dos_skel_group[2] = 3;
    model.skel_offset[2][1] = 47;
    model.origin[0] = -14594;
    model.origin[2] = -12912;
    model.centre_h = 550;
    model.pose_anim = &anim;
    model.pose_dos = &player;
    model.bind_count = anim.track_count = 1;
    model.bind_node[0] = 1;
    anim.tracks[0].type = 1;
    player.dos_value[0] = 217;
    float p[3];
    assert(mech3d_dos_group_point(&model, 2, 1, p) == 0);
    assert(p[0] == -14594 && p[1] == 767 && p[2] == -12912);
}

/* RICOSCN1, selecting the second LRM, locking, then firing group 1.
 * The heat threshold is crossed while a lock is already established. */
static void check_lock_shutdown(void)
{
    static msim s;
    combat_unit *u = &s.player_unit;
    u->human = 1;
    u->heat = 82;
    combat_tick_heat(u, 0, 50);
    assert(u->shutdown_pending && !u->shutdown);
    int flags = 0x80c0;
    float left = 0;
    const int frames[] = {4692, 4736, 4778, 4821, 4866, 4908, 4954, 4997, 5039, 5081, 5123, 5167, 5210, 5251};
    for (unsigned i = 1; i < sizeof frames / sizeof *frames; ++i) {
        int now = frames[i], ticks = now - frames[i - 1];
        s.now = (now * 1000 + 181) / 182;
        missile_lock_timer(&s, u, &flags, &left, 1, (float)ticks);
        assert(flags == 0x8040 && left == 4692 - (now - 4692));
        combat_tick_heat(u, 0, ticks);
        assert(u->shutdown == (now == 5251));
    }
}

/* A controller consumes the just-animated pose before replacing torso angles.
 * One animation task reaches its normalization period on this frame. */
static void check_controller_pose(void)
{
    static mech3d m;
    static anim_set anim;
    static anim_player player;
    unsigned phase = 108;
    m.skel_count = m.bind_count = anim.track_count = 1;
    m.skel_parent[0] = m.pitch_node = -1;
    m.pose_dos = &player;
    player.dos_applied = 1;
    player.dos_rot_left[0] = 1;
    player.dos_step[0] = 101931;
    anim.tracks[0].type = 3;
    dos_matrix base = dos_matrix_torso(0, 0);
    memcpy(player.dos_rot[0], base.r, sizeof base.r);
    mech3d_dos_anim_step(&m, &anim, &player, &phase, NULL);
    assert(phase == 179 && player.dos_rot_left[0] == 108);
    mech3d_dos_pose_before_controller(&m, &anim, 0);
    assert(m.eye_ok);
    for (int i = 0; i < 9; ++i)
        assert(m.eye_rot[i] == (float)player.dos_rot[0][i] / 536870912.0f);

    /* JENNSCN1 at tick 7458, actor 1. The 0x276a9 servo output changes
     * by four angle units if the eye matrix is converted to float first. */
    m.eye_pos[0] = 36200;
    m.eye_pos[1] = 767;
    m.eye_pos[2] = -36119;
    m.dos_eye_yaw = dos_atan2(369307150, -381025042);
    const float joint[3] = {36042, 826, -35950};
    float pitch = dos_arms_pitch(&m, NULL, 156925 / 65536.0f, -78463 / 65536.0f, joint);
    assert((int)(pitch * 65536) == -89939);
}

static void check_teal_pool(prj_archive *archive, fx_defs *defs)
{
    /* DOSBox at the first TEAL update, reading 0x156ff0 and the
     * scaled radius at 0x5163b. Three runs share the same effect type. */
    static msim s;
    assert(fx_load(archive, "TEALSCN1", defs) == 0);
    assert(defs->dos_pool_count == 222 && defs->slots[3] == 24);
    s.dos_pool_count = defs->dos_pool_count;
    memcpy(s.dos_pool, defs->dos_pool, sizeof s.dos_pool);
    const float pos[3] = {-197612, 550, 6902};
    effect(&s, 13, pos, 0);
    for (int i = 0; i < 24; i++) effect(&s, 3, pos, 0);
    assert(s.area_count == 25);
    for (int i = 0; i < 8; i++) {
        assert(s.area[i].dos_slot == i && s.area[i].r == 4232);
        assert(s.area[8 + i].dos_slot == 38 + i && s.area[8 + i].r == 564);
        assert(s.area[17 + i].dos_slot == 214 + i && s.area[17 + i].r == 4232);
    }
    assert(s.area[16].dos_slot == 134 && s.area[16].r == 1906);
}

static void check_kit_fox_detach(prj_archive *archive)
{
    /* JILLSCN1 tick 22183: the Kit Fox has already lost both arms.
     * After the windshield, the left leg and hip leave before the right. */
    static msim s;
    static mech3d m;
    assert(mech3d_load(archive, "KITFOX", 0, &s.pl_mech) == 0);
    assert(mech3d_load(archive, "KITFOX", 1, &m) == 0);
    mech3d_use_skeleton(&m, &s.pl_mech);
    dos_blow_off_remaining(&s, -1, &m, 1u << 3, (1u << 1) | (1u << 5) | (1u << 6));
    const int groups[] = {8, 8, 8, 8, 3, 7, 7, 7, 7, 3, 3};
    assert(s.debris_count == (int)(sizeof groups / sizeof groups[0]));
    for (int i = 0; i < s.debris_count; i++)
        assert(s.debris[i].dos_limb->group == groups[i]);
    mech3d_free(&m);
    mech3d_free(&s.pl_mech);
}

static void check_bridge_debris(prj_archive *archive)
{
    static msim s;
    static mech3d world;
    world_actor *actors;
    int count;
    assert(world3d_mission(archive, "TAN_SCN1", 1, &world) > 0);
    assert(world3d_actors(archive, "TAN_SCN1", &actors, &count) == 0);
    assert(msim_init(&s, archive, "TAN_SCN1", actors, count) == 0);
    msim_set_world(&s, &world);
    /* DOSBox at tick 6185. The first bridge segment launches three
     * bodies at 0x362b8. The other segments launch ten at 0x3587f. */
    assert(s.bld_count > 4 && world.parts[s.bld[4].intact].obj_index == 26);
    msim_damage_building(&s, 4, 1000000.0f);
    int immediate = 0, total = 0;
    for (int i = 0; i < s.debris_count; i++) immediate += s.debris[i].kind == 3;
    assert(immediate == 3);
    launch_pending_wrecks(&s, 1);
    for (int i = 0; i < s.debris_count; i++) total += s.debris[i].kind == 3;
    assert(total == 13);
    msim_free(&s);
    world3d_free_actors(actors, count);
    mech3d_free(&world);
}

static void check_scene_periods(prj_archive *archive)
{
    static msim s;
    bwd_mission mission;
    assert(bwd_mission_load(archive, "PINKSCN1", &mission) == 0);
    s.arch = archive;
    s.dos_anim_phase = 100;
    dos_init_scene_order(&s, &mission, 0);
    /* Excluding actor skeletons, 0x1de2d allocates 154 scenery objects,
     * 365 shot objects and two blocks of nine PINKSCRI objects. */
    assert(s.dos_anim_phase == 64 + ((100 - 64 + 71 * (154 + 365 + 18)) & 127));
    free(s.dos_anim_order);
    free(s.dos_scene_seeds);
    bwd_mission_free(&mission);
}

int main(int argc, char **argv)
{
    static msim s;
    static world_actor actors[3];
    static combat_unit units[3];
    int armed[] = {1, 1, 1};
    msim_set_dos(1);
    check_effect_clock();
    check_ammo_centre();
    check_lock_shutdown();
    check_controller_pose();
    if (argc == 2) {
        /* DOSBox GREYSCN1 at 0x517c0. The type 7 blast at (-57082,977,-25459)
         * reaches the player at (-57458,550,-25006), radius 545 cm. */
        static fx_defs defs;
        prj_archive *archive = prj_open(argv[1], NULL, 0);
        assert(archive && fx_load(archive, "GREYSCN1", &defs) == 0);
        assert(defs.dos_radius[3] == 564 && defs.dos_radius[7] == 140 && defs.dos_radius[13] == 1906);
        assert((int)area_distance(376, 427, 453) < 545 + defs.dos_radius[7]);
        check_scene_periods(archive);
        check_bridge_debris(archive);
        check_kit_fox_detach(archive);
        check_teal_pool(archive, &defs);
        prj_close(archive);
    }
    dos_random_init(&s);
    s.dos_impact_owner = -2;
    s.actors = actors;
    s.actor_count = 3;
    s.units = units;
    s.armed = armed;
    s.pl_mech_ok = 1;
    for (int i = -1; i < 3; ++i) {
        combat_unit *u = i < 0 ? &s.player_unit : &units[i];
        if (i >= 0) {
            actors[i].mech.origin[0] = 1000;
            actors[i].alliance = i;
            actors[i].friendly = i == 0;
        }
        u->human = i < 0;
        u->dos_roll = ms_roll;
        u->dos_roll_context = &s;
        u->dos_hit_credit = dos_credit_hit;
        for (int j = 0; j < 8; ++j)
            u->armor[j] = u->rear[j] = u->internal[j] = 200;
    }
    s.dos_shot_slots = 4;
    s.player_centre_h = 550;
    s.player_radius = 450;
    int owner, target, ticks, state;
    while (scanf("%d%d%d%d", &owner, &target, &ticks, &state) == 4) {
        if (state == 3 || state == 4) {
            const float centre[3] = {0, 500, 0};
            units_in_radius(&s, centre, state == 3 ? 1410 : 140, ticks / 256.0f);
        } else {
            combat_unit *u = target < 0 ? &s.player_unit : &units[target];
            mech3d *model = target < 0 ? &s.pl_mech : &actors[target].mech;
            model->dos_root_type = state == 2 ? 0x70 : 0x100;
            if (state == 1) u->destroyed = 1;
            s.shot_count = 1;
            s.shots[0] = (msim_shot){.owner = owner, .homing = target, .prox = 1,
                .weapon = 0, .y = 500, .vz = 100, .dos_vel = {0, 0, 100 << 16}, .life = 50};
            projectile_step(&s, ticks, ticks);
            if (state == 2) assert(s.area_count && s.area[0].type == 12);
        }
        printf("%d %d %d", s.shot_count, s.dos_random_index, s.dos_impact_owner);
        for (int i = -1; i < 3; ++i) {
            const combat_unit *u = i < 0 ? &s.player_unit : &units[i];
            for (int j = 0; j < 8; ++j)
                printf(" %d %d", (int)(u->armor[j] * 65536), (int)(u->rear[j] * 65536));
        }
        for (int j = 0; j < 8; ++j) {
            const int offset = (j < 4 ? 0x15 : 0x2c) + 2 * (j % 4);
            printf(" %d", s.career[offset] + (s.career[offset + 1] << 8));
        }
        puts("");
    }
    return 0;
}
