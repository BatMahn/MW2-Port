// world_common.glsl - the world renderer's (src/glr.c) resource layout, shared by world.vert and world.frag.
//
// SDL_GPU's binding model (SDL_gpu.h, SDL_CreateGPUShader): SPIR-V vertex set 0 = storage buffers (no textures), set 1 =
// uniform buffers; fragment set 2 = the sampled textures (combined image samplers) then the storage buffer, set 3 = the
// uniform buffers. scripts/gen_shaders.py moves the storage buffers after the uniform buffers for Metal ([[buffer]]
// order) and reads the blocks' member offsets back (spirv-cross --reflect) to write the C structs in src/rb_shaders.h.
//
// The blocks are pushed to both stages with the same data: block 0 (WorldFrame) changes a few times a frame (the
// camera, lights, the DOS projection), block 1 (WorldDraw) per batch. Every member keeps the name the OpenGL program's
// uniform had; arrays of vec3 / int became vec4 / ivec4 (std140 strides).

layout(std140, set = UBO_SET, binding = 0) uniform WorldFrame {
    mat4  u_mvp;
    mat4  u_view;
    vec4  u_tifog;
    vec4  u_hz_c;
    vec3  u_dos_eye;   int   u_dos;
    vec3  u_dos_rx;    float u_far;
    vec3  u_dos_ry;    int   u_point;
    vec3  u_dos_rz;    int   u_tidn;
    ivec2 u_dos_ps;    vec2  u_vp;
    vec2  u_vpo;       float u_fbh;      // u_fbh: the target's height (GL's bottom-left gl_FragCoord from the top-left one)
    int   u_dos_smooth;
    vec3  u_lpos;      int   u_dos_dir;
    vec3  u_tiamb;     float u_ambient;
    vec3  u_tignd;     float u_fog_density;
    vec3  u_light;     float u_pfade;
    vec3  u_fog_color; float u_dos_amb;
    vec3  u_dos_lpos;  float u_dos_fogdist;
    vec3  u_hz_r;      int   u_notex;
    vec3  u_hz_u;      int   u_dsign;
    vec3  u_hz_f;      float u_hz_band;
    vec2  u_hz_x;      ivec2 u_tilt;
    int   u_hz_smooth; int   u_ati; int u_dos_near; uint u_dos_tex_scale;
    vec4  u_tilv[2];   // xyz (was vec3[2])
    vec4  u_tilc[2];
    vec4  u_tidp[8];
    vec4  u_tidc[8];   // xyz (was vec3[8])
    ivec4 u_pit_light4[32];
    ivec4 u_pit_rank4[32];   // u_pit_rank[128] (GLR_PIT_MAX), four to an ivec4
    vec2  u_dos_depth;       // clip depth = x + y / camera depth in quarter-centimetres
};

layout(std140, set = UBO_SET, binding = 1) uniform WorldDraw {
    vec4  u_wire;  // fallback edge RGB; mode 0 off, 1 RGB, 2 DOS palette
    vec4  u_mono;
    vec3  u_tint;      int   u_first;    // u_first: the draw's first vertex in the layer (gl_VertexID = u_first + gl_VertexIndex)
    vec2  u_texsize;   int   u_textured; int u_unlit;
    int   u_shadow;    float u_alpha;    int u_blend;  int u_tinton;
    int   u_mga_lod;   int   u_horizon;  int u_tilit; int u_dos_depth_mode;
};

#define u_pit_rank(i) u_pit_rank4[(i) >> 2][(i) & 3]

#if DOS_LOOK
const int DOS_COCKPIT_NEAR = 32;

// Unsigned product as low and high words on the 32-bit shader targets.
uvec2 dos_product(uint a, uint b) {
  uint low = (a & 0xffffu) * (b & 0xffffu);
  uint cross_a = (a >> 16) * (b & 0xffffu) + (low >> 16);
  uint cross_b = (a & 0xffffu) * (b >> 16) + (cross_a & 0xffffu);
  uint high = (a >> 16) * (b >> 16) + (cross_a >> 16) + (cross_b >> 16);
  return uvec2((cross_b << 16) | (low & 0xffffu), high);
}

// the layer's vertex buffer read as floats (13 a vertex) - the OpenGL program's samplerBuffer u_dos_vtx (R32F)
layout(std430, set = SSBO_SET, binding = SSBO_BINDING) readonly buffer DosVtx { float u_dos_vtx[]; };
#endif

// a vertex as MW2.EXE projects it, in its integers: the world vertices (+0xc..+0x14) and the camera (DAT_0014fe94 /
// 90 / 98) are whole units (cm), so the vertex relative to the camera is round(W) - round(E) (the vertices'
// fixed-point transforms round to nearest, 0x3b522 / 0x3b20c); 0x3dd5c / 0x3e1de turn it by the camera matrix (2.29)
// whose x and y rows carry the zoom's mantissas (0x3ece0: DAT_0014fe40 / 44, 0x3ef30) - x = (R.d) x xm / 2^14, y =
// (U.d) x ym / 2^14, z = (F.d) x 4, each >> 27 rounded (the adc); then 0x3dfb7: ((x << xs) / z + 2) >> 2 from the
// window's centre (idiv: truncated). DOSBox (dosbox-debug, YELLSCN1 1024 x 768, the cockpit's draw list): every
// vertex's camera integers and screen point reproduced from the port's float world points this way. u_dos_rx / ry /
// rz: the three rows / 2^27 (game coordinates, dos_cam_rows); u_dos_ps: xs, ys (port: the zoom from the projection's
// x focal)
#if DOS_LOOK
int dos_idiv(int n, int d) { int q = abs(n) / abs(d); return (n < 0) != (d < 0) ? -q : q; }   // idiv: truncated
float dos_rnd(float v) { return floor(v + 0.5); }
int dos_pq(int c, int s, int z) { int q; if (abs(c) < (1 << (30 - s))) q = dos_idiv(c << s, z); else q = int(trunc(float(c) * exp2(float(s)) / float(z))); return (q + 2) >> 2; }
float dos_camz(vec3 w) { vec3 d = vec3(dos_rnd(w.x) - dos_rnd(u_dos_eye.x), dos_rnd(w.y) - dos_rnd(u_dos_eye.y), dos_rnd(-w.z) - dos_rnd(-u_dos_eye.z)); return dos_rnd(dot(u_dos_rz, d)); }
ivec3 dos_camera_point(vec3 w) {
  vec3 d = vec3(dos_rnd(w.x) - dos_rnd(u_dos_eye.x), dos_rnd(w.y) - dos_rnd(u_dos_eye.y), dos_rnd(-w.z) - dos_rnd(-u_dos_eye.z));
  return ivec3(dos_rnd(dot(u_dos_rx, d)), dos_rnd(dot(u_dos_ry, d)), dos_rnd(dot(u_dos_rz, d)));
}
ivec2 dos_screen_point(ivec3 q) {
  int z = max(q.z, 1);
  ivec2 c = ivec2(u_vp) / 2;
  return ivec2(c.x + dos_pq(q.x, u_dos_ps.x, z), c.y - dos_pq(q.y, u_dos_ps.y, z));
}
ivec2 dos_scr(vec3 w) { return dos_screen_point(dos_camera_point(w)); }
int dos_plane_lerp(int lo, int hi, int step, int span) {
  int delta = hi - lo;
  if (step == 0) return lo;
  if (abs(delta) <= 2147483647 / step) return lo + delta * step / span;
  return lo + int(trunc(float(delta) * float(step) / float(span)));
}
ivec3 dos_clip_point(ivec3 a, ivec3 b, int near) {
  // 0x3de4e starts the integer interpolation at the nearer endpoint.
  ivec3 lo = a.z < b.z ? a : b, hi = a.z < b.z ? b : a;
  int step = near - lo.z, span = hi.z - lo.z;
  return ivec3(dos_plane_lerp(lo.x, hi.x, step, span), dos_plane_lerp(lo.y, hi.y, step, span), near);
}
// the layer's vertex k, float f (0-12: pos 3, normal 3, uv 2, colour 3, texsel, edge)
float dos_vf(int k, int f) { return u_dos_vtx[k * 13 + f]; }
vec3 dos_vpos(int k) { return vec3(u_dos_vtx[k * 13], u_dos_vtx[k * 13 + 1], u_dos_vtx[k * 13 + 2]); }
#endif

// Varyings use 13 locations here. The DOS stages use the remaining three for clipped polygon corners.
#if DOS_LOOK
#define V_LOC_MATERIAL VLOC(6) flat VARY ivec4 v_dos_extra;
#define V_LOC_DEPTH VLOC(10) flat VARY ivec4 v_rank_values;
#define V_LOC_FOG VLOC(12) flat VARY ivec4 v_texture_corner7;
#else
#define V_LOC_MATERIAL VLOC(6) VARY vec3 v_tic;
#define V_LOC_DEPTH VLOC(10) flat VARY float v_dkey;
#define V_LOC_FOG VLOC(12) noperspective VARY float v_tivf;
#endif
#define V_LOCATIONS \
    VLOC(0) VARY vec3 v_normal; \
    VLOC(1) VARY vec2 v_uv; \
    VLOC(2) VARY vec3 v_color; \
    VLOC(3) VARY vec3 v_viewpos; \
    VLOC(4) VARY vec3 v_world; \
    VLOC(5) VARY vec3 v_bary; \
    V_LOC_MATERIAL \
    VLOC(7) flat VARY ivec4 v_i0; \
    VLOC(8) flat VARY ivec4 v_i1; \
    VLOC(9) flat VARY ivec4 v_sphere_bits; \
    V_LOC_DEPTH \
    VLOC(11) noperspective VARY vec4 v_np; \
    V_LOC_FOG
#define VLOC(n) layout(location = n)
#define v_texsel v_i0.x
#define v_emask  v_i0.y
#define v_bb     v_i0.z
#define v_tif    v_i0.w
#define v_dnib   v_i1.x
#define v_ticm   v_i1.y
#define v_dos_light v_i1.y  // The DOS branch reuses the Titanium material slot.
#define v_cockpit v_i1.z
#define v_cockpit_count v_i1.w
#define v_gs     v_np.xy   // the DOS Gouraud shade (a_uv), screen-linear as MW2.EXE 0x59e77 steps it
#define v_uvl    v_np.zw   // the texel uv screen-linear: the ATi Rage edition's affine polygons (u_ati)
