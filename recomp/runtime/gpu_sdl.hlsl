/* SDL_GPU renderer shaders (gpu_sdl.c). build.py compiles this file with dxc (Vulkan SDK) to SPIR-V, one entry point
   per shader (-D VS for vs_main), into gpu_sdl_spv.h in the build folder. Ported from hw_src in gpu_d3d11.c; keep the
   two in step. Differences:
   - native VRAM is a read-only storage buffer (two 16-bit pixels per uint), not an R16_UINT texture;
   - SDL_GPU has no dual-source blending: the blend factor of a semi-transparent pixel goes out in alpha (cf3.x = 1,
     colour draw, alpha not written) and the mask bit is written by a second draw (cf3.x = 0, alpha only), gpu_sdl.c;
   - object depth oz (R32_FLOAT) is read through a combined image sampler (oz + ozs, Load only; gpu_sdl.c binds a
     1x1 dummy while oz is the render target), the texture pack atlas through another (ta + tsl, bilinear), so every
     fragment shader has 2 samplers (bindings 0, 1) and 2 storage buffers: native VRAM (2) and the texture pack
     records (3, StructuredBuffer<float4> instead of D3D11's Buffer<float4>);
   - anti-aliasing is supersampling (gpu_sdl.c, opt.msaa): the target is drawn at F times the scale, exactly as this
     renderer would draw scale s * F (cfg.x, rt.z, rt.w, ex.y are per drawn pixel) while vertices stay in scale-s
     units (rt.x/y = 2 / scale-s size, cf3.y = the half-pixel offset 0.5 / F); ps_res averages F x F pixels down
     (built with -D RES: the only shaders of that build); not MSAA as gpu_d3d11.c, SDL_GPU cannot read
     multi-sample textures in shaders;
   - the aa present filters (area downscale, FXAA) are present_d3d11.c's, built with -D PRES;
   Resource sets as SDL_GPU wants them for SPIR-V: vertex uniforms set 1, fragment samplers then storage buffers set 2,
   fragment uniforms set 3. The same file also builds as DXIL for SDL_GPU's D3D12 driver (build.py, Windows SDK
   dxc): there the register() annotations count (fragment textures t / samplers s in space2, uniforms b0 space3,
   vertex uniforms b0 space1) and vertex inputs must be TEXCOORD<location>; SPIR-V ignores both. */
#ifdef VS
#define CSET 1
#define CREG register(b0, space1)
#else
#define CSET 3
#define CREG register(b0, space3)
#endif
/* rt: 2/W, 2/H, 1/s, 0.5/s; cfg: s, pass, depth gap k, objsort k; ex: room-obj k, slope, span, floor k;
   cf2.x: anisotropic taps (1 = off), cf2.y: show taps, cf2.z: prop sort, cf2.w: posed k; cf3.x: alpha = blend factor,
   cf3.y: half-pixel offset (float, 0.5 / F), cf3.z: supersampling factor F (ps_res) */
#if defined(OCC)
/* occlusion boxes (gpu_sdl.c oc_test, built with -D OCC; SDL_GPU has no occlusion queries): a compute pass right
   after the room depth pass. One thread per native pixel (cell) of the area the boxes cover; a box is visible when
   some cell inside its rect (box bound and scissor, native pixels) has its centre in one of the box triangles and
   the box depth there (interpolated vertex z, as the rasterizer would) is >= the farthest stored depth of the
   cell's SI x SI drawn pixels: looser than gpu_d3d11.c's per-pixel query, errs to visible. Compute resource sets as
   SDL_GPU wants them: read-only set 0 (sampled texture, then storage buffers; DXIL t / s space0), read-write set 1
   (u space1), uniforms set 2 (b0 space2). ou: x0, y0 (first cell), w, h; ou2: SI, boxes, hp (float, half pixel
   in vertex units), F. Box b: bd[b] = first vertex, count, x0 | y0 << 16, x1 | y1 << 16 (rect, inclusive);
   bv = vertex x, y (scale-s units), z. res[b] = 1 when visible (cleared to 0 by gpu_sdl.c). */
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D<float> dz : register(t0, space0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState dzs : register(s0, space0);
[[vk::binding(1, 0)]] StructuredBuffer<float4> bv : register(t1, space0);
[[vk::binding(2, 0)]] StructuredBuffer<uint4> bd : register(t2, space0);
[[vk::binding(0, 1)]] RWStructuredBuffer<uint> res : register(u0, space1);
[[vk::binding(0, 2)]] cbuffer O : register(b0, space2) { uint4 ou; uint4 ou2; };
float edge(float2 a, float2 b, float2 p) { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); }
[numthreads(8, 8, 1)]
void cs_occ(uint3 id : SV_DispatchThreadID) {
  if (id.x >= ou.z || id.y >= ou.w) return;
  const uint cx = ou.x + id.x, cy = ou.y + id.y, si = ou2.x;
  const float f = float(ou2.w), hp = asfloat(ou2.z);
  const float2 p = (float2(cx, cy) + 0.5) * float(si);   /* cell centre, drawn pixels */
  float dmin = 2.0;   /* farthest stored depth of the cell, read when first needed */
  for (uint b = 0; b < ou2.y; b++) {
    const uint4 d = bd[b];
    if (cx < (d.z & 0xFFFFu) || cy < (d.z >> 16) || cx > (d.w & 0xFFFFu) || cy > (d.w >> 16)) continue;
    if (res[b] != 0u) continue;
    for (uint t = 0; t + 2 < d.y; t += 3) {
      const float4 v0 = bv[d.x + t], v1 = bv[d.x + t + 1], v2 = bv[d.x + t + 2];
      const float2 a = (v0.xy + hp) * f, bb = (v1.xy + hp) * f, c = (v2.xy + hp) * f;
      const float ar = edge(a, bb, c);
      if (abs(ar) < 1e-6) continue;
      const float w0 = edge(bb, c, p) / ar, w1 = edge(c, a, p) / ar, w2 = edge(a, bb, p) / ar;
      if (w0 < 0 || w1 < 0 || w2 < 0) continue;
      const float z = w0 * v0.z + w1 * v1.z + w2 * v2.z;
      if (dmin > 1.5) {
        uint tw, th; dz.GetDimensions(tw, th);
        const uint x0 = cx * si, y0 = cy * si;
        dmin = 1.0;
        for (uint j = 0; j < si; j++)
          for (uint i = 0; i < si; i++)
            if (x0 + i < tw && y0 + j < th) dmin = min(dmin, dz.Load(int3(x0 + i, y0 + j, 0)));
      }
      if (z >= dmin) { res[b] = 1u; break; }
    }
  }
}
#elif defined(PRES)
/* present filters (gpu_sdl.c hw_present, opt.aa): area downscale and FXAA of present_d3d11.c, copied from its
   shader_src (keep in step), drawn into gpu_sdl.c's own textures that the host's renderer then shows 1:1. Built
   with -D PRES. sa = source region in texels, sb = destination size and texture size, sm.x = smooth, sm.y = colour
   conversion (2: rgb * 248/255, the target's 5-bit / 31; 0 as is) */
[[vk::binding(0, CSET)]] cbuffer A : CREG { float4 sa; float4 sb; uint4 sm; };
struct V { float4 p : SV_Position; [[vk::location(0)]] float2 t : TEXCOORD0; };
V vs_pres(uint id : SV_VertexID) {
  V o; float2 t = float2((id << 1) & 2, id & 2);
  o.t = t; o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] Texture2D tx : register(t0, space2);
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] SamplerState ss : register(s0, space2);
float3 cv(float3 c) { return sm.y == 1u ? c.bgr * (248.0 / 255.0) : sm.y == 2u ? c * (248.0 / 255.0) : c; }
float3 ld(int x, int y) { return cv(tx.Load(int3(int2(sa.xy) + int2(clamp(x, 0, int(sa.z) - 1), clamp(y, 0, int(sa.w) - 1)), 0)).rgb); }
void rng(float s, float r, out int k0, out int k1) {
  if (r > 1.0) { k0 = int(floor(s - 0.5 * r)); k1 = int(ceil(s + 0.5 * r)) - 1; }
  else if (sm.x == 0u) { k0 = k1 = int(floor(s)); }
  else { k0 = int(floor(s - 0.5)); k1 = k0 + 1; }
  k1 = min(k1, k0 + 31); }
float wt(int k, float s, float r) {
  if (r > 1.0) return max(0.0, min(float(k) + 1.0, s + 0.5 * r) - max(float(k), s - 0.5 * r));
  if (sm.x == 0u) return 1.0;
  return max(0.0, 1.0 - abs(float(k) + 0.5 - s)); }
float4 ps_area(V i) : SV_Target {
  float2 r = sa.zw / sb.xy, s = i.t * sa.zw;
  int x0, x1, y0, y1; rng(s.x, r.x, x0, x1); rng(s.y, r.y, y0, y1);
  float3 acc = 0; float tw = 0;
  [loop] for (int y = y0; y <= y1; y++) { float wy = wt(y, s.y, r.y);
    [loop] for (int x = x0; x <= x1; x++) { float w = wy * wt(x, s.x, r.x);
      acc += pow(max(ld(x, y), 0.0), 2.2) * w; tw += w; } }
  return float4(pow(max(acc / max(tw, 1e-6), 0.0), 1.0 / 2.2), 1); }
float3 fs(float2 p) { return cv(tx.SampleLevel(ss, (sa.xy + clamp(p, 0.5, sa.zw - 0.5)) / sb.zw, 0).rgb); }
float lu(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float fl(float2 p) { return lu(fs(p)); }
static const float FQ[12] = { 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0, 8.0 };
float4 ps_fxaa(V i) : SV_Target {
  float2 p = i.p.xy;
  float3 cM = fs(p); float lM = lu(cM);
  float lN = fl(p + float2(0, -1)), lS = fl(p + float2(0, 1)), lE = fl(p + float2(1, 0)), lW = fl(p + float2(-1, 0));
  float mx = max(lM, max(max(lN, lS), max(lE, lW))), mn = min(lM, min(min(lN, lS), min(lE, lW))), rg = mx - mn;
  if (rg < max(0.0312, mx * 0.125)) return float4(cM, 1);
  float lNW = fl(p + float2(-1, -1)), lNE = fl(p + float2(1, -1)), lSW = fl(p + float2(-1, 1)), lSE = fl(p + float2(1, 1));
  float lNS = lN + lS, lWE = lW + lE;
  float eH = abs(-2 * lW + lNW + lSW) + 2 * abs(-2 * lM + lNS) + abs(-2 * lE + lNE + lSE);
  float eV = abs(-2 * lN + lNW + lNE) + 2 * abs(-2 * lM + lWE) + abs(-2 * lS + lSW + lSE);
  bool hor = eH >= eV;
  float l1 = hor ? lN : lW, l2 = hor ? lS : lE, g1 = l1 - lM, g2 = l2 - lM;
  bool st1 = abs(g1) >= abs(g2); float gs = 0.25 * max(abs(g1), abs(g2));
  float stp = st1 ? -1.0 : 1.0, la = st1 ? 0.5 * (l1 + lM) : 0.5 * (l2 + lM);
  float2 c = p, off = hor ? float2(1, 0) : float2(0, 1);
  if (hor) c.y += 0.5 * stp; else c.x += 0.5 * stp;
  float2 u1 = c - off, u2 = c + off;
  float e1 = fl(u1) - la, e2 = fl(u2) - la; bool d1 = abs(e1) >= gs, d2 = abs(e2) >= gs;
  [loop] for (int k = 0; k < 12 && !(d1 && d2); k++) {
    if (!d1) { u1 -= off * FQ[k]; e1 = fl(u1) - la; d1 = abs(e1) >= gs; }
    if (!d2) { u2 += off * FQ[k]; e2 = fl(u2) - la; d2 = abs(e2) >= gs; } }
  float t1 = hor ? p.x - u1.x : p.y - u1.y, t2 = hor ? u2.x - p.x : u2.y - p.y;
  bool n1 = t1 < t2; float dm = min(t1, t2), len = t1 + t2;
  float po = ((n1 ? e1 : e2) < 0) != (lM < la) ? 0.5 - dm / len : 0.0;
  float lA = (2 * (lNS + lWE) + lNW + lNE + lSW + lSE) / 12.0, sp = saturate(abs(lA - lM) / rg);
  float sp2 = (-2 * sp + 3) * sp * sp; po = max(po, sp2 * sp2 * 0.5);
  if (hor) p.y += po * stp; else p.x += po * stp;
  return float4(fs(p), 1); }
#else
[[vk::binding(0, CSET)]] cbuffer C : CREG { float4 rt; uint4 cfg; float4 ex; uint4 cf2; uint4 cf3; };
#ifdef RES
/* supersampling resolve into the scale-s target: average of the F x F drawn pixels, colour in linear light, alpha =
   the mask bit averaged (as gpu_d3d11.c ps_res); full-screen triangle, viewport / scissor give the rect */
float4 vs_res(uint id : SV_VertexID) : SV_Position {
  float2 t = float2((id << 1) & 2, id & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] Texture2D<float4> hr : register(t0, space2);
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] SamplerState hrs : register(s0, space2);
float4 ps_res(float4 p : SV_Position) : SV_Target0 {
  int f = int(cf3.z); int2 b = int2(p.xy) * f;
  float3 c = float3(0, 0, 0); float a = 0;
  for (int y = 0; y < f; y++) for (int x = 0; x < f; x++) {
    float4 s = hr.Load(int3(b + int2(x, y), 0)); c += pow(max(s.rgb, 0.0), 2.2); a += s.a; }
  float n = float(f * f);
  return float4(pow(max(c / n, 0.0), 1.0 / 2.2), a / n); }
#else
struct VI { [[vk::location(0)]] float2 p : TEXCOORD0; [[vk::location(1)]] float3 c : TEXCOORD1; [[vk::location(2)]] float2 t : TEXCOORD2;
            [[vk::location(3)]] uint4 a : TEXCOORD3; [[vk::location(4)]] float z : TEXCOORD4; [[vk::location(5)]] float zn : TEXCOORD5;
            [[vk::location(6)]] float pw : TEXCOORD6; [[vk::location(7)]] uint2 r : TEXCOORD7; };   /* pos, colour, uv, attr, z, zn, pw, rep */
struct P { float4 p : SV_Position; [[vk::location(0)]] noperspective float3 c : COLOR0; [[vk::location(1)]] noperspective float3 tw : TEXCOORD0;
           [[vk::location(2)]] nointerpolation uint4 a : ATTR0; [[vk::location(3)]] noperspective float zn : DEPTH1;
           [[vk::location(4)]] nointerpolation uint2 r : ATTR1; };
/* +0.5: the pixel centre of hi-res pixel X lands on software coordinate X (same coverage and attributes) */
P vs_main(VI i) { float hp = asfloat(cf3.y); P o; o.p = float4((i.p.x + hp) * rt.x - 1, 1 - (i.p.y + hp) * rt.y, i.z, 1);
  float w = i.pw > 0 ? i.pw : 1.0;
  o.c = i.c; o.tw = float3(i.t * w, w); o.a = i.a; o.zn = i.zn; o.r = i.r; return o; }

[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] Texture2D<float> oz : register(t0, space2);
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] SamplerState ozs : register(s0, space2);
[[vk::combinedImageSampler]] [[vk::binding(1, 2)]] Texture2DArray<float4> ta : register(t1, space2);
[[vk::combinedImageSampler]] [[vk::binding(1, 2)]] SamplerState tsl : register(s1, space2);
[[vk::binding(2, 2)]] StructuredBuffer<uint> vr : register(t2, space2);
[[vk::binding(3, 2)]] StructuredBuffer<float4> rb : register(t3, space2);
float OZL(float2 p) { return oz.Load(int3(int2(p), 0)); }
uint V(int x, int y) { uint i = uint(y & 511) * 1024u + uint(x & 1023); return (vr[i >> 1] >> ((i & 1u) * 16u)) & 0xFFFFu; }
float4 C15(uint c) { return float4(float(c & 31u), float((c >> 5) & 31u), float((c >> 10) & 31u),
                                   float((c >> 15) & 1u) * 31.0) / 31.0; }
static const int DT[16] = { -4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2 };
struct O { float4 c : SV_Target0; float4 f; };
O shade(P i);
/* the colour target gets c, with the blend factor f.r in alpha on the colour draw of a semi-transparent run */
float4 OUT(O o) { return cf3.x != 0u ? float4(o.c.rgb, o.f.r) : o.c; }
float4 ps_main(P i) : SV_Target0 { return OUT(shade(i)); }
/* depth check testers (world objects): z = iz / 64; pass while the stored room depth <= iz / (1 - iz * k)
   (k = gap / 4096 in cfg.z), i.e. not more than the gap behind it */
struct OT { float4 c : SV_Target0; float d : SV_Depth; };
OT ps_test(P i) {
  O o = shade(i); OT t; t.c = OUT(o);
  float iz = i.p.z * 64.0, k = iz * asfloat(cfg.z);
  t.d = k >= 0.999 ? 1.0 : min(iz / (1.0 - k) / 64.0, 1.0);
  return t;
}
/* HUD protection (HTEST, and unsure room pieces): depth 0.999 fails only against HUD pixels (depth 1.0) */
OT ps_h(P i) {
  O o = shade(i); OT t; t.c = OUT(o); t.d = 0.999;
  return t;
}
/* ---- object sort fix (opt.objsort, gpu.c hr_oz), room over object, early-Z: ported from gpu_d3d11.c hw_src (single
   sample); the comments there explain the rules ---- */
#define SAME(oi, id) ((id) != 0u && ((oi) == (id) || (cf2.z != 0u && (oi) == ((id) | 0x1000u))))
float OZK(P i) { return ((i.a.z >> 16) & 0xFFFu) >= 4091u ? asfloat(cf2.w) : asfloat(cfg.w); }
uint OZID(P i) { if ((i.a.z & 0x8000u) != 0u) return 4089u; uint id = (i.a.z >> 16) & 0x1FFFu;
  return id | (cf2.z != 0u && id != 0u && (i.a.z & 0x20000000u) != 0u ? 0x1000u : 0u); }
bool lowhid(float iz, uint id, float o) {
  if ((id & 0xFFFu) != 4092u || o <= 0) return false;
  uint lo = asuint(o) & 0xFFFu;
  float g = lo == 4093u ? 0.0244140625 : lo == 4091u ? 0.00048828125 : -1.0;
  float k = iz * (asfloat(cfg.z) - g);
  return g >= 0 && k < 0.999 && iz / (1.0 - k) < o;
}
bool ohid(P i, float o) {
  float iz = i.p.z * 64.0, k = iz * asfloat(cfg.z);
  uint id = (i.a.z >> 16) & 0x1FFFu, oi = asuint(o) & 0x1FFFu;
  if (lowhid(iz, id, o)) return true;
  if (o > 0 && k < 0.999 && iz / (1.0 - k) < o &&
      (SAME(oi, id) || ((oi & 0x1000u) != 0u && (i.a.z & 0x20000000u) != 0u) ||
       (oi != 0u && oi != 4089u && (i.a.z & 0x80000000u) != 0u))) {
    float kf = iz * (asfloat(cfg.z) + ex.w);
    if (SAME(oi, id) || (i.a.z & 0x40000000u) == 0u || (kf < 0.999 && iz / (1.0 - kf) < o)) return true;
  }
  return false;
}
OT ps_to(P i) { OT t = ps_test(i); if (ohid(i, OZL(i.p.xy))) discard; return t; }
float ps_ow(P i, out float d : SV_Depth) : SV_Target0 {
  OT t = ps_test(i); d = t.d;
  float iz = i.p.z * 64.0, k = iz * OZK(i);
  return asfloat((asuint(k >= 0.99 ? 1e29 : iz / (1.0 - k)) & ~0x1FFFu) | OZID(i));
}
float ps_oc(P i, out float d : SV_Depth) : SV_Target0 { OT t = ps_test(i); d = t.d; return 0; }
float ps_och(P i, out float d : SV_Depth) : SV_Target0 { O o = shade(i); d = 0.999; return 0; }
float rzb(P i) { return (i.zn > 0 ? i.zn : i.p.z) * 64.0 - max(abs(ddx(i.p.z)), abs(ddy(i.p.z))) * ex.y; }
float zlim(P i) { return exp2(float((i.a.z >> 16) & 0x1FFFu) / 512.0 - 6.0); }
bool rhid(P i) {
  float o = OZL(i.p.xy), k = 1.0 + o * ex.x;
  if (o <= 0 || (asuint(o) & 0x1FFFu) == 0u || k <= 0.001) return false;
  float ot = o / k;
  return ot >= rzb(i) && (ex.z == 0.0 || ot <= zlim(i));
}
float rmark(P i) {
  float rz = cfg.y == 3u ? zlim(i) : rzb(i), k = 1.0 - rz * ex.x;
  return asfloat(asuint(rz <= 0 ? 0.0 : k <= 0.001 ? 1e29 : rz / k) & ~0x1FFFu);
}
float ps_om(P i, out float d : SV_Depth) : SV_Target0 { OT t = ps_test(i); d = t.d; return rmark(i); }
float ps_omh(P i, out float d : SV_Depth) : SV_Target0 { O o = shade(i); d = 0.999; return rmark(i); }
OT ps_rt(P i) { if (rhid(i)) discard; return ps_test(i); }
OT ps_rh(P i) { if (rhid(i)) discard; return ps_h(i); }
float4 ps_r(P i) : SV_Target0 { if (rhid(i)) discard; return OUT(shade(i)); }
/* early-Z depth check (gpu_d3d11.c RUGRATS_EARLYZ): the room depth pass stores S / (1 + 64 S k), testers compare
   their plain depth (no SV_Depth) */
float ps_pw(P i) : SV_Depth {
  float zb = max(i.p.z - max(abs(ddx(i.p.z)), abs(ddy(i.p.z))) * ex.y / 64.0, 0.0);
  O o = shade(i);
  return zb / (1.0 + 64.0 * zb * asfloat(cfg.z));
}
float4 ps_toe(P i) : SV_Target0 { O t = shade(i); if (ohid(i, OZL(i.p.xy))) discard; return OUT(t); }
float ps_owe(P i) : SV_Target0 {
  O t = shade(i); float iz = i.p.z * 64.0, k = iz * OZK(i);
  return asfloat((asuint(k >= 0.99 ? 1e29 : iz / (1.0 - k)) & ~0x1FFFu) | OZID(i));
}
float ps_oce(P i) : SV_Target0 { O t = shade(i); return 0; }
float ps_ome(P i) : SV_Target0 { O t = shade(i); return rmark(i); }

/* one triangle texel at texel position q, exactly as the centre lookup in shade; for the anisotropic taps */
uint TX(float2 q, uint tp, uint lim, uint ca, uint depth) {
  int u = clamp(int(floor(q.x + rt.w)), int(lim & 255u), int((lim >> 16) & 255u));
  int v = clamp(int(floor(q.y + rt.w)), int((lim >> 8) & 255u), int(lim >> 24));
  int twmx = int((tp >> 8) & 31u), twmy = int((tp >> 13) & 31u), twox = int((tp >> 18) & 31u), twoy = int((tp >> 23) & 31u);
  u = ((u & ~(twmx * 8)) | ((twox & twmx) * 8)) & 255;
  v = ((v & ~(twmy * 8)) | ((twoy & twmy) * 8)) & 255;
  int tpx = int(tp & 15u) * 64, tpy = int((tp >> 4) & 1u) * 256, cx = int(ca & 0xFFFFu), cy = int(ca >> 16);
  uint t;
  if (depth == 0u) { uint w = V(tpx + (u >> 2), tpy + v); t = V(cx + int((w >> ((u & 3) * 4)) & 15u), cy); }
  else if (depth == 1u) { uint w = V(tpx + (u >> 1), tpy + v); t = V(cx + int((w >> ((u & 1) * 8)) & 255u), cy); }
  else t = V(tpx + u, tpy + v);
  return t;
}
O shade(P i) {
  O o; o.f = float4(0, 0, 0, 0);
  uint fl = i.a.z;
  float2 tt = i.tw.xy / i.tw.z;
  /* anisotropic filtering (cf2.x taps max), as gpu_d3d11.c */
  float2 gx = ddx(tt), gy = ddy(tt); float lx = dot(gx, gx), ly = dot(gy, gy);
  float2 ax = lx >= ly ? gx : gy;
  uint an = cf2.x > 1u ? min(cf2.x, uint(max(ceil(sqrt(max(lx, ly)) - 0.05), 1.0))) : 1u;
  float3 tav = float3(0, 0, 0); bool av = false;
  int2 np = int2(uint2(i.p.xy) / cfg.x);
  uint kind = (fl >> 12) & 3u;
  if (kind == 1u) { o.c = C15(i.a.x); return o; }
  if (kind == 2u) { o.c = C15(V(np.x, np.y)); return o; }
  bool semi = (fl & 16u) != 0;
  int r = int(floor(i.c.r + 0.5)), g = int(floor(i.c.g + 0.5)), b = int(floor(i.c.b + 0.5));
  int d = (fl & 128u) != 0 ? DT[(np.y & 3) * 4 + (np.x & 3)] : 0;
  uint px;
  float3 fc = i.c.rgb;
  bool rep = i.r.x != 0u; float4 rc = float4(0, 0, 0, 0);   /* texture pack replacement (texpack.c) */
  if ((fl & 4u) != 0) {
    int u, v; uint lim = i.a.w; float fu, fv;   /* fu, fv: position inside the texel (0..1), replacements only */
    if ((fl & 512u) != 0) {
      int ou = int(floor(tt.x + 0.25 * rt.z)), ov = int(floor(tt.y + 0.25 * rt.z));
      u = int(lim & 255u) + ((fl & 1024u) != 0 ? -ou : ou);
      v = int((lim >> 8) & 255u) + ((fl & 2048u) != 0 ? -ov : ov);
      fu = saturate(tt.x - float(ou) + 0.5 * rt.z); fv = saturate(tt.y - float(ov) + 0.5 * rt.z);
      if ((fl & 1024u) != 0) fu = 1.0 - fu;
      if ((fl & 2048u) != 0) fv = 1.0 - fv;
    } else {
      u = clamp(int(floor(tt.x + rt.w)), int(lim & 255u), int((lim >> 16) & 255u));
      v = clamp(int(floor(tt.y + rt.w)), int((lim >> 8) & 255u), int(lim >> 24));
      fu = frac(tt.x + rt.w); fv = frac(tt.y + rt.w);
    }
    uint tp = i.a.y;
    int twmx = int((tp >> 8) & 31u), twmy = int((tp >> 13) & 31u), twox = int((tp >> 18) & 31u), twoy = int((tp >> 23) & 31u);
    u = ((u & ~(twmx * 8)) | ((twox & twmx) * 8)) & 255;
    v = ((v & ~(twmy * 8)) | ((twoy & twmy) * 8)) & 255;
    int tpx = int(tp & 15u) * 64, tpy = int((tp >> 4) & 1u) * 256;
    int cx = int(i.a.x & 0xFFFFu), cy = int(i.a.x >> 16);
    uint depth = fl & 3u, t;
    if (depth == 0u) { uint w = V(tpx + (u >> 2), tpy + v); t = V(cx + int((w >> ((u & 3) * 4)) & 15u), cy); }
    else if (depth == 1u) { uint w = V(tpx + (u >> 1), tpy + v); t = V(cx + int((w >> ((u & 1) * 8)) & 255u), cy); }
    else t = V(tpx + u, tpy + v);
    /* replacement: the texel position inside the block -> the same spot of its picture in the atlas (gpu_d3d11.c) */
    if (rep) {
      uint id = i.r.x & 0xFFFFu; float kk = depth == 0u ? 4.0 : depth == 1u ? 2.0 : 1.0;
      float rx = float(i.r.y & 1023u), ry = float((i.r.y >> 10) & 511u), rh = float((i.r.y >> 19) & 1023u), rw = float(i.r.x >> 16);
      float2 n = float2((float(tpx) + (float(u) + fu) / kk - rx) / rw, (float(tpy + v) + fv - ry) / rh);
      float4 ra = rb[id * 2u], rq = rb[id * 2u + 1u];
      float2 uv = clamp(ra.xy + saturate(n) * ra.zw, ra.xy + rq.yz, ra.xy + ra.zw - rq.yz);
      rc = ta.SampleLevel(tsl, float3(uv, rq.x), 0);
      if (rc.a < 0.5) discard;
    } else if (t == 0u) discard;
    else if (an > 1u && (fl & 512u) == 0u) {
      float3 acc = float3(0, 0, 0); float n = 0;
      [loop] for (uint k = 0; k < an; k++) {
        uint s = TX(tt + ax * ((float(k) + 0.5) / float(an) - 0.5), tp, lim, i.a.x, depth);
        if (s != 0u) { acc += float3(float(s & 31u), float((s >> 5) & 31u), float((s >> 10) & 31u)); n += 1; }
      }
      if (n > 0) {
        tav = acc / n; av = true;
        t = (t & 0x8000u) | uint(tav.r + 0.5) | (uint(tav.g + 0.5) << 5) | (uint(tav.b + 0.5) << 10);
      }
      if (cf2.y != 0u) { t = (t & 0x8000u) | 31u; tav = float3(31, 0, 0); av = true; }
    }
    semi = semi && (t & 0x8000u) != 0;
    if ((fl & 8u) != 0) px = t;
    else {
      int R = clamp((((int(t & 31u) << 3) * r) >> 7) + d, 0, 255);
      int G = clamp((((int((t >> 5) & 31u) << 3) * g) >> 7) + d, 0, 255);
      int B = clamp((((int((t >> 10) & 31u) << 3) * b) >> 7) + d, 0, 255);
      px = uint(R >> 3) | (uint(G >> 3) << 5) | (uint(B >> 3) << 10) | (t & 0x8000u);
      fc = (av ? tav : float3(float(t & 31u), float((t >> 5) & 31u), float((t >> 10) & 31u))) * i.c.rgb * (8.0 / 128.0);
    }
  } else {
    r = clamp(r + d, 0, 255); g = clamp(g + d, 0, 255); b = clamp(b + d, 0, 255);
    px = uint(r >> 3) | (uint(g >> 3) << 5) | (uint(b >> 3) << 10);
  }
  if ((fl & 256u) != 0) px |= 0x8000u;
  if (cfg.y == 1u && semi) discard;
  if (cfg.y == 2u && !semi) discard;
  o.c = C15(px);
  if (rep) { float3 c8 = rc.rgb * 255.0; o.c.rgb = saturate(((fl & 8u) != 0 ? c8 : c8 * i.c.rgb / 128.0) / 248.0); }
  else if ((fl & 16384u) != 0 && (fl & 8u) == 0) o.c.rgb = saturate(fc / 248.0);
  if (cfg.y == 0u && semi) {
    uint m = (fl >> 5) & 3u;
    if (m == 0u) { o.c.rgb *= 0.5; o.f = float4(0.5, 0.5, 0.5, 0.5); }
    else if (m == 3u) { o.c.rgb *= 0.25; o.f = float4(1, 1, 1, 1); }
    else o.f = float4(1, 1, 1, 1);
  }
  return o;
}
#endif /* RES */
#endif /* PRES / OCC */
