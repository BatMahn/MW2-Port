/* glr.c - see glr.h. Draws through the render backend (rb.h); its shaders are shaders/world.vert / world.frag. */
#include "development.h"
#include "glr.h"
#include "fx.h"
#include "hud.h"
#include "dos_matrix.h"
#include "dos_raster.h"
#include "rb.h"
#include "rb_shaders.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FLOATS_PER_VERTEX 13 /* pos3 normal3 uv2 color3 texsel1 edge1 */

enum { GLR_WORLD, GLR_ACTORS, GLR_TERRAIN, GLR_SKY, GLR_LAYERS };
typedef struct glr_scaled_model {
    struct glr_scaled_model *next;
    int id;
    int32_t scale[3];
    wtb_model model;
} glr_scaled_model;
/* batches: 0..255 the surface slots, +0 untextured, +1 shadows, +2 unlit plain colours, then GLR_B0 + n the bank-0
 * bitmaps (colour type 3 billboards); textures: tex[0..255] surfaces, tex[256 + n] bank 0 */
#define GLR_B0      (GLR_SLOTS + 3)
#define GLR_TI      (GLR_B0 + GLR_SLOTS)    /* + n: the Titanium models' slot n (glr_set_titanium); textures tex[512 + n] */
#define GLR_TB      (GLR_TI + GLR_SLOTS)    /* + n: the Titanium bank-0 bitmap n (its models' colour type 3 billboards,
                                             * glr_set_titanium_extra); textures tex[768 + n] */
#define GLR_SHIELD  (GLR_TB + GLR_SLOTS)
#define GLR_BATCHES (GLR_SHIELD + 1)   /* 0: main mech or static world, 1: actors (re-uploaded per frame) */

/* A Titanium polygon coloured per vertex on the CPU, as mercsw does (glr_draw -> ti_colours): its fan's vertices are
 * first .. first + 3 (n - 2) - 1 in the layer's buffer (corner 0, j, j + 1 per triangle) */
typedef struct {
    int     first, n;
    uint8_t kind;      /* 1 lit (textured kinds 5-7: Gouraud, 0x1002ecaa + 0x1002f238), 2 colour kind 1 (a palette shade,
                        * 0x1002f5e3), 3 colour kind 2 (the shade with intensity 0xa0 / 0xd0; textures off only) */
    uint8_t c;         /* kinds 1 / 2: the shade's intensity >> 1; 1 (textured): the switched-off shade's (0xa0 / 0xd0) */
    uint8_t ramp;      /* kinds 1 / 2: the palette ramp x 16; 1 (textured): the switched-off shade's */
    uint8_t cls;       /* 1 (textured): its texture switch class (1 OBJECT, 2 TERRAIN, 0 none) - switched off, the kind 1
                        * shade (0x1001b47a..0x1001b4f3), drawn as kind 3 */
    uint8_t damage;    /* the location's damage nibble */
    float   nrm[3], v0[3];   /* kinds 1 / 2: the polygon's normal and corner 0 in the model's frame (game coordinates) */
} glr_tipoly;

/* The 3Dfx/S3 depth queue uses the corners, facing normal and object sphere.
 * An untextured polygon can affect the sort without selecting a texture format. */
typedef struct {
    float   c[WTB_MAX_POLY_VERTS][3], nrm[3], sph[4];
    int     first;     /* its first fan vertex in the layer's vbo (3 (n - 2) vertices: glr_view.alpha_blend's pass) */
    int16_t slot;      /* -1 for a polygon without an alternate texture reading */
    uint8_t n, apoly, cls, has_nrm;
} glr_fpoly;

typedef struct {
    float corner[WTB_MAX_POLY_VERTS][3], normal[3];
    int first, part, polygon, sequence, scene_order;
    uint16_t flags, outline_colour;   /* outline palette index + 1, zero for a filled face */
    uint8_t count;
    float sphere[4];
    uint8_t sort_only, cockpit, scrub, scrub_root, sprite, depth_mode, wire_ink, two_sided;
} glr_dos_face;

typedef struct {
    int first, count;
} glr_window_span;

typedef struct {
    rb_buf  vbo;       /* (the DOS look also reads it as its storage buffer, so a Gouraud fragment can read its whole polygon) */
    rb_buf  sph_vbo;   /* per vertex: its object's bounding sphere (GL centre, radius) for the view-distance cull */
    rb_buf  tic_vbo;   /* per vertex: the Titanium CPU colour (rgb) and its use (a: 0 none, 1 x the texel (lit), 2 the
                        * colour (a palette shade), 3 kind 2: the colour, drawn only with its textures off) */
    int     batch_first[GLR_BATCHES];   /* + GLR_SLOTS: untextured; + 1: shadows; + 2: unlit plain colours (type 0); GLR_B0 + n bank 0 */
    int     batch_count[GLR_BATCHES];
    int     batch_acount[GLR_SLOTS];    /* of a slot's count: its alpha-flag polygons, last (the ARGB4444 reading, tex_a) */
    int     vertex_count;
    float      *tic;       /* vertex_count x 4: what tic_vbo holds */
    float      *tipn;      /* vertex_count x 6: the GL position and the normal the lights use (lit polygons) */
    float      *tistat;    /* vertex_count x 3: the static lights' colour (lit polygons) */
    glr_tipoly *tip;
    int         tip_n, tic_static_ok, tic_dyn;
    glr_fpoly  *fp;        /* tex_cache_decide's polygons */
    int         fp_n;
    glr_dos_face *dos_faces;
    glr_window_span *windows;
    int window_count;
    int         dos_face_count, dos_depth_bound;
    size_t      dos_depth_offset;
    float       tic_key[24];   /* the static lights tistat was made with */
} glr_layer;

struct glr {
    rb_world_frame F;                       /* the program's uniform blocks (the OpenGL program's uniforms, same names) */
    rb_world_draw  D;
    rb_tex tex[GLR_SLOTS * 4];
    texture *const *bank0;                  /* glr_set_bank0 (the caller's array) */
    glr_layer layer[GLR_LAYERS];
    int separate_terrain;
    int pvr_materials;
    int sky_root;
    float layer_min[GLR_LAYERS][3], layer_max[GLR_LAYERS][3];
    rb_tex env_tex[2];                     /* 0 ground, 1 sky */
    rb_tex ground_flat;                    /* 1x1: the ground texture's average colour (terrain textures off) */
    rb_tex sky_flat;                       /* 1x1: the sky texture's average colour (Textured Sky off) */
    int    env_has[2];
    float  ground_colour[3];
    float  tile_sky, tile_ground;
    int    tex_w[GLR_SLOTS * 4], tex_h[GLR_SLOTS * 4], has_tex[GLR_SLOTS * 4];
    const texture *tex_src[GLR_SLOTS * 4];  /* skip re-uploading the same texture */
    const texture *slot_frame[GLR_SLOTS];   /* glr_slot_frame: the current frame of an animated slot (NULL: the slot's own) */
    /* the 3Dfx / S3 textures (texture.alt): a bank-1 slot's ARGB4444 reading for its polygons with the alpha flag (types
     * 8-11; tex[] holds the ARGB1555 one) - the engines read a texture by the flag of the polygon that uploads it (3Dfx
     * 0x10066a30, S3 0x10010170). A slot drawn both ways keeps, in the engines, whichever came first (3Dfx 0x10066e70
     * finds the texture by its data; S3 0x1000fff0): glr_view.tex_cache, tex_cache_decide, texture.upfmt */
    rb_tex tex_a[GLR_SLOTS];
    const texture *tex_asrc[GLR_SLOTS];
    const uint32_t *tex_buf[GLR_SLOTS];     /* the reading in tex[] (rgba or alt) */
    int    has_a[GLR_SLOTS];
    texture *const *ti_slots;               /* glr_set_titanium (the caller's array), NULL off */
    int    ti_camo[8];
    texture *const *ti_bank0;               /* glr_set_titanium_extra: the Titanium bank-0 bitmaps (billboards) */
    glr_ti_shade ti_shade;                  /* glr_set_titanium_extra: the palette shade of its colour type 1 polygons */
    uint8_t ti_pal[GLR_LAYERS][256][3];              /* per layer: the palette its colour kinds 1 / 2 shade in (set_layer) */

    float  center[3], radius;
    prj_archive *visual_archive;
    wtb_model *visual_models;
    uint8_t *visual_loaded;
    int visual_type, visual_count;
    glr_scaled_model *visual_scaled;
    /* the DOS edition */
    int    dos;
    int    dos_last_depth_mode;
    glr_dos_gouraud dos_gouraud;
    int    prog;                            /* RB_PROG_WORLD, or RB_PROG_WORLD_DOS for the DOS look (glr_use_variant) */
    rb_tex dos_tex;                         /* 256 x 17: rows 0-15 the LUMA table (as indices), row 16 the palette (RGB) */
    rb_tex dos_wire_tex;
    uint32_t *dos_wire_pixels;
    size_t dos_wire_capacity;
    /* the DOS cockpit set's polygons (glr_view: mech3d_part.dos_pit), in emission order: their world corners (game
     * coordinates) for the draw order (dos_pit_ranks) */
#define GLR_PIT_MAX 128
    int    pit_n, pit_nv[GLR_PIT_MAX];
    uint8_t pit_wire_ink[GLR_PIT_MAX];
    float  pit_v[GLR_PIT_MAX][WTB_MAX_POLY_VERTS][3];
    float  pit_normal[GLR_PIT_MAX][3];
    /* the palette fade of the 3D editions (0x1002ad50): textured polygons in a flat colour, untextured ones toward a
     * target palette by their palette index (glr_set_world_fade) */
    rb_tex ptab_tex;
    int    dsign;                           /* glr_set_damage_shade */
    float  tint[3], pfade;
    int    tint_on;
    /* the Titanium edition's sky dome (glr_set_skydome): triangles (pos, texel uv / (size - 1), slot) by slot */
    rb_tex dome_tex[GLR_SLOTS];
    float *dome_v;                          /* x, y, z, u, v per vertex (game coordinates, GL z) */
    int    dome_n, dome_first[GLR_SLOTS], dome_count[GLR_SLOTS], dome_has[GLR_SLOTS];
    int   *dome_pfirst, *dome_pcount, *dome_pslot, dome_np;   /* per polygon, in the record's order */
    uint8_t dos_img[17][256][4];
    /* the last DOS frame's projection integers (glr_dos_project): rows x mantissas (2.29 x 16 bits), shifts, the eye
     * (GL coordinates), the view's size; dos_ok once a DOS frame was drawn */
    int64_t dos_R[3][3];
    int     dos_sh[2], dos_vw, dos_vh, dos_ok;
    uint32_t dos_zhw;   /* zoom (16.16) x the half width: the view's +0x94 (MW2.EXE 0x3ef30) */
    float   dos_eye[3];
    /* sprites (weapon effects) */
    glr_particle *par;                      /* glr_set_particles */
    int    par_n, par_cap;
    float  par_alpha;
    glr_sprite spr[GLR_MAX_SPRITES];
    int    spr_n;
    const texture *spr_src[64];
    rb_tex spr_tex[64];
    unsigned spr_palette[64], dos_palette;
    int    spr_next;
    /* Colour kind 2 (0x2xxx) outlines in the 3D editions: sensor domes, lattices and rotor blades.
     * The engine's face colour hook returns ((w & 0xff0) >> 4) | 0x2000 (0x1002a4b0).
     * Per layer: the edges (game coordinates) and their colour. */
    float *kl[GLR_LAYERS];
    int    kl_n[GLR_LAYERS], kl_cap[GLR_LAYERS];
};

#define KL_F 16   /* an outline edge: two ends, RGB, part sphere, enhancement flag, palette index and DOS priority */

/* The program: shaders/world.vert and world.frag (the OpenGL 3.3 program's shaders, compiled offline for every backend
 * into src/rb_shaders.c; see scripts/gen_shaders.py). Its uniforms are r->F (rb_world_frame: the camera, lights, the
 * DOS projection - a few times a frame) and r->D (rb_world_draw: per batch), sent with each draw (glr_draw_arrays). */
#define U2(d, a, b) ((d)[0] = (a), (d)[1] = (b))
#define U3(d, a, b, c) ((d)[0] = (a), (d)[1] = (b), (d)[2] = (c))
#define U4(d, a, b, c, e) ((d)[0] = (a), (d)[1] = (b), (d)[2] = (c), (d)[3] = (e))
#define UV(d, s, n) memcpy((d), (s), (n) * sizeof(float))

/* glDrawArrays with the program's uniforms as they are now (u_first: the vertex shader's gl_VertexID base) */
static void glr_draw_arrays(glr *r, int first, int count)
{
    r->D.u_first = first;
    /* The horizon and RGBA effects use the world program without DOS rasterization. */
    rb_program(r->D.u_horizon || !r->F.u_dos ? RB_PROG_WORLD : r->prog);
    rb_uniforms(0, &r->F, sizeof r->F);
    rb_uniforms(1, &r->D, sizeof r->D);
    rb_draw(first, count);
}

/* glBindTexture on unit 0 with its filters (the OpenGL renderer set them on the bound texture before each draw) */
static void glr_bind(rb_tex t, int minf, int magf)
{
    rb_texture(0, t);
    rb_tex_filter(t, minf, magf);
}

static void glr_wire_colour(glr *r, int actors)
{
    if (r->dos) {
        const uint8_t *rgb = r->dos_img[16][actors ? 7 : 8];
        U4(r->D.u_wire, rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, 2.0f);
    } else if (actors) {
        U4(r->D.u_wire, 0, 48.0f / 255.0f, 215.0f / 255.0f, 1.0f);
    } else {
        U4(r->D.u_wire, 60.0f / 255.0f, 0, 0, 1.0f);
    }
}
/* a layer's buffers (glBindVertexArray of the layer's VAO) */
static void glr_bind_layer(const glr *r, int li);
/* the transient vertices (env_vertex layout) drawn from the frame's stream: the sphere and Titanium colour zero, as the
 * OpenGL renderer's constant attributes 6 / 7 */
static void glr_bind_stream(size_t off)
{
    rb_vertex(0, RB_STREAM, off);
    rb_vertex(1, 0, 0);
    rb_vertex(2, 0, 0);
    rb_storage(0);
}
static size_t glr_stream(const float *v, size_t floats)
{
    size_t off;
    void *p = rb_stream(floats * sizeof(float), &off);
    memcpy(p, v, floats * sizeof(float));
    return off;
}

/* the program for the look: the DOS look's variant (DOS_LOOK 1) or the others' (glr_set_dos switches) */
static void glr_use_variant(glr *r, int dos)
{
    r->prog = dos ? RB_PROG_WORLD_DOS : RB_PROG_WORLD;
}

glr *glr_create(void)
{
    glr *r = calloc(1, sizeof *r);
    int l, k;
    if (!r) return NULL;
    glr_use_variant(r, 0);
    for (l = 0; l < GLR_LAYERS; l++) {
        r->layer[l].vbo = rb_buf_new();
        r->layer[l].sph_vbo = rb_buf_new();
        r->layer[l].tic_vbo = rb_buf_new();
    }
    for (k = 0; k < GLR_SLOTS * 4; k++) r->tex[k] = rb_tex_new();
    for (k = 0; k < GLR_SLOTS; k++) r->tex_a[k] = rb_tex_new();
    for (k = 0; k < 2; k++) r->env_tex[k] = rb_tex_new();
    for (k = 0; k < 64; k++) r->spr_tex[k] = rb_tex_new();
    for (k = 0; k < GLR_SLOTS; k++) r->dome_tex[k] = rb_tex_new();
    r->dos_tex = rb_tex_new();
    r->ptab_tex = rb_tex_new();
    return r;
}

void glr_destroy(glr *r)
{
    int k;
    if (!r) return;
    glr_set_visual_archive(r, NULL);
    for (k = 0; k < GLR_SLOTS * 4; k++) rb_tex_delete(r->tex[k]);
    for (k = 0; k < GLR_SLOTS; k++) rb_tex_delete(r->tex_a[k]);
    for (k = 0; k < 2; k++) rb_tex_delete(r->env_tex[k]);
    rb_tex_delete(r->ground_flat); rb_tex_delete(r->sky_flat);
    rb_tex_delete(r->dos_tex);
    rb_tex_delete(r->dos_wire_tex);
    free(r->dos_wire_pixels);
    rb_tex_delete(r->ptab_tex);
    for (k = 0; k < 64; k++) rb_tex_delete(r->spr_tex[k]);
    for (k = 0; k < GLR_SLOTS; k++) rb_tex_delete(r->dome_tex[k]);
    free(r->dome_v);
    free(r->dome_pfirst); free(r->dome_pcount); free(r->dome_pslot);
    free(r->par);
    for (k = 0; k < GLR_LAYERS; k++) {
        rb_buf_delete(r->layer[k].vbo);
        rb_buf_delete(r->layer[k].sph_vbo);
        rb_buf_delete(r->layer[k].tic_vbo);
        free(r->kl[k]);
        free(r->layer[k].tic); free(r->layer[k].tipn); free(r->layer[k].tistat); free(r->layer[k].tip); free(r->layer[k].fp);
        free(r->layer[k].dos_faces);
        free(r->layer[k].windows);
    }
    free(r);
}

static void glr_bind_layer(const glr *r, int li)
{
    const glr_layer *L = &r->layer[li];
    rb_vertex(0, L->vbo, 0);
    rb_vertex(1, L->sph_vbo, 0);
    rb_vertex(2, L->dos_depth_bound ? RB_STREAM : L->tic ? L->tic_vbo : 0,
              L->dos_depth_bound ? L->dos_depth_offset : 0);
    rb_storage(r->dos ? L->vbo : 0);
}

static const texture *asrc[GLR_SLOTS];   /* set_layer's texture average cache (glr_flush_textures clears it) */
static float aval[GLR_SLOTS][3];
void glr_flush_textures(glr *r)
{
    memset(asrc, 0, sizeof asrc);
    if (r) { memset(r->tex_src, 0, sizeof r->tex_src); memset(r->tex_w, 0, sizeof r->tex_w); memset(r->spr_src, 0, sizeof r->spr_src); memset(r->slot_frame, 0, sizeof r->slot_frame);
             memset(r->tex_asrc, 0, sizeof r->tex_asrc); memset(r->has_a, 0, sizeof r->has_a); }
}

#ifndef MW2_RELEASE
static int g_billboards;   /* TEST ONLY: colour type 3 billboards in the last static (world) layer */
#endif

static void upload_texture(glr *r, int slot, const texture *t);
static void upload_alpha_reading(glr *r, int slot, const texture *t);
void glr_slot_frame(glr *r, int slot, const texture *t)
{
    if (!r || slot < 0 || slot >= GLR_SLOTS || r->slot_frame[slot] == t) return;
    r->slot_frame[slot] = t;
    if (t && r->has_tex[slot]) upload_texture(r, slot, t);   /* a slot the layers draw with */
    if (t && r->has_a[slot]) upload_alpha_reading(r, slot, t);
}

/* a 3Dfx / S3 bank-1 slot's ARGB4444 reading (tex_a; texture.alt) for its polygons with the alpha flag */
static void upload_alpha_reading(glr *r, int slot, const texture *t)
{
    r->has_a[slot] = t && t->alt;
    if (!r->has_a[slot] || r->tex_asrc[slot] == t) return;
    r->tex_asrc[slot] = t;
    rb_tex_image_abgr(r->tex_a[slot], t->w, t->h, t->alt4444 ? t->alt : t->rgba, 1);
    rb_tex_wrap(r->tex_a[slot], RB_REPEAT, RB_REPEAT);
}

static void upload_texture(glr *r, int slot, const texture *t)
{
    /* a 3Dfx / S3 bank-1 texture: tex[] its ARGB1555 reading, for the polygons without the alpha flag (texture.alt) */
    const uint32_t *px = !t ? NULL : slot < GLR_SLOTS && t->alt && !t->alt4444 ? t->alt : t->rgba;
    r->has_tex[slot] = t != NULL;
    if (!t || (r->tex_src[slot] == t && r->tex_w[slot] == t->w && (slot >= GLR_SLOTS || r->tex_buf[slot] == px))) return;
    r->tex_src[slot] = t;
    if (slot < GLR_SLOTS) r->tex_buf[slot] = px;
    r->tex_w[slot] = t->w;
    r->tex_h[slot] = t->h;
    rb_tex_image_abgr(r->tex[slot], t->w, t->h, px, !r->dos);
    rb_tex_wrap(r->tex[slot], RB_REPEAT, RB_REPEAT);
}

/* An object's bounding sphere in GL coordinates (engine 0x10029060: the centre of its vertices' box, the radius the
 * farthest vertex from it), for the view-distance cull */
static void part_sphere(const mech3d_part *part, int dos, float out[4])
{
    const wtb_object *o = &part->model.objects[0];
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f}, r2 = 0, (*w)[3];
    float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
    int k, c;
    out[0] = out[1] = out[2] = out[3] = 0;
    if (o->vert_count <= 0 || !(w = malloc((size_t)o->vert_count * sizeof *w))) return;
    for (k = 0; k < o->vert_count; k++) {
        const wtb_vertex *vertex = &o->verts[k];
        float vx = (float)wtb_vertex_x(vertex, dos), vy = (float)wtb_vertex_y(vertex, dos), vz = (float)wtb_vertex_z(vertex, dos);
        if (part->has_rot) {
            const float *R = part->rot;
            w[k][0] = R[0] * vx + R[1] * vy + R[2] * vz + (float)part->pos[0];
            w[k][1] = R[3] * vx + R[4] * vy + R[5] * vz + (float)part->pos[1];
            w[k][2] = -(R[6] * vx + R[7] * vy + R[8] * vz + (float)part->pos[2]);
        } else {
            w[k][0] = cy * vx + sy * vz + (float)part->pos[0];
            w[k][1] = vy + (float)part->pos[1];
            w[k][2] = -(-sy * vx + cy * vz + (float)part->pos[2]);
        }
        for (c = 0; c < 3; c++) { if (w[k][c] < mn[c]) mn[c] = w[k][c]; if (w[k][c] > mx[c]) mx[c] = w[k][c]; }
    }
    for (c = 0; c < 3; c++) out[c] = (mn[c] + mx[c]) * 0.5f;
    for (k = 0; k < o->vert_count; k++) {
        float dx = w[k][0] - out[0], dy = w[k][1] - out[1], dz = w[k][2] - out[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > r2) r2 = d2;
    }
    out[3] = sqrtf(r2) + 1.0f;   /* > 0: culled by distance */
    free(w);
}

/* A Titanium colour kind 1 polygon's palette shade (mercsw 0x1001b5e4 -> 0x1002f5e3, the 16-bit build's DOS-style
 * level): L = the LITE ambient (0x10248b0c) + max(0, I x globalintensity / 128) - the LITE's term when it has one
 * (0x10097cb4), or a point light at the eye when its vector is 888888 x 3 (0x100ad320 -> the camera position
 * 0x1009e954, 0x1002f641) -; less (depth / LITE range) >> 4 when the range is > 1e-7 (0x1002f6cb; depth = the polygon's
 * deepest corner, 0x100575d3..0x1005761f), at least 0; then with Multiple Lights (0x10097cb8) and L < 0x80 each
 * explosion / projectile light whose +-radius box holds one of its corners (0x1002eb36) adds its I as a point light,
 * unscaled, until L reaches 0x80 (0x1002f70a..0x1002f7ba); level = L x ((w & 0xff) >> 1) / 0x440, 0..15. Without the
 * LITE: 8. The polygon's normal and corner 0 are in the MODEL's frame (poly +8, vertex +0), the lights in the world's,
 * as the engine has them. */
/* I (0x10056e9b -> 0x10056f13): 128 (n . v) clamped to +-127 (ftol, the short clamp), v a directional light's vector as
 * stored (0x10057a80), else (light - corner 0) / its engine length (0x100462fe; within 1e-7 of it: 127) */
static int ti_shade_i(const float n[3], const float v0[3], const float lv[3], int dir)
{
    float d;
    int I;
    if (dir) d = 128.0f * (n[0] * lv[0] + n[1] * lv[1] + n[2] * lv[2]);
    else {
        float dx = lv[0] - v0[0], dy = lv[1] - v0[1], dz = lv[2] - v0[2];
        float ax = fabsf(dx), ay = fabsf(dy), az = fabsf(dz), mx = ax > ay ? (ax > az ? ax : az) : (ay > az ? ay : az);
        float len = mx + (ax + ay + az - mx) * 0.25f;
        if (ax < 1e-7f && ay < 1e-7f && az < 1e-7f) return 127;
        d = 128.0f * (n[0] * dx + n[1] * dy + n[2] * dz) / len;
    }
    d = d < -32768.0f ? -32768.0f : d > 32767.0f ? 32767.0f : d;
    I = (int)d;
    return I < -127 ? -127 : I > 127 ? 127 : I;
}
/* L before the fog and the Multiple Lights terms; eye: the camera in game coordinates (NULL: none known) */
static int ti_shade_base(const glr_ti_shade *sh, const float n[3], const float v0[3], const float *eye)
{
    int L = (int)sh->amb, I;
    if (sh->eye && eye) I = ti_shade_i(n, v0, eye, 0);   /* (0x1002f641: the vector replaced, 0x10248b00 = 0: a point) */
    else if (sh->light) I = ti_shade_i(n, v0, sh->lvec, sh->dir);
    else return L;
    I = I * sh->gi / 128;   /* (imul, cdq / and 0x7f / sar 7: toward zero) */
    return I > 0 ? L + I : L;
}
static int ti_shade_finish(int L, int c)
{
    int lev = L * c / 0x440;
    return lev < 1 ? 0 : lev > 15 ? 15 : lev;
}
static int ti_shade_level(const glr *r, const wtb_object *o, const wtb_poly *q, int c)
{
    const glr_ti_shade *sh = &r->ti_shade;
    const wtb_vertex *v0 = &o->verts[q->idx[0]];
    const float c0[3] = {(float)v0->x, (float)v0->y, (float)v0->z};
    if (!sh->on) return 8;
    return ti_shade_finish(q->n >= 3 ? ti_shade_base(sh, q->normal, c0, NULL) : (int)sh->amb, c);
}

/* The three corners MW2.EXE takes a polygon's normal from (0x380a0, at the model's load - after the OBJ scale, 0x4fef0):
 * a triangle its corners 0, 1, 2; a larger polygon its longest edge P0 -> P1 (|dx|, |dy|, |dz| as (4 max + the other
 * two) >> 2; the edges idx[k] -> idx[k + 1] from k = n - 1 down, the first longest kept) and the corner C (from idx[n - 1]
 * down, P0 / P1 skipped) whose cross product's bit length (0x3a4b9's return: the top bit of |x| | |y| | |z|) is the
 * first strictly largest, stopping at one above 16. The normal is -cross(P1 - P0, C - P1) (0x3a4b9). A mountain's
 * non-planar quads (PROVMTN2) light by it, not by corners 0-2 */
void glr_dos_normal_corners(const wtb_object *o, const wtb_poly *q, int *a, int *b, int *c)
{
    int n = q->n, k, best = -1, len = 0, i;
    *a = q->idx[0]; *b = q->idx[1]; *c = q->idx[2];
    if (n <= 3) return;
    for (k = n - 1; k >= 0; k--) {   /* 0x38183: ebx the corner after idx[k] */
        const wtb_vertex *p = &o->verts[q->idx[(k + 1) % n]], *s = &o->verts[q->idx[k]];
        int dx = abs(wtb_vertex_x(p, 1) - wtb_vertex_x(s, 1));
        int dy = abs(wtb_vertex_y(p, 1) - wtb_vertex_y(s, 1));
        int dz = abs(wtb_vertex_z(p, 1) - wtb_vertex_z(s, 1)), t, l;
        if (dx < dy) { t = dx; dx = dy; dy = t; }
        if (dx < dz) { t = dx; dx = dz; dz = t; }
        l = (dx * 4 + dy + dz) >> 2;
        if (l > len) { len = l; *a = q->idx[k]; *b = q->idx[(k + 1) % n]; }
    }
    if (len == 0) return;
    for (i = n - 1; i >= 0; i--) {   /* 0x3821d */
        const wtb_vertex *P0 = &o->verts[*a], *P1 = &o->verts[*b], *C = &o->verts[q->idx[i]];
        int64_t x, y, z;
        uint64_t m;
        int e = 0;
        if (q->idx[i] == *a || q->idx[i] == *b) continue;
        const int edge_x = wtb_vertex_x(P1, 1) - wtb_vertex_x(P0, 1);
        const int edge_y = wtb_vertex_y(P1, 1) - wtb_vertex_y(P0, 1);
        const int edge_z = wtb_vertex_z(P1, 1) - wtb_vertex_z(P0, 1);
        const int corner_x = wtb_vertex_x(C, 1) - wtb_vertex_x(P1, 1);
        const int corner_y = wtb_vertex_y(C, 1) - wtb_vertex_y(P1, 1);
        const int corner_z = wtb_vertex_z(C, 1) - wtb_vertex_z(P1, 1);
        x = (int64_t)edge_y * corner_z - (int64_t)corner_y * edge_z;
        y = (int64_t)edge_z * corner_x - (int64_t)corner_z * edge_x;
        z = (int64_t)edge_x * corner_y - (int64_t)corner_x * edge_y;
        m = (uint64_t)(x < 0 ? -x : x) | (uint64_t)(y < 0 ? -y : y) | (uint64_t)(z < 0 ? -z : z);
        while (m >> (e + 1)) e++;
        if (e > best) { best = e; *c = q->idx[i]; }
        if (e > 16) break;
    }
}

static int terrain_part(const mech3d_part *part)
{
    /* Terrain tiles, ground collision surfaces, and paved surfaces. */
    return (part->objtype & 0x800) || part->coll == 5 || (part->objtype & 0xf0) == 0x90;
}

static int scene_layer(const glr *r, const mech3d_part *part, int sky)
{
    if (r->dos && sky) return GLR_SKY;
    return r->separate_terrain && terrain_part(part) ? GLR_TERRAIN : GLR_WORLD;
}

void glr_set_visual_archive(glr *r, prj_archive *archive)
{
    if (r->visual_archive == archive) return;
    for (int i = 0; i < r->visual_count; i++) wtb_free(&r->visual_models[i]);
    free(r->visual_models);
    free(r->visual_loaded);
    while (r->visual_scaled) {
        glr_scaled_model *entry = r->visual_scaled;
        r->visual_scaled = entry->next;
        wtb_free(&entry->model);
        free(entry);
    }
    r->visual_models = NULL;
    r->visual_loaded = NULL;
    r->visual_archive = NULL;
    r->visual_count = 0;
    if (!archive) return;
    const int type = prj_find_type(archive, "POLY");
    if (type < 0) return;
    int count = 0;
    for (int i = 0; i < prj_symbol_count(archive, type); i++) {
        const int id = prj_symbol_id(archive, type, i);
        if (id >= count) count = id + 1;
    }
    if (!count) return;
    wtb_model *models = calloc((size_t)count, sizeof *models);
    uint8_t *loaded = calloc((size_t)count, 1);
    if (!models || !loaded) { free(models); free(loaded); return; }
    r->visual_archive = archive;
    r->visual_type = type;
    r->visual_count = count;
    r->visual_models = models;
    r->visual_loaded = loaded;
}

static void load_visual_model(glr *r, int id, wtb_model *out)
{
    prj_record record;
    if (prj_read(r->visual_archive, r->visual_type, id, &record) != PRJ_OK) return;
    wtb_parse(record.data, record.size, out);
    prj_record_free(&record);
}

const wtb_model *glr_visual_model(glr *r, const mech3d_part *part)
{
    const wtb_model *original = &part->model;
    if (!r->visual_archive || !original->object_count || original->extended == !r->dos ||
        !part->model_name[0] || part->ti)
        return original;
    const int id = prj_find_id(r->visual_archive, r->visual_type, part->model_name);
    if (id <= 0 || id >= r->visual_count) return original;
    if (!r->visual_loaded[id]) {
        r->visual_loaded[id] = 1;
        load_visual_model(r, id, &r->visual_models[id]);
    }
    const wtb_model *model = &r->visual_models[id];
    if (!model->object_count || model->extended != !r->dos) return original;

    int32_t scale[3];
    for (int c = 0; c < 3; c++) scale[c] = part->model_scale[c] ? part->model_scale[c] : 1;
    if (scale[0] == 1 && scale[1] == 1 && scale[2] == 1) return model;
    for (glr_scaled_model *e = r->visual_scaled; e; e = e->next)
        if (e->id == id && !memcmp(e->scale, scale, sizeof scale))
            return e->model.object_count ? &e->model : original;
    glr_scaled_model *e = calloc(1, sizeof *e);
    if (!e) return original;
    e->id = id;
    memcpy(e->scale, scale, sizeof scale);
    load_visual_model(r, id, &e->model);
    for (int i = 0; i < e->model.object_count; i++) {
        wtb_object *obj = &e->model.objects[i];
        for (int j = 0; j < obj->vert_count; j++) {
            wtb_vertex *v = &obj->verts[j];
            v->x *= scale[0]; v->y *= scale[1]; v->z *= scale[2];
        }
    }
    e->next = r->visual_scaled;
    r->visual_scaled = e;
    return e->model.object_count ? &e->model : original;
}

/* MW2.EXE 0x3a658 gives collinear model faces a fixed-point normal of
 * (-1, -1, -1). They can still affect the order of equal-depth faces. */
static void dos_fallback_normal(const mech3d_part *part, float facing[3])
{
    dos_matrix pose = {0};
    if (!part->has_rot) {
        const int32_t yaw = (int32_t)llround((double)part->yaw * 65536.0);
        pose = dos_matrix_rotation(0, yaw, 0);
    } else if (part->has_dos_rot) {
        memcpy(pose.r, part->dos_rot, sizeof pose.r);
    } else {
        for (int i = 0; i < 9; i++) pose.r[i] = (int32_t)llround((double)part->rot[i] * 536870912.0);
    }
    const int32_t fallback[3] = {-1, -1, -1};
    int32_t normal[3];
    dos_matrix_point(&pose, fallback, normal);
    facing[0] = (float)-normal[0];
    facing[1] = (float)-normal[1];
    facing[2] = (float)normal[2];
}

static void dos_record_face(glr_dos_face *face, const mech3d_part *part,
                            int part_index, int polygon, int count, int first, unsigned flags)
{
    *face = (glr_dos_face){
        .first = first, .part = part_index, .polygon = polygon,
        .sequence = part->dos_draw_sequence, .scene_order = part->dos_scene_order,
        .flags = (uint16_t)flags, .count = (uint8_t)count,
        .depth_mode = part->dos_draw_flags & (DOS_DEPTH_AVERAGE | DOS_DEPTH_NEAREST),
        .sort_only = first < 0 || part->dos_pit,
        .cockpit = part->dos_pit != 0,
        .scrub = part->scrg != 0, .scrub_root = part->scrg_root != 0,
    };
}

static void dos_record_corner(float corner[3], const mech3d_part *part, const wtb_vertex *vertex, float cy, float sy)
{
    const float x = (float)wtb_vertex_x(vertex, 1), y = (float)wtb_vertex_y(vertex, 1), z = (float)wtb_vertex_z(vertex, 1);
    if (part->has_rot) {
        const float *rot = part->rot;
        for (int axis = 0; axis < 3; axis++)
            corner[axis] = rot[3 * axis] * x + rot[3 * axis + 1] * y + rot[3 * axis + 2] * z;
    } else {
        corner[0] = cy * x + sy * z;
        corner[1] = y;
        corner[2] = -sy * x + cy * z;
    }
    for (int axis = 0; axis < 3; axis++) corner[axis] += (float)part->pos[axis];
    corner[2] = -corner[2];
}

/* DOS queues the authored triangle before drawing a camera-facing sprite.
 * Retain both windings here so the normal view test picks the original one. */
static void dos_record_sprite(glr_dos_face *face, const mech3d_part *part, int pi,
                              const wtb_object *object, int polygon)
{
    const wtb_poly *poly = &object->polys[polygon];
    const float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
    dos_record_face(face, part, pi, polygon, 3, -1, part->dos_draw_flags);
    face->sprite = 1;
    for (int i = 0; i < 3; i++)
        dos_record_corner(face->corner[i], part, &object->verts[poly->idx[i]], cy, sy);
    float first[3], second[3];
    for (int i = 0; i < 3; i++) {
        first[i] = face->corner[1][i] - face->corner[0][i];
        second[i] = face->corner[2][i] - face->corner[1][i];
    }
    face->normal[0] = first[2] * second[1] - first[1] * second[2];
    face->normal[1] = first[0] * second[2] - first[2] * second[0];
    face->normal[2] = first[1] * second[0] - first[0] * second[1];
}

static void dos_cockpit_point(const dos_matrix *pose, const wtb_vertex *vertex, float position[3])
{
    const int32_t local[3] = {wtb_vertex_x(vertex, 1), wtb_vertex_y(vertex, 1), wtb_vertex_z(vertex, 1)};
    int32_t world[3];
    dos_matrix_point(pose, local, world);
    for (int axis = 0; axis < 3; axis++) position[axis] = (float)world[axis];
}

/* Silver Staff's isolated tower has a hollow projection facing west.
 * Close its outer end for 3D editions only, using the side panel material.
 * Check all four corners so replacement models keep their own geometry. */
static int silver_staff_end(const glr *r, const mech3d_part *part, const wtb_object *o, wtb_poly *end)
{
    if (r->dos || o->poly_count != 14 || o->vert_count < 8 ||
        strcmp(part->rec, "SILVARE1") || strcmp(part->model_name, "S_BSPRSL")) return 0;
    static const uint16_t corners[] = {5, 2, 1, 6};
    for (int i = 0; i < 4; i++) {
        const wtb_vertex *v = &o->verts[corners[i]];
        if (v->x != -3333 || v->y != (i == 1 || i == 2 ? 2500 : 1000) ||
            v->z != (i < 2 ? -139 : 861)) return 0;
    }
    if (end) {
        *end = o->polys[1];
        end->n = 4;
        memcpy(end->idx, corners, sizeof corners);
        end->normal[0] = 1.0f; /* WTB stores inward normals. */
        end->normal[1] = end->normal[2] = 0.0f;
    }
    return 1;
}

static int set_layer(glr *r, int li, const mech3d *m, const uint8_t palette[256][3],
                     texture *const slots[GLR_SLOTS], int camo, int clan, int bounds)
{
    const int ti_world_normals = mw2_development_env("MW2_TEST_TI_WORLDN") != NULL;   /* TEST ONLY: turn them as the 3D editions do */
    const int test_lit8 = mw2_development_env("MW2_TEST_LIT_8") != NULL;   /* TEST ONLY: colour type 8 lit (the port before) */
    glr_layer *L = &r->layer[li];
    size_t cap = 0, n = 0, *count, *pos;
    float *buf = NULL, *sph = NULL, *tic = NULL, *tipn = NULL, psph[4] = {0, 0, 0, 0}, mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    glr_tipoly *tip = NULL;
    glr_fpoly *fp = NULL;
    glr_dos_face *dos_faces = NULL;
    glr_window_span *windows = NULL;
    int window_faces = 0, window_count = 0;
    int dos_count = 0, dos_points = 0;
    int pi, k, j, a, pass, b, tip_n = 0, tip_cap = 0, pit_o = -1, apoly, fp_n = 0, fp_cap = 0;
    size_t acount[GLR_SLOTS], apos[GLR_SLOTS];
    int cache_geometry = 0;
    for (b = 0; b < GLR_SLOTS && slots && !cache_geometry; b++)
        cache_geometry = slots[b] && slots[b]->alt;

    memset(acount, 0, sizeof acount);
    memset(apos, 0, sizeof apos);
    r->kl_n[li] = 0;
    for (pi = 0; pi < m->part_count; pi++) {
        const mech3d_part *part = &m->parts[pi];
        if (part->dos_draw_point) {
            dos_points += li == GLR_ACTORS;
            continue;
        }
        const wtb_model *pm = r->ti_slots && part->ti_model ? part->ti_model : glr_visual_model(r, part);
        const wtb_object *o;
        const int sky = li != GLR_ACTORS && mech3d_part_in_tree(m, pi, r->sky_root);
        if (li != GLR_ACTORS && li != scene_layer(r, part, sky)) continue;
        if (pm->object_count <= 0) continue;   /* (a Titanium object with no model) */
        o = &pm->objects[r->dos && li != GLR_ACTORS && pm == &part->model ? part->dos_draw_object : 0];
        if (silver_staff_end(r, part, o, NULL)) cap += 6;
        for (k = 0; k < o->poly_count; k++) {
            if (o->polys[k].n >= 3) cap += (size_t)(o->polys[k].n - 2) * 3 + (((o->polys[k].color >> 12) & 7) == 3 ? 6 : 0);
            else if (r->dos && (o->polys[k].n == 2 || (part->dos_scene_order && o->polys[k].n == 1))) dos_points++;
        }
    }
    buf = malloc((cap ? cap : 1) * FLOATS_PER_VERTEX * sizeof *buf);
    sph = malloc((cap ? cap : 1) * 4 * sizeof *sph);
    if (r->ti_slots) {
        tic = calloc((cap ? cap : 1) * 4, sizeof *tic);
        tipn = calloc((cap ? cap : 1) * 6, sizeof *tipn);
    }
    count = calloc(GLR_BATCHES, sizeof *count);
    pos = calloc(GLR_BATCHES, sizeof *pos);
    if (!buf || !sph || (r->ti_slots && (!tic || !tipn)) || !count || !pos) { free(buf); free(sph); free(tic); free(tipn); free(count); free(pos); return -1; }
#ifndef MW2_CLASSIC_MAC
    if (r->dos && (cap || dos_points) && r->dos_gouraud != GLR_DOS_GOURAUD_INTERPOLATED)
        dos_faces = malloc((cap / 3 + dos_points) * sizeof *dos_faces);
#endif
    if (r->ti_slots) memcpy(r->ti_pal[li], palette, sizeof r->ti_pal[li]);

    /* two passes: count triangles per texture batch, then write them grouped */
    for (pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            size_t acc = 0;
            if (window_faces) windows = malloc((size_t)window_faces * sizeof *windows);
            for (b = 0; b < GLR_BATCHES; b++) { pos[b] = acc; acc += count[b]; if (b < GLR_SLOTS) apos[b] = acc - acount[b]; }
            if (li == 1) r->pit_n = 0;
        }
        for (pi = 0; pi < m->part_count; pi++) {
            const mech3d_part *part = &m->parts[pi];
            if (part->dos_draw_point) {
                if (pass == 1 && dos_faces && li == GLR_ACTORS) {
                    glr_dos_face *point = &dos_faces[dos_count++];
                    dos_record_face(point, part, pi, 0, 1, -1, 0);
                    point->wire_ink = 8;  /* DOS 0x38c4d: the DUMMY root has no unit colour flags. */
                    point->corner[0][0] = (float)part->pos[0];
                    point->corner[0][1] = (float)part->pos[1];
                    point->corner[0][2] = -(float)part->pos[2];
                    memcpy(point->sphere, point->corner[0], sizeof point->corner[0]);
                }
                continue;
            }
            /* DOS projects flat scenery at its authored height. */
            const int32_t world_y = part->pos[1] - (r->dos ? part->ground_draw_lift : 0);
            /* TEXTURES TITANIUM: a world object's Titanium model in place of its own; a Titanium mech's parts (ti) */
            const wtb_model *model = r->ti_slots && part->ti_model ? part->ti_model : glr_visual_model(r, part);
            const int ti = r->ti_slots && (part->ti || part->ti_model);
            const int interpolate_dos = r->dos_gouraud != GLR_DOS_GOURAUD_EXACT && !part->dos_pit;
            const int draw_object = r->dos && li != GLR_ACTORS && model == &part->model ? part->dos_draw_object : 0;
            const wtb_object *o = model->object_count > 0 ? &model->objects[draw_object] : NULL;
            const int monorail = r->dos && !model->extended && li != GLR_ACTORS &&
                                 strncmp(part->model_name, "S_BMNRL", 7) == 0 &&
                                 part->model_name[7] >= 'B' && part->model_name[7] <= 'G';
            const int iron_piston_dome = r->dos && li == GLR_SKY &&
                                        strcmp(part->rec, "BLONARE1") == 0 &&
                                        strcmp(part->model_name, "TL1MARDM") == 0;
            /* Keep the authored window geometry when using DOS face sorting. */
            const int training_window = !dos_faces && li != GLR_ACTORS &&
                                        (strcmp(part->rec, "TRNJAREA") == 0 || strcmp(part->rec, "TRNWAREA") == 0) &&
                                        (strcmp(part->model_name, "S_BWINDC") == 0 || strcmp(part->model_name, "S_BWINDD") == 0);
            const int training_outer_building = li != GLR_ACTORS &&
                                                (strncmp(part->rec, "TRNJARE", 7) == 0 || strncmp(part->rec, "TRNWARE", 7) == 0) &&
                                                part->rec[7] >= '6' && part->rec[7] <= '9';
            const int training_lower_window = training_outer_building && strcmp(part->model_name, "S_BWINDA") == 0;
            const int training_outer_window = !dos_faces && training_outer_building &&
                                              (training_lower_window || strcmp(part->model_name, "S_BWINDB") == 0);
            /* image enhancement, mode 0 (engine 0x1002a4b0, enhancement branch): by the object's type word (OBJ +44 ->
             * object +2) - 0x200 colour 7 (blue), 0x400 0xb (red), 0x100 by its class nibble (0 blue, 1-11 3 yellow, 12+
             * red), others the layer's (world 8, dark red); an active building blue (DOS capture) */
            int wire_code = 0;
            if (part->wire_dmg) wire_code = part->wire_dmg;   /* a mech location (class 0x100): its damage level, set by the caller */
            else if (part->objtype & 0x200) wire_code = 1;
            else if (part->objtype & 0x400) wire_code = 2;
            else if (part->objtype & 0x100) { int cn = (part->objtype & 0xf0) >> 4; wire_code = cn < 1 ? 1 : cn < 12 ? 3 : 2; }
            else if (part->wire_hi) wire_code = 1;
            static const uint8_t wire_palette[] = {0, 7, 11, 3, 8};
            const uint8_t wire_ink = wire_code ? wire_palette[wire_code] : li == GLR_ACTORS ? 7 : 8;
            const int shield = mech3d_is_force_shield(part);
            const int sky = li != GLR_ACTORS && mech3d_part_in_tree(m, pi, r->sky_root);
            if (li != GLR_ACTORS && li != scene_layer(r, part, sky)) continue;
            if (part->hidden || part->moving || part->facing || !o) continue;   /* moving: a path-carried world part, facing: a fire /
                                                                                 * smoke card - both drawn on the actor layer */
            dos_matrix cockpit_pose, scenery_yaw;
            const int fixed_scenery_yaw = pass == 1 && r->dos && !part->has_rot && part->node < 0 &&
                                          !model->extended && part->yaw != 0.0f;
            if (fixed_scenery_yaw) {
                const int32_t yaw = (int32_t)llround((double)part->yaw * 65536.0);
                scenery_yaw = dos_matrix_rotation(0, yaw, 0);
                scenery_yaw.p[0] = part->pos[0];
                scenery_yaw.p[1] = world_y;
                scenery_yaw.p[2] = part->pos[2];
            }
            const int fixed_cockpit = r->dos && part->dos_pit && part->has_dos_rot && !model->extended;
            if (pass == 1 && fixed_cockpit) {
                memcpy(cockpit_pose.r, part->dos_rot, sizeof cockpit_pose.r);
                memcpy(cockpit_pose.p, part->pos, sizeof cockpit_pose.p);
            }
            const int damage = part->dmg_nib > 0 && part->dmg_nib < 16 ? part->dmg_nib : 0;
            /* Keep the legacy 3D renderers' response, at half strength. DOS uses the full original nibble. */
            const int dnib = ti ? 0 : r->dos ? damage : (damage + 1) / 2;
            /* the texture switches by the object's type word (0x1002a768: DAT_1024e228 & type, and with the OBJECT bit 0x100
             * also class 5): OBJECT TEXTURES (0x100652f0: bits 0x100 mechs, 0x200) -> class 1, TERRAIN TEXTURES (0x10065340:
             * bit 0x800) -> class 2; other objects (type 0 rocks, buildings) keep their textures */
            int notex_cls = (li == 1 && part->objtype == 0) || (part->objtype & 0x300) || (part->objtype & 0xf0) == 0x50 ? 1
                          : (part->objtype & 0x800) ? 2 : 0;
            if (pass == 1) { part_sphere(part, r->dos, psph); if (sky) psph[3] = 0; if (mw2_development_env("MW2_DEBUG_SPH")) fprintf(stderr, "sph li%d %s %x %d %.0f %.0f %.0f %.0f\n", li, part->model_name, part->objtype, part->parent_obj, (double)psph[0], (double)psph[1], (double)psph[2], (double)psph[3]); }   /* tests */
            wtb_poly end;
            const int faces = o->poly_count + silver_staff_end(r, part, o, &end);
            for (k = 0; k < faces; k++) {
                const wtb_poly *q = k < o->poly_count ? &o->polys[k] : &end;
                /* In the normal view, the sprite pass draws the running light.
                 * Image Enhancement draws authored point and line primitives here. */
                if (pass == 1 && dos_faces && ((part->dos_scene_order && q->n == 1) || q->n == 2) &&
                    q->idx[0] < o->vert_count && q->idx[q->n - 1] < o->vert_count) {
                    glr_dos_face *primitive = &dos_faces[dos_count++];
                    const float angle = part->yaw * 3.14159265f / 180.0f;
                    dos_record_face(primitive, part, pi, k, q->n, -1, part->dos_draw_flags);
                    primitive->wire_ink = wire_ink;
                    for (int k2 = 0; k2 < q->n; k2++)
                        dos_record_corner(primitive->corner[k2], part, &o->verts[q->idx[k2]], cosf(angle), sinf(angle));
                    if (o->vert_count == 1) memcpy(primitive->sphere, primitive->corner[0], sizeof primitive->corner[0]);
                    else memcpy(primitive->sphere, psph, sizeof primitive->sphere);
                }
                float face[3], e1[3], e2[3], poly_col[3], ti_vmin;
                size_t pfirst;
                int c0, pidx, ti_flat, tk4, tk2, tik = 0, k2c = 0, k2cls = 0, ti_fx;
                const wtb_vertex *v0, *v1, *v2;
                int slot = q->color & 0xFF, batch = GLR_SLOTS;
                float ground_lift = 0.0f;
                float decal_offset[3] = {0, 0, 0};
                unsigned dos_depth_mode = part->dos_draw_flags & (DOS_DEPTH_AVERAGE | DOS_DEPTH_NEAREST);
                if (q->n < 3) continue;
                /* Titanium (mercsw 0x10053280, the draw by colour kind in the normal view): kind 2 has no case there - not drawn
                 * (lattices, rotor blades, shields, the hex glass) unless its object's texture switch is off (then the kind 1
                 * shade 0x1001b050 makes of it, v_ticm 3 below) or in image enhancement (0x10055a5d: outlines); kind 3 only
                 * with low nibble 0 or 3 (0x1004eef0) */
                tk2 = ti && ((q->color >> 12) & 7) == 2;
                if (ti && ((q->color >> 12) & 7) == 3 && (q->color & 0xf) != 0 && (q->color & 0xf) != 3) continue;
                if (!shield && !ti && (r->dos || model->extended) && ((q->color >> 12) & 15) == 2) {   /* an outline (r->kl) */
                    if (pass == 1) {
                        /* the colour bits 4-11 in both kinds of model: Sable Flame's dome 0x2c50 is index 0xc5, grey (SABL_NI
                         * 10,10,10) - the DOS models had taken bits 8-15, 0x2c (15,0,0): a red mesh (user report, 1.1.37) */
                        const int ci = (q->color >> 4) & 0xff;
                        glr_dos_face *outline = dos_faces && !part->dos_pit ? &dos_faces[dos_count] : NULL;
                        const int trial_grid = strncmp(part->model_name, "TL1HEXG", 7) == 0;
                        int e;
                        if (r->kl_n[li] + q->n > r->kl_cap[li]) {
                            int nc = r->kl_cap[li] + q->n + 1024;
                            float *g = realloc(r->kl[li], (size_t)nc * KL_F * sizeof *g);
                            if (!g) continue;
                            r->kl[li] = g; r->kl_cap[li] = nc;
                        }
                        if (outline) {
                            dos_record_face(outline, part, pi, k, q->n, -1, part->dos_draw_flags);
                            outline->wire_ink = wire_ink;
                            outline->outline_colour = (uint16_t)(ci + 1);
                            memcpy(outline->sphere, psph, sizeof outline->sphere);
                        }
                        for (e = 0; e < q->n; e++) {
                            const wtb_vertex *va = &o->verts[q->idx[e]], *vb = &o->verts[q->idx[(e + 1) % q->n]];
                            float *d = r->kl[li] + (size_t)r->kl_n[li] * KL_F;
                            const wtb_vertex *vv[2] = {va, vb};
                            int w2;
                            for (w2 = 0; w2 < 2; w2++) {
                                const wtb_vertex *vertex = vv[w2];
                                float x = (float)wtb_vertex_x(vertex, r->dos), y = (float)wtb_vertex_y(vertex, r->dos);
                                float z = (float)wtb_vertex_z(vertex, r->dos), *o3 = d + w2 * 3;
                                if (part->has_rot) {
                                    const float *R = part->rot;
                                    o3[0] = R[0] * x + R[1] * y + R[2] * z + (float)part->pos[0];
                                    o3[1] = R[3] * x + R[4] * y + R[5] * z + (float)world_y;
                                    o3[2] = R[6] * x + R[7] * y + R[8] * z + (float)part->pos[2];
                                } else {
                                    float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
                                    o3[0] = cy * x + sy * z + (float)part->pos[0];
                                    o3[1] = y + (float)world_y;
                                    o3[2] = -sy * x + cy * z + (float)part->pos[2];
                                }
                            }
                            if (outline) {
                                outline->corner[e][0] = d[0];
                                outline->corner[e][1] = d[1];
                                outline->corner[e][2] = -d[2];
                            }
                            d[6] = (float)palette[ci][0] / 255.0f; d[7] = (float)palette[ci][1] / 255.0f; d[8] = (float)palette[ci][2] / 255.0f;
                            memcpy(d + 9, psph, 4 * sizeof *d);   /* the part's sphere: the view-distance cull */
                            d[13] = (float)trial_grid;
                            d[14] = (float)ci;
                            d[15] = li != GLR_SKY && outline && (outline->flags & 1);
                            r->kl_n[li]++;
                        }
                        if (outline) {
                            int first, second, last;
                            glr_dos_normal_corners(o, q, &first, &second, &last);
                            const float *a0 = NULL, *a1 = NULL, *a2 = NULL;
                            for (e = 0; e < q->n; e++) {
                                if (q->idx[e] == first) a0 = outline->corner[e];
                                if (q->idx[e] == second) a1 = outline->corner[e];
                                if (q->idx[e] == last) a2 = outline->corner[e];
                            }
                            if (a0 && a1 && a2) {
                                float u[3], d[3];
                                for (int c = 0; c < 3; c++) { u[c] = a1[c] - a0[c]; d[c] = a2[c] - a1[c]; }
                                outline->normal[0] = u[2] * d[1] - u[1] * d[2];
                                outline->normal[1] = u[0] * d[2] - u[2] * d[0];
                                outline->normal[2] = u[1] * d[0] - u[0] * d[1];
                                dos_count++;
                            }
                        }
                    }
                    continue;
                }
                /* the 3D editions' colour words 0x8000-0xb000 (engine 0x10026e80) are textured polygons of slot 0x100 + the
                 * low byte (0x1002c880; bank 1, the surface slots) - not the type 3 billboard: the scrub records' ground
                 * patches (TNW1SCR1 0xbc38 V1_PLAIN, RUSTSCR1 / SABLSCR1 0xbc39). Unlit (edge code + 512 below): 0xb000
                 * (light 0x80000000) and 0x8000 (light 0xf with the perspective argument 0: 0x1002c880 lights a polygon only
                 * when that argument is set or the light is 0..14, never 0x80000000 - colour 255 otherwise); the same
                 * rule in the S3 (0x1001da40: 0x1001dd34..0x1001dd68), ATi (0x1002dcb0: 0x1002dfa1..0x1002dfd0) and
                 * Matrox (0x1005104c: 0x10051417..0x10051473) engines; PowerVR's colour classifier (0x100619a0) gives
                 * 0x8000 / 0xb000 the unlit material too. Type 7 with light 0xf would be unlit as well (not PowerVR):
                 * no 3D archive has one (the DOS archive's 0x7fxx are DOS-only; DOS lights every 5-7, MW2.EXE 0x38ae3) */
                const int hi_card = model->extended && !ti && (q->color & 0x8000) != 0;
                if (((q->color >> 12) & 7) == 3 && !hi_card && !part->shadow) {
                    /* colour type 3 (0x3240 ...): a billboard of bank-0 bitmap (w >> 4) & 0xff (engine 0x10026fc7 ->
                     * 0x1002a8e0): of the triangle's corners (by texel u / v) the foot (u 0, v > 0) and the top (u 0, v 0)
                     * make the vertical edge; the engine draws a screen square of that edge's projected length centred on
                     * it (the shader, edge code 1024), the whole bitmap, blended by its alpha, unlit (the third corner,
                     * u > 0, only orients the bitmap). The scrub records (TNJ1SCRI: tan_rk, tan_rk2, rrock, cact_2) are
                     * rocks and cacti; each is stored twice, once per winding (two-sided), and drawn once. No bitmap in
                     * the table: nothing drawn (0x1002c880 returns 0 for an empty bitmap entry, 0x1015f0f6 / f0f8) */
                    /* Titanium (0x1004ef4c, mode 0): the same corners (u 0: v 0 the top, v > 0 the foot) and square on
                     * the edge's screen length, corner UVs (0,0) (0,1) (1,1) (1,0) (0x1009dfe0); its bitmap from the
                     * Titanium bank 0 (0x10001375 without + 0x100), the vertex colour 0xc8 grey (drawn below) */
                    glr_dos_face *sprite = NULL;
                    if (pass == 1 && dos_faces && !part->dos_pit && q->n == 3) {
                        sprite = &dos_faces[dos_count++];
                        dos_record_sprite(sprite, part, pi, o, k);
                        sprite->wire_ink = wire_ink;
                        memcpy(sprite->sphere, psph, sizeof sprite->sphere);
                    }
                    int bs = (q->color >> 4) & 0xff, ft = -1, tp = -1, k2;
                    texture *const *bk = ti ? r->ti_bank0 : r->bank0;
                    const int bb0 = ti ? GLR_TB : GLR_B0;
                    const texture *bt = bk ? bk[bs] : NULL;
                    if (!bt || !bt->rgba || bt->w <= 0 || bt->h <= 0) continue;
                    if (k > 0 && o->polys[k - 1].color == q->color && o->polys[k - 1].n == q->n) {   /* the other winding */
                        int same = 1, k3, k4;
                        for (k3 = 0; k3 < q->n && same; k3++) {
                            int hit = 0;
                            for (k4 = 0; k4 < q->n; k4++) if (o->polys[k - 1].idx[k4] == q->idx[k3]) hit = 1;
                            same = hit;
                        }
                        if (same) {
                            /* Either winding can enter the DOS queue. They share the emitted quad. */
                            if (sprite && dos_count > 1 && sprite[-1].sprite &&
                                sprite[-1].part == pi && sprite[-1].polygon == k - 1) {
                                sprite->first = sprite[-1].first;
                                sprite->sort_only = sprite[-1].sort_only;
                            }
                            continue;
                        }
                    }
                    for (k2 = 0; k2 < q->n; k2++) {
                        const wtb_vertex *vv = &o->verts[q->idx[k2]];
                        if (vv->a != 0) continue;
                        if (vv->b == 0) tp = q->idx[k2]; else ft = q->idx[k2];
                    }
                    if (ft < 0 || tp < 0) continue;
                    if (pass == 0) { count[bb0 + bs] += 6; continue; }
                    if (sprite) {
                        sprite->first = (int)pos[bb0 + bs];
                        sprite->sort_only = 0;
                    }
                    {
                        const wtb_vertex *vf = &o->verts[ft], *vt = &o->verts[tp];
                        const int foot_x = wtb_vertex_x(vf, r->dos), foot_y = wtb_vertex_y(vf, r->dos), foot_z = wtb_vertex_z(vf, r->dos);
                        const int top_x = wtb_vertex_x(vt, r->dos), top_y = wtb_vertex_y(vt, r->dos), top_z = wtb_vertex_z(vt, r->dos);
                        const float dx = (float)(top_x - foot_x), dy = (float)(top_y - foot_y), dz = (float)(top_z - foot_z);
                        float h = sqrtf(dx * dx + dy * dy + dz * dz), foot[3], col[3] = {1, 1, 1};
                        static const int BBK[6] = {0, 1, 2, 0, 2, 3};   /* the engine's corners: two triangles */
                        static const int CORNER[6] = {0, 1, 2, 0, 1, 2}, MASK[6] = {5, 5, 5, 3, 3, 3};
                        if (part->has_rot) {
                            const float *R = part->rot;
                            float vx = (float)foot_x, vy = (float)foot_y, vz = (float)foot_z;
                            foot[0] = R[0] * vx + R[1] * vy + R[2] * vz + (float)part->pos[0];
                            foot[1] = R[3] * vx + R[4] * vy + R[5] * vz + (float)part->pos[1];
                            foot[2] = -(R[6] * vx + R[7] * vy + R[8] * vz + (float)part->pos[2]);
                        } else {
                            float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
                            foot[0] = cy * (float)foot_x + sy * (float)foot_z + (float)part->pos[0];
                            foot[1] = (float)(foot_y + part->pos[1]);
                            foot[2] = -(-sy * (float)foot_x + cy * (float)foot_z + (float)part->pos[2]);
                        }
                        float top[3];
                        if (part->has_rot) {
                            const float *R = part->rot;
                            float vx = (float)top_x, vy = (float)top_y, vz = (float)top_z;
                            top[0] = R[0] * vx + R[1] * vy + R[2] * vz + (float)part->pos[0];
                            top[1] = R[3] * vx + R[4] * vy + R[5] * vz + (float)part->pos[1];
                            top[2] = -(R[6] * vx + R[7] * vy + R[8] * vz + (float)part->pos[2]);
                        } else {
                            float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
                            top[0] = cy * (float)top_x + sy * (float)top_z + (float)part->pos[0];
                            top[1] = (float)(top_y + part->pos[1]);
                            top[2] = -(-sy * (float)top_x + cy * (float)top_z + (float)part->pos[2]);
                        }
                        if (r->dos && !model->extended) { col[0] = 4; col[1] = 0; col[2] = 255; }   /* DOS: the texels unshaded */
                        else glr_texture_average(bt, col);   /* the untextured view: the bitmap's colour */
                        for (a = 0; a < 6; a++) {
                            float *f = buf + pos[bb0 + bs] * FLOATS_PER_VERTEX;
                            int c, kc = BBK[a];
                            memcpy(sph + pos[bb0 + bs] * 4, psph, sizeof psph);
                            f[0] = foot[0]; f[1] = foot[1]; f[2] = foot[2];
                            f[3] = top[0]; f[4] = top[1]; f[5] = top[2];
                            f[6] = (kc == 1 || kc == 2) ? (float)bt->w : 0.0f; f[7] = kc >= 2 ? (float)bt->h : 0.0f;
                            if (ti) { f[6] = kc >= 2 ? (float)bt->w : 0.0f; f[7] = (kc == 1 || kc == 2) ? (float)bt->h : 0.0f; }   /* (0x1009dfe0: corners (0,0) (0,1) (1,1) (1,0); the flip for a corner u or v < 0, 0x1004f29f..0x1004f2ea, swaps the u
                                                                                                                                              * of corners 0 / 1 and 2 / 3 - equal in that table: no change) */
                            for (c = 0; c < 3; c++) f[8 + c] = part->tint ? (float)((part->tint >> (16 - 8 * c)) & 0xff) / 255.0f : col[c];
                            f[11] = (float)(kc + (ti ? 4 : 0));   /* (+ 4: the Titanium corners, VS) */
                            f[12] = (float)(1024 + CORNER[a] + 3 * MASK[a] + 32 * wire_code);
                            for (c = 0; c < 3; c++) {
                                float lo = f[c] < f[3 + c] ? f[c] : f[3 + c], hi = f[c] < f[3 + c] ? f[3 + c] : f[c];
                                if (lo - 0.5f * h < mn[c]) mn[c] = lo - 0.5f * h;
                                if (hi + 0.5f * h > mx[c]) mx[c] = hi + 0.5f * h;
                            }
                            pos[bb0 + bs]++;
                            n++;
                        }
                    }
                    continue;
                }
                if (slot == GLR_SLOT_CAMO) slot += camo + part->tex_offset;
                else if (slot == GLR_SLOT_INSIGNIA) slot += clan + part->tex_offset + part->world_clan;   /* engine 0x10042000 */
                if (model->extended && !part->flat && slot < GLR_SLOTS && slots && slots[slot] && (q->color & 0xFF) != 0xF0) batch = slot;
                if (ti) {
                    /* the Titanium colour word (mercsw 0x1001b050: kinds 2, 5, 6, 7 textured - 0x1001b346 -, the bitmap the low
                     * byte, 0x10053859); a unit's camouflage and insignia slots remapped by its star at load (0x100748ab: an
                     * even slot 0-0xa with the star's CAMO set c (map CAMO chunks {star, set}, 0x10073a6b) becomes slot + c
                     * for c 0 / 1, else base[c] + slot / 2, base 0x100a11e0 = {0, 1, 0x56, 0x66, 0x76, 0x86, 0xf3, 0xf9}; slot
                     * 0x3f + the star) - the star taken as the port's STAR value (tex_offset, INFERRED) */
                    static const int TI_CAMO_BASE[8] = {0, 1, 0x56, 0x66, 0x76, 0x86, 0xf3, 0xf9};
                    int ty = (q->color >> 12) & 7, ls = q->color & 0xff, star = part->tex_offset < 0 ? 0 : part->tex_offset > 7 ? 7 : part->tex_offset;
                    if (part->ti && ls <= 0xa && !(ls & 1)) { int cs = r->ti_camo[star] & 7; ls = cs < 2 ? ls + cs : TI_CAMO_BASE[cs] + ls / 2; }
                    else if (part->ti && ls == 0x3f) ls += star;
                    else if (!part->ti && ls == 0x3f) ls += part->ti_insignia;   /* a world object: its structure's team */
                    batch = GLR_SLOTS;
                    if (ty >= 5 && !part->flat && ls < GLR_SLOTS && r->ti_slots[ls]) batch = GLR_TI + ls;
                }
                if (r->dos && !model->extended) {   /* DOS bitmaps: types 5-7 bitmap = low byte; type 3 (scrub / effect cards,
                                                     * 0x3250 ...) bitmap = (word >> 4) & 0xff, transparent texels */
                    int ty = (q->color >> 12) & 7, bs = ty == 3 ? (q->color >> 4) & 0xff : q->color & 0xff;
                    /* DOS hulls use 0x7800 for star camouflage and 0x7814 for star insignia.
                     * INSTMAP1, for example, puts the Instant Action enemy camouflage in slot 1. */
                    if (ty >= 5 && (bs == GLR_SLOT_CAMO || bs == GLR_SLOT_INSIGNIA)) {
                        if (part->dos_scene_order) slot = bs + part->dos_world_tex_offset;
                        if (slot >= 0 && slot < GLR_SLOTS && slots && slots[slot]) bs = slot;
                    }
                    batch = GLR_SLOTS;
                    if ((ty >= 5 || ty == 3) && !part->flat && slots && slots[bs]) batch = bs;
                }
                if (part->shadow) batch = GLR_SLOTS + 1;   /* a shadow: drawn last, translucent */
                /* the 3D editions' type-0 polygons (colour word top nibble 0: the laser bolts 0x0070 / 0x00f0 / 0x00b0):
                 * engine 0x1002a4b0 -> 0x10026e80 -> 0x100272e0 - a flat palette colour (c >> 4) & 0xff at full
                 * intensity, unlit, untextured (LASER1 blue 7, LASER2 green 15, LASER3 red 11) */
                else if (model->extended && (q->color >> 12) == 0 && (q->color & 0xF) == 0) batch = GLR_SLOTS + 2;
                /* type 1 (0x1xxx): never textured - 0x1002a4b0 makes it 0x1000 | ((w >> 8) & 0xf) << 4 and 0x10026e80 draws
                 * palette entry ((w >> 8) & 0xf) << 4 | 0xf, lit (the T_1 pad / runway markings, 0x1c70 -> 0xcf) */
                else if (model->extended && (q->color >> 12) == 1) batch = GLR_SLOTS;
                const int face_rgb = !r->dos && !ti && model->extended && !part->shadow && (q->color >> 12) == 4;
                if (face_rgb) batch = GLR_SLOTS;
                /* colour slot 0xf0: a plain palette colour (colour >> 8), never textured - the cockpit frames' (repr 4) and
                 * many low-detail polygons use it with every kind of material, never with the textured hull material
                 * (0x98); the mission maps' own texture in slot 0xf0 (a clan crest) is not meant for them */
                /* a bank-1 polygon with the alpha flag (types 8-11, 0x10026e80): at the batch's end (acount), drawn with
                 * the slot's ARGB4444 reading (tex_a) */
                if (shield) batch = GLR_SHIELD;
                const int window = dos_faces && training_lower_window && batch == GLR_SLOTS;
                apoly = batch < GLR_SLOTS && model->extended && !r->dos && !ti && ((q->color >> 12) & 15) >= 8 && ((q->color >> 12) & 15) <= 11;
                if (pass == 0) {
                    count[batch] += (size_t)(q->n - 2) * 3;
                    if (apoly) acount[batch] += (size_t)(q->n - 2) * 3;
                    window_faces += window;
                    continue;
                }
                if (window && windows)
                    windows[window_count++] = (glr_window_span){(int)pos[batch], 3 * (q->n - 2)};
                if (apoly) { size_t sw = pos[batch]; pos[batch] = apos[batch]; apos[batch] = sw; }   /* (swapped back below) */
                v0 = &o->verts[q->idx[0]]; v1 = &o->verts[q->idx[1]]; v2 = &o->verts[q->idx[2]];
                if (r->dos && !model->extended && q->n > 3) {   /* DOS: the normal's corners (dos_normal_corners) */
                    int na, nb, nc;
                    glr_dos_normal_corners(o, q, &na, &nb, &nc);
                    v0 = &o->verts[na]; v1 = &o->verts[nb]; v2 = &o->verts[nc];
                }
                const int x0 = wtb_vertex_x(v0, r->dos), y0 = wtb_vertex_y(v0, r->dos), z0 = wtb_vertex_z(v0, r->dos);
                e1[0] = (float)(wtb_vertex_x(v1, r->dos) - x0);
                e1[1] = (float)(wtb_vertex_y(v1, r->dos) - y0);
                e1[2] = (float)(wtb_vertex_z(v1, r->dos) - z0);
                e2[0] = (float)(wtb_vertex_x(v2, r->dos) - x0);
                e2[1] = (float)(wtb_vertex_y(v2, r->dos) - y0);
                e2[2] = (float)(wtb_vertex_z(v2, r->dos) - z0);
                face[0] = e1[1] * e2[2] - e1[2] * e2[1];
                face[1] = e1[2] * e2[0] - e1[0] * e2[2];
                face[2] = e1[0] * e2[1] - e1[1] * e2[0];
                if (training_window || training_outer_window || (batch < GLR_SLOTS && (q->color & 0xff) == GLR_SLOT_INSIGNIA)) {
                    /* Lift decals with recessed geometry clear of their surfaces for depth-buffered draws. */
                    /* One outer facade is about 46 cm in front of its window. */
                    float offset = training_outer_window ? 60.0f : training_window ? 4.0f : 0.0f;
                    if (strcmp(part->model_name, "V_BDROPX") == 0) offset = 325.0f;
                    else if (strcmp(part->model_name, "DW1DECLR") == 0) offset = 12.0f;
                    if (offset > 0.0f) {
                        float len = sqrtf(face[0] * face[0] + face[1] * face[1] + face[2] * face[2]);
                        if (len > 0.0f) {
                            for (int c = 0; c < 3; c++) decal_offset[c] = face[c] * (-offset / len);
                            /* Keep the lifted insignia in front of the hull's depth plane. */
                            dos_depth_mode = DOS_DEPTH_NEAREST;
                        }
                    }
                }
                /* Rotating collinear edges in float can create a spurious normal. */
                const int degenerate = face[0] == 0.0f && face[1] == 0.0f && face[2] == 0.0f;
                const float cockpit_cross[3] = {face[0], face[1], -face[2]};
                int wface = 0;   /* face[] already in world (game) coordinates */
                if (r->dos && !model->extended && part->has_rot) {
                    /* DOS (one-sided, 0x3e1de): the posed polygon's own normal - a scaled object (the laser bolts, 3 x 3 x
                     * 12) would tilt a rotated model normal and cull faces seen along it */
                    const float *R = part->rot;
                    float t1[3], t2[3];
                    for (c0 = 0; c0 < 3; c0++) { t1[c0] = R[c0 * 3] * e1[0] + R[c0 * 3 + 1] * e1[1] + R[c0 * 3 + 2] * e1[2]; t2[c0] = R[c0 * 3] * e2[0] + R[c0 * 3 + 1] * e2[1] + R[c0 * 3 + 2] * e2[2]; }
                    face[0] = t1[1] * t2[2] - t1[2] * t2[1];
                    face[1] = t1[2] * t2[0] - t1[0] * t2[2];
                    face[2] = t1[0] * t2[1] - t1[1] * t2[0];
                    wface = 1;
                }
                if (ti) { face[0] = -face[0]; face[1] = -face[1]; face[2] = -face[2]; }   /* (outward: see mech3d_ti_normals) */
                {   /* textured: the vertex colour = the polygon's average texel colour, so the untextured view
                     * (Combat Variables TEXTURES off) shows each polygon in its texture's colours */
                    float pc[3];
                    /* a Titanium flat polygon (mercsw 0x10053280, palette colours 0x10286d40 straight into the vertices,
                     * no lights): kind 0 entry ((w >> 8) & 0xf) << 4 | ((w >> 4) & 0xf) (0x1001b3dc), kind 1 entry
                     * ramp x 16 + the palette shade (0x1001b7bd, ti_shade_level), kind 4 each vertex's own entry (its
                     * texel u, 0x100535d2 - set per vertex below; ramp x 16 + 8 stands for the polygon) */
                    const int tk = (q->color >> 12) & 7;
                    const texture *tt = batch >= GLR_TI && batch < GLR_TB ? r->ti_slots[batch - GLR_TI] : NULL;
                    /* kind 2 with its texture switch off (0x1001b47a..0x1001b4f3, the switch mask 0x1009e9a8 - INFERRED to be the
                     * 3D editions' OBJECT 0x300 / TERRAIN 0x800 bits): kind 1, ramp (w >> 8) & 0xf, intensity 0xa0 for a
                     * mech (type 0x100) or class 0x50 object, else 0xd0 */
                    /* The textured kinds 5-7 take the same branch (0x1001b466 handles types 0x2000 and 0x5000-0x7000 alike):
                     * switched off, kind 1 with that shade; else their bitmap w & 0xff (0x1001b4fc / 0x1001b50a). A mech
                     * part (the port's type 0 on the actor layer) is the engine's type 0x100 (INFERRED, as notex_cls) */
                    if (ti && (tk2 || tk >= 5)) {
                        const int ot = li == 1 && part->objtype == 0 ? 0x100 : part->objtype;
                        k2cls = (ot & 0x300) || (ot & 0xf0) == 0x50 ? 1 : (ot & 0x800) ? 2 : 0;
                        k2c = ((ot & 0x100) || (ot & 0xf0) == 0x50 ? 0xa0 : 0xd0) >> 1;
                    }
                    pidx = shield ? (q->color >> 4) & 0xff : ti ? (tk == 1 ? (((q->color >> 8) & 0xf) << 4) | ti_shade_level(r, o, q, (int)(q->color & 0xff) >> 1)
                                : tk2 ? (((q->color >> 8) & 0xf) << 4) | ti_shade_level(r, o, q, k2c)
                                : tk == 4 ? (((q->color >> 8) & 0xf) << 4) | 8 : (q->color >> 4) & 0xff)
                         : batch == GLR_SLOTS + 2 ? (q->color >> 4) & 0xff : model->extended && (q->color >> 12) == 1 ? (((q->color >> 8) & 0xf) << 4) | 0xf : q->color >> 8;
                    if (r->visual_archive && !r->dos && !model->extended && !ti && !shield)
                        pidx = tk == 0 || tk == 2 || tk == 3 ? (q->color >> 4) & 0xff :
                               ((q->color >> 8) & 0xf) * 16 + 8;
                    for (c0 = 0; c0 < 3; c0++) pc[c0] = (float)palette[pidx][c0] / 255.0f;
                    if (batch < GLR_SLOTS && slots[batch] && slots[batch]->rgba && slots[batch]->w > 0 && slots[batch]->h > 0)
                    {   /* the textures off: the whole bitmap's average (0x1002d330), cached by texture */
                        if (asrc[batch] != slots[batch]) { glr_texture_average(slots[batch], aval[batch]); asrc[batch] = slots[batch]; }
                        memcpy(pc, aval[batch], sizeof pc);
                    } else if (tt && tt->rgba && tt->w > 0 && tt->h > 0) {
                        float u0 = 1e9f, u1 = -1e9f, w0 = 1e9f, w1 = -1e9f, acc[3] = {0, 0, 0};
                        int k2, gx, gy, nsamp = 0;
                        for (k2 = 0; k2 < q->n; k2++) {
                            const wtb_vertex *vv = &o->verts[q->idx[k2]];
                            if (vv->a < u0) u0 = (float)vv->a;
                            if (vv->a > u1) u1 = (float)vv->a;
                            if (vv->b < w0) w0 = (float)vv->b;
                            if (vv->b > w1) w1 = (float)vv->b;
                        }
                        for (gy = 0; gy < 6; gy++)
                            for (gx = 0; gx < 6; gx++) {
                                int tx = (int)floorf(u0 + (u1 - u0) * (gx + 0.5f) / 6.0f), ty = (int)floorf(w0 + (w1 - w0) * (gy + 0.5f) / 6.0f);
                                uint32_t px;
                                tx %= tt->w; if (tx < 0) tx += tt->w;
                                ty %= tt->h; if (ty < 0) ty += tt->h;
                                px = tt->rgba[(size_t)ty * (size_t)tt->w + (size_t)tx];
                                if ((px >> 24) < 128) continue;
                                acc[0] += px & 255; acc[1] += (px >> 8) & 255; acc[2] += (px >> 16) & 255; nsamp++;
                            }
                        if (nsamp) for (c0 = 0; c0 < 3; c0++) pc[c0] = acc[c0] / (255.0f * (float)nsamp);
                    }
                    for (c0 = 0; c0 < 3; c0++) poly_col[c0] = pc[c0];
                }
                if (r->dos && !model->extended) {   /* the DOS colour word (MW2.EXE 0x38ae3): (kind, base index, intensity) */
                    int ty = (q->color >> 12) & 7;
                    if ((ty >= 5 || ty == 3) && batch < GLR_SLOTS) {
                        poly_col[0] = 2;
                        poly_col[1] = (float)(((q->color >> 8) & 15) * 16);  /* Ramp used when textures are switched off. */
                        poly_col[2] = 255;
                    } else if (ty == 0 || ty == 2 || ty == 3) { poly_col[0] = 0; poly_col[1] = (float)((q->color >> 4) & 0xff); poly_col[2] = 0; }
                    else { poly_col[0] = ty == 4 ? 3.0f : 1.0f; poly_col[1] = (float)(((q->color >> 8) & 0xf) * 16); poly_col[2] = ty >= 5 ? 255.0f : (float)(q->color & 0xff); }
                } else if (r->dos && r->visual_archive) {
                    /* A mesh unique to the starting archive keeps its shape.
                     * Encode its material in the DOS shader's input format. */
                    poly_col[0] = batch < GLR_SLOTS ? 2 : 0;
                    poly_col[1] = (float)pidx;
                    poly_col[2] = 255;
                }
                if (!r->dos && !part->has_rot) {
                    /* Keep the legacy 3D editions' footings clear of the ground fill. */
                    int k3, gnd = 1;
                    for (k3 = 0; k3 < q->n && gnd; k3++) { long wy = (long)o->verts[q->idx[k3]].y + world_y; if (wy > 2 || wy < -2) gnd = 0; }
                    ground_lift = gnd ? 3.0f : 0.0f;
                }
                ti_flat = ti && batch == GLR_SLOTS && (((q->color >> 12) & 7) <= 1 || ((q->color >> 12) & 7) == 4 || tk2);
                /* a Titanium effect card (FIR*, SMO*, JET*, DEATH*: the only models with a textured kind 5-7 and light
                 * nibble 0xf - all 0x7fxx) is unlit: its texel as it is, as the 3D editions draw the same cards (0x8fxx,
                 * the light 0xf rule above). Lit, a fire card facing the eye took only the ambient and burned dark.
                 * INFERRED for the Titanium engine (its light-nibble rule not traced) */
                ti_fx = ti && batch >= GLR_TI && batch < GLR_TB && ((q->color >> 12) & 7) >= 5 && ((q->color >> 8) & 0xf) == 0xf;
                /* coloured per vertex on the CPU each frame (glr_draw -> ti_colours): the lit polygons, colour kinds 1 / 2 */
                if (ti && !ti_fx && !part->tint && !part->shadow && (batch == GLR_SLOTS || (batch >= GLR_TI && batch < GLR_TB)))
                    tik = tk2 ? 3 : !ti_flat ? 1 : ((q->color >> 12) & 7) == 1 ? 2 : 0;
                if (tik && pass == 1) {
                    glr_tipoly *tp;
                    if (tip_n == tip_cap) { glr_tipoly *g = realloc(tip, (size_t)(tip_cap = tip_cap ? 2 * tip_cap : 256) * sizeof *tip); if (!g) { tik = 0; goto no_tip; } tip = g; }
                    tp = &tip[tip_n++];
                    tp->first = (int)pos[batch]; tp->n = q->n; tp->kind = (uint8_t)tik;
                    tp->c = (uint8_t)(tik == 3 || tik == 1 ? k2c : (int)(q->color & 0xff) >> 1);
                    tp->ramp = (uint8_t)(((q->color >> 8) & 0xf) << 4);
                    tp->cls = (uint8_t)(tik == 1 && batch >= GLR_TI && batch < GLR_TB ? k2cls : 0);
                    tp->damage = (uint8_t)((damage + 1) / 2);
                    memcpy(tp->nrm, q->normal, sizeof tp->nrm);
                    tp->v0[0] = (float)v0->x; tp->v0[1] = (float)v0->y; tp->v0[2] = (float)v0->z;
                }
                no_tip:
                tk4 = ((q->color >> 12) & 7) == 4;
                ti_vmin = 0.0f;
                if (batch >= GLR_TI && batch < GLR_TB) {   /* (the Titanium type > 0 rule below: the polygon's least texel v) */
                    int k4;
                    ti_vmin = 1e9f;
                    for (k4 = 0; k4 < q->n; k4++) if ((float)o->verts[q->idx[k4]].b < ti_vmin) ti_vmin = (float)o->verts[q->idx[k4]].b;
                }
                pfirst = pos[batch];
                pit_o = -1;
                if (r->dos && part->dos_pit && !model->extended && li == 1 && r->pit_n < GLR_PIT_MAX && q->n <= WTB_MAX_POLY_VERTS) {
                    int k4, c4;   /* (its corners as the fan below places them) */
                    pit_o = r->pit_n++;
                    r->pit_nv[pit_o] = q->n;
                    r->pit_wire_ink[pit_o] = wire_ink;
                    if (fixed_cockpit && (cockpit_cross[0] || cockpit_cross[1] || cockpit_cross[2])) {
                        /* DOS normalizes the model face before applying the cockpit pose. */
                        float normal[3];
                        int32_t local[3], world[3];
                        dos_native_face_normal(cockpit_cross, normal);
                        for (int axis = 0; axis < 3; axis++)
                            local[axis] = (int32_t)llroundf(normal[axis] * (axis == 2 ? -536870912.0f : 536870912.0f));
                        dos_matrix_point(&cockpit_pose, local, world);
                        for (int axis = 0; axis < 3; axis++)
                            r->pit_normal[pit_o][axis] = (float)(world[axis] - cockpit_pose.p[axis]) /
                                                         (axis == 2 ? -536870912.0f : 536870912.0f);
                    }
                    for (k4 = 0; k4 < q->n; k4++) {
                        const wtb_vertex *v4 = &o->verts[q->idx[k4]];
                        float *w4 = r->pit_v[pit_o][k4];
                        if (fixed_cockpit) {
                            dos_cockpit_point(&cockpit_pose, v4, w4);
                        } else if (part->has_rot) {
                            const float *R = part->rot;
                            float vx = (float)v4->x, vy = (float)v4->y, vz = (float)v4->z;
                            for (c4 = 0; c4 < 3; c4++) w4[c4] = R[c4 * 3] * vx + R[c4 * 3 + 1] * vy + R[c4 * 3 + 2] * vz + (float)part->pos[c4];
                        } else {
                            float cy4 = cosf(part->yaw * 3.14159265f / 180.0f), sy4 = sinf(part->yaw * 3.14159265f / 180.0f);
                            w4[0] = cy4 * (float)v4->x + sy4 * (float)v4->z + (float)part->pos[0];
                            w4[1] = (float)(v4->y + part->pos[1]);
                            w4[2] = -sy4 * (float)v4->x + cy4 * (float)v4->z + (float)part->pos[2];
                        }
                    }
                }
                for (j = 1; j + 1 < q->n; j++) {
                    int tri[3] = {0, j, j + 1};
                    float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
                    for (a = 0; a < 3; a++) {
                        const wtb_vertex *v = &o->verts[q->idx[tri[a]]];
                        float *f = buf + pos[batch] * FLOATS_PER_VERTEX;
                        float nx, ny, nz, rx, rz;
                        float vx = (float)wtb_vertex_x(v, r->dos) + decal_offset[0];
                        float vy = (float)wtb_vertex_y(v, r->dos) + decal_offset[1];
                        float vz = (float)wtb_vertex_z(v, r->dos) + decal_offset[2];
                        int c;
                        memcpy(sph + pos[batch] * 4, psph, sizeof psph);
                        /* rotate (full matrix when posed, else yaw), place, then GL z = -game z */
                        if ((model->extended || ti) && (v->normal[0] != 0 || v->normal[1] != 0 || v->normal[2] != 0)) {
                            nx = v->normal[0]; ny = v->normal[1]; nz = v->normal[2];
                        } else {
                            nx = face[0]; ny = face[1]; nz = face[2];
                        }
                        if (part->has_rot) {
                            const float *R = part->rot;
                            if (r->dos && part->node < 0 && !model->extended) {
                                /* DOS rounds the rotated scenery vertex before adding the world origin. */
                                const int32_t origin[3] = {part->pos[0], world_y, part->pos[2]};
                                for (int axis = 0; axis < 3; axis++) {
                                    const float *row = R + 3 * axis;
                                    const double cm = floor((double)row[0] * vx + (double)row[1] * vy +
                                                            (double)row[2] * vz + 0.5);
                                    f[axis] = (float)(cm + origin[axis]);
                                }
                                f[2] = -f[2];
                            } else {
                                f[0] = R[0] * vx + R[1] * vy + R[2] * vz + (float)part->pos[0];
                                f[1] = R[3] * vx + R[4] * vy + R[5] * vz + (float)world_y;
                                f[2] = -(R[6] * vx + R[7] * vy + R[8] * vz + (float)part->pos[2]);
                            }
                            f[3] = R[0] * nx + R[1] * ny + R[2] * nz;
                            f[4] = R[3] * nx + R[4] * ny + R[5] * nz;
                            f[5] = -(R[6] * nx + R[7] * ny + R[8] * nz);
                            if (wface) { f[3] = nx; f[4] = ny; f[5] = -nz; }
                        } else {
                            rx = cy * vx + sy * vz;
                            rz = -sy * vx + cy * vz;
                            f[0] = rx + (float)part->pos[0];
                            f[1] = vy + (float)world_y + ground_lift;
                            f[2] = -(rz + (float)part->pos[2]);
                            if (fixed_scenery_yaw && decal_offset[0] == 0.0f &&
                                decal_offset[1] == 0.0f && decal_offset[2] == 0.0f) {
                                /* Match DOS's rounded model-to-world transform before projection. */
                                const int32_t local[3] = {(int32_t)vx, (int32_t)vy, (int32_t)vz};
                                int32_t placed[3];
                                dos_matrix_point(&scenery_yaw, local, placed);
                                f[0] = (float)placed[0];
                                f[1] = (float)placed[1];
                                f[2] = (float)-placed[2];
                            }
                            f[3] = cy * nx + sy * nz;
                            f[4] = ny;
                            f[5] = -(-sy * nx + cy * nz);
                        }
                        /* Titanium: the model's own normal, unturned (mercsw 0x1002ecaa reads the vertex's +0x40 as made at
                         * load, 0x10003df0; 0x10004934 turns only positions and polygon normals), its length kept */
                        if (ti && !ti_world_normals) { f[3] = nx; f[4] = ny; f[5] = -nz; }
                        if (pit_o >= 0 && j == 1 && a == 0 &&
                            (!fixed_cockpit || !(cockpit_cross[0] || cockpit_cross[1] || cockpit_cross[2]))) {
                            float length = sqrtf(f[3] * f[3] + f[4] * f[4] + f[5] * f[5]);
                            for (int axis = 0; axis < 3; axis++)
                                r->pit_normal[pit_o][axis] = length > 0.0f ? -f[3 + axis] / length : 0.0f;
                        }
                        if (fixed_cockpit) {
                            /* Rasterization and the cockpit sort share the rounded pose. */
                            if (pit_o >= 0) memcpy(f, r->pit_v[pit_o][tri[a]], 3 * sizeof *f);
                            else dos_cockpit_point(&cockpit_pose, v, f);
                            f[2] = -f[2];
                        }
                        f[6] = (float)v->a;
                        f[7] = (float)v->b;
                        if (batch >= GLR_TI && batch < GLR_TB) {   /* Titanium (mercsw 0x10001081, every textured kind via 0x10053280): a texture of
                                                  * type > 0 (not slot 0x8c) U = u / w, V = (v - the polygon's least v) / h
                                                  * (0x10001175..0x1000122a); type 0: texel / (size - 1) (0x1000124c); the
                                                  * shader divides by the size */
                            const texture *tt = r->ti_slots[batch - GLR_TI];
                            if (tt->type > 0 && batch - GLR_TI != 0x8c) f[7] -= ti_vmin;
                            else {
                                if (tt->w > 1) f[6] *= (float)tt->w / (float)(tt->w - 1);
                                if (tt->h > 1) f[7] *= (float)tt->h / (float)(tt->h - 1);
                            }
                        }
                        /* DOS Gouraud: the vertex's baked index a = ramp | intensity (0x4fef0 -> 0x38560); the shader rescales
                         * the intensity by the polygon's level */
                        if (r->dos && !model->extended && ((q->color >> 12) & 7) == 4) {   /* 0x3bb80: a < 48 not rescaled */
                            f[6] = v->a >= 48 ? (float)(v->a & 15) : 0.0f;
                            f[7] = v->a >= 48 ? (float)(v->a & ~15) : (float)v->a;
                        }
                        if (part->tint) { f[8] = (float)((part->tint >> 16) & 0xff) / 255.0f; f[9] = (float)((part->tint >> 8) & 0xff) / 255.0f; f[10] = (float)(part->tint & 0xff) / 255.0f; }
                        else if (face_rgb) {
                            /* SGL lights the first corner's material. The other accelerator editions shade the
                             * RGB on each projected corner (3Dfx 0x100273c0, S3 0x1000b180, ATi 0x10027070, Matrox 0x100689f5). */
                            const uint8_t *rgb = r->pvr_materials ? v0->face_rgb : v->face_rgb;
                            const float scale = r->pvr_materials ? 1.0f / 256.0f : 1.0f / 255.0f;
                            for (c = 0; c < 3; c++) f[8 + c] = (float)rgb[c] * scale;
                        }
                        else if (ti_flat && tk4) for (c = 0; c < 3; c++) f[8 + c] = (float)palette[v->a & 0xff][c] / 255.0f;   /* 0x100535d2 */
                        else for (c = 0; c < 3; c++) f[8 + c] = poly_col[c];
                        /* The low fraction of the DOS material kind carries the BWD depth mode.
                         * All sixteenths stay within the same kind when rounded to an integer. */
                        if (r->dos && !part->tint)
                            f[8] += (float)dos_depth_mode / 16.0f;
                        /* a palette-coloured polygon (untextured, 3D editions): its index + 1 for the palette fades; a
                         * textured one: minus its texture switch class (notex_class) */
                        f[11] = batch >= GLR_SLOTS && !part->tint && !face_rgb && !(r->dos && !model->extended) ? (float)((ti_flat && tk4 ? v->a & 0xff : pidx) + 1) : batch < GLR_SLOTS ? (float)-notex_cls : 0.0f;
                        if (r->dos && !model->extended && batch < GLR_SLOTS) {
                            const int material = (q->color >> 12) & 7;
                            /* Bit 4 marks affine UV. Type 6 also uses the perspective path's
                             * viewport clipping and span width (MW2.EXE 0x3be28 and 0x67342). */
                            if (material == 6) f[11] = (float)-(notex_cls | 4 | 8);
                            if (material == 7) f[11] = (float)-(notex_cls | 4);
                            if ((part->objtype & 0xf0) == 0x50) f[11] -= 16.0f;
                        }
                        if (tk2) f[11] = (float)-k2cls;   /* (v_ticm 3: drawn only with its class's textures off) */
                        /* Positive selectors use exact DOS spans. A negative selector uses native interpolation
                         * and gives the GPU the same fan for triangles that cross clip planes. */
                        if (r->dos && !model->extended && tk4 && batch == GLR_SLOTS) {
                            /* Long grazing faces can project beyond the
                             * exact rasterizer's signed 16.16 span range.
                             * Keep their original palette and light, with
                             * clipped polygon coverage on both backends. */
                            f[11] = monorail ? 0.0f :
                                    (float)(pfirst + 1) * (interpolate_dos ? -1.0f : 1.0f);
                            /* The dome's first three faces are its roof. Preserve fractional shade at
                             * the boundaries and use screen-aligned dither in the interpolation fallback. */
                            if (iron_piston_dome && k >= 3)
                                f[11] += interpolate_dos ? -0.25f : 0.25f;
                        }
                        if (r->dos && !part->tint && batch == GLR_SLOTS && poly_col[0] >= 0 && poly_col[0] <= 1)
                            f[11] = (float)(pfirst + 1);
                        if (tik == 1 && batch >= GLR_TI && batch < GLR_TB) f[11] = (float)-k2cls;   /* (textured kinds 5-7: their switch class) */
                        if (batch < GLR_SLOTS && model->extended && !ti) {
                            /* the ATi Rage edition's path per colour type (ATi MW2.DLL dispatcher 0x100281f0 -> 0x1002dcb0, as
                             * 3Dfx 0x10026e80 -> 0x1002c880): its 4th argument (perspective) 1 for types 5, 6, 9, 10, 11 ->
                             * 0x1002bc60 -> 0x10068830 (C3D_ERS_TMAP_PERSP_COR 3), 0 for 7, 8 -> 0x100686b0 (PERSP_COR 0);
                             * types 6 / 10 set 0x1018a84c around the call, which gives every vertex q = 1 (0x1002de4c ->
                             * 0x1002def4); the 6th (alpha) 1 for types 8-11 -> C3D_ERS_TMAP_TEXOP 3 (alpha mask), else 0
                             * (none). Bits above the switch class (the 3D looks read them: the shader's u_ati): 4
                             * affine, 8 no alpha mask, 16 a type 5-11 polygon */
                            const int ty = (q->color >> 12) & 15;
                            if (ty >= 5 && ty <= 11)
                                f[11] = (float)-(notex_cls + 16 + (ty == 6 || ty == 7 || ty == 8 || ty == 10 ? 4 : 0) + (ty <= 7 ? 8 : 0));
                        }
                        if (tik) {
                            float *t = tic + pos[batch] * 4;
                            memcpy(tipn + pos[batch] * 6, f, 6 * sizeof *f);
                            if (tik == 1) t[0] = t[1] = t[2] = 1.0f;
                            else for (c = 0; c < 3; c++) t[c] = (float)palette[pidx][c] / 255.0f;
                            t[3] = (float)tik;
                        }
                        /* the wireframe's edges: this corner (0-2) + 3 x the polygon's own edges in this fan triangle
                         * (bit 0: corner 1 - 2, always; bit 1: corner 2 - 0 when it closes the polygon; bit 2: corner 0 - 1
                         * when it starts it), so the triangulation's diagonals are not drawn (DOS draws polygon outlines) */
                        f[12] = (float)(a + 3 * (1 | (j + 2 == q->n ? 2 : 0) | (j == 1 ? 4 : 0)) + 32 * wire_code + (ti ? 256 : 0) + (ti_flat || ti_fx || (hi_card && ((q->color >> 12) == 0xb || ((q->color >> 12) == 0x8 && !test_lit8))) ? 512 : 0) + 2048 * dnib + (pit_o >= 0 ? 65536 * (pit_o + 1) : 0));   /* (+ 512: unlit; + 65536 x (1 + n): the DOS cockpit set's polygon n) */
                        for (c = 0; c < 3; c++) {
                            if (f[c] < mn[c]) mn[c] = f[c];
                            if (f[c] > mx[c]) mx[c] = f[c];
                        }
                        pos[batch]++;
                        n++;
                    }
                }
                /* The cockpit arms also take part in the world sort. Their
                 * raster pass still uses the separate cockpit depth list. */
                if (dos_faces && !part->shadow && q->n <= WTB_MAX_POLY_VERTS &&
                    (!part->dos_pit || part->group == 5 || part->group == 6)) {
                    glr_dos_face *entry = &dos_faces[dos_count++];
                    const float *first = buf + pfirst * FLOATS_PER_VERTEX;
                    dos_record_face(entry, part, pi, k, q->n, (int)pfirst,
                                    (part->dos_draw_flags & 1u) | dos_depth_mode);
                    entry->wire_ink = wire_ink;
                    memcpy(entry->normal, first + 3, sizeof entry->normal);
                    if (!model->extended && degenerate)
                        dos_fallback_normal(part, entry->normal);
                    memcpy(entry->sphere, psph, sizeof entry->sphere);
                    for (j = 0; j < q->n; j++) {
                        const size_t vi = j == 0 ? pfirst : j < q->n - 1 ? pfirst + 3 * (size_t)(j - 1) + 1 :
                                          pfirst + 3 * (size_t)(q->n - 3) + 2;
                        memcpy(entry->corner[j], buf + vi * FLOATS_PER_VERTEX, sizeof entry->corner[j]);
                    }
                }
                if (cache_geometry && model->extended && !ti && q->n <= WTB_MAX_POLY_VERTS) {
                    /* (the texture cache's polygons: tex_cache_decide) */
                    glr_fpoly *g;
                    if (fp_n == fp_cap) { g = realloc(fp, (size_t)(fp_cap = fp_cap ? 2 * fp_cap : 256) * sizeof *fp); if (!g) goto no_fp; fp = g; }
                    g = &fp[fp_n++];
                    g->slot = batch < GLR_SLOTS && slots[batch]->alt ? (int16_t)batch : -1;
                    g->n = (uint8_t)q->n; g->apoly = (uint8_t)(g->slot >= 0 && apoly); g->cls = (uint8_t)notex_cls;
                    g->first = (int)pfirst;
                    for (j = 0; j < q->n; j++) {   /* (the fan's corners, as ti_corner_vertex) */
                        size_t vi = j == 0 ? pfirst : j <= q->n - 2 ? pfirst + 3 * (size_t)(j - 1) + 1 : pfirst + 3 * (size_t)(q->n - 3) + 2;
                        memcpy(g->c[j], buf + vi * FLOATS_PER_VERTEX, 3 * sizeof(float));
                    }
                    memcpy(g->sph, psph, sizeof psph);
                    g->has_nrm = 1;
                    if (q->has_normal) {   /* the stored normal negated (0x10042140), turned as the part, GL z negated */
                        const float nx = -q->normal[0], ny = -q->normal[1], nz = -q->normal[2];
                        if (part->has_rot) {
                            const float *R = part->rot;
                            g->nrm[0] = R[0] * nx + R[1] * ny + R[2] * nz;
                            g->nrm[1] = R[3] * nx + R[4] * ny + R[5] * nz;
                            g->nrm[2] = -(R[6] * nx + R[7] * ny + R[8] * nz);
                        } else {
                            float cy = cosf(part->yaw * 3.14159265f / 180.0f), sy = sinf(part->yaw * 3.14159265f / 180.0f);
                            g->nrm[0] = cy * nx + sy * nz;
                            g->nrm[1] = ny;
                            g->nrm[2] = -(-sy * nx + cy * nz);
                        }
                    } else {   /* none: the winding's (msim eng_poly_normal), in GL coordinates the corners' own cross */
                        float u[3], w2[3];
                        for (j = 0; j < 3; j++) { u[j] = g->c[1][j] - g->c[0][j]; w2[j] = g->c[2][j] - g->c[0][j]; }
                        g->nrm[0] = u[1] * w2[2] - u[2] * w2[1]; g->nrm[1] = u[2] * w2[0] - u[0] * w2[2]; g->nrm[2] = u[0] * w2[1] - u[1] * w2[0];
                        g->has_nrm = g->nrm[0] != 0 || g->nrm[1] != 0 || g->nrm[2] != 0;
                    }
                }
                no_fp:
                if (apoly) { size_t sw = pos[batch]; pos[batch] = apos[batch]; apos[batch] = sw; }
            }
        }
    }
    for (b = 0; b < GLR_BATCHES; b++) {
        L->batch_count[b] = (int)count[b];
        L->batch_first[b] = (int)(pos[b] + (b < GLR_SLOTS ? acount[b] : 0) - count[b]);
        if (b < GLR_SLOTS) L->batch_acount[b] = (int)acount[b];
    }
    if (li == GLR_TERRAIN || li == GLR_SKY) {
        memcpy(r->layer_min[li], mn, sizeof mn);
        memcpy(r->layer_max[li], mx, sizeof mx);
    }
    if (bounds) {
        for (int bg = GLR_TERRAIN; bg <= GLR_SKY; bg++) {
            if (!r->layer[bg].vertex_count) continue;
            for (a = 0; a < 3; a++) {
                mn[a] = fminf(mn[a], r->layer_min[bg][a]);
                mx[a] = fmaxf(mx[a], r->layer_max[bg][a]);
            }
        }
    }
    if (bounds && (n > 0 || r->layer[GLR_TERRAIN].vertex_count > 0 || r->layer[GLR_SKY].vertex_count > 0)) {
        for (a = 0; a < 3; a++) r->center[a] = (mn[a] + mx[a]) / 2;
        r->radius = 0.5f * sqrtf((mx[0] - mn[0]) * (mx[0] - mn[0]) + (mx[1] - mn[1]) * (mx[1] - mn[1]) +
                                 (mx[2] - mn[2]) * (mx[2] - mn[2]));
        if (r->radius <= 0) r->radius = 1;
    }

    /* (the DOS Gouraud fill also reads its polygon from vbo: the program's storage buffer) */
    rb_buf_data(L->vbo, buf, n * FLOATS_PER_VERTEX * sizeof *buf);
    rb_buf_data(L->sph_vbo, sph, n * 4 * sizeof *sph);
    if (tic) rb_buf_data(L->tic_vbo, tic, n * 4 * sizeof *tic);
    free(L->tic); free(L->tipn); free(L->tistat); free(L->tip); free(L->fp);
    L->tic = tic; L->tipn = tipn; L->tistat = NULL; L->tip = tip; L->tip_n = tip_n;
    L->fp = fp; L->fp_n = fp_n; fp = NULL;
    free(L->dos_faces);
    L->dos_faces = dos_faces;
    L->dos_face_count = dos_count;
    free(L->windows);
    L->windows = windows;
    L->window_count = window_count;
    L->dos_depth_bound = 0;
    L->tic_static_ok = 0; L->tic_dyn = 1;
    tic = tipn = NULL; tip = NULL;
    L->vertex_count = (int)n;
    for (b = 0; b < GLR_SLOTS; b++)
        if (L->batch_count[b] > 0) upload_texture(r, b, r->slot_frame[b] && slots[b] ? r->slot_frame[b] : slots[b]);
    for (b = 0; b < GLR_SLOTS; b++)
        if (L->batch_acount[b] > 0) upload_alpha_reading(r, b, r->slot_frame[b] && slots[b] ? r->slot_frame[b] : slots[b]);
    for (b = 0; b < GLR_SLOTS; b++)
        if (L->batch_count[GLR_B0 + b] > 0) upload_texture(r, GLR_SLOTS + b, r->bank0 ? r->bank0[b] : NULL);
    for (b = 0; b < GLR_SLOTS; b++)
        if (L->batch_count[GLR_TI + b] > 0) upload_texture(r, 2 * GLR_SLOTS + b, r->ti_slots ? r->ti_slots[b] : NULL);
    for (b = 0; b < GLR_SLOTS; b++)
        if (L->batch_count[GLR_TB + b] > 0) upload_texture(r, 3 * GLR_SLOTS + b, r->ti_bank0 ? r->ti_bank0[b] : NULL);
#ifndef MW2_RELEASE
    if (li == 0) {   /* tests: the static layer's billboards */
        g_billboards = 0;
        for (b = 0; b < GLR_SLOTS; b++) g_billboards += (int)L->batch_count[GLR_B0 + b] / 6;
    }
#endif
    free(buf); free(sph); free(count); free(pos); free(tic); free(tipn); free(tip); free(fp);
    return 0;
}

/* A fan triangle vertex's corner: vertex first + 3 t + a of a polygon is corner 0 (a 0) or t + a */
static int ti_corner_vertex(const glr_tipoly *tp, int k)
{
    return k == 0 ? tp->first : k <= tp->n - 2 ? tp->first + 3 * (k - 1) + 1 : tp->first + 3 * (tp->n - 3) + 2;
}

/* the engine's vector length (0x100462fe): the largest component + a quarter of the other two */
static float ti_len3(float x, float y, float z)
{
    float ax = fabsf(x), ay = fabsf(y), az = fabsf(z), m = ax > ay ? (ax > az ? ax : az) : (ay > az ? ay : az);
    return m + (ax + ay + az - m) * 0.25f;
}

/* The Titanium per-vertex colours of a layer (mercsw's granularity), each frame before it is drawn:
 *  - lit polygons (kinds 5-7): each corner's static lights (0x1002ecaa: the ambient, then each light - directional
 *    -L.N, point N.(L - P) / |L - P| - x its colour, at most 255), interpolated across the polygon (Gouraud, dx5draw's
 *    SHADEMODE 0x10002b6f); then (Multiple Lights) each explosion / projectile light whose +-radius box holds one of the
 *    polygon's corners (0x1002eb36, per polygon) adds, corner by corner, a running sum S - started at the polygon's LAST
 *    corner's static colour and never reset, + the light's colour x N.(L - P) / |L - P| (when > 0) x 255 - to the corner
 *    (0x1002f3f9..0x1002f5d5), at most 255. All in GL coordinates (the shader's), the normal the model's own (unturned);
 *  - colour kinds 1 / 2 (flat): the palette shade of 0x1002f5e3 (ti_shade_base / _finish) with its fog term (the
 *    polygon's deepest corner, 0x100575d3) and Multiple Lights term, one colour per polygon. */
static void ti_colours(glr *r, int li, const glr_view *v, const float view[16], const float eye_gl[3])
{
    glr_layer *L = &r->layer[li];
    const glr_ti_shade *sh = &r->ti_shade;
    float key[24], lv[2][3], dp[GLR_TI_DYN][4], dc[GLR_TI_DYN][3];
    int lt[2], nd = v->ti_dyn_n < GLR_TI_DYN ? v->ti_dyn_n : GLR_TI_DYN, k, i, j, c, lo = -1, hi = -1;
    const int notex = (v->notex_actors ? 1 : 0) | (v->notex_world ? 2 : 0);   /* (as u_notex) */
    const float eye_g[3] = {eye_gl[0], eye_gl[1], -eye_gl[2]};
    if (L->tip_n <= 0 || !L->tic || !L->tipn) return;
    for (k = 0; k < 2; k++) {
        float x = v->ti_lvec[k][0], y = v->ti_lvec[k][1], z = -v->ti_lvec[k][2], l = sqrtf(x * x + y * y + z * z);
        lt[k] = v->ti_ltype[k];
        if (lt[k] == 1 && l > 0) { x /= l; y /= l; z /= l; }   /* (0x1002f9f5) */
        lv[k][0] = x; lv[k][1] = y; lv[k][2] = z;
    }
    for (k = 0; k < nd; k++) {
        dp[k][0] = v->ti_dyn[k][0]; dp[k][1] = v->ti_dyn[k][1]; dp[k][2] = -v->ti_dyn[k][2]; dp[k][3] = v->ti_dyn[k][3];
        dc[k][0] = v->ti_dyn[k][4]; dc[k][1] = v->ti_dyn[k][5]; dc[k][2] = v->ti_dyn[k][6];
    }
    memset(key, 0, sizeof key);
    memcpy(key, v->ti_amb, 3 * sizeof *key);
    memcpy(key + 3, lv, 6 * sizeof *key);
    memcpy(key + 9, v->ti_lcol, 6 * sizeof *key);
    key[15] = (float)lt[0]; key[16] = (float)lt[1];
    key[17] = (float)notex;   /* (a texture switch changed: every polygon rewritten) */
    key[18] = (float)r->dsign;
    if (!L->tistat) L->tistat = calloc((size_t)L->vertex_count * 3 + 1, sizeof *L->tistat);
    if (!L->tistat) return;
    if (!L->tic_static_ok || memcmp(key, L->tic_key, sizeof key) != 0) {   /* the static lights: once per mission */
        for (i = 0; i < L->tip_n; i++) {
            const glr_tipoly *tp = &L->tip[i];
            int e = tp->first + 3 * (tp->n - 2);
            if (tp->kind != 1) continue;
            for (j = tp->first; j < e; j++) {
                const float *P = L->tipn + (size_t)j * 6, *N = P + 3;
                float col[3];
                memcpy(col, v->ti_amb, sizeof col);
                for (k = 0; k < 2; k++) {
                    float d;
                    if (lt[k] == 1) { d = -(lv[k][0] * N[0] + lv[k][1] * N[1] + lv[k][2] * N[2]); if (d <= 0) continue; }
                    else if (lt[k] == 2) {
                        float lx = lv[k][0] - P[0], ly = lv[k][1] - P[1], lz = lv[k][2] - P[2], ll = ti_len3(lx, ly, lz);
                        d = lx * N[0] + ly * N[1] + lz * N[2];
                        if (d <= 0) continue;
                        d /= ll > 1e-3f ? ll : 1e-3f;
                    } else d = 1.0f;
                    for (c = 0; c < 3; c++) col[c] += v->ti_lcol[k][c] * d;
                }
                for (c = 0; c < 3; c++) L->tistat[(size_t)j * 3 + c] = col[c] > 1.0f ? 1.0f : col[c];
            }
        }
        memcpy(L->tic_key, key, sizeof key);
        L->tic_static_ok = 0;
    }
    for (i = 0; i < L->tip_n; i++) {
        const glr_tipoly *tp = &L->tip[i];
        int e = tp->first + 3 * (tp->n - 2), hit[GLR_TI_DYN], nh = 0;
        for (k = 0; k < nd; k++) {   /* 0x1002eb36: one of its corners inside the light's +-radius box (edges included) */
            hit[k] = 0;
            for (j = 0; j < tp->n && !hit[k]; j++) {
                const float *P = L->tipn + (size_t)ti_corner_vertex(tp, j) * 6;
                hit[k] = fabsf(P[0] - dp[k][0]) <= dp[k][3] && fabsf(P[1] - dp[k][1]) <= dp[k][3] && fabsf(P[2] - dp[k][2]) <= dp[k][3];
            }
            nh += hit[k];
        }
        /* a textured polygon (kinds 5-7) whose class is switched off: the kind 1 shade (0x1001b47a..0x1001b4f3) */
        const int off = tp->kind == 1 && (tp->cls & notex) != 0;
        if (tp->kind == 1 && !off) {
            float col[WTB_MAX_POLY_VERTS][3], S[3];
            const float shade = 1.0f + (r->dsign ? 1.0f : -1.0f) * (float)tp->damage / 15.0f;
            if (!nh && L->tic_static_ok && !L->tic_dyn) continue;   /* (unchanged) */
            for (j = 0; j < tp->n; j++) memcpy(col[j], L->tistat + (size_t)ti_corner_vertex(tp, j) * 3, sizeof col[j]);
            memcpy(S, col[tp->n - 1], sizeof S);
            for (k = 0; k < nd; k++) {
                if (!hit[k]) continue;
                for (j = 0; j < tp->n; j++) {
                    const float *P = L->tipn + (size_t)ti_corner_vertex(tp, j) * 6, *N = P + 3;
                    float lx = dp[k][0] - P[0], ly = dp[k][1] - P[1], lz = dp[k][2] - P[2], d = lx * N[0] + ly * N[1] + lz * N[2];
                    if (d > 0) {
                        float ll = ti_len3(lx, ly, lz);
                        d /= ll > 1e-3f ? ll : 1e-3f;
                        for (c = 0; c < 3; c++) S[c] += dc[k][c] * d;
                    }
                    for (c = 0; c < 3; c++) { col[j][c] += S[c]; if (col[j][c] > 1.0f) col[j][c] = 1.0f; }
                }
            }
            for (j = tp->first; j < e; j++) {
                int t = (j - tp->first) / 3, a = (j - tp->first) % 3, cn = a == 0 ? 0 : t + a;
                for (c = 0; c < 3; c++) L->tic[(size_t)j * 4 + c] = fminf(1.0f, col[cn][c] * shade);
                L->tic[(size_t)j * 4 + 3] = 1.0f;
            }
        } else if (sh->on || off) {   /* colour kinds 1 / 2 (and switched-off textured kinds): the shade, flat */
            int lev, Lv, done = 0;
            float depth = -1e30f;
            Lv = tp->n >= 3 ? ti_shade_base(sh, tp->nrm, tp->v0, eye_g) : (int)sh->amb;
            /* the depth: the polygon's deepest corner. mercsw 0x1005751c..0x10057638 picks it by the render object's
             * flag word (0x10106c50 = node +0): 2 the corners' average, 4 the nearest, else the deepest, 1 + 2^28 (the
             * 3D DLL the same, 0x1002b9b0 at 0x1002bea3 / 0x10247730) - but every node is made with +0 = DAT_100a6298 | 0x8000
             * (0x10003848), DAT_100a6298 is 0 in the file and its only setter (0x1000354a) is never called (no
             * reference, no export); the 3D DLL's 0x10029590 likewise DAT_1024e400 (0, never written) | 0x8000. So
             * the deepest corner always */
            if (sh->range > 1e-7f) {   /* 0x1002f6cb: (depth / range) >> 4 off, at least 0 */
                for (j = 0; j < tp->n; j++) {
                    const float *P = L->tipn + (size_t)ti_corner_vertex(tp, j) * 6;
                    float z = -(view[2] * P[0] + view[6] * P[1] + view[10] * P[2] + view[14]);
                    if (z > depth) depth = z;
                }
                Lv -= (int)(depth / sh->range) >> 4;
                if (Lv < 0) Lv = 0;
            }
            for (k = 0; k < nd && Lv < 0x80 && !done && tp->n >= 3; k++) {   /* Multiple Lights: a point at the light */
                const float lg[3] = {dp[k][0], dp[k][1], -dp[k][2]};
                int I;
                if (!hit[k]) continue;
                I = ti_shade_i(tp->nrm, tp->v0, lg, 0);
                if (I > 0) { Lv += I; if (Lv >= 0x80) done = 1; }
            }
            lev = sh->on ? ti_shade_finish(Lv, tp->c) : 8;
            {
                const uint8_t *pe = r->ti_pal[li][(tp->ramp | lev) & 0xff];
                float cc[3] = {pe[0] / 255.0f, pe[1] / 255.0f, pe[2] / 255.0f};
                float *t0 = L->tic + (size_t)tp->first * 4;
                if (t0[0] == cc[0] && t0[1] == cc[1] && t0[2] == cc[2] && L->tic_static_ok) continue;
                for (j = tp->first; j < e; j++) {
                    memcpy(L->tic + (size_t)j * 4, cc, sizeof cc);
                    if (off) L->tic[(size_t)j * 4 + 3] = 3.0f;   /* (the colour, unlit, as kind 2's) */
                }
            }
        } else continue;
        if (lo < 0 || tp->first < lo) lo = tp->first;
        if (e > hi) hi = e;
    }
    if (mw2_development_env("MW2_DEBUG_TISHADE")) {   /* (tests) */
        static int last[2] = {-1, -1};
        int n_off = 0;
        for (i = 0; i < L->tip_n; i++) n_off += L->tip[i].kind == 1 && (L->tip[i].cls & notex) != 0;
        if (li >= 0 && li < 2 && n_off != last[li]) {
            last[li] = n_off;
            printf("titanium: %d textured polygons as the kind 1 shade\n", (last[0] > 0 ? last[0] : 0) + (last[1] > 0 ? last[1] : 0));
        }
    }
    L->tic_dyn = nd > 0;
    L->tic_static_ok = 1;
    if (lo >= 0 && hi > lo)   /* (the whole buffer: a backend upload replaces it all) */
        rb_buf_data(L->tic_vbo, L->tic, (size_t)L->vertex_count * 4 * sizeof(float));
}

int glr_set_mech(glr *r, const mech3d *m, const uint8_t palette[256][3],
                 texture *const slots[GLR_SLOTS], int camo, int clan)
{
    const mech3d empty = {0};
    const int had_terrain = r->separate_terrain;
    r->sky_root = mech3d_dos_sky_root(m);
    if ((r->dos && r->sky_root >= 0) || r->layer[GLR_SKY].vertex_count) {
        const mech3d *sky = r->dos && r->sky_root >= 0 ? m : &empty;
        if (set_layer(r, GLR_SKY, sky, palette, slots, camo, clan, 0) != 0) return -1;
    }
    r->separate_terrain = 0;
    for (int i = 0; i < m->part_count; i++) {
        if (!mech3d_is_force_shield(&m->parts[i])) continue;
        r->separate_terrain = 1;
        break;
    }
    if (r->separate_terrain || had_terrain) {
        if (set_layer(r, GLR_TERRAIN, r->separate_terrain ? m : &empty, palette, slots, camo, clan, 0) != 0) return -1;
    }
    return set_layer(r, GLR_WORLD, m, palette, slots, camo, clan, 1);
}

int glr_set_actors(glr *r, const mech3d *m, const uint8_t palette[256][3],
                   texture *const slots[GLR_SLOTS], int camo, int clan)
{
    return set_layer(r, 1, m, palette, slots, camo, clan, 0);
}

void glr_set_titanium(glr *r, texture *const slots[GLR_SLOTS], const int camo[8])
{
    r->ti_slots = slots;
    if (camo) memcpy(r->ti_camo, camo, sizeof r->ti_camo); else memset(r->ti_camo, 0, sizeof r->ti_camo);
    if (!slots) { r->ti_bank0 = NULL; memset(&r->ti_shade, 0, sizeof r->ti_shade); }
}

void glr_set_titanium_extra(glr *r, texture *const bank0[GLR_SLOTS], const glr_ti_shade *shade)
{
    r->ti_bank0 = bank0;
    if (shade) r->ti_shade = *shade; else memset(&r->ti_shade, 0, sizeof r->ti_shade);
}

void glr_texture_average(const texture *t, float out[3])
{
    /* engine 0x1002d330: every texel of the bitmap (transparent ones too) as RGB555, the 5-bit sums / (texels / 8) - the
     * 0..248 scale Glide takes as 0..255 */
    unsigned long sum[3] = {0, 0, 0}, n, i, d;
    int c;
    out[0] = out[1] = out[2] = 0.5f;
    if (!t || !t->rgba || t->w <= 0 || t->h <= 0) return;
    n = (unsigned long)t->w * (unsigned long)t->h;
    for (i = 0; i < n; i++) for (c = 0; c < 3; c++) sum[c] += (t->rgba[i] >> (c * 8 + 3)) & 31;
    d = n >> 3 ? n >> 3 : 1;
    for (c = 0; c < 3; c++) out[c] = (float)(sum[c] / d) / 255.0f;
}

void glr_set_environment(glr *r, const texture *ground, const texture *sky, float tile_sky, float tile_ground)
{
    const texture *t[2] = {ground, sky};
    int k;
    r->tile_sky = tile_sky;
    r->tile_ground = tile_ground;
    for (k = 0; k < 2; k++) {
        r->env_has[k] = t[k] != NULL;
        if (!t[k]) continue;
        rb_tex_image_abgr(r->env_tex[k], t[k]->w, t[k]->h, t[k]->rgba, 1);
        rb_tex_wrap(r->env_tex[k], RB_REPEAT, RB_REPEAT);
        {   /* the flat ground / sky: the texture's average colour */
            unsigned long sum[3] = {0, 0, 0}, n = (unsigned long)t[k]->w * (unsigned long)t[k]->h, i;
            unsigned char px[4];
            rb_tex *ft = k == 0 ? &r->ground_flat : &r->sky_flat;
            for (i = 0; i < n; i++) for (int c = 0; c < 3; c++) sum[c] += (t[k]->rgba[i] >> (c * 8)) & 255;
            px[0] = (unsigned char)(n ? sum[0] / n : 0); px[1] = (unsigned char)(n ? sum[1] / n : 0); px[2] = (unsigned char)(n ? sum[2] / n : 0); px[3] = 255;
            if (k == 0) for (int c = 0; c < 3; c++) r->ground_colour[c] = px[c] / 255.0f;
            if (!*ft) *ft = rb_tex_new();
            rb_tex_image(*ft, 1, 1, px, 0);
            rb_tex_wrap(*ft, RB_REPEAT, RB_REPEAT);
        }
    }
}

int glr_ground_colour(const glr *r, float rgb[3])
{
    if (!r->env_has[0]) return 0;
    memcpy(rgb, r->ground_colour, sizeof r->ground_colour);
    return 1;
}

/* Append a vertex in the mesh layout: pos, normal, uv, colour, texsel. */
static float *env_vertex(float *f, float x, float y, float z, float nx, float ny, float nz, float u, float v)
{
    f[0] = x; f[1] = y; f[2] = z; f[3] = nx; f[4] = ny; f[5] = nz; f[6] = u; f[7] = v;
    f[8] = f[9] = f[10] = 1; f[11] = 0; f[12] = 0;
    return f + FLOATS_PER_VERTEX;
}

typedef struct {
    float x, z, depth;
} ground_vertex;

static int ground_clip(const ground_vertex *in, int n, ground_vertex *out, float depth, int keep_far)
{
    int count = 0;
    for (int i = 0; i < n; i++) {
        const ground_vertex a = in[i], b = in[(i + 1) % n];
        const int a_in = keep_far ? a.depth >= depth : a.depth <= depth;
        const int b_in = keep_far ? b.depth >= depth : b.depth <= depth;
        if (a_in) out[count++] = a;
        if (a_in != b_in && a.depth != depth && b.depth != depth) {
            float t = (depth - a.depth) / (b.depth - a.depth);
            out[count++] = (ground_vertex){a.x + t * (b.x - a.x), a.z + t * (b.z - a.z), depth};
        }
    }
    return count;
}

static int rendition_ground(float *out, const float eye[3], const float view[16], float near_depth, float extent, float tile)
{
    /* MERCSW 0x1005545b clips the ground in view space before assigning
     * fog to the clipped vertices and passing them to the renderer. */
    const float bounds[4] = {near_depth, 2500.0f, 8000.0f, 1.0e7f};
    const float x[4] = {-extent, extent, extent, -extent};
    const float z[4] = {-extent, -extent, extent, extent};
    ground_vertex quad[4];
    float *f = out;
    for (int i = 0; i < 4; i++) {
        float px = eye[0] + x[i], pz = eye[2] + z[i];
        quad[i] = (ground_vertex){px, pz, -(view[2] * px + view[10] * pz + view[14])};
    }
    for (int band = 0; band < 3; band++) {
        ground_vertex tmp[6], clipped[6];
        float lo = fmaxf(near_depth, bounds[band]), hi = bounds[band + 1];
        if (lo >= hi) continue;
        int n = ground_clip(quad, 4, tmp, lo, 1);
        n = ground_clip(tmp, n, clipped, hi, 0);
        for (int i = 1; i + 1 < n; i++) {
            const int tri[3] = {0, i, i + 1};
            for (int j = 0; j < 3; j++) {
                const ground_vertex v = clipped[tri[j]];
                f = env_vertex(f, v.x, 0, v.z, 0, 1, 0, v.x * tile, -v.z * tile);
                f[-2] = -8.0f;
            }
        }
    }
    return (int)((f - out) / FLOATS_PER_VERTEX);
}

void glr_set_bank0(glr *r, texture *const bank0[GLR_SLOTS]) { if (r) r->bank0 = bank0; }
void glr_set_pvr_materials(glr *r, int on) { r->pvr_materials = on; }

void glr_set_skydome(glr *r, const wtb_object *o, texture *const slots[GLR_SLOTS])
{
    int i, k, s, n = 0;
    free(r->dome_v);
    r->dome_v = NULL;
    r->dome_n = 0;
    free(r->dome_pfirst); free(r->dome_pcount); free(r->dome_pslot);
    r->dome_pfirst = r->dome_pcount = r->dome_pslot = NULL;
    r->dome_np = 0;
    memset(r->dome_count, 0, sizeof r->dome_count);
    memset(r->dome_has, 0, sizeof r->dome_has);
    if (!o || o->poly_count <= 0) return;
    for (i = 0; i < o->poly_count; i++) if (o->polys[i].n >= 3) n += (o->polys[i].n - 2) * 3;
    if (!(r->dome_v = malloc((size_t)(n ? n : 1) * 5 * sizeof *r->dome_v))) return;
    r->dome_pfirst = malloc((size_t)o->poly_count * sizeof *r->dome_pfirst);
    r->dome_pcount = malloc((size_t)o->poly_count * sizeof *r->dome_pcount);
    r->dome_pslot = malloc((size_t)o->poly_count * sizeof *r->dome_pslot);
    if (!r->dome_pfirst || !r->dome_pcount || !r->dome_pslot) return;
    for (s = 0; s < GLR_SLOTS; s++) {   /* grouped by texture */
        const texture *t = slots[s];
        r->dome_first[s] = r->dome_n;
        for (i = 0; i < o->poly_count; i++) {
            const wtb_poly *p = &o->polys[i];
            float vmin = 1e9f;
            if ((p->color & 0xff) != s || p->n < 3 || !t) continue;
            for (k = 0; k < p->n; k++) {
                const wtb_vertex *q = &o->verts[p->idx[k] < o->vert_count ? p->idx[k] : 0];
                if ((float)q->b < vmin) vmin = (float)q->b;
            }
            for (k = 1; k + 1 < p->n; k++) {   /* a fan */
                int c, id[3] = {p->idx[0], p->idx[k], p->idx[k + 1]};
                for (c = 0; c < 3; c++) {
                    const wtb_vertex *q = &o->verts[id[c] < o->vert_count ? id[c] : 0];
                    float *f = r->dome_v + (size_t)r->dome_n * 5;
                    f[0] = (float)q->x; f[1] = (float)q->y; f[2] = -(float)q->z;
                    /* mercsw 0x10001081 (kind 5, 0x10053883): a texture of type > 0 other than the clouds' slot 0x8c
                     * (mountains type 3, moon / sun type 7): U = u / w, V = (v - the polygon's least v) / h
                     * (0x10001175..0x1000122a); the clouds and type 0: texel / (size - 1) (0x1000124c) */
                    if (t->type > 0 && s != 0x8c) { f[3] = (float)q->a / (float)t->w; f[4] = ((float)q->b - vmin) / (float)t->h; }
                    else { f[3] = (float)q->a / (float)(t->w > 1 ? t->w - 1 : 1); f[4] = (float)q->b / (float)(t->h > 1 ? t->h - 1 : 1); }
                    r->dome_n++;
                }
            }
            r->dome_pfirst[i] = r->dome_n - (p->n - 2) * 3; r->dome_pcount[i] = (p->n - 2) * 3; r->dome_pslot[i] = s;
        }
        r->dome_count[s] = r->dome_n - r->dome_first[s];
        if (!r->dome_count[s]) continue;
        r->dome_has[s] = 1;
        rb_tex_image_abgr(r->dome_tex[s], t->w, t->h, t->rgba, 0);
        rb_tex_wrap(r->dome_tex[s], RB_REPEAT, RB_REPEAT);
        rb_tex_filter(r->dome_tex[s], RB_LINEAR, RB_LINEAR);   /* bilinear, no mips (dx5draw 0x100034a0) */
    }
    r->dome_np = o->poly_count;
    for (i = 0; i < o->poly_count; i++)   /* (a polygon without a texture or with under 3 corners: none) */
        if (o->polys[i].n < 3 || !slots[o->polys[i].color & 0xff]) r->dome_pcount[i] = 0;
}
#ifndef MW2_RELEASE
int glr_billboard_count(void) { return g_billboards; }
#endif

void glr_set_particles(glr *r, const glr_particle *p, int n, float alpha)
{
    if (n < 0) n = 0;
    if (n > r->par_cap) {
        glr_particle *g = realloc(r->par, (size_t)n * sizeof *g);
        if (!g) n = r->par_cap; else { r->par = g; r->par_cap = n; }
    }
    if (n) memcpy(r->par, p, (size_t)n * sizeof *p);
    r->par_n = n;
    r->par_alpha = alpha;
}

void glr_set_sprites(glr *r, const glr_sprite *s, int n)
{
    if (n > GLR_MAX_SPRITES) n = GLR_MAX_SPRITES;
    if (n < 0) n = 0;
    if (n) memcpy(r->spr, s, (size_t)n * sizeof *s);
    r->spr_n = n;
}

/* the backend texture for a sprite texture (small cache keyed by the texture) */
static rb_tex sprite_texture(glr *r, const texture *t)
{
    int k;
    for (k = 0; k < 64; k++) if (r->spr_src[k] == t) break;
    if (k < 64 && (!t->indexed || r->spr_palette[k] == r->dos_palette)) return r->spr_tex[k];
    uint32_t *coloured = t->indexed ? tex_palette_image(t, &r->dos_img[16][0][0], sizeof r->dos_img[16][0]) : NULL;
    if (t->indexed && !coloured) return 0;
    if (k == 64) {
        k = r->spr_next;
        r->spr_next = (r->spr_next + 1) & 63;
    }
    r->spr_src[k] = t;
    r->spr_palette[k] = r->dos_palette;
    rb_tex_image_abgr(r->spr_tex[k], t->w, t->h, coloured ? coloured : t->rgba, !r->dos);
#if defined(MW2_RB_GL12)
    rb_gl12_tex_exact(r->spr_tex[k], t->indexed);
#endif
    free(coloured);
    rb_tex_wrap(r->spr_tex[k], RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
    return r->spr_tex[k];
}

void glr_default_view(glr_view *v)
{
    memset(v, 0, sizeof *v);
    v->yaw = 30;
    v->pitch = 10;
    v->vfov = 40;
    v->light[0] = 0.4f; v->light[1] = 0.8f; v->light[2] = 0.45f;
    v->ambient = 0.35f;
    v->sky_color[0] = 0.35f; v->sky_color[1] = 0.43f; v->sky_color[2] = 0.55f;
    v->fog_color[0] = v->sky_color[0]; v->fog_color[1] = v->sky_color[1]; v->fog_color[2] = v->sky_color[2];
    v->bilinear = 1;
}

/* column-major 4x4 helpers */
static void mat_mul(float *o, const float *a, const float *b)
{
    float t[16];
    int i, j, k;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) {
            float s = 0;
            for (k = 0; k < 4; k++) s += a[k * 4 + j] * b[i * 4 + k];
            t[i * 4 + j] = s;
        }
    memcpy(o, t, sizeof t);
}

/* The PowerVR fog constant K (index x game units) for an sgl_set_fog density d (MW2 passes skygnd.par's value):
 * the driver takes x = -log2(1 - d), splits it by frexp into fraction m and power p, scales the camera depth Cd =
 * foreground x 0.1 by 1/m and shifts the depth by CdPower + p + 22 - (screen rescale shifts); the hardware depth is
 * Cd' / z x 2^31 (z in SGL units = game units x 0.1, MW2 0x101a7580). With MW2's foreground 50 x 0.1 = 5 (Cd 0.5:
 * fraction 0.5, power 0) all the powers cancel: i = 2^31 x 0.5 / m / 2^(p + 22) / (0.1 z) = 2560 / (x z) */
static float fog_k(float d)
{
    double x;
    if (d <= 0) return 0;
    if (d >= 1) return 1e9f;
    x = -log2(1.0 - (double)d);
    return x > 0 ? (float)(2560.0 / x) : 0;
}

static void perspective_depth(float *m, float zn, float zf)
{
    m[10] = (zf + zn) / (zn - zf);
    m[14] = 2.0f * zf * zn / (zn - zf);
}

static void perspective(float *m, float vfov_deg, float aspect, float zn, float zf)
{
    float f = 1.0f / tanf(vfov_deg * 3.14159265f / 360.0f);
    memset(m, 0, 16 * sizeof *m);
    m[0] = f / aspect;
    m[5] = f;
    m[11] = -1;
    perspective_depth(m, zn, zf);
}

static void look_at(float *m, const float eye[3], const float at[3], float vertical_yaw)
{
    float f[3], s[3], u[3], l;
    int i;
    for (i = 0; i < 3; i++) f[i] = at[i] - eye[i];
    l = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (i = 0; i < 3; i++) f[i] /= l;
    l = sqrtf(f[0] * f[0] + f[2] * f[2]);
    s[0] = l > 0.0f ? -f[2] / l : cosf(vertical_yaw);
    s[1] = 0.0f;
    s[2] = l > 0.0f ? f[0] / l : sinf(vertical_yaw);
    u[0] = s[1] * f[2] - s[2] * f[1]; u[1] = s[2] * f[0] - s[0] * f[2]; u[2] = s[0] * f[1] - s[1] * f[0];
    memset(m, 0, 16 * sizeof *m);
    m[0] = s[0]; m[4] = s[1]; m[8] = s[2];
    m[1] = u[0]; m[5] = u[1]; m[9] = u[2];
    m[2] = -f[0]; m[6] = -f[1]; m[10] = -f[2];
    m[12] = -(s[0] * eye[0] + s[1] * eye[1] + s[2] * eye[2]);
    m[13] = -(u[0] * eye[0] + u[1] * eye[1] + u[2] * eye[2]);
    m[14] = f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2];
    m[15] = 1;
}

void glr_set_world_fade(glr *r, const uint8_t pal[256][3], float k, const float tint[3])
{
    if (!r) return;
    r->tint_on = tint != NULL;
    if (tint) memcpy(r->tint, tint, sizeof r->tint);
    r->pfade = pal && k > 0 ? (k > 1 ? 1 : k) : 0;
    if (r->pfade > 0) {
        static uint8_t last[256][3];
        static rb_tex last_tex;
        uint8_t img[256][4];
        int x;
        /* only when the table changes: glview calls this every frame, and re-uploading a texture the frame in flight still
         * samples made the GPU backends wait for it - every frame while light amplification was on (user report: a big
         * frame-rate drop with light amplification, none with image enhancement, which has no table) */
        if (last_tex == r->ptab_tex && memcmp(last, pal, sizeof last) == 0) return;
        memcpy(last, pal, sizeof last); last_tex = r->ptab_tex;
        for (x = 0; x < 256; x++) { img[x][0] = pal[x][0]; img[x][1] = pal[x][1]; img[x][2] = pal[x][2]; img[x][3] = 255; }
        rb_tex_image(r->ptab_tex, 256, 1, img, 0);
        rb_tex_filter(r->ptab_tex, RB_NEAREST, RB_NEAREST);
        rb_tex_wrap(r->ptab_tex, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
    }
}

void glr_set_damage_shade(glr *r, int sign)
{
    if (!r) return;
    r->dsign = sign != 0;
}

void glr_set_dos_palette(glr *r, const uint8_t pal[256][3])
{
    int x;
    for (x = 0; x < 256; x++) { r->dos_img[16][x][0] = pal[x][0]; r->dos_img[16][x][1] = pal[x][1]; r->dos_img[16][x][2] = pal[x][2]; }
    r->dos_palette++;
    rb_tex_image(r->dos_tex, 256, 17, r->dos_img, 0);   /* (the whole table: a backend upload replaces it all) */
}

void glr_set_dos(glr *r, const uint8_t pal[256][3], const uint8_t *luma)
{
    uint8_t (*img)[256][4] = r->dos_img;
    int x, y;
    r->dos = pal != NULL;
    r->dos_last_depth_mode = 0;
    glr_use_variant(r, r->dos);
    if (!pal) return;
    for (y = 0; y < 16; y++)
        for (x = 0; x < 256; x++) { uint8_t v = luma ? luma[y * 256 + x] : (uint8_t)x; img[y][x][0] = img[y][x][1] = img[y][x][2] = v; img[y][x][3] = 255; }
    for (x = 0; x < 256; x++) img[16][x][3] = 255;
    glr_set_dos_palette(r, pal);
    rb_tex_filter(r->dos_tex, RB_NEAREST, RB_NEAREST);
    rb_tex_wrap(r->dos_tex, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
}

void glr_set_dos_gouraud(glr *r, glr_dos_gouraud mode)
{
    r->dos_gouraud = mode;
}

static void draw_view(glr *r, const glr_view *v, int x0, int y0, int w, int h, int primary);

void glr_draw(glr *r, const glr_view *v, int w, int h) { draw_view(r, v, 0, 0, w, h, 1); }

void glr_draw_rect(glr *r, const glr_view *v, int x0, int y0, int w, int h) { draw_view(r, v, x0, y0, w, h, 0); }


/* Draw into the window rectangle x, y (from the bottom left), w x h: a cockpit viewport (rear / down view). */
/* The DOS cockpit set's draw order (MW2.EXE): each polygon facing the eye (0x3e1de; glview culls the same way) has its
 * corners turned into the camera's integers (as dos_gvtx_w: round(W) - round(E), the matrix rows, >> 27 rounded); one
 * whose corners are all nearer than the near plane (DAT_0014feb0 = 32, quarter units; DOSBox) is dropped, a crossing
 * edge gets a corner on the plane (0x3de4e: x, y interpolated with imul / idiv), each corner projected (0x3dfb7) with
 * its window outcode (left 1, right 2, top 4, bottom 8); the polygon is listed only when 3 or more corners remain and
 * no outcode bit is common to all (DAT_0014fcd0). The key uses the depth mode left by the main world pass. The list,
 * in the order the polygons came (the set's parts, each polygon in turn: DOSBox, the head piece's record addresses), is
 * sorted by 0x3cea0 - a quicksort, largest key first, that does not keep equal keys in order - and drawn from the
 * first (0x3d040). ranks[n]: polygon n's place, -1 not listed. pf / ps: the projection's integers (glr_draw_rect) */
/* The DOS camera's rows (MW2.EXE). Angles are degrees in 16.16; sin (0x3a838) takes a x 1024 / 360 (x 0x5b05b05b >> 29,
 * rounded) and interpolates its quarter-wave table (2.29, 257 entries, DAT_000fe1d4) by the low 16 bits; cos (0x3a8a8) is
 * sin(a + 90). The camera (0x3f230) builds its matrix with 0x3b522(pitch +0x10, yaw +0xc, roll +0x14, mode 0) - a lone yaw
 * (or pitch / roll) as a plain rotation of the table's values, else the mode-0 products (each >> 29 rounded) and the
 * middle column as a cross product (0x3b078) - and keeps its transpose (0x3b42b) at +0x54: rows x, y, z (+0x54, +0x60,
 * +0x6c). 0x3ece0 scales the x and y rows by the zoom mantissas (round16, DAT_0014fe40 / 44). DOSBox (dosbox-debug,
 * YELLSCN1 at heading 158 + 5 / 65536, the NAVP's 16.16): x row (-0.927, 0, -0.375) x 0x8000, y row 0xffff, z row
 * (0.375, 0, -0.927) - all to the bit. The port's camera has no roll. rows[3][3] in DOS units (game x, y, z) */
int32_t glr_dos_sin(int32_t a) { return dos_sin(a); }
int32_t glr_dos_cos(int32_t a) { return dos_cos(a); }
int32_t glr_dos_atan2(int32_t a, int32_t b) { return dos_atan2(a, b); }
static void dos_cam_rows(float yaw_deg, float pitch_deg, int64_t rows[3][3])
{
    int32_t pitch = (int32_t)lrint(-(double)pitch_deg * 65536.0);
    int32_t yaw = (int32_t)lrint((double)yaw_deg * 65536.0);
    dos_matrix m = dos_matrix_rotation(pitch, yaw, 0);
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) rows[r][c] = m.r[c * 3 + r];   /* the transpose */
}
static int64_t dos_round16(int64_t v) { return (v >> 16) + ((v >> 15) & 1); }

static uint32_t dos_zoom16(float focal_x)
{
    return (uint32_t)(fminf(16.0f, fmaxf(0.5f, focal_x)) * 65536.0f + 0.5f);
}


static void dos_scale_rows(int64_t rows[3][3], uint32_t zoom, uint32_t half_width, uint32_t aspect, int shifts[2])
{
    uint32_t scale[2] = {zoom, (uint32_t)dos_round16((int64_t)zoom * aspect)};
    for (int i = 0; i < 2; i++) {
        uint64_t value = (uint64_t)scale[i] * half_width;
        uint32_t mantissa = (uint32_t)value;
        int top = 31;
        while (top > 0 && !(mantissa >> top)) top--;
        shifts[i] = 2;
        if (top > 15) {
            shifts[i] = top - 13;
            mantissa = (uint32_t)(value >> (top - 15));
        }
        for (int j = 0; j < 3; j++) rows[i][j] = dos_round16((int64_t)mantissa * rows[i][j]);
    }
}

void glr_dos_target_setup(glr_dos_target_camera *c, const float eye[3], float yaw, int w, int h, uint32_t aspect)
{
    c->width = w;
    c->height = h;
    for (int i = 0; i < 3; i++) c->eye[i] = (int64_t)floor((double)eye[i] + 0.5);
    dos_cam_rows(yaw, 0.0f, c->rows);
    dos_scale_rows(c->rows, 0x20000, (uint32_t)(w >= 2 ? w / 2 : 1), aspect, c->shift);
}

int glr_dos_target_polygon(const glr_dos_target_camera *c, const float posed[][3], int count,
                           float far_cm, unsigned depth_flags, int pixels[][2], int *key)
{
    int camera[WTB_MAX_POLY_VERTS][3];
    if (count < 1 || count > WTB_MAX_POLY_VERTS) return 0;
    for (int i = 0; i < count; i++) {
        int64_t delta[3];
        for (int j = 0; j < 3; j++) delta[j] = (int64_t)floor((double)posed[i][j] + 0.5) - c->eye[j];
        for (int j = 0; j < 3; j++) {
            const int64_t dot = c->rows[j][0] * delta[0] + c->rows[j][1] * delta[1] + c->rows[j][2] * delta[2];
            camera[i][j] = (int)((dot + (1 << 26)) >> 27);
        }
    }
    /* 0x3f14a sets the pane's near distance from its zoom-2 focal length. */
    const int near_depth = 4 * ((c->width >= 2 ? c->width / 2 : 1) + 1);
    return dos_project_polygon(camera, count, near_depth, far_cm * 4.0f,
                               c->width, c->height, c->shift, depth_flags, pixels, key);
}

int glr_dos_depth_mode(const glr *r) { return r->dos_last_depth_mode; }

/* MW2.EXE 0x3f320: a point through the last DOS frame's projection integers (the HUD's markers: the target bracket
 * 0x298c0 / 0x29a30 and the nav marker 0x29470 by way of 0x29860). d = round(W) - round(E) (whole cm), each camera row
 * (zoom mantissas folded in, 0x3ece0) >> 27 rounded (shrd + adc); z <= the view's near x 4 (DAT_0014feb0 = +0x3c x 4,
 * +0x3c = (zoom x half width >> 17) + 1 from 0x3ef30) counts as behind and is projected at |z| (0 -> 1); x = ((x << xs)
 * / z + 2 >> 2) + the centre (x0 + x1 + 1) >> 1, y = (y1 - y0) - (((y << ys) / z + 2 >> 2) + (y0 + y1 + 1) >> 1) -
 * one row above the 3D vertices' 0x3dfb7 (centre - q). Returns 1 in front and inside the view (x0..x1, y0..y1), 0 if
 * not, -1 without a DOS frame. p: GL coordinates (as the vertices); z: the camera z (quarter cm) */
void glr_dos_view(const glr *r, uint32_t *zhw, int *w, int *h) { *zhw = r->dos_zhw; *w = r->dos_vw; *h = r->dos_vh; }
int glr_dos_project(const glr *r, const float p[3], int *sx, int *sy, int *sz)
{
    int64_t d[3], c[3];
    int k, z, beh;
    const int cx = r->dos_vw >> 1, cy = r->dos_vh >> 1, near4 = (int)(((r->dos_zhw >> 17) + 1) * 4);
    if (!r->dos_ok) return -1;
    d[0] = (int64_t)floor((double)p[0] + 0.5) - (int64_t)floor((double)r->dos_eye[0] + 0.5);
    d[1] = (int64_t)floor((double)p[1] + 0.5) - (int64_t)floor((double)r->dos_eye[1] + 0.5);
    d[2] = (int64_t)floor(-(double)p[2] + 0.5) - (int64_t)floor(-(double)r->dos_eye[2] + 0.5);
    for (k = 0; k < 3; k++) {
        int64_t t = r->dos_R[k][0] * d[0] + r->dos_R[k][1] * d[1] + r->dos_R[k][2] * d[2];
        c[k] = (int32_t)((t >> 27) + ((t >> 26) & 1));
    }
    z = (int)c[2];
    if (sz) *sz = z;
    beh = z <= near4;
    if (beh) z = z < 0 ? -z : z == 0 ? 1 : z;
    *sx = cx + dos_project_axis(c[0], r->dos_sh[0], z);
    *sy = (r->dos_vh - 1) - (dos_project_axis(c[1], r->dos_sh[1], z) + cy);
    return !beh && *sx >= 0 && *sx <= r->dos_vw - 1 && *sy >= 0 && *sy <= r->dos_vh - 1;
}
void glr_dos_depth_sort(int *id, int *key, int lo, int hi)   /* 0x3cea0, element by element */
{
    while (hi > lo) {
        int i = lo, j = hi + 1, pv = key[lo], t;
        for (;;) {
            do i++; while (i <= hi && pv < key[i]);   /* (the original reads on past the end; a later key stops it or i >= j) */
            do j--; while (pv > key[j]);
            if (i >= j) break;
            t = id[i]; id[i] = id[j]; id[j] = t;
            t = key[i]; key[i] = key[j]; key[j] = t;
        }
        t = id[lo]; id[lo] = id[j]; id[j] = t;
        t = key[lo]; key[lo] = key[j]; key[j] = t;
        if (j - lo < hi - j) {
            if (lo < j - 1) glr_dos_depth_sort(id, key, lo, j - 1);
            lo = j + 1;
        } else {
            if (j + 1 < hi) glr_dos_depth_sort(id, key, j + 1, hi);
            hi = j - 1;
        }
    }
}

typedef struct {
    const glr_dos_face *face;
    int layer, key;
} glr_dos_queue_entry;

static int dos_submission_order(const void *a, const void *b)
{
    const glr_dos_queue_entry *x = a, *y = b;
    const glr_dos_face *xf = x->face, *yf = y->face;
    /* The DUMMY roots stay at the end of the submitted list, in reverse
     * placement order, through swaps of their actor's outside model. */
    const int xp = xf->count == 1 && !xf->scene_order, yp = yf->count == 1 && !yf->scene_order;
    if (xp != yp) return xp - yp;
    if (xp) return yf->part - xf->part;
    /* Moving and camera-facing scenery keep their positions in the list,
     * even when their current poses come from the actors' vertex buffer. */
    const int xs = xf->scene_order, ys = yf->scene_order;
    const int x_actor = x->layer == GLR_ACTORS && !xs, y_actor = y->layer == GLR_ACTORS && !ys;
    const int x_live = x_actor || xf->scrub, y_live = y_actor || yf->scrub;
    if (xf->cockpit != yf->cockpit) {
        if (xf->cockpit) return y_live ? 1 : -1;
        return x_live ? -1 : 1;
    }
    if (x_live != y_live) return y_live - x_live;
    if (xf->scrub && yf->scrub) {
        if (xf->scrub_root != yf->scrub_root) return xf->scrub_root - yf->scrub_root;
        if (xf->part != yf->part) return xf->part - yf->part;
    } else if (x_live) {
        if (xf->sequence != yf->sequence) return yf->sequence - xf->sequence;
        if (xf->scrub != yf->scrub) return yf->scrub - xf->scrub;
    } else if (xs != ys) return ys - xs;
    if (xf->part != yf->part) return yf->part - xf->part;
    return xf->polygon - yf->polygon;
}

static int dos_face_key(glr_dos_queue_entry *item, const float eye[3], const int64_t rows[3][3],
                         int w, int h, const int shifts[2], int near_depth, float far_depth, int (*projected)[2])
{
    const glr_dos_face *f = item->face;
    const float facing = (f->corner[0][0] - eye[0]) * f->normal[0] +
                         (f->corner[0][1] - eye[1]) * f->normal[1] +
                         (f->corner[0][2] - eye[2]) * f->normal[2];
    if (f->count > 2 && !f->two_sided && facing <= 0.0f) return 0;
    if ((f->sphere[3] > 0.0f || f->count == 1) && far_depth > 0.0f) {
        const float dx = f->sphere[0] - eye[0], dy = f->sphere[1] - eye[1], dz = f->sphere[2] - eye[2];
        const float limit = far_depth * 0.25f + f->sphere[3];
        if (dx * dx + dy * dy + dz * dz > limit * limit) return 0;
    }
    const int64_t origin[3] = {(int64_t)floor(eye[0] + 0.5), (int64_t)floor(eye[1] + 0.5),
                               (int64_t)floor(-eye[2] + 0.5)};
    int cam[WTB_MAX_POLY_VERTS][3];
    for (int i = 0; i < f->count; i++) {
        const float *p = f->corner[i];
        const int64_t delta[3] = {(int64_t)floor(p[0] + 0.5) - origin[0], (int64_t)floor(p[1] + 0.5) - origin[1],
                                  (int64_t)floor(-p[2] + 0.5) - origin[2]};
        for (int c = 0; c < 3; c++) {
            const int64_t dot = rows[c][0] * delta[0] + rows[c][1] * delta[1] + rows[c][2] * delta[2];
            cam[i][c] = (int)((dot + (1 << 26)) >> 27);
        }
    }
    int key;
    const int count = dos_project_polygon(cam, f->count, near_depth, far_depth, w, h, shifts, f->flags, projected, &key);
    if (!count) return 0;
    item->key = key;
    return count;
}

/* The normalisers at MW2.EXE 0x3f0a8 and 0x3f0e1 use the sine and
 * cosine of the plane angle at the focal multiplier rounded down to 1/16. */
static int dos_plane_normaliser(int zoom)
{
    const double sample = (zoom >> 12) / 16.0;
    const double cosine = 536870912.0 / sqrt(1.0 + sample * sample);
    const int32_t sine = (int32_t)(sample * cosine);
    return ((int32_t)cosine >> 13) + dos_round29((int64_t)sine * zoom);
}

/* MW2.EXE 0x3f648 and 0x3f6da: the distance from the sphere's centre
 * to each side plane must be no greater than the object's radius. */
static int dos_sphere_outside(const float sphere[4], const float eye[3], const int64_t camera[3][3],
                              const int zoom[2], const int normaliser[2])
{
    const int64_t delta[3] = {(int64_t)floor(sphere[0] + 0.5) - (int64_t)floor(eye[0] + 0.5),
                             (int64_t)floor(sphere[1] + 0.5) - (int64_t)floor(eye[1] + 0.5),
                             (int64_t)floor(-sphere[2] + 0.5) - (int64_t)floor(-eye[2] + 0.5)};
    int32_t centre[3];
    for (int i = 0; i < 3; i++)
        centre[i] = dos_round29(camera[i][0] * delta[0] + camera[i][1] * delta[1] + camera[i][2] * delta[2]);
    for (int i = 0; i < 2; i++) {
        const int64_t distance = (int64_t)abs(centre[i]) * zoom[i] - (int64_t)centre[2] * 65536;
        if (distance / normaliser[i] > (int)sphere[3]) return 1;
    }
    return 0;
}

static void dos_vertex_depth(glr_layer *layer, float **depth, const glr_dos_face *face, float z, float mode)
{
    if (!*depth) {
        const size_t bytes = (size_t)layer->vertex_count * 4 * sizeof **depth;
        *depth = rb_stream(bytes, &layer->dos_depth_offset);
        memset(*depth, 0, bytes);
        layer->dos_depth_bound = 1;
    }
    const int end = face->first + (face->sprite ? 6 : 3 * (face->count - 2));
    for (int j = face->first; j < end; j++) {
        (*depth)[4 * j] = z;
        (*depth)[4 * j + 3] = mode;
    }
}

enum { DOS_DEPTH_MAX = (1 << 24) - 1 };

typedef struct {
    uint32_t *pixels;
    uint32_t palette[256];
    int width, height;
} dos_wire_frame;

static void dos_wire_face(const dos_wire_frame *wire, const glr_dos_face *face,
                          int points[][2], int count)
{
    dos_raster_wire(wire->pixels, wire->width, wire->height, points, count,
                    wire->palette[0], wire->palette[face->wire_ink]);
}

/* Keep room for unranked geometry and separate consecutive painter entries. */
static int dos_rank_depth(const glr *r, int sort_key, int previous)
{
#ifdef MW2_RB_GL12
    const int depth_spacing = 2;
#else
    /* GPU clip-space conversion and interpolation can merge closer ranks. */
    const int depth_spacing = 4;
#endif
    const int key = sort_key & ~0x40000000;
    const double z = 0.5 * (1.0 + (double)r->F.u_dos_depth[0] + (double)r->F.u_dos_depth[1] / key);
    int depth = sort_key & 0x40000000 ? DOS_DEPTH_MAX - 1 : (int)lround(z * DOS_DEPTH_MAX);
    if (depth > previous - depth_spacing) depth = previous - depth_spacing;
    return depth < 0 ? 0 : depth;
}

/* The detached sky uses its own painter queue, with the previous frame's
 * depth mode and no far limit (MW2.EXE 0x105ad). */
static int dos_sky_depths(glr *r, const float eye[3], const int64_t rows[3][3],
                          int w, int h, const int shifts[2], int depth_mode, const dos_wire_frame *wire)
{
    glr_layer *layer = &r->layer[GLR_SKY];
    const int capacity = layer->dos_face_count;
    if (!capacity) return 1;
    int *indices = malloc((size_t)capacity * 2 * sizeof *indices);
    if (!indices) return 0;
    int *keys = indices + capacity;
    int count = 0;
    for (int i = 0; i < capacity; i++) {
        glr_dos_face face = layer->dos_faces[i];
        if (face.sort_only && !wire) continue;
        face.flags = (face.flags & ~(DOS_DEPTH_AVERAGE | DOS_DEPTH_NEAREST)) | depth_mode;
        glr_dos_queue_entry item = {.face = &face, .layer = GLR_SKY};
        if (dos_face_key(&item, eye, rows, w, h, shifts, r->F.u_dos_near, 0.0f, NULL)) {
            indices[count] = i;
            keys[count++] = item.key;
        }
    }
    glr_dos_depth_sort(indices, keys, 0, count - 1);
    int previous = DOS_DEPTH_MAX;
    float *vertex_depth = NULL;
    for (int i = 0; i < count; i++) {
        if (wire) {
            glr_dos_face face = layer->dos_faces[indices[i]];
            face.flags = (face.flags & ~(DOS_DEPTH_AVERAGE | DOS_DEPTH_NEAREST)) | depth_mode;
            glr_dos_queue_entry item = {.face = &face, .layer = GLR_SKY};
            int points[2 * WTB_MAX_POLY_VERTS][2];
            int n = dos_face_key(&item, eye, rows, w, h, shifts, r->F.u_dos_near, 0.0f, points);
            dos_wire_face(wire, &face, points, n);
            continue;
        }
        previous = dos_rank_depth(r, keys[i], previous);
        const float z = (float)(2.0 * previous / DOS_DEPTH_MAX - 1.0);
        dos_vertex_depth(layer, &vertex_depth, &layer->dos_faces[indices[i]], z, 1.0f);
    }
    free(indices);
    return 1;
}

typedef struct {
    float *vertices;
    size_t count, capacity;
    int width, height, failed;
} dos_outline_buffer;

static void dos_outline_run(dos_outline_buffer *out, int x0, int y0, int x1, int y1, const uint8_t colour[4])
{
    if (out->count + 6 > out->capacity) {
        const size_t capacity = out->capacity ? out->capacity * 2 : 256;
        float *vertices = realloc(out->vertices, capacity * FLOATS_PER_VERTEX * sizeof *vertices);
        if (!vertices) { out->failed = 1; return; }
        out->capacity = capacity;
        out->vertices = vertices;
    }
    const float left = 2.0f * (float)x0 / (float)out->width - 1.0f;
    const float right = 2.0f * (float)(x1 + 1) / (float)out->width - 1.0f;
    const float top = 1.0f - 2.0f * (float)y0 / (float)out->height;
    const float bottom = 1.0f - 2.0f * (float)(y1 + 1) / (float)out->height;
    const float corners[6][2] = {
        {left, bottom}, {right, bottom}, {right, top},
        {left, bottom}, {right, top}, {left, top},
    };
    float *vert = out->vertices + out->count * FLOATS_PER_VERTEX;
    for (int i = 0; i < 6; i++) {
        vert = env_vertex(vert, corners[i][0], corners[i][1], 0.0f, 0, 1, 0, 0, 0);
        for (int c = 0; c < 3; c++) vert[c - 5] = (float)colour[c] / 255.0f;
    }
    out->count += 6;
}

/* The DOS line at 0x53821 takes the later polygon corner first. Its 32-bit
 * fractional accumulator starts halfway through a pixel and keeps its phase at the clip edge. */
static void dos_outline_edge(dos_outline_buffer *out, const int start[2], const int end[2], const uint8_t colour[4])
{
    const int delta[2] = {abs(end[0] - start[0]), abs(end[1] - start[1])};
    const int sign[2] = {end[0] >= start[0] ? 1 : -1, end[1] >= start[1] ? 1 : -1};
    const int major = delta[0] < delta[1], minor = 1 - major;
    const int length = delta[major];
    const int limits[2] = {out->width, out->height};
    const int first = sign[major] > 0 ? -start[major] : start[major] - limits[major] + 1;
    const int last = sign[major] > 0 ? limits[major] - start[major] - 1 : start[major];
    const uint64_t slope = length ? ((uint64_t)delta[minor] << 32) / (unsigned)length : 0;
    const int high = last < length ? last : length;
    for (int step = first > 0 ? first : 0; step <= high && !out->failed;) {
        const uint64_t fraction = slope * (unsigned)step + (1ull << 31);
        const int displacement = (int)(fraction >> 32);
        const int at = start[minor] + sign[minor] * displacement;
        if (at < 0 || at >= limits[minor]) { step++; continue; }
        int stop = step + 1;
        while (stop <= high && ((slope * (unsigned)stop + (1ull << 31)) >> 32) == (unsigned)displacement)
            stop++;
        const int lo = start[major] + sign[major] * (sign[major] > 0 ? step : stop - 1);
        const int hi = start[major] + sign[major] * (sign[major] > 0 ? stop - 1 : step);
        if (major == 0) dos_outline_run(out, lo, at, hi, at, colour);
        else dos_outline_run(out, at, lo, at, hi, colour);
        step = stop;
    }
}

static void dos_wire_effect(glr_dos_face *face, const glr_sprite *sprite, int index, const int64_t camera[3][3])
{
    *face = (glr_dos_face){.sequence = sprite->dos_sequence, .part = index,
                         .flags = (uint16_t)sprite->dos_flags, .two_sided = 1,
                         .count = sprite->has_tri ? 3 : 4, .wire_ink = sprite->wire_code == 2 ? 11 : 8};
    static const int8_t corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    if (sprite->has_tri || sprite->quad) {
        for (int i = 0; i < face->count; i++)
            memcpy(face->corner[i], sprite->has_tri ? sprite->tri[i] : sprite->qv[i], sizeof face->corner[i]);
    } else {
        float half_w = sprite->half_w, half_h = sprite->half_h;
        float centre[3];
        memcpy(centre, sprite->pos, sizeof centre);
        if (sprite->bb) {
            float diagonal2 = 0.0f;
            for (int axis = 0; axis < 3; axis++) {
                const float d = sprite->top[axis] - sprite->pos[axis];
                diagonal2 += d * d;
                centre[axis] += 0.5f * d;
            }
            half_w = half_h = 0.5f * sqrtf(diagonal2);
        }
        for (int i = 0; i < face->count; i++) {
            const float a = corner[i][0] * half_w, b = corner[i][1] * half_h;
            for (int axis = 0; axis < 3; axis++) {
                face->corner[i][axis] = centre[axis] + (a * camera[0][axis] + b * camera[1][axis]) / 536870912.0f;
            }
        }
    }
    for (int i = 0; i < face->count; i++) face->corner[i][2] = -face->corner[i][2];
}

/* Preserve the DOS sort while submitting geometry in material batches. */
static int dos_draw_depths(glr *r, const float eye[3], const int64_t rows[3][3],
                           int w, int h, const int shifts[2], const int64_t camera[3][3],
                           uint32_t focal, uint32_t aspect, size_t *line_offset, int *line_vertices,
                           int *depth_mode, const dos_wire_frame *wire)
{
    const int zoom[2] = {(int)focal, (int)(dos_round16((int64_t)focal * aspect) * w / h)};
    const int normaliser[2] = {dos_plane_normaliser(zoom[0]), dos_plane_normaliser(zoom[1])};
    int rejected = 0;
    int capacity = 0;
    for (int li = 0; li < GLR_LAYERS; li++)
        if (li != GLR_SKY) capacity += r->layer[li].dos_face_count;
    const int effect_count = wire ? r->spr_n : 0;
    const int effect_capacity = effect_count * FX_DOS_OUTLINE_FACES;
    capacity += effect_capacity;
    if (!capacity) return wire != NULL;
    glr_dos_queue_entry *queue = malloc((size_t)capacity * sizeof *queue);
    int *indices = malloc((size_t)capacity * 2 * sizeof *indices);
    glr_dos_face *effects = effect_capacity ? malloc((size_t)effect_capacity * sizeof *effects) : NULL;
    if (!queue || !indices || (effect_count && !effects)) { free(queue); free(indices); free(effects); return 0; }
    int count = 0;
    glr_dos_queue_entry last_shape = {0};
    for (int li = 0; li < GLR_LAYERS; li++) {
        const glr_layer *layer = &r->layer[li];
        if (li == GLR_SKY) continue;
        int part = -1, outside = 0;
        for (int i = 0; i < layer->dos_face_count; i++) {
            const glr_dos_face *face = &layer->dos_faces[i];
            if (!wire && face->count == 2) continue;
            glr_dos_queue_entry item = {.face = face, .layer = li};
            if (part != face->part) {
                part = face->part;
                outside = (face->sphere[3] > 0.0f || face->count == 1) &&
                          dos_sphere_outside(face->sphere, eye, camera, zoom, normaliser);
                /* The main pass sets its flags once per accepted shape (0x3cfb3),
                 * even if none of that shape's faces enter the painter sort. */
                if (!outside && !face->cockpit &&
                    (!last_shape.face || dos_submission_order(&last_shape, &item) < 0)) {
                    const float dx = face->sphere[0] - eye[0], dy = face->sphere[1] - eye[1];
                    const float dz = face->sphere[2] - eye[2], limit = r->F.u_far + face->sphere[3];
                    if (r->F.u_far <= 0.0f || dx * dx + dy * dy + dz * dz <= limit * limit)
                        last_shape = item;
                }
            }
            if (outside) {
                if (!face->sort_only) queue[capacity - 1 - rejected++] = item;
                continue;
            }
            dos_face_key(&item, eye, rows, w, h, shifts, r->F.u_dos_near, r->F.u_far * 4.0f, NULL);
            if (item.key) queue[count++] = item;
            /* An offscreen source triangle can generate a quad inside the frame.
             * Hide that quad unless one of its windings survives the DOS queue. */
            else if (face->sprite && !face->sort_only) queue[capacity - 1 - rejected++] = item;
        }
    }
    if (last_shape.face) *depth_mode = last_shape.face->depth_mode;
    int effect_faces = 0;
    const int32_t wire_eye[3] = {(int32_t)floor(eye[0] + 0.5), (int32_t)floor(eye[1] + 0.5),
                                 (int32_t)floor(-eye[2] + 0.5)};
    for (int i = 0; i < effect_count; i++) {
        const glr_sprite *sprite = &r->spr[i];
        if (sprite->dos_point) continue;  /* Already in the authored world queue. */
        const fx_dos_outline *outline = sprite->dos_outline;
        const int faces = outline ? outline->count : 1;
        for (int j = 0; j < faces; j++) {
            glr_dos_face *face = &effects[effect_faces];
            if (outline) {
                int32_t placed[4][3];
                const int n = fx_dos_outline_place(&outline->face[j], &sprite->dos_pose, wire_eye, placed);
                if (!n) continue;
                *face = (glr_dos_face){.sequence = sprite->dos_sequence, .part = i, .polygon = j,
                                      .flags = outline->draw_flags, .two_sided = 1, .count = n,
                                      .wire_ink = sprite->wire_code == 2 ? 11 : 8};
                /* The authored face already passed the original integer facing test. */
                for (int k = 0; k < n; k++) {
                    face->corner[k][0] = (float)placed[k][0];
                    face->corner[k][1] = (float)placed[k][1];
                    face->corner[k][2] = -(float)placed[k][2];
                }
            } else dos_wire_effect(face, sprite, i, camera);
            glr_dos_queue_entry item = {.face = face, .layer = GLR_ACTORS};
            if (dos_face_key(&item, eye, rows, w, h, shifts, r->F.u_dos_near, r->F.u_far * 4.0f, NULL)) {
                queue[count++] = item;
                effect_faces++;
            }
        }
    }
    int *keys = indices + capacity;
    qsort(queue, (size_t)count, sizeof *queue, dos_submission_order);
    for (int i = 0; i < count; i++) { indices[i] = i; keys[i] = queue[i].key; }
    glr_dos_depth_sort(indices, keys, 0, count - 1);
    if (wire) {
        for (int i = 0; i < count; i++) {
            glr_dos_queue_entry item = queue[indices[i]];
            if (item.face->cockpit) continue;
            int points[2 * WTB_MAX_POLY_VERTS][2];
            const int n = dos_face_key(&item, eye, rows, w, h, shifts, r->F.u_dos_near, r->F.u_far * 4.0f, points);
            dos_wire_face(wire, item.face, points, n);
        }
        free(effects);
        free(indices);
        free(queue);
        return 1;
    }
    int previous_depth = DOS_DEPTH_MAX;
    for (int i = 0; i < count; i++)
        keys[i] = previous_depth = dos_rank_depth(r, keys[i], previous_depth);

    for (int li = 0; li < GLR_LAYERS; li++) {
        glr_layer *layer = &r->layer[li];
        float *vertex_depth = NULL;
        for (int i = capacity - rejected; i < capacity; i++)
            if (queue[i].layer == li) dos_vertex_depth(layer, &vertex_depth, queue[i].face, 0.0f, 2.0f);
        for (int i = 0; i < count; i++) {
            const glr_dos_queue_entry *item = &queue[indices[i]];
            if (item->layer != li || item->face->sort_only) continue;
            const float z = (float)(2.0 * keys[i] / DOS_DEPTH_MAX - 1.0);
            dos_vertex_depth(layer, &vertex_depth, item->face, z, 1.0f);
        }
    }
    /* Bit 30 of the DOS sort key (0x3e508) puts these outlines behind the
     * ordinary world faces. Emit their original pixel spans in queue order. */
    dos_outline_buffer out = {.width = w, .height = h};
    for (int i = 0; i < count && !out.failed; i++) {
        glr_dos_queue_entry item = queue[indices[i]];
        if (!(item.key & 0x40000000)) break;
        if (!item.face->outline_colour) continue;
        int points[2 * WTB_MAX_POLY_VERTS][2];
        const int n = dos_face_key(&item, eye, rows, w, h, shifts, r->F.u_dos_near, r->F.u_far * 4.0f, points);
        const uint8_t *colour = r->dos_img[16][item.face->outline_colour - 1];
        for (int j = 0; j < n; j++)
            dos_outline_edge(&out, points[(j + 1) % n], points[j], colour);
    }
    if (out.count && !out.failed) {
        *line_offset = glr_stream(out.vertices, out.count * FLOATS_PER_VERTEX);
        *line_vertices = (int)out.count;
    }
    free(out.vertices);
    free(indices);
    free(queue);
    return !out.failed;
}
static void dos_pit_ranks(const glr *r, const int64_t R[3][3], const float eye_gl[3], int w, int h,
                          const int ps[2], int depth_mode, int *ranks, const dos_wire_frame *wire)
{
    int id[GLR_PIT_MAX], key[GLR_PIT_MAX], nl = 0, o, k, c;
    int wire_points[GLR_PIT_MAX][2 * WTB_MAX_POLY_VERTS][2], wire_count[GLR_PIT_MAX];
    double E[3] = {floor(eye_gl[0] + 0.5), floor(eye_gl[1] + 0.5), floor(-eye_gl[2] + 0.5)};
    for (o = 0; o < r->pit_n; o++) {
        int cam[WTB_MAX_POLY_VERTS][3];
        const int nv = r->pit_nv[o];
        ranks[o] = -1;
        for (k = 0; k < nv; k++) {
            const float *W = r->pit_v[o][k];
            int64_t d[3];
            for (c = 0; c < 3; c++) d[c] = (int64_t)(floor(W[c] + 0.5) - E[c]);
            for (c = 0; c < 3; c++) {
                const int64_t dot = R[c][0] * d[0] + R[c][1] * d[1] + R[c][2] * d[2];
                cam[k][c] = (int)((dot + (1 << 26)) >> 27);
            }
        }
        if (wire) {
            const float *p = r->pit_v[o][0], *normal = r->pit_normal[o];
            if ((p[0] - eye_gl[0]) * normal[0] + (p[1] - eye_gl[1]) * normal[1] -
                (p[2] + eye_gl[2]) * normal[2] >= 0.0f) continue;
        }
        const int n = dos_project_polygon(cam, nv, DOS_COCKPIT_NEAR, 0.0f, w, h, ps, depth_mode,
                                          wire ? wire_points[o] : NULL, &key[nl]);
        if (n) { wire_count[o] = n; id[nl++] = o; }
    }
    if (nl > 1) glr_dos_depth_sort(id, key, 0, nl - 1);
    if (wire) {
        for (k = 0; k < nl; k++) {
            o = id[k];
            dos_raster_wire(wire->pixels, w, h, wire_points[o], wire_count[o],
                            wire->palette[0], wire->palette[r->pit_wire_ink[o]]);
        }
    } else for (k = 0; k < nl; k++) ranks[id[k]] = k;
}

static int dos_wire_begin(glr *r, dos_wire_frame *wire, int w, int h)
{
    const size_t pixels = (size_t)w * (size_t)h;
    if (pixels > r->dos_wire_capacity) {
        uint32_t *grown = realloc(r->dos_wire_pixels, pixels * sizeof *grown);
        if (!grown) return 0;
        r->dos_wire_pixels = grown;
        r->dos_wire_capacity = pixels;
    }
    if (!r->dos_wire_tex) r->dos_wire_tex = rb_tex_new();
    if (!r->dos_wire_tex) return 0;
    *wire = (dos_wire_frame){.width = w, .height = h, .pixels = r->dos_wire_pixels};
    memcpy(wire->palette, r->dos_img[16], sizeof wire->palette);
    for (size_t i = 0; i < pixels; i++) wire->pixels[i] = wire->palette[0];
    return 1;
}

static void dos_wire_present(glr *r, const dos_wire_frame *wire)
{
    rb_tex_image(r->dos_wire_tex, wire->width, wire->height, wire->pixels, 0);
    rb_tex_filter(r->dos_wire_tex, RB_NEAREST, RB_NEAREST);
    rb_tex_wrap(r->dos_wire_tex, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
    rb_depth_test(0);
    rb_depth_write(0);
    hud_draw_screen_texture(r->dos_wire_tex, -1, -1, 1, 1, 1, 0);
    rb_depth_test(1);
    rb_depth_write(1);
    rb_scissor(0, 0, 0, 0, 0);
}

/* 3Dfx: an alpha-flag polygon on this texture reads mw2.mip (0x1002c880 -> 0x100669f0): the engine fills the file at its
 * first run (0x1002cfd0 -> 0x10066c70) with every 128 x 128 CEL of ids 1..0x51b, as ARGB4444 (0x10066b90 sets the flag
 * 0x10265710) - its own cache entry (key = the mw2.mip index entry, 0x10066a30) */
static int tex_mip(const glr_view *v, const texture *t)
{
    return v->tex_cache == 1 && t && t->w == 128 && t->h == 128 && t->cel >= 1 && t->cel < 0x51c;
}

/* Visible polygons enter the depth queue in layer and polygon order. */
static float cache_depth(const glr_fpoly *g, const glr_view *v, const float view[16], const float mvp[16], const float eye[3])
{
    if (g->has_nrm && (g->c[0][0] - eye[0]) * g->nrm[0] + (g->c[0][1] - eye[1]) * g->nrm[1] + (g->c[0][2] - eye[2]) * g->nrm[2] >= 0) return 0;
    if (v->far_cull > 0 && g->sph[3] > 0) {
        float sc[3];
        for (int i = 0; i < 3; i++) sc[i] = view[i] * g->sph[0] + view[4 + i] * g->sph[1] + view[8 + i] * g->sph[2] + view[12 + i];
        const float limit = v->far_cull + g->sph[3];
        if (sc[0] * sc[0] + sc[1] * sc[1] + sc[2] * sc[2] > limit * limit || -sc[2] > limit) return 0;
    }
    int out = 0x3f;
    float depth = 0;
    for (int k = 0; k < g->n; k++) {
        const float *p = g->c[k];
        float z = -(view[2] * p[0] + view[6] * p[1] + view[10] * p[2] + view[14]);
        float q[4];
        for (int i = 0; i < 4; i++) q[i] = mvp[i] * p[0] + mvp[4 + i] * p[1] + mvp[8 + i] * p[2] + mvp[12 + i];
        out &= (q[0] < -q[3] ? 1 : 0) | (q[0] > q[3] ? 2 : 0) | (q[1] < -q[3] ? 4 : 0) | (q[1] > q[3] ? 8 : 0)
             | (q[2] < -q[3] ? 16 : 0) | (v->far_cull > 0 && z > v->far_cull ? 32 : 0);
        if (z > depth) depth = z;
    }
    return out ? 0 : depth;
}

/* Cache candidates use one format per CEL. For a tie, use the first
 * candidate in the original first-pivot depth sort (3Dfx 0x10029ff0).
 * The whole visible queue matters even when two faces share every corner. */
static void tex_cache_decide(glr *r, const glr_view *v, const float view[16], const float mvp[16], const float eye[3])
{
    int slot[GLR_SLOTS], any = 0, notex = (v->notex_actors ? 1 : 0) | (v->notex_world ? 2 : 0);
    float depth[GLR_SLOTS] = {0};
    int8_t alpha[GLR_SLOTS];
    uint8_t tied[GLR_SLOTS] = {0};
    for (int s = 0; s < GLR_SLOTS; s++) {
        texture *t = (texture *)r->tex_src[s];
        slot[s] = s;
        alpha[s] = -1;
        if (!t || !t->alt || t->upfmt) continue;
        for (int k = 0; k < GLR_SLOTS && t->cel > 0; k++) {
            const texture *other = r->tex_src[k];
            if (!other || !other->alt || other->cel != t->cel) continue;
            if (other->upfmt) { t->upfmt = other->upfmt; break; }
            if (k < slot[s]) slot[s] = k;
        }
        any |= !t->upfmt;
    }
    if (!any) return;
    for (int li = 0; li < GLR_LAYERS; li++) {
        const glr_layer *L = &r->layer[li];
        if (v->solo && li != GLR_ACTORS) continue;
        for (int i = 0; i < L->fp_n; i++) {
            const glr_fpoly *g = &L->fp[i];
            if (g->slot < 0 || (g->cls & notex)) continue;
            const texture *t = r->tex_src[g->slot];
            if (!t || !t->alt || t->upfmt || (g->apoly && tex_mip(v, t))) continue;
            float z = cache_depth(g, v, view, mvp, eye);
            if (z <= 0) continue;
            int s = slot[g->slot];
            if (z > depth[s]) { depth[s] = z; alpha[s] = (int8_t)g->apoly; tied[s] = 0; }
            else if (z == depth[s] && alpha[s] != g->apoly) tied[s] = 1;
        }
    }
    any = 0;
    for (int s = 0; s < GLR_SLOTS; s++) any |= tied[s];
    if (any) {
        int total = 0, n = 0;
        for (int li = 0; li < GLR_LAYERS; li++) total += r->layer[li].fp_n;
        int *queue = malloc((size_t)total * 3 * sizeof *queue);
        if (queue) {
            int *key = queue + total, *candidate = key + total;
            for (int li = 0; li < GLR_LAYERS; li++) {
                const glr_layer *L = &r->layer[li];
                if (v->solo && li != GLR_ACTORS) continue;
                for (int i = 0; i < L->fp_n; i++) {
                    const glr_fpoly *g = &L->fp[i];
                    float z = cache_depth(g, v, view, mvp, eye);
                    if (z <= 0) continue;
                    queue[n] = n;
                    /* Positive IEEE floats have the same order as their bit patterns. */
                    memcpy(&key[n], &z, sizeof z);
                    candidate[n] = -1;
                    if (g->slot >= 0 && !(g->cls & notex)) {
                        const texture *t = r->tex_src[g->slot];
                        int s = slot[g->slot];
                        if (tied[s] && z == depth[s] && t && !t->upfmt && !(g->apoly && tex_mip(v, t)))
                            candidate[n] = 2 * s + g->apoly;
                    }
                    n++;
                }
            }
            glr_dos_depth_sort(queue, key, 0, n - 1);
            for (int i = 0; i < n; i++) {
                int pick = candidate[queue[i]];
                if (pick >= 0 && tied[pick / 2]) { alpha[pick / 2] = (int8_t)(pick % 2); tied[pick / 2] = 0; }
            }
            free(queue);
        }
    }
    for (int s = 0; s < GLR_SLOTS; s++) {
        texture *t = (texture *)r->tex_src[s];
        int k = slot[s];
        if (!t || !t->alt || t->upfmt || alpha[k] < 0) continue;
        t->upfmt = alpha[k] ? 2 : 1;
        if (mw2_development_env("MW2_STATE_DUMP")) printf("TEXCACHE slot=%#x cel=%d fmt=%s depth=%.0f\n", 0x100 + s, t->cel, alpha[k] ? "4444" : "1555", depth[k]);
    }
}

/* glr_view.alpha_blend (3Dfx 0x10067240): binds the texture slot s's alpha-flag polygons draw with - the reading the
 * cache holds (tex_cache_decide; a mw2.mip CEL: ARGB4444) - and returns their u_blend: 2 an ARGB4444 entry (+0x434 = 1:
 * grAlphaCombine(3, 4, 1, 1, 0), the texel's alpha squared), 3 an ARGB1555 one (guAlphaSource(1): the vertex alpha
 * 230.4 / 255 over the whole polygon) */
static int alpha_bind(glr *r, const glr_view *v, int s, int minf, int magf)
{
    const texture *T = r->tex_src[s];
    const int dec = T && T->alt && v->tex_cache && !r->ti_slots ? T->upfmt : 0;
    const int a4 = (dec != 1 || tex_mip(v, T)) && r->has_a[s];
    glr_bind(a4 ? r->tex_a[s] : r->tex[s], minf, magf);
    U2(r->D.u_texsize, (float)r->tex_w[s], (float)r->tex_h[s]);
    return a4 || !(T && T->alt) ? 2 : 3;
}

/* a layer whose alpha-flag polygons are all in its fp list (alpha_pass draws them; otherwise its slot loop, unsorted) */
static int alpha_deferred(const glr_layer *L)
{
    long a = 0, f = 0;
    int s, i;
    for (s = 0; s < GLR_SLOTS; s++) a += L->batch_acount[s];
    if (a == 0) return 0;
    for (i = 0; i < L->fp_n; i++) if (L->fp[i].apoly) f += 3 * (L->fp[i].n - 2);
    return a == f;
}

typedef struct { float key; int li, i; } glr_akey;
static int akey_cmp(const void *a, const void *b)
{
    const glr_akey *x = a, *y = b;
    return x->key > y->key ? -1 : x->key < y->key ? 1 : x->li != y->li ? x->li - y->li : x->i - y->i;
}

/* glr_view.alpha_blend: the alpha-flag polygons (types 8-11) after everything else. The 3Dfx engine has no depth buffer
 * (MW2.DLL never calls grDepthBufferMode: Glide's default, off) and draws a frame's polygons farthest first (0x1002b9b0
 * key = the deepest corner, quicksort 0x10029ff0): each blended polygon goes over whatever is farther and under what is
 * nearer. Here: depth test on (what is nearer stays in front; LEQUAL, so a copy drawn in place over an opaque one - the
 * TRNJAREA / TRNWAREA flag, S_BFLAGB type 9 over S_BFLAGQ type 7 - blends over it as when the engine draws it second),
 * depth writes off, the blended ones sorted by the same key (equal keys: emission order - the engine's quicksort leaves
 * them in an order the whole list decides), back-facing ones skipped as 0x1002b9b0 skips them ((corner 0 - eye) .
 * normal >= 0) */
static void alpha_pass(glr *r, const glr_view *v, const float view[16], const float eye[3], const int defer[GLR_LAYERS], int minf, int magf)
{
    static glr_akey *ak;
    static int cap;
    static const float off0[4] = {0, 0, 0, 0};
    int n = 0, li, i, k, cur_li = -1, cur_s = -1;
    for (li = 0; li < GLR_LAYERS; li++) {
        const glr_layer *L = &r->layer[li];
        if (!defer[li] || (v->solo && li != GLR_ACTORS)) continue;
        for (i = 0; i < L->fp_n; i++) {
            const glr_fpoly *g = &L->fp[i];
            float d = -1e30f;
            if (!g->apoly || L->batch_count[g->slot] <= 0) continue;
            if (g->has_nrm && (g->c[0][0] - eye[0]) * g->nrm[0] + (g->c[0][1] - eye[1]) * g->nrm[1] + (g->c[0][2] - eye[2]) * g->nrm[2] >= 0) continue;
            for (k = 0; k < g->n; k++) {
                const float cz = -(view[2] * g->c[k][0] + view[6] * g->c[k][1] + view[10] * g->c[k][2] + view[14]);
                if (cz > d) d = cz;
            }
            if (n == cap) {
                glr_akey *nk = realloc(ak, (size_t)(cap = cap ? 2 * cap : 256) * sizeof *ak);
                if (!nk) { cap = n; break; }
                ak = nk;
            }
            ak[n].key = d; ak[n].li = li; ak[n].i = i; n++;
        }
    }
    if (n <= 0) return;
    qsort(ak, (size_t)n, sizeof *ak, akey_cmp);
    rb_blend(RB_BLEND_ALPHA);
    rb_depth_write(0);
    rb_depth_func(RB_LEQUAL);
    r->D.u_textured = 1;
    for (k = 0; k < n; k++) {
        const glr_fpoly *g = &r->layer[ak[k].li].fp[ak[k].i];
        if (ak[k].li != cur_li) {
            cur_li = ak[k].li;
            glr_bind_layer(r, cur_li);
            UV(r->D.u_mono, cur_li == 1 ? v->mono : off0, 4);
        }
        if (g->slot != cur_s) {
            const int mode = alpha_bind(r, v, cur_s = g->slot, minf, magf);
            r->D.u_blend = mode;
            r->D.u_alpha = mode == 3 ? 230.4f / 255.0f : 1.0f;
        }
        glr_draw_arrays(r, g->first, 3 * (g->n - 2));
    }
    rb_blend(RB_BLEND_OFF);
    rb_depth_write(1);
    rb_depth_func(RB_LESS);
    r->D.u_blend = 0;
    r->D.u_alpha = 1.0f;
}

static void draw_view(glr *r, const glr_view *v, int x0, int y0, int w, int h, int primary)
{
    for (int li = 0; li < GLR_LAYERS; li++) r->layer[li].dos_depth_bound = 0;
    float proj[16], view[16], mvp[16], eye[3], L[3], ll, dist;
    float yaw = v->yaw * 3.14159265f / 180.0f, pitch = v->pitch * 3.14159265f / 180.0f;
    float ly = v->look_yaw * 3.14159265f / 180.0f;
    float near_plane;
    int s;
    int minf = v->bilinear ? RB_LINEAR_MIPMAP_LINEAR : RB_NEAREST, magf = v->bilinear ? RB_LINEAR : RB_NEAREST;
    int eminf, emagf;
    if (v->tex_min) minf = (int)v->tex_min;   /* an edition's own filtering */
    if (v->tex_mag) magf = (int)v->tex_mag;
    if (r->dos) minf = magf = RB_NEAREST;        /* DOS: texel indices, never blended */
    eminf = v->env_min ? (int)v->env_min : minf; emagf = v->env_mag ? (int)v->env_mag : magf;

    /* auto framing: fit the bounding sphere in the vertical field of view */
    if (v->use_target) {
        r->center[0] = v->target[0]; r->center[1] = v->target[1]; r->center[2] = -v->target[2];
        dist = v->distance_abs;
    } else {
        dist = v->distance > 0 ? v->distance * r->radius
                               : r->radius / sinf(v->vfov * 3.14159265f / 360.0f) * 1.05f;
    }
    eye[0] = r->center[0] + dist * cosf(pitch) * sinf(yaw);
    eye[1] = r->center[1] + dist * sinf(pitch);
    eye[2] = r->center[2] + dist * cosf(pitch) * cosf(yaw);
    if (v->free_cam) {
        /* first person: game coords -> GL (z negated); look direction from yaw/pitch, yaw 0 = +z (game forward) */
        float lp = v->look_pitch * 3.14159265f / 180.0f;
        float flat = fabsf(v->look_pitch) == 90.0f ? 0.0f : cosf(lp);
        eye[0] = v->eye[0]; eye[1] = v->eye[1]; eye[2] = -v->eye[2];
        r->center[0] = eye[0] + flat * sinf(ly) * 1000.0f;
        r->center[1] = eye[1] + sinf(lp) * 1000.0f;
        r->center[2] = eye[2] - flat * cosf(ly) * 1000.0f;
        dist = 1200.0f; /* near plane = dist * 0.05 = 60 cm: the cockpit shell right at the eye isn't drawn (ASSUMED) */
    }
    const int dos_original_raster = r->dos && primary && w <= 1024 && h <= 768;
    const int dos_vga = dos_original_raster && w == 320 && h == 200;
    /* DOS changes the viewport and zoom without changing the display's aspect. */
    const int dos_vga_inset = r->dos && !primary && v->dos_screen_width == 320 && rb_target_height() == 200;
    const uint32_t dos_aspect = dos_pixel_aspect(dos_vga || dos_vga_inset);
    const float far_plane = (r->env_has[0] || v->extended_view) ? 2.0e6f : dist * 4.0f + r->radius * 2.0f;
    int dos_near = v->dos_near;
    near_plane = dist * (v->use_target ? 0.01f : 0.05f);
    if (r->dos && dos_near > 0) near_plane = (float)dos_near * 0.25f;
    perspective(proj, v->vfov, (float)w / (float)(h > 0 ? h : 1), near_plane, far_plane);
    if (dos_vga) proj[0] *= 1.2f;   /* preserve horizontal focal length with VGA's 5:6 vertical samples */
    if (dos_vga_inset) proj[5] *= (float)dos_aspect / 65536.0f;   /* the inset's horizontal zoom is already 2 */
    if (dos_original_raster && v->ortho_w <= 0 && dos_near <= 0) {
        /* At 0x3f140, the near plane is half the horizontal focal length plus one cm. */
        dos_near = 4 * (int)((((uint64_t)dos_zoom16(proj[0]) * (uint32_t)(w / 2)) >> 17) + 1);
        perspective_depth(proj, (float)dos_near * 0.25f, far_plane);
    }
    if (v->ortho_w > 0) {   /* x, y scaled to the width, depth over 0..2e6 */
        float hw = v->ortho_w * 0.5f, hh = hw * (float)h / (float)(w > 0 ? w : 1), zn = 1.0f, zf = 2.0e6f;
        memset(proj, 0, sizeof proj);
        proj[0] = 1.0f / hw; proj[5] = 1.0f / hh; proj[10] = -2.0f / (zf - zn); proj[14] = -(zf + zn) / (zf - zn); proj[15] = 1.0f;
    }
    look_at(view, eye, r->center, ly);
    mat_mul(mvp, proj, view);

    ll = sqrtf(v->light[0] * v->light[0] + v->light[1] * v->light[1] + v->light[2] * v->light[2]);
    for (s = 0; s < 3; s++) L[s] = v->light[s] / (ll > 0 ? ll : 1);

    rb_viewport(x0, y0, w, h);
    if (x0 || y0) rb_scissor(1, x0, y0, w, h);
    if (v->clip[2] > 0 && v->clip[3] > 0) rb_scissor(1, v->clip[0], v->clip[1], v->clip[2], v->clip[3]);
    {
        float black[4] = {0, 0, 0, 1};
        const float sky[4] = {v->sky_color[0], v->sky_color[1], v->sky_color[2], 1};
        if (v->wire && r->dos)
            for (int c = 0; c < 3; c++) black[c] = r->dos_img[16][0][c] / 255.0f;
        rb_clear(v->wire || v->solo ? black : sky, !r->dos || v->wire || v->solo || !v->dos_fill_disabled, 1);
    }
    rb_depth_test(1);
    rb_depth_write(1);
    rb_depth_func(RB_LESS);
    rb_blend(RB_BLEND_OFF);
    rb_depth_bias(0, 0, 0);   /* (no culling: winding isn't consistent in the data) */
    rb_program(r->prog);
    r->F.u_fbh = (float)rb_target_height();   /* (the shaders' GL gl_FragCoord) */
    r->F.u_point = 0;                 /* the sky and ground layers: the sun only (explosions light objects) */
    UV(r->F.u_lpos, v->light_pos, 3);
    UV(r->F.u_light, L, 3);
    r->F.u_ambient = v->ambient;
    UV(r->F.u_fog_color, v->fog_color, 3);
    (void)0;
    r->F.u_dos = 0;
    if (r->tint_on && !r->dos) UV(r->D.u_tint, r->tint, 3); else U3(r->D.u_tint, 1, 1, 1);
    r->D.u_tinton = r->tint_on && !r->dos && !r->ti_slots;   /* (not the Titanium look: its renderer not traced) */
    r->F.u_dsign = r->dsign;
    r->F.u_pfade = 0;
    r->D.u_horizon = 0;
    r->D.u_mga_lod = 0;
    r->D.u_alpha = 1.0f;
    r->D.u_blend = 0;
    r->F.u_ati = r->dos ? 0 : v->ati_tex;
    U4(r->F.u_tifog, v->ortho_w > 0 ? 0.0f : v->ti_fog[0], v->ti_fog[1], 0, v->ti_fog[2]);
    r->D.u_unlit = r->dos;            /* DOS: the sky and ground are flat palette colours, unlit (0x3c000) */
    {   /* the Titanium lights (glr_view.ti_light), in GL coordinates (z negated); off until the ground and the layers */
        float lv[2][3], lc[2][3], dp[GLR_TI_DYN][4], dc[GLR_TI_DYN][3];
        int lt[2], k2, nd = v->ti_dyn_n < GLR_TI_DYN ? v->ti_dyn_n : GLR_TI_DYN;
        for (k2 = 0; k2 < 2; k2++) {
            float x = v->ti_lvec[k2][0], y = v->ti_lvec[k2][1], z = -v->ti_lvec[k2][2], l = sqrtf(x * x + y * y + z * z);
            lt[k2] = v->ti_ltype[k2];
            if (lt[k2] == 1) { if (l > 0) { x /= l; y /= l; z /= l; } }   /* (0x1002f9f5 normalises a direction) */
            lv[k2][0] = x; lv[k2][1] = y; lv[k2][2] = z;
            memcpy(lc[k2], v->ti_lcol[k2], sizeof lc[k2]);
        }
        for (k2 = 0; k2 < nd; k2++) {
            dp[k2][0] = v->ti_dyn[k2][0]; dp[k2][1] = v->ti_dyn[k2][1]; dp[k2][2] = -v->ti_dyn[k2][2]; dp[k2][3] = v->ti_dyn[k2][3];
            dc[k2][0] = v->ti_dyn[k2][4]; dc[k2][1] = v->ti_dyn[k2][5]; dc[k2][2] = v->ti_dyn[k2][6];
        }
        r->D.u_tilit = 0;
        UV(r->F.u_tiamb, v->ti_amb, 3);
        UV(r->F.u_tignd, v->ti_gnd, 3);
        U2(r->F.u_tilt, lt[0], lt[1]);
        for (k2 = 0; k2 < 2; k2++) { UV(r->F.u_tilv[k2], lv[k2], 3); UV(r->F.u_tilc[k2], lc[k2], 3); }
        r->F.u_tidn = nd;
        for (k2 = 0; k2 < nd; k2++) { UV(r->F.u_tidp[k2], dp[k2], 4); UV(r->F.u_tidc[k2], dc[k2], 3); }
    }
    U2(r->D.u_texsize, 1, 1);            /* environment UVs are in texture repeats */
    r->D.u_textured = 1;
    {
        static const float off[4] = {0, 0, 0, 0};
        UV(r->D.u_wire, off, 4);
        UV(r->D.u_mono, off, 4);
    }
    if (!v->wire && !v->solo && (r->env_has[0] || r->env_has[1] || r->dos || r->dome_n > 0)) {
        /* Sky tent and ground quad, built around the camera each frame (vertex table
         * from the 3dfx engine). Sky: own projection, no depth, no fog. Ground:
         * world-anchored texture, fogged. GL z = -game z. */
        static const float SKY[16][5] = {
            {-64e6f, 2.2e6f, -64e6f, 0, 0}, {64e6f, 2.2e6f, -64e6f, 1, 0}, {76.8e6f, -0.4e6f, -76.8e6f, 1, 1}, {-76.8e6f, -0.4e6f, -76.8e6f, 0, 1},
            {-64e6f, 2.2e6f, 64e6f, 0, 0}, {64e6f, 2.2e6f, 64e6f, 1, 0}, {76.8e6f, -0.4e6f, 76.8e6f, 1, 1}, {-76.8e6f, -0.4e6f, 76.8e6f, 0, 1},
            {-64e6f, 2.2e6f, -64e6f, 0, 0}, {-64e6f, 2.2e6f, 64e6f, 1, 0}, {-76.8e6f, -0.4e6f, 76.8e6f, 1, 1}, {-76.8e6f, -0.4e6f, -76.8e6f, 0, 1},
            {64e6f, 2.2e6f, -64e6f, 0, 0}, {64e6f, 2.2e6f, 64e6f, 1, 0}, {76.8e6f, -0.4e6f, 76.8e6f, 1, 1}, {76.8e6f, -0.4e6f, -76.8e6f, 0, 1}};
        float env[(24 + 6 + 6 + 6 + 6) * FLOATS_PER_VERTEX], *f = env, sproj[16], sview[16], smvp[16], origin[3] = {0, 0, 0};
        float half = 2.0e6f, gs = r->tile_ground / (v->pvr_planes ? 16.0e6f : 32.0e6f);  /* repeats per unit */
        float cx = eye[0], cz = eye[2];
        int q, c;
        static const int QUAD[6] = {0, 1, 2, 0, 2, 3};
        for (q = 0; q < 4; q++)
            for (c = 0; c < 6; c++) {
                const float *sv = SKY[q * 4 + QUAD[c]];
                f = env_vertex(f, sv[0], sv[1], -sv[2], 0, 0, 0, sv[3] * r->tile_sky, sv[4] * r->tile_sky * 0.2f);   /* the skirt does not drift (0x100278b0, fixed UVs) */
            }
        if (v->pvr_planes) {
            /* SGL's sky is one plane, with UV zero at world X/Z zero (0x1005ed90, 0x1005efe0).
             * The stored tile count already accounts for the PowerVR repeat length. */
            const float sky_half = 5.0e8f, ss = r->tile_sky / 128.0e6f;
            const float sx[4] = {cx - sky_half, cx + sky_half, cx + sky_half, cx - sky_half};
            const float sz[4] = {cz + sky_half, cz + sky_half, cz - sky_half, cz - sky_half};
            for (c = 0; c < 6; c++) {
                const int k = QUAD[c];
                f = env_vertex(f, sx[k], 2.0e6f, sz[k], 0, 0, 0, sx[k] * ss + v->sky_scroll, -sz[k] * ss + v->sky_scroll);
            }
        } else {   /* the 3Dfx ceiling (0x10027ab0), drift on both axes */
            static const float CX[4] = {-64e6f, 64e6f, 64e6f, -64e6f}, CZ[4] = {-64e6f, -64e6f, 64e6f, 64e6f};
            static const float CU[4] = {0, 1, 1, 0}, CV[4] = {0, 0, 1, 1};
            for (c = 0; c < 6; c++) {
                int k = QUAD[c];
                f = env_vertex(f, CX[k], 2.0e6f, -CZ[k], 0, 0, 0, CU[k] * r->tile_sky + v->sky_scroll, CV[k] * r->tile_sky + v->sky_scroll);
            }
        }
        {
            float gx[4] = {cx - half, cx + half, cx + half, cx - half}, gz[4] = {cz - half, cz - half, cz + half, cz + half};
            for (c = 0; c < 6; c++) {
                int k = QUAD[c];
                f = env_vertex(f, gx[k], v->pvr_planes ? -10.0f : 0.0f, gz[k], 0, 1, 0, gx[k] * gs, -gz[k] * gs);
            }
        }
        /* the sky and ground fills draw without the alpha mask in the ATi look (ATi 0x1002e690 / 0x1002e7a0 -> 0x1002bc60
         * alpha argument 0 -> 0x10068830 C3D_ERS_TMAP_TEXOP none; 3Dfx 0x1002d460 / 0x1002d590 -> 0x1002d760 with alpha 0, so
         * 0x100674c0 sets no blend): bit 8 on vertices 0-35 (read with u_ati bit 4) */
        for (q = 0; q < 36; q++) env[q * FLOATS_PER_VERTEX + 11] = -8.0f;
        {   /* the PowerVR fog veil (0x1005ED90): a plane at y 55555.55, world-fixed, here +-64e6 around the eye (vertices 36-41) */
            float vx[4] = {cx - 64e6f, cx + 64e6f, cx + 64e6f, cx - 64e6f}, vz[4] = {cz - 64e6f, cz - 64e6f, cz + 64e6f, cz + 64e6f};
            for (c = 0; c < 6; c++) { int k = QUAD[c]; f = env_vertex(f, vx[k], 55555.55f, vz[k], 0, -1, 0, 0, 0); }
        }
        {   /* a full-window quad in clip space for the DOS horizon fill (vertices 42-47) */
            static const float QX[4] = {-1, 1, 1, -1}, QY[4] = {-1, -1, 1, 1};
            for (c = 0; c < 6; c++) { int k = QUAD[c]; f = env_vertex(f, QX[k], QY[k], 0.999f, 0, 0, 0, 0, 0); }
        }
        const size_t env_off = glr_stream(env, sizeof env / sizeof *env);
        glr_bind_stream(env_off);
        if (r->dos) {
            /* DOS (MW2.EXE 0x3c000): no sky or ground geometry - the window is filled at the horizon, sky above (with
             * its haze band), ground below; the terrain and objects draw over it */
            static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            float Fv[3] = {r->center[0] - eye[0], r->center[1] - eye[1], r->center[2] - eye[2]}, Rv[3], Uv[3], fl, rl, fy;
            fl = sqrtf(Fv[0] * Fv[0] + Fv[1] * Fv[1] + Fv[2] * Fv[2]); Fv[0] /= fl; Fv[1] /= fl; Fv[2] /= fl;
            Rv[0] = -Fv[2]; Rv[1] = 0; Rv[2] = Fv[0];   /* F x (0, 1, 0) */
            rl = sqrtf(Rv[0] * Rv[0] + Rv[2] * Rv[2]); if (rl < 1e-6f) rl = 1; Rv[0] /= rl; Rv[2] /= rl;
            Uv[0] = Rv[1] * Fv[2] - Rv[2] * Fv[1]; Uv[1] = Rv[2] * Fv[0] - Rv[0] * Fv[2]; Uv[2] = Rv[0] * Fv[1] - Rv[1] * Fv[0];
            fy = (float)h * 0.5f / tanf(v->vfov * 3.14159265f / 360.0f);
            rb_texture(1, r->dos_tex);
            UV(r->F.u_mvp, ident, 16);
            UV(r->F.u_view, ident, 16);
            UV(r->F.u_hz_r, Rv, 3); UV(r->F.u_hz_u, Uv, 3); UV(r->F.u_hz_f, Fv, 3);
            const float fx = fy;
            if (dos_vga_inset) fy *= (float)dos_aspect / 65536.0f;
            U4(r->F.u_hz_c, (float)x0 + (float)w * 0.5f, (float)y0 + (float)h * 0.5f, fx, fy);
            const int sky_width = v->dos_screen_width > 0 ? v->dos_screen_width : w;
            r->F.u_hz_band = v->dos_band * (float)sky_width / 320.0f;
            U2(r->F.u_hz_x, (float)x0, (float)(x0 + w));
            r->F.u_hz_smooth = v->dos_sky_smooth;
            r->D.u_horizon = 1;
            if (!v->dos_sky_smooth && v->ortho_w <= 0) {
                /* 0x14950 converts the authored height to a 16.16 fraction of 319.
                 * The raster uses that fraction of the full screen's last column, rounded. */
                const int64_t band_fraction = llround((double)v->dos_band * 65536.0) / 319;
                const int bands = (int)dos_round16(band_fraction * (sky_width - 1));
                const uint32_t focal = (uint32_t)dos_round16((int64_t)dos_zoom16(proj[0]) * dos_aspect) * (uint32_t)(w / 2);
                int pitch_sin = (int)llrint((double)Fv[1] * 536870912.0);
                int pitch_cos = (int)llrint((double)Uv[1] * 536870912.0);
                if (v->free_cam) {
                    int64_t rows[3][3];
                    dos_cam_rows(v->look_yaw, v->look_pitch, rows);
                    pitch_sin = (int)rows[2][1];
                    pitch_cos = (int)rows[1][1];
                }
                /* With roll zero, 0x3a0bd finds one horizon row for the whole viewport.
                 * Keep the entire band for the shade and checker phase when it extends off screen. */
                const int64_t delta = pitch_cos > 0 ? (int64_t)(pitch_sin >> 16) * focal / pitch_cos
                                                   : pitch_sin < 0 ? -h : h + bands;
                const int64_t line = (h >> 1) + delta;
                const int horizon = line < -1 ? -1 : line >= h + bands ? h + bands : (int)line;
                U4(r->F.u_hz_c, (float)x0, (float)(y0 + h - 1), (float)horizon, (float)bands);
                r->F.u_hz_band = bands > 0 ? (float)((14 << 16) / bands) : 0.0f;
                r->D.u_horizon = 2;
            }
            r->D.u_horizon |= v->dos_fill_disabled << 2;
            rb_depth_test(0); rb_depth_write(0);
            glr_draw_arrays(r, 42, 6);
            rb_depth_write(1); rb_depth_test(1);
            r->D.u_horizon = 0;
        }
        if (r->env_has[1] && !r->dos) {
            /* rotation-only view so the tent stays centred on the eye */
            look_at(sview, origin, (float[3]){r->center[0] - eye[0], r->center[1] - eye[1], r->center[2] - eye[2]}, ly);
            perspective(sproj, v->vfov, (float)w / (float)(h > 0 ? h : 1), 1.0e5f, v->pvr_planes ? 2.0e9f : 2.0e8f);
            mat_mul(smvp, sproj, v->pvr_planes ? view : sview);
            rb_depth_test(0);
            rb_depth_write(0);
            UV(r->F.u_mvp, smvp, 16);
            UV(r->F.u_view, sview, 16);
            r->F.u_fog_density = 0;
            U4(r->F.u_tifog, 0, 0, 0, 1);
            r->F.u_ambient = 1;
            glr_bind(v->flat_sky && r->sky_flat ? r->sky_flat : r->env_tex[1], (v->mga_mip ? RB_NEAREST : eminf), emagf);   /* Mystique sky: one level */
            if (v->pvr_planes) glr_draw_arrays(r, 24, 6);
            else glr_draw_arrays(r, 0, 30);   /* walls + ceiling */
            U4(r->F.u_tifog, v->ortho_w > 0 ? 0.0f : v->ti_fog[0], v->ti_fog[1], 0, v->ti_fog[2]);
            rb_depth_write(1);
            rb_depth_test(1);
            r->F.u_ambient = v->ambient;
        }
        if (v->pvr_veil && v->fog_density >= 1e-7f && !r->dos) {
            /* SGL puts a white texture on the underside of this plane (0x1005ed90).
             * Its default material reflects half the ambient light. The plane faces away from the sun.
             * PowerVR's four-bit alpha converts 0.4 opacity to seven sixteenths. */
            float vproj[16], vmvp[16];
            perspective(vproj, v->vfov, (float)w / (float)(h > 0 ? h : 1), 100.0f, 2.0e8f);
            mat_mul(vmvp, vproj, view);
            UV(r->F.u_mvp, vmvp, 16);
            UV(r->F.u_view, view, 16);
            r->F.u_fog_density = v->ortho_w > 0 ? 0.0f : fog_k(v->fog_density);
            r->D.u_textured = 0;
            r->D.u_unlit = 1;
            r->D.u_alpha = v->pvr_planes ? 7.0f / 16.0f : 0.4f;
            if (v->pvr_planes) {
                const float shade = v->ambient * 0.5f;
                U4(r->D.u_mono, shade, shade, shade, 1.0f);
            }
            rb_blend(RB_BLEND_ALPHA);
            rb_depth_test(0); rb_depth_write(0);
            glr_draw_arrays(r, 36, 6);
            rb_depth_write(1); rb_depth_test(1);
            rb_blend(RB_BLEND_OFF);
            r->D.u_alpha = 1.0f;
            U4(r->D.u_mono, 0, 0, 0, 0);
            r->D.u_unlit = r->dos;
            r->D.u_textured = 1;
        }
        if (r->dome_n > 0 && !r->dos && v->ortho_w <= 0) {
            /* the Titanium sky dome: around the eye (its x, z; the dome's own height), no depth (the 16-bit engine has no
             * working depth test: its vertices' sz is the view depth in cm (objects, 0x10056753; the ground's / 4,
             * 0x1000180b), far outside D3D's 0..1, under ZFUNC LESSEQUAL (dx5draw 0x10002b95; a billboard's is 1.0,
             * 0x1004f117) - the order is its depth sort's (0x10057723), and the dome is drawn first,
             * 0x100557da, so behind everything), unlit, not fogged,
             * alpha-blended (the textures of type > 0: Render type 8, dx5draw 0x100044ff - SRCALPHA / INVSRCALPHA);
             * the cloud ceiling (slot 0x8c) drifts by the skyAnim offsets (mercsw 0x1000127c), not turned with the
             * heading: the sky is drawn in mode 2 (0x1009e974 = 2 at 0x100327ee), which skips that rotation (0x100012a0) */
            static float *dv;
            static int dcap;
            float dview[16], dproj[16], dmvp[16], *f;
            int k, sl;
            if (dcap < r->dome_n) { free(dv); dcap = r->dome_n; dv = malloc((size_t)dcap * FLOATS_PER_VERTEX * sizeof *dv); }
            if (dv) {
                f = dv;
                for (sl = 0; sl < GLR_SLOTS; sl++)
                    for (k = r->dome_first[sl]; k < r->dome_first[sl] + r->dome_count[sl]; k++) {
                        const float *q = r->dome_v + (size_t)k * 5;
                        float du = sl == 0x8c ? v->ti_scroll[0] : 0, dvv = sl == 0x8c ? v->ti_scroll[1] : 0;
                        f = env_vertex(f, q[0], q[1] - eye[1], q[2], 0, 0, 0, q[3] + du, q[4] + dvv);
                    }
                look_at(dview, origin, (float[3]){r->center[0] - eye[0], r->center[1] - eye[1], r->center[2] - eye[2]}, ly);
                perspective(dproj, v->vfov, (float)w / (float)(h > 0 ? h : 1), 100.0f, 2.0e8f);
                mat_mul(dmvp, dproj, dview);
                glr_bind_stream(glr_stream(dv, (size_t)r->dome_n * FLOATS_PER_VERTEX));
                rb_depth_test(0); rb_depth_write(0);
                rb_blend(RB_BLEND_ALPHA);
                UV(r->F.u_mvp, dmvp, 16);
                UV(r->F.u_view, dview, 16);
                r->F.u_fog_density = 0;
                U4(r->F.u_tifog, 0, 0, 0, 1);
                r->D.u_unlit = 1;
                r->D.u_blend = 1;
                /* the polygons in the record's order (mercsw 0x10055b90 draws an object's polygons in turn, no sorting; the
                 * z-buffer then keeps the dome - 14 km out, drawn after the ground, 6.4 km - behind everything: here
                 * without depth, first) */
                for (k = 0; k < r->dome_np; k++) {
                    if (r->dome_pcount[k] <= 0) continue;
                    rb_texture(0, r->dome_tex[r->dome_pslot[k]]);
                    glr_draw_arrays(r, r->dome_pfirst[k], r->dome_pcount[k]);
                }
                r->D.u_blend = 0;
                r->D.u_unlit = r->dos;
                U4(r->F.u_tifog, v->ti_fog[0], v->ti_fog[1], 0, v->ti_fog[2]);
                rb_blend(RB_BLEND_OFF);
                rb_depth_write(1); rb_depth_test(1);
                glr_bind_stream(env_off);
            }
        }
        if (r->env_has[0] && !r->dos) {
            UV(r->F.u_mvp, mvp, 16);
            UV(r->F.u_view, view, 16);
            r->F.u_fog_density = v->ortho_w > 0 ? 0.0f : fog_k(v->fog_density);
            glr_bind(v->flat_ground && r->ground_flat ? r->ground_flat : r->env_tex[0], eminf, emagf);   /* TERRAIN TEXTURES: objects of type 0x800 only */
            r->D.u_mga_lod = v->mga_mip;
            if (v->ti_light) r->D.u_tilit = 2;   /* Titanium: the ground's one colour (0x1005527e) */
            /* TEXTURES TITANIUM: the ground fill writes no depth, so the terrain drawn after it always covers it. The
             * Titanium terrain tiles have flat polygons lying on y 0 (RED_SCN1's T_ARLL* - the original ones have
             * none), which fought the fill in the depth buffer as the eye moved (GitHub report: flickering ground,
             * Jade Falcon mission 3). The Titanium engine itself has no working depth test (above) and draws in its
             * depth sort's order, the ground before the objects on it */
            if (r->ti_slots) rb_depth_write(0);
            if (!mw2_development_env("MW2_TEST_NO_GROUND")) {
                if (v->ti_fog_vtx && v->ti_fog[0] > 0.5f && v->ortho_w <= 0) {
                    float bands[36 * FLOATS_PER_VERTEX];
                    const int count = rendition_ground(bands, eye, view, proj[14] / (proj[10] - 1.0f), half, gs);
                    if (count > 0) {
                        glr_bind_stream(glr_stream(bands, (size_t)count * FLOATS_PER_VERTEX));
                        U4(r->F.u_tifog, v->ti_fog[0], v->ti_fog[1], 1.0f, v->ti_fog[2]);
                        glr_draw_arrays(r, 0, count);
                    }
                } else glr_draw_arrays(r, 30, 6);
            }
            if (r->ti_slots) rb_depth_write(1);
            r->D.u_tilit = 0;
            r->D.u_mga_lod = 0;
        }
    }
    UV(r->F.u_mvp, mvp, 16);
    UV(r->F.u_view, view, 16);
    UV(r->F.u_light, L, 3);
    U4(r->F.u_tifog, v->ortho_w > 0 ? 0.0f : v->ti_fog[0], v->ti_fog[1],
       v->ti_fog_vtx ? 1.0f : 0.0f, v->ti_fog[2]);
    r->F.u_point = v->point_light;
    r->F.u_ambient = v->ambient;
    if (v->accel_light) {
        r->F.u_ati |= 8;
        r->F.u_point = v->point_light || v->accel_light == 1;
        r->F.u_ambient = v->ambient / 3.0f;
        UV(r->F.u_light, v->accel_lite, 3);
        if (v->point_light) U3(r->F.u_lpos, v->light_pos[0], v->light_pos[1], -v->light_pos[2]);
        else UV(r->F.u_lpos, v->accel_lite, 3);
    }
    /* The damage-color target view approximates SGL's glowing materials with its own lit tints. */
    if (v->pvr_planes && !(v->solo && v->mono[3] > 1.5f)) r->F.u_ati |= 16;
    r->F.u_fog_density = v->ortho_w > 0 ? 0.0f : fog_k(v->fog_density);
    UV(r->F.u_fog_color, v->fog_color, 3);
    r->F.u_far = v->ortho_w > 0 ? 0.0f : v->far_cull;   /* the world and actor layers carry their spheres */
    U2(r->F.u_vp, (float)w, (float)h);                     /* the billboards' screen squares */
    U2(r->F.u_vpo, (float)x0, (float)y0);                  /* (and the DOS Gouraud fill's polygon) */
    /* Hardware interpolation uses the projection's near plane. */
    r->F.u_dos_near = r->dos_gouraud == GLR_DOS_GOURAUD_INTERPOLATED ? 0 : dos_near;
    r->F.u_pfade = r->dos ? 0.0f : r->pfade;
    r->F.u_notex = (v->notex_actors ? 1 : 0) | (v->notex_world ? 2 : 0);
    if (r->pfade > 0 && !r->dos) rb_texture(2, r->ptab_tex);
    r->D.u_unlit = 0;
    r->D.u_dos_depth_mode = -1;
    size_t dos_outline_offset = 0;
    int dos_outline_vertices = 0, dos_priority_outlines = 0;
    int sky_depth_mode = -1;
    dos_wire_frame wire;
    int exact_wire = 0;
    if (r->dos) {   /* the DOS edition's shading: the LUMA / palette table on unit 1 */
        rb_texture(1, r->dos_tex);
        r->F.u_dos = v->wire ? 0 : 1;
#if !defined(MW2_RB_GL12)
        /* Above the original resolutions, Native uses hardware coverage and
         * palette interpolation for the cockpit and clipped scene polygons. */
        if (r->F.u_dos && (r->dos_gouraud == GLR_DOS_GOURAUD_INTERPOLATED ||
                           (r->dos_gouraud == GLR_DOS_GOURAUD_NATIVE && (w > 1024 || h > 768))))
            r->F.u_dos = 2;
#endif
        /* an explosion takes the light (0x51060: moved to the blast, the ambient 10 lower) */
        if (v->point_light) UV(r->F.u_dos_lpos, v->light_pos, 3);   /* (already in GL coordinates, as u_lpos) */
        else U3(r->F.u_dos_lpos, v->dos_lpos[0], v->dos_lpos[1], -v->dos_lpos[2]);
        r->F.u_dos_amb = v->point_light ? v->dos_amb - 10.0f : v->dos_amb;
        r->F.u_dos_fogdist = v->dos_fogdist;
        r->F.u_dos_dir = v->point_light ? 0 : v->dos_dir;
        r->F.u_dos_smooth = v->dos_sky_smooth;   /* the port's dos_shading=smooth */
        {   /* the projection's integers (MW2.EXE 0x3ef30): zoom 16.16 (from the x focal; clamped 0x8000..0x100000) x the
             * half width, normalised to a 16-bit mantissa (top bit 15) and a shift (top bit - 13). The vertical scale
             * also applies the pixel aspect, 0xffff in SVGA and 0xd555 in the 320 x 200 VGA mode. */
            uint32_t hw = (uint32_t)w >> 1, zoom = dos_zoom16(proj[0]);
            int sh2[2], k3, c3;
            int64_t R[3][3];
            if (hw < 1) hw = 1;
            if (v->free_cam) dos_cam_rows(v->look_yaw, v->look_pitch, R);
            else for (c3 = 0; c3 < 3; c3++) {   /* (other cameras: the view's rows, game coordinates) */
                R[0][c3] = (int64_t)llrint((c3 == 2 ? -view[8] : view[c3 * 4]) * 536870912.0);
                R[1][c3] = (int64_t)llrint((c3 == 2 ? -view[9] : view[c3 * 4 + 1]) * 536870912.0);
                R[2][c3] = (int64_t)llrint((c3 == 2 ? view[10] : -view[c3 * 4 + 2]) * 536870912.0);
            }
            int64_t camera[3][3];
            memcpy(camera, R, sizeof camera);
            dos_scale_rows(R, zoom, hw, dos_aspect, sh2);
            U3(r->F.u_dos_eye, eye[0], eye[1], eye[2]);
            U3(r->F.u_dos_rx, (float)((double)R[0][0] / 134217728.0), (float)((double)R[0][1] / 134217728.0), (float)((double)R[0][2] / 134217728.0));
            U3(r->F.u_dos_ry, (float)((double)R[1][0] / 134217728.0), (float)((double)R[1][1] / 134217728.0), (float)((double)R[1][2] / 134217728.0));
            U3(r->F.u_dos_rz, (float)((double)R[2][0] / 134217728.0), (float)((double)R[2][1] / 134217728.0), (float)((double)R[2][2] / 134217728.0));
            U2(r->F.u_dos_ps, sh2[0], sh2[1]);
            r->F.u_dos_tex_scale = (uint32_t)((uint64_t)zoom * hw);
            U2(r->F.u_dos_depth, -proj[10], 4.0f * proj[14]);
            int cockpit_depth_mode = 0;
            const int original_inset = dos_original_resolution(v->dos_screen_width, (int)r->F.u_fbh);
            const int native_view = dos_original_resolution(w, h) || original_inset;
            if (v->wire && !v->solo && v->ortho_w <= 0.0f && native_view &&
                r->F.u_dos_near > 0 && r->layer[GLR_WORLD].dos_face_count &&
                dos_wire_begin(r, &wire, w, h)) {
                cockpit_depth_mode = r->dos_last_depth_mode;
                exact_wire = dos_sky_depths(r, eye, R, w, h, sh2, cockpit_depth_mode, &wire) &&
                             dos_draw_depths(r, eye, R, w, h, sh2, camera, zoom, dos_aspect,
                                             &dos_outline_offset, &dos_outline_vertices, &cockpit_depth_mode, &wire);
                if (exact_wire && primary) r->dos_last_depth_mode = cockpit_depth_mode;
            } else if (!v->solo && v->ortho_w <= 0.0f && r->F.u_dos == 1 && r->F.u_dos_near > 0 &&
                       !r->F.u_dos_smooth && native_view) {
                /* Sky is drawn before the main pass and keeps the previous mode. */
                sky_depth_mode = cockpit_depth_mode = r->dos_last_depth_mode;
                dos_sky_depths(r, eye, R, w, h, sh2, sky_depth_mode, NULL);
                dos_priority_outlines = dos_draw_depths(r, eye, (const int64_t (*)[3])R, w, h, sh2,
                    (const int64_t (*)[3])camera, zoom, dos_aspect, &dos_outline_offset, &dos_outline_vertices,
                    &cockpit_depth_mode, NULL);
                if (primary) r->dos_last_depth_mode = cockpit_depth_mode;
            }
            if (primary) {   /* the HUD's markers use the main camera, even after an inset draws */
                memcpy(r->dos_R, R, sizeof r->dos_R);
                r->dos_sh[0] = sh2[0]; r->dos_sh[1] = sh2[1]; r->dos_vw = w; r->dos_vh = h; r->dos_ok = 1;
                r->dos_zhw = r->F.u_dos_tex_scale;
                memcpy(r->dos_eye, eye, sizeof r->dos_eye);
            }
            if (r->pit_n > 0) {   /* the cockpit set's draw order */
                int rk[GLR_PIT_MAX];
                dos_pit_ranks(r, R, eye, w, h, sh2, cockpit_depth_mode, rk, exact_wire ? &wire : NULL);
                for (k3 = 0; !exact_wire && k3 < r->pit_n; k3++) {
                    r->F.u_pit_rank4[k3 >> 2][k3 & 3] = rk[k3];
                    if (r->F.u_dos != 0 && rk[k3] >= 0) {
                        const float *corner = r->pit_v[k3][0];
                        const float position[3] = {corner[0], corner[1], -corner[2]};
                        r->F.u_pit_light4[k3 >> 2][k3 & 3] = dos_polygon_light(position, r->pit_normal[k3],
                                                                            r->F.u_dos_lpos, r->F.u_dos_dir);
                    }
                }
            }
        }
        r->F.u_fog_density = 0;
    }
    if (exact_wire) {
        dos_wire_present(r, &wire);
        return;
    }
    r->D.u_tilit = v->ti_light && !r->dos ? 1 : 0;   /* Titanium: the objects' lights (0x1002ecaa) */
    if (v->tex_cache && !r->dos && !r->ti_slots && v->ortho_w <= 0) tex_cache_decide(r, v, view, mvp, eye);
    int ablend = v->alpha_blend && !r->dos && !r->ti_slots && !v->wire, adefer[GLR_LAYERS];
    for (int li = 0; li < GLR_LAYERS; li++) adefer[li] = ablend && alpha_deferred(&r->layer[li]);

    static const int layer_order[] = {GLR_SKY, GLR_TERRAIN, GLR_WORLD, GLR_ACTORS};
    const float scene_far = r->F.u_far;
    for (int layer_index = 0; layer_index < GLR_LAYERS; layer_index++) {
    const int li = layer_order[layer_index];
    const glr_layer *L = &r->layer[li];
    if (v->solo && li != GLR_ACTORS) continue;
    if (li == GLR_TERRAIN && dos_outline_vertices) {
        static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const int mode = r->F.u_dos;
        r->F.u_dos = 0;
        UV(r->F.u_mvp, identity, 16);
        glr_bind_stream(dos_outline_offset);
        rb_depth_write(0);
        rb_depth_test(0);
        r->D.u_unlit = 1;
        r->D.u_textured = 0;
        glr_draw_arrays(r, 0, dos_outline_vertices);
        rb_depth_test(1);
        rb_depth_write(1);
        r->D.u_unlit = 0;
        UV(r->F.u_mvp, mvp, 16);
        r->F.u_dos = mode;
    }
    /* The shield may be in the actor layer for its colour animation.
     * Composite it against terrain depth before drawing structures and actors. */
    if (li == GLR_WORLD && !v->wire) {
        for (int shield_li = GLR_WORLD; shield_li <= GLR_ACTORS; shield_li++) {
            const glr_layer *layer = &r->layer[shield_li];
            if (!layer->batch_count[GLR_SHIELD]) continue;
            glr_bind_layer(r, shield_li);
            r->D.u_textured = 0;
            r->D.u_unlit = 1;
            rb_depth_write(0);
            glr_draw_arrays(r, layer->batch_first[GLR_SHIELD], layer->batch_count[GLR_SHIELD]);
            rb_depth_write(1);
            r->D.u_unlit = 0;
        }
    }

    if (L->vertex_count == 0) continue;
    /* DOS 0x105ad suspends the far limit for the detached sky tree. */
    if (li == GLR_SKY) {
        r->F.u_far = 0.0f;
        r->D.u_dos_depth_mode = sky_depth_mode;
    }
    if (r->ti_slots && !r->dos) ti_colours(r, li, v, view, eye);   /* the Titanium per-vertex colours */
    {   static const float off0[4] = {0, 0, 0, 0}; UV(r->D.u_mono, li == 1 ? v->mono : off0, 4); }
    if (v->wire) glr_wire_colour(r, li == GLR_ACTORS);
    else U4(r->D.u_wire, 0, 0, 0, 0);
    glr_bind_layer(r, li);
    for (s = 0; s <= GLR_SLOTS; s++) {
        if (L->batch_count[s] <= 0) continue;
        if (s < GLR_SLOTS) {
            glr_bind(r->tex[s], minf, magf);
            U2(r->D.u_texsize, (float)r->tex_w[s], (float)r->tex_h[s]);
            r->D.u_textured = 1;   /* Combat Variables textures: per object class (u_notex) */
        } else {
            r->D.u_textured = 0;
        }
        {   /* 3Dfx / S3 (texture.alt): the polygons without the alpha flag in tex[] (ARGB1555), the alpha-flag ones (acount,
             * last) in tex_a (ARGB4444) - or, with the texture cache (tex_cache_decide), both in the reading the cache holds
             * (a 3Dfx alpha polygon on a mw2.mip texture: ARGB4444) */
            const texture *T = s < GLR_SLOTS ? r->tex_src[s] : NULL;
            const int dec = T && T->alt && v->tex_cache && !r->ti_slots ? T->upfmt : 0;
            const int na = s < GLR_SLOTS ? L->batch_count[s] - L->batch_acount[s] : L->batch_count[s];
            const int use_a0 = dec == 2, use_a1 = s < GLR_SLOTS && L->batch_acount[s] > 0 && (dec != 1 || tex_mip(v, T));
            if ((use_a0 || use_a1) && !(r->has_a[s] && r->tex_asrc[s] == T)) upload_alpha_reading(r, s, T);
            if (s < GLR_SLOTS && (use_a0 || (use_a1 && r->has_a[s]) || dec || (ablend && L->batch_acount[s] > 0))) {
                if (na > 0) {
                    if (use_a0 && r->has_a[s]) {
                        glr_bind(r->tex_a[s], minf, magf);
                    }
                    glr_draw_arrays(r, L->batch_first[s], na);
                }
                /* S3: an alpha-flag polygon on an ARGB1555 surface blends by the texel's bit 15 (0x100107a0: alpha state
                 * 0x13 = 0x80000 by the polygon's flag, not the surface's format - the texture's alpha, INFERRED from the
                 * ViRGE command bits) - none set: nothing drawn (otherwise drawn whole, the bit not modelled). 3Dfx: drawn
                 * whole, 90 % opaque (0x10067240: guAlphaSource(1), vertex alpha 230.4; glr_view.alpha_blend - drawn after
                 * everything else, alpha_pass, or here blended when the layer's fp list lacks some) */
                if (L->batch_acount[s] > 0 && ablend && !adefer[li]) {
                    const int mode = alpha_bind(r, v, s, minf, magf);
                    rb_blend(RB_BLEND_ALPHA); rb_depth_write(0);
                    r->D.u_blend = mode; r->D.u_alpha = mode == 3 ? 230.4f / 255.0f : 1.0f;
                    glr_draw_arrays(r, L->batch_first[s] + na, L->batch_acount[s]);
                    rb_blend(RB_BLEND_OFF); rb_depth_write(1); r->D.u_blend = 0; r->D.u_alpha = 1.0f;
                } else if (L->batch_acount[s] > 0 && !ablend && !(v->tex_cache == 2 && dec == 1 && T->a1555 == 0)) {
                    glr_bind(use_a1 && r->has_a[s] ? r->tex_a[s] : r->tex[s], minf, magf);
                    glr_draw_arrays(r, L->batch_first[s] + na, L->batch_acount[s]);
                }
            } else glr_draw_arrays(r, L->batch_first[s], L->batch_count[s]);
        }
    }
    if (L->window_count && r->F.u_dos && !L->dos_depth_bound) {
        /* Native depth can lose the clearance between the lower glass and
         * the wall. Apply a depth-only offset when DOS ranks are unavailable. */
        r->D.u_textured = 0;
        rb_depth_bias(1, 0.0f, -64.0f);
        for (int k = 0; k < L->window_count; k++)
            glr_draw_arrays(r, L->windows[k].first, L->windows[k].count);
        rb_depth_bias(0, 0.0f, 0.0f);
    }
    for (s = 0; s < GLR_SLOTS; s++) {   /* the Titanium models' textures */
        if (L->batch_count[GLR_TI + s] <= 0) continue;
        glr_bind(r->tex[2 * GLR_SLOTS + s], minf, magf);
        U2(r->D.u_texsize, (float)r->tex_w[2 * GLR_SLOTS + s], (float)r->tex_h[2 * GLR_SLOTS + s]);
        r->D.u_textured = 1;   /* per object class (u_notex, v_texsel = -class): mercsw keeps the bitmap of an
                                          * object whose type is not in the switch mask (0x1001b4fc) */
        glr_draw_arrays(r, L->batch_first[GLR_TI + s], L->batch_count[GLR_TI + s]);
    }
    for (s = 0; s < GLR_SLOTS; s++) {   /* bank-0 billboards (colour type 3: scrub rocks, cacti), alpha-blended: the 3Dfx
                                         * engine draws them with flag 2 - SRC_ALPHA / ONE_MINUS_SRC_ALPHA, alpha test
                                         * ALWAYS, depth writes left on (0x10067240 with DAT_10265714 = 1); the ARGB1555
                                         * archives' one-bit alpha gives the same picture as a key */
        int blend = !v->wire;
        if (L->batch_count[GLR_B0 + s] <= 0) continue;
        glr_bind(r->tex[GLR_SLOTS + s], minf, magf);
        U2(r->D.u_texsize, (float)r->tex_w[GLR_SLOTS + s], (float)r->tex_h[GLR_SLOTS + s]);
        r->D.u_textured = 1;
        /* (glr_view.alpha_blend: their ARGB4444 cache entry - flag 2 at the miss, 0x10066e70 +0x434 - blends by the
         * texel's alpha squared; the 3Dfx billboards' 4-bit alpha has every level, soft edges) */
        if (blend) { rb_blend(RB_BLEND_ALPHA); r->D.u_blend = ablend ? 2 : 1; }
        glr_draw_arrays(r, L->batch_first[GLR_B0 + s], L->batch_count[GLR_B0 + s]);
        if (blend) { rb_blend(RB_BLEND_OFF); r->D.u_blend = 0; }
    }
    for (s = 0; s < GLR_SLOTS; s++) {   /* Titanium billboards (0x1004ef4c): the bitmap x the vertex colour 0xc8 (200 / 255),
                                         * Render type 8 (alpha-blended) for a texture of type > 0, else type 2 (0x1000131e);
                                         * the vertices' diffuse alpha 0x80 (0x1004f364) is not used: dx5draw never sets
                                         * TEXTUREMAPBLEND (states set: 2-9, 0x11-0x14, 0x16, 0x17, 0x1a-0x1d, 0x22, 0x29;
                                         * 0x10002b60, 0x100034xx-0x1000373b), so D3D's default MODULATE takes the alpha
                                         * from a texture that has one (the type > 0 ARGB4444) and the type 2 draw does
                                         * not blend */
        const texture *bt = r->ti_bank0 ? r->ti_bank0[s] : NULL;
        int blend = bt && bt->type > 0 && !v->wire;
        if (L->batch_count[GLR_TB + s] <= 0) continue;
        glr_bind(r->tex[3 * GLR_SLOTS + s], minf, magf);
        U2(r->D.u_texsize, (float)r->tex_w[3 * GLR_SLOTS + s], (float)r->tex_h[3 * GLR_SLOTS + s]);
        r->D.u_textured = !(li == GLR_ACTORS ? v->notex_actors : v->notex_world);
        U3(r->D.u_tint, 200.0f / 255.0f, 200.0f / 255.0f, 200.0f / 255.0f);
        if (blend) { rb_blend(RB_BLEND_ALPHA); rb_depth_write(0); r->D.u_blend = 1; }
        glr_draw_arrays(r, L->batch_first[GLR_TB + s], L->batch_count[GLR_TB + s]);
        if (blend) { rb_blend(RB_BLEND_OFF); rb_depth_write(1); r->D.u_blend = 0; }
        if (r->tint_on && !r->dos) UV(r->D.u_tint, r->tint, 3); else U3(r->D.u_tint, 1, 1, 1);
    }
    if (L->batch_count[GLR_SLOTS + 2] > 0) {   /* unlit plain colours (type 0: the laser bolts) */
        r->D.u_textured = 0;
        r->D.u_unlit = 1;
        glr_draw_arrays(r, L->batch_first[GLR_SLOTS + 2], L->batch_count[GLR_SLOTS + 2]);
        r->D.u_unlit = 0;
    }
    if (L->batch_count[GLR_SLOTS + 1] > 0 && !v->wire) {   /* shadows: the ground darkened, not painted over (3D editions'
                                                         * flat shadow pieces - the dropship's, the buildings') */
        rb_blend(RB_BLEND_ALPHA);
        rb_depth_write(0);
        rb_depth_bias(1, -1.0f, -4.0f);
        r->D.u_shadow = 1;
        glr_draw_arrays(r, L->batch_first[GLR_SLOTS + 1], L->batch_count[GLR_SLOTS + 1]);
        r->D.u_shadow = 0;
        rb_depth_bias(0, 0, 0);
        rb_depth_write(1);
        rb_blend(RB_BLEND_OFF);
    }
    /* DOS composites the detached sky tree behind the entire scene. */
    if (li == GLR_SKY) {
        rb_clear((const float[4]){0}, 0, 1);
        r->F.u_far = scene_far;
        r->D.u_dos_depth_mode = -1;
    }
    }
    if (ablend) alpha_pass(r, v, view, eye, adefer, minf, magf);
    r->F.u_dos = 0;
    { static const float off0[4] = {0, 0, 0, 0}; UV(r->D.u_mono, off0, 4); }
    r->D.u_tilit = 0;
    if (r->par_n > 0 && !v->solo && !v->wire && v->ortho_w <= 0) {
        /* the Titanium particles: each a square in clip space from its projected point, size_px x (height / 480) pixels
         * right and down (0x1004da51..0x1004db20), in runs of one texture */
        static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        static float *pb;
        static int pcap;
        float *f;
        int k, first = 0, nv = 0;
        if (pcap < r->par_n) { free(pb); pcap = r->par_n; pb = malloc((size_t)pcap * 6 * FLOATS_PER_VERTEX * sizeof *pb); }
        if (pb) {
            f = pb;
            for (k = 0; k < r->par_n; k++) {
                const glr_particle *pp = &r->par[k];
                float x = pp->pos[0], y = pp->pos[1], z = -pp->pos[2], cx, cy, cz, cw, sx, sy;
                cx = mvp[0] * x + mvp[4] * y + mvp[8] * z + mvp[12];
                cy = mvp[1] * x + mvp[5] * y + mvp[9] * z + mvp[13];
                cz = mvp[2] * x + mvp[6] * y + mvp[10] * z + mvp[14];
                cw = mvp[3] * x + mvp[7] * y + mvp[11] * z + mvp[15];
                if (cw <= 1.0f) { pb[k * 6 * FLOATS_PER_VERTEX] = 1e9f; f += 6 * FLOATS_PER_VERTEX; continue; }   /* (behind: skipped below) */
                cx /= cw; cy /= cw; cz /= cw;
                sx = 2.0f * pp->size_px * ((float)h / 480.0f) / (float)(w > 0 ? w : 1);
                sy = 2.0f * pp->size_px * ((float)h / 480.0f) / (float)(h > 0 ? h : 1);
                f = env_vertex(f, cx, cy, cz, 0, 0, 0, 0, 0);
                f = env_vertex(f, cx + sx, cy, cz, 0, 0, 0, 1, 0);
                f = env_vertex(f, cx + sx, cy - sy, cz, 0, 0, 0, 1, 1);
                f = env_vertex(f, cx, cy, cz, 0, 0, 0, 0, 0);
                f = env_vertex(f, cx + sx, cy - sy, cz, 0, 0, 0, 1, 1);
                f = env_vertex(f, cx, cy - sy, cz, 0, 0, 0, 0, 1);
            }
            nv = (int)((f - pb) / FLOATS_PER_VERTEX);
            glr_bind_stream(glr_stream(pb, (size_t)nv * FLOATS_PER_VERTEX));
            UV(r->F.u_mvp, ident, 16);
            UV(r->F.u_view, ident, 16);
            r->F.u_far = 0;
            r->F.u_fog_density = 0;
            U4(r->F.u_tifog, 0, 0, 0, 1);
            r->D.u_unlit = 1;
            r->D.u_textured = 1;
            r->D.u_blend = 1;
            r->D.u_alpha = r->par_alpha;
            U2(r->D.u_texsize, 1, 1);
            rb_blend(RB_BLEND_ALPHA);
            rb_depth_write(0);
            for (k = 0; k <= r->par_n; k++) {   /* runs of one texture */
                if (k < r->par_n && k > first && r->par[k].tex == r->par[first].tex) continue;
                if (k > first) {
                    int q;
                    glr_bind(sprite_texture(r, r->par[first].tex), minf, magf);
                    for (q = first; q < k; q++)
                        if (pb[q * 6 * FLOATS_PER_VERTEX] < 1e8f) glr_draw_arrays(r, q * 6, 6);
                }
                first = k;
            }
            rb_depth_write(1); rb_blend(RB_BLEND_OFF);
            r->D.u_blend = 0;
            r->D.u_alpha = 1.0f;
            r->D.u_unlit = 0;
            UV(r->F.u_mvp, mvp, 16);
            UV(r->F.u_view, view, 16);
            r->F.u_fog_density = v->ortho_w > 0 ? 0.0f : fog_k(v->fog_density);
            /* Rendition uses vertex fog for the ground, scenery and effects. */
            U4(r->F.u_tifog, v->ortho_w > 0 ? 0.0f : v->ti_fog[0], v->ti_fog[1], v->ti_fog_vtx ? 1.0f : 0.0f, v->ti_fog[2]);
            r->F.u_far = v->ortho_w > 0 ? 0.0f : v->far_cull;
        }
    }
    int outline_count = 0;
    for (int li = 0; li < GLR_LAYERS; li++) outline_count += r->kl_n[li];
    if (outline_count > 0 && !v->solo) {
        /* the colour kind 2 outlines (r->kl): each edge a ribbon facing the camera, about 1 px wide at its depth, unlit
         * in its palette colour, depth-tested with the scene */
        static float *lb;
        static size_t lcap;
        const float th2 = 2.0f * tanf(v->vfov * 0.5f * 3.14159265f / 180.0f) / (float)(h > 0 ? h : 1);
        size_t need = (size_t)outline_count * 6 * FLOATS_PER_VERTEX, nv = 0;
        int li2, e;
        if (need > lcap) { float *g = realloc(lb, need * sizeof *g); if (g) { lb = g; lcap = need; } }
        if (lb && need <= lcap) {
            float *f = lb;
            for (li2 = 0; li2 < GLR_LAYERS; li2++)
                for (e = 0; e < r->kl_n[li2]; e++) {
                    const float *d = r->kl[li2] + (size_t)e * KL_F;
                    float A[3] = {d[0], d[1], -d[2]}, B[3] = {d[3], d[4], -d[5]}, dir[3], c[3], sd[3], sl, ha, hb, da, db;
                    int c3;
                    if ((v->wire && !d[13]) || (dos_priority_outlines && d[15])) continue;
                    if (v->far_cull > 0 && d[12] > 0) {
                        /* the part's view-distance cull as the batches' (the DOS 0x3f500: wholly beyond the planet's VIEW far,
                         * not drawn) - the outlines had been drawn at any distance: Sable Flame's dome showed from 1.3 km
                         * where DOS brings it in at 900 m - 1 km (user report, 1.1.37) */
                        const float sx = d[9] - eye[0], sy = d[10] - eye[1], sz = d[11] - eye[2], fr = v->far_cull + d[12];
                        if (sx * sx + sy * sy + sz * sz > fr * fr) continue;
                    }
                    for (c3 = 0; c3 < 3; c3++) { dir[c3] = B[c3] - A[c3]; c[c3] = eye[c3] - (A[c3] + B[c3]) * 0.5f; }
                    sd[0] = dir[1] * c[2] - dir[2] * c[1]; sd[1] = dir[2] * c[0] - dir[0] * c[2]; sd[2] = dir[0] * c[1] - dir[1] * c[0];
                    sl = sqrtf(sd[0] * sd[0] + sd[1] * sd[1] + sd[2] * sd[2]);
                    if (sl < 1e-6f) continue;
                    da = sqrtf((A[0] - eye[0]) * (A[0] - eye[0]) + (A[1] - eye[1]) * (A[1] - eye[1]) + (A[2] - eye[2]) * (A[2] - eye[2]));
                    db = sqrtf((B[0] - eye[0]) * (B[0] - eye[0]) + (B[1] - eye[1]) * (B[1] - eye[1]) + (B[2] - eye[2]) * (B[2] - eye[2]));
                    ha = 0.6f * da * th2 / sl; hb = 0.6f * db * th2 / sl;
                    {
                        const float q[4][3] = {{A[0] - sd[0] * ha, A[1] - sd[1] * ha, A[2] - sd[2] * ha}, {A[0] + sd[0] * ha, A[1] + sd[1] * ha, A[2] + sd[2] * ha},
                                               {B[0] + sd[0] * hb, B[1] + sd[1] * hb, B[2] + sd[2] * hb}, {B[0] - sd[0] * hb, B[1] - sd[1] * hb, B[2] - sd[2] * hb}};
                        static const int QK[6] = {0, 1, 2, 0, 2, 3};
                        float colour[3];
                        if (r->dos) {
                            const uint8_t *rgb = r->dos_img[16][v->wire ? 8 : (int)d[14]];
                            for (int c = 0; c < 3; c++) colour[c] = (float)rgb[c] / 255.0f;
                        } else if (v->wire) {
                            colour[0] = 60.0f / 255.0f;
                            colour[1] = colour[2] = 0.0f;
                        } else {
                            memcpy(colour, d + 6, sizeof colour);
                        }
                        for (int j = 0; j < 6; j++) {
                            f = env_vertex(f, q[QK[j]][0], q[QK[j]][1], q[QK[j]][2], 0, 1, 0, 0, 0);
                            memcpy(f - 5, colour, sizeof colour);
                        }
                        nv += 6;
                    }
                }
            if (nv) {
                glr_bind_stream(glr_stream(lb, nv * FLOATS_PER_VERTEX));
                if (v->wire) U4(r->D.u_wire, 0, 0, 0, 0);
                r->D.u_unlit = 1;
                r->D.u_textured = 0;
                glr_draw_arrays(r, 0, (int)nv);
                r->D.u_unlit = 0;
            }
        }
    }
    if (r->spr_n > 0 && !v->solo) {   /* weapon effects: camera-facing cards, unlit, alpha-tested, fogged */
        static float buf[GLR_MAX_SPRITES * 6 * FLOATS_PER_VERTEX];
        static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const int dos_points = dos_original_raster && !v->wire && v->ortho_w <= 0;
        unsigned char visible[GLR_MAX_SPRITES];
        float right[3] = {view[0], view[4], view[8]}, up[3] = {view[1], view[5], view[9]};
        float *f = buf;
        int k;
        for (k = 0; k < r->spr_n; k++) {
            const glr_sprite *sp = &r->spr[k];
            float c[3] = {sp->pos[0], sp->pos[1], -sp->pos[2]}, q[4][3];
            float tw = sp->tex ? (float)sp->tex->w : 1.0f, th = sp->tex ? (float)sp->tex->h : 1.0f;
            int j;
            visible[k] = 1;
            if (!sp->tex && !v->wire) {
                visible[k] = 0;
                memset(f, 0, 6 * FLOATS_PER_VERTEX * sizeof *f);
                f += 6 * FLOATS_PER_VERTEX;
                continue;
            }
            if (dos_points && sp->dos_point) {
                int x, y, depth;
                const int projected = glr_dos_project(r, c, &x, &y, &depth);
                if (projected < 0 || depth < r->F.u_dos_near || depth <= 0 ||
                    x < 0 || x >= w || y < -1 || y >= h - 1) {
                    visible[k] = 0;
                    memset(f, 0, 6 * FLOATS_PER_VERTEX * sizeof *f);
                    f += 6 * FLOATS_PER_VERTEX;
                    continue;
                }
                /* 0x3cd23 writes one pixel at the projected vertex. The HUD's
                 * projection is one row above the geometry's (0x3dfb7). */
                const float z = -proj[10] + proj[14] / ((float)depth * 0.25f);
                const float left = 2.0f * (float)x / (float)w - 1.0f, dx = 2.0f / (float)w;
                const float top = 1.0f - 2.0f * (float)(y + 1) / (float)h, dy = 2.0f / (float)h;
                static const int corner[6][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 1}, {1, 0}, {0, 0}};
                for (j = 0; j < 6; j++)
                    f = env_vertex(f, left + corner[j][0] * dx, top - corner[j][1] * dy, z, 0, 0, 0, 0, 0);
                continue;
            }
            if (v->wire) {   /* image enhancement: the card's outline in its type's colour, its inside black (hidden lines) */
                int wc = sp->wire_code ? sp->wire_code : 4;
                if (sp->quad) {   /* the card's own quad */
                    static const int QK[6] = {0, 1, 2, 0, 2, 3}, CORNER[6] = {0, 1, 2, 0, 1, 2}, MASK[6] = {5, 5, 5, 3, 3, 3};
                    for (j = 0; j < 6; j++) {
                        f = env_vertex(f, sp->qv[QK[j]][0], sp->qv[QK[j]][1], -sp->qv[QK[j]][2], 0, 0, 0, 0, 0);
                        f[-1] = (float)(CORNER[j] + 3 * MASK[j] + 32 * wc);
                    }
                    continue;
                }
                if (sp->has_tri) {
                    for (j = 0; j < 6; j++) {
                        const float *t = sp->tri[j < 3 ? j : 2];
                        f = env_vertex(f, t[0], t[1], -t[2], 0, 0, 0, 0, 0);
                        f[-1] = (float)((j < 3 ? j : 2) + 3 * 7 + 32 * wc);
                    }
                    continue;
                }
                for (j = 0; j < 3; j++) {   /* the rectangle (a billboard's: about its foot-top edge) */
                    float cx = sp->bb ? 0.5f * (sp->pos[j] + sp->top[j]) * (j == 2 ? -1.0f : 1.0f) : c[j];
                    float hh = sp->bb ? 0.5f * sqrtf((sp->top[0] - sp->pos[0]) * (sp->top[0] - sp->pos[0]) + (sp->top[1] - sp->pos[1]) * (sp->top[1] - sp->pos[1]) + (sp->top[2] - sp->pos[2]) * (sp->top[2] - sp->pos[2])) : 0;
                    float hw = sp->bb ? hh : sp->half_w, hv = sp->bb ? hh : sp->half_h;
                    q[0][j] = cx - right[j] * hw - up[j] * hv;
                    q[1][j] = cx + right[j] * hw - up[j] * hv;
                    q[2][j] = cx + right[j] * hw + up[j] * hv;
                    q[3][j] = cx - right[j] * hw + up[j] * hv;
                }
                {
                    static const int QK[6] = {0, 1, 2, 0, 2, 3}, CORNER[6] = {0, 1, 2, 0, 1, 2}, MASK[6] = {5, 5, 5, 3, 3, 3};
                    for (j = 0; j < 6; j++) {
                        f = env_vertex(f, q[QK[j]][0], q[QK[j]][1], q[QK[j]][2], 0, 0, 0, 0, 0);
                        f[-1] = (float)(CORNER[j] + 3 * MASK[j] + 32 * wc);
                    }
                }
                continue;
            }
            for (j = 0; j < 3; j++) {
                q[0][j] = c[j] - right[j] * sp->half_w - up[j] * sp->half_h;
                q[1][j] = c[j] + right[j] * sp->half_w - up[j] * sp->half_h;
                q[2][j] = c[j] + right[j] * sp->half_w + up[j] * sp->half_h;
                q[3][j] = c[j] - right[j] * sp->half_w + up[j] * sp->half_h;
            }
            if (sp->quad) {   /* a card in its own orientation (0x1002c880): two triangles of its corners */
                static const int QK[6] = {0, 1, 2, 0, 2, 3};
                for (j = 0; j < 6; j++) {
                    const int qk = QK[j];
                    f = env_vertex(f, sp->qv[qk][0], sp->qv[qk][1], -sp->qv[qk][2], 0, 0, 0, sp->quv[qk][0] * tw, sp->quv[qk][1] * th);
                }
                continue;
            }
            if (sp->bb) {   /* the engine billboard (the vertex shader's edge code 1024): foot, top, corner */
                static const int BBK[6] = {0, 1, 2, 0, 2, 3}, CORNER[6] = {0, 1, 2, 0, 1, 2}, MASK[6] = {5, 5, 5, 3, 3, 3};
                for (j = 0; j < 6; j++) {
                    int kc = BBK[j];
                    f = env_vertex(f, sp->pos[0], sp->pos[1], -sp->pos[2], sp->top[0], sp->top[1], -sp->top[2],
                                   (kc == 1 || kc == 2) ? tw : 0.0f, kc >= 2 ? th : 0.0f);
                    if (sp->ti) { f[-7] = kc >= 2 ? tw : 0.0f; f[-6] = (kc == 1 || kc == 2) ? th : 0.0f; }   /* Titanium 0x1009dfe0: (0,0) (0,1) (1,1) (1,0) */
                    f[-2] = (float)(kc + (sp->ti ? 4 : 0));   /* (+ 4: the Titanium corners, VS) */
                    f[-1] = (float)(1024 + CORNER[j] + 3 * MASK[j]);
                }
                continue;
            }
            f = env_vertex(f, q[0][0], q[0][1], q[0][2], 0, 0, 0, 0, th);
            f = env_vertex(f, q[1][0], q[1][1], q[1][2], 0, 0, 0, tw, th);
            f = env_vertex(f, q[2][0], q[2][1], q[2][2], 0, 0, 0, tw, 0);
            f = env_vertex(f, q[0][0], q[0][1], q[0][2], 0, 0, 0, 0, th);
            f = env_vertex(f, q[2][0], q[2][1], q[2][2], 0, 0, 0, tw, 0);
            f = env_vertex(f, q[3][0], q[3][1], q[3][2], 0, 0, 0, 0, 0);
        }
        glr_bind_stream(glr_stream(buf, (size_t)(f - buf)));
        r->D.u_unlit = 1;
        r->D.u_textured = 1;
        if (v->wire) glr_wire_colour(r, 0);
        if (v->fx_blend) {   /* Titanium: Render type 8, SRCALPHA / INVSRCALPHA (dx5draw 0x100044ff, 0x100035ab) */
            r->D.u_blend = 1;
            rb_blend(RB_BLEND_ALPHA);
            rb_depth_write(0);
        }
        float effect_tint[3];
        UV(effect_tint, r->D.u_tint, 3);
        for (k = 0; k < r->spr_n; k++) {
            const glr_sprite *sp = &r->spr[k];
            if (!visible[k]) continue;
            const int pixel = dos_points && sp->dos_point;
            r->D.u_textured = sp->tex != NULL;
            if (sp->tex) {
                glr_bind(sprite_texture(r, sp->tex), minf, magf);
                U2(r->D.u_texsize, (float)sp->tex->w, (float)sp->tex->h);
            }
            if (sp->colour) {
                for (int channel = 0; channel < 3; channel++) {
                    const float value = (float)((sp->colour >> (8 * channel)) & 255) / 255.0f;
                    r->D.u_tint[channel] = value * effect_tint[channel];
                }
            } else if (sp->ti) {   /* mercsw 0x1004f33a: diffuse 0xc8 */
                U3(r->D.u_tint, 200.0f / 255.0f, 200.0f / 255.0f, 200.0f / 255.0f);
            }
            if (pixel) UV(r->F.u_mvp, identity, 16);
            glr_draw_arrays(r, k * 6, 6);
            if (pixel) UV(r->F.u_mvp, mvp, 16);
            if (sp->colour || sp->ti) UV(r->D.u_tint, effect_tint, 3);
        }
        if (v->fx_blend) { r->D.u_blend = 0; rb_blend(RB_BLEND_OFF); rb_depth_write(1); }
        r->D.u_unlit = 0;
    }
    rb_scissor(0, 0, 0, 0, 0);
}
