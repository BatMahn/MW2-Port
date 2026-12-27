#include <assert.h>
#include <string.h>
#include "msim.h"
#include "prj.h"

static mtbl_logic logic;

static void load(prj_archive *a, const char *scene)
{
    prj_record rec;
    assert(prj_read_named(a, "BWD", scene, &rec) == PRJ_OK);
    assert(mtbl_logic_init(&logic, rec.data, rec.size) == 0);
    prj_record_free(&rec);
    mtbl_correct_mission(&logic, scene);
}

static int pending(void *user, int table, int node, uint32_t kind, const char *target, int *ok)
{
    (void)user; (void)table; (void)node; (void)kind; (void)target;
    *ok = 0;
    return 1;
}

static void check_bridge_pair(prj_archive *a, int dos)
{
    static msim sim;
    world_actor *actors;
    int count, found = 0;
    msim_set_dos(dos);
    assert(world3d_actors(a, "TAN_SCN1", &actors, &count) == 0);
    assert(msim_init(&sim, a, "TAN_SCN1", actors, count) == 0);
    for (int i = 0; i < count; i++) {
        if (actors[i].table != 7) continue;
        assert(dos ? actors[i].speed == 0 : actors[i].speed > 0);
        found++;
    }
    assert(found == 2);
    msim_free(&sim);
    world3d_free_actors(actors, count);
}

int main(int argc, char **argv)
{
    char err[256];
    assert(argc == 2);
    prj_archive *a = prj_open(argv[1], err, sizeof err);
    assert(a);
    mtbl_world world = {.targets = pending};
    mtbl_node *player = logic.tables[0].nodes;
    load(a, "GOLDSCN1");
    assert(!strcmp(player[13].sound_start, "genegoaS"));
    load(a, "SILVSCN1");
    mtbl_logic_step(&logic, 0, &world, 0);
    for (int i = 7; i <= 8; i++) {
        assert(logic.shown[0][i]);
        assert(logic.state[0][i] == MTBL_ACTIVE);
    }
    load(a, "MAROSCN1");
    assert(player[7].objective == 'O');
    assert(strstr(player[1].text, "Rendezvous"));
    logic.state[1][4] = logic.state[2][4] = logic.state[0][15] = MTBL_OK;
    mtbl_logic_step(&logic, 0, &world, 0);
    assert(logic.current[1] == 2 && logic.current[2] == 2 && logic.current[6] == 2);
    for (int clan = 0; clan < 2; clan++) {
        load(a, clan ? "TNW6SCN1" : "TNJ6SCN1");
        int found = 0;
        for (int i = 0; i < logic.tables[0].node_count; i++)
            found |= !strcmp(player[i].text, "Destroy Veteran Mechwarrior");
        assert(found);
    }
    check_bridge_pair(a, 1);
    check_bridge_pair(a, 0);
    prj_close(a);
    return 0;
}
