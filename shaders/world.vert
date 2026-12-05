#version 450
#extension GL_GOOGLE_include_directive : require
// world.vert - the world renderer's vertex shader (src/glr.c; the OpenGL 3.3 program's VS, ported to SDL_GPU).
// Compiled twice: DOS_LOOK 0 (the 3D looks) and DOS_LOOK 1 (the DOS look's Gouraud fill, projection and fog key).
// Differences from the OpenGL program, none of them in what it computes:
//  - gl_VertexID is u_first + gl_VertexIndex: every draw starts at vertex 0 of its buffers bound at the batch's offset
//    (SV_VertexID / [[vertex_id]] / gl_VertexIndex agree only then), u_first being the batch's first vertex in the layer
//  - the depth: GL's clip z (-w..w) to SDL_GPU's 0..w at the end, so the depth buffer holds GL's window depth
#define UBO_SET 1
#define SSBO_SET 0
#define SSBO_BINDING 0
#include "world_common.glsl"

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_color;
layout(location = 4) in float a_texsel;
layout(location = 5) in float a_edge;
layout(location = 6) in vec4 a_sphere;
layout(location = 7) in vec4 a_tic;
#define VARY out
V_LOCATIONS
#if DOS_LOOK
VLOC(13) flat out ivec4 v_dos_corners[3];
#endif

#if DOS_LOOK
#define DOS_TEXTURE_VERTEX
#include "dos_texture.glsl"

// The projected screen clip to the 16.16 span rasterizer's range (0x3d380).
const int DOS_OUTER_CORNERS = 24;
// Seven authored corners can gain one near-plane and four screen-plane corners.
const int DOS_PACKED_OUTER_CORNERS = 12;
struct dos_outer_corner { ivec3 camera; ivec2 screen; int colour; };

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
  return dos_outer_corner(cam, pixel, dos_outer_lerp(a.colour, b.colour, a.camera[k], b.camera[k], cam[k]));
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

int dos_pack_outer(in ivec3 cam[18], in int raw_colour[18], int count, int near, out ivec4 packed_corners[6]) {
  dos_outer_corner points[DOS_OUTER_CORNERS];
  int m = 0;
  bool needs_clip = false;
  for (int i = 0; i <= count && m < 19; i++) {
    int cur = i == count ? 0 : i, prev = i == 0 ? count - 1 : i - 1;
    bool a_behind = cam[prev].z < near, b_behind = cam[cur].z < near;
    if (i > 0 && a_behind != b_behind) {
      int lo = a_behind ? prev : cur, hi = a_behind ? cur : prev;
      ivec3 camera = dos_clip_point(cam[lo], cam[hi], near);
      ivec2 pixel = dos_screen_point(camera);
      int colour = dos_plane_lerp(raw_colour[lo], raw_colour[hi], near - cam[lo].z, cam[hi].z - cam[lo].z);
      points[m++] = dos_outer_corner(camera, pixel, colour);
      needs_clip = needs_clip || dos_outer_screen(pixel);
    }
    if (i < count && !b_behind) {
      ivec2 pixel = dos_screen_point(cam[cur]);
      points[m++] = dos_outer_corner(cam[cur], pixel, raw_colour[cur]);
      needs_clip = needs_clip || dos_outer_screen(pixel);
    }
  }
  if (!needs_clip || m < 3) return 0;
  m = dos_outer_clip(points, m);
  if (m < 3 || m > DOS_PACKED_OUTER_CORNERS) return 0;
  for (int i = 0; i < 6; i++) packed_corners[i] = ivec4(0);
  for (int i = 0; i < m; i++) {
    ivec2 pixel = points[i].screen;
    int xy = int((uint(pixel.x) & 0xffffu) | (uint(pixel.y) << 16));
    packed_corners[i >> 1][(i & 1) * 2] = xy;
    packed_corners[i >> 1][(i & 1) * 2 + 1] = points[i].colour;
  }
  return m;
}


uvec2 dos_light_product(int x, int y) {
  uvec2 product = dos_product(uint(abs(x)), uint(abs(y)));
  if ((x < 0) != (y < 0)) {
    product.y = ~product.y + uint(product.x == 0u);
    product.x = 0u - product.x;
  }
  return product;
}

// MW2.EXE 0x3e086. Keep the dot product in two 32-bit words so this also
// works on backends without 64-bit shader integers.
float dos_polygon_light(vec3 position, vec3 normal) {
  vec3 magnitude_normal = abs(normal);
  float extent = max(magnitude_normal.x, max(magnitude_normal.y, magnitude_normal.z));
  if (extent == 0.0) return 127.0;
  vec3 point = u_dos_dir != 0 ? vec3(0.0) : position;
  ivec3 delta = ivec3(sign(u_dos_lpos) * floor(abs(u_dos_lpos) + 0.5)) -
                ivec3(sign(point) * floor(abs(point) + 0.5));
  uvec3 magnitude = uvec3(abs(delta));
  uint bits = magnitude.x | magnitude.y | magnitude.z;
  if (bits == 0u) return 127.0;
  int shift = findMSB(bits) - 7;
  uvec3 scaled = shift < 0 ? magnitude << -shift : magnitude >> shift;
  uvec3 squared = scaled * scaled;
  int divisor = int(sqrt(float((squared.x + squared.y + squared.z) >> 8)) * 1024.0);
  // 0x3a4b9 measures the cross product's length in game coordinates.
  int normal_exponent = int((floatBitsToUint(extent) >> 23) & 255u) - 127;
  int normal_shift = 29 - normal_exponent;
  vec3 scaled_normal = normal * vec3(1.0, 1.0, -1.0) * exp2(float(normal_shift));
  ivec3 high_words = ivec3(floor(scaled_normal / 65536.0));
  ivec3 squared_normal = high_words * high_words;
  int length_normal = int(sqrt(float((squared_normal.x + squared_normal.y + squared_normal.z) >> 20)) * 1024.0);
  vec3 unit_fixed = scaled_normal * vec3(-8192.0, -8192.0, 8192.0) / float(length_normal);
  ivec3 fixed_normal = ivec3(sign(unit_fixed) * floor(abs(unit_fixed) + 0.5));
  uint low = 0u;
  uint high = 0u;
  for (int axis = 0; axis < 3; axis++) {
    uvec2 product = dos_light_product(delta[axis], fixed_normal[axis]);
    uint next_low = low + product.x;
    high += product.y + uint(next_low < low);
    low = next_low;
  }
  int scale = 16 + shift;
  int numerator = scale < 32 ? int((high << (32 - scale)) | (low >> scale)) : int(high) >> (scale - 32);
  return float(numerator / divisor);
}

vec4 dos_cockpit_span_position(vec2 screen[20], int n, bool quad, int triangle, int vertex) {
  // Clip the projected polygon to the viewport before bounding the spans.
  // Without this, a strut crossing the near plane can cover half the screen.
  vec2 half_view = 0.5 * u_vp;
  vec2 poly[24], clipped[24];
  for (int i = 0; i < n; i++) poly[i] = screen[i];
  for (int side = 0; side < 4; side++) {
    if (n < 2) return vec4(2.0, 2.0, 2.0, 1.0);
    int axis = side >> 1;
    float sign = (side & 1) == 0 ? 1.0 : -1.0;
    float boundary = half_view[axis] + 2.0;
    int count = 0;
    vec2 a = poly[n - 1];
    float da = boundary - sign * a[axis];
    for (int i = 0; i < n; i++) {
      if (count > 22) {
        // Preserve coverage if a nonconvex face exceeds the clip workspace.
        vec2 p = vec2(-1.0);
        if (vertex == 1) p.x = 3.0;
        if (vertex == 2) p.y = 3.0;
        return vec4(p, 0.0, 1.0);
      }
      vec2 b = poly[i];
      float db = boundary - sign * b[axis];
      if ((da >= 0.0) != (db >= 0.0)) clipped[count++] = mix(a, b, da / (da - db));
      if (db >= 0.0) clipped[count++] = b;
      a = b;
      da = db;
    }
    n = count;
    for (int i = 0; i < n; i++) poly[i] = clipped[i];
  }
  if (n < 2) return vec4(2.0, 2.0, 2.0, 1.0);

  // Align the bounds with the long edge to keep thin diagonal struts cheap.
  vec2 axis = vec2(1.0, 0.0);
  float length2 = 0.0;
  for (int i = 1; i < n; i++) {
    vec2 d = poly[i] - poly[0];
    float d2 = dot(d, d);
    if (d2 > length2) { length2 = d2; axis = d; }
  }
  if (length2 > 0.0) axis *= inversesqrt(length2);
  vec2 across = vec2(-axis.y, axis.x);
  vec2 low = vec2(dot(poly[0], axis), dot(poly[0], across)), high = low;
  for (int i = 1; i < n; i++) {
    vec2 q = vec2(dot(poly[i], axis), dot(poly[i], across));
    low = min(low, q);
    high = max(high, q);
  }
  low -= 2.0;
  high += 2.0;
  vec2 p = low;
  if (quad) {
    int corner = vertex == 0 ? 0 : vertex + triangle;
    p.x = corner == 1 || corner == 2 ? high.x : low.x;
    p.y = corner >= 2 ? high.y : low.y;
  } else {
    if (vertex == 1) p.x += 2.0 * (high.x - low.x);
    if (vertex == 2) p.y += 2.0 * (high.y - low.y);
  }
  return vec4((axis * p.x + across * p.y) / half_view, 0.0, 1.0);
}

vec4 dos_inset_span_position(vec2 screen[20], float depth[20], int n, int vertex) {
  vec2 low = screen[0], high = screen[0];
  int farthest = 0, third = 0;
  float length2 = 0.0, area = 0.0;
  for (int i = 1; i < n; i++) {
    low = min(low, screen[i]); high = max(high, screen[i]);
    vec2 d = screen[i] - screen[0];
    float d2 = dot(d, d);
    if (d2 > length2) { length2 = d2; farthest = i; }
  }
  vec2 axis = screen[farthest] - screen[0];
  for (int i = 1; i < n; i++) {
    vec2 d = screen[i] - screen[0];
    float a = axis.x * d.y - axis.y * d.x;
    if (abs(a) > abs(area)) { area = a; third = i; }
  }
  vec2 plane = length2 > 0.0 ? axis * (depth[farthest] - depth[0]) / length2 : vec2(0.0);
  if (abs(area) > 0.5) {
    vec2 d = screen[third] - screen[0];
    plane += vec2(-axis.y, axis.x) * (depth[third] - depth[0] - dot(plane, d)) / area;
  }
  vec2 half_view = 0.5 * u_vp;
  low = max(low - 2.0, -half_view); high = min(high + 2.0, half_view);
  if (any(greaterThanEqual(low, high))) return vec4(2.0, 2.0, 2.0, 1.0);
  vec2 p = low;
  if (vertex == 1) p.x += 2.0 * (high.x - low.x);
  if (vertex == 2) p.y += 2.0 * (high.y - low.y);
  float z = clamp(depth[0] + dot(plane, p - screen[0]), -0.999999, 0.999999);
  return vec4(p / half_view, z, 1.0);
}

bool dos_pack_flat_corner(ivec2 point, int i, inout ivec3 rows) {
  if (i >= 12 || any(lessThan(point, ivec2(-32768))) || any(greaterThan(point, ivec2(32767)))) return false;
  if (point.y <= rows.y) { rows.x = i; rows.y = point.y; }
  rows.z = max(rows.z, point.y);
  v_dos_corners[i >> 2][i & 3] = int((uint(point.x) & 0xffffu) | (uint(point.y) << 16));
  return true;
}

// MW2.EXE 0x3b990 builds a scrub quad from two integer screen points.
void dos_billboard_span(int edge, int corner) {
  ivec3 top_camera = dos_camera_point(a_normal), foot_camera = dos_camera_point(a_pos);
  if (min(top_camera.z, foot_camera.z) < u_dos_near) return;
  ivec2 top = dos_screen_point(top_camera), foot = dos_screen_point(foot_camera);
  ivec2 half_edge = (foot - top) >> 1;
  ivec2 side = ivec2(half_edge.y, -half_edge.x);
  if (any(greaterThan(max(abs(top), abs(foot)) + abs(side), ivec2(32767)))) return;
  if (((edge / 3) & 4) == 0) {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    return;
  }
  ivec2 points[4] = ivec2[4](top - side, top + side, foot + side, foot - side);
  ivec2 last_texel = (ivec2(u_texsize) - 1) << 16;
  vec2 screen[20]; float depth[20];
  vec4 top_clip = u_mvp * vec4(a_normal, 1.0), foot_clip = u_mvp * vec4(a_pos, 1.0);
  for (int i = 0; i < 4; i++) {
    ivec3 texel = ivec3(i == 1 || i == 2 ? last_texel.x : 0, i >= 2 ? last_texel.y : 0,
                        i >= 2 ? foot_camera.z : top_camera.z);
    ivec4 packed = dos_pack_texture(dos_texture_vertex(points[i], texel));
    if (i < 3) v_dos_corners[i] = packed;
    else v_sphere_bits = packed;
    screen[i] = vec2(points[i].x, u_vp.y - float(points[i].y)) - 0.5 * u_vp;
    depth[i] = i >= 2 ? foot_clip.z / foot_clip.w : top_clip.z / top_clip.w;
  }
  v_cockpit_count = -(4 | 16 | DOS_TEXTURE_BOUNDS);
  gl_Position = dos_inset_span_position(screen, depth, 4, corner);
}
#endif

void main() {
  int vertex_id = u_first + gl_VertexIndex;
  int e = int(a_edge + 0.5), pit = e / 65536;
  e -= 65536 * pit;
  v_dnib = e / 2048; e -= v_dnib * 2048;   // a mech location's damage nibble (glr_set_damage_shade)
  v_bb = e >= 1024 ? 1 : 0;
  // Titanium (edge code + 256: its model normal, length kept; + 512: a flat palette colour, unlit)
  v_tif = 0;
  if (e < 1024 && e >= 512) { v_tif |= 2; e -= 512; }
  if (e < 1024 && e >= 256) { v_tif |= 1; e -= 256; }
  vec3 p = a_pos, nrm = a_normal;
  gl_Position = u_mvp * vec4(p, 1.0);
  // a colour type 3 billboard (edge code + 1024; engine 0x10026fc7 -> 0x1002a8e0, mode 0): a_pos the foot (texel u 0,
  // v > 0), a_normal the top (u 0, v 0), a_texsel the corner 0-3. Both are projected; with A the top's and B the foot's
  // screen point (y down) and d = (B - A) / 2 the corners are A + (-d.y, d.x), A + (d.y, -d.x), B + (d.y, -d.x),
  // B + (-d.y, d.x) - a square of the edge's screen length, centred on it, whatever the view's pitch or roll - texel
  // corners (0,0) (1,0) (1,1) (0,1); screen-linear (q = 1), no lighting (0x1002c880 with intensity -1: colour 255)
  if (e >= 1024) {
    vec4 cb = u_mvp * vec4(a_pos, 1.0), ca = u_mvp * vec4(a_normal, 1.0);
    int k = int(a_texsel + 0.5), tib = k >= 4 ? 1 : 0;
    e -= 1024; nrm = vec3(0.0); k -= 4 * tib;
    if (ca.w <= 1.0 || cb.w <= 1.0) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    else if (tib != 0) {
      // Titanium (mercsw 0x1004ef4c, mode 0): T the top's and F the foot's screen point, dx = (F.y - T.y) / 2, dy = (F.x -
      // T.x) / 2: corner 0 (T.x - dx, T.y - dy), 1 (F.x - dx, F.y + dy), 2 (T.x + dx, F.y - dy), 3 (F.x + dx, T.y + dy) -
      // the square of 0x10026fc7 for an upright edge, not square once it leans (the engine's own mix of T and F); the
      // corners' sz: 0 and 3 the top's, 1 and 2 the foot's (+0x18 of each, 0x1004f121..0x1004f1a5)
      vec2 h = 0.5 * u_vp, T = ca.xy / ca.w * h, F = cb.xy / cb.w * h;
      T.y = -T.y; F.y = -F.y;
      float dx = 0.5 * (F.y - T.y), dy = 0.5 * (F.x - T.x);
      vec2 c = k == 0 ? vec2(T.x - dx, T.y - dy) : k == 1 ? vec2(F.x - dx, F.y + dy) : k == 2 ? vec2(T.x + dx, F.y - dy) : vec2(F.x + dx, T.y + dy);
      gl_Position = vec4(c.x / h.x, -c.y / h.y, k == 0 || k == 3 ? ca.z / ca.w : cb.z / cb.w, 1.0);
      p = k == 0 || k == 3 ? a_normal : a_pos;
    } else {
      vec2 h = 0.5 * u_vp, A = ca.xy / ca.w * h, B = cb.xy / cb.w * h;
      A.y = -A.y; B.y = -B.y;
      vec2 d = 0.5 * (B - A), c = k == 0 ? A + vec2(-d.y, d.x) : k == 1 ? A + vec2(d.y, -d.x) : k == 2 ? B + vec2(d.y, -d.x) : B + vec2(-d.y, d.x);
      gl_Position = vec4(c.x / h.x, -c.y / h.y, k < 2 ? ca.z / ca.w : cb.z / cb.w, 1.0);
      p = k < 2 ? a_normal : a_pos;
    }
  }
  // the DOS Gouraud fill's coverage (MW2.EXE 0x59e77): a row's span runs from the left chain's x >> 16 to the right
  // chain's INCLUSIVE (0x5a1dc..0x5a213: w = xR - xL, w + 1 pixels) and the rows from the top vertex's to the bottom
  // vertex's inclusive (0xa178c = ybot - ytop, 0x5a337 / 0x5a33d), each chain from its vertex's x + 0.5 (0x5a01f) - about
  // half a pixel more on the right and below than GL's centre rule. So the polygon (its fan, every triangle) is drawn
  // 2 px larger on screen - each vertex pushed out along its two edges' outward normals (miter, at most 8 px) - and the
  // fragment keeps exactly the DOS span's pixels (dos_gouraud).
#if DOS_LOOK
  v_cockpit = pit;
  v_cockpit_count = 0;
  for (int i = 0; i < 3; i++) v_dos_corners[i] = ivec4(0);
  bool native_pit = u_dos == 2 && pit > 0 && int(a_color.r + 0.5) == 3;
  bool exact_pit = u_dos == 1 && pit > 0 && u_dos_smooth == 0;
  int near_plane = exact_pit ? DOS_COCKPIT_NEAR : (u_dos != 0 && u_dos_smooth == 0 ? u_dos_near : 0);
  float span_selector = near_plane > 0 ? abs(a_texsel) : a_texsel;
  int span_kind = int(a_color.r + 0.5);
  int texture_flags = -int(a_texsel);
  bool texture_off = u_dos != 0 && span_kind == 2 && a_texsel < 0.0 &&
                     (texture_flags & u_notex & 3) != 0;
  if (texture_off) {
    span_kind = 1;
    span_selector = float(dos_texture_fan_start(vertex_id - vertex_id % 3) + 1);
  }
  bool exact_flat = u_dos == 1 && near_plane > 0 && pit == 0 && v_bb == 0 && u_unlit == 0 &&
                    u_shadow == 0 && u_wire.a == 0.0 && span_kind <= 1 && span_selector > 0.5 && (a_texsel > 0.5 || texture_off) &&
                    (u_vp == vec2(320, 200) || u_vp == vec2(640, 480) || u_vp == vec2(1024, 768));
  ivec3 flat_rows = ivec3(0, 32767, -32768);
  bool packed_outer = false;
  ivec4 outer_corners[6];
  if (u_dos != 0 && !native_pit && (span_kind == 3 || exact_flat) && span_selector > 0.5 && e < 256) {
    int s = int(span_selector + 0.5) - 1, rel = vertex_id - s, t = rel / 3, cn = rel - 3 * t;
    vec2 Q[20]; int n = 0; bool ok = true, packed = true; vec2 h = 0.5 * u_vp;
    ivec3 cam[18];
    int raw_colour[18];
    bool detect_outer = u_dos == 1 && pit == 0 && span_kind == 3 && near_plane > 0;
    bool maybe_outer = false;
    for (int k = 0; k < 16; k++) {
      int b = s + 3 * k;
      for (int c = (k == 0 ? 0 : 1); c < 3; c++) {
        if (c == 2 && ((int(dos_vf(b, 12) + 0.5) % 32 / 3) & 2) == 0) break;
        vec4 wp = vec4(dos_vpos(b + c), 1.0);
        ivec3 pcam = dos_camera_point(wp.xyz);
        cam[n] = pcam;
        if (exact_pit || detect_outer) raw_colour[n] = int((dos_vf(b + c, 6) + dos_vf(b + c, 7)) * 65536.0 + 0.5);
        vec4 q = u_mvp * wp;
        bool behind = near_plane > 0 ? pcam.z < near_plane : q.z + q.w < 0.0 || q.w <= 0.0;
        if (behind) {
          ok = false;
          maybe_outer = maybe_outer || detect_outer;
        } else {
          ivec2 sp = dos_screen_point(pcam);
          if (detect_outer && dos_outer_screen(sp)) maybe_outer = true;
          Q[n] = vec2(float(sp.x) + 0.5, u_vp.y - float(sp.y) - 0.5) - h;
          if (exact_flat && packed) packed = dos_pack_flat_corner(sp, n, flat_rows);
        }
        n++;
      }
      if (((int(dos_vf(b, 12) + 0.5) % 32 / 3) & 2) != 0) break;
    }
    if (maybe_outer && n >= 3) {
      int clipped_count = dos_pack_outer(cam, raw_colour, n, near_plane, outer_corners);
      if (clipped_count > 0) {
        packed_outer = true;
        v_cockpit_count = clipped_count;
        for (int i = 0; i < 3; i++) v_dos_corners[i] = outer_corners[i];
      }
    }
    int j = cn == 0 ? 0 : t + cn;
    if (exact_pit || (!ok && near_plane > 0)) {
      // Draw conservative bounds for the fragment stage's inclusive DOS spans,
      // even when the clipped polygon projects to a line.
      vec2 screen[20]; float depth[20]; int m = 0;
      ivec2 corners[20]; int shade[20];
      packed = true;
      flat_rows = ivec3(0, 32767, -32768);
      if (t == 0 || (exact_pit && t == 1)) for (int i = 0; i <= n && m < 19; i++) {
        int previous = (i + n - 1) % n, current = i % n;
        ivec3 a = cam[previous], b = cam[current];
        bool a_behind = a.z < near_plane, b_behind = b.z < near_plane;
        if (i > 0 && a_behind != b_behind) {
          ivec2 sp = dos_screen_point(dos_clip_point(a, b, near_plane));
          if (exact_flat && packed) packed = dos_pack_flat_corner(sp, m, flat_rows);
          if (exact_pit) {
            int lo = a_behind ? previous : current, hi = a_behind ? current : previous;
            corners[m] = sp;
            shade[m] = dos_plane_lerp(raw_colour[lo], raw_colour[hi], near_plane - cam[lo].z, cam[hi].z - cam[lo].z);
          }
          screen[m] = vec2(float(sp.x) + 0.5, u_vp.y - float(sp.y) - 0.5) - h;
          depth[m++] = -1.0;
        }
        if (i < n && !b_behind) {
          ivec2 sp = dos_screen_point(b);
          if (exact_flat && packed) packed = dos_pack_flat_corner(sp, m, flat_rows);
          if (exact_pit) {
            corners[m] = sp;
            shade[m] = raw_colour[current];
          }
          screen[m] = vec2(float(sp.x) + 0.5, u_vp.y - float(sp.y) - 0.5) - h;
          depth[m++] = 1.0 - 2.0 * float(near_plane) / float(b.z);
        }
      }
      // Pass the common case directly to the fragment shader. Larger faces
      // or coordinates keep the storage-buffer projection path.
      if (exact_pit && m >= 3 && m <= 6) {
        v_cockpit_count = m;
        for (int i = 0; i < m; i++) {
          ivec2 point = corners[i];
          if (any(lessThan(point, ivec2(-32768))) || any(greaterThan(point, ivec2(32767)))) {
            v_cockpit_count = 0;
            break;
          }
          int packed_xy = int((uint(point.x) & 0xffffu) | (uint(point.y) << 16));
          v_dos_corners[i >> 1][(i & 1) * 2] = packed_xy;
          v_dos_corners[i >> 1][(i & 1) * 2 + 1] = shade[i];
        }
      }
      if (m >= 3) gl_Position = exact_pit ? dos_cockpit_span_position(screen, m, n > 3, t, cn)
                                         : dos_inset_span_position(screen, depth, m, cn);
      else gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
      if (exact_flat && packed && m >= 3) v_cockpit_count = m;
      if (exact_flat && m >= 3 && a_tic.w == 1.0) gl_Position.z = a_tic.x * gl_Position.w;
    } else if (ok && n >= 3 && j < n && gl_Position.w > 0.0) {
      if (exact_flat && packed) v_cockpit_count = n;
      float area = 0.0;
      vec2 low = Q[0], high = Q[0];
      bool collapsed_edge = Q[0] == Q[1];
      for (int i = 1; i < n; i++) {
        vec2 a = Q[i] - Q[0], b = Q[(i + 1) % n] - Q[0];
        area += a.x * b.y - a.y * b.x;
        collapsed_edge = collapsed_edge || a == b;
        low = min(low, Q[i]);
        high = max(high, Q[i]);
      }
      vec2 extent = high - low;
      const float edge_pad = 3.0, miter_limit = 24.0;
      bool ranked_gouraud = u_dos == 1 && pit == 0 && span_kind == 3 && a_tic.w == 1.0;
      bool capped_miter = false;
      if (ranked_gouraud && !collapsed_edge) {
        // The miter length squared is 2 * edge_pad² / (1 + dot).
        // A capped miter may miss the end of an inclusive DOS span.
        const float limit_dot = 2.0 * edge_pad * edge_pad / (miter_limit * miter_limit) - 1.0;
        for (int i = 0; i < n; i++) {
          vec2 incoming = normalize(Q[i] - Q[(i + n - 1) % n]);
          vec2 outgoing = normalize(Q[(i + 1) % n] - Q[i]);
          if (dot(incoming, outgoing) < limit_dot) { capped_miter = true; break; }
        }
      }
      if (u_dos == 1 && near_plane > 0 && pit == 0 && span_kind == 3 && a_texsel != 0.0 &&
          !collapsed_edge && area >= 0.0 && (capped_miter || (extent.y >= 3.0 && area <= extent.y))) {
        // A subpixel-thin face can still cover a sample on each DOS scanline.
        // Give the fragment stage conservative coverage for its integer spans.
        gl_Position = t < 2 ? dos_cockpit_span_position(Q, n, n > 3, t, cn)
                            : vec4(2.0, 2.0, 2.0, 1.0);
      } else {
        vec2 A = Q[(j + n - 1) % n], B = Q[j], C = Q[(j + 1) % n], e1 = B - A, e2 = C - B;
        float sg = area > 0.0 ? 1.0 : -1.0;
        vec2 n1 = length(e1) > 1e-4 ? sg * vec2(e1.y, -e1.x) / length(e1) : vec2(0.0), n2 = length(e2) > 1e-4 ? sg * vec2(e2.y, -e2.x) / length(e2) : vec2(0.0);
        vec2 m = n1 + n2; float d = 1.0 + dot(n1, n2);
        vec2 off = d > 1e-3 ? edge_pad * m / d : edge_pad * m;
        if (length(off) > miter_limit) off = off / length(off) * miter_limit;
        // Match the fragment span's integer projection. A unit w keeps the
        // assigned depth rank exact through viewport clipping and rasterization.
        if (ranked_gouraud) gl_Position = vec4((Q[j] + off) / h, a_tic.x, 1.0);
        else gl_Position.xy += off / h * gl_Position.w;
      }
    }
  }
#endif
  // the DOS cockpit set: painted over everything, in the DOS draw order (MW2.EXE 0x3cea0 / 0x3d040: its list sorted
  // by each polygon's key, the farthest first, and drawn in turn) - a later polygon nearer in depth; one the original
  // leaves out (wholly behind the eye or off the window, 0x3e1de) is not drawn
  if (pit > 0 && u_dos != 0) {
    int rk = u_pit_rank(min(pit - 1, 127));
    if (rk < 0) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    else gl_Position.z = (-1.0 + 0.01 * (1.0 - float(rk + 1) / 256.0)) * gl_Position.w;
  }
  // the view distance (the planet's VIEW far; DOS MW2.EXE 0x3f500, 3Dfx 0x1002fba0): an object whose bounding sphere
  // lies wholly beyond it - centre distance > far + r, or depth - r > far - is not drawn (all its vertices off screen)
  if (u_far > 0.0 && a_sphere.w > 0.0) {
    vec3 sc = (u_view * vec4(a_sphere.xyz, 1.0)).xyz;
    if (dot(sc, sc) > (u_far + a_sphere.w) * (u_far + a_sphere.w) || -sc.z - a_sphere.w > u_far) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
  }
  // DOS sorts and shades each face from the same camera-space key (MW2.EXE 0x3e46c..0x3e508).
  // The fan starts at edge bit 4 and ends at edge bit 2. A missing face leaves the key at -1,
  // which makes fog use pixel depth.
#if DOS_LOOK
  float v_dkey = -1.0;
#else
  v_dkey = -1.0;
#endif
#if DOS_LOOK
  float far_depth = 4.0 * u_far;
  bool check_far = u_dos != 0 && far_depth > 0.0 && pit == 0 && v_bb == 0 && u_unlit == 0 &&
                   dos_camz(a_pos) > far_depth;
  bool polygon_depth = u_dos == 1 && u_dos_near > 0 && u_dos_smooth == 0 && pit == 0 && v_bb == 0 &&
                       u_unlit == 0 && u_shadow == 0 && u_wire.a == 0.0;
  if (u_dos != 0 && (polygon_depth || check_far || u_dos_fogdist != 0.0)) {
    int vid = vertex_id, t = vid / 3, k, c;
    if (abs(dos_vf(vid, 0) - a_pos.x) + abs(dos_vf(vid, 2) - a_pos.z) < 0.01) {
      for (k = 0; k < 16 && t > 0; k++) { if (((int(dos_vf(3 * t, 12) + 0.5) % 32 / 3) & 4) != 0) break; t--; }
      float km = -1e9, nearest = 1e9;
      int mode = u_dos_depth_mode >= 0 ? u_dos_depth_mode : int(a_color.r * 16.0) & 6;
      int total = 0, corners = 0;
      for (k = 0; k < 16; k++) {
        int b = 3 * (t + k);
        bool last = ((int(dos_vf(b, 12) + 0.5) % 32 / 3) & 2) != 0;
        for (c = k == 0 ? 0 : 1; c < (last ? 3 : 2); c++) {
          float z = dos_camz(dos_vpos(b + c));
          nearest = min(nearest, z);
          km = max(km, z);
          if ((mode & 2) != 0) { total += int(z); corners++; }
        }
        if (last) break;
      }
      v_dkey = (mode & 2) != 0 ? float(total / corners) : (mode & 4) != 0 ? nearest : km;
      // MW2.EXE 0x3e1de rejects a polygon only when all its corners exceed the far depth.
      if (check_far && nearest > far_depth) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
      // The DOS draw list uses one sort key per face (0x3e4d8 and 0x3d040).
      // Keep geometric depth on near-plane crossings so hardware clipping stays in place.
      else if (polygon_depth && nearest >= float(u_dos_near) &&
               gl_Position.w > 0.0 && abs(gl_Position.z) <= gl_Position.w) {
        float depth = exact_flat && a_tic.w == 1.0 ? a_tic.x : u_dos_depth.x + u_dos_depth.y / v_dkey;
        if (depth >= -1.0 && depth < 1.0) gl_Position.z = depth * gl_Position.w;
      }
    }
  }
#endif
  v_viewpos = (u_view * vec4(p, 1.0)).xyz; v_world = p;
  // the Titanium vertex fog worked out at the vertex (u_tifog.z = 1: the RENDITION renderer - zredline.dll sends each
  // vertex's fog byte, 0x100056d8, and the Verite iterates it across the polygon, screen-linear INFERRED)
#if DOS_LOOK
  v_rank_values = ivec4(floatBitsToInt(v_dkey), 0, 0, 0);
  v_texture_corner7 = ivec4(0);
#else
  { float vz = max(-v_viewpos.z, 1.0); v_tivf = 1.0 - (u_tifog.y > 0.0 ? 1.0 - min(1.0, vz / u_tifog.y) : 1.0) * u_tifog.w; }
#endif
  v_normal = nrm; v_uv = a_uv; v_color = a_color; v_texsel = int(floor(a_texsel + 0.5)); v_sphere_bits = floatBitsToInt(a_sphere);
#if DOS_LOOK
  if (u_dos != 0) v_color.r = float(span_kind);
  if (texture_off) v_color.b = (texture_flags & 16) != 0 ? 160.0 : 208.0;
  if (u_dos != 0 && span_kind <= 1) v_texsel = exact_flat && e < 256 ? int(span_selector + 0.5) : 0;
  if (native_pit) {
    // The cockpit can straddle the near plane. Use perspective interpolation
    // so the shades at the new clipped corners stay inside the polygon's ramp.
    v_texsel = 0;
  } else if (near_plane > 0 && int(a_color.r + 0.5) == 3) {
    v_texsel = abs(v_texsel);
  } else if (u_dos != 0 && int(a_color.r + 0.5) == 3 && v_texsel < 0) {
    // Clipping can extrapolate screen-linear shades outside the palette.
    // At high native resolutions use perspective interpolation for that triangle.
    // The original resolutions retain the DOS scanline fallback.
    int start = vertex_id - vertex_id % 3;
    for (int i = 0; i < 3; i++) {
      vec4 clip = u_mvp * vec4(dos_vpos(start + i), 1.0);
      if (clip.w <= 0.0 || any(greaterThan(abs(clip.xyz), vec3(clip.w)))) {
        v_texsel = u_dos == 2 ? 0 : -v_texsel;
        break;
      }
    }
  }
#endif
#if !DOS_LOOK
  v_cockpit = 0;
  v_cockpit_count = 0;
#endif
#if DOS_LOOK
  v_dos_extra = ivec4(exact_flat ? flat_rows : floatBitsToInt(a_tic.rgb), int(packed_outer));
  if (packed_outer) {
    // Gouraud spans can reuse the varyings reserved for textured polygons.
    v_texture_corner7 = outer_corners[3];
    v_sphere_bits = outer_corners[4];
    v_dos_extra.xyz = outer_corners[5].xyz;
    v_rank_values.y = outer_corners[5].w;
  }
#else
  v_tic = a_tic.rgb;
#endif
  v_ticm = int(a_tic.a + 0.5); v_gs = a_uv; v_uvl = a_uv;
  int hi = e / 32; e -= hi * 32; int corner = e - 3 * (e / 3);
  v_bary = vec3(corner == 0 ? 1.0 : 0.0, corner == 1 ? 1.0 : 0.0, corner == 2 ? 1.0 : 0.0); v_emask = (e / 3) | (hi << 3);
#if DOS_LOOK
  int kind = span_kind;
  if (u_dos == 1 && pit == 0 && u_dos_smooth == 0 && u_dos_near > 0 && kind >= 1 && kind <= 3) {
    // Each fan triangle repeats the polygon's first corner.
    int first = kind == 3 || texture_off ? int(span_selector + 0.5) - 1 : vertex_id - vertex_id % 3;
    v_dos_light = int(dos_polygon_light(first >= 0 ? dos_vpos(first) : p, nrm));
  }
  bool affine = v_texsel < 0 && ((-v_texsel) & 4) != 0;
  bool clipped_affine = v_texsel < 0 && ((-v_texsel) & 8) != 0;
  if (u_dos == 1 && v_bb != 0 && kind == 4 && u_dos_near > 0 && u_unlit == 0 && u_wire.a == 0.0 &&
      (u_vp == vec2(320, 200) || u_vp == vec2(640, 480) || u_vp == vec2(1024, 768))) {
    dos_billboard_span(e, corner);
  }
  // Scenery outside the texture-toggle classes still uses DOS perspective spans.
  if (u_dos == 1 && (affine ? u_dos_near > 0 : u_dos_near >= 321) && pit == 0 && v_bb == 0 && u_unlit == 0 &&
      u_shadow == 0 && u_wire.a == 0.0 && kind == 2 && v_texsel <= 0 &&
      (u_vp == vec2(320, 200) || u_vp == vec2(640, 480) || u_vp == vec2(1024, 768))) {
    dos_texture_corners(vertex_id, affine ? (clipped_affine ? 6 : 7) : 5);
  }
  // Respect hardware clipping for faces that have neither clipped span
  // geometry nor a valid interpolated position.
  if (u_dos == 1 && a_tic.w == 1.0 && gl_Position.w > 0.0 &&
      abs(gl_Position.z) <= gl_Position.w)
    gl_Position.z = a_tic.x * gl_Position.w;
  // The CPU rejected the object's DOS bounding sphere.
  if (u_dos == 1 && a_tic.w == 2.0) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
#endif
  // the depth: GL's window z (z / w x 0.5 + 0.5, its viewport transform for the depth range 0..1) times w - SDL_GPU's
  // clip z runs 0..w and its rasterizer divides by w again, giving GL's depth back to within the last bit
  gl_Position.z = (gl_Position.z * (1.0 / gl_Position.w) * 0.5 + 0.5) * gl_Position.w;
}
