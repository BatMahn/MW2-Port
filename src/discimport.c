#include "discimport.h"
#include "datapath.h"
#include "prj.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int child_path(char path[PORTCFG_PATH], const char *parent, const char *name)
{
    const size_t len = strlen(parent);
    const int joined = len && (parent[len - 1] == '/' || parent[len - 1] == '\\');
    const int n = snprintf(path, PORTCFG_PATH, "%s%s%s", parent, joined ? "" : "/", name);
    return n > 0 && n < PORTCFG_PATH;
}

int disc_import_path(const char *path)
{
    const char *ext = path ? strrchr(path, '.') : NULL;
    return ext && (!strcasecmp(ext, ".cue") || !strcasecmp(ext, ".bin") || !strcasecmp(ext, ".iso"));
}

int disc_import_open(disc_import *disc, const char *path, const char **error)
{
    struct stat st;
    memset(disc, 0, sizeof *disc);
    if (!disc_import_path(path) || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        *error = "Choose a BIN/CUE or ISO disc image.";
        return -1;
    }
    char *absolute = realpath(path, NULL);
    if (!absolute || strlen(absolute) >= sizeof disc->cue) {
        *error = "The disc image path is too long or could not be opened.";
        free(absolute);
        return -1;
    }
    char *ext = strrchr(absolute, '.');
    if (!strcasecmp(ext, ".iso")) {
        snprintf(disc->data.path, sizeof disc->data.path, "%s", absolute);
        disc->data.sector_size = 2048;
        free(absolute);
        return 0;
    }
    if (!strcasecmp(ext, ".bin")) {
        strcpy(ext, ".cue");
        if (stat(absolute, &st) != 0) strcpy(ext, ".CUE");
        if (stat(absolute, &st) != 0) {
            *error = "The matching CUE sheet was not found. Choose the CUE file for this BIN.";
            free(absolute);
            return -1;
        }
    }
    snprintf(disc->cue, sizeof disc->cue, "%s", absolute);
    free(absolute);
    if (cdaudio_cue_data(disc->cue, &disc->data) != 0) {
        *error = "The CUE sheet could not be read. Keep the BIN files it references beside the CUE file.";
        return -1;
    }
    cdaudio_open(&disc->audio, disc->cue, NULL);
    return 0;
}

/* Failed imports only remove the directory this run created. */
static void remove_import(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        char child[PORTCFG_PATH];
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (child_path(child, path, entry->d_name) && remove(child) != 0) remove_import(child);
    }
    closedir(dir);
    rmdir(path);
}

static int install_defaults(const char *source, const char *install)
{
    const char *const names[] = {"MW2DIF.CFG", "MW2MSN.CFG", "MW2PRM.CFG", "MW2REG.CFG", "MW2SND.CFG"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        char from[PORTCFG_PATH], to[PORTCFG_PATH];
        if (dp_resolve_in(source, names[i], from, sizeof from) != 0) continue;
        if (!child_path(to, install, names[i])) return -1;
        FILE *input = fopen(from, "rb");
        if (!input) return -1;
        FILE *output = fopen(to, "wb");
        if (!output) { fclose(input); return -1; }
        char buffer[4096];
        size_t n;
        int failed = 0;
        while ((n = fread(buffer, 1, sizeof buffer, input)) > 0) {
            if (fwrite(buffer, 1, n, output) != n) { failed = 1; break; }
        }
        failed |= ferror(input);
        fclose(input);
        if (fclose(output) != 0 || failed) return -1;
    }
    return 0;
}

static int is_mw2_disc(const char *source)
{
    char path[PORTCFG_PATH], error[128];
    if (dp_resolve_in(source, "DATABASE.MW2", path, sizeof path) != 0 ||
        dp_resolve_in(source, "MW2.PRJ", path, sizeof path) != 0) return 0;
    prj_archive *archive = prj_open(path, error, sizeof error);
    if (!archive) return 0;
    const int bwd = prj_find_type(archive, "BWD");
    const int valid = bwd >= 0 && prj_find_id(archive, bwd, "YELLSCN1") >= 0;
    prj_close(archive);
    return valid;
}

int disc_import_game(const disc_import *disc, const char *parent, char game[PORTCFG_PATH], const char **error)
{
    char attempt[PORTCFG_PATH], name[32], cd[PORTCFG_PATH], install[PORTCFG_PATH], source[PORTCFG_PATH];
    *error = "The game data directory could not be created.";
    int created = 0;
    for (int i = 1; i <= 100; i++) {
        snprintf(name, sizeof name, "Disc-%d", i);
        if (!child_path(attempt, parent, name)) return -1;
        if (mkdir(attempt, 0700) == 0) { created = 1; break; }
        if (errno != EEXIST) return -1;
    }
    if (!created) return -1;
    if (!child_path(cd, attempt, "cd") || !child_path(install, attempt, "install") ||
        mkdir(cd, 0755) != 0) goto failed;
    *error = "The disc data could not be copied. Check the image and available disk space.";
    const cda_data_track *data = &disc->data;
    if (dp_export_disc(data->path, data->offset, data->sectors, (unsigned)data->sector_size,
                       (unsigned)data->payload_offset, cd) != 0) goto failed;
    *error = "This image does not contain the original MechWarrior 2 DOS game data.";
    if (dp_resolve_in(cd, "MECH2", source, sizeof source) != 0) snprintf(source, sizeof source, "%s", cd);
    if (!is_mw2_disc(source)) goto failed;
    *error = "The writable game settings could not be created.";
    if (mkdir(install, 0755) != 0 || install_defaults(source, install) != 0) goto failed;
    snprintf(game, PORTCFG_PATH, "%s", attempt);
    return 0;

failed:
    remove_import(attempt);
    return -1;
}

int disc_import_music(const disc_import *disc, const char *game)
{
    char music[PORTCFG_PATH], file[PORTCFG_PATH], name[32];
    if (!disc->audio || !child_path(music, game, "music") || mkdir(music, 0755) != 0) return -1;
    int first, last;
    cdaudio_disc_info(disc->audio, &first, &last, NULL);
    for (int track = first; track <= last; track++) {
        int audio;
        if (cdaudio_track_info(disc->audio, track, NULL, &audio) != 0 || !audio) continue;
        snprintf(name, sizeof name, "Track%02d.wav", track);
        if (!child_path(file, music, name) || cdaudio_rip_track(disc->audio, track, file) != 0) {
            remove_import(music);
            return -1;
        }
    }
    return 0;
}
