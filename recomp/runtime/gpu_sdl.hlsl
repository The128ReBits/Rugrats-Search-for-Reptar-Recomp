/* SDL_GPU renderer shaders (gpu_sdl.c). build.py compiles this file with dxc (Vulkan SDK) to SPIR-V, one entry point
   per shader (-D VS for vs_main), into gpu_sdl_spv.h in the build folder. Ported from hw_src in gpu_d3d11.c; keep the
   two in step. Differences:
   - native VRAM is a read-only storage buffer (two 16-bit pixels per uint), not an R16_UINT texture;
   - SDL_GPU has no dual-source blending: the blend factor of a semi-transparent pixel goes out in alpha (cf3.x = 1,
     colour draw, alpha not written) and the mask bit is written by a second draw (cf3.x = 0, alpha only), gpu_sdl.c;
   - not yet: object depth (oz: ps_to, ps_ow, ...), room over object, early-Z, MSAA, texture packs.
   Resource sets as SDL_GPU wants them for SPIR-V: vertex uniforms set 1, fragment storage buffers set 2, fragment
   uniforms set 3. */
#define HP 0.5
#ifdef VS
#define CSET 1
#else
#define CSET 3
#endif
/* rt: 2/W, 2/H, 1/s, 0.5/s; cfg: s, pass, depth gap k, objsort k; ex: room-obj k, slope, span, floor k;
   cf2.x: anisotropic taps (1 = off), cf2.y: show taps, cf2.z: prop sort, cf2.w: posed k; cf3.x: alpha = blend factor */
[[vk::binding(0, CSET)]] cbuffer C { float4 rt; uint4 cfg; float4 ex; uint4 cf2; uint4 cf3; };
struct VI { [[vk::location(0)]] float2 p : POS; [[vk::location(1)]] float3 c : COLOR0; [[vk::location(2)]] float2 t : TEXCOORD0;
            [[vk::location(3)]] uint4 a : ATTR0; [[vk::location(4)]] float z : DEPTH0; [[vk::location(5)]] float zn : DEPTH1;
            [[vk::location(6)]] float pw : DEPTH2; [[vk::location(7)]] uint2 r : ATTR1; };
struct P { float4 p : SV_Position; [[vk::location(0)]] noperspective float3 c : COLOR0; [[vk::location(1)]] noperspective float3 tw : TEXCOORD0;
           [[vk::location(2)]] nointerpolation uint4 a : ATTR0; [[vk::location(3)]] noperspective float zn : DEPTH1;
           [[vk::location(4)]] nointerpolation uint2 r : ATTR1; };
/* +0.5: the pixel centre of hi-res pixel X lands on software coordinate X (same coverage and attributes) */
P vs_main(VI i) { P o; o.p = float4((i.p.x + HP) * rt.x - 1, 1 - (i.p.y + HP) * rt.y, i.z, 1);
  float w = i.pw > 0 ? i.pw : 1.0;
  o.c = i.c; o.tw = float3(i.t * w, w); o.a = i.a; o.zn = i.zn; o.r = i.r; return o; }

[[vk::binding(0, 2)]] StructuredBuffer<uint> vr;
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
  if ((fl & 4u) != 0) {
    int u, v; uint lim = i.a.w;
    if ((fl & 512u) != 0) {
      int ou = int(floor(tt.x + 0.25 * rt.z)), ov = int(floor(tt.y + 0.25 * rt.z));
      u = int(lim & 255u) + ((fl & 1024u) != 0 ? -ou : ou);
      v = int((lim >> 8) & 255u) + ((fl & 2048u) != 0 ? -ov : ov);
    } else {
      u = clamp(int(floor(tt.x + rt.w)), int(lim & 255u), int((lim >> 16) & 255u));
      v = clamp(int(floor(tt.y + rt.w)), int((lim >> 8) & 255u), int(lim >> 24));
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
    if (t == 0u) discard;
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
  if ((fl & 16384u) != 0 && (fl & 8u) == 0) o.c.rgb = saturate(fc / 248.0);
  if (cfg.y == 0u && semi) {
    uint m = (fl >> 5) & 3u;
    if (m == 0u) { o.c.rgb *= 0.5; o.f = float4(0.5, 0.5, 0.5, 0.5); }
    else if (m == 3u) { o.c.rgb *= 0.25; o.f = float4(1, 1, 1, 1); }
    else o.f = float4(1, 1, 1, 1);
  }
  return o;
}
