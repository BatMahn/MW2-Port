#ifndef MW2_DOS_RASTER_H
#define MW2_DOS_RASTER_H

#include <math.h>
#include <stdint.h>

enum { DOS_COCKPIT_NEAR = 32 };
enum { DOS_DEPTH_AVERAGE = 2, DOS_DEPTH_NEAREST = 4 };

static inline int dos_original_resolution(int w, int h)
{
    return (w == 320 && h == 200) || (w == 640 && h == 480) || (w == 1024 && h == 768);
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

/* MW2.EXE 0x59e77 walks the two polygon edges at half-pixel precision.
 * Shade advances once per pixel pair from the original, unclipped span. */
static inline dos_gouraud_span dos_gouraud_row(int vertices[][2], const int *shade, int count,
                                               int top, int bottom, int y)
{
    int64_t edge_x[2];
    int32_t edge_shade[2];
    const int first_y = vertices[top][1];
    const int edge_y = y == bottom && y > first_y ? y - 1 : y;
    for (int edge = 0; edge < 2; edge++) {
        const int direction = edge == 0 ? -1 : 1;
        int a = top, b = (a + direction + count) % count;
        while (vertices[a][1] == vertices[b][1] && b != top) {
            a = b;
            b = (b + direction + count) % count;
        }
        int y0 = first_y;
        int dy = vertices[b][1] - vertices[a][1];
        while (edge_y >= y0 + dy && b != top) {
            y0 += dy;
            a = b;
            b = (b + direction + count) % count;
            dy = vertices[b][1] - vertices[a][1];
            if (!dy) dy = 1;
        }
        if (!dy) dy = 1;
        const int rows = y - y0;
        const int64_t dx = (int64_t)vertices[b][0] - vertices[a][0];
        edge_x[edge] = (int64_t)vertices[a][0] * 65536 + 32768 + rows * (dx * 65536 / dy);
        edge_shade[edge] = shade[a] + 32768 + rows * ((shade[b] - shade[a]) / dy);
    }
    const int left = edge_x[1] <= edge_x[0], right = 1 - left;
    const int x = (int)(edge_x[left] >> 16);
    const int width = (int)(edge_x[right] >> 16) - x;
    const int pairs = width / 2 > 1 ? width / 2 : 1;
    return (dos_gouraud_span){x, width, edge_shade[left], (edge_shade[right] - edge_shade[left]) / pairs};
}

#endif
