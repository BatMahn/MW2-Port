/* Burning Chrome timing probe. Standalone audit program, never linked into the client.
 * See DOS_PARITY.md for the build, input fixture and limitations. */
#include "msim.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static msim sim;
static mech3d world;

static int integer(const char *text, int lo, int hi, int *out)
{
    char *end;
    long n = strtol(text, &end, 10);
    if (end == text || *end || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

static void encounter(int hz, int distance, int phase, int speed)
{
    int wake[2] = {0}, target[2] = {0}, attack[2] = {0}, shot[2] = {0};
    int start = 0, entered = 0, hit = 0;
    const int initial = combat_health(&sim.player_unit);
    for (int step = 1; sim.now < 110000 && !sim.over; step++) {
        const int dt = (int)((1000LL * step + phase) / hz) - sim.now;
        if (!start && sim.now >= 5000) {
            /* West of Rho. Leave the vertical separation in the sphere test. */
            sim.player[0] = (float)(-28458 - distance);
            sim.player[2] = -25006;
            sim.player_unit.y = msim_ground(&sim, sim.player[0], sim.player[2], 1e9f);
            start = sim.now;
        }
        if (speed && sim.now >= 20000) {
            /* Prescribed lateral track, 95 m either side. The sign selects
             * the initial direction. This bypasses player driving physics. */
            const double angle = (sim.now - 20000) / 1000.0 * speed / 3.6 / 95;
            const double vz = speed / 3.6 * 100 / 182 * cos(angle);
            sim.player[2] = (float)(-25006 + lround(9500 * sin(angle)));
            sim.player_unit.y = msim_ground(&sim, sim.player[0], sim.player[2], 1e9f);
            sim.player_vel[2] = sim.player_unit.dos_attempted[2] = (float)vz;
            sim.player_unit.dos_vel[1] = (int32_t)lrint(vz * 65536);
        }
        msim_step(&sim, dt);
        if (start && !entered && sim.logic.current[1] != 4) entered = sim.now;
        if (!hit && combat_health(&sim.player_unit) < initial) hit = sim.now;
        for (int i = 0; i < 2; i++) {
            const ai_mind *m = &sim.minds[i];
            if (!wake[i] && !sim.powered_down[i]) wake[i] = sim.now;
            if (!target[i] && m->state == AI_TARGET && m->tgt == -1) target[i] = sim.now;
            if (!attack[i] && m->state == AI_ATTACK && m->tgt == -1) attack[i] = sim.now;
            if (!shot[i]) for (int k = 0; k < sim.shot_count; k++)
                if (sim.shots[k].owner == i) shot[i] = sim.now;
        }
        if (distance >= 42000 && sim.now > 10000) break;
    }
    puts("speed,hz,cm,difficulty,phase,start,enter,wake0,wake1,target0,target1,attack0,attack1,shot0,shot1,hit,initial,health,end");
    printf("%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
           speed, hz, distance, sim.difficulty, phase, start, entered, wake[0], wake[1],
           target[0], target[1], attack[0], attack[1], shot[0], shot[1], hit, initial,
           combat_health(&sim.player_unit), sim.now);
}

int main(int argc, char **argv)
{
    int hz, distance, phase, speed;
    if (argc != 6 || !integer(argv[2], 1, 1000, &hz) || !integer(argv[3], 0, 100000, &distance) ||
        !integer(argv[4], 0, hz - 1, &phase) || !integer(argv[5], -150, 150, &speed)) {
        fprintf(stderr, "usage: %s MW2.PRJ updates_per_second west_cm phase signed_peak_kmh\n", argv[0]);
        return 2;
    }
    char error[256] = {0};
    prj_archive *archive = prj_open(argv[1], error, sizeof error);
    if (!archive) { fprintf(stderr, "%s\n", error); return 1; }
    const char *scene = "GREYSCN1";
    world_actor *actors = NULL;
    int count = 0, rc = 1;
    msim_set_dos(1);
    if (world3d_actors(archive, scene, &actors, &count) || count < 2) goto done;
    if (msim_init(&sim, archive, scene, actors, count)) goto done;
    sim.player_vertical = 1;
    /* Match the client. Player display criticals (DOS 0x32f70) consume
     * 24 shared random draws, including when a location is destroyed. */
    sim.player_unit.human = 1;
    sim.player_unit.hold_fire_above = 0;
    if (!strcmp(sim.player_loadout, "TBR00STD") && sim.minds && sim.powered_down &&
        world3d_mission(archive, scene, 1, &world) > 0) {
        msim_set_world(&sim, &world);
        encounter(hz, distance, phase, speed);
        rc = 0;
    }
    msim_free(&sim);
    mech3d_free(&world);
done:
    if (rc) fprintf(stderr, "Burning Chrome requires the DOS mission and stock Timber Wolf. Check MW2_INSTALL_DIR.\n");
    if (actors) world3d_free_actors(actors, count);
    prj_close(archive);
    return rc;
}
