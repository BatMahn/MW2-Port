/* hud.c - see hud.h. */
#include "hud.h"
#include "rb.h"
#include "rb_shaders.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "shp.h"

#define HUD_RING (1u << 20)   /* bytes: hud_lines' batches at most this much */

struct hud_s {
    rb_hud_draw U;         /* the program's uniforms (shaders/hud.frag: u_tint, u_flash, u_textured, u_smooth, u_sharp) */
    uint8_t pal[256][3];
    int    have_pal, vw, vh;
    float  ox, k, ky;      /* 4:3 area: left edge (px) and px per virtual unit across (k) and down (ky) */
    float  ox0;            /* ox as hud_begin set it (hud_side moves ox to a window edge and back) */
    float  n;              /* screen pixels per sprite pixel: 1, or lines / 768 above 768 lines (the K set at the
                            * size it has at 1024 x 768, its Scale3x texture filtered linearly) */
    rb_tex font_aa;       /* Scale3x coverage with white RGB under translucent edges */
    int    antialias;
    rb_tex font_tex, font_tex3;   /* the atlas 1:1 (whole-number scales) and Scale3x'd (in-between scales) */
    int    font_h, cell_w, glyph_w[128], font_sw, font_sh;   /* font_sw / sh: atlas cell strides (1 px gutter) */
};

/* every loaded sprite's indices, kept so a palette change (hud_repalette) can redraw its texture */
typedef struct {
    unsigned tex; int w, h, from, to, dirty; uint8_t *pix, *mask; uint32_t used[8];
    /* the texture's last two readings (the sprite's colours as a key, its upscaled RGBA): light amplification switches
     * between two palettes, and rebuilding every sprite (Scale3x and the edge bleed) each time stalled a frame */
    uint32_t ckey[2]; uint8_t *crgba[2]; int cw[2], ch[2], cnext;
} hud_src;
static void src_free(hud_src *e);
static hud_src *g_src;
static int      g_src_n, g_src_cap, g_src_dirty_n;
static uint8_t  g_src_used[256];   /* the palette indices the loaded sprites use */

hud *hud_create(prj_archive *a)
{
    /* the program: shaders/hud.vert / hud.frag (src/rb_shaders.c) - u_sharp > 0 (the font): "sharp bilinear", each
     * texel a solid block, only its edges blended over one screen pixel, so 1-pixel strokes stay crisp at any scale */
    hud *h = calloc(1, sizeof *h);
    prj_record r;
    if (!h) return NULL;
    /* the COCKPIT palette (6-bit VGA values when all are < 64) */
    if (prj_read_named(a, "PAL", "COCKPIT", &r) == PRJ_OK) {
        size_t off = r.size >= 768 ? r.size - 768 : 0;
        int i, six = 1;
        for (i = 0; i < 768 && off + (size_t)i < r.size; i++) if (r.data[off + (size_t)i] > 63) six = 0;
        for (i = 0; i < 256 && off + (size_t)i * 3 + 2 < r.size; i++) {
            int k;
            for (k = 0; k < 3; k++) { int v = r.data[off + (size_t)i * 3 + (size_t)k]; h->pal[i][k] = (uint8_t)(six ? (v << 2) | (v >> 4) : v); }
        }
        h->have_pal = 1;
        prj_record_free(&r);
    }
    return h;
}

void hud_set_palette(hud *h, const uint8_t *p6)
{
    int i, k;
    if (!h || !p6) return;
    for (i = 0; i < 256; i++)
        for (k = 0; k < 3; k++) { int v = p6[i * 3 + k] & 63; h->pal[i][k] = (uint8_t)((v << 2) | (v >> 4)); }
    h->have_pal = 1;
}

void hud_pal_color(const hud *h, int idx, float rgba[4])
{
    int k;
    for (k = 0; k < 3; k++) rgba[k] = h ? (float)h->pal[idx & 255][k] / 255.0f : 0.0f;
    rgba[3] = 1.0f;
}

void hud_destroy(hud *h)
{
    if (!h) return;
    if (h->font_tex) rb_tex_delete(h->font_tex);
    if (h->font_tex3) rb_tex_delete(h->font_tex3);
    if (h->font_aa) rb_tex_delete(h->font_aa);
    free(h);
    while (g_src_n > 0) { g_src_n--; src_free(&g_src[g_src_n]); }
    g_src_dirty_n = 0;
    memset(g_src_used, 0, sizeof g_src_used);
}

int hud_sprite_load(hud *h, prj_archive *a, const char *name, int frame, hud_sprite *out)
{
    return hud_sprite_load_remap(h, a, name, frame, -1, -1, out);
}

/* the sprites' Scale3x upscale: nine times the texels - left out on the classic Mac build for its 8 - 16 MB cards
 * (the art at its own size, filtered; the font's small in-between atlas keeps it); MW2_HUD_SCALE3X=0 / 1 overrides */
static int hud_upscale(void)
{
    const char *e = getenv("MW2_HUD_SCALE3X");
    if (e) return atoi(e) != 0;
#ifdef MW2_CLASSIC_MAC
    return 0;
#else
    return 1;
#endif
}

/* Scale3x (AdvMAME3x): each pixel becomes a 3x3 block whose corners follow matching neighbours - diagonal edges
 * stay sharp, the centre texel is always the original. Returns a malloc'd (3w x 3h) image or NULL. */
static uint32_t *scale3x(const uint32_t *in, int aw, int ah)
{
    uint32_t *out = malloc((size_t)aw * (size_t)ah * 9 * 4);
    int x, y;
    if (!out) return NULL;
    for (y = 0; y < ah; y++)
        for (x = 0; x < aw; x++) {
#define PX(xx, yy) in[((yy) < 0 ? 0 : (yy) >= ah ? ah - 1 : (yy)) * aw + ((xx) < 0 ? 0 : (xx) >= aw ? aw - 1 : (xx))]
            uint32_t A = PX(x - 1, y - 1), B = PX(x, y - 1), C = PX(x + 1, y - 1), D = PX(x - 1, y), E = PX(x, y), F = PX(x + 1, y),
                     G = PX(x - 1, y + 1), H = PX(x, y + 1), I = PX(x + 1, y + 1), o[9];
#undef PX
            int k;
            if (B != H && D != F) {
                o[0] = D == B ? D : E;
                o[1] = (D == B && E != C) || (B == F && E != A) ? B : E;
                o[2] = B == F ? F : E;
                o[3] = (D == B && E != G) || (D == H && E != A) ? D : E;
                o[4] = E;
                o[5] = (B == F && E != I) || (H == F && E != C) ? F : E;
                o[6] = D == H ? D : E;
                o[7] = (D == H && E != I) || (H == F && E != G) ? H : E;
                o[8] = H == F ? F : E;
            } else for (k = 0; k < 9; k++) o[k] = E;
            for (k = 0; k < 9; k++) out[(size_t)(y * 3 + k / 3) * (size_t)(aw * 3) + (size_t)(x * 3 + k % 3)] = o[k];
        }
    return out;
}

static void src_free(hud_src *e)
{
    free(e->pix); free(e->mask); free(e->crgba[0]); free(e->crgba[1]);
    e->pix = e->mask = e->crgba[0] = e->crgba[1] = NULL;
}

/* the sprite's indices through the current palette (the Scale3x upscale, see bind_sprite): a malloc'd image */
static uint8_t *build_sprite(const hud *h, const uint8_t *pix, const uint8_t *mask, int w, int hg, int from, int to, int *otw, int *oth)
{
    uint8_t *rgba = malloc((size_t)w * (size_t)hg * 4);
    int i, tw = w, th = hg;
    if (!rgba) return NULL;
    for (i = 0; i < w * hg; i++) {
        int c = (from >= 0 && pix[i] == from) ? to : pix[i];
        rgba[i * 4 + 0] = h->pal[c][0];
        rgba[i * 4 + 1] = h->pal[c][1];
        rgba[i * 4 + 2] = h->pal[c][2];
        rgba[i * 4 + 3] = mask[i] ? 255 : 0;
    }
    {   /* the texture is the Scale3x upscale (see bind_sprite); transparent texels are all 0 here, so they match */
        uint8_t *up;
        for (i = 0; i < w * hg; i++) if (!rgba[i * 4 + 3]) rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 0;
        up = hud_upscale() ? (uint8_t *)scale3x((const uint32_t *)rgba, w, hg) : NULL;
        if (up) { free(rgba); rgba = up; tw = w * 3; th = hg * 3; }
    }
    {   /* bleed colour into transparent texels so bilinear edges don't darken (alpha stays 0) */
        int x, y, pass;
        for (pass = 0; pass < 2; pass++)
            for (y = 0; y < th; y++)
                for (x = 0; x < tw; x++) {
                    uint8_t *t = rgba + ((size_t)y * (size_t)tw + (size_t)x) * 4;
                    int dx, dy, n = 0, acc[3] = {0, 0, 0};
                    if (t[3] == 255 || (pass == 1 && (t[0] | t[1] | t[2]))) continue;
                    for (dy = -1; dy <= 1; dy++)
                        for (dx = -1; dx <= 1; dx++) {
                            const uint8_t *q;
                            if (x + dx < 0 || y + dy < 0 || x + dx >= tw || y + dy >= th) continue;
                            q = rgba + ((size_t)(y + dy) * (size_t)tw + (size_t)(x + dx)) * 4;
                            if (q[3] == 255 || (pass == 1 && (q[0] | q[1] | q[2]))) { acc[0] += q[0]; acc[1] += q[1]; acc[2] += q[2]; n++; }
                        }
                    if (n) { t[0] = (uint8_t)(acc[0] / n); t[1] = (uint8_t)(acc[1] / n); t[2] = (uint8_t)(acc[2] / n); }
                }
    }
    *otw = tw; *oth = th;
    return rgba;
}

/* ... into texture `tex` */
static void upload_sprite(const hud *h, const uint8_t *pix, const uint8_t *mask, int w, int hg, int from, int to, unsigned tex)
{
    int tw, th;
    uint8_t *rgba = build_sprite(h, pix, mask, w, hg, from, to, &tw, &th);
    if (!rgba) return;
    rb_tex_image(tex, tw, th, rgba, 0);
    free(rgba);
}

/* the colours a sprite uses, as a key (FNV-1a over its used indices' RGB) */
static uint32_t src_key(const hud *h, const hud_src *e)
{
    uint32_t x = 2166136261u;
    int i;
    for (i = 0; i < 256; i++)
        if (e->used[i >> 5] & (1u << (i & 31))) { x = (x ^ h->pal[i][0]) * 16777619u; x = (x ^ h->pal[i][1]) * 16777619u; x = (x ^ h->pal[i][2]) * 16777619u; }
    return x | 1u;   /* (0: no reading) */
}

/* sprite e in the current palette: a kept reading, or built and kept (upload: also into its texture) */
static void src_reading(const hud *h, hud_src *e, int upload)
{
    uint32_t key = src_key(h, e);
    int q;
    for (q = 0; q < 2; q++)
        if (e->ckey[q] == key && e->crgba[q]) { if (upload) rb_tex_image(e->tex, e->cw[q], e->ch[q], e->crgba[q], 0); return; }
    q = e->cnext; e->cnext ^= 1;
    free(e->crgba[q]);
    e->crgba[q] = build_sprite(h, e->pix, e->mask, e->w, e->h, e->from, e->to, &e->cw[q], &e->ch[q]);
    e->ckey[q] = e->crgba[q] ? key : 0;
    if (upload && e->crgba[q]) rb_tex_image(e->tex, e->cw[q], e->ch[q], e->crgba[q], 0);
}

int hud_sprite_load_remap(hud *h, prj_archive *a, const char *name, int frame, int from, int to, hud_sprite *out)
{
    prj_record r;
    shp_frame f;
    int i;
    memset(out, 0, sizeof *out);
    if (prj_read_named(a, "SHP", name, &r) != PRJ_OK) return -1;
    if (shp_decode(r.data, r.size, frame, &f) != 0) { prj_record_free(&r); return -1; }
    prj_record_free(&r);
    out->tex = rb_tex_new();
    upload_sprite(h, f.pix, f.mask, f.w, f.h, from, to, out->tex);
    rb_tex_filter(out->tex, RB_NEAREST, RB_NEAREST);
    /* clamped both ways: wrapping across had the far column bleed into the last pixels at some scales - a slim red line
     * beside the enemy brackets (user report); the compass band, which hud_draw_window wraps, sets REPEAT (hud_sprite_wrap) */
    rb_tex_wrap(out->tex, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
    out->w = f.w; out->h = f.h; out->left = f.left; out->top = f.top;
    if (g_src_n == g_src_cap) {
        hud_src *g = realloc(g_src, (size_t)(g_src_cap ? g_src_cap * 2 : 64) * sizeof *g);
        if (g) { g_src = g; g_src_cap = g_src_cap ? g_src_cap * 2 : 64; }
    }
    if (g_src_n < g_src_cap) {   /* keeps the frame's buffers */
        hud_src *e = &g_src[g_src_n++];
        memset(e, 0, sizeof *e);
        e->tex = out->tex; e->w = f.w; e->h = f.h; e->from = from; e->to = to; e->pix = f.pix; e->mask = f.mask;
        memset(e->used, 0, sizeof e->used);
        for (i = 0; i < f.w * f.h; i++)
            if (f.mask[i]) { int ci = (from >= 0 && f.pix[i] == from) ? to : f.pix[i]; g_src_used[ci] = 1; e->used[ci >> 5] |= 1u << (ci & 31); }
    } else shp_frame_free(&f);
    return 0;
}

void hud_sprite_wrap(const hud_sprite *s) { if (s && s->tex) rb_tex_wrap(s->tex, RB_REPEAT, RB_CLAMP_TO_EDGE); }

void hud_sprite_free(hud_sprite *s)
{
    int k;
    if (s->tex) {
        for (k = 0; k < g_src_n; k++)
            if (g_src[k].tex == s->tex) {
                g_src_dirty_n -= g_src[k].dirty;
                src_free(&g_src[k]); g_src[k] = g_src[--g_src_n]; break;
            }
        rb_tex_delete(s->tex);
    }
    memset(s, 0, sizeof *s);
}

int hud_repalette(hud *h, const uint8_t *p6)
{
    uint8_t pal[256][3];
    uint32_t diff[8] = {0};
    int i, k, changed = 0, redraw = 0;
    if (!h || !p6) return 0;
    for (i = 0; i < 256; i++)
        for (k = 0; k < 3; k++) {
            int v = p6[i * 3 + k] & 63;
            pal[i][k] = (uint8_t)((v << 2) | (v >> 4));
            if (pal[i][k] != h->pal[i][k]) { changed = 1; if (g_src_used[i]) { redraw = 1; diff[i >> 5] |= 1u << (i & 31); } }
        }
    if (!changed) return 0;
    memcpy(h->pal, pal, sizeof pal);
    h->have_pal = 1;
    if (redraw)   /* only the sprites holding a changed colour */
        for (k = 0; k < g_src_n; k++) {
            int q, hit = 0;
            for (q = 0; q < 8 && !hit; q++) hit = (g_src[k].used[q] & diff[q]) != 0;
            if (hit && !g_src[k].dirty) { g_src[k].dirty = 1; g_src_dirty_n++; }
        }
    return 1;
}

/* builds (and keeps) the sprites' readings in palette p6 without showing it - so the first switch to it does not stall */
void hud_prewarm(hud *h, const uint8_t *p6)
{
    uint8_t keep[256][3];
    int i, k, j;
    if (!h || !p6) return;
    memcpy(keep, h->pal, sizeof keep);
    for (k = 0; k < g_src_n; k++) src_reading(h, &g_src[k], 0);   /* (the current one kept too) */
    for (i = 0; i < 256; i++)
        for (j = 0; j < 3; j++) { int v = p6[i * 3 + j] & 63; h->pal[i][j] = (uint8_t)((v << 2) | (v >> 4)); }
    for (k = 0; k < g_src_n; k++) src_reading(h, &g_src[k], 0);
    memcpy(h->pal, keep, sizeof keep);
}

void hud_begin_stretched(hud *h, int w, int hp)
{
    hud_begin(h, w, hp);
    h->k = (float)w / 640.0f;
    h->ky = (float)hp / 480.0f;
    h->ox = h->ox0 = 0;
    h->n = 1;
}
float hud_px_x(const hud *h, float px) { return px * h->n / h->k; }
float hud_px_y(const hud *h, float px) { return px * h->n / h->ky; }

void hud_begin(hud *h, int w, int hp)
{
    rb_viewport(0, 0, w, hp);
    rb_depth_test(0);
    rb_blend(RB_BLEND_ALPHA);
    rb_program(RB_PROG_HUD);
    h->vw = w; h->vh = hp;
    h->k = (float)hp * 4.0f / 3.0f / 640.0f;
    if ((float)w < (float)hp * 4.0f / 3.0f) h->k = (float)w / 640.0f;
    h->ox = h->ox0 = ((float)w - 640.0f * h->k) * 0.5f;
    h->ky = h->k;
    h->n = hp > 768 ? (float)hp / 768.0f : 1.0f;
}

/* one draw's vertices (x, y, u, v), triangles, from the frame's transient data (rb_stream: the whole frame's go up in one
 * copy - a buffer rewritten per draw had made every draw wait for the one before, over 100 ms a frame on macOS) */
static void hud_put(hud *h, const float *v, int nv)
{
    size_t bytes = (size_t)nv * 4 * sizeof(float), off;
    void *p;
    if (nv <= 0 || bytes > HUD_RING) return;
    p = rb_stream(bytes, &off);
    memcpy(p, v, bytes);
    rb_program(RB_PROG_HUD);
    rb_vertex(0, RB_STREAM, off);
    rb_uniforms(0, &h->U, sizeof h->U);
    rb_draw(0, nv);
}

/* screen-pixel quad (top-left origin) */
static void quad_px(hud *h, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
{
    float X0 = x0 / (float)h->vw * 2.0f - 1.0f, X1 = x1 / (float)h->vw * 2.0f - 1.0f;
    float Y0 = 1.0f - y0 / (float)h->vh * 2.0f, Y1 = 1.0f - y1 / (float)h->vh * 2.0f;
    float v[24] = {X0, Y0, u0, v0, X1, Y0, u1, v0, X1, Y1, u1, v1, X0, Y0, u0, v0, X1, Y1, u1, v1, X0, Y1, u0, v1};
    hud_put(h, v, 6);
}
static float sx_(const hud *h, float x) { return floorf(h->ox + x * h->k + 0.5f); }
static float sy_(const hud *h, float y) { return floorf(y * h->ky + 0.5f); }

void hud_end(hud *h)
{
    (void)h;
    rb_blend(RB_BLEND_OFF);
    rb_depth_test(1);
}

/* 640x480 virtual pixels -> clip space (keeps 4:3 centred horizontally on wide windows) */
static void quad(hud *h, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
{
    float ox = h->ox, k = h->k, ky = h->ky;   /* the same mapping as sx_ / sy_ */
    float X0 = (ox + x0 * k) / (float)h->vw * 2.0f - 1.0f, X1 = (ox + x1 * k) / (float)h->vw * 2.0f - 1.0f;
    float Y0 = 1.0f - y0 * ky / (float)h->vh * 2.0f, Y1 = 1.0f - y1 * ky / (float)h->vh * 2.0f;
    float v[24] = {X0, Y0, u0, v0, X1, Y0, u1, v0, X1, Y1, u1, v1, X0, Y0, u0, v0, X1, Y1, u1, v1, X0, Y1, u0, v1};
    hud_put(h, v, 6);
}

/* Bind a sprite. Its texture is the Scale3x upscale of the art (sprite_upload): drawn at 1:1 it is sampled at each 3x3
 * block's centre (the original pixel); drawn larger it is filtered linearly - crisp, smooth edges on the digits and
 * ticks rather than blocky or uneven pixel doubling */
static void bind_sprite_tex(const hud *h, const hud_sprite *s, int filter)
{
    /* Palette fades change on every frame. Rebuild a sprite only when it is actually shown. */
    if (g_src_dirty_n) for (int k = 0; k < g_src_n; k++) {
        hud_src *e = &g_src[k];
        if (e->tex == s->tex) {
            if (e->dirty) {
                src_reading(h, e, 1);
                e->dirty = 0;
                g_src_dirty_n--;
            }
            break;
        }
    }
    rb_texture(0, s->tex);
    rb_tex_filter(s->tex, filter, filter);
}

static void bind_sprite(const hud *h, const hud_sprite *s, float scale)
{
    bind_sprite_tex(h, s, h->antialias || s->smooth || scale * h->n > 1.01f ? RB_LINEAR : RB_NEAREST);
}

void hud_draw(hud *h, const hud_sprite *s, float x, float y, const float tint[4])
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex) return;
    bind_sprite(h, s, 1.0f);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, tint ? tint : one, sizeof h->U.u_tint);
    {
        float X = sx_(h, x) + (float)s->left * h->n, Y = sy_(h, y) + (float)s->top * h->n;
        quad_px(h, X, Y, X + (float)s->w * h->n, Y + (float)s->h * h->n, 0, 0, 1, 1);
    }
}

void hud_draw_scaled(hud *h, const hud_sprite *s, float x, float y, int k)
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex || k < 1) return;
    bind_sprite(h, s, (float)k);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, one, sizeof h->U.u_tint);
    {
        float X = sx_(h, x) + (float)s->left * h->n * (float)k, Y = sy_(h, y) + (float)s->top * h->n * (float)k;
        quad_px(h, X, Y, X + (float)s->w * h->n * (float)k, Y + (float)s->h * h->n * (float)k, 0, 0, 1, 1);
    }
}

void hud_draw_f(hud *h, const hud_sprite *s, float x, float y, float k)
{
    static const float one[4] = {1, 1, 1, 1};
    if (k < 0) k = (float)h->vh / 768.0f / (float)h->n;   /* the DOS size: 1:1 at 768 lines */
    if (!s->tex || k <= 0) return;
    bind_sprite(h, s, k);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, one, sizeof h->U.u_tint);
    {
        float X = sx_(h, x) + (float)s->left * (float)h->n * k, Y = sy_(h, y) + (float)s->top * (float)h->n * k;
        quad_px(h, X, Y, X + (float)s->w * (float)h->n * k, Y + (float)s->h * (float)h->n * k, 0, 0, 1, 1);
    }
}

/* a sprite drawn into the virtual rectangle (x, y, w, hgt), tinted (NULL: white) */
void hud_draw_rect_tex(hud *h, const hud_sprite *s, float x, float y, float w, float hgt, const float tint[4])
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex) return;
    bind_sprite_tex(h, s, s->smooth ? RB_LINEAR : RB_NEAREST);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, tint ? tint : one, sizeof h->U.u_tint);
    if (s->smooth)
        quad_px(h, h->ox + x * h->k, y * h->ky, h->ox + (x + w) * h->k, (y + hgt) * h->ky, 0, 0, 1, 1);
    else
        quad_px(h, sx_(h, x), sy_(h, y), sx_(h, x + w), sy_(h, y + hgt), 0, 0, 1, 1);
}

void hud_draw_screen_texture(rb_tex tex, float x0, float y0, float x1, float y1, float level, rb_tex palette)
{
    const float corners[4][4] = {{x0, y0, 0, 1}, {x1, y0, 1, 1}, {x0, y1, 0, 0}, {x1, y1, 1, 0}};
    static const int triangles[6] = {0, 1, 2, 2, 1, 3};
    const rb_hud_draw draw = {.u_tint = {level, level, level, 1}, .u_textured = 1, .u_indexed = palette != 0};
    size_t offset;
    float *vertices = rb_stream(24 * sizeof *vertices, &offset);
    for (int i = 0; i < 6; i++) memcpy(vertices + i * 4, corners[triangles[i]], sizeof corners[0]);
    rb_program(RB_PROG_HUD);
    rb_texture(0, tex);
    rb_texture(1, palette);
    rb_vertex(0, RB_STREAM, offset);
    rb_uniforms(0, &draw, sizeof draw);
    rb_draw(0, 6);
}
/* a sprite from an RGBA image (w x hgt, rows top down), not redrawn by palette changes */
static int sprite_image(hud_sprite *out, const void *rgba, int w, int hgt, int words)
{
    memset(out, 0, sizeof *out);
    if (!rgba || w <= 0 || hgt <= 0) return -1;
    out->tex = rb_tex_new();
    if (words) rb_tex_image_abgr(out->tex, w, hgt, rgba, 0);
    else rb_tex_image(out->tex, w, hgt, rgba, 0);
    rb_tex_filter(out->tex, RB_NEAREST, RB_NEAREST);
    rb_tex_wrap(out->tex, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
    out->w = w; out->h = hgt;
    return 0;
}
int hud_sprite_rgba(hud_sprite *out, const uint8_t *rgba, int w, int hgt)
{
    return sprite_image(out, rgba, w, hgt, 0);
}
int hud_sprite_abgr(hud_sprite *out, const uint32_t *pixels, int w, int hgt)
{
    return sprite_image(out, pixels, w, hgt, 1);
}


void hud_draw_stretch_top(hud *h, const hud_sprite *s, float height_px) { hud_draw_stretch_row(h, s, height_px, 0); }

void hud_draw_stretch_row(hud *h, const hud_sprite *s, float height_px, int bottom)
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex) return;
    bind_sprite(h, s, 2.0f);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, one, sizeof h->U.u_tint);
    if (height_px <= 0) height_px = (float)s->h * (float)h->vh / ((float)s->w * 0.75f);   /* the original's: the bar spans a 4:3 screen's width */
    {   /* three pieces: the bevelled end caps at their own proportions, the middle stretched (stretching the whole
         * sprite smeared the caps across the corners) */
        float k = height_px / (float)s->h, cap = (float)s->h * 0.6f, capx = cap * k, u = cap / (float)s->w;
        float y0 = bottom ? (float)h->vh - height_px : 0, y1 = y0 + height_px;
        if (capx * 2.0f >= (float)h->vw) { quad_px(h, 0, y0, (float)h->vw, y1, 0, 0, 1, 1); return; }
        quad_px(h, 0, y0, capx, y1, 0, 0, u, 1);
        quad_px(h, capx, y0, (float)h->vw - capx, y1, u, 0, 1.0f - u, 1);
        quad_px(h, (float)h->vw - capx, y0, (float)h->vw, y1, 1.0f - u, 0, 1, 1);
    }
}

float hud_left_x(const hud *h) { return h->k > 0 ? -h->ox / h->k : 0; }

/* the port's wide HUD layout: the 4:3 area moved by the side margin to the window's left (-1) or right (+1) edge, or
 * back to the centre (0); nothing moves when the window is not wider than 4:3 (no margin) */
void hud_side(hud *h, int side)
{
    h->ox = h->ox0 > 0 ? h->ox0 * (float)(1 + (side < 0 ? -1 : side > 0 ? 1 : 0)) : h->ox0;
}
float hud_screen_x(const hud *h, float x) { return sx_(h, x); }
float hud_screen_y(const hud *h, float y) { return sy_(h, y); }

void hud_draw_window(hud *h, const hud_sprite *s, float u0, float width, float x, float y, const float tint[4])
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex || s->w <= 0) return;
    bind_sprite(h, s, 1.0f);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, tint ? tint : one, sizeof h->U.u_tint);
    {
        float X = sx_(h, x) - floorf(width * 0.5f) * (float)h->n, Y = sy_(h, y);
        quad_px(h, X, Y, X + width * (float)h->n, Y + (float)s->h * h->n, u0 / (float)s->w, 0, (u0 + width) / (float)s->w, 1);
    }
}

void hud_rect(hud *h, float x, float y, float w, float hg, const float rgba[4])
{
    h->U.u_textured = 0;
    h->U.u_smooth = 0;
    memcpy(h->U.u_tint, rgba, sizeof h->U.u_tint);
    quad(h, x, y, x + w, y + hg, 0, 0, 1, 1);
}

void hud_poly(hud *h, const float *xy, int n, const float rgba[4])
{
    int i, k;
    h->U.u_textured = 0;
    h->U.u_smooth = 0;
    memcpy(h->U.u_tint, rgba, sizeof h->U.u_tint);
    for (i = 1; i + 1 < n; i++) {   /* a fan of triangles, mapped as quad() maps */
        float v[12];
        const int idx[3] = {0, i, i + 1};
        for (k = 0; k < 3; k++) {
            v[k * 4] = (h->ox + xy[idx[k] * 2] * h->k) / (float)h->vw * 2.0f - 1.0f;
            v[k * 4 + 1] = 1.0f - xy[idx[k] * 2 + 1] * h->ky / (float)h->vh * 2.0f;
            v[k * 4 + 2] = v[k * 4 + 3] = 0;
        }
        hud_put(h, v, 3);
    }
}

/* triangles (xy: 6 floats each, virtual pixels) in one colour, as few draws as the ring allows */
void hud_tris(hud *h, const float *xy, int ntri, const float rgba[4])
{
    float buf[3 * 4 * 256];
    int i, k, n = 0;
    h->U.u_textured = 0;
    h->U.u_smooth = 0;
    memcpy(h->U.u_tint, rgba, sizeof h->U.u_tint);
    for (i = 0; i < ntri; i++) {
        for (k = 0; k < 3; k++) {
            float *v = buf + (n * 3 + k) * 4;
            v[0] = (h->ox + xy[i * 6 + k * 2] * h->k) / (float)h->vw * 2.0f - 1.0f;
            v[1] = 1.0f - xy[i * 6 + k * 2 + 1] * h->ky / (float)h->vh * 2.0f;
            v[2] = v[3] = 0;
        }
        if (++n == 256) { hud_put(h, buf, n * 3); n = 0; }
    }
    if (n) hud_put(h, buf, n * 3);
}

void hud_clip(hud *h, float x, float y, float w, float hg)
{
    int X0 = (int)sx_(h, x), X1 = (int)sx_(h, x + w), Yt = (int)sy_(h, y), Yb = (int)sy_(h, y + hg);
    if (X1 <= X0) X1 = X0 + 1;   /* the engine's windows are inclusive: a collapsed one is still a pixel line */
    if (Yb <= Yt) Yb = Yt + 1;
    rb_scissor(1, X0, h->vh - Yb, X1 - X0, Yb - Yt);
}
void hud_clip_off(hud *h) { (void)h; rb_scissor(0, 0, 0, 0, 0); }

int hud_layout(prj_archive *a, int rects[][4], int max)
{
    prj_record r;
    int n = 0;
    size_t o;
    if (prj_read_named(a, "CPIT", "MW2MECH", &r) != PRJ_OK) return 0;
    for (o = 0x28; o + 8 <= r.size && n < max; o += 8) {
        int k;
        for (k = 0; k < 4; k++) rects[n][k] = (int16_t)(r.data[o + (size_t)k * 2] | (r.data[o + (size_t)k * 2 + 1] << 8));
        if (rects[n][2] == 0 && rects[n][3] == 0) break;
        n++;
    }
    prj_record_free(&r);
    return n;
}

void hud_draw_region(hud *h, const hud_sprite *s, float x, float y, float rx, float ry, float rw, float rh)
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex || s->w <= 0 || s->h <= 0 || rw <= 0 || rh <= 0) return;
    bind_sprite(h, s, 1.0f);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, one, sizeof h->U.u_tint);
    {
        float n = (float)h->n, X = sx_(h, x) + (float)s->left * n + rx * n, Y = sy_(h, y) + (float)s->top * n + ry * n;
        quad_px(h, X, Y, X + rw * n, Y + rh * n, rx / (float)s->w, ry / (float)s->h, (rx + rw) / (float)s->w, (ry + rh) / (float)s->h);
    }
}

void hud_set_antialias(hud *h, int enabled)
{
    h->antialias = enabled;
}

int hud_font_load(hud *h, prj_archive *a, const char *name)
{
    prj_record r;
    uint32_t cnt, fh, key, i;
    uint8_t *atlas;
    int maxw = 1;
    if (prj_read_named(a, "FONT", name, &r) != PRJ_OK) return -1;
    if (r.size < 16 + 128 * 4) { prj_record_free(&r); return -1; }
    cnt = (uint32_t)(r.data[4] | (r.data[5] << 8)); fh = (uint32_t)(r.data[8] | (r.data[9] << 8)); key = r.data[12];
    if (cnt > 128) cnt = 128;
    for (i = 0; i < cnt; i++) {
        uint32_t o = (uint32_t)(r.data[16 + i * 4] | (r.data[17 + i * 4] << 8) | (r.data[18 + i * 4] << 16));
        int w = o + 4 <= r.size ? (int)(r.data[o] | (r.data[o + 1] << 8)) : 0;
        if (w > 32) w = 0;
        h->glyph_w[i] = w;
        if (w > maxw) maxw = w;
    }
    h->font_h = (int)fh; h->cell_w = maxw; h->font_sw = maxw + 1; h->font_sh = (int)fh + 1;
    atlas = calloc((size_t)(16 * h->font_sw) * (size_t)(8 * h->font_sh) * 4, 1);
    if (!atlas) { prj_record_free(&r); return -1; }
    for (i = 0; i < cnt; i++) {
        uint32_t o = (uint32_t)(r.data[16 + i * 4] | (r.data[17 + i * 4] << 8) | (r.data[18 + i * 4] << 16));
        int w = h->glyph_w[i], x, y, cx = (int)(i % 16) * h->font_sw, cy = (int)(i / 16) * h->font_sh;
        for (y = 0; y < (int)fh; y++)
            for (x = 0; x < w; x++) {
                size_t src = o + 4 + (size_t)y * (size_t)w + (size_t)x;
                uint8_t c = src < r.size ? r.data[src] : (uint8_t)key;
                size_t dst = ((size_t)(cy + y) * (size_t)(16 * h->font_sw) + (size_t)(cx + x)) * 4;
                if (c == key) continue;
                atlas[dst] = 255; atlas[dst + 1] = 255; atlas[dst + 2] = 255; atlas[dst + 3] = 255;   /* white ink: the tint gives the colour */
            }
    }
    if (h->font_tex) rb_tex_delete(h->font_tex);
    if (h->font_tex3) { rb_tex_delete(h->font_tex3); h->font_tex3 = 0; }
    if (h->font_aa) { rb_tex_delete(h->font_aa); h->font_aa = 0; }
    h->font_tex = rb_tex_new();
    {   /* the atlas at the font's own size, filtered linearly and sampled "sharp bilinear" by hud_text (the
         * Windows editions blitted it 1:1 with DirectDraw; Scale3x + linear had softened the 1-pixel strokes) */
        int aw = 16 * h->font_sw, ah = 8 * h->font_sh;
        rb_tex_image(h->font_tex, aw, ah, atlas, 0);
        /* This atlas is drawn in whole pixels. Nearest sampling keeps
         * the transparent pixels from changing the ink on adjacent texels. */
        rb_tex_filter(h->font_tex, RB_NEAREST, RB_NEAREST);
        rb_tex_wrap(h->font_tex, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
        {   /* in-between scales: Scale3x and linear filtering keep the strokes even and bold */
            uint32_t *out = scale3x((const uint32_t *)atlas, aw, ah);   /* (kept on the Mac too: a small atlas, and the 3D looks' text needs it) */
            if (out) {
                h->font_tex3 = rb_tex_new();
                rb_tex_image(h->font_tex3, aw * 3, ah * 3, out, 0);
                rb_tex_filter(h->font_tex3, RB_LINEAR, RB_LINEAR);
                rb_tex_wrap(h->font_tex3, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
#ifndef MW2_RB_GL12
                /* Straight alpha: interpolation must affect coverage without also dimming the ink. */
                uint8_t *rgba = (uint8_t *)out;
                const size_t count = (size_t)aw * (size_t)ah * 9;
                for (size_t j = 0; j < count; j++) memset(rgba + 4 * j, 255, 3);
                h->font_aa = rb_tex_new();
                rb_tex_image(h->font_aa, aw * 3, ah * 3, rgba, 0);
                rb_tex_filter(h->font_aa, RB_LINEAR, RB_LINEAR);
                rb_tex_wrap(h->font_aa, RB_CLAMP_TO_EDGE, RB_CLAMP_TO_EDGE);
#endif
                free(out);
            }
        }
    }
    free(atlas);
    prj_record_free(&r);
    return 0;
}

/* the font's scale: whole screen pixels per font pixel (the nearest to the HUD's scale, at least 1), so every stroke
 * is the same width - the Windows editions' DirectDraw text, 1:1 at 1024 x 768 */
static float font_scale(const hud *h)
{
    float r = floorf(h->n + 0.5f);
    if (r < 1.0f) r = 1.0f;
    /* within 15 % of a whole multiple: that multiple (pixel-exact); otherwise the true scale, sampled sharp bilinear */
    return fabsf(h->n - r) <= 0.15f * h->n ? r : h->n;
}

float hud_text(hud *h, float x, float y, const char *str, const float rgba[4])
{
    float X = sx_(h, x), Y = sy_(h, y), X0 = X, aw, ah, n = font_scale(h);
    if (!h->font_tex) return 0;
    aw = (float)(16 * h->font_sw); ah = (float)(8 * h->font_sh);
    const int smooth = h->antialias && h->font_aa;
    if (smooth) {
        rb_texture(0, h->font_aa);
        h->U.u_sharp = fmaxf(n / 3.0f, 1.0f);
    } else {   /* The original look uses exact pixel blocks at whole-number scales. */
        int whole = fabsf(n - floorf(n + 0.5f)) < 0.01f || !h->font_tex3;
        rb_texture(0, whole ? h->font_tex : h->font_tex3);
        h->U.u_sharp = whole ? n : 0.0f;
    }
    h->U.u_textured = 1;
    h->U.u_smooth = 0;
    X = floorf(X + 0.5f); Y = floorf(Y + 0.5f);   /* on the pixel grid */
    memcpy(h->U.u_tint, rgba, sizeof h->U.u_tint);
    for (; *str; str++) {
        int c = (unsigned char)*str & 127, w = h->glyph_w[c];
        float u = (float)((c % 16) * h->font_sw), v = (float)((c / 16) * h->font_sh), gx = floorf(X + 0.5f);
        if (w <= 0) { X += (float)h->cell_w * 0.5f * n; continue; }
        const float pad = smooth ? fminf(0.5f / n, 1.0f / 3.0f) : 0.0f;
        const float ext = pad * n;
        quad_px(h, gx - ext, Y - ext, gx + (float)w * n + ext, Y + (float)h->font_h * n + ext,
                (u - pad) / aw, (v - pad) / ah, (u + (float)w + pad) / aw, (v + (float)h->font_h + pad) / ah);
        X += (float)w * n;
    }
    h->U.u_sharp = 0.0f;
    return (X - X0) / h->k;
}

void hud_sprite_smooth(hud_sprite *s, int on)
{
    if (!s->tex) return;
    s->smooth = on;
    rb_tex_filter(s->tex, on ? RB_LINEAR : RB_NEAREST, on ? RB_LINEAR : RB_NEAREST);
}

void hud_draw_window_v(hud *h, const hud_sprite *s, float v0, float height, float x, float y)
{
    static const float one[4] = {1, 1, 1, 1};
    if (!s->tex || s->h <= 0) return;
    const float first = fmaxf(0, v0), last = fminf(v0 + height, (float)s->h);
    if (last <= first) return;
    bind_sprite(h, s, 1.0f);
    h->U.u_textured = 1;
    h->U.u_smooth = s->smooth;
    memcpy(h->U.u_tint, one, sizeof h->U.u_tint);
    {
        float X = sx_(h, x), Y = sy_(h, y) + (first - v0) * h->n;
        quad_px(h, X, Y, X + (float)s->w * h->n, Y + (last - first) * h->n,
                0, first / (float)s->h, 1, last / (float)s->h);
    }
}

void hud_lines(hud *h, const float *seg, int n, float wpx, const float rgba[4])
{
    float *v;
    int i, m = 0;
    if (n <= 0) return;
    v = malloc((size_t)n * 24 * sizeof *v);
    if (!v) return;
    for (i = 0; i < n; i++) {
        float X0 = h->ox + seg[i * 4] * h->k, Y0 = seg[i * 4 + 1] * h->ky, X1 = h->ox + seg[i * 4 + 2] * h->k, Y1 = seg[i * 4 + 3] * h->ky;
        float dx = X1 - X0, dy = Y1 - Y0, len = sqrtf(dx * dx + dy * dy), nx, ny, *q = v + m * 24;
        float ax, ay, bx, by, cx, cy, ex, ey;
        if (len < 1e-3f) continue;
        nx = -dy / len * wpx * 0.5f; ny = dx / len * wpx * 0.5f;
        ax = X0 + nx; ay = Y0 + ny; bx = X1 + nx; by = Y1 + ny; cx = X1 - nx; cy = Y1 - ny; ex = X0 - nx; ey = Y0 - ny;
#define CX(x) ((x) / (float)h->vw * 2.0f - 1.0f)
#define CY(y) (1.0f - (y) / (float)h->vh * 2.0f)
        q[0] = CX(ax); q[1] = CY(ay); q[4] = CX(bx); q[5] = CY(by); q[8] = CX(cx); q[9] = CY(cy);
        q[12] = CX(ax); q[13] = CY(ay); q[16] = CX(cx); q[17] = CY(cy); q[20] = CX(ex); q[21] = CY(ey);
#undef CX
#undef CY
        q[2] = q[3] = q[6] = q[7] = q[10] = q[11] = q[14] = q[15] = q[18] = q[19] = q[22] = q[23] = 0;
        m++;
    }
    if (m) {   /* one upload and one draw for the lot (a draw per line stalled on the shared buffer) */
        h->U.u_textured = 0;
        h->U.u_smooth = 0;
        memcpy(h->U.u_tint, rgba, sizeof h->U.u_tint);
        {   /* through the ring, in parts that fit it */
            int done = 0, per = (int)(HUD_RING / (24 * sizeof(float)));
            while (done < m) { int k = m - done < per ? m - done : per; hud_put(h, v + (size_t)done * 24, k * 6); done += k; }
        }
    }
    free(v);
}

void hud_line(hud *h, float x0, float y0, float x1, float y1, float wpx, const float rgba[4])
{
    float X0 = h->ox + x0 * h->k, Y0 = y0 * h->ky, X1 = h->ox + x1 * h->k, Y1 = y1 * h->ky;
    float dx = X1 - X0, dy = Y1 - Y0, len = sqrtf(dx * dx + dy * dy), nx, ny, v[24];
    float ax, ay, bx, by, cx, cy, ex, ey;
    if (len < 1e-3f) return;
    nx = -dy / len * wpx * 0.5f; ny = dx / len * wpx * 0.5f;
    ax = X0 + nx; ay = Y0 + ny; bx = X1 + nx; by = Y1 + ny; cx = X1 - nx; cy = Y1 - ny; ex = X0 - nx; ey = Y0 - ny;
#define CX(x) ((x) / (float)h->vw * 2.0f - 1.0f)
#define CY(y) (1.0f - (y) / (float)h->vh * 2.0f)
    v[0] = CX(ax); v[1] = CY(ay); v[4] = CX(bx); v[5] = CY(by); v[8] = CX(cx); v[9] = CY(cy);
    v[12] = CX(ax); v[13] = CY(ay); v[16] = CX(cx); v[17] = CY(cy); v[20] = CX(ex); v[21] = CY(ey);
#undef CX
#undef CY
    v[2] = v[3] = v[6] = v[7] = v[10] = v[11] = v[14] = v[15] = v[18] = v[19] = v[22] = v[23] = 0;
    h->U.u_textured = 0;
    h->U.u_smooth = 0;
    memcpy(h->U.u_tint, rgba, sizeof h->U.u_tint);
    hud_put(h, v, 6);
}

void hud_circle(hud *h, float cx, float cy, float r, float wpx, const float rgba[4])
{
    int i, n = 64;
    for (i = 0; i < n; i++) {
        float a0 = (float)i / (float)n * 6.2831853f, a1 = (float)(i + 1) / (float)n * 6.2831853f;
        hud_line(h, cx + cosf(a0) * r, cy + sinf(a0) * r, cx + cosf(a1) * r, cy + sinf(a1) * r, wpx, rgba);
    }
}

float hud_text_width(hud *h, const char *str)
{
    float w = 0;
    if (!h->font_tex) return 0;
    for (; *str; str++) {
        int c = (unsigned char)*str & 127;
        w += h->glyph_w[c] > 0 ? (float)h->glyph_w[c] : (float)h->cell_w * 0.5f;
    }
    return w * font_scale(h) / h->k;
}

float hud_text_height(hud *h)
{
    return h->font_tex ? (float)h->font_h * font_scale(h) / h->k : 0.0f;
}
