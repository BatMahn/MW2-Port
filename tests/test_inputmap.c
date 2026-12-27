#include <math.h>
#include <stdlib.h>
#include "inputmap.h"
#include "inputmap_defaults.h"
#include "datapath.h"
#include <sys/stat.h>
#include <unistd.h>
static bool ks[SDL_SCANCODE_COUNT];
static void parse_str(inputmap *m, const char *gk, const char *in)
{
    FILE *f;
    memset(m, 0, sizeof *m);
    if (gk) { f = fmemopen((void *)gk, strlen(gk), "r"); im_parse_gamekey(m, f); fclose(f); }
    if (in) { f = fmemopen((void *)in, strlen(in), "r"); im_parse_input(m, f); fclose(f); }
}
static void put(const char *path, const char *text) { FILE *f = fopen(path, "wb"); fputs(text, f); fclose(f); }
#define CHK(x) do { if (!(x)) { printf("FAIL %s\n", #x); fails++; } } while (0)
static int fails;
static char g_std_dir[1100];   /* im_load_std's opener for the tests: the files of one folder, any case */
static FILE *open_in_dir(const char *rel) { char o[2048]; return dp_resolve_in(g_std_dir, rel, o, sizeof o) == 0 ? fopen(o, "rb") : NULL; }
int main(int argc, char **argv){ inputmap m; char a[1100], b[1100]; snprintf(a, sizeof a, "%s/GAMEKEY.MAP", argc > 1 ? argv[1] : "."); snprintf(b, sizeof b, "%s/INPUT.MAP", argc > 1 ? argv[1] : "."); im_load(&m, a, b); printf("binds %d rules %d\n",m.nbinds,m.nrules);
 const char *tmpdir = getenv("TMPDIR");
 if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
 CHK(im_action(&m,"NEXT_TARGET",SDLK_T,0)); CHK(!im_action(&m,"NEXT_TARGET",SDLK_T,SDL_KMOD_LCTRL)); CHK(im_action(&m,"RESET_TARGETTING",SDLK_T,SDL_KMOD_LCTRL));
 CHK(im_action(&m,"ALL_PT_MENU",SDLK_F1,SDL_KMOD_RCTRL)); CHK(im_action(&m,"PREV_NAVPOINT",SDLK_N,SDL_KMOD_LSHIFT)); CHK(im_action(&m,"EXIT_SIM",SDLK_Q,SDL_KMOD_LCTRL));
 CHK(im_action(&m,"REVERSE_DIRECTION",SDLK_BACKSPACE,0)); CHK(im_action(&m,"TOGGLE_GROUP_FIRE",SDLK_BACKSLASH,0)); CHK(im_action(&m,"SELF_DESTRUCT",SDLK_X,SDL_KMOD_LCTRL|SDL_KMOD_LALT));
 ks[SDL_SCANCODE_LEFT]=1; CHK(im_held(&m,"legs_pan_minus",ks)); ks[SDL_SCANCODE_LCTRL]=1; CHK(!im_held(&m,"legs_pan_minus",ks)); CHK(im_held(&m,"pilot_pan_minus",ks)); memset(ks,0,sizeof ks);
 ks[SDL_SCANCODE_KP_4]=1; CHK(im_held(&m,"legs_pan_minus",ks)); memset(ks,0,sizeof ks);
 ks[SDL_SCANCODE_KP_1]=1; CHK(im_held(&m,"torso_pan_minus",ks)); memset(ks,0,sizeof ks);
 ks[SDL_SCANCODE_DELETE]=1; CHK(im_held(&m,"legs_pan_minus",ks) && im_held(&m,"jumpjet_enabled",ks)); memset(ks,0,sizeof ks);
 ks[SDL_SCANCODE_Z]=1; CHK(im_held(&m,"zoom_factor_plus",ks) && !im_held(&m,"zoom_factor_minus",ks)); ks[SDL_SCANCODE_RSHIFT]=1; CHK(im_held(&m,"zoom_factor_minus",ks)); memset(ks,0,sizeof ks);
 ks[SDL_SCANCODE_SEMICOLON]=1; CHK(im_action_held(&m,"FIRE_WEAPON_GROUP",ks));
 { /* The fallback is the keyboard subset of the shipped INPUT.MAP.
    * A DOS install can include mouse and joystick rules in that file. */
   inputmap d;
   parse_str(&d, IM_DEFAULT_GAMEKEY, IM_DEFAULT_INPUT);
   CHK(d.nbinds == m.nbinds);
   int key = 0;
   for (int i = 0; i < m.nrules; ++i) {
       const im_rule *actual = &m.rules[i];
       int keyboard = 1;
       for (int k = 0; k < actual->ncond; ++k)
           if (actual->c[k].device != 0) keyboard = 0;
       if (!keyboard) continue;
       if (key < d.nrules) {
           const im_rule *expected = &d.rules[key];
           CHK(strcmp(expected->name, actual->name) == 0);
           CHK(expected->ncond == actual->ncond);
           for (int k = 0; k < actual->ncond && k < expected->ncond; ++k) {
               CHK(expected->c[k].device == 0);
               CHK(expected->c[k].code == actual->c[k].code);
               CHK(expected->c[k].sign == actual->c[k].sign);
           }
       }
       ++key;
   }
   CHK(key == d.nrules);
 }
 /* the throttle axis (FLTSTCK / MSJSTICK 0x10a00): v / 0.8 rounded up to the next 1/32, no dead zone, full at 80 %; the
  * mouse (MOUSE.DLL 0x10350): the box offset / 512 */
 CHK(im_stick_shape(3, 0.0f) == 0.0f); CHK(fabsf(im_stick_shape(3, 0.4f) - 17.0f / 32.0f) < 1e-6f); CHK(fabsf(im_stick_shape(3, -0.4f) + 17.0f / 32.0f) < 1e-6f);
 CHK(im_stick_shape(3, 0.8f) == 1.0f); CHK(im_stick_shape(3, 1.0f) == 1.0f); CHK(fabsf(im_stick_shape(3, 0.01f) - 1.0f / 32.0f) < 1e-6f);
 CHK(im_stick_calibrate(0, 0.125f) == 0.0f); CHK(im_stick_calibrate(0, -0.875f) == -1.0f);
 CHK(fabsf(im_stick_calibrate(0, 0.13f) - (0.13f - 0.125f) / 0.75f) < 1e-6f);
 CHK(im_stick_calibrate(0, 0.13f) < im_stick_calibrate(0, 0.14f));
 {   /* Driver numbers select the axis table first, then button qualifiers. */
   inputmap g;
   parse_str(&g, NULL, "torso_pan {\n+ mouse 1\n- mouse 1\n}\n"
                       "torso_tilt {\n- joystick 0\n+ joystick 0\n}\n"
                       "throttle {\n- msjstick 3\n}\n"
                       "glance_left {\n+ fltstck 7\n}\n"
                       "weapon_cycle {\n+ joystick 2\n}\n");
   CHK(g.nrules == 5);
   CHK(g.rules[0].c[0].code == 100 && g.rules[0].c[1].code == SDL_BUTTON_MIDDLE);
   CHK(g.rules[1].c[0].code == 101 && g.rules[1].c[1].code == 0);
   CHK(g.rules[2].c[0].code == 103 && g.rules[2].c[0].sign == -1);
   CHK(g.rules[3].c[0].code == 203 && g.rules[4].c[0].code < 0);
   g_im_dev.mouse_x = 256;
   g_im_dev.mouse_buttons = 0;
   CHK(im_axis(&g, "torso_pan", ks, 2, NULL) == 0.5f);
   g_im_dev.mouse_buttons = SDL_BUTTON_MASK(SDL_BUTTON_MIDDLE);
   CHK(im_axis(&g, "torso_pan", ks, 2, NULL) == 0.0f);
   g_im_dev.mouse_x = g_im_dev.mouse_buttons = 0;
 }
 {   /* GIDDI button order, including names shared by different drivers. */
   static const struct { const char *driver, *buttons[4]; } profiles[] = {
       {"fltstck", {"Trigger", "LeftBtn", "RightBtn", "MiddleBtn"}},
       {"msjstick", {"Trigger", "RearBtn", "TopBtn", "BottomBtn"}},
       {"tmaster", {"Trigger", "TopBtn", "MiddleBtn", "BottomBtn"}},
       {"joystick", {"Button1", "Button2"}},
   };
   inputmap g;
   for (size_t i = 0; i < sizeof profiles / sizeof profiles[0]; i++) {
       for (int b = 0; b < 4 && profiles[i].buttons[b]; b++) {
           char map[128];
           snprintf(map, sizeof map, "weapon_fire {\n+ %s %s\n}\n", profiles[i].driver, profiles[i].buttons[b]);
           parse_str(&g, NULL, map);
           CHK(g.nrules == 1 && g.rules[0].c[0].device == 1 && g.rules[0].c[0].code == b);
       }
   }
 }
 {   /* FLTSTCK 0x10508 and MSJSTICK 0x10528 clear the low 12 bits before the map sign applies. */
   const im_cond direct = {1, 1, 103}, inverted = {-1, 1, 103};
   for (int bin = -32; bin <= 32; bin++) {
       g_im_dos_stick.value[3] = bin * 2048;
       const float expected = floorf(bin / 2.0f) / 16.0f;
       CHK(im_read_dos_axis(&direct, IM_DOS_LAST_POLL) == expected);
       CHK(im_read_dos_axis(&inverted, IM_DOS_LAST_POLL) == -expected);
   }
   memset(&g_im_dos_stick, 0, sizeof g_im_dos_stick);
 }
 {   /* Original JOYSTICK.DLL axis remapping (0x10660) and per-poll smoothing (0x10583). */
   CHK(im_dos_stick_target(0, -8193) == -4096 && im_dos_stick_target(0, -8192) == 0);
   CHK(im_dos_stick_target(0, 8192) == 0 && im_dos_stick_target(0, 8193) == 2048);
   CHK(im_dos_stick_target(0, 32769) == 34816 && im_dos_stick_target(0, -32769) == -36864);
   const int32_t right[] = {21845, 36408, 46117, 52590, 56905, 59782};
   const int32_t left[] = {18009, -9839, -28404, -40781, -49032, -54533};
   for (int i = 0; i < 6; i++) {
       CHK(im_dos_stick_filter(0, 65536, i + 1) == right[i]);
       CHK(im_dos_stick_filter(right[5], -65536, i + 1) == left[i]);
   }
   g_im_dos_stick.polls = 3;
   g_im_dos_stick.target[0] = 65536;
   g_im_dos_stick.value[0] = right[2];
   const im_cond direct = {1, 1, 100}, inverted = {-1, 1, 100};
   CHK(im_read_dos_axis(&direct, 1) * 65536 == right[0]);
   CHK(im_read_dos_axis(&inverted, 1) * 65536 == -right[0]);
   CHK(im_read_dos_axis(&direct, 2) * 65536 == right[1]);
   CHK(im_read_dos_axis(&direct, IM_DOS_LAST_POLL) * 65536 == right[2]);
   memset(&g_im_dos_stick, 0, sizeof g_im_dos_stick);
 }
 { im_cond mc = {-1, 2, 101}; g_im_dev.mouse_y = 256; CHK(fabsf(im_read_axis(&mc, 0) + 0.5f) < 1e-6f); mc.sign = 1; mc.code = 100; g_im_dev.mouse_x = -512; CHK(im_read_axis(&mc, 0) == -1.0f); g_im_dev.mouse_x = g_im_dev.mouse_y = 0; }
 {   /* A later inactive binding cannot hide an active axis for the same control. */
   inputmap g;
   int present;
   parse_str(&g, NULL, "eyepoint_tilt {\n+ mouse Left/Right\n+ keyboard Shift\n}\n"
                       "eyepoint_tilt {\n- mouse Up/Down\n+ keyboard Control\n}\n");
   memset(ks, 0, sizeof ks);
   g_im_dev.mouse_x = 128;
   g_im_dev.mouse_y = 256;
   CHK(im_axis(&g, "eyepoint_tilt", ks, 2, &present) == 0.0f && present == 1);
   ks[SDL_SCANCODE_LSHIFT] = 1;
   CHK(im_axis(&g, "eyepoint_tilt", ks, 2, &present) == 0.25f && present == 2);
   ks[SDL_SCANCODE_LCTRL] = 1;
   CHK(im_axis(&g, "eyepoint_tilt", ks, 2, &present) == -0.25f && present == 2);
   ks[SDL_SCANCODE_LSHIFT] = 0;
   CHK(im_axis(&g, "eyepoint_tilt", ks, 2, &present) == -0.5f && present == 2);
   memset(ks, 0, sizeof ks);
   g_im_dev.mouse_x = g_im_dev.mouse_y = 0;
 }
 {   /* DOS axis bindings keep independent readings and apply changes in map order. */
   inputmap g;
   float previous[IM_MAX_RULES] = {0}, value = 0;
   parse_str(&g, NULL, "eyepoint_tilt {\n+ mouse Left/Right\n+ keyboard Shift\n}\n"
                       "eyepoint_tilt {\n+ mouse Up/Down\n+ keyboard Control\n}\n");
   g_im_dev.mouse_x = 256;
   g_im_dev.mouse_y = -256;
   ks[SDL_SCANCODE_LSHIFT] = 1;
   CHK(im_dos_absolute_axes(&g, "eyepoint_tilt", ks, previous, &value, 0, 0, IM_DOS_LAST_POLL) == 2 && value == 0.5f);
   ks[SDL_SCANCODE_LSHIFT] = 0;
   ks[SDL_SCANCODE_LCTRL] = 1;
   im_dos_absolute_axes(&g, "eyepoint_tilt", ks, previous, &value, 0, 0, IM_DOS_LAST_POLL);
   CHK(value == -0.5f);
   ks[SDL_SCANCODE_LSHIFT] = 1;
   ks[SDL_SCANCODE_LCTRL] = 0;
   im_dos_absolute_axes(&g, "eyepoint_tilt", ks, previous, &value, 0, 0, IM_DOS_LAST_POLL);
   CHK(value == -0.5f);
   ks[SDL_SCANCODE_LCTRL] = 1;
   g_im_dev.mouse_x = 128;
   g_im_dev.mouse_y = 192;
   im_dos_absolute_axes(&g, "eyepoint_tilt", ks, previous, &value, 1, 0, IM_DOS_LAST_POLL);
   CHK(value == -0.5f);
   im_dos_absolute_axes(&g, "eyepoint_tilt", ks, previous, &value, 0, 0, IM_DOS_LAST_POLL);
   CHK(value == 0.375f);
   im_dos_absolute_axes(&g, "eyepoint_tilt", ks, previous, &value, 0, 1, IM_DOS_LAST_POLL);
   CHK(g_im_dev.mouse_x == 0 && g_im_dev.mouse_y == 0 && previous[0] == 0 && previous[1] == 0);
   memset(ks, 0, sizeof ks);
 }
 {   /* the original's GAMEKEY.MAP reading (MW2.EXE 0x484e0): a modern editor's file - byte order mark, CR LF, tabs, comments
      * after the words, lower-case commands and keys, modifiers in any order; one command per key (the first line wins);
      * a command with two keys; Space reads as s; an unknown command ends the reading */
   inputmap g;
   parse_str(&g, "\xef\xbb\xbfmain_menu\tesc\r\nNext_Target  T   # comment\r\nPREV_TARGET t\r\nRESET_TARGETTING t+Ctrl\r\n"
                 "\r\n   \t\r\nTOGGLE_HUD F11\r\nTOGGLE_HUD Tab\r\nFIRE_WEAPON_GROUP Space\r\nEXIT_SIM ctrl+q#x\r\nPAUSE_GAME Plus\r\n"
                 "TOGGLE_MASC Insert\r\nMFD_CYCLE Enter\r\nNOT_A_COMMAND k\r\nJETTISON_AMMO j\r\n", NULL);
   CHK(im_action(&g, "MAIN_MENU", SDLK_ESCAPE, 0)); CHK(im_action(&g, "NEXT_TARGET", SDLK_T, 0)); CHK(!im_action(&g, "PREV_TARGET", SDLK_T, 0));
   CHK(im_action(&g, "RESET_TARGETTING", SDLK_T, SDL_KMOD_LCTRL)); CHK(im_action(&g, "TOGGLE_HUD", SDLK_F11, 0)); CHK(im_action(&g, "TOGGLE_HUD", SDLK_TAB, 0));
   CHK(im_action(&g, "FIRE_WEAPON_GROUP", SDLK_S, 0)); CHK(im_action(&g, "EXIT_SIM", SDLK_Q, SDL_KMOD_RCTRL)); CHK(im_action(&g, "PAUSE_GAME", SDLK_KP_PLUS, 0));
   CHK(im_action(&g, "TOGGLE_MASC", SDLK_INSERT, 0)); CHK(im_action(&g, "MFD_CYCLE", SDLK_RETURN, 0));
   CHK(!im_action(&g, "JETTISON_AMMO", SDLK_J, 0));   /* after the unknown command: not read */
   CHK(g.nbinds == 10);
 }
 {   /* INPUT.MAP: KEYBOARD.DLL's names (LeftControl, One, a number = the list entry), any case of the control, CR LF and
      * a byte order mark, comments, up to 8 conditions; an unknown control ends the reading */
   inputmap g;
   parse_str(&g, NULL, "\xef\xbb\xbfWEAPON_FIRE {\r\n\t+ keyboard\tOne\r\n\t- keyboard\tLeftControl  # Just because!\r\n}\r\n"
                       "throttle_plus {\n + keyboard 16\n}\nlegs_pan_minus {\n+ keyboard a\n+ keyboard LeftShift\n- keyboard RightShift\n"
                       "- keyboard Control\n- keyboard Alt\n- keyboard CAPSLock\n- keyboard BackQuote\n- keyboard Esc\n}\n"
                       "bogus_control {\n+ keyboard x\n}\nlegs_pan_plus {\n+ keyboard d\n}\n");
   memset(ks, 0, sizeof ks); ks[SDL_SCANCODE_1] = 1; CHK(im_held(&g, "weapon_fire", ks)); ks[SDL_SCANCODE_LCTRL] = 1; CHK(!im_held(&g, "weapon_fire", ks));
   memset(ks, 0, sizeof ks); ks[SDL_SCANCODE_W] = 1; CHK(im_held(&g, "throttle_plus", ks));
   memset(ks, 0, sizeof ks); ks[SDL_SCANCODE_A] = 1; ks[SDL_SCANCODE_LSHIFT] = 1; CHK(im_held(&g, "legs_pan_minus", ks)); CHK(g.rules[2].ncond == 8);
   ks[SDL_SCANCODE_RSHIFT] = 1; CHK(!im_held(&g, "legs_pan_minus", ks));
   CHK(g.nrules == 3);   /* bogus_control and what follows: not read */
   memset(ks, 0, sizeof ks);
 }
 {   /* 0x48090 reads the control with "%s {", then the driver and key
      * with " %1[+-] %s %s". Whitespace following the sign is optional. */
   inputmap g;
   memset(ks, 0, sizeof ks);
   ks[SDL_SCANCODE_J] = 1;
   parse_str(&g, NULL, "weapon_fire {\n+keyboard J\n-keyboard Shift\n}\n");
   CHK(im_held(&g, "weapon_fire", ks));
   ks[SDL_SCANCODE_LSHIFT] = 1;
   CHK(!im_held(&g, "weapon_fire", ks));
   ks[SDL_SCANCODE_LSHIFT] = 0;
   parse_str(&g, NULL, "advance_nav\n+ keyboard J\n}\n");
   CHK(im_held(&g, "advance_nav", ks));
   parse_str(&g, NULL, "advance_target {\n+ keyboard J");
   CHK(im_held(&g, "advance_target", ks));   /* EOF also ends a chord, 0x47efe */
   parse_str(&g, NULL, "weapon_cycle {\n+ keyboard J\n}\nweapon_fire {\n+ keyboard J\n- keyboard\n}\n"
                       "advance_nav {\n+ keyboard J\n}\n");
   CHK(g.nrules == 1 && im_held(&g, "weapon_cycle", ks) && !im_held(&g, "weapon_fire", ks));
   parse_str(&g, NULL, "weapon_fire {\n? keyboard J\n}\n");
   CHK(!im_held(&g, "weapon_fire", ks));
   /* Axis at 0x481bb, then up to eight additional button conditions at 0x47ed0. */
   parse_str(&g, NULL, "legs_pan_delta {\n+ mouse Left/Right\n+ keyboard J\n- keyboard Shift\n- keyboard Alt\n"
                       "- keyboard Control\n- keyboard A\n- keyboard B\n- keyboard C\n- keyboard D\n}\n");
   g_im_dev.mouse_x = 128;
   float turn;
   CHK(im_dos_delta_axes(&g, "legs_pan_delta", ks, &turn, 0, -1) == 1 && turn == 0.25f);
   ks[SDL_SCANCODE_D] = 1;
   CHK(im_dos_delta_axes(&g, "legs_pan_delta", ks, &turn, 0, -1) == 1 && turn == 0);
   g_im_dev.mouse_x = 0;
   memset(ks, 0, sizeof ks);
 }
 {   /* a WASD set: GAMEKEY.MAP's w / a / s moved off (a key does only what its line says), INPUT.MAP drives with W A S D */
   inputmap g;
   const bool *k2 = ks;
   parse_str(&g, "TOGGLE_AUTOPILOT p\nSHUTDOWN_MECH ctrl+d\nSTARTUP_MECH CTRL+s\nENHANCED_VISION v\nTOGGLE_MASC ctrl+v\n",
             "throttle_plus {\n+ keyboard W\n}\nthrottle_minus {\n+ keyboard S\n}\nlegs_pan_minus {\n+ keyboard A\n}\nlegs_pan_plus {\n+ keyboard D\n}\n"
             "torso_pan {\n+ mouse Left/Right\n}\nweapon_fire {\n+ mouse LeftBtn\n}\n");
   CHK(!im_action(&g, "TOGGLE_AUTOPILOT", SDLK_A, 0)); CHK(!im_action(&g, "SHUTDOWN_MECH", SDLK_S, 0)); CHK(!im_action(&g, "ENHANCED_VISION", SDLK_W, 0));
   CHK(im_action(&g, "SHUTDOWN_MECH", SDLK_D, SDL_KMOD_LCTRL)); CHK(im_action(&g, "ENHANCED_VISION", SDLK_V, 0));
   ks[SDL_SCANCODE_W] = 1; CHK(im_held(&g, "throttle_plus", k2) && !im_held(&g, "throttle_minus", k2)); memset(ks, 0, sizeof ks);
   ks[SDL_SCANCODE_D] = 1; CHK(im_held(&g, "legs_pan_plus", k2)); memset(ks, 0, sizeof ks);
   CHK(im_uses(&g, 2));
 }
 {   /* the files as a player leaves them: lower-case names on a case-sensitive disk, read-only - found and read through the
      * game's file search (datapath: the install folder first, then the disc's MECH2 folder) */
   char d[256], cd[300], sub[320], p1[400], p2[400], o1[2048], o2[2048];
   inputmap g;
   snprintf(d, sizeof d, "%s/test_inputmap_%d", tmpdir, (int)getpid());
   snprintf(cd, sizeof cd, "%s/cd", d); snprintf(sub, sizeof sub, "%s/MECH2", cd);
   mkdir(d, 0755); mkdir(cd, 0755); mkdir(sub, 0755);
   snprintf(p1, sizeof p1, "%s/gamekey.map", d); put(p1, "TOGGLE_AUTOPILOT p\n"); chmod(p1, 0444);
   snprintf(p2, sizeof p2, "%s/Input.Map", sub); put(p2, "throttle_plus {\n+ keyboard W\n}\n"); chmod(p2, 0444);
   dp_clear_roots(); dp_add_root(d); dp_add_root(sub); dp_add_root(cd);
   CHK(dp_resolve_in(d, "GAMEKEY.MAP", o1, sizeof o1) == 0 && strcmp(o1, p1) == 0);
   CHK(dp_resolve_in(d, "INPUT.MAP", o2, sizeof o2) != 0 && dp_resolve("INPUT.MAP", o2, sizeof o2) == 0 && strcmp(o2, p2) == 0);
   im_load(&g, o1, o2);
   CHK(g.have_gamekey && g.have_input && g.nbinds == 1 && g.nrules == 1 && im_action(&g, "TOGGLE_AUTOPILOT", SDLK_P, 0));
   ks[SDL_SCANCODE_W] = 1; CHK(im_held(&g, "throttle_plus", ks)); memset(ks, 0, sizeof ks);
   chmod(p1, 0644); chmod(p2, 0644); remove(p1); remove(p2); rmdir(sub); rmdir(cd); rmdir(d);
 }
 {   /* the drivers the conditions name, first mention first (MW2.EXE 0x476a0), any case kept once */
   inputmap g;
   parse_str(&g, NULL, "throttle_plus {\n+ Keyboard W\n}\nweapon_fire {\n+ joystick Button1\n}\nweapon_cycle {\n+ keyboard Q\n+ MOUSE LeftBtn\n}\n");
   CHK(g.ndrv == 3 && strcmp(g.drv[0], "Keyboard") == 0 && strcmp(g.drv[1], "joystick") == 0 && strcmp(g.drv[2], "MOUSE") == 0);
 }
 {   /* GIDDI\<driver>.STD (MW2.EXE 0x483b0) from the install: read for the drivers INPUT.MAP loads (KEYBOARD.STD: none
      * shipped; a name without a GIDDI\<name>.DLL: not loaded), in their order, at most 5 drivers - the shipped ones bind
      * the menu controls */
   inputmap g;
   int n;
   snprintf(g_std_dir, sizeof g_std_dir, "%s", argc > 1 ? argv[1] : ".");
   parse_str(&g, NULL, "throttle_plus {\n+ keyboard W\n}\nweapon_fire {\n+ joystick Button1\n+ bogus Button1\n}\nweapon_cycle {\n+ mouse RightBtn\n}\n");
   n = im_load_std(&g, open_in_dir);
   CHK(n == 2); CHK(g.nrules == 3 + 4 + 4); CHK(g.have_input == 1);
   CHK(strcmp(g.rules[3].name, "menu_item") == 0 && g.rules[3].c[0].device == 1 && g.rules[3].c[0].code == 101);   /* JOYSTICK.STD first */
   CHK(strcmp(g.rules[9].name, "menu_enter") == 0 && g.rules[9].c[0].device == 2 && g.rules[9].c[0].code == SDL_BUTTON_LEFT);   /* then MOUSE.STD */
   parse_str(&g, NULL, "a {\n}\n");   /* (an unknown control: nothing read, no driver) */
   CHK(g.ndrv == 0 && im_load_std(&g, open_in_dir) == 0);
   parse_str(&g, NULL, "weapon_fire {\n+ keyboard A\n+ fltstck Trigger\n+ joystick Button1\n+ mouse LeftBtn\n+ msjstick Trigger\n+ tmaster Trigger\n}\n");
   CHK(im_load_std(&g, open_in_dir) == 4);   /* keyboard, fltstck, joystick, mouse, msjstick loaded: TMASTER the sixth */
 }
 {   /* a player's own .std (any case of the name, in the install folder): an unknown control ends that file only; a driver
      * a .std names is loaded and its .std read in turn */
   char d[256], gd[300], p1[400], p2[400], p3[400];
   inputmap g;
   snprintf(d, sizeof d, "%s/test_inputmap_std_%d", tmpdir, (int)getpid()); snprintf(gd, sizeof gd, "%s/giddi", d);
   mkdir(d, 0755); mkdir(gd, 0755);
   snprintf(p1, sizeof p1, "%s/Keyboard.dll", gd); put(p1, "x");
   snprintf(p2, sizeof p2, "%s/keyboard.std", gd); put(p2, "menu_abort {\r\n\t+ keyboard\tJ\r\n}\r\nnot_a_control {\n}\nmenu_enter {\n+ keyboard K\n}\n");
   snprintf(p3, sizeof p3, "%s/MOUSE.DLL", gd); put(p3, "x");
   snprintf(g_std_dir, sizeof g_std_dir, "%s", d);
   parse_str(&g, NULL, "throttle_plus {\n+ keyboard W\n}\n");
   CHK(im_load_std(&g, open_in_dir) == 1); CHK(g.nrules == 2 && strcmp(g.rules[1].name, "menu_abort") == 0);
   remove(p2); put(p2, "menu_enter {\n+ mouse LeftBtn\n}\n");
   snprintf(p2, sizeof p2, "%s/mouse.std", gd); put(p2, "menu_abort {\n+ keyboard J\n}\n");
   parse_str(&g, NULL, "throttle_plus {\n+ keyboard W\n}\n");
   CHK(im_load_std(&g, open_in_dir) == 2); CHK(g.ndrv == 2 && g.nrules == 3 && strcmp(g.rules[2].name, "menu_abort") == 0);
   remove(p2); snprintf(p2, sizeof p2, "%s/keyboard.std", gd); remove(p2); remove(p1); remove(p3); rmdir(gd); rmdir(d);
 }
 {   /* Per-binding press history (0x48ada): a second device can confirm or
      * cancel while the first is held. Simultaneous presses prefer Enter. */
   inputmap g;
   unsigned char previous[IM_MAX_RULES] = {0};
   parse_str(&g, NULL, "menu_enter {\n+ keyboard J\n}\nmenu_enter {\n+ mouse LeftBtn\n}\n"
                       "menu_abort {\n+ keyboard K\n}\nmenu_abort {\n+ mouse RightBtn\n}\n");
   memset(ks, 0, sizeof ks);
   ks[SDL_SCANCODE_J] = 1;
   CHK(im_menu_key(&g, ks, 0, 0, previous) == 0);
   g_im_dev.mouse_buttons = SDL_BUTTON_MASK(SDL_BUTTON_LEFT);
   CHK(im_menu_key(&g, ks, 1, 0, previous) == SDLK_RETURN);
   CHK(im_menu_key(&g, ks, 1, 0, previous) == 0);
   g_im_dev.mouse_buttons = 0;
   ks[SDL_SCANCODE_K] = 1;
   CHK(im_menu_key(&g, ks, 1, 0, previous) == SDLK_ESCAPE);
   g_im_dev.mouse_buttons = SDL_BUTTON_MASK(SDL_BUTTON_RIGHT);
   CHK(im_menu_key(&g, ks, 1, 0, previous) == SDLK_ESCAPE);
   g_im_dev.mouse_buttons = 0;
   CHK(im_menu_key(&g, ks, 1, 0, previous) == 0);
   g_im_dev.mouse_buttons = SDL_BUTTON_MASK(SDL_BUTTON_LEFT) | SDL_BUTTON_MASK(SDL_BUTTON_RIGHT);
   CHK(im_menu_key(&g, ks, 1, 0, previous) == SDLK_RETURN);
   CHK(im_menu_key(&g, ks, 1, 0, previous) == 0);
   g_im_dev.mouse_buttons = 0;
 }
 {   /* the menu controls (DOS 0x17cd0 / DLL 0x10065a70): menu_enter / menu_abort on the press only; menu_item past 1/8
      * of the travel after 91 ticks, menu_value after 45; the mouse axis recentred by the reset */
   inputmap g;
   unsigned char previous[IM_MAX_RULES] = {0};
   parse_str(&g, NULL, "menu_enter {\n+ keyboard J\n}\nmenu_abort {\n+ keyboard K\n}\nmenu_item {\n+ mouse Up/Down\n}\nmenu_value {\n+ mouse Left/Right\n}\n");
   memset(ks, 0, sizeof ks);
   CHK(im_menu_key(&g, ks, 1, 0, previous) == 0);
   ks[SDL_SCANCODE_J] = 1; CHK(im_menu_key(&g, ks, 1, 0, previous) == SDLK_RETURN); CHK(im_menu_key(&g, ks, 1, 500, previous) == 0);
   ks[SDL_SCANCODE_J] = 0; CHK(im_menu_key(&g, ks, 1, 0, previous) == 0);
   ks[SDL_SCANCODE_K] = 1; CHK(im_menu_key(&g, ks, 0, 0, previous) == 0); CHK(im_menu_key(&g, ks, 1, 0, previous) == 0);   /* held as it opened */
   ks[SDL_SCANCODE_K] = 0; im_menu_key(&g, ks, 1, 0, previous); ks[SDL_SCANCODE_K] = 1; CHK(im_menu_key(&g, ks, 1, 0, previous) == SDLK_ESCAPE);
   ks[SDL_SCANCODE_K] = 0; im_menu_key(&g, ks, 1, 0, previous);
   g_im_dev.mouse_y = -100;   /* -0.195 */
   CHK(im_menu_key(&g, ks, 1, 91, previous) == 0); CHK(im_menu_key(&g, ks, 1, 92, previous) == SDLK_UP);
   g_im_dev.mouse_y = 100; CHK(im_menu_key(&g, ks, 1, 92, previous) == SDLK_DOWN);
   g_im_dev.mouse_y = 64; CHK(im_menu_key(&g, ks, 1, 92, previous) == 0);   /* 0.125: not past */
   g_im_dev.mouse_y = 0; g_im_dev.mouse_x = -100;
   CHK(im_menu_key(&g, ks, 1, 45, previous) == 0); CHK(im_menu_key(&g, ks, 1, 46, previous) == SDLK_LEFT);
   g_im_dev.mouse_x = 100; CHK(im_menu_key(&g, ks, 1, 46, previous) == SDLK_SPACE); CHK(im_menu_key(&g, ks, 0, 46, previous) == 0);
   g_im_dev.mouse_y = 200; im_menu_recentre(&g, "menu_value"); CHK(g_im_dev.mouse_x == 0 && g_im_dev.mouse_y == 200);
   im_menu_recentre(&g, "menu_item"); CHK(g_im_dev.mouse_y == 0);
 }
 printf("inputmap: %d bindings, %d control rules, %s\n", m.nbinds, m.nrules, fails ? "FAILED" : "all checks passed"); return fails != 0;}
