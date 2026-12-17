/*
 * mw2shell - the MechWarrior 2 shell (menus), rebuilt from MW2SHELL.EXE's data and logic.
 *   mw2shell <MW2 install dir>
 * Screens follow the original state machine (FUN_00036700): each screen is a DATABASE.MW2
 * background, Smacker overlays and hotspots whose rectangles, labels and transitions come from
 * the shell's tables (title: FUN_0002a410, hotspot table 0x7e7fc).
 * Headless capture: MW2_SHELL_SHOT=out.ppm MW2_SHELL_FRAMES=n MW2_SHELL_MOUSE=x,y MW2_SHELL_SCREEN=id
 */
#include "development.h"
#include "sdlcompat.h"   /* SDL3 (SDL2 in the legacy build: SDL=2) */
/* the 640 x 480 screen's scaling: SDL 3.4's pixel-art mode (nearest sampling with the pixel edges blended, so a
 * fractional scale - 1080 lines: 2.25 - keeps every pixel the same size); older SDL (the system's on some Linux
 * distributions, SDL2 in the legacy build): nearest */
#if defined(MW2_SDL2) || defined(MW2_CLASSIC_MAC)
#define SHELL_SCALEMODE SDL_SCALEMODE_NEAREST
#elif SDL_VERSION_ATLEAST(3, 4, 0)
#define SHELL_SCALEMODE SDL_SCALEMODE_PIXELART
#else
#define SHELL_SCALEMODE SDL_SCALEMODE_NEAREST
#endif
#ifdef MW2_SDL2
#include <SDL_main.h>        /* (the legacy build: SDL2main's WinMain -> SDL_main) */
#else
#include <SDL3/SDL_main.h>   /* the platform entry point (Windows: WinMain -> SDL_RunApp -> main, argv in UTF-8) */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include "gusmid.h"
#include "lance.h"
#include "mek.h"
#include "shp.h"
#include "mt32mid.h"
#ifndef MW2_NO_SC55
#include "sc55mid.h"
#endif
#ifdef MW2_CLASSIC_MAC
#include "qtmidi.h"   /* the classic Mac build: QuickTime's synth as the "built-in" menu music */
#endif
#include "bwd.h"
#include "cockpitcfg.h"
#include "portcfg.h"
#include "datapath.h"
#if defined(MW2_ONE_BINARY) && !defined(MW2_CLASSIC_MAC)
#include "discimport.h"
#endif
#include "ttext.h"
#include "prj.h"
#include "sfx.h"
#include "shelldb.h"
#include "smk.h"
#include "vidfx.h"

#define W 640
#define H 480

static SDL_Renderer *g_rd;   /* the shell's renderer (set in main) */
/* SDL_PollEvent for the shell's screens. SDL2's renderer turned the window's mouse events into the 640x480 frame's
 * (RenderSetLogicalSize); SDL3 leaves them in window coordinates, so they are converted here - the same events only
 * (the window's own: events the tests push carry no window and are already in frame units). SDL3's wheel is a float
 * (trackpads give fractions): whole notches go on, the rest carries to the next event, as SDL2's integer y did. */
static bool shell_poll(SDL_Event *e)
{
    static float wheel_acc;
    {   /* TEST ONLY: MW2_SHELL_PUSH="ms:x,y;ms:x,y,up" - left button events at 640 x 480 coordinates */
        static const char *q;
        static Uint64 t0;
        const char *env = mw2_development_env("MW2_SHELL_PUSH");
        if (env && !t0) { t0 = SDL_GetTicks(); q = env; }
        if (q && *q) {
            int ms = 0, x = 0, y = 0, end = 0;
            if (sscanf(q, "%d:%d,%d%n", &ms, &x, &y, &end) == 3 && SDL_GetTicks() - t0 >= (Uint64)ms) {
                const bool up = strncmp(q + end, ",up", 3) == 0;
                memset(e, 0, sizeof *e);
                e->type = up ? SDL_EVENT_MOUSE_BUTTON_UP : SDL_EVENT_MOUSE_BUTTON_DOWN;
                e->button.button = SDL_BUTTON_LEFT; e->button.down = !up;
                e->button.x = (float)x; e->button.y = (float)y;
                if (MW2_DEVELOPMENT_LOGS) fprintf(stderr, "PUSH %d ms: click %d,%d\n", ms, x, y);
                while (*q && *q != ';') q++;
                if (*q) q++;
                return true;
            }
        }
    }
    if (!SDL_PollEvent(e)) return false;
    if (g_rd) SDL_ConvertEventToRenderCoordinates(g_rd, e);
    if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        wheel_acc += e->wheel.y;
        e->wheel.y = (float)(int)wheel_acc;
        wheel_acc -= e->wheel.y;
    }
    return true;
}

typedef struct { int x0, y0, x1, y1, lx, ly; const char *label; int next, clan; const char *video; } hotspot;
/* hotspot labels as the original's tables spell them: '~' first = centred on the label x, else drawn from it
 * (FUN_0003c2c0); '<' (always shown) is not kept here. DOSBox: the clan hall's CADET TRAINING / ARCHIVE HOLOPROJECTOR /
 * READY ROOM / REGISTER, the Ready Room's CLAN HALL and the Star Configuration's CHANGE MECH start at their x */
static int label_width(const char *t);
static int label_x(const char **t, int lx) { if (**t == '~') { (*t)++; return lx - label_width(*t) / 2; } return lx; }
typedef struct { const char *name; int x, y; } overlay_def;
typedef struct { int id; const char *name; int bg; const char *smk; int sx, sy; int ambient; const hotspot *hs; int nhs;
                 int clan; const overlay_def *ov; int nov; } screen_def;

/* title (screen 8): FUN_0002a410, hotspots 0x7e7fc; actions: 0 -> 7 (clan 2), 1 -> 15 (Wolf), 2 -> 15 (Falcon), 3 -> exit */
static const hotspot TITLE_HS[] = {
    {219, 294, 426, 419, 320, 395, "~TRIALS OF GRIEVANCE", 7, 2, NULL},
    {427, 245, 634, 373, 525, 374, "~WOLF CLAN HALL", 15, 0, NULL},
    {10, 197, 200, 370, 124, 374, "~JADE FALCON CLAN HALL", 15, 1, NULL},
    {0, 450, 639, 479, 320, 455, "~EXIT", -3, -1, NULL},
};
/* clan halls (screen 1): FUN_0001dbe0; per-clan records 0x7f08c (16 bytes: hotspots, 5, background slot,
 * music): Wolf 0x7d52c / slot 11, Jade Falcon 0x7de94 / slot 18. Actions: 0 CADET TRAINING -> 14,
 * 1 ARCHIVE HOLOPROJECTOR -> 5, 2 READY ROOM -> 11 (the ending once the pilot's rank reaches 16),
 * 3 REGISTER -> registration video -> 12, 4 EXIT -> 8 */
static const hotspot WOLF_HALL_HS[] = {
    {185, 280, 240, 400, 197, 327, "CADET TRAINING", 14, 0, NULL},
    {320, 300, 470, 400, 246, 371, "ARCHIVE HOLOPROJECTOR", 5, 0, "AWOHOLOP"},
    {20, 245, 90, 411, 25, 307, "READY ROOM", 11, 0, NULL},
    {95, 385, 180, 479, 80, 455, "REGISTER", 12, 0, "AWORGSTR"},
    {0, 0, 639, 40, 320, 15, "~EXIT", 8, 2, NULL},
};
static const hotspot FALCON_HALL_HS[] = {
    {66, 167, 152, 303, 69, 187, "CADET TRAINING", 14, 1, NULL},
    {160, 290, 375, 322, 110, 340, "ARCHIVE HOLOPROJECTOR", 5, 1, "AJFHOLOP"},
    {523, 154, 636, 332, 450, 200, "READY ROOM", 11, 1, NULL},
    {397, 385, 492, 466, 397, 443, "REGISTER", 12, 1, "AJFRGSTR"},
    {0, 0, 639, 40, 320, 15, "~EXIT", 8, 2, NULL},
};
/* the halls' looping clips (FUN_000399b0 slot, name, x, y) */
static const overlay_def WOLF_HALL_OV[] = {{"AWOBALL", 91, 380}, {"AWOARCHT", 328, 332}, {"AWOLITE1", 0, 280}, {"AWOLITE2", 158, 300}, {"AWOLITE3", 580, 275}};
static const overlay_def FALCON_HALL_OV[] = {{"AJFBALL", 400, 384}, {"AJFARCHT", 220, 280}};
static const screen_def SCREENS[] = {
    {8, "title", 0, "AMWLOGO1", 111, 33, 73, TITLE_HS, 4, -1, NULL, 0},   /* ambient: getter index 0x4a, 1-based -> entry 73 */
    {7, "Instant Action (Trials of Grievance)", 8, NULL, 0, 0, -1, NULL, 0, -1, NULL, 0},
    {1, "Wolf clan hall", 10, NULL, 0, 0, 0x4e, WOLF_HALL_HS, 5, 0, WOLF_HALL_OV, 5},   /* ambience: DATABASE 0x4f looped at 0x32
                                         * (Windows 95 MW2SHELL 0x10014040; the Jade Falcon hall has none) */
    {1, "Jade Falcon clan hall", 17, NULL, 0, 0, -1, FALCON_HALL_HS, 5, 1, FALCON_HALL_OV, 2},
};

static uint8_t g_fb[W * H * 3];

/* ---- music (MW2SHELL main loop): per-screen numbers for contexts Wolf / Falcon / neutral
 * (tables 0x838c8 / 0x83910 / 0x83880); 0x20000000 stop (the song closed, 0x35c4c), 0x10000000 stop first, 0 no change.
 * DATABASE index = number + driver offset (ULTRA.MDI: 32, table 0x83e14); entry = index - 1. */
static const uint32_t MUSIC[3][17] = {
    {0x25, 0x24, 0, 0, 0x20000000, 0x24, 0, 0x23, 0x20000000, 0x25, 0x20000000, 0x25, 0x24, 0x25, 0x26, 0x20000000, 0x20000000},
    {0x28, 0x27, 0, 0, 0x20000000, 0x27, 0, 0x23, 0x20000000, 0x28, 0x20000000, 0x28, 0x27, 0x28, 0x29, 0x20000000, 0x20000000},
    {0x23, 0, 0, 0, 0x20000000, 0, 0, 0x23, 0x20000000, 0x23, 0x20000000, 0, 0, 0x23, 0, 0x20000000, 0x20000000},
};
#define GUS_MUSIC_OFFSET 32
#ifndef MW2_CLASSIC_MAC
static gus_bank *g_bank;
#else
#define g_bank NULL
#endif
static gus_song *g_song;
static uint8_t  *g_song_data;
static int       g_song_entry = -1;
#ifdef MW2_CLASSIC_MAC
#define g_mt32 NULL
#define mt32_song_close(song) ((void)(song))
#else
static mt32_synth *g_mt32;   /* the MT-32 (the menu music's default); NULL: Gravis patches if present */
#endif
static mt32_song  *g_msong;
#ifdef MW2_CLASSIC_MAC
static const gus_sink g_builtin = {.midi = qtmidi_msg};
static int g_use_builtin;
#define GUS_OPEN(d, n, r) gus_song_open_sink((d), (n), (r), &g_builtin)
#else
#define g_use_builtin 0
#define GUS_OPEN(d, n, r) gus_song_open(g_bank, (d), (n), (r))
#endif
#ifndef MW2_NO_SC55
static sc55_synth *g_sc55;   /* the SC-55 (the General MIDI set, as MPU401.MDI); its song loops on its own thread */
#define SC55_STOP() (g_sc55 ? sc55_stop(g_sc55) : (void)0)
#else
static void *g_sc55;         /* (the legacy build: no SC-55) */
#define SC55_STOP() ((void)0)
#endif
static int  g_sc55_on;       /* a song is playing on the SC-55 */
static long g_song_len;
static int  g_song_rate = 44100;
static float g_music_gain = 1.0f;
static void music_render(float *out, int frames)
{
#ifndef MW2_NO_SC55
    if (g_sc55) { sc55_render(g_sc55, out, frames); return; }   /* (queued by its thread; the song loops there) */
#endif
#ifndef MW2_CLASSIC_MAC
    if (g_mt32) {   /* the MT-32 song set; loops */
        if (g_msong && !mt32_song_render(g_msong, out, frames) && g_song_data && g_song_len > 0) {
            mt32_song_close(g_msong);
            g_msong = mt32_song_open(g_mt32, g_song_data, (size_t)g_song_len);
        }
        return;
    }
#endif
    if (g_song && !gus_song_render(g_song, out, frames) && g_song_data && g_song_len > 0) {
        /* ended: the menu music loops (the shell's songs repeat while you stay on a screen) */
        gus_song_close(g_song);
        g_song = GUS_OPEN(g_song_data, (size_t)g_song_len, g_song_rate);
    }
}
static void music_cb(void *u, float *out, int frames)
{
    (void)u;
    music_render(out, frames);
#ifndef MW2_CLASSIC_MAC
    for (int i = 0; i < frames * 2; i++) out[i] *= g_music_gain;
#endif
}
static shelldb g_db;
static sfx *g_sfx;
static char g_dir[512];
static portcfg g_cfg;          /* the per-user configuration (paths, display) */
static char    g_exe_dir[1024];
#ifdef MW2_ONE_BINARY
static char    g_exe_path[1100];   /* this executable: the shell runs it again with --sim */
#endif
/* a game file for reading: the install folder first, then the disc (datapath roots); else <install>/name */
static const char *gpath(const char *name)
{
    static char out[4][1100];
    static int k;
    char *o = out[k = (k + 1) & 3];
    if (dp_resolve(name, o, sizeof out[0]) != 0) snprintf(o, sizeof out[0], "%s/%s", g_dir, name);
    return o;
}

/* ---- fonts ("1." format: glyph count, height, transparent index, offsets; glyph = u32 width + w*h)
 * entry 27 (16 px, getter index 0x1c): hotspot labels; entry 25 (8 px, index 0x1a): lists.
 * remap1 >= 0 draws glyph colour 1 as that palette index (Instant Action uses 0x22). */
typedef struct { uint8_t *d; long len; } font;
static font g_flabel, g_flist, g_fthin, g_fhead, g_fbig, g_f26, g_f28;   /* + 29: white large capitals (roster) */   /* DATABASE fonts 27, 25, 31 (thin), 30 (grey capitals) */
static int text_width(const font *fo, const char *t)
{
    int w = 0;
    if (!fo->d) return 0;
    for (; *t; t++) {
        int c = (unsigned char)*t & 127;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        w += (o + 4 <= (uint32_t)fo->len) ? (fo->d[o] | fo->d[o + 1] << 8) : 4;
    }
    return w;
}
static int label_width(const char *t) { return text_width(&g_flabel, t); }
static int font_height(const font *fo) { return fo->d && fo->len > 12 ? (fo->d[8] | fo->d[9] << 8) : 16; }   /* header: "1." , glyph count, height, transparent index */
/* ---- text. The original shell fonts, but not rasterised into the 640x480 frame: with a renderer, each call is queued
 * and drawn after the frame as glyph textures at the display's resolution - the glyph upscaled 3x with Scale3x (edge-
 * aware, keeps the letterforms) and linearly filtered - so text stays crisp in native fullscreen. Headless captures
 * still rasterise into the frame. The queue is cleared when a frame starts (draw_bg / text_layer_clear). */
static int g_text_hires;   /* set once a renderer exists */
typedef struct { const font *fo; int x, y, remap1; char t[96]; const uint8_t (*pal)[3]; uint32_t palsum; unsigned hole; } text_item;
static text_item g_text[256];
static int g_ntext;
static int g_ntt;
/* areas drawn over the text after it was queued (the global menu's panel, a dialog): the original draws them into the
 * frame over its text, so the text stays visible outside them and is hidden inside; the hi-res layer draws each earlier
 * item clipped to the outside of its holes (bit k of the item's hole: g_hole[k]) */
static SDL_Rect g_hole[8];
static int g_nhole;
static void text_layer_clear(void) { g_ntext = 0; g_ntt = 0; g_nhole = 0; }
static void tt_mark_holes(unsigned bit);
static void text_layer_cull(int x0, int y0, int x1, int y1)   /* a dimmed / covered area hides the text under it */
{
    int i, n = 0;
    int k;
    unsigned bit;
    for (k = 0; k < g_nhole; k++) if (g_hole[k].x == x0 && g_hole[k].y == y0 && g_hole[k].w == x1 - x0 && g_hole[k].h == y1 - y0) break;
    if (k == g_nhole && g_nhole < 8) { g_hole[k].x = x0; g_hole[k].y = y0; g_hole[k].w = x1 - x0; g_hole[k].h = y1 - y0; g_nhole++; }
    bit = k < 8 ? 1u << k : 0;
    for (i = 0; i < g_ntext; i++) {
        const text_item *it = &g_text[i];
        int fh = it->fo->d ? it->fo->d[8] : 10;
        if (it->x < x1 && it->x + 400 > x0 && it->y < y1 && it->y + fh > y0 && it->x >= x0 && it->y >= y0 && it->y + fh <= y1) continue;
        g_text[n] = g_text[i];
        g_text[n++].hole |= bit;   /* partly under it: clipped */
    }
    g_ntext = n;
    tt_mark_holes(bit);
}
static void raster_text(const font *fo, int x, int y, const char *t, const uint8_t (*pal)[3], int remap1)
{
    int fh, key;
    if (!fo->d) return;
    fh = fo->d[8]; key = fo->d[12];
    for (; *t; t++) {
        int c = (unsigned char)*t & 127, gx, gy, gw;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        if (o + 4 > (uint32_t)fo->len) { x += 4; continue; }
        gw = fo->d[o] | fo->d[o + 1] << 8;
        for (gy = 0; gy < fh; gy++)
            for (gx = 0; gx < gw; gx++) {
                size_t si = o + 4 + (size_t)gy * (size_t)gw + (size_t)gx;
                int px = x + gx, py = y + gy;
                uint8_t v;
                if (si >= (size_t)fo->len || px < 0 || py < 0 || px >= W || py >= H) continue;
                v = fo->d[si];
                if (v == key) continue;
                if (remap1 >= 0 && v == 1) v = (uint8_t)remap1;
                memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, pal[v], 3);
            }
        x += gw;
    }
}
static void draw_text(const font *fo, int x, int y, const char *t, const uint8_t (*pal)[3], int remap1)
{
    if (!g_text_hires) { raster_text(fo, x, y, t, pal, remap1); return; }
    if (g_ntext < 256 && fo->d) {
        text_item *it = &g_text[g_ntext++];
        int k;
        it->fo = fo; it->x = x; it->y = y; it->remap1 = remap1; it->pal = pal; it->hole = 0;
        snprintf(it->t, sizeof it->t, "%s", t);
        it->palsum = 0;
        for (k = 0; k < 256; k++) it->palsum = it->palsum * 31u + (uint32_t)(pal[k][0] | pal[k][1] << 8 | pal[k][2] << 16);
    }
}

/* ---- TrueType text (the port's own settings text, matched to the artwork's painted lettering: Liberation Sans Bold,
 * caps 12 px in 640x480 space, condensed to 85%, (221,221,221)). Queued like the shell fonts and rendered at the
 * display's physical scale; rasterised into the frame when headless. align: 0 left, 1 right (x = right edge). */
typedef struct { int x, y, align; float cap; uint8_t rgb[3]; char t[64]; unsigned hole; } tt_item;
static tt_item g_tt[32];
static void tt_mark_holes(unsigned bit) { int i; for (i = 0; i < g_ntt; i++) g_tt[i].hole |= bit; }
static void tt_text(int x, int y, const char *t, int align)
{
    if (g_ntt < 32) {
        tt_item *it = &g_tt[g_ntt++];
        it->x = x; it->y = y; it->align = align; it->cap = 12.0f; it->hole = 0;
        it->rgb[0] = it->rgb[1] = it->rgb[2] = 221;
        snprintf(it->t, sizeof it->t, "%s", t);
    }
}
static void tt_raster(const tt_item *it)   /* headless: into the 640x480 frame */
{
    int w, h, by, x, y;
    uint8_t *img = ttext_render(it->t, it->cap, 0.85f, &w, &h, &by);
    int x0, y0;
    if (!img) return;
    x0 = it->align ? it->x - w : it->x;
    y0 = it->y - (by - (int)it->cap);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int px = x0 + x, py = y0 + y, a = img[y * w + x], k;
            uint8_t *q;
            if (!a || px < 0 || py < 0 || px >= W || py >= H) continue;
            q = g_fb + ((size_t)py * W + (size_t)px) * 3;
            for (k = 0; k < 3; k++) q[k] = (uint8_t)((q[k] * (255 - a) + it->rgb[k] * a) / 255);
        }
    free(img);
}
/* the physical pixels per 640x480 unit: the output size over the logical size (the smaller ratio - letterboxed); whole
 * pixels when asked and the renderer scales by whole pixels */
static float frame_scale(SDL_Renderer *rd, int whole)
{
    int ow = 0, oh = 0, lw = 0, lh = 0;
    float ps = 1.0f;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderOutputSize(rd, &ow, &oh);
    SDL_GetRenderLogicalPresentation(rd, &lw, &lh, &mode);
    if (lw > 0 && lh > 0) { float a = (float)ow / (float)lw, b = (float)oh / (float)lh; ps = a < b ? a : b; }
    if (whole && mode == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE && ps >= 1.0f) ps = floorf(ps);
    return ps;
}
/* The shell keeps one renderer alive, including while a mission is running. Reuse
 * its text textures across frames and clip regions, evicting the least recently used. */
typedef struct {
    char text[sizeof g_tt[0].t];
    float px;
    uint8_t rgb[3];
    SDL_Texture *tex;
    int w, h, by;
    uint64_t used;
} tt_cached;
static tt_cached g_tt_cache[96];
static uint64_t g_tt_clock;

static void tt_cache_clear(void)
{
    size_t i;
    for (i = 0; i < sizeof g_tt_cache / sizeof g_tt_cache[0]; i++) {
        if (g_tt_cache[i].tex) SDL_DestroyTexture(g_tt_cache[i].tex);
        g_tt_cache[i].tex = NULL;
    }
}

static tt_cached *tt_texture(SDL_Renderer *rd, const tt_item *it, float px)
{
    tt_cached *oldest = &g_tt_cache[0];
    size_t k;
    int w, h, by, i;
    uint8_t *img, *rgba;
    SDL_Texture *tex;
    for (k = 0; k < sizeof g_tt_cache / sizeof g_tt_cache[0]; k++) {
        tt_cached *entry = &g_tt_cache[k];
        if (entry->tex && entry->px == px && memcmp(entry->rgb, it->rgb, sizeof entry->rgb) == 0
            && strcmp(entry->text, it->t) == 0) {
            entry->used = ++g_tt_clock;
            return entry;
        }
        if (oldest->tex && (!entry->tex || entry->used < oldest->used)) oldest = entry;
    }

    img = ttext_render(it->t, px, 0.85f, &w, &h, &by);
    if (!img) return NULL;
    rgba = malloc((size_t)w * (size_t)h * 4);
    if (!rgba) { free(img); return NULL; }
    for (i = 0; i < w * h; i++) {
        memcpy(rgba + i * 4, it->rgb, sizeof it->rgb);
        rgba[i * 4 + 3] = img[i];
    }
    free(img);
#ifdef MW2_CLASSIC_MAC
    /* The Carbon shim takes RGBA bytes regardless of the host byte order. */
    tex = SDL_CreateTexture(rd, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
#else
    tex = SDL_CreateTexture(rd, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
#endif
    if (!tex || !SDL_UpdateTexture(tex, NULL, rgba, w * 4)) {
        if (tex) SDL_DestroyTexture(tex);
        free(rgba);
        return NULL;
    }
    free(rgba);
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    if (oldest->tex) SDL_DestroyTexture(oldest->tex);
    snprintf(oldest->text, sizeof oldest->text, "%s", it->t);
    memcpy(oldest->rgb, it->rgb, sizeof oldest->rgb);
    oldest->px = px;
    oldest->tex = tex;
    oldest->w = w; oldest->h = h; oldest->by = by;
    oldest->used = ++g_tt_clock;
    return oldest;
}

static void tt_draw(SDL_Renderer *rd, const tt_item *it)
{
    float ps = frame_scale(rd, 0);
    SDL_FRect dr;
    tt_cached *entry = tt_texture(rd, it, it->cap * ps);
    if (!entry) return;
    dr.w = (float)entry->w / ps; dr.h = (float)entry->h / ps;
    dr.x = it->align ? (float)it->x - dr.w : (float)it->x;
    dr.y = (float)it->y - ((float)entry->by / ps - it->cap);
    SDL_RenderTexture(rd, entry->tex, NULL, &dr);
}

/* Scale3x of an RGBA image (pixels compared exactly) */
static void scale3x(const uint32_t *in, int w, int h, uint32_t *out)
{
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
#define P(xx, yy) in[((yy) < 0 ? 0 : (yy) >= h ? h - 1 : (yy)) * w + ((xx) < 0 ? 0 : (xx) >= w ? w - 1 : (xx))]
            uint32_t A = P(x - 1, y - 1), B = P(x, y - 1), C = P(x + 1, y - 1), D = P(x - 1, y), E = P(x, y), F = P(x + 1, y),
                     G = P(x - 1, y + 1), H2 = P(x, y + 1), I = P(x + 1, y + 1), o[9];
#undef P
            if (B != H2 && D != F) {
                o[0] = D == B ? D : E;
                o[1] = (D == B && E != C) || (B == F && E != A) ? B : E;
                o[2] = B == F ? F : E;
                o[3] = (D == B && E != G) || (D == H2 && E != A) ? D : E;
                o[4] = E;
                o[5] = (B == F && E != I) || (H2 == F && E != C) ? F : E;
                o[6] = D == H2 ? D : E;
                o[7] = (D == H2 && E != I) || (H2 == F && E != G) ? H2 : E;
                o[8] = H2 == F ? F : E;
            } else { int k; for (k = 0; k < 9; k++) o[k] = E; }
            {
                int k;
                for (k = 0; k < 9; k++) out[(y * 3 + k / 3) * (w * 3) + x * 3 + k % 3] = o[k];
            }
        }
}
typedef struct { const font *fo; int c, remap1; uint32_t palsum; SDL_Texture *tex; int w, h; } glyph_tex;
static glyph_tex g_gcache[1024];
static int g_ngcache;
static SDL_Texture *glyph_texture(SDL_Renderer *rd, const text_item *it, int c, int *gw_out)
{
    const font *fo = it->fo;
    int fh = fo->d[8], key = fo->d[12], gw, i, gx, gy;
    uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
    uint32_t *src, *dst;
    glyph_tex *g;
    if (o + 4 > (uint32_t)fo->len) { *gw_out = 4; return NULL; }
    gw = fo->d[o] | fo->d[o + 1] << 8;
    *gw_out = gw;
    for (i = 0; i < g_ngcache; i++) {
        g = &g_gcache[i];
        if (g->fo == fo && g->c == c && g->remap1 == it->remap1 && g->palsum == it->palsum) return g->tex;
    }
    if (gw <= 0) return NULL;
    if (g_ngcache == 1024) { for (i = 0; i < g_ngcache; i++) SDL_DestroyTexture(g_gcache[i].tex); g_ngcache = 0; }
    src = calloc((size_t)gw * (size_t)fh, 4); dst = calloc((size_t)gw * (size_t)fh * 9, 4);
    if (!src || !dst) { free(src); free(dst); return NULL; }
    for (gy = 0; gy < fh; gy++)
        for (gx = 0; gx < gw; gx++) {
            size_t si = o + 4 + (size_t)gy * (size_t)gw + (size_t)gx;
            uint8_t v = si < (size_t)fo->len ? fo->d[si] : (uint8_t)key;
            if (v == key) continue;
            if (it->remap1 >= 0 && v == 1) v = (uint8_t)it->remap1;
            src[gy * gw + gx] = 0xff000000u | (uint32_t)it->pal[v][2] << 16 | (uint32_t)it->pal[v][1] << 8 | it->pal[v][0];
        }
    /* the Win9x shell's look (default): the bitmap font at its own size, one texel per font pixel, scaled with the
     * 640 x 480 screen by whole pixels - every glyph pixel the same size, as DirectDraw drew it (a 3x texture squeezed
     * into a 2x screen made uneven strokes). MW2_TEXT_SMOOTH=1: Scale3x and linear filtering */
    int smooth = getenv("MW2_TEXT_SMOOTH") != NULL, k3 = smooth ? 3 : 1;
    if (smooth) scale3x(src, gw, fh, dst);
    else memcpy(dst, src, (size_t)gw * (size_t)fh * 4);
    g = &g_gcache[g_ngcache];
    g->tex = SDL_CreateTexture(rd, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, gw * k3, fh * k3);
    if (g->tex) {
        SDL_UpdateTexture(g->tex, NULL, dst, gw * k3 * 4);
        SDL_SetTextureBlendMode(g->tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(g->tex, getenv("MW2_TEXT_SMOOTH") ? SDL_SCALEMODE_LINEAR : SHELL_SCALEMODE);
        g->fo = fo; g->c = c; g->remap1 = it->remap1; g->palsum = it->palsum; g->w = gw; g->h = fh;
        g_ngcache++;
    }
    free(src); free(dst);
    return g->tex;
}
/* the menu text as a vector font (user request: cleaner than the bitmap font scaled up by whole pixels): each string
 * in Liberation Sans Bold at the display's physical resolution, its cap height and top taken from the bitmap font's
 * 'H', fitted to the bitmap string's width (letter spacing added, or condensed when wider), in the bitmap font's main
 * ink colour. Strings with the fonts' special glyphs (arrows, < 32) keep the bitmap font. MW2_BITMAP_TEXT=1: the
 * original bitmap font throughout */
typedef struct { const font *fo; char t[96]; uint8_t rgb[3]; float ps; SDL_Texture *tex; int w, h; float dx, dy; } vec_entry;
static vec_entry g_vcache[256];
static int g_nvcache;
static void font_caps(const font *fo, int *top, int *cap)
{
    static const font *last; static int lt, lc;
    const char *probe = "HEI0";
    int k;
    if (fo == last) { *top = lt; *cap = lc; return; }
    *top = 0; *cap = fo->d[8];
    for (k = 0; probe[k]; k++) {
        int c = probe[k], fh = fo->d[8], key = fo->d[12], gw, x, y, y0 = -1, y1 = -1;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        if (o + 4 > (uint32_t)fo->len) continue;
        gw = fo->d[o] | fo->d[o + 1] << 8;
        for (y = 0; y < fh; y++)
            for (x = 0; x < gw; x++) {
                size_t si = o + 4 + (size_t)y * (size_t)gw + (size_t)x;
                if (si < (size_t)fo->len && fo->d[si] != key) { if (y0 < 0) y0 = y; y1 = y; }
            }
        if (y0 >= 0) { *top = y0; *cap = y1 - y0 + 1; break; }
    }
    last = fo; lt = *top; lc = *cap;
}
static int vec_text(SDL_Renderer *rd, const text_item *it)
{
    const font *fo = it->fo;
    float ps = 1.0f, tw, target, hs = 1.0f, track = 0.0f;
    int top, cap, i, n = (int)strlen(it->t), counts[256], best = -1, w, h, by;
    uint8_t rgb[3];
    vec_entry *e = NULL;
    if (!ttext_available() || getenv("MW2_BITMAP_TEXT") || n == 0) return 0;
    for (i = 0; i < n; i++) if ((unsigned char)it->t[i] < 32 || (unsigned char)it->t[i] > 126) return 0;
    ps = frame_scale(rd, 1);   /* the physical pixels per 640x480 unit */
    /* the ink colour: the most used palette index in the string's glyphs */
    memset(counts, 0, sizeof counts);
    for (i = 0; i < n; i++) {
        int c = (unsigned char)it->t[i], fh = fo->d[8], key = fo->d[12], gw, j;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        if (o + 4 > (uint32_t)fo->len) continue;
        gw = fo->d[o] | fo->d[o + 1] << 8;
        for (j = 0; j < gw * fh; j++) {
            size_t si = o + 4 + (size_t)j;
            int v;
            if (si >= (size_t)fo->len || fo->d[si] == key) continue;
            v = fo->d[si];
            if (it->remap1 >= 0 && v == 1) v = it->remap1;
            counts[v]++;
        }
    }
    for (i = 0; i < 256; i++) if (counts[i] && (best < 0 || counts[i] > counts[best])) best = i;
    if (best < 0) return 1;   /* spaces only */
    rgb[0] = it->pal[best][0]; rgb[1] = it->pal[best][1]; rgb[2] = it->pal[best][2];
    for (i = 0; i < g_nvcache; i++) {
        vec_entry *c = &g_vcache[i];
        if (c->fo == fo && c->ps == ps && !memcmp(c->rgb, rgb, 3) && !strcmp(c->t, it->t)) { e = c; break; }
    }
    if (!e) {
        uint8_t *img;
        uint32_t *rgba;
        font_caps(fo, &top, &cap);
        tw = ttext_width(it->t, (float)cap * ps, 1.0f);
        target = (float)text_width(fo, it->t) * ps;
        if (tw > target) { hs = target / tw; if (hs < 0.72f) hs = 0.72f; }
        else if (n > 1) track = (target - tw) / (float)n;
        if (track > (float)cap * ps * 0.6f) track = (float)cap * ps * 0.6f;
        if (!(img = ttext_render_track(it->t, (float)cap * ps, hs, track, &w, &h, &by))) return 0;
        if (g_nvcache == 256) { for (i = 0; i < g_nvcache; i++) SDL_DestroyTexture(g_vcache[i].tex); g_nvcache = 0; }
        e = &g_vcache[g_nvcache];
        e->tex = NULL;
        if ((rgba = malloc((size_t)w * (size_t)h * 4))) {
            for (i = 0; i < w * h; i++) rgba[i] = (uint32_t)img[i] << 24 | (uint32_t)rgb[2] << 16 | (uint32_t)rgb[1] << 8 | rgb[0];
            if ((e->tex = SDL_CreateTexture(rd, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h))) {
                SDL_UpdateTexture(e->tex, NULL, rgba, w * 4);
                SDL_SetTextureBlendMode(e->tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(e->tex, SDL_SCALEMODE_LINEAR);
            }
            free(rgba);
        }
        free(img);
        if (!e->tex) return 0;
        e->fo = fo; snprintf(e->t, sizeof e->t, "%s", it->t); memcpy(e->rgb, rgb, 3); e->ps = ps; e->w = w; e->h = h;
        e->dx = -1.0f / ps;                                         /* the renderer's 1-pixel left margin */
        e->dy = (float)top - ((float)by - (float)cap * ps) / ps;    /* its cap top on the bitmap font's */
        g_nvcache++;
    }
    {
        SDL_FRect dr = {(float)it->x + e->dx, (float)it->y + e->dy, (float)e->w / ps, (float)e->h / ps};
        SDL_RenderTexture(rd, e->tex, NULL, &dr);
    }
    return 1;
}
static void text_item_draw(SDL_Renderer *rd, const text_item *it)
{
    const char *t;
    float x = (float)it->x;
    int fh = it->fo->d[8];
    if (vec_text(rd, it)) return;
    for (t = it->t; *t; t++) {
        int gw = 4;
        SDL_Texture *tex = glyph_texture(rd, it, (unsigned char)*t & 127, &gw);
        if (tex) { SDL_FRect dr = {x, (float)it->y, (float)gw, (float)fh}; SDL_RenderTexture(rd, tex, NULL, &dr); }
        x += (float)gw;
    }
}
/* the 640x480 frame less the item's holes, as up to 32 rectangles; -1: no holes (drawn unclipped) */
static int hole_pieces(unsigned mask, SDL_Rect *pc)
{
    int n = 1, k;
    if (!mask) return -1;
    pc[0].x = 0; pc[0].y = 0; pc[0].w = W; pc[0].h = H;
    for (k = 0; k < g_nhole; k++) {
        SDL_Rect out[32];
        int m = 0, j;
        const SDL_Rect *h = &g_hole[k];
        if (!(mask & (1u << k))) continue;
        for (j = 0; j < n; j++) {
            const SDL_Rect *r = &pc[j];
            int ix0 = r->x > h->x ? r->x : h->x, iy0 = r->y > h->y ? r->y : h->y;
            int ix1 = r->x + r->w < h->x + h->w ? r->x + r->w : h->x + h->w, iy1 = r->y + r->h < h->y + h->h ? r->y + r->h : h->y + h->h;
            if (ix0 >= ix1 || iy0 >= iy1) { if (m < 32) out[m++] = *r; continue; }   /* untouched */
            if (iy0 > r->y && m < 32) { SDL_Rect a = {r->x, r->y, r->w, iy0 - r->y}; out[m++] = a; }                    /* above */
            if (iy1 < r->y + r->h && m < 32) { SDL_Rect a = {r->x, iy1, r->w, r->y + r->h - iy1}; out[m++] = a; }      /* below */
            if (ix0 > r->x && m < 32) { SDL_Rect a = {r->x, iy0, ix0 - r->x, iy1 - iy0}; out[m++] = a; }               /* left */
            if (ix1 < r->x + r->w && m < 32) { SDL_Rect a = {ix1, iy0, r->x + r->w - ix1, iy1 - iy0}; out[m++] = a; }  /* right */
        }
        memcpy(pc, out, sizeof out[0] * (size_t)m);
        n = m;
    }
    return n;
}
static SDL_Window *g_win;
/* the shell's mouse pointer: DATABASE item 0x19 (entry 24, a 29 x 25 SHP; MW2SHELL GetDBItem(0x19) -> the MouseState's
 * cursor shape, drawn by the shell itself with its top-left on the pointer) in the screens' fixed grey ramp (palette
 * entries 1-14: 0xff down to 0x11 in steps of 0x11 in every shell picture). The port had shown the system's arrow */
static int g_cursor_off;   /* a cinematic playing: no pointer (the shell hides it over a movie and shows it again after -
                            * user report, 1.1.37: it stayed on the SMK videos) */
static void cursor_draw(SDL_Renderer *rd)
{
    static SDL_Texture *ct;
    static int tried, cw, ch;
    float wx, wy, lx, ly;
    if (g_cursor_off) return;
    if (!tried) {
        uint8_t *e = NULL;
        long n;
        shp_frame fr;
        tried = 1;
        n = shelldb_entry(&g_db, 24, &e);
        if (n > 0 && shp_decode(e, (size_t)n, 0, &fr) == 0) {
            uint8_t *rgba = calloc((size_t)fr.w * (size_t)fr.h, 4);
            int k;
            if (rgba) {
                for (k = 0; k < fr.w * fr.h; k++)
                    if (fr.mask[k]) {
                        const int ix = fr.pix[k], g = ix == 0 || ix >= 15 ? 0 : 0xff - (ix - 1) * 0x11;
                        rgba[k * 4] = rgba[k * 4 + 1] = rgba[k * 4 + 2] = (uint8_t)(ix == 8 ? 0x7f : g); rgba[k * 4 + 3] = 255;
                    }
                ct = SDL_CreateTexture(rd, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, fr.w, fr.h);
                if (ct) {
                    SDL_UpdateTexture(ct, NULL, rgba, fr.w * 4);
                    SDL_SetTextureBlendMode(ct, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureScaleMode(ct, SHELL_SCALEMODE);
                    cw = fr.w; ch = fr.h;
                    SDL_HideCursor();
                }
                free(rgba);
            }
            shp_frame_free(&fr);
        }
        free(e);
    }
    if (!ct || !g_win || !(SDL_GetWindowFlags(g_win) & SDL_WINDOW_MOUSE_FOCUS)) return;
#if !defined(MW2_SDL2) && !defined(MW2_CLASSIC_MAC)   /* (SDL3 only: the legacy and Classic Mac builds have no mouse rect) */
    {   /* full screen: the pointer kept on the picture (it went behind the black bars beside it - user report, 1920 x 1080) */
        static SDL_Rect last;
        SDL_Rect want = {0, 0, 0, 0};
        if (SDL_GetWindowFlags(g_win) & SDL_WINDOW_FULLSCREEN) {
            SDL_FRect pr;
            int ww = 0, wh = 0, pw = 0, ph = 0;
            SDL_GetWindowSize(g_win, &ww, &wh);
            SDL_GetWindowSizeInPixels(g_win, &pw, &ph);
            if (SDL_GetRenderLogicalPresentationRect(rd, &pr) && pw > 0 && ph > 0) {
                const float sx = (float)ww / (float)pw, sy = (float)wh / (float)ph;
                want.x = (int)ceilf(pr.x * sx); want.y = (int)ceilf(pr.y * sy);
                want.w = (int)floorf(pr.w * sx); want.h = (int)floorf(pr.h * sy);
            }
        }
        if (memcmp(&want, &last, sizeof want) != 0) { SDL_SetWindowMouseRect(g_win, want.w > 0 ? &want : NULL); last = want; }
    }
#endif
    SDL_GetMouseState(&wx, &wy);
    SDL_RenderCoordinatesFromWindow(rd, wx, wy, &lx, &ly);
    if (lx < 0) lx = 0;
    if (ly < 0) ly = 0;
    if (lx > W - 1) lx = W - 1;
    if (ly > H - 1) ly = H - 1;
    {
        SDL_FRect d = {floorf(lx), floorf(ly), (float)cw, (float)ch};
        SDL_RenderTexture(rd, ct, NULL, &d);
    }
}

static void text_layer_draw(SDL_Renderer *rd)
{
    int i;
    static int grab_frames = -1;
    if (grab_frames < 0) grab_frames = mw2_development_env("MW2_SHELL_GRAB_FRAMES") ? atoi(mw2_development_env("MW2_SHELL_GRAB_FRAMES")) : 0;
    for (i = 0; i < g_ntext; i++) {
        SDL_Rect pc[32];
        int np = hole_pieces(g_text[i].hole, pc), k;
        if (np < 0) { text_item_draw(rd, &g_text[i]); continue; }
        for (k = 0; k < np; k++) { SDL_SetRenderClipRect(rd, &pc[k]); text_item_draw(rd, &g_text[i]); }
        SDL_SetRenderClipRect(rd, NULL);
    }
    for (i = 0; i < g_ntt; i++) {
        SDL_Rect pc[32];
        int np = hole_pieces(g_tt[i].hole, pc), k;
        if (np < 0) { tt_draw(rd, &g_tt[i]); continue; }
        for (k = 0; k < np; k++) { SDL_SetRenderClipRect(rd, &pc[k]); tt_draw(rd, &g_tt[i]); }
        SDL_SetRenderClipRect(rd, NULL);
    }
    cursor_draw(rd);
    if (grab_frames > 0 && --grab_frames == 0 && mw2_development_env("MW2_SHELL_GRAB")) {   /* tests: the rendered window, full resolution */
        SDL_Surface *got = SDL_RenderReadPixels(rd, NULL);   /* SDL3: the whole output, as a surface */
        SDL_Surface *rgb = got ? SDL_ConvertSurface(got, SDL_PIXELFORMAT_RGB24) : NULL;
        if (rgb) {
            FILE *o = fopen(mw2_development_env("MW2_SHELL_GRAB"), "wb");
            if (o) {
                int y;
                fprintf(o, "P6\n%d %d\n255\n", rgb->w, rgb->h);
                for (y = 0; y < rgb->h; y++) fwrite((const uint8_t *)rgb->pixels + (size_t)y * (size_t)rgb->pitch, 1, (size_t)rgb->w * 3, o);
                fclose(o);
            }
        }
        SDL_DestroySurface(rgb);
        SDL_DestroySurface(got);
        exit(0);
    }
}

/* ---- images ---- */
static shell_image g_bg; static int g_bg_entry = -999;
static uint8_t g_bg_rgb[W * H * 3];
static void load_bg(int entry)
{
    uint8_t *e;
    long n;
    if (entry == g_bg_entry) return;
    shell_image_free(&g_bg);
    g_bg_entry = entry;
    if (entry >= 0) {
        n = shelldb_entry(&g_db, entry, &e);
        if (n > 0) shell_pcx(e, (size_t)n, &g_bg, NULL);
        free(e);
    }
    if (g_bg.pix) {
        int i, count = g_bg.w * g_bg.h;
        if (count > W * H) count = W * H;
        for (i = 0; i < count; i++) memcpy(g_bg_rgb + (size_t)i * 3, g_bg.pal[g_bg.pix[i]], 3);
        memset(g_bg_rgb + (size_t)count * 3, 0, sizeof g_bg_rgb - (size_t)count * 3);
    } else memset(g_bg_rgb, 0, sizeof g_bg_rgb);
}
static void draw_bg(void)
{
    text_layer_clear();
    memcpy(g_fb, g_bg_rgb, sizeof g_fb);
}
static smk *open_smk(const char *name)
{
    char path[64];
    uint8_t *data;
    size_t len;
    snprintf(path, sizeof path, "SMK/%s.SMK", name);
    if (dp_read_file(path, &data, &len) != 0) return NULL;
    return smk_open_owned(data, len);
}
static void blit_smk(smk *s, int x, int y)
{
    int w = smk_width(s), h = smk_height(s);
    const uint8_t *px = smk_pixels(s);
    const uint8_t (*pal)[3] = smk_palette(s);
    int left = x < 0 ? -x : 0, top = y < 0 ? -y : 0;
    int right = x + w > W ? W - x : w, bottom = y + h > H ? H - y : h;
    if (right <= left || bottom <= top) return;
    for (int j = top; j < bottom; j++) {
        const uint8_t *src = px + (size_t)j * w + left;
        uint8_t *dst = g_fb + ((size_t)(y + j) * W + x + left) * 3;
        for (int i = left; i < right; i++, dst += 3) {
            const uint8_t *rgb = pal[*src++];
            dst[0] = rgb[0]; dst[1] = rgb[1]; dst[2] = rgb[2];
        }
    }
}

#ifdef MW2_CLASSIC_MAC
static void shell_upload_region(SDL_Texture *tx, SDL_Rect area)
{
    if (area.x < 0) { area.w += area.x; area.x = 0; }
    if (area.y < 0) { area.h += area.y; area.y = 0; }
    if (area.w > W - area.x) area.w = W - area.x;
    if (area.h > H - area.y) area.h = H - area.y;
    if (area.w > 0 && area.h > 0)
        SDL_UpdateTexture(tx, &area, g_fb + (area.y * W + area.x) * 3, W * 3);
}

static void include_smk_rect(SDL_Rect *area, smk *s, int x, int y)
{
    int right = x + smk_width(s), bottom = y + smk_height(s);
    if (area->w && area->h) {
        if (right < area->x + area->w) right = area->x + area->w;
        if (bottom < area->y + area->h) bottom = area->y + area->h;
        if (x > area->x) x = area->x;
        if (y > area->y) y = area->y;
    }
    *area = (SDL_Rect){x, y, right - x, bottom - y};
}
#endif

/* ---- a screen "clip" (FUN_000399b0): a Smacker video, or a still SHP (the Instant Action context's buttons,
 * WIABKG1 / WIASTAR / WIACN ..., flags 4 / 0x24), drawn at its hotspot */
typedef struct { smk *s; uint8_t *shp; size_t len; shp_frame fr; int have_fr; } clip;
/* the palette stills are drawn in: the screen's 8-bit palette, i.e. the background's as overwritten by the playing
 * Smacker clip (the grid sets the entries the IA buttons' fill uses) - NULL = the background's */
static const uint8_t (*g_clip_pal)[3];
static clip *clip_open(const char *name)
{
    clip *c = calloc(1, sizeof *c);
    char dn[64];
    if (!c || !name) { free(c); return NULL; }
    if ((c->s = open_smk(name))) return c;
    snprintf(dn, sizeof dn, "SMK\\%s.SHP", name);
    if (dp_read_file(dn, &c->shp, &c->len) == 0 && shp_decode(c->shp, c->len, 0, &c->fr) == 0) c->have_fr = 1;
    if (!c->have_fr) { free(c->shp); free(c); return NULL; }
    return c;
}
static void clip_next(clip *c) { if (c && c->s) smk_next(c->s); }
static void clip_blit(clip *c, int x, int y)
{
    int px, py, X, Y;
    if (!c) return;
    if (c->s) { blit_smk(c->s, x, y); return; }
    for (Y = 0; Y < c->fr.h; Y++)
        for (X = 0; X < c->fr.w; X++) {
            px = x + c->fr.left + X; py = y + c->fr.top + Y;
            if (!c->fr.mask[Y * c->fr.w + X] || px < 0 || py < 0 || px >= W || py >= H) continue;
            memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, (g_clip_pal ? g_clip_pal : (const uint8_t (*)[3])g_bg.pal)[c->fr.pix[Y * c->fr.w + X]], 3);
        }
}
static void clip_close(clip *c)
{
    if (!c) return;
    if (c->s) smk_close(c->s);
    if (c->have_fr) shp_frame_free(&c->fr);
    free(c->shp);
    free(c);
}
/* screen contexts: clan 0 Wolf, 1 Jade Falcon, 2 / 3 Instant Action friendly / enemy star (context 2 visuals) */
#define CTX(c) ((c) >= 2 ? 2 : (c))

/* ---- the shell's sound objects (MW2SHELL FUN_0003a340 make, 0x3a6e0 volume 0-127, 0x3a560 play, 0x3a400 stop): DATABASE
 * WAVs by the getter's 1-based index (entry = index - 1). Each object is one sample handle: playing it again restarts it.
 * Buttons (made at start-up, 0x36c1e): 0x65 and 0x66 at volume 0x32; the Mech Lab's chassis voices (the chassis table
 * 0x8367c +0x10, e.g. 0x55 "Firemoth") at 0x28; CUSTOMIZE's location pick 0x50 at 0x28 (0x2fb20 / 0x2fb50). */
typedef struct { uint8_t *wav; const uint8_t *pcm; int len, rate; } shell_snd;
static shell_snd g_snd[160];
/* the WAV's samples, loaded once; 0 when the DATABASE has no such entry (the Windows 95 edition's DATABASE.MW2 adds
 * 0x68 and 0x69 to the DOS one's 103) */
static shell_snd *shell_sound_load(int index)
{
    shell_snd *z;
    long n, i;
    if (index <= 0 || index > 160) return NULL;
    z = &g_snd[index - 1];
    if (!z->wav) {
        n = shelldb_entry(&g_db, index - 1, &z->wav);
        z->rate = 11025;
        for (i = 12; z->wav && i + 8 <= n; ) {   /* the chunks: fmt (the rate - not always at byte 24: the Windows 95
                                                  * edition's 0x68 / 0x69 carry a LIST chunk first), then data */
            uint32_t cl = z->wav[i + 4] | z->wav[i + 5] << 8 | z->wav[i + 6] << 16 | (uint32_t)z->wav[i + 7] << 24;
            if (!memcmp(z->wav + i, "fmt ", 4) && i + 14 <= n) z->rate = z->wav[i + 12] | z->wav[i + 13] << 8;
            if (!memcmp(z->wav + i, "data", 4)) {
                z->pcm = z->wav + i + 8;
                z->len = (int)(cl < (uint32_t)(n - i - 8) ? cl : (uint32_t)(n - i - 8));
                break;
            }
            i += 8 + (long)cl + (cl & 1);
        }
    }
    return z->pcm && z->len > 0 && z->rate > 0 ? z : NULL;
}
static void shell_sound_play(int index, int vol, int loop)
{
    shell_snd *z;
    if (!g_sfx || !(z = shell_sound_load(index))) return;
    sfx_stop_pcm(g_sfx, z->pcm);
    sfx_play_pcm(g_sfx, z->pcm, z->len, z->rate, (float)vol / 127.0f, loop);
}
static void shell_sound(int index, int vol) { shell_sound_play(index, vol, 0); }
static int shell_speech(int index, int vol)
{
    const shell_snd *z = g_sfx ? shell_sound_load(index) : NULL;
    if (!z) return -1;
    sfx_stop_pcm(g_sfx, z->pcm);
    return sfx_play_pcm_voice(g_sfx, z->pcm, z->len, z->rate, (float)vol / 127.0f);
}
static void shell_sound_stop(int index) { if (index > 0 && index <= 160 && g_sfx && g_snd[index - 1].pcm) sfx_stop_pcm(g_sfx, g_snd[index - 1].pcm); }
static shell_snd *g_amb;
static float g_amb_level;
static unsigned char *g_clip_loop, *g_clip_pcm;

static void clip_sound_stop(void)
{
    sfx_stop_pcm(g_sfx, g_clip_pcm);
    free(g_clip_pcm);
    g_clip_pcm = NULL;
}

static void play_ambient_vol(int entry, int vol)
{
    sfx_stop_loops(g_sfx);
    g_amb = entry >= 0 && g_sfx ? shell_sound_load(entry + 1) : NULL;
    if (!g_amb) return;
    g_amb_level = (float)vol / 127.0f;
    sfx_play_pcm(g_sfx, g_amb->pcm, g_amb->len, g_amb->rate, g_amb_level, 1);
}

static void play_ambient(int entry) { play_ambient_vol(entry, 0x1e); }

/* DOS shell 0x2a4ad starts at volume 5 and advances one unit every 500 menu polls.
 * That took 18–19 ms per step in DOSBox at 45,000 cycles with the title visible. */
static void title_fade(Uint64 elapsed)
{
    unsigned level = 5 + (unsigned)((elapsed * 109) / 2000);
    float gain = (float)(level < 30 ? level : 30) / 127.0f;
    if (!g_amb || gain == g_amb_level) return;
    g_amb_level = gain;
    sfx_pcm_level(g_sfx, g_amb->pcm, gain, 0.0f);
}

/* the Mech Lab's chassis voices, in the lab's chassis order (0x8367c + 0x10; -1 none) */
static const int LAB_VOICE[18] = {0x55, 0x59, 0x58, 0x5c, 0x5e, 0x5a, 0x57, 0x5d, 0x5f, 0x60, 0x56, 0x61, 0x5b, 0x62, 0x53, 0x54, -1, 0x63};

/* ---- the port's movie looks (mw2port.cfg videos= / video_fit=, Combat Variables' FMV rows) - a PORT PRESENTATION OPTION,
 * not the original's behaviour: the original shows its 320x200 cinematics in plain pixels, which ORIGINAL with the 4:3
 * fit keeps exactly (the 640x480 frame below, unchanged). The other looks (src/vidfx.c, from the Mercenaries fork of this
 * port) and the FILL / STRETCH fits draw the movie at the window's real pixel size (the window asks for high pixel
 * density: Retina / 4K pixels) - scanlines and the CRT's aperture grille need real pixels, not an upscaled 640x480.
 * Only the full-screen cinematics (a source of at most 320x200: MINTRO, MWOLAND / MJFLAND, MEND / MEND2) take them; the
 * 640x480 registration clip (AxxRGSTR) and the briefing-room clip (AxxBRIEF) are menu art handing over to a menu screen,
 * and every clip inside a menu screen is drawn into the 640x480 art: those stay as they are. The picture is 4:3 (as the
 * 640x480 frame shows it): 4:3 the largest 4:3 box in the window (black bars), FILL the smallest covering it (cropped),
 * STRETCH the whole window. */
typedef struct { int x, y, w, h; } movie_rect;
static movie_rect movie_fit_rect(int fit, int w, int h)
{
    movie_rect d;
    double dw = w, dh = h;
    if (fit != PORTCFG_FIT_STRETCH) {
        /* 4:3: limited by the narrower side; FILL: by the wider one */
        int by_height = fit == PORTCFG_FIT_FILL ? (double)w * 3.0 < (double)h * 4.0 : (double)w * 3.0 > (double)h * 4.0;
        if (by_height) { dh = h; dw = (double)h * 4.0 / 3.0; } else { dw = w; dh = (double)w * 3.0 / 4.0; }
    }
    d.w = (int)lround(dw); d.h = (int)lround(dh);
    if (d.w < 1) d.w = 1;
    if (d.h < 1) d.h = 1;
    d.x = (w - d.w) / 2; d.y = (h - d.h) / 2;
    return d;
}
/* the movie's look and fit for this clip (-1: the original 640x480 frame) */
static int movie_look(const smk *s, int *fit)
{
    int look = g_cfg.videos > 0 && g_cfg.videos < PORTCFG_VID_COUNT ? g_cfg.videos : PORTCFG_VID_ORIGINAL;
    *fit = g_cfg.video_fit > 0 && g_cfg.video_fit < PORTCFG_FIT_COUNT ? g_cfg.video_fit : PORTCFG_FIT_43;
    if (smk_width(s) > 320 || smk_height(s) > 200) return -1;   /* menu-art clips: as before */
    if (look == PORTCFG_VID_ORIGINAL && *fit == PORTCFG_FIT_43) return -1;   /* the default: exactly as before */
    return look;   /* (PORTCFG_VID_* = VIDFX_*) */
}
/* output rows y0 .. y1-1 of the prepared frame into out (row y0 first), in bands on the CPU's cores (SDL threads; the
 * calling thread draws the first band) */
typedef struct { vidfx *v; uint8_t *out; int pitch, y0, y1, r; } movie_band;
static int SDLCALL movie_band_run(void *p) { movie_band *b = p; b->r = vidfx_rows(b->v, b->out, b->pitch, b->y0, b->y1); return b->r; }
static int movie_rows(vidfx *v, uint8_t *out, int pitch, int y0, int y1)
{
    enum { MAXB = 16 };
    movie_band b[MAXB];
    SDL_Thread *th[MAXB];
    int n = SDL_GetNumLogicalCPUCores(), i, r = 0;
    if (mw2_development_env("MW2_SHELL_MOVIE_THREADS")) n = atoi(mw2_development_env("MW2_SHELL_MOVIE_THREADS"));   /* TEST ONLY: the band count */
    n = n < 1 ? 1 : n > MAXB ? MAXB : n;
    if (y1 - y0 < 64 * n) n = (y1 - y0) / 64 > 0 ? (y1 - y0) / 64 : 1;
    for (i = 0; i < n; i++) {
        int a = y0 + (int)((long long)(y1 - y0) * i / n), z = y0 + (int)((long long)(y1 - y0) * (i + 1) / n);
        b[i].v = v; b[i].out = out + (size_t)(a - y0) * (size_t)pitch; b[i].pitch = pitch; b[i].y0 = a; b[i].y1 = z; b[i].r = 0;
        th[i] = i ? SDL_CreateThread(movie_band_run, "movie", &b[i]) : NULL;
        if (i && !th[i]) movie_band_run(&b[i]);   /* no thread: drawn here */
    }
    movie_band_run(&b[0]);
    for (i = 0; i < n; i++) { if (th[i]) SDL_WaitThread(th[i], NULL); if (b[i].r) r = -1; }
    return r;
}
/* one movie frame in a look, at a w x h window's pixels: *d the fitted picture's place in the window; the picture drawn
 * at its size times sc (1: the window's pixels; less when the CPU can't keep up, movie_present - the GPU then scales it
 * up), *iw x *ih; its visible rows ya .. yb-1 (of the ih) into buf (iw wide, row ya first). Returns 0, or -1 (the
 * picture is smaller than the movie, or no memory: the caller shows the original frame). buf NULL: the sizes only */
static vidfx *g_vfx;
static int movie_frame(const smk *s, int look, int fit, int w, int h, double sc, movie_rect *d, int *iw, int *ih, int *ya, int *yb,
                       uint8_t *buf, int pitch)
{
    int sw = smk_width(s), sh = smk_height(s);
    *d = movie_fit_rect(fit, w, h);
    *iw = sc < 1.0 ? (int)lround(d->w * sc) : d->w; *ih = sc < 1.0 ? (int)lround(d->h * sc) : d->h;
    if (*iw < sw) *iw = sw;
    if (*ih < sh) *ih = sh;
    /* the rows inside the window (FILL crops): the picture's rows over -d.y .. h - d.y, in the internal size */
    *ya = d->y < 0 ? (int)((long long)(-d->y) * *ih / d->h) : 0;
    *yb = d->y + d->h > h ? (int)(((long long)(h - d->y) * *ih + d->h - 1) / d->h) : *ih;
    if (d->w < sw || d->h < sh || d->w > 8192 || d->h > 8192 || *yb <= *ya) return -1;
    if (!g_vfx && !(g_vfx = vidfx_new())) return -1;
    if (!buf) return 0;
    if (vidfx_prepare(g_vfx, look, smk_pixels(s), sw, sh, smk_palette(s), *iw, *ih) != 0) return -1;
    return movie_rows(g_vfx, buf, pitch, *ya, *yb);
}
/* the frame through the renderer at the output's real pixels: the picture's texture (*mtx, recreated when its size
 * changes) drawn with the 640x480 logical presentation off, then the presentation restored for the text layer. *sc: the
 * picture's scale - stepped down (x 3/4, to 1/2 at least) for the rest of the movie when drawing it has taken more than
 * 60 % of the movie's frame time twice running (a slow CPU at 4K: the GPU scales the smaller picture up, smoothly) */
typedef struct { double sc; int slow; } movie_pace;
static int movie_present(SDL_Renderer *rd, const smk *s, int look, int fit, SDL_Texture **mtx, movie_pace *mp)
{
    int w = 0, h = 0, iw, ih, ya, yb, pitch, lw = 0, lh = 0, tw = 0, th2 = 0, r;
    void *px;
    movie_rect d;
    SDL_FRect dst;
    SDL_RendererLogicalPresentation lm = SDL_LOGICAL_PRESENTATION_DISABLED;
    Uint64 t0;
    double ms;
    if (!SDL_GetRenderOutputSize(rd, &w, &h) || w <= 0 || h <= 0) return -1;
    if (movie_frame(s, look, fit, w, h, mp->sc, &d, &iw, &ih, &ya, &yb, NULL, 0) != 0) return -1;
    if (*mtx) { float fw, fh; SDL_GetTextureSize(*mtx, &fw, &fh); tw = (int)fw; th2 = (int)fh; }
    if (!*mtx || tw != iw || th2 != yb - ya) {
        if (*mtx) SDL_DestroyTexture(*mtx);
        if (!(*mtx = SDL_CreateTexture(rd, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, iw, yb - ya))) return -1;
        SDL_SetTextureScaleMode(*mtx, iw == d.w && ih == d.h ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);   /* 1:1, or scaled up */
    }
    if (!SDL_LockTexture(*mtx, NULL, &px, &pitch)) return -1;
    t0 = SDL_GetPerformanceCounter();
    r = movie_frame(s, look, fit, w, h, mp->sc, &d, &iw, &ih, &ya, &yb, px, pitch);
    ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    SDL_UnlockTexture(*mtx);
    if (r != 0) return -1;
    if (mw2_development_env("MW2_SHELL_MOVIE_LOG"))   /* TEST ONLY */
        fprintf(stderr, "movie: look %s fit %s window %dx%d picture %d,%d %dx%d drawn %dx%d rows %d-%d: %.1f ms\n", PORTCFG_VID_NAME[look],
                PORTCFG_FIT_NAME[fit], w, h, d.x, d.y, d.w, d.h, iw, ih, ya, yb, ms);
    if (ms > 0.6 * smk_frame_ms(s) && mp->sc > 0.5) { if (++mp->slow >= 2) { mp->sc = mp->sc * 0.75 < 0.5 ? 0.5 : mp->sc * 0.75; mp->slow = 0; } }
    else mp->slow = 0;
    SDL_GetRenderLogicalPresentation(rd, &lw, &lh, &lm);
    SDL_SetRenderLogicalPresentation(rd, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_RenderClear(rd);
    dst.x = (float)d.x; dst.w = (float)d.w;
    dst.y = (float)d.y + (float)ya * (float)d.h / (float)ih; dst.h = (float)(yb - ya) * (float)d.h / (float)ih;
    SDL_RenderTexture(rd, *mtx, NULL, &dst);
    SDL_SetRenderLogicalPresentation(rd, lw, lh, lm);
    text_layer_draw(rd);
    SDL_RenderPresent(rd);
    return 0;
}
/* TEST ONLY (MW2_SHELL_MOVIE_OUT=WxH with MW2_SHELL_MOVIE_SHOT=file.ppm): the frame as a W x H window would show it
 * (black around the picture; the original look with the 4:3 fit: the 640x480 frame whole-pixel scaled and centred, as
 * the renderer's logical presentation draws it); MW2_SHELL_MOVIE_LOG: the geometry and the time the look took */
static void movie_test_shot(const smk *s)
{
    const char *o = mw2_development_env("MW2_SHELL_MOVIE_OUT"), *shot = mw2_development_env("MW2_SHELL_MOVIE_SHOT");
    int w = 0, h = 0, fit, look = movie_look(s, &fit), ya = 0, yb = 0, y, x, iw, ih;
    movie_rect d;
    uint8_t *win, *pic = NULL;
    Uint64 t0, t1;
    FILE *f;
    if (!o || !shot || sscanf(o, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0 || w > 8192 || h > 8192) return;
    if (!(win = calloc((size_t)w * (size_t)h, 3))) return;
    t0 = SDL_GetPerformanceCounter();
    if (look >= 0 && movie_frame(s, look, fit, w, h, 1.0, &d, &iw, &ih, &ya, &yb, NULL, 0) == 0 && (pic = malloc((size_t)d.w * (size_t)(yb - ya) * 3))
        && movie_frame(s, look, fit, w, h, 1.0, &d, &iw, &ih, &ya, &yb, pic, d.w * 3) == 0) {
        t1 = SDL_GetPerformanceCounter();
        for (y = ya; y < yb; y++)
            for (x = 0; x < d.w; x++)
                if (d.x + x >= 0 && d.x + x < w) memcpy(win + ((size_t)(d.y + y) * (size_t)w + (size_t)(d.x + x)) * 3, pic + ((size_t)(y - ya) * (size_t)d.w + (size_t)x) * 3, 3);
    } else {   /* the original 640x480 frame, scaled by whole pixels (SDL_LOGICAL_PRESENTATION_INTEGER_SCALE) */
        int k = w / W < h / H ? w / W : h / H;
        if (k < 1) k = 1;
        look = -1;
        d.w = W * k; d.h = H * k; d.x = (w - d.w) / 2; d.y = (h - d.h) / 2; ya = 0; yb = d.h;
        for (y = 0; y < d.h; y++)
            for (x = 0; x < d.w; x++)
                if (d.x + x >= 0 && d.x + x < w && d.y + y >= 0 && d.y + y < h)
                    memcpy(win + ((size_t)(d.y + y) * (size_t)w + (size_t)(d.x + x)) * 3, g_fb + ((size_t)(y / k) * W + (size_t)(x / k)) * 3, 3);
        t1 = SDL_GetPerformanceCounter();
    }
    if (mw2_development_env("MW2_SHELL_MOVIE_LOG"))
        fprintf(stderr, "movie: look %s fit %s window %dx%d picture %d,%d %dx%d rows %d-%d: %.1f ms\n", look < 0 ? "frame640" : PORTCFG_VID_NAME[look],
                PORTCFG_FIT_NAME[fit], w, h, d.x, d.y, d.w, d.h, ya, yb, (double)(t1 - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency());
    if ((f = fopen(shot, "wb"))) { fprintf(f, "P6\n%d %d\n255\n", w, h); fwrite(win, 1, (size_t)w * (size_t)h * 3, f); fclose(f); }
    free(pic); free(win);
}

/* ---- full-screen cinematic (320x200 scaled to 640x480; the port's movie looks above) ---- */
static void play_cinematic(SDL_Renderer *rd, SDL_Texture *tx, const char *name, int headless)
{
    smk *s = NULL;
#ifdef MW2_CLASSIC_MAC
    SDL_Texture *raw = NULL;
    int16_t *sound_frame = NULL;
    size_t sound_capacity = 0, sound_written = 0, sound_length = 0;
    int sound_rate = 0, sound_started = 0;
    uint8_t *rgb = NULL;
    if (!headless) {
        char path[64];
        snprintf(path, sizeof path, "SMK/%s.SMK", name);
        s = smk_open_stream(dp_fopen(path, "rb"));
    }
#endif
    if (!s) s = open_smk(name);
    int f, n, last = -1;
    unsigned char *snd = NULL;
    Uint64 t0;
    int fit, look;
    SDL_Texture *mtx = NULL;   /* the movie looks' picture */
    movie_pace mp = {1.0, 0};
    if (mw2_development_env("MW2_SHELL_MOVIE_SCALE")) mp.sc = atof(mw2_development_env("MW2_SHELL_MOVIE_SCALE"));   /* TEST ONLY: the picture's starting scale */
    if (!s) return;
    g_cursor_off = 1;
    text_layer_clear();   /* the screen's queued text (e.g. the hovered hotspot's label) is not part of the movie */
    look = movie_look(s, &fit);
    n = headless ? 3 : smk_frames(s);
    if (headless && mw2_development_env("MW2_SHELL_MOVIE_FRAME")) n = atoi(mw2_development_env("MW2_SHELL_MOVIE_FRAME"));   /* TEST ONLY: frames decoded */
#ifdef MW2_CLASSIC_MAC
    if (!headless) {
        int w = smk_width(s), h = smk_height(s);
        raw = SDL_CreateTexture(rd, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, w, h);
        if (raw) {
            SDL_SetTextureScaleMode(raw, SDL_SCALEMODE_NEAREST);
            rgb = malloc((size_t)w * h * 3);
        }
        sound_rate = smk_audio_rate(s);
        double samples = sound_rate * (2.0 + n * smk_frame_ms(s) / 1000.0);
        if (g_sfx && samples > 0 && samples <= 32 * 1024 * 1024) {
            sound_length = (size_t)samples;
            snd = malloc(sound_length);
            if (snd) memset(snd, 128, sound_length);
        }
    }
#else
    {   /* the clip's sound (audio track 0), mixed as one 8-bit voice; the frames then follow the clock */
        int16_t *a = NULL;
        size_t ns = 0;
        int rate = 0, ch = 1;
        if (!headless && smk_audio(s, &a, &ns, &rate, &ch) == 0 && ns > 0 && (snd = malloc(ns / (size_t)ch + 1))) {
            size_t i;
            for (i = 0; i < ns / (size_t)ch; i++) {
                int v = ch == 2 ? ((int)a[2 * i] + (int)a[2 * i + 1]) / 2 : a[i];
                snd[i] = (unsigned char)((v >> 8) + 128);
            }
            sfx_play_pcm(g_sfx, snd, (int)(ns / (size_t)ch), rate, 1.0f, 0);
        }
        free(a);
        if (mw2_development_env("MW2_SMK_TRACE")) fprintf(stderr, "cinematic %s: %d frames, audio %zu samples at %d Hz, %d channel(s)\n", name, smk_frames(s), ns, rate, ch);
    }
#endif
    t0 = SDL_GetTicks();
    for (f = 0; f < n; f++) {
        int x, y, sw = smk_width(s), sh = smk_height(s);
        SDL_Event e;
        int skip = 0;
        if (smk_next(s) < 0) break;
#ifdef MW2_CLASSIC_MAC
        if (snd) {
            int channels = 1;
            size_t count = smk_current_audio(s, &sound_frame, &sound_capacity, &channels);
            count /= (size_t)channels;
            if (count > sound_length - sound_written) count = sound_length - sound_written;
            for (size_t i = 0; i < count; i++) {
                int v = channels == 2 ? (sound_frame[2 * i] + sound_frame[2 * i + 1]) / 2 : sound_frame[i];
                snd[sound_written++] = (unsigned char)((v >> 8) + 128);
            }
            if (sound_written && !sound_started) {
                sfx_play_pcm(g_sfx, snd, (int)sound_length, sound_rate, 1.0f, 0);
                sound_started = 1;
            }
        }
        if (f == 0) t0 = SDL_GetTicks();
#endif
        if (!headless) {   /* keep pace with the sound: drop frames when behind, wait when ahead */
            double due = (double)(f + 1) * smk_frame_ms(s);
            if ((double)(SDL_GetTicks() - t0) > due + 2.0 * smk_frame_ms(s) && f + 1 < n) continue;
        }
        last = f;
#ifdef MW2_CLASSIC_MAC
        if (headless || !rgb)
#endif
        {
            for (y = 0; y < H; y++)
                for (x = 0; x < W; x++) {
                    int sx = x * sw / W, sy = y * sh / H;
                    memcpy(g_fb + ((size_t)y * W + (size_t)x) * 3, smk_palette(s)[smk_pixels(s)[(size_t)sy * (size_t)sw + (size_t)sx]], 3);
                }
        }
        if (!headless) {
            Uint64 now;
            if (look < 0 || movie_present(rd, s, look, fit, &mtx, &mp) != 0) {
#ifdef MW2_CLASSIC_MAC
                if (rgb) {
                    const uint8_t *pixels = smk_pixels(s);
                    const uint8_t (*pal)[3] = smk_palette(s);
                    for (int i = 0; i < sw * sh; i++) memcpy(rgb + i * 3, pal[pixels[i]], 3);
                    SDL_UpdateTexture(raw, NULL, rgb, sw * 3);
                } else
#endif
                    SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
                SDL_RenderClear(rd);
#ifdef MW2_CLASSIC_MAC
                SDL_RenderTexture(rd, rgb ? raw : tx, NULL, NULL);
#else
                SDL_RenderTexture(rd, tx, NULL, NULL);
#endif
                text_layer_draw(rd);
                SDL_RenderPresent(rd);
            }
            while (shell_poll(&e)) if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_QUIT) skip = 1;
            if (skip) break;
            now = SDL_GetTicks() - t0;
            if ((double)now < (double)(f + 1) * smk_frame_ms(s)) SDL_Delay((Uint32)((double)(f + 1) * smk_frame_ms(s) - (double)now));
        }
    }
    (void)last;
    if (headless && mw2_development_env("MW2_SHELL_MOVIE_SHOT")) movie_test_shot(s);   /* TEST ONLY */
    if (headless && mw2_development_env("MW2_SHELL_MOVIE_RAW")) {   /* TEST ONLY: the source frame (the palette applied) */
        FILE *o = fopen(mw2_development_env("MW2_SHELL_MOVIE_RAW"), "wb");
        int i2;
        if (o) { fprintf(o, "P6\n%d %d\n255\n", smk_width(s), smk_height(s)); for (i2 = 0; i2 < smk_width(s) * smk_height(s); i2++) fwrite(smk_palette(s)[smk_pixels(s)[i2]], 1, 3, o); fclose(o); }
    }
    if (mtx) SDL_DestroyTexture(mtx);
#ifdef MW2_CLASSIC_MAC
    if (raw) SDL_DestroyTexture(raw);
    free(rgb);
    free(sound_frame);
#endif
    if (snd) { sfx_stop_pcm(g_sfx, snd); free(snd); }
    smk_close(s);
    g_cursor_off = 0;
}

static void play_entry(int entry, int screen);
static void apply_music(int screen, int clan)
{
    uint32_t v;
    int entry;
    if ((!g_bank && !g_mt32 && !g_sc55 && !g_use_builtin) || !g_sfx || screen < 0 || screen > 16 || clan < 0 || clan > 2) return;
    v = MUSIC[clan][screen];
    if (!v) return;
    if (v & 0x20000000) {   /* 0x35c4c / main loop 0x36700: the song closed and forgotten (0xa6380 = 0, 0xa6384 = 0) */
        sfx_lock(g_sfx);
        if ((g_song || g_msong || g_sc55_on) && mw2_development_env("MW2_SHELL_MUSICLOG")) fprintf(stderr, "music: stop (screen %d)\n", screen);   /* TEST ONLY */
        gus_song_close(g_song); g_song = NULL; mt32_song_close(g_msong); g_msong = NULL; SC55_STOP(); g_sc55_on = 0; g_song_entry = -1;
        sfx_unlock(g_sfx);
        return;
    }
    /* the song set by device (driver table 0x83e14): MT32MPU.MDI +24, ULTRA.MDI and MPU401.MDI (the SC-55) +32;
     * DATABASE index = number + that */
    entry = (int)(v & 0xffffff) + (g_mt32 ? 24 : GUS_MUSIC_OFFSET) - 1;
    sfx_lock(g_sfx);
    if (v & 0x10000000) { gus_song_close(g_song); g_song = NULL; mt32_song_close(g_msong); g_msong = NULL; SC55_STOP(); g_sc55_on = 0; g_song_entry = -1; }
    play_entry(entry, screen);
    sfx_unlock(g_sfx);
}

/* (under sfx_lock) the DATABASE entry's song on the open device, unless it is already playing */
static void play_entry(int entry, int screen)
{
    long n;
    if (entry != g_song_entry || (!g_song && !g_msong && !g_sc55_on)) {
        gus_song_close(g_song); g_song = NULL;
        mt32_song_close(g_msong); g_msong = NULL;
        if (g_sc55_on) { SC55_STOP(); g_sc55_on = 0; }
        free(g_song_data); g_song_data = NULL;
        n = shelldb_entry(&g_db, entry, &g_song_data);
        if (n > 0) {
#ifndef MW2_NO_SC55
            if (g_sc55) g_sc55_on = sc55_play(g_sc55, g_song_data, (size_t)n) == 0;
            else
#endif
#ifndef MW2_CLASSIC_MAC
            if (g_mt32) g_msong = mt32_song_open(g_mt32, g_song_data, (size_t)n);
            else
#endif
                g_song = GUS_OPEN(g_song_data, (size_t)n, sfx_rate(g_sfx));
        }
        g_song_entry = entry;
        g_song_len = n; g_song_rate = sfx_rate(g_sfx);
        if (mw2_development_env("MW2_SHELL_MUSICLOG")) fprintf(stderr, "music: start entry %d (screen %d)\n", entry, screen);   /* TEST ONLY */
    }
}

/* ---- the menu music's device (mw2port.cfg menu_music=, Combat Variables' MUSIC entry): the device menu_music= names if
 * its files are there, else the first present of the MT-32 (its ROMs in the game folder's mt32/, mt32= or MW2_MT32), the
 * SC-55 (ROM dumps in sc55/, sc55= or MW2_SC55; not in the legacy build) and Gravis UltraSound patches (ultrasnd= /
 * ULTRADIR / MW2_ULTRASND) - none asked for. g_mm_have: the devices whose files are here (a device that failed to open
 * is taken off) */
static int  g_mm_have[PORTCFG_MM_COUNT];
#ifndef MW2_CLASSIC_MAC
static const char *g_mm_mt32, *g_mm_sc55, *g_mm_gus;
static char g_mm_model[32];
static int mt32_files(const char *d)
{
    static const char *const C[] = {"MT32_CONTROL.ROM", "mt32_control.rom", "CM32L_CONTROL.ROM", "cm32l_control.rom"};
    static const char *const P[] = {"MT32_PCM.ROM", "mt32_pcm.rom", "CM32L_PCM.ROM", "cm32l_pcm.rom"};
    char b[1200];
    int i, c = 0, q = 0;
    FILE *f;
    for (i = 0; d && i < 4; i++) {
        snprintf(b, sizeof b, "%s/%s", d, C[i]); if ((f = fopen(b, "rb"))) { fclose(f); c = 1; }
        snprintf(b, sizeof b, "%s/%s", d, P[i]); if ((f = fopen(b, "rb"))) { fclose(f); q = 1; }
    }
    return c && q;
}
#endif
static void music_device_open(int pref, int startup)
{
#ifdef MW2_CLASSIC_MAC
    const char *music = getenv("MW2_MUSIC");
    (void)pref;
    if (startup && g_sfx && (!music || strcmp(music, "off") != 0) && qtmidi_open() == 0) {
        g_use_builtin = 1;
        sfx_set_music(g_sfx, music_cb, NULL);
    }
#else
    int dev, q;
    if (startup) {
        const char *mm = getenv("MW2_MENU_MUSIC");
        g_mm_mt32 = getenv("MW2_MT32"); g_mm_gus = getenv("MW2_ULTRASND"); g_mm_sc55 = getenv("MW2_SC55");
        if (mm) for (q = 0; q < PORTCFG_MM_COUNT; q++) if (strcmp(mm, PORTCFG_MM_NAME[q]) == 0) pref = q;
        if (!g_mm_mt32 && g_cfg.mt32[0]) g_mm_mt32 = g_cfg.mt32;
        if (!g_mm_sc55 && g_cfg.sc55[0]) g_mm_sc55 = g_cfg.sc55;
        if (!g_mm_gus && g_cfg.ultrasnd[0]) g_mm_gus = g_cfg.ultrasnd;
        if (!g_mm_gus) g_mm_gus = getenv("ULTRADIR");
        if (!g_mm_gus && getenv("ULTRASND") && strchr(getenv("ULTRASND"), '/')) g_mm_gus = getenv("ULTRASND");
        if (g_mm_mt32 && !mt32_files(g_mm_mt32)) fprintf(stderr, "mw2: no usable MT-32 ROMs in %s (MT32_CONTROL.ROM + MT32_PCM.ROM)\n", g_mm_mt32);
        g_mm_have[PORTCFG_MM_MT32] = g_mm_mt32 && mt32_files(g_mm_mt32);
#ifndef MW2_NO_SC55
        g_mm_have[PORTCFG_MM_SC55] = g_mm_sc55 && sc55_detect(g_mm_sc55, g_mm_model, sizeof g_mm_model) >= 0;   /* a complete ROM set */
#endif
        g_mm_have[PORTCFG_MM_GUS] = g_mm_gus != NULL;
        if (g_sfx) sfx_set_music(g_sfx, music_cb, NULL);
    }
    while (g_sfx && (dev = portcfg_menu_music(pref, g_mm_have)) != PORTCFG_MM_AUTO) {   /* the first that opens */
        if (dev == PORTCFG_MM_MT32 && (g_mt32 = mt32_open(g_mm_mt32, sfx_rate(g_sfx)))) break;
        if (dev == PORTCFG_MM_MT32) fprintf(stderr, "mw2: no usable MT-32 ROMs in %s (MT32_CONTROL.ROM + MT32_PCM.ROM)\n", g_mm_mt32);
#ifndef MW2_NO_SC55
        if (dev == PORTCFG_MM_SC55 && (g_sc55 = sc55_open(g_mm_sc55, sfx_rate(g_sfx)))) break;
        if (dev == PORTCFG_MM_SC55) fprintf(stderr, "mw2: the %s ROMs in %s could not be loaded\n", g_mm_model, g_mm_sc55);
#endif
        if (dev == PORTCFG_MM_GUS && (g_bank = gus_bank_open(g_mm_gus, 1024))) break;
        g_mm_have[dev] = 0;
    }
    if (pref != PORTCFG_MM_AUTO && !g_mm_have[pref])
        fprintf(stderr, "mw2: menu_music=%s: its files are not there%s - using the first device found\n", PORTCFG_MM_NAME[pref],
#ifdef MW2_NO_SC55
                pref == PORTCFG_MM_SC55 ? " (and the legacy build has no SC-55)" :
#endif
                "");
    if (MW2_DEVELOPMENT_LOGS) {
        if (startup) fprintf(stderr, "mw2: audio %s (%s), ", g_sfx ? "on" : "OFF - no audio device", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "none");
        else fprintf(stderr, "mw2: ");
        fprintf(stderr, "menu music %s%s%s%s%s%s\n", startup ? "" : "now ",
                g_mt32 ? "Roland MT-32 (ROMs from " : g_sc55 ? "Roland " : g_bank ? "Gravis UltraSound patches (" : "OFF - put the MT-32 ROMs (MT32_CONTROL.ROM, MT32_PCM.ROM) in the game folder's mt32/",
                g_sc55 ? g_mm_model : "", g_sc55 ? " (ROMs from " : "",
                g_mt32 ? g_mm_mt32 : g_sc55 ? g_mm_sc55 : g_bank ? g_mm_gus : "", g_mt32 || g_bank || g_sc55 ? ")" : "");
    }
#endif
}
/* a new menu_music= choice (Combat Variables, on leaving it): the song stopped, the device closed and the chosen one
 * opened, the song playing before started again on it (its number in the new device's set) */
static void music_switch(int pref)
{
    int num = -1;
    if (!g_sfx) return;
    sfx_lock(g_sfx);
    if (g_song_entry >= 0 && (g_song || g_msong || g_sc55_on)) num = g_song_entry + 1 - (g_mt32 ? 24 : GUS_MUSIC_OFFSET);
    gus_song_close(g_song); g_song = NULL; mt32_song_close(g_msong); g_msong = NULL; SC55_STOP(); g_sc55_on = 0; g_song_entry = -1;
#ifndef MW2_CLASSIC_MAC
    mt32_close(g_mt32); g_mt32 = NULL;
    gus_bank_close(g_bank); g_bank = NULL;
#endif
#ifndef MW2_NO_SC55
    sc55_close(g_sc55); g_sc55 = NULL;
#endif
    music_device_open(pref, 0);
    if (num > 0 && (g_mt32 || g_bank || g_sc55 || g_use_builtin)) play_entry(num + (g_mt32 ? 24 : GUS_MUSIC_OFFSET) - 1, -1);
    sfx_unlock(g_sfx);
}

/* back from a mission: the original's shell is a new process ("mw2shell sim", main 0x36700) that restores the saved
 * screen (MW2PRM.CFG, 0x374c0) and applies its music with nothing playing - so the screen's song starts again (training
 * 14: Wolf 0x26 / Falcon 0x29, Instant Action 7: 0x23, the roster 12: 0x24 / 0x27; the debriefing 3 has none: silent).
 * The port's shell stays up with the song closed for the mission (launch_*): the same call restarts it */
static void music_after_mission(int screen, int clan) { apply_music(screen, clan); }

/* ================= Instant Action: "Trials of Grievance" (screen 7, FUN_00029680) =================
 * Hotspots 0x7e8a4 (25), scenarios 0x7f2fc, planet videos 0x7f2a0, clan emblem videos 0x7f328,
 * mech list 0x8367c (code, file, name, tons), formations 0x7d470. Lists use font entry 25 with
 * colour 1 -> palette 0x22. */
typedef struct { int x0, y0, x1, y1, lx, ly; } rect7;
static const rect7 IA_HS[25] = {
    {209, 371, 420, 452, 0, 0}, {50, 445, 149, 469, 100, 450}, {238, 67, 400, 102, 239, 69},
    {13, 124, 103, 137, 29, 126}, {13, 138, 103, 151, 29, 140}, {13, 152, 103, 165, 29, 154}, {13, 181, 103, 194, 29, 183},
    {4, 124, 12, 137, 29, 126}, {4, 138, 12, 151, 29, 140}, {4, 152, 12, 165, 29, 154}, {4, 181, 12, 194, 29, 183},
    {13, 205, 160, 352, 0, 0}, {134, 122, 172, 166, 0, 0}, {134, 168, 172, 200, 0, 0},
    {481, 249, 572, 262, 498, 251}, {481, 263, 572, 276, 498, 265}, {481, 277, 572, 290, 498, 279}, {481, 306, 572, 319, 498, 308},
    {472, 249, 480, 262, 498, 251}, {472, 263, 480, 276, 498, 265}, {472, 277, 480, 290, 498, 279}, {472, 306, 480, 319, 498, 308},
    {482, 330, 629, 477, 0, 0}, {583, 247, 621, 291, 0, 0}, {583, 293, 621, 325, 0, 0},
};
static const char *const IA_SCEN[10] = {"jackscn1", "chedscn1", "edamscn1", "provscn1", "goudscn1", "colbscn1", "goatscn1", "whizscn1", "ricoscn1", "swisscn1"};
static const char *const IA_CLAN[6] = {"WIAWOLF", "WIAJF", "WIAGHOST", "WIASMOKE", "WIANOVA", "WIASTEEL"};
static const char *const IA_FORM[6] = {"Echelon Left", "Echelon Right", "Line Abreast", "Line Astern", "V-Form", "Wedge"};
typedef struct { const char *code, *file, *name; int tons; } mech_entry;
/* tons: the original table (0x8367c) lists the three easter-egg chassis at 100; the port uses their real MEK tonnage
 * (ELE00STD 1, TAR00STD 25, BTM00STD 85 - user request) */
static const mech_entry MECHS[18] = {
    {"frm", "firemoth", "Firemoth", 20}, {"ktf", "kitfox", "Kit Fox", 30}, {"jnr", "jenner", "Jenner IIC", 35},
    {"nva", "nova", "Nova", 50}, {"stm", "strmcrow", "Stormcrow", 55}, {"mdg", "maddog", "Mad Dog", 60},
    {"hlb", "hellbrgr", "Hellbringer", 65}, {"rfl", "rifleman", "Rifleman IIC", 65}, {"smn", "summoner", "Summoner", 70},
    {"tbr", "timbrwlf", "Timber Wolf", 75}, {"grg", "gargoyle", "Gargoyle", 80}, {"whm", "warhammr", "Warhammer IIC", 80},
    {"mrd", "marauder", "Marauder IIC", 85}, {"whk", "warhawk", "Warhawk", 85}, {"drw", "direwolf", "Dire Wolf", 100},
    {"ele", "elementl", "Elemental", 1}, {"tar", "tarantul", "Tarantula", 25}, {"btm", "bttlmstr", "Battle Master IIC", 85},
};
typedef struct { int scen, mech[2][3], form[2], clan[2], nmech; char loadout[2][3][9]; int tons[2], size[2], planet, loaded;
                 char text[3][64]; } ia_state;
/* nmech: the chassis Instant Action offers. The original (FUN_000295c0, MW2SHELL) offers the 15 clan 'Mechs unless the
 * pilot is named "Enzo" (18: + Elemental, Tarantula, Battle Master IIC), "Hobbes" (17) or "Calvin" (16) - an easter egg;
 * the port unlocks all 18 permanently (user request) */
static ia_state g_ia = {0, {{9, -1, -1}, {5, -1, -1}}, {0, 0}, {0, 1}, 18, {{""}}, {100, 100}, {3, 3}, 0, 0, {""}};

typedef struct { smk *s; int x, y; Uint64 last; int hold, once; char then[16]; } overlay;
static int g_from_screen = -1;   /* the screen before the current one */
/* main 0x36700's "registered this session" byte (esp+0x1e4): cleared at start-up (0x36e2f), by the main menu (case 8, 0x37048)
 * and on entering the roster (0x38425), set when the roster picks a pilot (0x385f1). The clan hall (FUN_0001dbe0, BL) with it
 * clear plays the registration clip (aworgstr / ajfrgstr) and goes to the roster (12), whose entry says "Register SibKo
 * identity" (DATABASE 0x51) - every time a clan is chosen from the main menu, not only with no pilot on file */
static int g_reg_session;
static int g_new_pilot;   /* the roster made a pilot this visit (Windows 95 MW2SHELL.DLL 0x10086efc) */
static int g_ia_ctx = 2;   /* the star the IA screen's MECH LAB / STAR CONFIG buttons opened: 2 friendly, 3 enemy */
static int g_lab_slot;
static void ov_set(overlay *o, const char *name, int x, int y)
{
    if (o->s) smk_close(o->s);
    o->s = name ? open_smk(name) : NULL; o->x = x; o->y = y; o->last = 0; o->hold = 0; o->once = 0; o->then[0] = 0;
    if (o->s) smk_next(o->s);
}
static void ov_draw(overlay *o, int headless)
{
    Uint64 now;
    if (!o->s) return;
    now = SDL_GetTicks();
    if (!o->hold && (headless || now - o->last >= (Uint64)smk_frame_ms(o->s))) {
        int fr = smk_next(o->s);
        o->last = now;
        if (o->once && fr == 0 && o->then[0]) {   /* the clip ended (it looped back): its follow-on clip (FUN_00039590) */
            char nm[16];
            int x = o->x, y = o->y;
            snprintf(nm, sizeof nm, "%s", o->then);
            ov_set(o, nm, x, y);
            if (!o->s) return;
        }
    }
    blit_smk(o->s, o->x, o->y);
}

/* ---- the scenario's record <first 4 letters>BRF2 (FUN_000291b0): SDSC x 2 = the friendly then the enemy lance
 * ({+0 ?, +4 tonnage limit, +8 ?, +12 star size, loadouts at +16 x 16}; FUN_0003ab50 / FUN_0003a8a0 fill the star
 * records 0x840dc / 0x8415c), PDSC = {planet 1-12, three text lines} drawn at (239, 69) every 12 lines; the planet
 * clip aplanNN (0x7f29c) plays once, then aplanNNc loops (0x7f2a0, when slot 0 has finished). SUPS is not used here. */
#define IA_FONT g_fthin
#define IA_INK 0x22
enum { IA_TEXT_X = 239, IA_TEXT_Y = 69 };
static int mech_index_of(const char *loadout);
static int mission_record(const char *scen, const char *suffix, prj_record *r);
static void ia_load_scenario(void)
{
    char rec[8];
    prj_record r;
    size_t o = 12;
    int side = 0, k;
    snprintf(rec, sizeof rec, "%.4s", IA_SCEN[g_ia.scen]);
    memset(g_ia.text, 0, sizeof g_ia.text);
    g_ia.planet = g_ia.scen;
    if (mission_record(rec, "BRF2", &r) != 0) return;
    while (o + 8 <= r.size) {
        uint32_t sz = r.data[o + 4] | r.data[o + 5] << 8 | r.data[o + 6] << 16 | (uint32_t)r.data[o + 7] << 24;
        const uint8_t *p = r.data + o + 8;
        uint32_t len = sz >= 8 ? sz - 8 : 0;
        if (sz < 8) break;
        if (memcmp(r.data + o, "SDSC", 4) == 0 && len >= 16 && side < 2) {
            int n = p[12] | p[13] << 8;                      /* FUN_0003ab50: capped at 3 */
            g_ia.tons[side] = p[4] | p[5] << 8;
            g_ia.size[side] = n < 1 ? 1 : n > 3 ? 3 : n;
            for (k = 0; k < 3; k++) {
                g_ia.mech[side][k] = -1; g_ia.loadout[side][k][0] = 0;
                if (k < n && 16 + (k + 1) * 16 <= (int)len) {
                    snprintf(g_ia.loadout[side][k], 9, "%.8s", (const char *)p + 16 + k * 16);
                    g_ia.mech[side][k] = mech_index_of(g_ia.loadout[side][k]);
                }
            }
            side++;
        } else if (memcmp(r.data + o, "PDSC", 4) == 0 && len >= 4) {
            int pl = (p[0] | p[1] << 8) - 1, line = 0;
            size_t q = 4, c = 0;
            g_ia.planet = pl < 0 || pl > 11 ? 0 : pl;          /* 0..11 */
            for (; q < len && line < 3; q++) {
                if (p[q] == '\n' || p[q] == 0 || c >= 63) { g_ia.text[line][c] = 0; line++; c = 0; if (!p[q]) break; continue; }
                if (p[q] >= 32) g_ia.text[line][c++] = (char)p[q];
            }
        }
        o += sz;
    }
    prj_record_free(&r);
    g_ia.loaded = 1;
}
static void ia_planet(overlay *o)
{
    char a[16], c[16];
    snprintf(a, sizeof a, "APLAN%02d", (g_ia.planet + 1) % 13);
    snprintf(c, sizeof c, "APLAN%02dC", (g_ia.planet + 1) % 13);
    ov_set(o, a, 414, 10);
    o->once = 1; snprintf(o->then, sizeof o->then, "%s", c);
    if (!o->s) { ov_set(o, c, 414, 10); o->once = 0; }
}


/* ---- Launch (screen 10, FUN_000375a0): write the lance / camo files, run the simulation, come back.
 * MW2_SIM_PRJ: archive the simulation uses (record ids differ between editions); MW2_SAVE_DIR: where
 * the files go (default: the install dir, as the original); MW2_SIM: command with %s = scenario;
 * MW2_PILOT: the player's name. Formations go to the simulation as MW2_OF / MW2_OE (-of= / -oe=). */
static const char *const FORM_ARG[6] = {"echelonl", "echelonr", "lineabreast", "lineastern", "vform", "wedge"};
static int shell_dialog(SDL_Renderer *rd, SDL_Texture *tx, int headless, const char *msg, int def);
static int global_menu(SDL_Renderer *rd, SDL_Texture *tx, int headless, int px, int py);
static int menu_opens(const SDL_Event *e);
static char g_result[64];   /* the last mission's result, from MW2MSN.CFG */
enum { MISSION_RESULT_SIZE = 0x9d4 };
static int read_mission_result(const char *dir, unsigned char result[MISSION_RESULT_SIZE])
{
    char path[1100];
    FILE *f;
    snprintf(path, sizeof path, "%s/MW2MSN.CFG", dir);
    f = fopen(path, "rb");
    if (!f) return 0;
    int valid = fread(result, 1, MISSION_RESULT_SIZE, f) == MISSION_RESULT_SIZE && memcmp(result, "MW2M", 4) == 0;
    fclose(f);
    return valid;
}

static int read_results(const char *dir)
{
    unsigned char b[MISSION_RESULT_SIZE];
    g_result[0] = 0;
    if (!read_mission_result(dir, b)) return 0;
    int st = b[16] | b[17] << 8, n = b[4] | b[5] << 8;
    snprintf(g_result, sizeof g_result, "%s (%d OBJECTIVES)", st == 2 ? "MISSION SUCCESSFUL" : st == 3 ? "MISSION FAILED" :
             st == 4 ? "MISSION TIME EXCEEDED" : "MISSION OVER", n);
    return 1;
}

/* the simulation's command line: MW2_SIM if set (tests), else the glview beside this executable with the configured
 * archives; and the child's paths (the configuration, passed as its environment) */
/* the chosen look's files (Combat Variables RENDERER and TEXTURES; mw2port.cfg renderer= / textures=), falling back to
 * the enhanced mix when that renderer's files are missing and to the ORIGINAL textures when TITANIUM can't be had (the
 * DOS renderer, no titanium/ folder) */
static struct { char models[PORTCFG_PATH], textures[PORTCFG_PATH], kind[16], sky[PORTCFG_PATH], fog[PORTCFG_PATH]; int ed, tx; } g_edf;
static void edition_files(void)
{
    char kind[PORTCFG_PATH], m[PORTCFG_PATH], t[PORTCFG_PATH], s[PORTCFG_PATH], f[PORTCFG_PATH];
    g_edf.ed = g_cfg.renderer;
    if (portcfg_edition(&g_cfg, g_edf.ed, m, t, kind, s, f) != 0) g_edf.ed = PORTCFG_ED_ENHANCED;
    if (portcfg_edition(&g_cfg, g_edf.ed, m, t, kind, s, f) != 0) {   /* no 3d/ folder: the DOS look (portcfg no3d) */
        g_edf.ed = PORTCFG_ED_DOS;
        printf("look: the 3D looks need the 3d/ folder (models.prj, textures.prj) in the game folder - using the DOS look\n");
    }
    g_edf.tx = portcfg_texset_for(&g_cfg, g_edf.ed, g_cfg.texset);   /* (RENDITION: TITANIUM always) */
    if (portcfg_look(&g_cfg, g_edf.ed, g_edf.tx, g_edf.models, g_edf.textures, kind, g_edf.sky, g_edf.fog) != 0) {
        g_edf.tx = PORTCFG_TX_ORIGINAL;
        portcfg_look(&g_cfg, g_edf.ed, g_edf.tx, g_edf.models, g_edf.textures, kind, g_edf.sky, g_edf.fog);
    }
    snprintf(g_edf.kind, sizeof g_edf.kind, "%.15s", kind);
}
/* the archive the simulation will use (record ids differ between editions): MW2_SIM_PRJ (tests), else the edition's */
static const char *sim_archive(void)
{
    const char *e = mw2_development_env("MW2_SIM_PRJ");
    if (e) return e;
    edition_files();
    return g_edf.models[0] ? g_edf.models : gpath("MW2.PRJ");
}

static void setenv_or_unset(const char *k, const char *v) { if (v && v[0]) setenv(k, v, 1); else unsetenv(k); }

/* the simulation's exit: 42 = the in-game MAIN MENU's Flee to Windows (MW2.DLL 0x100642e0) - the game ends there */
#ifdef MW2_CLASSIC_MAC
int glview_main(int argc, char **argv);
#endif

static void sim_returned(int rc)
{
#if defined(_WIN32) || defined(MW2_CLASSIC_MAC)
    int code = rc;
#else
    int code = rc != -1 && WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
    if (code == 42) { if (MW2_DEVELOPMENT_LOGS) printf("launch: fled to Windows\n"); SDL_Quit(); exit(0); }
}

static void sim_command(char *line, size_t n, const char *scen, const char *save)
{
    setenv("MW2_INSTALL_DIR", save, 1);   /* (the only place the child gets its paths) */
    if (g_cfg.cd[0]) {
        size_t k = strlen(g_cfg.cd);
        if (k > 4 && strcasecmp(g_cfg.cd + k - 4, ".iso") == 0) setenv("MW2_CD_IMAGE", g_cfg.cd, 1); else setenv("MW2_CD_DIR", g_cfg.cd, 1);
    }
    edition_files();
    /* the renderer decides the sky file and the fog (only the PowerVR edition, and the enhanced mix, have fog); the
     * TITANIUM textures bring the Titanium sky file */
    setenv_or_unset("MW2_SKYGND", g_edf.sky);
    setenv_or_unset("MW2_SKYGND_FOG", g_edf.fog);
    setenv("MW2_EDITION", PORTCFG_ED_NAME[g_edf.ed], 1);
    setenv("MW2_TEXTURES", PORTCFG_TX_NAME[g_edf.tx], 1);
    if (g_cfg.ultrasnd[0] && !getenv("MW2_ULTRASND")) setenv("MW2_ULTRASND", g_cfg.ultrasnd, 1);
    if (g_cfg.music[0] && !getenv("MW2_MUSIC_DIR")) setenv("MW2_MUSIC_DIR", g_cfg.music, 1);
#ifdef MW2_CLASSIC_MAC
    (void)line; (void)n; (void)scen;
#else
    const char *cmd = mw2_development_env("MW2_SIM");
    if (cmd) snprintf(line, n, cmd, scen);
    else {
#ifdef MW2_ONE_BINARY   /* one executable: the shell runs itself again as the simulation ("mw2 --sim ...") */
        snprintf(line, n, "\"%s\" --sim \"%s\" \"%s\" %s @ %s", g_exe_path, g_edf.models, g_edf.textures, g_edf.kind, scen);
#else
        snprintf(line, n, "\"%sglview\" \"%s\" \"%s\" %s @ %s", g_exe_dir, g_edf.models, g_edf.textures, g_edf.kind, scen);
#endif
    }
#endif
}

static int run_simulation(const char *line, char *scene)
{
#ifdef MW2_CLASSIC_MAC
    /* Classic Mac OS has no command shell to launch the Unix child. */
    char *args[] = {"--sim", g_edf.models, g_edf.textures, g_edf.kind, "@", scene, NULL};
    (void)line;
    dp_clear_roots();
    int rc = glview_main(6, args);
    dp_clear_roots();
    dp_add_root(g_cfg.install);
    dp_add_disc_roots(g_cfg.cd);
    return rc;
#else
    (void)scene;
    return system(line);
#endif
}

static int g_load_clan;      /* the clan whose dropship the loading screen shows */
static SDL_Texture  *g_tx;
/* the drop screen (DOSBox capture, the simulation's loading screen): the mission's launch picture - its brief record's
 * SUPS chunk names it (BRF2: "lwocolm", "liagoat" ...), the disc's LAUNCH\<name>6.SHP, a 640 x 480 shape that carries its
 * own palette (header +12: offset of {u32 count, count x {index, r, g, b} 6-bit}) - with LAUNCH6.SHP ("DROP PROCEDURE
 * INITIATED") over it at the top right; held 2 s (user choice) (the port loads at once; period PCs took seconds) */
static char g_load_scene[16];   /* the mission about to launch, e.g. "YELLSCN1" */
static int load_shp_pal(const char *name, shp_frame *fr, uint8_t pal[256][3])
{
    char dn[64];
    size_t n;
    uint8_t *d;
    snprintf(dn, sizeof dn, "LAUNCH\\%s.SHP", name);
    if (dp_read_file(dn, &d, &n) != 0) return -1;
    if (n < 32 || shp_decode(d, n, 0, fr) != 0) { free(d); return -1; }
    if (pal) {
        uint32_t po = (uint32_t)d[12] | (uint32_t)d[13] << 8 | (uint32_t)d[14] << 16 | (uint32_t)d[15] << 24, cnt, i2;
        memset(pal, 0, 768);
        if (po + 4 <= (uint32_t)n) {
            cnt = (uint32_t)d[po] | (uint32_t)d[po + 1] << 8;
            for (i2 = 0; i2 < cnt && po + 8 + i2 * 4 <= (uint32_t)n; i2++) {
                const uint8_t *e = d + po + 4 + i2 * 4;
                pal[e[0]][0] = (uint8_t)(e[1] << 2); pal[e[0]][1] = (uint8_t)(e[2] << 2); pal[e[0]][2] = (uint8_t)(e[3] << 2);
            }
        }
    }
    free(d);
    return 0;
}
/* The shell's window while the simulation (a second process) runs. Normally hidden, and shown again when it returns.
 * Under gamescope (the Steam Deck's game mode, and gamescope sessions elsewhere: GAMESCOPE_WAYLAND_DISPLAY set, or
 * XDG_CURRENT_DESKTOP=gamescope) a game with no visible window - the moment between the shell hiding its window and the
 * simulation opening its own - can be taken as closed: Steam's UI comes up, and "Resume Game" brings the simulation
 * back (GitHub report, "only some times": the race). There the window stays up, cleared to black, under the
 * simulation's fullscreen window. MW2_KEEP_SHELL_WINDOW=1 / 0 forces either way */
static int shell_keep_window(void)
{
    const char *e = getenv("MW2_KEEP_SHELL_WINDOW"), *d = getenv("XDG_CURRENT_DESKTOP");
    if (e) return atoi(e) != 0;
    return getenv("GAMESCOPE_WAYLAND_DISPLAY") != NULL || (d && strstr(d, "gamescope") != NULL);
}
static void shell_hide_for_sim(void)
{
    if (!g_win) return;
#ifndef MW2_CLASSIC_MAC   /* (no gamescope there) */
    if (shell_keep_window() && g_rd) {
        SDL_SetRenderDrawColor(g_rd, 0, 0, 0, 255);
        SDL_RenderClear(g_rd);
        SDL_RenderPresent(g_rd);
        return;
    }
#endif
    SDL_HideWindow(g_win);
}
static void shell_show_after_sim(void)
{
    if (!g_win) return;
    if (!shell_keep_window()) SDL_ShowWindow(g_win);
    SDL_RaiseWindow(g_win);

}
static void loading_screen(int clan)
{
    char brf[16], sups[16] = "";
    shp_frame pic, txt;
    uint8_t pal[256][3], tpal[256][3];
    int x, y, have_txt;
    Uint64 t0;
    (void)clan;
    const char *shot = mw2_development_env("MW2_LOADING_SHOT");   /* tests: compose, write a PPM, no wait */
    if (mw2_development_env("MW2_LOADING_SCENE")) snprintf(g_load_scene, sizeof g_load_scene, "%s", mw2_development_env("MW2_LOADING_SCENE"));
    if (mw2_development_env("MW2_NO_LOADING") || !g_load_scene[0]) return;
    if (!shot) return;   /* the simulation shows the drop screen in its own window (glview drop_screen_*); this is the test path */
    if (!shot && SDL_GetCurrentVideoDriver() && (strcmp(SDL_GetCurrentVideoDriver(), "offscreen") == 0 || strcmp(SDL_GetCurrentVideoDriver(), "dummy") == 0)) return;   /* tests */
    {   /* the brief record's SUPS: the launch picture's name */
        char err[256];
        prj_archive *a = prj_open(g_cfg.models[0] ? g_cfg.models : gpath("MW2.PRJ"), err, sizeof err);
        prj_record r;
        snprintf(brf, sizeof brf, "%.4sBRF2", g_load_scene);
        if (a && prj_read_named(a, "BWD", brf, &r) == PRJ_OK) {
            bwd_chunk ch[96];
            int nc = bwd_chunks(r.data, r.size, ch, 96), q;
            for (q = 0; q < nc; q++) if (strcmp(ch[q].tag, "SUPS") == 0 && ch[q].size > 0) { snprintf(sups, sizeof sups, "%.*s", (int)(ch[q].size < 15 ? ch[q].size : 15), (const char *)ch[q].data); break; }
            prj_record_free(&r);
        }
        if (a) prj_close(a);
    }
    if (!sups[0]) return;
    {
        char nm[24];
        snprintf(nm, sizeof nm, "%s6", sups);
        for (x = 0; nm[x]; x++) if (nm[x] >= 'a' && nm[x] <= 'z') nm[x] = (char)(nm[x] - 32);
        if (load_shp_pal(nm, &pic, pal) != 0) return;
    }
    have_txt = load_shp_pal("LAUNCH6", &txt, tpal) == 0;
    memset(g_fb, 0, sizeof g_fb);
    for (y = 0; y < pic.h && y < H; y++)
        for (x = 0; x < pic.w && x < W; x++)
            if (pic.mask[y * pic.w + x]) memcpy(g_fb + ((size_t)y * W + (size_t)x) * 3, pal[pic.pix[y * pic.w + x]], 3);
    if (have_txt) {   /* DOSBox: the text's top left at (368, 20) of the picture */
        for (y = 0; y < txt.h; y++)
            for (x = 0; x < txt.w; x++) {
                int px = 368 + x, py = 20 + y;
                if (!txt.mask[y * txt.w + x] || px >= W || py >= H) continue;
                {   /* DOSBox: light grey letters with a darker edge - the shape's own palette as a grey ramp */
                    const uint8_t *c3 = tpal[txt.pix[y * txt.w + x]];
                    int gv = (int)c3[0] > (int)c3[1] ? c3[0] : c3[1];
                    uint8_t *o3 = g_fb + ((size_t)py * W + (size_t)px) * 3;
                    gv = gv > (int)c3[2] ? gv : c3[2];
                    gv = gv * 230 / 160; if (gv > 235) gv = 235;
                    o3[0] = o3[1] = o3[2] = (uint8_t)gv;
                }
            }
        shp_frame_free(&txt);
    }
    shp_frame_free(&pic);
    if (shot) { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } return; }
    text_layer_clear();
    t0 = SDL_GetTicks();
    while (SDL_GetTicks() - t0 < 2000) {
        SDL_Event e;
        while (shell_poll(&e)) if (e.type == SDL_EVENT_QUIT) return;
        SDL_UpdateTexture(g_tx, NULL, g_fb, W * 3);
        SDL_RenderClear(g_rd); SDL_RenderTexture(g_rd, g_tx, NULL, NULL); SDL_RenderPresent(g_rd);
        SDL_Delay(30);
    }
}
static void prm_names(int rec, char names[3][16], int write);
static int launch_ia(void)
{
    const char *simprj = NULL, *save = getenv("MW2_SAVE_DIR");
    char path[1024], err[256], line[4200], scen[16];
    prj_archive *a;
    lance_slot fr[3], en[3];
    int k, rc;
    if (!save) save = g_dir;
    if (!simprj) simprj = sim_archive();
    a = prj_open(simprj, err, sizeof err);
    if (!a) { fprintf(stderr, "launch: cannot open %s: %s\n", simprj, err); return -1; }
    memset(fr, 0, sizeof fr); memset(en, 0, sizeof en);
    for (k = 0; k < 3; k++) {
        fr[k].mech = g_ia.mech[0][k]; en[k].mech = g_ia.mech[1][k];
        /* the scenario's loadout while the slot still holds that chassis, else the standard one */
        if (fr[k].mech >= 0 && g_ia.loadout[0][k][0] && mech_index_of(g_ia.loadout[0][k]) == fr[k].mech) snprintf(fr[k].loadout, 9, "%s", g_ia.loadout[0][k]);
        if (en[k].mech >= 0 && g_ia.loadout[1][k][0] && mech_index_of(g_ia.loadout[1][k]) == en[k].mech) snprintf(en[k].loadout, 9, "%s", g_ia.loadout[1][k]);
    }
    if (fr[0].mech < 0) {   /* the player needs a mech: the first filled slot leads */
        for (k = 1; k < 3; k++) if (fr[k].mech >= 0) { fr[0].mech = fr[k].mech; fr[k].mech = -1; break; }
        if (fr[0].mech < 0) fr[0].mech = 9;
    }
    {   /* the pilots' names: the star records' (FUN_0001d540 -> 0x1d310: record slot +0x14, 15 characters) */
        char fn[3][16], en2[3][16];
        prm_names(0, fn, 0); prm_names(1, en2, 0);
        for (k = 0; k < 3; k++) { snprintf(fr[k].pilot, sizeof fr[k].pilot, "%s", fn[k]); snprintf(en[k].pilot, sizeof en[k].pilot, "%s", en2[k]); }
        if (getenv("MW2_PILOT")) snprintf(fr[0].pilot, sizeof fr[0].pilot, "%s", getenv("MW2_PILOT"));   /* TEST ONLY */
    }
    rc = lance_write_all(a, save, fr, en, 1) | lance_write_instmap(a, save, g_ia.clan[0], g_ia.clan[1]);
    prj_close(a);
    if (rc) { fprintf(stderr, "launch: cannot write the lance files into %s\n", save); return -1; }
    snprintf(scen, sizeof scen, "%s", IA_SCEN[g_ia.scen]);
    for (k = 0; scen[k]; k++) if (scen[k] >= 'a' && scen[k] <= 'z') scen[k] = (char)(scen[k] - 32);
    snprintf(g_load_scene, sizeof g_load_scene, "%s", scen);
    if (MW2_DEVELOPMENT_LOGS) printf("launch: %s -of=%s -oe=%s (files in %s)\n", scen, FORM_ARG[g_ia.form[0]], FORM_ARG[g_ia.form[1]], save);
    setenv("MW2_OF", FORM_ARG[g_ia.form[0]], 1);
    setenv("MW2_OE", FORM_ARG[g_ia.form[1]], 1);
    { char cl[8]; snprintf(cl, sizeof cl, "%d", g_ia.clan[0]); setenv("MW2_CLAN", cl, 1); }   /* (the friendly clan: the world's decals) */
    sim_command(line, sizeof line, scen, save);
    sfx_lock(g_sfx); gus_song_close(g_song); g_song = NULL; mt32_song_close(g_msong); g_msong = NULL; SC55_STOP(); g_sc55_on = 0; g_song_entry = -1; sfx_unlock(g_sfx);   /* the menu music stops for the mission (the MT-32 one too) */
    if (mw2_development_env("MW2_SHELL_MUSICLOG")) fprintf(stderr, "music: stop (mission)\n");   /* TEST ONLY */
    sfx_stop_loops(g_sfx);
    shell_hide_for_sim();
    snprintf(path, sizeof path, "%s/MW2MSN.CFG", save);
    remove(path);   /* a stale result must not be mistaken for this mission's */
    loading_screen(g_load_clan);
    rc = run_simulation(line, scen);
    read_results(save);
    sim_returned(rc);
    shell_show_after_sim();
    if (MW2_DEVELOPMENT_LOGS) printf("launch: mission returned %d\n", rc);
    return 0;
}

static int run_instant_action(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int *mx, int *my)
{
    overlay ov[4];
    int next = -1, f = 0, i;
    char note[64] = "";
    const uint8_t (*pal)[3];
    memset(ov, 0, sizeof ov);
    load_bg(8);
    pal = (const uint8_t (*)[3])g_bg.pal;
    if (g_from_screen == 8) { g_ia.scen = 0; ia_load_scenario(); }   /* FUN_00029680 from the main menu (EBX 8): the first
                                                                         * scenario, both stars reloaded from it (FUN_000291b0) */
    else if (!g_ia.loaded) ia_load_scenario();
    if (!headless && g_from_screen == 8) shell_speech(0x52, 0x1e);   /* FUN_00029680 0x29763 / 0x29a2f: from the main menu (EBX 8)
                                         * DATABASE sound 0x52 - "A call to trial... justice by combat" - once, at volume 0x1e */
    ov_set(&ov[0], IA_CLAN[g_ia.clan[0]], 13, 205);
    ov_set(&ov[1], IA_CLAN[g_ia.clan[1]], 483, 329);
    ov_set(&ov[2], "WIALANCH", 209, 371);
    ov[2].hold = 1;                                   /* flags 0x24: loaded but not shown until LAUNCH starts it (FUN_00039610) */
    ia_planet(&ov[3]);
    while (next == -1) {
        SDL_Event e;
        int click = -1;
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) next = -3;
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_00029680 -> 0x258e0 */
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT)
                    for (i = 0; i < 25; i++)
                        if (e.button.x >= IA_HS[i].x0 && e.button.x <= IA_HS[i].x1 && e.button.y >= IA_HS[i].y0 && e.button.y <= IA_HS[i].y1) click = i;
            }
        } else if (mw2_development_env("MW2_SHELL_CLICKS") && f == 0) {   /* headless: "3,3,14,11" */
            const char *c = mw2_development_env("MW2_SHELL_CLICKS");
            while (*c) {
                int h = atoi(c), side;
                if (h >= 3 && h <= 5) { side = 0; g_ia.mech[side][h - 3] = g_ia.mech[side][h - 3] + 1 >= g_ia.nmech ? -1 : g_ia.mech[side][h - 3] + 1; }
                if (h >= 14 && h <= 16) { side = 1; g_ia.mech[side][h - 14] = g_ia.mech[side][h - 14] + 1 >= g_ia.nmech ? -1 : g_ia.mech[side][h - 14] + 1; }
                if (h == 6) g_ia.form[0] = (g_ia.form[0] + 1) % 6;
                if (h == 2) { g_ia.scen = (g_ia.scen + 1) % 10; ia_load_scenario(); }
                if (h == 0) { launch_ia(); music_after_mission(7, 2); snprintf(note, sizeof note, "%s", g_result); }
                while (*c && *c != ',') c++;
                if (*c) c++;
            }
            ia_planet(&ov[3]);
        }
        if (click >= 0) {
            int side = (click >= 14) ? 1 : 0, h = side ? click - 11 : click;   /* map enemy hotspots onto 3..13 */
            if (click == 0) {   /* Launch -> the launch clip plays (FUN_00039610 slot 0x10), the mission runs, back here */
                if (ov[2].s) {
                    int fr, last = -1;
                    smk_rewind(ov[2].s);
                    while ((fr = smk_next(ov[2].s)) > last) {
                        last = fr;
                        draw_bg();
                        for (i = 0; i < 4; i++) if (i != 2) blit_smk(ov[i].s ? ov[i].s : ov[2].s, ov[i].s ? ov[i].x : 0, ov[i].s ? ov[i].y : 0);
                        blit_smk(ov[2].s, ov[2].x, ov[2].y);
                        SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
                        SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); SDL_RenderPresent(rd);
                        SDL_Delay((Uint32)smk_frame_ms(ov[2].s));
                    }
                    smk_rewind(ov[2].s);
                }
                shell_sound_stop(0x52);
                launch_ia();
                music_after_mission(7, 2);
                play_ambient(-1);
                snprintf(note, sizeof note, "%s", g_result);
            }
            else if (click == 1) next = 8;
            else if (click == 2) {   /* next scenario: its lances, text and planet (FUN_000291b0) */
                g_ia.scen = (g_ia.scen + 1) % 10;
                ia_load_scenario();
                ia_planet(&ov[3]);
            } else if ((h >= 3 && h <= 5) || (h >= 7 && h <= 9)) {   /* next / previous chassis; FUN_0003a8a0 refuses one over
                                                                    * the scenario's tonnage limit, so the arrows pass it */
                int k = h <= 5 ? h - 3 : h - 7, d = h <= 5 ? 1 : -1, q, m2 = g_ia.mech[side][k];
                for (q = 0; q <= g_ia.nmech; q++) {
                    m2 += d;
                    if (m2 >= g_ia.nmech) m2 = -1;
                    if (m2 < -1) m2 = g_ia.nmech - 1;
                    if (m2 < 0 || MECHS[m2].tons <= g_ia.tons[side]) break;
                }
                g_ia.mech[side][k] = m2;
            }
            else if (h == 6) g_ia.form[side] = (g_ia.form[side] + 1) % 6;
            else if (h == 10) g_ia.form[side] = (g_ia.form[side] + 5) % 6;
            else if (h == 11) {   /* clan emblem: next clan, never the other side's */
                int o = g_ia.clan[!side], c = (g_ia.clan[side] + 1) % 6;
                if (c == o) c = (c + 1) % 6;
                g_ia.clan[side] = c;
                ov_set(&ov[side], IA_CLAN[c], side ? 483 : 13, side ? 329 : 205);
            } else if (h == 12) { g_ia_ctx = 2 + side; g_lab_slot = 0; next = 9; }   /* MECH LAB (context 2) */
            else if (h == 13) { g_ia_ctx = 2 + side; next = 13; }                  /* STAR CONFIG */
        }
        draw_bg();
        for (i = 0; i < 4; i++) if (i != 2 || !ov[2].hold) ov_draw(&ov[i], headless);
        {
            int sd, k;
            char sc[32];
            for (sd = 0; sd < 2; sd++) {
                for (k = 0; k < 3; k++) {
                    const rect7 *r = &IA_HS[(sd ? 14 : 3) + k];
                    int m = g_ia.mech[sd][k];
                    draw_text(&IA_FONT, r->lx, r->ly, m >= 0 ? MECHS[m].name : "[none]", pal, IA_INK);
                }
                draw_text(&IA_FONT, IA_HS[sd ? 17 : 6].lx, IA_HS[sd ? 17 : 6].ly, IA_FORM[g_ia.form[sd]], pal, IA_INK);
            }
            (void)sc;
            for (k = 0; k < 3; k++) draw_text(&IA_FONT, IA_TEXT_X, IA_TEXT_Y + 12 * k, g_ia.text[k], pal, IA_INK);   /* PDSC (FUN_000291b0) */
        }
        {   /* EXIT: grey, white under the cursor (as the roster's labels) */
            int hv = *mx >= IA_HS[1].x0 && *mx <= IA_HS[1].x1 && *my >= IA_HS[1].y0 && *my <= IA_HS[1].y1;
            draw_text(&g_flabel, IA_HS[1].lx - text_width(&g_flabel, "EXIT") / 2, IA_HS[1].ly, "EXIT", pal, hv ? -1 : 6);
        }
        if (note[0]) draw_text(&g_flist, 320 - text_width(&g_flist, note) / 2, 466, note, pal, 0x22);
        f++;
        if (headless) {
            if (f >= frames) next = -2;
        } else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    shell_sound_stop(0x52);   /* 0x2a3c6 frees the trial announcement on leaving */
    for (i = 0; i < 4; i++) ov_set(&ov[i], NULL, 0, 0);
    return next;
}


/* ---- pilot registry MW2REG.CFG: 20 records x 60 bytes (Wolf 0-9, Jade Falcon 10-19), FUN_00038310:
 * +0 in use, +4 selected, +8 clan, +12 missions done (campaign progress; 16 = won), +16 rank title (0x7d394),
 * +20 honor (FUN_00028250: Hall of Honor), +24.. kills / hits / shots, +40 name (NUL-terminated, up to 16 bytes) */
typedef struct { int32_t used, selected, clan, rank, title, honor, stats[4]; char name[16]; int32_t rt; } pilot_rec;   /* 60 bytes */
typedef char pilot_rec_is_60_bytes[sizeof(pilot_rec) == 60 ? 1 : -1];
static pilot_rec g_reg[20];
static int campaign_is_trial(int clan, int m);
static const char REG_RANKS_CHECKED[] = "MW2RANK1";
static const char MISSION_SELECT_PILOT[] = "FREEBIRTHTOAD";

static void reg_load(void)
{
    char p[700];
    char trailer[sizeof REG_RANKS_CHECKED - 1];
    int ranks_checked = 0;
    FILE *f;
    snprintf(p, sizeof p, "%s/MW2REG.CFG", g_dir);
    memset(g_reg, 0, sizeof g_reg);
    if ((f = fopen(p, "rb"))) {
        if (fread(g_reg, 1, sizeof g_reg, f) == sizeof g_reg && fread(trailer, 1, sizeof trailer, f) == sizeof trailer)
            ranks_checked = memcmp(trailer, REG_RANKS_CHECKED, sizeof trailer) == 0;
        fclose(f);
    }
    if (ranks_checked) return;
    /* Repair old port saves once. The original DOS shell reads exactly 20 records at 0x1db02,
     * so the port can keep the migration marker after the registry without changing the records. */
    for (int i = 0; i < 20; i++) {
        pilot_rec *pilot = &g_reg[i];
        if (!pilot->used || pilot->title != 0 || pilot->clan < 0 || pilot->clan > 1) continue;
        if (strncmp(pilot->name, MISSION_SELECT_PILOT, sizeof pilot->name) == 0) continue;
        for (int m = 0; m < pilot->rank && m < 16; m++)
            if (campaign_is_trial(pilot->clan, m)) pilot->title++;
    }
}
static void reg_save(void)
{
    char p[700];
    FILE *f;
    int i;
    snprintf(p, sizeof p, "%s/MW2REG.CFG", g_dir);
    for (i = 0; i < 20; i++) g_reg[i].rt = 0;   /* the runtime field (the name's text object) is not kept */
    if ((f = fopen(p, "wb"))) {
        if (fwrite(g_reg, 1, sizeof g_reg, f) == sizeof g_reg)
            fwrite(REG_RANKS_CHECKED, 1, sizeof REG_RANKS_CHECKED - 1, f);
        fclose(f);
    }
}
#define PRM_STAR0 0x10   /* MW2PRM.CFG: record 0x840dc (0x8415c follows at 0x90) */
static uint32_t rd32le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
/* the star records' pilot names in MW2PRM.CFG (record 0x840dc at +0x10, 0x8415c at +0x90; +0x14 + 0x24 k + 0x14, 16 bytes):
 * the shell's data starts them as "MechWarrior", "Friend 1", "Friend 2" / "Enemy 1".."Enemy 3" (MW2SHELL data 0x840dc /
 * 0x8415c); the file keeps what the shell last wrote (the install's: "MIKE" over "MechWarrior" - "MIKE\0arrior") */
static void prm_names(int rec, char names[3][16], int write)
{
    static const char *DFLT[2][3] = {{"MechWarrior", "Friend 1", "Friend 2"}, {"Enemy 1", "Enemy 2", "Enemy 3"}};
    char p[700];
    uint8_t prm[0x218];
    FILE *f;
    int k, have = 0, off = rec ? 0x90 : PRM_STAR0;
    memset(prm, 0, sizeof prm);
    snprintf(p, sizeof p, "%s/MW2PRM.CFG", g_dir);
    if ((f = fopen(p, "rb"))) { have = fread(prm, 1, sizeof prm, f) == sizeof prm; fclose(f); }
    if (!write) {
        for (k = 0; k < 3; k++) {
            const char *q = (const char *)prm + off + 0x14 + 0x24 * k + 0x14;
            snprintf(names[k], 16, "%.15s", have && q[0] ? q : DFLT[rec][k]);
        }
        return;
    }
    if (!have) { memset(prm, 0, sizeof prm); wr32le(prm + 0x114, 0xffffffffu); }
    for (k = 0; k < 3; k++) {   /* strcpy over the field: its tail stays (0x2a910 / 0x3a8a0) */
        uint8_t *q = prm + off + 0x14 + 0x24 * k + 0x14;
        size_t n = strlen(names[k]);
        if (n > 15) n = 15;
        memcpy(q, names[k], n); q[n] = 0;
    }
    if ((f = fopen(p, "wb"))) { fwrite(prm, 1, sizeof prm, f); fclose(f); }
}
/* the Instant Action player's name: record 0x840dc's slot 0 (the record is the clans' and Instant Action's friendly star,
 * PTR 0x841dc; the roster puts the pilot's name there - 0x370ba / 0x38644: FUN_0003a8a0(0, 0, pilot + 0x28) - and the
 * Star Configuration's name typing changes it) */
static const char *ia_pilot(void)
{
    static char nm[3][16];
    prm_names(0, nm, 0);
    return nm[0];
}
static void prm_player_name(const char *name)   /* FUN_0003a8a0(0, 0, name): record 0x840dc slot 0's name */
{
    char nm[3][16];
    prm_names(0, nm, 0);
    snprintf(nm[0], 16, "%.15s", name);
    prm_names(0, nm, 1);
}
static int reg_selected(int clan)
{
    int i;
    for (i = 0; i < 10; i++) if (g_reg[clan * 10 + i].used && g_reg[clan * 10 + i].selected) return clan * 10 + i;
    return -1;
}
/* roster hotspots (0x7f0bc + clan x 16 -> 0x7d5b8 / 0x7df20, identical): 0 NEW ALLEGIANCE, 1-10 pilot rows,
 * 11 ACCEPT, 12 DELETE MECHWARRIOR, 13 LAUNCH OLD MISSION, 14 PILOT INFO; background slot 17 / 24 */
static const int ROSTER_HS[15][4] = {
    {466, 450, 619, 474}, {32, 83, 297, 116}, {32, 117, 297, 151}, {32, 152, 297, 186}, {32, 187, 297, 221}, {32, 222, 297, 256},
    {32, 257, 297, 291}, {32, 292, 297, 326}, {32, 327, 297, 361}, {32, 362, 297, 397}, {32, 398, 297, 432},
    {294, 450, 393, 474}, {20, 450, 221, 474}, {373, 403, 562, 427}, {418, 403, 517, 427}};
static const char *ROSTER_LABEL[15] = {"NEW ALLEGIANCE", "", "", "", "", "", "", "", "", "", "", "ACCEPT", "DELETE MECHWARRIOR", "LAUNCH OLD MISSION", "PILOT INFO"};
static const int ROSTER_LXY[15][2] = {{543, 455}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {344, 455}, {121, 455}, {468, 408}, {468, 408}};

static const char *RANK_TITLE[9] = {"Mechwarrior", "Star Commander", "Nova Commander", "Star Captain", "Nova Captain",
                                    "Star Colonel", "Nova Colonel", "Galaxy Commander", "Khan"};   /* 0x7d394 */
static const char *CAMPAIGN_TITLE[2][16];
static int launch_campaign_m(int clan, int reg, int m);
static void star_reset_mission(int clan, int mission);
/* LAUNCH OLD MISSION's list (panel table 0x83ad0, items made by 0x38150): the name (font 0x91174) at (468, 92), the
 * label "~Select Mission" (font 0x91178 = the RANK / HONOR labels') at (468, 200), then 16 items {x 418, w 100, index k}:
 * item k exists only while k < the pilot's missions done (MW2REG +12) and shows the campaign title (0x7f04c + clan x 4,
 * 9-byte records, title at +5) in font 0x91170 (DATABASE font 31, white) centred on 418 + 100 / 2; y is relative (the
 * table's 0x8000xxyy encoding, 0x2ac90): the first item 3 below the label's height, each next one 2 below the previous
 * one's height -> 219, 231, 243 ... (DOS capture). A click inside an item's box (0x305a0: 418 <= x < 518, y .. y + h)
 * launches that mission (0x385a0) */
#define OLD_LIST_LABEL_Y 200
static int old_item_y(int k) { return OLD_LIST_LABEL_Y + g_flabel.d[8] + 3 + k * (g_fthin.d[8] + 2); }
/* the title as the shell's table spells it (centred with its width): Wolf mission 2 is "Flame Tongue " (0x76598, a
 * trailing space - it sits half a space left of centre in the DOS capture) */
static const char *roster_title(int clan, int k)
{
    static char t[24];
    snprintf(t, sizeof t, "%s%s", CAMPAIGN_TITLE[clan][k], clan == 0 && k == 1 ? " " : "");
    return t;
}
static int run_roster(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    int next = -1, f = 0, editing = -1, i, old_list = 0, text_on = 0;
    char edit[16] = "";
    reg_load();
    load_bg(clan == 1 ? 23 : 16);
    if (!headless) shell_speech(0x51, 0x1e);   /* 0x384f8: DATABASE sound 0x51 at volume 0x1e on entering */
    g_new_pilot = 0;   /* (Windows 95 0x10018440) */
    while (next == -1) {
        SDL_Event e;
        int sel = reg_selected(clan), hover = -1, nclick = 0, c;
        int enabled[15], click[16][2];
        if (!headless && (editing >= 0) != text_on) {   /* port: text input only while a new pilot's name is typed (see main) */
            text_on = editing >= 0;
            if (text_on) SDL_StartTextInput(g_win); else SDL_StopTextInput(g_win);
        }
        if (f == 0 && mw2_development_env("MW2_SHELL_CLICKS")) {   /* tests: "x,y;x,y;..." clicks on the first frame */
            const char *q = mw2_development_env("MW2_SHELL_CLICKS");
            while (*q && nclick < 16) {
                if (sscanf(q, "%d,%d", &click[nclick][0], &click[nclick][1]) == 2) nclick++;
                while (*q && *q != ';') q++;
                if (*q) q++;
            }
        }
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (editing >= 0 && e.type == SDL_EVENT_TEXT_INPUT && strlen(edit) + strlen(e.text.text) < 15) strcat(edit, e.text.text);
                if (menu_opens(&e) && !(editing >= 0 && e.type == SDL_EVENT_KEY_DOWN)) {   /* FUN_00038310 -> 0x258e0 (Esc while a name is typed cancels it) */
                    int r = global_menu(rd, tx, headless, *mx, *my);
                    if (r != -1) next = r;
                    continue;
                }
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    SDL_Keycode k = e.key.key;
                    if (editing >= 0) {
                        if (k == SDLK_BACKSPACE && edit[0]) edit[strlen(edit) - 1] = 0;
                        else if (k == SDLK_ESCAPE) editing = -1;
                        else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && edit[0]) {   /* a new pilot: rank 0, selected */
                            pilot_rec *r = &g_reg[editing];
                            int j;
                            memset(r, 0, sizeof *r);
                            r->used = 1; r->clan = clan;
                            { static int seeded; if (!seeded) { srand((unsigned)time(NULL)); seeded = 1; } }
                            /* FUN_00038310 (0x388e7): honor = round(rand() x 1/32767 x 1000 + 1000), the C library's
                             * 15-bit rand: a new pilot starts with 1000..2000 (the install's pilot drew 1850) */
                            r->honor = (int)lrint((double)(rand() & 0x7fff) * (1.0 / 32767.0) * 1000.0 + 1000.0);
                            snprintf(r->name, sizeof r->name, "%s", edit);
                            for (j = 0; j < 10; j++) g_reg[clan * 10 + j].selected = 0;
                            r->selected = 1;
                            reg_save();
                            g_new_pilot = 1;   /* (Windows 95 0x10018723) */
                            editing = -1;
                            old_list = 0;
                        }
                    }
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT && editing < 0 && nclick < 16) {
                    click[nclick][0] = e.button.x; click[nclick][1] = e.button.y; nclick++;
                }
            }
        }
        for (c = 0; c < nclick && next == -1; c++) {
            int bx = click[c][0], by = click[c][1];
            sel = reg_selected(clan);
            for (i = 0; i < 15; i++) enabled[i] = 1;   /* FUN_00028bc0 hides / 0x28b60 shows: none without a pilot; */
            if (sel < 0) enabled[11] = enabled[12] = enabled[13] = enabled[14] = 0;   /* LAUNCH OLD MISSION with missions */
            else { enabled[13] = !old_list && g_reg[sel].rank > 0; enabled[14] = old_list; }   /* done, PILOT INFO in the list */
            if (old_list && sel >= 0) {   /* 0x385a0: an old mission's item, before the buttons (it can lie over PILOT INFO) */
                int k, done = g_reg[sel].rank;
                for (k = 0; k < 16 && k < done; k++)
                    if (bx >= 418 && bx < 418 + 100 && by >= old_item_y(k) && by < old_item_y(k) + g_fthin.d[8]) break;
                if (k < 16 && k < done) {
                    /* 0x385d1: the mission's own star (0x3ab50(0,0,3,1,100), then 0x291b0: BRF2 SDSC size / mechs,
                     * formation 0), the pilot in slot 0, state 10: launch (0x375a0 with the roster as the return
                     * state 12): no briefing, and the simulation returns to the roster - no debriefing, so neither
                     * the campaign position nor the honor changes */
                    star_reset_mission(clan, k);
                    prm_player_name(g_reg[sel].name);   /* 0x38644: FUN_0003a8a0(0, 0, pilot + 0x28) */
                    if (MW2_DEVELOPMENT_LOGS) printf("roster: launch old mission %d (%s)\n", k + 1, CAMPAIGN_TITLE[clan][k]);
                    launch_campaign_m(clan, sel, k);
                    music_after_mission(12, clan);   /* the roster is the return state (12) */
                    reg_load();
                    load_bg(clan == 1 ? 23 : 16);
                    old_list = 0;   /* the roster again, as on entering (the record panel) */
                    if (!headless) shell_speech(0x51, 0x1e);
                    continue;
                }
            }
            for (i = 0; i < 15; i++) {
                if (!enabled[i] || bx < ROSTER_HS[i][0] || bx > ROSTER_HS[i][2] || by < ROSTER_HS[i][1] || by > ROSTER_HS[i][3]) continue;
                if (i >= 1 && i <= 10) {
                    int slot = clan * 10 + i - 1, j;
                    if (g_reg[slot].used) { for (j = 0; j < 10; j++) g_reg[clan * 10 + j].selected = 0; g_reg[slot].selected = 1; reg_save(); }
                    else { editing = slot; edit[0] = 0; }
                    old_list = 0;                                  /* either way the record panel (0x38690 / 0x38800) */
                } else if (i == 0) next = 8;                       /* NEW ALLEGIANCE: back to the title */
                else if (i == 11) next = 1;                        /* ACCEPT: the clan hall with this pilot */
                else if (i == 12 && sel >= 0) {                    /* DELETE MECHWARRIOR (0x3869d): the shell dialog, No by
                                                                     * default; Yes clears +0 and the name (0x77c84 "") - the
                                                                     * rest of the record stays (the Hall of Honor still sorts it) */
                    if (shell_dialog(rd, tx, headless, "Terminate MechWarrior?#Yes|No", 1) == 0) {
                        g_reg[sel].used = 0; g_reg[sel].selected = 0; memset(g_reg[sel].name, 0, sizeof g_reg[sel].name);
                        reg_save(); old_list = 0;
                    }
                }
                else if (i == 13) old_list = 1;                    /* LAUNCH OLD MISSION (0x38708): the list, PILOT INFO */
                else if (i == 14) old_list = 0;                    /* PILOT INFO (0x38727): the record again */
                break;
            }
        }
        sel = reg_selected(clan);
        for (i = 0; i < 15; i++) enabled[i] = 1;
        if (sel < 0) { enabled[11] = enabled[12] = enabled[13] = enabled[14] = 0; old_list = 0; }
        else { enabled[13] = !old_list && g_reg[sel].rank > 0; enabled[14] = old_list; }
        draw_bg();
        for (i = 0; i < 10; i++) {   /* names in font 0x91174 (29) at x 42, y 92 + 35 i (FUN_00026890) */
            const pilot_rec *r = &g_reg[clan * 10 + i];
            const char *nm = editing == clan * 10 + i ? edit : (r->used ? r->name : "");
            if (nm[0] || editing == clan * 10 + i) {
                char line[24];
                snprintf(line, sizeof line, "%s%s", nm, editing == clan * 10 + i && (f / 15) % 2 ? "_" : "");
                draw_text(&g_fbig, 42, 92 + 35 * i, line, (const uint8_t (*)[3])g_bg.pal, -1);
                /* (no marker: the DOS roster shows the active pilot in the ACTIVE PILOT panel only) */
            }
        }
        if (sel >= 0) {   /* ACTIVE PILOT and RECORD (panel table 0x83970): all centred at x 468 - the name (font 29) at
                           * y 92; labels (font 27) RANK y 209, HONOR 260, MISSION 311; values (font 29) 19 below: the
                           * rank title, the honor, the current campaign mission's title. In the old-mission list
                           * (0x83ad0) the name, "Select Mission" and the missions done instead */
            const pilot_rec *r = &g_reg[sel];
            const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
            char v[48];
            int ri = r->title >= 0 && r->title < 9 ? r->title : 0, k2;
            static const int LY[3] = {209, 260, 311};   /* labels; values 19 below (DOS: 228, 279, 330) */
            static const char *LBL[3] = {"RANK", "HONOR", "MISSION"};
            snprintf(v, sizeof v, "%s", r->name);
            for (k2 = 0; v[k2]; k2++) if (v[k2] >= 'a' && v[k2] <= 'z') v[k2] = (char)(v[k2] - 32);
            draw_text(&g_fbig, 468 - text_width(&g_fbig, v) / 2, 92, v, pal, -1);
            if (old_list) {
                draw_text(&g_flabel, 468 - text_width(&g_flabel, "Select Mission") / 2, OLD_LIST_LABEL_Y, "Select Mission", pal, -1);
                for (k2 = 0; k2 < 16 && k2 < r->rank && clan >= 0 && clan < 2; k2++)
                    draw_text(&g_fthin, 418 + 100 / 2 - text_width(&g_fthin, roster_title(clan, k2)) / 2, old_item_y(k2), roster_title(clan, k2), pal, -1);
            } else
                for (k2 = 0; k2 < 3; k2++) {
                    int q;
                    draw_text(&g_flabel, 468 - text_width(&g_flabel, LBL[k2]) / 2, LY[k2], LBL[k2], pal, -1);
                    if (k2 == 0) snprintf(v, sizeof v, "%s", RANK_TITLE[ri]);
                    else if (k2 == 1) snprintf(v, sizeof v, "%d", r->honor);
                    else if (r->rank >= 16) snprintf(v, sizeof v, "RETIRED");
                    else snprintf(v, sizeof v, "%s", r->rank >= 0 && clan >= 0 && clan < 2 ? roster_title(clan, r->rank) : "-");
                    for (q = 0; v[q]; q++) if (v[q] >= 'a' && v[q] <= 'z') v[q] = (char)(v[q] - 32);
                    if (headless && k2 == 2 && f >= frames - 1 && mw2_development_env("MW2_SHELL_ROSTER_TRACE"))
                        printf("register mission %s\n", v);
                    draw_text(&g_fbig, 468 - text_width(&g_fbig, v) / 2, LY[k2] + 19, v, pal, -1);
                }
        }
        for (i = 0; i < 15; i++)
            if (enabled[i] && *mx >= ROSTER_HS[i][0] && *mx <= ROSTER_HS[i][2] && *my >= ROSTER_HS[i][1] && *my <= ROSTER_HS[i][3]) hover = i;
        for (i = 0; i < 15; i++) {   /* buttons: "<~" labels, shown when enabled, grey (palette 6, 170,170,170), white
                                      * under the cursor (DOS captures) */
            int tw;
            if (!ROSTER_LABEL[i][0] || !enabled[i]) continue;
            tw = text_width(&g_flabel, ROSTER_LABEL[i]);
            draw_text(&g_flabel, ROSTER_LXY[i][0] - tw / 2, ROSTER_LXY[i][1], ROSTER_LABEL[i], (const uint8_t (*)[3])g_bg.pal, hover == i ? -1 : 6);
        }
        f++;
        if (headless) { if (f >= frames) { next = -2; } }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    if (!headless) { if (text_on) SDL_StopTextInput(g_win); shell_sound_stop(0x51); }   /* 0x387a0: the sound object is freed on leaving */
    return next;
}


/* ---- per-mission records: <first 4 letters><suffix> (BRF1 briefing, BRF2 star setup SDSC / SUPS, DBFS / DBFF
 * aftermath after success / failure); ORDR text read into lines */
static int mission_record(const char *scen, const char *suffix, prj_record *r)
{
    char err[256], path[700], rec[16];
    prj_archive *a;
    int i, rc = -1;
    snprintf(path, sizeof path, "%s", gpath("MW2.PRJ"));
    snprintf(rec, sizeof rec, "%.4s%s", scen, suffix);
    for (i = 0; rec[i]; i++) if (rec[i] >= 'a' && rec[i] <= 'z') rec[i] = (char)(rec[i] - 32);
    if ((a = prj_open(path, err, sizeof err))) { rc = prj_read_named(a, "BWD", rec, r) == PRJ_OK ? 0 : -1; prj_close(a); }
    return rc;
}
static const uint8_t *chunk_find(const prj_record *r, const char *tag, uint32_t *len)
{
    size_t o = 12;
    while (o + 8 <= r->size) {
        uint32_t sz = r->data[o + 4] | r->data[o + 5] << 8 | r->data[o + 6] << 16 | (uint32_t)r->data[o + 7] << 24;
        if (sz < 8 || sz > r->size - o) break;
        if (memcmp(r->data + o, tag, 4) == 0) { *len = sz - 8; return r->data + o + 8; }
        o += sz;
    }
    return NULL;
}
/* SDSC (BRF2; shell 0x000291b0 -> 0x0003ab50): {?, tonnage limit, default star size, maximum star size} then 16-byte
 * loadout names (default / assigned mechs; as many as the maximum). The star record takes +0xc = the default (the
 * current size) and +8 = the maximum, both capped at 3; Star Configuration's +/- move the size between 1 and the
 * maximum */
typedef struct { int ok, tons, size, def; char loadout[3][9]; } mission_star;
static mission_star mission_sdsc(const char *scen)
{
    mission_star ms;
    prj_record r;
    uint32_t len;
    const uint8_t *p;
    memset(&ms, 0, sizeof ms);
    if (mission_record(scen, "BRF2", &r) != 0) return ms;
    if ((p = chunk_find(&r, "SDSC", &len)) && len >= 16) {
        int k;
        ms.ok = 1;
        ms.tons = p[4] | p[5] << 8;
        ms.size = p[12] | p[13] << 8;
        if (ms.size < 1) ms.size = 1;
        if (ms.size > 3) ms.size = 3;
        ms.def = p[8] | p[9] << 8;
        if (ms.def < 1) ms.def = 1;
        if (ms.def > ms.size) ms.def = ms.size;
        for (k = 0; k < 3 && 16 + (k + 1) * 16 <= (int)len; k++) snprintf(ms.loadout[k], 9, "%.8s", (const char *)p + 16 + k * 16);
    }
    prj_record_free(&r);
    return ms;
}
static int loadout_tons(const char *loadout)
{
    char err[256], path[700];
    prj_archive *a;
    prj_record r;
    int t = 0;
    snprintf(path, sizeof path, "%s", gpath("MW2.PRJ"));
    if ((a = prj_open(path, err, sizeof err))) {
        if (prj_read_named(a, "MEK", loadout, &r) == PRJ_OK) { mek_def d; if (mek_parse(r.data, r.size, &d) == 0) t = (int)d.tonnage; prj_record_free(&r); }
        prj_close(a);
    }
    return t;
}
static int mech_index_of(const char *loadout)
{
    int i;
    for (i = 0; i < lance_mech_count(); i++) if (strncasecmp(lance_mech_code(i), loadout, 3) == 0) return i;
    return -1;
}
static int g_last_tons = -1, g_last_limit = -1;   /* the star's tonnage and the mission's limit at launch */

/* ---- the campaigns (trials table 0x7f04c + clan x 4 -> 0x7ef14 / 0x7efb0): 9-byte records
 * {scenario ptr, trial flag, title ptr}; the pilot's "missions done" (MW2REG +12) indexes them */
static const char *CAMPAIGN_SCEN[2][16] = {
    {"yellSCN1", "oranSCN1", "tealSCN1", "taupSCN1", "jennSCN1", "sablSCN1", "greySCN1", "browSCN1",
     "amy_SCN1", "silvSCN1", "aquaSCN1", "kim_SCN1", "cyanSCN1", "maroSCN1", "goldSCN1", "irenSCN1"},
    {"pinkSCN1", "greeSCN1", "red_SCN1", "fuchSCN1", "cindSCN1", "rustSCN1", "umbeSCN1", "tan_SCN1",
     "heidSCN1", "plumSCN1", "whitSCN1", "jillSCN1", "puceSCN1", "blonSCN1", "bronSCN1", "marySCN1"}};
static const char *CAMPAIGN_TITLE[2][16] = {
    {"Pyre Light", "Flame Tongue", "Blade Splint", "Temper Edge", "Trial 1", "Sable Flame", "Burning Chrome", "Scorching Sand",
     "Trial 2", "Silver Staff", "Aquiline Fire", "Trial 3", "Cold Crescent", "Velvet Hammer", "Golden Spade", "Trial 4"},
    {"Silent Thunder", "Arkham Bridge", "Mirror Cage", "Bone Machine", "Trial 1", "Bouk Obelisk", "Umber Wall", "Rogue Chariot",
     "Trial 2", "Plum Wine", "Rust Heart", "Trial 3", "Armor Veil", "Iron Piston", "Bronze Anvil", "Trial 4"}};
static const int CAMPAIGN_TRIAL[2][16] = {{0,0,0,0,1,0,0,0,1,0,0,1,0,0,0,1}, {0,0,0,0,1,0,0,0,1,0,0,1,0,0,0,1}};
static int campaign_is_trial(int clan, int m) { return m >= 0 && m < 16 && CAMPAIGN_TRIAL[clan][m]; }   /* the mech is assigned */

static void shell_message(SDL_Renderer *rd, SDL_Texture *tx, int headless, const char *msg);
static int shell_dialog(SDL_Renderer *rd, SDL_Texture *tx, int headless, const char *msg, int def);
/* ---- the star (Star Configuration, screen 13, FUN_0003b420): formation 0-5, size 1..3, slots {mech, loadout, pilot
 * name}. The original has two star records of 0x80 bytes - 0x840dc (the player's: either clan's campaign, Instant Action
 * friendly) and 0x8415c (Instant Action enemy), PTR 0x841dc the current one (FUN_0003ab50) - {+0 formation, +4 slot
 * being edited, +8 maximum, +0xc size, +0x10 tonnage limit, +0x14 + 0x24 k: {int mech (table 0x83688 order = lance.c),
 * char loadout[16], char pilot[16]}}. They persist in MW2PRM.CFG (0x218 bytes at 0xa6394, the install dir): +0 return
 * screen, +4 / +8 the launch context, +0xc 1 when 0x840dc is current, +0x10 record 0x840dc, +0x90 record 0x8415c,
 * +0x114 pilot (MW2REG index, -1 none), +0x118 the sim's command line - written at every launch (FUN_000375a0 ->
 * FUN_0003a810 copies both records in) and read at every shell start (main 0x23599 -> FUN_000374c0 -> FUN_0003a850
 * copies them back), so the star survives the mission and a restart of the game. The port keeps the clans' stars in
 * record 0x840dc (one record, as the original) and writes it whenever the star changes (the port's shell does not
 * exit for a mission); the rest of the file is kept */
typedef struct { int formation, size; lance_slot slot[3]; } star_cfg;
static star_cfg g_star[4];   /* 0 / 1 the clans' stars, 2 / 3 Instant Action friendly / enemy (= g_ia) */
static const char *ia_pilot(void);
static void ia_load_scenario(void);
static void star_load(int clan)
{
    char p[700];
    FILE *f;
    star_cfg *st = &g_star[clan];
    int k;
    if (clan >= 2) {   /* the Instant Action star records 0x840dc / 0x8415c */
        int sd = clan - 2;
        char nm[3][16];
        if (!g_ia.loaded) ia_load_scenario();
        memset(st, 0, sizeof *st);
        st->formation = g_ia.form[sd];
        st->size = 0;
        prm_names(sd, nm, 0);   /* the names: the records' (0x840dc / 0x8415c) */
        for (k = 0; k < 3; k++) {
            st->slot[k].mech = g_ia.mech[sd][k];
            snprintf(st->slot[k].loadout, sizeof st->slot[k].loadout, "%s", g_ia.loadout[sd][k]);
            snprintf(st->slot[k].pilot, sizeof st->slot[k].pilot, "%s", nm[k]);
            if (g_ia.mech[sd][k] >= 0) st->size = k + 1;
        }
        if (st->size < 1) st->size = 1;
        return;
    }
    memset(st, 0, sizeof *st);
    st->size = 1;
    for (k = 0; k < 3; k++) { st->slot[k].mech = -1; snprintf(st->slot[k].pilot, sizeof st->slot[k].pilot, k ? "Friend %d" : "MechWarrior", k); }
    st->slot[0].mech = -1;   /* not chosen: each mission's own mech (BRF2 SDSC) */
    snprintf(p, sizeof p, "%s/MW2PRM.CFG", g_dir);
    if ((f = fopen(p, "rb"))) {
        uint8_t prm[0x218];
        if (fread(prm, 1, sizeof prm, f) == sizeof prm) {
            const uint8_t *r = prm + PRM_STAR0;
            int sz = (int)rd32le(r + 0xc), fm = (int)rd32le(r);
            if (sz >= 1 && sz <= 3 && fm >= 0 && fm <= 5) {
                st->formation = fm; st->size = sz;
                for (k = 0; k < 3; k++) {
                    const uint8_t *q = r + 0x14 + 0x24 * k;
                    int m = (int)rd32le(q);
                    st->slot[k].mech = m >= 0 && m < lance_mech_count() ? m : -1;
                    snprintf(st->slot[k].loadout, sizeof st->slot[k].loadout, "%.8s", (const char *)q + 4);
                    if (q[20]) snprintf(st->slot[k].pilot, sizeof st->slot[k].pilot, "%.15s", (const char *)q + 20);
                }
            }
        }
        fclose(f);
    }
    if (st->size < 1 || st->size > 3) st->size = 1;
    if (st->formation < 0 || st->formation > 5) st->formation = 0;
}
static void star_save(int clan)
{
    char p[700];
    FILE *f;
    if (clan >= 2) {
        int sd = clan - 2, k;
        char nm[3][16];
        for (k = 0; k < 3; k++) snprintf(nm[k], 16, "%.15s", g_star[clan].slot[k].pilot);
        prm_names(sd, nm, 1);
        g_ia.form[sd] = g_star[clan].formation;
        for (k = 0; k < 3; k++) {
            g_ia.mech[sd][k] = k < g_star[clan].size ? g_star[clan].slot[k].mech : -1;
            snprintf(g_ia.loadout[sd][k], 9, "%s", k < g_star[clan].size ? g_star[clan].slot[k].loadout : "");
        }
        return;
    }
    {   /* record 0x840dc in MW2PRM.CFG (read-modify-write; a new file starts as FUN_000375a0 would leave it: no pilot) */
        uint8_t prm[0x218], *r = prm + PRM_STAR0;
        const star_cfg *st = &g_star[clan];
        int k;
        memset(prm, 0, sizeof prm);
        wr32le(prm + 0x114, 0xffffffffu);
        snprintf(p, sizeof p, "%s/MW2PRM.CFG", g_dir);
        if ((f = fopen(p, "rb"))) { if (fread(prm, 1, sizeof prm, f) != sizeof prm) { /* short: the rest stays zero */ } fclose(f); }
        wr32le(prm + 0xc, 1);   /* 0x840dc current (DAT_000a63a0) */
        wr32le(r, (uint32_t)st->formation);
        if ((int)rd32le(r + 8) < st->size) wr32le(r + 8, (uint32_t)st->size);   /* the maximum: kept unless smaller */
        wr32le(r + 0xc, (uint32_t)st->size);
        for (k = 0; k < 3; k++) {
            uint8_t *q = r + 0x14 + 0x24 * k;
            wr32le(q, (uint32_t)st->slot[k].mech);   /* the strings' tails are left as they were */
            snprintf((char *)q + 4, 16, "%.8s", st->slot[k].loadout);
            snprintf((char *)q + 20, 16, "%.15s", st->slot[k].pilot);
        }
        if ((f = fopen(p, "wb"))) { fwrite(prm, 1, sizeof prm, f); fclose(f); }
    }
}
/* the campaign star back to the mission's own (main loop 0x36700 case 0xb: entering the Ready Room from the clan
 * hall (1) or the debriefing (3) runs FUN_0003ab50(0, 0, 3, 1, 100) then FUN_000291b0(<mission>, 1): formation 0,
 * maximum / size / tonnage from BRF2 SDSC and every slot's loadout from it (FUN_0003a8a0), so a 'Mech accepted or
 * customized in the Mech Lab holds only until the room is next entered that way - not across missions or replays
 * from the Ready Room; the FREEBIRTHTOAD mission pick (FUN_00037a50 default case) does the same. The pilots' names stay. */
static void star_reset_mission(int clan, int mission)
{
    star_cfg *st = &g_star[clan];
    mission_star ms;
    int k;
    if (clan < 0 || clan > 1 || mission < 0 || mission > 15) return;
    star_load(clan);
    ms = mission_sdsc(CAMPAIGN_SCEN[clan][mission]);
    st->formation = 0;
    st->size = ms.ok ? ms.def : 1;
    for (k = 0; k < 3; k++) {
        st->slot[k].mech = -1;
        st->slot[k].loadout[0] = 0;
        if (ms.ok && k < ms.size && ms.loadout[k][0] && mech_index_of(ms.loadout[k]) >= 0) {
            st->slot[k].mech = mech_index_of(ms.loadout[k]);
            snprintf(st->slot[k].loadout, sizeof st->slot[k].loadout, "%s", ms.loadout[k]);
        }
    }
    star_save(clan);
}

/* the engine table (0x7f6cc, 79 x {rating, mass x 100, manufacturer}: ratings 10..400 in steps of 5); the ENGINE page's
 * "Manufactur" line is the entry of the design's engine (0x2bf80: object +0x24 -> the index, + 10000 for an XL -> % 10000) */
static const char *const ENGINE_MAKER[79] = {
    "Omni", "GM", "Pitban", "Omni", "Nissan", "VOX", "GM", "GM", "DAV", "VOX", "Leenex", "Nissan", "Omni", "GM",
    "VOX", "DAV", "DAV", "Nissan", "Hermes", "DAV", "GM", "GM", "GM", "Vlar", "Magna", "Hermes", "Leenex", "Omni",
    "GM", "GM", "LTV", "VOX", "DAV", "Omni", "GM", "GM", "DAV", "Nissan", "Nissan", "Vlar", "GM", "Core Tex", "DAV",
    "VOX", "Leenex", "GM", "Pitban", "Magna", "Magna", "Strand", "Magna", "Vlar", "GM", "Core Tex", "VOX", "Pitban",
    "Omni", "GM", "Vlar", "GM", "Magna", "GM", "Pitban", "VOX", "VOX", "Leenex", "VOX", "Vlar", "Magna", "LTV",
    "Hermes", "Hermes", "Magna", "GM", "GM", "LTV", "Magna", "Hermes", "LTV"};
static const char *engine_maker(int rating) { int i = (rating - 10) / 5; return ENGINE_MAKER[i < 0 ? 0 : i > 78 ? 78 : i]; }
/* ---- the Mech Lab (screen 9, FUN_000339e0): chassis / variant choice (CUSTOMIZE: run_customize below);
 * the 18 shell mechs; variants = the archive's MEK records <code>NN... */
/* the variant list (FUN_00032870, table 0xa5944: 200 x 13 bytes): entry 0 "<code>00std" (format 0x76e4d), then
 * "<code>NNstd" for NN 1..99 when the archive has it (0x1cf00), then the player's MEK\<code>NNusr.mek at 100 + NN - so
 * only the standard and user variants, in number order (the archive's TRN / AFU / DMG / TPE / SPC records are not
 * offered) */
static void lab_mek_folder(char path[PORTCFG_PATH])
{
    if (dp_resolve_in(g_dir, "MEK", path, PORTCFG_PATH) != 0)
        snprintf(path, PORTCFG_PATH, "%s/MEK", g_dir);
}

static int lab_save_variant(const char *code, int number, const uint8_t *data, size_t size)
{
    char dir[PORTCFG_PATH], path[PORTCFG_PATH + 16];
    if (!size) return -1;
    lab_mek_folder(dir);
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    snprintf(path, sizeof path, "%s/%.3s%02dusr.mek", dir, code, number);
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef _WIN32
    flags |= O_BINARY;
#endif
    int fd = open(path, flags, 0666);
    if (fd < 0) return -1;
    FILE *file = fdopen(fd, "wb");
    int ok = 0;
    if (file) {
        ok = fwrite(data, 1, size, file) == size;
        if (fclose(file) != 0) ok = 0;
    } else close(fd);
    if (!ok) remove(path);
    return ok ? 0 : -1;
}

static int mek_variants(const char *code, char out[][9], int max)
{
    char path[PORTCFG_PATH], err[256], nm[16];
    prj_archive *a;
    int t, i, n = 0, nn;
    if ((a = prj_open(gpath("MW2.PRJ"), err, sizeof err))) {
        t = prj_find_type(a, "MEK");
        for (nn = 0; t >= 0 && nn < 100 && n < max; nn++) {
            snprintf(nm, sizeof nm, "%.3s%02dstd", code, nn);
            if (nn > 0 && prj_find_id(a, t, nm) < 0) continue;
            for (i = 0; nm[i]; i++) if (nm[i] >= 'A' && nm[i] <= 'Z') nm[i] = (char)(nm[i] + 32);
            memcpy(out[n++], nm, 9);   /* 8 characters and the terminator */
        }
        prj_close(a);
    }
    {   /* the player's designs: <install>/MEK/<code>NNusr.mek (any case), by NN */
        char usr[100][9];
        DIR *dd;
        struct dirent *de;
        memset(usr, 0, sizeof usr);
        lab_mek_folder(path);
        if ((dd = opendir(path))) {
            while ((de = readdir(dd))) {
                const char *f = de->d_name;
                if (strlen(f) == 12 && strncasecmp(f, code, 3) == 0 && isdigit((unsigned char)f[3]) && isdigit((unsigned char)f[4]) &&
                    strncasecmp(f + 5, "usr.mek", 7) == 0) {
                    int k, v = (f[3] - '0') * 10 + (f[4] - '0');
                    memcpy(usr[v], f, 8); usr[v][8] = 0;
                    for (k = 0; usr[v][k]; k++) if (usr[v][k] >= 'A' && usr[v][k] <= 'Z') usr[v][k] = (char)(usr[v][k] + 32);
                }
            }
            closedir(dd);
        }
        for (nn = 0; nn < 100 && n < max; nn++) if (usr[nn][0]) memcpy(out[n++], usr[nn], 9);
    }
    return n;
}
/* the shell's mech table 0x83684: picture code (SMK\AWOMP<code>.SHP / AJFMP / AIAMP), in the lance list's order */
static const char *MECH_PIC[18] = {"ds", "kf", "jn", "bh", "sc", "md", "lo", "rf", "su", "mc", "mw", "wh", "mr", "ms", "da", "el", "ta", "bm"};
/* the component table (BattleTech construction, Clan technology): matches the original's panel for the retail designs
 * (Mad Dog: engine 300 XL 9.5, gyro 3, cockpit 3, heat sinks 12 (24) 2, internal Std 6, armour Ferro 8.5, weapons 26, ammo 2) */
static double engine_std_tons(int r)
{
    static const double T[] = {   /* standard fusion engine, ratings 10..400 step 5 */
        0.5,0.5,0.5,0.5,1,1,1,1,1.5,1.5,1.5,2,2,2,2.5,2.5,3,3,3,3.5,3.5,4,4,4,4.5,4.5,5,5,5.5,5.5,6,6,6,7,7,7.5,7.5,8,8.5,8.5,
        9,8.5,10,10,10.5,11,11.5,12,12.5,13,13.5,14,14.5,15.5,16,16.5,17.5,18,19,19.5,20.5,21.5,22.5,23.5,24,25.5,27,28.5,29.5,31.5,
        33,34.5,36.5,38.5,41,43.5,46,49,52.5};   /* MW2SHELL table 0x7f6cc {rating, tons x 100, name}: 215 -> 8.5, 330 -> 24 as stored */
    int k = r / 5 - 2;
    if (k < 0) k = 0;
    if (k >= (int)(sizeof T / sizeof T[0])) k = (int)(sizeof T / sizeof T[0]) - 1;
    return T[k];
}
static int armor_capacity(int halftons, int ferro)
{
    return ((int)lround(halftons * 50.0 * (ferro ? 19.2 : 16.0)) + 49) / 100;
}
/* 0x314a4: load the fitted points and round their mass to the nearest half ton. */
static int armor_halftons(int pts, int ferro)
{
    int x = (int)(pts * (ferro ? 1 / 19.2 : 0.0625) * 100.0);
    return (2 * x + 50) / 100;
}
static int masc_tons(int tonnage) { return (tonnage * 4 + 50) / 100; }   /* 0x31661: tons / 25 rounded half up (tons and slots) */
typedef struct { double engine, gyro, cockpit, sinks, jets, internal, armor, weapons, ammo, equip, used; int rating, xl, nsinks, dissip, njets, endo, ferro, dbl; } mek_mass;
static int heat_sink_count(int mass) { return 10 + (mass + 50) / 100; }   /* DOS 0x2c086 / 0x3385d, signed rounding */

static void mek_masses(const mek_def *d, mek_mass *m)
{
    char nb[64];
    int k, sl, pts = 0;
    memset(m, 0, sizeof *m);
    m->rating = (int)(d->walk_mp * d->tonnage);
    for (k = 0; k < MEK_LOC_COUNT; k++) {
        pts += (int)(d->loc[k].armor + d->loc[k].rear_armor);
        for (sl = 0; sl < d->loc[k].slot_count && sl < MEK_SLOTS; sl++) {
            const char *n;
            if (!d->loc[k].slots[sl]) continue;
            n = mek_item_name(d->loc[k].slots[sl], nb, sizeof nb);
            if ((k == MEK_RT || k == MEK_LT) && strcmp(n, "Engine") == 0) m->xl = 1;
            if (strstr(n, "Ferro")) m->ferro = 1;
            if (strstr(n, "Endo")) m->endo = 1;
        }
    }
    m->engine = m->xl ? engine_std_tons(m->rating) / 2.0 : engine_std_tons(m->rating);   /* XL: exactly half (quarter tons) */
    m->gyro = ceil(m->rating / 100.0);
    m->cockpit = 3;
    /* heat sinks (MW2SHELL load, FUN_00030db0): double when any 6001 slot is present; else double only when the design
     * is over its mass with single sinks, the extra sinks weigh 10 t or more and the count is even; else single */
    const int stored_dissipation = (int)d->heat_sinking;
    m->dbl = 0;
    for (k = 0; k < MEK_LOC_COUNT && !m->dbl; k++)
        for (sl = 0; sl < d->loc[k].slot_count && sl < MEK_SLOTS; sl++) if (d->loc[k].slots[sl] == 6001) { m->dbl = 1; break; }
    m->sinks = (m->dbl ? stored_dissipation * 0.5 : stored_dissipation) - 10;
    m->njets = (int)d->jump_mp;
    m->jets = m->njets * (d->tonnage <= 55 ? 0.5 : d->tonnage <= 85 ? 1.0 : 2.0);
    m->internal = m->endo ? d->tonnage / 20.0 : d->tonnage / 10.0;   /* exact, as the shell */
    m->armor = armor_halftons(pts, m->ferro) * 0.5;
    for (k = 0; k < d->item_count; k++) {
        int w = (int)(d->items[k].id / 100);
        if (d->items[k].id >= 5000 || w >= mek_weapon_count) continue;
        m->weapons += mek_weapons[w].weight_x100 / 100.0;   /* every MEK item, the anti-missile system too: the weapons
                                                              * mass (FUN_00030db0: list 0xa48c8 from the MEK items, 0x7faa4
                                                              * per item into 0xa4840); equipment is MASC only (0xa4850) */
    }
    m->ammo = d->link_count;
    for (k = 0; k < MEK_LOC_COUNT && m->equip == 0; k++)   /* MASC (a 5001 slot anywhere): (tons x 4 + 50) / 100 (0x31720: 0xa4850) */
        for (sl = 0; sl < d->loc[k].slot_count && sl < MEK_SLOTS; sl++) if (d->loc[k].slots[sl] == 5001) { m->equip = masc_tons((int)d->tonnage); break; }
    m->used = m->engine + m->gyro + m->cockpit + m->sinks + m->jets + m->internal + m->armor + m->weapons + m->ammo + m->equip;
    if (!m->dbl && m->used > d->tonnage + 1e-9 && m->sinks >= 10 && stored_dissipation % 2 == 0) {
        m->dbl = 1;
        m->sinks = stored_dissipation * 0.5 - 10;
        m->used = m->engine + m->gyro + m->cockpit + m->sinks + m->jets + m->internal + m->armor + m->weapons + m->ammo + m->equip;
    }
    m->nsinks = heat_sink_count((int)(m->sinks * 100));
    m->dissip = m->nsinks * (m->dbl ? 2 : 1);
}
static int load_mek(const char *loadout, mek_def *d)
{
    char err[256], up[16];
    prj_archive *a;
    int k, rc;
    snprintf(up, sizeof up, "%s", loadout);
    for (k = 0; up[k]; k++) if (up[k] >= 'a' && up[k] <= 'z') up[k] = (char)(up[k] - 32);
    a = prj_open(gpath("MW2.PRJ"), err, sizeof err);
    rc = mek_load(a, up, d);   /* the archive, else MEK\<name>.MEK */
    if (a) prj_close(a);
    return rc;
}
static int mech_lab_kdmt(int clan)   /* the mission's tonnage limit (BRF2 SDSC); 100 outside the campaign */
{
    int reg;
    reg_load();
    reg = reg_selected(clan);
    if (reg >= 0 && g_reg[reg].rank >= 0 && g_reg[reg].rank < 16) {
        mission_star ms = mission_sdsc(CAMPAIGN_SCEN[clan][g_reg[reg].rank]);
        if (ms.ok && ms.tons > 0) return ms.tons;
    }
    return 100;
}

/* ==== the Mech Lab editor (CUSTOMIZE): laid out from DOS captures (docs/reference/dos_customize_*.png).
 * A working copy of the design plus a pool of unassigned critical slots (one entry per slot). Clan rules:
 * engine rating = walk MP x tonnage (FASTER / SLOWER), rating / 25 heat sinks inside the engine (no slots), the first 10
 * sinks free; double heat sinks 2 slots; jump jets 1 slot each (at most walk MP); XL engine 2 slots in each side torso;
 * Endo-steel 7 slots (half the internal mass); Ferro-fibrous 7 slots (19.2 points a ton, else 16); armour bought in half
 * tons, at most 9 in the head and twice the internal structure elsewhere; weapons their table's slots; ammo 1 slot a ton;
 * MASC (tons x 4 + 50) / 100 tons and slots (0x31661, masc_tons). Slot ids as in the MEK data (equipment base + instance / side). */
typedef struct {
    mek_def  d;
    int      halftons;            /* armor mass in half-ton increments */
    int      armor_factor;        /* points available for allocation */
    uint16_t pool[128];
    int      npool;
    int      page;                /* 0 engine, 3 heat sinks, 4 jump jets, 5 internal, 6 armor, 7 weapons, 8 ammo, 9 equipment, 10 criticals */
    int      armor_loc, crit_loc, sel_fit, sel_table, sel_pool;
    int      masc;                /* tons */
    int      dbl;                 /* double heat sinks (else single: 1 slot, dissipation 1 each) */
    int      sink_mass;           /* hundredths of a ton above the ten free heat sinks */
} medit;
/* MW2SHELL's location names (0x7f57c), used by index as they stand: 1 Right Torso, 3 Left Torso, 4 Right Arm, 5 Left Arm,
 * 6 Right Leg, 7 Left Leg (the engine's "... Selected" list agrees). mek.h's MEK_RT / MEK_LT etc. name the other way round. */
static const int ARMOR_ORDER[8] = {0, 1, 2, 3, 4, 5, 6, 7};
static const char *ARMOR_NAME[8] = {"Head", "Right Torso", "Center Torso", "Left Torso", "Right Arm", "Left Arm", "Right Leg", "Left Leg"};
static const int INTERNAL_ORDER[8] = {0, 1, 2, 3, 4, 5, 6, 7};   /* as the Armor page (DOS) */
static const char *LOC_NAME[8] = {"Head", "Right Torso", "Center Torso", "Left Torso", "Right Arm", "Left Arm", "Right Leg", "Left Leg"};
#define TABLE_N 27
static const int TABLE_W[TABLE_N] = {22, 23, 24, 21, 25, 26, 27, 11, 12, 13, 14, 15, 10, 16, 17, 18, 19, 6, 5, 4, 9, 8, 7, 3, 2, 1, 0};   /* the WEAPONS TABLE */
static const int TABLE_Y[TABLE_N] = {86, 97, 108, 119, 130, 141, 152, 174, 185, 196, 207, 218, 229, 240, 251, 262, 273, 295, 306, 317, 328, 339, 350, 361, 372, 383, 394};

static int ed_selected_weapon_type(const medit *e)
{
    if (e->sel_table >= 0) return TABLE_W[e->sel_table];
    if (e->sel_fit >= 0) return (int)(e->d.items[e->sel_fit].id / 100);
    return -1;
}

static int ed_rating(const medit *e) { return (int)(e->d.walk_mp * e->d.tonnage); }
static int ed_count(const medit *e, uint16_t id)   /* slots holding id, placed or pooled */
{
    int n = 0, l, k;
    for (l = 0; l < MEK_LOC_COUNT; l++) for (k = 0; k < e->d.loc[l].slot_count; k++) if (e->d.loc[l].slots[k] == id) n++;
    for (k = 0; k < e->npool; k++) if (e->pool[k] == id) n++;
    return n;
}
static int ed_has_base(const medit *e, int base)   /* any slot with an id in base+1 .. base+49 */
{
    int k;
    for (k = 1; k < 50; k++) if (ed_count(e, (uint16_t)(base + k))) return 1;
    return 0;
}
static uint16_t ed_free_id(const medit *e, int base)
{
    int k;
    for (k = 1; k < 99; k++) if (!ed_count(e, (uint16_t)(base + k))) return (uint16_t)(base + k);
    return (uint16_t)(base + 99);
}
static void ed_pool_add(medit *e, uint16_t id, int n) { while (n-- > 0 && e->npool < 128) e->pool[e->npool++] = id; }
static int ed_remove(medit *e, uint16_t id, int n)   /* n slots of id: the pool first, then the 'Mech; returns how many */
{
    int k, l, done = 0;
    for (k = e->npool - 1; k >= 0 && done < n; k--) if (e->pool[k] == id) { memmove(e->pool + k, e->pool + k + 1, (size_t)(e->npool - k - 1) * 2); e->npool--; done++; }
    for (l = MEK_LOC_COUNT - 1; l >= 0 && done < n; l--) for (k = e->d.loc[l].slot_count - 1; k >= 0 && done < n; k--) if (e->d.loc[l].slots[k] == id) { e->d.loc[l].slots[k] = 0; done++; }
    return done;
}
static int ed_is_xl(const medit *e)
{
    int k;
    for (k = 0; k < e->d.loc[MEK_RT].slot_count; k++) if (e->d.loc[MEK_RT].slots[k] == 5850) return 1;
    return 0;
}
static void ed_sync_sinks(medit *e)   /* heat sinks beyond the engine's capacity (rating / 25) take 2 slots each if double, else 1 */
{
    int per = e->dbl ? 2 : 1, need = 10 + e->sink_mass / 100 - ed_rating(e) / 25, have = 0, k;
    if (need < 0) need = 0;
    for (k = 1; k < 99; k++) if (ed_count(e, (uint16_t)(6000 + k))) have++;
    while (have < need) { ed_pool_add(e, ed_free_id(e, 6000), per); have++; }
    while (have > need) { for (k = 98; k >= 1; k--) if (ed_count(e, (uint16_t)(6000 + k))) { ed_remove(e, (uint16_t)(6000 + k), 9); break; } have--; }
}
static int ed_armor_alloc(const medit *e)
{
    int l, n = 0;
    for (l = 0; l < MEK_LOC_COUNT; l++) n += (int)(e->d.loc[l].armor + e->d.loc[l].rear_armor);
    return n;
}
static int ed_ferro(const medit *e) { return ed_has_base(e, 9000); }
static int ed_endo(const medit *e) { return ed_has_base(e, 8000); }
static void ed_trim_armor(medit *e)   /* FUN_0002bbd0: take points off until the allocation fits, round-robin from a
                                        * remembered location, front then rear in each */
{
    static int at;
    const int factor = armor_capacity(e->halftons, ed_ferro(e));
    int alloc = 0, l;
    e->armor_factor = factor;
    for (l = 0; l < MEK_LOC_COUNT; l++) alloc += (int)(e->d.loc[l].armor + e->d.loc[l].rear_armor);
    while (alloc > factor) {
        mek_loc *L = &e->d.loc[at];
        if (L->armor > 0) { L->armor--; alloc--; }
        if (alloc <= factor) break;
        if (L->rear_armor > 0) { L->rear_armor--; alloc--; }
        if (++at > 7) at = 0;
    }
}
static int ed_loc_max(const medit *e, int l) { return l == MEK_HEAD ? 9 : 2 * (int)e->d.loc[l].internal; }
static void ed_split_links(medit *e);
static void ed_init(medit *e, const mek_def *d)
{
    memset(e, 0, sizeof *e);
    e->d = *d;
    e->armor_factor = ed_armor_alloc(e);   /* 0x31460: the saved points set the initial allowance */
    e->halftons = armor_halftons(e->armor_factor, ed_ferro(e));
    e->sel_fit = e->sel_table = e->sel_pool = -1;
    e->crit_loc = MEK_HEAD;
    if (ed_count(e, 5001)) e->masc = masc_tons((int)e->d.tonnage);
    ed_split_links(e);
    mek_mass mm;
    mek_masses(&e->d, &mm);
    e->dbl = mm.dbl;
    e->sink_mass = (int)(mm.sinks * 100);
}
static medit g_lab_test;
static void ed_masses(const medit *e, mek_mass *m)
{
    mek_masses(&e->d, m);
    /* Endo-steel / Ferro-fibrous count once chosen, their 7 slots placed or still unassigned in the pool (mek_masses only
     * sees placed slots: choosing Endo added criticals to assign but saved no mass - user report) */
    m->endo = ed_endo(e); m->ferro = ed_ferro(e);
    m->internal = m->endo ? e->d.tonnage / 20.0 : e->d.tonnage / 10.0;
    m->dbl = e->dbl;
    m->nsinks = heat_sink_count(e->sink_mass);
    m->dissip = m->nsinks * (e->dbl ? 2 : 1);
    m->sinks = e->sink_mass / 100.0;
    m->armor = e->halftons * 0.5;
    m->equip = e->masc;   /* MASC placed or still in the pool */
    m->used = m->engine + m->gyro + m->cockpit + m->sinks + m->jets + m->internal + m->armor + m->weapons + m->ammo + m->equip;
}
/* the items: weapons first, then ammo links */
static void ed_add_ammo(medit *e, int item);
/* the shell's limits (0x2efdc..): 10 weapons, 10 ammo bins a weapon, 25 bins in all, 78 unassigned entries */
static int ed_ammo_bins(const medit *e, uint32_t wid)
{
    int k, n = 0;
    for (k = e->d.item_count; k < e->d.item_count + e->d.link_count; k++) if (e->d.items[k].linked_id == (int32_t)wid) n++;
    return n;
}
/* Ammo bins as MW2SHELL keeps them: a table of 25 (0xa4864, -1 empty, kept packed) of internal ids 10000 + weapon id x
 * 100 + bin, the bin numbered per weapon from 1 - at load (0x310e2) in the file's link order, by ADD AMMO / ADD WEAPON
 * (0x2f590 / 0x2eee0) as that weapon's bins + 1, and DELETE AMMO (0x2f820) takes the weapon's highest bin (#n) wherever
 * it sits; deleting (0x2b0d0) packs the table and numbers the weapon's later bins down. So a bin's number is its rank
 * among its weapon's links in the link order. The port keeps the MEK's own form in the editor - a link record {id,
 * weapon} per bin, its id (a 16-bit token >= 10000, unique) in the slots - and numbers a bin by that rank (ed_bin_no).
 * The save (0x30732) writes each link id as 10000 + weapon type x 100 + 1 + the earlier links of that type, in table
 * order, and the slots by that id (ed_renumber_links) - as the retail files are (TBR: 11001 / 11002 / 10001 / 10002) */
static int ed_link_of(const medit *e, uint32_t tok)
{
    int k;
    for (k = e->d.item_count; k < e->d.item_count + e->d.link_count; k++) if (e->d.items[k].id == tok) return k;
    return -1;
}
static int ed_bin_no(const medit *e, int k)   /* 1-based: the link's rank among its weapon's links */
{
    int j, n = 0;
    for (j = e->d.item_count; j <= k; j++) if (e->d.items[j].linked_id == e->d.items[k].linked_id) n++;
    return n;
}
static uint16_t ed_new_token(const medit *e, uint32_t wid)   /* an unused link id in the save's form, type x 100 + 10001.. */
{
    uint32_t t = 10001 + (wid / 100) * 100;
    while (t < 65535 && (ed_link_of(e, t) >= 0 || ed_count(e, (uint16_t)t))) t++;
    return (uint16_t)t;
}
/* the file's ids (0x30732..0x30803): links in table order, id = type x 100 + 10001, + 1 for each earlier link given that id;
 * every slot holding a link's old id gets its new one */
static void ed_renumber_links(mek_def *d)
{
    uint32_t old[MEK_MAX_ITEMS];
    int k, j, l, s;
    for (k = d->item_count; k < d->item_count + d->link_count; k++) {
        uint32_t id = 10001 + ((uint32_t)d->items[k].linked_id / 100) * 100;
        for (j = d->item_count; j < k; j++) if (d->items[j].id == id) id++;
        old[k] = d->items[k].id;
        d->items[k].id = id;
    }
    for (l = 0; l < MEK_LOC_COUNT; l++)
        for (s = 0; s < d->loc[l].slot_count; s++) {
            uint16_t v = d->loc[l].slots[s];
            if (v < 10000) continue;
            for (k = d->item_count; k < d->item_count + d->link_count; k++) if (old[k] == v) { d->loc[l].slots[s] = (uint16_t)d->items[k].id; break; }
        }
}
/* a design whose links share an id (the port's saves before 2026-10-21 gave every bin of a weapon 10000 + its id): each
 * bin a token of its own, the n-th slot holding the shared id going to the n-th link with it (port repair; MW2SHELL's
 * load maps a slot to the first link with its id) */
static void ed_split_links(medit *e)
{
    mek_def *d = &e->d;
    int k, j, l, s;
    for (k = d->item_count + 1; k < d->item_count + d->link_count; k++) {
        int dup = 0, nth = 0, seen = 0;
        for (j = d->item_count; j < k; j++) if (d->items[j].id == d->items[k].id) { dup = 1; nth++; }
        if (!dup) continue;
        {
            uint32_t was = d->items[k].id;
            uint16_t t = ed_new_token(e, (uint32_t)d->items[k].linked_id);
            d->items[k].id = t;
            for (l = 0; l < MEK_LOC_COUNT && seen <= nth; l++)
                for (s = 0; s < d->loc[l].slot_count; s++)
                    if (d->loc[l].slots[s] == was && seen++ == nth) { d->loc[l].slots[s] = t; break; }
        }
    }
}
static void ed_add_weapon(medit *e, int w)   /* ADD WEAPON (0x2eee0): the weapon, plus a ton of its ammo when it uses any */
{
    mek_def *d = &e->d;
    uint32_t id;
    int inst = 1, k;
    if (d->item_count >= 10 || d->item_count + d->link_count >= MEK_MAX_ITEMS || e->npool + mek_weapons[w].crits > 78) return;
    for (k = 0; k < d->item_count; k++) if (d->items[k].id / 100 == (uint32_t)w && d->items[k].id < 5000) inst++;   /* the type's weapons + 1 */
    id = (uint32_t)(w * 100 + inst);
    memmove(d->items + d->item_count + 1, d->items + d->item_count, (size_t)d->link_count * sizeof d->items[0]);
    d->items[d->item_count].id = id; d->items[d->item_count].linked_id = -1;
    d->item_count++;
    ed_pool_add(e, (uint16_t)id, mek_weapons[w].crits);
    if (mek_weapons[w].ammo_per_ton > 0) ed_add_ammo(e, d->item_count - 1);
}
static void ed_drop_link(medit *e, int k)   /* the link and every slot holding it (0x2b0d0) */
{
    mek_def *d = &e->d;
    uint16_t tok = (uint16_t)d->items[k].id;
    memmove(d->items + k, d->items + k + 1, (size_t)(d->item_count + d->link_count - k - 1) * sizeof d->items[0]);
    d->link_count--;
    ed_remove(e, tok, 99);
}
static void ed_del_ammo(medit *e, uint32_t wid)   /* DELETE AMMO (0x2f820): the weapon's bin #n, placed or not */
{
    mek_def *d = &e->d;
    int k;
    for (k = d->item_count + d->link_count - 1; k >= d->item_count; k--)
        if (d->items[k].linked_id == (int32_t)wid) { ed_drop_link(e, k); return; }
}
static void ed_del_weapon(medit *e, int item)   /* DELETE WEAPON (0x2f230): the weapon and its bins; the type's later
                                                  * weapons number down (0x2b0d0: their slots, and their bins' weapon) */
{
    mek_def *d = &e->d;
    uint32_t id = d->items[item].id;
    int k, l, s;
    for (k = d->item_count + d->link_count - 1; k >= d->item_count; k--) if (d->items[k].linked_id == (int32_t)id) ed_drop_link(e, k);
    ed_remove(e, (uint16_t)id, 99);
    memmove(d->items + item, d->items + item + 1, (size_t)(d->item_count + d->link_count - item - 1) * sizeof d->items[0]);
    d->item_count--;
    e->sel_fit = -1;
    for (k = 0; k < d->item_count; k++) {
        if (d->items[k].id < 5000 && d->items[k].id / 100 < (unsigned)mek_weapon_count) {
            e->sel_fit = k;
            break;
        }
    }
    if (id >= 5000) return;
    for (k = 0; k < d->item_count; k++) if (d->items[k].id / 100 == id / 100 && d->items[k].id % 100 > id % 100) d->items[k].id--;
    for (k = d->item_count; k < d->item_count + d->link_count; k++)
        if (d->items[k].linked_id >= 0 && (uint32_t)d->items[k].linked_id / 100 == id / 100 && (uint32_t)d->items[k].linked_id % 100 > id % 100) d->items[k].linked_id--;
    for (l = 0; l < MEK_LOC_COUNT; l++)
        for (s = 0; s < d->loc[l].slot_count; s++) {
            uint16_t v = d->loc[l].slots[s];
            if (v < 5000 && v / 100 == id / 100 && v % 100 > id % 100) d->loc[l].slots[s]--;
        }
    for (k = 0; k < e->npool; k++) if (e->pool[k] < 5000 && e->pool[k] / 100 == id / 100 && e->pool[k] % 100 > id % 100) e->pool[k]--;
}
static void ed_add_ammo(medit *e, int item)   /* ADD AMMO (0x2f590): a bin numbered the weapon's bins + 1, to the unassigned list */
{
    mek_def *d = &e->d;
    uint32_t id = d->items[item].id;
    uint16_t tok;
    if (d->item_count + d->link_count >= MEK_MAX_ITEMS || mek_weapons[id / 100].ammo_per_ton <= 0) return;
    if (d->link_count >= 25 || ed_ammo_bins(e, id) >= 10 || e->npool >= 78) return;
    tok = ed_new_token(e, id);
    d->items[d->item_count + d->link_count].id = tok;
    d->items[d->item_count + d->link_count].linked_id = (int32_t)id;
    d->link_count++;
    ed_pool_add(e, tok, 1);
}
static int ed_removable(uint16_t id)   /* items the player may move: not the structure */
{
    return id && !(id >= 5300 && id < 6000 && !(id >= 5400 && id < 5500));
}
static int ed_toggle_actuator(medit *e, int arm, int hand)   /* arm: location 4 (right, 5401 / 5451) or 5 (left, 5402 / 5452) */
{   /* 0x300d0 / 0x30186: the lower arm always in slot 2, the hand in slot 3 - whatever is there goes to the unassigned
     * list; the two are independent (removing one leaves the other) */
    mek_loc *l = &e->d.loc[arm];
    uint16_t side = (uint16_t)(arm == 4 ? 1 : 2), want = (uint16_t)((hand ? 5450 : 5400) + side);
    int k, at = hand ? 3 : 2;
    for (k = 0; k < l->slot_count; k++) if (l->slots[k] == want) { l->slots[k] = 0; return 1; }
    if (at >= l->slot_count) return 0;
    if (l->slots[at]) {
        uint16_t was = l->slots[at];
        int n = 0;
        for (k = 0; k < l->slot_count; k++) if (l->slots[k] == was) { l->slots[k] = 0; n++; }
        ed_pool_add(e, was, n);
    }
    l->slots[at] = want;
    return 1;
}
static int ed_has_actuator(const medit *e, int arm, int hand)
{
    uint16_t id = (uint16_t)((hand ? 5450 : 5400) + (arm == 4 ? 1 : 2));
    int k;
    for (k = 0; k < e->d.loc[arm].slot_count; k++) if (e->d.loc[arm].slots[k] == id) return 1;
    return 0;
}
/* CUSTOMIZE's critical-slot texts as the shell prints them. Location slots (0x2cb30): empty "-", weapons "%s #%d" (the
 * table 0x7fab0 name, instance id % 100), equipment "%s" from the table 0x7f4c4 by id / 50, ammo "Ammo (%s #%d) #%d"
 * (weapon, instance, bin). The unassigned list (0x2ccf0), one line per item: "%s #%d (%d)", "%s (%d)", "Ammo (%s #%d)
 * #%d (%d)" with the item's slot count; an ammo bin by its weapon and number (see ed_bin_no) */
static const char *crit_equip_name(int id)
{
    static const struct { int base; const char *name; } EQ[] = {   /* 0x7f4c4 */
        {5000, "MASC"}, {5050, "Targeting Computer"}, {5100, "ECM"}, {5150, "Artemis IV"}, {5200, "Beagle Active Probe"},
        {5250, "TAG"}, {5300, "Shoulder"}, {5350, "Upper Arm Actuator"}, {5400, "Lower Arm Actuator"}, {5450, "Hand Actuator"},
        {5500, "Hip"}, {5550, "Upper Leg Actuator"}, {5600, "Lower Leg Actuator"}, {5650, "Foot Actuator"}, {5700, "Sensors"},
        {5750, "Cockpit"}, {5800, "Gyro"}, {5850, "Engine"}, {5900, "Life Support"}, {6000, "Heat Sink"}, {7000, "Jump Jet"},
        {8000, "Endo Steel"}, {9000, "Ferro-Fibrous"}};
    int k;
    for (k = (int)(sizeof EQ / sizeof EQ[0]) - 1; k >= 0; k--) if (EQ[k].base / 50 == id / 50) return EQ[k].name;
    return NULL;
}
static void crit_text(const medit *e, int loc, int s, int pool_j, char *t, size_t tn)
{
    uint16_t id = loc >= 0 ? e->d.loc[loc].slots[s] : e->pool[pool_j];
    int cnt = 1, k;
    const char *nm;
    if (loc < 0 && id < 10000) for (cnt = 0, k = 0; k < e->npool; k++) if (e->pool[k] == id) cnt++;   /* the item's slots */
    if (id == 0) snprintf(t, tn, "-");
    else if (id < 5000 && id / 100 < mek_weapon_count) {
        if (loc >= 0) snprintf(t, tn, "%s #%d", mek_weapons[id / 100].name, id % 100);
        else snprintf(t, tn, "%s #%d (%d)", mek_weapons[id / 100].name, id % 100, cnt);
    } else if (id >= 10000 && ed_link_of(e, id) >= 0 && (uint32_t)e->d.items[ed_link_of(e, id)].linked_id / 100 < (uint32_t)mek_weapon_count) {
        int k2 = ed_link_of(e, id), w = e->d.items[k2].linked_id, bin = ed_bin_no(e, k2);   /* the bin's weapon and number */
        if (loc >= 0) snprintf(t, tn, "Ammo (%s #%d) #%d", mek_weapons[w / 100].name, w % 100, bin);
        else snprintf(t, tn, "Ammo (%s #%d) #%d (%d)", mek_weapons[w / 100].name, w % 100, bin, 1);
    } else if ((nm = crit_equip_name(id))) {
        if (loc >= 0) snprintf(t, tn, "%s", nm); else snprintf(t, tn, "%s (%d)", nm, cnt);
    } else snprintf(t, tn, "BAD CRITICAL %d", id);
}
static int crit_pool_line(const medit *e, int j)   /* j starts an unassigned line: every ammo bin, else an item's first slot */
{
    int q;
    if (e->pool[j] >= 10000) return 1;
    for (q = 0; q < j; q++) if (e->pool[q] == e->pool[j]) return 0;
    return 1;
}
static int ed_single(uint16_t id);
/* assign the selected pool item into location loc (FUN_0002ae40): the whole item into the location's first free slots,
 * not necessarily together; ammo bins one at a time. Returns 1 placed, -1 not enough free slots, -2 jump jets outside
 * the torso / legs (0x2fbad) */
static int ed_assign(medit *e, int loc, int s)
{
    mek_loc *l = &e->d.loc[loc];
    uint16_t id;
    int n, k, need, nfree = 0;
    (void)s;
    if (e->sel_pool < 0 || e->sel_pool >= e->npool) return 0;
    id = e->pool[e->sel_pool];
    if (id >= 7000 && id < 8000 && (loc == 0 || loc == 4 || loc == 5)) return -2;
    for (n = 0, k = 0; k < e->npool; k++) if (e->pool[k] == id) n++;
    need = id >= 10000 ? 1 : n;
    for (k = 0; k < l->slot_count; k++) if (!l->slots[k]) nfree++;
    if (nfree < need) return -1;
    for (k = 0, n = 0; k < l->slot_count && n < need; k++) if (!l->slots[k]) { l->slots[k] = id; n++; }
    for (k = 0; k < need; k++) { int j; for (j = 0; j < e->npool; j++) if (e->pool[j] == id) { memmove(e->pool + j, e->pool + j + 1, (size_t)(e->npool - j - 1) * 2); e->npool--; break; } }
    if (e->sel_pool >= e->npool) e->sel_pool = e->npool - 1;
    return 1;
}
static int ed_single(uint16_t id) { return (id >= 7000 && id < 10000) || id >= 10000; }   /* jets, Endo, Ferro, ammo */
static void ed_move_criticals(medit *e, uint16_t id)
{
    for (int loc = 0; loc < MEK_LOC_COUNT; loc++) {
        mek_loc *l = &e->d.loc[loc];
        for (int slot = 0; slot < l->slot_count; slot++) {
            if (l->slots[slot] == id) {
                l->slots[slot] = 0;
                ed_pool_add(e, id, 1);
            }
        }
    }
}

static void ed_unassign(medit *e, int loc, int s)
{
    uint16_t id = e->d.loc[loc].slots[s];
    if (!ed_removable(id) || (id >= 5400 && id < 5500)) return;   /* structure; actuators belong to the EQUIPMENT page */
    if (ed_single(id)) { e->d.loc[loc].slots[s] = 0; ed_pool_add(e, id, 1); return; }
    ed_move_criticals(e, id);
}

static void ed_toggle_xl(medit *e)
{
    const int xl = ed_is_xl(e);
    const int sides[] = {MEK_LT, MEK_RT};   /* DOS 0x2d84e queues the left torso first */
    for (int side = 0; side < 2; side++) {
        mek_loc *torso = &e->d.loc[sides[side]];
        if (xl) {
            for (int slot = 0; slot < torso->slot_count; slot++)
                if (torso->slots[slot] == 5850) torso->slots[slot] = 0;
            continue;
        }
        for (int slot = 0; slot < 2 && slot < torso->slot_count; slot++) {
            uint16_t id = torso->slots[slot];
            if (id && id != 5850) ed_move_criticals(e, id);
            torso->slots[slot] = 5850;
        }
    }
}

/* ---- the CUSTOMIZE screen. Panels (clips held on their last frame): left wwomp1 (12,52); right short wwomp1es or tall
 * wwomp7cr (436,52) (the weapons table); middle tall wwomp4ar (armour, criticals) or wwomp5wa (weapons) at (216,52). The
 * armour diagram is the wwomp4ar panel's own art (the whole 'Mech in (247,89,0), whatever the armour); over it the shell
 * shows only the selected location's cross-hatched piece, SHP WWOMP4MP frame = location (clip slot 12, FUN_0002bd20:
 * 0x39fb0 frame, 0x39710 at 216 + 0x7ff64[loc], 52 + 0x7ff84[loc], 0x39610 shown): head (291,223), right torso (262,258),
 * centre torso (302,258), left torso (342,258), right arm (226,256), left arm (378,256), right leg (255,362), left leg
 * (325,362). Text: font 31, grey (ink -> palette 6) for information, white for what can be clicked; right-panel values
 * at x 544. */
static const int DIAG_LOC[8] = {0, 1, 2, 3, 4, 5, 6, 7};   /* frame p is location p (0x2bd20) */
static const int DIAG_XY[8][2] = {{291, 223}, {262, 258}, {302, 258}, {342, 258}, {226, 256}, {378, 256}, {255, 362}, {325, 362}};   /* 0x7ff64 / 0x7ff84 + (216, 52) */
static smk *open_smk_held(const char *name)   /* a panel: its opening plays, then it stays on the last frame */
{
    smk *c = open_smk(name);
    if (c) { int n = smk_frames(c), i; for (i = 0; i < n; i++) smk_next(c); }
    return c;
}
static int g_cmx = -1, g_cmy = -1;   /* CUSTOMIZE: the pointer, for the hover highlights */
static int diag_hit(const uint8_t *shp, size_t len, int x, int y)
{
    int p;
    for (p = 0; p < 8; p++) {
        shp_frame fr;
        int hit = 0;
        if (shp_decode(shp, len, p, &fr) != 0) continue;
        if (x >= DIAG_XY[p][0] && y >= DIAG_XY[p][1] && x < DIAG_XY[p][0] + fr.w && y < DIAG_XY[p][1] + fr.h) hit = fr.mask[(y - DIAG_XY[p][1]) * fr.w + (x - DIAG_XY[p][0])];
        shp_frame_free(&fr);
        if (hit) return DIAG_LOC[p];
    }
    return -1;
}
static void diag_draw(const uint8_t *shp, size_t len, int selected)   /* FUN_0002bd20: the selected piece only */
{
    shp_frame fr;
    int x, y;
    if (selected < 0 || selected > 7 || shp_decode(shp, len, selected, &fr) != 0) return;
    for (y = 0; y < fr.h; y++)
        for (x = 0; x < fr.w; x++) {
            int px = DIAG_XY[selected][0] + x, py = DIAG_XY[selected][1] + y;
            if (!fr.mask[y * fr.w + x] || px >= W || py >= H) continue;
            memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr.pix[y * fr.w + x]], 3);
        }
    shp_frame_free(&fr);
}
static void dlg_g(int x, int y, const char *t) { draw_text(&g_fthin, x, y, t, (const uint8_t (*)[3])g_bg.pal, 6); }   /* information */
static void dlg_w(int x, int y, const char *t) { draw_text(&g_fthin, x, y, t, (const uint8_t (*)[3])g_bg.pal, -1); }  /* clickable */
/* returns 1 if saved (out = the new loadout name), 0 on ABORT, -3 to quit */
static int g_menu_next;   /* the screen the global menu picked from CUSTOMIZE (run_customize returns -4) */
static int run_customize(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int m, const char *loadout, char *out)
{
    static medit E;
    medit *e = &E;
    mek_def d0;
    smk *cl[5];
    clip *bt[6];
    int cx = CTX(clan);
    uint8_t *diag = NULL;
    size_t diaglen = 0;
    int result = -9, f = 0, i, nn = 1;
    char code[4], dn[PORTCFG_PATH];
    static const char *BCL[3][6] = {{"AWOGRID", "WWOBKG", "WWOSTAR", "WWOCN", "WWOCP", "WWOVN"}, {"AJFGRID", "WJFBKG", "WJFSTAR", "WJFCN", "WJFCP", "WJFVN"},
                                    {"AIAGRID", "WIABKG1", "WIASTAR", "WIACN", "WIACP", "WIAVN"}};
    static const int BXY[3][6][2] = {{{140, 310}, {219, 429}, {407, 410}, {290, 433}, {240, 435}, {300, 429}}, {{108, 306}, {216, 434}, {369, 416}, {286, 438}, {242, 438}, {296, 434}},
                                     {{108, 306}, {219, 414}, {413, 417}, {265, 430}, {238, 437}, {302, 431}}};
    if (load_mek(loadout, &d0) != 0) return 0;
    ed_init(e, &d0);
    snprintf(code, sizeof code, "%s", lance_mech_code(m));
    for (nn = 0; nn < 100; nn++) {   /* the next free user variant number: files 00..99, "User Variant #1".. (0x35051) */
        char nm[32];
        snprintf(nm, sizeof nm, "MEK\\%s%02dUSR.MEK", code, nn);
        if (dp_resolve(nm, dn, sizeof dn) != 0) break;
    }
    if (nn >= 100) return result;   /* all 100 used: CUSTOMIZE is refused */
    dp_read_file("SMK/WWOMP4MP.SHP", &diag, &diaglen);
    {
        const char *p = clan == 1 ? "WJF" : "WWO";
        static const char *SUF[5] = {"MP1", "MP1ES", "MP7CR", "MP4AR", "MP5WA"};
        for (i = 0; i < 5; i++) { char nm[16]; snprintf(nm, sizeof nm, "%s%s", p, SUF[i]); cl[i] = open_smk_held(nm); }
        for (i = 0; i < 6; i++) {   /* panels: the opening plays, then the last frame holds */
            bt[i] = (cx == 2 && i >= 2) ? NULL : clip_open(BCL[cx][i]);   /* context 2: the 0x24 stills stay hidden */
            if (bt[i] && bt[i]->s) { int n2 = smk_frames(bt[i]->s), q2; for (q2 = 0; q2 < n2; q2++) smk_next(bt[i]->s); }
        }
    }
    load_bg(clan == 1 ? 21 : clan >= 2 ? 9 : 14);
    if (mw2_development_env("MW2_LAB_PAGE")) e->page = atoi(mw2_development_env("MW2_LAB_PAGE"));   /* tests */
    if (mw2_development_env("MW2_LAB_LOC")) e->crit_loc = e->armor_loc = atoi(mw2_development_env("MW2_LAB_LOC")) & 7;   /* TEST ONLY: the location picked */
    if (mw2_development_env("MW2_LAB_OPS")) {   /* TEST ONLY: "a<item>" ADD AMMO, "d<item>" DELETE AMMO, "x<item>" DELETE WEAPON, "w<type>" ADD
                                    * WEAPON, ';'-separated; then every location's slots, the pool and the links as saved */
        const char *q = mw2_development_env("MW2_LAB_OPS");
        char tb[64];
        int l2, s2, j2;
        static mek_def wd;
        while (*q) {
            int v = atoi(q + 1);
            if (q[0] == 'a' && v >= 0 && v < e->d.item_count) ed_add_ammo(e, v);
            else if (q[0] == 'd' && v >= 0 && v < e->d.item_count) ed_del_ammo(e, e->d.items[v].id);
            else if (q[0] == 'x' && v >= 0 && v < e->d.item_count) ed_del_weapon(e, v);
            else if (q[0] == 'w' && v >= 0 && v < mek_weapon_count) ed_add_weapon(e, v);
            while (*q && *q != ';') q++;
            if (*q) q++;
        }
        for (l2 = 0; l2 < MEK_LOC_COUNT; l2++)
            for (s2 = 0; s2 < e->d.loc[l2].slot_count; s2++) { crit_text(e, l2, s2, -1, tb, sizeof tb); if (e->d.loc[l2].slots[s2] >= 10000 || e->d.loc[l2].slots[s2] < 5000) printf("crit loc %d slot %d: %s\n", l2, s2, tb); }
        for (j2 = 0; j2 < e->npool; j2++) if (crit_pool_line(e, j2)) { crit_text(e, -1, 0, j2, tb, sizeof tb); printf("crit pool: %s\n", tb); }
        wd = e->d; ed_renumber_links(&wd);
        printf("saved links:");
        for (j2 = wd.item_count; j2 < wd.item_count + wd.link_count; j2++) printf(" %u>%d", wd.items[j2].id, wd.items[j2].linked_id);
        printf("\nsaved slots:");
        for (l2 = 0; l2 < MEK_LOC_COUNT; l2++) for (s2 = 0; s2 < wd.loc[l2].slot_count; s2++) if (wd.loc[l2].slots[s2] >= 10000) printf(" %d.%d=%u", l2, s2, wd.loc[l2].slots[s2]);
        printf("\n");
        fflush(stdout);
    }
    if (mw2_development_env("MW2_LAB_UNASSIGN")) {   /* TEST ONLY: "loc,slot;loc,slot..." unassigned as a click on them would, then the texts */
        const char *q = mw2_development_env("MW2_LAB_UNASSIGN");
        int l2, s2, j2;
        char tb[64];
        while (sscanf(q, "%d,%d", &l2, &s2) == 2) {
            if (l2 >= 0 && l2 < MEK_LOC_COUNT && s2 >= 0 && s2 < e->d.loc[l2].slot_count) ed_unassign(e, l2, s2);
            if (!(q = strchr(q, ';'))) break;
            q++;
        }
        for (s2 = 0; s2 < e->d.loc[e->crit_loc].slot_count; s2++) { crit_text(e, e->crit_loc, s2, -1, tb, sizeof tb); printf("crit slot: %s\n", tb); }
        for (j2 = 0; j2 < e->npool; j2++) if (crit_pool_line(e, j2)) { crit_text(e, -1, 0, j2, tb, sizeof tb); printf("crit pool: %s\n", tb); }
        fflush(stdout);
    }
    {   /* tests: MW2_LAB_CLICKS="x,y;x,y;..." - left clicks fed through the screen's own input handling */
        const char *cs = mw2_development_env("MW2_LAB_CLICKS");
        while (cs && *cs) {
            int x2, y2;
            if (sscanf(cs, "%d,%d", &x2, &y2) == 2) {
                SDL_Event ev2;
                memset(&ev2, 0, sizeof ev2);
                ev2.type = SDL_EVENT_MOUSE_BUTTON_DOWN; ev2.button.button = SDL_BUTTON_LEFT; ev2.button.x = x2; ev2.button.y = y2;
                SDL_PushEvent(&ev2);
            }
            cs = strchr(cs, ';');
            if (cs) cs++;
        }
    }
    while (result == -9) {
        SDL_Event ev;
        mek_mass mm;
        int pg = e->page;
        ed_masses(e, &mm);
        if (!headless || mw2_development_env("MW2_LAB_CLICKS")) {
            while (shell_poll(&ev)) {
                int x, y, row, k;
                pg = e->page;   /* every event: an earlier one may have changed the page */
                ed_masses(e, &mm);
                if (ev.type == SDL_EVENT_QUIT) { result = -3; break; }
                if (menu_opens(&ev)) {   /* CUSTOMIZE is a mode of FUN_000339e0's loop: Esc / right button open the global menu */
                    int r = global_menu(rd, tx, headless, g_cmx, g_cmy);
                    if (r == -3) { result = -3; break; }
                    if (r >= 0) { g_menu_next = r; result = -4; break; }
                    continue;
                }
                if (ev.type == SDL_EVENT_MOUSE_MOTION) { g_cmx = ev.motion.x; g_cmy = ev.motion.y; }
                if (ev.type != SDL_EVENT_MOUSE_BUTTON_DOWN || ev.button.button != SDL_BUTTON_LEFT) continue;
                x = ev.button.x; y = ev.button.y;
                if (x >= 50 && x <= 149 && y >= 445 && y <= 469) { result = 0; break; }                       /* ABORT */
                if (x >= 50 && x <= 149 && y >= 420 && y <= 444) {                                              /* SAVE */
                    if (e->npool > 0) shell_message(rd, tx, headless, "Invalid 'Mech specification:|Unassigned criticals detected.#Ok");
                    else if (mm.used > (double)e->d.tonnage + 1e-6) shell_message(rd, tx, headless, "Invalid 'Mech specification:|Chassis can not support|current mass.#Ok");
                    else if (nn >= 100) shell_message(rd, tx, headless, "Error: Too many mechs|of this variant to save.#Ok");
                    else {
                        static uint8_t buf[8192];
                        size_t n;
                        memset(e->d.config_raw, 0, sizeof e->d.config_raw);
                        snprintf(e->d.config_name, sizeof e->d.config_name, "User Variant #%d", nn + 1);
                        {   /* the file's link ids (0x30732) */
                            static mek_def wd;
                            wd = e->d;
                            wd.heat_sinking = (uint32_t)mm.dissip;
                            ed_renumber_links(&wd);
                            n = mek_write(&wd, buf, sizeof buf);
                        }
                        if (lab_save_variant(code, nn, buf, n) == 0) {
                            snprintf(out, 16, "%s%02dusr", code, nn);
                            result = 1;
                        }
                        else shell_message(rd, tx, headless, "Error saving 'Mech.#Ok");
                    }
                    break;
                }
                if (x >= 14 && x <= 200 && y >= 108 && y < 218) {                                              /* the component rows */
                    static const int PAGE[10] = {0, -1, -1, 3, 4, 5, 6, 7, 8, 9};
                    row = (y - 108) / 11;
                    if (row >= 0 && row < 10 && PAGE[row] >= 0) {
                        e->page = PAGE[row];
                        if (e->page == 7 || e->page == 8) e->sel_fit = e->sel_table = -1;   /* DOS 0x2d020 */
                    }
                    continue;
                }
                if (x >= 14 && x <= 200 && y >= 260 && y < 273) { e->page = 10; continue; }                    /* Assign Criticals */
                row = (y - 86) / 11;                                                                            /* right-panel rows */
                if (x >= 440 && x <= 626) {
                    if (pg == 0) {
                        int r = ed_rating(e);
                        if (y >= 97 && y < 108) ed_toggle_xl(e);
                        if (y >= 163 && y < 174 && r + (int)e->d.tonnage <= 400) { e->d.walk_mp++; ed_sync_sinks(e); }          /* FASTER */
                        if (y >= 174 && y < 185 && e->d.walk_mp > 1) {   /* SLOWER (0x2d66e): the highest jump jets go with it */
                            e->d.walk_mp--;
                            while (e->d.jump_mp > e->d.walk_mp) { int kk; e->d.jump_mp--; for (kk = 98; kk >= 1; kk--) if (ed_count(e, (uint16_t)(7000 + kk))) { ed_remove(e, (uint16_t)(7000 + kk), 1); break; } }
                            ed_sync_sinks(e);
                        }
                    } else if (pg == 3) {
                        if (y >= 97 && y < 108) {   /* Type (0x2e450): keep mass and resize the external sinks */
                            for (k = 1; k < 99; k++) ed_remove(e, (uint16_t)(6000 + k), 9);
                            e->dbl = !e->dbl;
                            ed_sync_sinks(e);
                        }
                        if (y >= 130 && y < 141) { e->sink_mass += 100; ed_sync_sinks(e); }                       /* ADD */
                        if (y >= 141 && y < 152 && e->sink_mass != 0) { e->sink_mass -= 100; ed_sync_sinks(e); }  /* DELETE */
                    } else if (pg == 4) {
                        if (y >= 119 && y < 130 && e->d.jump_mp < e->d.walk_mp) { e->d.jump_mp++; ed_pool_add(e, ed_free_id(e, 7000), 1); }
                        if (y >= 130 && y < 141 && e->d.jump_mp > 0) { int kk; e->d.jump_mp--; for (kk = 98; kk >= 1; kk--) if (ed_count(e, (uint16_t)(7000 + kk))) { ed_remove(e, (uint16_t)(7000 + kk), 1); break; } }
                    } else if (pg == 5 && y >= 86 && y < 97) {                                                   /* Type: Std <-> Endo */
                        if (ed_endo(e)) { for (k = 1; k < 50; k++) ed_remove(e, (uint16_t)(8000 + k), 9); }
                        else for (k = 0; k < 7; k++) ed_pool_add(e, (uint16_t)(8001 + k), 1);
                    } else if (pg == 6) {
                        int loc = ARMOR_ORDER[e->armor_loc], alloc = ed_armor_alloc(e), torso = loc == MEK_RT || loc == MEK_LT || loc == MEK_CT;
                        mek_loc *L = &e->d.loc[loc];
                        if (y >= 119 && y < 130) {                                                               /* Type: Std <-> Ferro (0x2e900: mass kept, allocation trimmed) */
                            if (ed_ferro(e)) { for (k = 1; k < 50; k++) ed_remove(e, (uint16_t)(9000 + k), 9); }
                            else for (k = 0; k < 7; k++) ed_pool_add(e, (uint16_t)(9001 + k), 1);
                            ed_trim_armor(e);
                        }
                        if (y >= 141 && y < 152) { e->halftons++; ed_trim_armor(e); }                            /* ADD (0x2e6b9): no cap */
                        if (y >= 152 && y < 163 && e->halftons > 0) { e->halftons--; ed_trim_armor(e); }          /* DELETE: half a ton, the allocation trimmed */
                        if (y >= 163 && y < 180 && (x < 566 || torso)) {
                            uint32_t *face = x < 566 ? &L->armor : &L->rear_armor;
                            uint32_t *opposite = x < 566 ? &L->rear_armor : &L->armor;
                            /* 0x2fd90 / 0x2fe50: assign a free point, or move one across a torso. */
                            if (alloc < e->armor_factor && (int)(L->armor + L->rear_armor) < ed_loc_max(e, loc)) {
                                (*face)++;
                            } else if (torso && *opposite > 0) {
                                (*opposite)--;
                                (*face)++;
                            }
                        }
                        if (y >= 197 && y < 212) { if (x < 566 && L->armor > 0) L->armor--; else if (x >= 566 && torso && L->rear_armor > 0) L->rear_armor--; }
                    } else if (pg == 7 || pg == 8) {
                        for (k = 0; k < TABLE_N; k++) {
                            if (y >= TABLE_Y[k] && y < TABLE_Y[k] + 11) {
                                if (e->sel_table == k && ev.button.clicks == 2) ed_add_weapon(e, TABLE_W[k]);
                                else {
                                    e->sel_table = k;
                                    e->sel_fit = -1;
                                }
                                break;
                            }
                        }
                    } else if (pg == 9) {
                        if (y >= 97 && y < 108) {                                                                /* MASC */
                            int t = masc_tons((int)e->d.tonnage);
                            if (e->masc) { for (k = 0; k < e->masc; k++) ed_remove(e, (uint16_t)(5001 + k), 99); e->masc = 0; }   /* 0x30427 */
                            else { for (k = 0; k < t; k++) ed_pool_add(e, (uint16_t)(5001 + k), 1); e->masc = t; }   /* 0x2ff5c: one 1-slot
                                                                     * item each, 5001 .. 5000 + tons (0xa4d84) */
                        }
                        if (y >= 108 && y < 119) ed_toggle_actuator(e, 4, 0);
                        if (y >= 119 && y < 130) ed_toggle_actuator(e, 4, 1);
                        if (y >= 130 && y < 141) ed_toggle_actuator(e, 5, 0);
                        if (y >= 141 && y < 152) ed_toggle_actuator(e, 5, 1);
                    } else if (pg == 10) {
                        int g = (y - 86) / 11, seen = 0, j;
                        for (j = 0; j < e->npool; j++) {   /* the unassigned lines, in order */
                            if (!crit_pool_line(e, j)) continue;
                            if (seen == g) { e->sel_pool = j; break; }
                            seen++;
                        }
                        /* MW2SHELL 0x2fb70: clicking an unassigned item puts it straight into the location picked on the
                         * diagram - its first free slots (0x2ae40; refused and undone when they run out) */
                        if (y >= 86 && e->sel_pool >= 0 && e->sel_pool < e->npool) {
                            int r2 = ed_assign(e, e->crit_loc, 0);
                            if (r2 == -1) shell_message(rd, tx, headless, "Insufficient criticals|for item placement.#Ok");
                            if (r2 == -2) shell_message(rd, tx, headless, "Jump Jets may only|be assigned to torso|or leg sections.#Ok");
                            e->sel_pool = -1;
                        }
                    }
                }
                if (x >= 218 && x <= 422) {   /* the middle panel */
                    if (pg == 6) {
                        if (diag) { int l = diag_hit(diag, diaglen, x, y); if (l >= 0) { shell_sound(0x50, 0x28); for (k = 0; k < 8; k++) if (ARMOR_ORDER[k] == l) e->armor_loc = k; } }   /* 0x2fb50 */
                    } else if (pg == 7 || pg == 8) {
                        int nw = 0;
                        for (k = 0; k < e->d.item_count && nw < 10; k++) {
                            if (e->d.items[k].id >= 5000 || e->d.items[k].id / 100 >= (unsigned)mek_weapon_count) continue;
                            if (y >= 86 + 11 * nw && y < 97 + 11 * nw) {
                                if (e->sel_fit == k && ev.button.clicks == 2) ed_del_weapon(e, k);
                                else {
                                    e->sel_fit = k;
                                    e->sel_table = -1;
                                }
                                break;
                            }
                            nw++;
                        }
                        if (y >= 207 && y < 218 && x < 322) {
                            int weapon = ed_selected_weapon_type(e);
                            if (weapon >= 0) ed_add_weapon(e, weapon);
                        }
                        if (y >= 207 && y < 218 && x >= 322 && e->sel_fit >= 0 && e->sel_fit < e->d.item_count) ed_add_ammo(e, e->sel_fit);   /* ADD AMMO */
                        if (y >= 218 && y < 229 && x < 322 && e->sel_fit >= 0 && e->sel_fit < e->d.item_count) ed_del_weapon(e, e->sel_fit);   /* DELETE WEAPON */
                        if (y >= 218 && y < 229 && x >= 322 && e->sel_fit >= 0 && e->sel_fit < e->d.item_count) ed_del_ammo(e, e->d.items[e->sel_fit].id);          /* DELETE AMMO */
                    } else if (pg == 10) {
                        mek_loc *L = &e->d.loc[e->crit_loc];
                        int sl = (y - 79) / 11;
                        if (y >= 79 && sl < L->slot_count) {
                            uint16_t at = L->slots[sl];
                            if (at >= 5300 && at < 6000) shell_message(rd, tx, headless, "Selected critical|can not be removed.#Ok");
                            else if (at) ed_unassign(e, e->crit_loc, sl);   /* 0x2fc90: back to the unassigned list; an empty slot does nothing */
                        }
                        if (diag) { int l = diag_hit(diag, diaglen, x, y); if (l >= 0) { shell_sound(0x50, 0x28); e->crit_loc = l; } }   /* 0x2fb50 */
                    }
                }
            }
        }
        pg = e->page;
        ed_masses(e, &mm);
        draw_bg();
        g_clip_pal = !bt[0] || !bt[0]->s ? NULL : smk_palette(bt[0]->s);
        if (bt[0]) { clip_next(bt[0]); clip_blit(bt[0], BXY[cx][0][0], BXY[cx][0][1]); }   /* the grid animates */
        for (i = 1; i < 6; i++) if (bt[i]) clip_blit(bt[i], BXY[cx][i][0], BXY[cx][i][1]);
        g_clip_pal = NULL;
        if (cl[0]) blit_smk(cl[0], 12, 52);
        if (pg == 6 || pg == 10) { if (cl[3]) blit_smk(cl[3], 216, 52); if (diag) diag_draw(diag, diaglen, pg == 6 ? ARMOR_ORDER[e->armor_loc] : e->crit_loc); }
        if (pg == 7 || pg == 8) { if (cl[4]) blit_smk(cl[4], 216, 52); if (cl[2]) blit_smk(cl[2], 436, 52); }
        else if (pg == 10) { if (cl[2]) blit_smk(cl[2], 436, 52); }   /* UNASSIGNED CRITICALS: the tall panel */
        else if (cl[1]) blit_smk(cl[1], 436, 52);
        {   /* the header */
            char nm[48];
            int k;
            draw_text(&g_f26, 320 - text_width(&g_f26, "CUSTOMIZING") / 2, 4, "CUSTOMIZING", (const uint8_t (*)[3])g_bg.pal, 6);   /* as the lab's header (0x2c1e0, remap 0xa5530) */
            snprintf(nm, sizeof nm, "%s", lance_mech_name(m));
            for (k = 0; nm[k]; k++) if (nm[k] >= 'a' && nm[k] <= 'z') nm[k] = (char)(nm[k] - 32);
            draw_text(&g_f26, 320 - text_width(&g_f26, nm) / 2, 28, nm, (const uint8_t (*)[3])g_bg.pal, 6);
        }
        {   /* the left panel: the component table, the editable rows white */
            static const char *ROW[10] = {"Engine", "Gyro", "Cockpit", "Heat Sinks", "Jump Jets", "Internal", "Armor", "Weapons", "Ammo", "Equipment"};
            double v[10];
            char t[64], note[32];
            v[0] = mm.engine; v[1] = mm.gyro; v[2] = mm.cockpit; v[3] = mm.sinks; v[4] = mm.jets; v[5] = mm.internal; v[6] = mm.armor; v[7] = mm.weapons; v[8] = mm.ammo; v[9] = mm.equip;
            dlg_g(20, 64, "Variant:");
            snprintf(t, sizeof t, "User Variant #%d", nn + 1); dlg_w(65, 64, t);
            dlg_g(20, 86, "COMPONENT"); dlg_g(98, 86, "MASS"); dlg_g(147, 86, "NOTES");
            for (i = 0; i < 10; i++) {
                int y = 108 + 11 * i;
                if (i == 1 || i == 2) dlg_g(20, y, ROW[i]); else dlg_w(20, y, ROW[i]);
                snprintf(t, sizeof t, "%.2f T", v[i]); dlg_g(98, y, t);
                note[0] = 0;
                if (i == 0) snprintf(note, sizeof note, "%d%s", mm.rating, ed_is_xl(e) ? "XL" : "");
                if (i == 3) snprintf(note, sizeof note, "%d (%d)", mm.nsinks, mm.dissip);
                if (i == 4) snprintf(note, sizeof note, "%d", mm.njets);
                if (i == 5) snprintf(note, sizeof note, "%s", ed_endo(e) ? "Endo-S" : "Std");
                if (i == 6) snprintf(note, sizeof note, "%s", ed_ferro(e) ? "Ferro-F" : "Std");
                if (note[0]) dlg_g(147, y, note);
            }
            dlg_g(20, 229, "Used Mass"); snprintf(t, sizeof t, "%.2f T", mm.used); dlg_g(98, 229, t);
            dlg_g(20, 240, "Max Mass"); snprintf(t, sizeof t, "%.2f T", (double)e->d.tonnage); dlg_g(98, 240, t);
            dlg_w(20, 262, "Assign Criticals");
        }
        {   /* the pages */
            char t[96];
            int k;
            if (pg == 0) {
                double walk = e->d.walk_mp * 10.8, run = ceil(e->d.walk_mp * 1.5) * 10.8;
                dlg_g(444, 64, "ENGINE");
                dlg_g(444, 86, "Rating"); snprintf(t, sizeof t, "%d%s", ed_rating(e), ed_is_xl(e) ? "XL" : ""); dlg_g(544, 86, t);
                dlg_g(444, 97, "Type"); dlg_w(544, 97, ed_is_xl(e) ? "XL" : "Std");
                dlg_g(444, 108, "Manufactur"); dlg_g(544, 108, engine_maker(ed_rating(e)));
                dlg_g(444, 119, "Mass"); snprintf(t, sizeof t, "%.2f T", mm.engine); dlg_g(544, 119, t);
                dlg_g(444, 130, "Walking Speed"); snprintf(t, sizeof t, "%.1f kph", walk); dlg_g(544, 130, t);
                dlg_g(444, 141, "Running Speed"); snprintf(t, sizeof t, "%.1f kph", run); dlg_g(544, 141, t);
                dlg_w(444, 163, "FASTER"); dlg_w(444, 174, "SLOWER");
            } else if (pg == 3) {
                dlg_g(444, 64, "HEAT SINKS");
                dlg_g(444, 86, "Count"); snprintf(t, sizeof t, "%d (%d)", mm.nsinks, mm.dissip); dlg_g(544, 86, t);
                dlg_g(444, 97, "Type"); dlg_w(544, 97, e->dbl ? "Double" : "Single");
                dlg_g(444, 108, "Mass"); snprintf(t, sizeof t, "%.2f T", mm.sinks); dlg_g(544, 108, t);
                dlg_w(444, 130, "ADD"); dlg_w(444, 141, "DELETE");
            } else if (pg == 4) {
                dlg_g(444, 64, "JUMP JETS");
                dlg_g(444, 86, "Count"); snprintf(t, sizeof t, "%d", mm.njets); dlg_g(544, 86, t);
                dlg_g(444, 97, "Mass"); snprintf(t, sizeof t, "%.2f T", mm.jets); dlg_g(544, 97, t);
                dlg_w(444, 119, "ADD"); dlg_w(444, 130, "DELETE");
            } else if (pg == 5) {
                dlg_g(444, 64, "INTERNAL STRUCTURE");
                dlg_g(444, 86, "Type"); dlg_w(544, 86, ed_endo(e) ? "Endo-S" : "Std");
                dlg_g(444, 97, "Mass"); snprintf(t, sizeof t, "%.2f T", mm.internal); dlg_g(544, 97, t);
                for (k = 0; k < 8; k++) { dlg_g(444, 119 + 11 * k, ARMOR_NAME[k]); snprintf(t, sizeof t, "%u", e->d.loc[INTERNAL_ORDER[k]].internal); dlg_g(544, 119 + 11 * k, t); }
            } else if (pg == 6) {
                int loc = ARMOR_ORDER[e->armor_loc], torso = loc == MEK_RT || loc == MEK_LT || loc == MEK_CT;
                dlg_g(224, 64, "ARMOR ALLOCATION");
                for (k = 0; k < 8; k++) {
                    const mek_loc *L = &e->d.loc[ARMOR_ORDER[k]];
                    int tor = ARMOR_ORDER[k] == MEK_RT || ARMOR_ORDER[k] == MEK_LT || ARMOR_ORDER[k] == MEK_CT;
                    snprintf(t, sizeof t, "%s (%d)", ARMOR_NAME[k], ed_loc_max(e, ARMOR_ORDER[k])); dlg_g(224, 86 + 11 * k, t);
                    if (tor) snprintf(t, sizeof t, "%u/%u", L->armor, L->rear_armor); else snprintf(t, sizeof t, "%u", L->armor);
                    dlg_g(344 - text_width(&g_fthin, t) / 2, 86 + 11 * k, t);   /* centred at x 344.5 (DOS) */
                }
                dlg_g(444, 64, "ARMOR");
                dlg_g(444, 86, "Factor"); snprintf(t, sizeof t, "%d", e->armor_factor); dlg_g(544, 86, t);
                dlg_g(444, 97, "Allocated"); snprintf(t, sizeof t, "%d", ed_armor_alloc(e)); dlg_g(544, 97, t);
                dlg_g(444, 108, "Mass"); snprintf(t, sizeof t, "%.2f T", mm.armor); dlg_g(544, 108, t);
                dlg_g(444, 119, "Type"); dlg_w(544, 119, ed_ferro(e) ? "Ferro-F" : "Std");
                dlg_w(444, 141, "ADD"); dlg_w(444, 152, "DELETE");
                dlg_w(551, 168, "\x01"); dlg_w(581, 168, "\x01");   /* font 31: 1 = up arrow, 2 = down arrow */
                snprintf(t, sizeof t, "%s (%d)", ARMOR_NAME[e->armor_loc], ed_loc_max(e, loc)); dlg_w(444, 185, t);
                snprintf(t, sizeof t, "%u", e->d.loc[loc].armor); dlg_g(551, 185, t);
                if (torso) { snprintf(t, sizeof t, "%u", e->d.loc[loc].rear_armor); dlg_g(580, 185, t); } else dlg_g(580, 185, "--");
                dlg_w(551, 202, "\x02"); dlg_w(581, 202, "\x02");
            } else if (pg == 7 || pg == 8) {
                int nw = 0, inst, j, ammo;
                int weapon = ed_selected_weapon_type(e);
                const mek_weapon *wi = weapon >= 0 ? &mek_weapons[weapon] : NULL;
                dlg_g(224, 64, "WEAPONS AND AMMO");
                for (k = 0; k < e->d.item_count && nw < 10; k++) {
                    int w = (int)(e->d.items[k].id / 100);
                    if (e->d.items[k].id >= 5000 || w >= mek_weapon_count) continue;
                    for (inst = 0, j = 0; j <= k; j++) if (e->d.items[j].id < 5000 && (int)(e->d.items[j].id / 100) == w) inst++;
                    for (ammo = 0, j = e->d.item_count; j < e->d.item_count + e->d.link_count; j++) if (e->d.items[j].linked_id == (int32_t)e->d.items[k].id) ammo++;
                    if (ammo) snprintf(t, sizeof t, "%s #%d (ammo %dT/%d)", mek_weapons[w].name, inst, ammo, ammo * mek_weapons[w].ammo_per_ton);
                    else snprintf(t, sizeof t, "%s #%d", mek_weapons[w].name, inst);
                    if (k == e->sel_fit) dlg_w(224, 86 + 11 * nw, t); else dlg_g(224, 86 + 11 * nw, t);
                    nw++;
                }
                for (; nw < 10; nw++) dlg_g(224, 86 + 11 * nw, "-");
                dlg_w(224, 207, "ADD WEAPON"); dlg_w(324, 207, "ADD AMMO"); dlg_w(224, 218, "DELETE WEAPON"); dlg_w(324, 218, "DELETE AMMO");
                dlg_g(224, 240, "WEAPON INFO");
                dlg_g(224, 262, "Type");
                dlg_g(224, 284, "Heat"); dlg_g(324, 284, "Mass"); dlg_g(224, 295, "Damage"); dlg_g(324, 295, "Crit"); dlg_g(224, 306, "Range"); dlg_g(324, 306, "Ammo");
                if (wi) {
                    if (e->sel_fit >= 0) snprintf(t, sizeof t, "%s #%u", wi->name, (unsigned)(e->d.items[e->sel_fit].id % 100));
                    else snprintf(t, sizeof t, "%s", wi->name);
                    dlg_g(264, 262, t);
                    snprintf(t, sizeof t, "%d", wi->heat); dlg_g(274, 284, t);
                    snprintf(t, sizeof t, "%gT", wi->weight_x100 / 100.0); dlg_g(374, 284, t);
                    if (wi->damage < 0) snprintf(t, sizeof t, "%d/missile", -wi->damage);
                    else if (wi->damage > 0) snprintf(t, sizeof t, "%d", wi->damage);
                    else snprintf(t, sizeof t, "-");
                    dlg_g(274, 295, t);
                    snprintf(t, sizeof t, "%d", wi->crits); dlg_g(374, 295, t);
                    snprintf(t, sizeof t, "%d", wi->max_range_m); dlg_g(274, 306, t);
                    if (wi->ammo_per_ton) snprintf(t, sizeof t, "%d", wi->ammo_per_ton); else snprintf(t, sizeof t, "-"); dlg_g(374, 306, t);
                }
                dlg_g(444, 64, "WEAPONS TABLE");
                for (k = 0; k < TABLE_N; k++) { if (k == e->sel_table) dlg_w(444, TABLE_Y[k], mek_weapons[TABLE_W[k]].name); else dlg_g(444, TABLE_Y[k], mek_weapons[TABLE_W[k]].name); }
            } else if (pg == 9) {
                static const char *EQ[5] = {"MASC", "Right Lower Arm Actuator", "Right Hand Actuator", "Left Lower Arm Actuator", "Left Hand Actuator"};
                int on[5];
                on[0] = e->masc > 0; on[1] = ed_has_actuator(e, 4, 0); on[2] = ed_has_actuator(e, 4, 1); on[3] = ed_has_actuator(e, 5, 0); on[4] = ed_has_actuator(e, 5, 1);   /* rows: Right (index 4: 5401 / 5451), Left (5) */
                dlg_g(444, 64, "EQUIPMENT");
                dlg_g(444, 86, "Yes"); dlg_g(474, 86, "CASE");
                for (k = 0; k < 5; k++) { dlg_w(444, 97 + 11 * k, on[k] ? "Yes" : "No"); dlg_g(474, 97 + 11 * k, EQ[k]); }
            } else if (pg == 10) {
                const mek_loc *L = &e->d.loc[e->crit_loc];
                char nb[64];
                int g = 0, j;
                dlg_w(224, 64, LOC_NAME[e->crit_loc]);
                for (k = 0; k < L->slot_count; k++) { crit_text(e, e->crit_loc, k, -1, nb, sizeof nb); dlg_g(224, 79 + 11 * k, nb); }   /* 0x2cb30 */
                dlg_g(444, 64, "UNASSIGNED CRITICALS");
                for (j = 0; j < e->npool; j++) {   /* 0x2ccf0 */
                    if (!crit_pool_line(e, j)) continue;
                    crit_text(e, -1, 0, j, t, sizeof t);
                    if (g_cmx >= 440 && g_cmx <= 626 && g_cmy >= 86 + 11 * g && g_cmy < 97 + 11 * g) dlg_w(444, 86 + 11 * g, t); else dlg_g(444, 86 + 11 * g, t);   /* the item under the pointer: a click assigns it */
                    g++;
                }
            }
        }
        {   /* SAVE / ABORT light up under the pointer, as the lab's labels */
            int hs = g_cmx >= 50 && g_cmx <= 149 && g_cmy >= 420 && g_cmy <= 444, ha = g_cmx >= 50 && g_cmx <= 149 && g_cmy >= 445 && g_cmy <= 469;
            draw_text(&g_flabel, 100 - text_width(&g_flabel, "SAVE") / 2, 425, "SAVE", (const uint8_t (*)[3])g_bg.pal, hs ? -1 : 6);
            draw_text(&g_flabel, 100 - text_width(&g_flabel, "ABORT") / 2, 450, "ABORT", (const uint8_t (*)[3])g_bg.pal, ha ? -1 : 6);
        }
        f++;
        if (headless) { if (f >= frames) result = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(15);
        }
    }
    for (i = 0; i < 5; i++) smk_close(cl[i]);
    for (i = 0; i < 6; i++) clip_close(bt[i]);
    free(diag);
    return result;
}
/* ---- the Mech Lab (screen 9, FUN_000339e0), main page; laid out from a DOS capture: header (label font, centred)
 * "CALLSIGN: <pilot> (<KDMT>.00 T MAX)" at y 4 and the chassis at y 27; left panel wwomp1 (12,52): "Variant: <config>"
 * (21,63), COMPONENT / MASS / NOTES at y 86 (x 21 / 99 / 148), ten rows from y 108 every 11, Used / Max Mass at 230 / 241;
 * right panel wwomp1es (436,52): WEAPONS AND AMMO (445,64), ten lines from y 87 ("-" when empty), ammo inline
 * "(ammo <t>T/<shots>)"; the turntable SHP AWOMP<code> (30 frames, 13 / s, advancing) at origin (175,127) plus each
 * frame's offset; hotspots 0x7f26c (EXIT LAB, STAR CONFIG, NEXT / PREV CHASSIS, NEXT / PREV VARIANT, CUSTOMIZE, ACCEPT
 * MECH, SAVE / ABORT / DELETE in customise mode); the weapon editor CUSTOMIZE is run_customize. */
static int run_mech_lab(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int slot, int *mx, int *my)
{
    lance_slot *sl = &g_star[clan].slot[slot];
    int lheld = mw2_development_env("MW2_SC_HELD") != NULL;   /* TEST ONLY: the left button held */
    int next = -1, f = 0, m = sl->mech >= 0 ? sl->mech : (clan == 1 ? 5 : 9), nv = 0, vi = 0, i, kdmt = clan >= 2 ? g_ia.tons[clan - 2] : mech_lab_kdmt(clan), reg;
    char var[200][9], pilot[24] = "MechWarrior";
    uint8_t *shp = NULL;
    size_t shplen = 0;
    int shpn = 0, shp_m = -1;
    Uint64 t0 = SDL_GetTicks();
    clip *cl[9];
    int cx = CTX(clan);
    static const char *CL[3][9] = {{"AWOGRID", "WWOMP1", "WWOMP1ES", "WWOBKG", "WWOSTAR", "WWOCN", "WWOCP", "WWOVN", "WWOVP"},
                                   {"AJFGRID", "WJFMP1", "WJFMP1ES", "WJFBKG", "WJFSTAR", "WJFCN", "WJFCP", "WJFVN", "WJFVP"},
                                   {"AIAGRID", "WIAMP1", "WIAMP1ES", "WIABKG1", "WIASTAR", "WIACN", "WIACP", "WIAVN", "WIAVP"}};
    static const int CXY[3][9][2] = {{{140, 310}, {12, 52}, {436, 52}, {219, 429}, {407, 410}, {290, 433}, {240, 435}, {300, 429}, {220, 432}},
                                     {{108, 306}, {12, 52}, {436, 52}, {216, 434}, {369, 416}, {286, 438}, {242, 438}, {296, 434}, {220, 437}},
                                     {{108, 306}, {12, 52}, {436, 52}, {219, 414}, {413, 417}, {265, 430}, {238, 437}, {302, 431}, {223, 437}}};   /* 0x339e0 context 2 */
    static const int HS[11][6] = {{50, 445, 149, 469, 100, 450}, {404, 414, 474, 474, 440, 460}, {303, 425, 330, 469, 300, 465}, {200, 425, 236, 469, 240, 465},
                                  {263, 425, 302, 469, 280, 465}, {237, 425, 262, 469, 260, 465}, {50, 420, 149, 444, 100, 425}, {50, 395, 149, 419, 100, 400},
                                  {50, 420, 149, 444, 100, 425}, {50, 445, 149, 469, 100, 450}, {490, 445, 589, 469, 540, 450}};
    static const char *HL[11] = {"EXIT LAB", "~STAR CONFIG", "NEXT CHASSIS", "PREV CHASSIS", "NEXT VARIANT", "PREV VARIANT", "CUSTOMIZE", "ACCEPT MECH", "SAVE", "ABORT", "DELETE"};
    char want[16] = "";
    reg_load();
    reg = clan < 2 ? reg_selected(clan) : -1;
    /* the header's callsign is the star record's name for the slot being changed (0x34184: record + 0x28 + slot x 0x24):
     * the player's slot holds the pilot's name (put there by the roster, 0x38644, and on entering the hall from it:
     * FUN_0003a8a0(0, 0, pilot + 0x28)), the others "Friend 1" / "Friend 2" and the Instant Action enemies "Enemy 1".. (data 0x840dc /
     * 0x8415c) */
    if (sl->pilot[0]) snprintf(pilot, sizeof pilot, "%s", sl->pilot);
    if (slot == 0 && reg >= 0) snprintf(pilot, sizeof pilot, "%s", g_reg[reg].name);
    if (slot == 0 && clan == 2) snprintf(pilot, sizeof pilot, "%s", ia_pilot());
    snprintf(want, sizeof want, "%s", sl->loadout);
    if (sl->mech < 0 && reg >= 0 && g_reg[reg].rank >= 0 && g_reg[reg].rank < 16) {   /* nothing chosen: the mission's own 'Mech */
        mission_star ms = mission_sdsc(CAMPAIGN_SCEN[clan][g_reg[reg].rank]);
        if (ms.ok && ms.loadout[0][0] && mech_index_of(ms.loadout[0]) >= 0) { m = mech_index_of(ms.loadout[0]); snprintf(want, sizeof want, "%s", ms.loadout[0]); }
    }
    nv = mek_variants(lance_mech_code(m), var, sizeof var / sizeof *var);
    for (i = 0; i < nv; i++) if (strcasecmp(var[i], want) == 0) vi = i;
    load_bg(clan == 1 ? 21 : clan >= 2 ? 9 : 14);
    /* the button clips as in the Star Configuration (0x34557..): the original's slot 5 (STAR, here 4) paused (clans) / hidden
     * (context 2) unless the pointer is on STAR CONFIG (hotspot 1); slots 6-9 (here 5-8: CN, CP, VN, VP) hidden unless the
     * left button is held on hotspot 4, 5, 2, 3 (NEXT / PREV VARIANT, NEXT / PREV CHASSIS: cases 0x34ca0, 0x34dd2,
     * 0x34668, 0x34982) */
    for (i = 0; i < 9; i++) cl[i] = clip_open(CL[cx][i]);
    if (!headless) shell_speech(LAB_VOICE[m], 0x28);   /* the chassis' name on entering (0x34441) */
    if (mw2_development_env("MW2_SHELL_LAB_CHASSIS")) {   /* TEST ONLY: the chassis by lance index, as NEXT CHASSIS would reach it */
        m = atoi(mw2_development_env("MW2_SHELL_LAB_CHASSIS")) % lance_mech_count();
        nv = mek_variants(lance_mech_code(m), var, sizeof var / sizeof *var); vi = 0;
        printf("lab chassis %d %s, %d variants\n", m, MECHS[m].name, nv);
    }
    while (next == -1) {
        SDL_Event e;
        const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
        mek_def d;
        mek_mass mm;
        int have = nv > 0 && load_mek(var[vi], &d) == 0, hover = -1;
        if (have) mek_masses(&d, &mm);
        if (headless && f == 0 && mw2_development_env("MW2_SHELL_LAB_CHASSIS")) {   /* TEST ONLY: the variant list and the main page's masses */
            printf("lab variants:");
            for (i = 0; i < nv; i++) printf(" %s", var[i]);
            if (have) printf("\nlab mass: weapons %.2f equipment %.2f used %.2f\n", mm.weapons, mm.equip, mm.used);
            else printf("\n");
        }
        if (shp_m != m) {   /* the turntable for this chassis */
            char dn[64];
            free(shp); shp = NULL; shpn = 0; shp_m = m;
            snprintf(dn, sizeof dn, "SMK\\%s%s.SHP", clan == 1 ? "AJFMP" : clan >= 2 ? "AIAMP" : "AWOMP", MECH_PIC[m]);
            if (dp_read_file(dn, &shp, &shplen) != 0 && clan < 2) {   /* the hidden chassis have only the Instant Action turntable */
                snprintf(dn, sizeof dn, "SMK\\AIAMP%s.SHP", MECH_PIC[m]);
                dp_read_file(dn, &shp, &shplen);
            }
            if (shp) shpn = shp_count(shp, shplen);
        }
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.button == SDL_BUTTON_LEFT) lheld = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_000339e0 -> 0x258e0 */
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y, h = -1;
                    for (i = 0; i < 8; i++) if (x >= HS[i][0] && x <= HS[i][2] && y >= HS[i][1] && y <= HS[i][3]) h = i;
                    if (x >= HS[10][0] && x <= HS[10][2] && y >= HS[10][1] && y <= HS[10][3] && nv && strstr(var[vi], "usr")) {   /* DELETE (user designs) */
                        if (shell_dialog(rd, tx, headless, "Delete this 'Mech?|Are you sure?#Yes|No", 1) == 0) {
                            char name[24], path[PORTCFG_PATH];
                            struct stat st;
                            snprintf(name, sizeof name, "MEK\\%.8s.MEK", var[vi]);
                            if (dp_resolve_in(g_dir, name, path, sizeof path) == 0 &&
                                stat(path, &st) == 0 && S_ISREG(st.st_mode) && remove(path) == 0) {
                                nv = mek_variants(lance_mech_code(m), var, sizeof var / sizeof *var);
                                if (vi >= nv) vi = 0;   /* DOS 0x34f45 selects the next variant or wraps to Primary. */
                            }
                        }
                        load_bg(clan == 1 ? 21 : clan >= 2 ? 9 : 14);
                        continue;
                    }
                    if (h == 0) next = clan >= 2 ? 7 : 11;                                                          /* EXIT LAB (case 0: 0xb) */
                    else if (h == 1) { shell_sound(0x66, 0x32); next = 13; }                                        /* STAR CONFIG (0xd) */
                    else if (h == 2 || h == 3) {                                                                     /* chassis: all 18 (easter-egg chassis unlocked) */
                        shell_sound_stop(LAB_VOICE[m]);                                                              /* the last name stops (0x3a400) */
                        {   /* all 18 chassis, the easter-egg ones too, in every lab (user request; the original: FUN_000339e0
                             * DAT_00083840 = FUN_000295c0() - 15 to 18 by the pilot's name - for the IA star, 15 otherwise) */
                            int nch = lance_mech_count();
                            m = (m + (h == 2 ? 1 : nch - 1)) % nch;
                        }
                        nv = mek_variants(lance_mech_code(m), var, sizeof var / sizeof *var); vi = 0;
                        shell_speech(LAB_VOICE[m], 0x28);
                    } else if ((h == 4 || h == 5) && nv) { shell_sound(0x65, 0x32); vi = (vi + (h == 4 ? 1 : nv - 1)) % nv; }   /* variant */
                    else if (h == 6 && have) {                                                                         /* CUSTOMIZE */
                        char saved[16] = "";
                        int r = run_customize(rd, tx, headless, frames, clan, m, var[vi], saved);
                        if (r == -3) { next = -3; break; }
                        if (r == -4) { next = g_menu_next; break; }
                        nv = mek_variants(lance_mech_code(m), var, sizeof var / sizeof *var);
                        if (r == 1) for (i = 0; i < nv; i++) if (strcasecmp(var[i], saved) == 0) vi = i;
                        load_bg(clan == 1 ? 21 : clan >= 2 ? 9 : 14);
                    }
                    else if (h == 7 && have) {                                                                       /* ACCEPT MECH */
                        if ((int)d.tonnage > kdmt) shell_message(rd, tx, headless, "'Mech exceeds|Keshik Defined Maximum Tonnage (KDMT)|for mission.#Ok");
                        else { sl->mech = m; snprintf(sl->loadout, sizeof sl->loadout, "%s", var[vi]); star_save(clan); next = g_from_screen == 13 || g_from_screen == 7 || g_from_screen == 11 ? g_from_screen : (clan >= 2 ? 7 : 11); }   /* back where it came from (case 7) */
                    }
                }
            }
        }
        draw_bg();
        g_clip_pal = !cl[0] || !cl[0]->s ? NULL : smk_palette(cl[0]->s);
        {
            static const int PRESS[9] = {-1, -1, -1, -1, -1, 4, 5, 2, 3};   /* the hotspot that shows each button clip */
            int on = -1;
            for (i = 0; i < 6; i++) if (*mx >= HS[i][0] && *mx <= HS[i][2] && *my >= HS[i][1] && *my <= HS[i][3]) on = i;
            for (i = 0; i < 9; i++) {
                int shown = 1, runs = 1;
                if (!cl[i]) continue;
                if (i == 4) { if (cx == 2) shown = on == 1; else runs = on == 1; }
                if (i >= 5) shown = lheld && on == PRESS[i];
                if (runs || f == 0) clip_next(cl[i]);
                if (shown) clip_blit(cl[i], CXY[cx][i][0], CXY[cx][i][1]);
            }
        }
        g_clip_pal = NULL;
        if (shp && shpn > 0) {   /* the turntable: 13 frames a second, advancing */
            shp_frame fr;
            int fi = (int)(((headless ? (Uint32)f * 77u : SDL_GetTicks() - t0) / 77u) % (Uint32)shpn);
            if (shp_decode(shp, shplen, fi, &fr) == 0) {
                int x, y;
                for (y = 0; y < fr.h; y++)
                    for (x = 0; x < fr.w; x++) {
                        int px = 175 + fr.left + x, py = 127 + fr.top + y;
                        if (!fr.mask[y * fr.w + x] || px < 0 || py < 0 || px >= W || py >= H) continue;
                        memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr.pix[y * fr.w + x]], 3);
                    }
                shp_frame_free(&fr);
            }
        }
        {   /* the header */
            char t[96], nm[48];
            int k;
            snprintf(t, sizeof t, "CALLSIGN: %s (%d.00 T MAX)", pilot, kdmt);
            for (k = 0; t[k]; k++) if (t[k] >= 'a' && t[k] <= 'z') t[k] = (char)(t[k] - 32);
            /* widgets 0x82e38 / 0x82e64 (draw 0x2c1e0): shell font 0x1b (DAT_00091174, entry 26) with the remap table
             * 0xa5530 (colour 1 -> 6, built at 0x33aa7): grey 170 in every context (DOS: dos_mechlab_main.png,
             * dos_ia_mech_lab.png) */
            draw_text(&g_f26, 320 - text_width(&g_f26, t) / 2, 4, t, pal, 6);
            snprintf(nm, sizeof nm, "%s", lance_mech_name(m));
            for (k = 0; nm[k]; k++) if (nm[k] >= 'a' && nm[k] <= 'z') nm[k] = (char)(nm[k] - 32);
            draw_text(&g_f26, 320 - text_width(&g_f26, nm) / 2, 28, nm, pal, 6);
        }
        if (have) {   /* the left panel: the component table */
            static const char *ROW[10] = {"Engine", "Gyro", "Cockpit", "Heat Sinks", "Jump Jets", "Internal", "Armor", "Weapons", "Ammo", "Equipment"};
            double v[10];
            char t[64], note[32];
            v[0] = mm.engine; v[1] = mm.gyro; v[2] = mm.cockpit; v[3] = mm.sinks; v[4] = mm.jets; v[5] = mm.internal; v[6] = mm.armor; v[7] = mm.weapons; v[8] = mm.ammo; v[9] = mm.equip;
            draw_text(&g_fthin, 20, 64, "Variant:", pal, 6);   /* label and name drawn separately: the name at x 65 */
            snprintf(t, sizeof t, "%s", d.config_name[0] ? d.config_name : var[vi]);
            draw_text(&g_fthin, 65, 64, t, pal, 6);
            draw_text(&g_fthin, 20, 86, "COMPONENT", pal, 6); draw_text(&g_fthin, 98, 86, "MASS", pal, 6); draw_text(&g_fthin, 147, 86, "NOTES", pal, 6);
            for (i = 0; i < 10; i++) {
                int y = 108 + 11 * i;
                draw_text(&g_fthin, 20, y, ROW[i], pal, 6);
                snprintf(t, sizeof t, "%.2f T", v[i]); draw_text(&g_fthin, 98, y, t, pal, 6);
                note[0] = 0;
                if (i == 0) snprintf(note, sizeof note, "%d%s", mm.rating, mm.xl ? "XL" : "");
                if (i == 3) snprintf(note, sizeof note, "%d (%d)", mm.nsinks, mm.dissip);
                if (i == 4) snprintf(note, sizeof note, "%d", mm.njets);
                if (i == 5) snprintf(note, sizeof note, "%s", mm.endo ? "Endo-S" : "Std");   /* 0x2c210: "Endo-S" (0x76ad3) / "Std" */
                if (i == 6) snprintf(note, sizeof note, "%s", mm.ferro ? "Ferro-F" : "Std");
                if (note[0]) draw_text(&g_fthin, 147, y, note, pal, 6);
            }
            draw_text(&g_fthin, 20, 229, "Used Mass", pal, 6); snprintf(t, sizeof t, "%.2f T", mm.used); draw_text(&g_fthin, 98, 229, t, pal, 6);
            draw_text(&g_fthin, 20, 240, "Max Mass", pal, 6); snprintf(t, sizeof t, "%.2f T", (double)d.tonnage); draw_text(&g_fthin, 98, 240, t, pal, 6);
        }
        {   /* the right panel: weapons and ammo */
            int line = 0, k, n2;
            draw_text(&g_fthin, 444, 64, "WEAPONS AND AMMO", pal, 6);
            if (have)
                for (k = 0; k < d.item_count && line < 10; k++) {
                    char t[96], nb[64];
                    int w = (int)(d.items[k].id / 100), inst = 0, ammo = 0, j;
                    if (d.items[k].id >= 5000 || w >= mek_weapon_count) continue;
                    for (j = 0; j <= k; j++) if (d.items[j].id < 5000 && (int)(d.items[j].id / 100) == w) inst++;
                    for (j = d.item_count; j < d.item_count + d.link_count; j++) if (d.items[j].linked_id == (int32_t)d.items[k].id) ammo++;
                    (void)nb;
                    if (ammo) snprintf(t, sizeof t, "%s #%d (ammo %dT/%d)", mek_weapons[w].name, inst, ammo, ammo * mek_weapons[w].ammo_per_ton);
                    else snprintf(t, sizeof t, "%s #%d", mek_weapons[w].name, inst);
                    draw_text(&g_fthin, 444, 86 + 11 * line++, t, pal, 6);
                }
            for (n2 = line; n2 < 10; n2++) draw_text(&g_fthin, 444, 86 + 11 * n2, "-", pal, 6);
        }
        for (i = 0; i < 11; i++) if (i != 8 && i != 9 && *mx >= HS[i][0] && *mx <= HS[i][2] && *my >= HS[i][1] && *my <= HS[i][3]) hover = i;
        /* the always-shown labels light up under the pointer (the font's own colours, as the other screens' hotspots) */
        for (i = 6; i <= 7; i++) draw_text(&g_flabel, HS[i][4] - text_width(&g_flabel, HL[i]) / 2, HS[i][5], HL[i], pal, hover == i ? -1 : 6);   /* "<~" labels */
        if (nv && strstr(var[vi], "usr")) draw_text(&g_flabel, HS[10][4] - text_width(&g_flabel, HL[10]) / 2, HS[10][5], HL[10], pal, hover == 10 ? -1 : 6);   /* DELETE: user designs */
        draw_text(&g_flabel, HS[0][4] - text_width(&g_flabel, HL[0]) / 2, HS[0][5], HL[0], pal, hover == 0 ? -1 : 6);
        if (hover > 5) hover = -1;
        if (hover > 0) {   /* 0x7dd98: "~STAR CONFIG" centred; NEXT / PREV CHASSIS / VARIANT drawn from the label x */
            const char *t = HL[hover];
            int lx2 = label_x(&t, HS[hover][4]);
            draw_text(&g_flabel, lx2, HS[hover][5], t, pal, 6);
        }
        f++;
        if (headless) { if (f >= frames) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(15);
        }
    }
    for (i = 0; i < 9; i++) clip_close(cl[i]);
    shell_sound_stop(LAB_VOICE[m]);   /* leaving: the lab's sounds stop (0x35ba7) */
    free(shp);
    return next;
}

/* Star Configuration: hotspots 0x7f11c + clan x 16 (9; background slot 15 / 22): 0 EXIT CONFIG -> 11, 1 MECH LAB -> 9,
 * 2 / 3 NEXT / PREV FORMATION (0-5, wraps), 4 ADD / 5 DELETE STARMATE (1..3), 6-8 CHANGE MECH (a bay) -> 9;
 * clips grid (140,310), bays awostr1-3 (73,158) (305,125) (500,181), buttons wwobkg (219,429) wwodsgn (407,410)
 * wwocn (290,433) wwocp (240,435) wwovn (300,429) wwovp (220,432); wingman names at (81,166) (313,133) (508,189) */
static const int SC_HS[3][9][6] = {
    {{50, 445, 149, 469, 100, 450}, {404, 414, 474, 474, 440, 460}, {263, 425, 302, 469, 280, 465}, {237, 425, 262, 469, 260, 465},
     {303, 425, 330, 469, 300, 465}, {200, 425, 236, 469, 240, 465}, {159, 195, 187, 229, 73, 234}, {391, 162, 419, 196, 305, 201}, {586, 218, 614, 252, 500, 257}},
    {{50, 445, 149, 469, 100, 450}, {404, 414, 474, 474, 440, 460}, {263, 425, 302, 469, 280, 465}, {237, 425, 262, 469, 260, 465},
     {303, 425, 330, 469, 300, 465}, {200, 425, 236, 469, 240, 465}, {125, 201, 153, 235, 39, 240}, {358, 156, 386, 190, 272, 195}, {573, 246, 601, 280, 487, 285}},
    {{50, 445, 149, 469, 100, 450}, {404, 414, 474, 474, 440, 460}, {263, 425, 302, 469, 280, 465}, {237, 425, 262, 469, 260, 465},
     {303, 425, 330, 469, 300, 465}, {200, 425, 236, 469, 240, 465}, {159, 195, 187, 229, 73, 234}, {391, 162, 419, 196, 305, 201}, {586, 218, 614, 252, 500, 257}}   /* context 2 = the Wolf table 0x7dc64 */
};
/* DOS 0x83e84 gives each member's showcase position and bay for every formation. */
static const int SC_FORM_SLOT[6][3][4] = {
    {{2, 430, 346, 2}, {1, 333, 353, 1}, {0, 204, 359, 0}},
    {{2, 295, 330, 0}, {1, 332, 352, 1}, {0, 385, 395, 2}},
    {{2, 245, 341, 0}, {0, 343, 355, 1}, {1, 418, 363, 2}},
    {{2, 390, 332, 2}, {1, 350, 355, 1}, {0, 277, 374, 0}},
    {{0, 390, 332, 1}, {2, 204, 358, 0}, {1, 385, 395, 2}},
    {{2, 295, 330, 0}, {1, 430, 346, 2}, {0, 288, 376, 1}}
};
static const int SC_BOX_XY[2][3][2] = {{{81, 166}, {313, 133}, {508, 189}}, {{47, 172}, {280, 127}, {495, 217}}};
/* Each bay has fixed artwork and coordinates. The formation assigns a member to it. */
static int sc_hotspot(const star_cfg *st, int cx, int x, int y, int *member)
{
    for (int i = 0; i < 9; i++) {
        const int *h = SC_HS[cx][i];
        if (x < h[0] || x > h[2] || y < h[1] || y > h[3]) continue;
        if (i < 6) return i;
        for (int k = 0; k < 3; k++) {
            const int *slot = SC_FORM_SLOT[st->formation][k];
            if (slot[3] != i - 6 || slot[0] >= st->size) continue;
            if (member) *member = slot[0];
            return i;
        }
    }
    return -1;
}
static const char *SC_LABEL[9] = {"~EXIT CONFIG", "~MECH LAB", "NEXT FORMATION", "PREV FORMATION", "ADD STARMATE", "DELETE STARMATE", "CHANGE MECH", "CHANGE MECH", "CHANGE MECH"};
#define SC_HEAD_FONT g_fbig
enum { SC_LINE = 12 };
static int gm_script_event(const char **sp, SDL_Event *e);
/* The Star Configuration's name typing (FUN_0003b420 -> FUN_0002a910, the shell's line editor): a left press inside a
 * formation member's name box - x box .. box + 99, y box .. box + 9 (0x84210 / 0x8421c, Falcon 0x84228 / 0x84234) - for a
 * member index <= the star's size (sic: a member not yet in the star too) and not the player's (member 0) except in
 * Instant Action (context 2) edits that member's name in the star record (+0x28 + 0x24 k, 16 bytes) in place, drawn in
 * the box's font (0x9116c = 0x91170, shell font 0x20) with a '_' cursor after it (0x76a45). Keys (the C library's getch):
 * a character 0x20..0x7f other than '~' that the font has is added while the name is under 15 characters (0xf) and its
 * width with the cursor stays under 100 px; Backspace takes the last off; Enter or Esc (the edited text kept either way:
 * 0x2a910 copies it back before returning 1 / 0) or a left press ends. The loop is modal: the clips run, nothing else
 * reacts. The name then shows whole until the boxes are redrawn (FUN_0003aeb0, on entering and on the formation / size
 * buttons), which cuts it to 92 px and stores the cut name. Stored with the record (MW2PRM.CFG at launch, FUN_0003a810):
 * the lance files' pilot names (FUN_0001d540 -> 0x1d310), the Mech Lab's callsign; record 0x840dc slot 0 is the Instant
 * Action player's name. */
static int sc_name_char(const char *buf, int c)   /* FUN_0002a910 0x2ab73: may c be added? */
{
    char t[24];
    size_t n = strlen(buf);
    if (c < 0x20 || c >= 0x80 || c == '~' || n == 15) return 0;
    t[0] = (char)c; t[1] = 0;
    if (c != ' ' && text_width(&g_fthin, t) <= 0) return 0;   /* the font has no such glyph (0x26870 -> 0) */
    snprintf(t, sizeof t, "%s%c_", buf, c);
    return text_width(&g_fthin, t) < 100;
}
static int run_star_config(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    static const char *CLIPS[3][10] = {{"AWOGRID", "AWOSTR1", "AWOSTR2", "AWOSTR3", "WWOBKG", "WWODSGN", "WWOCN", "WWOCP", "WWOVN", "WWOVP"},
                                       {"AJFGRID", "AJFSTR1", "AJFSTR2", "AJFSTR3", "WJFBKG", "WJFDSGN", "WJFCN", "WJFCP", "WJFVN", "WJFVP"},
                                       {"AIAGRID", "AIASTR1", "AIASTR1", "AIASTR1", "WIABKG2", "WIADSGN", "WIACN", "WIACP", "WIAVN", "WIAVP"}};
    static const int CXY[3][10][2] = {{{140, 310}, {73, 158}, {305, 125}, {500, 181}, {219, 429}, {407, 410}, {290, 433}, {240, 435}, {300, 429}, {220, 432}},
                                      {{108, 306}, {39, 164}, {272, 119}, {487, 209}, {216, 434}, {369, 416}, {286, 438}, {242, 438}, {296, 434}, {220, 437}},
                                      {{108, 306}, {73, 158}, {305, 125}, {500, 181}, {219, 414}, {415, 417}, {265, 430}, {238, 437}, {302, 431}, {223, 437}}};   /* FUN_0003b420 context 2 */
    clip *cl[10];
    int next = -1, f = 0, i, k, cx = CTX(clan), back = clan >= 2 ? 7 : 11, lheld = mw2_development_env("MW2_SC_HELD") != NULL;   /* TEST ONLY */
    int ed_m = -1, ed_box = 0, text_on = 0, whole[3] = {0, 0, 0};   /* the name being typed (member, box); names shown uncut */
    char ed_buf[20] = "";
    const char *script = headless ? mw2_development_env("MW2_SC_EVENTS") : NULL;   /* TEST ONLY: events as MW2_SHELL_MENU_EVENTS, one a pass */
    star_cfg *st = &g_star[clan];
    star_load(clan);
    const int reg = clan < 2 ? reg_selected(clan) : -1;
    const int mission = reg >= 0 && g_reg[reg].rank >= 0 && g_reg[reg].rank < 16 ? g_reg[reg].rank : 0;
    const mission_star ms = clan < 2 ? mission_sdsc(CAMPAIGN_SCEN[clan][mission]) : (mission_star){0};
    const int max_size = clan >= 2 ? g_ia.size[clan - 2] : ms.ok ? ms.size : 3;
    if (st->size > max_size) {
        st->size = max_size;
        star_save(clan);
    }
    load_bg(clan == 1 ? 21 : clan >= 2 ? 9 : 14);   /* background slots 15 / 22 / 10 (0x7f11c) */
    /* the button clips (0x3b8f6..): every pass hides 6-9 (0x395d0(k, 0x20)) and pauses 5 (clans: bit 0) or hides it (context
     * 2: 0x20); the pointer on MECH LAB (hotspot 1) runs 5 (clans) / shows it (context 2, 0x39610); the left button held
     * (+0x33) on hotspot 2-5 (NEXT / PREV FORMATION, ADD / DELETE STARMATE) shows clip 6-9 - the pressed button.
     * Hidden clips still step (0x39270). DOSBox: Instant Action, MECH LAB lit under the pointer, NEXT FORMATION while held */
    for (k = 0; k < 10; k++) cl[k] = clip_open(CLIPS[cx][k]);
    while (next == -1) {
        SDL_Event e;
        int hover = -1;
        const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
        if (!headless && (ed_m >= 0) != text_on) {   /* port: text input only while a name is typed */
            text_on = ed_m >= 0;
            if (text_on) SDL_StartTextInput(g_win); else SDL_StopTextInput(g_win);
        }
        if (!headless || script) {
            while (MW2_DEVELOPMENT_LOGS && script ? gm_script_event(&script, &e) : shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (ed_m >= 0) {   /* typing a name (FUN_0002a910): nothing else reacts */
                    int done = 0;
                    if (e.type == SDL_EVENT_TEXT_INPUT) {
                        const char *q;
                        for (q = e.text.text; *q; q++)
                            if (sc_name_char(ed_buf, (unsigned char)*q)) { size_t n = strlen(ed_buf); ed_buf[n] = *q; ed_buf[n + 1] = 0; }
                    } else if (e.type == SDL_EVENT_KEY_DOWN) {
                        SDL_Keycode kc = e.key.key;
                        if (kc == SDLK_BACKSPACE && ed_buf[0]) ed_buf[strlen(ed_buf) - 1] = 0;
                        else if (kc == SDLK_RETURN || kc == SDLK_KP_ENTER || kc == SDLK_ESCAPE) done = 1;
                    } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) done = 1;
                    if (done) {
                        snprintf(st->slot[ed_m].pilot, sizeof st->slot[ed_m].pilot, "%s", ed_buf);
                        whole[ed_m] = 1;
                        star_save(clan);
                        if (script) printf("sc: name %d '%s'\n", ed_m, ed_buf);
                        ed_m = -1;
                    }
                    if (script) break;
                    continue;
                }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.button == SDL_BUTTON_LEFT) lheld = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; if (script) break; continue; }   /* FUN_0003b420 -> 0x258e0 */
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y, member = -1;
                    i = sc_hotspot(st, cx, x, y, &member);
                    if (i >= 2) shell_sound(0x65, 0x32);   /* FUN_0003b420: formation, size and bay buttons click (0x91694) */
                    if (i >= 0 && !(i == 4 && st->size >= max_size)) {
                        if (i == 0) next = back;
                        else if (i == 1) { shell_sound(0x66, 0x32); g_lab_slot = 0; next = 9; }   /* MECH LAB (0x91698) */
                        else if (i == 2) st->formation = (st->formation + 1) % 6;
                        else if (i == 3) st->formation = (st->formation + 5) % 6;
                        else if (i == 4) { if (st->slot[st->size].mech < 0) st->slot[st->size].mech = st->slot[0].mech; st->size++; }
                        else if (i == 5 && st->size > 1) st->size--;
                        else if (i >= 6) {
                            g_lab_slot = member; next = 9;
                            if (script) printf("sc: change mech slot %d\n", g_lab_slot);
                        }
                        if (i >= 2 && i <= 5) {   /* FUN_0003aeb0 for each member: a shown name cut to 92 px, stored */
                            for (k = 0; k < 3; k++) {
                                size_t q;
                                whole[k] = 0;
                                if (k >= st->size) continue;
                                for (q = strlen(st->slot[k].pilot); q > 0 && text_width(&g_fthin, st->slot[k].pilot) > 92; q--) st->slot[k].pilot[q - 1] = 0;
                            }
                        }
                        star_save(clan);
                    }
                    for (k = 0; k < 3 && next == -1; k++) {   /* a name box (0x3bc2c..): its member's name typed */
                        const int *slot = SC_FORM_SLOT[st->formation][k];
                        const int mem = slot[0], box = slot[3];
                        const int *xy = SC_BOX_XY[clan == 1][box];
                        if (mem > st->size || (mem == 0 && cx != 2)) continue;
                        if (x < xy[0] || x >= xy[0] + 100 || y < xy[1] || y >= xy[1] + 10) continue;
                        ed_m = mem; ed_box = box;
                        snprintf(ed_buf, sizeof ed_buf, "%s", st->slot[mem].pilot);
                        if (strlen(ed_buf) > 15) ed_buf[15] = 0;
                        break;
                    }
                }
                if (script) break;
            }
        }
        draw_bg();
        g_clip_pal = mw2_development_env("MW2_NO_CLIPPAL") || !cl[0] || !cl[0]->s ? NULL : smk_palette(cl[0]->s);
        {   /* each clip steps at its own Smacker rate (the grids, bays and panels: 67 ms; DOSBox AWOGRID 71-74 ms a frame,
             * the 67 ms rounded up to the 70 Hz display) - the loop had stepped them every 66 ms pass */
            static Uint64 clast[10];
            Uint64 now = SDL_GetTicks();
            const int on = sc_hotspot(st, cx, *mx, *my, NULL);
            int bay_shown[3] = {0};
            for (i = 0; i < 3; i++) {
                const int *slot = SC_FORM_SLOT[st->formation][i];
                bay_shown[slot[3]] = slot[0] < st->size;
            }
            for (k = 0; k < 10; k++) {
                int shown = 1, runs = 1;
                if (!cl[k]) continue;
                if (k >= 1 && k <= 3 && !bay_shown[k - 1]) continue;   /* empty bays */
                if (k == 5) { if (cx == 2) shown = on == 1; else runs = on == 1; }
                if (k >= 6) shown = lheld && on == k - 4;
                if (headless || f == 0 || !cl[k]->s || (runs && now - clast[k] >= (Uint64)smk_frame_ms(cl[k]->s))) { if (runs || f == 0) clip_next(cl[k]); clast[k] = now; }
                if (shown) clip_blit(cl[k], CXY[cx][k][0], CXY[cx][k][1]);
            }
        }
        if (!mw2_development_env("MW2_SC_CLIPPAL")) g_clip_pal = NULL;
        {   /* FUN_0003b1f0: the formation (centred at 320, y 4) and four lines (y 35 / 50 / 65 / 80);
             * FUN_0003ad60 / 0x3aeb0: per formation (0x83e84: 3 x {member, showcase x, y, box}) the member's showcase
             * <ctx>sc<pic> on the grid and its box text (pilot cut at 92 px, 'Mech, tonnage) at 0x84210 / 0x8421c */
            static const char *SCP[3] = {"AWOSC", "AJFSC", "AIASC"};
            static const char *FORM_MIXED[6] = {"Echelon Left", "Echelon Right", "Line Abreast", "Line Astern", "V-Form", "Wedge"};
            char line[96];
            int total = 0, limit = clan >= 2 ? g_ia.tons[clan - 2] : mech_lab_kdmt(clan), bx = clan == 1 ? 1 : 0;
            for (k = 0; k < 3; k++) {
                const int *e = SC_FORM_SLOT[st->formation][k];
                const lance_slot *sl;
                int m2, tons;
                char nm[24], dn[32];
                clip *sc;
                if (e[0] >= st->size) continue;
                sl = &st->slot[e[0]];
                m2 = sl->mech;
                {   /* not chosen yet (campaign): the mission's own 'Mech (BRF2 SDSC), as the Mech Lab shows */
                    static lance_slot dflt;
                    if (m2 < 0 && clan < 2) {
                        int rg = reg_selected(clan), mm = rg >= 0 ? g_reg[rg].rank : 0;
                        mission_star ms = mission_sdsc(CAMPAIGN_SCEN[clan][mm >= 0 && mm < 16 ? mm : 0]);
                        dflt = *sl;
                        if (ms.ok && ms.loadout[e[0]][0]) { dflt.mech = mech_index_of(ms.loadout[e[0]]); snprintf(dflt.loadout, sizeof dflt.loadout, "%s", ms.loadout[e[0]]); }
                        sl = &dflt; m2 = dflt.mech;
                    }
                }
                if (m2 < 0) continue;
                tons = sl->loadout[0] ? loadout_tons(sl->loadout) : 0;
                if (tons <= 0) tons = MECHS[m2].tons;
                total += tons;
                snprintf(dn, sizeof dn, "%s%s", SCP[cx], MECH_PIC[m2]);
                if ((sc = clip_open(dn))) {   /* the showcase canvas' origin sits at (90, 135) of its frame coordinates (fitted to
                                                * the DOS capture: 0 offset error for all three 'Mechs) */
                    clip_blit(sc, e[1] - 90, e[2] - 135); clip_close(sc);
                }
                {   /* the pilot's name, cut to 92 px (FUN_0003aeb0) - whole just after it was typed */
                    size_t q;
                    int rg = clan < 2 && e[0] == 0 ? reg_selected(clan) : -1;   /* the player: the registered pilot's name */
                    snprintf(nm, sizeof nm, "%s", rg >= 0 ? g_reg[rg].name : sl->pilot);
                    for (q = strlen(nm); q > 0 && !whole[e[0]] && text_width(&g_fthin, nm) > 92; q--) nm[q - 1] = 0;
                }
                if (e[0] != ed_m) draw_text(&g_fthin, SC_BOX_XY[bx][e[3]][0], SC_BOX_XY[bx][e[3]][1], nm, pal, -1);
                draw_text(&g_fthin, SC_BOX_XY[bx][e[3]][0], SC_BOX_XY[bx][e[3]][1] + SC_LINE, MECHS[m2].name, pal, -1);
                snprintf(line, sizeof line, "%d.00 T", tons);
                draw_text(&g_fthin, SC_BOX_XY[bx][e[3]][0], SC_BOX_XY[bx][e[3]][1] + 2 * SC_LINE, line, pal, -1);
            }
            if (ed_m >= 0) {   /* the name being typed, with its cursor (0x2a910) */
                char eb[24];
                snprintf(eb, sizeof eb, "%s_", ed_buf);
                draw_text(&g_fthin, SC_BOX_XY[bx][ed_box][0], SC_BOX_XY[bx][ed_box][1], eb, pal, -1);
            }
            {
                char up[24];
                size_t q;
                snprintf(up, sizeof up, "%s", FORM_MIXED[st->formation]);
                for (q = 0; up[q]; q++) up[q] = (char)toupper((unsigned char)up[q]);
                draw_text(&SC_HEAD_FONT, 320 - text_width(&SC_HEAD_FONT, up) / 2, 4, up, pal, -1);
            }
            if (clan >= 2) snprintf(line, sizeof line, "Mission: Trial of Grievance");
            else snprintf(line, sizeof line, "Mission: %s", CAMPAIGN_TITLE[clan][mission]);
            draw_text(&g_fthin, 320 - text_width(&g_fthin, line) / 2, 35, line, pal, -1);
            snprintf(line, sizeof line, "Maximum 'Mechs in current Star: %d", max_size);
            draw_text(&g_fthin, 320 - text_width(&g_fthin, line) / 2, 50, line, pal, -1);
            snprintf(line, sizeof line, "Keshik Defined Maximum Tonnage (KDMT) per 'Mech: %d.00 T", limit);
            draw_text(&g_fthin, 320 - text_width(&g_fthin, line) / 2, 65, line, pal, -1);
            snprintf(line, sizeof line, "Current Total Mass of the Star: %d.00 T", total);
            draw_text(&g_fthin, 320 - text_width(&g_fthin, line) / 2, 80, line, pal, -1);
        }
        g_clip_pal = NULL;
        draw_text(&g_flabel, 100 - text_width(&g_flabel, "EXIT CONFIG") / 2, 450, "EXIT CONFIG", pal, 6);   /* grey (DOS) */
        hover = sc_hotspot(st, cx, *mx, *my, NULL);
        if (hover > 0) {   /* 0x7dc64: "~MECH LAB" centred, the others drawn from the label x */
            const char *t = SC_LABEL[hover];
            int lx2 = label_x(&t, SC_HS[cx][hover][4]);
            draw_text(&g_flabel, lx2, SC_HS[cx][hover][5], t, pal, -1);
        }
        f++;
        if (headless) { if (f >= frames && (!script || !*script) && next == -1) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(15);
        }
    }
    if (text_on) SDL_StopTextInput(g_win);
    if (mw2_development_env("MW2_SC_EVENTS")) { printf("sc: names"); for (k = 0; k < 3; k++) printf(" '%s'", st->slot[k].pilot); printf("\n"); fflush(stdout); }   /* TEST ONLY */
    for (k = 0; k < 10; k++) clip_close(cl[k]);
    return next;
}


/* a campaign mission: the player's lance file (until Star Configuration the mission's own BRF2 SDSC 'Mechs; Timber
 * Wolf / Mad Dog only for a mission without one - none in the campaign), the simulation, the result; success advances the pilot's campaign */
static int launch_campaign(int clan, int reg) { return launch_campaign_m(clan, reg, g_reg[reg].rank); }
/* mission m of the clan's campaign (the pilot's current one; the roster's LAUNCH OLD MISSION passes an earlier one) */
static int launch_campaign_m(int clan, int reg, int m)
{
    g_load_clan = clan;
    const char *simprj = NULL, *save = getenv("MW2_SAVE_DIR");
    char path[1024], err[256], line[4200], scen[16];
    prj_archive *a;
    lance_slot fr[3], en[3];
    int k, rc;
    if (m < 0 || m > 15) return -1;
    if (!save) save = g_dir;
    if (!simprj) simprj = sim_archive();
    a = prj_open(simprj, err, sizeof err);
    if (!a) { fprintf(stderr, "launch: cannot open %s: %s\n", simprj, err); return -1; }
    memset(fr, 0, sizeof fr); memset(en, 0, sizeof en);
    star_load(clan);
    {   /* the mission's star (BRF2 SDSC): trials assign the mechs; the size is capped; the limit scores underweight */
        mission_star ms = mission_sdsc(CAMPAIGN_SCEN[clan][m]);
        int sz = g_star[clan].size;
        if (ms.ok && g_star[clan].slot[0].mech < 0) sz = ms.def;   /* not configured: the mission's default size */
        if (ms.ok && sz > ms.size) sz = ms.size;                    /* capped at the maximum */
        for (k = 0; k < 3; k++) { fr[k] = g_star[clan].slot[k]; if (k >= sz) fr[k].mech = -1; en[k].mech = -1; }
        if (ms.ok && (CAMPAIGN_TRIAL[clan][m] || fr[0].mech < 0))
            for (k = 0; k < sz; k++)
                if (ms.loadout[k][0]) { fr[k].mech = mech_index_of(ms.loadout[k]); snprintf(fr[k].loadout, sizeof fr[k].loadout, "%s", ms.loadout[k]); }
        if (fr[0].mech < 0) fr[0].mech = clan == 1 ? 5 : 9;
        /* DOS MW2SHELL.EXE 0x22359: the underweight bonus uses the maximum star size times the per-mech limit. */
        g_last_limit = ms.ok ? ms.tons * ms.size : -1;
        g_last_tons = 0;
        for (k = 0; k < 3; k++)
            if (fr[k].mech >= 0) {
                char lo[16];
                snprintf(lo, sizeof lo, "%s", fr[k].loadout[0] ? fr[k].loadout : "");
                if (!lo[0]) snprintf(lo, sizeof lo, "%s00std", lance_mech_code(fr[k].mech));
                g_last_tons += loadout_tons(lo);
            }
    }
    snprintf(fr[0].pilot, sizeof fr[0].pilot, "%s", g_reg[reg].name);
    rc = lance_write_all(a, save, fr, en, 1);
    prj_close(a);
    if (rc) { fprintf(stderr, "launch: cannot write the lance files into %s\n", save); return -1; }
    /* Each flight supplies its own results and career counters. A failed launch must never score the last flight. */
    const char *const result_files[] = {"MW2MSN.CFG", "MW2CAR.CFG"};
    for (k = 0; k < 2; k++) {
        snprintf(path, sizeof path, "%s/%s", save, result_files[k]);
        if (remove(path) != 0 && errno != ENOENT) { perror(path); return -1; }
    }
    snprintf(scen, sizeof scen, "%s", CAMPAIGN_SCEN[clan][m]);
    snprintf(g_load_scene, sizeof g_load_scene, "%s", scen);
    for (k = 0; scen[k]; k++) if (scen[k] >= 'a' && scen[k] <= 'z') scen[k] = (char)(scen[k] - 32);
    if (MW2_DEVELOPMENT_LOGS) printf("launch: campaign mission %d %s (%s)\n", m + 1, scen, CAMPAIGN_TITLE[clan][m]);
    unsetenv("MW2_OE");
    setenv("MW2_OF", FORM_ARG[g_star[clan].formation], 1);
    setenv("MW2_PILOT", g_reg[reg].name, 1);
    { char cl[8]; snprintf(cl, sizeof cl, "%d", clan); setenv("MW2_CLAN", cl, 1); }   /* (the world's insignia decals) */
    sim_command(line, sizeof line, scen, save);
    sfx_lock(g_sfx); gus_song_close(g_song); g_song = NULL; mt32_song_close(g_msong); g_msong = NULL; SC55_STOP(); g_sc55_on = 0; g_song_entry = -1; sfx_unlock(g_sfx);   /* the menu music stops for the mission (the MT-32 one too) */
    if (mw2_development_env("MW2_SHELL_MUSICLOG")) fprintf(stderr, "music: stop (mission)\n");   /* TEST ONLY */
    sfx_stop_loops(g_sfx);
    shell_hide_for_sim();
    loading_screen(g_load_clan);
    rc = run_simulation(line, scen);
    sim_returned(rc);
    shell_show_after_sim();
    if (read_results(save)) return 0;
    fprintf(stderr, "launch: the simulation returned without a complete mission result\n");
    return -1;
}



static void shell_message(SDL_Renderer *rd, SDL_Texture *tx, int headless, const char *msg);
/* ---- the Hall of Honor (FUN_00028250, the global menu's 4th entry): background slot 2 (DATABASE entry 1), logo
 * amwlogo1 at (120,4); headers at
 * y 150: Pilot 0, Clan 125, Rank 200, Honor 325, Kills 400, Hit % 460, Last Mission 520; the 20 registry pilots
 * sorted by honor (FUN_000281e0: honor, then missions), the top 8 from y 182 every 16; any click / key closes */
static const char *CLAN_NAME[3] = {"Wolf", "Jade Falcon", "Ghost Bear"};   /* 0x7d3b8 */
static int key_is_modifier(SDL_Keycode k)
{
    return k == SDLK_LSHIFT || k == SDLK_RSHIFT || k == SDLK_LCTRL || k == SDLK_RCTRL || k == SDLK_LALT || k == SDLK_RALT ||
           k == SDLK_LGUI || k == SDLK_RGUI || k == SDLK_CAPSLOCK || k == SDLK_NUMLOCKCLEAR || k == SDLK_SCROLLLOCK || k == SDLK_MODE;
}
/* FUN_000281e0: rank title (+0x10), then honor (+0x14), then missions done (+0xc), each the higher first */
static int honor_cmp(const void *a, const void *b)
{
    const pilot_rec *x = *(const pilot_rec *const *)a, *y = *(const pilot_rec *const *)b;
    if (x->title != y->title) return x->title > y->title ? -1 : 1;
    if (x->honor != y->honor) return x->honor > y->honor ? -1 : 1;
    if (x->rank != y->rank) return x->rank > y->rank ? -1 : 1;
    return 0;
}
/* ---- Hall of Honor (FUN_00028250): background slot 2 (entry 1), amwlogo1 at (120,4); all 20 registry records sorted
 * (qsort 0x48dc1, FUN_000281e0) and the first eight shown - a deleted record keeps its place and is skipped. Headings
 * Pilot / Clan / Rank / Honor / Kills / Hit % / Last Mission at x 0, 125, 200, 325, 400, 460, 520, y 150, shell font
 * 0x1c; rows from y 182 every 16 (used records only) in font 0x20 (DAT_0009116c): name, clan (0x7d3b8), rank title
 * (0x7d394), honor "%d", kills "%d", hits x 100 / shots "%d%%" ("-" with no shots), the title of the last mission done
 * ("----" with none). Any key or a left / right press returns. */
static void hall_of_honor(SDL_Renderer *rd, SDL_Texture *tx, int headless)
{
    const pilot_rec *list[20];
    int i, done = 0;
    smk *logo = open_smk("AMWLOGO1");
    Uint64 last = 0;
    reg_load();
    for (i = 0; i < 20; i++) list[i] = &g_reg[i];
    wc_qsort(list, 20, sizeof list[0], honor_cmp);   /* the library qsort 0x48dc1: ties as Watcom's leaves them */
    load_bg(1);
    while (!done) {
        SDL_Event e;
        const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
        static const int CX[7] = {0, 125, 200, 325, 400, 460, 520};
        static const char *HD[7] = {"Pilot", "Clan", "Rank", "Honor", "Kills", "Hit %", "Last Mission"};
        int y = 182;
        draw_bg();
        if (logo) {
            Uint64 now = SDL_GetTicks();
            if (headless || now - last >= (Uint64)smk_frame_ms(logo) || last == 0) { smk_next(logo); last = now; }
            if (logo) blit_smk(logo, 120, 4);
        }
        for (i = 0; i < 7; i++) draw_text(&g_flabel, CX[i], 150, HD[i], pal, -1);
        for (i = 0; i < 8; i++) {
            const pilot_rec *r = list[i];
            char v[48], nm[17];
            int c = r->clan >= 0 && r->clan < 3 ? r->clan : (int)((r - g_reg) / 10);
            if (!r->used) continue;
            memcpy(nm, r->name, 16); nm[16] = 0;
            if (headless && mw2_development_env("MW2_SHELL_HOH")) printf("hoh: %s\n", nm);   /* TEST ONLY */
            draw_text(&g_fthin, CX[0], y, nm, pal, -1);
            draw_text(&g_fthin, CX[1], y, CLAN_NAME[c], pal, -1);
            draw_text(&g_fthin, CX[2], y, RANK_TITLE[r->title >= 0 && r->title < 9 ? r->title : 0], pal, -1);
            snprintf(v, sizeof v, "%d", r->honor); draw_text(&g_fthin, CX[3], y, v, pal, -1);
            snprintf(v, sizeof v, "%d", r->stats[0]); draw_text(&g_fthin, CX[4], y, v, pal, -1);
            if (r->stats[2] != 0) snprintf(v, sizeof v, "%d%%", r->stats[1] * 100 / r->stats[2]); else snprintf(v, sizeof v, "-");
            draw_text(&g_fthin, CX[5], y, v, pal, -1);
            snprintf(v, sizeof v, "%s", r->rank > 0 && r->rank <= 16 && c < 2 ? CAMPAIGN_TITLE[c][r->rank - 1] : "----");
            draw_text(&g_fthin, CX[6], y, v, pal, -1);
            y += 16;
        }
        if (headless) break;
        while (shell_poll(&e))
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && !key_is_modifier(e.key.key)) ||
                (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && (e.button.button == SDL_BUTTON_LEFT || e.button.button == SDL_BUTTON_RIGHT))) done = 1;
        SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
        SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
        SDL_Delay(30);
    }
    smk_close(logo);
}


/* ---- Combat Variables (the global menu's 2nd entry, FUN_000258e0 case 1): background slot 3 (entry 2), logo amwlogo1
 * (120,4); widget table 0x7d09c: values at x 393 - DIFFICULTY y 219 (MW2DIF +5), HEAT TRACKING 239 (+4), OBJECT TEXTURES
 * 277, TERRAIN TEXTURES 297, DISPLAY DETAIL 317, OBJECT DENSITY 337, CHUNKY EXPLOSIONS 357 (MW2SND +0x14 .. +0x24),
 * RESOLUTION 377 (MW2SND +0x2c), INVULNERABILITY 416 (MW2DIF +1), UNLIMITED AMMO 436 (+0), NO COLLISION DAMAGE 456 (+3);
 * sliders MUSIC / EFFECTS / VOICE at (335, 128 / 152 / 176) 285 wide (MW2SND +0xc / +4 / +8). RESOLUTION keeps its
 * meaning - the sim drawn at 320x200 / 640x480 / 1024x768 (MW2PORT.CFG render=, the original byte written as VGA /
 * vesa480 / vesa768) - plus the port's NATIVE choices (the display's resolution, anti-aliasing off / 2X / 4X / 8X); the
 * port's DISPLAY row at y 397 picks desktop / windowed / the display's modes, and its right half (x 515 on) the port's
 * HUD layout - HUD WIDE / HUD ORIGINAL (mw2port.cfg hud_layout=; no room for a row of its own); the TEXTURES row's
 * right part (x 495 on) the port's DOS shading - DOS DITHERED / DOS SMOOTH (mw2port.cfg dos_shading=, the DOS renderer only);
 * the OBJECT DENSITY and CHUNKY EXPLOSIONS rows' right parts (x 495 on) the port's movie look - FMV ORIGINAL / SMOOTH /
 * SCANLINES / CRT / CURVED CRT (mw2port.cfg videos=) - and fit - FMV 4:3 / FILL / STRETCH (video_fit=), each click the next
 * (play_cinematic's movie looks: a port presentation option); the DIFFICULTY row's right part (x 495 on, under the MUSIC
 * slider) the menu music's device - MUSIC AUTO / MT-32 / SC-55 / GUS (mw2port.cfg menu_music=; AUTO and the devices whose
 * files are here, applied on leaving the screen) */
/* the port's GPU interface (mw2port.cfg gpu=, the RESOLUTION row's right half). Windows: the backends SDL's GPU API can
 * run here (1 Direct3D 12, 2 Vulkan), asked once */
#if defined(_WIN32) && !defined(MW2_RB_GL12)
static int gpu_backends(void)
{
    static int mask = -1;
    static const char *const NAME[2] = {"direct3d12", "vulkan"};
    int k;
    if (mask >= 0) return mask;
    mask = 0;
    for (k = 0; k < 2; k++) {
        SDL_PropertiesID p = SDL_CreateProperties();
        SDL_SetStringProperty(p, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, NAME[k]);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, k == 0);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, k == 1);
        if (SDL_GPUSupportsProperties(p)) mask |= 1 << k;
        SDL_DestroyProperties(p);
    }
    return mask;
}
#endif
/* the GPU interface the simulation will start with this setting (rb_init's order: the chosen one, else the other) */
static const char *gpu_backend_text(int gpu)
{
#if defined(MW2_RB_GL12)   /* the legacy build: OpenGL 1.2 only */
    (void)gpu;
    return "GPU OPENGL";
#elif defined(_WIN32)
    const int m = gpu_backends();
    if (gpu == PORTCFG_GPU_VULKAN) return (m & 2) || !(m & 1) ? "GPU VULKAN" : "GPU D3D12";
    return (m & 1) || !(m & 2) ? "GPU D3D12" : "GPU VULKAN";
#elif defined(__APPLE__)
    (void)gpu;
    return "GPU METAL";
#else
    (void)gpu;
    return "GPU VULKAN";
#endif
}

/* the k-th word of a row in the pristine background (the option words: the columns differing from the column's key
 * colour at (380,130), split at gaps of 6+ pixels); returns its x range */
static int32_t rd32(const uint8_t *b) { return (int32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24); }
static void wr32(uint8_t *b, int32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }

/* ---- Combat Variables (the global menu's 2nd entry, FUN_000258e0 case 1): background slot 3 (entry 2) holds every
 * option word; the value column (375,124) 258x352 is blanked and the chosen word copied back (widget table 0x7d09c,
 * x 393): DIFFICULTY y 219 (MW2DIF +5: EASY MEDIUM HARD), HEAT TRACKING 239 (+4), OBJECT TEXTURES 277, TERRAIN
 * TEXTURES 297, DISPLAY DETAIL 317, OBJECT DENSITY 337 (HIGH / LOW), CHUNKY EXPLOSIONS 357 (MW2SND.CFG int32 +0x14 ..
 * +0x24, 1 = ON / HIGH), RESOLUTION 377 (MW2SND +0x2c: the VESA driver name, vesa480.dll / vesa768.dll), INVULNERABILITY
 * 416 (MW2DIF +1), UNLIMITED AMMO 436 (+0), NO COLLISION DAMAGE 456 (+3); sliders MUSIC / EFFECTS / VOICE at
 * (335, 128 / 152 / 176) 285 wide = MW2SND int32 16.16 at +0xc / +4 / +8. The port: RESOLUTION lists the display's
 * modes: see above. The port's look rows RENDERER (y 239) and TEXTURES (y 258) head the DETAIL group: the artwork's
 * DIFFICULTY group (its heading and HEAT TRACKING, y 219-252) is drawn 20 px higher, into the gap under the sliders
 * (the VOICE track ends at y 192), and the DETAIL heading moves up from the OBJECT TEXTURES row to the RENDERER row -
 * every row then 19-20 px apart as the original's, each group headed by its red word. */
static int gm_script_event(const char **sp, SDL_Event *e);
static float menu_volume(int32_t value)
{
    return (float)(value < 0 ? 0 : value > 65536 ? 65536 : value) / 65536.0f;
}

static void menu_audio_levels(const uint8_t *snd)
{
    sfx_lock(g_sfx);
    g_music_gain = menu_volume(rd32(snd + 0x0c));
#ifdef MW2_CLASSIC_MAC
    qtmidi_set_gain(g_music_gain);
#endif
    sfx_unlock(g_sfx);
    sfx_set_gains(g_sfx, menu_volume(rd32(snd + 0x04)), menu_volume(rd32(snd + 0x08)));
    if (g_amb) sfx_pcm_level(g_sfx, g_amb->pcm, g_amb_level, 0.0f);
    sfx_pcm_level(g_sfx, g_clip_loop, 1.0f, 0.0f);
}

static void menu_slider(uint8_t *snd, int offset, int x)
{
    int old = rd32(snd + offset), value = x - 350;
    value = (value < 0 ? 0 : value > 256 ? 256 : value) << 8;
    if (old == value) return;
    wr32(snd + offset, value);
    if (offset == 0x08) snd[0x10] = (snd[0x10] & ~2) | (value > 0 ? 2 : 0);
    menu_audio_levels(snd);
    if (abs((int)(menu_volume(old) * 65536.0f) - value) >= 0xa00) {
        /* 0x25551 plays the 0x66 sample using the gain of the slider being moved. */
        sfx_set_gains(g_sfx, 1.0f, menu_volume(rd32(snd + 0x08)));
        shell_sound(0x66, (0x32 * value) >> 16);
        sfx_set_gains(g_sfx, menu_volume(rd32(snd + 0x04)), menu_volume(rd32(snd + 0x08)));
    }
}

static int combat_variables(SDL_Renderer *rd, SDL_Texture *tx, int headless)
{
    const char *script = headless ? mw2_development_env("MW2_CV_EVENTS") : NULL;   /* TEST ONLY: events as MW2_SHELL_MENU_EVENTS, all in
                                                                       * the one headless pass; the settings then saved */
    uint8_t snd[60], dif[8];
    char p[700];
    FILE *f;
    portcfg pc;
    int done = 0, quit = 0, i, nmodes = 0, mi = -1, mm0, slider = -1;
    static const int SY[3] = {128, 152, 176}, SO[3] = {0x0c, 0x04, 0x08};
    struct { int w, h; } modes[64];
    smk *logo = open_smk("AMWLOGO1");
    shp_frame slider_art[2] = {{0}};
    int slider_ok[2] = {0};
    uint8_t *slider_data = NULL;
    long slider_size = shelldb_entry(&g_db, 7, &slider_data);
#ifdef MW2_CLASSIC_MAC
    Uint64 logo_next = 0;
    int redraw = 1;
#endif
    if (slider_size > 0)
        for (i = 0; i < 2; i++) slider_ok[i] = shp_decode(slider_data, (size_t)slider_size, i, &slider_art[i]) == 0;
    free(slider_data);
    /* the original's rows (DIFFICULTY and HEAT TRACKING 20 px up, see above), the port's DISPLAY, RENDERER, TEXTURES */
    static const int ROW_Y[14] = {199, 219, 277, 297, 317, 337, 357, 377, 397, 416, 436, 456, 239, 258};
    static const char *const ED_TEXT[PORTCFG_ED_COUNT] = {"ENHANCED", "DOS", "3DFX", "ATI RAGE", "S3 VIRGE", "POWERVR", "MATROX MYSTIQUE", "RENDITION", "MODERN"};
    static const char *const TX_TEXT[PORTCFG_TX_COUNT] = {"ORIGINAL", "TITANIUM"};
    int tx_lock;
    memset(snd, 0, sizeof snd); memset(dif, 0, sizeof dif);
    wr32(snd + 0x0c, 65536); wr32(snd + 0x04, 65536); wr32(snd + 0x08, 65536);
    snd[0x10] = 0x0f;
    for (i = 0x14; i <= 0x24; i += 4) wr32(snd + i, 1);
    dif[3] = 1; dif[4] = 1; dif[5] = 1;
    snprintf(p, sizeof p, "%s", gpath("MW2SND.CFG"));
    if ((f = fopen(p, "rb"))) {
        size_t len = fread(snd, 1, sizeof snd, f);
        if (len >= 12 && len <= 16 && rd32(snd + 0x08) == 0) snd[0x10] &= ~2;
        fclose(f);
    }
    snprintf(p, sizeof p, "%s", gpath("MW2DIF.CFG")); if ((f = fopen(p, "rb"))) { if (fread(dif, 1, sizeof dif, f)) {} fclose(f); }
    portcfg_load(g_dir, &pc);
    mm0 = pc.menu_music;
    {
        int n = 0, k, j;
        SDL_DisplayMode **dms = SDL_GetFullscreenDisplayModes(SDL_GetPrimaryDisplay(), &n);   /* SDL3: largest first, as SDL2's list */
        for (k = 0; dms && k < n && nmodes < 64; k++) {
            const SDL_DisplayMode *dm = dms[k];
            for (j = 0; j < nmodes; j++) if (modes[j].w == dm->w && modes[j].h == dm->h) break;
            if (j == nmodes && dm->w >= 640 && dm->h >= 480) { modes[nmodes].w = dm->w; modes[nmodes].h = dm->h; nmodes++; }
        }
        SDL_free(dms);
        if (pc.mode == 2) for (j = 0; j < nmodes; j++) if (modes[j].w == pc.w && modes[j].h == pc.h) mi = j;
    }
    load_bg(2);
    while (!done) {
        SDL_Event e;
        int sel[14];
        char res[32], aa[16];
        /* TEXTURES is ORIGINAL and not changeable with the DOS renderer (its palette-indexed textures) or without the
         * titanium/ folder, TITANIUM and not changeable with RENDITION (a Titanium plugin); shown in grey then */
        tx_lock = !portcfg_texset_ok(&g_cfg, pc.renderer, PORTCFG_TX_TITANIUM) || pc.renderer == PORTCFG_ED_RENDITION;
        if (!headless || script) {
            while (MW2_DEVELOPMENT_LOGS && script ? gm_script_event(&script, &e) : shell_poll(&e)) {
#ifdef MW2_CLASSIC_MAC
                redraw = 1;
#endif
                /* the loop runs while 0x2a6f0 reads no key and 0x377b0 no right press (FUN_000258e0 case 1): any key leaves -
                 * one the DOS keyboard reads as a character (not a lone Shift / Ctrl / Alt) */
                if (e.type == SDL_EVENT_QUIT) { quit = done = 1; break; }
                if ((e.type == SDL_EVENT_KEY_DOWN && !key_is_modifier(e.key.key))
                    || (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT)) done = 1;
                if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) slider = -1;
                if (e.type == SDL_EVENT_MOUSE_MOTION && slider >= 0) menu_slider(snd, SO[slider], (int)e.motion.x);
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y;
                    for (i = 0; i < 14; i++) {
                        if (x < 375 || x > 633 || y < ROW_Y[i] - 2 || y > ROW_Y[i] + 14) continue;
                        if (i == 0 && x >= 495) {   /* the port's menu music device: AUTO and the devices whose files are here */
#ifndef MW2_CLASSIC_MAC
                            int d2 = pc.menu_music, tries;
                            for (tries = 0; tries < PORTCFG_MM_COUNT; tries++) {
                                d2 = (d2 + 1) % PORTCFG_MM_COUNT;
                                if (d2 == PORTCFG_MM_AUTO || g_mm_have[d2]) break;
                            }
                            pc.menu_music = g_cfg.menu_music = d2;
#endif
                        }
                        else if (i == 0) dif[5] = (uint8_t)((dif[5] + 1) % 3);
                        else if (i == 1) dif[4] ^= 1;
                        else if (i == 2 && x >= 495) pc.vsync ^= 1;
                        else if (i == 5 && x >= 495) pc.videos = g_cfg.videos = (pc.videos + 1) % PORTCFG_VID_COUNT;   /* the port's
                                                                         * movie look (FMV ...; the next movie shows it) */
                        else if (i == 6 && x >= 495) pc.video_fit = g_cfg.video_fit = (pc.video_fit + 1) % PORTCFG_FIT_COUNT;   /* its fit */
                        else if (i >= 2 && i <= 6) wr32(snd + 0x14 + 4 * (i - 2), !rd32(snd + 0x14 + 4 * (i - 2)));
                        else if (i == 7 && x >= 515) {   /* the port's GPU interface (Windows: Direct3D 12 / Vulkan, those that run here;
                                                          * Linux Vulkan and macOS Metal only - shown greyed) */
#if defined(_WIN32) && !defined(MW2_RB_GL12)
                            if (pc.gpu == PORTCFG_GPU_VULKAN) { if (gpu_backends() & 1) pc.gpu = PORTCFG_GPU_D3D12; }
                            else if (gpu_backends() & 2) pc.gpu = PORTCFG_GPU_VULKAN;
#endif
                        }
                        else if (i == 7) {   /* RESOLUTION: NATIVE (no AA, 2X, 4X, 8X) -> 320x200 -> 640x480 -> 1024x768 */
                            if (!pc.render_w) {
                                if (pc.aa < 8) pc.aa = pc.aa == 0 ? 2 : pc.aa * 2;
                                else { pc.render_w = 320; pc.render_h = 200; pc.render_full_native = 0; }
                            } else if (pc.render_w == 320) { pc.render_w = 640; pc.render_h = 480; }
                            else if (pc.render_w == 640) { pc.render_w = 1024; pc.render_h = 768; }
                            else { pc.render_w = pc.render_h = 0; pc.aa = 0; }
                            {   /* the original's field: VGA (none) / vesa480.dll / vesa768.dll */
                                int hh = pc.render_w ? pc.render_h : (pc.mode == 2 ? pc.h : 768);
                                memset(snd + 0x2c, 0, 16);
                                if (hh >= 700) memcpy(snd + 0x2c, "vesa768.dll", 11); else if (hh >= 400) memcpy(snd + 0x2c, "vesa480.dll", 11);
                            }
                        }
                        else if (i == 8 && x >= 515) pc.hud_original ^= 1;   /* the port's HUD layout: wide / original */
                        else if (i == 8) {   /* the port's DISPLAY: desktop -> windowed -> the display's modes -> desktop */
                            if (pc.mode == 0) pc.mode = 1;
                            else if (pc.mode == 1) { if (nmodes) { pc.mode = 2; mi = 0; pc.w = modes[0].w; pc.h = modes[0].h; } else pc.mode = 0; }
                            else if (++mi < nmodes) { pc.w = modes[mi].w; pc.h = modes[mi].h; }
                            else pc.mode = 0;
                        }
                        else if (i == 9) dif[1] ^= 1;
                        else if (i == 10) dif[0] ^= 1;
                        else if (i == 11) dif[3] = !dif[3];
                        else if (i == 12) {   /* the port's RENDERER: how the simulation is drawn, editions whose files are here */
                            int e2 = pc.renderer, tries;
                            for (tries = 0; tries < PORTCFG_ED_COUNT; tries++) {
                                char m1[PORTCFG_PATH], m2[PORTCFG_PATH], m3[PORTCFG_PATH], m4[PORTCFG_PATH], m5[PORTCFG_PATH];
                                e2 = (e2 + 1) % PORTCFG_ED_COUNT;
                                if (portcfg_edition(&g_cfg, e2, m1, m2, m3, m4, m5) == 0) break;
                            }
                            pc.renderer = g_cfg.renderer = e2;
                        }
                        else if (i == 13 && x >= 495) pc.dos_sky_smooth ^= 1;   /* the port's DOS shading: dithered / smooth */
                        else if (i == 13 && !tx_lock)   /* the port's TEXTURES: ORIGINAL / TITANIUM */
                            pc.texset = g_cfg.texset = pc.texset == PORTCFG_TX_TITANIUM ? PORTCFG_TX_ORIGINAL : PORTCFG_TX_TITANIUM;
                    }
                    for (i = 0; i < 3; i++) {   /* MUSIC / EFFECTS / VOICE */
                        if (x >= 335 && x <= 620 && y >= SY[i] && y <= SY[i] + 21) {
                            slider = i;
                            menu_slider(snd, SO[i], x);
                        }
                    }
                }
            }
        }
        if (done && !headless) break;
#ifdef MW2_CLASSIC_MAC
        Uint64 now = SDL_GetTicks();
        int animate = !headless && logo && now >= logo_next;
        if (animate) {
            smk_next(logo);
            logo_next = now + (Uint64)ceil(smk_frame_ms(logo));
        }
        if (animate && 4 + smk_height(logo) > SY[0] - 1) redraw = 1;
        if (!headless && !redraw) {
            if (animate) {
                SDL_Rect area = {120, 4, smk_width(logo), smk_height(logo)};
                blit_smk(logo, area.x, area.y);
                shell_upload_region(tx, area);
                SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            }
            SDL_Delay(17);
            continue;
        }
        redraw = 0;
#endif
        sel[0] = dif[5] <= 2 ? dif[5] : 1; sel[1] = dif[4] ? 0 : 1;
        for (i = 0; i < 5; i++) sel[2 + i] = rd32(snd + 0x14 + 4 * i) ? 0 : 1;   /* ON / HIGH first */
        /* RESOLUTION: the original's three words when the sim draws at one of them (render=), else the port's NATIVE text */
        sel[7] = pc.render_w == 320 ? 0 : pc.render_w == 640 ? 1 : pc.render_w == 1024 ? 2 : -1;
        sel[8] = -1;                                                           /* the port's DISPLAY row */
        sel[9] = dif[1] ? 0 : 1; sel[10] = dif[0] ? 0 : 1; sel[11] = dif[3] ? 1 : 0;   /* NO COLLISION DAMAGE */
        if (pc.mode == 0) snprintf(aa, sizeof aa, "DESKTOP");
        else if (pc.mode == 1) snprintf(aa, sizeof aa, "WINDOWED");
        else snprintf(aa, sizeof aa, "%dx%d", pc.w, pc.h);
        if (pc.aa) snprintf(res, sizeof res, "%s %dX AA", pc.render_full_native ? "EXACT" : "NATIVE", pc.aa);
        else snprintf(res, sizeof res, "%s", pc.render_full_native ? "NATIVE EXACT" : "NATIVE");
        draw_bg();
        {   /* the port's layout (see above): the DIFFICULTY group's artwork 20 px up, the DETAIL heading to the RENDERER row */
            int y;
            for (y = 219; y <= 252; y++)
                memcpy(g_fb + (y - 20) * W * 3, g_fb + y * W * 3, 375 * 3);
            for (y = 233; y <= 252; y++) memset(g_fb + y * W * 3, 0, 375 * 3);
            for (y = 276; y <= 294; y++) {
                memcpy(g_fb + (y - 38) * W * 3, g_fb + y * W * 3, 171 * 3);
                memset(g_fb + y * W * 3, 0, 171 * 3);
            }
            for (y = 124; y < 476; y++) memset(g_fb + (y * W + 375) * 3, 0, 259 * 3);
        }
        {   /* every value in one lettering (the port's rows had made the artwork's words look out of place): the chosen
             * value per row as text at x 393; the DISPLAY label right-aligned at 360 */
            static const char *const DIFF[3] = {"EASY", "MEDIUM", "HARD"};
            char vals[14][32];
            tt_item it;
            int k;
            static const char *const FMV_TEXT[PORTCFG_VID_COUNT] = {"FMV ORIGINAL", "FMV SMOOTH", "FMV SCANLINES", "FMV CRT", "FMV CURVED CRT"};
            static const char *const FIT_TEXT[PORTCFG_FIT_COUNT] = {"FMV 4:3", "FMV FILL", "FMV STRETCH"};
            static const char *const MM_TEXT[PORTCFG_MM_COUNT] = {"MUSIC AUTO", "MUSIC MT-32", "MUSIC SC-55", "MUSIC GUS"};
            const char *lines[24];
            int ly[24], lx[24], gpu_lock, mm_lock, ndev = 0;
            for (k = 0; k < 14; k++) {
                if (k == 0) snprintf(vals[k], sizeof vals[k], "%s", DIFF[sel[0] >= 0 && sel[0] < 3 ? sel[0] : 1]);
                else if (k == 4 || k == 5) snprintf(vals[k], sizeof vals[k], "%s", sel[k] == 0 ? "HIGH" : "LOW");   /* DISPLAY DETAIL, OBJECT DENSITY */
                else if (k == 7) snprintf(vals[k], sizeof vals[k], "%s", sel[7] == 0 ? "320x200" : sel[7] == 1 ? "640x480" : sel[7] == 2 ? "1024x768" : res);
                else if (k == 8) snprintf(vals[k], sizeof vals[k], "%s", aa);
                else if (k == 12) {   /* without the 3d/ folder the DOS look is used whatever is chosen: said here */
                    if (g_cfg.no3d && (pc.renderer == PORTCFG_ED_ENHANCED || pc.renderer == PORTCFG_ED_3DFX || pc.renderer == PORTCFG_ED_ATI || pc.renderer == PORTCFG_ED_RENDITION))
                        snprintf(vals[k], sizeof vals[k], "DOS - NO 3D FOLDER");
                    else snprintf(vals[k], sizeof vals[k], "%s", ED_TEXT[pc.renderer >= 0 && pc.renderer < PORTCFG_ED_COUNT ? pc.renderer : 0]);
                }
                else if (k == 13) snprintf(vals[k], sizeof vals[k], "%s", TX_TEXT[portcfg_texset_for(&g_cfg, pc.renderer, pc.texset) == PORTCFG_TX_TITANIUM ? 1 : 0]);
                else snprintf(vals[k], sizeof vals[k], "%s", sel[k] == 0 ? "ON" : "OFF");
                lines[k] = vals[k]; ly[k] = ROW_Y[k] + 1; lx[k] = 393;
            }
            lines[14] = "DISPLAY"; ly[14] = 398; lx[14] = 360;
            lines[15] = "RENDERER"; ly[15] = ROW_Y[12] + 1; lx[15] = 360;
            lines[16] = "TEXTURES"; ly[16] = ROW_Y[13] + 1; lx[16] = 360;
            lines[17] = pc.hud_original ? "HUD ORIGINAL" : "HUD WIDE"; ly[17] = ROW_Y[8] + 1; lx[17] = 520;   /* the DISPLAY row's right half */
            lines[18] = pc.dos_sky_smooth ? "DOS SMOOTH" : "DOS DITHERED"; ly[18] = ROW_Y[13] + 1; lx[18] = 500;   /* the TEXTURES row's (from 500: the column ends at 633) */
            lines[19] = gpu_backend_text(pc.gpu); ly[19] = ROW_Y[7] + 1; lx[19] = 520;   /* the RESOLUTION row's right half */
            /* the movie look and fit: OBJECT DENSITY's and CHUNKY EXPLOSIONS' right part (x 495 on, as DOS shading's) */
            lines[20] = FMV_TEXT[pc.videos >= 0 && pc.videos < PORTCFG_VID_COUNT ? pc.videos : 0]; ly[20] = ROW_Y[5] + 1; lx[20] = 500;
            lines[21] = FIT_TEXT[pc.video_fit >= 0 && pc.video_fit < PORTCFG_FIT_COUNT ? pc.video_fit : 0]; ly[21] = ROW_Y[6] + 1; lx[21] = 500;
#if defined(_WIN32) && !defined(MW2_RB_GL12)
            gpu_lock = gpu_backends() != 3;   /* only one runs here: nothing to choose */
#else
            gpu_lock = 1;   /* Linux: Vulkan, macOS: Metal, the legacy build OpenGL - the only one */
#endif
            /* the menu music device: the DIFFICULTY row's right part (x 495 on, as DOS shading's), under the MUSIC slider; greyed
             * with fewer than two devices (nothing to choose) or a chosen device whose files are gone (auto's choice plays) */
            for (k = PORTCFG_MM_MT32; k < PORTCFG_MM_COUNT; k++) ndev += g_mm_have[k] != 0;
            mm_lock = ndev < 2 || (pc.menu_music > 0 && pc.menu_music < PORTCFG_MM_COUNT && !g_mm_have[pc.menu_music]);
            lines[22] = MM_TEXT[pc.menu_music > 0 && pc.menu_music < PORTCFG_MM_COUNT ? pc.menu_music : 0]; ly[22] = ROW_Y[0] + 1; lx[22] = 500;
#ifdef MW2_CLASSIC_MAC
            lines[22] = g_use_builtin ? "QUICKTIME MIDI" : "MUSIC OFF";
            mm_lock = 1;
#endif
            lines[23] = pc.vsync ? "VSYNC ON" : "VSYNC OFF"; ly[23] = ROW_Y[2] + 1; lx[23] = 500;
            for (k = 0; k < 24; k++) {
                const char *t = lines[k];
                int grey = (tx_lock && (k == 13 || k == 16)) || (gpu_lock && k == 19) || (mm_lock && k == 22);   /* TEXTURES locked / the GPU fixed / one music device: greyed */
                if (!ttext_available()) {   /* no font file: the original menu font */
                    int tx2 = (k >= 14 && k < 17) ? lx[k] - text_width(&g_flabel, t) : lx[k];
                    draw_text(&g_flabel, tx2, ly[k] - 1, t, (const uint8_t (*)[3])g_bg.pal, grey ? 6 : -1);
                } else if (g_text_hires) { int n0 = g_ntt; tt_text(lx[k], ly[k], t, (k >= 14 && k < 17)); if (grey && g_ntt > n0) g_tt[n0].rgb[0] = g_tt[n0].rgb[1] = g_tt[n0].rgb[2] = 110; }
                else { memset(&it, 0, sizeof it); it.x = lx[k]; it.y = ly[k]; it.align = (k >= 14 && k < 17); it.cap = 12.0f; it.rgb[0] = it.rgb[1] = it.rgb[2] = grey ? 110 : 221; snprintf(it.t, sizeof it.t, "%s", t); tt_raster(&it); }
            }
        }
        if (logo) {
#ifdef MW2_CLASSIC_MAC
            if (headless) smk_next(logo);
#else
            smk_next(logo);
#endif
            blit_smk(logo, 120, 4);
        }
        {   /* the sliders (MW2SHELL 0x25480): DATABASE entry 7 (SHP) - frame 1, the track, at (335, y), then frame 0, the
             * knob, at (335 + 15 + v - 7, y - 1), v = the 16.16 level >> 8 (0..256) */
            for (i = 0; i < 3; i++) {
                int v = rd32(snd + SO[i]), fi;
                v = v < 0 ? 0 : v > 65536 ? 65536 : v;
                v >>= 8;
                for (fi = 1; fi >= 0; fi--) {
                    const shp_frame *fr = &slider_art[fi];
                    int ox = fi ? 335 : 335 + 15 + v - 7, oy = fi ? SY[i] : SY[i] - 1, xx, yy;
                    if (!slider_ok[fi]) continue;
                    for (yy = 0; yy < fr->h; yy++)
                        for (xx = 0; xx < fr->w; xx++) {
                            int px = ox + fr->left + xx, py = oy + fr->top + yy;
                            if (!fr->mask[yy * fr->w + xx] || px < 0 || py < 0 || px >= W || py >= H) continue;
                            memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr->pix[yy * fr->w + xx]], 3);
                        }
                }
            }
        }
        if (headless) break;
        SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
        SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
#ifdef MW2_CLASSIC_MAC
        SDL_Delay(17);
#else
        SDL_Delay(30);
#endif
    }
    for (i = 0; i < 2; i++) if (slider_ok[i]) shp_frame_free(&slider_art[i]);
    smk_close(logo);
    if (!headless || mw2_development_env("MW2_CV_EVENTS")) {
        snprintf(p, sizeof p, "%s/MW2SND.CFG", g_dir); if ((f = fopen(p, "wb"))) { fwrite(snd, 1, sizeof snd, f); fclose(f); }
        snprintf(p, sizeof p, "%s/MW2DIF.CFG", g_dir); if ((f = fopen(p, "wb"))) { fwrite(dif, 1, sizeof dif, f); fclose(f); }
        portcfg_save(g_dir, &pc);
    }
    if (!quit && pc.menu_music != mm0) music_switch(pc.menu_music);   /* on leaving: the chosen device opened, the song restarted on it */
    return quit;
}

/* ---- the global menu (FUN_000258e0: Esc / right button): panel DATABASE image 7 at (198,116) 244x248, six items
 * (0x7eefc) centred at x 320 from y 157 every 33, highlight under the mouse / arrows. Returns the next screen,
 * -1 to stay, -3 to quit */
/* a DATABASE SHP entry's first frame at (x, y) in the screen's palette (the global menu panel is shell image 7 = entry 6,
 * drawn at its top-left: FUN_0003eac0(.., 0xc6, 0x74, 0xf4, 0xf8)) */
static void db_shp(int entry, int x, int y)
{
    uint8_t *e = NULL;
    long n = shelldb_entry(&g_db, entry, &e);
    shp_frame fr;
    if (n > 0 && shp_decode(e, (size_t)n, 0, &fr) == 0) {
        int X, Y;
        for (Y = 0; Y < fr.h; Y++)
            for (X = 0; X < fr.w; X++) {
                int px = x + X, py = y + Y;
                if (!fr.mask[Y * fr.w + X] || px < 0 || py < 0 || px >= W || py >= H) continue;
                memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr.pix[Y * fr.w + X]], 3);
            }
        shp_frame_free(&fr);
    }
    free(e);
}

/* ---- The Keshik (FUN_00021400): the credits, read from the user's MW2SHELL.EXE (the 388-entry pointer table 0x7ca80; found
 * in the file by its first entries, "<ACTIVISION presents", 0, "<MECHWARRIOR 2"). A line's first character picks the font:
 * '<' shell font 0x1b, '>' 0x1c, '~' 0x1b with colour 1 drawn as 0x10, else 0x1a / 0x20 (thin). Lines are 20 px apart and
 * scroll up 1 px a frame from y 460; only 105 < y <= 459 shows; the amwlogo1 clip plays at (120,4); any key or click ends.
 * After 10 Oct 1995 the ">SHELL P..." credit becomes "~SHELL PROGRAMMING by REDLINE GAMES" (the date test). */
static char **g_credits;
static int g_ncredits;
static void credits_load(void)
{
    FILE *f = fopen(gpath("MW2SHELL.EXE"), "rb");
    uint8_t *b = NULL;
    long n = 0, f1 = -1, f2 = -1, i;
    if (g_credits || !f) { if (f) fclose(f); return; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 0 && (b = malloc((size_t)n)) && fread(b, 1, (size_t)n, f) == (size_t)n) {
        for (i = 0; i + 20 < n && (f1 < 0 || f2 < 0); i++) {
            if (f1 < 0 && memcmp(b + i, "<ACTIVISION presents", 21) == 0) f1 = i;
            if (f2 < 0 && memcmp(b + i, "<MECHWARRIOR 2", 15) == 0) f2 = i;
        }
        for (i = 0; f1 >= 0 && f2 >= 0 && i + 388 * 4 <= n; i += 4) {
            uint32_t a0 = b[i] | b[i + 1] << 8 | b[i + 2] << 16 | (uint32_t)b[i + 3] << 24;
            uint32_t a1 = b[i + 4] | b[i + 5] << 8 | b[i + 6] << 16 | (uint32_t)b[i + 7] << 24;
            uint32_t a2 = b[i + 8] | b[i + 9] << 8 | b[i + 10] << 16 | (uint32_t)b[i + 11] << 24;
            long delta, k;
            if (a0 == 0 || a1 != 0 || (long)a2 - (long)a0 != f2 - f1) continue;
            delta = f1 - (long)a0;
            g_credits = calloc(388, sizeof *g_credits);
            if (!g_credits) break;
            for (k = 0; k < 388; k++) {
                const uint8_t *q = b + i + k * 4;
                uint32_t a = q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24;
                long o = (long)a + delta;
                if (a && o >= 0 && o < n) {
                    g_credits[k] = strdup((const char *)b + o);
                    if (strncmp(g_credits[k], ">SHELL P", 8) == 0) { free(g_credits[k]); g_credits[k] = strdup("~SHELL PROGRAMMING by REDLINE GAMES"); }
                }
            }
            g_ncredits = 388;
            break;
        }
    }
    free(b);
    fclose(f);
}
static void the_keshik(SDL_Renderer *rd, SDL_Texture *tx, int headless)
{
    smk *logo = open_smk("AMWLOGO1");
    int top = 0x1cc, done = 0, k, frames = 0, prev_bg = g_bg_entry;
    const uint8_t (*pal)[3];
    uint8_t *bgfb = malloc(sizeof g_fb);
    const Uint64 t0 = SDL_GetTicks();
    Uint64 logo_t = t0;
    credits_load();
    load_bg(4);                                   /* shell image 5: "THE KESHIK" under the logo */
    pal = (const uint8_t (*)[3])g_bg.pal;
    draw_bg();
    if (bgfb) memcpy(bgfb, g_fb, sizeof g_fb);
    if (logo) smk_next(logo);
    while (!done) {
        SDL_Event e;
        if (bgfb) memcpy(g_fb, bgfb, sizeof g_fb); else memset(g_fb, 0, sizeof g_fb);   /* FUN_0003e9c0: the window from the background */
        text_layer_clear();
        for (k = 0; k < g_ncredits; k++) {
            int y = top + 20 * k;
            const char *t = g_credits[k];
            if (y > 0x1cb) break;
            if (y <= 0x68 || !t) continue;
            if (t[0] == '<') draw_text(&g_f26, 320 - text_width(&g_f26, t + 1) / 2, y, t + 1, pal, -1);
            else if (t[0] == '>') draw_text(&g_f28, 320 - text_width(&g_f28, t + 1) / 2, y, t + 1, pal, -1);
            else if (t[0] == '~') draw_text(&g_f26, 320 - text_width(&g_f26, t + 1) / 2, y, t + 1, pal, 0x10);
            else draw_text(&g_fthin, 320 - text_width(&g_fthin, t) / 2, y, t, pal, -1);
        }
        {   /* the bands above and below the window (0x69..0x7c, 0x1cc..0x1df) */
            int y, x;
            for (y = 0x69; y < 0x7d; y++) for (x = 0; x < W; x++) memcpy(g_fb + ((size_t)y * W + (size_t)x) * 3, bgfb ? bgfb + ((size_t)y * W + (size_t)x) * 3 : (const uint8_t *)"\0\0\0", 3);
            for (y = 0x1cc; y < H; y++) for (x = 0; x < W; x++) memcpy(g_fb + ((size_t)y * W + (size_t)x) * 3, bgfb ? bgfb + ((size_t)y * W + (size_t)x) * 3 : (const uint8_t *)"\0\0\0", 3);
            text_layer_cull(0, 0x69, W, 0x7d);
            text_layer_cull(0, 0x1cc, W, H);
        }
        if (logo) blit_smk(logo, 120, 4);
        /* FUN_00021400: one pixel a pass of its loop and nothing else pacing it - no timer read, no retrace wait (the
         * logo's FUN_000391e0 only skips while SmackWait 0x4e8e0 says "not yet"; FUN_000378a0 -> FUN_0003e1f0 blits the
         * dirty rectangle without waiting; the shell's only retrace loop, 0x5b0d5, is reached from the sound code), so
         * the speed is the machine's. Pinned to a period machine: DOSBox cycles=fixed 26800 (the usual DOSBox figure for
         * a 486DX2-66, MW2INFO.TXT's "486-66's and up" for 640x480) scrolls 79 px/s, measured in emulated time from the
         * DOSBox video capture (1.13 px a 70 Hz refresh over 840 refreshes, twice); 50000 cycles 138 px/s; cycles=max
         * 69-211 px/s with the host's load (the old 96 was such an average). The list is never started again (the first
         * line drawn only moves on; once the last has passed the window stays empty until a key or a click); the logo
         * clip steps at its own rate (AMWLOGO1 100 ms; DOSBox the same) */
        frames++;
        if (headless) top--;
        else top = 0x1cc - (int)((SDL_GetTicks() - t0) * 79u / 1000u);
        if (headless) { if (frames >= (mw2_development_env("MW2_KESHIK_FRAMES") ? atoi(mw2_development_env("MW2_KESHIK_FRAMES")) : 300)) done = 1; continue; }
        while (shell_poll(&e))
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) done = 1;
        if (logo && SDL_GetTicks() - logo_t >= (Uint64)smk_frame_ms(logo)) { smk_next(logo); logo_t = SDL_GetTicks(); }
        SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
        SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
        SDL_Delay(10);
    }
    if (logo) smk_close(logo);
    free(bgfb);
    load_bg(prev_bg);
}


/* ---- Cockpit Controls (FUN_00021020; data and the INPUT.MAP writer in src/cockpitcfg.c). Background shell image 4
 * (entry 3) above y 95 (the logo and "COCKPIT CONTROLS"), two red column rules at x 172 and 477, the thin font (31):
 * white, grey (154) and red (255,16,24), rows 11 px apart.
 * Page 1 (table 0x7c6c0): "Current Config:" (0,110), SELECT INPUT DEVICES (0,132), the drivers from (0,154) - red =
 *   selected; a click toggles a driver that is there (0x1f6a0: not the keyboard, at most 4 selected) and marks the
 *   selection changed (0x8d180); ACCEPT (0,297) (0x1f7e0): only if the selection changed, the selected devices'
 *   defaults merged (RESET DEFAULTS, FUN_00020c10) and accepted (FUN_00020e60) - else nothing is written;
 *   CUSTOM CONFIGURATION (0,319) (0x1f810): the selected devices' defaults merged, then the editor; ABORT (0,440).
 * The current configuration is GIDDI\CONFIG00.CPC: loaded on entry (FUN_00021020 -> FUN_00020a40(0); none: "NO CONFIG",
 *   no bindings), the devices it uses selected (FUN_00020540: the keyboard, then each driver a binding names, at most 4);
 *   accepting writes INPUT.MAP and saves it there again under its name (FUN_00020e60 -> FUN_00020b00(0)).
 * Page 2 (table 0x7a9b4): INPUT DEVICES (0,110), drivers from (0,132) (red = the one listed on the right); Current
 *   Config (0,275), the slot's name (90,275: "Default", "Custom 1".. - table 0x7a9a0 by DAT_0007a954) and the
 *   configuration's name (20,286); RESET DEFAULTS (0,308) (FUN_00020c10, slot 0); Load Custom 1-4 (0,330..)
 *   (FUN_00020a40: the slot, then CONFIGnn.CPC if there, its devices selected); Save Custom 1-4 (0,385..) (FUN_00020b00:
 *   "Default Config" / "Custom Config #.." renamed "Custom Config #n", CONFIGnn.CPC written); ACCEPT CONFIG AND EXIT
 *   (0,440) (FUN_00020e60); ABORT (0,462) (0x1eaf0: nothing saved). GAME CONTROLS (176,110) and the level ("Primary Controls" ..
 *   "Quaternary Controls", centred on 370) - a click on it changes the level; from (176,132) each control: label,
 *   direction ("+/-", "L/R", ...: a click reverses), modifier at 261 ("--", "Ctrl", "Alt", "Shft": a click cycles),
 *   the binding at 285. A click on a control then on an input at the right assigns it (two-button controls take two
 *   inputs: the first then the second); right button on a control clears it. Right: the device (480,110),
 *   "Directional" (480,132) and its axes, then "Buttons" and its buttons (the keyboard's list scrolls with the wheel).
 * Layout measured on DOS captures (docs/reference/dos_cockpit_*.png); the colours of selected / current items and the
 * click behaviour inferred from the captures. */
static cc_device g_ccdev[CC_DEVICES];
static int g_ccsel[CC_DEVICES];
static cc_config g_cccur;      /* the configuration being worked on (0x8b438): CONFIG00.CPC on entry */
static int g_ccslot;           /* DAT_0007a954: the slot shown beside "Current Config:" (0 Default, 1-4 Custom n) */
static int g_ccchanged;        /* DAT_0008d180: the device selection changed on the first page */
static int cc_colour(int r, int g, int b)
{
    int i, best = 0, bd = 1 << 30;
    for (i = 0; i < 256; i++) { int d = abs(g_bg.pal[i][0] - r) + abs(g_bg.pal[i][1] - g) + abs(g_bg.pal[i][2] - b); if (d < bd) { bd = d; best = i; } }
    return best;
}
/* the GIDDI folder with the drivers and their default CPC files (the disc's, or a full install's) */
static const char *giddi_dir(void)
{
    static char p[1100];
    char *sl;
    snprintf(p, sizeof p, "%s", gpath("GIDDI/KEYBOARD.DLL"));
    if ((sl = strrchr(p, '/'))) *sl = 0;
    return p;
}
/* a GIDDI file to read: the install folder's, else the disc's (any case) */
static const char *cc_read_path(const char *name) { char n[64]; snprintf(n, sizeof n, "GIDDI/%s", name); return gpath(n); }
/* a file to write in the install folder (where the original writes, its own folder): <install>[/<dir>]/<name>, keeping
 * the spelling of a folder / file already there (lower-case copies on a case-sensitive disk), the folder made if missing */
static const char *inst_write_path(const char *dir, const char *name)
{
    static char out[2][1100];
    static int k;
    char *o = out[k ^= 1], d[1100], hit[1100];
    if (!dir) snprintf(d, sizeof d, "%s", g_dir);
    else if (dp_resolve_in(g_dir, dir, hit, sizeof hit) == 0) snprintf(d, sizeof d, "%s", hit);
    else { snprintf(d, sizeof d, "%s/%s", g_dir, dir); mkdir(d, 0755); }
    if (dp_resolve_in(d, name, hit, sizeof hit) == 0) snprintf(o, sizeof out[0], "%s", hit);
    else snprintf(o, sizeof out[0], "%.1000s/%s", d, name);
    return o;
}
/* FUN_00020730: every binding cleared (device -1, type 0 for the seven analog slots, 1 for the rest), slot 0 */
static void cc_clear(cc_config *c)
{
    int l, sl;
    for (l = 0; l < CC_LEVELS; l++)
        for (sl = 0; sl < CC_SLOTS; sl++) { cc_binding *b = &c->b[l][sl]; memset(b, 0, sizeof *b); b->device = -1; b->type = sl > 6; }
    g_ccslot = 0;
}
/* FUN_00020540: the devices a configuration uses - the keyboard, every driver one of its bindings names - those whose
 * driver is there, at most 4 in the list's order */
static void cc_select_from(const cc_config *c)
{
    int k, l, sl, n = 0;
    for (k = 0; k < CC_DEVICES; k++) g_ccsel[k] = k == 2;
    for (l = 0; l < CC_LEVELS; l++)
        for (sl = 0; sl < CC_SLOTS; sl++) if (c->b[l][sl].device >= 0 && c->b[l][sl].device < CC_DEVICES) g_ccsel[c->b[l][sl].device] = 1;
    for (k = 0; k < CC_DEVICES; k++) { if (!g_ccsel[k] || (!g_ccdev[k].present && k != 2) || n > 3) g_ccsel[k] = 0; else n++; }
}
static void cc_init(void)
{
    cc_config c;
    cc_devices(g_ccdev, giddi_dir());
    memset(&g_cccur, 0, sizeof g_cccur);
    snprintf(g_cccur.name, sizeof g_cccur.name, "NO CONFIG");
    cc_clear(&g_cccur);
    if (cc_load(&c, cc_read_path("CONFIG00.CPC")) == 0) g_cccur = c;   /* FUN_00020a40(0) */
    cc_select_from(&g_cccur);
    g_ccchanged = 0;
}
/* RESET DEFAULTS (FUN_00020c10): the selected devices' defaults, "Default Config", slot 0 */
static void cc_reset_defaults(void) { cc_merge_defaults(&g_cccur, giddi_dir(), g_ccsel); g_ccslot = 0; }
/* INPUT.MAP from the configuration (FUN_000201a0 writes temp.map; FUN_00020e60 then input.map -> input.bak and temp.map
 * -> input.map), in the install folder under the spelling already there */
static int cc_write_inputmap(SDL_Renderer *rd, SDL_Texture *tx, int headless, const cc_config *c)
{
    static char out[65536];
    size_t n = cc_generate(c, g_ccdev, g_ccsel, out, sizeof out);
    char path[1100], bak[1100], tmp[1100];
    FILE *f;
    if (!n) { shell_message(rd, tx, headless, "Error: Sim can not|handle that many controls.#Ok"); return -1; }
    snprintf(path, sizeof path, "%s", inst_write_path(NULL, "INPUT.MAP"));
    snprintf(bak, sizeof bak, "%s", inst_write_path(NULL, "INPUT.BAK"));
    snprintf(tmp, sizeof tmp, "%s", inst_write_path(NULL, "TEMP.MAP"));
    if ((f = fopen(tmp, "wb"))) {
        int bad = fwrite(out, 1, n, f) != n;
        if (fclose(f) != 0 || bad) { remove(tmp); f = NULL; }
    }
    if (!f) { shell_message(rd, tx, headless, "Error: Could not write map file.#Ok"); return -1; }   /* FUN_000201a0 */
    remove(bak);
    rename(path, bak);                               /* input.map -> input.bak, as the original */
    if (rename(tmp, path) != 0) {                    /* (Windows: a read-only INPUT.MAP could not be moved) */
        remove(tmp);
        shell_message(rd, tx, headless, "Error: Could not write map file.#Ok");
        return -1;
    }
    return 0;
}
/* ACCEPT CONFIG AND EXIT / ACCEPT (FUN_00020e60): INPUT.MAP, then the configuration kept as the current one */
static int cc_accept(SDL_Renderer *rd, SDL_Texture *tx, int headless)
{
    if (cc_write_inputmap(rd, tx, headless, &g_cccur) != 0) return -1;
    cc_save(&g_cccur, inst_write_path("GIDDI", "CONFIG00.CPC"));   /* FUN_00020b00(0): slot 0, the name kept */
    if (headless && mw2_development_env("MW2_CC_CLICKS")) printf("cc: accepted \"%s\"\n", g_cccur.name);   /* TEST ONLY */
    shell_message(rd, tx, headless, "Cockpit Control Configured.#Ok");
    return 0;
}
/* TEST ONLY: MW2_CC_CLICKS="x,y;x,y;..." - headless, one left click a frame on the Cockpit Controls pages */
static int cc_test_click(int *mx, int *my)
{
    static int used;
    const char *q = mw2_development_env("MW2_CC_CLICKS");
    int i;
    if (!q) return 0;
    for (i = 0; i < used && q; i++) if ((q = strchr(q, ';'))) q++;
    if (!q || sscanf(q, "%d,%d", mx, my) != 2) return 0;
    used++;
    return 1;
}
static smk *g_cclogo;          /* the amwlogo1 clip at (120,4), as FUN_00021020 plays it on these pages */
static Uint64 g_cclogo_t;
static void cc_frame(int lines)
{
    int x, y;
    draw_bg();
    if (g_cclogo) {
        Uint64 now = SDL_GetTicks();
        if (!g_cclogo_t || now - g_cclogo_t >= (Uint64)smk_frame_ms(g_cclogo)) { smk_next(g_cclogo); g_cclogo_t = now; }
        blit_smk(g_cclogo, 120, 4);
    }
    for (y = 105; y < H; y++) memset(g_fb + (size_t)y * W * 3, 0, (size_t)W * 3);
    text_layer_cull(0, 105, W, H);
    if (lines) {
        int red = cc_colour(255, 16, 24);
        for (y = 120; y <= 470; y++) for (x = 0; x < 2; x++) memcpy(g_fb + ((size_t)y * W + (size_t)(x ? 477 : 172)) * 3, g_bg.pal[red], 3);
    }
}
static void cc_present(SDL_Renderer *rd, SDL_Texture *tx)
{
    SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
    SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
    SDL_Delay(15);
}
static void cc_text(int x, int y, const char *t, int col) { draw_text(&g_fthin, x, y, t, (const uint8_t (*)[3])g_bg.pal, col); }

/* The configuration's name (page 2, under "Current Config:"): a text item at (20,286), 150 px wide (table 0x7a9b4 record
 * 0x7c484: x 0x14, the next line, width 0x96, the click handler FUN_0001e350 on the left or right press, page loop
 * FUN_00021020). A press on it edits the name in place (DAT_0008d13c, 64 bytes) - a copy of the shell's line editor
 * (as 0x2a910 / FUN_0001e080): drawn in the item's font and colour with a '_' cursor after it (0x735c8); a character
 * 0x20..0x7f other than '~' that the font has (0x26870) is added while the name is under 62 characters (0x3e) and its
 * width with the cursor stays under the item's 150 px (each character on its own: a narrow one can still fit after a
 * wide one did not); Backspace takes the last off; Enter or Esc (the edited text kept either way) or a left press ends -
 * the press does nothing else. The loop is modal (the logo clip runs). The name is saved with the configuration (Save
 * Custom n: CONFIGnn.CPC, renamed only from "Default Config" / "Custom Config #.."; ACCEPT CONFIG AND EXIT: CONFIG00.CPC).
 * DOSBox: docs/reference/dos_cockpit_name_typing.png (the cursor, '~' refused, the width limit, Esc keeping the text). */
static int cc_name_char(const char *buf, int c)   /* FUN_0001e350 0x1e5e0: may c be added? */
{
    char t[80];
    size_t n = strlen(buf);
    if (c < 0x20 || c >= 0x80 || c == '~' || n == 0x3e) return 0;
    t[0] = (char)c; t[1] = 0;
    if (c != ' ' && text_width(&g_fthin, t) <= 0) return 0;   /* the font has no such glyph */
    snprintf(t, sizeof t, "%s%c_", buf, c);
    return text_width(&g_fthin, t) < 150;
}
static void cc_editor(SDL_Renderer *rd, SDL_Texture *tx, int headless, cc_config *cfg)
{
    static const char *LEVEL[4] = {"Primary Controls", "Secondary Controls", "Tertiary Controls", "Quaternary Controls"};
    static const char *DIRL[7][2] = {{"-/+", "+/-"}, {"L/R", "R/L"}, {"L/R", "R/L"}, {"D/U", "U/D"}, {"L/R", "R/L"}, {"D/U", "U/D"}, {"I/O", "O/I"}};
    static const char *MODL[5] = {"--", "Ctrl", "Alt", "--", "Shft"};
    int done = 0, level = 0, shown = 2, sel = -1, half = 0, scroll = 0, k, f = 0;
    int white = -1, grey = cc_colour(154, 154, 154), red = cc_colour(255, 16, 24);
    char msg[64] = "", nbuf[64] = "";
    int naming = 0, text_on = 0;   /* the name being typed (FUN_0001e350) */
    const char *script = headless ? mw2_development_env("MW2_CC_EVENTS") : NULL;   /* TEST ONLY: events as MW2_SHELL_MENU_EVENTS, one a pass */
    while (!done) {
        SDL_Event e;
        const cc_device *d = &g_ccdev[shown];
        int mx = -1, my = -1, button = 0, wheel = 0;
        cc_frame(1);
        cc_text(0, 110, "INPUT DEVICES", grey);
        for (k = 0; k < CC_DEVICES; k++) cc_text(0, 132 + 11 * k, g_ccdev[k].title, k == shown ? red : g_ccsel[k] ? white : grey);   /* DOS: the selected white, others grey */
        cc_text(0, 275, "Current Config:", grey);
        { static const char *const SLOT[5] = {"Default", "Custom 1", "Custom 2", "Custom 3", "Custom 4"};   /* 0x7a9a0 */
          cc_text(90, 275, SLOT[g_ccslot >= 0 && g_ccslot <= 4 ? g_ccslot : 0], grey); }
        if (naming) { char t[80]; snprintf(t, sizeof t, "%s_", nbuf); cc_text(20, 286, t, white); }
        else cc_text(20, 286, cfg->name, white);
        cc_text(0, 308, "RESET DEFAULTS", white);
        for (k = 0; k < 4; k++) { char t[24]; snprintf(t, sizeof t, "Load Custom %d", k + 1); cc_text(0, 330 + 11 * k, t, white);
                                  snprintf(t, sizeof t, "Save Custom %d", k + 1); cc_text(0, 385 + 11 * k, t, white); }
        cc_text(0, 440, "ACCEPT CONFIG AND EXIT", white);
        cc_text(0, 462, "ABORT", white);
        cc_text(175, 110, "GAME CONTROLS", grey);
        cc_text(367 - text_width(&g_fthin, LEVEL[level]) / 2, 110, LEVEL[level], white);
        for (k = 0; k < CC_CONTROLS; k++) {
            const cc_binding *b = &cfg->b[level][k];
            char t[96];
            int y = 132 + 11 * k, x = 175 + text_width(&g_fthin, CC_LABEL[k]);
            cc_text(175, y, CC_LABEL[k], k == sel ? red : grey);
            if (k <= 6) cc_text(x + 1, y, DIRL[k][(b->flags & 0x80000000u) ? 1 : 0], k == sel ? red : white);   /* 1 px after the label */
            { const char *mt = b->device >= 0 ? MODL[b->flags & 7] : "--"; cc_text(270 - text_width(&g_fthin, mt) / 2, y, mt, white); }   /* centred on 270 */
            cc_describe(b, g_ccdev, t, sizeof t);
            if (k == sel && half) cc_text(285, y, "?", white);
            else {   /* a pair: "dev a" then "/b" one pixel further (DOS capture) */
                char *sl = b->type == 2 ? strchr(t, '/') : NULL;
                if (sl) { *sl = 0; cc_text(285, y, t, white); cc_text(285 + text_width(&g_fthin, t) + 1, y, "/", white); cc_text(285 + text_width(&g_fthin, t) + 1 + text_width(&g_fthin, "/"), y, sl + 1, white); }
                else cc_text(285, y, t, white);
            }
        }
        cc_text(480, 110, d->title, grey);
        {
            int y = 132, i;
            cc_text(480, y, "Directional", grey); y += 22;
            for (i = 0; i < d->naxis; i++, y += 11) cc_text(480, y, d->axis[i].label, grey);
            y = 242;
            cc_text(480, y, "Buttons", grey); y += 22;
            for (i = scroll; i < d->nbutton && y < 470; i++, y += 11) cc_text(480, y, d->button[i].label, grey);
        }
        if (msg[0]) cc_text(176, 470, msg, red);
        f++;
        if (!headless && naming != text_on) { text_on = naming; if (text_on) SDL_StartTextInput(g_win); else SDL_StopTextInput(g_win); }   /* port */
        if (script) {   /* TEST ONLY: the events done - the frame as it stands to MW2_CC_SHOT */
            const char *q = script;
            while (*q == ';' || *q == ' ') q++;
            if (!*q && f >= 2) {
                FILE *o = mw2_development_env("MW2_CC_SHOT") ? fopen(mw2_development_env("MW2_CC_SHOT"), "wb") : NULL;
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                done = 1;
            }
        }
        if (headless && !script) { if (!cc_test_click(&mx, &my)) { if (f >= 2) done = 1; continue; } button = SDL_BUTTON_LEFT; }
        else while (MW2_DEVELOPMENT_LOGS && script ? gm_script_event(&script, &e) : shell_poll(&e)) {
            if (e.type == SDL_EVENT_QUIT) { done = 1; break; }
            if (naming) {   /* the line editor: nothing else reacts */
                int end = 0;
                if (e.type == SDL_EVENT_TEXT_INPUT) {
                    const char *q;
                    for (q = e.text.text; *q; q++)
                        if (cc_name_char(nbuf, (unsigned char)*q)) { size_t n = strlen(nbuf); nbuf[n] = *q; nbuf[n + 1] = 0; }
                } else if (e.type == SDL_EVENT_KEY_DOWN) {
                    SDL_Keycode kc = e.key.key;
                    if (kc == SDLK_BACKSPACE && nbuf[0]) nbuf[strlen(nbuf) - 1] = 0;
                    else if (kc == SDLK_RETURN || kc == SDLK_KP_ENTER || kc == SDLK_ESCAPE) end = 1;
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) end = 1;
                if (end) {
                    snprintf(cfg->name, sizeof cfg->name, "%s", nbuf);
                    naming = 0;
                    if (script && mw2_development_env("MW2_CC_EVENTS")) printf("cc: name '%s'\n", cfg->name);   /* TEST ONLY */
                }
                if (script) break;
                continue;
            }
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) done = 1;
            if (e.type == SDL_EVENT_MOUSE_WHEEL) wheel = e.wheel.y;
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { mx = e.button.x; my = e.button.y; button = e.button.button; }
            if (script) break;
        }
        if (wheel && mx < 0) { scroll -= wheel * 3; if (scroll < 0) scroll = 0; if (scroll > d->nbutton - 10) scroll = d->nbutton > 10 ? d->nbutton - 10 : 0; }
        if (mx >= 0) {
            int row = (my - 132) / 11;
            msg[0] = 0;
            if (mx >= 20 && mx < 20 + 150 && my >= 286 && my < 297 && (button == SDL_BUTTON_LEFT || button == SDL_BUTTON_RIGHT)) {
                naming = 1;   /* FUN_0001e350: the name edited in place */
                snprintf(nbuf, sizeof nbuf, "%s", cfg->name);
            } else if (mx < 172) {
                if (my >= 132 && my < 132 + 11 * CC_DEVICES) { shown = row; scroll = 0; }
                else if (my >= 308 && my < 319) { cc_merge_defaults(cfg, giddi_dir(), g_ccsel); g_ccslot = 0; }   /* FUN_00020c10 */
                else if (my >= 330 && my < 374) {   /* FUN_00020a40: the slot first, then its file if there (else nothing) */
                    char nm[16];
                    cc_config c;
                    g_ccslot = (my - 330) / 11 + 1;
                    snprintf(nm, sizeof nm, "CONFIG%02d.CPC", g_ccslot);
                    if (cc_load(&c, cc_read_path(nm)) == 0) { *cfg = c; cc_select_from(cfg); }
                } else if (my >= 385 && my < 429) {   /* FUN_00020b00 */
                    char nm[16], m[64];
                    int n = (my - 385) / 11 + 1;
                    g_ccslot = n;
                    if (strcmp(cfg->name, "Default Config") == 0 || strncmp(cfg->name, "Custom Config #", 15) == 0)
                        snprintf(cfg->name, sizeof cfg->name, "Custom Config #%d", n);
                    snprintf(nm, sizeof nm, "CONFIG%02d.CPC", n);
                    if (cc_save(cfg, inst_write_path("GIDDI", nm)) == 0) { snprintf(m, sizeof m, "Configuration %d Saved.#Ok", n); shell_message(rd, tx, headless, m); }
                } else if (my >= 440 && my < 451) { if (cc_accept(rd, tx, headless) == 0) done = 1; }
                else if (my >= 462 && my < 473) done = 1;
            } else if (mx < 477) {
                if (my >= 110 && my < 121) level = (level + 1) % CC_LEVELS;
                else if (row >= 0 && row < CC_CONTROLS && my >= 132) {
                    cc_binding *b = &cfg->b[level][row];
                    int lw = 175 + text_width(&g_fthin, CC_LABEL[row]);
                    if (button == SDL_BUTTON_RIGHT) { b->device = -1; b->flags = 0; sel = -1; }
                    else if (mx >= 250 && mx < 285) { int m = (int)(b->flags & 7); m = m == 0 ? 1 : m == 1 ? 2 : m == 2 ? 4 : 0; b->flags = (b->flags & ~7u) | (uint32_t)m; }
                    else if (row <= 6 && mx >= lw && mx < lw + 24) b->flags ^= 0x80000000u;
                    else { sel = row; half = 0; }
                }
            } else if (sel >= 0) {   /* an input of the shown device */
                cc_binding *b = &cfg->b[level][sel];
                int y = 154, i, hit = -1, axis = 0;
                for (i = 0; i < d->naxis; i++, y += 11) if (my >= y && my < y + 11) { hit = i; axis = 1; }
                y = 264;
                for (i = scroll; i < d->nbutton && y < 470; i++, y += 11) if (my >= y && my < y + 11) { hit = i; axis = 0; }
                if (hit >= 0) {
                    if (axis && sel <= 6) { b->type = 0; b->device = shown; b->a = hit; b->b = 0; sel = -1; }
                    else if (!axis && sel <= 6) {
                        if (!half) { b->type = 2; b->device = shown; b->a = hit; b->b = hit; half = 1; }
                        else { b->b = hit; half = 0; sel = -1; }
                    } else if (!axis) { b->type = 1; b->device = shown; b->a = hit; b->b = shown == 2 ? -1 : 0; sel = -1; }
                    else snprintf(msg, sizeof msg, "That control takes a button.");
                }
            }
        }
        cc_present(rd, tx);
    }
    if (text_on) SDL_StopTextInput(g_win);
}

static void cockpit_controls(SDL_Renderer *rd, SDL_Texture *tx, int headless)
{
    int done = 0, k, f = 0, prev_bg = g_bg_entry;
    int white = -1, grey, red;
    load_bg(3);
    g_cclogo = open_smk("AMWLOGO1");
    g_cclogo_t = 0;
    grey = cc_colour(154, 154, 154); red = cc_colour(255, 16, 24);
    cc_init();
    if (mw2_development_env("MW2_CC_EDITOR")) { cc_reset_defaults(); cc_editor(rd, tx, headless, &g_cccur); if (g_cclogo) smk_close(g_cclogo); g_cclogo = NULL; load_bg(prev_bg); return; }   /* tests */
    if (headless && mw2_development_env("MW2_CC_CLICKS")) {   /* TEST ONLY */
        printf("cc: current \"%s\" devices", g_cccur.name);
        for (k = 0; k < CC_DEVICES; k++) if (g_ccsel[k]) printf(" %s", CC_DEVNAME[k]);
        printf("\n");
    }
    while (!done) {
        SDL_Event e;
        int mx = -1, my = -1;
        char t[96];
        cc_frame(1);
        snprintf(t, sizeof t, "Current Config: %s", g_cccur.name);
        cc_text(0, 110, t, grey);
        cc_text(0, 132, "SELECT INPUT DEVICES", grey);
        for (k = 0; k < CC_DEVICES; k++) cc_text(0, 154 + 11 * k, g_ccdev[k].title, g_ccsel[k] ? red : white);
        cc_text(0, 297, "ACCEPT", white);
        cc_text(0, 319, "CUSTOM CONFIGURATION", white);
        cc_text(0, 440, "ABORT", white);
        f++;
        if (headless) { if (!cc_test_click(&mx, &my)) { if (f >= 2) done = 1; continue; } }
        else while (shell_poll(&e)) {
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE)) done = 1;
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { mx = e.button.x; my = e.button.y; }
        }
        if (mx >= 0 && mx < 172) {
            if (my >= 154 && my < 154 + 11 * CC_DEVICES) {   /* 0x1f6a0: a driver that is there, not the keyboard; at most 4 */
                int q, n = 0;
                k = (my - 154) / 11;
                for (q = 0; q < CC_DEVICES; q++) n += g_ccsel[q] != 0;
                if (k != 2 && g_ccdev[k].present) {
                    if (g_ccsel[k]) { g_ccsel[k] = 0; g_ccchanged = 1; }
                    else if (n < 4) { g_ccsel[k] = 1; g_ccchanged = 1; }
                }
            } else if (my >= 297 && my < 308) {   /* 0x1f7e0: written only for a changed selection */
                if (g_ccchanged) { cc_reset_defaults(); cc_accept(rd, tx, headless); }
                done = 1;
            } else if (my >= 319 && my < 330) {   /* 0x1f810: the editor starts from the selected devices' defaults */
                cc_reset_defaults();
                cc_editor(rd, tx, headless, &g_cccur);
                done = 1;
            } else if (my >= 440 && my < 451) done = 1;
        }
        cc_present(rd, tx);
    }
    if (g_cclogo) smk_close(g_cclogo);
    g_cclogo = NULL;
    load_bg(prev_bg);
}

/* the global menu's item boxes (FUN_000258e0: records 0x90490.., x 320 - 0x7a .. 320 + 0x79, y 157 + 33 k -/+ 0x10,
 * both ends inclusive); -1 off them */
static int gm_hit(int x, int y)
{
    int i;
    for (i = 0; i < 6; i++) if (x >= 198 && x <= 441 && y >= 141 + 33 * i && y <= 173 + 33 * i) return i;
    return -1;
}
/* tests (headless): MW2_SHELL_MENU_EVENTS "m X,Y;l X,Y;r;k up|down|left|right|kp8|kp2|kp4|kp6|enter|esc|x|backspace|kpenter;
 * tTEXT" - one event a pass: pointer moves, left / right presses, keys, typed text */
static int gm_script_event(const char **sp, SDL_Event *e)
{
    const char *s = *sp;
    char name[16] = "";
    int x = 0, y = 0;
    while (*s == ';' || *s == ' ') s++;
    if (!*s) return 0;
    memset(e, 0, sizeof *e);
    if (s[0] == 'm' && sscanf(s + 1, "%d,%d", &x, &y) == 2) { e->type = SDL_EVENT_MOUSE_MOTION; e->motion.x = x; e->motion.y = y; }
    else if (s[0] == 'l' && sscanf(s + 1, "%d,%d", &x, &y) == 2) { e->type = SDL_EVENT_MOUSE_BUTTON_DOWN; e->button.button = SDL_BUTTON_LEFT; e->button.x = x; e->button.y = y; }
    else if (s[0] == 'u') { e->type = SDL_EVENT_MOUSE_BUTTON_UP; e->button.button = SDL_BUTTON_LEFT; }
    else if (s[0] == 'r') { e->type = SDL_EVENT_MOUSE_BUTTON_DOWN; e->button.button = SDL_BUTTON_RIGHT; }
    else if (s[0] == 't') {   /* typed text (SDL_EVENT_TEXT_INPUT), up to the ';' */
        static char text[32];   /* SDL3's text event points at its text (SDL2's held 32 bytes) */
        size_t n = 0;
        e->type = SDL_EVENT_TEXT_INPUT;
        while (s[1 + n] && s[1 + n] != ';' && n < sizeof text - 1) { text[n] = s[1 + n]; n++; }
        text[n] = 0;
        e->text.text = text;
    }
    else if (s[0] == 'k' && sscanf(s + 1, "%15s", name) == 1) {
        static const struct { const char *n; SDL_Keycode k; } K[] = {{"up", SDLK_UP}, {"down", SDLK_DOWN}, {"left", SDLK_LEFT}, {"right", SDLK_RIGHT},
            {"kp8", SDLK_KP_8}, {"kp2", SDLK_KP_2}, {"kp4", SDLK_KP_4}, {"kp6", SDLK_KP_6}, {"enter", SDLK_RETURN}, {"esc", SDLK_ESCAPE}, {"x", SDLK_X},
            {"backspace", SDLK_BACKSPACE}, {"kpenter", SDLK_KP_ENTER}};
        size_t k;
        char *c = strchr(name, ';');
        if (c) *c = 0;
        e->type = SDL_EVENT_KEY_DOWN;
        for (k = 0; k < sizeof K / sizeof K[0]; k++) if (strcmp(name, K[k].n) == 0) e->key.key = K[k].k;
    }
    while (*s && *s != ';') s++;
    *sp = s;
    return 1;
}
/* every screen's loop calls the global menu each pass (FUN_000258e0 from 0x1c080 briefing, 0x1dbe0 clan hall, 0x23890
 * debriefing, 0x27160 Archive, 0x29680 Instant Action, 0x2a410 title, 0x339e0 Mech Lab, 0x37a50 Ready Room, 0x38310
 * roster, 0x3b420 Star Configuration, 0x3d980 Cadet Training); it opens on Esc (0x2a6f0: key 0x1b -> 3) or a right-button
 * press (0x377b0) */
static int menu_opens(const SDL_Event *e)
{
    return (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE) ||
           (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_RIGHT);
}
/* the pointer in the 640x480 frame (the screens' own copies go stale while a sub-screen polls the events) */
static void pointer_now(SDL_Renderer *rd, int *x, int *y)
{
    float wx, wy, lx, ly;
    if (!rd || !g_win || !(SDL_GetWindowFlags(g_win) & SDL_WINDOW_MOUSE_FOCUS)) return;
    SDL_GetMouseState(&wx, &wy);
    SDL_RenderCoordinatesFromWindow(rd, wx, wy, &lx, &ly);
    *x = (int)lx; *y = (int)ly;
}

/* the global menu (FUN_000258e0): the screen is kept (0x3e310) and the panel, shell image 7 (DATABASE entry 6), drawn at
 * (198,116) 244x248 (0x3eac0); six items (0x7eefc) centred on x 320 at y 157 + 33 k less half the font height, grey in
 * shell font 0x1f, the selected one white in 0x1e. On opening - and again after each sub-screen - item 0 is selected
 * unless the pointer is on an item (the hover test runs on the first pass: its last position starts at -1); later the
 * pointer selects only while it is on an item. Keys (0x2a6f0 codes): 0x8048 / 0x804b (keypad 8 / 4) previous, 0x804d /
 * 0x8050 (keypad 6 / 2) next, wrapping; Enter (0x0d) picks; Esc closes. Left press: on an item picks it, anywhere
 * else closes; right press closes. 0 NEW ALLEGIANCE -> 8; 1 COMBAT VARIABLES, 2 COCKPIT CONTROLS, 3 HALL OF HONOR,
 * 4 THE KESHIK: the sub-screen, then the menu again (0x3e340 restores the screen, LAB_0002593d); 5 FLEE TO DOS: the
 * dialog "Embrace cowardice?#Yes|No" (No by default): Yes -> -3, No -> the menu again. Returns the next screen, -1 to
 * stay, -3 to quit. Port: the grey arrows move too (in DOS they read as 0xe0 and do nothing). */
static int global_menu(SDL_Renderer *rd, SDL_Texture *tx, int headless, int px, int py)
{
    static const char *ITEM[6] = {"NEW ALLEGIANCE", "COMBAT VARIABLES", "COCKPIT CONTROLS", "HALL OF HONOR", "THE KESHIK", "FLEE TO " PORTCFG_OS_UPPER};   /* the DOS shell's FLEE TO DOS: the system it runs on */
    static uint8_t saved[W * H * 3];
    static text_item tsaved[256];
    const char *script = headless ? mw2_development_env("MW2_SHELL_MENU_EVENTS") : NULL;
    static tt_item ttsaved[32];
    int sel = 0, done = 0, closed = 0, result = -1, i, n0 = g_ntext, nt0 = g_ntt, bg0 = g_bg_entry, reopen = 1;
    memcpy(saved, g_fb, sizeof saved);
    memcpy(tsaved, g_text, sizeof tsaved[0] * (size_t)n0);   /* and the screen's queued text (both kinds): a sub-screen */
    memcpy(ttsaved, g_tt, sizeof ttsaved[0] * (size_t)nt0);  /* replaces them */
    while (!done) {
        SDL_Event e;
        int choose = -1;
        if (reopen) {   /* LAB_0002593d */
            int h;
            if (g_bg_entry != bg0 && bg0 >= 0) load_bg(bg0);   /* a sub-screen loaded its own background (and palette) */
            pointer_now(rd, &px, &py);
            h = gm_hit(px, py);
            sel = h >= 0 ? h : 0;
            reopen = 0;
            if (script) printf("menu: open sel=%d\n", sel);
        }
        memcpy(g_fb, saved, sizeof saved);
        memcpy(g_text, tsaved, sizeof tsaved[0] * (size_t)n0);
        memcpy(g_tt, ttsaved, sizeof ttsaved[0] * (size_t)nt0);
        g_ntext = n0; g_ntt = nt0;   /* the screen's own text, then the panel over it */
        db_shp(6, 198, 116);   /* the panel: shell image 7 */
        text_layer_cull(198, 116, 442, 364);
        for (i = 0; i < 6; i++) {
            const font *fo = i == sel ? &g_fbig : &g_fhead;
            draw_text(fo, 320 - text_width(fo, ITEM[i]) / 2, 157 + 33 * i - font_height(fo) / 2, ITEM[i], (const uint8_t (*)[3])g_bg.pal, -1);
        }
        if (headless && !script) {   /* tests: MW2_SHELL_MENU=item selected (and MW2_MENU_KESHIK=1 runs The Keshik) -> MW2_SHELL_SHOT */
            if (mw2_development_env("MW2_SHELL_MENU") && mw2_development_env("MW2_SHELL_SHOT")) {
                FILE *o;
                if (mw2_development_env("MW2_MENU_KESHIK")) the_keshik(rd, tx, headless);
                if (mw2_development_env("MW2_MENU_COCKPIT")) cockpit_controls(rd, tx, headless);
                if (mw2_development_env("MW2_MENU_FLEE")) shell_dialog(rd, tx, headless, "Embrace cowardice?#Yes|No", 1);
                if (mw2_development_env("MW2_MENU_CV")) combat_variables(rd, tx, headless);
                else if (sel != atoi(mw2_development_env("MW2_SHELL_MENU"))) { sel = atoi(mw2_development_env("MW2_SHELL_MENU")); continue; }
                if ((o = fopen(mw2_development_env("MW2_SHELL_SHOT"), "wb"))) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                exit(0);
            }
            break;
        }
        while (!done && choose < 0 && (MW2_DEVELOPMENT_LOGS && script ? gm_script_event(&script, &e) : shell_poll(&e))) {
            if (e.type == SDL_EVENT_QUIT) { result = -3; done = 1; }
            if (e.type == SDL_EVENT_MOUSE_MOTION) { int h; px = e.motion.x; py = e.motion.y; if ((h = gm_hit(px, py)) >= 0) sel = h; }
            if (e.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode k = e.key.key;
                if (k == SDLK_ESCAPE) done = closed = 1;
                else if (k == SDLK_UP || k == SDLK_LEFT || k == SDLK_KP_8 || k == SDLK_KP_4) sel = (sel + 5) % 6;
                else if (k == SDLK_DOWN || k == SDLK_RIGHT || k == SDLK_KP_2 || k == SDLK_KP_6) sel = (sel + 1) % 6;
                else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) choose = sel;
            }
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT) done = closed = 1;
            else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                int h = gm_hit(e.button.x, e.button.y);
                px = e.button.x; py = e.button.y;
                if (h >= 0) { sel = h; choose = h; } else done = closed = 1;
            }
            if (script) break;   /* one scripted event a pass */
        }
        if (script && !*script && choose < 0) done = 1;   /* the script ran out: as it stands */
        if (script && choose >= 0) printf("menu: choose %d\n", choose);
        if (choose == 0) { result = 8; done = 1; }
        else if (choose >= 1 && choose <= 4) {
            if (choose == 1) {
                if (combat_variables(rd, tx, headless)) { result = -3; done = 1; }
            } else if (choose == 2) cockpit_controls(rd, tx, headless);
            else if (choose == 3) hall_of_honor(rd, tx, headless);
            else the_keshik(rd, tx, headless);
            reopen = 1;
        } else if (choose == 5) {
            if (shell_dialog(rd, tx, headless, "Embrace cowardice?#Yes|No", 1) == 0) { result = -3; done = 1; }
            else reopen = 1;
        }
        if (!done && !headless) {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    if (script) {   /* tests: the frame as the script left it (menu included), then the state */
        const char *shot = mw2_development_env("MW2_SHELL_SHOT");
        FILE *o;
        printf("menu: sel=%d result=%d%s\n", sel, result, closed ? " closed" : "");
        if (shot && (o = fopen(shot, "wb"))) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
        fflush(stdout);
        exit(0);
    }
    /* the screen underneath gets its own background back (Combat Variables / Cockpit Controls loaded theirs, and the
     * screen redrawing its changed parts over the wrong one left patches of it) */
    if (g_bg_entry != bg0 && bg0 >= 0) load_bg(bg0);
    memcpy(g_fb, saved, sizeof saved);
    memcpy(g_text, tsaved, sizeof tsaved[0] * (size_t)n0);
    memcpy(g_tt, ttsaved, sizeof ttsaved[0] * (size_t)nt0);
    g_ntext = n0; g_ntt = nt0;
    return result;
}


/* ---- Cadet Training (screen 14, FUN_0003d980): hotspots 0x7f23c + clan x 16 (7; background slot 13 / 20):
 * 0 CLAN HALL (5,149)-(57,440) -> 1; 1-6 (450, 13 + 25 k)-(629, ...) "<~" labels NAV COMPUTER, MECH HANDLING,
 * WEAPONS USAGE, HUNTING, INSPECTION, TRIAL -> the training scenarios tnw1-6 / tnj1-6; clips awotrnwn (453,0)
 * (the menu panel) then the instructor awotrnwa / awotrnwb alternating at (72,224) (Falcon ajftrn*) */
static const char *TRN_LABEL[6] = {"NAV COMPUTER", "MECH HANDLING", "WEAPONS USAGE", "HUNTING", "INSPECTION", "TRIAL"};
static int launch_scenario(int clan, const char *scen, const char *pilot)
{
    g_load_clan = clan;
    snprintf(g_load_scene, sizeof g_load_scene, "%s", scen);
    const char *save = getenv("MW2_SAVE_DIR");
    char line[4200], up[16];
    int k, rc;
    if (!save) save = g_dir;
    /* no star files: the original's launch (FUN_000375a0) skips FUN_0003abb0 -> FUN_0001d540 (USERSTAR / EN01..05STAR)
     * for screen 14, and the training scenarios carry the cadet's own mech in their tree (TNx#USS1, the GPS with
     * +0x0e == 0) - the sim takes the player from there, so whatever USERSTAR.BWD is on disk stays untouched */
    snprintf(up, sizeof up, "%s", scen);
    for (k = 0; up[k]; k++) if (up[k] >= 'a' && up[k] <= 'z') up[k] = (char)(up[k] - 32);
    if (MW2_DEVELOPMENT_LOGS) printf("launch: training %s\n", up);
    unsetenv("MW2_OF"); unsetenv("MW2_OE");
    setenv("MW2_PILOT", pilot, 1);
    { char cl[8]; snprintf(cl, sizeof cl, "%d", clan); setenv("MW2_CLAN", cl, 1); }   /* (the world's insignia decals) */
    sim_command(line, sizeof line, up, save);
    sfx_lock(g_sfx); gus_song_close(g_song); g_song = NULL; mt32_song_close(g_msong); g_msong = NULL; SC55_STOP(); g_sc55_on = 0; g_song_entry = -1; sfx_unlock(g_sfx);   /* the menu music stops for the mission (the MT-32 one too) */
    if (mw2_development_env("MW2_SHELL_MUSICLOG")) fprintf(stderr, "music: stop (mission)\n");   /* TEST ONLY */
    sfx_stop_loops(g_sfx);
    shell_hide_for_sim();
    loading_screen(g_load_clan);
    rc = run_simulation(line, up);
    read_results(save);
    sim_returned(rc);
    shell_show_after_sim();
    return 0;
}
/* an overlay clip's own sound (e.g. the training hall's panel switching on, AWOTRNWN: 3 s at 22 kHz): decoded once
 * and played as the clip starts; the buffer lives until the next call */
static void clip_sound(const smk *s, int headless)
{
    int16_t *a = NULL;
    size_t ns = 0, i;
    int rate = 0, ch = 1;
    if (!s || headless || !g_sfx) return;
    clip_sound_stop();
    if (smk_audio(s, &a, &ns, &rate, &ch) == 0 && ns > 0 && (g_clip_pcm = malloc(ns / (size_t)ch + 1))) {
        for (i = 0; i < ns / (size_t)ch; i++) {
            int v = ch == 2 ? ((int)a[2 * i] + (int)a[2 * i + 1]) / 2 : a[i];
            g_clip_pcm[i] = (unsigned char)((v >> 8) + 128);
        }
        sfx_play_pcm(g_sfx, g_clip_pcm, (int)(ns / (size_t)ch), rate, 1.0f, 0);
    }
    free(a);
}
/* a looping room clip's own sound, looped with it (LoadVideoFile 0x1001703b gives every clip with a sound track its sound,
 * replayed as the clip loops): the Jade Falcon hall's ball, AJFBALL (3.1 s at 22 kHz) - that hall's ambience; the Wolf
 * hall's clips have none (its ambience is DATABASE 0x4f). Stopped with the room's ambience (sfx_stop_loops) */
static int clip_sound_loop(const smk *s, int headless)
{
    int16_t *a = NULL;
    size_t ns = 0, i;
    int rate = 0, ch = 1;
    int played = 0;
    if (!s || headless || !g_sfx) return 0;
    if (smk_audio(s, &a, &ns, &rate, &ch) == 0 && ns > 0) {
        if (g_clip_loop) { sfx_stop_pcm(g_sfx, g_clip_loop); free(g_clip_loop); g_clip_loop = NULL; }
        if ((g_clip_loop = malloc(ns / (size_t)ch + 1))) {
            for (i = 0; i < ns / (size_t)ch; i++) {
                int v = ch == 2 ? ((int)a[2 * i] + (int)a[2 * i + 1]) / 2 : a[i];
                g_clip_loop[i] = (unsigned char)((v >> 8) + 128);
            }
            sfx_play_pcm(g_sfx, g_clip_loop, (int)(ns / (size_t)ch), rate, 1.0f, 1);
            played = 1;
        }
    }
    free(a);
    return played;
}

static int shell_door(SDL_Renderer *rd, SDL_Texture *tx, smk *door, int x, int y, int redraw_bg)
{
    int result = 0;
    if (!door) return result;
    clip_sound(door, 0);
    const Uint64 start = SDL_GetTicks();
    for (int frame = 0; frame < smk_frames(door) && smk_next(door) >= 0; frame++) {
        if (redraw_bg) draw_bg();
        blit_smk(door, x, y);
        SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
        SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
        const Uint64 end = start + (Uint64)ceil((frame + 1) * smk_frame_ms(door));
        while (SDL_GetTicks() < end) {
            SDL_Event e;
            while (shell_poll(&e)) if (e.type == SDL_EVENT_QUIT) { result = -3; break; }
            if (result < 0) break;
            SDL_Delay(5);
        }
        if (result < 0) break;
    }
    clip_sound_stop();
    return result;
}

static int run_cadet_training(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    int next = -1, f = 0, i, reg, alt = 0, menu_done = 0;
    smk *panel, *inst;
    reg_load();
    reg = reg_selected(clan);
    load_bg(clan == 1 ? 19 : 12);
    panel = open_smk(clan == 1 ? "AJFTRNWN" : "AWOTRNWN");
    if (!headless) play_ambient_vol(0x4b, 0x32);   /* 0x3da54: loop starts on entry, before the panel finishes */
    clip_sound(panel, headless);   /* the panel switching on */
    inst = open_smk(clan == 1 ? "AJFTRNWA" : "AWOTRNWA");
    while (next == -1) {
        SDL_Event e;
        const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
        int hover = -1;
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_0003d980 / FUN_00037a50 -> 0x258e0 */
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y;
                    if (x >= 5 && x <= 57 && y >= 149 && y <= 440) next = 1;
                    for (i = 0; i < 6; i++)
                        if (menu_done && x >= 450 && x <= 629 && y >= 13 + 25 * i && y <= 37 + 25 * i) {
                            smk *door = open_smk(clan == 1 ? "AJFTRNDR" : "AWOTRNDR");
                            int result = shell_door(rd, tx, door, clan == 1 ? 540 : 560, 168, 0);
                            smk_close(door);
                            if (result < 0) { next = result; break; }
                            char scen[16];
                            snprintf(scen, sizeof scen, "%s%dSCN1", clan == 1 ? "tnj" : "tnw", i + 1);
                            launch_scenario(clan, scen, reg >= 0 ? g_reg[reg].name : "Cadet");
                            music_after_mission(14, clan);   /* user report: the training menu's song resumes */
                            load_bg(clan == 1 ? 19 : 12);
                            play_ambient_vol(0x4b, 0x32);   /* and the room's ambience */
                        }
                    if (next < -1) break;
                }
            }
        }
        draw_bg();
        if (panel) {   /* the menu panel slides in once; its last frame stays */
            if (!menu_done) {
                int fi = smk_next(panel);
                if (fi < 0 || fi >= smk_frames(panel) - 1) menu_done = 1;
            }
            blit_smk(panel, clan == 1 ? 416 : 453, 0);
        } else menu_done = 1;
        if (inst) {   /* the instructor: a and b alternate */
            int fi = smk_next(inst);
            if (fi >= smk_frames(inst) - 1) { smk_close(inst); alt = 1 - alt; inst = open_smk(clan == 1 ? (alt ? "AJFTRNWB" : "AJFTRNWA") : (alt ? "AWOTRNWB" : "AWOTRNWA")); if (inst) smk_next(inst); }
            if (inst) blit_smk(inst, 72, 224);
        }
        if (*mx >= 5 && *mx <= 57 && *my >= 149 && *my <= 440) hover = 0;
        if (menu_done)
            for (i = 0; i < 6; i++) draw_text(&g_flabel, 540 - text_width(&g_flabel, TRN_LABEL[i]) / 2, 18 + 25 * i, TRN_LABEL[i], pal, -1);
        if (hover == 0) draw_text(&g_flabel, 18, 203, "CLAN HALL", pal, -1);   /* 0x7d7cc: "CLAN HALL" (no '~') drawn from (18, 203) - DOSBox */
        f++;
        if (headless && mw2_development_env("MW2_SHELL_TRAIN") && f == 1) {   /* TEST ONLY: launch training item 1-6 as its button does */
            int it = atoi(mw2_development_env("MW2_SHELL_TRAIN"));
            if (it >= 1 && it <= 6) {
                char scen[16];
                snprintf(scen, sizeof scen, "%s%dSCN1", clan == 1 ? "tnj" : "tnw", it);
                launch_scenario(clan, scen, reg >= 0 ? g_reg[reg].name : "Cadet");
                music_after_mission(14, clan);
            }
        }
        if (headless) { if (f >= frames) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(66);
        }
    }
    smk_close(panel); smk_close(inst);
    clip_sound_stop();
    play_ambient(-1);
    return next;
}


/* ---- the Archive Holoprojector (screen 5, FUN_00026b50 -> the viewer FUN_00027a20 / FUN_00027160): ARCHWO.MW2 /
 * ARCHJF.MW2 = u32 count, u32 offsets[count + 1], pages of tagged fields: 00 01 title; 00 04 <target> 00 <name> per
 * link - the target is a 1-based page number (ARCHWO: "0clans.com" 2 -> page 1 "Clan History", "redline.com" 68 -> 67);
 * 00 02 text (\n line, \t tab, \aNN = the next word links to this page's link NN; raw line ends are nothing); 00 ff end.
 * Background: the holo-room (entry 11 / 18; its magenta panel is part of the picture). Text in shell font 0x20
 * (DAT_00091184 = DATABASE entry 31) - measured against DOSBox (docs/reference/dos_archive_*.png, 38 / 38 wrapped lines
 * and every pixel of the text; the Jade Falcon archive the same, DOSBox 2026-10-13: its first page, Clan History and
 * the three pages of Clan Origins): the title in entry 29's capitals centred on x 320 at y 50; the text box
 * FUN_0003c410(.., 0x58, 0x46, 0x1d2, 0xde) for both clans: from (88, 70), 12 px a line, 19 lines a page, a word wrapped
 * when it and the spaces after it pass the box's 466 px, tab stops every 36 px (a tab opening a continued page is dropped),
 * colour 5 (187 grey: the font's colour 1 remapped), link words in the font's own white. Hotspots 0x7d75c / 0x7e0c4
 * (4: ~EXIT, ~PREV PAGE, ~NEXT PAGE, ~BACK; '~' = the label (entry 27) only under the pointer; PREV / NEXT only when
 * there is such a page - DOSBox) */
typedef struct { char word[40]; int link, line, x, w; } arch_tok;
static const int ARCH_HS[2][4][6] = {
    {{0, 440, 639, 479, 320, 455}, {405, 372, 479, 405, 449, 354}, {480, 372, 556, 405, 511, 408}, {67, 358, 120, 410, 92, 408}},
    {{0, 440, 639, 479, 320, 455}, {405, 364, 479, 397, 449, 346}, {480, 364, 556, 397, 511, 400}, {67, 358, 120, 410, 92, 400}}};
static const char *const ARCH_LABEL[4] = {"EXIT", "PREV PAGE", "NEXT PAGE", "BACK"};
enum { ARCH_X = 88, ARCH_Y = 70, ARCH_LH = 12, ARCH_LINES = 19, ARCH_W = 466, ARCH_TAB = 36 };
/* the page a click at (x, y) follows, else -1: only a word marked \aNN (drawn white) links; every other word is plain
 * grey text. There is no lock / unlock: FUN_00026b50 opens ARCHWO / ARCHJF (0x7d464 + clan) at entry 1 with nothing
 * from the pilot, and FUN_00027510 / FUN_0003ca70 read only the file - the first page's grey topics ("The Exodus
 * Years", "Codex Listing", ...) have no link and no page in the file. DOSBox 2026-10-19: clicking them does nothing,
 * the same with a pilot 15 missions into the campaign (docs/reference/dos_archive_w15_*.png, dos_archive_jf15_*.png) */
static int arch_hit(const arch_tok *tok, int nt, int sub, const int *links, int nl, int n, int x, int y)
{
    int i;
    for (i = 0; i < nt; i++) {
        const arch_tok *k = &tok[i];
        int ky = ARCH_Y + (k->line - sub * ARCH_LINES) * ARCH_LH;
        if (k->line / ARCH_LINES != sub) continue;
        if (k->link >= 0 && k->link < nl && links[k->link] >= 0 && links[k->link] < n && x >= ARCH_X + k->x && x < ARCH_X + k->x + k->w && y >= ky && y < ky + ARCH_LH)
            return links[k->link];
    }
    return -1;
}
static int run_archive(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    char path[700];
    uint8_t *d = NULL;
    long len = 0;
    FILE *f;
    int page = 0, sound_page = -1, hist[64], hsub[64], nh = 0, next = -1, fr = 0, sub = 0, back = 0;
    const int (*hs)[6] = ARCH_HS[clan == 1];
    snprintf(path, sizeof path, "%s", gpath(clan == 1 ? "ARCHJF.MW2" : "ARCHWO.MW2"));
    if ((f = fopen(path, "rb"))) { fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET); d = malloc((size_t)len); if (d && fread(d, 1, (size_t)len, f) != (size_t)len) len = 0; fclose(f); }
    if (!d || len < 8) { free(d); return 1; }
    if (mw2_development_env("MW2_ARCH_PAGE")) sscanf(mw2_development_env("MW2_ARCH_PAGE"), "%d,%d", &page, &sub);   /* TEST ONLY: page, sub-page */
    load_bg(clan == 1 ? 18 : 11);
    while (next == -1) {
        static arch_tok tok[3000];
        int nt = 0, text_bytes = 0, media = 0, links[64], nl = 0, i, nlines = 1, npages, hover = -1, en[4], n = (int)(d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24);
        char title[64] = "";
        {   /* parse and lay out the page */
            uint32_t a = 0, b = 0;
            const int sp = text_width(&g_fthin, " ");
            if (page >= 0 && page < n && 12 + (uint64_t)page * 4 <= (uint64_t)len) {
                a = d[4 + page * 4] | d[5 + page * 4] << 8 | d[6 + page * 4] << 16 | (uint32_t)d[7 + page * 4] << 24;
                b = d[8 + page * 4] | d[9 + page * 4] << 8 | d[10 + page * 4] << 16 | (uint32_t)d[11 + page * 4] << 24;
            }
            if (b > (uint32_t)len) b = (uint32_t)len;
            while (a < b && b - a >= 2) {
                int tag = d[a + 1];
                a += 2;
                if (tag == 0xff) break;
                if (tag == 3) {   /* Archive model entry, FUN_00027908 */
                    if (b - a < 2) break;
                    int entry = d[a];
                    media = entry > 0 && entry <= n;
                    a += 2;
                    continue;
                }
                if (tag == 4 && b - a < 2) break;
                uint32_t start = a + (tag == 4 ? 2u : 0u);
                if (!memchr(d + start, 0, b - start)) break;
                if (tag == 1) { snprintf(title, sizeof title, "%s", (const char *)d + a); a += (uint32_t)strlen((const char *)d + a) + 1; }
                else if (tag == 4) { if (nl < 64) links[nl++] = d[a] - 1; a += 2; a += (uint32_t)strlen((const char *)d + a) + 1; }
                else if (tag == 2) {
                    const char *t = (const char *)d + a;
                    size_t L = strlen(t), q = 0;
                    int pending = -1, x = 0, line = 0;
                    while (q < L && nt < 3000) {
                        if (t[q] == '\\') {
                            if (q + 1 == L) break;
                            char c = t[q + 1];
                            if (c == 'n') { x = 0; line++; q += 2; continue; }
                            if (c == 't') { if (!(x == 0 && line > 0 && line % ARCH_LINES == 0)) x = (x / ARCH_TAB + 1) * ARCH_TAB; q += 2; continue; }
                            if (c == 'a' && q + 3 < L) { pending = (t[q + 2] - '0') * 10 + (t[q + 3] - '0'); q += 4; continue; }
                            q += 2; continue;
                        }
                        if (t[q] == ' ') { x += sp; q++; continue; }
                        if (t[q] == '\n' || t[q] == '\r') { q++; continue; }
                        {
                            arch_tok *k = &tok[nt];
                            int wl = 0;
                            while (q < L && t[q] != ' ' && t[q] != '\n' && t[q] != '\r' && t[q] != '\\' && wl < 39) k->word[wl++] = t[q++];
                            k->word[wl] = 0;
                            text_bytes += wl + 1;
                            k->w = text_width(&g_fthin, k->word);
                            {   /* FUN_0003ca70 measures a word with the spaces that follow it (appended to the token,
                                 * 0x3cba8..): a word before a backslash code or the text's end may run to the box's edge */
                                size_t e2 = q;
                                int ns = 0;
                                while (e2 < L && t[e2] == ' ') { ns++; e2++; }
                                if (x + k->w + ns * sp > ARCH_W && nt > 0 && tok[nt - 1].line == line) { x = 0; line++; }
                            }
                            k->x = x; k->line = line; k->link = pending; pending = -1;
                            x += k->w;
                            nt++;
                        }
                    }
                    nlines = line + 1;
                    a += (uint32_t)L + 1;
                } else a += (uint32_t)strlen((const char *)d + a) + 1;   /* other fields: skipped */
            }
        }
        if (page != sound_page) {
            sound_page = page;
            shell_sound_stop(0x4d);
            if (media) shell_sound_play(0x4d, 5, 1);   /* 0x3d7f0 starts the model's looping sound object. */
            if (!headless && text_bytes >= 0x800) shell_sound(0x67, 0x32);   /* 0x27784 / 0x27e3b */
        }
        npages = (nlines + ARCH_LINES - 1) / ARCH_LINES;
        if (sub >= npages) sub = npages - 1;
        if (sub < 0) sub = 0;
        en[0] = 1; en[1] = sub > 0; en[2] = sub + 1 < npages; en[3] = 1;
        for (i = 0; i < 4; i++) if (en[i] && *mx >= hs[i][0] && *mx <= hs[i][2] && *my >= hs[i][1] && *my <= hs[i][3]) hover = i;
        if (!headless) {
            SDL_Event e;
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_00027160 calls 0x258e0 before its own keys */
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    if ((e.key.key == SDLK_DOWN || e.key.key == SDLK_PAGEDOWN) && en[2]) sub++;
                    if ((e.key.key == SDLK_UP || e.key.key == SDLK_PAGEUP) && en[1]) sub--;
                    if (e.key.key == SDLK_HOME || e.key.key == SDLK_BACKSPACE) back = 1;   /* Home (0x8047) = BACK */
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y, h = -1;
                    for (i = 0; i < 4; i++) if (en[i] && x >= hs[i][0] && x <= hs[i][2] && y >= hs[i][1] && y <= hs[i][3]) h = i;
                    if (h == 0) next = 1;                                   /* EXIT: the hall */
                    else if (h == 1) sub--;                                 /* PREV PAGE */
                    else if (h == 2) sub++;                                 /* NEXT PAGE */
                    else if (h == 3) back = 1;                              /* BACK */
                    else if ((h = arch_hit(tok, nt, sub, links, nl, n, x, y)) >= 0) {   /* a link word */
                        if (nh < 64) { hsub[nh] = sub; hist[nh++] = page; }
                        page = h; sub = 0;
                    }
                }
            }
        }
        {   /* TEST ONLY: MW2_ARCH_CLICK=x,y[;x,y...] - left clicks on the text, one a frame, as the mouse does */
            static const char *tc;
            static int tc_init;
            int x, y, h, used = 0;
            if (!tc_init) { tc_init = 1; tc = mw2_development_env("MW2_ARCH_CLICK"); }
            if (tc && *tc && sscanf(tc, "%d,%d%n", &x, &y, &used) == 2) {
                tc += used;
                if (*tc == ';') tc++;
                h = arch_hit(tok, nt, sub, links, nl, n, x, y);
                if (MW2_DEVELOPMENT_LOGS) printf("archive click: %d,%d -> %d\n", x, y, h);
                if (h >= 0) {
                    if (nh < 64) { hsub[nh] = sub; hist[nh++] = page; }
                    page = h; sub = 0;
                    continue;
                }
            }
        }
        {   /* TEST ONLY: MW2_ARCH_FROM=page,sub - the page a link was followed from; MW2_ARCH_BACK=n - BACK n times */
            static int tb = -1;
            if (tb < 0) {
                int fp, fs;
                tb = mw2_development_env("MW2_ARCH_BACK") ? atoi(mw2_development_env("MW2_ARCH_BACK")) : 0;
                if (mw2_development_env("MW2_ARCH_FROM") && sscanf(mw2_development_env("MW2_ARCH_FROM"), "%d,%d", &fp, &fs) == 2) { hsub[0] = fs; hist[0] = fp; nh = 1; }
            }
            if (tb > 0) { tb--; back = 1; }
        }
        if (back) {   /* BACK (FUN_00027160 case 3, Home): on a later sub-page the entry's first one; on the first, the
                       * page the link was followed from at the sub-page it was on (the nested viewer returns -2,
                       * FUN_00027050 -> 5); on the Archive's own first page it leaves as EXIT does (-2 out of
                       * FUN_00026b50) - DOSBox (Jade Falcon, 2026-10-13): Clan Origins 3 -> 1 -> Clan History ->
                       * the archive's first page -> the hall */
            back = 0;
            if (sub > 0) sub = 0;
            else if (nh) { nh--; page = hist[nh]; sub = hsub[nh]; }
            else next = 1;
            if (mw2_development_env("MW2_ARCH_BACK")) printf("archive back: page %d sub %d next %d\n", page, sub, next);
            continue;
        }
        draw_bg();
        {
            const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
            draw_text(&g_fbig, 320 - text_width(&g_fbig, title) / 2, 50, title, pal, -1);
            for (i = 0; i < nt; i++) {
                const arch_tok *k = &tok[i];
                if (k->line / ARCH_LINES != sub) continue;
                draw_text(&g_fthin, ARCH_X + k->x, ARCH_Y + (k->line % ARCH_LINES) * ARCH_LH, k->word, pal, k->link >= 0 && k->link < nl ? -1 : 5);
            }
            if (hover >= 0) draw_text(&g_flabel, hs[hover][4] - text_width(&g_flabel, ARCH_LABEL[hover]) / 2, hs[hover][5], ARCH_LABEL[hover], pal, -1);
        }
        fr++;
        if (headless) { if (fr >= frames) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(15);
        }
    }
    shell_sound_stop(0x4d);
    free(d);
    return next;
}

/* ---- the briefing (screen 0, FUN_0001c080): <mission 4 letters>BRF1 (BWD, ORDR text: \c centre, \n, \t);
 * text box Wolf (88,30) 454x400, Falcon (98,51) 403x372; hotspots 0x7f1dc + clan x 16 -> 0x7dac0 / 0x7e428:
 * 0 ABORT (430,450)-(529,474) -> 11, 1 SITUATION (110,450)-(209,474), 2 LAUNCH (270,450)-(369,474),
 * 3 SKIP (540,450)-(639,474); background slot 16 / 23 */
static const int BRF_HS[4][4] = {{430, 450, 529, 474}, {110, 450, 209, 474}, {270, 450, 369, 474}, {540, 450, 639, 474}};
static const char *BRF_LABEL[4] = {"ABORT", "SITUATION", "LAUNCH", "SKIP"};
/* SKIP (FUN_0001c080): the hotspot count is set to 3 unless the selected pilot's name is exactly "FERRARI" (a
 * developers' switch); SKIP returns screen 3, the debriefing, without flying the mission */
static int brf_skip(int reg) { return reg >= 0 && strcmp(g_reg[reg].name, "FERRARI") == 0; }
static const int BRF_LX[4] = {480, 160, 320, 590};
/* The shell's text substitutions (Win95 MW2SHELL.DLL 0x10002f00, run on every ORDR page before it is laid out; the
 * DOS shell the same): \r0 / \r1 / \r2 the selected pilot's rank title + 0 / 1 / 2 (pilot +0x10, the table 0x10086d98;
 * the original caps the index at 9, one past the table - the port at 8, Khan), \h the pilot's honor (%d, +0x14).
 * The debriefing inserts its results at \q before laying out the prose. */
static int  g_sub_title, g_sub_honor;
static size_t ordr_expand(const char *in, size_t len, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    #define PUT(str) do { const char *s_ = (str); while (*s_ && o + 1 < cap) out[o++] = *s_++; } while (0)
    while (i < len && o + 1 < cap) {
        if (in[i] == '\\' && i + 1 < len) {
            const char c = in[i + 1];
            if ((c == 'r' || c == 'R') && i + 2 < len && in[i + 2] >= '0' && in[i + 2] <= '2') {
                int t = g_sub_title + (in[i + 2] - '0');
                if (t < 0) t = 0;
                if (t > 8) t = 8;
                PUT(RANK_TITLE[t]); i += 3; continue;
            }
            if (c == 'r' || c == 'R') { i += 2; continue; }   /* (another digit: nothing, 0x10003195) */
            if (c == 'h' || c == 'H') { char v[16]; snprintf(v, sizeof v, "%d", g_sub_honor); PUT(v); i += 2; continue; }
            if (c == 'q' || c == 'Q') { i += 2; continue; }
        }
        out[o++] = in[i++];
    }
    #undef PUT
    out[o] = 0;
    return o;
}
/* The briefing text box (FUN_0001c080 -> 0x1caa0 / 0x3e500, as the archive's FUN_0003c410): DATABASE font 31 (the thin
 * one), colour 5 (the font's colour 1 remapped, 187 grey), from the box's left edge, 12 px a line, tab stops every 36
 * px, a word wrapped when it passes the box; \n ends a line (a blank line only for \n\n), \c centres it, the text's
 * own line ends are spaces (DOSBox: Pyre Light's orders - "Codename:" / "Planet:\t\t" values in one column at +72).
 * The port had drawn it in the bold list font, a blank line after every \n and tabs as four spaces. */
enum { BRF_TAB = 36 };
static int brf_w(const char *t)
{
    int x = 0;
    char one[2] = {0, 0};
    for (; *t; t++) {
        if (*t == '\t') { x = (x / BRF_TAB + 1) * BRF_TAB; continue; }
        one[0] = *t; x += text_width(&g_fthin, one);
    }
    return x;
}
static void brf_draw(int x0, int y, const char *t, const uint8_t (*pal)[3])
{
    char seg[96];
    int x = 0, k = 0;
    for (;; t++) {
        if (*t == '\t' || !*t) {
            seg[k] = 0;
            if (k) { draw_text(&g_fthin, x0 + x, y, seg, pal, 5); x += text_width(&g_fthin, seg); }
            k = 0;
            if (!*t) break;
            x = (x / BRF_TAB + 1) * BRF_TAB;
            continue;
        }
        if (k < 94) seg[k++] = *t;
    }
}
static int brf_lines(const char *txt, size_t len, char lines[][96], int *centre, int maxl, int width)
{
    int n = 0;
    size_t i = 0;
    char cur[96];
    int cl = 0, cen = 0;
    while (i < len && n < maxl) {
        if (txt[i] == '\\' && i + 1 < len) {
            char c = txt[i + 1];
            i += 2;
            if (c == 'n') { cur[cl] = 0; snprintf(lines[n], 96, "%s", cur); centre[n++] = cen; cl = 0; cen = 0; }
            else if (c == 'c') cen = 1;
            else if (c == 't' && cl < 94) cur[cl++] = '\t';
            continue;
        }
        if (txt[i] == '\r' || txt[i] == '\n') { if (cl && cur[cl - 1] != ' ' && cur[cl - 1] != '\t' && cl < 94) cur[cl++] = ' '; i++; continue; }
        if (cl < 94) cur[cl++] = txt[i];
        i++;
        cur[cl] = 0;
        /* a word goes to the next line when it and the space after it pass the box (as the archive's text box); a word
         * passing it before its space, likewise */
        if (brf_w(cur) > width) {
            int end = cl, sp;
            while (end > 0 && cur[end - 1] == ' ') end--;   /* the word's end (before the spaces just added) */
            sp = end - 1;
            while (sp >= 0 && cur[sp] != ' ' && cur[sp] != '\t') sp--;
            if (sp >= 0) {   /* the line before the word; the word (and its spaces) start the next */
                char rest[96];
                int le = sp;
                snprintf(rest, sizeof rest, "%s", cur + sp + 1);
                while (le > 0 && cur[le - 1] == ' ') le--;
                cur[le] = 0;
                snprintf(lines[n], 96, "%s", cur); centre[n++] = cen;
                snprintf(cur, sizeof cur, "%s", rest); cl = (int)strlen(cur);
            }
        }
    }
    if (cl && n < maxl) { cur[cl] = 0; snprintf(lines[n], 96, "%s", cur); centre[n++] = cen; }
    return n;
}
/* The SITUATION page (FUN_0001c080 hotspot 1 -> 0x1c37e): the briefing's text window is hidden and a window of its own
 * opens on the text after the ORDR's \s mark ("SITUATIONS and AFTERMATHS are downloaded from BearNet ..." and the
 * narrative), in the same box, until its EXIT; hotspots 0x7f20c + clan x 16 -> 0x7db30 / 0x7e498: EXIT (110,450)-
 * (209,474), PREV PAGE (270,450)-(369,474), NEXT PAGE (430,450)-(529,474), labels centred at 160 / 320 / 480, y 455;
 * PREV / NEXT only when there is such a page (DOSBox: a one-page situation shows EXIT alone). The briefing page
 * itself ends at the mark. (The port had shown both on one scrolling page, SITUATION jumping half-way down.) */
static const int SIT_HS[3][4] = {{110, 450, 209, 474}, {270, 450, 369, 474}, {430, 450, 529, 474}};
static const char *SIT_LABEL[3] = {"EXIT", "PREV PAGE", "NEXT PAGE"};
static const int SIT_LX[3] = {160, 320, 480};
static int run_briefing(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    static char lines[600][96], slines[600][96];
    static int centre[600], scentre[600];
    int next = -1, f = 0, i, n = 0, ns = 0, top = 0, reg, m, sit = mw2_development_env("MW2_SHELL_SITUATION") && *mw2_development_env("MW2_SHELL_SITUATION"), spage = 0;   /* (MW2_SHELL_SITUATION: tests open the page) */
    int bx = clan == 1 ? 98 : 88, by = clan == 1 ? 51 : 30, bw = clan == 1 ? 403 : 454, bh = clan == 1 ? 372 : 400, lh = 12;
    char msg[96] = "";
    reg_load();
    reg = reg_selected(clan);
    if (reg < 0) return 12;
    m = g_reg[reg].rank;
    if (m > 15) return 1;
    {   /* the briefing text */
        char err[256], path[700], rec[16];
        prj_archive *a;
        prj_record r;
        snprintf(path, sizeof path, "%s", gpath("MW2.PRJ"));
        snprintf(rec, sizeof rec, "%.4sBRF1", CAMPAIGN_SCEN[clan][m]);
        for (i = 0; rec[i]; i++) if (rec[i] >= 'a' && rec[i] <= 'z') rec[i] = (char)(rec[i] - 32);
        if ((a = prj_open(path, err, sizeof err))) {
            if (prj_read_named(a, "BWD", rec, &r) == PRJ_OK) {
                size_t o = 12;
                while (o + 8 <= r.size) {
                    uint32_t sz = r.data[o + 4] | r.data[o + 5] << 8 | r.data[o + 6] << 16 | (uint32_t)r.data[o + 7] << 24;
                    if (memcmp(r.data + o, "ORDR", 4) == 0) { static char ex[32768]; size_t el; g_sub_title = g_reg[reg].title; g_sub_honor = g_reg[reg].honor; el = ordr_expand((const char *)r.data + o + 8, sz - 8, ex, sizeof ex);
                        {   /* the \s mark: the briefing before it, the SITUATION page after it */
                            size_t k, cut = el;
                            for (k = 0; k + 1 < el; k++) if (ex[k] == '\\' && (ex[k + 1] == 's' || ex[k + 1] == 'S')) { cut = k; break; }
                            n = brf_lines(ex, cut, lines, centre, 600, bw);
                            if (cut + 2 < el) ns = brf_lines(ex + cut + 2, el - cut - 2, slines, scentre, 600, bw);
                        } }
                    if (sz < 8) break;
                    o += sz;
                }
                prj_record_free(&r);
            }
            prj_close(a);
        }
    }
    load_bg(clan == 1 ? 22 : 15);
    if (mw2_development_env("MW2_SHELL_AUTOLAUNCH")) return launch_campaign(clan, reg) == 0 ? 3 : -2;   /* tests: press LAUNCH once */
    while (next == -1) {
        SDL_Event e;
        int hover = -1;
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (e.type == SDL_EVENT_MOUSE_WHEEL && !sit) top -= e.wheel.y * 3;
                if (sit) {   /* the SITUATION page */
                    const int pl = bh / lh;
                    if (e.type == SDL_EVENT_KEY_DOWN) {
                        if (e.key.key == SDLK_ESCAPE) sit = 0;
                        if ((e.key.key == SDLK_PAGEDOWN || e.key.key == SDLK_DOWN) && (spage + 1) * pl < ns) spage++;
                        if ((e.key.key == SDLK_PAGEUP || e.key.key == SDLK_UP) && spage > 0) spage--;
                    }
                    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                        int x = e.button.x, y = e.button.y;
                        for (i = 0; i < 3; i++) {
                            if (x < SIT_HS[i][0] || x > SIT_HS[i][2] || y < SIT_HS[i][1] || y > SIT_HS[i][3]) continue;
                            if (i == 0) sit = 0;
                            else if (i == 1 && spage > 0) spage--;
                            else if (i == 2 && (spage + 1) * pl < ns) spage++;
                        }
                    }
                    continue;
                }
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_0001c080 -> 0x258e0 */
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    SDL_Keycode k = e.key.key;
                    if (k == SDLK_DOWN) top++;
                    if (k == SDLK_UP) top--;
                    if (k == SDLK_PAGEDOWN) top += bh / lh - 2;
                    if (k == SDLK_PAGEUP) top -= bh / lh - 2;
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y;
                    for (i = 0; i < 4; i++) {
                        if (x < BRF_HS[i][0] || x > BRF_HS[i][2] || y < BRF_HS[i][1] || y > BRF_HS[i][3]) continue;
                        if (i == 0) next = 11;                             /* ABORT: the Ready Room */
                        else if (i == 1) { if (ns > 0) { sit = 1; spage = 0; } }   /* SITUATION: its own page */ else if (i == 2) {                                /* LAUNCH, then the debriefing */
                            if (launch_campaign(clan, reg) == 0) next = 3;
                            else {
                                shell_message(rd, tx, headless, "The simulation did not return a mission result.#Ok");
                                next = 0;
                            }
                        } else if (i == 3 && brf_skip(reg)) next = 3;       /* SKIP: straight to the debriefing */
                    }
                }
            }
        }
        if (top > n - bh / lh) top = n - bh / lh;
        if (top < 0) top = 0;
        draw_bg();
        {
            const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
            char head[96];
            snprintf(head, sizeof head, "MISSION %d: %s", m + 1, CAMPAIGN_TITLE[clan][m]);
            if (sit) {
                const int pl = bh / lh;
                for (i = 0; i < pl && spage * pl + i < ns; i++) {
                    const char *ln = slines[spage * pl + i];
                    brf_draw(scentre[spage * pl + i] ? bx + (bw - brf_w(ln)) / 2 : bx, by + i * lh, ln, pal);
                }
                for (i = 0; i < 3; i++) {
                    const int on = *mx >= SIT_HS[i][0] && *mx <= SIT_HS[i][2] && *my >= SIT_HS[i][1] && *my <= SIT_HS[i][3];
                    if ((i == 1 && spage == 0) || (i == 2 && (spage + 1) * pl >= ns)) continue;
                    draw_text(&g_flabel, SIT_LX[i] - text_width(&g_flabel, SIT_LABEL[i]) / 2, 455, SIT_LABEL[i], pal, on ? -1 : 6);
                }
            } else for (i = 0; i < bh / lh && top + i < n; i++) {
                const char *ln = lines[top + i];
                brf_draw(centre[top + i] ? bx + (bw - brf_w(ln)) / 2 : bx, by + i * lh, ln, pal);
            }
            for (i = 0; i < 4 && !sit; i++) {
                const int on = *mx >= BRF_HS[i][0] && *mx <= BRF_HS[i][2] && *my >= BRF_HS[i][1] && *my <= BRF_HS[i][3];
                if (i == 3 && !brf_skip(reg)) continue;   /* SKIP: only for the pilot FERRARI */
                /* grey (palette 6), white under the pointer (DOSBox, as the roster's buttons) */
                draw_text(&g_flabel, BRF_LX[i] - text_width(&g_flabel, BRF_LABEL[i]) / 2, 455, BRF_LABEL[i], pal, on ? -1 : 6);
            }
            if (msg[0]) draw_text(&g_flabel, 320 - text_width(&g_flabel, msg) / 2, 432, msg, pal, -1);
            (void)head; (void)hover;
        }
        f++;
        if (headless) { if (f >= frames) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    return next;
}


/* ---- the debriefing (screen 3, FUN_00023890 + scoring 0x00021ee0): MW2MSN.CFG objectives, MW2CAR.CFG combat
 * counters, MW2DIF.CFG (+4 heat tracking, +5 difficulty). Honor: completion 5000 (0 if a primary failed),
 * secondary 1500 each, tertiary 500, wingman deaths -4000, enemy mechs 250 (total), vehicles 125 (total),
 * underweight 25 per ton (the SDSC limit - the star's tonnage), hits / shots >= 0.7: 750; x 0.8 / 1.0 / 1.3 by difficulty;
 * heat tracking off: none ("The Keshik deems it Dishonorable ..."); failure: none. Kills += mechs total +
 * vehicles direct, hits / shots accumulate always; honor and progress on success. Hotspots 0x7f17c + clan x 16:
 * EXIT (270,450)-(369,474), AFTERMATH (110,450)-(209,474), REPLAY (430,450)-(529,474); background 16 / 23. */
static const int DEB_HS[3][4] = {{270, 450, 369, 474}, {110, 450, 209, 474}, {430, 450, 529, 474}};
static const char *DEB_LABEL[3] = {"EXIT", "AFTERMATH", "REPLAY"};
static const int DEB_LX[3] = {320, 160, 480};
typedef struct {
    char label[96], value[48], time[12], direct[8], total[8];
    const char *type;    /* set for the objective table, empty on wrapped continuation rows */
    int centre;
} deb_line;
static int u16at(const unsigned char *b, int o) { return b[o] | b[o + 1] << 8; }

static size_t ordr_marker(const char *text, size_t len, char marker)
{
    for (size_t i = 0; i + 1 < len; i++)
        if (text[i] == '\\' && tolower((unsigned char)text[i + 1]) == marker) return i;
    return len;
}

static int debrief_prose(const char *text, size_t len, char lines[][96], int *centre, int cap, int width)
{
    static char expanded[32768];
    const size_t expanded_len = ordr_expand(text, len, expanded, sizeof expanded);
    int count = brf_lines(expanded, expanded_len, lines, centre, cap, width);
    while (count > 0 && lines[count - 1][strspn(lines[count - 1], " \t")] == 0) count--;
    return count;
}

/* The aftermath is the story section after the ORDR's \s marker. */
static int debrief_aftermath(SDL_Renderer *rd, SDL_Texture *tx, int headless, int clan,
                             char lines[][96], const int *centre, int n, int *mx, int *my)
{
    int top = 0, done = 0;
    int bx = clan == 1 ? 98 : 88, by = clan == 1 ? 51 : 30, bw = clan == 1 ? 403 : 454;
    int rows = (clan == 1 ? 372 : 400) / 12;
    while (!done) {
        SDL_Event e;
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) return -3;
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT &&
                    e.button.x >= SIT_HS[0][0] && e.button.x <= SIT_HS[0][2] &&
                    e.button.y >= SIT_HS[0][1] && e.button.y <= SIT_HS[0][3]) done = 1;
                if (e.type == SDL_EVENT_MOUSE_WHEEL) top -= e.wheel.y * 3;
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    const SDL_Keycode key = e.key.key;
                    if (key == SDLK_ESCAPE) done = 1;
                    if (key == SDLK_DOWN) top++;
                    if (key == SDLK_UP) top--;
                    if (key == SDLK_PAGEDOWN) top += rows - 2;
                    if (key == SDLK_PAGEUP) top -= rows - 2;
                }
            }
        } else done = 1;
        if (top > n - rows) top = n - rows;
        if (top < 0) top = 0;
        draw_bg();
        for (int i = 0; i < rows && top + i < n; i++) {
            const char *ln = lines[top + i];
            brf_draw(centre[top + i] ? bx + (bw - brf_w(ln)) / 2 : bx, by + i * 12, ln, (const uint8_t (*)[3])g_bg.pal);
        }
        const int hover = *mx >= SIT_HS[0][0] && *mx <= SIT_HS[0][2] && *my >= SIT_HS[0][1] && *my <= SIT_HS[0][3];
        draw_text(&g_flabel, SIT_LX[0] - text_width(&g_flabel, "EXIT") / 2, 455, "EXIT",
                  (const uint8_t (*)[3])g_bg.pal, hover ? -1 : 6);
        if (!headless) {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    return -1;
}
static int run_debrief(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    enum {
        DEB_OBJECTIVES = (MISSION_RESULT_SIZE - 20) / 52,
        DEB_WRAP = 4,
        DEB_LINES = DEB_WRAP * DEB_OBJECTIVES + 24,
        DEB_PROSE = 32,
        DEB_STORY = 600
    };
    int mission_done, mission_status, altered_reality;
    static deb_line L[DEB_LINES];
    static char intro[DEB_PROSE][96], closing[DEB_PROSE][96], story[DEB_STORY][96];
    static int intro_centre[DEB_PROSE], closing_centre[DEB_PROSE], story_centre[DEB_STORY];
    int n_intro = 0, n_closing = 0, n_story = 0;
    int n = 0, i, next = -1, f = 0, reg, success, total = 0, final = 0, top = 0, primary_won = 0;
    unsigned char msn[MISSION_RESULT_SIZE], car[80], dif[8];
    char path[800];
    FILE *fp;
    pilot_rec before;
    int bx = clan == 1 ? 98 : 88, by = clan == 1 ? 51 : 30, bw = clan == 1 ? 403 : 454;
    const int lh = 12, rows = (clan == 1 ? 372 : 400) / lh;
    const int time_x = bx + 4, type_x = time_x + text_width(&g_fthin, "00:00") + 18;
    const int label_x = type_x + text_width(&g_fthin, "Secondary Objective") + 12;
    const int right_x = bx + bw - 6, label_width = right_x - text_width(&g_fthin, "Successful") - 12 - label_x;
    const int direct_x = bx + bw * 53 / 100, total_x = direct_x + 38;
    memset(msn, 0, sizeof msn); memset(car, 0, sizeof car); memset(dif, 0, sizeof dif);
    dif[3] = 1; dif[4] = 1; dif[5] = 1;   /* (no file: the install's defaults - collision damage, heat tracking on) */
    {
        const char *dir = getenv("MW2_SAVE_DIR") ? getenv("MW2_SAVE_DIR") : g_dir;
        if (read_mission_result(dir, msn)) {
            snprintf(path, sizeof path, "%s/MW2CAR.CFG", dir);
            if ((fp = fopen(path, "rb"))) {
                if (fread(car, 1, sizeof car, fp) != sizeof car) memset(car, 0, sizeof car);
                fclose(fp);
            }
        } else memset(msn, 0, sizeof msn);
        snprintf(path, sizeof path, "%s", gpath("MW2DIF.CFG")); if ((fp = fopen(path, "rb"))) { if (fread(dif, 1, sizeof dif, fp)) {} fclose(fp); }
    }
    reg_load();
    reg = reg_selected(clan);
    if (reg < 0) return 12;
    before = g_reg[reg];
    mission_done = before.rank;   /* the mission just flown (before any advance) */
    mission_status = (int)rd32le(msn + 16);
    success = mission_status == 2;
    altered_reality = dif[0] == 1 || dif[1] == 1 || dif[3] == 0;
#define LINE(lbl, ...) do { \
        L[n] = (deb_line){0}; \
        snprintf(L[n].label, sizeof L[n].label, "%s", lbl); \
        snprintf(L[n].value, sizeof L[n].value, __VA_ARGS__); \
        n++; \
    } while (0)
#define TEXT(lbl) do { LINE(lbl, "%s", ""); L[n - 1].centre = 1; } while (0)
    {   /* the objectives */
        uint32_t no = rd32le(msn + 4);
        int primary_failed = 0, sec = 0, ter = 0;
        static const char *TY[9] = {"Default Objective", "Primary Objective", "Secondary Objective", NULL,
                                   "Tertiary Objective", NULL, NULL, NULL, "Return Objective"};
        L[n++] = (deb_line){.label = "Objective", .value = "Status", .time = "Time", .type = "Type"};
        for (uint32_t k = 0; k < no && k < DEB_OBJECTIVES; k++) {
            const unsigned char *e = msn + 20 + k * 52;
            uint32_t st = rd32le(e), ty = rd32le(e + 4);
            int32_t time = (int32_t)rd32le(e + 12);
            char txt[61], wrapped[DEB_WRAP][96];
            int unused_centre[DEB_WRAP];
            size_t len = 0, limit = 32;
            if (k + 1 == no) {
                const size_t remaining = (size_t)(msn + sizeof msn - (e + 20));
                limit = remaining < sizeof txt - 1 ? remaining : sizeof txt - 1;
            }
            /* The data pads some captions to align their contents elsewhere in the UI. */
            for (size_t j = 0; j < limit; j++) {
                const unsigned char ch = e[20 + j];
                if (isspace(ch)) {
                    if (len && txt[len - 1] != ' ') txt[len++] = ' ';
                } else if (isprint(ch)) txt[len++] = (char)ch;
                else break;
            }
            while (len > 0 && txt[len - 1] == ' ') txt[--len] = 0;
            txt[len] = 0;
            const int n_wrapped = brf_lines(txt, len, wrapped, unused_centre, DEB_WRAP, label_width);
            LINE(n_wrapped ? wrapped[0] : txt, "%s", st == 1 ? "Successful" : "Failed");
            L[n - 1].type = ty < sizeof TY / sizeof TY[0] && TY[ty] ? TY[ty] : "Unknown";
            if (time >= 0) {
                snprintf(L[n - 1].time, sizeof L[n - 1].time, "%02d:%02d", time / 60, time % 60);
            } else {
                snprintf(L[n - 1].time, sizeof L[n - 1].time, "DNF");
            }
            for (int wrap = 1; wrap < n_wrapped; wrap++) {
                LINE(wrapped[wrap], "%s", "");
                L[n - 1].type = "";
            }
            if (ty == 1 && st == 1) primary_won++;
            if (ty == 1 && st == 0) primary_failed = 1;
            if (ty == 2 && st == 1) sec++;
            if (ty == 4 && st == 1) ter++;
        }
        TEXT("");
        total = primary_failed ? 0 : 5000;
        LINE("Mission Completion:", "%d", total);
        if (sec) { total += sec * 1500; LINE("Secondary Objectives Completed:", "%d x1500 = %d", sec, sec * 1500); }
        if (ter) { total += ter * 500; LINE("Tertiary Objectives Completed:", "%d x500 = %d", ter, ter * 500); }
    }
    {
        int wing = u16at(car, 0x34), md = u16at(car, 0x07), mt = u16at(car, 0x1e), vd = u16at(car, 0x44), vt = u16at(car, 0x4a);
        int shots = u16at(car, 0x13), hits = u16at(car, 0x15);
        if (success && wing) {   /* DOS MW2SHELL.EXE 0x24162: only a win scores starmate losses */
            total -= wing * 4000;
            LINE("Wingman Deaths:", "%d x-4000 = %d", wing, -wing * 4000);
        }
        total += mt * 250 + vt * 125;
        L[n++] = (deb_line){.direct = "direct", .total = "total"};
        LINE("Enemy Mechs Destroyed:", "%d", mt * 250);
        snprintf(L[n - 1].direct, sizeof L[n - 1].direct, "%d", md);
        snprintf(L[n - 1].total, sizeof L[n - 1].total, "%d", mt);
        LINE("Enemy Vehicles Destroyed:", "%d", vt * 125);
        snprintf(L[n - 1].direct, sizeof L[n - 1].direct, "%d", vd);
        snprintf(L[n - 1].total, sizeof L[n - 1].total, "%d", vt);
        if (g_last_limit > 0 && g_last_tons >= 0 && g_last_tons < g_last_limit) {   /* 25 per ton under the limit */
            int under = g_last_limit - g_last_tons;
            total += under * 25;
            LINE("Star Underweight Bonus:", "%d (x%d tons) = %d", 25, under, under * 25);
        }
        if (shots == 0 || hits <= shots) {   /* DOS 0x22469: accuracy over 100% is omitted and scores no bonus */
            double pct = shots > 0 ? (double)hits / shots : 0.0;
            int bonus = pct >= 0.7 ? 750 : 0;
            total += bonus;
            LINE("Hit Percentage:", "%.1f = %d", pct * 100.0, bonus);
        }
        /* the record: kills / hits / shots always (0x00021ee0) */
        g_reg[reg].stats[0] += mt + vd;
        g_reg[reg].stats[1] += hits;
        g_reg[reg].stats[2] += shots;
    }
    TEXT("");
    if (!dif[4]) TEXT("The Keshik deems it Dishonorable to Alter Heat Tracking");
    else if (success) {
        static const char *DN[3] = {"EASY", "MEDIUM", "HARD"};
        static const double DM[3] = {0.8, 1.0, 1.3};
        int d = dif[5] <= 2 ? dif[5] : 1;
        /* DOS 0x22691 adds the difficulty adjustment after truncating it toward zero. */
        final = total + (int)(total * DM[d] - total);
        LINE("Mission Honor:", "%d", total);
        LINE("Difficulty Multiplier:", "(%s = %.1f) %d", DN[d], DM[d], final);
    }
    if (altered_reality) {
        TEXT("No Career Advancement with Altered Reality Enabled");
        final = 0;   /* DOS MW2SHELL.EXE 0x2272a-0x227b1 */
    }
    if (mission_status == 3) TEXT("Mission Failed:  NO HONOR ACQUIRED");
    g_reg[reg].honor += final;
    if (success && !altered_reality) g_reg[reg].rank++;   /* DOS MW2SHELL.EXE 0x24a66 */
    LINE("Career Honor:", "%d", g_reg[reg].honor);   /* DOS 0x2492b: display the career total after any outcome */
    /* DOS MW2SHELL.EXE 0x249ae-0x24a66: one rank per successful primary trial objective. */
    if (success && !altered_reality && dif[4] == 1 && campaign_is_trial(clan, mission_done)) {
        g_reg[reg].title += primary_won;
        if (g_reg[reg].title > 8) g_reg[reg].title = 8;
        if (g_reg[reg].title < 0) g_reg[reg].title = 0;
    }
    g_sub_title = g_reg[reg].title; g_sub_honor = g_reg[reg].honor;
    if (mission_done >= 0 && mission_done < 16) {
        prj_record report;
        if (mission_record(CAMPAIGN_SCEN[clan][mission_done], success ? "DBFS" : "DBFF", &report) == 0) {
            uint32_t size;
            const char *text = (const char *)chunk_find(&report, "ORDR", &size);
            if (text) {
                const char *end = memchr(text, 0, size);
                const size_t len = end ? (size_t)(end - text) : size;
                const size_t story_at = ordr_marker(text, len, 's');
                const size_t table_at = ordr_marker(text, story_at, 'q');
                n_intro = debrief_prose(text, table_at, intro, intro_centre, DEB_PROSE, bw - 10);
                if (table_at < story_at)
                    n_closing = debrief_prose(text + table_at + 2, story_at - table_at - 2, closing, closing_centre, DEB_PROSE, bw - 10);
                if (story_at < len)
                    n_story = debrief_prose(text + story_at + 2, len - story_at - 2, story, story_centre, DEB_STORY, bw);
            }
            prj_record_free(&report);
        }
    }
    if (!n_intro) {
        snprintf(intro[0], sizeof intro[0], "Mission Results");
        intro_centre[0] = 1;
        n_intro = 1;
    }
#undef LINE
#undef TEXT
    reg_save();
    load_bg(clan == 1 ? 22 : 15);
    if (headless && mw2_development_env("MW2_SHELL_AFTERMATH") && mission_done >= 0 && mission_done < 16) {   /* tests: the AFTERMATH page -> MW2_SHELL_SHOT */
        printf("aftermath: title %d (%s) honor %d\n", g_reg[reg].title, RANK_TITLE[g_reg[reg].title >= 0 && g_reg[reg].title < 9 ? g_reg[reg].title : 0], g_reg[reg].honor);
        if (n_story) {
            debrief_aftermath(rd, tx, headless, clan, story, story_centre, n_story, mx, my);
            return -2;
        }
    }
    const int table_start = n_intro + 1, closing_start = table_start + n;
    const int line_count = closing_start + n_closing;
    while (next == -1) {
        SDL_Event e;
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_00023890 -> 0x258e0 */
                if (e.type == SDL_EVENT_MOUSE_WHEEL) top -= e.wheel.y;
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_DOWN) top++;
                if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_UP) top--;
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y;
                    for (i = 0; i < 3; i++) {
                        if (x < DEB_HS[i][0] || x > DEB_HS[i][2] || y < DEB_HS[i][1] || y > DEB_HS[i][3]) continue;
                        if (i == 0) next = success && g_reg[reg].rank >= 16 ? 16 : 11;   /* EXIT: the Ready Room; after the last
                                                                     * mission won, the ending at once (0x23890: 0x10 when
                                                                     * the next mission's index reaches 16) */
                        else if (i == 1 && n_story) {
                            next = debrief_aftermath(rd, tx, headless, clan, story, story_centre, n_story, mx, my);
                            if (next == -1) load_bg(clan == 1 ? 22 : 15);
                        }
                        else if (i == 2) {   /* REPLAY (0x23890, 0x25000): to the briefing (state 0); after a success only
                                              * when "Are you Sure?#Yes|No" (No by default) says Yes, and then the pilot's
                                              * record goes back to its copy from before the mission (honor, progress, kills) */
                            if (!success) next = 0;
                            else if (shell_dialog(rd, tx, headless, "Are you Sure?#Yes|No", 1) == 0) { g_reg[reg] = before; reg_save(); next = 0; }
                        }
                    }
                }
            }
        }
        if (top > line_count - rows) top = line_count - rows;
        if (top < 0) top = 0;
        draw_bg();
        {
            const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
            for (i = 0; i < rows && top + i < line_count; i++) {
                const int row = top + i, y = by + i * lh;
                if (row < n_intro || row >= closing_start) {
                    const int index = row < n_intro ? row : row - closing_start;
                    const char *text = row < n_intro ? intro[index] : closing[index];
                    const int centre = row < n_intro ? intro_centre[index] : closing_centre[index];
                    brf_draw(centre ? bx + (bw - brf_w(text)) / 2 : time_x, y, text, pal);
                } else if (row >= table_start) {
                    const deb_line *l = &L[row - table_start];
                    if (l->type) {
                        draw_text(&g_fthin, time_x, y, l->time, pal, -1);
                        draw_text(&g_fthin, type_x, y, l->type, pal, -1);
                    }
                    int lx = l->type ? label_x : l->centre ? bx + (bw - text_width(&g_fthin, l->label)) / 2 : time_x;
                    draw_text(&g_fthin, lx, y, l->label, pal, -1);
                    if (l->direct[0]) draw_text(&g_fthin, direct_x, y, l->direct, pal, -1);
                    if (l->total[0]) draw_text(&g_fthin, total_x, y, l->total, pal, -1);
                    draw_text(&g_fthin, right_x - text_width(&g_fthin, l->value), y, l->value, pal, -1);
                }
            }
            for (i = 0; i < 3; i++)
                if (i != 1 || n_story) draw_text(&g_flabel, DEB_LX[i] - text_width(&g_flabel, DEB_LABEL[i]) / 2, 455, DEB_LABEL[i], pal, -1);
        }
        f++;
        if (headless) { if (f >= frames) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    return next;
}


/* a modal message ("line|line#Button"): dimmed box, centred lines, any click / key closes */
/* The shell's dialog (FUN_000263d0; the global menu's FLEE TO DOS the same): "line|line#Button|Button". Panel = shell
 * image 6 (DATABASE entry 5) frame 2, 296 x 150 at (172,165); lines centred on x 320 from y 197, 16 apart, in shell font
 * 0x20 (entry 31); n buttons centred on y 276 at x 320 - 30 (n - 1) + 61 k, each frame 0 (frame 1 while pressed) at
 * (x - 26, 263) with its label centred. Enter / Esc take the default button (the last for Yes / No, as FLEE TO DOS's
 * local default 1), a key equal to a label's first letter that button, a click a button. Returns the button. */
static void db_shp_frame(int entry, int frame, int x, int y)
{
    uint8_t *e = NULL;
    long n = shelldb_entry(&g_db, entry, &e);
    shp_frame fr;
    if (n > 0 && shp_decode(e, (size_t)n, frame, &fr) == 0) {
        int X, Y;
        for (Y = 0; Y < fr.h; Y++)
            for (X = 0; X < fr.w; X++) {
                int px = x + X, py = y + Y;
                if (!fr.mask[Y * fr.w + X] || px < 0 || py < 0 || px >= W || py >= H) continue;
                memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr.pix[Y * fr.w + X]], 3);
            }
        shp_frame_free(&fr);
    }
    free(e);
}
static int shell_dialog(SDL_Renderer *rd, SDL_Texture *tx, int headless, const char *msg, int def)
{
    char buf[256], *lines[8], *btn[4];
    int n = 0, nb = 0, i, chosen = -1, pressed = -1;
    char *p2;
    uint8_t *saved = malloc(sizeof g_fb);
    const uint8_t (*pal)[3] = (const uint8_t (*)[3])g_bg.pal;
    int n0 = g_ntext;
    snprintf(buf, sizeof buf, "%s", msg);
    p2 = strchr(buf, '#');
    if (p2) {
        char *b = p2 + 1;
        *p2 = 0;
        while (b && nb < 4) { btn[nb++] = b; b = strchr(b, '|'); if (b) *b++ = 0; }
    }
    p2 = buf;
    while (p2 && n < 8) { lines[n++] = p2; p2 = strchr(p2, '|'); if (p2) *p2++ = 0; }
    if (def < 0 || def >= nb) def = nb > 0 ? nb - 1 : 0;
    if (saved) memcpy(saved, g_fb, sizeof g_fb);
    while (chosen < 0) {
        SDL_Event e;
        if (saved) memcpy(g_fb, saved, sizeof g_fb);
        g_ntext = n0;
        db_shp_frame(5, 2, 172, 165);
        text_layer_cull(172, 165, 172 + 296, 165 + 150);
        for (i = 0; i < n; i++) draw_text(&g_fthin, 320 - text_width(&g_fthin, lines[i]) / 2, 197 + 16 * i, lines[i], pal, -1);
        for (i = 0; i < nb; i++) {
            int cx = 320 - 30 * (nb - 1) + 61 * i;
            db_shp_frame(5, i == pressed ? 1 : 0, cx - 26, 263);
            draw_text(&g_fthin, cx - text_width(&g_fthin, btn[i]) / 2, 276 - font_height(&g_fthin) / 2, btn[i], pal, -1);
        }
        if (headless) { chosen = def; break; }
        while (shell_poll(&e)) {
            if (e.type == SDL_EVENT_QUIT) chosen = def;
            if (e.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode k = e.key.key;
                if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_ESCAPE) chosen = def;
                else for (i = 0; i < nb; i++) if (toupper((unsigned char)btn[i][0]) == toupper((int)k & 0x7f)) chosen = i;
                if (nb == 0) chosen = 0;
            }
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                int hit = -1;
                for (i = 0; i < nb; i++) { int cx = 320 - 30 * (nb - 1) + 61 * i; if (e.button.x >= cx - 26 && e.button.x <= cx + 26 && e.button.y >= 263 && e.button.y <= 289) hit = i; }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) pressed = hit;
                else { if (hit >= 0 && hit == pressed) chosen = hit; pressed = -1; }
            }
        }
        SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
        SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
        SDL_Delay(10);
    }
    if (saved && !headless) { memcpy(g_fb, saved, sizeof g_fb); g_ntext = n0; }
    free(saved);
    return chosen;
}
static void shell_message(SDL_Renderer *rd, SDL_Texture *tx, int headless, const char *msg) { shell_dialog(rd, tx, headless, msg, 0); }

/* ---- the Ready Room (screen 11, FUN_00037a50): record 0x7f14c + clan x 16 (background slot 14 / 21); four hotspots,
 * twenty (the missions by codename) for the pilot named FREEBIRTHTOAD; training grid awogrid1 (303,329) /
 * ajfgrid1 (277,341); 0 CLAN HALL -> 1, 1 MECH LAB -> 9 (trial: "Trial Protocol ..."), 2 STAR CONFIG -> 13 (trial:
 * "Your 'Mech has been selected ..."), 3 MISSION BRIEFING: clip awobrief (105,100) / ajfbrief (107,105) -> 0;
 * cheat list: the pilot's campaign position = the mission picked */
typedef struct { int x0, y0, x1, y1, lx, ly; const char *label; } rr_hs;
static const rr_hs RR_HS[2][4] = {
    {{0, 0, 130, 479, 56, 223, "CLAN HALL"}, {300, 320, 559, 419, 450, 364, "~MECH LAB"}, {510, 420, 559, 469, 542, 455, "~STAR CONFIG"}, {140, 90, 399, 313, 265, 226, "~MISSION BRIEFING"}},
    {{0, 0, 130, 479, 56, 223, "CLAN HALL"}, {280, 340, 534, 439, 415, 370, "~MECH LAB"}, {432, 440, 482, 479, 464, 460, "~STAR CONFIG"}, {140, 90, 399, 313, 277, 226, "~MISSION BRIEFING"}}};
static const char *RR_CODENAME[2][16] = {
    {"YELLOW", "ORANGE", "TEAL", "TAUPE", "JENNY", "SABLE", "GREY", "BROWN", "AMY", "SILVER", "AQUA", "KIM", "CYAN", "MAROON", "GOLD", "IRENE"},
    {"PINK", "GREEN", "RED", "FUCHSIA", "CINDY", "RUST", "UMBER", "TAN", "HEIDI", "PLUM", "WHITE", "JILL", "PUCE", "BLONDE", "BRONZE", "MARY"}};

static int run_ready_room(SDL_Renderer *rd, SDL_Texture *tx, int headless, int frames, int clan, int *mx, int *my)
{
    int next = -1, f = 0, i, reg, cheat;
    smk *grid, *tbl = NULL, *door = NULL;   /* MECH LAB: the holotable clip, then the lab */
    smk *brief = NULL;        /* MISSION BRIEFING: the briefing-room clip in place, then the briefing */
    Uint64 blast = 0;
    int bdone = 0;
    Uint64 tlast = 0;
    int tdone = 0;
    Uint64 last = 0;
    reg_load();
    reg = reg_selected(clan);
    if (reg < 0) return 12;
    cheat = strncmp(g_reg[reg].name, MISSION_SELECT_PILOT, sizeof g_reg[reg].name) == 0;
    load_bg(clan == 1 ? 20 : 13);
    if (clan == 1) {
        if (headless || g_from_screen != 1) door = open_smk_held("AJFV8TRD");
        else {
            door = open_smk("AJFV8TRD");
            if (shell_door(rd, tx, door, 1, 108, 1) < 0) { smk_close(door); return -3; }
        }
    }
    const char *grid_loop = clan == 1 ? "AJFGRID2" : "AWOGRID2";
    grid = open_smk(clan == 1 ? "AJFGRID1" : "AWOGRID1");
    enum { GRID_LOOP, GRID_INTRO, GRID_CHANGE, GRID_HELD } grid_state = grid ? GRID_INTRO : GRID_LOOP;
    if (!grid) grid = open_smk(grid_loop);
    while (next == -1) {
        SDL_Event e;
        int hover = -1, trial = campaign_is_trial(clan, g_reg[reg].rank);
        if (!headless) {
            while (shell_poll(&e)) {
                if (e.type == SDL_EVENT_QUIT) { next = -3; break; }
                if (e.type == SDL_EVENT_MOUSE_MOTION) { *mx = e.motion.x; *my = e.motion.y; }
                if (menu_opens(&e)) { int r = global_menu(rd, tx, headless, *mx, *my); if (r != -1) next = r; continue; }   /* FUN_0003d980 / FUN_00037a50 -> 0x258e0 */
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                    int x = e.button.x, y = e.button.y;
                    for (i = 0; i < 4; i++) {
                        const rr_hs *h = &RR_HS[clan][i];
                        if (x < h->x0 || x > h->x1 || y < h->y0 || y > h->y1) continue;
                        if (i == 0) { next = 1; break; }
                        else if (i == 1) { if (trial) shell_message(rd, tx, headless, "Trial Protocol: X0769-Q|Keshik to determine appropriate|'Mech for trial.#Ok"); else if (!tbl) {
                            /* FUN_00037a50 case 1: the holotable clip "awo<pic>tbl" / "ajf<pic>tbl" for the star's 'Mech
                             * (0x3aad0; none: 7) at (305, 185) / (276, 164), flags 6, with the whoosh (DATABASE 0x64,
                             * volume 0x32); the room waits for the clip, stops the sound, then opens the lab */
                            char nm[16];
                            int pm;
                            star_load(clan);
                            pm = g_star[clan].slot[0].mech;
                            if (pm < 0 || pm >= 18) pm = 7;
                            snprintf(nm, sizeof nm, "%s%sTBL", clan == 1 ? "AJF" : "AWO", MECH_PIC[pm]);
                            for (pm = 3; nm[pm]; pm++) if (nm[pm] >= 'a' && nm[pm] <= 'z') nm[pm] = (char)(nm[pm] - 32);
                            g_lab_slot = 0;
                            shell_sound(0x64, 0x32);
                            if (!(tbl = open_smk(nm))) { shell_sound_stop(0x64); next = 9; }
                            else { clip_sound(tbl, headless); smk_next(tbl); tlast = SDL_GetTicks(); }   /* (and its own sound, as every clip) */
                        } }
                        else if (i == 2) { if (trial) shell_message(rd, tx, headless, "Your 'Mech has been|selected for you.|Prepare for Trial!#Ok"); else next = 13; }
                        else if (!brief) {
                            /* the briefing-room clip plays in the room at its place - awobrief (0x69, 0x64), ajfbrief (0x6b, 0x69) - in
                             * a free video slot (the grid keeps running), with its sound, and the briefing follows when it ends
                             * (MW2SHELL readyroom.cpp case 3). The port had played it full screen */
                            if ((brief = open_smk(clan == 1 ? "AJFBRIEF" : "AWOBRIEF"))) { clip_sound(brief, headless); smk_next(brief); blast = SDL_GetTicks(); bdone = 0; }
                            else next = 0;
                        }
                    }
                    if (cheat && next == -1)
                        for (i = 0; i < 16; i++) {
                            int cx = i < 8 ? 400 : 520, cy = 25 + 30 * (i % 8);
                            if (x >= cx && x <= cx + 119 && y >= cy && y <= cy + 24 && !brief) {   /* (goto briefing: the same clip) */
                                g_reg[reg].rank = i; reg_save(); star_reset_mission(clan, i);
                                if ((brief = open_smk(clan == 1 ? "AJFBRIEF" : "AWOBRIEF"))) { clip_sound(brief, headless); smk_next(brief); blast = SDL_GetTicks(); bdone = 0; }
                                else next = 0;
                            }
                        }
                }
            }
        }
        draw_bg();
        if (door) blit_smk(door, 1, 108);
        if (brief) {   /* The Mech Lab grid belongs in front of the briefing clip's surround. */
            Uint64 now = SDL_GetTicks();
            if (now - blast >= (Uint64)smk_frame_ms(brief)) {
                blast = now;
                if (bdone) { smk_close(brief); brief = NULL; next = 0; }
                else { int fi = smk_next(brief); if (fi < 0 || fi >= smk_frames(brief) - 1) bdone = 1; }
            }
            if (brief) blit_smk(brief, clan == 1 ? 0x6b : 0x69, clan == 1 ? 0x69 : 0x64);
        }
        if (grid) {
            Uint64 now = SDL_GetTicks();
            if (grid_state != GRID_HELD && (headless || now - last >= (Uint64)smk_frame_ms(grid) || f == 0)) {
                if (grid_state == GRID_CHANGE) {
                    smk *loop = open_smk(grid_loop);
                    if (loop) {
                        smk_close(grid);
                        grid = loop;
                        grid_state = GRID_LOOP;
                    } else grid_state = GRID_HELD;
                }
                if (grid_state != GRID_HELD) {
                    const int frame = smk_next(grid);
                    if (grid_state == GRID_INTRO && (frame < 0 || frame == smk_frames(grid) - 1))
                        grid_state = GRID_CHANGE;
                }
                last = now;
            }
            blit_smk(grid, clan == 1 ? 277 : 303, clan == 1 ? 341 : 329);
        }
        if (tbl) {   /* the holotable clip plays once; the lab opens when it ends */
            Uint64 now = SDL_GetTicks();
            if (now - tlast >= (Uint64)smk_frame_ms(tbl)) {
                tlast = now;
                if (tdone) { smk_close(tbl); tbl = NULL; clip_sound_stop(); shell_sound_stop(0x64); next = 9; }
                else { int fi = smk_next(tbl); if (fi < 0 || fi >= smk_frames(tbl) - 1) tdone = 1; }   /* the last frame shown once */
            }
            if (tbl) blit_smk(tbl, clan == 1 ? 276 : 305, clan == 1 ? 164 : 185);
        }
        for (i = 0; i < 4; i++) {
            const rr_hs *h = &RR_HS[clan][i];
            if (*mx >= h->x0 && *mx <= h->x1 && *my >= h->y0 && *my <= h->y1) hover = i;
        }
        if (hover >= 0) {
            const rr_hs *h = &RR_HS[clan][hover];
            const char *t = h->label;
            int lx2 = label_x(&t, h->lx);
            draw_text(&g_flabel, lx2, h->ly, t, (const uint8_t (*)[3])g_bg.pal, -1);
        }
        if (cheat)   /* "<~" labels: always shown */
            for (i = 0; i < 16; i++)
                draw_text(&g_flabel, (i < 8 ? 460 : 580) - text_width(&g_flabel, RR_CODENAME[clan][i]) / 2, 30 + 30 * (i % 8), RR_CODENAME[clan][i], (const uint8_t (*)[3])g_bg.pal, -1);
        f++;
        if (headless) { if (f >= frames) next = -2; }
        else {
            SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
            SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
            SDL_Delay(10);
        }
    }
    smk_close(door);
    smk_close(grid);
    if (tbl) smk_close(tbl);
    if (brief) smk_close(brief);
    clip_sound_stop();
    shell_sound_stop(0x64);
    if (!headless && clan == 1 && next == 1) {
        door = open_smk("AJFV8TRU");
        int result = shell_door(rd, tx, door, 1, 108, 1);
        smk_close(door);
        if (result < 0) return result;
    }
    return next;
}

static const screen_def *find_screen(int id, int clan)
{
    size_t i;
    for (i = 0; i < sizeof SCREENS / sizeof SCREENS[0]; i++)
        if (SCREENS[i].id == id && (SCREENS[i].clan < 0 || SCREENS[i].clan == clan)) return &SCREENS[i];
    return NULL;
}

/* ---- the game folder when none is found: the system's folder picker (port-only, no library) ---- */
#define PICK_PROMPT "Select your MechWarrior 2 game folder (MW2-game)"
#ifdef MW2_CLASSIC_MAC
int mw2_pick_folder(const char *title, char *out, size_t n);   /* Navigation Services (platform/carbon) */
int mw2_mac_option_down(void);   /* Option held (at launch: choose the game folder again) */
#endif
#if !defined(_WIN32) && !defined(MW2_CLASSIC_MAC)
/* one picker command through the shell: 1 a folder (out), 0 cancelled, -1 the picker is not available */
static int run_picker(const char *cmd, char *out, size_t n)
{
    char line[PORTCFG_PATH];
    size_t k;
    int st;
    FILE *f = popen(cmd, "r");
    if (!f) return -1;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    st = pclose(f);
    if (st == -1 || !WIFEXITED(st) || WEXITSTATUS(st) == 127 || WEXITSTATUS(st) == 255) return -1;   /* missing / no display */
    if (WEXITSTATUS(st) != 0) return 0;   /* Cancel */
    line[strcspn(line, "\r\n")] = 0;
    for (k = strlen(line); k > 1 && line[k - 1] == '/'; k--) line[k - 1] = 0;   /* osascript: "/path/MW2-game/" */
    if (!line[0]) return 0;
    snprintf(out, n, "%s", line);
    return 1;
}
#endif
static int pick_folder(char *out, size_t n)
{
#if defined(_WIN32) || defined(MW2_CLASSIC_MAC)
    return mw2_pick_folder(PICK_PROMPT, out, n);
#else
    static const char *const cmds[] = {
#ifdef __APPLE__
        "/usr/bin/osascript -e 'POSIX path of (choose folder with prompt \"" PICK_PROMPT "\")' 2>/dev/null",
#else
        "command -v zenity >/dev/null 2>&1 || exit 127; zenity --file-selection --directory --title='" PICK_PROMPT "' 2>/dev/null",
        "command -v kdialog >/dev/null 2>&1 || exit 127; kdialog --getexistingdirectory \"$HOME\" --title '" PICK_PROMPT "' 2>/dev/null",
#endif
    };
    size_t i;
    if (mw2_development_env("MW2_PICKER")) return run_picker(mw2_development_env("MW2_PICKER"), out, n);   /* tests: a command standing in for the picker */
    for (i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        int r = run_picker(cmds[i], out, n);
        if (r >= 0) return r;
    }
    return -1;
#endif
}
/* No game folder found: ask for it (a wrong pick is explained and asked again). 0 with c resolved to the chosen folder;
 * -1 cancelled or no picker. */
static int ask_game_folder(portcfg *c, const char *exe_dir)
{
    char pick[PORTCFG_PATH], game[PORTCFG_PATH], m[PORTCFG_PATH + 400];
    if (portcfg_translocated(exe_dir))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "MechWarrior 2",
            "MechWarrior 2 is still in the folder it was downloaded to, so macOS runs it from a temporary copy and it "
            "cannot see a game folder placed next to it.\n\n"
            "Click OK and choose your MW2-game folder - it is remembered, so you only do this once.\n\n"
            "Tip: move MechWarrior 2.app into your Applications folder (or any other folder) with Finder; after that it "
            "also finds an MW2-game folder placed next to it.", NULL);
    for (;;) {
        if (pick_folder(pick, sizeof pick) != 1) return -1;
        if (portcfg_game_in(pick, game, sizeof game)) break;
        fprintf(stderr, "MechWarrior 2: %s is not a game folder\n", pick);
        snprintf(m, sizeof m,
            "%s is not a MechWarrior 2 game folder.\n\n"
            "Choose the MW2-game folder itself (the one with install, cd, 3d ... inside - see FOLDER_SETUP.md), "
            "or the folder that holds it.", pick);
        if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "MechWarrior 2", m, NULL)) return -1;   /* no way to tell: stop */
    }
    c->game[0] = 0; c->install[0] = 0; c->cd[0] = 0; c->models[0] = 0; c->textures[0] = 0;
    snprintf(c->game, sizeof c->game, "%s", game);
    return portcfg_resolve(c, exe_dir, NULL);
}
/* remember a game folder in the per-user file (the file's other settings kept) */
static void remember_game(const char *game)
{
    portcfg raw;
    portcfg_load(NULL, &raw);
    snprintf(raw.game, sizeof raw.game, "%s", game);
    raw.install[0] = 0;
    portcfg_save(NULL, &raw);
}

#if defined(MW2_ONE_BINARY) && !defined(MW2_CLASSIC_MAC)
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(MW2_SDL2)
typedef struct {
    SDL_AtomicInt result;
    char *path;
    size_t size;
} disc_dialog;

static void SDLCALL disc_picked(void *userdata, const char *const *files, int filter)
{
    disc_dialog *dialog = userdata;
    int result = files ? 0 : -1;
    (void)filter;
    if (files && files[0]) {
        const int n = snprintf(dialog->path, dialog->size, "%s", files[0]);
        result = n > 0 && (size_t)n < dialog->size ? 1 : -1;
    }
    SDL_SetAtomicInt(&dialog->result, result);
}
#endif

static int pick_disc_image(char *path, size_t size)
{
#if defined(_WIN32)
    return mw2_pick_disc_image(path, size);
#elif defined(__APPLE__)
    return run_picker("/usr/bin/osascript -e 'POSIX path of (choose file with prompt "
                      "\"Select your MechWarrior 2 disc image\")' 2>/dev/null", path, size);
#else
    static const char *const commands[] = {
        "command -v zenity >/dev/null 2>&1 || exit 127; zenity --file-selection "
        "--file-filter='Disc images | *.cue *.CUE *.bin *.BIN *.iso *.ISO' --title='Select your MechWarrior 2 disc image' 2>/dev/null",
        "command -v kdialog >/dev/null 2>&1 || exit 127; kdialog --getopenfilename "
        "\"$HOME\" '*.cue *.CUE *.bin *.BIN *.iso *.ISO|Disc images' --title 'Select your MechWarrior 2 disc image' 2>/dev/null",
    };
    for (size_t i = 0; i < sizeof commands / sizeof *commands; i++) {
        const int result = run_picker(commands[i], path, size);
        if (result >= 0) return result;
    }
#ifndef MW2_SDL2
    const SDL_DialogFileFilter filter = {"Disc images", "cue;bin;iso"};
    const int video_running = SDL_WasInit(SDL_INIT_VIDEO) != 0;
    if (video_running || SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        disc_dialog dialog = {.path = path, .size = size};
        SDL_SetAtomicInt(&dialog.result, 2);
        SDL_ShowOpenFileDialog(disc_picked, &dialog, NULL, &filter, 1, NULL, false);
        int result;
        while ((result = SDL_GetAtomicInt(&dialog.result)) == 2) {
            SDL_PumpEvents();
            SDL_Delay(10);
        }
        if (!video_running) SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return result;
    }
#endif
    return -1;
#endif
}

static int setup_choice(const char *title, const char *message, const SDL_MessageBoxButtonData *buttons, int count)
{
    const SDL_MessageBoxData dialog = {
        .flags = SDL_MESSAGEBOX_INFORMATION, .title = title, .message = message,
        .numbuttons = count, .buttons = buttons
    };
    int choice = -1;
#ifdef MW2_SDL2
    if (SDL_ShowMessageBox(&dialog, &choice) != 0) return -2;
#else
    if (!SDL_ShowMessageBox(&dialog, &choice)) return -2;
#endif
    return choice;
}

static int setup_from_disc(portcfg *cfg, const char *exe_dir, const char *path, int headless)
{
    disc_import disc;
    const char *error = NULL;
    char *parent = NULL;
    char game[PORTCFG_PATH];
    int result = disc_import_open(&disc, path, &error);
    if (result == 0) {
        parent = SDL_GetPrefPath("mw2port", "Disc Imports");
        if (parent) result = disc_import_game(&disc, parent, game, &error);
        else { result = -1; error = "The per-user game data folder could not be opened."; }
    }
    SDL_free(parent);
    if (result != 0) {
        fprintf(stderr, "MechWarrior 2 disc import: %s\n", error);
        if (!headless) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Disc import", error, NULL);
        cdaudio_close(disc.audio);
        return -1;
    }

    int music = -1;
    if (disc.audio && !headless) {
        static const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Rip music"},
            {0, 2, "Play from image"},
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Skip music"}
        };
        music = setup_choice("MechWarrior 2 CD music",
                             "Copy the CD audio tracks as WAV files, or play them from this BIN/CUE.",
                             buttons, (int)(sizeof buttons / sizeof *buttons));
    }
    if (music == 1 && disc_import_music(&disc, game) != 0) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "CD music",
                                 "The music could not be copied. It will play from the disc image.", NULL);
        music = 2;
    }
    cdaudio_close(disc.audio);

    portcfg raw;
    portcfg_load(NULL, &raw);
    snprintf(raw.game, sizeof raw.game, "%s", game);
    raw.install[0] = raw.cd[0] = raw.music[0] = 0;
    raw.models[0] = raw.textures[0] = raw.skygnd[0] = raw.skygnd_fog[0] = 0;
    if (music == 2) snprintf(raw.music, sizeof raw.music, "%s", disc.cue);
    if (music == 0) snprintf(raw.music, sizeof raw.music, "off");
    raw.renderer = PORTCFG_ED_DOS;
    *cfg = raw;
    if (portcfg_resolve(cfg, exe_dir, NULL) != 0) return -1;
    if (portcfg_save(NULL, &raw) != 0 && !headless)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "MechWarrior 2",
                                 "The game data was imported, but the game could not remember its folder.", NULL);
    return 0;
}

static int ask_game_source(portcfg *cfg, const char *exe_dir)
{
    static const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Import disc image"},
        {0, 2, "Choose game folder"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"}
    };
    for (;;) {
        const int choice = setup_choice("MechWarrior 2 setup",
                                        "Select a BIN/CUE or ISO of your MechWarrior 2 DOS CD, or choose an existing game folder.",
                                        buttons, (int)(sizeof buttons / sizeof *buttons));
        if (choice == 2 || choice == -2) {
            if (ask_game_folder(cfg, exe_dir) != 0) return -1;
            remember_game(cfg->game);
            return 0;
        }
        if (choice != 1) return 1;
        char path[PORTCFG_PATH];
        const int picked = pick_disc_image(path, sizeof path);
        if (picked == 1 && setup_from_disc(cfg, exe_dir, path, 0) == 0) return 0;
        if (picked < 0) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "MechWarrior 2 setup",
                                                 "The file picker could not open. You can also pass the image path to mw2.",
                                                 NULL);
    }
}
#endif

#ifdef MW2_ONE_BINARY
int glview_main(int argc, char **argv);
#endif
int main(int argc, char **argv)
{
    int exit_status = 0;
    SDL_Window *win = NULL;
    SDL_Renderer *rd = NULL;
    SDL_Texture *tx = NULL;
    const char *shot = mw2_development_env("MW2_SHELL_SHOT");
    int headless = shot != NULL, frames = mw2_development_env("MW2_SHELL_FRAMES") ? atoi(mw2_development_env("MW2_SHELL_FRAMES")) : 30;
    int screen = mw2_development_env("MW2_SHELL_SCREEN") ? atoi(mw2_development_env("MW2_SHELL_SCREEN")) : 8, clan = mw2_development_env("MW2_SHELL_CLAN") ? atoi(mw2_development_env("MW2_SHELL_CLAN")) : 2, running = 1, mx = -1, my = -1;
#ifdef MW2_ONE_BINARY
    if (argc >= 2 && strcmp(argv[1], "--sim") == 0) return glview_main(argc - 1, argv + 1);   /* the simulation */
    snprintf(g_exe_path, sizeof g_exe_path, "%s", argv[0]);
    if (!strchr(argv[0], '/')) { const char *bp = SDL_GetBasePath(); snprintf(g_exe_path, sizeof g_exe_path, "%s%s", bp ? bp : "./", argv[0]); }
#ifdef _WIN32
    mw2_exe_path(g_exe_path, sizeof g_exe_path);   /* argv[0] may be relative, or lack .exe */
#endif
#endif
    char p[700];
    {   /* the configuration: the per-user file; the game folder from the command line or found and remembered */
        const char *bp = SDL_GetBasePath();
        int had_game, picked = 0;
        snprintf(g_exe_dir, sizeof g_exe_dir, "%s", bp ? bp : "./");
        portcfg_load(NULL, &g_cfg);
        had_game = g_cfg.game[0] || g_cfg.install[0];
        if (argc < 2 && g_cfg.game[0] && !portcfg_is_game_dir(g_cfg.game)) {   /* the remembered folder is gone: look again */
            fprintf(stderr, "MechWarrior 2: the remembered game folder %s is gone\n", g_cfg.game);
            g_cfg.game[0] = 0;
            had_game = g_cfg.install[0] != 0;
        }
        if (argc >= 2) { g_cfg.game[0] = 0; g_cfg.install[0] = 0; g_cfg.cd[0] = 0; g_cfg.models[0] = 0; g_cfg.textures[0] = 0; }   /* this run: as given */
#if defined(MW2_ONE_BINARY) && !defined(MW2_CLASSIC_MAC)
        if (argc >= 2 && disc_import_path(argv[1])) {
            if (setup_from_disc(&g_cfg, g_exe_dir, argv[1], headless) != 0) return 2;
            picked = 1;
        }
#endif
#ifdef MW2_CLASSIC_MAC
        if (!headless && mw2_mac_option_down()) {   /* Option held while launching: choose the game folder again */
            if (ask_game_folder(&g_cfg, g_exe_dir) == 0) { picked = 1; remember_game(g_cfg.game); }
        }
#endif
        if (!picked && portcfg_resolve(&g_cfg, g_exe_dir, argc >= 2 ? argv[1] : NULL) != 0) {
#if defined(MW2_ONE_BINARY) && !defined(MW2_CLASSIC_MAC)
            if (!headless) {
                const int setup = ask_game_source(&g_cfg, g_exe_dir);
                if (setup > 0) return 0;
                picked = setup == 0;
            }
#else
            if (!headless && ask_game_folder(&g_cfg, g_exe_dir) == 0) { picked = 1; remember_game(g_cfg.game); }
#endif
        }
        if (!picked && !g_cfg.install[0]) {
            fprintf(stderr,
                "MechWarrior 2: no game folder found.\n"
                "Run:  mw2 <folder>\n"
                "where <folder> is either the game folder (with install/, cd/, music/, ultrasnd/, 3d/ inside)\n"
                "or a complete MechWarrior 2 DOS install. It is remembered in %s.\n", portcfg_file());
            if (!headless) {   /* started from Explorer / Finder / a desktop there is no console to read that in */
                char m[1400];
#ifdef _WIN32
                snprintf(m, sizeof m,
                    "No game folder found.\n\n"
                    "Put your MW2-game folder (with install, cd, 3d ... inside - see FOLDER_SETUP.md) next to mw2.exe, "
                    "or in your user folder (%s\\MW2-game), or drag the folder onto mw2.exe.\n\n"
                    "It is remembered after the first run (%s).", getenv("USERPROFILE") ? getenv("USERPROFILE") : "", portcfg_file());
#elif defined(__APPLE__)
                snprintf(m, sizeof m,
                    "No game folder found.\n\n"
                    "Put your MW2-game folder (with install, cd, 3d ... inside - see FOLDER_SETUP.md) next to "
                    "MechWarrior 2.app, or in your home folder (%s/MW2-game), and open the app again - or choose the "
                    "folder when the app asks for it.\n\n"
                    "It is remembered after the first run (%s).", getenv("HOME") ? getenv("HOME") : "~", portcfg_file());
#else
                snprintf(m, sizeof m,
                    "No game folder found.\n\n"
                    "Put your MW2-game folder (with install, cd, 3d ... inside - see FOLDER_SETUP.md) next to mw2, "
                    "or in your home folder (%s/MW2-game), or run  mw2 /path/to/MW2-game  once "
                    "(installing zenity or kdialog lets the game ask for the folder instead).\n\n"
                    "It is remembered after the first run (%s).", getenv("HOME") ? getenv("HOME") : "~", portcfg_file());
#endif
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 2", m, NULL);
            }
            return 2;
        }
        if (!picked && !had_game && argc < 2) remember_game(g_cfg.game);   /* found on its own: remember the root */
        if (!picked && argc >= 2 && !getenv("MW2_CONFIG") && portcfg_is_game_dir(argv[1])) {   /* given: remember it too */
            portcfg keep = g_cfg;
            portcfg_load(NULL, &g_cfg);
            snprintf(g_cfg.game, sizeof g_cfg.game, "%s", keep.game[0] ? keep.game : keep.install);
            g_cfg.install[0] = 0;
            portcfg_save(NULL, &g_cfg);
            g_cfg = keep;
        }
        snprintf(g_dir, sizeof g_dir, "%s", g_cfg.install);
        dp_clear_roots();
        dp_add_root(g_cfg.install);   /* settings, pilots, saves: first (and where writes go) */
        dp_add_disc_roots(g_cfg.cd);
    }
    snprintf(p, sizeof p, "%s", gpath("DATABASE.MW2"));
    if (shelldb_open(p, &g_db)) {
        fprintf(stderr, "cannot open %s\n", p);
#ifdef _WIN32
        { char m[1200]; snprintf(m, sizeof m, "Cannot open %s\n\nThe game folder is missing the original CD's files - see FOLDER_SETUP.md.", p);
          SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 2", m, NULL); }
#endif
        return 1;
    }
    g_flabel.len = shelldb_entry(&g_db, 27, &g_flabel.d);
    g_flist.len = shelldb_entry(&g_db, 25, &g_flist.d);
    g_fthin.len = shelldb_entry(&g_db, 31, &g_fthin.d);   /* the Mech Lab panels */
    g_fhead.len = shelldb_entry(&g_db, 30, &g_fhead.d);   /* the Mech Lab header */
    g_fbig.len = shelldb_entry(&g_db, 29, &g_fbig.d);     /* the roster's values */
    g_f26.len = shelldb_entry(&g_db, 26, &g_f26.d);       /* shell font 0x1b (DAT_00091174): The Keshik's headings */
    g_f28.len = shelldb_entry(&g_db, 27, &g_f28.d);       /* shell font 0x1c (DAT_00091178) */
    if (mw2_development_env("MW2_SHELL_MOUSE")) sscanf(mw2_development_env("MW2_SHELL_MOUSE"), "%d,%d", &mx, &my);
    if (mw2_development_env("MW2_STAR_PRM")) {   /* TEST ONLY: the star record in <dir>/MW2PRM.CFG - load, print, save with formation + 1, reload */
        int k, pass;
        snprintf(g_dir, sizeof g_dir, "%s", mw2_development_env("MW2_STAR_PRM"));
        for (pass = 0; pass < 2; pass++) {
            star_load(0);
            printf("star formation %d size %d", g_star[0].formation, g_star[0].size);
            for (k = 0; k < 3; k++) printf(" | %d %s %s", g_star[0].slot[k].mech, g_star[0].slot[k].loadout, g_star[0].slot[k].pilot);
            printf("\n");
            if (!pass) { g_star[0].formation = (g_star[0].formation + 1) % 6; star_save(0); }
        }
        return 0;
    }
    if (mw2_development_env("MW2_LAB_MASSES")) {   /* tests: every stock design's mass as the CUSTOMIZE panel computes it */
        char err[256];
        prj_archive *a = prj_open(gpath("MW2.PRJ"), err, sizeof err);
        int t = a ? prj_find_type(a, "MEK") : -1, n = t >= 0 ? prj_symbol_count(a, t) : 0, i2, over = 0, cnt = 0;
        for (i2 = 0; i2 < n; i2++) {
            const char *nm = prj_symbol_name(a, t, i2);
            mek_def d;
            mek_mass mm;
            if (!strstr(nm, "STD") || mek_load(a, nm, &d) != 0) continue;
            if (!strncmp(nm, "DOR", 3) || !strncmp(nm, "ELE", 3) || !strncmp(nm, "TAR", 3) || !strncmp(nm, "TCK", 3) || !strncmp(nm, "TUR", 3)) continue;   /* dropship, Elemental, vehicles */
            ed_init(&g_lab_test, &d); ed_masses(&g_lab_test, &mm); cnt++;
            if (mw2_development_env("MW2_LAB_ENDO") && !ed_endo(&g_lab_test)) {   /* tests: Std -> Endo as the Internal page's Type entry, slots unassigned */
                mek_mass m2;
                int q;
                for (q = 0; q < 7; q++) ed_pool_add(&g_lab_test, (uint16_t)(8001 + q), 1);
                ed_masses(&g_lab_test, &m2);
                printf("%-9s endo: internal %.2f -> %.2f, used %.2f -> %.2f\n", nm, mm.internal, m2.internal, mm.used, m2.used);
            }
            if (mm.used > d.tonnage + 1e-9) over++;
            printf("%-9s %3u t used %6.2f %s%s\n", nm, d.tonnage, mm.used, mm.dbl ? "DHS" : "SHS", mm.used > d.tonnage + 1e-9 ? "  OVER" : "");
        }
        printf("%d designs, %d over their tonnage\n", cnt, over);
        return over != 0;
    }
    mw2_sdl_release_logging();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) && !SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    g_sfx = sfx_create(NULL, 0);
    {
        uint8_t levels[16] = {0};
        FILE *f = fopen(gpath("MW2SND.CFG"), "rb");
        if (f) {
            if (fread(levels, 1, sizeof levels, f) == sizeof levels) menu_audio_levels(levels);
            fclose(f);
        }
    }
    music_device_open(g_cfg.menu_music, 1);
    if (!headless) {
        portcfg pc;
        SDL_WindowFlags wf = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;   /* real pixels on a Retina display (macOS;
                                         * Windows / X11 have them anyway): the menus' whole-pixel scale and text, the movie looks */
        SDL_PropertiesID wp = SDL_CreateProperties();
        portcfg_load(g_dir, &pc);
        if (pc.mode == 0) wf |= SDL_WINDOW_FULLSCREEN;   /* native fullscreen (default; SDL3: the desktop's mode); the 640x480 art letterboxed */
        else if (pc.mode == 2) wf |= SDL_WINDOW_FULLSCREEN;   /* the shell's art is 640x480: the desktop mode serves it */
        SDL_SetStringProperty(wp, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "MechWarrior 2");
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED);
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED);
#ifdef MW2_CLASSIC_MAC   /* fullscreen switches the display to the window's size: the art's own 640 x 480 */
        wf |= SDL_WINDOW_FULLSCREEN;
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, W);
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, H);
#else
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, W * 2);
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, H * 2);
#endif
        SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, (Sint64)wf);
        win = g_win = SDL_CreateWindowWithProperties(wp);
        SDL_DestroyProperties(wp);
        /* port: text input off - on macOS it passes the keys through the input method (the press-and-hold accent
         * picker); SDL2 started it with the video, SDL3 only when asked. Only the roster's pilot name turns it on, while
         * it is typed (run_roster) */
        if (win) SDL_StopTextInput(win);
        /* the menus through the same GPU interface as the simulation (mw2port.cfg gpu=, rb.h): SDL's Direct3D 12 or Vulkan
         * renderer on Windows, Vulkan on Linux, Metal on macOS - the other one, then SDL's software renderer, if it can't start */
        SDL_SetHint(SDL_HINT_RENDER_DRIVER,
#if defined(MW2_RB_GL12)   /* the legacy build (no SDL_GPU): SDL's OpenGL renderer (OpenGL 1.1), else its software one */
                    "opengl,software"
#elif defined(_WIN32)
                    pc.gpu == PORTCFG_GPU_VULKAN ? "vulkan,direct3d12,software" : "direct3d12,vulkan,software"
#elif defined(__APPLE__)
                    "metal,software"
#else
                    "vulkan,software"
#endif
                    );
        rd = win ? SDL_CreateRenderer(win, NULL) : NULL;
#ifdef MW2_CLASSIC_MAC
        /* The Classic shell paces its own redraws. Avoid blocking input on buffer swaps. */
        if (rd) SDL_SetRenderVSync(rd, 0);
#else
        if (rd) SDL_SetRenderVSync(rd, 1);
#endif
        if (MW2_DEVELOPMENT_LOGS) fprintf(stderr, "mw2: menus drawn with SDL's %s renderer\n", rd ? SDL_GetRendererName(rd) : "(no)");
        tx = rd ? SDL_CreateTexture(rd, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, W, H) : NULL;
        g_rd = rd; g_tx = tx;
#ifdef MW2_CLASSIC_MAC
        if (!tx) {
            char problem[320];
            snprintf(problem, sizeof problem, "Could not start the Classic OpenGL menu.\n%s", SDL_GetError());
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 2", problem, NULL);
            exit_status = 1;
            running = 0;
        }
#endif
#ifdef MW2_CLASSIC_MAC
        const int smooth_text = 0;
#else
        const int smooth_text = getenv("MW2_TEXT_SMOOTH") != NULL;
#endif
        if (rd && !smooth_text) {
            /* the Win9x look: the 640 x 480 screen as large as the window allows at 4:3, centred, sharp (SHELL_SCALEMODE).
             * It was scaled by whole pixels only, which left black bars on all four sides wherever the height is not a
             * multiple of 480 (1920 x 1080: 1280 x 960 - user report) */
            SDL_SetTextureScaleMode(tx, SHELL_SCALEMODE);
            SDL_SetRenderLogicalPresentation(rd, W, H, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        } else if (rd) {   /* the artwork smoothly scaled (SDL2's RENDER_SCALE_QUALITY 1), letterboxed */
            SDL_SetTextureScaleMode(tx, SDL_SCALEMODE_LINEAR);
            SDL_SetRenderLogicalPresentation(rd, W, H, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        }
#ifndef MW2_CLASSIC_MAC
        g_text_hires = rd != NULL;
        { const char *bp = SDL_GetBasePath(); ttext_init(bp); }
#endif
    }
#ifdef MW2_CLASSIC_MAC
    if (exit_status) goto cleanup;
#endif
    const char *lab_design = mw2_development_env("MW2_SHELL_LAB_EDIT");
    if (lab_design) {   /* tests: open the editor on a specified design */
        const int mech = mech_index_of(lab_design);
        char saved[16] = "";
        if (mech >= 0)
            run_customize(rd, tx, 1, mw2_development_env("MW2_SHELL_FRAMES") ? atoi(mw2_development_env("MW2_SHELL_FRAMES")) : 3, 0, mech, lab_design, saved);
        { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } }
        running = 0;
    }
    if (mw2_development_env("MW2_SHELL_TW")) {   /* tests: text widths in fonts 26, 27, 29, 30 */
        int e2;
        for (e2 = 24; e2 < 32; e2++) {
            font fo;
            fo.len = shelldb_entry(&g_db, e2, &fo.d);
            if (fo.len > 32 && fo.d[0] == '1' && fo.d[1] == '.') printf("font %d: '%s' %d px, height %d\n", e2, mw2_development_env("MW2_SHELL_TW"), text_width(&fo, mw2_development_env("MW2_SHELL_TW")), fo.d[8]);
            free(fo.d);
        }
        running = 0;
    }
    if (mw2_development_env("MW2_SHELL_GLYPHS")) {   /* tests: font 31's codes 1-31 */
        int c2;
        load_bg(14); draw_bg();
        for (c2 = 1; c2 < 32; c2++) { char t[8]; snprintf(t, sizeof t, "%c", c2); raster_text(&g_fthin, 20 + (c2 % 16) * 30, 100 + (c2 / 16) * 40, t, (const uint8_t (*)[3])g_bg.pal, -1); snprintf(t, sizeof t, "%d", c2); raster_text(&g_fthin, 20 + (c2 % 16) * 30, 115 + (c2 / 16) * 40, t, (const uint8_t (*)[3])g_bg.pal, 6); }
        { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } }
        running = 0;
    }
    if (mw2_development_env("MW2_SHELL_FONTTEST")) {   /* tests: every font entry, on the Mech Lab background */
        int e2, y = 10;
        load_bg(14); draw_bg();
        for (e2 = 0; e2 < 40 && y < 470; e2++) {
            font fo;
            char lbl[80];
            fo.len = shelldb_entry(&g_db, e2, &fo.d);
            if (fo.len < 32 || fo.d[0] != '1' || fo.d[1] != '.') { free(fo.d); continue; }
            snprintf(lbl, sizeof lbl, "%d: Pulse Laser (Large) #1  Engine 9.50 T", e2);
            raster_text(&fo, 10, y, lbl, (const uint8_t (*)[3])g_bg.pal, -1);
            y += fo.d[8] + 6;
            free(fo.d);
        }
        { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } }
        running = 0;
    }
    if (mw2_development_env("MW2_SHELL_CV_LIVE") && rd) combat_variables(rd, tx, 0);
    if (mw2_development_env("MW2_SHELL_MENU_LIVE") && rd) {
        load_bg(g_bg_entry < 0 ? 0 : g_bg_entry);
        if (atoi(mw2_development_env("MW2_SHELL_MENU_LIVE")) == 2) {   /* tests: a screen's text crossing the panel (the briefing's) */
            int k;
            for (k = 0; k < 6; k++) draw_text(&g_flabel, 100, 140 + 40 * k, "THE FALCON'S POWERFUL ASSAULT CLUSTER HAS PUSHED FAR", (const uint8_t (*)[3])g_bg.pal, -1);
            tt_text(120, 330, "TrueType line crossing the menu panel here", 0);
        }
        global_menu(rd, tx, 0, mx, my);
    }   /* tests: the menu through the renderer (with MW2_SHELL_GRAB) */
#ifndef MW2_CLASSIC_MAC
    if (!g_text_hires) { const char *bp = SDL_GetBasePath(); ttext_init(bp); }
#endif
    if (mw2_development_env("MW2_SHELL_CV")) { combat_variables(rd, tx, 1); { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } } running = 0; }   /* tests */
    if (mw2_development_env("MW2_SHELL_HOH")) { reg_load(); hall_of_honor(rd, tx, 1); { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } } running = 0; }   /* tests */
    if (mw2_development_env("MW2_LOADING_SHOT")) { loading_screen(0); running = 0; }   /* tests */
    if (mw2_development_env("MW2_SHELL_MOVIE")) {   /* TEST ONLY: a cinematic decoded headless (MW2_SHELL_MOVIE_FRAME frames), its 640x480
                                        * frame -> MW2_SHELL_SHOT (and MW2_SHELL_MOVIE_SHOT / _RAW, play_cinematic) */
        play_cinematic(rd, tx, mw2_development_env("MW2_SHELL_MOVIE"), 1);
        if (shot) { FILE *o = fopen(shot, "wb"); if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); } }
        running = 0;
    }
    /* the opening movie (main 0x36700: "mintro" unless started as "mw2 sim" - the return from a mission) */
    if (running && rd && !shot && !mw2_development_env("MW2_NO_INTRO") && !(argc > 1 && strcasecmp(argv[argc - 1], "sim") == 0))
        play_cinematic(rd, tx, "MINTRO", 0);
    if (screen != 8 && clan >= 0 && clan <= 1) { reg_load(); g_reg_session = reg_selected(clan) >= 0; }   /* started elsewhere (the
                                         * return from a mission, tests): the pilot on file stands, as the original's restored state */
    while (running && screen != -3) {
        const screen_def *sd = find_screen(screen, clan);
        {   /* the screen we came from (the Mech Lab's ACCEPT MECH returns there - FUN_000339e0 case 7: EBX) */
            static int cur = -99;
            if (screen != cur) { g_from_screen = cur == -99 && mw2_development_env("MW2_SHELL_FROM") ? atoi(mw2_development_env("MW2_SHELL_FROM")) : cur; cur = screen; }   /* tests: MW2_SHELL_FROM = the screen before the first */
        }
        smk *ov = NULL, *xov[8] = {0}, *doors[2] = {0};
        Uint64 xlast[8] = {0};
        Uint64 door_last[2] = {0}, door_until = 0;
        const char *pending_video = NULL;
        smk *holo = NULL;   /* a hall clip played in place before changing rooms */
        int holo_x = 0, holo_y = 0, holo_next = -1, holo_clan = clan, holo_frame = -1;
        Uint64 holo_last = 0;
        int next = -1, nclan = clan, f = 0, amb_entry = -1;
        Uint64 title_started = 0;
        int pilot_announcement = 0;
        const shell_snd *title_intro = NULL;
        Uint64 last = SDL_GetTicks();
        apply_music(screen, clan);   /* main 0x36700 applies the screen's music first - the cinematic screens 15 / 16 stop it */
        if (screen == 16) {   /* the ending (mend / mend2), then the clan hall */
            play_cinematic(rd, tx, clan == 1 ? "MEND2" : "MEND", headless);
            screen = 1;
            continue;
        }
        if (screen == 15) {   /* clan landing cinematic, then the clan hall (screen 1) */
            play_cinematic(rd, tx, clan == 1 ? "MJFLAND" : "MWOLAND", headless);
            screen = 1;
            continue;
        }
        if (screen == 11 && clan >= 0 && clan <= 1) {   /* the hall's READY ROOM once all 16 missions are won */
            int rg;
            reg_load();
            rg = reg_selected(clan);
            if (rg >= 0 && g_reg[rg].rank >= 16) {
                load_bg(clan == 1 ? 17 : 10); draw_bg();
                shell_message(rd, tx, headless, "This pilot has|already won the game.#Finale");
                screen = 16;
                continue;
            }
        }
        if (screen == 11 && clan >= 0 && clan <= 1 && (g_from_screen == 1 || g_from_screen == 3)) {   /* 0x36700 case 0xb: from
                                                                                                   * the hall / debriefing the star is the mission's own */
            int rg;
            reg_load();
            rg = reg_selected(clan);
            if (rg >= 0) star_reset_mission(clan, g_reg[rg].rank);
        }
        if (screen == 1 && clan >= 0 && clan <= 1 && g_from_screen == 12) {   /* main 0x36700 case 1 from the roster (12):
                                                                               * FUN_0003ab50(0, 0, 3, 1, 100) and the pilot's
                                                                               * name into record 0x840dc slot 0 (0x370ba) */
            int rg;
            reg_load();
            rg = reg_selected(clan);
            if (rg >= 0) prm_player_name(g_reg[rg].name);
        }
        if (screen == 8) g_reg_session = 0;   /* main 0x36700 case 8 (0x37048) */
        if (screen == 1 && clan >= 0 && clan <= 1) {   /* not registered this session (or no pilot): registration clip, then the roster */
            reg_load();
            if ((!g_reg_session || reg_selected(clan) < 0) && !mw2_development_env("MW2_SHELL_NOREG")) {
                play_cinematic(rd, tx, clan == 1 ? "AJFRGSTR" : "AWORGSTR", headless);
                screen = 12;
            }
        }
        if (screen == 5 && clan >= 0 && clan <= 1) {   /* the Archive Holoprojector */
            int r = run_archive(rd, tx, headless, frames, clan, &mx, &my);
            if (r == -2) {
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else screen = r;
            continue;
        }
        if (screen == 14 && clan >= 0 && clan <= 1) {   /* Cadet Training */
            int r = run_cadet_training(rd, tx, headless, frames, clan, &mx, &my);
            if (r == -2) {
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else screen = r;
            continue;
        }
        if ((screen == 13 || screen == 9) && clan >= 0 && clan <= 3) {   /* Star Configuration; the Mech Lab (2 / 3: Instant Action) */
            int r = screen == 13 ? run_star_config(rd, tx, headless, frames, clan, &mx, &my)
                                 : (star_load(clan), run_mech_lab(rd, tx, headless, frames, clan, g_lab_slot, &mx, &my));
            if (r == -2) {
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else { screen = r; if (screen == 7) clan = 2; }
            continue;
        }
        if (screen == 3 && clan >= 0 && clan <= 1) {   /* the debriefing */
            int r = run_debrief(rd, tx, headless, frames, clan, &mx, &my);
            if (r == -2) {
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else screen = r;
            continue;
        }
        if ((screen == 11 || screen == 0) && clan >= 0 && clan <= 1) {   /* the Ready Room; the briefing */
            int r = screen == 11 ? run_ready_room(rd, tx, headless, frames, clan, &mx, &my) : run_briefing(rd, tx, headless, frames, clan, &mx, &my);
            if (r == -2) {
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else screen = r;
            continue;
        }
        if (screen == 12 && clan >= 0 && clan <= 1) {
            int r;
            g_reg_session = 0;   /* 0x38425 */
            r = run_roster(rd, tx, headless, frames, clan, &mx, &my);
            if (r >= 0 && r != 8) { reg_load(); g_reg_session = reg_selected(clan) >= 0; }   /* 0x385f1: a pilot taken */
            if (r == -2) {
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else { screen = r; if (r == 8) clan = 2; }
            continue;
        }
        if (screen == 7) {
            int r = run_instant_action(rd, tx, headless, frames, &mx, &my);
            if (r == -2) {   /* headless capture finished */
                FILE *o = fopen(shot, "wb");
                if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                running = 0;
            } else if (r == -3) running = 0;
            else { screen = r; clan = (r == 9 || r == 13) ? g_ia_ctx : 2; }
            continue;
        }
        load_bg(sd ? (sd->bg >= 0 ? sd->bg : (clan == 1 ? 17 : 10)) : (clan == 1 ? 17 : 10));   /* rooms not built: the hall's */
        if (sd && sd->smk) ov = open_smk(sd->smk);
        if (sd) { int q; for (q = 0; q < sd->nov && q < 8; q++) xov[q] = open_smk(sd->ov[q].name); }
        {   /* the main menu (Windows 95 MW2SHELL.DLL 0x10005200): "MechWarrior 2... choose your clan" (DATABASE 0x68, only in
             * that edition's DATABASE.MW2) at volume 0x78, and the 0x4a loop only once it has ended (the 0x404 handler
             * 0x10005342: 0x1002561e not playing); without 0x68 the loop starts at once, as the DOS shell's (0x2a410) */
            const shell_snd *intro = sd && sd->id == 8 ? shell_sound_load(0x68) : NULL;
            if (intro && !headless && shell_speech(0x68, 0x78) == 0) {
                play_ambient(-1);
                title_intro = intro;
                amb_entry = sd->ambient;
            } else if (sd && sd->id == 8 && !intro) {
                play_ambient_vol(sd->ambient, 5);
                title_started = SDL_GetTicks() + 1;
            } else play_ambient_vol(sd ? sd->ambient : -1, sd && sd->id == 1 ? 0x32 : 0x1e);
        }
        if (sd && sd->id == 1) { int q; for (q = 0; q < sd->nov && q < 8; q++) if (xov[q] && clip_sound_loop(xov[q], headless)) break; }   /* (the Falcon hall's ball) */
        if (sd && sd->id == 1 && !headless) {
            /* DOS 0x1ddba: left from training, right from the ready room, both from the roster. */
            if (clan == 1) {
                if (g_from_screen == 14 || g_from_screen == 12) doors[0] = open_smk("AJF8ORL1");
                if (g_from_screen == 11 || g_from_screen == 12) doors[1] = open_smk("AJF8ORR1");
                if (doors[0] || doors[1]) {
                    Uint64 start = SDL_GetTicks();
                    clip_sound(doors[0] ? doors[0] : doors[1], 0);   /* the two tracks are identical */
                    for (int q = 0; q < 2; q++) if (doors[q]) {
                        Uint64 end = start + (Uint64)ceil(smk_frame_ms(doors[q]) * smk_frames(doors[q]));
                        if (end > door_until) door_until = end;
                    }
                }
            }
            /* Windows 95 0x10004b61 waits for the Falcon doors before the training line. */
            if (g_new_pilot && door_until) pilot_announcement = 1;
            else if (g_new_pilot) shell_speech(0x69, 0x7f);
        }
        if (sd && sd->id == 1) g_new_pilot = 0;
#ifdef MW2_CLASSIC_MAC
        int redraw = 1;
#endif
        while (next == -1 && running) {
            SDL_Event e;
            int i, hover = -1;
            Uint64 audio_now = SDL_GetTicks();
            if (title_intro && !sfx_pcm_playing(g_sfx, title_intro->pcm)) {
                title_intro = NULL;
                play_ambient(amb_entry);
            }
            if (title_started && audio_now >= title_started) title_fade(audio_now - title_started + 1);
            if (door_until && audio_now >= door_until) {
                for (int q = 0; q < 2; q++) { smk_close(doors[q]); doors[q] = NULL; }
                door_until = 0;
                if (pilot_announcement) { pilot_announcement = 0; shell_speech(0x69, 0x7f); }
#ifdef MW2_CLASSIC_MAC
                redraw = 1;
#endif
            }
            if (!headless) {
                while (shell_poll(&e)) {
#ifdef MW2_CLASSIC_MAC
                    redraw = 1;
#endif
                    if (e.type == SDL_EVENT_QUIT) running = 0;
                    if (e.type == SDL_EVENT_MOUSE_MOTION) { mx = e.motion.x; my = e.motion.y; }
                    if (menu_opens(&e)) {   /* the global menu (FUN_000258e0: the title 0x2a410, the clan hall 0x1dbe0, ...) */
                        int r = global_menu(rd, tx, headless, mx, my);
                        if (r == -3) running = 0;
                        else if (r >= 0) { next = r; nclan = 2; }
                        continue;
                    }
                    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                        int bx = e.button.x, by = e.button.y;
                        if (sd) {
                            for (i = 0; i < sd->nhs; i++)
                                if (bx >= sd->hs[i].x0 && bx <= sd->hs[i].x1 && by >= sd->hs[i].y0 && by <= sd->hs[i].y1) {
                                    if (sd->hs[i].next == -3) {   /* the title's EXIT (0x2a410 case 3): the dialog, No by default */
                                        if (shell_dialog(rd, tx, headless, "Embrace cowardice?#Yes|No", 1) == 0) running = 0;
                                    }
                                    else {
                                        if (holo || door_until) break;
                                        int destination = sd->hs[i].next;
                                        if (sd->id == 1 && clan == 1 && (destination == 14 || destination == 11)) {
                                            /* DOS 0x1de6a / 0x1df82 plays the door before changing rooms. */
                                            holo = open_smk(destination == 14 ? "AJF8TORL" : "AJF8TORR");
                                            if (holo) {
                                                holo_x = destination == 14 ? 0 : 404;
                                                holo_y = 0; holo_next = destination; holo_clan = clan;
                                                clip_sound(holo, 0);
                                                break;
                                            }
                                        }
                                        if (sd->id == 1 && sd->hs[i].next == 5) shell_sound(0x67, 0x32);   /* the hall's holoprojector (FUN_0001dbe0 case 1, 0x9169c) */
                                        if (sd->id == 1 && sd->hs[i].next == 5 && sd->hs[i].video && !headless && (holo = open_smk(sd->hs[i].video))) {
                                            /* the holoprojector clip plays IN the hall, in the archive table's slot 1 at its place -
                                             * awoholop (0x14c, 0xe8), ajfholop (0xd1, 0xca) - with the ball's slot 0 closed, and
                                             * the Archive follows when it ends (MW2SHELL 0x1001445c: PlayVideo(1, ..., 2), then the
                                             * exit message once IsVideoPlaying is false). The port had played it full screen */
                                            holo_x = sd->hs[i].clan == 1 ? 0xd1 : 0x14c; holo_y = sd->hs[i].clan == 1 ? 0xca : 0xe8;
                                            holo_next = sd->hs[i].next; holo_clan = sd->hs[i].clan; holo_last = 0;
                                            play_ambient(-1);   /* the hall's ambience stops (0x1001445c case 1) */
                                            clip_sound(holo, headless);   /* the clip's own sound: the holoprojector's chime (LoadVideoFile
                                                                           * 0x1001703b gives every clip with a sound track its sound) */
                                            if (sd->nov > 0 && xov[0]) { smk_close(xov[0]); xov[0] = NULL; }
                                            if (sd->nov > 1 && xov[1]) { smk_close(xov[1]); xov[1] = NULL; }
                                            break;
                                        }
                                        next = sd->hs[i].next; nclan = sd->hs[i].clan; pending_video = sd->hs[i].video;
                                    }
                                }
                        }
                    }
                }
            }
#ifdef MW2_CLASSIC_MAC
            audio_now = SDL_GetTicks();
            SDL_Rect area = {0};
            int full_redraw = redraw;
            if (!headless && !full_redraw) {
                Uint64 now = audio_now;
                if (ov && now - last >= (Uint64)smk_frame_ms(ov))
                    include_smk_rect(&area, ov, sd->sx, sd->sy);
                if (sd) for (int q = 0; q < sd->nov && q < 8; q++)
                    if (xov[q] && now - xlast[q] >= (Uint64)smk_frame_ms(xov[q]))
                        include_smk_rect(&area, xov[q], sd->ov[q].x, sd->ov[q].y);
                for (int q = 0; q < 2; q++)
                    if (doors[q] && (!door_last[q] || now - door_last[q] >= (Uint64)smk_frame_ms(doors[q])))
                        include_smk_rect(&area, doors[q], q == 0 ? 0 : 404, 0);
                if (holo && (!holo_last || now - holo_last >= (Uint64)smk_frame_ms(holo)))
                    include_smk_rect(&area, holo, holo_x, holo_y);
                if (!area.w || !area.h) { SDL_Delay(17); continue; }
            }
            redraw = 0;
#endif
            draw_bg();
            if (ov) {   /* overlay at its own frame rate */
                Uint64 now = audio_now;
                if (headless || now - last >= (Uint64)smk_frame_ms(ov) || f == 0) { smk_next(ov); last = now; }
                blit_smk(ov, sd->sx, sd->sy);
            }
            if (sd) {   /* the screen's looping clips (clan halls) */
                int q;
                Uint64 now = audio_now;
                for (q = 0; q < sd->nov && q < 8; q++) {
                    if (!xov[q]) continue;
                    if (headless || now - xlast[q] >= (Uint64)smk_frame_ms(xov[q]) || f == 0) {
                        smk_next(xov[q]);   /* loops by itself */
                        xlast[q] = now;
                    }
                    if (xov[q]) blit_smk(xov[q], sd->ov[q].x, sd->ov[q].y);
                }
            }
            for (int q = 0; q < 2; q++) if (doors[q]) {
                if (!door_last[q] || audio_now - door_last[q] >= (Uint64)smk_frame_ms(doors[q])) {
                    smk_next(doors[q]);
                    door_last[q] = audio_now;
                }
                blit_smk(doors[q], q == 0 ? 0 : 404, 0);
            }
            if (holo) {   /* play through the last frame before entering the room */
                Uint64 now = audio_now;
                if (!holo_last || now - holo_last >= (Uint64)smk_frame_ms(holo)) {
                    if (holo_frame >= smk_frames(holo) - 1 || (holo_frame = smk_next(holo)) < 0) {
                        next = holo_next;
                        nclan = holo_clan;
                    }
                    holo_last = now;
                }
                blit_smk(holo, holo_x, holo_y);
            }
            if (sd)
                for (i = 0; i < sd->nhs; i++)
                    if (mx >= sd->hs[i].x0 && mx <= sd->hs[i].x1 && my >= sd->hs[i].y0 && my <= sd->hs[i].y1) hover = i;
            if (hover >= 0) {   /* label on hover, centred at its position (shell font, background palette) */
                const hotspot *h = &sd->hs[hover];
                const char *t = h->label;
                int lx2 = label_x(&t, h->lx);                /* '~': centred on the table position, else from it */
                draw_text(&g_flabel, lx2, h->ly, t, (const uint8_t (*)[3])g_bg.pal, -1);
            }
            if (!sd) {
                char msg[96];
                snprintf(msg, sizeof msg, "SCREEN %d NOT BUILT YET - ESC", screen);
                draw_text(&g_flabel, 320 - text_width(&g_flabel, msg) / 2, 460, msg, (const uint8_t (*)[3])g_bg.pal, -1);
            } else if (sd->nhs == 0) {
                char msg[128];
                snprintf(msg, sizeof msg, "%s - NOT BUILT YET - ESC", sd->name);
                draw_text(&g_flabel, 320 - text_width(&g_flabel, msg) / 2, 460, msg, (const uint8_t (*)[3])g_bg.pal, -1);
            }
            f++;
            if (headless && mw2_development_env("MW2_SHELL_MUSICLOG") && g_song) fprintf(stderr, "music entry %d playing\n", g_song_entry);
            if (headless) {
                if (f >= frames && (mw2_development_env("MW2_SHELL_MENU") || mw2_development_env("MW2_SHELL_MENU_EVENTS"))) global_menu(rd, tx, headless, mx, my);   /* tests: the menu over this screen */
                if (f >= frames) {
                    FILE *o = fopen(shot, "wb");
                    if (o) { fprintf(o, "P6\n%d %d\n255\n", W, H); fwrite(g_fb, 1, sizeof g_fb, o); fclose(o); }
                    running = 0;
                }
            } else {
#ifdef MW2_CLASSIC_MAC
                if (!full_redraw) shell_upload_region(tx, area);
                else
#endif
                    SDL_UpdateTexture(tx, NULL, g_fb, W * 3);
                SDL_RenderClear(rd); SDL_RenderTexture(rd, tx, NULL, NULL); text_layer_draw(rd); SDL_RenderPresent(rd);
#ifdef MW2_CLASSIC_MAC
                SDL_Delay(17);
#else
                SDL_Delay(10);
#endif
            }
        }
        smk_close(ov);
        for (int q = 0; q < 2; q++) smk_close(doors[q]);
        if (holo) { smk_close(holo); holo = NULL; }
        if (sd && sd->id == 8) shell_sound_stop(0x68);   /* the title voice ends on exit */
        if (sd && sd->id == 1) {
            clip_sound_stop();
            shell_sound_stop(0x69);
        }
        { int q; for (q = 0; q < 8; q++) smk_close(xov[q]); }
        /* leaving the room: its ambience stops (the clan hall's into the Ready Room, the Register, cadet training; the
         * title's fire loop into the intro clip, the register, Trials of Grievance) - the original's rooms each free their
         * sound objects on exit (0x387a0 / the room's 0x404 handler); the port's ran on into the next screen */
        play_ambient(-1);
        if (pending_video) play_cinematic(rd, tx, pending_video, headless);   /* e.g. the registration clip */
        if (next != -1) { screen = next; clan = nclan; }
    }
#ifdef MW2_CLASSIC_MAC
cleanup:
#endif
    sfx_stop_loops(g_sfx);
    sfx_set_music(g_sfx, NULL, NULL);
    sfx_destroy(g_sfx);
    for (int i = 0; i < 160; i++) free(g_snd[i].wav);
    free(g_clip_loop);
    free(g_clip_pcm);
    gus_song_close(g_song); free(g_song_data);
#ifdef MW2_CLASSIC_MAC
    qtmidi_close();
#else
    gus_bank_close(g_bank);
#endif
#ifndef MW2_NO_SC55
    sc55_close(g_sc55);
#endif
    free(g_flabel.d); free(g_flist.d);
    shell_image_free(&g_bg);
    shelldb_close(&g_db);
    if (tx) SDL_DestroyTexture(tx);
    tt_cache_clear();
    if (rd) SDL_DestroyRenderer(rd);
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
    return exit_status;
}
