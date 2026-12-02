#ifndef MW2_DOS_RASTER_H
#define MW2_DOS_RASTER_H

#include <stdint.h>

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
