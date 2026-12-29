/* mech3d.c - see mech3d.h. */
#include "development.h"
#include "mech3d.h"
#include "bwd.h"
#include "anim.h"
#include "mek.h"
#include "dos_matrix.h"
#include <ctype.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_NODES 256

typedef struct {
    int     present;
    int16_t parent;
    int32_t offset[3];
    uint16_t model, objtype;
} node;

/* Position of node i; parents missing from a reduced set come from set 0. */
static int world_pos(const node *nodes, const node *base, int i, int32_t out[3], int depth)
{
    const node *nd;
    int k;
    if (i < 0 || i >= MAX_NODES || depth > MAX_NODES) return -1;
    nd = nodes[i].present ? &nodes[i] : (base[i].present ? &base[i] : NULL);
    if (!nd) return -1;
    if (nd->parent < 0 || nd->parent == i) {
        for (k = 0; k < 3; k++) out[k] = nd->offset[k];
        return 0;
    }
    if (world_pos(nodes, base, nd->parent, out, depth + 1) != 0) return -1;
    for (k = 0; k < 3; k++) out[k] += nd->offset[k];
    return 0;
}

int mech3d_lod;
int mech3d_dos_hips;
int world3d_density_low;
int world3d_scrg_step;
static int mech3d_load_repr(prj_archive *a, const char *record, int repr, mech3d *out);
static void mounts_local(mech3d *m);
/* The engine keeps ONE skeleton per object and a level of detail only swaps each node's geometry (3Dfx 0x10026430: node
 * table +0x08 + repr x 4 = the geometry for that representation; the node transforms stay) - so a lower representation,
 * and the cockpit set (repr 4), hang on the full model's (repr 0) node offsets, animation bindings and eye node. DOSBox:
 * the Timber Wolf's struts on its own repr-4 skeleton matched the DOS capture at IoU 0.05 (0.48 with the eye moved),
 * on the repr-0 skeleton 0.74. */
void mech3d_use_skeleton(mech3d *dst, const mech3d *src)
{
    dst->skel_count = src->skel_count;
    dst->dos_root_type = src->dos_root_type;
    memcpy(dst->skel_index, src->skel_index, sizeof src->skel_index);
    memcpy(dst->skel_parent, src->skel_parent, sizeof src->skel_parent);
    memcpy(dst->skel_offset, src->skel_offset, sizeof src->skel_offset);
    memcpy(dst->dos_skel_group, src->dos_skel_group, sizeof dst->dos_skel_group);
    dst->bind_count = src->bind_count;
    memcpy(dst->bind_node, src->bind_node, sizeof src->bind_node);
    memcpy(dst->bind_track, src->bind_track, sizeof src->bind_track);
    dst->dos_thng_count = src->dos_thng_count;
    memcpy(dst->dos_thng_node, src->dos_thng_node, sizeof src->dos_thng_node);
    dst->eye_node = src->eye_node; dst->twist_node = src->twist_node; dst->pitch_node = src->pitch_node;
    dst->mgeo_id = src->mgeo_id;
    dst->centre_h = src->centre_h;
    dst->unit_class = src->unit_class;
    memcpy(dst->pofo_node, src->pofo_node, sizeof src->pofo_node);
}
static int load_on_full_skeleton(prj_archive *a, const char *record, int repr, mech3d *out)
{
    mech3d full;
    if (mech3d_load_repr(a, record, repr, out) != 0) return -1;
    if (repr > 0 && mech3d_load_repr(a, record, 0, &full) == 0) {
        if (full.skel_count > 0) mech3d_use_skeleton(out, &full);
        mech3d_free(&full);
    }
    return 0;
}
int mech3d_load(prj_archive *a, const char *record, int repr, mech3d *out)
{
    if (repr == 0 && mech3d_lod > 0 && load_on_full_skeleton(a, record, mech3d_lod, out) == 0) { mounts_local(out); return 0; }   /* DISPLAY DETAIL low */
    if (mech3d_load_repr(a, record, repr, out) != 0) return -1;
    mounts_local(out);
    return 0;
}

int mech3d_read_mgeo(prj_archive *a, const mech3d *m, const char *record, prj_record *out)
{
    if (mech3d_dos_hips && m->mgeo_id > 0) {
        int rc = prj_read(a, prj_find_type(a, "MGEO"), m->mgeo_id, out);
        if (rc != PRJ_ERR_NOT_FOUND) return rc;
    }
    return prj_read_named(a, "MGEO", record, out);
}

static int mech3d_load_repr(prj_archive *a, const char *record, int repr, mech3d *out)
{
    prj_record rec;
    bwd_chunk *chunks = NULL;
    node *nodes = NULL, *root_set = NULL;
    int n, k, set = 0, marked_sets = 0, poly_type, rc = -1, i;

    memset(out, 0, sizeof *out);
    if (prj_read_named(a, "BWD", record, &rec) != PRJ_OK) return -1;
    poly_type = prj_find_type(a, "POLY");
    n = bwd_chunks(rec.data, rec.size, NULL, 0);
    nodes = calloc(MAX_NODES, sizeof *nodes);
    root_set = calloc(MAX_NODES, sizeof *root_set);
    if (n <= 0 || !nodes || !root_set || !(chunks = calloc((size_t)n, sizeof *chunks))) goto done;
    bwd_chunks(rec.data, rec.size, chunks, n);

    out->unit_class = 1;
    for (k = 0; k < n; k++) {
        if (strcmp(chunks[k].tag, "GP") == 0 && chunks[k].size >= 4)
            out->unit_class = (int16_t)(chunks[k].data[2] | chunks[k].data[3] << 8);
        if (mech3d_dos_hips && strcmp(chunks[k].tag, "REPR") == 0)
            marked_sets = 1;
    }

    /* DOS advances the detail level at each REPR marker. TURRETB and TURRETI
     * list two sets under one marker, so the later meshes replace the earlier ones.
     * The count-based loader uses DTBL's node count and a shared root. */
    {
        int per = 0, seen = 0, set_size;
        for (k = 0; k < n; k++)
            if (strcmp(chunks[k].tag, "DTBL") == 0 && chunks[k].size >= 8)
                per = chunks[k].data[4] | (chunks[k].data[5] << 8);
        if (per <= 1) goto done;
        set_size = per;
        if (marked_sets) set = -1;
        for (k = 0; k < n; k++) {
            bwd_obj o;
            node *dst = NULL;
            if (marked_sets && strcmp(chunks[k].tag, "REPR") == 0) { set++; continue; }
            if (bwd_obj_decode(&chunks[k], &o) != 0) continue;
            if (!marked_sets) {
                if (seen == set_size) { set++; seen = 0; set_size = per - 1; }
                seen++;
            }
            if (o.index < 0 || o.index >= MAX_NODES) goto done;
            if (set <= 0) dst = root_set;
            else if (set == repr) dst = nodes;
            if (!dst) continue;
            dst[o.index].present = 1;
            dst[o.index].parent = o.parent;
            memcpy(dst[o.index].offset, o.offset, sizeof o.offset);
            /* Mirror Cage places the Wolf dropship at RED_STD1. TURRETE's
             * dummy hull pivot offsets every visible and collidable piece
             * 93 m from that point, outside the repair vehicles. */
            if (o.index == 1 && strcasecmp(record, "TURRETE") == 0) {
                dst[o.index].offset[0] = 0;
                dst[o.index].offset[2] = 0;
            }
            dst[o.index].model = o.model;
            dst[o.index].objtype = o.objtype;
        }
    }
    out->repr_count = set + 1;
    /* Unspecified DOS exterior levels retain the full-detail meshes. */
    if (repr < 0 || (repr > set && !(marked_sets && repr <= 3))) goto done;
    if (repr == 0 || repr > set) memcpy(nodes, root_set, MAX_NODES * sizeof *nodes);

    /* The root survives representation changes. DOS submits its DUMMY
     * point even though the point produces no pixels. Class 0x70 holds
     * invisible skeleton nodes that are taken out of the world list. */
    const node *root = nodes[0].present ? &nodes[0] : &root_set[0];
    out->dos_root_type = root->objtype;
    if (root->present && root->parent <= 0 && (root->objtype & 0xf0) != 0x70) {
        prj_record model;
        if (prj_read(a, poly_type, root->model, &model) == PRJ_OK) {
            out->dos_root_point = strcasecmp(model.name, "DUMMY") == 0;
            prj_record_free(&model);
        }
    }

    for (i = 0; i < MAX_NODES; i++) {
        prj_record mr;
        mech3d_part *p;
        if (!nodes[i].present) continue;
        out->node_count++;
        if (prj_read(a, poly_type, nodes[i].model, &mr) != PRJ_OK) continue;
        if (strcasecmp(mr.name, "DUMMY") == 0) { prj_record_free(&mr); continue; }
        p = realloc(out->parts, (size_t)(out->part_count + 1) * sizeof *p);
        if (!p) { prj_record_free(&mr); goto done; }
        out->parts = p;
        p = &out->parts[out->part_count];
        memset(p, 0, sizeof *p);
        snprintf(p->model_name, sizeof p->model_name, "%s", mr.name);
        p->node = i;
        if (world_pos(nodes, root_set, i, p->pos, 0) != 0 || wtb_parse(mr.data, mr.size, &p->model) != 0) {
            prj_record_free(&mr);
            goto done;
        }
        prj_record_free(&mr);
        out->part_count++;
    }
    /* keep the node tree (requested set, falling back to set 0 for missing parents) */
    for (i = 0; i < MAX_NODES && out->skel_count < MECH3D_MAX_NODES; i++) {
        const node *nd = nodes[i].present ? &nodes[i] : (root_set[i].present ? &root_set[i] : NULL);
        if (!nd) continue;
        out->skel_index[out->skel_count] = (int16_t)i;
        out->skel_parent[out->skel_count] = nd->parent;
        memcpy(out->skel_offset[out->skel_count], nd->offset, sizeof nd->offset);
        out->skel_count++;
    }
    {   /* DOS 0x4f13e loads geometry through the skeleton's MGDF reference. */
        prj_record mg;
        for (k = 0; k < n; k++)
            if (strcmp(chunks[k].tag, "MGDF") == 0 && chunks[k].size >= 2)
                out->mgeo_id = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8));
        if (mech3d_read_mgeo(a, out, record, &mg) == PRJ_OK) {
            if (mg.size >= 4) out->centre_h = (int32_t)((uint32_t)mg.data[0] | ((uint32_t)mg.data[1] << 8) | ((uint32_t)mg.data[2] << 16) | ((uint32_t)mg.data[3] << 24));
            prj_record_free(&mg);
        }
    }
    /* the pilot's eye node: EYEO { i16 node } (engine 0x1003eabe) */
    out->eye_node = -1;
    for (k = 0; k < n; k++)
        if (strcmp(chunks[k].tag, "EYEO") == 0 && chunks[k].size >= 2)
            out->eye_node = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8));
    for (k = 0; k < 8; k++) out->pofo_node[k] = -1;
    for (k = 0; k < n; k++)
        if (strcmp(chunks[k].tag, "POFO") == 0 && chunks[k].size >= 4) {
            int nd = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8)), sl = (int16_t)(chunks[k].data[2] | (chunks[k].data[3] << 8));
            if (sl >= 0 && sl < 8) out->pofo_node[sl] = nd;
        }
    /* damage location groups: OBJL { i16 node, i16 group } */
    for (k = 0; k < n; k++)
        if (strcmp(chunks[k].tag, "OBJL") == 0 && chunks[k].size >= 4) {
            int nodei = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8));
            int grp = (int16_t)(chunks[k].data[2] | (chunks[k].data[3] << 8));
            for (i = 0; i < out->skel_count; i++)
                if (out->skel_index[i] == nodei) out->dos_skel_group[i] = (uint8_t)grp;
            for (i = 0; i < out->part_count; i++) {
                mech3d_part *p = &out->parts[i];
                if (p->node != nodei) continue;
                p->group = grp;
                p->objl = 1;
                if (p->model.object_count > 0)
                    mech3d_dos_model_sphere(&p->model.objects[0], p->dos_sphere);
            }
        }
    /* pieces with no OBJL group (JN1DECLL / JN1DECLR: the Jenner's arm decals) belong to the location of the nearest
     * grouped piece up the node tree - they went on floating when their arm was shot off */
    for (i = 0; i < out->part_count; i++) {
        int nd = out->parts[i].node, depth;
        if (out->parts[i].group) continue;
        for (depth = 0; depth < MECH3D_MAX_NODES && nd >= 0 && !out->parts[i].group; depth++) {
            int q, par = -1;
            for (q = 0; q < out->skel_count; q++) if (out->skel_index[q] == nd) { par = out->skel_parent[q]; break; }
            if (par < 0 || par == nd) break;
            for (q = 0; q < out->part_count; q++) if (out->parts[q].node == par && out->parts[q].group > 0) { out->parts[i].group = out->parts[q].group; break; }
            nd = par;
        }
    }
    /* torso node for twisting: the record's first THNG node (the engine's torso object, which the controller turns by the
     * twist and pitch: 0x10019310 -> SetObjRotation(torso, pitch, twist, 0)), its second the pitch object (arms, a turret's
     * guns). Mechs: the node of the *_HEAD part either way; turrets have no *_HEAD (TURRETB's THNG 2, the body), so the port
     * never turned them - they fired from guns facing the way they were placed (user report, Wolf mission 2) */
    out->twist_node = out->pitch_node = -1;
    {
        int th = 0;
        for (k = 0; k < n; k++)
            if (strcmp(chunks[k].tag, "THNG") == 0 && chunks[k].size >= 2) {
                const int nd = (int16_t)(chunks[k].data[0] | (chunks[k].data[1] << 8));
                int q, ok = 0;
                for (q = 0; q < out->skel_count; q++) if (out->skel_index[q] == nd) ok = 1;
                if (ok) {
                    if (out->dos_thng_count < 2) out->dos_thng_node[out->dos_thng_count] = nd;
                    out->dos_thng_count++;
                    if (th == 0) out->twist_node = nd;
                    else if (th == 1) out->pitch_node = nd;
                }
                th++;
            }
    }
    {   /* the unit class (GP +2): only the player types with a torso controller turn these objects (players.c: classes 1-6 and
         * 8 UpdateMech, 3 UpdateArtillery); doors (7) have their own and turn nothing - a door's rotation keys are its own.
         * UpdateMech sets the pitch object first and the torso object last, so where both are one node (aircraft,
         * dropships, the Tarantula, the logic dummies) the torso's rotation stands and the pitch none */
        int gp_class = -1;
        for (k = 0; k < n; k++) if (strcmp(chunks[k].tag, "GP") == 0 && chunks[k].size >= 4) gp_class = (int16_t)(chunks[k].data[2] | chunks[k].data[3] << 8);
        if (gp_class == 7) out->twist_node = out->pitch_node = -1;
        if (out->pitch_node == out->twist_node) out->pitch_node = -1;
        if (gp_class == 7) goto no_head_twist;
    }
    if (out->twist_node < 0)
        for (i = 0; i < out->part_count; i++) {
            size_t nl = strlen(out->parts[i].model_name);
            if (nl >= 5 && strcasecmp(out->parts[i].model_name + nl - 5, "_HEAD") == 0) { out->twist_node = out->parts[i].node; break; }
        }
no_head_twist:
    /* animation id and the TSK bindings "node;70,flags,track" */
    for (k = 0; k < n; k++) {
        const bwd_chunk *c = &chunks[k];
        if (strcmp(c->tag, "ANIM") == 0 && c->size >= 2) out->anim_id = c->data[0] | (c->data[1] << 8);
        if (strcmp(c->tag, "TSK") == 0 && c->size > 6 && out->bind_count < MECH3D_MAX_BINDS) {
            char txt[64];
            size_t l = c->size - 6 < sizeof txt - 1 ? c->size - 6 : sizeof txt - 1;
            int nodei, cmd, flags, track;
            memcpy(txt, c->data + 6, l);
            txt[l] = '\0';
            if (sscanf(txt, "%d;%d,%d,%d", &nodei, &cmd, &flags, &track) == 4) {
                out->anim_rate = cmd;   /* ticks per key (engine 0x1000dec0 "%ld,%d,%d"): 70 Timber Wolf, 45 Kit Fox, 37 Firemoth */
                out->bind_node[out->bind_count] = (int16_t)nodei;
                out->bind_track[out->bind_count] = (int16_t)track;
                out->bind_count++;
            }
        }
    }
    rc = out->part_count > 0 ? 0 : -1;
done:
    if (rc != 0) mech3d_free(out);
    free(chunks);
    free(nodes);
    free(root_set);
    prj_record_free(&rec);
    return rc;
}

void mech3d_free(mech3d *m)
{
    int i;
    for (i = 0; i < m->part_count; i++) { wtb_free(&m->parts[i].model); free(m->parts[i].hull); }
    free(m->parts);
    memset(m, 0, sizeof *m);
}

/* ---- world objects ----------------------------------------------------------- */

#include <math.h>

static int32_t rd32s(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); }

typedef struct {
    int     present;
    int16_t parent;
    int32_t offset[3];
    int32_t rotation[3];
    float   yaw;
    uint16_t model;
    int coll;
    int objtype;
    uint16_t draw_flags;
    int colour_task;
    int effect_pool;
    int thing, destroyed_variant, path_root;
    int dos_tex_offset;
    int32_t scale[3];
} wnode;

/* world transform of node i: position and accumulated yaw */
static int wpos(const wnode *n, int i, float out[3], float *yaw, int depth)
{
    float pp[3], py, c, s;
    if (i < 0 || i >= MAX_NODES * 4 || !n[i].present || depth > 64) return -1;
    if (n[i].parent < 0 || n[i].parent >= MAX_NODES * 4 || n[i].parent == i || !n[n[i].parent].present) {
        out[0] = (float)n[i].offset[0]; out[1] = (float)n[i].offset[1]; out[2] = (float)n[i].offset[2];
        *yaw = n[i].yaw;
        return 0;
    }
    if (wpos(n, n[i].parent, pp, &py, depth + 1) != 0) return -1;
    c = cosf(py * 3.14159265f / 180.0f);
    s = sinf(py * 3.14159265f / 180.0f);
    out[0] = pp[0] + c * (float)n[i].offset[0] + s * (float)n[i].offset[2];
    out[1] = pp[1] + (float)n[i].offset[1];
    out[2] = pp[2] - s * (float)n[i].offset[0] + c * (float)n[i].offset[2];
    *yaw = py + n[i].yaw;
    return 0;
}

/* DOS places the block's root first, then rounds each child position
 * against its placed parent. Rounding only the finished subtree can move
 * a child a centimetre off its original position. */
static int wpos_dos(const wnode *n, int i, const dos_matrix *placement, float placement_yaw,
                    dos_matrix *world, float *yaw, int depth)
{
    if (i < 0 || i >= MAX_NODES * 4 || !n[i].present || depth > 64) return -1;
    const int32_t *angle = n[i].rotation;
    dos_matrix local = dos_matrix_rotation(angle[0], angle[1], angle[2]);
    memcpy(local.p, n[i].offset, sizeof local.p);
    const int tilted = angle[0] != 0 || angle[2] != 0;
    const int parent = n[i].parent;
    if (parent < 0 || parent >= MAX_NODES * 4 || parent == i || !n[parent].present) {
        *world = placement ? dos_matrix_compose(placement, &local) : local;
        *yaw = placement_yaw + n[i].yaw;
        return tilted;
    }
    dos_matrix placed;
    float py;
    const int parent_tilted = wpos_dos(n, parent, placement, placement_yaw, &placed, &py, depth + 1);
    if (parent_tilted < 0) return -1;
    *world = dos_matrix_compose(&placed, &local);
    *yaw = py + n[i].yaw;
    return tilted || parent_tilted;
}

static int world3d_append_chunks(prj_archive *a, const char *record, const bwd_chunk *chunks,
                                 int n, int with_damaged, mech3d *out, const dos_matrix *dos_place, float block_yaw)
{
    int k, i, poly_type = prj_find_type(a, "POLY"), rc = -1, max = MAX_NODES * 4, scrg_obj = -1;
    int affl = 0, in_block = 0;
    wnode *nodes = calloc((size_t)max, sizeof *nodes);
    if (n <= 0 || !nodes) goto done;
    for (k = 0; k < n; k++) {
        bwd_obj o;
        bwd_tsk task;
        if (strcmp(chunks[k].tag, "BLK") == 0) in_block = 1;
        if (strcmp(chunks[k].tag, "ENDB") == 0) in_block = 0;
        if (strcmp(chunks[k].tag, "AFFL") == 0 && chunks[k].size >= 4) {
            int team = rd32s(chunks[k].data);
            affl = team >= 0 && team < 64 ? team : 0;
        }
        if (strcmp(chunks[k].tag, "XPLO") == 0 && chunks[k].size >= 6) {
            int index = chunks[k].data[0] | chunks[k].data[1] << 8;
            if (index < max) nodes[index].effect_pool = 1;
        }
        if (strcmp(chunks[k].tag, "GT") == 0 && chunks[k].size >= 20) {
            const uint8_t *d = chunks[k].data;
            int index = d[0] | d[1] << 8, destroyed = d[2] | d[3] << 8;
            if (index < max && (d[18] || d[19])) nodes[index].thing = 1;
            if (destroyed < max && destroyed != index) nodes[destroyed].destroyed_variant = 1;
            /* DOS loads the structure's models with the GT affiliation (0x3658b, 0x4fde0). */
            if (in_block && index < max) nodes[index].dos_tex_offset = affl;
            if (in_block && destroyed < max) nodes[destroyed].dos_tex_offset = affl;
        }
        if (bwd_tsk_decode(&chunks[k], &task) == 0 && task.node >= 0 && task.node < max) {
            if (task.type == 1) nodes[task.node].colour_task = 1;
            if (task.type == 5) nodes[task.node].path_root = 1;
        }
        if (bwd_obj_decode(&chunks[k], &o) != 0 || o.index < 0 || o.index >= max) continue;
        nodes[o.index].present = 1;
        nodes[o.index].parent = o.parent;
        memcpy(nodes[o.index].offset, o.offset, sizeof o.offset);
        memcpy(nodes[o.index].rotation, o.rotation, sizeof o.rotation);
        nodes[o.index].yaw = (float)o.rotation[1] / 65536.0f;
        nodes[o.index].model = o.model;
        nodes[o.index].coll = o.coll;
        nodes[o.index].objtype = o.objtype;
        nodes[o.index].draw_flags = o.draw_flags;
        memcpy(nodes[o.index].scale, o.scale, sizeof o.scale);
    }
    {   /* SCRG {i16 object}: the record's scrub patch (engine 0x1003e693 -> 0x100113f0, DOS 0x4ed5b -> 0x1f120) */
        int sc = -1;
        for (k = 0; k < n; k++) if (strcmp(chunks[k].tag, "SCRG") == 0 && chunks[k].size >= 2) sc = (int16_t)(chunks[k].data[0] | chunks[k].data[1] << 8);
        scrg_obj = sc >= 0 && sc < max && nodes[sc].present ? sc : -1;
    }
    for (i = 0; i < max; i++) {
        prj_record mr;
        mech3d_part *p;
        int32_t pos[3];
        float yaw;
        dos_matrix pose;
        int tilted = 0;
        if (!nodes[i].present) continue;
        out->node_count++;
        if (prj_read(a, poly_type, nodes[i].model, &mr) != PRJ_OK) continue;
        const int dummy = strcasecmp(mr.name, "DUMMY") == 0;
        /* A colour task can turn DUMMY's single vertex into a running light. */
        const int plain_dummy = dummy && !nodes[i].colour_task;
        /* Class-zero path roots place one point in the DOS world sort. */
        const int path_point = mech3d_dos_hips && plain_dummy && nodes[i].path_root && nodes[i].objtype == 0;
        if ((plain_dummy && !path_point && !nodes[i].thing && !(with_damaged && nodes[i].destroyed_variant)) || (strncasecmp(mr.name, "S_1DUMMY", 8) == 0 && !nodes[i].colour_task) || mr.size == 0 ||
            (!with_damaged && strncasecmp(mr.name, "SA", 2) == 0)) { prj_record_free(&mr); continue; }
        if (mech3d_dos_hips) {
            tilted = wpos_dos(nodes, i, dos_place, block_yaw, &pose, &yaw, 0);
            if (tilted < 0) { prj_record_free(&mr); continue; }
            memcpy(pos, pose.p, sizeof pos);
        } else {
            float world[3];
            if (wpos(nodes, i, world, &yaw, 0) != 0) { prj_record_free(&mr); continue; }
            for (int axis = 0; axis < 3; axis++) pos[axis] = (int32_t)lrintf(world[axis]);
        }
        p = realloc(out->parts, (size_t)(out->part_count + 1) * sizeof *p);
        if (!p) { prj_record_free(&mr); goto done; }
        out->parts = p;
        p = &out->parts[out->part_count];
        memset(p, 0, sizeof *p);
        snprintf(p->model_name, sizeof p->model_name, "%s", mr.name);
        memcpy(p->pos, pos, sizeof p->pos);
        p->yaw = yaw;
        if (tilted) {
            p->has_rot = p->has_dos_rot = 1;
            memcpy(p->dos_rot, pose.r, sizeof p->dos_rot);
            for (int axis = 0; axis < 9; axis++) p->rot[axis] = (float)pose.r[axis] / 536870912.0f;
        }
        p->node = -1;
        /* A dummy can be an AI target or the transform root of a destroyed variant,
         * as in PINKHELO, whose wreck fragments hang from that root. */
        p->coll = dummy ? -1 : nodes[i].coll;
        p->dos_draw_point = path_point;
        p->objtype = nodes[i].objtype;
        p->dos_draw_flags = nodes[i].draw_flags;
        p->dos_scene_order = out->part_count + 1;
        p->dos_world_tex_offset = nodes[i].dos_tex_offset;
        snprintf(p->rec, sizeof p->rec, "%.10s", record);
        p->obj_index = i;
        p->parent_obj = nodes[i].parent;
        p->hidden = with_damaged && strncasecmp(mr.name, "SA", 2) == 0;   /* destroyed variants wait (GT B) */
        /* Pool objects enter the world only as live shots and effects. XPLO also registers objects in mission-specific
         * pools such as TEALSHT1, whose inactive explosion cards otherwise appear at the crossroads at (0, 0, 0). */
        if (nodes[i].effect_pool || strncasecmp(record, "MW2_SHT", 7) == 0) p->hidden = 1;
        /* OBJECT DENSITY: the type 0xc0 objects come and go (engine 0x1000de50 unlinks / relinks them; Combat Variables
         * and the in-game menu) - loaded always, hidden while it is LOW */
        p->facing = (nodes[i].objtype & 0xf0) == 0x10 || (nodes[i].objtype & 0xf0) == 0x60;   /* (see mech3d.h) */
        p->sparse = (nodes[i].objtype & 0xf0) == 0xc0;
        if (p->sparse && world3d_density_low) p->hidden = 1;
        if (!plain_dummy && wtb_parse(mr.data, mr.size, &p->model) != 0) { prj_record_free(&mr); continue; }
        prj_record_free(&mr);
        {   /* the OBJ scale (payload +6, three i32, whole units; 0 counts as 1): the engine builds each world object's model
             * with its vertices multiplied by it (3Dfx 0x10025450 -> 0x100420b0, then 0x10042140 loads each vertex as x scale + offset;
             * DOS 0x36480 -> 0x4fea0, 0x4fef0 integer x scale). MARO's fire / smoke cards are 4-6 x their model (FIR1_3 scale 4:
             * 55 x 48 m), the training mountains 3 x taller (TRNJARE2 1 3 1), PROVMTN2's 0xc0 copies mirrored (1 -2 1) */
            int sx = nodes[i].scale[0] ? nodes[i].scale[0] : 1, sy = nodes[i].scale[1] ? nodes[i].scale[1] : 1;
            int sz = nodes[i].scale[2] ? nodes[i].scale[2] : 1, ob, q;
            p->model_scale[0] = sx; p->model_scale[1] = sy; p->model_scale[2] = sz;
            float radius_sq = 0.0f;
            for (ob = 0; ob < p->model.object_count; ob++)
                for (q = 0; q < p->model.objects[ob].vert_count; q++) {
                    wtb_vertex *v = &p->model.objects[ob].verts[q];
                    v->x *= sx; v->y *= sy; v->z *= sz;
                    const float x = (float)v->x, y = (float)v->y, z = (float)v->z;
                    radius_sq = fmaxf(radius_sq, x * x + y * y + z * z);
                }
            p->bounds_radius = sqrtf(radius_sq);
        }
        /* DOS builds type-6 collision spheres from whole model coordinates
         * (0x37f60). Decorative scenery can also carry detail levels. */
        if (mech3d_dos_hips && p->model.object_count > 0 &&
            (p->coll == 6 || (p->objtype & 0xf0) == 0x10 ||
             (!p->model.extended && p->model.object_count > 1 &&
                              (p->coll < 0 || p->coll > 9 || p->coll == 4) &&
                              wtb_dos_lod_distance(p->model.objects) > 0)))
            mech3d_dos_model_sphere(p->model.objects, p->dos_sphere);
        p->scrg_root = i == scrg_obj;
        p->scrg = scrg_obj >= 0;   /* the patch object and its children (the 3 x 3 tiles) */
        if (i == scrg_obj && p->model.object_count) {   /* the grid step from the patch model's x / z extent (0x100113f0) */
            const wtb_object *o = &p->model.objects[0];
            int q, mnx = 1 << 30, mxx = -(1 << 30), mnz = 1 << 30, mxz = -(1 << 30), e;
            for (q = 0; q < o->vert_count; q++) {
                if (o->verts[q].x < mnx) mnx = o->verts[q].x;
                if (o->verts[q].x > mxx) mxx = o->verts[q].x;
                if (o->verts[q].z < mnz) mnz = o->verts[q].z;
                if (o->verts[q].z > mxz) mxz = o->verts[q].z;
            }
            e = mxx - mnx > mxz - mnz ? mxx - mnx : mxz - mnz;
            if (e > 0) world3d_scrg_step = ((e >> 14) + 1) * 0x4000;   /* the object's +4 (first child) non-zero branch: every SCRG object has its 8 tiles as children */
        }
        if (p->model.object_count) {   /* flat pieces lying in the ground plane (T_1LINE, T_1SPOTA ...) raised 4 cm */
            const wtb_object *o = &p->model.objects[0];
            int q, flat = o->vert_count > 2;
            for (q = 1; q < o->vert_count && flat; q++) if (o->verts[q].y != o->verts[0].y) flat = 0;
            if (flat && p->pos[1] + o->verts[0].y <= 2 && p->pos[1] + o->verts[0].y >= -2) {
                p->ground_draw_lift = 4;
                p->pos[1] += p->ground_draw_lift;
            }
        }
        if (mw2_development_env("MW2_DEBUG_WORLD")) fprintf(stderr, "world %s obj %d %s at %d,%d,%d type 0x%x\n", record, i, p->model_name, p->pos[0], p->pos[1], p->pos[2], (unsigned)p->objtype);   /* tests */
        out->part_count++;
    }
    {   /* a destroyed variant's children (its SCD / SCE chunks) wait with it: hidden while any ancestor is hidden */
        int q, first = 0, changed = 1;
        for (q = 0; q < out->part_count; q++) if (strcmp(out->parts[q].rec, record) == 0) { first = q; break; }
        while (changed) {
            changed = 0;
            for (q = first; q < out->part_count; q++) {
                mech3d_part *c = &out->parts[q];
                int j;
                if (c->hidden || c->parent_obj < 0 || strcmp(c->rec, record) != 0) continue;
                for (j = first; j < out->part_count; j++)
                    if (out->parts[j].obj_index == c->parent_obj && strcmp(out->parts[j].rec, record) == 0) {
                        if (out->parts[j].hidden) { c->hidden = 1; changed = 1; }
                        break;
                    }
            }
        }
    }
    rc = 0;
done:
    free(nodes);
    return rc;
}

int world3d_append(prj_archive *a, const char *record, int with_damaged, mech3d *out)
{
    prj_record rec;
    int rc = -1;
    if (prj_read_named(a, "BWD", record, &rec) != PRJ_OK) return -1;
    int n = bwd_chunks(rec.data, rec.size, NULL, 0);
    bwd_chunk *chunks = n > 0 ? calloc((size_t)n, sizeof *chunks) : NULL;
    if (chunks) {
        bwd_chunks(rec.data, rec.size, chunks, n);
        rc = world3d_append_chunks(a, record, chunks, n, with_damaged, out, NULL, 0.0f);
        free(chunks);
    }
    prj_record_free(&rec);
    return rc;
}

/* BLKX (36 bytes, in world records before an INCL): the included block's placement - i32 scale x / y / z (always 1),
 * i32 pitch / yaw / roll in 16.16 degrees (engine 0x10024e90: x DAT_10247678 = 1/65536; only yaw used: 0, +-45, +-90,
 * 270, 359), i32 x / y / z. E.g. YELLWLD1 sets its terrain tiles 90 m down (y -9000) and its firebase block at Nav Zeta.
 * The included record's BLK (0x10024ba0) takes it: its matrix turns about the centre of the BLK's box {i32 x, y, z,
 * w, h, d} (a negative size counts down from the corner) and then moves by the offset - p' = R(p - c) + t + c (built
 * T(-c), R, T(t), T(c) with 0x1002f380 / 0x1002ef10) - and the enclosing blocks' matrices follow, so nested blocks
 * compose along the include chain. */
typedef struct {
    char name[11];
    float yaw, t[3];
    dos_matrix dos_pose;
    int set;
} blk_place;
/* the centre (x, z) of a record's first BLK box (0x10024ba0: size < 0 -> corner + size, size = -size; centre x 0.5);
 * 0 when the record has none */
static int blk_centre(const bwd_mission *m, const char *name, float c[2])
{
    int r, k;
    for (r = 0; r < m->record_count; r++) {
        if (strcasecmp(m->records[r].name, name) != 0) continue;
        for (k = 0; k < m->records[r].chunk_count; k++) {
            const bwd_chunk *b = &m->records[r].chunks[k];
            if (strcmp(b->tag, "BLK") == 0 && b->size >= 24) {
                int32_t x0 = rd32s(b->data), z0 = rd32s(b->data + 8), w = rd32s(b->data + 12), d = rd32s(b->data + 20);
                if (w < 0) { x0 += w; w = -w; }
                if (d < 0) { z0 += d; d = -d; }
                c[0] = ((float)x0 + (float)x0 + (float)w) * 0.5f;
                c[1] = ((float)z0 + (float)z0 + (float)d) * 0.5f;
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

int world3d_mission(prj_archive *a, const char *scene, int with_damaged, mech3d *out)
{
    bwd_mission m;
    int i, k, used = 0, nb = 0;
    blk_place *bp;
    if (bwd_mission_load(a, scene, &m) != 0) return -1;
    if (bwd_mission_missing_generated(&m)) {
        bwd_mission_free(&m);
        return -1;
    }
    bp = calloc((size_t)(m.record_count > 0 ? m.record_count : 1) * 8, sizeof *bp);
    /* the placements: each record's BLKX -> the next INCL's record, composed with the including record's own */
    for (i = 0; bp && i < m.record_count; i++) {
        const bwd_record *r = &m.records[i];
        float pyaw = 0, pt[3] = {0, 0, 0};
        const blk_place *parent = NULL;
        int have = 0, q;
        const uint8_t *bx = NULL;
        int placed = 0;   /* this record has a placement of its own (from its includer) */
        for (q = 0; q < nb; q++) if (strcasecmp(bp[q].name, r->name) == 0) {
            parent = &bp[q];
            pyaw = parent->yaw;
            memcpy(pt, parent->t, sizeof pt);
            placed = 1;
            break;
        }
        for (k = 0; k < r->chunk_count; k++) {
            const bwd_chunk *c = &r->chunks[k];
            if (strcmp(c->tag, "BLKX") == 0 && c->size >= 36) { bx = c->data; have = 1; }
            else if (strcmp(c->tag, "INCL") == 0) {
                uint16_t id;
                char nm[11];
                /* BLKX (0x10024e90) only stores a pending placement (DAT_1024dad0..daf0); the next BLK chunk processed
                 * (0x10024ba0) takes it and resets it (from DAT_1024daf8). INCL (0x10042c60) processes the included record
                 * there and then (0x1003de10, depth first, again for every INCL), so an included record with no BLK leaves
                 * it pending - it is neither turned nor moved. The one such case in either archive, PINKSCN1's second
                 * pinkscri (yaw 90, offset 354960 0 410427), is the scene's last chunk: nothing takes it. (Its scrub patch is
                 * placed by 0x10011570 at the camera's grid point, absolute, either way.) */
                float cc[2];
                if (bwd_incl(c, &id, nm) == 0 && have && nb < m.record_count * 8 && blk_centre(&m, nm, cc)) {
                    float yaw = (float)rd32s(bx + 16) / 65536.0f, x = (float)rd32s(bx + 24), y = (float)rd32s(bx + 28), z = (float)rd32s(bx + 32);
                    float h = pyaw * 3.14159265f / 180.0f;
                    blk_place *e = &bp[nb++];
                    snprintf(e->name, sizeof e->name, "%s", nm);
                    if (yaw != 0) {   /* turned about the block's centre: t + c - R c */
                        float hy = yaw * 3.14159265f / 180.0f, cy = cosf(hy), sy = sinf(hy);
                        x += cc[0] - (cy * cc[0] + sy * cc[1]);
                        z += cc[1] - (-sy * cc[0] + cy * cc[1]);
                    }
                    e->yaw = pyaw + yaw;   /* the parent's turn, then its offset */
                    e->t[0] = pt[0] + cosf(h) * x + sinf(h) * z;
                    e->t[1] = pt[1] + y;
                    e->t[2] = pt[2] - sinf(h) * x + cosf(h) * z;
                    if (mech3d_dos_hips) {
                        /* DOS composes the centred block transform before it
                         * places the objects. Each matrix rounds its own translation. */
                        const int32_t centre[3] = {(int32_t)floorf(cc[0]), 0, (int32_t)floorf(cc[1])};
                        const int32_t shift[3] = {-centre[0], 0, -centre[2]};
                        dos_matrix local = dos_matrix_rotation(0, rd32s(bx + 16), 0);
                        dos_matrix_point(&local, shift, local.p);
                        for (int axis = 0; axis < 3; axis++)
                            local.p[axis] += rd32s(bx + 24 + 4 * axis) + centre[axis];
                        e->dos_pose = parent ? dos_matrix_compose(&parent->dos_pose, &local) : local;
                    }
                    e->set = 1;
                }
                else if (bwd_incl(c, &id, nm) == 0 && !have && placed && nb < m.record_count * 8 && blk_centre(&m, nm, cc)) {
                    /* no BLKX before this INCL: the included record's BLK takes the reset placement (identity), and the
                     * enclosing block's matrix still applies - it sits where its includer was put. ORANMA03 (Wolf mission
                     * 2) includes ORANARE4, the targets of opportunity, this way: placed by ORANWLD1's BLKX at
                     * (320000, -75000), near Nav Gamma; left out, they stood at the map's origin */
                    blk_place *e = &bp[nb++];
                    snprintf(e->name, sizeof e->name, "%s", nm);
                    e->yaw = pyaw;
                    memcpy(e->t, pt, sizeof e->t);
                    if (mech3d_dos_hips) e->dos_pose = parent->dos_pose;
                    e->set = 1;
                    if (mw2_development_env("MW2_BLK_TRACE")) fprintf(stderr, "blk %s: %s inherits %s (%.0f, %.0f, %.0f, yaw %.1f)\n", scene, nm, r->name, (double)pt[0], (double)pt[1], (double)pt[2], (double)pyaw);   /* TEST ONLY */
                }
                have = 0;
            }
        }
    }
    for (i = 0; i < m.record_count; i++) {
        int objs = 0, repr = 0, first = out->part_count, q;
        for (k = 0; k < m.records[i].chunk_count; k++) {
            if (strcmp(m.records[i].chunks[k].tag, "OBJ") == 0) objs++;
            else if (strcmp(m.records[i].chunks[k].tag, "REPR") == 0) repr++;
        }
        if (objs == 0 || repr) continue;
        const blk_place *place = NULL;
        for (q = 0; bp && q < nb; q++)
            if (bp[q].set && strcasecmp(bp[q].name, m.records[i].name) == 0) {
                place = &bp[q];
                break;
            }
        const dos_matrix *dos_place = mech3d_dos_hips && place ? &place->dos_pose : NULL;
        if (world3d_append_chunks(a, m.records[i].name, m.records[i].chunks, m.records[i].chunk_count,
                                  with_damaged, out, dos_place, dos_place ? place->yaw : 0.0f) == 0) used++;
        if (!place || mech3d_dos_hips) continue;
        const float angle = place->yaw * 3.14159265f / 180.0f;
        const float ch = cosf(angle), sh = sinf(angle);
        for (int pi = first; pi < out->part_count; pi++) {
            mech3d_part *p = &out->parts[pi];
            const float x = (float)p->pos[0], z = (float)p->pos[2];
            p->pos[0] = (int32_t)lrintf(ch * x + sh * z + place->t[0]);
            p->pos[1] = (int32_t)lrintf((float)p->pos[1] + place->t[1]);
            p->pos[2] = (int32_t)lrintf(-sh * x + ch * z + place->t[2]);
            p->yaw += place->yaw;
        }
    }
    free(bp);
    bwd_mission_free(&m);
    return used;
}

/* Formation member offsets (FTBL chunk): char name[24], i32 leader yaw (16.16 deg),
 * then per follower { i32 x, i32 z, i32 yaw 16.16 }. Looked up by name in the
 * mission's records first, then the shared FORMATNS record. */
typedef struct { int found; float leader_yaw; int count; int32_t x[16], z[16]; float yaw[16]; } formation;

static int ftbl_match(const bwd_chunk *c, const char *name, formation *f)
{
    char nm[25];
    size_t k, n;
    if (strcmp(c->tag, "FTBL") != 0 || c->size < 28) return 0;
    memcpy(nm, c->data, 24); nm[24] = '\0';
    if (strcasecmp(nm, name) != 0) return 0;
    f->found = 1;
    f->leader_yaw = (float)(int32_t)((uint32_t)c->data[24] | ((uint32_t)c->data[25] << 8) | ((uint32_t)c->data[26] << 16) | ((uint32_t)c->data[27] << 24)) / 65536.0f;
    /* The record is a 16-byte name and then slots of 12 bytes {x, z, heading 16.16}, the leader's first (resource.c
     * LoadFormationTable: (size - 0x18) / 12 slots after the name); the port reads the leader's heading as leader_yaw
     * and its slots from 1. Making a player the leader moves the formation's origin to the leader's slot (team.c
     * SetTeamLeader: every slot less the leader's x / z). The leader's slot is 0,0 in the stock formations, but not in a
     * mission's own: GREYSCN1's greytur1 gives the leader -63978,49306, the turrets' places on the map, so its four
     * followers stood 700 m off, one beyond the ice wall (user report) */
    {
        const int32_t x0 = (int32_t)((uint32_t)c->data[16] | ((uint32_t)c->data[17] << 8) | ((uint32_t)c->data[18] << 16) | ((uint32_t)c->data[19] << 24));
        const int32_t z0 = (int32_t)((uint32_t)c->data[20] | ((uint32_t)c->data[21] << 8) | ((uint32_t)c->data[22] << 16) | ((uint32_t)c->data[23] << 24));
    n = (c->size - 28) / 12;
    if (n > 16) n = 16;
    for (k = 0; k < n; k++) {
        const uint8_t *q = c->data + 28 + k * 12;
        f->x[k] = (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24)) - x0;
        f->z[k] = (int32_t)((uint32_t)q[4] | ((uint32_t)q[5] << 8) | ((uint32_t)q[6] << 16) | ((uint32_t)q[7] << 24)) - z0;
        f->yaw[k] = (float)(int32_t)((uint32_t)q[8] | ((uint32_t)q[9] << 8) | ((uint32_t)q[10] << 16) | ((uint32_t)q[11] << 24)) / 65536.0f;
    }
    }
    f->count = (int)n;
    return 1;
}

static void find_formation(prj_archive *a, const bwd_mission *m, const char *name, formation *f)
{
    int i, k;
    prj_record rec;
    memset(f, 0, sizeof *f);
    for (i = 0; i < m->record_count && !f->found; i++)
        for (k = 0; k < m->records[i].chunk_count && !f->found; k++) ftbl_match(&m->records[i].chunks[k], name, f);
    if (!f->found && prj_read_named(a, "BWD", "FORMATNS", &rec) == PRJ_OK) {
        int n = bwd_chunks(rec.data, rec.size, NULL, 0);
        bwd_chunk *c = n > 0 ? calloc((size_t)n, sizeof *c) : NULL;
        if (c) {
            bwd_chunks(rec.data, rec.size, c, n);
            for (k = 0; k < n && !f->found; k++) ftbl_match(&c[k], name, f);
            free(c);
        }
        prj_record_free(&rec);
    }
}

int world3d_formation(prj_archive *a, const char *name, int slot, float *x, float *z, float *yaw)
{
    formation f;
    bwd_mission none;
    float ly, c, sn;
    memset(&none, 0, sizeof none);
    find_formation(a, &none, name, &f);
    if (!f.found || slot < 1 || slot - 1 >= f.count) return -1;
    ly = f.leader_yaw * 3.14159265f / 180.0f;   /* slot relative to the leader's facing, as world3d_actors stores it */
    c = cosf(ly); sn = sinf(ly);
    *x = c * (float)f.x[slot - 1] - sn * (float)f.z[slot - 1];
    *z = sn * (float)f.x[slot - 1] + c * (float)f.z[slot - 1];
    *yaw = f.yaw[slot - 1];
    return 0;
}

int world3d_actors(prj_archive *a, const char *scene, world_actor **actors, int *count)
{
    *actors = NULL;
    *count = 0;
    bwd_mission m;
    const bwd_record *scn = NULL;
    const bwd_chunk *tables[64] = {0};
    int ntables = 0, i, k, per_table[64], bwd_type = prj_find_type(a, "BWD");

    if (bwd_mission_load(a, scene, &m) != 0) return -1;
    for (i = 0; i < m.record_count; i++)
        if (strcasecmp(m.records[i].name, scene) == 0) scn = &m.records[i];
    char star[64][17];
    int star_tex[64], star_all[64], nstar_set = 0;
    memset(star, 0, sizeof star);
    memset(star_tex, 0, sizeof star_tex);
    if (scn)
        for (k = 0; k < scn->chunk_count; k++) {
            /* MTBL: by the table's own number (+0, as mtbl_logic_init keeps them), not the chunk's place - SABLSCN1 stores
             * table 6 (the friendly dropship) second, so every star from 1 on took the start point of the table before it:
             * the dome's guards stood 3.7 km away at the dropship's, the second star at the dome... (user report: the
             * groups mixed up, the third distracted by the Wolf dropship) */
            if (strcmp(scn->chunks[k].tag, "MTBL") == 0 && scn->chunks[k].size >= 4) {
                const uint8_t *q = scn->chunks[k].data;
                const uint32_t ti = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
                if (ti < 64) { tables[ti] = &scn->chunks[k]; if ((int)ti + 1 > ntables) ntables = (int)ti + 1; }
            }
            /* STAR: per state table, 24-byte entries { u32, u32, char formation[16] } */
            if (strcmp(scn->chunks[k].tag, "STAR") == 0) {
                size_t e;
                nstar_set = 1;
                for (e = 0; e < 64 && (e + 1) * 24 <= scn->chunks[k].size; e++) {
                    const uint8_t *q = scn->chunks[k].data + e * 24;
                    memcpy(star[e], q + 8, 16);
                    star_tex[e] = (int)((uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24);
                    star_all[e] = (int)((uint32_t)q[4] | (uint32_t)q[5] << 8 | (uint32_t)q[6] << 16 | (uint32_t)q[7] << 24);
                    if (mw2_development_env("MW2_DEBUG_STARALL")) fprintf(stderr, "star %d %.16s alliance %d tex %d\n", (int)e, star[e], star_all[e], star_tex[e]);
                }
            }
        }
    memset(per_table, 0, sizeof per_table);

    for (i = 0; i < m.record_count; i++) {
        for (k = 0; k < m.records[i].chunk_count; k++) {
            bwd_gps g;
            char named_start[10] = "";
            uint16_t start_id;
            const char *start_name, *skel;
            int r2, c2, found = 0;
            bwd_navpoint nav;
            mech3d piece;
            if (bwd_gps_decode(&m.records[i].chunks[k], &g) != 0) continue;
            if (g.is_player) {   /* the human player's GPS (+0x0e == 0, engine 0x1003f36b: whatever record holds it - the
                                  * shell's USERSTAR slot 0 in the campaign / Instant Action, the mission's own TNx#USS1
                                  * in Cadet Training) is the player, never an actor. The player leads the star (engine:
                                  * starmates' "my leader" 0x2201 is the player), so the starmates take follower slots 1, 2.. */
                if (g.table >= 0 && g.table < 64) per_table[g.table]++;
                continue;
            }
            if (g.table < 0 || g.table >= ntables || !tables[g.table] || tables[g.table]->size < 106) continue;
            start_id = (uint16_t)(tables[g.table]->data[102] | (tables[g.table]->data[103] << 8));
            /* The table also carries the record name. External or repacked
             * start points can have an ID unrelated to the active archive. */
            if (tables[g.table]->size >= 113) {
                memcpy(named_start, tables[g.table]->data + 104, 9);
                for (int j = 0; named_start[j]; j++)
                    if (named_start[j] == ' ') { named_start[j] = '\0'; break; }
            }
            start_name = named_start;
            if (!named_start[0])
                for (r2 = 0; r2 < prj_symbol_count(a, bwd_type); r2++)
                    if (prj_symbol_id(a, bwd_type, r2) == start_id) { start_name = prj_symbol_name(a, bwd_type, r2); break; }
            if (!start_name[0]) continue;
            /* the start record's nav point (it is part of the mission tree) */
            for (r2 = 0; r2 < m.record_count && !found; r2++) {
                if (strcasecmp(m.records[r2].name, start_name) != 0) continue;
                for (c2 = 0; c2 < m.records[r2].chunk_count; c2++)
                    if (bwd_navp(&m.records[r2].chunks[c2], &nav) == 0) { found = 1; break; }
            }
            if (!found) continue;
            skel = NULL;
            for (r2 = 0; r2 < prj_symbol_count(a, bwd_type); r2++)
                if (prj_symbol_id(a, bwd_type, r2) == g.skeleton_id) { skel = prj_symbol_name(a, bwd_type, r2); break; }
            if (!skel || mech3d_load(a, skel, 0, &piece) != 0) continue;
            piece.origin[0] = nav.x; piece.origin[1] = nav.y; piece.origin[2] = nav.z;
            {
                /* leader at the start point; follower n at formation offset n-1 */
                int slot = per_table[g.table]++;
                float fx = 0, fz = 0, yaw, c = 0, sn = 0;
                formation f;
                void *grown_unused = NULL;
                {   /* the shell's chosen formations (-of= friendly / -oe= enemy) override the star's */
                    const char *ov = getenv(g.table == 0 ? "MW2_OF" : "MW2_OE");
                    find_formation(a, &m, ov && *ov ? ov : star[g.table][0] ? star[g.table] : "star", &f);
                    if (!f.found && ov && *ov) find_formation(a, &m, star[g.table][0] ? star[g.table] : "star", &f);
                }
                /* DOS places the formation leader at the heading of its start marker. */
                const float leader_yaw = nav.heading + (!mech3d_dos_hips && f.found ? f.leader_yaw : 0);
                yaw = leader_yaw;
                if (slot > 0) {
                    float hx = cosf(nav.heading * 3.14159265f / 180.0f), hz = sinf(nav.heading * 3.14159265f / 180.0f), ox, oz;
                    if (f.found && slot - 1 < f.count) {
                        /* the follower's heading is the slot's yaw as it stands - NOT turned by the group heading
                         * (0x10009990 -> 0x10018dd0 -> 0x10018ec0: the slot's x / z go through the leader's matrix,
                         * 0x1002eb50, its yaw 0x101de940 straight into +0x60). DOSBox ORANSCN1: the Training Kitfox
                         * stands at heading 0 (the leader -100) and turns right for its goal at 108 */
                        ox = (float)f.x[slot - 1]; oz = (float)f.z[slot - 1]; yaw = f.yaw[slot - 1];
                    } else {
                        ox = (float)(((slot + 1) / 2) * 2000 * ((slot & 1) ? 1 : -1)); oz = 0; /* no table: side by side */
                    }
                    fx = hx * ox + hz * oz;      /* rotate the slot by the group heading (same convention as yaw) */
                    fz = -hz * ox + hx * oz;
                }
                {
                    world_actor *grown = realloc(*actors, (size_t)(*count + 1) * sizeof *grown), *ac;
                    (void)c; (void)sn; (void)grown_unused;
                    if (!grown) { mech3d_free(&piece); continue; }
                    *actors = grown;
                    ac = &(*actors)[(*count)++];
                    memset(ac, 0, sizeof *ac);
                    if (mw2_development_env("MW2_DEBUG_SPAWN") && slot > 0 && f.found && slot - 1 < f.count) fprintf(stderr, "  slot raw %d,%d yaw %.1f leader_yaw %.1f nav heading %.1f\n", f.x[slot - 1], f.z[slot - 1], (double)f.yaw[slot - 1], (double)f.leader_yaw, (double)nav.heading);
                    if (mw2_development_env("MW2_DEBUG_SPAWN")) fprintf(stderr, "spawn %s table %d slot %d formation %s (found %d, %d slots) start %s %d,%d off %.0f,%.0f %s\n", m.records[i].name, g.table, slot,
                                                            star[g.table][0] ? star[g.table] : "star", f.found, f.count, start_name, nav.x, nav.z, (double)fx, (double)fz, skel);   /* tests */
                    piece.origin[0] += (int32_t)lrintf(fx);
                    piece.origin[2] += (int32_t)lrintf(fz);
                    piece.heading = yaw;
                    ac->mech = piece;
                    ac->table = g.table;
                    ac->alliance = g.table >= 0 && g.table < 64 && nstar_set ? star_all[g.table] : 1;
                    ac->friendly = (m.records[i].external && strcasecmp(m.records[i].name, "USERSTAR") == 0) || (nstar_set && ac->alliance == 0);
                    ac->leader = slot == 0;
                    {   /* slot relative to the leader's facing, for the AI to hold while moving */
                        float lh = leader_yaw * 3.14159265f / 180.0f;
                        ac->form_x = cosf(lh) * fx - sinf(lh) * fz;
                        ac->form_z = sinf(lh) * fx + cosf(lh) * fz;
                        ac->form_yaw = yaw;
                    }
                    snprintf(ac->group, sizeof ac->group, "%s", m.records[i].name);
                    snprintf(ac->skel, sizeof ac->skel, "%s", skel);
                    ac->ai_skill = g.skill;
                    ac->obj_class = m.records[i].chunks[k].size >= 26 ? (unsigned)(m.records[i].chunks[k].data[24] | m.records[i].chunks[k].data[25] << 8) : 6u;
                    /* GPS +0x1a: the unit object's flag word +0x14 (0x1003f3de -> 0x1003f3e5; 0x10023839 keeps 0x400 / 0x800 /
                     * 0x1000 at every (re)spawn): 0x400 most units, 0x1000 some (GREE / RUST / WHIT enemies), 0x800 the
                     * dropship bomb turrets (TUR00DRP), 0 the CYAN doors - the player's targeting rules (0x1001d050) */
                    ac->unit_flags = m.records[i].chunks[k].size >= 28 ? (unsigned)(m.records[i].chunks[k].data[26] | m.records[i].chunks[k].data[27] << 8) : 0x400u;
                    ac->tex_offset = g.table >= 0 && g.table < 64 && star_tex[g.table] >= 0 && star_tex[g.table] < 16 ? star_tex[g.table] : 0;
                    {   /* and on its own parts: the levels of detail (glview actor_lod) copy it from them - left 0, every enemy
                         * beyond the full model's distance wore the Wolf crest (user report: Wolf mission 2's Falcon Stormcrow) */
                        int q;
                        for (q = 0; q < ac->mech.part_count; q++) ac->mech.parts[q].tex_offset = ac->tex_offset;
                    }
                    ac->ai_level = g.pilot_level;
                    {   int q; for (q = 0; q < 3; q++) ac->ai_range[q] = (float)(g.ranges[q] ? g.ranges[q] : 250) * 100.0f; }
                    snprintf(ac->loadout, sizeof ac->loadout, "%s", g.loadout);
                    snprintf(ac->name, sizeof ac->name, "%s", g.name);
                    snprintf(ac->pilot, sizeof ac->pilot, "%s", g.pilot);
                    if (!piece.anim_id || anim_load_id(a, piece.anim_id, &ac->anim) != 0) ac->anim.key_count = 0;
                    ac->have_anim = ac->anim.key_count > 0 && ac->anim.track_count >= 3;
                    mech3d_pose(&ac->mech, NULL, 0);
                    ac->unit_class = ac->mech.unit_class;
                    {   /* top speed for every class from the MEK (engine 0x10041410: controller +0x88 = walk MP x 105.49,
                         * whatever the unit) - vehicles have no walk animation but drive at their MEK's speed */
                        char up[16];
                        size_t q;
                        for (q = 0; g.loadout[q] && q < sizeof up - 1; q++) up[q] = (char)toupper((unsigned char)g.loadout[q]);
                        up[q] = '\0';
                        mech3d_walk_rate(a, &ac->mech, ac->have_anim ? &ac->anim : NULL, up, &ac->speed, &ac->keys_per_s);
                    }
                }
            }
        }
    }
    bwd_mission_free(&m);
    return 0;
}

int world3d_spawns(prj_archive *a, const char *scene, mech3d *out)
{
    world_actor *ac;
    int n, i, k;
    if (world3d_actors(a, scene, &ac, &n) != 0) return -1;
    for (i = 0; i < n; i++) {
        mech3d_part *grown = realloc(out->parts, (size_t)(out->part_count + ac[i].mech.part_count) * sizeof *grown);
        if (!grown) break;
        out->parts = grown;
        for (k = 0; k < ac[i].mech.part_count; k++) out->parts[out->part_count++] = ac[i].mech.parts[k];
        free(ac[i].mech.parts);           /* models now owned by `out` */
        ac[i].mech.parts = NULL;
        ac[i].mech.part_count = 0;
    }
    free(ac);
    return n;
}

void world3d_free_actors(world_actor *actors, int count)
{
    int i;
    for (i = 0; i < count; i++) mech3d_free(&actors[i].mech);
    free(actors);
}

int world3d_compose(const world_actor *actors, int count, mech3d *out)
{
    int i, k, total = 0;
    memset(out, 0, sizeof *out);
    for (i = 0; i < count; i++) total += actors[i].mech.part_count;
    out->parts = malloc((size_t)(total ? total : 1) * sizeof *out->parts);
    if (!out->parts) return -1;
    for (i = 0; i < count; i++)
        for (k = 0; k < actors[i].mech.part_count; k++) {
            out->parts[out->part_count] = actors[i].mech.parts[k];
            out->parts[out->part_count++].tex_offset = actors[i].tex_offset;
        }
    return 0;
}

/* ---- posing ------------------------------------------------------------------ */

static void mat3_mul(float *o, const float *a, const float *b)
{
    float t[9];
    int r, c;
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++) t[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    memcpy(o, t, sizeof t);
}

static void mat3_axis(float *m, int axis, float deg)
{
    float c = cosf(deg * 3.14159265f / 180.0f), s = sinf(deg * 3.14159265f / 180.0f);
    static const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    memcpy(m, I, sizeof I);
    if (axis == 0) { m[4] = c; m[5] = -s; m[7] = s; m[8] = c; }
    else if (axis == 1) { m[0] = c; m[2] = s; m[6] = -s; m[8] = c; }
    else { m[0] = c; m[1] = -s; m[3] = s; m[4] = c; }
}

static int32_t dos_pose_angle(float degrees)
{
    return (int32_t)lrint((double)degrees * 65536.0);
}

/* 0x3ad00 normalizes the rows first, then the columns. The helper at
 * 0x5c3c2 truncates each component to an integer before the next vector. */
static void dos_anim_normalize(int32_t r[9])
{
    for (int stride = 1; stride <= 3; stride += 2) {
        for (int start = 0; start < 3; start++) {
            int32_t *v = r + (stride == 1 ? start * 3 : start);
            long double x = v[0], y = v[stride], z = v[2 * stride];
            long double length = sqrtl(x * x + y * y + z * z);
            if (length == 0) continue;
            long double scale = 536870912.0L / length;
            v[0] = (int32_t)(x * scale);
            v[stride] = (int32_t)(y * scale);
            v[2 * stride] = (int32_t)(z * scale);
        }
    }
}

static int dos_rotation_track(const mech3d *m, const anim_set *anim, int node)
{
    for (int k = 0; k < m->bind_count; k++) {
        int tr = m->bind_track[k];
        if (m->bind_node[k] == node && tr >= 0 && tr < anim->track_count && anim->tracks[tr].type >= 3) return tr;
    }
    return -1;
}

static unsigned dos_next_normalization(unsigned *phase)
{
    unsigned next = *phase ? *phase : 100;
    *phase = 64 + ((next + 7) & 127);   /* DOS global 0x95ae4 */
    return next;
}

void mech3d_dos_rotate(int32_t r[9], unsigned *left, unsigned *phase, int32_t pitch, int32_t yaw, int32_t roll)
{
    dos_matrix old = {0};
    memcpy(old.r, r, sizeof old.r);
    const dos_matrix delta = dos_matrix_rotation(pitch, yaw, roll);
    dos_matrix result = dos_matrix_compose(&old, &delta);
    if (--*left == 0) {
        *left = dos_next_normalization(phase);
        dos_anim_normalize(result.r);
    }
    memcpy(r, result.r, sizeof result.r);
}

void mech3d_dos_anim_init(mech3d *m, const anim_set *anim, anim_player *player, unsigned *phase)
{
    const dos_matrix identity = dos_matrix_rotation(0, 0, 0);
    for (int i = 0; i < m->skel_count; i++) {
        unsigned period = dos_next_normalization(phase);
        m->dos_skel_period[i] = (uint8_t)period;
        int track = anim ? dos_rotation_track(m, anim, m->skel_index[i]) : -1;
        if (track < 0) continue;
        player->dos_rot_left[track] = period;
        memcpy(player->dos_rot[track], identity.r, sizeof identity.r);
    }
}

unsigned mech3d_dos_part_countdown(const mech3d *m, const anim_set *anim, int node)
{
    int track = anim && m->pose_dos ? dos_rotation_track(m, anim, node) : -1;
    if (track >= 0 && m->pose_dos->dos_rot_left[track]) return m->pose_dos->dos_rot_left[track];
    for (int i = 0; i < m->skel_count; i++)
        if (m->skel_index[i] == node) return m->dos_skel_period[i];
    return 0;
}

void mech3d_dos_anim_step(const mech3d *m, const anim_set *anim, anim_player *player, unsigned *phase,
                          const mech3d_dos_anim_target *targets)
{
    if (!player->dos_applied) return;
    memset(player->dos_normalized, 0, sizeof player->dos_normalized);
    /* DOS runs track tasks newest first. The torso and weapon tracks also
     * consume normalization periods before the controller replaces their pose. */
    for (int k = m->bind_count - 1; k >= 0; k--) {
        int tr = m->bind_track[k], node = m->bind_node[k];
        if (tr < 0 || tr >= anim->track_count) continue;
        int type = anim->tracks[tr].type;
        int32_t step = player->dos_step[tr];
        if (type < 3) {
            if (type >= 0 && targets && targets[k].position) targets[k].position[type] += (float)step;
            continue;
        }
        int slot = dos_rotation_track(m, anim, node);
        int32_t *rotation = player->dos_rot[slot];
        unsigned *left = &player->dos_rot_left[slot];
        if (targets && targets[k].rotation) {
            rotation = targets[k].rotation;
            left = targets[k].countdown;
        }
        if (!*left) continue;
        player->dos_normalized[tr] = *left == 1;
        mech3d_dos_rotate(rotation, left, phase,
                          type == 3 ? step : 0, type == 4 ? step : 0, type >= 5 ? step : 0);
    }
}

static void solve_nodes(const mech3d *m, const anim_set *anim, float t,
                        float wrot[MECH3D_MAX_NODES][9], float wpos[MECH3D_MAX_NODES][3],
                        int done[MECH3D_MAX_NODES], dos_matrix *fixed_out, int before_controller)
{
    float hr[9];
    dos_matrix scratch[MECH3D_MAX_NODES], root;
    dos_matrix *world = fixed_out ? fixed_out : scratch;
    const int fixed = mech3d_dos_hips;
    /* DOS places the first articulated node at the controller centre. Turret
     * rigs use this placement even when they have no animation bindings. */
    const int dos_hips = fixed && (m->bind_count > 0 || m->unit_class == 3) && m->centre_h > 0;
    const int place_at_centre = dos_hips || (fixed && m->unit_class == 3);
    static const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (fixed) {
        root = dos_matrix_rotation(0, dos_pose_angle(m->heading), 0);
        memcpy(root.p, m->origin, sizeof root.p);
        /* The DropShip controller already places its root at flight height. */
        if (dos_hips && m->unit_class != 8) root.p[1] += m->centre_h;
    } else mat3_axis(hr, 1, m->heading);
    memset(done, 0, MECH3D_MAX_NODES * sizeof *done);
    /* Resolve parents first, including records whose nodes appear out of order. */
    for (int pass = 0; pass < MECH3D_MAX_NODES; pass++) {
        int progress = 0;
        for (int i = 0; i < m->skel_count; i++) {
            float lrot[9], lpos[3], tmp[9];
            dos_matrix local;
            int pi = -1;
            if (done[i]) continue;
            if (m->skel_parent[i] >= 0 && m->skel_parent[i] != m->skel_index[i]) {
                for (int k = 0; k < m->skel_count; k++) if (m->skel_index[k] == m->skel_parent[i]) pi = k;
                if (pi >= 0 && !done[pi]) continue;
            }
            const int torso = m->twist_node >= 0 && m->skel_index[i] == m->twist_node;
            const int weapon = m->pitch_node >= 0 && m->skel_index[i] == m->pitch_node;
            for (int k = 0; k < 3; k++) lpos[k] = (float)m->skel_offset[i][k];
            if (place_at_centre && pi >= 0 && (m->skel_parent[pi] < 0 || m->skel_parent[pi] == m->skel_index[pi]))
                lpos[0] = lpos[1] = lpos[2] = 0;
            if (fixed) {
                local = dos_matrix_torso(torso ? dos_pose_angle(m->tilt) : 0,
                                         torso ? dos_pose_angle(m->twist) : 0);
                if (weapon && m->pitch != 0) {
                    dos_matrix pitch = dos_matrix_rotation(dos_pose_angle(m->pitch), 0, 0);
                    local = dos_matrix_compose(&local, &pitch);
                }
            } else {
                memcpy(lrot, I, sizeof I);
                if (torso && m->twist != 0) {
                    mat3_axis(tmp, 1, m->twist);
                    mat3_mul(lrot, lrot, tmp);
                }
                if (torso && m->tilt != 0) {
                    mat3_axis(tmp, 0, m->tilt);
                    mat3_mul(lrot, lrot, tmp);
                }
                if (weapon && m->pitch != 0) {
                    mat3_axis(tmp, 0, m->pitch);
                    mat3_mul(lrot, lrot, tmp);
                }
            }
            if (anim) {
                for (int k = 0; k < m->bind_count; k++) {
                    int tr = m->bind_track[k];
                    if (m->bind_node[k] != m->skel_index[i] || tr < 0 || tr >= anim->track_count) continue;
                    int type = anim->tracks[tr].type;
                    /* The controller replaces torso and weapon rotations but keeps translation keys. */
                    if (type > 2 && (torso || weapon)) continue;
                    float v = 0;
                    if (!m->pose_dos)
                        v = anim_value(anim, tr, t) + (m->pose_off ? m->pose_off[tr] : 0.0f);
                    else if (type <= 2 || !fixed)
                        v = type <= 2 ? (float)m->pose_dos->dos_value[tr] : m->pose_dos->dos_value[tr] / 65536.0f;
                    if (type <= 2) lpos[type] += v;
                    else if (fixed) {
                        if (m->pose_dos) {
                            int slot = dos_rotation_track(m, anim, m->skel_index[i]);
                            if (m->pose_dos->dos_rot_left[slot]) {
                                memcpy(local.r, m->pose_dos->dos_rot[slot], sizeof local.r);
                                continue;
                            }
                        }
                        int32_t angle = m->pose_dos ? m->pose_dos->dos_value[tr] : dos_pose_angle(v);
                        dos_matrix axis = dos_matrix_rotation(type == 3 ? angle : 0,
                                                              type == 4 ? angle : 0, type >= 5 ? angle : 0);
                        local = dos_matrix_compose(&local, &axis);
                    } else {
                        mat3_axis(tmp, type - 3, v);
                        mat3_mul(lrot, lrot, tmp);
                    }
                }
                if (fixed && before_controller && (torso || weapon) && m->pose_dos && m->pose_dos->dos_applied) {
                    /* The animation tasks rotate the last controller pose before movement.
                     * The controller overwrites those rotations later in the frame. */
                    for (int k = m->bind_count - 1; k >= 0; k--) {
                        int tr = m->bind_track[k];
                        if (m->bind_node[k] != m->skel_index[i] || tr < 0 || tr >= anim->track_count) continue;
                        int type = anim->tracks[tr].type;
                        if (type <= 2) continue;
                        int32_t step = m->pose_dos->dos_step[tr];
                        dos_matrix axis = dos_matrix_rotation(type == 3 ? step : 0, type == 4 ? step : 0,
                                                              type >= 5 ? step : 0);
                        local = dos_matrix_compose(&local, &axis);
                        /* Replay the normalization on the servo pose at the same
                         * delta, without advancing the global countdown twice. */
                        if (m->pose_dos->dos_normalized[tr]) dos_anim_normalize(local.r);
                    }
                }
            }
            if (fixed) {
                for (int k = 0; k < 3; k++) local.p[k] = (int32_t)floorf(lpos[k] + 0.5f);
                world[i] = dos_matrix_compose(pi < 0 ? &root : &world[pi], &local);
                for (int k = 0; k < 9; k++) wrot[i][k] = world[i].r[k] / 536870912.0f;
                for (int k = 0; k < 3; k++) wpos[i][k] = (float)world[i].p[k];
            } else {
                const float *parent_rot = pi < 0 ? hr : wrot[pi];
                mat3_mul(wrot[i], parent_rot, lrot);
                for (int k = 0; k < 3; k++) {
                    float parent_pos = pi < 0 ? (float)m->origin[k] : wpos[pi][k];
                    float offset = parent_rot[k * 3] * lpos[0] + parent_rot[k * 3 + 1] * lpos[1] + parent_rot[k * 3 + 2] * lpos[2];
                    wpos[i][k] = pi < 0 ? offset + parent_pos :
                                 parent_pos + parent_rot[k * 3] * lpos[0] +
                                 parent_rot[k * 3 + 1] * lpos[1] + parent_rot[k * 3 + 2] * lpos[2];
                }
            }
            done[i] = 1;
            progress = 1;
        }
        if (!progress) break;
    }
}

static void mounts_local(mech3d *m)
{
    mech3d tmp = *m;
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3];
    int done[MECH3D_MAX_NODES], k, q;
    tmp.origin[0] = tmp.origin[1] = tmp.origin[2] = 0;
    tmp.heading = 0; tmp.twist = 0;
    solve_nodes(&tmp, NULL, 0, wrot, wpos, done, NULL, 0);
    m->mount_local_ok = 0;
    for (k = 0; k < m->skel_count; k++)
        for (q = 0; q < 8; q++)
            if (m->pofo_node[q] >= 0 && m->skel_index[k] == m->pofo_node[q] && done[k]) {
                memcpy(m->mount_local[q], wpos[k], sizeof m->mount_local[q]);
                m->mount_local_ok |= 1u << q;
            }
}
/* 0x1e7a0 searches the object tree, visiting each parent before its
 * children, newest child first. OBJL assignments survive mesh swaps. */
static int dos_group_node(const mech3d *m, int group, int i, int depth)
{
    if (m->dos_skel_group[i] == group) return i;
    if (depth >= m->skel_count) return -1;
    for (int k = m->skel_count - 1; k >= 0; --k)
        if (k != i && m->skel_parent[k] == m->skel_index[i]) {
            int found = dos_group_node(m, group, k, depth + 1);
            if (found >= 0) return found;
        }
    return -1;
}

int mech3d_dos_group_point(const mech3d *m, int group, int before_controller, float out[3])
{
    if (!mech3d_dos_hips || !m->skel_count) return -1;
    int node = dos_group_node(m, group, 0, 0);
    if (node < 0) node = dos_group_node(m, 3, 0, 0);
    if (node < 0) return -1;
    /* 0x25c1a reads the current model's world sphere centre. In the
     * cockpit some exterior meshes are replaced by zero-radius pivots. */
    dos_matrix pose[MECH3D_MAX_NODES];
    float rot[MECH3D_MAX_NODES][9], pos[MECH3D_MAX_NODES][3];
    int done[MECH3D_MAX_NODES];
    solve_nodes(m, m->pose_anim, m->pose_t, rot, pos, done, pose, before_controller);
    if (!done[node]) return -1;
    int32_t centre[3];
    memcpy(centre, pose[node].p, sizeof centre);
    for (int i = 0; i < m->part_count; ++i)
        if (m->parts[i].node == m->skel_index[node]) {
            dos_matrix_point(&pose[node], m->parts[i].dos_sphere, centre);
            break;
        }
    for (int i = 0; i < 3; ++i) out[i] = (float)centre[i];
    return 0;
}

int mech3d_group_point(const mech3d *m, int group, const float origin[3], float heading, float out[3])
{
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3], c, sn, ctr[3] = {0, 0, 0}, lw[3];
    int done[MECH3D_MAX_NODES], i, k, g, node = -1, part = -1;
    mech3d tmp = *m;
    for (g = group; g >= 0 && node < 0; g = g == 3 ? -1 : 3)   /* 0x1000fec0(group), else 0x1000fec0(3) */
        for (i = 0; i < m->part_count && node < 0; i++) if (m->parts[i].group == g && m->parts[i].node >= 0) { node = m->parts[i].node; part = i; }
    if (node < 0) return -1;
    {   /* the node's object (0x1000f760: node +0x6c) gives its world bounding centre (0x10029890: object +0x34..+0x3c) - the
         * local centre +0x28..+0x30 (the vertices' box middle, x 0.5, 0x100290c0) through the node's placement (0x10029c10) */
        const mech3d_part *p = &m->parts[part];
        if (p->model.object_count > 0 && p->model.objects[0].vert_count > 0) {
            const wtb_object *o = &p->model.objects[0];
            float mn[3], mx[3];
            int v, j;
            for (j = 0; j < 3; j++) { mn[j] = 1e30f; mx[j] = -1e30f; }
            for (v = 0; v < o->vert_count; v++) {
                float q[3] = {(float)o->verts[v].x, (float)o->verts[v].y, (float)o->verts[v].z};
                for (j = 0; j < 3; j++) { if (q[j] < mn[j]) mn[j] = q[j]; if (q[j] > mx[j]) mx[j] = q[j]; }
            }
            for (j = 0; j < 3; j++) ctr[j] = (mn[j] + mx[j]) * 0.5f;
        }
    }
    tmp.origin[0] = tmp.origin[1] = tmp.origin[2] = 0;
    tmp.heading = 0;
    solve_nodes(&tmp, (const anim_set *)m->pose_anim, m->pose_t, wrot, wpos, done, NULL, 0);
    for (k = 0; k < m->skel_count; k++) {
        const float *l = lw, *R = wrot[k];
        if (m->skel_index[k] != node || !done[k]) continue;
        for (i = 0; i < 3; i++) lw[i] = wpos[k][i] + R[i * 3] * ctr[0] + R[i * 3 + 1] * ctr[1] + R[i * 3 + 2] * ctr[2];
        c = cosf(heading * 3.14159265f / 180.0f); sn = sinf(heading * 3.14159265f / 180.0f);
        out[0] = origin[0] + c * l[0] + sn * l[2];   /* mat3_axis about y: x' = c x + s z, z' = -s x + c z */
        out[1] = origin[1] + l[1];
        out[2] = origin[2] - sn * l[0] + c * l[2];
        return 0;
    }
    return -1;
}
int mech3d_mount_world(const mech3d *m, int slot, const float origin[3], float heading, float out[3])
{
    float c, sn;
    const float *l;
    if (slot < 0 || slot > 7) return -1;
    if (m->mount_ok & (1u << slot)) {   /* posed: animation and twist as drawn */
        out[0] = origin[0] + m->mount_pos[slot][0] - m->mount_from[0];
        out[1] = origin[1] + m->mount_pos[slot][1] - m->mount_from[1];
        out[2] = origin[2] + m->mount_pos[slot][2] - m->mount_from[2];
        return 0;
    }
    if (!(m->mount_local_ok & (1u << slot))) return -1;
    l = m->mount_local[slot];
    c = cosf(heading * 3.14159265f / 180.0f); sn = sinf(heading * 3.14159265f / 180.0f);
    /* the skeleton's yaw convention (mat3_axis about y): x' = c x + s z, z' = -s x + c z */
    out[0] = origin[0] + c * l[0] + sn * l[2];
    out[1] = origin[1] + l[1];
    out[2] = origin[2] - sn * l[0] + c * l[2];
    return 0;
}

void mech3d_mount_rot(const mech3d *m, int slot, float heading, float rot[9])
{
    float c = cosf(heading * 3.14159265f / 180.0f), sn = sinf(heading * 3.14159265f / 180.0f);
    if (slot >= 0 && slot < 8 && (m->mount_ok & (1u << slot))) { memcpy(rot, m->mount_rot[slot], 9 * sizeof *rot); return; }
    rot[0] = c;   rot[1] = 0; rot[2] = sn;   /* mat3_axis about y */
    rot[3] = 0;   rot[4] = 1; rot[5] = 0;
    rot[6] = -sn; rot[7] = 0; rot[8] = c;
}

int mech3d_mount_slot(int loc)
{
    /* POFO slot = the location index (head, RT, CT, LT, RA, LA, RL, LL): the model's slot 4 sits on the arm its OBJL group
     * 5 (RA) parts are on (+x, MADDOG 380 / parts 223), slot 1 on the right torso. The table had swapped the sides (and
     * left the legs out): right-side weapons fired from the left */
    return loc >= 0 && loc < 8 ? loc : -1;
}

static void pose_parts(mech3d *m, const anim_set *anim, float t, int before_controller)
{
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3];
    int done[MECH3D_MAX_NODES], i, k;
    dos_matrix fixed[MECH3D_MAX_NODES];
    solve_nodes(m, anim, t, wrot, wpos, done, fixed, before_controller);
    m->pose_anim = anim; m->pose_t = t;
    m->eye_ok = 0;
    m->mount_ok = 0;
    m->mount_from[0] = (float)m->origin[0]; m->mount_from[1] = (float)m->origin[1]; m->mount_from[2] = (float)m->origin[2];
    for (k = 0; k < m->skel_count; k++) {
        int q;
        if (m->dos_root_point && m->skel_index[k] == 0 && done[k])
            for (q = 0; q < 3; q++) m->dos_root_pos[q] = (int32_t)lrintf(wpos[k][q]);
        if (m->pitch_node >= 0 && m->skel_index[k] == m->pitch_node && done[k])
            memcpy(m->pitch_pos, wpos[k], sizeof m->pitch_pos);
        if (m->eye_node >= 0 && m->skel_index[k] == m->eye_node && done[k]) {
            memcpy(m->eye_pos, wpos[k], sizeof m->eye_pos);
            memcpy(m->eye_rot, wrot[k], sizeof m->eye_rot);
            if (mech3d_dos_hips) m->dos_eye_yaw = dos_atan2(fixed[k].r[2], fixed[k].r[8]);
            m->eye_ok = 1;
        }
        for (q = 0; q < 8; q++)
            if (m->pofo_node[q] >= 0 && m->skel_index[k] == m->pofo_node[q] && done[k]) {
                memcpy(m->mount_pos[q], wpos[k], sizeof m->mount_pos[q]);
                memcpy(m->mount_rot[q], wrot[k], sizeof m->mount_rot[q]);
                m->mount_ok |= 1u << q;
            }
    }
    for (i = 0; i < m->part_count; i++) {
        mech3d_part *p = &m->parts[i];
        for (k = 0; k < m->skel_count; k++)
            if (m->skel_index[k] == p->node && done[k]) {
                p->pos[0] = (int32_t)lrintf(wpos[k][0]);
                p->pos[1] = (int32_t)lrintf(wpos[k][1]);
                p->pos[2] = (int32_t)lrintf(wpos[k][2]);
                memcpy(p->rot, wrot[k], sizeof p->rot);
                p->has_rot = 1;
                p->has_dos_rot = mech3d_dos_hips;
                if (p->has_dos_rot) memcpy(p->dos_rot, fixed[k].r, sizeof p->dos_rot);
                break;
            }
    }
}

void mech3d_pose(mech3d *m, const anim_set *anim, float t)
{
    pose_parts(m, anim, t, 0);
}

void mech3d_dos_pose_before_controller(mech3d *m, const anim_set *anim, float t)
{
    pose_parts(m, anim, t, 1);
}

int mech3d_dos_eye_at(const mech3d *m, const int32_t origin[3], float heading, float twist,
                      float tilt, float pitch, float pose_t, float eye[3])
{
    mech3d pose = *m;
    float wrot[MECH3D_MAX_NODES][9], wpos[MECH3D_MAX_NODES][3];
    int done[MECH3D_MAX_NODES];
    if (m->eye_node < 0) return -1;
    memcpy(pose.origin, origin, sizeof pose.origin);
    pose.heading = heading;
    pose.twist = twist;
    pose.tilt = tilt;
    pose.pitch = pitch;
    solve_nodes(&pose, (const anim_set *)m->pose_anim, pose_t, wrot, wpos, done, NULL, 1);
    for (int i = 0; i < m->skel_count; i++) {
        if (m->skel_index[i] != m->eye_node || !done[i]) continue;
        memcpy(eye, wpos[i], sizeof wpos[i]);
        return 0;
    }
    return -1;
}

void mech3d_pose_like(mech3d *m, const mech3d *base)
{
    memcpy(m->origin, base->origin, sizeof m->origin);
    m->heading = base->heading;
    m->twist = base->twist;
    m->tilt = base->tilt;
    m->pitch = base->pitch;
    m->pose_off = base->pose_off;
    m->pose_dos = base->pose_dos;
    mech3d_pose(m, (const anim_set *)base->pose_anim, base->pose_t);
}

float mech3d_stride(const mech3d *m, const anim_set *anim, int first, int count)
{
    /* body travel per key = backward motion of the planted (lowest) foot */
    mech3d tmp = *m;
    float wrot[MECH3D_MAX_NODES][9], a[MECH3D_MAX_NODES][3], b[MECH3D_MAX_NODES][3], total = 0;
    int da[MECH3D_MAX_NODES], db[MECH3D_MAX_NODES], k, i, keys = 0;
    tmp.origin[0] = tmp.origin[1] = tmp.origin[2] = 0;
    tmp.heading = 0;
    tmp.pose_dos = NULL;
    tmp.pose_off = NULL;
    for (k = first; k < first + count; k++) {
        int low = -1;
        solve_nodes(&tmp, anim, (float)k, wrot, a, da, NULL, 0);
        solve_nodes(&tmp, anim, (float)k + 1.0f, wrot, b, db, NULL, 0);
        for (i = 0; i < tmp.skel_count; i++) {
            int bound = 0, j;
            for (j = 0; j < tmp.bind_count; j++) if (tmp.bind_node[j] == tmp.skel_index[i]) bound = 1;
            if (!bound || !da[i] || !db[i]) continue;
            if (low < 0 || a[i][1] + b[i][1] < a[low][1] + b[low][1]) low = i;
        }
        if (low < 0) continue;
        total += -(b[low][2] - a[low][2]);   /* forward is +z */
        keys++;
    }
    return keys ? total / (float)keys : 0;
}

int mech3d_walk_rate(prj_archive *a, const mech3d *m, const anim_set *anim, const char *loadout,
                     float *speed, float *keys_per_s)
{
    mek_def md;
    int first = 0, count = 12;
    float stride;
    *speed = 0;
    *keys_per_s = 6.0f;
    if (mek_load(a, loadout, &md) != 0) return -1;   /* the archive, else a user design MEK\\<name>.MEK */
    /* full throttle = walk MP x 105.4945 / 64 cm per tick at 182 ticks/s = walk MP x 300 cm/s (engine 0x10041410 /
     * 0x1001a180). The cockpit's "NN kph" (0x10018470) prints |v| x 6.516 x 1.5 - half as much again as the true
     * speed - which is why DOS reads 160 kph for the 10-MP training mech (10 x 300 cm/s x 1.5 = 162) and 75 for the
     * Timber Wolf while it still closes the last 7 % to 80. The port had calibrated the true speed to the readout
     * (floor(1.5 x walk) x 300), a mech 1.4 - 1.5 x too fast. */
    *speed = (float)md.walk_mp * 300.0f;
    if (!anim || anim_sequence(anim, 0, &first, &count) != 0) return -1;
    stride = mech3d_stride(m, anim, first, count);
    if (stride > 1.0f && *speed > 0) *keys_per_s = *speed / stride;
    return 0;
}

int mech3d_default_loadout(prj_archive *a, const char *record, char *out, size_t outlen)
{
    /* MTAB entries hold NUL-separated short id, prefix, record name, display name */
    prj_record mt;
    char lower[16];
    size_t i, o;
    for (i = 0; record[i] && i < sizeof lower - 1; i++) lower[i] = (char)tolower((unsigned char)record[i]);
    lower[i] = '\0';
    if (prj_read_named(a, "MTAB", "MECH", &mt) != PRJ_OK) return -1;
    for (o = 2; o + i < mt.size; o++) {
        size_t p;
        if (mt.data[o - 1] != 0 || strcmp((const char *)mt.data + o, lower) != 0) continue;
        p = o - 1;
        while (p > 0 && mt.data[p - 1]) p--;              /* start of the preceding string (prefix) */
        snprintf(out, outlen, "%s00STD", (const char *)mt.data + p);
        for (i = 0; out[i]; i++) out[i] = (char)toupper((unsigned char)out[i]);
        prj_record_free(&mt);
        return 0;
    }
    prj_record_free(&mt);
    return -1;
}

void mech3d_hit_weights(const mech3d *m, float w[8])
{
    int i, k;
    for (i = 0; i < 8; i++) w[i] = 0;
    for (i = 0; i < m->part_count; i++) {
        const mech3d_part *p = &m->parts[i];
        const wtb_object *o;
        float mn[2] = {1e30f, 1e30f}, mx[2] = {-1e30f, -1e30f};
        if (p->group < 1 || p->group > 8 || p->model.object_count < 1) continue;
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            float x = (float)o->verts[k].x, y = (float)o->verts[k].y;
            if (x < mn[0]) mn[0] = x;
            if (x > mx[0]) mx[0] = x;
            if (y < mn[1]) mn[1] = y;
            if (y > mx[1]) mx[1] = y;
        }
        if (o->vert_count) w[p->group - 1] += (mx[0] - mn[0]) * (mx[1] - mn[1]);
    }
}

int mech3d_head_point(const mech3d *m, float out[3])
{
    int i, k, n = 0;
    if (m->eye_ok) { memcpy(out, m->eye_pos, sizeof m->eye_pos); return 0; }
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (i = 0; i < m->part_count; i++) {
        const mech3d_part *p = &m->parts[i];
        const wtb_object *o;
        if (p->group != 1 || p->model.object_count < 1) continue;
        o = &p->model.objects[0];
        for (k = 0; k < o->vert_count; k++) {
            const wtb_vertex *v = &o->verts[k];
            float w[3], a;
            if (p->has_rot) {
                const float *R = p->rot;
                w[0] = R[0] * (float)v->x + R[1] * (float)v->y + R[2] * (float)v->z + (float)p->pos[0];
                w[1] = R[3] * (float)v->x + R[4] * (float)v->y + R[5] * (float)v->z + (float)p->pos[1];
                w[2] = R[6] * (float)v->x + R[7] * (float)v->y + R[8] * (float)v->z + (float)p->pos[2];
            } else {
                a = p->yaw * 3.14159265f / 180.0f;
                w[0] = cosf(a) * (float)v->x + sinf(a) * (float)v->z + (float)p->pos[0];
                w[1] = (float)v->y + (float)p->pos[1];
                w[2] = -sinf(a) * (float)v->x + cosf(a) * (float)v->z + (float)p->pos[2];
            }
            for (n = 0; n < 3; n++) { if (w[n] < lo[n]) lo[n] = w[n]; if (w[n] > hi[n]) hi[n] = w[n]; }
            n = 1;
        }
    }
    if (lo[0] > hi[0]) return -1;
    for (k = 0; k < 3; k++) out[k] = 0.5f * (lo[k] + hi[k]);
    return 0;
}

/* world point -> the part's model space */
static void to_local(const mech3d_part *p, const float w[3], float l[3])
{
    float q[3] = {w[0] - (float)p->pos[0], w[1] - (float)p->pos[1], w[2] - (float)p->pos[2]};
    if (p->has_rot) {
        const float *R = p->rot;   /* local = R^T q */
        l[0] = R[0] * q[0] + R[3] * q[1] + R[6] * q[2];
        l[1] = R[1] * q[0] + R[4] * q[1] + R[7] * q[2];
        l[2] = R[2] * q[0] + R[5] * q[1] + R[8] * q[2];
    } else {
        float a = p->yaw * 3.14159265f / 180.0f, c = cosf(a), sn = sinf(a);
        l[0] = c * q[0] - sn * q[2];
        l[1] = q[1];
        l[2] = sn * q[0] + c * q[2];
    }
}

/* the piece's bounding sphere in model space (0x10029060, at load): the centre is the middle of its vertex box (object
 * +0x28, placed by 0x10029c10), the radius (+0x40) the farthest vertex from it - as msim's piece_sphere for the probes */
static void build_sphere(mech3d_part *p)
{
    const wtb_object *o;
    float mn[3] = {3.4e38f, 3.4e38f, 3.4e38f}, mx[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, c[3], r2 = 0;
    int k, j;
    p->sphere_ok = 1;
    p->hull_radius = 0;
    if (p->model.object_count < 1) return;
    o = &p->model.objects[0];
    if (o->vert_count < 1) return;
    for (k = 0; k < o->vert_count; k++) {
        const float v[3] = {(float)o->verts[k].x, (float)o->verts[k].y, (float)o->verts[k].z};
        for (j = 0; j < 3; j++) { if (v[j] < mn[j]) mn[j] = v[j]; if (v[j] > mx[j]) mx[j] = v[j]; }
    }
    for (j = 0; j < 3; j++) c[j] = (mn[j] + mx[j]) * 0.5f;
    for (k = 0; k < o->vert_count; k++) {
        float dx = (float)o->verts[k].x - c[0], dy = (float)o->verts[k].y - c[1], dz = (float)o->verts[k].z - c[2];
        if (dx * dx + dy * dy + dz * dz > r2) r2 = dx * dx + dy * dy + dz * dz;
    }
    memcpy(p->hull_center, c, sizeof c);
    p->hull_radius = sqrtf(r2);
}

/* DOS 0x37f60: midpoint rounded down, then the farthest vertex radius truncated. */
void mech3d_dos_model_sphere(const wtb_object *o, int32_t sphere[4])
{
    if (o->vert_count == 0) {
        memset(sphere, 0, 4 * sizeof *sphere);
        return;
    }
    /* A moving model may already have its depth-buffer decal offsets.
     * 0x37f60 sees the original coordinates on every axis. */
    const wtb_vertex *first = o->verts;
    int32_t mn[3] = {wtb_vertex_x(first, 1), wtb_vertex_y(first, 1), wtb_vertex_z(first, 1)};
    int32_t mx[3] = {mn[0], mn[1], mn[2]};
    for (int i = 1; i < o->vert_count; i++) {
        const wtb_vertex *vertex = &o->verts[i];
        const int32_t v[3] = {wtb_vertex_x(vertex, 1), wtb_vertex_y(vertex, 1), wtb_vertex_z(vertex, 1)};
        for (int j = 0; j < 3; j++) {
            if (v[j] < mn[j]) mn[j] = v[j];
            if (v[j] > mx[j]) mx[j] = v[j];
        }
    }
    for (int j = 0; j < 3; j++) sphere[j] = (int32_t)(((int64_t)mn[j] + mx[j]) >> 1);
    double radius2 = 0;
    for (int i = 0; i < o->vert_count; i++) {
        double dx = (double)wtb_vertex_x(&o->verts[i], 1) - sphere[0];
        double dy = (double)wtb_vertex_y(&o->verts[i], 1) - sphere[1];
        double dz = (double)wtb_vertex_z(&o->verts[i], 1) - sphere[2];
        radius2 = fmax(radius2, dx * dx + dy * dy + dz * dz);
    }
    sphere[3] = (int32_t)sqrt(radius2);
}

int mech3d_dos_hull_sphere(const mech3d *m, int part, unsigned gone_mask, float sphere[4])
{
    const mech3d_part *p = &m->parts[part];
    if (p->hidden || !p->objl || mech3d_fly_loc(m, part, gone_mask)) return 0;
    const int32_t *local = p->dos_sphere;
    if (local[3] <= 0) return 0;
    int32_t centre[3];
    dos_matrix mtx;
    if (!p->has_rot) mtx = dos_matrix_rotation(0, dos_pose_angle(p->yaw), 0);
    else if (p->has_dos_rot) memcpy(mtx.r, p->dos_rot, sizeof mtx.r);
    else for (int i = 0; i < 9; i++) mtx.r[i] = (int32_t)llround((double)p->rot[i] * 536870912.0);
    memcpy(mtx.p, p->pos, sizeof mtx.p);
    dos_matrix_point(&mtx, local, centre);
    for (int i = 0; i < 3; i++) sphere[i] = (float)centre[i];
    sphere[3] = (float)local[3];
    return 1;
}

/* Engine 0x100103e0 over a unit's pieces: each piece is a type 6 object (0x10026430 -> 0x1000ffd0(6)), which has no
 * test of its own in 0x1024b3a8, so 0x10010650 -> 0x100107b0 takes the bounding sphere's entry (0x10029db0) as the
 * hit: the projection on the segment less the radius; a start inside the sphere hits at 10 cm, an entry before the
 * start (0) leaves the whole segment; past the segment's end, a miss. The nearest piece wins (strictly nearer: the
 * first in the list keeps a tie). The piece's location is its object +0x16 (0x10026430 -> 0x10029840, from the OBJL
 * chunk 0x1003ecb1; 0 for a piece without one), which 0x10044f60 passes to the damage (0x100171d0). */
int mech3d_hull_hit(mech3d *m, const float o[3], const float d[3], unsigned gone_mask, float *t, int *loc)
{
    float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), best = 3.4e38f;
    int i, hit = 0;
    if (!(len > 0.0f)) return 0;
    for (i = 0; i < m->part_count; i++) {
        mech3d_part *p = &m->parts[i];
        float l0[3], v[3], c2, b, tp, e, hl, r;
        if (p->hidden || !p->objl || p->model.object_count < 1 || mech3d_fly_loc(m, i, gone_mask)) continue;   /* blown off: out of
                                                                                                    * the list (0x10015be0) */
        if (!p->sphere_ok) build_sphere(p);
        r = p->hull_radius;
        if (!(r >= 1e-7f)) continue;                     /* 0x10029db0: no radius, no entry */
        to_local(p, o, l0);
        v[0] = p->hull_center[0] - l0[0]; v[1] = p->hull_center[1] - l0[1]; v[2] = p->hull_center[2] - l0[2];
        c2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - r * r;
        if (c2 < 0) e = 10.0f;                           /* the start inside: 10 cm (0x10247700) */
        else {
            float ld[3], w[3] = {o[0] + d[0], o[1] + d[1], o[2] + d[2]};
            to_local(p, w, ld);
            b = v[0] * (ld[0] - l0[0]) + v[1] * (ld[1] - l0[1]) + v[2] * (ld[2] - l0[2]);
            if (b < 0) continue;                         /* behind the start */
            tp = b / len;
            if (tp * tp - c2 < 0) continue;              /* passes outside */
            e = tp - r;
            if (e < 0) e = 0;
            else if (len <= e) continue;                 /* entered past the end */
        }
        hl = e > 0 ? e : len;                            /* 0x100107b0: the segment ends at the entry */
        if (!(e < best) || !(hl < best)) continue;
        best = hl; hit = 1;
        *loc = p->group;
    }
    if (hit) *t = best < len ? best / len : 1.0f;
    return hit;
}

/* ---- path tasks (TSK type 5 over PTBL paths): see mech3d.h -------------------------------------------------- */

#define WP_NODES (MAX_NODES * 4)
/* the path tasks' clock: the 3Dfx DLL's 181 ticks a second (0x10248490, 0x102471c4, 0x102471e4); the DOS edition's 182
 * (MW2.EXE 0x1b9a0 / 0x1b729 0xb6, the servos chop(0.3 x 182) = 54 - the GBL port's audit; MW2.EXE the same code) */
#define WP_CLOCK (mech3d_dos_hips ? 182.0f : 181.0f)
#define WP_TAU (mech3d_dos_hips ? 54.0f : 0.3f * 181.0f)   /* the filters' time constant */
typedef struct { float R[9], t[3]; } wp_xf;
typedef struct { float last, target, cur; } wp_filt;
typedef struct {
    char     rec[11];
    int16_t  parent[WP_NODES];
    uint8_t  present[WP_NODES], dyn[WP_NODES], over[WP_NODES];
    uint8_t  anim[WP_NODES];      /* turned / moved in place by a spin (type 0) or circling (type 2) task: carries its subtree */
    wp_xf    local[WP_NODES];     /* the node's local transform: its OBJ placement (yaw, as world3d_append), or its path's */
    wp_xf    over_xf[WP_NODES];   /* a destroyed variant put in its intact object's place: this world transform */
    wp_xf    place;               /* the record's placement in the world (BLKX), recovered from a placed part */
} wp_rec;
typedef struct {
    int      type;                /* TSK type: 5 path, 0 spin, 1 colour frames, 2 circling, 4 sound */
    int      rec, node, mode, rotate, ended;   /* mode 0 loop, 1 repeat, 2 oneshot */
    uint32_t period;
    int      object_order, authored_order;
    float    due, start;
    int      path;
    wp_filt  pos[3], ang[3];
    int32_t  dos_path_angle[3];   /* the path controller's current 16.16 angles */      /* x y z; pitch yaw roll */
    float    k[4], last;          /* type 0: degrees (pitch, yaw, roll) per k[3] ticks; type 2: yaw deg / s, cm / s, the
                                   * circling angle, on; last = the previous run (ticks) */
    uint16_t frames[16];          /* type 1: the colour words (index << 4) */
    int      nframes, *cparts, ncparts;   /* type 1: the frame count; the world parts of the node's model */
    int      dos_colour_count;    /* type 1: polygon count on the first run (0x1b3a6) */
    int      range;               /* type 4: audible range, cm */
    char     snd[24];             /* type 4: the sound's SNDTABLE name */
    int      runs;                /* type 4: runs so far (the caller acts once per run, 0x1000ec90 case 1) */
    float    dos_sound_pos[3];    /* the placed node when the sound task starts */
    int32_t  dyaw, dspd, dang;    /* type 2, DOS (0x1b5e0): yaw deg / s and cm / s in 16.16, the angle in 16.16 */
    int32_t  spin[3], spin_period, spin_last;   /* DOS task angles and last whole tick */
    int      dos_rotation;        /* index + 1 of the first rotation task for this node */
    unsigned spin_left;
    dos_matrix spin_matrix;
} wp_task;
struct world3d_paths {
    wp_rec   *recs;
    int       nrec;
    bwd_path *paths;              /* the mission's path table in load order (0x101e8e20: 64 at most) */
    int       npath;
    wp_task  *tasks;
    int       ntask;
    int      *part_rec, *part_node;   /* per world part: the record / OBJ node it hangs on when carried, -1 */
    int       nparts;
    int       dos_started;
    int       light_record, light_node;   /* LITO: record index + 1, and its OBJ index */
};

static void wp_yaw(wp_xf *x, float deg)
{
    float c = cosf(deg * 3.14159265f / 180.0f), s = sinf(deg * 3.14159265f / 180.0f);
    x->R[0] = c;  x->R[1] = 0; x->R[2] = s;
    x->R[3] = 0;  x->R[4] = 1; x->R[5] = 0;
    x->R[6] = -s; x->R[7] = 0; x->R[8] = c;
}

/* 0x1002f070 mode 0: R = Ry(yaw) Rx(pitch) Rz(roll), column vectors */
static void wp_pyr(float *R, float pitch, float yaw, float roll)
{
    float a = pitch * 0.017453292f, b = yaw * 0.017453292f, c = roll * 0.017453292f;
    float s1 = sinf(a), c1 = cosf(a), s2 = sinf(b), c2 = cosf(b), s3 = sinf(c), c3 = cosf(c);
    R[0] = s2 * s1 * s3 + c3 * c2; R[1] = s2 * s1 * c3 - s3 * c2; R[2] = s2 * c1;
    R[3] = s3 * c1;                R[4] = c3 * c1;                R[5] = -s1;
    R[6] = s1 * s3 * c2 - c3 * s2; R[7] = s1 * c3 * c2 + s3 * s2; R[8] = c2 * c1;
}

static void wp_mul(const wp_xf *a, const wp_xf *b, wp_xf *o)
{
    wp_xf r;
    int32_t offset[3];
    int i, j;
    if (mech3d_dos_hips)
        for (i = 0; i < 3; i++) offset[i] = (int32_t)lrintf(b->t[i]);
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) r.R[i * 3 + j] = a->R[i * 3] * b->R[j] + a->R[i * 3 + 1] * b->R[3 + j] + a->R[i * 3 + 2] * b->R[6 + j];
        if (mech3d_dos_hips) {
            /* Keep each animated child's placed translation in whole
             * centimetres, just as for the static scene hierarchy. */
            int64_t shift = 0;
            for (j = 0; j < 3; j++)
                shift += llround((double)a->R[i * 3 + j] * 536870912.0) * offset[j];
            r.t[i] = (float)((int32_t)lrintf(a->t[i]) + dos_round29(shift));
        } else r.t[i] = a->R[i * 3] * b->t[0] + a->R[i * 3 + 1] * b->t[1] + a->R[i * 3 + 2] * b->t[2] + a->t[i];
    }
    *o = r;
}

static int wp_root(const wp_rec *r, int i) { int p = r->parent[i]; return p < 0 || p >= WP_NODES || p == i || !r->present[p]; }

static int wp_world(const wp_rec *r, int i, wp_xf *out, int depth)
{
    wp_xf p;
    if (i < 0 || i >= WP_NODES || !r->present[i] || depth > 64) return -1;
    if (r->over[i]) { *out = r->over_xf[i]; return 0; }
    /* a root's local matrix is block matrix x OBJ (0x10025450: 0x101dd738[block] -> 0x1002ef10 -> 0x1000f880); a path
     * replaces it, so a root's path is in world coordinates (CYANARE1's monorail: OBJ + BLKX = its path's point 0) */
    if (wp_root(r, i)) { if (r->dyn[i]) *out = r->local[i]; else wp_mul(&r->place, &r->local[i], out); return 0; }
    if (wp_world(r, r->parent[i], &p, depth + 1) != 0) return -1;
    wp_mul(&p, &r->local[i], out);
    return 0;
}

static int wp_under(const wp_rec *r, int i, int anc)   /* i is anc or below it */
{
    int d;
    for (d = 0; d < 64 && i >= 0 && i < WP_NODES && r->present[i]; d++) {
        if (i == anc) return 1;
        if (wp_root(r, i)) break;
        i = r->parent[i];
    }
    return 0;
}

static int wp_carried(const wp_rec *r, int i)   /* a path (or spin / circling) node at or above i */
{
    int d;
    for (d = 0; d < 64 && i >= 0 && i < WP_NODES && r->present[i]; d++) {
        if (r->dyn[i] || r->anim[i]) return 1;
        if (wp_root(r, i)) break;
        i = r->parent[i];
    }
    return 0;
}

static void wp_reset(wp_task *t, const bwd_path *ph, float now)
{
    const bwd_path_point *first = &ph->pt[0];
    const int parked_start = mech3d_dos_hips && !t->rotate && ph->count > 1 &&
                             first->p[0] == ph->pt[1].p[0] && first->p[1] == ph->pt[1].p[1] &&
                             first->p[2] == ph->pt[1].p[2];
    const int32_t start_angles[3] = {first->pitch, first->yaw, first->roll};
    int k;
    for (k = 0; k < 3; k++) {
        t->pos[k].last = t->ang[k].last = now;
        t->pos[k].target = t->pos[k].cur = first->p[k];
        t->ang[k].target = t->ang[k].cur = 0;
        /* A stationary first leg is already posed at load time. */
        t->dos_path_angle[k] = parked_start ? (int32_t)((uint32_t)start_angles[k] << 16) : 0;
    }
}

/* 0x1003b7e0 / 0x1003b900 */
static float wp_filter(wp_filt *f, float now, int angle)
{
    float d = f->target - f->cur, step;
    if (angle) { d = fmodf(d, 360.0f); if (d > 180.0f) d -= 360.0f; else if (d < -180.0f) d += 360.0f; }
    else if (fabsf(d) < 1e-7f) { f->cur = f->target; f->last = now; return f->cur; }
    step = (now - f->last) * d / WP_TAU;
    if ((d < 0 && step <= d) || (d > 1e-7f && d <= step)) f->cur = f->target;
    else f->cur += step;
    if (angle) f->cur = fmodf(f->cur, 360.0f);
    f->last = now;
    return f->cur;
}

/* aim the angle filter at a (its value moved by whole turns to within 180 degrees of it, 0x1000f40b) */
static void wp_aim(wp_filt *f, float a)
{
    float d = a - f->cur;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    f->target = a;
    f->cur = a - d;
}

/* 0x10030120: the heading of (dx, dz), degrees from +z towards +x, from the engine's arctangent table (0x1002ffb0 fills
 * 0x1015e6f0[i] = atan(i / 512) in degrees, i = 0..511, [512] = 45): the smaller of |dx|, |dz| over the larger, x 512 +
 * 0.5, truncated, is the index - |dx| < |dz|: table; else 90 - table; |dz| negative: 180 - that; dx negative: negated.
 * Both under 1e-7: 45; dx alone: 0 / 180 by dz's sign; dz alone: 90 / -90 by dx's; |dx| = |dz| (within 1e-7): 45.
 * Steps of 1/512 in the ratio: within 0.056 degrees of atan2 */
static float wp_heading(float dx, float dz)
{
    static float tab[513];
    float ax = fabsf(dx), az = fabsf(dz), r;
    if (tab[512] == 0.0f) {
        int i;
        for (i = 0; i < 512; i++) tab[i] = (float)(atan((double)i * 0.001953125) * 57.29577957855229);
        tab[512] = 45.0f;
    }
    if (ax < 1e-7f) return az < 1e-7f ? 45.0f : dz < 0 ? 180.0f : 0.0f;
    if (az < 1e-7f) return dx < 0 ? -90.0f : 90.0f;
    if (fabsf(ax - az) < 1e-7f) r = 45.0f;
    else if (ax < az) r = tab[(int)(ax / az * 512.0f + 0.5f)];
    else r = 90.0f - tab[(int)(az / ax * 512.0f + 0.5f)];
    if (dz < 0) r = 180.0f - r;
    if (dx < 0) r = -r;
    return r;
}
float mech3d_heading(float dx, float dz) { return wp_heading(dx, dz); }

/* MW2.EXE 0x1bf60 sets the direction in 16.16 and 0x49c20 advances each
 * angle along its shortest arc before building the node's matrix. */
static void wp_dos_path_rotation(wp_task *t, const bwd_path_point *c, const bwd_path_point *nx,
                                 float now, float rotation[9])
{
    const int32_t turn = 360 * 65536;
    int32_t target[3] = {(int32_t)((uint32_t)c->pitch << 16),
                         (int32_t)((uint32_t)c->yaw << 16),
                         (int32_t)((uint32_t)c->roll << 16)};
    if (t->rotate) {
        const int32_t dx = (int32_t)((int64_t)nx->p[0] - (int64_t)c->p[0]);
        const int32_t dy = (int32_t)((int64_t)nx->p[1] - (int64_t)c->p[1]);
        const int32_t dz = (int32_t)((int64_t)nx->p[2] - (int64_t)c->p[2]);
        target[0] = (int32_t)((uint32_t)target[0] - (uint32_t)dos_asin((int32_t)((uint32_t)dy << 13)));
        target[1] = (int32_t)((uint32_t)target[1] + (uint32_t)dos_atan2(dx, dz));
    }
    for (int i = 0; i < 3; i++) {
        const int32_t current = t->dos_path_angle[i];
        int32_t delta = (int32_t)((uint32_t)target[i] - (uint32_t)current) % turn;
        if (delta > turn / 2) delta -= turn;
        else if (delta < -turn / 2) delta += turn;
        const int elapsed = (int)(now - t->ang[i].last);
        const int32_t next = dos_drive_servo(current, current + delta, elapsed, 54);
        t->dos_path_angle[i] = (next == current + delta ? target[i] : next) % turn;
        t->ang[i].last = now;
    }
    const dos_matrix pose = dos_matrix_rotation(t->dos_path_angle[0], t->dos_path_angle[1], t->dos_path_angle[2]);
    for (int i = 0; i < 9; i++) rotation[i] = (float)pose.r[i] / 536870912.0f;
}

/* one run of the task (0x1000ee10 mode 1); 0 = the task ends */
static int wp_run(world3d_paths *P, wp_task *t, float now)
{
    const bwd_path *ph = &P->paths[t->path];
    const bwd_path_point *c, *nx;
    wp_rec *r = &P->recs[t->rec];
    float el = now - t->start, acc = 0, before = 0, f, v[3], a[3];
    int n = ph->count, i, k;
    if (n <= 1) return 0;
    for (i = 0; i < n; i++) {
        before = acc;
        acc += (float)ph->pt[i].ticks;
        if (acc >= el) break;
    }
    if (i >= n - 1) {
        if (t->mode == 2) return 0;                         /* oneshot: done at the last point */
        if (t->mode == 1) {                                  /* repeat: back to point 0 */
            t->start = now;
            wp_reset(t, ph, now);
            i = 0; el = 0; before = 0;
        } else if (i == n) {                                 /* loop: past the closing segment, wrap */
            el -= acc;
            t->start = now - el;
            i = 0; before = 0;
        }
    }
    c = &ph->pt[i];
    nx = n - i == 1 ? &ph->pt[0] : &ph->pt[i + 1];
    f = c->ticks > 0 ? (el - before) / (float)c->ticks : 1.0f;
    if (mech3d_dos_hips) {
        /* 0x1bed3 interpolates to an integer cm using a 16.16 fraction.
         * The position servo (0x49b80) truncates each step toward zero. */
        const int64_t fraction = c->ticks > 0 ? (int64_t)(el - before) * 65536 / c->ticks : 65536;
        for (k = 0; k < 3; k++) {
            wp_filt *pos = &t->pos[k];
            const int64_t distance = (int64_t)nx->p[k] - (int64_t)c->p[k];
            const int64_t target = (int64_t)c->p[k] + ((distance * fraction + 32768) >> 16);
            const int64_t dt = (int64_t)(now - pos->last);
            const int64_t current = (int64_t)pos->cur;
            v[k] = pos->cur = (float)(dt >= 54 ? target : current + (target - current) * dt / 54);
            pos->last = now;
        }
    } else {
        for (k = 0; k < 3; k++) {
            t->pos[k].target = c->p[k] + (nx->p[k] - c->p[k]) * f;
            v[k] = wp_filter(&t->pos[k], now, 0);
        }
    }
    wp_xf *local = &r->local[t->node];
    memcpy(local->t, v, sizeof v);
    if (mech3d_dos_hips) {
        wp_dos_path_rotation(t, c, nx, now, local->R);
        return 1;
    }
    a[1] = (float)c->yaw;
    a[0] = (float)c->pitch;
    a[2] = (float)c->roll;
    if (t->rotate) {
        float s = (nx->p[1] - c->p[1]) / 65536.0f;          /* asin of dy x 2^-16 (0x102471fc), as the engine */
        a[1] += wp_heading(nx->p[0] - c->p[0], nx->p[2] - c->p[2]);
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        a[0] -= asinf(s) * 57.29578f;
    }
    for (k = 0; k < 3; k++) { wp_aim(&t->ang[k], a[k]); a[k] = wp_filter(&t->ang[k], now, 1); }
    wp_pyr(local->R, a[0], a[1], a[2]);
    return 1;
}

/* the node's local rotation turned in its own frame: R = R x Rpyr (0x1000f9d0 -> 0x1000f940: 0x1002ed60 local x M), then
 * re-orthonormalised (the engine does that every 64-191 turns, 0x1002f500) */
static void wp_turn(wp_xf *x, float pitch, float yaw, float roll)
{
    float M[9], o[9], l;
    int i, j;
    wp_pyr(M, pitch, yaw, roll);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) o[i * 3 + j] = x->R[i * 3] * M[j] + x->R[i * 3 + 1] * M[3 + j] + x->R[i * 3 + 2] * M[6 + j];
    /* Gram-Schmidt on the columns */
    l = sqrtf(o[0] * o[0] + o[3] * o[3] + o[6] * o[6]);
    if (l > 1e-9f) { o[0] /= l; o[3] /= l; o[6] /= l; }
    l = o[0] * o[1] + o[3] * o[4] + o[6] * o[7];
    o[1] -= l * o[0]; o[4] -= l * o[3]; o[7] -= l * o[6];
    l = sqrtf(o[1] * o[1] + o[4] * o[4] + o[7] * o[7]);
    if (l > 1e-9f) { o[1] /= l; o[4] /= l; o[7] /= l; }
    o[2] = o[3] * o[7] - o[6] * o[4]; o[5] = o[6] * o[1] - o[0] * o[7]; o[8] = o[0] * o[4] - o[3] * o[1];
    memcpy(x->R, o, sizeof o);
}

static void wp_dos_turn(wp_task *t, wp_xf *x, int32_t pitch, int32_t yaw, int32_t roll, unsigned *phase)
{
    mech3d_dos_rotate(t->spin_matrix.r, &t->spin_left, phase, pitch, yaw, roll);
    for (int i = 0; i < 9; i++) x->R[i] = (float)t->spin_matrix.r[i] / 536870912.0f;
}

/* one run of a type 0-4 task; 0 = the task ends */
static int wp_run_other(world3d_paths *P, mech3d *world, wp_task *t, float now, unsigned *dos_phase)
{
    wp_rec *r = &P->recs[t->rec];
    wp_xf *x = &r->local[t->node];
    if (t->type == 0 && dos_phase && t->dos_rotation) {   /* MW2.EXE 0x1b55b -> 0x1e140 */
        int32_t tick = (int32_t)now;
        int32_t elapsed = (int32_t)((uint32_t)(tick - t->spin_last) << 16) / t->spin_period;
        int32_t angle[3];
        t->spin_last = tick;
        for (int i = 0; i < 3; i++) angle[i] = (int32_t)(((int64_t)t->spin[i] * elapsed + 32768) >> 16);
        wp_dos_turn(&P->tasks[t->dos_rotation - 1], x, angle[0], angle[1], angle[2], dos_phase);
        return 1;
    }
    if (t->type == 0) {   /* spin (0x1000e880): each angle turns by its rate x elapsed / (seconds x 181) */
        float q = (now - t->last) / (t->k[3] * (WP_CLOCK / 181.0f));   /* (k[3] = seconds x 181 at the load) */
        t->last = now;
        wp_turn(x, t->k[0] * q, t->k[1] * q, t->k[2] * q);
        return 1;
    }
    if (t->type == 2 && dos_phase && t->dos_rotation) {   /* DOS 0x1b6ef: once when the task is due */
        int32_t tick = (int32_t)now;
        int32_t dt16 = (int32_t)(((int64_t)(tick - t->spin_last) * 65536) / 182);
        int32_t distance = (int32_t)(((int64_t)t->dspd * dt16 + 0x8000) >> 16) >> 16;
        int32_t turn = (int32_t)(((int64_t)t->dyaw * dt16 + 0x8000) >> 16);
        int64_t dx = (int64_t)dos_cos(t->dang) * distance;
        int64_t dz = -(int64_t)dos_sin(t->dang) * distance;
        t->spin_last = tick;
        x->t[0] += (float)(((dx + 0x8000) >> 16) >> 13);
        x->t[2] += (float)(((dz + 0x8000) >> 16) >> 13);
        wp_dos_turn(&P->tasks[t->dos_rotation - 1], x, 0, turn, 0, dos_phase);
        t->dang = (int32_t)(((int64_t)t->dang + turn) % (360 * 65536));
        return 1;
    }
    if (t->type == 2) {   /* circling (0x1000ea50): a step along the heading + 90, then a yaw turn */
        float dts = (now - t->last) * (1.0f / WP_CLOCK), d, a = t->k[2] * 0.017453292f, dy;   /* 0x102471e4: 1 / 181 */
        if (t->k[3] == 0) return 0;
        t->last = now;
        d = t->k[1] * dts;
        x->t[0] += cosf(a) * d;   /* 0x1000f850: (sin(a + 90), 0, -sin(a)) x d added to the local translation */
        x->t[2] -= sinf(a) * d;
        dy = t->k[0] * dts;
        wp_turn(x, 0.0f, dy, 0.0f);
        t->k[2] = fmodf(t->k[2] + dy, 360.0f);
        return 1;
    }
    if (t->type == 1) {   /* colour frames (0x1000e6e0): polygon i takes frame (i + now / period) mod n */
        int per = t->period ? (int)t->period : 1, ph = ((int)now / per) % t->nframes, j, o, i;
        for (j = 0; j < t->ncparts; j++) {
            if (t->cparts[j] >= world->part_count) continue;
            mech3d_part *pp = &world->parts[t->cparts[j]];
            int first = 0, end = pp->model.object_count;
            const int dos = mech3d_dos_hips && !pp->model.extended;
            if (dos && end > 0) {
                /* 0x38950 writes only the current model, up to its own polygon count. */
                first = pp->dos_draw_object;
                end = first + 1;
            }
            for (o = first; o < end; o++) {
                wtb_object *obj = &pp->model.objects[o];
                const int count = dos && t->dos_colour_count < obj->poly_count ?
                                  t->dos_colour_count : obj->poly_count;
                for (i = 0; i < count; i++) obj->polys[i].color = t->frames[(i + ph) % t->nframes];
            }
        }
        return 1;
    }
    if (t->type == 4) t->runs++;   /* sound: played by the caller once per run (world3d_paths_sounds) */
    return 1;
}

static void wp_place_parts(world3d_paths *P, mech3d *world, int only_rec, int only_under)
{
    int q;
    for (q = 0; q < P->nparts && q < world->part_count; q++) {
        mech3d_part *pp = &world->parts[q];
        wp_xf w;
        int ri = P->part_rec[q], node = P->part_node[q];
        if (only_rec >= 0) {   /* a destroyed variant's subtree */
            if (strcmp(pp->rec, P->recs[only_rec].rec) != 0 || !wp_under(&P->recs[only_rec], pp->obj_index, only_under)) continue;
            ri = only_rec; node = pp->obj_index;
        } else if (ri < 0) continue;
        if (wp_world(&P->recs[ri], node, &w, 0) != 0) continue;
        pp->pos[0] = (int32_t)lrintf(w.t[0]); pp->pos[1] = (int32_t)lrintf(w.t[1]); pp->pos[2] = (int32_t)lrintf(w.t[2]);
        /* The path replaces the original placement, including any four-centimetre
         * decal lift. Don't subtract that lift again when the vehicle settles. */
        pp->ground_draw_lift = 0;
        memcpy(pp->rot, w.R, sizeof w.R);
        pp->has_rot = 1;
        pp->has_dos_rot = 0;   /* the path replaces the authored pose */
    }
}

/* A path-carried vehicle's flat details for a depth-buffered renderer. The DOS and 3D engines draw an object's polygons
 * in their own order over what was drawn before it (the painter's way), so a vehicle's polygons that lie ON a surface
 * show: Wolf 3's cars carry their headlight beam (colour 0x1170) and underside at height 0, in the road, and their
 * yellow headlamps (0x0030) about a centimetre in front of the nose. In a depth buffer the road hid the beam and the
 * nose fought the lamps, a lamp sinking into the car from some angles (user report, 1.1.37). Here (once per model):
 * surface vertices at height 0 or below go 8 cm up (over the roads' 4). A polygon lying within 3 cm of another face of the model, over it,
 * comes 3 cm out along that face's outward normal. */
static void vehicle_decals(wtb_object *o)
{
    enum { DECAL_OFFSET = 1, SURFACE_VERTEX = 2 };
    float ctr[3] = {0, 0, 0};
    unsigned char *mv;
    int i, k, j, e, c;
    if (!o || o->vert_count < 3 || o->vehicle_decals_applied) return;
    if (!(mv = calloc((size_t)o->vert_count, 1))) return;
    o->vehicle_decals_applied = 1;
    for (i = 0; i < o->vert_count; i++) { ctr[0] += (float)o->verts[i].x; ctr[1] += (float)o->verts[i].y; ctr[2] += (float)o->verts[i].z; }
    for (c = 0; c < 3; c++) ctr[c] /= (float)o->vert_count;
    for (i = 0; i < o->poly_count; i++) {
        const wtb_poly *P = &o->polys[i];
        float pc[3] = {0, 0, 0};
        if (P->n < 3) continue;
        for (e = 0; e < P->n; e++) {
            const int ix = P->idx[e];
            mv[ix] |= SURFACE_VERTEX;
            pc[0] += (float)o->verts[ix].x;
            pc[1] += (float)o->verts[ix].y;
            pc[2] += (float)o->verts[ix].z;
        }
        for (c = 0; c < 3; c++) pc[c] /= (float)P->n;
        for (k = 0; k < o->poly_count; k++) {
            const wtb_poly *Q = &o->polys[k];
            const wtb_vertex *a, *b, *d;
            float u[3], v[3], nq[3], l, off, qc[3] = {0, 0, 0}, mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
            int on = 1, shared = 0;
            if (k == i || Q->n < 3) continue;
            a = &o->verts[Q->idx[0]]; b = &o->verts[Q->idx[1]]; d = &o->verts[Q->idx[2]];
            u[0] = (float)(b->x - a->x); u[1] = (float)(b->y - a->y); u[2] = (float)(b->z - a->z);
            v[0] = (float)(d->x - a->x); v[1] = (float)(d->y - a->y); v[2] = (float)(d->z - a->z);
            nq[0] = u[1] * v[2] - u[2] * v[1]; nq[1] = u[2] * v[0] - u[0] * v[2]; nq[2] = u[0] * v[1] - u[1] * v[0];
            l = sqrtf(nq[0] * nq[0] + nq[1] * nq[1] + nq[2] * nq[2]);
            if (l < 1e-3f) continue;
            for (c = 0; c < 3; c++) nq[c] /= l;
            for (e = 0; e < Q->n; e++) {
                const wtb_vertex *w = &o->verts[Q->idx[e]];
                const float wp[3] = {(float)w->x, (float)w->y, (float)w->z};
                for (c = 0; c < 3; c++) { qc[c] += wp[c] / (float)Q->n; if (wp[c] < mn[c]) mn[c] = wp[c]; if (wp[c] > mx[c]) mx[c] = wp[c]; }
            }
            for (e = 0; e < P->n && on; e++) {
                const wtb_vertex *w = &o->verts[P->idx[e]];
                const float dd = ((float)w->x - (float)a->x) * nq[0] + ((float)w->y - (float)a->y) * nq[1] + ((float)w->z - (float)a->z) * nq[2];
                int q2;
                if (fabsf(dd) > 3.0f) on = 0;
                for (q2 = 0; q2 < Q->n; q2++) if (Q->idx[q2] == P->idx[e]) shared = 1;
            }
            if (!on || shared) continue;
            for (c = 0; c < 3; c++) if (pc[c] < mn[c] - 2.0f || pc[c] > mx[c] + 2.0f) on = 0;   /* over the face */
            if (!on) continue;
            off = (qc[0] - ctr[0]) * nq[0] + (qc[1] - ctr[1]) * nq[1] + (qc[2] - ctr[2]) * nq[2] < 0 ? -3.0f : 3.0f;
            for (e = 0; e < P->n; e++) {
                wtb_vertex *w = &o->verts[P->idx[e]];
                if (mv[P->idx[e]] & DECAL_OFFSET) continue;
                mv[P->idx[e]] |= DECAL_OFFSET;
                for (c = 0; c < 3; c++) w->depth_offset[c] = (int8_t)lrintf(nq[c] * off);
                w->x += w->depth_offset[0];
                w->y += w->depth_offset[1];
                w->z += w->depth_offset[2];
            }
            break;
        }
    }
    /* Record road clearance along with the decal offsets so DOS can use the authored geometry. */
    for (j = 0; j < o->vert_count; j++)
        if ((mv[j] & SURFACE_VERTEX) && o->verts[j].y <= 0) {
            o->verts[j].depth_offset[1] += 8;
            o->verts[j].y += 8;
        }
    free(mv);
}

static int wp_dos_task_order(const void *a, const void *b)
{
    const wp_task *left = a, *right = b;
    if (left->rec != right->rec) return left->rec - right->rec;
    if (left->object_order != right->object_order) return left->object_order - right->object_order;
    return right->authored_order - left->authored_order;
}

world3d_paths *world3d_paths_load(prj_archive *a, const char *scene, mech3d *world)
{
    bwd_mission m;
    world3d_paths *P;
    int i, k, q;
    if (!a || !world || bwd_mission_load(a, scene, &m) != 0) return NULL;
    P = calloc(1, sizeof *P);
    if (!P || !(P->paths = calloc(64, sizeof *P->paths))) { free(P); bwd_mission_free(&m); return NULL; }
    for (i = 0; i < m.record_count; i++) {
        const bwd_record *br = &m.records[i];
        int ri = -1, object_order[WP_NODES] = {0};
        for (k = 0; k < br->chunk_count; k++) {
            const bwd_chunk *c = &br->chunks[k];
            bwd_tsk tk;
            char mode[96] = "", rot[96] = "", name[96] = "";
            int pi = -1;
            wp_task *t;
            if (strcmp(c->tag, "PTBL") == 0) {
                if (P->npath < 64 && bwd_ptbl_decode(c, &P->paths[P->npath]) == 0) P->npath++;
                continue;
            }
            const int light = strcmp(c->tag, "LITO") == 0 && c->size >= 2;
            if (light) tk.node = (int16_t)(c->data[0] | c->data[1] << 8);
            else if (bwd_tsk_decode(c, &tk) != 0 || tk.type < 0 || tk.type == 3 || tk.type > 5) continue;
            if (tk.node < 0 || tk.node >= WP_NODES) continue;
            if (!light && tk.type == 5) {
                if (sscanf(tk.params, "%95[^,],%95[^,],%95[^,]", mode, rot, name) < 3) continue;
                for (pi = 0; pi < P->npath && strcmp(P->paths[pi].name, name) != 0; pi++) {}
                if (pi == P->npath) continue;                /* no such path (yet): the task ends at its first run */
            }
            if (ri < 0) {   /* the record's nodes */
                wp_rec *nr = realloc(P->recs, (size_t)(P->nrec + 1) * sizeof *nr);
                int j;
                if (!nr) continue;
                P->recs = nr;
                ri = P->nrec++;
                memset(&P->recs[ri], 0, sizeof P->recs[ri]);
                snprintf(P->recs[ri].rec, sizeof P->recs[ri].rec, "%.10s", br->name);
                for (j = 0; j < br->chunk_count; j++) {
                    bwd_obj o;
                    wp_rec *r = &P->recs[ri];
                    if (bwd_obj_decode(&br->chunks[j], &o) != 0 || o.index < 0 || o.index >= WP_NODES) continue;
                    object_order[o.index] = j;
                    r->present[o.index] = 1;
                    r->parent[o.index] = o.parent;
                    wp_yaw(&r->local[o.index], (float)o.rotation[1] / 65536.0f);
                    r->local[o.index].t[0] = (float)o.offset[0]; r->local[o.index].t[1] = (float)o.offset[1]; r->local[o.index].t[2] = (float)o.offset[2];
                }
            }
            if (!P->recs[ri].present[tk.node]) continue;
            if (light) {
                P->light_record = ri + 1;
                P->light_node = tk.node;
                continue;
            }
            t = realloc(P->tasks, (size_t)(P->ntask + 1) * sizeof *t);
            if (!t) continue;
            P->tasks = t;
            t = &P->tasks[P->ntask++];
            memset(t, 0, sizeof *t);
            t->type = tk.type; t->rec = ri; t->node = tk.node; t->path = pi; t->period = tk.period;
            t->object_order = object_order[tk.node];
            t->authored_order = k;
            if (tk.type != 5) {   /* created at load (0x10008280 mode 0): the start time 0 */
                int ok = 1;
                if (tk.type == 0) {        /* "%f,%f,%f,%f": pitch, yaw, roll degrees per <4th> seconds (x 181 ticks) */
                    ok = sscanf(tk.params, "%f,%f,%f,%f", &t->k[0], &t->k[1], &t->k[2], &t->k[3]) == 4;
                    for (int j = 0; j < 3; j++) {
                        double a = trunc(t->k[j] * 65536.0 + 0.5);
                        t->spin[j] = a >= INT32_MIN && a <= INT32_MAX ? (int32_t)a : INT32_MIN;
                    }
                    double d = trunc(t->k[3] * 182.0);
                    t->spin_period = d && d >= INT32_MIN && d <= INT32_MAX ? (int32_t)d : 182;
                    t->k[3] *= 181.0f;     /* 0x102471c4 */
                    if (fabsf(t->k[3]) < 1e-7f) t->k[3] = 181.0f;
                    if (ok) P->recs[ri].anim[tk.node] = 1;
                } else if (tk.type == 2) { /* "%f,%f,%d,%d": radius, seconds per turn, on (the 4th unused) */
                    float rad = 0, secs = 0;
                    int on = 0;
                    ok = sscanf(tk.params, "%f,%f,%d", &rad, &secs, &on) >= 3 && secs != 0 && on;
                    if (ok) {
                        t->k[0] = 360.0f / secs;                       /* yaw degrees per second (0x102471d0: 360.0) */
                        t->k[1] = rad * 6.2831853f / secs;             /* cm per second (0x102471d8: 2 pi) */
                        t->k[3] = (float)on;
                        /* DOS 0x1b66e: FRNDINT truncates; the subsequent FISTP stores 0x80000000 on overflow. */
                        double yaw = trunc(360.0 / secs * 65536.0 + 0.5);
                        double speed = trunc(rad * 6.283185307179586 / secs * 65536.0 + 0.5);
                        t->dyaw = yaw >= INT32_MIN && yaw <= INT32_MAX ? (int32_t)yaw : INT32_MIN;
                        t->dspd = speed >= INT32_MIN && speed <= INT32_MAX ? (int32_t)speed : INT32_MIN;
                        P->recs[ri].anim[tk.node] = 1;
                    }
                } else if (tk.type == 1) { /* up to 16 comma-separated palette indices, stored << 4 */
                    char buf[128], *s, *e;
                    snprintf(buf, sizeof buf, "%s", tk.params);
                    for (s = strtok_r(buf, ",", &e); s && t->nframes < 16; s = strtok_r(NULL, ",", &e))
                        t->frames[t->nframes++] = (uint16_t)(strtol(s, NULL, 0) << 4);
                    ok = t->nframes > 0;
                } else if (tk.type == 4) { /* "%d,%[^,],%d": range (m x 100), the sound's name, on. Absent, the engine
                                            * reads +0x14 unset (HeapAlloc flags 1, no zeroing, 0x1000ecbd) - moot in the data:
                                            * every record without it (YELLARE6 mecinds1, 3Dfx SHEPWLD1 jng) names a sound
                                            * missing from SNDTABLE (TABL 11), which plays nothing; taken as on */
                    int on = 1, n = sscanf(tk.params, "%d,%23[^,],%d", &t->range, t->snd, &on);
                    t->range *= 100;
                    ok = n >= 2 && on;
                }
                if (!ok) { P->ntask--; continue; }
                continue;
            }
            t->mode = strcmp(mode, "loop") == 0 ? 0 : strcmp(mode, "repeat") == 0 ? 1 : 2;
            t->rotate = strcmp(rot, "rotate") == 0;
            wp_reset(t, &P->paths[pi], 0.0f);
            P->recs[ri].dyn[tk.node] = 1;
        }
    }
    bwd_mission_free(&m);
    if (P->ntask == 0 && !P->light_record) { world3d_paths_free(P); return NULL; }
    /* DOS 0x35f90 visits the placed objects in their original order.
     * Within one object, 0x17310 prepends tasks to that object's list. */
    if (mech3d_dos_hips && P->ntask > 1)
        qsort(P->tasks, (size_t)P->ntask, sizeof *P->tasks, wp_dos_task_order);
    P->nparts = world->part_count;
    P->part_rec = malloc((size_t)(P->nparts > 0 ? P->nparts : 1) * sizeof *P->part_rec);
    P->part_node = malloc((size_t)(P->nparts > 0 ? P->nparts : 1) * sizeof *P->part_node);
    if (!P->part_rec || !P->part_node) { world3d_paths_free(P); return NULL; }
    for (i = 0; i < P->nrec; i++) {   /* the placement: from a part of the record placed by world3d_append (+ BLKX) */
        wp_rec *r = &P->recs[i];
        wp_yaw(&r->place, 0);
        for (q = 0; q < world->part_count; q++) {
            const mech3d_part *pp = &world->parts[q];
            wp_xf rest;
            float yaw = 0;
            int node = pp->obj_index, d;
            if (pp->has_rot || strcmp(pp->rec, r->rec) != 0 || node < 0 || node >= WP_NODES || !r->present[node]) continue;
            memset(rest.t, 0, sizeof rest.t);
            for (d = 0; d < 64; d++) {   /* the rest chain (offsets turned by the parents' yaw), as wpos() */
                yaw += atan2f(r->local[node].R[2], r->local[node].R[0]) * 57.29578f;
                if (d == 0) rest = r->local[node];
                else wp_mul(&r->local[node], &rest, &rest);
                if (wp_root(r, node)) break;
                node = r->parent[node];
            }
            wp_yaw(&r->place, pp->yaw - yaw);   /* part = place x rest: yaw adds, the offset turns */
            r->place.t[0] = (float)pp->pos[0] - (r->place.R[0] * rest.t[0] + r->place.R[2] * rest.t[2]);
            r->place.t[1] = (float)pp->pos[1] - rest.t[1];
            r->place.t[2] = (float)pp->pos[2] - (r->place.R[6] * rest.t[0] + r->place.R[8] * rest.t[2]);
            break;
        }
    }
    for (q = 0; q < world->part_count; q++) {
        mech3d_part *pp = &world->parts[q];
        P->part_rec[q] = P->part_node[q] = -1;
        for (i = 0; i < P->nrec; i++)
            if (strcmp(pp->rec, P->recs[i].rec) == 0 && pp->obj_index >= 0 && pp->obj_index < WP_NODES && wp_carried(&P->recs[i], pp->obj_index)) {
                P->part_rec[q] = i; P->part_node[q] = pp->obj_index;
                pp->moving = 1;
                if (pp->model.object_count > 0) {
                    if (mech3d_dos_hips && !pp->dos_sphere[3] &&
                        (pp->coll == 6 || (!pp->model.extended && pp->model.object_count > 1 &&
                                           wtb_dos_lod_distance(pp->model.objects) > 0)))
                        mech3d_dos_model_sphere(&pp->model.objects[0], pp->dos_sphere);
                    vehicle_decals(&pp->model.objects[0]);
                }
                if (mw2_development_env("MW2_DEBUG_CARDS")) fprintf(stderr, "carried %d %s %s\n", q, pp->rec, pp->model_name);   /* TEST hook */
                break;
            }
    }
    for (k = 0; k < P->ntask; k++) {   /* colour frames: the node's own model (its render object, 0x10029970) */
        wp_task *t = &P->tasks[k];
        if (t->type != 1) continue;
        for (q = 0; q < world->part_count; q++) {
            mech3d_part *pp = &world->parts[q];
            int *g;
            if (pp->obj_index != t->node || strcmp(pp->rec, P->recs[t->rec].rec) != 0) continue;
            if (!(g = realloc(t->cparts, (size_t)(t->ncparts + 1) * sizeof *g))) break;
            t->cparts = g;
            if (mech3d_dos_hips && !pp->model.extended && pp->model.object_count > 0) {
                /* 0x383bb leaves the last loaded model active until the first draw. */
                pp->dos_draw_object = pp->model.object_count - 1;
                if (t->ncparts == 0)
                    t->dos_colour_count = pp->model.objects[pp->dos_draw_object].poly_count;
            }
            t->cparts[t->ncparts++] = q;
            pp->moving = 1;   /* redrawn every frame (the actor layer); its collision follows the moving parts' rules */
        }
    }
    world3d_paths_step(P, world, 0.0f, NULL);
    return P;
}

int world3d_paths_tasks(const world3d_paths *p) { return p ? p->ntask : 0; }

void world3d_paths_light(const world3d_paths *P, float position[3])
{
    wp_xf transform;
    if (P && P->light_record &&
        wp_world(&P->recs[P->light_record - 1], P->light_node, &transform, 0) == 0)
        memcpy(position, transform.t, sizeof transform.t);
}

static int wp_rotation_for(const world3d_paths *P, int i, const char *record, int node)
{
    const wp_task *t = &P->tasks[i];
    return (t->type == 0 || t->type == 2) && t->node == node && strcasecmp(P->recs[t->rec].rec, record) == 0;
}

void world3d_paths_dos_seed(world3d_paths *P, const char *record, int node, unsigned period, int32_t yaw)
{
    if (!P) return;
    wp_task *rotation = NULL;
    for (int i = 0; i < P->ntask; i++) {
        if (!wp_rotation_for(P, i, record, node)) continue;
        if (!rotation) {
            rotation = &P->tasks[i];
            rotation->spin_left = period;
            rotation->spin_matrix = dos_matrix_rotation(0, yaw, 0);
        }
        P->tasks[i].dos_rotation = (int)(rotation - P->tasks) + 1;
        /* All stock scenes have fewer initial zero-angle updates than the node's countdown. */
        if (rotation->spin_left > 1) --rotation->spin_left;
    }
}

int world3d_paths_step(world3d_paths *P, mech3d *world, float now, unsigned *dos_phase)
{
    int i, q, ended = 0, settled = 0;
    if (!P || !world) return 0;
    if (dos_phase && !P->dos_started) {
        /* The load-time placement pass isn't a DOS sound-task invocation. */
        for (i = 0; i < P->ntask; i++) if (P->tasks[i].type == 4) {
            P->tasks[i].runs = 0;
            P->tasks[i].due = now;
        }
        P->dos_started = 1;
    }
    for (i = 0; i < P->ntask; i++) {
        wp_task *t = &P->tasks[i];
        if (t->ended) { ended |= t->ended == 1; t->ended = 2; continue; }   /* 1: ended since the last step */
        if (now < t->due) continue;
        if (dos_phase && t->type == 4) {
            /* 0x40e2a reads the transform after any earlier path tasks
             * have placed the node (0x1c051). */
            wp_xf placed;
            if (wp_world(&P->recs[t->rec], t->node, &placed, 0) == 0)
                memcpy(t->dos_sound_pos, placed.t, sizeof t->dos_sound_pos);
        }
        t->due = now + (float)t->period;                    /* 0x100083d0: next run at now + period */
        if (!(t->type == 5 ? wp_run(P, t, now) : wp_run_other(P, world, t, now, dos_phase))) { t->ended = 2; ended = 1; }
    }
    wp_place_parts(P, world, -1, -1);
    for (q = 0; ended && q < P->nparts && q < world->part_count; q++) {   /* parts no running task carries: fixed again */
        int ri = P->part_rec[q], live = 0;
        if (ri < 0) continue;
        for (i = 0; i < P->ntask && !live; i++)
            if (P->tasks[i].rec == ri && !P->tasks[i].ended && (P->tasks[i].type == 5 || P->tasks[i].type == 0 || P->tasks[i].type == 2)
                && wp_under(&P->recs[ri], P->part_node[q], P->tasks[i].node)) live = 1;
        if (live) continue;
        P->part_rec[q] = P->part_node[q] = -1;
        for (i = 0; i < P->ntask && !live; i++) {   /* still colour-animated: stays on the per-frame layer */
            int j;
            if (P->tasks[i].type != 1 || P->tasks[i].ended) continue;
            for (j = 0; j < P->tasks[i].ncparts; j++) if (P->tasks[i].cparts[j] == q) live = 1;
        }
        if (live) continue;
        world->parts[q].moving = 0;
        settled++;
    }
    return settled;
}

int world3d_paths_destroyed(world3d_paths *P, mech3d *world, int intact, int destroyed)
{
    wp_rec *r;
    wp_xf w;
    int ri, node, i, dn;
    if (!P || !world || intact < 0 || intact >= P->nparts || intact >= world->part_count) return 0;
    if ((ri = P->part_rec[intact]) < 0) {   /* not carried: its own tasks (colour frames, sounds) and those below it end */
        for (ri = 0; ri < P->nrec && strcmp(P->recs[ri].rec, world->parts[intact].rec) != 0; ri++) {}
        node = world->parts[intact].obj_index;
        if (ri == P->nrec || node < 0 || node >= WP_NODES) return 0;
        for (i = 0; i < P->ntask; i++)
            if (P->tasks[i].rec == ri && !P->tasks[i].ended && wp_under(&P->recs[ri], P->tasks[i].node, node)) P->tasks[i].ended = 1;
        return 0;
    }
    r = &P->recs[ri];
    node = P->part_node[intact];
    for (i = 0; i < P->ntask; i++)
        if (P->tasks[i].rec == ri && !P->tasks[i].ended && wp_under(r, P->tasks[i].node, node)) P->tasks[i].ended = 1;
    if (destroyed < 0 || destroyed >= world->part_count || strcmp(world->parts[destroyed].rec, r->rec) != 0) return 0;
    dn = world->parts[destroyed].obj_index;
    if (dn < 0 || dn >= WP_NODES || !r->present[dn] || wp_world(r, node, &w, 0) != 0) return 0;
    r->over[dn] = 1;
    r->over_xf[dn] = w;
    wp_place_parts(P, world, ri, dn);
    return 1;
}

void world3d_paths_free(world3d_paths *P)
{
    int i;
    if (!P) return;
    for (i = 0; i < P->ntask; i++) free(P->tasks[i].cparts);
    free(P->recs); free(P->paths); free(P->tasks); free(P->part_rec); free(P->part_node);
    free(P);
}

int world3d_paths_sounds(const world3d_paths *P, world3d_sound *out, int max)
{
    int i, n = 0;
    if (!P) return 0;
    for (i = 0; i < P->ntask && n < max; i++) {
        const wp_task *t = &P->tasks[i];
        wp_xf w;
        if (t->type != 4 || t->ended || wp_world(&P->recs[t->rec], t->node, &w, 0) != 0) continue;
        memcpy(out[n].pos, P->dos_started ? t->dos_sound_pos : w.t, sizeof w.t);
        out[n].range = t->range;
        out[n].task = i;
        out[n].runs = t->runs;
        snprintf(out[n].name, sizeof out[n].name, "%s", t->snd);
        n++;
    }
    return n;
}

unsigned mech3d_fly_mask(const int loc_gone[8])
{
    unsigned m = 0;
    int l;
    for (l = 0; l < 8; l++) if (loc_gone[l]) m |= 1u << (l + 1);
    return m & MECH3D_FLY_LOCS;
}

int mech3d_fly_loc(const mech3d *m, int q, unsigned mask)
{
    int node, guard, k, j;
    if (!mask || q < 0 || q >= m->part_count) return 0;
    if (m->parts[q].group >= 1 && m->parts[q].group <= 8 && (mask >> m->parts[q].group & 1)) return m->parts[q].group;
    node = m->parts[q].node;
    for (guard = 0; node >= 0 && guard < MECH3D_MAX_NODES; guard++) {
        int par = -1;
        for (j = 0; j < m->part_count; j++)   /* the location of the part on this node */
            if (m->parts[j].node == node && m->parts[j].group >= 1 && m->parts[j].group <= 8) {
                if (mask >> m->parts[j].group & 1) return m->parts[j].group;
                break;
            }
        for (k = 0; k < m->skel_count; k++) if (m->skel_index[k] == node) { par = m->skel_parent[k]; break; }
        if (par == node) break;
        node = par;
    }
    return 0;
}

/* ---- the Titanium edition's models (TEXTURES TITANIUM; drawing only) ------------------------------------------ */

/* The Titanium POLY records are in the DOS layout: no stored normals. Its engine makes them at load (mercsw 0x10074xxx ->
 * 0x10003df0) in the model's own frame, and never turns them with the object: the lights (0x1002ecaa) take the vertex's
 * +0x40 normal as it is (copied by 0x10056860), while the transform 0x10004934 moves only the positions and the
 * polygons' normals to the world - so an object is lit as if it stood unturned (glr.c draws them so).
 * Each polygon's normal (0x10004127): a triangle's -((v1 - v0) x (v2 - v1)) normalised (0x10046439); with more corners
 * the longest edge a - b (the engine's length 0x100462fe, from the last corner round) and, of the other corners from
 * the last, the one making the largest triangle a, b, c (stopping at one whose |cross| root passes 16) - its normal;
 * under 3 corners (1, 0, 0). Polygons from the last to the first add theirs to each corner's vertex normal, which is
 * normalised at once by 0x100462fe's length (largest component + a quarter of the others, 0x1004650b) - so the result
 * is not quite unit length off the axes (up to ~1.15), as in the engine. The winding: (v1 - v0) x (v2 - v0) points into
 * the mesh for most faces (Titanium MD1*: 187 of 226, TW1*: 213 / 247, S_1*: 10152 / 14031 against the face centre),
 * the engine's negation outward. */
static float ti_len3(float x, float y, float z)   /* engine 0x100462fe */
{
    float a = fabsf(x), b = fabsf(y), c = fabsf(z), m = a > b ? (a > c ? a : c) : (b > c ? b : c);
    return m + (a + b + c - m) * 0.25f;
}
static float ti_tri_normal(const wtb_vertex *p0, const wtb_vertex *p1, const wtb_vertex *p2, float n[3])   /* 0x10046439 */
{
    float ax = (float)(p1->x - p0->x), ay = (float)(p1->y - p0->y), az = (float)(p1->z - p0->z);
    float bx = (float)(p2->x - p1->x), by = (float)(p2->y - p1->y), bz = (float)(p2->z - p1->z);
    float x = -(ay * bz - by * az), y = -(az * bx - bz * ax), z = -(ax * by - bx * ay), l = sqrtf(x * x + y * y + z * z);
    if (l > 0) { n[0] = x / l; n[1] = y / l; n[2] = z / l; }
    return sqrtf(l);
}
static void ti_face_normal(const wtb_object *o, const wtb_poly *q, float n[3])   /* 0x10004127 */
{
    n[0] = 1; n[1] = 0; n[2] = 0;
    if (q->n < 3) return;
    if (q->n == 3) { ti_tri_normal(&o->verts[q->idx[0]], &o->verts[q->idx[1]], &o->verts[q->idx[2]], n); return; }
    {
        const wtb_vertex *prev = &o->verts[q->idx[0]], *ea = NULL, *eb = NULL;
        float best = 0, area = -1;
        int c;
        for (c = q->n - 1; c >= 0; c--) {
            const wtb_vertex *cur = &o->verts[q->idx[c]];
            float l = ti_len3((float)(prev->x - cur->x), (float)(prev->y - cur->y), (float)(prev->z - cur->z));
            if (l > best) { best = l; ea = cur; eb = prev; }
            prev = cur;
        }
        if (!ea || sqrtf(best) < 1e-7f) return;
        for (c = q->n - 1; c >= 0; c--) {
            const wtb_vertex *cv = &o->verts[q->idx[c]];
            float t[3] = {1, 0, 0}, s;
            if (cv == ea || cv == eb) continue;
            s = ti_tri_normal(ea, eb, cv, t);
            if (s > area) { area = s; memcpy(n, t, sizeof t); }
            if (s > 16.0f) break;
        }
    }
}
void mech3d_ti_normals(wtb_model *m)
{
    int oi, k, j;
    for (oi = 0; m && oi < m->object_count; oi++) {
        wtb_object *o = &m->objects[oi];
        for (k = 0; k < o->vert_count; k++) o->verts[k].normal[0] = o->verts[k].normal[1] = o->verts[k].normal[2] = 0;
        for (k = o->poly_count - 1; k >= 0; k--) {
            wtb_poly *q = &o->polys[k];
            float n[3];
            ti_face_normal(o, q, n);
            memcpy(q->normal, n, sizeof n);   /* (kept for the palette shade, glr.c; has_normal stays 0) */
            for (j = q->n - 1; j >= 0; j--) {
                float *vn = o->verts[q->idx[j]].normal, l;
                vn[0] += n[0]; vn[1] += n[1]; vn[2] += n[2];
                l = ti_len3(vn[0], vn[1], vn[2]);
                if (l > 1e-7f) { vn[0] /= l; vn[1] /= l; vn[2] /= l; }
            }
        }
    }
}

int mech3d_ti_load(prj_archive *ti, const char *record, int repr, mech3d *out)
{
    int i;
    if (!ti || mech3d_load(ti, record, repr, out) != 0) return -1;
    for (i = 0; i < out->part_count; i++) {
        out->parts[i].ti = 1;
        if (!out->parts[i].model.extended) mech3d_ti_normals(&out->parts[i].model);
    }
    return 0;
}

int world3d_ti_attach(prj_archive *ti, mech3d *world, wtb_model **store)
{
    char rec[11] = "";
    bwd_chunk *chunks = NULL;
    prj_record r;
    int have = 0, nc = 0, i, k, poly, found = 0;
    *store = NULL;
    if (!ti || !world || world->part_count <= 0 || (poly = prj_find_type(ti, "POLY")) < 0) return 0;
    if (!(*store = calloc((size_t)world->part_count, sizeof **store))) return 0;
    memset(&r, 0, sizeof r);
    for (i = 0; i < world->part_count; i++) {
        mech3d_part *p = &world->parts[i];
        prj_record mr;
        p->ti_model = NULL;
        p->ti_insignia = 0;
        if (!p->rec[0] || strncasecmp(p->rec, "MW2_", 4) == 0) continue;   /* (the shared effect pools: laid out anew) */
        if (p->scrg) {
            /* a scrub patch (SCRG): the Titanium build's scenes include none - its SCN1 records for all 59 of the 3D
             * editions' missions leave out their xxxxSCRI (checked record by record), and its archive lacks most of
             * their models - so nothing is drawn there (the 3D editions' bitmaps, cyan-keyed, are not Titanium's) */
            p->ti_model = &(*store)[i];
            found++;
            continue;
        }
        if (strcmp(rec, p->rec) != 0) {   /* the part's record in the Titanium archive (parts come record by record) */
            if (have) { free(chunks); chunks = NULL; prj_record_free(&r); have = 0; }
            snprintf(rec, sizeof rec, "%s", p->rec);
            nc = 0;
            if (prj_read_named(ti, "BWD", rec, &r) == PRJ_OK) {
                have = 1;
                nc = bwd_chunks(r.data, r.size, NULL, 0);
                if (nc > 0 && (chunks = calloc((size_t)nc, sizeof *chunks))) bwd_chunks(r.data, r.size, chunks, nc);
                else nc = 0;
            }
        }
        {   /* its insignia slot 0x3f (mercsw 0x100748ab, a world object's model loaded with the slot remap on - an object
             * a GT chunk joined to a structure, 0x1005fad3; created after the load, so in a BLK, 0x10071e50 / 0x10008ccf):
             * + the structure's team (0x1025f44c: the AFFL value before its GT, 0x100714d3 -> 0x10072766) unless -1. Its
             * camouflage slots stay (0x100749d0 adds 0: the offset is read after the add). In the 59 missions only the
             * dropships' decals use 0x3f, all with AFFL 0 or no GT. */
            int affl = -1, inblk = 0;
            for (k = 0; k < nc; k++) {
                const uint8_t *d = chunks[k].data;
                if (strcmp(chunks[k].tag, "BLK") == 0) inblk = 1;
                else if (strcmp(chunks[k].tag, "ENDB") == 0) inblk = 0;
                else if (strcmp(chunks[k].tag, "AFFL") == 0 && chunks[k].size >= 4) affl = (int32_t)((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24);
                else if (strcmp(chunks[k].tag, "GT") == 0 && chunks[k].size >= 4 && inblk && affl != -1) {
                    int a = (int16_t)(d[0] | d[1] << 8), b = (int16_t)(d[2] | d[3] << 8);
                    if (a == p->obj_index || b == p->obj_index) p->ti_insignia = affl;
                }
            }
        }
        for (k = 0; k < nc; k++) {
            bwd_obj o;
            if (bwd_obj_decode(&chunks[k], &o) != 0 || o.index != p->obj_index) continue;
            if (prj_find_type(ti, "POLY") >= 0 && prj_read(ti, poly, o.model, &mr) != PRJ_OK) {
                /* the Titanium record places a model its archive lacks (TNJ1SCRI's scrub TNJ1SCR1): nothing to draw there
                 * (ASSUMED: the engine draws no model it cannot load) - an empty model */
                p->ti_model = &(*store)[i];
                found++;
                break;
            }
            if (prj_read(ti, poly, o.model, &mr) == PRJ_OK) {
                /* the same object renamed (S_BTFCTL -> S_1TFCTL, SAATFBSA -> SA1TFBSA, S_1BQDGQ -> S_1BLDGQ, V_BDRPWS ->
                 * V_1DRPW: at most 2 characters differ); the effect pool MW2_SHT1 is laid out differently (LAS0_0 there
                 * is XPL0_0 here) and TRNJAREA's flags are wind socks: those differ more and are left alone */
                int diff = 0, l1 = (int)strlen(p->model_name), l2 = (int)strlen(mr.name), q2;
                for (q2 = 0; q2 < (l1 > l2 ? l1 : l2); q2++)
                    if (q2 >= l1 || q2 >= l2 || toupper((unsigned char)p->model_name[q2]) != toupper((unsigned char)mr.name[q2])) diff++;
                if (diff <= 2 && strcasecmp(mr.name, "DUMMY") != 0 && wtb_parse(mr.data, mr.size, &(*store)[i]) == 0 && (*store)[i].object_count > 0) {
                    {   /* the Titanium record's own OBJ scale, as the other editions build their world models (world3d_append;
                         * mercsw's loader not traced - INFERRED) */
                        int sx = o.scale[0] ? o.scale[0] : 1, sy = o.scale[1] ? o.scale[1] : 1, sz = o.scale[2] ? o.scale[2] : 1, ob, q3;
                        if (sx != 1 || sy != 1 || sz != 1)
                            for (ob = 0; ob < (*store)[i].object_count; ob++)
                                for (q3 = 0; q3 < (*store)[i].objects[ob].vert_count; q3++) {
                                    wtb_vertex *v = &(*store)[i].objects[ob].verts[q3];
                                    v->x *= sx; v->y *= sy; v->z *= sz;
                                }
                    }
                    if (!(*store)[i].extended) mech3d_ti_normals(&(*store)[i]);
                    p->ti_model = &(*store)[i];
                    found++;
                }
                prj_record_free(&mr);
            }
            break;
        }
    }
    if (have) { free(chunks); prj_record_free(&r); }
    return found;
}

void world3d_ti_free(wtb_model *store, int count)
{
    int i;
    if (!store) return;
    for (i = 0; i < count; i++) wtb_free(&store[i]);
    free(store);
}

int mech3d_is_force_shield(const mech3d_part *part)
{
    return strcmp(part->rec, "GOLDARE8") == 0 && strcmp(part->model_name, "TL1SHIEL") == 0;
}

int mech3d_dos_sky_root(const mech3d *m)
{
    /* DOS prepends root objects and detaches the class-0x90 object's
     * owning tree (0x103df). An OBJ parent of -2 supplies no owner. */
    for (int i = m->part_count; i-- > 0;)
        if (m->parts[i].parent_obj == -1 && (m->parts[i].objtype & 0xf0) == 0x90) return i;
    return -1;
}

int mech3d_part_in_tree(const mech3d *m, int part, int root)
{
    if (root < 0 || root >= m->part_count || part < 0 || part >= m->part_count) return 0;
    if (strcmp(m->parts[part].rec, m->parts[root].rec) != 0) return 0;
    for (int depth = 0; depth < 16 && part >= 0; depth++) {
        const mech3d_part *p = &m->parts[part];
        int parent;
        if (part == root) return 1;
        if (p->parent_obj < 0) break;
        for (parent = 0; parent < m->part_count; parent++)
            if (m->parts[parent].obj_index == p->parent_obj && strcmp(m->parts[parent].rec, p->rec) == 0) break;
        part = parent < m->part_count ? parent : -1;
    }
    return 0;
}
