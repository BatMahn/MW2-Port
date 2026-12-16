/* test_gamefolder: finding the game folder (portcfg.c) - next to a macOS .app bundle, App Translocation, a chosen
 * folder (the game folder or the folder holding MW2-game/). Builds its own fake layout:
 *   ./test_gamefolder [BASE]   (default /tmp/test_gamefolder_<pid>; removed at the end) */
#include "portcfg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void mk(const char *base, const char *rel)
{
    char p[PORTCFG_PATH], *q;
    snprintf(p, sizeof p, "%s/%s", base, rel);
    for (q = p + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(p, 0755); *q = '/'; }
    mkdir(p, 0755);
}
static int found(const char *exe_dir, const char *want)
{
    portcfg c;
    portcfg_defaults(&c);
    if (portcfg_resolve(&c, exe_dir, NULL) != 0) return want == NULL;
    if (!want) { printf("  (found %s)\n", c.game); return 0; }
    if (strcmp(c.game, want) != 0) { printf("  (found %s, wanted %s)\n", c.game, want); return 0; }
    return 1;
}

int main(int argc, char **argv)
{
    char base[512], b[PORTCFG_PATH], e[PORTCFG_PATH], w[PORTCFG_PATH], out[PORTCFG_PATH];
    if (argc > 1) snprintf(base, sizeof base, "%s", argv[1]);
    else snprintf(base, sizeof base, "/tmp/test_gamefolder_%d", (int)getpid());
    mk(base, "home");
    mk(base, "elsewhere");
    snprintf(b, sizeof b, "%s/home", base);
    setenv("HOME", b, 1);   /* no ~/MW2-game */
    snprintf(b, sizeof b, "%s/elsewhere", base);
    if (chdir(b) != 0) return 1;   /* not the current folder either (a double-clicked app's is "/") */

    /* the bundle's folder */
    CHECK(portcfg_app_folder("/tmp/x/Some.app/Contents/Resources/", out, sizeof out) && strcmp(out, "/tmp/x") == 0, "Resources -> /tmp/x (%s)", out);
    CHECK(portcfg_app_folder("/tmp/x/MechWarrior 2.app/Contents/MacOS/", out, sizeof out) && strcmp(out, "/tmp/x") == 0, "MacOS, a name with a space (%s)", out);
    CHECK(portcfg_app_folder("/Some.app/Contents/Resources/", out, sizeof out) && strcmp(out, "/") == 0, "at the root (%s)", out);
    CHECK(portcfg_app_folder("Some.app/Contents/Resources/", out, sizeof out) && strcmp(out, ".") == 0, "relative (%s)", out);
    CHECK(!portcfg_app_folder("/usr/local/bin/", out, sizeof out) && !portcfg_app_folder(NULL, out, sizeof out), "not a bundle");
    CHECK(!portcfg_app_folder("/tmp/x/my.apps/Contents/", out, sizeof out), "\".apps\" is not a bundle");
    CHECK(portcfg_translocated("/private/var/folders/ab/cd/T/AppTranslocation/1F2E-33/d/MechWarrior 2.app/Contents/Resources/"),
          "App Translocation detected");
    CHECK(!portcfg_translocated("/Applications/MechWarrior 2.app/Contents/Resources/") && !portcfg_translocated(NULL), "not translocated");

    /* <base>/Some.app/Contents/Resources + <base>/MW2-game: found next to the .app */
    mk(base, "Some.app/Contents/Resources");
    mk(base, "Some.app/Contents/MacOS");
    snprintf(e, sizeof e, "%s/Some.app/Contents/Resources/", base);
    CHECK(found(e, NULL), "an empty layout: nothing found");
    mk(base, "MW2-game/install");
    snprintf(w, sizeof w, "%s/MW2-game", base);
    { char *r = realpath(w, NULL); snprintf(w, sizeof w, "%s", r ? r : ""); free(r); }
    CHECK(found(e, w), "Resources/: MW2-game next to the .app");
    snprintf(e, sizeof e, "%s/Some.app/Contents/MacOS/", base);
    CHECK(found(e, w), "MacOS/: MW2-game next to the .app");
    snprintf(e, sizeof e, "%s/bin/", base);
    CHECK(found(e, NULL), "a plain executable folder elsewhere: not found");
    /* one level up: <base>/Apps/Some.app with <base>/MW2-game */
    mk(base, "Apps/Some.app/Contents/Resources");
    snprintf(e, sizeof e, "%s/Apps/Some.app/Contents/Resources/", base);
    CHECK(found(e, w), "MW2-game one level above the .app's folder");
    /* the .app inside the game folder itself: <base>/MW2-game/Some.app */
    mk(base, "MW2-game/Some.app/Contents/Resources");
    snprintf(e, sizeof e, "%s/MW2-game/Some.app/Contents/Resources/", base);
    CHECK(found(e, w), "the .app inside the game folder");

    /* a chosen folder: the game folder, or the folder holding MW2-game/, else refused */
    CHECK(portcfg_game_in(base, out, sizeof out) && strcmp(out, w) == 0, "the parent of MW2-game accepted (%s)", out);
    snprintf(b, sizeof b, "%s/MW2-game", base);
    CHECK(portcfg_game_in(b, out, sizeof out) && strcmp(out, w) == 0, "MW2-game itself accepted (%s)", out);
    snprintf(b, sizeof b, "%s/elsewhere", base);
    CHECK(!portcfg_game_in(b, out, sizeof out), "a folder without the game refused");
    snprintf(b, sizeof b, "%s/gone", base);
    CHECK(!portcfg_game_in(b, out, sizeof out), "a missing folder refused");

    {
        portcfg c;
        char disc[PORTCFG_PATH + sizeof "/CD"];
        mk(base, "MW2-game/CD/keating");
        snprintf(b, sizeof b, "%s/MW2-game/install/", base);
        snprintf(disc, sizeof disc, "%s/CD", w);
        portcfg_defaults(&c);
        snprintf(c.install, sizeof c.install, "%s", b);
        CHECK(portcfg_resolve(&c, NULL, NULL) == 0 && strcmp(c.cd, disc) == 0,
              "install override finds the sibling disc (%s)", c.cd);
        CHECK(strcmp(c.install, b) == 0, "install override remains the save directory");

        portcfg_defaults(&c);
        snprintf(c.game, sizeof c.game, "%s", b);
        CHECK(portcfg_resolve(&c, NULL, NULL) == 0 && strcmp(c.cd, disc) == 0,
              "a remembered install folder finds the sibling disc (%s)", c.cd);

        portcfg_defaults(&c);
        snprintf(c.game, sizeof c.game, "%s", w);
        CHECK(portcfg_resolve(&c, NULL, NULL) == 0 && strcmp(c.cd, disc) == 0,
              "the game root accepts an uppercase CD folder (%s)", c.cd);

        portcfg_defaults(&c);
        snprintf(c.install, sizeof c.install, "%s", b);
        snprintf(c.cd, sizeof c.cd, "%s/disc.iso", base);
        CHECK(portcfg_resolve(&c, NULL, NULL) == 0 && strcmp(c.cd + strlen(base), "/disc.iso") == 0,
              "the explicitly selected disc takes precedence (%s)", c.cd);
    }

    {   /* the 3D looks need 3d/models.prj (player report v1.0.1: no 3d/ folder drew bare grey geometry): without it only
         * the DOS look (no3d, ENHANCED / 3DFX / ATI refused); with it the 3D looks again */
        portcfg c;
        char m[PORTCFG_PATH], t[PORTCFG_PATH], k[PORTCFG_PATH], s2[PORTCFG_PATH], f2[PORTCFG_PATH];
        FILE *fp;
        snprintf(b, sizeof b, "%s/g3/install/MW2.PRJ", base); mk(base, "g3/install");
        if ((fp = fopen(b, "w"))) fclose(fp);
        snprintf(b, sizeof b, "%s/g3", base);
        portcfg_defaults(&c);
        CHECK(portcfg_resolve(&c, NULL, b) == 0, "g3 resolved (game %s)", c.game);
        CHECK(c.no3d, "no 3d/: no3d 1 (models %s)", c.models);
        CHECK(portcfg_edition(&c, PORTCFG_ED_ENHANCED, m, t, k, s2, f2) != 0 && portcfg_edition(&c, PORTCFG_ED_3DFX, m, t, k, s2, f2) != 0
              && portcfg_edition(&c, PORTCFG_ED_ATI, m, t, k, s2, f2) != 0, "no 3d/: the 3D looks refused");
        CHECK(portcfg_edition(&c, PORTCFG_ED_DOS, m, t, k, s2, f2) == 0 && strcmp(k, "dos") == 0, "no 3d/: the DOS look");
        mk(base, "g3/3d");
        snprintf(b, sizeof b, "%s/g3/3d/models.prj", base); if ((fp = fopen(b, "w"))) fclose(fp);
        snprintf(b, sizeof b, "%s/g3/3d/textures.prj", base); if ((fp = fopen(b, "w"))) fclose(fp);
        snprintf(b, sizeof b, "%s/g3", base);
        portcfg_defaults(&c); portcfg_resolve(&c, NULL, b);
        CHECK(!c.no3d && portcfg_edition(&c, PORTCFG_ED_ENHANCED, m, t, k, s2, f2) == 0, "with 3d/: no3d 0, ENHANCED (models %s)", c.models);
        CHECK(portcfg_edition(&c, PORTCFG_ED_MODERN, m, t, k, s2, f2) != 0, "Modern requires the sky and fog files");
        snprintf(c.skygnd, sizeof c.skygnd, "%s/g3/3d/skygnd.par", base);
        if ((fp = fopen(c.skygnd, "w"))) fclose(fp);
        snprintf(c.skygnd_fog, sizeof c.skygnd_fog, "%s/g3/3d/skygnd_pvr.par", base);
        if ((fp = fopen(c.skygnd_fog, "w"))) fclose(fp);
#ifdef MW2_RB_GL12
        CHECK(portcfg_edition(&c, PORTCFG_ED_MODERN, m, t, k, s2, f2) != 0, "legacy OpenGL omits Modern");
#else
        CHECK(portcfg_edition(&c, PORTCFG_ED_MODERN, m, t, k, s2, f2) == 0 &&
              !strcmp(t, c.textures) && !strcmp(k, "ati") && !strcmp(f2, c.skygnd_fog),
              "Modern uses stock ATi textures and PowerVR fog");
#endif
        CHECK(portcfg_texset_for(&c, PORTCFG_ED_MODERN, PORTCFG_TX_TITANIUM) == PORTCFG_TX_ORIGINAL,
              "Modern forces the original texture set");
    }

    {
        portcfg saved, loaded;
        snprintf(b, sizeof b, "%s/speed.cfg", base);
        setenv("MW2_CONFIG", b, 1);
        portcfg_defaults(&saved);
        CHECK(portcfg_save(NULL, &saved) == 0 && portcfg_load(NULL, &loaded) == 0 && loaded.speed == 0.0f,
              "no explicit speed keeps the simulation default after saving");
        saved.speed = 0.85f;
        CHECK(portcfg_save(NULL, &saved) == 0 && portcfg_load(NULL, &loaded) == 0 && loaded.speed == 0.85f,
              "saving preserves the previously configured speed");
    }

    {   /* the movie options (videos= / video_fit=): defaults original / 4:3, every value saved and read back, unknown
         * words leave the default */
        portcfg c, r;
        int k, j;
        FILE *fp;
        snprintf(b, sizeof b, "%s/movies.cfg", base);
        setenv("MW2_CONFIG", b, 1);
        portcfg_defaults(&c);
        CHECK(c.videos == PORTCFG_VID_ORIGINAL && c.video_fit == PORTCFG_FIT_43, "movie defaults original / 4:3");
        for (k = 0; k < PORTCFG_VID_COUNT; k++)
            for (j = 0; j < PORTCFG_FIT_COUNT; j++) {
                c.videos = k; c.video_fit = j;
                CHECK(portcfg_save(NULL, &c) == 0 && portcfg_load(NULL, &r) == 0 && r.videos == k && r.video_fit == j,
                      "videos=%s video_fit=%s round trip (read %d %d)", PORTCFG_VID_NAME[k], PORTCFG_FIT_NAME[j], r.videos, r.video_fit);
            }
        if ((fp = fopen(b, "w"))) { fprintf(fp, "videos=vhs\nvideo_fit=zoom\n"); fclose(fp); }
        CHECK(portcfg_load(NULL, &r) == 0 && r.videos == PORTCFG_VID_ORIGINAL && r.video_fit == PORTCFG_FIT_43, "unknown movie words: the defaults");
        if ((fp = fopen(b, "w"))) {
            fprintf(fp, "game=/games/MW2-game\ncd=/games/disc.iso\ntextures=/assets/custom.prj\n"
                        "textures=titanium\ntextures_kind=3dfx\n");
            fclose(fp);
        }
        CHECK(portcfg_load(NULL, &c) == 0, "load custom paths and texture settings");
        c.videos = PORTCFG_VID_CRT;
        CHECK(portcfg_save(NULL, &c) == 0 && portcfg_load(NULL, &r) == 0, "save and reload after changing a movie setting");
        CHECK(strcmp(r.game, "/games/MW2-game") == 0 && strcmp(r.cd, "/games/disc.iso") == 0 &&
              strcmp(r.textures, "/assets/custom.prj") == 0, "custom paths survive saving alongside game=");
        CHECK(r.texset == PORTCFG_TX_TITANIUM && !r.textures_ati, "texture set and texture archive format survive saving");
        CHECK(r.videos == PORTCFG_VID_CRT, "changed movie setting survives saving");
        unsetenv("MW2_CONFIG");
    }

    if (argc <= 1) { char cmd[600]; if (chdir("/") == 0) { snprintf(cmd, sizeof cmd, "rm -rf '%s'", base); if (system(cmd) != 0) printf("(could not remove %s)\n", base); } }
    printf("test_gamefolder: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
