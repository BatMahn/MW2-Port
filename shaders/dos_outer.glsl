// The projected screen clip to the 16.16 span rasterizer's range (0x3d380).
const int DOS_OUTER_CORNERS = 24;
struct dos_outer_corner { ivec3 camera; ivec2 screen; ivec2 raw; };

uvec2 dos_signed_word(uvec2 word, bool neg) {
  if (!neg) return word;
  return uvec2(~word.x + 1u, ~word.y + uint(word.x == 0u));
}
uvec2 dos_signed_product(int a, int b) {
  return dos_signed_word(dos_product(uint(abs(a)), uint(abs(b))), (a < 0) != (b < 0));
}
int dos_div_signed_word(uvec2 value, int divisor) {
  bool negative = (value.y & 0x80000000u) != 0u;
  int q = int(dos_word_div(dos_signed_word(value, negative), uint(abs(divisor))));
  return negative != (divisor < 0) ? -q : q;
}
int dos_shift_signed_product(int a, int b, int shift) {
  uvec2 value = dos_signed_product(a, b);
  return int((value.x >> shift) | (value.y << (32 - shift)));
}
int dos_outer_lerp(int a, int b, int x, int y, int at) {
  // Unlike near-plane interpolation, start from the greater coordinate.
  if (x == y) return (a + b) >> 1;
  int high = x > y ? x : y, low = x > y ? y : x;
  int from = x > y ? a : b, to = x > y ? b : a;
  return from + dos_div_signed_word(dos_signed_product(to - from, high - at), high - low);
}

dos_outer_corner dos_outer_cross(dos_outer_corner a, dos_outer_corner b, int axis, int edge) {
  if (a.camera.z > b.camera.z) { dos_outer_corner tmp = a; a = b; b = tmp; }
  ivec2 centre = ivec2(u_vp) / 2;
  int other = 1 - axis;
  int dx = b.camera[axis] - a.camera[axis], dz = b.camera.z - a.camera.z;
  int side = axis == 0 ? edge - centre.x : centre.y - edge;
  int den = dos_shift_signed_product(side * 4, dz, u_dos_ps[axis]) - dx;
  int depth = den == 0 ? a.camera.z : dos_div_signed_word(
    dos_word_sub(dos_signed_product(a.camera[axis], dz), dos_signed_product(a.camera.z, dx)), den);
  ivec2 pixel;
  pixel[axis] = edge;
  pixel[other] = dos_outer_lerp(a.screen[other], b.screen[other], a.screen[axis], b.screen[axis], edge);
  ivec3 cam = ivec3(dos_shift_signed_product((pixel.x - centre.x) * 4, depth, u_dos_ps.x),
                    dos_shift_signed_product((centre.y - pixel.y) * 4, depth, u_dos_ps.y), depth);
  int k = abs(dx) > abs(b.camera[other] - a.camera[other]) ? axis : other;
  ivec2 raw;
  for (int i = 0; i < 2; i++)
    raw[i] = dos_outer_lerp(a.raw[i], b.raw[i], a.camera[k], b.camera[k], cam[k]);
  return dos_outer_corner(cam, pixel, raw);
}
int dos_outer_clip(inout dos_outer_corner points[DOS_OUTER_CORNERS], int count) {
  const int bounds[4] = int[4](16383, -16384, -16384, 16383);
  dos_outer_corner tmp[DOS_OUTER_CORNERS];
  for (int plane = 0; plane < 4 && count > 0; plane++) {
    int axis = plane >> 1, edge = bounds[plane], n = 0;
    dos_outer_corner a = points[count - 1];
    bool a_in = edge < 0 ? a.screen[axis] >= edge : a.screen[axis] <= edge;
    for (int i = 0; i < count; i++) {
      dos_outer_corner b = points[i];
      bool b_in = edge < 0 ? b.screen[axis] >= edge : b.screen[axis] <= edge;
      if (a_in != b_in) {
        if (n >= DOS_OUTER_CORNERS) return 0;
        tmp[n++] = dos_outer_cross(a, b, axis, edge);
      }
      if (b_in) {
        if (n >= DOS_OUTER_CORNERS) return 0;
        tmp[n++] = b;
      }
      a = b;
      a_in = b_in;
    }
    count = n;
    for (int i = 0; i < n; i++) points[i] = tmp[i];
  }
  return count;
}


bool dos_outer_screen(ivec2 p) {
  return any(lessThan(p, ivec2(-16384))) || any(greaterThan(p, ivec2(16383)));
}
