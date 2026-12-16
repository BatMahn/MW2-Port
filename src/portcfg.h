/* The port's configuration: one per-user file,
 *   Linux   $XDG_CONFIG_HOME/mw2port/mw2port.cfg  (~/.config/mw2port/mw2port.cfg)
 *   macOS   ~/Library/Application Support/mw2port/mw2port.cfg
 *   classic Mac (Carbon)  System Folder:Preferences:MechWarrior 2 Prefs.cfg (a SimpleText file; OS X: ~/Library/Preferences)
 * plain "key=value" lines:
 *   game=<folder>          the game folder: install/ (settings, pilots, saves), cd/ (the disc's files) or an .iso,
 *                          music/ (CD tracks), ultrasnd/ (Gravis patches), 3d/ (3D-edition models, textures, sky)
 *   install= cd= music= ultrasnd= mt32= sc55= models= textures= skygnd=     optional overrides of the folder's parts
 *                          (mt32/: the MT-32 ROMs MT32_CONTROL.ROM + MT32_PCM.ROM for the menu music; sc55/: Roland
 *                          SC-55 ROM dumps - rom1.bin ... (SC-55mk2) or sc55_rom1.bin ... (SC-55), Nuked SC-55's names)
 *                          music=off disables CD music in missions
 *   menu_music=auto | mt32 | sc55 | gus   (the menu music's device: auto, the default, takes the first whose files are
 *                          there - MT-32, SC-55, Gravis UltraSound; a named one is used if its files are there, else
 *                          auto's choice. sc55 is not in the legacy build. Combat Variables' MUSIC entry sets it)
 *   textures_kind=ati | 3dfx
 *   renderer=enhanced | dos | 3dfx | ati | s3 | pvr | mga | rendition   (how the simulation is drawn: the port's enhanced
 *                          mix, or one of the original editions - its own archive, sky file, fog and texture filtering;
 *                          rendition: the Titanium edition's Rendition Verite plugin, zredline.dll - Titanium textures only)
 *   textures=original | titanium   (original: the renderer's own textures, sky and ground; titanium: the Titanium
 *                          edition's 16-bit textures, sky dome and ground with the renderer's states - never with dos,
 *                          always with rendition)
 *                          (the old edition=<renderer> is still read; edition=titanium = renderer=enhanced textures=titanium;
 *                          textures= with any other value is the texture archive's path, as below)
 *   titanium=<folder>      the Titanium edition's 16-bit files (MW2.PRJ, SKYGND.PAR from the disc's Install/16bit);
 *                          default: the game folder's titanium/
 *   resolution=desktop | window | <w>x<h>     (desktop: native fullscreen, the default)
 *   aa=0 | 2 | 4 | 8
 *   vsync=0 | 1
 *   render=native | full-native | 320x200 | 640x480 | 1024x768   (both native modes use the whole drawable.
 *                          full-native uses exact DOS Gouraud spans. Fixed sizes present at 4:3)
 *   hud_layout=wide | original   (wide, the default: on a window wider than 4:3 the HUD's left-hand instruments - radar,
 *                          altitude tape, target display - sit at the window's left edge and the right-hand ones - weapon
 *                          list, damage display / viewport, throttle bar, speed - at its right edge, each as far from
 *                          the edge as from the 4:3 area's edge; the compass, reticle, markers, bars and messages stay
 *                          centred. original: the whole HUD in the 4:3 middle, as the original drew it)
 *   dos_shading=dithered | smooth   (the DOS renderer's Gouraud shading - the shaded polygons (cockpit, mechs, buildings)
 *                          and the sky's haze band: dithered, the default, as the original drew them - each palette step a
 *                          flat band and a 1-pixel checkerboard of it and the next (MW2.EXE 0x59e77; the haze band in the
 *                          sky palette's 15 colours 0xE0-0xEE, 0x3c000); smooth: the same colours blended into an even
 *                          gradient. dos_sky=banded | smooth, its older name, is still read. The other renderers are not
 *                          affected)
 *   gpu=auto | d3d12 | vulkan   (the GPU interface the simulation and the menus draw through - SDL3's GPU API: Windows
 *                          Direct3D 12 (auto, the default) or Vulkan, each falling back to the other if it can't start;
 *                          Linux always Vulkan, macOS always Metal - the setting is ignored there)
 *   system_shortcuts=block | allow   (macOS: block, the default, turns the system's keyboard shortcuts - Mission
 *                          Control's Ctrl+arrows, Cmd+Tab, Spotlight - off while a mission is played with the window in
 *                          front (not in the MAIN MENU or paused); allow leaves them on. Other systems: no effect)
 *   videos=original | smooth | scanlines | crt | crt_curved   (the full-screen movies' look - the 320x200 cinematics:
 *                          intro, landings, endings. original, the default: the movie's own pixels, exactly as before;
 *                          the others are a port presentation option (src/vidfx.c), drawn at the window's real pixel
 *                          size: Mitchell-Netravali smoothing, scanlines, a CRT (glow + aperture grille), a curved CRT)
 *   video_fit=4:3 | fill | stretch   (those movies' shape: 4:3, the default, the whole picture at 4:3 with black bars;
 *                          fill: 4:3 kept, the window filled (the picture's edges cropped); stretch: the window filled,
 *                          the picture stretched)
 * The game folder is found on first run (the command line, the current folder, next to the executable - in a macOS
 * bundle: next to the .app -, one level up, ~/MW2-game; else the shell asks with the system's folder picker) and
 * remembered. */
#ifndef PORTCFG_H
#define PORTCFG_H
#include <stddef.h>
#define PORTCFG_PATH 1024
/* the system the port runs on, for the menus' "Flee to ..." (the DOS shell said DOS, the Windows 95 game Windows) */
#if defined(MW2_CLASSIC_MAC)
#define PORTCFG_OS_NAME "Mac OS"
#define PORTCFG_OS_UPPER "MAC OS"
#elif defined(_WIN32)
#define PORTCFG_OS_NAME "Windows"
#define PORTCFG_OS_UPPER "WINDOWS"
#elif defined(__APPLE__)
#define PORTCFG_OS_NAME "macOS"
#define PORTCFG_OS_UPPER "MACOS"
#else
#define PORTCFG_OS_NAME "Linux"
#define PORTCFG_OS_UPPER "LINUX"
#endif
typedef struct {
    int mode;        /* 0 desktop fullscreen, 1 windowed, 2 exclusive fullscreen at w x h */
    int w, h;
    int aa;
    int vsync;
    int render_w, render_h;   /* 0 = native */
    int render_full_native;   /* native with exact DOS Gouraud spans */
    float speed;              /* game speed: 1.0 = real time (speed= in the file; default 0.85) */
    char game[PORTCFG_PATH], install[PORTCFG_PATH], cd[PORTCFG_PATH], music[PORTCFG_PATH], ultrasnd[PORTCFG_PATH], mt32[PORTCFG_PATH];
    char sc55[PORTCFG_PATH];         /* the Roland SC-55 ROM dumps (the game folder's sc55/) */
    int  menu_music;          /* menu_music=: PORTCFG_MM_* (the menu music's device; auto by default) */
    char models[PORTCFG_PATH], textures[PORTCFG_PATH], skygnd[PORTCFG_PATH];
    char skygnd_fog[PORTCFG_PATH];   /* the PowerVR edition's skygnd.par (the fog densities): 3d/skygnd_pvr.par */
    char titanium[PORTCFG_PATH];     /* the Titanium edition's folder (MW2.PRJ + SKYGND.PAR of its 16-bit build) */
    int  textures_ati;
    int  no3d;                /* (portcfg_resolve) the 3D editions' archives are missing (no 3d/models.prj, models= not naming one):
                               * without them only the DOS look can be drawn - the DOS archive's models have no 3D textures */
    int  renderer;            /* PORTCFG_ED_*: how the simulation is drawn (Combat Variables RENDERER) */
    int  texset;              /* PORTCFG_TX_*: the texture set (Combat Variables TEXTURES) */
    int  system_shortcuts;    /* 0 block (default): the system's shortcuts off while playing (macOS); 1 allow */
    int  hud_original;        /* hud_layout=: 0 wide (default), 1 original (the 4:3 layout centred) */
    int  dos_sky_smooth;      /* dos_shading= (dos_sky=): 0 dithered (default, the original), 1 smooth (the DOS renderer's
                               * Gouraud polygons and haze band blended) */
    int  gpu;                 /* gpu=: PORTCFG_GPU_* (the values of rb.h's RB_GPU_*) */
    int  videos;              /* videos=: PORTCFG_VID_* (the full-screen movies' look; original by default) */
    int  video_fit;           /* video_fit=: PORTCFG_FIT_* (their shape in the window; 4:3 by default) */
} portcfg;
enum { PORTCFG_GPU_AUTO, PORTCFG_GPU_D3D12, PORTCFG_GPU_VULKAN };
/* the menu music's devices: none, or the emulated MT-32 / SC-55 / Gravis UltraSound; auto = the first one present */
enum { PORTCFG_MM_AUTO, PORTCFG_MM_MT32, PORTCFG_MM_SC55, PORTCFG_MM_GUS, PORTCFG_MM_COUNT };
extern const char *const PORTCFG_MM_NAME[PORTCFG_MM_COUNT];   /* "auto", "mt32", "sc55", "gus" */
/* The device to play the menu music on: the preferred one (menu_music=) if have[it], else the first of MT-32, SC-55,
 * GUS with have[] set (have[] indexed by PORTCFG_MM_*); PORTCFG_MM_AUTO (0) = none. */
int  portcfg_menu_music(int preferred, const int have[PORTCFG_MM_COUNT]);
/* the movie looks, in vidfx.h's order (VIDFX_*), and the fit modes */
enum { PORTCFG_VID_ORIGINAL, PORTCFG_VID_SMOOTH, PORTCFG_VID_SCANLINES, PORTCFG_VID_CRT, PORTCFG_VID_CRT_CURVED, PORTCFG_VID_COUNT };
extern const char *const PORTCFG_VID_NAME[PORTCFG_VID_COUNT];   /* "original", "smooth", "scanlines", "crt", "crt_curved" */
enum { PORTCFG_FIT_43, PORTCFG_FIT_FILL, PORTCFG_FIT_STRETCH, PORTCFG_FIT_COUNT };
extern const char *const PORTCFG_FIT_NAME[PORTCFG_FIT_COUNT];   /* "4:3", "fill", "stretch" */
/* RENDITION: the Titanium edition's own renderer plugin for the Rendition Verite (plugin/zredline.dll, loaded by mercsw.dll):
 * the enhanced mix's archives beside the Titanium archive, whose textures, sky dome, ground and fog it always draws */
enum { PORTCFG_ED_ENHANCED, PORTCFG_ED_DOS, PORTCFG_ED_3DFX, PORTCFG_ED_ATI, PORTCFG_ED_S3, PORTCFG_ED_PVR, PORTCFG_ED_MGA,
       PORTCFG_ED_RENDITION, PORTCFG_ED_MODERN, PORTCFG_ED_COUNT };
extern const char *const PORTCFG_ED_NAME[PORTCFG_ED_COUNT];   /* "enhanced", "dos", ... (the file's words) */
enum { PORTCFG_TX_ORIGINAL, PORTCFG_TX_TITANIUM, PORTCFG_TX_COUNT };
extern const char *const PORTCFG_TX_NAME[PORTCFG_TX_COUNT];   /* "original", "titanium" */
/* An edition's files: the archive for models and data, the archive for textures and its kind ("ati", "3dfx", "pvr",
 * "dos"), the sky / ground file and the fog file ("" = no fog). Returns 0 if the edition's files are present (else the
 * outputs describe the enhanced mix, or the DOS archive without the 3D files). */
int  portcfg_edition(const portcfg *c, int ed, char *models, char *textures, char *kind, char *sky, char *fog);
/* The Titanium edition's files: its archive and its SKYGND.PAR (either may be NULL). Returns 0 if the archive is there.
 * (TEXTURES TITANIUM keeps the renderer's archives - its models and data, its textures for the names the Titanium
 * archive lacks - which portcfg_edition reports; the Titanium archive is opened beside them.) */
int  portcfg_titanium(const portcfg *c, char *prj, char *sky);
/* Can this texture set go with this renderer? ORIGINAL always but with RENDITION (a Titanium plugin: Titanium textures
 * only); DOS and Modern use the original textures. The Titanium folder supplies the optional texture set. */
int  portcfg_texset_ok(const portcfg *c, int renderer, int texset);
/* The texture set this renderer draws with for a chosen one: TITANIUM with RENDITION, ORIGINAL when TITANIUM can't be had */
int  portcfg_texset_for(const portcfg *c, int renderer, int texset);
/* A renderer + texture set's files (portcfg_edition, then with TITANIUM the Titanium SKYGND.PAR as the sky file and no
 * fog file - the Titanium fog comes from its own SKYGND.PAR). Returns 0 if both are available. */
int  portcfg_look(const portcfg *c, int renderer, int texset, char *models, char *textures, char *kind, char *sky, char *fog);
void portcfg_defaults(portcfg *c);
const char *portcfg_file(void);                       /* the per-user file's path */
int  portcfg_load(const char *unused, portcfg *c);    /* 0 if read; defaults otherwise (the argument is ignored) */
int  portcfg_save(const char *unused, const portcfg *c);  /* save unresolved settings, including explicit path overrides */
/* Find the game folder (if not configured) and fill in every part left empty. exe_dir: the executable's folder;
 * hint: a folder from the command line, or NULL. Returns 0 if an install folder was found. */
int  portcfg_resolve(portcfg *c, const char *exe_dir, const char *hint);
/* Is this a game folder (or a plain DOS install)? */
int  portcfg_is_game_dir(const char *dir);
/* A chosen folder: the game folder itself, or a folder holding MW2-game/. Returns 1 with the game folder's absolute
 * path in out, 0 if neither. */
int  portcfg_game_in(const char *dir, char *out, size_t n);
/* exe_dir inside a macOS bundle (".../X.app/Contents/..."): 1 with the folder holding X.app in out, else 0 */
int  portcfg_app_folder(const char *exe_dir, char *out, size_t n);
/* exe_dir is a macOS App Translocation copy (a quarantined download run in place: a random read-only path) */
int  portcfg_translocated(const char *exe_dir);
#endif
