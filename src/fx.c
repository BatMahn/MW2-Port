/*
 * fx.c - weapon effects (see fx.h).
 */
#include "fx.h"
#include "bwd.h"
#include "mech3d.h"
#include "dos_raster.h"
#include "wtb.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* engine 0x1025b168: { duration ticks, ?, sound, ?, light, needs object, ? } per type */
static const int TABLE[FX_TYPES][3] = {   /* duration, sound, light */
    {271, 251, 0}, {271, 251, 0}, {271, 251, 0}, {253, 210, 1}, {253, 210, 1}, {90, 250, 0},
    {579, 235, 1}, {398, 188, 0}, {90, 248, 0}, {162, 239, 0}, {0, -1, 0}, {1810, -1, 0},
    {398, 210, 1}, {579, 246, 1}, {72, 249, 0}, {72, 249, 0}, {72, 249, 0}, {108, 255, 1},
    {144, 252, 0}, {362, 210, 1}, {362, 210, 1}, {579, 235, 1}, {5430, 209, 1}, {36, -1, 0},
    {36, -1, 0}, {72, -1, 0}, {36, -1, 0}, {36, -1, 0}, {36, -1, 0}, {36, -1, 0},
    {36, -1, 0}, {36, -1, 0},
};

/* DOS MW2.EXE 0x9f900, first field of the 28-byte effect records. */
static const int dos_duration[FX_TYPES] = {
    273, 273, 273, 254, 254, 91, 582, 400, 91, 163, 0, 1820, 400, 582, 72, 72,
    72, 109, 145, 364, 364, 582, 5460, 36, 36, 72, 36, 36, 36, 36, 36, 36,
};

/* engine weapon table 0x1025a6c0 (0x58 per weapon): +0x08, +0x0c */
static const signed char MUZZLE[31][2] = {
    {26, 27}, {26, 27}, {26, 27}, {26, 27}, {26, 27}, {26, 27}, {26, 27}, {26, 27}, {26, 27}, {26, 27},
    {23, 24}, {23, 24}, {23, 24}, {23, 24}, {23, 24}, {23, 24}, {23, 24}, {23, 24}, {23, 24}, {23, 24},
    {-1, -1}, {30, 31}, {28, 29}, {28, 29}, {28, 29}, {28, 29}, {28, 29}, {28, 29}, {23, 24}, {23, 24},
    {-1, -1},
};
int fx_muzzle(int weapon, int k) { return weapon >= 0 && weapon < 31 && (k == 0 || k == 1) ? MUZZLE[weapon][k] : -1; }

int fx_duration(int type, int dos) { return type >= 0 && type < FX_TYPES ? (dos ? dos_duration[type] : TABLE[type][0]) : 0; }
int fx_sound(int type) { return type >= 0 && type < FX_TYPES ? TABLE[type][1] : -1; }
int fx_light(int type) { return type >= 0 && type < FX_TYPES ? TABLE[type][2] : 0; }

static int rd16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

int fx_impact_type(int visual, int flags)
{
    int t = visual & 0xFF;
    if (visual < 0 || t >= 0x20) return -1;
    switch (t) {
    case 0: case 1: case 2:   /* lasers */
        if (flags & FX_HIT_PLAYER) t = 0x0e + t;
        else if (flags & FX_HIT_GROUND) t = 9;
        break;
    case 3: case 4:           /* missiles */
        if (flags & FX_HIT_GROUND) t = 0x0c;
        else if (flags & FX_HIT_PLAYER) t = 0x11;
        else if (flags & FX_HIT_STRUCT) t = t == 3 ? 0x13 : 0x14;
        break;
    case 5:                   /* bullets */
        if (flags & FX_HIT_UNIT) t = 8;
        else if (flags & FX_HIT_GROUND) t = 9;
        else if (flags & FX_HIT_PLAYER) t = 0x12;
        break;
    case 6:                   /* PPC */
        if (flags & FX_HIT_GROUND) t = 0x15;
        break;
    case 0x0b:                /* slugs: their own handler (0x10046d40), not decoded */
        return -1;
    default:
        break;
    }
    return t;
}

/* a 0x8000 / 0xb000 card's polygons (0x10026e80), not the 0x3000 billboard: pool slot si of the type */
static void card_polys(fx_defs *d, int type, int si, const wtb_object *o, const float sc3[3])
{
    int pq, vq, cq;
    if (o->poly_count <= 0 || !(o->polys[0].color & 0x8000)) return;
    for (pq = 0; pq < o->poly_count && d->card_n[type][si] < 2; pq++) {
        const wtb_poly *pp = &o->polys[pq];
        int ci = d->card_n[type][si];
        if (pp->n < 3 || pp->n > 4) continue;
        for (vq = 0; vq < pp->n; vq++) {
            const wtb_vertex *vv = &o->verts[pp->idx[vq]];
            d->card_v[type][si][ci][vq][0] = (float)vv->x * sc3[0];
            d->card_v[type][si][ci][vq][1] = (float)vv->y * sc3[1];
            d->card_v[type][si][ci][vq][2] = (float)vv->z * sc3[2];
            d->card_uv[type][si][ci][vq][0] = (float)vv->a / 64.0f;
            d->card_uv[type][si][ci][vq][1] = (float)vv->b / 64.0f;
        }
        if (pp->n == 3) for (cq = 0; cq < 3; cq++) { d->card_v[type][si][ci][3][cq] = d->card_v[type][si][ci][2][cq]; if (cq < 2) d->card_uv[type][si][ci][3][cq] = d->card_uv[type][si][ci][2][cq]; }
        for (cq = 0; cq < 3; cq++) d->card_nrm[type][si][ci][cq] = -pp->normal[cq];
        d->card_nv[type][si][ci] = pp->n;
        d->card_n[type][si]++;
    }
}

static void fx_load_dos_billboard(fx_dos_billboard *billboard, const wtb_object *object,
                                  const float scale[3], int draw_flags)
{
    if (!object->poly_count) return;
    const wtb_poly *poly = &object->polys[0];
    if ((poly->color & 0xf000) != 0x3000 || poly->n != 3) return;
    const wtb_vertex *foot = NULL, *top = NULL, *side = NULL;
    for (int i = 0; i < poly->n; i++) {
        const wtb_vertex *v = &object->verts[poly->idx[i]];
        if (v->a) side = v;
        else if (v->b) foot = v;
        else top = v;
    }
    if (!foot || !top || !side) return;
    const wtb_vertex *corners[] = {foot, top, side};
    int32_t *points[] = {billboard->foot, billboard->top, billboard->side};
    for (int i = 0; i < 3; i++) {
        points[i][0] = (int32_t)(corners[i]->x * scale[0]);
        points[i][1] = (int32_t)(corners[i]->y * scale[1]);
        points[i][2] = (int32_t)(corners[i]->z * scale[2]);
    }
    billboard->texture = (poly->color >> 4) & 0xff;
    billboard->draw_flags = draw_flags;
    /* DOS 0x3b9d2/0x3ba04 tests the signs of the texture coordinates. */
    billboard->reverse = ((side->a | foot->b) & 0x8000) != 0;
    billboard->valid = 1;
}

/* Preserve both windings and their first vertices. A DOS type-3 card
 * uses the authored polygon for enhancement, just as a textured card does. */
void fx_dos_outline_load(fx_dos_outline *outline, const wtb_object *object,
                         const int32_t scale[3], unsigned draw_flags)
{
    *outline = (fx_dos_outline){.draw_flags = draw_flags};
    if (object->poly_count > FX_DOS_OUTLINE_FACES) return;
    for (int i = 0; i < object->poly_count; i++) {
        const wtb_poly *poly = &object->polys[i];
        if (poly->n < 3 || poly->n > 4) { outline->count = 0; return; }
        fx_dos_outline_face *face = &outline->face[i];
        face->count = poly->n;
        for (int j = 0; j < face->count; j++) {
            const wtb_vertex *v = &object->verts[poly->idx[j]];
            face->vertex[j][0] = (int32_t)((int64_t)v->x * (scale[0] ? scale[0] : 1));
            face->vertex[j][1] = (int32_t)((int64_t)v->y * (scale[1] ? scale[1] : 1));
            face->vertex[j][2] = (int32_t)((int64_t)v->z * (scale[2] ? scale[2] : 1));
        }
        int64_t edge[3], cross[3] = {0};
        for (int axis = 0; axis < 3; axis++)
            edge[axis] = (int64_t)face->vertex[1][axis] - face->vertex[0][axis];
        for (int j = 2; j < face->count && !(cross[0] || cross[1] || cross[2]); j++) {
            int64_t second[3];
            for (int axis = 0; axis < 3; axis++)
                second[axis] = (int64_t)face->vertex[j][axis] - face->vertex[1][axis];
            cross[0] = edge[1] * second[2] - edge[2] * second[1];
            cross[1] = edge[2] * second[0] - edge[0] * second[2];
            cross[2] = edge[0] * second[1] - edge[1] * second[0];
        }
        face->normal[0] = face->normal[1] = face->normal[2] = -1;
        dos_normalize_cross(cross, face->normal);
        outline->count++;
    }
}

int fx_dos_outline_place(const fx_dos_outline_face *face, const dos_matrix *pose,
                         const int32_t eye[3], int32_t placed[4][3])
{
    dos_matrix_point(pose, face->vertex[0], placed[0]);
    if (!dos_placed_face_front(face->normal, pose, placed[0], eye)) return 0;
    for (int i = 1; i < face->count; i++) dos_matrix_point(pose, face->vertex[i], placed[i]);
    return face->count;
}

/* DOS appends XPLO entries in include order, including repeated
 * records. TEALSCN1 includes TEALSHT1 both before and after MW2_SHT1. */
static int fx_scene_pools(prj_archive *a, const char *scene, const char **names, int *second)
{
    prj_record record;
    int n = 0;
    if (scene && prj_read_named(a, "BWD", scene, &record) == PRJ_OK) {
        const int count = bwd_chunks(record.data, record.size, NULL, 0);
        bwd_chunk *chunks = count > 0 ? calloc((size_t)count, sizeof *chunks) : NULL;
        if (chunks) {
            bwd_chunks(record.data, record.size, chunks, count);
            for (int i = 0; i < count && n < FX_LIVE; i++) {
                uint16_t id;
                char name[11];
                if (bwd_incl(&chunks[i], &id, name) != 0) continue;
                if (!strcasecmp(name, "MW2_SHT1")) names[n++] = "MW2_SHT1";
                else if (!strcasecmp(name, "MW2_SHT2")) {
                    names[n++] = "MW2_SHT2";
                    *second = 1;
                } else if (!strcasecmp(name, "TEALSHT1")) names[n++] = "TEALSHT1";
            }
            free(chunks);
        }
        prj_record_free(&record);
    }
    if (!n) names[n++] = "MW2_SHT1";
    return n;
}

/* 0x37f60 measures the scaled model in all three axes. A card can be
 * edge-on in XY, so its projected width and height can miss a dimension. */
int32_t fx_dos_model_radius(wtb_model *model, const int32_t scale[3])
{
    if (model->object_count == 0) return 0;
    wtb_object *o = &model->objects[model->object_count - 1];
    const int32_t sx = scale[0] ? scale[0] : 1;
    const int32_t sy = scale[1] ? scale[1] : 1;
    const int32_t sz = scale[2] ? scale[2] : 1;
    for (int i = 0; i < o->vert_count; i++) {
        o->verts[i].x = (int32_t)((int64_t)o->verts[i].x * sx);
        o->verts[i].y = (int32_t)((int64_t)o->verts[i].y * sy);
        o->verts[i].z = (int32_t)((int64_t)o->verts[i].z * sz);
    }
    int32_t sphere[4];
    mech3d_dos_model_sphere(o, sphere);
    return sphere[3] > 0 && sphere[3] <= INT32_MAX / 2 ? sphere[3] : 0;
}

static int fx_append_pool(prj_archive *a, const char *pool, const char *dos_scene, fx_defs *d)
{
    prj_record r;
    bwd_chunk *c;
    int n, k, model = -1, scale = 1;
    float sc3[3] = {1, 1, 1};
    int32_t dos_scale[3] = {1, 1, 1};
    /* Pool objects are stored as OBJ and XPLO pairs. */
    int draw_flags = 0;
    if (prj_read_named(a, "BWD", pool, &r) != PRJ_OK) return -1;
    n = bwd_chunks(r.data, r.size, NULL, 0);
    c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
    if (!c) { prj_record_free(&r); return -1; }
    bwd_chunks(r.data, r.size, c, n);
    for (k = 0; k < n; k++) {
        if (strcmp(c[k].tag, "OBJ") == 0 && c[k].size >= 52) {
            model = (uint16_t)rd16(c[k].data + 48);
            draw_flags = (uint16_t)rd16(c[k].data + 42);
            scale = (int32_t)(c[k].data[6] | c[k].data[7] << 8 | c[k].data[8] << 16 | (uint32_t)c[k].data[9] << 24);   /* OBJ scale x */
            if (scale < 1) scale = 1;
            {
                int q;
                for (q = 0; q < 3; q++) {
                    const uint8_t *d3 = c[k].data + 6 + 4 * q;
                    dos_scale[q] = (int32_t)(d3[0] | d3[1] << 8 | d3[2] << 16 | (uint32_t)d3[3] << 24);
                    sc3[q] = (float)dos_scale[q];
                    if (sc3[q] == 0) sc3[q] = 1;   /* 0x100420b0: 0 -> 1 */
                }
            }
        }
        else if (strcmp(c[k].tag, "XPLO") == 0 && c[k].size >= 6) {
            int texslot = rd16(c[k].data + 2), type = rd16(c[k].data + 4);
            int si;
            if (type < 0 || type >= FX_TYPES) continue;
            if (dos_scene && d->dos_pool_count >= FX_LIVE) break;
            si = d->slots[type]++;
            fx_pool_slot *slot = dos_scene ? &d->dos_pool[d->dos_pool_count++] : NULL;
            if (slot) {
                slot->type = type;
                slot->radius = d->dos_radius[type];
            }
            if (si < FX_CARD_SLOTS)
                d->dos_restart[type][si] = texslot < 512 ? texslot : -1;
            if (si > 0 && si < FX_CARD_SLOTS && model >= 0 &&
                (d->card_n[type][0] > 0 || d->dos_billboard[type][0].valid || d->dos_outline[type][0].count)) {
                prj_record mr;
                if (prj_read(a, prj_find_type(a, "POLY"), model, &mr) == 0) {
                    wtb_model m;
                    if (wtb_parse(mr.data, mr.size, &m) == 0) {
                        if (m.object_count > 0) {
                            card_polys(d, type, si, &m.objects[0], sc3);
                            if (dos_scene) {
                                fx_load_dos_billboard(&d->dos_billboard[type][si], &m.objects[0], sc3, draw_flags);
                                fx_dos_outline_load(&d->dos_outline[type][si], &m.objects[m.object_count - 1], dos_scale, draw_flags);
                                slot->radius = fx_dos_model_radius(&m, dos_scale);
                            }
                        }
                        wtb_free(&m);
                    }
                    prj_record_free(&mr);
                }
            }
            if (si == 0) {
                prj_record mr;
                d->anim[type] = texslot >= 0 && texslot < 512 ? texslot : -1;
                if (model >= 0 && prj_read(a, prj_find_type(a, "POLY"), model, &mr) == 0) {   /* card size */
                    wtb_model m;
                    if (wtb_parse(mr.data, mr.size, &m) == 0 && m.object_count > 0) {
                        const wtb_object *o = &m.objects[0];
                        int mnx = 1 << 30, mxx = -(1 << 30), mny = 1 << 30, mxy = -(1 << 30), v;
                        for (v = 0; v < o->vert_count; v++) {
                            if (o->verts[v].x < mnx) mnx = o->verts[v].x;
                            if (o->verts[v].x > mxx) mxx = o->verts[v].x;
                            if (o->verts[v].y < mny) mny = o->verts[v].y;
                            if (o->verts[v].y > mxy) mxy = o->verts[v].y;
                        }
                        if (o->vert_count) { d->half_w[type] = (float)(mxx - mnx) * 0.5f * (float)scale; d->half_h[type] = (float)(mxy - mny) * 0.5f * (float)scale; }
                        if (o->poly_count > 0 && (o->polys[0].color & 0xf000) == 0x3000) {   /* 0x10026fc7 -> 0x1002a8e0 */
                            int ft = -1, tp = -1, q;
                            for (q = 0; q < o->polys[0].n; q++) {
                                const wtb_vertex *vv = &o->verts[o->polys[0].idx[q]];
                                if (vv->a != 0) continue;
                                if (vv->b == 0) tp = o->polys[0].idx[q]; else ft = o->polys[0].idx[q];
                            }
                            if (ft >= 0 && tp >= 0) {
                                d->bb[type] = 1;
                                d->bb_foot[type][0] = (float)(o->verts[ft].x * scale); d->bb_foot[type][1] = (float)(o->verts[ft].y * scale); d->bb_foot[type][2] = (float)(o->verts[ft].z * scale);
                                d->bb_top[type][0] = (float)(o->verts[tp].x * scale); d->bb_top[type][1] = (float)(o->verts[tp].y * scale); d->bb_top[type][2] = (float)(o->verts[tp].z * scale);
                            }
                        }
                        /* the card's colour picks its texture slot: bit 15 set -> 0x100 + low byte (DEATH0,
                         * JET0, MZL0); otherwise bits 4-11 (LAS0, XPL0, PPC0, BUL0: equal to XPLO's field) */
                        if (o->poly_count > 0 && (o->polys[0].color & 0x8000)) d->anim[type] = 0x100 | (o->polys[0].color & 0xFF);
                        card_polys(d, type, 0, o, sc3);
                        if (dos_scene) {
                            fx_load_dos_billboard(&d->dos_billboard[type][0], o, sc3, draw_flags);
                            fx_dos_outline_load(&d->dos_outline[type][0], &m.objects[m.object_count - 1], dos_scale, draw_flags);
                            slot->radius = d->dos_radius[type] = fx_dos_model_radius(&m, dos_scale);
                        }
                        wtb_free(&m);
                    }
                    prj_record_free(&mr);
                }
            }
        }
    }
    free(c);
    prj_record_free(&r);
    return 0;
}

int fx_load(prj_archive *a, const char *dos_scene, fx_defs *d)
{
    prj_record r;
    bwd_chunk *c;
    int n, k, run[FX_FRAMES], nrun = 0, run_closed = 0;
    memset(d, 0, sizeof *d);
    for (k = 0; k < FX_TYPES; k++) d->anim[k] = -1;

    const char *pools[FX_LIVE];
    int second = 0;
    const int pool_count = fx_scene_pools(a, dos_scene, pools, &second);
    if (prj_read_named(a, "BWD", second ? "MW2_XPL2" : "MW2_XPL1", &r) == 0) {
        n = bwd_chunks(r.data, r.size, NULL, 0);
        c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
        if (c) {
            bwd_chunks(r.data, r.size, c, n);
            for (k = 0; k < n; k++) {
                if (strcmp(c[k].tag, "BMPJ") == 0 && c[k].size >= 2) {
                    if (run_closed) { nrun = 0; run_closed = 0; }   /* a new run of frames */
                    if (nrun < FX_FRAMES) run[nrun++] = (uint16_t)rd16(c[k].data);
                } else if (strcmp(c[k].tag, "BMID") == 0 && c[k].size >= 2) {
                    fx_anim *an = &d->tex[(uint16_t)rd16(c[k].data) & 0x1FF];
                    memcpy(an->cel, run, sizeof run);
                    an->frames = nrun;
                    an->rate = 45;   /* engine default (0x1002d150) */
                    run_closed = 1;
                } else if (strcmp(c[k].tag, "BSEC") == 0 && c[k].size >= 4) {
                    int slot = (uint16_t)rd16(c[k].data) & 0x1FF, rate = rd16(c[k].data + 2);
                    if (rate > 0) d->tex[slot].rate = rate;
                }
            }
            free(c);
        }
        prj_record_free(&r);
    }

    for (int i = 0; i < pool_count; i++)
        if (fx_append_pool(a, pools[i], dos_scene, d) != 0) return -1;
    return 0;
}

int fx_detail_low;
int fx_spawn(fx_world *w, const fx_defs *d, int type, const float pos[3], int32_t now, int dos)
{
    int k, alive = 0, near = 0, free_i = -1, slot;
    uint32_t used = 0;
    const int duration = fx_duration(type, dos);
    if (duration <= 0 || d->slots[type] <= 0) return -1;
    for (k = 0; k < FX_LIVE; k++) {
        const fx_live *e = &w->e[k];
        if (!e->alive) { if (free_i < 0) free_i = k; continue; }
        if (e->type != type) continue;
        alive++;
        if (e->slot >= 0 && e->slot < 32) used |= 1u << e->slot;
        if (type < 0x17) {   /* High detail allows two existing neighbours within 5 m, low detail allows none. */
            float dx = e->pos[0] - pos[0], dy = e->pos[1] - pos[1], dz = e->pos[2] - pos[2];
            int nearby;
            if (dos) {   /* 0x51186 measures distance as (4 * max + mid + min) / 4. */
                dx = fabsf((float)(int32_t)e->pos[0] - (float)(int32_t)pos[0]);
                dy = fabsf((float)(int32_t)e->pos[1] - (float)(int32_t)pos[1]);
                dz = fabsf((float)(int32_t)e->pos[2] - (float)(int32_t)pos[2]);
                nearby = dx + dy + dz + 3.0f * fmaxf(dx, fmaxf(dy, dz)) < 2000.0f;
            } else {
                nearby = dx * dx + dy * dy + dz * dz < 500.0f * 500.0f;
            }
            if (nearby && ++near > (fx_detail_low ? 0 : 2)) return -1;
        }
    }
    if (alive >= d->slots[type] || free_i < 0) return -1;   /* no free pool slot of the type */
    for (slot = 0; slot < 31 && (used >> slot & 1); slot++) {}   /* 0x10045d00: the type's first free pool entry (pool order) */
    w->e[free_i].slot = slot;
    w->e[free_i].type = type;
    w->e[free_i].alive = 1;
    memcpy(w->e[free_i].pos, pos, sizeof w->e[free_i].pos);
    w->e[free_i].start = now;
    w->e[free_i].end = now + duration;
    w->e[free_i].dos = dos;
    w->e[free_i].dos_restart = dos && slot < FX_CARD_SLOTS ? d->dos_restart[type][slot] : -1;
    /* 0x513f4 restarts the XPLO texture slot. Multiple models can share it. */
    if (w->e[free_i].dos_restart >= 0)
        w->dos_anim_start[w->e[free_i].dos_restart] = now + 1;
    return free_i;
}

void fx_update(fx_world *w, int32_t now)
{
    int k;
    for (k = 0; k < FX_LIVE; k++) {
        fx_live *e = &w->e[k];
        if (!e->alive || now < e->end) continue;
        e->alive = 0;
        if (e->dos_restart >= 0) w->dos_anim_start[e->dos_restart] = 0;
    }
}

int fx_spawn_dos(fx_world *w, const fx_defs *d, int type, const float pos[3], int32_t now, int after_pass)
{
    /* 0x51684 releases expired slots after area damage. Wreck effects can
     * already reuse them, whereas earlier projectile impacts cannot. */
    if (after_pass) fx_update(w, now);
    int i = fx_spawn(w, d, type, pos, now, 1);
    /* 0x5137e adds this frame to the lifetime. Only effects born before
     * the pass are charged the frame immediately. */
    if (i >= 0) w->e[i].end += after_pass;
    return i;
}

const fx_dos_billboard *fx_billboard(const fx_defs *d, const fx_live *e)
{
    if (!e->dos || e->slot < 0 || e->slot >= FX_CARD_SLOTS) return NULL;
    const fx_dos_billboard *billboard = &d->dos_billboard[e->type][e->slot];
    return billboard->valid ? billboard : NULL;
}

const fx_dos_outline *fx_outline(const fx_defs *d, const fx_live *e)
{
    if (!e->dos || e->slot < 0 || e->slot >= FX_CARD_SLOTS) return NULL;
    const fx_dos_outline *outline = &d->dos_outline[e->type][e->slot];
    return outline->count ? outline : NULL;
}

int fx_frame(const fx_defs *d, const fx_world *w, const fx_live *e, int32_t now)
{
    if (!e->alive) return -1;
    const fx_dos_billboard *billboard = fx_billboard(d, e);
    const int slot = billboard ? billboard->texture : d->anim[e->type];
    if (slot < 0) return -1;
    const fx_anim *an = &d->tex[slot];
    if (an->frames <= 0) return -1;
    const int32_t start = w->dos_anim_start[slot];
    const int32_t elapsed = billboard ? start ? now + 1 - start : 0 : now - e->start;
    const int frame = elapsed / (an->rate > 0 ? an->rate : 45);
    /* Mode 2 stops at the end of the animation (0x37b26). The effect
     * object can outlive it, but 0x378af then skips the texture. */
    if (billboard && frame >= an->frames) return -1;
    return an->cel[frame % an->frames];
}
