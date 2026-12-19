/*
 * rb_gl12_world.c - the world and HUD programs (shaders/world.vert, world.frag, hud.frag) carried out on OpenGL 1.2's
 * fixed-function pipeline (the RB=gl12 backend, src/rb_gl12.c; docs/RENDERER_GL12.md).
 *
 * The vertex stage is world.vert in C, per vertex; its clip-space positions go to GL with identity matrices, so GL clips
 * and rasterizes the triangles as the GPU did. The fragment stage becomes per-triangle fixed-function classes:
 *  - texture x vertex colour (the lighting, tint and fades per vertex), the alpha test for the shader's discards,
 *    texture variants for its per-texel steps (alpha squared, opaque, the DOS shade levels);
 *  - the PowerVR table fog per pixel: a 1D texture on unit 1 (GL_DECAL; RGB the fog colour, A the factor) indexed by
 *    density / z - the coordinate (K, 0, 0, z) at each vertex, which GL's perspective interpolation turns into exactly
 *    K / z per pixel; the Titanium fog the same way from a ramp; one texture unit: a second pass (rb_gl12.c);
 *  - the ATi look's screen-linear (affine) texels: coordinates (s w, t w, 0, w) - GL divides by the interpolated w;
 *  - the Matrox look's ground: triangles split at view depths 2500 / 5000 / 15000, each piece at its mip level;
 *  - the DOS look: shade levels per polygon; the Gouraud dither and the horizon band's by cutting along the shade's
 *    iso-lines (screen space) and drawing the checkerboards' two indices through complementary polygon stipples.
 * Approximations (docs/RENDERER_GL12.md): a point light's direction per vertex (per triangle in the DOS look); the
 * DOS depth fog without a fog key per triangle; the DOS span coverage (half a pixel more right and below) and the
 * Gouraud checker's phase per span not reproduced (one phase per polygon); wireframe edges as GL_LINES.
 */
#include "rb_gl12.h"
#include "glr.h"
#include "dos_raster.h"
#include "wtb.h"

#include <math.h>
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define FPV 13   /* floats a world vertex (pos 3, normal 3, uv 2, colour 3, texsel, edge) */

/* world.vert's outputs */
typedef struct {
    float clip[4];
    float normal[3], uv[2], color[3], viewpos[3], world[3], tic[3], sph[4];
    float dkey, tivf, ranked_depth;
    int texsel, emask, bb, tif, dnib, ticm, cockpit_rank, cockpit_light, dos_far, sphere_culled;
    int screen_dither;
} wv;

enum { NOT_COCKPIT = -2 };

static float dos_cockpit_depth(int rank)
{
    return -1.0f + 0.01f * (1.0f - (float)(rank + 1) / 256.0f);
}

static const float *g_v0, *g_v1, *g_v2, *g_sb;   /* the bound buffers (vertex 0 at index 0), the storage buffer */
static size_t g_n0, g_n1, g_n2, g_nsb;           /* their sizes in vertices (floats for the storage buffer) */

static void mat4v(const float *m, const float v[4], float o[4])
{
    int r;
    for (r = 0; r < 4; r++) o[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
}
static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float len3(const float *a) { return sqrtf(dot3(a, a)); }

/* ---- the DOS look's integer projection (world_common.glsl) */
static int dos_idiv(int n, int d) { int q = abs(n) / abs(d); return (n < 0) != (d < 0) ? -q : q; }
static float dos_rnd(float v) { return floorf(v + 0.5f); }
static int dos_pq(int c, int s, int z)
{
    int q;
    if (abs(c) < (1 << (30 - s))) q = dos_idiv(c * (1 << s), z); else q = (int)truncf((float)c * exp2f((float)s) / (float)z);
    return (q + 2) >> 2;
}
static float dos_vf(int k, int f) { size_t i = (size_t)k * FPV + (size_t)f; return g_sb && k >= 0 && i < g_nsb ? g_sb[i] : 0.0f; }
static void dos_vpos(int k, float o[3]) { o[0] = dos_vf(k, 0); o[1] = dos_vf(k, 1); o[2] = dos_vf(k, 2); }
static void dos_d(const float w[3], float d[3])
{
    const float *e = G.F.u_dos_eye;
    d[0] = dos_rnd(w[0]) - dos_rnd(e[0]); d[1] = dos_rnd(w[1]) - dos_rnd(e[1]); d[2] = dos_rnd(-w[2]) - dos_rnd(-e[2]);
}
static float dos_camz(const float w[3]) { float d[3]; dos_d(w, d); return dos_rnd(dot3(G.F.u_dos_rz, d)); }
static void dos_camera_point(const float w[3], int p[3])
{
    float d[3];
    dos_d(w, d);
    p[0] = (int)dos_rnd(dot3(G.F.u_dos_rx, d));
    p[1] = (int)dos_rnd(dot3(G.F.u_dos_ry, d));
    p[2] = (int)dos_rnd(dot3(G.F.u_dos_rz, d));
}
static void dos_screen_point(const int p[3], int o[2])
{
    const int z = p[2] > 0 ? p[2] : 1;
    o[0] = (int)G.F.u_vp[0] / 2 + dos_pq(p[0], G.F.u_dos_ps[0], z);
    o[1] = (int)G.F.u_vp[1] / 2 - dos_pq(p[1], G.F.u_dos_ps[1], z);
}
static void dos_scr(const float w[3], int o[2])
{
    int p[3];
    dos_camera_point(w, p);
    dos_screen_point(p, o);
}
static int dos_ebits(int b) { return ((int)(dos_vf(b, 12) + 0.5f) % 32) / 3; }

/* ---- the vertex stage (world.vert) */
typedef struct {
    int first_tri, end_tri;
    float key;
    float nearest;
} dos_polygon_depth_cache;

static void vertex_stage(int vid, int i, wv *o, dos_polygon_depth_cache *depth)
{
    const float *a = g_v0 && (size_t)i < g_n0 ? g_v0 + (size_t)i * FPV : NULL;
    static const float Z[FPV];
    const float *sph = g_v1 && (size_t)i < g_n1 ? g_v1 + (size_t)i * 4 : Z, *tc = g_v2 && (size_t)i < g_n2 ? g_v2 + (size_t)i * 4 : Z;
    const rb_world_frame *F = &G.F;
    float p[4], nrm[3], q[4];
    int e, pit, hi, corner;
    if (!a) a = Z;
    o->ranked_depth = F->u_dos && tc[3] == 1.0f ? tc[0] : -2.0f;
    e = (int)(a[12] + 0.5f); pit = e / 65536;
    e -= 65536 * pit;
    o->dnib = e / 2048; e -= o->dnib * 2048;
    o->bb = e >= 1024 ? 1 : 0;
    o->tif = 0;
    if (e < 1024 && e >= 512) { o->tif |= 2; e -= 512; }
    if (e < 1024 && e >= 256) { o->tif |= 1; e -= 256; }
    p[0] = a[0]; p[1] = a[1]; p[2] = a[2]; p[3] = 1.0f;
    memcpy(nrm, a + 3, sizeof nrm);
    mat4v(F->u_mvp, p, o->clip);
    if (e >= 1024) {   /* a colour type 3 billboard (world.vert) */
        float cb[4], ca[4], pa[4] = {a[3], a[4], a[5], 1.0f};
        int k = (int)(a[11] + 0.5f), tib = k >= 4 ? 1 : 0;
        mat4v(F->u_mvp, p, cb); mat4v(F->u_mvp, pa, ca);
        e -= 1024; nrm[0] = nrm[1] = nrm[2] = 0.0f; k -= 4 * tib;
        if (ca[3] <= 1.0f || cb[3] <= 1.0f) { o->clip[0] = o->clip[1] = o->clip[2] = 2.0f; o->clip[3] = 1.0f; }
        else {
            float hx = 0.5f * F->u_vp[0], hy = 0.5f * F->u_vp[1], cx, cy;
            float Tx = ca[0] / ca[3] * hx, Ty = -(ca[1] / ca[3] * hy), Fx = cb[0] / cb[3] * hx, Fy = -(cb[1] / cb[3] * hy);
            if (tib) {
                float dx = 0.5f * (Fy - Ty), dy = 0.5f * (Fx - Tx);
                if (k == 0) { cx = Tx - dx; cy = Ty - dy; } else if (k == 1) { cx = Fx - dx; cy = Fy + dy; }
                else if (k == 2) { cx = Tx + dx; cy = Fy - dy; } else { cx = Fx + dx; cy = Ty + dy; }
                o->clip[2] = k == 0 || k == 3 ? ca[2] / ca[3] : cb[2] / cb[3];
                if (k == 0 || k == 3) { p[0] = a[3]; p[1] = a[4]; p[2] = a[5]; }
            } else {
                float dx = 0.5f * (Fx - Tx), dy = 0.5f * (Fy - Ty);
                if (k == 0) { cx = Tx - dy; cy = Ty + dx; } else if (k == 1) { cx = Tx + dy; cy = Ty - dx; }
                else if (k == 2) { cx = Fx + dy; cy = Fy - dx; } else { cx = Fx - dy; cy = Fy + dx; }
                o->clip[2] = k < 2 ? ca[2] / ca[3] : cb[2] / cb[3];
                if (k < 2) { p[0] = a[3]; p[1] = a[4]; p[2] = a[5]; }
            }
            o->clip[0] = cx / hx; o->clip[1] = -cy / hy; o->clip[3] = 1.0f;
        }
    }
    /* (the DOS Gouraud fill's coverage push-out is not done: GL's coverage rule - docs/RENDERER_GL12.md) */
    o->cockpit_rank = NOT_COCKPIT;
    if (pit > 0 && F->u_dos != 0) {   /* the DOS cockpit set's draw order */
        int ix = pit - 1 < 127 ? pit - 1 : 127, rk = F->u_pit_rank4[ix >> 2][ix & 3];
        o->cockpit_rank = rk;
        o->cockpit_light = F->u_pit_light4[ix >> 2][ix & 3];
        if (rk < 0) { o->clip[0] = o->clip[1] = o->clip[2] = 2.0f; o->clip[3] = 1.0f; }
        else o->clip[2] = dos_cockpit_depth(rk) * o->clip[3];
    }
    o->sphere_culled = 0;
    if (F->u_far > 0.0f && sph[3] > 0.0f) {   /* the view distance */
        float sc4[4] = {sph[0], sph[1], sph[2], 1.0f}, sc[4], rr = F->u_far + sph[3];
        mat4v(F->u_view, sc4, sc);
        if (sc[0] * sc[0] + sc[1] * sc[1] + sc[2] * sc[2] > rr * rr || -sc[2] - sph[3] > F->u_far) {
            o->clip[0] = o->clip[1] = o->clip[2] = 2.0f; o->clip[3] = 1.0f;
            o->sphere_culled = 1;
        }
    }
    o->dkey = -1.0f;
    o->dos_far = 0;
    if (F->u_dos != 0 && G.prog == RB_PROG_WORLD_DOS && g_sb) {
        const float far_depth = 4.0f * F->u_far;
        const int check_far = far_depth > 0.0f && pit == 0 && !o->bb && !G.D.u_unlit && dos_camz(a) > far_depth;
        const int polygon_depth = g12_exact_spans && F->u_dos_near > 0 && !F->u_dos_smooth &&
                                  pit == 0 && !o->bb && !G.D.u_unlit && !G.D.u_shadow && G.D.u_wire[3] <= 0.0f;
        if ((polygon_depth || check_far || F->u_dos_fogdist != 0.0f) &&
            fabsf(dos_vf(vid, 0) - a[0]) + fabsf(dos_vf(vid, 2) - a[2]) < 0.01f) {
            /* DOS rejects a polygon only when every source corner is beyond far (MW2.EXE 0x3e1de). */
            int tri = vid / 3;
            if (tri < depth->first_tri || tri >= depth->end_tri) {
                int t = tri, k, c;
                const int mode = G.D.u_dos_depth_mode >= 0 ? G.D.u_dos_depth_mode :
                                 (int)(a[8] * 16.0f) & (DOS_DEPTH_AVERAGE | DOS_DEPTH_NEAREST);
                int corners = 0;
                int64_t total = 0;
                float nearest = 1e9f, farthest = -1e9f, w3[3];
                for (k = 0; k < 16 && t > 0; k++) { if (dos_ebits(3 * t) & 4) break; t--; }
                for (k = 0; k < 16; k++) {
                    const int b = 3 * (t + k), last = (dos_ebits(b) & 2) != 0;
                    for (c = k == 0 ? 0 : 1; c < (last ? 3 : 2); c++) {
                        float z;
                        dos_vpos(b + c, w3);
                        z = dos_camz(w3);
                        if (z < nearest) nearest = z;
                        if (z > farthest) farthest = z;
                        if (mode & DOS_DEPTH_AVERAGE) { total += (int)z; corners++; }
                    }
                    if (last) break;
                }
                depth->first_tri = t;
                depth->end_tri = t + (k < 16 ? k + 1 : 16);
                depth->key = mode & DOS_DEPTH_AVERAGE ? (float)(total / corners) :
                             mode & DOS_DEPTH_NEAREST ? nearest : farthest;
                depth->nearest = nearest;
            }
            o->dkey = depth->key;
            o->dos_far = check_far && depth->nearest > far_depth;
            /* DOS sorts visible faces by one key per polygon (0x3e46c..0x3e4f8, 0x3d040).
             * Keep the projection's near clipping for faces straddling that plane. */
            if (polygon_depth && !o->dos_far && depth->nearest >= (float)F->u_dos_near &&
                o->clip[3] > 0.0f && fabsf(o->clip[2]) <= o->clip[3]) {
                const float z = F->u_dos_depth[0] + F->u_dos_depth[1] / depth->key;
                if (z >= -1.0f && z < 1.0f) o->clip[2] = z * o->clip[3];
            }
        }
    }
    if (F->u_dos && tc[3] == 2.0f) o->dos_far = 1;
    if (o->ranked_depth >= -1.0f && o->clip[3] > 0.0f && fabsf(o->clip[2]) <= o->clip[3])
        o->clip[2] = o->ranked_depth * o->clip[3];
    mat4v(F->u_view, p, q);
    memcpy(o->viewpos, q, sizeof o->viewpos);
    memcpy(o->world, p, sizeof o->world);
    {
        float vz = -o->viewpos[2] > 1.0f ? -o->viewpos[2] : 1.0f, d = F->u_tifog[1] > 0.0f ? 1.0f - (vz / F->u_tifog[1] < 1.0f ? vz / F->u_tifog[1] : 1.0f) : 1.0f;
        o->tivf = 1.0f - d * F->u_tifog[3];
    }
    memcpy(o->normal, nrm, sizeof nrm);
    o->uv[0] = a[6]; o->uv[1] = a[7];
    memcpy(o->color, a + 8, sizeof o->color);
    if (F->u_dos && G.prog == RB_PROG_WORLD_DOS) o->color[0] = (float)(int)(o->color[0] + 0.5f);
    o->texsel = (int)floorf(a[11] + 0.5f);
    o->screen_dither = fabsf(a[11]) - floorf(fabsf(a[11])) == 0.25f;
    memcpy(o->sph, sph, sizeof o->sph);
    memcpy(o->tic, tc, sizeof o->tic);
    o->ticm = (int)(tc[3] + 0.5f);
    hi = e / 32; e -= hi * 32; corner = e - 3 * (e / 3);
    (void)corner;
    o->emask = (e / 3) | (hi << 3);
}

/* ---- colours */
static void dos_colour(float idx, float out[4])
{
    int w = 0, h = 0, i = (int)idx;
    const uint8_t *tab = gl12_tex_texels(G.tex[1], &w, &h);
    if (i < 0) i = 0;
    if (i > 255) i = 255;
    out[3] = 1.0f;
    if (!tab || w != 256 || h < 17) { out[0] = out[1] = out[2] = 1.0f; return; }
    tab += ((size_t)16 * 256 + (size_t)i) * 4;
    out[0] = tab[0] / 255.0f; out[1] = tab[1] / 255.0f; out[2] = tab[2] / 255.0f;
}

/* the engine's vector length (0x100462fe) and the Titanium lights (world.frag ti_light), at a vertex */
static float ti_len(const float *v)
{
    float a = fabsf(v[0]), b = fabsf(v[1]), c = fabsf(v[2]), m = a > b ? (a > c ? a : c) : (b > c ? b : c);
    return m + (a + b + c - m) * 0.25f;
}
static void ti_light(const wv *v, const wv *flat, const float nn[3], float out[3])
{
    const rb_world_frame *F = &G.F;
    float c[3], acc[3];
    int i, j, k, hit = 0;
    memcpy(c, F->u_tiamb, sizeof c);
    for (i = 0; i < 2; i++) {
        if (F->u_tilt[i] == 1) { float d = -dot3(F->u_tilv[i], nn); if (d > 0) for (k = 0; k < 3; k++) c[k] += F->u_tilc[i][k] * d; }
        else if (F->u_tilt[i] == 2) {
            float l[3] = {F->u_tilv[i][0] - v->world[0], F->u_tilv[i][1] - v->world[1], F->u_tilv[i][2] - v->world[2]}, d = dot3(l, nn), ll = ti_len(l);
            if (d > 0) for (k = 0; k < 3; k++) c[k] += F->u_tilc[i][k] * d / (ll > 1e-3f ? ll : 1e-3f);
        } else for (k = 0; k < 3; k++) c[k] += F->u_tilc[i][k];
    }
    for (k = 0; k < 3; k++) if (c[k] > 1.0f) c[k] = 1.0f;
    memcpy(acc, c, sizeof acc);
    for (j = 0; j < 8 && j < F->u_tidn; j++) {
        float dd[3], l[3], d, ll;
        for (k = 0; k < 3; k++) dd[k] = fabsf(flat->sph[k] - F->u_tidp[j][k]);
        if (flat->sph[3] > 0 && (dd[0] > F->u_tidp[j][3] + flat->sph[3] || dd[1] > F->u_tidp[j][3] + flat->sph[3] || dd[2] > F->u_tidp[j][3] + flat->sph[3])) continue;
        for (k = 0; k < 3; k++) l[k] = F->u_tidp[j][k] - v->world[k];
        d = dot3(l, nn); ll = ti_len(l);
        hit = 1;
        if (d > 0) for (k = 0; k < 3; k++) acc[k] += F->u_tidc[j][k] * d / (ll > 1e-3f ? ll : 1e-3f);
    }
    for (k = 0; k < 3; k++) { float s = hit ? c[k] + acc[k] : c[k]; out[k] = s < 1.0f ? s : 1.0f; }
}

/* ---- output */
static gl12_vtx *g_lines;   /* the wireframe's edges, drawn after the draw's fills */
static int g_nlines, g_caplines;
static gl12_key g_lkey;

static void put_line(const gl12_vtx *a, const gl12_vtx *b, const float col[4])
{
    if (g_nlines + 2 > g_caplines) {
        int nc = g_caplines ? g_caplines * 2 : 256;
        gl12_vtx *q = realloc(g_lines, (size_t)nc * sizeof *q);
        if (!q) return;
        g_lines = q; g_caplines = nc;
    }
    g_lines[g_nlines] = *a; g_lines[g_nlines + 1] = *b;
    memcpy(g_lines[g_nlines].c, col, 4 * sizeof(float));
    memcpy(g_lines[g_nlines + 1].c, col, 4 * sizeof(float));
    g_nlines += 2;
}

static void key_init(gl12_key *k)
{
    memset(k, 0, sizeof *k);
    k->lod = -1;
    k->blend = -1;
}

/* a vertex for GL from the stage's output */
static void out_vtx(gl12_vtx *d, const wv *s, const float col[4])
{
    memset(d, 0, sizeof *d);
    memcpy(d->p, s->clip, sizeof d->p);
    memcpy(d->c, col, sizeof d->c);
    d->t0[3] = 1.0f; d->t1[3] = 1.0f;
}

/* the part of a convex polygon (n corners; z each corner's view depth, linear in clip space as every attribute sent)
 * with lo <= z < hi, into out / oz; its corner count */
static int depth_clip(const gl12_vtx *v, const float *z, int n, float lo, float hi, gl12_vtx *out, float *oz)
{
    gl12_vtx poly[12], tmp[12];
    float pz[12], tz[12];
    int s, i;
    memcpy(poly, v, (size_t)n * sizeof *v);
    memcpy(pz, z, (size_t)n * sizeof *z);
    for (s = 0; s < 2 && n >= 3; s++) {   /* keep z >= lo (s 0), z < hi (s 1) */
        const float lim = s == 0 ? lo : hi;
        int m = 0;
        if ((s == 0 && lo <= -1e29f) || (s == 1 && hi >= 1e29f)) continue;
        for (i = 0; i < n && m < 10; i++) {
            int j = (i + 1) % n, ia = s == 0 ? pz[i] >= lim : pz[i] < lim, ib = s == 0 ? pz[j] >= lim : pz[j] < lim;
            if (ia) { tmp[m] = poly[i]; tz[m++] = pz[i]; }
            if (ia != ib) {
                const int l = pz[i] < pz[j] ? i : j, h = l == i ? j : i;   /* (a fixed order: shared edges cut alike) */
                float t = (lim - pz[l]) / (pz[h] - pz[l]);
                gl12_vtx *o = &tmp[m];
                int c;
                for (c = 0; c < 4; c++) {
                    o->p[c] = poly[l].p[c] + (poly[h].p[c] - poly[l].p[c]) * t;
                    o->c[c] = poly[l].c[c] + (poly[h].c[c] - poly[l].c[c]) * t;
                    o->t0[c] = poly[l].t0[c] + (poly[h].t0[c] - poly[l].t0[c]) * t;
                    o->t1[c] = poly[l].t1[c] + (poly[h].t1[c] - poly[l].t1[c]) * t;
                }
                tz[m++] = lim;
            }
        }
        n = m;
        memcpy(poly, tmp, (size_t)n * sizeof *poly);
        memcpy(pz, tz, (size_t)n * sizeof *pz);
    }
    if (n >= 3) { memcpy(out, poly, (size_t)n * sizeof *out); memcpy(oz, pz, (size_t)n * sizeof *oz); }
    return n >= 3 ? n : 0;
}
static void put_fan(const gl12_key *k, const gl12_vtx *p, int n)
{
    int i;
    for (i = 1; i + 1 < n; i++) {
        gl12_vtx t3[3];
        t3[0] = p[0]; t3[1] = p[i]; t3[2] = p[i + 1];
        gl12_batch(k, t3, 3);
    }
}

/* the Matrox look's mip bands: the triangle split at view depths 2500 / 5000 / 15000 (world.frag u_mga_lod), each piece
 * at its level */
static void band_split(const gl12_key *k0, const gl12_vtx *v, const float *z)
{
    static const float D[5] = {-1e30f, 2500.0f, 5000.0f, 15000.0f, 1e30f};
    int b;
    for (b = 0; b < 4; b++) {
        gl12_vtx p[12];
        float pz[12];
        int n = depth_clip(v, z, 3, D[b], D[b + 1], p, pz);
        gl12_key k = *k0;
        k.lod = b;
        if (n) put_fan(&k, p, n);
    }
}

/* the Titanium per-pixel fog, 1 - (1 - min(1, z / Z)) w: linear in the view depth up to Z (the ramp's coordinate from
 * each corner's depth - GL's perspective interpolation keeps it exact), 1 beyond (the triangle split at Z) */
static float ramp_s(float ff) { return (0.5f + 255.0f * ff) / 256.0f; }
static void tifog_split(const gl12_key *k, const gl12_vtx *v, const float *z)
{
    const float Z = G.F.u_tifog[1], W = G.F.u_tifog[3];
    gl12_vtx p[12];
    float pz[12];
    int n, i;
    if (Z <= 0.0f) {
        gl12_vtx q[3];
        memcpy(q, v, sizeof q);
        for (i = 0; i < 3; i++) { q[i].t1[0] = ramp_s(1.0f - W); q[i].t1[3] = 1.0f; }
        gl12_batch(k, q, 3);
        return;
    }
    if ((n = depth_clip(v, z, 3, -1e30f, Z, p, pz)) != 0) {
        for (i = 0; i < n; i++) { p[i].t1[0] = ramp_s(1.0f - W + W * pz[i] / Z); p[i].t1[3] = 1.0f; }
        put_fan(k, p, n);
    }
    if ((n = depth_clip(v, z, 3, Z, 1e30f, p, pz)) != 0) {
        for (i = 0; i < n; i++) { p[i].t1[0] = ramp_s(1.0f); p[i].t1[3] = 1.0f; }
        put_fan(k, p, n);
    }
}

/* ---- screen-space polygons (the DOS look): NDC x, y, z and a scalar, cut along the scalar's iso-lines */
typedef struct { float x, y, z, s; } sv;

static int clip_s(const sv *in, int n, sv *out, float lim, int keep_greater)
{
    int i, m = 0;
    for (i = 0; i < n; i++) {
        const sv *a = &in[i], *b = &in[(i + 1) % n];
        int ia = keep_greater ? a->s >= lim : a->s < lim, ib = keep_greater ? b->s >= lim : b->s < lim;
        if (ia) out[m++] = *a;
        if (ia != ib) {
            const sv *p = a->s < b->s ? a : b, *q = p == a ? b : a;   /* (a fixed order: shared edges cut alike) */
            float t = (lim - p->s) / (q->s - p->s);
            sv *o = &out[m++];
            o->x = p->x + (q->x - p->x) * t; o->y = p->y + (q->y - p->y) * t; o->z = p->z + (q->z - p->z) * t; o->s = lim;
        }
    }
    return m;
}

static gl12_key g_ekey;   /* the wireframe's edge bands (deferred: drawn after the draw's fills) */
static gl12_vtx *g_edges;
static int g_nedges, g_capedges;

/* a convex polygon (NDC, w 1) in one colour (stipple: 0, or 1 / 2 the pixels with x + y even / odd) */
static void emit_poly(const gl12_key *k0, const sv *p, int n, const float col[4], int stipple)
{
    gl12_key k = *k0;
    int i;
    if (k0 == &g_ekey) {   /* deferred */
        for (i = 1; i + 1 < n; i++) {
            const sv *e[3] = {&p[0], &p[i], &p[i + 1]};
            int c;
            if (g_nedges + 3 > g_capedges) {
                int nc = g_capedges ? g_capedges * 2 : 768;
                gl12_vtx *q = realloc(g_edges, (size_t)nc * sizeof *q);
                if (!q) return;
                g_edges = q; g_capedges = nc;
            }
            for (c = 0; c < 3; c++) {
                gl12_vtx *t = &g_edges[g_nedges++];
                memset(t, 0, sizeof *t);
                t->p[0] = e[c]->x; t->p[1] = e[c]->y; t->p[2] = e[c]->z; t->p[3] = 1.0f;
                memcpy(t->c, col, sizeof t->c);
                t->t0[3] = t->t1[3] = 1.0f;
            }
        }
        return;
    }
    k.stipple = stipple;
    for (i = 1; i + 1 < n; i++) {
        gl12_vtx t[3];
        const sv *e[3] = {&p[0], &p[i], &p[i + 1]};
        int c;
        for (c = 0; c < 3; c++) {
            memset(&t[c], 0, sizeof t[c]);
            t[c].p[0] = e[c]->x; t[c].p[1] = e[c]->y; t[c].p[2] = e[c]->z; t[c].p[3] = 1.0f;
            memcpy(t[c].c, col, sizeof t[c].c);
            t[c].t0[3] = t[c].t1[3] = 1.0f;
        }
        gl12_batch(&k, t, 3);
    }
}
/* the same with each corner's colour from its scalar: the palette blended between floor(s) and floor(s) + 1 (m: the
 * piece's integer part, its corners all within m .. m + 1) */
static void emit_poly_blend(const gl12_key *k0, const sv *p, int n, int m)
{
    float a[4], b[4];
    int i, c;
    dos_colour((float)m, a); dos_colour((float)m + 1.0f, b);
    for (i = 1; i + 1 < n; i++) {
        gl12_vtx t[3];
        const sv *e[3] = {&p[0], &p[i], &p[i + 1]};
        for (c = 0; c < 3; c++) {
            float f = e[c]->s - (float)m;
            int q;
            memset(&t[c], 0, sizeof t[c]);
            t[c].p[0] = e[c]->x; t[c].p[1] = e[c]->y; t[c].p[2] = e[c]->z; t[c].p[3] = 1.0f;
            if (f < 0) f = 0;
            if (f > 1) f = 1;
            for (q = 0; q < 3; q++) t[c].c[q] = a[q] + (b[q] - a[q]) * f;
            t[c].c[3] = 1.0f;
            t[c].t0[3] = t[c].t1[3] = 1.0f;
        }
        gl12_batch(k0, t, 3);
    }
}

/* the dithered fill of a polygon whose palette index runs screen-linearly with s: the pieces between the iso-lines
 * s = j / 2; mode 0 (DOS Gouraud, s = c + 0.5): [n, n + 0.5) flat n, [n + 0.5, n + 1) the checkerboard of n + 1 on the
 * pixels of parity `even` (1: x + y even) and n on the others; mode 1 (the horizon band): [n, n + 0.5) the
 * checkerboard (n + 1 on `even`), [n + 0.5, n + 1) flat n + 1; cap: the largest index */
/* the checkerboard's phase by window row band (NDC y0 .. y1, bottom up; the first and last open-ended): even 1 - n + 1 on
 * the pixels with x + y even. None: one phase (dither_fill's `even`) */
typedef struct { float y0, y1; int even; } dstrip;
static dstrip g_strip[1100];
static int g_nstrip;
static gl12_key g_pkey;
static int g_pal_ok;
static void pal_poly(const gl12_key *key, const sv *p, int n, int lo, int checker, int phase);

static void dither_fill(const gl12_key *k, const sv *p, int n, int mode, int even, int cap)
{
    float lo = 1e30f, hi = -1e30f;
    int i, j0, j1, j;
    gl12_key pk = *k;
    pk.tex = G.tex[1]; pk.var = GV_DOSPAIR; pk.stipple = 0;
    for (i = 0; i < n; i++) { if (p[i].s < lo) lo = p[i].s; if (p[i].s > hi) hi = p[i].s; }
    j0 = (int)floorf(lo * 2.0f); j1 = (int)floorf(hi * 2.0f);
    if (j1 - j0 > 600) j0 = j1 - 600;
    for (j = j0; j <= j1; j++) {
        sv a[24], b[24];
        int m = n, nn = j >> 1, odd = j & 1, chk, i0, i1, paired;
        float c0[4], c1[4];
        memcpy(a, p, (size_t)n * sizeof *p);
        if (j > j0) { m = clip_s(a, m, b, (float)j * 0.5f, 1); memcpy(a, b, (size_t)m * sizeof *a); }
        if (j < j1 && m >= 3) { m = clip_s(a, m, b, (float)(j + 1) * 0.5f, 0); memcpy(a, b, (size_t)m * sizeof *a); }
        if (m < 3) continue;
        chk = mode == 0 ? odd : !odd;
        i0 = nn; i1 = nn + 1;
        if (mode == 1 && odd) i0 = nn + 1;
        if (i0 > cap) i0 = cap;
        if (i1 > cap) i1 = cap;
        /* Flat bands and both checkerboard phases can share one batch state. */
        paired = g_pal_ok && (!chk || i0 == i1 || i1 == i0 + 1);
        if (!paired) dos_colour((float)(i0 & 255), c0);
        if (!chk || i0 == i1) {
            if (paired) pal_poly(&pk, a, m, i0, 0, 0);
            else emit_poly(k, a, m, c0, 0);
            continue;
        }
        if (!paired) dos_colour((float)(i1 & 255), c1);
        if (g_nstrip > 0) {   /* the phase per row band (DOS Gouraud: the span's left end) */
            float ylo = 1e30f, yhi = -1e30f;
            int q, t;
            for (q = 0; q < m; q++) { if (a[q].y < ylo) ylo = a[q].y; if (a[q].y > yhi) yhi = a[q].y; }
            for (t = 0; t < g_nstrip; t++) {
                sv e[24], f[24];
                int me = m;
                if (g_strip[t].y1 <= ylo || g_strip[t].y0 >= yhi) continue;
                memcpy(e, a, (size_t)m * sizeof *a);
                for (q = 0; q < me; q++) e[q].s = e[q].y;
                if (t > 0) { me = clip_s(e, me, f, g_strip[t].y0, 1); memcpy(e, f, (size_t)me * sizeof *e); }
                if (t + 1 < g_nstrip && me >= 3) { me = clip_s(e, me, f, g_strip[t].y1, 0); memcpy(e, f, (size_t)me * sizeof *e); }
                if (me < 3) continue;
                if (paired) pal_poly(&pk, e, me, i0, 1, g_strip[t].even);
                else {
                    emit_poly(k, e, me, c1, g_strip[t].even ? 1 : 2);
                    emit_poly(k, e, me, c0, g_strip[t].even ? 2 : 1);
                }
            }
            continue;
        }
        if (paired) pal_poly(&pk, a, m, i0, 1, even);
        else {
            emit_poly(k, a, m, c1, even ? 1 : 2);   /* n + 1 on the pixels of that parity, */
            emit_poly(k, a, m, c0, even ? 2 : 1);   /* n on the others (each pixel drawn once) */
        }
    }
}
/* the smooth fill (dos_shading / dos_sky = smooth): the palette blended, cut at whole indices */
static void blend_fill(const gl12_key *k, const sv *p, int n)
{
    float lo = 1e30f, hi = -1e30f;
    int i, j0, j1, j;
    for (i = 0; i < n; i++) { if (p[i].s < lo) lo = p[i].s; if (p[i].s > hi) hi = p[i].s; }
    j0 = (int)floorf(lo); j1 = (int)floorf(hi);
    if (j1 - j0 > 300) j0 = j1 - 300;
    for (j = j0; j <= j1; j++) {
        sv a[24], b[24];
        int m = n;
        memcpy(a, p, (size_t)n * sizeof *p);
        if (j > j0) { m = clip_s(a, m, b, (float)j, 1); memcpy(a, b, (size_t)m * sizeof *a); }
        if (j < j1 && m >= 3) { m = clip_s(a, m, b, (float)(j + 1), 0); memcpy(a, b, (size_t)m * sizeof *a); }
        if (m >= 3) emit_poly_blend(k, a, m, j);
    }
}

/* ---- the DOS horizon fill (world.frag u_horizon; MW2.EXE 0x3c000): the viewport cut at the horizon, the band's
 * iso-lines; window coordinates in, NDC out */
static int horizon_row(int row, int line, int height, int step)
{
    if (row > line) return 0xef;
    const int dy = row - (line - height);
    if (height <= 0 || dy < 0) return 0xe0;
    const int shade = (0xe0 << 16) + 0x8000 + dy * step;
    return (shade >> 16) | (((shade + 0x8000) >> 16) != (shade >> 16) ? 0x100 : 0);
}

static void horizon_banded(const gl12_key *key)
{
    const int sky_disabled = G.D.u_horizon & 4, ground_disabled = G.D.u_horizon & 8;
    const int line = (int)G.F.u_hz_c[2] - (sky_disabled != 0);
    const int height = sky_disabled ? 0 : (int)G.F.u_hz_c[3];
    const int step = (int)G.F.u_hz_band;
    const int phase = ((int)G.F.u_hz_c[1] + 1 - (int)G.F.u_hz_c[0] - (line - height)) & 1;
    gl12_key paired = *key;
    paired.tex = G.tex[1];
    paired.var = GV_DOSPAIR;
    for (int start = 0, end; start < G.vp[3]; start = end) {
        const int shade = horizon_row(start, line, height, step);
        const int lo = shade & 255, checker = shade >> 8;
        for (end = start + 1; end < G.vp[3] && horizon_row(end, line, height, step) == shade; end++) {}
        if (start > line ? ground_disabled : sky_disabled) continue;
        const float top = 1.0f - 2.0f * (float)start / (float)G.vp[3];
        const float bottom = 1.0f - 2.0f * (float)end / (float)G.vp[3];
        const sv q[4] = {{.x = -1, .y = bottom}, {.x = 1, .y = bottom},
                         {.x = 1, .y = top}, {.x = -1, .y = top}};
        if (g_pal_ok) pal_poly(&paired, q, 4, lo, checker, phase);
        else {
            float colour[4];
            dos_colour((float)lo, colour);
            emit_poly(key, q, 4, colour, checker ? (phase ? 2 : 1) : 0);
            if (checker) {
                dos_colour((float)(lo + 1), colour);
                emit_poly(key, q, 4, colour, phase ? 1 : 2);
            }
        }
    }
}

static void horizon(void)
{
    const rb_world_frame *F = &G.F;
    const float vx = (float)G.vp[0], vy = (float)G.vp[1], vw = (float)G.vp[2], vh = (float)G.vp[3];
    /* the corners in window coordinates; s: ray.y */
    float X[4] = {vx, vx + vw, vx + vw, vx}, Y[4] = {vy, vy, vy + vh, vy + vh};
    sv q[4], g[24], s[24];
    int i, ng, ns;
    float col[4];
    gl12_key k;
    key_init(&k);
    k.no_depth_write = 1;
    k.depth_func = GL_ALWAYS;
    if ((G.D.u_horizon & 3) == 2) { horizon_banded(&k); return; }
    for (i = 0; i < 4; i++) {
        q[i].x = (X[i] - vx) / vw * 2.0f - 1.0f; q[i].y = (Y[i] - vy) / vh * 2.0f - 1.0f; q[i].z = 0.999f;
        q[i].s = F->u_hz_r[1] * (X[i] - F->u_hz_c[0]) / F->u_hz_c[2] + F->u_hz_u[1] * (Y[i] - F->u_hz_c[1]) / F->u_hz_c[3] + F->u_hz_f[1];
    }
    ng = clip_s(q, 4, g, 0.0f, 0);   /* ray.y < 0: the ground (0xEF) */
    if (ng >= 3 && !(G.D.u_horizon & 8)) { dos_colour(239.0f, col); emit_poly(&k, g, ng, col, 0); }
    if (G.D.u_horizon & 4) return;
    ns = clip_s(q, 4, s, 0.0f, 1);   /* the sky (0xE0) and its band */
    if (ns < 3) return;
    if (F->u_hz_band > 0.0f && fabsf(F->u_hz_u[1]) > 1e-6f) {
        /* d = sy - sh(sx): rows above the line; the band 0 <= d < band, c = 238 - 14 d / band */
        float shl = F->u_hz_c[1] - F->u_hz_c[3] * ((F->u_hz_x[0] - F->u_hz_c[0]) * F->u_hz_r[1] / F->u_hz_c[2] + F->u_hz_f[1]) / F->u_hz_u[1];
        float shr = F->u_hz_c[1] - F->u_hz_c[3] * ((F->u_hz_x[1] - F->u_hz_c[0]) * F->u_hz_r[1] / F->u_hz_c[2] + F->u_hz_f[1]) / F->u_hz_u[1];
        float K = (shl > shr ? shl : shr) + F->u_hz_band;
        sv d[24], b[24], o[24];
        int nd, nb, no, A, even;
        for (i = 0; i < ns; i++) {
            float sx = (s[i].x + 1.0f) * 0.5f * vw + vx, sy = (s[i].y + 1.0f) * 0.5f * vh + vy;
            float sh = F->u_hz_c[1] - F->u_hz_c[3] * ((sx - F->u_hz_c[0]) * F->u_hz_r[1] / F->u_hz_c[2] + F->u_hz_f[1]) / F->u_hz_u[1];
            d[i] = s[i]; d[i].s = sy - sh;
        }
        nd = clip_s(d, ns, o, 0.0f, 0);   /* d < 0 (in the sky part: the line itself) */
        if (nd >= 3) { dos_colour(224.0f, col); emit_poly(&k, o, nd, col, 0); }
        nd = clip_s(d, ns, o, 0.0f, 1);
        no = clip_s(o, nd, b, F->u_hz_band, 1);   /* d >= band: the sky */
        if (no >= 3) { dos_colour(224.0f, col); emit_poly(&k, b, no, col, 0); }
        nb = clip_s(o, nd, b, F->u_hz_band, 0);
        if (nb >= 3) {
            for (i = 0; i < nb; i++) b[i].s = 238.0f - 14.0f * b[i].s / F->u_hz_band;
            if (F->u_hz_smooth) {   /* e = clamp(c + 0.25, 224, 238) */
                sv e1[24], e2[24];
                int n1, n2;
                for (i = 0; i < nb; i++) b[i].s += 0.25f;
                n1 = clip_s(b, nb, e1, 238.0f, 0);
                if (n1 >= 3) blend_fill(&k, e1, n1);
                n2 = clip_s(b, nb, e2, 238.0f, 1);
                if (n2 >= 3) { dos_colour(238.0f, col); emit_poly(&k, e2, n2, col, 0); }
            } else {
                /* the checker: (row + col) odd -> n + 1, row = floor(K - sy), col = sx - x0 at pixel centres: odd when
                 * (A + px + py) is, A = floor(K - 0.5) - x0 */
                A = (int)floorf(K - 0.5f) - (int)F->u_hz_x[0];
                even = (A & 1) != 0;   /* n + 1 on the pixels with x + y even when A is odd */
                dither_fill(&k, b, nb, 1, even, 238);
            }
        }
    } else { dos_colour(224.0f, col); emit_poly(&k, s, ns, col, 0); }
}

/* ---- one triangle of the world program */
static gl12_key g_k;            /* the draw's base key */
static int g_tex_ok;             /* unit 0's texture has texels */
static float g_tex_size[2];      /* UV denominator including any point texture padding */

/* the draw's vertex-stage outputs (the DOS spans' depth) and its first vertex in the layer; the last DOS polygon drawn
 * as spans (its fan's other triangles skip) */
static const wv *g_vs;
static int g_vfirst, g_vcount, g_lastpoly = -1;

/* the DOS palette colours through the palette-pair texture (GV_DOSPAIR of the DOS table, unit 0, nearest, s repeating):
 * a convex polygon (NDC, w 1) in colour lo, or - phase 0 / 1 - the checkerboard of lo and hi = lo + 1 with hi on the
 * pixels where x + y + phase is odd (column 1); s = window x + y + phase - 0.5 counts columns, t the pair's row. One
 * batch for the flat colours, the Gouraud runs and their checkerboards (no stipple, no texture switch) */
static void pal_poly(const gl12_key *key, const sv *p, int n, int lo, int checker, int phase)
{
    int i, c;
    const float tt = ((float)(lo & 255) + 0.5f) / 256.0f;
    for (i = 1; i + 1 < n; i++) {
        gl12_vtx t[3];
        const sv *e[3] = {&p[0], &p[i], &p[i + 1]};
        for (c = 0; c < 3; c++) {
            memset(&t[c], 0, sizeof t[c]);
            t[c].p[0] = e[c]->x; t[c].p[1] = e[c]->y; t[c].p[2] = e[c]->z; t[c].p[3] = 1.0f;
            t[c].c[0] = t[c].c[1] = t[c].c[2] = t[c].c[3] = 1.0f;
            if (checker) {
                const float X = (e[c]->x + 1.0f) * 0.5f * (float)G.vp[2] + (float)G.vp[0], Y = (e[c]->y + 1.0f) * 0.5f * (float)G.vp[3] + (float)G.vp[1];
                t[c].t0[0] = (X + Y + (float)phase - 0.5f) * 0.5f;
            } else t[c].t0[0] = 0.25f;   /* (column 0's centre) */
            t[c].t0[1] = tt; t[c].t0[3] = 1.0f; t[c].t1[3] = 1.0f;
        }
        gl12_batch(key, t, 3);
    }
}

static int dos_shade_corner(int colour, int level, int continuous)
{
    /* 0x3bb80: scale the integral shade nibble after clipping the original 16.16 colour. */
    if (colour < 0x300000) return colour;
    const int shade = colour & (continuous ? 0xfffff : 0xf0000);
    return (colour & ~0xfffff) + (shade * (level + 1) >> 4);
}

/* the DOS Gouraud fill (MW2.EXE 0x59e77) exactly, as world.frag computes it per pixel: the polygon's
 * vertices projected as 0x3dfb7, its two chains walked row by row (dos_gchain), each row's span from the left chain's
 * x >> 16 to the right's inclusive, the shade stepped per pixel pair, the dither's 0x7fff on the pixels with k + r even.
 * Each row's span goes out as runs of one index - the even pixels' and the odd pixels' through the two checkerboard
 * stipples at the polygon's depth plane. Returns zero for the caller's iso-line fill when no span data is available. */
enum { DOS_SPAN_CORNERS = 24 };

typedef struct {
    int camera[3], screen[2], raw[2];
} dos_outer_corner;

static int dos_outside_raster(const int screen[2])
{
    return screen[0] < -16384 || screen[0] > 16383 || screen[1] < -16384 || screen[1] > 16383;
}

/* The outer screen clip interpolates from the endpoint with the higher coordinate. */
static int dos_outer_lerp(int a, int b, int x, int y, int at)
{
    if (x == y) return (a + b) >> 1;
    if (x < y) return b + (int)(((int64_t)a - b) * (at - y) / (x - y));
    return a + (int)(((int64_t)b - a) * (at - x) / (y - x));
}

static dos_outer_corner dos_outer_cross(const dos_outer_corner *a, const dos_outer_corner *b, int axis, int edge)
{
    const int other = 1 - axis;
    if (a->camera[2] > b->camera[2]) {
        const dos_outer_corner *tmp = a;
        a = b;
        b = tmp;
    }
    const int centre[] = {(int)G.F.u_vp[0] / 2, (int)G.F.u_vp[1] / 2};
    const int da = b->camera[axis] - a->camera[axis], dz = b->camera[2] - a->camera[2];
    const int side = axis == 0 ? edge - centre[0] : centre[1] - edge;
    const int den = (int)(((int64_t)side * 4 * dz) >> G.F.u_dos_ps[axis]) - da;
    const int z = den ? (int)(((int64_t)a->camera[axis] * dz - (int64_t)a->camera[2] * da) / den) : a->camera[2];
    dos_outer_corner q;
    q.screen[axis] = edge;
    q.screen[other] = dos_outer_lerp(a->screen[other], b->screen[other], a->screen[axis], b->screen[axis], edge);
    q.camera[0] = (int)(((int64_t)(q.screen[0] - centre[0]) * 4 * z) >> G.F.u_dos_ps[0]);
    q.camera[1] = (int)(((int64_t)(centre[1] - q.screen[1]) * 4 * z) >> G.F.u_dos_ps[1]);
    q.camera[2] = z;
    const int major = abs(da) > abs(b->camera[other] - a->camera[other]) ? axis : other;
    for (int i = 0; i < 2; i++)
        q.raw[i] = dos_outer_lerp(a->raw[i], b->raw[i], a->camera[major], b->camera[major], q.camera[major]);
    return q;
}

/* MW2.EXE 0x3d380 clips the projected list to the signed range of its raster edges. */
static int dos_outer_clip(dos_outer_corner points[DOS_SPAN_CORNERS], int count)
{
    static const int bounds[] = {16383, -16384, -16384, 16383};
    dos_outer_corner temp[DOS_SPAN_CORNERS];
    for (int plane = 0; plane < 4 && count > 0; plane++) {
        const int axis = plane / 2, edge = bounds[plane];
        int n = 0;
        for (int i = 0; i < count; i++) {
            const dos_outer_corner *a = &points[(i + count - 1) % count], *b = &points[i];
            const int a_in = edge < 0 ? a->screen[axis] >= edge : a->screen[axis] <= edge;
            const int b_in = edge < 0 ? b->screen[axis] >= edge : b->screen[axis] <= edge;
            if (a_in != b_in) {
                if (n == DOS_SPAN_CORNERS) return 0;
                temp[n++] = dos_outer_cross(a, b, axis, edge);
            }
            if (b_in) {
                if (n == DOS_SPAN_CORNERS) return 0;
                temp[n++] = *b;
            }
        }
        count = n;
        memcpy(points, temp, (size_t)count * sizeof *points);
    }
    return count;
}

static int dos_palette_spans(const wv *v0, int lev, int flat)
{
    const float g = ((float)lev + 1.0f) / 16.0f;
    const int vpo_x = (int)G.F.u_vpo[0], vpo_y = (int)G.F.u_vpo[1], vph = (int)G.F.u_vp[1];
    const int cockpit = v0->cockpit_rank != NOT_COCKPIT;
    const int near_depth = cockpit ? DOS_COCKPIT_NEAR : G.F.u_dos_near;
    const int use_dos_plane = near_depth > 0;
    int s0 = (use_dos_plane ? abs(v0->texsel) : v0->texsel) - 1;
    const int xmin = G.vp[0], xmax = xmin + G.vp[2];
    const int ybase = vph - 1 + vpo_y;
    const int ymin = ybase - (G.vp[1] + G.vp[3] - 1);
    const int ymax = ybase - G.vp[1];
    int V[DOS_SPAN_CORNERS][2], CF[DOS_SPAN_CORNERS], depth[DOS_SPAN_CORNERS], I[18], cam[18][5];
    dos_outer_corner wide[DOS_SPAN_CORNERS];
    int outer_clip = 0;
    int n = 0, m = 0, t, top = 0, ybot, y, i, clipped = 0;
    float pa = 0, pb = 0, pc = 0;   /* NDC z = pa x + pb y + pc */
    if (s0 < 0 || !g_sb || !g_pal_ok) return 0;
    if (s0 == g_lastpoly) return 1;   /* (drawn with its first triangle) */
    for (t = 0; t < 16; t++) {
        int b = s0 + 3 * t, c, c0 = t == 0 ? 0 : 1, last = (dos_ebits(b) & 2) != 0;
        for (c = c0; c < (last ? 3 : 2) && n < 18; c++) {
            float w3[3], q4[4], cl[4];
            dos_vpos(b + c, w3);
            dos_camera_point(w3, cam[n]);
            cam[n][3] = flat >= 0 ? flat * 65536 :
                        (int)floorf((dos_vf(b + c, 7) + dos_vf(b + c, 6) * (cockpit ? 1.0f : g)) * 65536.0f + 0.5f);
            cam[n][4] = flat >= 0 ? flat * 65536 :
                        (int)floorf((dos_vf(b + c, 7) + dos_vf(b + c, 6)) * 65536.0f + 0.5f);
            if (use_dos_plane) {
                if (cam[n][2] < near_depth) clipped = 1;
            } else {
                q4[0] = w3[0]; q4[1] = w3[1]; q4[2] = w3[2]; q4[3] = 1.0f;
                mat4v(G.F.u_mvp, q4, cl);
                if (cl[2] + cl[3] < 0.0f || cl[3] <= 0.0f) return 0;
                dos_screen_point(cam[n], V[n]);
                CF[n] = cam[n][3];
            }
            I[n] = b + c;
            n++;
        }
        if (last) break;
    }
    /* 0x3e1de walks the edges in source order and 0x3de4e interpolates from the nearer endpoint. */
    if (!use_dos_plane) m = n;
    for (i = 0; use_dos_plane && i <= n && n >= 3; i++) {
        const int *a = cam[(i + n - 1) % n], *b = cam[i % n];
        const int a_behind = a[2] < near_depth, b_behind = b[2] < near_depth;
        if (i > 0 && a_behind != b_behind) {
            const int *lo = a_behind ? a : b, *hi = a_behind ? b : a;
            const int span = hi[2] - lo[2], step = near_depth - lo[2];
            int point[3] = {0, 0, near_depth};
            if (m >= 20) return 0;
            for (int axis = 0; axis < 2; axis++)
                point[axis] = lo[axis] + (int)(((int64_t)hi[axis] - lo[axis]) * step / span);
            dos_screen_point(point, V[m]);
            memcpy(wide[m].camera, point, sizeof wide[m].camera);
            memcpy(wide[m].screen, V[m], sizeof wide[m].screen);
            wide[m].raw[0] = lo[4] + (int)(((int64_t)hi[4] - lo[4]) * step / span);
            wide[m].raw[1] = 0;
            depth[m] = near_depth;
            /* Select the brightness nibble from the clipped colour. */
            CF[m] = cockpit || flat >= 0 ? wide[m].raw[0] : dos_shade_corner(wide[m].raw[0], lev, v0->screen_dither);
            m++;
        }
        if (i < n && !b_behind) {
            if (m >= 20) return 0;
            dos_screen_point(b, V[m]);
            memcpy(wide[m].camera, b, sizeof wide[m].camera);
            memcpy(wide[m].screen, V[m], sizeof wide[m].screen);
            wide[m].raw[0] = b[4];
            wide[m].raw[1] = 0;
            depth[m] = b[2];
            CF[m++] = b[3];
        }
    }
    for (i = 0; use_dos_plane && i < m; i++)
        outer_clip |= dos_outside_raster(V[i]);
    if (outer_clip) {
        m = dos_outer_clip(wide, m);
        clipped = 1;
        for (i = 0; i < m; i++) {
            memcpy(V[i], wide[i].screen, sizeof V[i]);
            depth[i] = wide[i].camera[2];
            CF[i] = cockpit || flat >= 0 ? wide[i].raw[0] : dos_shade_corner(wide[i].raw[0], lev, v0->screen_dither);
        }
    }
    if (m < 3) {
        g_lastpoly = s0;
        return 1;
    }
    if (cockpit && flat < 0) for (i = 0; i < m; i++) CF[i] = dos_shade_corner(CF[i], lev, 0);
    ybot = V[0][1];
    for (i = 1; i < m; i++) {
        if (V[i][1] <= V[top][1]) top = i;
        if (V[i][1] > ybot) ybot = V[i][1];
    }
    /* DOS 0x59f97 skips faces whose projected top and bottom share a row. */
    if ((use_dos_plane && ybot == V[top][1]) || ybot < ymin || V[top][1] > ymax) {
        g_lastpoly = s0;
        return 1;
    }
    if (cockpit) {
        pc = dos_cockpit_depth(v0->cockpit_rank);
    } else if (v0->ranked_depth >= -1.0f) {
        pc = v0->ranked_depth;
    } else if (flat >= 0 && clipped && v0->dkey > 0.0f) {
        int key = 0;
        for (i = 0; i < m; i++) if (depth[i] > key) key = depth[i];
        pc = G.F.u_dos_depth[0] + G.F.u_dos_depth[1] / (float)key;
    } else {   /* the depth plane from the vertex stage's corners */
        float X[DOS_SPAN_CORNERS], Y[DOS_SPAN_CORNERS], Z[DOS_SPAN_CORNERS], best = 0;
        int n = 0, a, b, c;
        if (clipped) {
            for (i = 0; i < m; i++) {
                X[n] = 2.0f * ((float)V[i][0] + 0.5f) / G.F.u_vp[0] - 1.0f;
                Y[n] = 1.0f - 2.0f * ((float)V[i][1] + 0.5f) / G.F.u_vp[1];
                Z[n] = 1.0f - 2.0f * (float)near_depth / (float)depth[i];
                n++;
            }
        } else {
            for (i = 0; i < m; i++) {
                int k = I[i] - g_vfirst;
                if (k < 0 || k >= g_vcount || g_vs[k].clip[3] <= 0.0f) continue;
                X[n] = g_vs[k].clip[0] / g_vs[k].clip[3];
                Y[n] = g_vs[k].clip[1] / g_vs[k].clip[3];
                Z[n] = g_vs[k].clip[2] / g_vs[k].clip[3];
                n++;
            }
        }
        if (n == 0) return 0;
        pc = Z[0];
        for (a = 0; a < n; a++)
            for (b = a + 1; b < n; b++)
                for (c = b + 1; c < n; c++) {
                    float d = (X[b] - X[a]) * (Y[c] - Y[a]) - (X[c] - X[a]) * (Y[b] - Y[a]);
                    if (fabsf(d) > best) {
                        best = fabsf(d);
                        pa = ((Z[b] - Z[a]) * (Y[c] - Y[a]) - (Z[c] - Z[a]) * (Y[b] - Y[a])) / d;
                        pb = ((X[b] - X[a]) * (Z[c] - Z[a]) - (X[c] - X[a]) * (Z[b] - Z[a])) / d;
                        pc = Z[a] - pa * X[a] - pb * Y[a];
                    }
                }
    }
    g_lastpoly = s0;
    /* Use the original span origin for shading and dither, even when skipping offscreen rows and runs. */
    const int last_row = ybot < ymax ? ybot : ymax;
    dos_gouraud_edge edges[2];
    dos_gouraud_start(edges, V, CF, m, top, ymin);
    for (y = V[top][1] > ymin ? V[top][1] : ymin; y <= last_row; y++) {
        const dos_gouraud_span span = dos_gouraud_row(edges, V, CF, m, top, last_row, y);
        const int x0 = span.x, w = span.width, st = span.step;
        const int py = ybase - y;
        const float y0n = ((float)py - (float)G.vp[1]) / (float)G.vp[3] * 2.0f - 1.0f, y1n = ((float)(py + 1) - (float)G.vp[1]) / (float)G.vp[3] * 2.0f - 1.0f;
        if (w < 0) continue;
        {   /* pixel pair j (pixels 2j, 2j + 1) shares val = cL + j s: lo = val >> 16 and hi = (val + 0x7fff) >> 16 (lo or lo +
             * 1), hi on the pixels with k + r even = (px + py + B) even: column 1 where x + y + phase is odd, phase = B + 1 */
            const int span_x = vpo_x + x0;
            const int phase = (ybase - V[top][1] - span_x + 1) & 1;
            int n2 = w / 2 + 1;
            int j = 0, j1;
            if (span_x + w < xmin || span_x >= xmax) continue;
            if (span_x < xmin) j = (xmin - span_x) / 2;
            if (n2 > (xmax - span_x + 1) / 2) n2 = (xmax - span_x + 1) / 2;
            while (j < n2) {
                const unsigned val = (unsigned)span.shade + (unsigned)j * (unsigned)st;
                const int lo = (int)((val >> 16) & 0xffu), hi = (int)(((val + 0x7fffu) >> 16) & 0xffu);
                int kend;
                if (st == 0) j1 = n2;
                else {
                    for (j1 = j + 1; j1 < n2; j1++) {
                        const unsigned v2 = (unsigned)span.shade + (unsigned)j1 * (unsigned)st;
                        if ((int)((v2 >> 16) & 0xffu) != lo || (int)(((v2 + 0x7fffu) >> 16) & 0xffu) != hi) break;
                    }
                }
                kend = 2 * j1 - 1 < w ? 2 * j1 - 1 : w;   /* pixels 2j .. kend */
                if (span_x + kend >= xmin) {
                    const float xa = ((float)(span_x + 2 * j) - (float)xmin) / (float)G.vp[2] * 2.0f - 1.0f;
                    const float xb = ((float)(span_x + kend + 1) - (float)xmin) / (float)G.vp[2] * 2.0f - 1.0f;
                    sv q[4];
                    q[0].x = xa; q[0].y = y0n; q[1].x = xb; q[1].y = y0n; q[2].x = xb; q[2].y = y1n; q[3].x = xa; q[3].y = y1n;
                    for (i = 0; i < 4; i++) {
                        q[i].z = pa * q[i].x + pb * q[i].y + pc;
                        if (clipped) q[i].z = fmaxf(-1.0f, fminf(1.0f, q[i].z));
                        q[i].s = 0;
                    }
                    pal_poly(&g_pkey, q, 4, lo, hi != lo, phase);
                }
                j = j1;
            }
        }
    }
    return 1;
}

/* The Classic smooth path lets GL interpolate the palette lookup. All
 * vertices have w=1 here, so the shade stays linear in screen space. */
static void smooth_palette_poly(const gl12_key *key, const sv *poly, int n, float cap)
{
    gl12_vtx verts[3] = {0};
    for (int j = 1; j + 1 < n; j++) {
        const sv *tri[3] = {&poly[0], &poly[j], &poly[j + 1]};
        for (int c = 0; c < 3; c++) {
            const sv *v = tri[c];
            verts[c].p[0] = v->x; verts[c].p[1] = v->y; verts[c].p[2] = v->z; verts[c].p[3] = 1;
            verts[c].c[0] = verts[c].c[1] = verts[c].c[2] = verts[c].c[3] = 1;
            verts[c].t0[0] = ((cap >= 0 ? cap : v->s) + 0.5f) / 256.0f;
            verts[c].t0[3] = 1;
        }
        gl12_batch(key, verts, 3);
    }
}

/* the DOS Gouraud fill of a triangle (world.frag dos_gouraud): the shade c = v + u (L + 1) / 16 at each corner,
 * screen-linear; near-clipped in clip space, then cut along its iso-lines in screen space */
static void dos_gouraud_tri(const wv *v[3], int lev)
{
    const float g = ((float)lev + 1.0f) / 16.0f;
    float P[3][5], Q[6][5];
    int n = 0, i, k;
    sv s[8];
    gl12_key key = g_k;
    for (i = 0; i < 3; i++) { memcpy(P[i], v[i]->clip, 4 * sizeof(float)); P[i][4] = v[i]->uv[1] + v[i]->uv[0] * g; }
    for (i = 0; i < 3; i++) {   /* z + w >= 0 */
        const float *a = P[i], *b = P[(i + 1) % 3];
        float da = a[2] + a[3], db = b[2] + b[3];
        if (da >= 0) memcpy(Q[n++], a, sizeof Q[0]);
        if ((da >= 0) != (db >= 0)) { float t = da / (da - db); for (k = 0; k < 5; k++) Q[n][k] = a[k] + (b[k] - a[k]) * t; n++; }
    }
    if (n < 3) return;
    for (i = 0; i < n; i++) {
        float w = Q[i][3];
        if (w <= 1e-9f) return;   /* (behind the eye after all) */
        s[i].x = Q[i][0] / w; s[i].y = Q[i][1] / w; s[i].z = Q[i][2] / w; s[i].s = Q[i][4];
    }
    /* A fallback polygon fully outside one viewport edge cannot emit a visible shade band. */
    for (k = 0; k < 4; k++) {
        for (i = 0; i < n; i++) {
            const float coord = k < 2 ? s[i].x : s[i].y;
            if (!(k & 1 ? coord > 1.0f : coord < -1.0f)) break;
        }
        if (i == n) return;
    }
    key.tex = 0;
    if (G.F.u_dos_smooth) {   /* e = clamp(c + 0.25, the polygon's shades) */
        float cmax = -1e30f;
        sv a[24], b[24];
        int na, nb;
        for (i = 0; i < 3; i++) { float c = v[i]->uv[1] + v[i]->uv[0] * g; if (c > cmax) cmax = c; }
        for (i = 0; i < n; i++) s[i].s += 0.25f;
        na = clip_s(s, n, a, cmax, 0);
        nb = clip_s(s, n, b, cmax, 1);
        if (!g12_exact_spans && g_pal_ok) {
            smooth_palette_poly(&g_pkey, a, na, -1);
            smooth_palette_poly(&g_pkey, b, nb, floorf(cmax));
        } else {
            if (na >= 3) blend_fill(&key, a, na);
            if (nb >= 3) { float col[4]; dos_colour(floorf(cmax), col); emit_poly(&key, b, nb, col, 0); }
        }
        return;
    }
    if (!g12_exact_spans) {
        dither_fill(&key, s, n, 0, 1, 1 << 20);
        return;
    }
    if (v[0]->screen_dither) {
        for (i = 0; i < n; i++) s[i].s += 0.5f;
        dither_fill(&key, s, n, 0, 0, 1 << 20);
        return;
    }
    {   /* the checker's phase: pixel k of the DOS span (from its left end x0) on DOS row r of the polygon (from its top
         * vertex) takes n + 1 when k + r is even (world.frag dos_gouraud). In window terms k + r = px + py + B(row), B =
         * -vpo.x - x0(row) + vp_h - 1 + vpo.y - ytop (mod 2): the polygon's DOS vertices (0x3dfb7) and its left chain
         * walked as 0x59e77 does (dos_gchain) give x0 per row - row bands of one phase, each its own stipple */
        int s0 = v[0]->texsel - 1, top = 0, ybot, m = 0, t, B, y, ok = s0 >= 0 && g_sb != NULL;
        const int vpo_x = (int)G.F.u_vpo[0], vpo_y = (int)G.F.u_vpo[1], vph = (int)G.F.u_vp[1];
        int V[20][2], CF[20];
        for (t = 0; t < 16 && ok; t++) {
            int b = s0 + 3 * t, c, c0 = t == 0 ? 0 : 1, last = (dos_ebits(b) & 2) != 0;
            for (c = c0; c < (last ? 3 : 2) && m < 18; c++) {
                float w3[3], q4[4], cl[4];
                dos_vpos(b + c, w3);
                q4[0] = w3[0]; q4[1] = w3[1]; q4[2] = w3[2]; q4[3] = 1.0f;
                mat4v(G.F.u_mvp, q4, cl);
                if (cl[2] + cl[3] < 0.0f) ok = 0;   /* (near-clipped: one phase, from the top vertex) */
                dos_scr(w3, V[m]);
                CF[m] = 0;
                m++;
            }
            if (last) break;
        }
        (void)CF;
        g_nstrip = 0;
        for (i = 0; i < n; i++) s[i].s += 0.5f;   /* the chains start at c + 0x8000 */
        if (m < 3) { dither_fill(&key, s, n, 0, 1, 1 << 20); return; }
        ybot = V[0][1];
        for (i = 0; i < m; i++) { if (V[i][1] <= V[top][1]) top = i; if (V[i][1] > ybot) ybot = V[i][1]; }   /* 0x59f58: the last of the least y */
        if (!ok || ybot - V[top][1] > 1000) {
            B = -vpo_x - V[top][0] + vph - 1 + vpo_y - V[top][1];
            dither_fill(&key, s, n, 0, (B & 1) == 0, 1 << 20);
            return;
        }
        for (y = V[top][1]; y <= ybot; y++) {
            int e[2], d, x0;
            for (d = 0; d < 2; d++) {   /* the backward (dir -1) and forward chains at row y: x in 16.16 */
                const int dir = d ? 1 : -1;
                int a = top, b2 = (a + dir + m) % m, r0 = V[top][1], cnt, yq, g;
                for (g = 0; g < 20 && V[b2][1] == V[a][1] && b2 != top; g++) { a = b2; b2 = (a + dir + m) % m; }
                cnt = V[b2][1] - V[a][1]; yq = y == ybot && y > r0 ? y - 1 : y;
                for (g = 0; g < 20 && yq >= r0 + cnt && b2 != top; g++) { r0 += cnt; a = b2; b2 = (a + dir + m) % m; cnt = V[b2][1] - V[a][1]; if (cnt == 0) cnt = 1; }
                if (cnt == 0) cnt = 1;
                e[d] = (int)((unsigned)(V[a][0] * 65536 + 0x8000) + (unsigned)(y - r0) * (unsigned)dos_idiv((V[b2][0] - V[a][0]) * 65536, cnt));
            }
            x0 = (e[0] < e[1] ? e[0] : e[1]) >> 16;   /* 0x5a1d5: the smaller */
            B = -vpo_x - x0 + vph - 1 + vpo_y - V[top][1];
            {   /* DOS row y = window row vph - 1 - y + vpo.y: its band in NDC (G.vp: the draw's viewport) */
                const int py = vph - 1 - y + vpo_y;
                const float lo = ((float)py - (float)G.vp[1]) / (float)G.vp[3] * 2.0f - 1.0f, hi = ((float)(py + 1) - (float)G.vp[1]) / (float)G.vp[3] * 2.0f - 1.0f;
                const int ev = (B & 1) == 0;
                if (g_nstrip > 0 && g_strip[g_nstrip - 1].even == ev && g_strip[g_nstrip - 1].y0 == hi) g_strip[g_nstrip - 1].y0 = lo;   /* (rows go down) */
                else if (g_nstrip < (int)(sizeof g_strip / sizeof *g_strip)) { g_strip[g_nstrip].y0 = lo; g_strip[g_nstrip].y1 = hi; g_strip[g_nstrip].even = ev; g_nstrip++; }
            }
        }
        {   /* bottom up, as dither_fill clips them */
            int q;
            for (q = 0; q < g_nstrip / 2; q++) { dstrip tq = g_strip[q]; g_strip[q] = g_strip[g_nstrip - 1 - q]; g_strip[g_nstrip - 1 - q] = tq; }
        }
        dither_fill(&key, s, n, 0, 1, 1 << 20);
        g_nstrip = 0;
    }
}

/* a DOS flat-coloured triangle (kinds 0 and 1): palette index idx, through the palette-pair texture (one batch with the
 * Gouraud runs), else as a vertex colour */
static void dos_flat(const wv *v[3], int idx)
{
    const rb_world_frame *F = &G.F;
    const int w = (int)F->u_vp[0], h = (int)F->u_vp[1];
    if (g12_exact_spans && F->u_dos_near > 0 && !F->u_dos_smooth && !G.D.u_unlit && !v[0]->sphere_culled &&
        ((w == 320 && h == 200) || (w == 640 && h == 480) || (w == 1024 && h == 768)) &&
        dos_palette_spans(v[0], 0, idx)) return;
    gl12_vtx o[3];
    float cc[4];
    int i;
    gl12_key k = g_k;
    if (g_pal_ok) {
        const float tt = ((float)(idx < 0 ? 0 : idx > 255 ? 255 : idx) + 0.5f) / 256.0f;
        static const float wh[4] = {1, 1, 1, 1};
        for (i = 0; i < 3; i++) {
            out_vtx(&o[i], v[i], wh);
            o[i].t0[0] = g_pkey.var == GV_DOSSMOOTH ? tt : 0.25f;
            o[i].t0[1] = g_pkey.var == GV_DOSSMOOTH ? 0.0f : tt;
        }
        gl12_batch(&g_pkey, o, 3);
        return;
    }
    dos_colour((float)idx, cc);
    k.tex = 0;
    for (i = 0; i < 3; i++) out_vtx(&o[i], v[i], cc);
    gl12_batch(&k, o, 3);
}

/* The DOS texture mappers share the edge walk. Types 5 and 6 clip the
 * polygon to the viewport first (0x7496c). Type 7 clips each span (0x5b549). */
typedef struct {
    int x, y;
    int64_t attr[3];
    double depth;
} dos_tex_point;

static dos_tex_point dos_tex_vertex(const dos_outer_corner *corner, double depth, int affine)
{
    dos_tex_point v = {corner->screen[0], corner->screen[1],
                       {corner->raw[0], corner->raw[1], corner->camera[2]}, depth};
    if (!affine) {
        /* MW2.EXE 0x3bdd7 uses the active camera's 16.16 zoom times half-width. */
        v.attr[2] = ((int64_t)G.F.u_dos_tex_scale << 16) / corner->camera[2];
        for (int k = 0; k < 2; k++)
            v.attr[k] = (corner->raw[k] * v.attr[2] + (INT64_C(1) << 29)) >> 30;
    }
    return v;
}

static int dos_tex_axis(const dos_tex_point *v, int axis)
{
    return axis ? v->y : v->x;
}

static dos_tex_point dos_tex_crossing(dos_tex_point a, dos_tex_point b, int axis, int limit)
{
    /* The viewport clipper rounds the edge fraction and interpolates from
     * the current vertex back to the previous one (MW2.EXE 0x7496c). */
    const int64_t one = INT64_C(1) << 30;
    const int span = abs(dos_tex_axis(&a, axis) - dos_tex_axis(&b, axis));
    const int64_t weight = (abs(limit - dos_tex_axis(&b, axis)) * one + span / 2) / span;
    dos_tex_point v;
    v.x = b.x + (int)(((a.x - b.x) * weight + (one >> 1)) >> 30);
    v.y = b.y + (int)(((a.y - b.y) * weight + (one >> 1)) >> 30);
    v.depth = b.depth + (a.depth - b.depth) * (double)weight / (double)one;
    for (int k = 0; k < 3; k++)
        v.attr[k] = b.attr[k] + (((a.attr[k] - b.attr[k]) * weight + (one >> 1)) >> 30);
    return v;
}

static int dos_tex_clip(const dos_tex_point *v, int n, dos_tex_point *out, int axis, int limit, int dir)
{
    int count = 0;
    dos_tex_point prev = v[n - 1];
    int prev_in = (dos_tex_axis(&prev, axis) - limit) * dir >= 0;
    for (int i = 0; i < n; i++) {
        const int in = (dos_tex_axis(&v[i], axis) - limit) * dir >= 0;
        if (count + (in != prev_in) + in > 24) return -1;
        if (in != prev_in) out[count++] = dos_tex_crossing(prev, v[i], axis, limit);
        if (in) out[count++] = v[i];
        prev = v[i];
        prev_in = in;
    }
    return count;
}

typedef struct {
    int y0, y1, direction;
    dos_tex_point start, slope;
} dos_tex_edge;

static dos_tex_point dos_tex_row(const dos_tex_edge *edge, int y)
{
    const int elapsed = y - edge->y0;
    dos_tex_point point = edge->start;
    point.x += edge->slope.x * elapsed;
    point.depth += edge->slope.depth * elapsed;
    for (int k = 0; k < 3; k++) point.attr[k] += edge->slope.attr[k] * elapsed;
    return point;
}

/* The DOS texture mappers walk in both directions from the last top corner.
 * The first edges skip horizontal segments. Later ones consume a row (0x666e5). */
static void dos_texture_edges(const dos_tex_point *v, int n, int bottom, dos_tex_edge edges[24])
{
    int top = 0;
    for (int i = 1; i < n; i++)
        if (v[i].y <= v[top].y) top = i;
    for (int direction = -1; direction <= 1; direction += 2) {
        int index = top, row = v[top].y, first = 1;
        for (int i = 0; i < n && row < bottom; i++) {
            const int next = (index + n + direction) % n;
            const dos_tex_point a = v[index], b = v[next];
            dos_tex_edge *edge = &edges[direction == 1 ? index : next];
            index = next;
            int height = b.y - a.y;
            if (first && (height == 0 || (a.y < 0 && b.y <= 0))) {
                row = b.y;
                continue;
            }
            first = 0;
            if (height == 0) height = 1;
            edge->direction = direction;
            edge->y0 = row;
            edge->y1 = height < 0 ? bottom : row + height;
            edge->start = a;
            edge->start.x = a.x * 65536 + 0x8000;
            edge->slope.x = (b.x - a.x) * 65536 / height;
            edge->slope.depth = (b.depth - a.depth) / (double)height;
            for (int k = 0; k < 3; k++) edge->slope.attr[k] = (b.attr[k] - a.attr[k]) / height;
            row = edge->y1;
        }
    }
}

static int64_t dos_tex_project(const dos_tex_point *v, int k)
{
    return v->attr[k] * (INT64_C(1) << 30) / v->attr[2] + 0x8000;
}

typedef struct {
    double scale[2];
    int64_t period[2];   /* nonzero for repeat axes that had to be padded */
} dos_tex_sampler;

static void dos_tex_line(const gl12_key *key, const dos_tex_sampler *sampler, int x, int y, int width,
                         const int64_t uv[2], const int64_t delta[2], double depth, double d_depth)
{
    for (int done = 0; done < width;) {
        gl12_vtx q[2] = {0};
        int run = width - done;
        int64_t start[2];
        for (int axis = 0; axis < 2; axis++) {
            start[axis] = uv[axis] + done * delta[axis];
            const int64_t period = sampler->period[axis];
            if (!period) continue;
            if (start[axis] < 0 || start[axis] >= period) {
                start[axis] %= period;
                if (start[axis] < 0) start[axis] += period;
            }
            /* Stop at the last pixel in this repeat, preserving the original span step. */
            const int64_t last = start[axis] + (run - 1) * delta[axis];
            if (last >= period) run = (int)((period - 1 - start[axis]) / delta[axis]) + 1;
            else if (last < 0) run = (int)(start[axis] / -delta[axis]) + 1;
        }
        for (int j = 0; j < 2; j++) {
            const int offset = j * run;
            q[j].p[0] = (float)(2 * (x + done + offset) + 1) / G.F.u_vp[0] - 1.0f;
            q[j].p[1] = 1.0f - (float)(2 * y + 1) / G.F.u_vp[1];
            q[j].p[2] = (float)(depth + (done + offset) * d_depth);
            q[j].p[3] = q[j].t0[3] = 1.0f;
            for (int axis = 0; axis < 2; axis++) {
                /* Keep exact texel boundaries from rounding down during GL interpolation.
                 * On this grid the next possible sample is at least 1/256 texel away. */
                const int bias = ((start[axis] | delta[axis]) & 255) == 0 ? 8 : 0;
                q[j].t0[axis] = (float)((start[axis] + offset * delta[axis] + bias) * sampler->scale[axis]);
            }
            q[j].c[0] = q[j].c[1] = q[j].c[2] = q[j].c[3] = 1.0f;
        }
        gl12_batch(key, q, 2);
        done += run;
    }
}

static void dos_affine_tex_line(const gl12_key *key, const dos_tex_sampler *sampler, int x, int y, int width,
                                const int64_t uv[2], const int64_t delta[2], double depth, double d_depth)
{
    /* A constant axis, such as a billboard row's V, can use the same
     * texel centre for the entire span. */
    const int64_t origin[2] = {delta[0] ? uv[0] : uv[0] - ((unsigned)uv[0] & 0xffffu) + 32768,
                               delta[1] ? uv[1] : uv[1] - ((unsigned)uv[1] & 0xffffu) + 32768};
    if (!delta[0] && !delta[1]) {
        dos_tex_line(key, sampler, x, y, width, origin, delta, depth, d_depth);
        return;
    }
    int start = 0;
    for (int i = 0; i < width; ++i) {
        const int64_t u = origin[0] + i * delta[0], v = origin[1] + i * delta[1];
        const unsigned uf = (unsigned)u & 0xffffu, vf = (unsigned)v & 0xffffu;
        if ((uf >= 16 && uf < 65520) && (vf >= 16 && vf < 65520)) continue;

        if (i > start) {
            const int64_t first[2] = {origin[0] + start * delta[0], origin[1] + start * delta[1]};
            dos_tex_line(key, sampler, x + start, y, i - start, first, delta,
                         depth + start * d_depth, d_depth);
        }

        /* The affine mapper samples the texel's integer part. Use its centre
         * where GL's interpolator could round the fixed-point fraction across
         * the boundary, including exact integer samples. */
        const int64_t centre[2] = {u - uf + 32768, v - vf + 32768}, zero[2] = {0, 0};
        dos_tex_line(key, sampler, x + i, y, 1, centre, zero, depth + i * d_depth, d_depth);
        start = i + 1;
    }
    if (start < width) {
        const int64_t first[2] = {origin[0] + start * delta[0], origin[1] + start * delta[1]};
        dos_tex_line(key, sampler, x + start, y, width - start, first, delta,
                     depth + start * d_depth, d_depth);
    }
}

static int g_tex_span_begin, g_tex_span_end;

static int dos_billboard_points(int i, dos_tex_point *out, const wv *vertices)
{
    /* MW2.EXE 0x3b990 constructs the sprite from the two projected endpoints. */
    float p[2][3];
    int camera[2][3], xy[2][2];
    dos_vpos(i, p[1]);
    for (int axis = 0; axis < 3; axis++) p[0][axis] = dos_vf(i, 3 + axis);
    for (int j = 0; j < 2; j++) {
        dos_camera_point(p[j], camera[j]);
        if (camera[j][2] < G.F.u_dos_near) return 0;
        dos_screen_point(camera[j], xy[j]);
    }
    const int dx = (xy[1][0] - xy[0][0]) >> 1, dy = (xy[1][1] - xy[0][1]) >> 1;
    const int64_t u = ((int64_t)G.D.u_texsize[0] - 1) << 16;
    const int64_t v = ((int64_t)G.D.u_texsize[1] - 1) << 16;
    const float ranked = vertices[0].ranked_depth;
    const float top = ranked >= -1.0f ? ranked : vertices[0].clip[2];
    const float foot = ranked >= -1.0f ? ranked : vertices[2].clip[2];
    out[0] = (dos_tex_point){xy[0][0] - dy, xy[0][1] + dx, {0, 0, camera[0][2]}, top};
    out[1] = (dos_tex_point){xy[0][0] + dy, xy[0][1] - dx, {u, 0, camera[0][2]}, top};
    out[2] = (dos_tex_point){xy[1][0] + dy, xy[1][1] - dx, {u, v, camera[1][2]}, foot};
    out[3] = (dos_tex_point){xy[1][0] - dy, xy[1][1] + dx, {0, v, camera[1][2]}, foot};
    return 4;
}

/* Project the fan after clipping its original edges against the near plane. */
static int dos_texture_points(dos_tex_point *out, const int *vertices, int n, int affine, float ranked)
{
    const int near_depth = G.F.u_dos_near;
    int camera[18][3];
    int uv[18][2];
    double depth[18];
    dos_outer_corner wide[DOS_SPAN_CORNERS];
    double projected_depth[DOS_SPAN_CORNERS];
    for (int j = 0; j < n; j++) {
        float wp[3];
        dos_vpos(vertices[j], wp);
        dos_camera_point(wp, camera[j]);
        const float *clip = g_vs[vertices[j] - g_vfirst].clip;
        depth[j] = ranked >= -1.0f ? ranked : clip[3] > 0.0f ? (double)clip[2] / (double)clip[3] : -1.0;
        for (int k = 0; k < 2; k++) {
            float coordinate = dos_vf(vertices[j], 6 + k);
            if (coordinate < 0.0f || coordinate > 8191.0f) return 0;
            uv[j][k] = (int)round((double)coordinate * 65536.0);
        }
    }
    int count = 0;
    for (int j = 0; j <= n; j++) {
        const int a = (j + n - 1) % n, b = j % n;
        const int behind_a = camera[a][2] < near_depth, behind_b = camera[b][2] < near_depth;
        if (j > 0 && behind_a != behind_b) {
            const int lo = behind_a ? a : b, hi = behind_a ? b : a;
            const int64_t range = (int64_t)camera[hi][2] - camera[lo][2];
            const int64_t step = (int64_t)near_depth - camera[lo][2];
            if (count >= DOS_SPAN_CORNERS) return 0;
            dos_outer_corner *corner = &wide[count];
            corner->camera[2] = near_depth;
            for (int k = 0; k < 2; k++)
                corner->camera[k] = camera[lo][k] + (int)(((int64_t)camera[hi][k] - camera[lo][k]) * step / range);
            for (int k = 0; k < 2; k++)
                corner->raw[k] = uv[lo][k] + (int)(((int64_t)uv[hi][k] - uv[lo][k]) * step / range);
            dos_screen_point(corner->camera, corner->screen);
            projected_depth[count++] = -1.0f;
        }
        if (j < n && !behind_b) {
            if (count >= DOS_SPAN_CORNERS) return 0;
            dos_outer_corner *corner = &wide[count];
            memcpy(corner->camera, camera[b], sizeof corner->camera);
            memcpy(corner->raw, uv[b], sizeof corner->raw);
            dos_screen_point(corner->camera, corner->screen);
            projected_depth[count++] = depth[b];
        }
    }
    int outer_clip = 0;
    for (int i = 0; i < count; i++) outer_clip |= dos_outside_raster(wide[i].screen);
    if (outer_clip) count = dos_outer_clip(wide, count);
    for (int i = 0; i < count; i++) {
        if (wide[i].camera[2] <= 0) return 0;
        const double z = outer_clip ? (ranked >= -1.0f ? ranked :
                         G.F.u_dos_depth[0] + (double)G.F.u_dos_depth[1] / wide[i].camera[2]) : projected_depth[i];
        out[i] = dos_tex_vertex(&wide[i], z, affine);
    }
    return count;
}

static int dos_textured_spans(const wv *v0, gl12_key key, int material)
{
    const rb_world_frame *F = &G.F;
    const int affine = material != 5;
    key.line_width = 1;
    const int w = (int)F->u_vp[0], h = (int)F->u_vp[1];
    if (!((w == 320 && h == 200) || (w == 640 && h == 480) || (w == 1024 && h == 768)) ||
        F->u_dos_near < (affine ? 1 : 321) || !g_sb || v0->sphere_culled) return 0;
    const int i = (int)(v0 - g_vs) + g_vfirst;
    if (i >= g_tex_span_begin && i < g_tex_span_end) return 1;
    if (i < g_vfirst || i + 2 >= g_vfirst + g_vcount || (dos_ebits(i) & 4) == 0) return 0;
    int vertices[18] = {i};
    int n = 1, next = i;
    for (; next + 2 < g_vfirst + g_vcount && n < 17; next += 3) {
        vertices[n++] = next + 1;
        if ((dos_ebits(next) & 2) != 0) {
            vertices[n++] = next + 2;
            break;
        }
    }
    if (n < 3 || next + 2 >= g_vfirst + g_vcount || (dos_ebits(next) & 2) == 0) return 0;
    dos_tex_sampler sampler = {{1.0 / (65536.0 * G.D.u_texsize[0]), 1.0 / (65536.0 * G.D.u_texsize[1])}, {0, 0}};
    const gl12_tex *texture = gl12_T(key.tex);
    if (!g12_npot && texture && texture->w == G.D.u_texsize[0] && texture->h == G.D.u_texsize[1] &&
        texture->w <= g12_maxtex && texture->h <= g12_maxtex) {
        const int size[2] = {texture->w, texture->h};
        const int wrap[2] = {texture->ws, texture->wt};
        for (int axis = 0; axis < 2; axis++) {
            const int padded = gl12_exact_extent(size[axis]);
            if (padded == size[axis]) continue;
            key.var = GV_DOS_PAD;
            sampler.scale[axis] = 1.0 / (65536.0 * padded);
            if (wrap[axis] == RB_REPEAT) sampler.period[axis] = (int64_t)size[axis] * 65536;
        }
    }
    dos_tex_point planes[2][24];
    int active = 0, top = INT_MAX, bottom = INT_MIN;
    n = v0->bb ? dos_billboard_points(i, planes[active], v0) :
                 dos_texture_points(planes[active], vertices, n, affine, v0->ranked_depth);
    if (n < 3) return 0;
    for (int j = 0; j < n; j++) {
        const dos_tex_point *point = &planes[active][j];
        if (dos_outside_raster((int[2]){point->x, point->y})) return 0;
    }
    const int limits[4] = {0, 0, w - 1, h - 1};
    if (material != 7) {
        /* MW2.EXE 0x7496c clips right, top, left, then bottom. */
        static const int order[] = {2, 1, 0, 3};
        for (int i = 0; i < 4; i++) {
            const int p = order[i];
            n = dos_tex_clip(planes[active], n, planes[active ^ 1], p & 1, limits[p], p < 2 ? 1 : -1);
            if (n < 3) return 0;
            active ^= 1;
        }
    }
    g_tex_span_begin = i + 3;
    g_tex_span_end = next + 3;
    const dos_tex_point *v = planes[active];
    for (int j = 0; j < n; j++) {
        if (v[j].y < top) top = v[j].y;
        if (v[j].y > bottom) bottom = v[j].y;
    }
    dos_tex_edge edges[24];
    const int first_row = top < 0 ? 0 : top;
    const int last_row = bottom < h ? bottom : h - 1;
    memset(edges, 0, (size_t)n * sizeof *edges);
    dos_texture_edges(v, n, bottom, edges);
    const int last_edge_row = material == 7 && last_row > first_row ? last_row : bottom;
    for (int y = first_row; y <= last_row; y++) {
        const int choose_y = y == last_edge_row ? y - 1 : y;
        dos_tex_point edge[2];
        int direction[2], count = 0;
        for (int j = 0; j < n && count < 2; j++) {
            const dos_tex_edge *e = &edges[j];
            if (choose_y >= e->y0 && choose_y < e->y1) {
                direction[count] = e->direction;
                edge[count++] = dos_tex_row(e, y);
            }
        }
        if (count < 2) continue;
        const int swap = edge[0].x > edge[1].x || (edge[0].x == edge[1].x && direction[0] < direction[1]);
        dos_tex_point l = edge[swap];
        const dos_tex_point r = edge[!swap];
        const int x0 = l.x >> 16, width = (r.x >> 16) - x0 + 1;
        if (x0 >= w || x0 + width <= 0 || width <= 0 || l.attr[2] <= 0 || r.attr[2] <= 0) continue;
        const double d_depth = (r.depth - l.depth) / (double)width;
        if (affine) {
            int64_t uv[2], delta[2];
            const int skip = x0 < 0 ? -x0 : 0;
            const int end = x0 + width > w ? w - x0 : width;
            const int divisor = material == 7 && width > 1 ? width - 1 : width;
            for (int k = 0; k < 2; k++) {
                delta[k] = (r.attr[k] - l.attr[k]) / divisor;
                uv[k] = l.attr[k] + 0x8000 + skip * delta[k];
            }
            dos_affine_tex_line(&key, &sampler, x0 + skip, y, end - skip, uv, delta,
                                l.depth + skip * d_depth, d_depth);
            continue;
        }
        int64_t d_attr[3], uv[2] = {dos_tex_project(&l, 0), dos_tex_project(&l, 1)};
        for (int k = 0; k < 3; k++) d_attr[k] = (r.attr[k] - l.attr[k]) / width * 16;
        for (int start = 0; start < width; start += 16) {
            const int run = width - start < 16 ? width - start : 16;
            for (int k = 0; k < 3; k++) l.attr[k] += d_attr[k];
            int64_t delta[2];
            for (int k = 0; k < 2; k++) {
                delta[k] = run == 16 ? (dos_tex_project(&l, k) - uv[k]) >> 4 :
                           (dos_tex_project(&r, k) - uv[k]) / run;
            }
            dos_tex_line(&key, &sampler, x0 + start, y, run, uv, delta, l.depth + start * d_depth, d_depth);
            for (int k = 0; k < 2; k++) uv[k] += run * delta[k];
        }
    }
    return 1;
}

static void world_tri(const wv *v0, const wv *v1, const wv *v2)
{
    const rb_world_frame *F = &G.F;
    const rb_world_draw *D = &G.D;
    const wv *v[3] = {v0, v1, v2}, *fl = v0;   /* fl: the provoking vertex (the flat outputs) */
    gl12_vtx o[3];
    float col[3][4];
    int i, c;
    gl12_key k = g_k;
    if (fl->dos_far) return;
#ifdef MW2_CLASSIC_MAC
    /* Reject invisible triangles before CPU lighting and texture setup. The
     * exact DOS span path works on the entire fan and needs its first corner. */
    if ((!g12_exact_spans || F->u_dos == 0) && D->u_wire[3] <= 0.0f) {
        for (int axis = 0; axis < 3; axis++) {
            const float a = v0->clip[axis], b = v1->clip[axis], c = v2->clip[axis];
            if ((a > v0->clip[3] && b > v1->clip[3] && c > v2->clip[3]) ||
                (a < -v0->clip[3] && b < -v1->clip[3] && c < -v2->clip[3])) return;
        }
    }
#endif
    if (D->u_wire[3] > 0.0f) {   /* the wireframe: the inside black, the polygon's own edges in the layer's colour */
        float black[4] = {0, 0, 0, 1};
        int wc = (fl->emask >> 3) & 7;
        float ec[4] = {D->u_wire[0], D->u_wire[1], D->u_wire[2], 1.0f};
        if (D->u_wire[3] == 2.0f) {
            static const int index[] = {0, 7, 11, 3, 8};
            dos_colour(0.0f, black);
            if (wc >= 1 && wc <= 4) dos_colour((float)index[wc], ec);
        }
        else if (wc == 1) { ec[0] = 0.0f; ec[1] = 48.0f / 255.0f; ec[2] = 212.0f / 255.0f; }
        else if (wc == 2) { ec[0] = 252.0f / 255.0f; ec[1] = 24.0f / 255.0f; ec[2] = 24.0f / 255.0f; }
        else if (wc == 3) { ec[0] = 252.0f / 255.0f; ec[1] = 204.0f / 255.0f; ec[2] = 0.0f; }
        else if (wc == 4) { ec[0] = 60.0f / 255.0f; ec[1] = 0.0f; ec[2] = 0.0f; }
        k.tex = 0; k.offset_fill = 1;
        for (i = 0; i < 3; i++) out_vtx(&o[i], v[i], black);
        gl12_batch(&k, o, 3);
        if (v0->clip[3] > 1e-6f && v1->clip[3] > 1e-6f && v2->clip[3] > 1e-6f && v0->clip[2] >= -v0->clip[3] && v1->clip[2] >= -v1->clip[3] && v2->clip[2] >= -v2->clip[3]) {
            /* the shader's edge pixels: inside the triangle, bary / fwidth(bary) <= 1 - within |n.x| + |n.y| pixels of the
             * edge (n its unit normal on screen): that band of the triangle, cut in screen space (its depth screen-linear) */
            const float hx = 0.5f * (float)G.vp[2], hy = 0.5f * (float)G.vp[3];
            sv T[3], A[8];
            int e;
            for (i = 0; i < 3; i++) { T[i].x = v[i]->clip[0] / v[i]->clip[3] * hx; T[i].y = v[i]->clip[1] / v[i]->clip[3] * hy; T[i].z = v[i]->clip[2] / v[i]->clip[3]; }
            for (e = 0; e < 3; e++) {
                const int a = e == 0 ? 1 : 0, b = e == 2 ? 1 : 2;   /* bit e: the edge opposite corner e */
                float nx = T[b].y - T[a].y, ny = T[a].x - T[b].x, nl = sqrtf(nx * nx + ny * ny), side, lim;
                int m, q;
                if (!(fl->emask & (1 << e)) || nl < 1e-6f) continue;
                nx /= nl; ny /= nl;
                side = (T[e].x - T[a].x) * nx + (T[e].y - T[a].y) * ny;
                if (side < 0) { nx = -nx; ny = -ny; side = -side; }
                lim = fabsf(nx) + fabsf(ny);
                for (q = 0; q < 3; q++) T[q].s = (T[q].x - T[a].x) * nx + (T[q].y - T[a].y) * ny;
                m = clip_s(T, 3, A, lim, 0);
                if (m < 3) continue;
                for (q = 0; q < m; q++) { A[q].x /= hx; A[q].y /= hy; }
                emit_poly(&g_ekey, A, m, ec, 0);
            }
            return;
        }
        if (fl->emask & 1) put_line(&o[1], &o[2], ec);
        if (fl->emask & 2) put_line(&o[0], &o[2], ec);
        if (fl->emask & 4) put_line(&o[0], &o[1], ec);
        return;
    }
    if (D->u_shadow) {
        static const float sh[4] = {0, 0, 0, 0.45f};
        k.tex = 0;
        for (i = 0; i < 3; i++) out_vtx(&o[i], v[i], sh);
        gl12_batch(&k, o, 3);
        return;
    }
    if (F->u_dos != 0 && G.prog == RB_PROG_WORLD_DOS) {   /* the DOS edition (world.frag) */
        int kind = (int)(fl->color[0] + 0.5f);
        float base = floorf(fl->color[1] + 0.5f), Cc = floorf(fl->color[2] + 0.5f);
        const int texture_flags = -fl->texsel;
        const int texture_off = kind == 2 && fl->texsel < 0 && (texture_flags & F->u_notex & 3);
        wv flat;
        if (texture_off) {
            /* 0x38d73 converts the textured material to its palette ramp. */
            kind = 1;
            Cc = (texture_flags & 16) ? 160.0f : 208.0f;
            const int vertex = (int)(fl - g_vs) + g_vfirst;
            int first = vertex - vertex % 3;
            while (first > g_vfirst && vertex - first < 3 * (WTB_MAX_POLY_VERTS - 2) &&
                   (dos_ebits(first) & 4) == 0)
                first -= 3;
            flat = *fl;
            flat.texsel = first >= g_vfirst && (dos_ebits(first) & 4) ? first + 1 : 0;
            v[0] = &flat;
        }
        float n[3], ctr[3], wc[3], nl, nf[3], f, lev;
        if (fl->cockpit_rank == -1) return;
        if (kind == 4) {   /* a billboard's texel indices as they are */
            static const float wh[4] = {1, 1, 1, 1};
            if (!g_tex_ok) return;
            k.var = GV_DOS; k.param = 15; k.alpha_func = GL_GEQUAL; k.alpha_ref = 0.5f;
            if (g12_exact_spans && !D->u_unlit && dos_textured_spans(v0, k, 7)) return;
            for (i = 0; i < 3; i++) { out_vtx(&o[i], v[i], wh); o[i].t0[0] = v[i]->uv[0] / D->u_texsize[0]; o[i].t0[1] = v[i]->uv[1] / D->u_texsize[1]; }
            gl12_batch(&k, o, 3);
            return;
        }
        for (c = 0; c < 3; c++) {
            n[c] = (v0->normal[c] + v1->normal[c] + v2->normal[c]) / 3.0f;
            ctr[c] = (v0->viewpos[c] + v1->viewpos[c] + v2->viewpos[c]) / 3.0f;
            wc[c] = (v0->world[c] + v1->world[c] + v2->world[c]) / 3.0f;
        }
        nl = len3(n);
        for (c = 0; c < 3; c++) nf[c] = nl > 0 ? -n[c] / nl : 0.0f;
        if (nl > 0) {   /* one-sided: (viewpos) . (view's 3 x 3 x nf) >= 0 not drawn */
            const float *m = F->u_view;
            float vn[3];
            for (c = 0; c < 3; c++) vn[c] = m[c] * nf[0] + m[4 + c] * nf[1] + m[8 + c] * nf[2];
            if (dot3(ctr, vn) >= 0.0f) return;
        }
        if (kind == 0) { dos_flat(v, (int)base); return; }
        f = 127.0f;
        if (nl > 0.0f) {
            if (g12_exact_spans && v0->cockpit_rank >= 0) {
                f = (float)v0->cockpit_light;
            } else if (g12_exact_spans && kind >= 1 && kind <= 3 && !F->u_dos_smooth && F->u_dos_near > 0) {
                float normal[3];
                dos_native_face_normal(n, normal);
                f = (float)dos_polygon_light(v0->world, normal, F->u_dos_lpos, F->u_dos_dir);
            } else {
                float light[3];
                for (c = 0; c < 3; c++) light[c] = F->u_dos_lpos[c] - (F->u_dos_dir ? 0.0f : wc[c]);
                const float length = len3(light);
                if (length > 0) for (c = 0; c < 3; c++) light[c] /= length;
                f = truncf(127.0f * dot3(nf, light));
            }
        }
        /* DOS 0x38ee0 truncates the signed light quotient before applying fog. */
        lev = truncf(floorf(Cc / 2.0f) * (floorf(f * (128.0f - F->u_dos_amb) / 128.0f) + F->u_dos_amb) / 1088.0f);
        if (F->u_dos_fogdist != 0.0f)
            lev -= fl->dkey >= 0.0f ? (float)(((int)fl->dkey * 16 / (int)F->u_dos_fogdist) >> 4) : floorf((-ctr[2] > 0 ? -ctr[2] : 0.0f) / F->u_dos_fogdist);
        lev = lev < 0 ? 0 : lev > 15 ? 15 : lev;
        /* DOS 0x38e38-0x38e87: apply the damage nibble after light and fog have selected a level. */
        if (fl->dnib) lev = (float)glr_dos_damage_level((int)lev, fl->dnib, F->u_dsign);
        if (kind == 1) { dos_flat(v, (int)(base + lev)); return; }
        if (kind == 3) { if (G.F.u_dos_smooth || !g12_exact_spans || !dos_palette_spans(v0, (int)lev, -1)) dos_gouraud_tri(v, (int)lev); return; }
        {
            static const float wh[4] = {1, 1, 1, 1};
            if (!g_tex_ok) return;
            k.var = GV_DOS; k.param = (int)lev; k.alpha_func = GL_GEQUAL; k.alpha_ref = 0.5f;
            const int affine = fl->texsel < 0 && ((-fl->texsel) & 4);
            const int clipped_affine = fl->texsel < 0 && ((-fl->texsel) & 8);
            const int material = affine ? (clipped_affine ? 6 : 7) : 5;
            if (g12_exact_spans && !D->u_unlit && dos_textured_spans(v0, k, material)) return;
            for (i = 0; i < 3; i++) {
                out_vtx(&o[i], v[i], wh);
                const float q = affine ? o[i].p[3] : 1.0f;
                const float bias = affine ? 0.5f : 0.0f;
                o[i].t0[0] = (v[i]->uv[0] + bias) / D->u_texsize[0] * q;
                o[i].t0[1] = (v[i]->uv[1] + bias) / D->u_texsize[1] * q;
                o[i].t0[3] = q;
            }
            gl12_batch(&k, o, 3);
        }
        return;
    }
    /* the 3D looks */
    if (fl->ticm == 3 && ((-fl->texsel) & F->u_notex) == 0) return;
    {
        int textured = D->u_textured != 0 && D->u_mono[3] <= 0.0f && (fl->texsel >= 0 || ((-fl->texsel) & F->u_notex) == 0) && g_tex_ok;
        int af = F->u_ati != 0 && fl->texsel < 0 ? -fl->texsel : 0, affine = 0, tinted = 0;
        float ds = fl->dnib > 0 ? (F->u_dsign ? 1.0f + (float)fl->dnib / 15.0f : 1.0f - (float)fl->dnib / 15.0f) : 1.0f;
        float pf[3] = {0, 0, 0}, fz[3];
        int pfade = 0;
        if (!textured && F->u_pfade > 0.0f && fl->texsel > 0 && fl->bb == 0) {   /* toward the fade's palette */
            int w = 0, h = 0, ix = fl->texsel - 1;
            const uint8_t *pt = gl12_tex_texels(G.tex[2], &w, &h);
            if (pt && ix < w) { for (c = 0; c < 3; c++) pf[c] = pt[(size_t)ix * 4 + (size_t)c] / 255.0f; pfade = 1; }
        }
        if (textured) {
            affine = ((F->u_ati & 1) && (af & 4)) || ((F->u_ati & 2) && (af & 16));
            k.var = D->u_blend == 2 ? GV_ASQ : D->u_blend == 3 ? GV_OPAQUE : GV_PLAIN;
            if (D->u_blend == 3) k.alpha_func = 0;
            else if (D->u_blend != 0) { k.alpha_func = D->u_blend == 2 ? GL_GREATER : GL_GREATER; k.alpha_ref = D->u_blend == 2 ? 0.0f : 1.5f / 255.0f * D->u_alpha; }
            else if ((af & 8) && (F->u_ati & 4)) k.alpha_func = 0;
            else { k.alpha_func = GL_GEQUAL; k.alpha_ref = 0.5f * D->u_alpha; }
            tinted = D->u_tinton != 0;
        } else k.tex = 0;
        for (i = 0; i < 3; i++) {
            const wv *s = v[i];
            float base[3], lit[3], n = len3(s->normal), L[3], diff;
            if (D->u_mono[3] > 1.5f) memcpy(base, s->color, sizeof base);
            else if (D->u_mono[3] > 0.0f) memcpy(base, D->u_mono, sizeof base);
            else if (fl->ticm >= 2) memcpy(base, s->tic, sizeof base);
            else memcpy(base, s->color, sizeof base);
            if (textured) memcpy(base, D->u_tint, sizeof base);   /* (x the texel: GL_MODULATE) */
            else if (pfade) for (c = 0; c < 3; c++) base[c] += (pf[c] - base[c]) * F->u_pfade;
            if (F->u_point) { for (c = 0; c < 3; c++) L[c] = F->u_lpos[c] - s->world[c]; }
            else memcpy(L, F->u_light, sizeof L);
            const float dot_light = dot3(s->normal, L);
            float shade;
            if (F->u_ati & 8) {
                const float ax = fabsf(L[0]), ay = fabsf(L[1]), az = fabsf(L[2]);
                const float largest = fmaxf(ax, fmaxf(ay, az));
                const float len = 0.75f * largest + 0.25f * (ax + ay + az);
                diff = len > 1e-7f ? -dot_light / len : 1.0f;
                shade = fmaxf(F->u_ambient, 5.0f * diff);
            } else {
                const float light_length = F->u_point ? len3(L) : 1.0f;
                diff = n > 0 && light_length > 0 ? dot_light / (n * light_length) : 0.0f;
                diff = F->u_ati & 16 ? fmaxf(-diff, 0.0f) : n > 0 ? fabsf(diff) : 0.5f;
                shade = F->u_ambient + diff;
            }
            if (D->u_unlit || fl->bb || tinted || (fl->tif & 2) || fl->ticm == 3) memcpy(lit, base, sizeof lit);
            else if (D->u_tilit == 1) {
                float tl[3];
                if (fl->ticm == 1) memcpy(tl, s->tic, sizeof tl);
                else {
                    float nn[3];
                    for (c = 0; c < 3; c++) nn[c] = (fl->tif & 1) ? s->normal[c] : n > 0 ? s->normal[c] / n : 0.0f;
                    ti_light(s, fl, nn, tl);
                }
                for (c = 0; c < 3; c++) lit[c] = base[c] * tl[c];
            } else if (D->u_tilit == 2) for (c = 0; c < 3; c++) lit[c] = base[c] * F->u_tignd[c];
            else for (c = 0; c < 3; c++) lit[c] = base[c] * fminf(1.0f, shade * ds);
            for (c = 0; c < 3; c++) col[i][c] = lit[c];
            col[i][3] = D->u_alpha;
            out_vtx(&o[i], s, col[i]);
            fz[i] = -s->viewpos[2];   /* (the view depth, linear in clip space: GL's clipping keeps it so - not clamped; after
                                       * clipping every pixel lies beyond the near plane, so max(z, 1) has no effect) */
            if (textured) {
                float su = s->uv[0] / g_tex_size[0], tv = s->uv[1] / g_tex_size[1], w = s->clip[3];
                if (affine) { o[i].t0[0] = su * w; o[i].t0[1] = tv * w; o[i].t0[3] = w; }
                else { o[i].t0[0] = su; o[i].t0[1] = tv; }
            }
        }
        /* the fog */
        if (F->u_tifog[0] > 0.5f) {   /* Titanium: per vertex, screen-linear (RENDITION), or per pixel from the view depth */
            k.fog = GF_RAMP;
            gl12_fog_table(F->u_fog_color, GF_RAMP);
            if (F->u_tifog[2] <= 0.5f) { tifog_split(&k, o, fz); return; }
            for (i = 0; i < 3; i++) { float w = v[i]->clip[3]; o[i].t1[0] = ramp_s(v[i]->tivf) * w; o[i].t1[3] = w; }
        } else if (F->u_fog_density > 0.0f) {   /* PowerVR: the table at density / z per pixel */
            const float K = F->u_fog_density / 2048.0f;
            k.fog = GF_TABLE;
            gl12_fog_table(F->u_fog_color, GF_TABLE);
            for (i = 0; i < 3; i++) { o[i].t1[0] = K; o[i].t1[3] = fz[i]; }
        }
        if (textured && D->u_mga_lod && g12_lodok) { band_split(&k, o, fz); return; }
        gl12_batch(&k, o, 3);
    }
}

void gl12_world_draw(int first, int count)
{
    static wv *vs;
    static int cap;
    size_t bytes;
    const uint8_t *b;
    int i;
    gl12_tex *t0;
    dos_polygon_depth_cache depth = {0};
    if (count > cap) {
        wv *q = realloc(vs, (size_t)count * sizeof *q);
        if (!q) return;
        vs = q; cap = count;
    }
    /* the bound buffers, vertex `first` of each at its offset */
    b = gl12_buf_ptr(G.vb[0], &bytes);
    g_v0 = b && G.voff[0] + (size_t)first * FPV * 4 <= bytes ? (const float *)(b + G.voff[0]) + (size_t)first * FPV : NULL;
    g_n0 = g_v0 ? (bytes - G.voff[0]) / (FPV * 4) - (size_t)first : 0;
    b = gl12_buf_ptr(G.vb[1], &bytes);
    g_v1 = b && G.voff[1] + (size_t)first * 16 <= bytes ? (const float *)(b + G.voff[1]) + (size_t)first * 4 : NULL;
    g_n1 = g_v1 ? (bytes - G.voff[1]) / 16 - (size_t)first : 0;
    b = gl12_buf_ptr(G.vb[2], &bytes);
    g_v2 = b && G.voff[2] + (size_t)first * 16 <= bytes ? (const float *)(b + G.voff[2]) + (size_t)first * 4 : NULL;
    g_n2 = g_v2 ? (bytes - G.voff[2]) / 16 - (size_t)first : 0;
    b = G.sb && G.sb != RB_STREAM ? gl12_buf_ptr(G.sb, &bytes) : NULL;
    g_sb = b ? (const float *)b : NULL;
    g_nsb = b ? bytes / 4 : 0;
    {   /* the DOS palette-pair texture (the DOS table on unit 1) */
        int tw = 0, th = 0;
        g_pal_ok = ((G.D.u_horizon & 3) == 2 || (!g12_exact_spans && G.D.u_horizon) ||
                    (G.prog == RB_PROG_WORLD_DOS && (G.F.u_dos != 0 || G.D.u_horizon)))
            && gl12_tex_texels(G.tex[1], &tw, &th) && tw == 256 && th >= 17;
    }
    if (G.D.u_horizon) { horizon(); return; }
    key_init(&g_k);
    t0 = gl12_T(G.tex[0]);
    g_tex_ok = t0 && t0->rgba != NULL;
    memcpy(g_tex_size, G.D.u_texsize, sizeof g_tex_size);
    if (g_tex_ok && t0->exact) {
        g_tex_size[0] *= (float)gl12_exact_extent(t0->w) / (float)t0->w;
        g_tex_size[1] *= (float)gl12_exact_extent(t0->h) / (float)t0->h;
    }
    g_k.tex = G.tex[0];
    if (!g_tex_ok) {   /* (nothing bound: SDL_GPU's backend samples a white texel) */
        static rb_tex white;
        static const uint32_t W = 0xffffffffu;
        if (!white || !gl12_T(white)) { white = rb_tex_new(); rb_tex_image(white, 1, 1, &W, 0); rb_tex_filter(white, RB_NEAREST, RB_NEAREST); }
        g_k.tex = white; g_tex_ok = 1;
    }
    key_init(&g_pkey);
    g_pkey.tex = G.tex[1];
    g_pkey.var = !g12_exact_spans && G.F.u_dos_smooth ? GV_DOSSMOOTH : GV_DOSPAIR;
    for (i = 0; i < count; i++) vertex_stage(G.D.u_first + i, i, &vs[i], &depth);
    g_vs = vs; g_vfirst = G.D.u_first; g_vcount = count; g_lastpoly = -1;
    g_tex_span_begin = g_tex_span_end = 0;
    g_nlines = g_nedges = 0;
    key_init(&g_ekey);
    g_ekey.depth_func = GL_LEQUAL;
    for (i = 0; i + 2 < count; i += 3) world_tri(&vs[i], &vs[i + 1], &vs[i + 2]);
    if (g_nedges) gl12_batch(&g_ekey, g_edges, g_nedges);   /* the wireframe's edges, over the fills (pushed back) */
    if (g_nlines) {   /* the wireframe's edges, over the fills (which are pushed back) */
        key_init(&g_lkey);
        g_lkey.line_width = 2;
        g_lkey.depth_func = GL_LEQUAL;
        gl12_batch(&g_lkey, g_lines, g_nlines);
    }
}

/* ---- the HUD program (hud.frag): the texel (or white) x the tint, the alpha test at 0.01, the flash blended in */
void gl12_hud_draw(int first, int count)
{
    const rb_hud_draw *H = &G.H;
    size_t bytes;
    const uint8_t *b = gl12_buf_ptr(G.vb[0], &bytes);
    const float *v;
    gl12_vtx *o;
    gl12_key k;
    gl12_tex *t = gl12_T(G.tex[0]);
    int i, n = count - count % 3, textured, flash = H->u_flash[3] > 0.0f;
    float fa = H->u_flash[3] > 1.0f ? 1.0f : H->u_flash[3];
    if (!b || G.voff[0] + (size_t)(first + n) * 16 > bytes || n <= 0) return;
    v = (const float *)(b + G.voff[0]) + (size_t)first * 4;
    o = malloc((size_t)n * sizeof *o);
    if (!o) return;
    key_init(&k);
    textured = H->u_textured != 0 && t && t->rgba;
    if (textured) {
        int sharp = H->u_sharp > 0.0f ? (int)(H->u_sharp + 0.5f) : 0;
        k.tex = G.tex[0];
        k.var = sharp > 0 ? (H->u_smooth ? GV_SHARP_SQRTA : GV_SHARP) : H->u_smooth ? GV_SQRTA : GV_PLAIN;
        k.param = sharp;
    }
    k.alpha_func = GL_GEQUAL; k.alpha_ref = 0.01f;
    if (flash && g12_units > 1) { k.env_blend = 1; memcpy(k.flash, H->u_flash, sizeof k.flash); }
    for (i = 0; i < n; i++) {
        memset(&o[i], 0, sizeof o[i]);
        o[i].p[0] = v[i * 4]; o[i].p[1] = v[i * 4 + 1]; o[i].p[2] = 0.5f; o[i].p[3] = 1.0f;
        memcpy(o[i].c, H->u_tint, sizeof o[i].c);
        if (flash && g12_units == 1) { o[i].c[0] *= 1.0f - fa; o[i].c[1] *= 1.0f - fa; o[i].c[2] *= 1.0f - fa; }
        o[i].t0[0] = v[i * 4 + 2]; o[i].t0[1] = v[i * 4 + 3]; o[i].t0[3] = 1.0f;
        o[i].t1[0] = (floorf(fa * 255.0f + 0.5f) + 0.5f) / 256.0f; o[i].t1[3] = 1.0f;
    }
    if (textured) gl12_tiled_tris(&k, G.tex[0], o, n);
    else gl12_batch(&k, o, n);
    if (flash && g12_units == 1 && G.blend == RB_BLEND_ALPHA) {   /* one unit: + flash x a, added (the texel's alpha, white) */
        for (i = 0; i < n; i++) { o[i].c[0] = H->u_flash[0] * fa; o[i].c[1] = H->u_flash[1] * fa; o[i].c[2] = H->u_flash[2] * fa; o[i].c[3] = H->u_tint[3]; }
        k.blend = 4;
        if (textured) { k.var = k.var == GV_SQRTA || k.var == GV_SHARP_SQRTA ? GV_WHITE : GV_WHITE; k.param = 0; gl12_tiled_tris(&k, G.tex[0], o, n); }
        else gl12_batch(&k, o, n);
    }
    free(o);
}
