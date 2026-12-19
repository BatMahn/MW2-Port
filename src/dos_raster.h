#ifndef MW2_DOS_RASTER_H
#define MW2_DOS_RASTER_H

#include "dos_matrix.h"
#include "wtb.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

enum { DOS_COCKPIT_NEAR = 32 };
enum { DOS_DEPTH_AVERAGE = 2, DOS_DEPTH_NEAREST = 4 };

static inline int dos_original_resolution(int w, int h)
{
    return (w == 320 && h == 200) || (w == 640 && h == 480) || (w == 1024 && h == 768);
}

static inline uint32_t dos_pixel_aspect(int vga)
{
    return vga ? 0xd555 : 0xffff;
}

static inline int dos_project_axis(int64_t coordinate, int shift, int64_t depth)
{
    return (int)(((coordinate * (INT64_C(1) << shift)) / depth + 2) >> 2);
}

/* DOS 0x3e1de retains the original corner order, inserting intersections
 * at the near plane before projection. The far plane only rejects faces.
 * Both depth bounds are in quarter centimetres. */
static inline int dos_project_polygon(const int camera[][3], int count, int near_depth, float far_depth,
                                      int w, int h, const int shift[2], unsigned flags,
                                      int (*pixels)[2], int *key)
{
    if (count < 1 || count > WTB_MAX_POLY_VERTS) return 0;
    int clipped[2 * WTB_MAX_POLY_VERTS][3], length = 0;
    int all_far = far_depth > 0;
    for (int i = 0; i <= count; i++) {
        const int *a = camera[(i + count - 1) % count], *b = camera[i % count];
        const int behind_a = a[2] < near_depth, behind_b = b[2] < near_depth;
        if (i > 0 && behind_a != behind_b) {
            const int *lo = behind_a ? a : b, *hi = behind_a ? b : a;
            const int64_t dz = (int64_t)hi[2] - lo[2];
            for (int axis = 0; axis < 2; axis++)
                clipped[length][axis] = lo[axis] + (int)(((int64_t)hi[axis] - lo[axis]) * (near_depth - (int64_t)lo[2]) / dz);
            clipped[length++][2] = near_depth;
        }
        if (i < count) {
            if ((float)b[2] <= far_depth) all_far = 0;
            if (!behind_b) memcpy(clipped[length++], b, sizeof clipped[0]);
        }
    }
    if (all_far || length == 0 || (count >= 3 && length < 3)) return 0;

    int outcode = 15, nearest = clipped[0][2], farthest = nearest;
    int64_t sum = 0;
    for (int i = 0; i < length; i++) {
        const int *p = clipped[i];
        const int x = w / 2 + dos_project_axis(p[0], shift[0], p[2]);
        const int y = h / 2 - dos_project_axis(p[1], shift[1], p[2]);
        outcode &= (x < 0 ? 1 : 0) | (x >= w ? 2 : 0) | (y < 0 ? 4 : 0) | (y >= h ? 8 : 0);
        if (pixels) { pixels[i][0] = x; pixels[i][1] = y; }
        if (p[2] < nearest) nearest = p[2];
        if (p[2] > farthest) farthest = p[2];
        sum += p[2];
    }
    if (outcode) return 0;
    *key = flags & DOS_DEPTH_AVERAGE ? (int)(sum / length) : flags & DOS_DEPTH_NEAREST ? nearest : farthest;
    if (flags & 1) *key |= 0x40000000;
    return length;
}

/* 0x3a4b9 normalizes a face by scaling its cross product to bit 29 and
 * looking up the squared length from the high words of its components. */
static inline void dos_native_face_normal(const float cross[3], float normal[3])
{
    const float extent = fmaxf(fabsf(cross[0]), fmaxf(fabsf(cross[1]), fabsf(cross[2])));
    int exponent;
    frexp(extent, &exponent);
    const float scale = (float)ldexp(1.0, 30 - exponent);
    const float scaled[3] = {cross[0] * scale, cross[1] * scale, -cross[2] * scale};
    unsigned squares = 0;
    for (int axis = 0; axis < 3; axis++) {
        const int high = (int)floorf(scaled[axis] / 65536.0f);
        squares += (unsigned)(high * high);
    }
    const float length = floorf(sqrtf((float)(squares >> 20)) * 1024.0f) * 65536.0f;
    normal[0] = -scaled[0] / length;
    normal[1] = -scaled[1] / length;
    normal[2] = scaled[2] / length;
}

/* 0x3a4b9 scales the cross product to bit 29 and uses the square-root
 * table on the high words. A zero cross product leaves the caller's fallback. */
static inline int dos_normalize_cross(const int64_t cross[3], int32_t normal[3])
{
    uint64_t magnitude = 0;
    for (int i = 0; i < 3; i++) magnitude |= cross[i] < 0 ? -(uint64_t)cross[i] : (uint64_t)cross[i];
    if (!magnitude) return 0;
    int shift = 29;
    while (magnitude > 1) { magnitude >>= 1; shift--; }
    int32_t scaled[3], squares = 0;
    for (int i = 0; i < 3; i++) {
        scaled[i] = shift >= 0 ? (int32_t)(cross[i] * (INT64_C(1) << shift)) : (int32_t)(cross[i] >> -shift);
        const int32_t high = scaled[i] >> 16;
        squares += high * high;
    }
    const int32_t divisor = (int32_t)(sqrt((double)(squares >> 20)) * 1024.0);
    for (int i = 0; i < 3; i++) normal[i] = (int32_t)(-(int64_t)scaled[i] * 8192 / divisor);
    return 29 - shift;
}

static inline int dos_placed_face_front(const int32_t normal[3], const dos_matrix *pose,
                                       const int32_t first[3], const int32_t eye[3])
{
    dos_matrix rotation = *pose;
    memset(rotation.p, 0, sizeof rotation.p);
    int32_t world[3];
    dos_matrix_point(&rotation, normal, world);
    int64_t dot = 0;
    for (int i = 0; i < 3; i++) dot += (int64_t)world[i] * ((int64_t)first[i] - eye[i]);
    return dot < 0;
}

static inline int dos_face_front(const int64_t cross[3], const dos_matrix *pose,
                                const int32_t vertex[3], const int32_t eye[3])
{
    int32_t local[3] = {-1, -1, -1}, first[3];  /* 0x3a658 */
    dos_normalize_cross(cross, local);
    dos_matrix_point(pose, vertex, first);
    return dos_placed_face_front(local, pose, first, eye);
}

/* MW2.EXE 0x3e086 measures the light from the polygon's first corner. The
 * squared length uses the leading eight bits of each component and a square
 * root table, so dividing by the full Euclidean length can change the shade. */
static inline int dos_polygon_light(const float position[3], const float normal[3],
                                     const float light[3], int directional)
{
    uint64_t magnitude[3], bits = 0;
    int64_t dot = 0;

    for (int axis = 0; axis < 3; axis++) {
        const int64_t delta = llroundf(light[axis]) -
                              (directional ? 0 : llroundf(position[axis]));
        magnitude[axis] = delta < 0 ? (uint64_t)-delta : (uint64_t)delta;
        bits |= magnitude[axis];
        dot += delta * llroundf(normal[axis] * 536870912.0f);
    }
    if (bits == 0) return 127;

    int shift = 0;
    while (bits > 255) { bits >>= 1; shift++; }
    while (bits < 128) { bits <<= 1; shift--; }

    unsigned sum = 0;
    for (int axis = 0; axis < 3; axis++) {
        const unsigned scaled = (unsigned)(shift < 0 ? magnitude[axis] << -shift : magnitude[axis] >> shift);
        sum += scaled * scaled;
    }
    const int length = (int)(sqrt((double)(sum >> 8)) * 1024.0);
    return (int)((dot >> (16 + shift)) / length);
}

typedef struct {
    int x, width;
    int32_t shade, step;
} dos_gouraud_span;

typedef struct {
    int next, y, rows;
    int64_t x, dx;
    int32_t shade, dshade;
} dos_gouraud_edge;

static inline dos_gouraud_edge dos_gouraud_segment(int vertices[][2], const int *shade,
                                                   int a, int b, int y)
{
    int rows = vertices[b][1] - vertices[a][1];
    if (!rows) rows = 1;
    return (dos_gouraud_edge){
        b, y, rows, (int64_t)vertices[a][0] * 65536 + 32768,
        ((int64_t)vertices[b][0] - vertices[a][0]) * 65536 / rows,
        shade ? shade[a] + 32768 : 32768, shade ? (shade[b] - shade[a]) / rows : 0
    };
}

static inline void dos_gouraud_start(dos_gouraud_edge edges[2], int vertices[][2], const int *shade,
                                     int count, int top, int clip_top)
{
    for (int i = 0; i < 2; i++) {
        const int direction = i ? 1 : -1;
        int a = top, b = (a + direction + count) % count;
        /* 0x592e9 and 0x59fcd skip segments wholly above the first row.
         * A horizontal segment in that skipped section consumes no scanline. */
        while (b != top && (vertices[a][1] == vertices[b][1] ||
               (vertices[a][1] < clip_top && vertices[b][1] <= clip_top))) {
            a = b;
            b = (b + direction + count) % count;
        }
        edges[i] = dos_gouraud_segment(vertices, shade, a, b, vertices[a][1]);
    }
}

/* MW2.EXE 0x59e77 walks the two polygon edges at half-pixel precision.
 * Rows arrive in order. Reuse each edge's slope until the next vertex. */
static inline dos_gouraud_span dos_gouraud_row(dos_gouraud_edge edges[2], int vertices[][2],
                                               const int *shade, int count, int top, int bottom, int y)
{
    int64_t edge_x[2];
    int32_t edge_shade[2];
    const int edge_y = y == bottom && y > vertices[top][1] ? y - 1 : y;
    for (int i = 0; i < 2; i++) {
        dos_gouraud_edge *edge = &edges[i];
        const int direction = i ? 1 : -1;
        while (edge_y >= edge->y && edge_y >= edge->y + edge->rows && edge->next != top) {
            const int a = edge->next, b = (a + direction + count) % count;
            *edge = dos_gouraud_segment(vertices, shade, a, b, edge->y + edge->rows);
        }
        const int rows = y - edge->y;
        edge_x[i] = edge->x + rows * edge->dx;
        edge_shade[i] = edge->shade + rows * edge->dshade;
    }
    const int left = edge_x[1] <= edge_x[0], right = 1 - left;
    const int x = (int)(edge_x[left] >> 16);
    const int width = (int)(edge_x[right] >> 16) - x;
    const int pairs = width / 2 > 1 ? width / 2 : 1;
    return (dos_gouraud_span){x, width, edge_shade[left], (edge_shade[right] - edge_shade[left]) / pairs};
}

typedef struct {
    int start, other, direction, other_direction, major, steep;
    uint64_t fraction;
} dos_line;

/* The DOS VFX line (0x53821) starts at the first endpoint and carries
 * a truncated 32-bit fraction along its major axis. */
static inline dos_line dos_line_setup(int x0, int y0, int x1, int y1)
{
    const int dx = abs(x1 - x0), dy = abs(y1 - y0);
    const int steep = dy > dx;
    const int major = steep ? dy : dx, minor = steep ? dx : dy;
    const int direction = (steep ? y1 >= y0 : x1 >= x0) ? 1 : -1;
    const int other_direction = (steep ? x1 >= x0 : y1 >= y0) ? 1 : -1;
    const uint64_t fraction = major ? ((uint64_t)minor << 32) / (uint64_t)major : 0;
    return (dos_line){steep ? y0 : x0, steep ? x0 : y0, direction, other_direction, major, steep, fraction};
}

static inline int dos_line_other(const dos_line *line, int step)
{
    return line->other + line->other_direction * (int)((0x80000000u + (uint64_t)step * line->fraction) >> 32);
}

static inline void dos_raster_line(uint32_t *pixels, int w, int h, int x0, int y0, int x1, int y1, uint32_t color)
{
    const dos_line line = dos_line_setup(x0, y0, x1, y1);
    const int limit = line.steep ? h : w, other_limit = line.steep ? w : h;
    int first = line.direction > 0 ? -line.start : line.start - (limit - 1);
    int last = line.direction > 0 ? (limit - 1) - line.start : line.start;
    if (first < 0) first = 0;
    if (last > line.major) last = line.major;
    for (int step = first; step <= last; step++) {
        const int a = line.start + line.direction * step, b = dos_line_other(&line, step);
        if (b >= 0 && b < other_limit) {
            const int x = line.steep ? b : a, y = line.steep ? a : b;
            pixels[(size_t)y * (size_t)w + (size_t)x] = color;
        }
    }
}

/* DOS 0x59180 follows the polygon's edge chains through coincident
 * vertices and draws both ends of each span. */
static inline void dos_raster_flat(uint32_t *pixels, int w, int h, int vertices[][2], int n, uint32_t color)
{
    int top = 0, bottom = vertices[0][1];
    for (int i = 1; i < n; i++) {
        if (vertices[i][1] <= vertices[top][1]) top = i;
        if (vertices[i][1] > bottom) bottom = vertices[i][1];
    }
    const int top_row = vertices[top][1], first = top_row > 0 ? top_row : 0;
    if (top_row == bottom || bottom < 0 || first >= h) return;
    if (bottom >= h) bottom = h - 1;
    dos_gouraud_edge edges[2];
    dos_gouraud_start(edges, vertices, NULL, n, top, 0);
    for (int side = 0; side < 2; side++) {
        const int skipped = first - edges[side].y;
        edges[side].x += edges[side].dx * skipped;
        edges[side].rows -= skipped;
    }
    for (int row = first; row <= bottom; row++) {
        /* A folded edge can keep stepping past the signed 16.16 range. */
        const int32_t x0 = (int32_t)edges[0].x, x1 = (int32_t)edges[1].x;
        const int left = (x0 < x1 ? x0 : x1) >> 16;
        const int right = (x0 > x1 ? x0 : x1) >> 16;
        const int start = left < 0 ? 0 : left;
        const int end = right < w ? right : w - 1;
        for (int col = start; col <= end; col++) pixels[(size_t)row * (size_t)w + (size_t)col] = color;
        for (int side = 0; side < 2; side++) {
            dos_gouraud_edge *edge = &edges[side];
            /* 0x59546/0x595ba advance exactly one edge when its counter
             * reaches zero. A horizontal edge lasts one row and the last
             * scanline uses the slopes that were already active. */
            if (row + 1 < bottom && --edge->rows == 0) {
                const int a = edge->next, b = (a + (side ? 1 : -1) + n) % n;
                *edge = dos_gouraud_segment(vertices, NULL, a, b, row + 1);
            } else edge->x += edge->dx;
        }
    }
}

static inline void dos_raster_face(uint32_t *pixels, int w, int h, const int *x, const int *y, int n, uint32_t color)
{
    int vertices[2 * WTB_MAX_POLY_VERTS][2];
    for (int i = 0; i < n; i++) {
        vertices[i][0] = x[i];
        vertices[i][1] = y[i];
    }
    dos_raster_flat(pixels, w, h, vertices, n, color);
}

enum {
    DOS_SCREEN_MIN = -16384,
    DOS_SCREEN_MAX = 16383,
    /* Near clipping can double the authored count. Each of the four
     * screen planes can emit up to two vertices per input vertex. */
    DOS_WIRE_CLIP_VERTS = 32 * WTB_MAX_POLY_VERTS
};

/* DOS 0x3d380 clips right, left, top, bottom before dispatching the
 * rasterizer. The intersection rounds from the greater coordinate
 * on that axis, regardless of the winding. */
static inline int dos_clip_wire_polygon(const int points[][2], int count, int clipped[][2])
{
    static const int bounds[4] = {DOS_SCREEN_MAX, DOS_SCREEN_MIN, DOS_SCREEN_MIN, DOS_SCREEN_MAX};
    int scratch[DOS_WIRE_CLIP_VERTS][2];
    const int (*input)[2] = points;
    for (int side = 0; side < 4 && count; side++) {
        const int axis = side / 2, other = 1 - axis, bound = bounds[side];
        int (*output)[2] = side % 2 ? clipped : scratch;
        int written = 0;
        const int *previous = input[count - 1];
        int was_inside = bound < 0 ? previous[axis] >= bound : previous[axis] <= bound;
        for (int i = 0; i < count; i++) {
            const int *current = input[i];
            const int inside = bound < 0 ? current[axis] >= bound : current[axis] <= bound;
            if (was_inside != inside) {
                const int *high = previous[axis] > current[axis] ? previous : current;
                const int *low = high == previous ? current : previous;
                const int64_t delta = (int64_t)low[other] - high[other];
                const uint64_t distance = (uint64_t)((int64_t)high[axis] - bound);
                const uint64_t span = (uint64_t)((int64_t)high[axis] - low[axis]);
                const int64_t offset = (int64_t)((uint64_t)llabs(delta) * distance / span);
                output[written][axis] = bound;
                output[written++][other] = (int)(high[other] + (delta < 0 ? -offset : offset));
            }
            if (inside) memcpy(output[written++], current, sizeof output[0]);
            previous = current;
            was_inside = inside;
        }
        input = output;
        count = written;
    }
    return count;
}

/* 0x3ccf0 draws authored points and lines directly. For a face, the flat
 * fill at 0x3cd81 precedes the reversed edges at 0x3bcaa. */
static inline void dos_raster_wire(uint32_t *pixels, int w, int h, int points[][2], int count,
                                   uint32_t fill, uint32_t ink)
{
    int clipped[DOS_WIRE_CLIP_VERTS][2];
    for (int i = 0; i < count; i++) {
        if (points[i][0] < DOS_SCREEN_MIN || points[i][0] > DOS_SCREEN_MAX ||
            points[i][1] < DOS_SCREEN_MIN || points[i][1] > DOS_SCREEN_MAX) {
            count = dos_clip_wire_polygon(points, count, clipped);
            points = clipped;
            break;
        }
    }
    if (count < 1) return;
    if (count <= 2) {
        dos_raster_line(pixels, w, h, points[0][0], points[0][1], points[count - 1][0], points[count - 1][1], ink);
        return;
    }
    dos_raster_flat(pixels, w, h, points, count, fill);
    for (int i = 0; i < count; i++) {
        const int next = (i + 1) % count;
        dos_raster_line(pixels, w, h, points[next][0], points[next][1], points[i][0], points[i][1], ink);
    }
}

#endif
