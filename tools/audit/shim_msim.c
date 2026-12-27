/* shim_msim.c - the port's msim.c with its statics reachable, for tools/audit/simdiff.py */
#include "../../src/msim.c"
#include "dos_raster.h"
int32_t shim_dos_cos(int32_t angle) { return dos_cos(angle); }
void shim_set_dos(int on) { msim_set_dos(on); }
float shim_dos_jet_turn(float command, int firing) { return dos_jet_turn(command, firing); }

int shim_dos_face_front(const int64_t cross[3], const int32_t matrix[12],
                        const int32_t vertex[3], const int32_t eye[3])
{
    dos_matrix pose;
    memcpy(pose.r, matrix, sizeof pose.r);
    memcpy(pose.p, matrix + 9, sizeof pose.p);
    return dos_face_front(cross, &pose, vertex, eye);
}

int shim_dos_project_polygon(const int camera[][3], int count, int near_depth, int far_depth,
                             int w, int h, const int shift[2], unsigned flags, int pixels[][2], int *key)
{
    return dos_project_polygon(camera, count, near_depth, (float)far_depth, w, h, shift, flags, pixels, key);
}

void shim_dos_raster_wire(uint32_t *pixels, int w, int h, int points[][2], int count, uint32_t ink)
{
    dos_raster_wire(pixels, w, h, points, count, 0, ink);
}

int shim_dos_effect_outline(const int32_t vertices[][3], int count, const int32_t scale[3],
                              const int32_t matrix[12], const int32_t eye[3], int32_t placed[4][3])
{
    wtb_vertex points[4] = {0};
    wtb_poly poly = {.n = (uint16_t)count};
    for (int i = 0; i < count; i++) {
        points[i].x = vertices[i][0];
        points[i].y = vertices[i][1];
        points[i].z = vertices[i][2];
        poly.idx[i] = i;
    }
    const wtb_object object = {.verts = points, .vert_count = count, .polys = &poly, .poly_count = 1};
    dos_matrix pose;
    memcpy(pose.r, matrix, sizeof pose.r);
    memcpy(pose.p, matrix + 9, sizeof pose.p);
    fx_dos_outline outline;
    fx_dos_outline_load(&outline, &object, scale, 0);
    return outline.count ? fx_dos_outline_place(&outline.face[0], &pose, eye, placed) : 0;
}

void shim_dos_raster_spans(int vertices[][2], int n, int height, int spans[][2])
{
    int shade[WTB_MAX_POLY_VERTS] = {0};
    int top = 0, bottom = vertices[0][1];
    for (int i = 1; i < n; i++) {
        if (vertices[i][1] <= vertices[top][1]) top = i;
        if (vertices[i][1] > bottom) bottom = vertices[i][1];
    }
    if (vertices[top][1] == bottom || bottom < 0 || vertices[top][1] >= height) return;
    if (bottom >= height) bottom = height - 1;
    dos_gouraud_edge edges[2];
    dos_gouraud_start(edges, vertices, shade, n, top, 0);
    for (int row = vertices[top][1] < 0 ? 0 : vertices[top][1]; row <= bottom; row++) {
        const dos_gouraud_span span = dos_gouraud_row(edges, vertices, shade, n, top, bottom, row);
        spans[row][0] = span.x;
        spans[row][1] = span.x + span.width;
    }
}

int shim_objective_nav_reach(int x, int y, int z, int radius)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->player[0] = (float)x;
    s->player_unit.y = (float)y;
    s->player[2] = (float)z;
    s->navs[0].radius = (float)radius;
    const int reached = tgt_within(s, 0, 1, 0);
    free(s);
    return reached;
}

int shim_loaded_nav_radius(unsigned metres)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    const uint8_t payload[28] = {[24] = (uint8_t)metres, [25] = (uint8_t)(metres >> 8)};
    const bwd_chunk nav = {.tag = "NAVP", .data = payload, .size = sizeof payload};
    const int radius = load_nav_chunks(s, "NAV", &nav, 1, 0) ? (int)s->navs[0].radius : -1;
    free(s);
    return radius;
}

int shim_dos_sighting_target(const int32_t position[5][3], int range, int claimed, int defending, int shutdown, int *owner)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -3;
    world_actor actors[4] = {0};
    combat_unit units[4] = {0};
    ai_mind minds[4] = {0};
    int armed[] = {1, 1, 1, 1};
    s->actors = actors;
    s->actor_count = 4;
    s->units = units;
    s->minds = minds;
    s->armed = armed;
    s->logic.table_count = 2;
    s->logic.tables[1].nodes[0].kind = defending ? MTBL_K_PROTECT : MTBL_K_DESTROY1;
    s->player[0] = (float)position[0][0];
    s->player_unit.y = (float)position[0][1];
    s->player[2] = (float)position[0][2];
    for (int i = 0; i < 4; i++) {
        memcpy(actors[i].mech.origin, position[i + 1], sizeof position[i + 1]);
        units[i].y = (float)position[i + 1][1];
        minds[i].tgt = -2;
    }
    actors[0].alliance = actors[2].alliance = 1;
    actors[0].table = actors[2].table = 1;
    actors[3].alliance = 2;
    if (claimed >= 0) {
        minds[2].state = AI_ATTACK;
        minds[2].tgt = claimed - 1;
        minds[2].dos_scenario_order = 1;
        units[2].shutdown = shutdown;
    }
    float distance;
    const int target = c7_pick(s, 0, &distance);
    /* The player is visited first, even if another candidate is closer.
     * A scenario assignment prevents handoff to the observer (0x21bdd). */
    *owner = dos_attacker_handoff(s, 0, -1) ? 0 : 3;
    free(s);
    return distance < (float)range ? target + 1 : -1;
}

int shim_dos_recon_follows(const int32_t position[3][3], int player_star)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    world_actor actors[2] = {0};
    combat_unit units[2] = {0};
    int armed[] = {1, 1};
    s->actors = actors;
    s->actor_count = 2;
    s->units = units;
    s->armed = armed;
    s->player[0] = (float)position[0][0];
    s->player_unit.y = (float)position[0][1];
    s->player[2] = (float)position[0][2];
    for (int i = 0; i < 2; i++) {
        memcpy(actors[i].mech.origin, position[i + 1], sizeof position[i + 1]);
        units[i].y = (float)position[i + 1][1];
        actors[i].table = player_star ? 0 : 1;
        actors[i].friendly = player_star;
    }
    actors[1].leader = 1;
    ai_view view = {0};
    ai_leader_measure(s, &actors[0], group_leader(s, actors[0].table), player_star, &view);
    free(s);

    /* FRECON's idle transition rejoins the leader when its range exceeds 300 m. */
    ai_library library = {.progs[AIP_FRECON] = {
        .state_count = 2, .states = {AI_IDLE, AI_FOLLOW}, .rule_count = {1, 0},
        .rules = {{.cond = 2, .cond_ref = 0x2201, .range = 300, .next_state = AI_FOLLOW, .ref = 0x25}}
    }};
    ai_mind mind;
    ai_init(&mind, AIP_FRECON);
    ai_dos_int = msim_dos_int;
    ai_step(&library, &mind, &view, 0.1f, 18);
    return mind.state == AI_FOLLOW;
}

struct protection_targets { int total, lost; };

static int protection_target_count(void *user, int table, int node, uint32_t kind, const char *target, int *n_ok)
{
    const struct protection_targets *targets = user;
    (void)table; (void)node; (void)kind; (void)target;
    *n_ok = targets->lost;
    return targets->total;
}

int shim_dos_protection(int table, int total, int delay, const int *losses, int count, int *out)
{
    mtbl_logic *logic = calloc(1, sizeof *logic);
    if (!logic) return -1;
    logic->table_count = table + 1;
    for (int t = 0; t <= table; t++) {
        logic->tables[t].node_count = 1;
        logic->tables[t].nodes[0] = (mtbl_node){.kind = MTBL_K_TIMER, .objective = 'M', .require_all = 1, .delay = UINT32_MAX};
        logic->started[t][0] = logic->ended[t][0] = -1;
        logic->current[t] = -1;
    }
    logic->tables[table].node_count = 2;
    logic->tables[table].nodes[0].kind = MTBL_K_PROTECT;
    logic->tables[table].nodes[0].delay = (uint32_t)delay;
    logic->shown[table][0] = 1;
    logic->tables[table].nodes[1] = (mtbl_node){.kind = MTBL_K_TIMER, .require_all = 1,
        .item_count = 1, .items = {{.type = 'F', .table = table, .node = 0}}};
    logic->started[table][1] = -1;
    struct protection_targets targets = {.total = total};
    mtbl_world world = {.user = &targets, .targets = protection_target_count};
    for (int frame = 0; frame < count; frame++) {
        targets.lost = losses[frame];
        mtbl_logic_step(logic, (frame + 1) * 1000, &world, 1);
        out[frame * 5] = logic->state[table][0];
        out[frame * 5 + 1] = logic->started[table][0] / 1000;
        out[frame * 5 + 2] = logic->ended[table][0] < 0 ? -1 : logic->ended[table][0] / 1000;
        out[frame * 5 + 3] = logic->state[table][1];
        out[frame * 5 + 4] = logic->result[table];
    }
    free(logic);
    return 0;
}

int shim_dos_star_order(int target, int force_fail, int *out)
{
    mtbl_logic *logic = calloc(1, sizeof *logic);
    if (!logic) return -1;
    const int source = 1 - target;
    logic->table_count = 2;
    for (int t = 0; t < 2; t++) {
        logic->tables[t].node_count = t == source && force_fail ? 2 : 1;
        logic->current[t] = -1;
        for (int i = 0; i < logic->tables[t].node_count; i++) {
            logic->tables[t].nodes[i].require_all = 1;
            logic->started[t][i] = logic->ended[t][i] = -1;
        }
        logic->tables[t].nodes[0].objective = 'M';
    }
    mtbl_node *standing = &logic->tables[target].nodes[0];
    standing->kind = MTBL_K_ORDER;
    standing->delay = UINT32_MAX;
    mtbl_node *dependent = force_fail ? &logic->tables[source].nodes[1] : standing;
    dependent->item_count = 1;
    dependent->items[0] = (mtbl_item){.type = 'S', .table = source, .node = 0};
    if (force_fail) {
        dependent->kind = MTBL_K_FAIL;
        dependent->other_table = target;
    }
    for (int frame = 0; frame < 3; frame++) {
        mtbl_logic_step(logic, (frame + 1) * 1000, NULL, 1);
        out[frame * 3] = logic->state[target][0];
        out[frame * 3 + 1] = logic->result[target];
        out[frame * 3 + 2] = logic->current[target];
    }
    free(logic);
    return 0;
}

int shim_dos_forced_objective(int target, int target_state, int succeed, int *out)
{
    mtbl_logic *logic = calloc(1, sizeof *logic);
    if (!logic) return -1;
    const int source = 1 - target;
    logic->table_count = 2;
    for (int t = 0; t < 2; t++) {
        logic->tables[t].node_count = 1;
        logic->current[t] = logic->started[t][0] = logic->ended[t][0] = -1;
    }
    logic->state[target][0] = target_state;
    logic->tables[target].nodes[0].objective = 'M';
    logic->tables[source].nodes[0] = (mtbl_node){
        .kind = succeed ? MTBL_K_SUCCEED : MTBL_K_FAIL, .objective = 'M', .require_all = 1,
        .other_table = target
    };
    for (int frame = 0; frame < 3; frame++) {
        mtbl_logic_step(logic, (frame + 1) * 1000, NULL, 1);
        out[4 * frame] = logic->state[target][0];
        out[4 * frame + 1] = logic->state[source][0];
        out[4 * frame + 2] = logic->result[target];
        out[4 * frame + 3] = logic->result[source];
    }
    free(logic);
    return 0;
}

int shim_dos_star_orders_after_result(int main_kind, int main_state, int time_limit, int initial_result, int *out)
{
    mtbl_logic *logic = calloc(1, sizeof *logic);
    if (!logic) return -1;
    logic->table_count = 1;
    mtbl_table *star = &logic->tables[0];
    star->node_count = 3;
    star->time_limit = (uint32_t)time_limit;
    star->nodes[0] = (mtbl_node){.kind = (uint32_t)main_kind, .objective = 'M', .require_all = 1, .delay = UINT32_MAX};
    star->nodes[1] = (mtbl_node){.kind = MTBL_K_ORDER, .objective = 'O', .require_all = 1, .delay = UINT32_MAX};
    star->nodes[2] = (mtbl_node){.kind = MTBL_K_ORDER, .objective = 'M', .require_all = 1};
    logic->state[0][2] = MTBL_OK;
    logic->started[0][0] = logic->started[0][1] = -1;
    logic->ended[0][0] = logic->ended[0][1] = -1;
    logic->state[0][0] = main_state;
    logic->current[0] = 1;
    logic->result[0] = initial_result;
    struct protection_targets targets = {.total = 1};
    const mtbl_world world = {.user = &targets, .targets = protection_target_count};
    for (int frame = 0; frame < 3; frame++) {
        mtbl_logic_step(logic, (frame + 1) * 1000, &world, 1);
        out[2 * frame] = logic->result[0];
        out[2 * frame + 1] = logic->current[0];
    }
    free(logic);
    return 0;
}

int shim_dos_star_deadline(int limit, int delay, int destroyed_at, const int *ticks, int count, int *out)
{
    mtbl_logic *logic = calloc(1, sizeof *logic);
    if (!logic) return -1;
    logic->table_count = 1;
    logic->tables[0].node_count = 1;
    logic->tables[0].time_limit = (uint32_t)limit;
    logic->tables[0].nodes[0] = (mtbl_node){.kind = MTBL_K_DESTROY1, .objective = 'M',
        .require_all = 1, .delay = (uint32_t)delay};
    logic->current[0] = logic->started[0][0] = logic->ended[0][0] = -1;
    struct protection_targets targets = {.total = 1};
    mtbl_world world = {.user = &targets, .targets = protection_target_count};
    for (int i = 0; i < count; i++) {
        targets.lost = ticks[i] >= destroyed_at;
        mtbl_logic_step(logic, (ticks[i] * 1000 + 181) / 182, &world, 1);
        out[3 * i] = logic->state[0][0];
        out[3 * i + 1] = logic->result[0];
        out[3 * i + 2] = logic->result_time[0] / 1000;
    }
    free(logic);
    return 0;
}

int shim_projected_face(const float *vertices, int count, int a, int b, float x, float y)
{
    cpoly_t face = {.n = count};
    memcpy(face.v, vertices, (size_t)count * sizeof face.v[0]);
    return msim_dos_int ? dos_cpoly_in(&face, a, b, x, y) : cpoly_in(&face, a, b, x, y, 0);
}

void shim_dos_splash_lifetime(int type, const int *frames, int count, int *applied, int *active)
{
    msim *s = calloc(1, sizeof *s);
    combat_damage_live = 1;
    s->splash = 1;
    s->player_radius = 1;
    for (int i = 0; i < 8; i++) s->player_unit.armor[i] = 100;
    const float pos[3] = {0};
    s->dos_frame_ticks = frames[0];
    effect(s, type, pos, 0);
    for (int frame = 0; frame < count; frame++) {
        const float armour = s->player_unit.armor[1] + s->player_unit.armor[2];
        area_damage(s, (float)frames[frame]);
        applied[frame] = armour > s->player_unit.armor[1] + s->player_unit.armor[2];
        active[frame] = s->area_count;
    }
    free(s);
}

void shim_dos_blast_frame(int mode, int ticks, int remaining, int radius, int cap, const int origin[3],
                          const int point[3], int size, int scenery_hp, int debris_hp, int out[6])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return;
    wtb_vertex verts[2] = {{.x = -size}, {.x = size}};
    wtb_object mesh = {.vert_count = 2, .verts = verts};
    mech3d_part part = {.model = {.object_count = 1, .objects = &mesh}, .parent_obj = -1};
    mech3d world = {.part_count = 1, .parts = &part};
    struct msim_building building = {.hp = scenery_hp, .destroyed = -1};
    s->world = &world;
    s->bld = &building;
    s->bld_count = 1;
    s->dos_impact_owner = -2;
    s->nuke_left = (float)remaining;
    s->nuke_r = (float)radius;
    s->nuke_max = (float)cap;
    s->player_radius = (float)size;
    s->debris_count = 1;
    msim_debris *debris = &s->debris[0];
    debris->kind = 2;
    debris->dos_limb = &part;
    debris->dos_limb_slot = 0;
    debris->dos_hit_points = debris_hp;
    part.dos_sphere[3] = size;
    for (int axis = 0; axis < 3; axis++) {
        s->nuke_pos[axis] = (float)origin[axis];
        s->player[axis] = debris->p[axis] = (float)point[axis];
        part.pos[axis] = point[axis];
    }
    s->player_unit.y = (float)point[1];
    combat_damage_live = 1;
    for (int loc = 0; loc < MEK_LOC_COUNT; loc++) s->player_unit.armor[loc] = 100;
    if (mode) {
        s->splash = mode == 1;
        s->fx_radius[7] = (float)radius;
        const float pos[3] = {(float)origin[0], (float)origin[1], (float)origin[2]};
        effect(s, 7, pos, 0);
        area_damage(s, (float)ticks);
    } else nuke_step(s, (float)ticks);
    out[0] = (int)s->nuke_left;
    out[1] = (int)s->nuke_r;
    out[2] = (int)((100 - s->player_unit.armor[0]) * 65536);
    out[3] = (int)((100 - s->player_unit.armor[6]) * 65536);
    out[4] = building.hp;
    out[5] = s->debris_count ? debris->dos_hit_points : -1;
    free(s);
}

void shim_dos_scenery_collision(int speed, int enabled, int eligible, int hp, int attribution, int out[5])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return;
    mech3d_part part = {.parent_obj = -1};
    mech3d world = {.part_count = 1, .parts = &part};
    struct msim_building building = {.hp = hp ? hp : INT32_MAX, .destroyed = -1, .side = 2};
    int thing = eligible ? 0 : -1;
    terrain_t terrain = {.thing_of = &thing, .nparts = 1};
    s->bld = &building;
    s->bld_count = 1;
    s->world = &world;
    s->terrain = &terrain;
    s->collision_damage = enabled;
    s->dos_end = 1;
    s->dos_impact_owner = attribution;
    const int previous_impact = g_impact_part;
    g_impact_part = 0;
    msim_impact_damage(s, -1, speed / 65536.0f);
    g_impact_part = previous_impact;
    out[0] = building.hp == INT32_MAX ? 0 : building.hp;
    out[1] = s->buildings_destroyed;
    out[2] = s->career[0x0f];
    out[3] = s->career[0x26];
    out[4] = s->dos_impact_owner;
    free(s);
}

float shim_servo(float cur, float tgt, float T, float ticks) { return drive_servo(cur, tgt, T, ticks); }
int32_t shim_dos_drive_servo(int32_t value, int32_t target, int ticks, int tau) { return dos_drive_servo(value, target, ticks, tau); }
void shim_dos_drive_frame(int32_t current, int32_t target, int32_t speed, int32_t factor,
                          int ticks, int reverse, int slow, int32_t out[2])
{
    const double scale = 65536.0 / 182.0;
    float throttle = current / 1024.0f, drive = (float)(speed / scale), velocity = 0;
    msim_drive_step(&throttle, &drive, &velocity, target / 1024.0f, reverse ? -0.5f : 1.0f,
                    (float)(factor * 1024.0 / scale), 1, slow, 0, (float)ticks);
    out[0] = (int32_t)lroundf(throttle * 1024.0f);
    out[1] = (int32_t)lround(drive * scale);
}
float shim_oct_len(float x, float y, float z) { return oct_len(x, y, z); }

int shim_dos_scenery(const int32_t point[3], int radius, int near, int far,
                     const int32_t focal[2], const int32_t normal[2],
                     int scale, const int32_t distances[3], int previous)
{
    int64_t limit = (int64_t)far + radius;
    int64_t distance2 = 0;
    for (int axis = 0; axis < 3; axis++) distance2 += (int64_t)point[axis] * point[axis];
    if (distance2 > limit * limit || !dos_scenery_visible(point, radius, near, far, focal, normal))
        return previous;
    scenery_faces models[3] = {{0}};
    for (int i = 0; i < 3; i++) models[i].distance = distances[i];
    return dos_scenery_level(models, 3, point[2], scale);
}

unsigned shim_dos_startup(int distance, unsigned *index)
{
    msim s = {0};
    const float pos[3] = {0, 0, (float)distance};
    dos_random_init(&s);
    s.dos_random_index = *index;
    unsigned delay = startup_ticks(&s);
    unit_sound(&s, 0xf7, pos);
    *index = s.dos_random_index;
    return delay;
}

void shim_dos_random(const unsigned *limits, unsigned *out, int count)
{
    msim s = {0};
    dos_random_init(&s);
    for (int i = 0; i < count; i++)
        out[i] = limits[i] ? ms_roll(&s, limits[i]) : (unsigned)msim_dos_masc_failure_roll(&s);
}

int shim_dos_warning_roll(unsigned *index, int weapon, int level)
{
    msim s = {0};
    dos_random_init(&s);
    s.dos_random_index = *index;
    int react = dos_warning_roll(&s, weapon, level);
    *index = s.dos_random_index;
    return react;
}

int shim_dos_volley_handoff(const int *frames, int count, int *events)
{
    msim s = {0};
    combat_unit *unit = &s.player_unit;
    dos_random_init(&s);
    s.dos_random_index = 2;
    unit->weapon_count = 2;
    for (int i = 0; i < unit->weapon_count; i++) {
        unit->weapons[i].weapon = 2;
        unit->weapons[i].state = CW_READY;
        unit->weapons[i].ammo = 100;
    }
    int used = 0;
    for (int frame = 0; frame < count; frame++, frames += 4) {
        const int target = frames[1];
        unit->ai_trigger = frames[0];
        unit->ai_sel = frames[2];
        unit->lock_target = target;
        int started = combat_ai_trigger(unit);
        if (started >= 0 && dos_warning_roll(&s, started, 1)) events[used++] = 0x100 * frame + 0x80 + target;
        combat_tick(unit, (float)frames[3] / 182.0f, frames[3]);
        int homing;
        while (combat_next_projectile_h(unit, NULL, NULL, &homing) >= 0)
            events[used++] = 0x100 * frame + homing;
    }
    return used;
}

static void record_selection_sound(void *user, int sound, const float pos[3])
{
    *(int *)user = pos ? -sound : sound;
}

int shim_dos_selection_effects(unsigned *index, int weapon, int skill, int target, int *sound)
{
    msim s = {.shot_user = sound, .on_sound = record_selection_sound};
    dos_random_init(&s);
    s.dos_random_index = *index;
    *sound = 0;
    int locked = dos_weapon_selection_effects(&s, weapon, skill, target);
    *index = s.dos_random_index;
    return locked;
}

int shim_dos_lock_window(int weapon, int32_t x, int32_t y, int32_t z, int32_t yaw, int32_t pitch)
{
    return dos_lock_in_window(weapon, x, y, z, yaw, pitch);
}

void shim_dos_sound(const int32_t input[5], unsigned *index, int out[3])
{
    msim s = {0};
    dos_random_init(&s);
    s.dos_random_index = *index;
    int32_t bearing = INT32_MIN;
    out[0] = msim_dos_sound_at(&s, input[0], input[1], input[2], input[4], 1, &bearing, &out[2]);
    if (bearing != INT32_MIN) out[1] = dos_sound_pan(bearing, input[3]);
    *index = s.dos_random_index;
}

int shim_dos_sound_pitch(unsigned *index)
{
    msim s = {0};
    dos_random_init(&s);
    s.dos_random_index = *index;
    int rate = msim_dos_sound_pitch(&s);
    *index = s.dos_random_index;
    return rate;
}

int shim_dos_contact_state(int state, int idle_target)
{
    msim s = {.player_radius = 500};
    world_actor actor = {0};
    combat_unit target = {.offline = idle_target};
    s.actor_count = 1;
    s.actors = &actor;
    s.units = &target;
    s.player_unit.offline = state == 0 || state == 1;
    s.player_unit.shutdown = state == 3;
    s.player_unit.destroyed = state == 4 || state == 5;
    s.player_unit.intact_out = state == 5;
    float p[3] = {0, 550, 100}, normal[3], centre[3], velocity[3], radius;
    return msim_unit_contact(&s, -1, p, p, normal, centre, &radius, velocity) == 0;
}

void shim_dos_contact_order(int mover, const int32_t *bodies, const int32_t *position, int32_t *out)
{
    msim s = {.actor_count = 3};
    world_actor actors[3] = {0};
    combat_unit units[3] = {0};
    float heights[3] = {0}, radii[3];
    s.actors = actors;
    s.units = units;
    s.centre_h = heights;
    s.radius = radii;
    for (int i = 0; i < 3; i++) {
        const int32_t *body = bodies + i * 9;
        memcpy(actors[i].mech.origin, body, 3 * sizeof *body);
        units[i].y = body[1];
        units[i].destroyed = body[3] != 0;
        units[i].dos_wreck_shattered = body[3] == 1;
        units[i].intact_out = body[3] == 5;
        units[i].dos_contact_unit = body[4];
        radii[i] = body[5];
        for (int k = 0; k < 3; k++) units[i].dos_attempted[k] = body[6 + k] / 65536.0f;
    }
    s.player_unit.destroyed = 1;
    const float p[3] = {position[0], position[1], position[2]};
    float n[3], centre[3], v[3], radius;
    int hit = msim_unit_contact(&s, mover, p, p, n, centre, &radius, v);
    out[0] = hit >= 0 ? hit + 2 : 0;
    if (hit < 0) return;
    float end[3], bounced[3];
    dos_unit_bounce(centre, n, radius, units[mover].dos_attempted, v, end, bounced);
    for (int k = 0; k < 3; k++) {
        out[1 + k] = (int32_t)end[k];
        out[4 + k] = (int32_t)lrintf(bounced[k] * 65536.0f);
    }
}

void shim_dos_anim_frames(const int32_t *keys, int count, const int32_t *frames,
                          int frame_count, int rate, int kind, unsigned phase, int32_t *out)
{
    anim_set *anim = calloc(1, sizeof *anim);
    if (!anim) return;
    anim->key_count = count;
    anim->track_count = 1;
    anim->tracks[0].type = kind;
    for (int k = 0; k < count; k++) {
        uint32_t bytes = (uint32_t)keys[k * 3 + 2];
        anim->tracks[0].delta[k] = keys[k * 3];
        anim->key_flags[k] = (uint32_t)keys[k * 3 + 1];
        for (int j = 0; j < 4; j++) anim->key_bytes[k][j] = (uint8_t)(bytes >> (8 * j));
    }
    anim_player p;
    anim_player_init(&p, rate);
    mech3d_part part = {.node = 0};
    mech3d model = {.parts = &part, .part_count = 1, .skel_count = 1, .skel_parent = {-1},
                    .bind_count = 1, .twist_node = -1, .pitch_node = -1, .pose_dos = &p};
    int previous_mode = mech3d_dos_hips;
    mech3d_dos_hips = 1;
    mech3d_dos_anim_init(&model, anim, &p, &phase);
    for (int k = 0; k < frame_count; k++) {
        const int32_t *frame = frames + 4 * k;
        if (frame[3]) anim_player_hold(&p);
        int ev = anim_player_step(anim, &p, frame[0], frame[1], rate, (float)frame[2], 1);
        mech3d_dos_anim_step(&model, anim, &p, &phase, NULL);
        model.heading = (float)(k % 37 - 18) * 5.25f;
        model.origin[0] = -10000 + 82 * k;
        model.origin[1] = 400;
        model.origin[2] = 28000 - 49 * k;
        mech3d_pose(&model, anim, p.t);
        int32_t *row = out + 22 * k;
        row[0] = p.on;
        row[1] = p.key;
        row[2] = p.cur;
        row[3] = (int32_t)p.left;
        row[4] = p.dur;
        row[5] = p.dos_value[0];
        row[6] = p.dos_pending[0];
        row[7] = ev;
        memcpy(row + 8, part.dos_rot, sizeof part.dos_rot);
        memcpy(row + 17, part.pos, sizeof part.pos);
        row[20] = (int32_t)p.dos_rot_left[0];
        row[21] = (int32_t)phase;
    }
    mech3d_dos_hips = previous_mode;
    free(anim);
}

void shim_dos_motion_plane(int32_t velocity[2], int32_t drive, int32_t angle, int32_t thrust, int32_t top,
                           int freev, int jet_dir, int ticks, int32_t move[2])
{
    dos_motion_plane(velocity, drive, dos_sin(angle) >> 13, dos_cos(angle) >> 13,
                     thrust, top, freev, jet_dir, ticks, move);
}

void shim_dos_face_response(const int32_t *direction, const int32_t *normal, int32_t *velocity,
                            int travel, int32_t *rebound)
{
    dos_face_response(direction, normal, velocity, travel, rebound);
}

int32_t shim_dos_motion_lift(int32_t *velocity, int32_t gravity, int32_t thrust,
                            int32_t damping, int grounded, int mode, int ticks)
{
    return dos_motion_lift(velocity, gravity, thrust, damping, grounded, mode, ticks);
}

void shim_dos_unit_bounce(const int32_t *centre, const int32_t *normal, int32_t radius,
                          const int32_t *vel, const int32_t *other, int32_t *out)
{
    float c[3], n[3], v[3], ov[3], end[3], bounce[3];
    for (int k = 0; k < 3; k++) {
        c[k] = (float)centre[k];
        n[k] = normal[k] / 65536.0f;
        v[k] = vel[k] / 65536.0f;
        ov[k] = other[k] / 65536.0f;
    }
    dos_unit_bounce(c, n, (float)radius, v, ov, end, bounce);
    for (int k = 0; k < 3; k++) {
        out[k] = (int32_t)end[k];
        out[k + 3] = (int32_t)lrintf(bounce[k] * 65536.0f);
    }
}

int shim_dos_unit_retry(int self, int scenery, int stopped, int second, int radius, int target_radius,
                        int32_t heading, int32_t twist, const int32_t velocity[3], int32_t out[18])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return 0;
    world_actor actors[3] = {0};
    combat_unit units[3] = {{.destroyed = self < 0, .dos_wreck_shattered = self < 0}, {.tons = 50}, {.tons = 35}};
    float radii[3] = {radius, target_radius, target_radius};
    float heights[3] = {200, 200, 200};
    s->actors = actors;
    s->units = units;
    s->actor_count = 3;
    s->radius = radii;
    s->centre_h = heights;
    s->player_radius = radius;
    s->player_unit.destroyed = self >= 0;
    s->player_unit.dos_wreck_shattered = self >= 0;
    actors[1].mech.origin[2] = radius + target_radius - 40;
    actors[2].mech.origin[2] = -radius - target_radius - 20;
    units[1].dos_attempted[2] = 15000 / 65536.0f;
    units[2].dos_attempted[2] = 23000 / 65536.0f;
    units[2].destroyed = !second;
    units[2].dos_wreck_shattered = !second;

    cobj_t object = {.box = {-300, 300, 100, 300, -150, -100}, .sph = {0, 200, -125, 330}};
    if (scenery == 6)
        object = (cobj_t){.type = 6, .sph = {0, 200, -radius - 120, 100}};
    int index = 0, stamp = 0;
    cell_t cell = {.idx = &index, .n = 1};
    terrain_t terrain = {.co = &object, .nco = 1, .stamp = &stamp, .ccell = &cell,
                         .x0 = -1000, .z0 = -1000, .cs = 2000, .gw = 1, .gh = 1};
    mech3d_part part = {0};
    mech3d world = {.parts = &part, .part_count = 1};
    s->terrain = scenery >= 0 ? &terrain : NULL;
    s->world = &world;

    combat_unit *mover = self < 0 ? &s->player_unit : &units[self];
    mover->dos_wreck_shattered = 0;
    mover->tons = 50;
    for (int i = 0; i < 8; i++) mover->armor[i] = mover->armor_max[i] = 256;
    const float start[3] = {0, 200, stopped ? -40 : 0}, attempted[3] = {0, 200, 32};
    float centre[3], normal[3], combined_radius, vel[3], other[3], end[3], bounce[3];
    for (int i = 0; i < 3; i++) vel[i] = mover->dos_attempted[i] = velocity[i] / 65536.0f;
    int hit = msim_move_unit_contact(s, self, start, attempted, normal, centre, &combined_radius, other);
    if (hit != 1) { free(s); return 0; }
    int landed = msim_dos_unit_impact(s, self, start, 200, radius, hit, centre, normal,
                                      combined_radius, vel, other, end, bounce);
    out[0] = mover->dos_contact_unit;
    if (out[0] != 3 && out[0] != 4) { free(s); return 0; }
    for (int k = 0; k < 3; k++) {
        out[1 + k] = (int32_t)end[k];
        out[4 + k] = (int32_t)lrintf(bounce[k] * 65536.0f);
        out[7 + k] = (int32_t)lrintf(normal[k] * 65536.0f);
    }
    if (!landed) {
        const int previous_mode = combat_dos;
        const float speed = msim_dos_len(vel[0] - other[0], vel[1] - other[1], 0.0f);
        combat_dos = 1;
        combat_collision_unit(mover, speed, normal, heading / 65536.0f, twist / 65536.0f,
                              units[out[0] - 2].tons, &s->rng);
        combat_dos = previous_mode;
    }
    for (int i = 0; i < 8; i++) out[10 + i] = (int32_t)((256.0f - mover->armor[i]) * 65536.0f);
    free(s);
    return 1;
}

int shim_dos_scenery_unit_retry(int self, int sphere, int retry_sphere, int hit_unit, int damage, int radius, int target_radius,
                               int32_t heading, int32_t twist, const int32_t velocity[3],
                               const int32_t target_velocity[3], int32_t out[21])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return 0;
    world_actor actors[2] = {0};
    combat_unit units[2] = {
        {.destroyed = self < 0, .dos_wreck_shattered = self < 0},
        {.destroyed = !hit_unit, .dos_wreck_shattered = !hit_unit, .tons = 35}
    };
    float radii[] = {radius, target_radius}, heights[] = {200, 200};
    s->actors = actors;
    s->units = units;
    s->actor_count = 2;
    s->radius = radii;
    s->centre_h = heights;
    s->player_radius = radius;
    s->player_unit.destroyed = self >= 0;
    s->player_unit.dos_wreck_shattered = self >= 0;
    s->collision_damage = damage;
    actors[1].mech.origin[2] = sphere ? radius + target_radius + 18 : -radius - target_radius - 110;
    combat_unit *mover = self < 0 ? &s->player_unit : &units[self];
    mover->tons = 50;
    mover->no_collision_damage = !damage;
    for (int i = 0; i < 8; i++) mover->armor[i] = mover->armor_max[i] = 256;
    for (int axis = 0; axis < 3; axis++) {
        mover->dos_attempted[axis] = velocity[axis] / 65536.0f;
        units[1].dos_attempted[axis] = target_velocity[axis] / 65536.0f;
    }

    cobj_t object = {.box = {-300, 300, 100, 300, radius - 100, radius - 50},
                     .sph = {0, 200, radius - 75, 330}};
    if (sphere) {
        object.type = 6;
        object.sph[2] = -radius - 62;
        object.sph[3] = 100;
    }
    cobj_t objects[] = {object, {.part = 1, .type = 6, .sph = {0, 200, radius + 118, 100}}};
    int indices[] = {0, 1}, stamps[2] = {0}, things[] = {0, -1};
    cell_t cell = {.idx = indices, .n = 1 + retry_sphere};
    terrain_t terrain = {.co = objects, .nco = cell.n, .stamp = stamps, .ccell = &cell, .thing_of = things, .nparts = cell.n,
                         .x0 = -1000, .z0 = -1000, .cs = 2000, .gw = 1, .gh = 1};
    mech3d_part parts[2] = {{.parent_obj = -1}, {.parent_obj = -1}};
    mech3d world = {.parts = parts, .part_count = cell.n};
    struct msim_building building = {.hp = 100, .destroyed = -1, .side = 2};
    s->terrain = &terrain;
    s->world = &world;
    s->bld = &building;
    s->bld_count = 1;
    s->dos_end = 1;

    const float start[3] = {0, 200, 0}, attempted[3] = {0, 200, sphere ? -50 : 32};
    float normal[3], centre[3], other[3], combined;
    if (msim_move_unit_contact(s, self, start, attempted, normal, centre, &combined, other) != -2) {
        free(s);
        return 0;
    }
    float x = 0, z = attempted[2], dy = 0, vy = mover->dos_attempted[1], speed = 0;
    const float attempted_speed = msim_dos_len(mover->dos_attempted[0], vy, mover->dos_attempted[2]);
    int32_t dos_vel[] = {velocity[0], velocity[2]};
    const int response = world_impact3(s, s, 0, 0, &x, &z, 0, &dy, 200, radius, heading / 65536.0f,
                                       &speed, NULL, &vy, dos_vel, self, 0);
    msim_block_normal(normal);
    const int previous_mode = combat_dos;
    combat_dos = 1;
    if (!(response & 2)) msim_world_impact_damage(s, self, attempted_speed, normal, heading / 65536.0f, twist / 65536.0f);
    combat_dos = previous_mode;
    out[0] = mover->dos_contact_unit;
    out[1] = (int32_t)x;
    out[2] = 200 + (int32_t)dy;
    out[3] = (int32_t)z;
    out[4] = dos_vel[0];
    out[5] = (int32_t)lrintf(vy * 65536.0f);
    out[6] = dos_vel[1];
    for (int k = 0; k < 3; k++) out[7 + k] = (int32_t)lrintf(normal[k] * 65536.0f);
    for (int i = 0; i < 8; i++) out[10 + i] = (int32_t)((256.0f - mover->armor[i]) * 65536.0f);
    out[18] = building.hp;
    out[19] = self < 0 ? msim_impact_sound(s) : 0;
    out[20] = (int32_t)lrintf(mover->dos_attempted[2] * 65536.0f);
    free(s);
    return 1;
}

void shim_dos_skeleton(int32_t heading, const int32_t angles[4], const int32_t origin[3],
                       const int32_t offsets[9], const int32_t point[3], int translation,
                       int quarter, int live_sample, int32_t out[39])
{
    mech3d_part parts[3] = {{.node = 0}, {.node = 1}, {.node = 2}};
    mech3d model = {.parts = parts, .part_count = 3, .skel_count = 3, .twist_node = 1, .pitch_node = 2,
                    .skel_index = {2, 0, 1}, .skel_parent = {1, -1, 0},
                    .bind_count = 2, .bind_node = {0, 2}, .bind_track = {0, 1}};
    anim_set *anim = calloc(1, sizeof *anim);
    if (!anim) return;
    anim->key_count = 1;
    anim->track_count = 2;
    anim->tracks[0].type = 5;
    anim->tracks[0].pose[1] = angles[3] / 65536.0f;
    anim->tracks[1].type = 1;
    anim->tracks[1].pose[1] = (float)translation;
    memcpy(model.origin, origin, sizeof model.origin);
    memcpy(model.skel_offset[0], offsets + 6, sizeof model.skel_offset[0]);
    memcpy(model.skel_offset[1], offsets, sizeof model.skel_offset[1]);
    memcpy(model.skel_offset[2], offsets + 3, sizeof model.skel_offset[2]);
    anim_player sample = {.dos_value = {angles[3] * quarter / 4, translation * quarter / 4}};
    if (live_sample) model.pose_dos = &sample;
    model.heading = heading / 65536.0f;
    model.tilt = angles[0] / 65536.0f;
    model.twist = angles[1] / 65536.0f;
    model.pitch = angles[2] / 65536.0f;
    int previous_mode = mech3d_dos_hips;
    mech3d_dos_hips = 1;
    mech3d_pose(&model, anim, quarter * 0.25f);
    mech3d_dos_hips = previous_mode;
    for (int j = 0; j < 3; j++) {
        memcpy(out + 12 * j, parts[j].dos_rot, sizeof parts[j].dos_rot);
        memcpy(out + 12 * j + 9, parts[j].pos, sizeof parts[j].pos);
    }
    dos_matrix last;
    memcpy(last.r, parts[2].dos_rot, sizeof last.r);
    memcpy(last.p, parts[2].pos, sizeof last.p);
    dos_matrix_point(&last, point, out + 36);
    free(anim);
}

void shim_dos_hull_bounds(const int32_t *xyz, int count, int32_t sphere[4])
{
    wtb_vertex vertices[64];
    if (count < 0 || count > 64) return;
    for (int i = 0; i < count; i++)
        vertices[i] = (wtb_vertex){.x = xyz[i * 3], .y = xyz[i * 3 + 1], .z = xyz[i * 3 + 2]};
    wtb_object model = {.vert_count = count, .verts = vertices};
    mech3d_dos_model_sphere(&model, sphere);
}

int shim_dos_scenery_pose(int type, int moving, int count, const int32_t matrix[12], const int32_t xyz[12], int32_t out[32])
{
    if (count < 3 || count > 4) return 0;
    memset(out, 0, 32 * sizeof *out);
    wtb_vertex vertices[4];
    for (int i = 0; i < count; i++)
        vertices[i] = (wtb_vertex){.x = xyz[i * 3], .y = xyz[i * 3 + 1], .z = xyz[i * 3 + 2]};
    if (moving) {
        /* The depth-buffered renderer displaces details on path models. */
        vertices[0].depth_offset[0] = 3;
        vertices[0].x += 3;
        vertices[1].depth_offset[1] = 8;
        vertices[1].y += 8;
    }
    wtb_poly face = {.n = count, .idx = {0, 1, 2, 3}};
    wtb_object model = {.vert_count = count, .verts = vertices, .poly_count = 1, .polys = &face};
    mech3d_part part = {.coll = type, .moving = moving, .has_rot = 1, .has_dos_rot = 1,
                        .model = {.objects = &model, .object_count = 1}};
    memcpy(part.pos, matrix + 9, sizeof part.pos);
    if (!moving) { part.ground_draw_lift = 4; part.pos[1] += part.ground_draw_lift; }
    memcpy(part.dos_rot, matrix, sizeof part.dos_rot);
    for (int i = 0; i < 9; i++) part.rot[i] = matrix[i] / 536870912.0f;
    mech3d world = {.parts = &part, .part_count = 1};
    terrain_t *t = terrain_build(&world, NULL, 0);
    if (!t || !t->nco) { terrain_free(t); return 0; }
    struct msim_building building = {.hp = 100};
    msim s = {.terrain = t, .world = &world, .bld_count = 1, .bld = &building};
    if (moving) mov_refresh(&s);
    float box[6], sphere[4];
    if (!cobj_now(&s, t->co, box, sphere)) { terrain_free(t); return 0; }
    for (int i = 0; i < 4; i++) out[i] = (int32_t)lrintf(sphere[i]);
    for (int i = 0; i < 6; i++) out[4 + i] = (int32_t)lrintf(box[i]);
    if (type == 2 || type == 5 || type == 7) {
        cpoly_t posed;
        const cpoly_t *polygon = t->ncp ? t->cp : NULL;
        if (moving) {
            float normal[3];
            if (!eng_poly_normal(&part, &face, normal)) { terrain_free(t); return 0; }
            cpoly_fill(&posed, &part, &face, normal);
            polygon = &posed;
        }
        if (!polygon) { terrain_free(t); return 0; }
        for (int i = 0; i < count * 3; i++) out[10 + i] = (int32_t)lroundf(polygon->v[i / 3][i % 3]);
        memcpy(out + 22, polygon->dos_nrm, sizeof polygon->dos_nrm);
    }
    float target[4], point[3];
    int valid = msim_thing_sphere(&s, 0, target, target + 3) && msim_thing_point(&s, 0, point);
    if (valid) {
        for (int i = 0; i < 4; i++) out[25 + i] = (int32_t)lrintf(target[i]);
        for (int i = 0; i < 3; i++) out[29 + i] = (int32_t)lrintf(point[i]);
    }
    terrain_free(t);
    return valid;
}

void shim_dos_lods(const int32_t *actors_in, int count, const int32_t camera[3], int scale, int mode, int32_t *out)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return;
    world_actor actors[64] = {0};
    combat_unit units[64] = {0};
    int armed[64];
    unsigned char repr[64], states[65][3];
    struct msim_dos_hull ordered[65] = {0};
    const int has_player = mode != 0;
    const int actor_count = count - has_player;
    mech3d (*models)[3] = calloc((size_t)actor_count + 1, sizeof *models);
    if (!models) { free(s); return; }
    memset(states, 1, sizeof states);
    for (int i = 0; i < actor_count; i++) armed[i] = 1;
    s->actor_count = actor_count;
    s->actors = actors;
    s->units = units;
    s->col_repr = repr;
    s->armed = armed;
    s->pl_mech_ok = s->pl_pit_ok = has_player;
    s->player_cockpit = mode == 1;
    s->player_external = mode == 2;
    s->cam_ok = 1;
    s->cam_a0 = (float)scale / 65536.0f;
    for (int axis = 0; axis < 3; axis++) s->cam_eye[axis] = (float)camera[axis];
    for (int i = 0; i < count; i++) {
        const int32_t *p = &actors_in[i * 5];
        const int unit = i - has_player, r = p[4];
        const mech3d *previous;
        if (unit < 0) {
            s->player[0] = (float)p[0];
            s->player[2] = (float)p[2];
            s->player_unit.y = (float)p[1];
            s->player_unit.destroyed = p[3];
            previous = r == 4 ? &s->pl_pit : r ? &models[actor_count][r - 1] : &s->pl_mech;
        } else {
            memcpy(actors[unit].mech.origin, p, 3 * sizeof *p);
            units[unit].y = (float)p[1];
            units[unit].destroyed = p[3];
            previous = r ? &models[unit][r - 1] : &actors[unit].mech;
        }
        int32_t h = dos_level_distance(p[0] - camera[0], p[2] - camera[2]);
        out[i * 4] = h;
        out[i * 4 + 1] = dos_slant_distance(h, p[1] - camera[1]);
        ordered[count - 1 - i] = (struct msim_dos_hull){.repr = previous, .unit = unit, .sequence = i + 1};
    }
    collision_lods(s, s->cam_eye, s->cam_a0);
    s->col_lod = models;
    s->col_lod_ok = states;
    s->dos_hulls = ordered;
    s->clist_next = count;
    if (!has_player) ordered[count].unit = -1;
    dos_sync_hull_order(s);
    for (int i = 0; i < count; i++) {
        out[i * 4 + 2] = i < has_player ? (s->player_cockpit ? 4 : s->player_col_repr) : repr[i - has_player];
        out[i * 4 + 3] = ordered[i].unit + has_player;
    }
    free(models);
    free(s);
}

void shim_dos_probe_points(const int32_t origin[3], float heading, int step, int side,
                           int length, int lateral, int32_t out[6])
{
    const float centre[3] = {(float)origin[0], (float)origin[1], (float)origin[2]};
    float p[3], q[3];
    dos_probe_points(centre, heading, step, side, length, lateral, p, q);
    for (int i = 0; i < 3; i++) {
        out[i] = (int32_t)p[i];
        out[i + 3] = (int32_t)q[i];
    }
}

void shim_dos_contact_math(const int32_t start[3], const int32_t delta[3], const int32_t sphere[4],
                          const int32_t bounds[6], int32_t out[12])
{
    float o[3], d[3], sph[4], box[6];
    for (int i = 0; i < 3; i++) {
        o[i] = (float)start[i];
        d[i] = (float)delta[i];
    }
    for (int i = 0; i < 4; i++) sph[i] = (float)sphere[i];
    for (int i = 0; i < 6; i++) box[i] = (float)bounds[i];
    const dos_shot_segment ray = dos_shot_segment_make(o, d, 1);
    out[0] = ray.length;
    for (int i = 0; i < 3; i++) out[i + 1] = ray.dir[i];
    out[4] = dos_shot_sphere(&ray, sph, 1);
    memset(out + 9, 0, 3 * sizeof *out);
    out[5] = dos_shot_box(&ray, box, out + 9);
    float effect_at[3];
    dos_impact_effect(d, o, effect_at);
    for (int i = 0; i < 3; i++) out[i + 6] = (int32_t)effect_at[i];
}

int shim_dos_scenery_contact(const int32_t endpoint[3], int radius, const int32_t spheres[8],
                            const int32_t classes[2], int32_t out[6])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    cobj_t objects[2] = {
        {.part = 0, .type = 6}, {.part = 1, .type = 6},
    };
    mech3d_part parts[2] = {{.objtype = classes[0]}, {.objtype = classes[1]}};
    mech3d world = {.parts = parts, .part_count = 2};
    terrain_t terrain = {.co = objects, .nco = 2};
    s->world = &world;
    s->terrain = &terrain;
    for (int i = 0; i < 2; i++)
        for (int axis = 0; axis < 4; axis++) objects[i].sph[axis] = (float)spheres[i * 4 + axis];
    const float end[3] = {(float)endpoint[0], (float)endpoint[1], (float)endpoint[2]};
    float position[3], normal[3];
    int selected = -1;
    if (sphere_push(s, end, end, (float)radius, position, normal, &selected)) {
        for (int axis = 0; axis < 3; axis++) {
            out[axis] = (int32_t)position[axis];
            out[axis + 3] = (int32_t)lrintf(normal[axis] * 65536.0f);
        }
    }
    free(s);
    return selected;
}

int shim_dos_mixed_sphere_move(int wreck, int debris_first, int radius, int wall, int32_t speed,
                               const int32_t centres[2][4], int32_t out[8])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return 0;
    cobj_t objects[] = {
        {.part = 0, .type = 6},
        {.part = 1, .box = {-300, 300, 100, 300, 50 + radius, 100 + radius},
         .sph = {0, 200, 75 + radius, 330}},
    };
    mech3d_part parts[2] = {0}, limb = {.dos_sphere = {0, 0, 0, centres[1][3]}};
    mech3d world = {.parts = parts, .part_count = 2};
    int index[] = {0, 1}, stamps[2] = {0}, sequence[] = {debris_first ? 1 : 2, 0};
    cell_t cell = {.idx = index, .n = wall ? 2 : 1};
    terrain_t terrain = {.co = objects, .nco = cell.n, .ccell = &cell, .stamp = stamps,
                         .x0 = -1000, .z0 = -1000, .cs = 2000, .gw = 1, .gh = 1};
    s->world = &world;
    s->terrain = &terrain;
    s->clist_seq = sequence;
    s->clist_seq_n = 2;
    s->player_unit.destroyed = wreck;
    s->player_radius = (float)radius;
    s->debris_count = 1;
    s->debris[0] = (msim_debris){.kind = 2, .dos_limb = &limb, .dos_limb_collidable = 1,
                                 .dos_limb_sequence = debris_first ? 2 : 1};
    for (int axis = 0; axis < 4; axis++) objects[0].sph[axis] = (float)centres[0][axis];
    for (int axis = 0; axis < 3; axis++) s->debris[0].p[axis] = (float)centres[1][axis];
    const float start[3] = {0, 200, 0}, end[3] = {0, 200, 60};
    const int32_t velocity[3] = {0, 0, speed};
    const int debris_contact = msim_dos_kick_debris(s, -1, start, end, velocity);
    msim_can_move(s, start[0], start[2], end[0], end[2], 0, 0, 200, (float)radius, debris_contact);
    out[0] = g_hit_kind;
    out[1] = s->debris[0].moving;
    for (int axis = 0; axis < 3; axis++) {
        out[2 + axis] = g_hit_kind == 2 ? (int32_t)g_push[axis] : 0;
        out[5 + axis] = g_hit_kind ? (int32_t)lrintf(g_block_n[axis] * 65536.0f) : 0;
    }
    free(s);
    return 1;
}

int shim_dos_terrain_child(const int32_t limits[4], int quadrant, int32_t result[4])
{
    terrain_t terrain = {0};
    cobj_t object = {0};
    int root = qt_new(&terrain);
    if (root < 0) return 0;
    terrain.qn[root].r[0] = (float)limits[0];
    terrain.qn[root].r[1] = (float)limits[1];
    terrain.qn[root].r[4] = (float)limits[2];
    terrain.qn[root].r[5] = (float)limits[3];
    int child = qt_child(&terrain, &object, root, quadrant);
    if (child >= 0) {
        result[0] = (int32_t)terrain.qn[child].r[0];
        result[1] = (int32_t)terrain.qn[child].r[1];
        result[2] = (int32_t)terrain.qn[child].r[4];
        result[3] = (int32_t)terrain.qn[child].r[5];
    }
    free(terrain.qn);
    return child >= 0;
}

void shim_player_scenery_shots(int out[6])
{
    wtb_vertex vertices[4] = {
        {.x = -1000, .y = -1000}, {.x = 1000, .y = -1000},
        {.x = 1000, .y = 1000}, {.x = -1000, .y = 1000}
    };
    wtb_poly polygon = {.n = 4, .idx = {0, 1, 2, 3}};
    wtb_object models[2] = {
        {.name = "WALL_1", .flags = 0x1000, .verts = vertices, .vert_count = 4, .polys = &polygon, .poly_count = 1},
        {.name = "WALL_8500", .flags = 0x1000, .verts = vertices, .vert_count = 4, .polys = &polygon, .poly_count = 1}
    };
    mech3d_part wall = {.pos = {0, 0, 4000}, .coll = 7, .model = {models, 2, 0}};
    mech3d world = {.parts = &wall, .part_count = 1};
    msim *s = calloc(1, sizeof *s);
    if (!s) return;
    msim_dos_int = 1;
    s->world = &world;
    s->terrain = terrain_build(&world, NULL, 0);
    const float origin[3] = {0, 0, 2000}, delta[3] = {0, 0, 4000}, direction[3] = {0, 0, 1};
    msim_camera view = {.eye = {0, 0, 2000}, .yaw = 180, .lod_scale = 1,
                        .near_clip = 160, .far_clip = 40000, .focal_x = 65536, .focal_y = 87380};
    for (int i = 0; i < 3; i++) {
        msim_camera_lods(s, &view);
        int unit = -2, group = 0, part = -1;
        float contact[3], distance;
        out[i * 2] = dos_shot_contact(s, -1, origin, delta, &unit, &group, &part, NULL, contact) && part == 0
                     ? (int)contact[2] : -1;
        out[i * 2 + 1] = dos_aim_contact(s, -1, origin, direction, &unit, &part, &distance) && part == 0
                         ? (int)distance : -1;
        view.yaw = i == 0 ? 0 : 180;
    }
    terrain_free(s->terrain);
    free(s);
}

void *shim_projectile_pool_new(const uint8_t *kinds, int count)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    memcpy(s->dos_shot_kinds, kinds, (size_t)count);
    s->dos_shot_slots = count;
    return s;
}

int shim_projectile_pool_insert(void *pool, int kind)
{
    msim_shot *sh = alloc_shot(pool, kind);
    return sh ? sh->dos_slot : -1;
}

void shim_projectile_pool_release(void *pool, int slot)
{
    msim *s = pool;
    for (int i = 0; i < s->shot_count; i++)
        if (s->shots[i].dos_slot == slot) {
            remove_shot(s, i);
            return;
        }
}

int shim_projectile_pool_at(void *pool, int index)
{
    const msim *s = pool;
    return index < s->shot_count ? s->shots[index].dos_slot : -1;
}

void shim_projectile_pool_free(void *pool) { free(pool); }

int shim_dos_projectile_obstruction(int first, int second, int newest)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -2;
    int idx[2] = {0, 1}, stamp[2] = {0};
    cell_t cell = {.idx = idx, .n = 2};
    cobj_t objects[2] = {0};
    const int z[2] = {first, second};
    terrain_t terrain = {.co = objects, .nco = 2, .ccell = &cell, .stamp = stamp,
                         .gw = 1, .gh = 1, .cs = 10000.0f, .x0 = -1000.0f, .z0 = -1000.0f};
    s->terrain = &terrain;
    for (int i = 0; i < 2; i++) {
        int id = i ? 1 - newest : newest;
        objects[i] = (cobj_t){.part = id, .type = 0, .box = {-100, 100, 100, 300, (float)z[id], (float)z[id] + 200},
                              .sph = {0, 200, (float)z[id] + 100, 174}};
    }
    const float from[3] = {0, 200, 0}, dv[3] = {0, 0, 2400};
    float contact[3];
    int part = -1, unit = -2, group = 0;
    dos_shot_contact(s, -1, from, dv, &unit, &group, &part, NULL, contact);
    free(s);
    return part;
}

void shim_dos_mixed_contact(int terrain_z, int unit_z, int world_first, int skip_unit, int32_t out[7])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return;
    int idx = 0, stamp = 0, world_sequence = world_first ? 2 : 1;
    const float z = (float)terrain_z;
    cell_t cell = {.idx = &idx, .n = 1};
    cobj_t object = {.type = 0, .box = {-100, 100, 100, 300, z, z + 200},
                     .sph = {0, 200, z + 100, 174}};
    terrain_t terrain = {.co = &object, .nco = 1, .ccell = &cell, .stamp = &stamp,
                         .gw = 1, .gh = 1, .cs = 10000.0f, .x0 = -1000.0f, .z0 = -1000.0f};
    wtb_vertex vertices[2] = {{.x = -100}, {.x = 100}};
    wtb_object model = {.vert_count = 2, .verts = vertices};
    mech3d_part pieces[2] = {
        {.objl = 1, .group = 4, .pos = {0, 200, unit_z}, .model = {.object_count = 1, .objects = &model}},
        {.objl = 1, .group = 6, .pos = {0, 200, unit_z}, .model = {.object_count = 1, .objects = &model}},
    };
    for (int i = 0; i < 2; i++) mech3d_dos_model_sphere(&model, pieces[i].dos_sphere);
    mech3d hull = {.part_count = 2, .parts = pieces};
    struct msim_dos_hull entry = {.repr = &hull, .unit = -1, .sequence = 3 - world_sequence};
    s->dos_hulls = &entry;
    s->terrain = &terrain;
    s->clist_seq = &world_sequence;
    s->clist_seq_n = 1;
    const float from[3] = {0, 200, 0}, dv[3] = {0, 0, 2400};
    float contact[3] = {0};
    int unit = -2, group = 0, part = -1;
    int hit = dos_shot_contact(s, skip_unit ? -1 : 3, from, dv, &unit, &group, &part, NULL, contact);
    out[0] = hit && part >= 0 ? 1 : hit ? 2 : 0;
    out[1] = unit == -1 ? group : 0;
    out[2] = (int32_t)contact[1];
    out[3] = (int32_t)contact[2];
    for (int axis = 0; axis < 3; axis++) out[4 + axis] = (int32_t)lrintf(terrain.dos_query_normal[axis] * 65536.0f);
    free(s);
}

int shim_dos_projectile_terrain(int barrier)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    int idx = 0, stamp = 0;
    cell_t cell = {.idx = &idx, .n = 1};
    cobj_t object = {.type = 5, .box = {-300, 300, 0, 800, 300, 600},
                     .sph = {0, 400, 450, 530}, .root = 0};
    qnode_t node = {.r = {-300, 300, 0, 800, 300, 600}, .np = 1};
    cpoly_t face = {.n = 4, .nrm = {0, 0, -1}, .dos_nrm = {0, 0, -(1 << 29)},
                    .v = {{-300, 0, 300}, {-300, 800, 300}, {300, 800, 300}, {300, 0, 300}}};
    terrain_t terrain = {.co = &object, .nco = 1, .ccell = &cell, .stamp = &stamp,
                         .qn = &node, .cp = &face, .qidx = &idx,
                         .gw = 1, .gh = 1, .cs = 2000.0f, .x0 = -400.0f, .z0 = -400.0f};
    mech3d_part part = {0};
    mech3d world = {.parts = &part, .part_count = 1};
    s->world = &world;
    s->terrain = barrier ? &terrain : NULL;
    s->player_unit.destroyed = 1;
    s->shots[0] = (msim_shot){.y = 400, .vz = 200, .dos_vel = {0, 0, 200 * 65536},
                               .life = 90, .owner = -1, .weapon = 22, .homing = -2};
    s->shot_count = 1;
    projectile_step(s, 6.0f, 6);
    int alive = s->shot_count;
    free(s);
    return alive;
}

void shim_dos_terrain_siblings(int reverse, int32_t out[7])
{
    cpoly_t faces[2] = {
        {.n = 4, .dos_nrm = {0, 0, -536870912}, .mn = {-100, -100, 200}, .mx = {150, 100, 200},
         .v = {{-100, -100, 200}, {-100, 100, 200}, {150, 100, 200}, {150, -100, 200}}},
        {.n = 4, .dos_nrm = {240095971, 0, -480191942}, .mn = {-100, -100, 350}, .mx = {150, 100, 475},
         .v = {{-100, -100, 350}, {-100, 100, 350}, {150, 100, 475}, {150, -100, 475}}},
    };
    qnode_t nodes[3] = {
        {.r = {-100, 150, -100, 100, 200, 475}, .ch = {1 + reverse, 2 - reverse, -1, -1}},
        {.r = {-100, 150, -100, 100, 200, 200}, .np = 1},
        {.r = {-100, 150, -100, 100, 350, 475}, .p0 = 1, .np = 1},
    };
    int indices[2] = {0, 1};
    terrain_t terrain = {.cp = faces, .qn = nodes, .qidx = indices};
    const float start[3] = {0, 0, 0}, delta[3] = {120, 0, 600};
    const dos_shot_segment segment = dos_shot_segment_make(start, delta, 0);
    float point[3] = {0};
    out[0] = dos_shot_tree(&terrain, 0, &segment, point, out + 4);
    for (int axis = 0; axis < 3; axis++) out[1 + axis] = (int32_t)point[axis];
}

void shim_dos_sphere_ray(const int32_t start[3], const int32_t end[3], const int32_t shapes[2],
                         const int32_t spheres[8], int32_t out[8])
{
    float origin[3], dest[3], delta[3];
    for (int axis = 0; axis < 3; axis++) {
        origin[axis] = (float)start[axis];
        dest[axis] = (float)end[axis];
        delta[axis] = dest[axis] - origin[axis];
    }
    const dos_shot_segment segment = dos_shot_segment_make(origin, delta, 0);
    cobj_t objects[2] = {{.part = 0, .type = shapes[0]}, {.part = 1, .type = shapes[1]}};
    for (int j = 0; j < 2; j++)
        for (int axis = 0; axis < 4; axis++) objects[j].sph[axis] = (float)spheres[j * 4 + axis];
    int refs[] = {0, 1}, stamps[2] = {0};
    cell_t cell = {.idx = refs, .n = 2};
    terrain_t terrain = {.co = objects, .nco = 2, .ccell = &cell, .stamp = stamps, .nparts = 2,
                         .gw = 1, .gh = 1, .x0 = -4096, .z0 = -4096, .cs = 8192,
                         .dos_query_normal = {1 / 65536.0f, 2 / 65536.0f, 3 / 65536.0f}};
    msim s = {.terrain = &terrain};
    int index;
    int32_t dir[3];
    float distance, normal[3];
    const int hit = clist_seg(&s, origin, dest, CLIST_MOVE, &segment, dir, &distance, normal, &index);
    out[0] = hit ? index + 1 : 0;
    out[1] = hit ? (int32_t)distance : segment.length;
    for (int axis = 0; axis < 3; axis++) {
        out[2 + axis] = (int32_t)lrintf(terrain.dos_query_normal[axis] * 65536.0f);
        out[5 + axis] = hit ? dir[axis] : segment.dir[axis];
    }
}

void shim_dos_camera_ground(const int32_t heights[3], int x, int z, int terrain_first, int32_t out[8])
{
    const float ground = (float)heights[2];
    cpoly_t face = {.n = 4, .nrm = {-0.5f, 1.0f, 0.0f}, .dos_nrm = {-(1 << 28) - 1, 1 << 29, 0},
                    .v = {{-1000, ground - 500, -1000}, {-1000, ground - 500, 1000},
                          {1000, ground + 500, 1000}, {1000, ground + 500, -1000}}};
    qnode_t leaf = {.r = {-1000, 1000, ground - 500, ground + 500, -1000, 1000}, .np = 1};
    cobj_t roof = {.type = 0, .box = {-700, 700, -20000, (float)heights[0], -700, 700}};
    cobj_t deck = {.type = 0, .box = {-400, 900, -20000, (float)heights[1], -900, 400}};
    cobj_t tile = {.type = 5};
    cobj_t objects[] = {terrain_first ? tile : roof, deck, terrain_first ? roof : tile};
    int refs[] = {0, 1, 2}, stamp[3] = {0}, face_index = 0;
    for (int i = 0; i < 3; i++) objects[i].part = i;
    cell_t cell = {.idx = refs, .n = 3};
    terrain_t terrain = {.co = objects, .nco = 3, .ccell = &cell, .stamp = stamp, .qn = &leaf,
                         .cp = &face, .qidx = &face_index, .gw = 1, .gh = 1,
                         .x0 = -3000.0f, .z0 = -3000.0f, .cs = 6000.0f,
                         .dos_query_normal = {3000 / 65536.0f, -7000 / 65536.0f, 5300 / 65536.0f}};
    msim s = {.terrain = &terrain};
    float previous[3];
    memcpy(previous, terrain.dos_query_normal, sizeof previous);
    out[0] = msim_dos_camera_min_y(&s, (float)x, (float)z);
    for (int axis = 0; axis < 3; axis++)
        out[axis + 1] = (int32_t)lrintf(terrain.dos_query_normal[axis] * 65536.0f);
    /* Ground lookup after a clear movement by a falling state-4 hull. */
    memcpy(terrain.dos_query_normal, previous, sizeof previous);
    s.player_unit.y = 29500;
    s.player_unit.destroyed = 1;
    s.player_centre_h = 500;
    s.player_radius = 350;
    int32_t origin[3] = {x, 29500, z};
    msim_wreck_step(&s, -1, origin, 0, 0, 1.0f / 182.0f, 1);
    out[4] = (int32_t)s.player_unit.ground;
    for (int axis = 0; axis < 3; axis++)
        out[axis + 5] = (int32_t)lrintf(terrain.dos_query_normal[axis] * 65536.0f);
}

void shim_dos_convergence_point(const int32_t origin[3], const int32_t direction[3], int32_t range, int32_t out[3])
{
    float eye[3], dir[3], point[3];
    for (int axis = 0; axis < 3; axis++) {
        eye[axis] = (float)origin[axis];
        dir[axis] = (float)direction[axis] / 65536.0f;
    }
    dos_convergence_point(eye, dir, range, point);
    for (int axis = 0; axis < 3; axis++) out[axis] = (int32_t)point[axis];
}

unsigned shim_dos_projectile_launch(int weapon, unsigned roll, int32_t gravity, int32_t radius, const int32_t from[3],
                                    const int32_t to[3], int32_t out[7])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->dos_random[0] = (uint16_t)roll;
    s->dos_shot_slots = 1;
    s->dos_shot_kinds[0] = (uint8_t)combat_weapon_kind(weapon);
    s->dos_shot_radius[0] = radius;
    s->planet.gravity_g = (float)gravity / 65536.0f;
    const float muzzle[3] = {(float)from[0], (float)from[1], (float)from[2]};
    const float aim[3] = {(float)to[0], (float)to[1], (float)to[2]};
    spawn_shot_h(s, weapon, 0, muzzle, aim, 0.0f, -2);
    const msim_shot *sh = &s->shots[0];
    out[0] = (int32_t)sh->x; out[1] = (int32_t)sh->y; out[2] = (int32_t)sh->z;
    memcpy(out + 3, sh->dos_vel, sizeof sh->dos_vel);
    out[6] = (int32_t)lrintf(sh->ay * 65536.0f);
    unsigned draws = s->dos_random_index;
    free(s);
    return draws;
}

int shim_dos_projectile_guide(const int32_t vel[3], int32_t delta[3], int32_t acc[3])
{
    msim_shot sh = {.dos_vel = {vel[0], vel[1], vel[2]}};
    dos_projectile_guide(&sh, delta);
    acc[0] = (int32_t)lrintf(sh.ax * 65536.0f);
    acc[1] = (int32_t)lrintf(sh.ay * 65536.0f);
    acc[2] = (int32_t)lrintf(sh.az * 65536.0f);
    return sh.prox;
}

int shim_dos_projectile_frame(int ticks, int life, const int32_t pos[3],
                              const int32_t vel[3], const int32_t acc[3], int32_t out[6])
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->player_unit.destroyed = 1;
    s->shot_count = 1;
    s->shots[0] = (msim_shot){
        .x = (float)pos[0], .y = (float)pos[1], .z = (float)pos[2],
        .vx = (float)vel[0] / 65536.0f, .vy = (float)vel[1] / 65536.0f, .vz = (float)vel[2] / 65536.0f,
        .dos_vel = {vel[0], vel[1], vel[2]},
        .ax = (float)acc[0] / 65536.0f, .ay = (float)acc[1] / 65536.0f, .az = (float)acc[2] / 65536.0f,
        .life = (float)life, .homing = -2
    };
    projectile_step(s, ticks + 0.25f, ticks);
    const msim_shot *sh = &s->shots[0];
    out[0] = (int32_t)sh->x; out[1] = (int32_t)sh->y; out[2] = (int32_t)sh->z;
    memcpy(out + 3, sh->dos_vel, sizeof sh->dos_vel);
    int alive = s->shot_count;
    free(s);
    return alive;
}

int shim_ai_volley(float dt, int ticks, int online, int rounds, int elapsed, int *lock)
{
    msim *s = calloc(1, sizeof *s);
    world_actor actor = {0};
    combat_unit unit = {0};
    ai_mind mind = {0};
    float height = 1000.0f, online_at = online ? 0.0f : 1000.0f;
    int armed = 1, launched;
    if (!s) return -1;
    s->actor_count = 1;
    s->actors = &actor;
    s->units = &unit;
    s->minds = &mind;
    s->height = &height;
    s->armed = &armed;
    s->online_at = &online_at;
    s->ai_ok = 1;
    s->player_target = -2;
    s->player_unit.destroyed = 1;
    actor.alliance = 1;
    mind.tgt = -2;
    mind.lock = 0x80c0;
    unit.no_heat = 1;
    unit.weapon_count = 1;
    unit.weapons[0].weapon = 5;
    unit.weapons[0].state = CW_FIRING;
    unit.weapons[0].shots = rounds;
    unit.weapons[0].t = (float)elapsed;
    unit.weapons[0].homing = -2;
    unit.weapons[0].ammo = -1;
    msim_set_dos(1);
    dos_ai_weapon_step(s, 0, dt, ticks, !online);
    launched = (int)s->shot_serial;
    *lock = mind.lock;
    free(s);
    return launched;
}

int shim_reticle_contact(int first, int second, int radius, int wreck, float *distance)
{
    msim *s = calloc(1, sizeof *s);
    world_actor actors[2] = {0};
    combat_unit units[2] = {0};
    mech3d_part parts[2] = {0};
    wtb_object model = {0};
    struct msim_dos_hull hulls[3] = {{.unit = 0}, {.unit = 1}, {.unit = -1}};
    const int ranges[2] = {first, second};
    const float origin[3] = {0, 500, 0}, dir[3] = {0, 0, 1};
    float heights[2] = {1000, 1000};
    int armed[2] = {1, 1}, actor;
    if (!s) return -1;
    s->actor_count = 2;
    s->actors = actors;
    s->units = units;
    s->armed = armed;
    s->height = heights;
    s->dos_hulls = hulls;
    s->reticle_actor = -1;
    for (int i = 0; i < 2; i++) {
        actors[i].mech.origin[2] = ranges[i] + radius;
        actors[i].mech.part_count = 1;
        actors[i].mech.parts = &parts[i];
        parts[i].pos[1] = 500;
        parts[i].pos[2] = actors[i].mech.origin[2];
        parts[i].group = 3;
        parts[i].objl = parts[i].model.object_count = parts[i].sphere_ok = 1;
        parts[i].model.objects = &model;
        parts[i].dos_sphere[3] = radius;
        parts[i].hull_radius = (float)radius;
        hulls[i].repr = &actors[i].mech;
        hulls[i].sequence = 2 - i;
        units[i].destroyed = i == wreck;
    }
    aim_ray(s, -1, origin, dir, distance);
    actor = s->reticle_actor;
    free(s);
    return actor;
}

int shim_player_lock(int y, int z, int flags, int *timer, int ticks)
{
    msim *s = calloc(1, sizeof *s);
    world_actor actor = {0};
    combat_unit unit = {0};
    float height = 1000;
    int armed = 1, lock;
    if (!s) return -1;
    s->actor_count = 1;
    s->actors = &actor;
    s->units = &unit;
    s->armed = &armed;
    s->height = &height;
    s->player_lock = flags;
    s->player_lock_ticks = (float)*timer;
    s->player_unit.weapon_count = 1;
    actor.mech.origin[2] = z;
    unit.y = (float)y;
    player_lock_step(s, 950.0f, (float)ticks);
    lock = s->player_lock;
    *timer = (int)s->player_lock_ticks;
    free(s);
    return lock;
}

int shim_fire_arc(int heading, int twist, int bearing)
{
    return dos_ai_fire_arc(heading, twist / 65536.0f, bearing);
}

/* Exercise the callers as well as the lock cone. The controller tracks
 * ground height separately from the object's vertical centre. */
int shim_lock_centres(int ai, int own_h, int target_h, int y, int z, int flags, int *timer, int ticks)
{
    msim *s = calloc(1, sizeof *s);
    if (!s) return -1;
    world_actor actor = {0};
    combat_unit unit = {0};
    ai_mind mind = {0};
    float height = 1000, centre = (float)(ai ? own_h : target_h);
    int armed = 1;
    s->actor_count = 1;
    s->actors = &actor;
    s->units = &unit;
    s->armed = &armed;
    s->height = &height;
    s->centre_h = &centre;
    s->player_centre_h = (float)(ai ? target_h : own_h);
    if (ai) {
        unit.weapon_count = 1;
        mind.lock = flags;
        mind.lock_ticks = (float)*timer;
        s->player_unit.y = (float)y;
        s->player[2] = (float)z;
        ai_missile_lock(s, 0, &mind, 1, -1, 0, (float)y, (float)z, (float)ticks);
        flags = mind.lock;
        *timer = (int)mind.lock_ticks;
    } else {
        s->player_unit.weapon_count = 1;
        s->player_lock = flags;
        s->player_lock_ticks = (float)*timer;
        actor.mech.origin[2] = z;
        unit.y = (float)y;
        player_lock_step(s, 950.0f, (float)ticks);
        flags = s->player_lock;
        *timer = (int)s->player_lock_ticks;
    }
    free(s);
    return flags;
}

/* one face against one segment (eseg_poly): v = n world vertices, nrm the face normal; returns 1 and the cut end */
int shim_seg_poly(const float *v, int n, const float *nrm, const float *p0, const float *p1, float *out)
{
    cpoly_t c;
    eseg_t g;
    float nn[3];
    int j, a;
    memset(&c, 0, sizeof c);
    c.n = n;
    for (a = 0; a < 3; a++) { c.nrm[a] = nrm[a]; c.mn[a] = 3.4e38f; c.mx[a] = -3.4e38f; }
    for (j = 0; j < n; j++) for (a = 0; a < 3; a++) {
        c.v[j][a] = v[j * 3 + a];
        if (c.v[j][a] < c.mn[a]) c.mn[a] = c.v[j][a];
        if (c.v[j][a] > c.mx[a]) c.mx[a] = c.v[j][a];
    }
    eseg_set(&g, p0, p1);
    if (!eseg_poly(&c, &g, nn)) return 0;
    for (a = 0; a < 3; a++) out[a] = g.e[a];
    return 1;
}

int32_t shim_dos_shot_face(const float *v, int n, const float *nrm, const float *p0, const float *p1, int long_step, float *out)
{
    cpoly_t face = {.n = n};
    memcpy(face.nrm, nrm, sizeof face.nrm);
    for (int axis = 0; axis < 3; axis++) face.dos_nrm[axis] = (int32_t)llround((double)nrm[axis] * 536870912.0);
    memcpy(face.v, v, (size_t)n * sizeof face.v[0]);
    float dv[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    dos_shot_segment segment = dos_shot_segment_make(p0, dv, long_step);
    int32_t normal[3];
    return dos_shot_face(&segment, &face, out, normal);
}

int shim_dos_cross_normal(const int32_t *vertices, int32_t normal[3])
{
    const wtb_vertex a = {.x = vertices[0], .y = vertices[1], .z = vertices[2]};
    const wtb_vertex b = {.x = vertices[3], .y = vertices[4], .z = vertices[5]};
    const wtb_vertex c = {.x = vertices[6], .y = vertices[7], .z = vertices[8]};
    return dos_cross_normal(&a, &b, &c, normal);
}

void shim_dos_gaussian(int32_t *out, int count)
{
    msim s = {0};
    dos_random_init(&s);
    for (int i = 0; i < count; i++) out[i] = dos_gauss(&s);
}

void shim_dos_debris_launch(unsigned index, int32_t gravity, int32_t *out)
{
    msim s = {0};
    msim_debris d = {0};
    dos_random_init(&s);
    s.dos_gaussian_index = index;
    s.planet.gravity_g = (float)gravity / 65536.0f;
    debris_start_motion(&s, &d, 0, NULL, -1);
    memcpy(out, d.dos_velocity, sizeof d.dos_velocity);
    memcpy(out + 3, d.dos_spin, sizeof d.dos_spin);
    out[6] = (int32_t)s.dos_gaussian_index;
}

int shim_dos_detached_pose(const int32_t origin[3], int32_t out[5])
{
    msim s = {0};
    world_actor actor = {0};
    mech3d_part limb = {.node = 1, .group = 5, .objl = 1, .model = {.object_count = 1}};
    mech3d *mech = &actor.mech;
    s.actors = &actor;
    s.planet.gravity_g = 1.0f;
    mech->parts = &limb;
    mech->part_count = 1;
    mech->skel_count = 2;
    mech->skel_index[0] = 0;
    mech->skel_parent[0] = 0;
    mech->skel_index[1] = 1;
    mech->skel_parent[1] = 0;
    mech->skel_offset[1][2] = 200;
    int saved = mech3d_dos_hips;
    mech3d_dos_hips = 1;
    mech3d_pose(mech, NULL, 0);
    memcpy(mech->origin, origin, sizeof mech->origin);
    mech->heading = 90.0f;
    blow_off(&s, 0, 1u << 5, 0, 0);
    mech3d_dos_hips = saved;
    for (int k = 0; k < 3; k++) out[k] = (int32_t)s.debris[0].p[k];
    out[3] = s.debris[0].dos_rot[2];
    out[4] = s.debris[0].dos_rot[8];
    return s.debris_count;
}

void shim_dos_debris(const int32_t *in, int32_t *out)
{
    const float slope = in[13] * 0.5f, height = in[13] ? 120.0f : 0.0f;
    cpoly_t face = {.n = 4, .nrm = {-slope, 1, 0},
                    .dos_nrm = {-in[13] * (1 << 28), 1 << 29, 0},
                    .v = {{0, height - 1000*slope, 0}, {0, height - 1000*slope, 3000},
                          {2000, height + 1000*slope, 3000}, {2000, height + 1000*slope, 0}}};
    qnode_t leaf = {.r = {0, 2000, -500, 1000, 0, 3000}, .np = 1};
    cobj_t tile = {.type = 5};
    int index = 0, stamp = 0;
    cell_t cell = {.idx = &index, .n = 1};
    terrain_t terrain = {.co = &tile, .nco = 1, .ccell = &cell, .stamp = &stamp, .qn = &leaf,
                         .cp = &face, .qidx = &index, .gw = 1, .gh = 1, .cs = 5000.0f};
    msim s = {.terrain = &terrain};
    dos_random_init(&s);
    s.dos_random_index = (unsigned)in[10];
    s.planet.gravity_g = (float)in[11] / 65536.0f;
    msim_debris d = {.dos_bottom = in[9]};
    for (int i = 0; i < 3; i++) {
        d.p[i] = (float)in[i];
        d.dos_velocity[i] = in[3 + i];
        d.dos_spin[i] = in[6 + i];
    }
    out[6] = dos_debris_step(&s, &d, in[12], out + 7);
    out[10] = (int32_t)s.dos_random_index;
    for (int i = 0; i < 3; i++) {
        out[i] = (int32_t)d.p[i];
        out[3 + i] = d.dos_velocity[i];
    }
}

unsigned shim_dos_damage_rolls(unsigned index, int location, int damage, int armor)
{
    msim s = {0};
    dos_random_init(&s);
    s.dos_random_index = index;
    combat_unit u = {.dos_roll = ms_roll, .dos_roll_context = &s};
    combat_damage_live = 1;
    for (int i = 0; i < 8; i++) {
        u.armor[i] = (float)armor;
        u.internal[i] = 100;
    }
    combat_damage_at(&u, (float)damage, location, &s.rng);
    return s.dos_random_index;
}

/* Replay the same weapon impacts as the original damage routine. The
 * returned snapshots contain signed 16.16 armor and structure, then the cue. */
void shim_dos_breach(int side, int rear, int offline, int *out)
{
    combat_unit u = {.human = 1};
    unsigned seed = 1;
    const int arm = side == 2 ? 5 : 6;
    const int locations[] = {side, side, side, arm, arm, arm, 6 - side};
    const int weapon[] = {11, 0, 11, 0, 11, 0, 11};
    combat_damage_live = 1;
    for (int i = 0; i < 8; ++i) {
        u.armor[i] = 4;
        u.rear[i] = 6;
        u.internal[i] = 3;
    }
    for (int i = 0; i < 7; ++i) {
        u.breach_sound = 0;
        u.offline = offline && i == 0;
        combat_hit(&u, weapon[i], locations[i], (i == 0 ? rear : !rear) ? 0 : 180, &seed);
        for (int j = 0; j < 8; ++j) {
            *out++ = (int)(u.armor[j] * 65536.0f);
            *out++ = (int)(u.rear[j] * 65536.0f);
            *out++ = (int)(u.internal[j] * 65536.0f);
        }
        *out++ = u.breach_sound;
    }
}
