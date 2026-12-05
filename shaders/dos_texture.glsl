// MW2.EXE 0x3bb80, 0x7496c and 0x65c30. DOS interpolates reciprocal depth
// and weighted UV along each row and corrects perspective every 16 pixels.
bool dos_word_greater(uvec2 a, uvec2 b) {
  return a.y > b.y || (a.y == b.y && a.x > b.x);
}

uvec2 dos_word_sub(uvec2 a, uvec2 b) {
  return uvec2(a.x - b.x, a.y - b.y - uint(a.x < b.x));
}

float dos_word_float(uvec2 a) {
  return float(a.y) * 4294967296.0 + float(a.x);
}

uint dos_word_div(uvec2 numerator, uint divisor) {
  if (numerator.y == 0u) return numerator.x / divisor;
  uint estimate = uint(dos_word_float(numerator) / float(divisor));
  uvec2 product = dos_product(estimate, divisor);
  bool high = dos_word_greater(product, numerator);
  uvec2 remainder = high ? dos_word_sub(product, numerator) : dos_word_sub(numerator, product);
  uint adjust = remainder.y == 0u ? remainder.x / divisor : uint(dos_word_float(remainder) / float(divisor));
  if (dos_word_greater(dos_product(adjust, divisor), remainder)) adjust--;
  if (!dos_word_greater(dos_product(adjust + 1u, divisor), remainder)) adjust++;
  if (!high) return estimate + adjust;
  if (dos_word_greater(remainder, dos_product(adjust, divisor))) adjust++;
  return estimate - adjust;
}

// Packed into the negative corner count, above the texture mode bits.
const int DOS_TEXTURE_BOUNDS = 32;
const int DOS_TEXTURE_REBUILD = 64;
const int DOS_TEXTURE_EIGHTH = 128;
const int DOS_TEXTURE_MAX_CORNERS = 7;
const int DOS_TEXTURE_MAX_CLIPPED = 24;
const int DOS_TEXTURE_MODE_MASK = 24;

struct dos_texture_vertex {
  ivec2 xy;
  ivec3 uvq;
};

int dos_multiply30(int value, int weight) {
  uvec2 product = dos_product(uint(abs(value)), uint(weight));
  if (value < 0) {
    product.y = ~product.y + uint(product.x == 0u);
    product.x = 0u - product.x;
  }
  uint rounded = product.x + 0x20000000u;
  return int(((product.y + uint(rounded < product.x)) << 2) | (rounded >> 30));
}

dos_texture_vertex dos_texture_point(ivec3 camera, ivec2 uv, bool affine) {
  if (affine) return dos_texture_vertex(dos_screen_point(camera), ivec3(uv, camera.z));
  // MW2.EXE 0x3bdd7 divides (zoom * half-width) << 16 by camera depth.
  uint scale = u_dos_tex_scale;
  int q = int(dos_word_div(uvec2(scale << 16, scale >> 16), uint(camera.z)));
  return dos_texture_vertex(dos_screen_point(camera), ivec3(dos_multiply30(uv.x, q), dos_multiply30(uv.y, q), q));
}

dos_texture_vertex dos_texture_crossing(dos_texture_vertex a, dos_texture_vertex b, int axis, int limit) {
  // Round the edge fraction from the current vertex back to the previous one.
  uint span = uint(abs(a.xy[axis] - b.xy[axis]));
  uint distance = uint(abs(limit - b.xy[axis]));
  uint low = distance << 30, rounded = low + (span >> 1);
  int weight = int(dos_word_div(uvec2(rounded, (distance >> 2) + uint(rounded < low)), span));
  for (int i = 0; i < 2; i++) b.xy[i] += dos_multiply30(a.xy[i] - b.xy[i], weight);
  for (int i = 0; i < 3; i++) b.uvq[i] += dos_multiply30(a.uvq[i] - b.uvq[i], weight);
  return b;
}

int dos_clip_texture(inout dos_texture_vertex poly[DOS_TEXTURE_MAX_CLIPPED], int n, int sides) {
  dos_texture_vertex tmp[DOS_TEXTURE_MAX_CLIPPED];
  // MW2.EXE 0x7496c clips right, top, left, then bottom.
  // The order determines how rounded intersections affect later edges.
  const int order[4] = int[4](2, 1, 0, 3);
  for (int i = 0; i < 4; i++) {
    int side = order[i];
    if ((sides & (1 << side)) == 0) continue;
    int axis = side & 1;
    int limit = side < 2 ? 0 : int(u_vp[axis]) - 1, direction = side < 2 ? 1 : -1;
    int count = 0;
    dos_texture_vertex a = poly[n - 1];
    bool a_inside = (a.xy[axis] - limit) * direction >= 0;
    for (int i = 0; i < n; i++) {
      dos_texture_vertex b = poly[i];
      bool b_inside = (b.xy[axis] - limit) * direction >= 0;
      if (count + int(a_inside != b_inside) + int(b_inside) > DOS_TEXTURE_MAX_CLIPPED) return 0;
      if (a_inside != b_inside) tmp[count++] = dos_texture_crossing(a, b, axis, limit);
      if (b_inside) tmp[count++] = b;
      a = b;
      a_inside = b_inside;
    }
    n = count;
    if (n < 3) return n;
    for (int i = 0; i < n; i++) poly[i] = tmp[i];
  }
  return n;
}

ivec4 dos_pack_texture(dos_texture_vertex p) {
  return ivec4(int((uint(p.xy.x) & 0xffffu) | (uint(p.xy.y) << 16)), p.uvq);
}

int dos_fan_edges(int start) {
  return (int(dos_vf(start, 12) + 0.5) % 32) / 3;
}

int dos_project_texture(int start, int corners, int material,
                        out dos_texture_vertex poly[DOS_TEXTURE_MAX_CLIPPED]) {
  bool affine = material != 5;
  ivec3 camera[DOS_TEXTURE_MAX_CORNERS];
  ivec2 uv[DOS_TEXTURE_MAX_CORNERS];
  for (int i = 0; i < corners; i++) {
    int index = start + (i < 3 ? i : 3 * (i - 2) + 2);
    camera[i] = dos_camera_point(dos_vpos(index));
    vec2 texel = vec2(dos_vf(index, 6), dos_vf(index, 7));
    if (any(lessThan(texel, vec2(0.0))) || any(greaterThan(texel, vec2(8191.0)))) return 0;
    uv[i] = ivec2(round(texel * 65536.0));
  }

  int count = 0;
  for (int i = 0; i < corners; i++) {
    int prev = (i + corners - 1) % corners;
    bool behind = camera[i].z < u_dos_near, prev_behind = camera[prev].z < u_dos_near;
    if (count + int(behind != prev_behind) + int(!behind) > DOS_TEXTURE_MAX_CLIPPED) return 0;
    if (behind != prev_behind) {
      int lo = behind ? i : prev, hi = behind ? prev : i;
      int step = u_dos_near - camera[lo].z, span = camera[hi].z - camera[lo].z;
      ivec2 clipped_uv;
      for (int axis = 0; axis < 2; axis++)
        clipped_uv[axis] = dos_plane_lerp(uv[lo][axis], uv[hi][axis], step, span);
      poly[count++] = dos_texture_point(dos_clip_point(camera[lo], camera[hi], u_dos_near), clipped_uv, affine);
    }
    if (!behind) poly[count++] = dos_texture_point(camera[i], uv[i], affine);
  }
  if (count < 3) return 0;

  int sides = 0;
  for (int i = 0; i < count; i++) {
    ivec2 p = poly[i].xy;
    if (any(greaterThan(abs(p), ivec2(16000)))) return 0;
    if (p.x < 0) sides |= 1;
    if (p.y < 0) sides |= 2;
    if (p.x >= int(u_vp.x)) sides |= 4;
    if (p.y >= int(u_vp.y)) sides |= 8;
  }
  if (sides != 0 && material != 7) count = dos_clip_texture(poly, count, sides);
  return count;

}

#ifdef DOS_TEXTURE_VERTEX
int dos_texture_fan_start(int triangle) {
  int start = triangle;
  for (int i = 0; i < DOS_TEXTURE_MAX_CORNERS - 3 && start > u_first &&
       (dos_fan_edges(start) & 4) == 0; i++) start -= 3;
  return start >= u_first && (dos_fan_edges(start) & 4) != 0 ? start : -1;
}

void dos_texture_corners(int vertex, int material) {
  int triangle = vertex - vertex % 3, start = dos_texture_fan_start(triangle);
  if (start < 0) return;
  int corners = 3;
  while (corners <= DOS_TEXTURE_MAX_CORNERS && (dos_fan_edges(start + 3 * (corners - 3)) & 2) == 0)
    corners++;
  if (corners > DOS_TEXTURE_MAX_CORNERS || triangle >= start + 3 * (corners - 2)) return;
  if (any(greaterThanEqual(abs(dos_vpos(vertex) - a_pos), vec3(0.01)))) return;

  dos_texture_vertex poly[DOS_TEXTURE_MAX_CLIPPED];
  int count = dos_project_texture(start, corners, material, poly);
  if (count < 3) return;
  // Negative counts reuse the cockpit slots for textured polygons. The
  // low three bits hold the corner count and the next two hold the mode.
  v_cockpit_count = -((material - 5) << 3);
  if (count <= 8) {
    v_cockpit_count -= count == 8 ? DOS_TEXTURE_EIGHTH : count;
    for (int i = 0; i < 3; i++) v_dos_corners[i] = dos_pack_texture(poly[i]);
    if (count >= 4) v_sphere_bits = dos_pack_texture(poly[3]);
    if (count >= 5) v_i0 = dos_pack_texture(poly[4]);
    if (count >= 6) v_dos_extra = dos_pack_texture(poly[5]);
    if (count >= 7) v_texture_corner7 = dos_pack_texture(poly[6]);
    if (count == 8) {
      ivec4 last = dos_pack_texture(poly[7]);
      v_cockpit = last.x;
      v_rank_values.yzw = last.yzw;
    }
  } else {
    // Keep the common faces in varyings. Rebuild the longer clipped
    // polygons from the same source data on the fragments they cover.
    v_cockpit_count -= DOS_TEXTURE_REBUILD;
    v_dos_extra = ivec4(start, corners, material, count);
  }

  if (a_tic.w != 1.0) return;
  v_cockpit_count -= DOS_TEXTURE_BOUNDS;
  if (triangle != start) {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    return;
  }
  // The fragment shader supplies the DOS scanline coverage. Give the first
  // fan triangle enough area to include every pixel in the projected bounds.
  ivec2 low = poly[0].xy, high = low;
  for (int i = 1; i < count; i++) {
    low = min(low, poly[i].xy);
    high = max(high, poly[i].xy);
  }
  vec2 pixel = vec2(low), extent = vec2(high - low + 1);
  int corner = vertex - start;
  if (corner == 1) pixel.x += 2.0 * extent.x;
  if (corner == 2) pixel.y += 2.0 * extent.y;
  vec2 screen = pixel / u_vp * 2.0 - 1.0;
  gl_Position = vec4(screen.x, -screen.y, a_tic.x, 1.0);
}
#else
dos_texture_vertex dos_unpack_texture(ivec4 packed_point) {
  return dos_texture_vertex(ivec2(bitfieldExtract(packed_point.x, 0, 16), packed_point.x >> 16), packed_point.yzw);
}

int dos_perspective_coord(int uvq, int q, bool exact) {
  if (!exact) return int(float(uvq) * 1073741824.0 / float(q)) + 0x8000;
  uint value = uint(abs(uvq));
  int coordinate = int(dos_word_div(uvec2(value << 30, value >> 2), uint(q)));
  return (uvq < 0 ? -coordinate : coordinate) + 0x8000;
}

ivec2 dos_perspective_uv(ivec3 p, bool exact) {
  return ivec2(dos_perspective_coord(p.x, p.z, exact), dos_perspective_coord(p.y, p.z, exact));
}

ivec2 dos_texture_block(ivec3 left, ivec3 right, int width, int x, bool exact) {
  ivec3 step = ((right - left) / width) << 4;
  int start = x & ~15, length = min(width - start, 16), block = start >> 4;
  ivec2 first = dos_perspective_uv(left, exact), uv = first;
  if (block > 0) {
    ivec2 projected = dos_perspective_uv(left + block * step, exact);
    // Each full block preserves the low four bits of its start.
    uv = projected - ((projected - first) & 15);
  }
  ivec3 end = length == 16 ? left + (block + 1) * step : right;
  ivec2 delta = dos_perspective_uv(end, exact) - uv;
  return uv + (x - start) * (length == 16 ? delta >> 4 : delta / length);
}

// MW2.EXE 0x5b549 starts both edge walks at the last top corner.
bool dos_affine_edge(dos_texture_vertex poly[DOS_TEXTURE_MAX_CLIPPED], int count,
                     int top, int direction, int select_row, int row, out ivec4 edge) {
  int index = top, start = poly[top].xy.y;
  bool first = true;
  for (int i = 0; i < count; i++) {
    int next = (index + count + direction) % count;
    dos_texture_vertex a = poly[index], b = poly[next];
    index = next;
    int height = b.xy.y - a.xy.y;
    if (first && (height == 0 || (a.xy.y < 0 && b.xy.y <= 0))) {
      start = b.xy.y;
      continue;
    }
    first = false;
    // The initial setup skips horizontal edges. An edge transition
    // instead sets a zero-height edge's duration to one scanline.
    if (height == 0) height = 1;
    if (height < 0 || select_row < start + height) {
      int elapsed = row - start;
      int x = (a.xy.x << 16) + 0x8000 + ((b.xy.x - a.xy.x) << 16) / height * elapsed;
      edge = ivec4(x, a.uvq + (b.uvq - a.uvq) / height * elapsed);
      return true;
    }
    start += height;
  }
  return false;
}

bool dos_texture_uv(out vec2 uv) {
  int flags = -v_cockpit_count;
  int count = (flags & DOS_TEXTURE_EIGHTH) != 0 ? 8 : flags & 7;
  dos_texture_vertex poly[DOS_TEXTURE_MAX_CLIPPED];
  if (((-v_cockpit_count) & DOS_TEXTURE_REBUILD) != 0) {
    count = dos_project_texture(v_dos_extra.x, v_dos_extra.y, v_dos_extra.z, poly);
    if (count < 3) return false;
  } else {
    for (int i = 0; i < 3; i++) poly[i] = dos_unpack_texture(v_dos_corners[i]);
    if (count >= 4) poly[3] = dos_unpack_texture(v_sphere_bits);
    if (count >= 5) poly[4] = dos_unpack_texture(v_i0);
    if (count >= 6) poly[5] = dos_unpack_texture(v_dos_extra);
    if (count >= 7) poly[6] = dos_unpack_texture(v_texture_corner7);
    if (count == 8) poly[7] = dos_unpack_texture(ivec4(v_cockpit, v_rank_values.yzw));
  }
  ivec2 pixel = ivec2(floor(glFragCoord.xy)) - ivec2(u_vpo);
  int row = int(u_vp.y) - 1 - pixel.y, bottom = 0, top = 0;
  for (int i = 0; i < count; i++) {
    bottom = max(bottom, poly[i].xy.y);
    if (poly[i].xy.y <= poly[top].xy.y) top = i;
  }
  if (row < 0 || row > bottom) return false;
  int mode = flags & DOS_TEXTURE_MODE_MASK;
  ivec4 edge[2];
  if (mode == 16) {
    int first = max(poly[top].xy.y, 0), last = min(bottom, int(u_vp.y) - 1);
    if (row < first || bottom == poly[top].xy.y) return false;
    int select_row = max(first, min(row, last - 1));
    if (!dos_affine_edge(poly, count, top, 1, select_row, row, edge[0]) ||
        !dos_affine_edge(poly, count, top, -1, select_row, row, edge[1])) return false;
  } else {
    int edge_row = min(row, bottom - 1);
    int hits = 0;
    for (int i = 0; i < count; i++) {
      dos_texture_vertex a = poly[i], b = poly[(i + 1) % count];
      if (a.xy.y > b.xy.y) { dos_texture_vertex tmp = a; a = b; b = tmp; }
      if (edge_row < a.xy.y || edge_row >= b.xy.y) continue;
      int height = b.xy.y - a.xy.y, elapsed = row - a.xy.y;
      int x = (a.xy.x << 16) + 0x8000 + ((b.xy.x - a.xy.x) << 16) / height * elapsed;
      edge[hits++] = ivec4(x, a.uvq + (b.uvq - a.uvq) / height * elapsed);
      if (hits == 2) break;
    }
    if (hits < 2) return false;
  }
  ivec4 left = edge[0], right = edge[1];
  if (left.x > right.x) { ivec4 tmp = left; left = right; right = tmp; }
  int start = left.x >> 16, width = (right.x >> 16) - start + 1, x = pixel.x - start;
  if (x < 0 || x >= width || min(left.w, right.w) <= 0) return false;

  if (mode != 0) {
    int divisor = mode == 16 ? max(width - 1, 1) : width;
    ivec2 coordinate = left.yz + x * ((right.yz - left.yz) / divisor) + 0x8000;
    uv = vec2(coordinate >> 16) + 0.5;
    return true;
  }
  ivec2 coordinate = dos_texture_block(left.yzw, right.yzw, width, x, false);
  ivec2 fraction = coordinate & 0xffff;
  // The initial float division is enough away from texel boundaries.
  if (any(lessThan(fraction, ivec2(4096))) || any(greaterThanEqual(fraction, ivec2(65536 - 4096))))
    coordinate = dos_texture_block(left.yzw, right.yzw, width, x, true);
  uv = vec2(coordinate >> 16) + 0.5;
  return true;
}
#endif
