#ifndef MW2_DISCIMPORT_H
#define MW2_DISCIMPORT_H

#include "cdaudio.h"
#include "portcfg.h"

typedef struct {
    cda_data_track data;
    char cue[PORTCFG_PATH];
    cdaudio *audio;
} disc_import;

int disc_import_path(const char *path);
int disc_import_open(disc_import *disc, const char *path, const char **error);
int disc_import_game(const disc_import *disc, const char *parent, char game[PORTCFG_PATH], const char **error);
int disc_import_music(const disc_import *disc, const char *game);

#endif
