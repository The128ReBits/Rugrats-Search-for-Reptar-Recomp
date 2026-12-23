/* Light over the finished picture: ambient occlusion, bounced light, contact shadows, floor reflections, glow,
   drawn outlines and depth of field. All of it is optional (hw.h opt, [video] in the ini) and happens at present time
   on a copy, so the game's own picture never changes: with everything off the frame is the console's.

   Depth: iz = 4096 / camera z of the nearer of the room and the object at a pixel (IZ). 1/z is linear on the screen for
   any flat face, so two differences give a face's normal exactly. 2D drawn over the 3D has depth 1.0 (iz -1) and is left
   alone; 0 = nothing was drawn there (sky).

   ps_z      iz + "is it the room" and the picture in linear light, at 3 to 5 times the PS1's resolution
   ps_light  bounced light (rgb) and how much light is left (a): horizon-based occlusion and contact shadows
   ps_mirror what a floor reflects (rgb) and how much (a)
   ps_down / ps_up   the glow: bright parts, halved over and over, then added back up
   ps_put    the shown region with all of it, at full resolution
   ps_focus / ps_dof depth of field: a slowly moving focus (one pixel), then the blur
   The low passes use a 4 x 4 noise pattern; ps_put averages exactly 4 x 4 of their pixels (of similar depth). */
#include "plat.h"
#ifdef PLAT_D3D11
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "gpu_d3d11.h"
#include "light_d3d11.h"
#include "present_d3d11.h"

void rt_logf(const char *fmt, ...);
void gte_proj_params(double *ox, double *oy, double *h, double *w);

static const char src[] =
    "cbuffer L : register(b0) {\n"
    "  float4 k;\n"    /* room gap, object gap, focal length x / y in low pixels */
    "  float4 c;\n"    /* centre of the view in low pixels, occlusion radius (camera units), longest radius (low pixels) */
    "  float4 st;\n"   /* strengths: occlusion, bounced light, contact shadows, reflections */
    "  float4 e;\n"    /* outlines, depth of field, glow, contrast of the occlusion */
    "  int4 r;\n"      /* region x, y, picture pixels per low pixel, outline width */
    "  int4 q; };\n"   /* directions, steps, low width, low height */
    "Texture2D<float4> pic : register(t0);\n"
    "#ifdef MS\n"
    "Texture2DMS<float> dz : register(t1); Texture2DMS<float> oz : register(t2);\n"
    "#define LD(t, p) t.Load(p, 0)\n"
    "#else\n"
    "Texture2D<float> dz : register(t1); Texture2D<float> oz : register(t2);\n"
    "#define LD(t, p) t.Load(int3(p, 0))\n"
    "#endif\n"
    "Texture2D<float2> zt : register(t3); Texture2D<float4> ct : register(t4); Texture2D<float4> lt : register(t5);\n"
    "Texture2D<float4> mt : register(t6); Texture2D<float4> gt : register(t7); SamplerState sm : register(s0);\n"
    "struct V { float4 p : SV_Position; float2 t : TEXCOORD0; };\n"
    "V vs_full(uint id : SV_VertexID) {\n"
    "  V o; o.t = float2((id << 1) & 2, id & 2); o.p = float4(o.t * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float2 IZ2(int2 p) {\n"
    "  float d = LD(dz, p), o = LD(oz, p);\n"
    "  if (d > 0.998) return float2(-1, 0);\n"
    "  d = 64.0 * d / max(1.0 - 64.0 * d * k.x, 0.001); o = o / (1.0 + o * k.y);\n"
    "  return float2(max(d, o), d >= o ? 1.0 : 0.0); }\n"
    "float IZ(int2 p) { return IZ2(p).x; }\n"
    "float3 lin(float3 x) { return pow(max(x, 0.0), 2.2); }\n"
    "float3 gam(float3 x) { return pow(max(x, 0.0), 1.0 / 2.2); }\n"

    "struct Z { float2 z : SV_Target0; float4 c : SV_Target1; };\n"
    "Z ps_z(V i) {\n"
    "  Z o; int2 p = r.xy + int2(i.p.xy) * r.z + r.z / 2, j = max(r.z / 3, 0);\n"
    "  o.z = IZ2(p);\n"
    "  o.c = float4(lin(pic.Load(int3(p + int2(j.x, 0), 0)).rgb) + lin(pic.Load(int3(p - int2(j.x, 0), 0)).rgb) +\n"
    "               lin(pic.Load(int3(p + int2(0, j.x), 0)).rgb) + lin(pic.Load(int3(p - int2(0, j.x), 0)).rgb), 4) * 0.25;\n"
    "  if (o.z.x < 0) o.c.rgb = 0;\n"   /* 2D neither glows nor lights anything */
    "  return o; }\n"

    /* camera space: x right, y down, z forward */
    "float3 pos(float2 p, float iz) { float z = 4096.0 / iz; return float3((p - c.xy) / k.zw * z, z); }\n"
    "float2 scr(float3 P) { return P.xy / P.z * k.zw + c.xy; }\n"
    "float dif(float a, float m, float b) {\n"   /* the smaller of the two sides' slopes: the one that stays on the face */
    "  float u = m - a, v = b - m; if (a <= 0) return b <= 0 ? 0 : v; if (b <= 0) return u; return abs(u) < abs(v) ? u : v; }\n"
    "float3 nrm(int2 p, float z0) {\n"
    "  float gx = dif(zt.Load(int3(p - int2(2, 0), 0)).x, z0, zt.Load(int3(p + int2(2, 0), 0)).x) * 0.5;\n"
    "  float gy = dif(zt.Load(int3(p - int2(0, 2), 0)).x, z0, zt.Load(int3(p + int2(0, 2), 0)).x) * 0.5;\n"
    "  float2 d = float2(p) + 0.5 - c.xy;\n"
    "  float3 n = float3(gx * k.z, gy * k.w, z0 - gx * d.x - gy * d.y);\n"
    "  return -n / max(length(n), 1e-6); }\n"
    "float noise(int2 p) { int n = (p.x & 3) * 4 + (p.y & 3); return (float((n * 7) & 15) + 0.5) / 16.0; }\n"

    "float4 ps_light(V i) : SV_Target {\n"
    "  int2 p = int2(i.p.xy); float z0 = zt.Load(int3(p, 0)).x;\n"
    "  if (z0 <= 0) return float4(0, 0, 0, 1);\n"
    "  float3 P = pos(float2(p) + 0.5, z0), v = -normalize(P), n = nrm(p, z0), gi = 0;\n"
    "  float ns = noise(p), vis = 1, ppu = z0 / 4096.0, bias = 1.0 + P.z * 0.002;\n"
    "  if (st.x > 0) {\n"
    /* how far the sky opens between the two horizons of a slice: exactly half a turn on a flat face at any angle, less in
       a hollow. No normal is needed (objects' depth keeps 10 bits, too coarse for small distances) */
    "    float R = min(c.z, c.w / (k.w * ppu)), sum = 0; float2 rp = k.zw * ppu * R;\n"
    "    [loop] for (int a = 0; a < q.x; a++) {\n"
    "      float s, t; sincos((float(a) + ns) * 3.14159265 / float(q.x), s, t); float2 h = -1;\n"
    "      [loop] for (int b = 0; b < q.y; b++) {\n"
    "        float f = (float(b) + frac(ns * 5.0 + float(a) * 0.618)) / float(q.y); f *= f;\n"
    "        int2 o = int2(round(float2(t, s) * max(rp * f, float(b) + 1.0)));\n"
    "        float2 z = float2(zt.Load(int3(p + o, 0)).x, zt.Load(int3(p - o, 0)).x);\n"
    "        [unroll] for (int u = 0; u < 2; u++) if (z[u] > 0) {\n"
    "          float3 D = pos(float2(u ? p - o : p + o) + 0.5, 4096.0 / (4096.0 / z[u] + bias)) - P; float l = length(D);\n"
    "          h[u] = max(h[u], lerp(-1.0, dot(D, v) / max(l, 0.001), saturate(1.5 - 1.5 * l / R)));\n"
    "        }\n"
    "      }\n"
    "      float w = acos(clamp(h.x, -1.0, 1.0)) + acos(clamp(h.y, -1.0, 1.0));\n"
    "      sum += w >= 3.14159265 ? 1.0 : 0.5 - 0.5 * cos(w);\n"
    "    }\n"
    "    vis = lerp(1.0, pow(saturate(sum / float(q.x)), e.w), st.x * saturate(rp.y * 0.5 - 0.5));\n"
    "  }\n"
    "  if (st.z > 0) {\n"                      /* a lamp above and a bit behind the camera */
    "    const float3 L = float3(0.31, -0.86, -0.40); const float len = 230.0; float f = saturate(dot(n, L) * 3.0), s = 0;\n"
    "    if (f > 0) [loop] for (int a = 0; a < 14; a++) {\n"
    "      float t = (float(a) + ns) / 14.0; t = t * t * 0.96 + 0.04; float3 Q = P + L * (t * len) + n * bias * 2.0;\n"
    "      if (Q.z < 16.0) break;\n"
    "      int2 o = int2(scr(Q)); if (o.x < 0 || o.y < 0 || o.x >= q.z || o.y >= q.w) break;\n"
    "      float z = zt.Load(int3(o, 0)).x; if (z <= 0) continue;\n"
    "      float d = Q.z - 4096.0 / z; if (d > bias * 2.5 && d < 110.0) s = max(s, 1.0 - t * t);\n"
    "    }\n"
    "    vis *= 1.0 - st.z * s * f;\n"
    "  }\n"
    "  if (st.y > 0) {\n"
    "    const float R = 640.0; float2 rp = k.zw * ppu * R; rp *= min(1.0, c.w * 2.0 / rp.y); const int N = q.x * q.y;\n"
    "    [loop] for (int a = 0; a < N; a++) {\n"
    "      float f = sqrt((float(a) + ns) / float(N)), s, t; sincos(float(a) * 2.399963 + ns * 6.2831853, s, t);\n"
    "      int2 o = p + int2(round(float2(t, s) * rp * f)); if (o.x < 0 || o.y < 0 || o.x >= q.z || o.y >= q.w) continue;\n"
    "      float z = zt.Load(int3(o, 0)).x; if (z <= 0) continue;\n"
    "      float3 D = pos(float2(o) + 0.5, z) - P; float l = length(D) + 0.001, w = saturate(1.0 - l / R);\n"
    "      gi += ct.Load(int3(o, 0)).rgb * saturate(dot(n, D) / l * 1.15 - 0.15) * w * w;\n"
    "    }\n"
    "    gi *= st.y * 9.0 / float(N);\n"
    "  }\n"
    "  return float4(gi, vis); }\n"

    "float4 ps_mirror(V i) : SV_Target {\n"
    "  int2 p = int2(i.p.xy); float2 zz = zt.Load(int3(p, 0)); float z0 = zz.x;\n"
    "  if (z0 <= 0 || zz.y < 0.5) return 0;\n"
    "  float3 P = pos(float2(p) + 0.5, z0), d = normalize(P), n = nrm(p, z0);\n"
    "  float flo = smoothstep(0.62, 0.80, -n.y) * saturate(1.0 - abs(n.x) * 6.0); if (flo <= 0) return 0;\n"
    "  float3 fc = ct.Load(int3(p, 0)).rgb; flo *= 1.0 - 0.88 * saturate((fc.g - max(fc.r, fc.b)) / max(fc.g, 0.02) * 4.0 - 0.6);\n"   /* grass is not wet */
    "  float3 R = reflect(d, n), Q = P; float ns = noise(p), t = 0, last = 0, hit = 0;\n"
    "  if (R.z < -0.3) return 0;\n"
    "  [loop] for (int a = 0; a < 28; a++) {\n"
    "    last = t; t = 1800.0 * pow((float(a) + 0.4 + ns) / 28.0, 1.8);\n"
    "    Q = P + R * t; if (Q.z < 16.0) break;\n"
    "    float2 o = scr(Q); if (o.x < 0 || o.y < 0 || o.x >= q.z || o.y >= q.w) break;\n"
    "    float z = zt.Load(int3(int2(o), 0)).x; if (z <= 0) continue;\n"
    "    float g = Q.z - 4096.0 / z;\n"
    "    if (g > 2.0 + P.z * 0.004 && g < 60.0 + (t - last) * 1.5) { hit = 1; break; }\n"
    "  }\n"
    "  if (hit < 0.5) return 0;\n"
    "  [unroll] for (int b = 0; b < 5; b++) {\n"
    "    float m = 0.5 * (last + t); Q = P + R * m; float z = zt.Load(int3(int2(scr(Q)), 0)).x;\n"
    "    if (z > 0 && Q.z > 4096.0 / z) t = m; else last = m; }\n"
    "  float2 o = scr(P + R * t), b2 = saturate(min(o, float2(q.zw) - o) / (0.08 * float(q.w)));\n"
    "  float fr = 1.0 - saturate(dot(-d, n)); fr = 0.35 + 0.65 * fr * fr;\n"
    "  float3 rc = ct.Load(int3(int2(o), 0)).rgb;\n"   /* a floor in the dark shows no bright sliver of what is far above it */
    "  rc *= min(1.0, (max(fc.r, max(fc.g, fc.b)) * 3.0 + 0.08) / max(max(rc.r, max(rc.g, rc.b)), 0.01));\n"
    "  return float4(rc, st.w * fr * flo * b2.x * b2.y * saturate(1.5 - t / 1200.0)); }\n"

    "float4 ps_down(V i) : SV_Target {\n"     /* e.z > 0 on the first step: keep the bright parts */
    "  uint w, h; gt.GetDimensions(w, h); float2 d = 0.75 / float2(w, h);\n"
    "  float3 x = (gt.SampleLevel(sm, i.t + d, 0).rgb + gt.SampleLevel(sm, i.t - d, 0).rgb +\n"
    "              gt.SampleLevel(sm, i.t + float2(d.x, -d.y), 0).rgb + gt.SampleLevel(sm, i.t + float2(-d.x, d.y), 0).rgb) * 0.25;\n"
    "  if (e.z > 0) { float m = max(x.r, max(x.g, x.b)), s = clamp(m - 0.50, 0.0, 0.4); x *= max(s * s, m - 0.75) / max(m, 0.001); }\n"
    "  return float4(x, 1); }\n"
    "float4 ps_up(V i) : SV_Target {\n"
    "  uint w, h; gt.GetDimensions(w, h); float2 d = 1.0 / float2(w, h); float3 x = 0;\n"
    "  [unroll] for (int a = -1; a <= 1; a++) [unroll] for (int b = -1; b <= 1; b++)\n"
    "    x += gt.SampleLevel(sm, i.t + d * float2(a, b), 0).rgb * (a ? 1.0 : 2.0) * (b ? 1.0 : 2.0);\n"
    "  return float4(x / 16.0, 1); }\n"

    "float4 ps_put(V i) : SV_Target {\n"
    "  int2 p = int2(i.p.xy); float4 col = pic.Load(int3(r.xy + p, 0)); float z0 = IZ(r.xy + p);\n"
    "  if (z0 < 0) return col;\n"
    "  float3 x = col.rgb;\n"
    "  if (z0 > 0) {\n"
    "    float4 l = 0, m = 0; float w = 0;\n"
    "    float2 g = i.p.xy / float(r.z) - 2.0, f = frac(g); int2 o = int2(floor(g));\n"
    "    [loop] for (int b = 0; b < 5; b++) [loop] for (int a = 0; a < 5; a++) {\n"
    "      int3 s = int3(clamp(o + int2(a, b), 0, q.zw - 1), 0); float z = zt.Load(s).x;\n"
    "      float u = (a == 0 ? 1.0 - f.x : a == 4 ? f.x : 1.0) * (b == 0 ? 1.0 - f.y : b == 4 ? f.y : 1.0);\n"
    "      u *= z > 0 ? saturate(1.2 - abs(z / z0 - 1.0) * 16.0) : 0.0;\n"
    "      l += lt.Load(s) * u; m += mt.Load(s) * float4(mt.Load(s).aaa, 1) * u; w += u;\n"
    "    }\n"
    "    if (w > 0.001) {\n"
    "      l /= w; m /= w; float3 y = lin(x);\n"
    "      float3 A = 2.0404 * y - 0.3324, B = -4.7951 * y + 0.6417, C = 2.7552 * y + 0.6903;\n"   /* light bounces inside a hollow */
    "      float3 vis = max(l.aaa, ((l.a * A + B) * l.a + C) * l.a);\n"                             /* too: its shadow takes its colour */
    "      x = gam(lin(x * vis) + y * l.rgb * (1.0 - y));\n"
    "      if (m.a > 0.0) x = gam(lin(x) * (1.0 - m.a) + m.rgb);\n"
    "    }\n"
    "    if (e.x > 0) {\n"
    "      float2 s = 0; [unroll] for (int a = 0; a < 2; a++) {\n"
    "        int2 d = a ? int2(0, r.w) : int2(r.w, 0); float2 u = float2(IZ(r.xy + min(p + d, (q.zw - 1) * r.z)), IZ(r.xy + max(p - d, 0)));\n"
    "        if (u.x < 0) u.x = z0; if (u.y < 0) u.y = z0;\n"
    "        s[a] = 1.0 - 0.5 * (u.x + u.y) / z0; }\n"
    "      x *= 1.0 - e.x * smoothstep(0.012, 0.035, max(s.x, s.y)); }\n"
    "  }\n"
    "  if (e.z > 0) x = 1.0 - (1.0 - saturate(x)) * (1.0 - saturate(gam(gt.SampleLevel(sm, i.t, 0).rgb * e.z)));\n"
    "  return float4(x, col.a); }\n"

    "float4 ps_focus(V i) : SV_Target {\n"    /* what stands around the middle of the view, a bit below it */
    "  float s = 0, w = 0; [unroll] for (int b = 0; b < 4; b++) [unroll] for (int a = 0; a < 5; a++) {\n"
    "    float z = zt.Load(int3(int2(float2(q.zw) * float2(0.42 + 0.04 * a, 0.48 + 0.06 * b)), 0)).x; if (z > 0) { s += z * z; w += z; } }\n"
    "  return float4(w > 0 ? s / w : 0, 0, 0, w > 0 ? 0.06 : 0); }\n"
    "float coc(float z, float f) { return z < 0 || f <= 0 ? 0 : saturate((1.0 - z / f) * 1.6 - 0.45); }\n"
    "float4 ps_dof(V i) : SV_Target {\n"
    "  int2 p = int2(i.p.xy); float4 col = pic.Load(int3(p, 0)); float f = zt.Load(int3(0, 0, 0)).x, m = coc(IZ(r.xy + p), f);\n"
    "  if (m <= 0) return col;\n"
    "  uint w, h; pic.GetDimensions(w, h); float R = m * e.y * float(h); float4 s = float4(lin(col.rgb), 1); s.rgb *= s.a;\n"
    "  [loop] for (int a = 0; a < 40; a++) {\n"
    "    float t = sqrt((float(a) + 0.5) / 40.0) * R; float2 o; sincos(float(a) * 2.399963, o.y, o.x);\n"
    "    int2 g = clamp(p + int2(round(o * t)), 0, int2(w, h) - 1); float u = coc(IZ(r.xy + g), f);\n"
    "    u = saturate(u * e.y * float(h) - t + 1.5); s += float4(lin(pic.Load(int3(g, 0)).rgb), 1) * u; }\n"
    "  return float4(gam(s.rgb / s.a), col.a); }\n";

enum { P_Z, P_LIGHT, P_MIRROR, P_DOWN, P_UP, P_PUT, P_FOCUS, P_DOF, P_N };
static const char *const entry[P_N] = { "ps_z", "ps_light", "ps_mirror", "ps_down", "ps_up", "ps_put", "ps_focus", "ps_dof" };

typedef struct { ID3D11Texture2D *t; ID3D11RenderTargetView *rv; ID3D11ShaderResourceView *sv; int w, h; } Pic;
#define GLOW 5
static Pic zbuf, cbuf, lbuf, mbuf, glow[GLOW], out, out2, focus;
static Pic *const pics[] = { &zbuf, &cbuf, &lbuf, &mbuf, &glow[0], &glow[1], &glow[2], &glow[3], &glow[4], &out, &out2, &focus };
static ID3D11Texture2D *shown;

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static ID3D11PixelShader *ps[2][P_N];   /* [several samples] */
static ID3D11VertexShader *vs;
static ID3D11Buffer *cb;
static ID3D11SamplerState *samp;
static ID3D11BlendState *add, *slow;
static ID3D11DepthStencilState *nodepth;

static void rel(void *p) {
    void **v = p;
    if (*v) { IUnknown_Release((IUnknown *)*v); *v = NULL; }
}
static void drop(Pic *p) { rel(&p->rv); rel(&p->sv); rel(&p->t); p->w = p->h = 0; }
void light_free(void) {
    for (size_t i = 0; i < sizeof pics / sizeof *pics; i++) drop(pics[i]);
    shown = NULL;
}
ID3D11Texture2D *light_picture(void) { return shown; }

static ID3DBlob *build(const char *name, const char *target, int ms) {
    static const D3D_SHADER_MACRO def[] = { { "MS", "1" }, { NULL, NULL } };
    pD3DCompile comp = (pD3DCompile)d3d_compiler();
    ID3DBlob *b = NULL, *err = NULL;
    if (comp) comp(src, sizeof src - 1, "light", ms ? def : NULL, NULL, name, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err);
    if (err) {
        if (!b) rt_logf("light: %s: %s\n", name, (const char *)ID3D10Blob_GetBufferPointer(err));
        ID3D10Blob_Release(err);
    }
    return b;
}

/* a pass's shader, compiled when an option first needs it */
static ID3D11PixelShader *shader(int ms, int k) {
    static char tried[2][P_N];
    if (!tried[ms][k]) {
        tried[ms][k] = 1;
        ID3DBlob *b = build(entry[k], "ps_4_1", ms);
        if (b) {
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps[ms][k]);
            ID3D10Blob_Release(b);
        }
    }
    return ps[ms][k];
}

typedef struct { float k[4], c[4], st[4], e[4]; int32_t r[4], q[4]; } Consts;

static int init(void) {
    static int state;
    if (state) return state > 0;
    state = -1;
    dev = d3d_device(); ctx = d3d_context();
    if (!dev || !ctx) { state = 0; return 0; }
    ID3DBlob *b = build("vs_full", "vs_4_1", 0);
    if (b) {
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs);
        ID3D10Blob_Release(b);
    }
    D3D11_BUFFER_DESC bd = { sizeof(Consts), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb);
    D3D11_SAMPLER_DESC s = { 0 };
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(dev, &s, &samp);
    D3D11_BLEND_DESC d = { 0 };
    d.RenderTarget[0].BlendEnable = TRUE;
    d.RenderTarget[0].SrcBlend = d.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(dev, &d, &add);
    d.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; d.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    ID3D11Device_CreateBlendState(dev, &d, &slow);
    D3D11_DEPTH_STENCIL_DESC z = { 0 };
    ID3D11Device_CreateDepthStencilState(dev, &z, &nodepth);
    if (vs && cb && samp && add && slow && nodepth) state = 1;
    else rt_logf("light: not available\n");
    return state > 0;
}

static int need(Pic *p, int w, int h, DXGI_FORMAT f) {
    if (p->t && p->w == w && p->h == h) return 1;
    drop(p);
    D3D11_TEXTURE2D_DESC d = { 0 };
    d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &p->t))) {
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)p->t, NULL, &p->rv);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)p->t, NULL, &p->sv);
    }
    if (!p->rv || !p->sv) { drop(p); return 0; }
    static const float zero[4];
    ID3D11DeviceContext_ClearRenderTargetView(ctx, p->rv, zero);
    p->w = w; p->h = h;
    return 1;
}

/* one pass over a whole target; in = textures of slots 0.. */
static void pass(ID3D11PixelShader *sh, Pic *to, Pic *to2, ID3D11ShaderResourceView *const in[8], ID3D11BlendState *blend) {
    static ID3D11ShaderResourceView *const none[8];
    ID3D11RenderTargetView *rv[2] = { to->rv, to2 ? to2->rv : NULL };
    const D3D11_VIEWPORT vp = { 0, 0, (float)to->w, (float)to->h, 0, 1 };
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 8, none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, to2 ? 2 : 1, rv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(ctx, blend, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_PSSetShader(ctx, sh, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 8, in);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 8, none);
}

ID3D11ShaderResourceView *light_view(const LightIn *in) {
    static const float ao_s[] = { 0, 0.6f, 0.9f, 1.0f }, gi_s[] = { 0, 0.75f, 1.5f, 2.7f }, sh_s[] = { 0, 0.3f, 0.5f };
    static const float re_s[] = { 0, 0.16f, 0.32f, 0.55f }, gl_s[] = { 0, 0.06f, 0.12f, 0.24f }, ed_s[] = { 0, 0.55f, 0.85f };
    static const float df_s[] = { 0, 0.0042f, 0.0084f, 0.0154f }, rad[] = { 110, 220, 360 };
    static const int dirs[] = { 2, 3, 4 }, steps[] = { 4, 5, 8 };
    const int low = opt.ao || opt.gi || opt.shadows, any = low || opt.reflect || opt.bloom || opt.outline || opt.dof;
    if (!any || opt.plain || !in->room || !in->obj || in->w <= 0 || in->h <= 0 || !init()) return NULL;
    const int ms = in->ms != 0, best = opt.light_quality >= 2, d = in->s > (best ? 5 : 3) ? (in->s + (best ? 2 : 1)) / (best ? 5 : 3) : 1;
    const int lw = (in->w + d - 1) / d, lh = (in->h + d - 1) / d;
    const DXGI_FORMAT F16 = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!shader(ms, P_PUT) || !shader(ms, P_Z) || !need(&zbuf, lw, lh, DXGI_FORMAT_R32G32_FLOAT) ||
        !need(&cbuf, lw, lh, F16) || !need(&out, in->w, in->h, DXGI_FORMAT_R8G8B8A8_UNORM)) return NULL;
    double ox, oy, fh, ws;
    gte_proj_params(&ox, &oy, &fh, &ws);
    const float px = (float)in->s / (float)d;
    const int light = low && shader(ms, P_LIGHT) && need(&lbuf, lw, lh, F16);
    const int mirror = opt.reflect && shader(ms, P_MIRROR) && need(&mbuf, lw, lh, F16);
    int gn = opt.bloom && shader(ms, P_DOWN) && shader(ms, P_UP) ? GLOW : 0;
    for (int i = 0; i < gn; i++) if (!need(&glow[i], (lw >> (i + 1)) + 1, (lh >> (i + 1)) + 1, F16)) gn = 0;
    Consts c = {
        { in->room_k, in->obj_k, (float)(fh * ws) * px, (float)fh * px },
        { (float)ox * px, (float)oy * px, rad[opt.ao_range], 0.16f * (float)lh },
        { light ? ao_s[opt.ao] : 0, light ? gi_s[opt.gi] : 0, light ? sh_s[opt.shadows] : 0, re_s[opt.reflect] },
        { ed_s[opt.outline], df_s[opt.dof], gn ? gl_s[opt.bloom] : 0, opt.ao >= 3 ? 1.7f : 1.0f },
        { in->x, in->y, d, (in->s + 1) * (opt.outline > 1 ? 2 : 1) / 3 },
        { dirs[opt.light_quality], steps[opt.light_quality], lw, lh } };
    if (c.r[3] < 1) c.r[3] = 1;
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, nodepth, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &c, 0, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &samp);

    ID3D11ShaderResourceView *t[8] = { in->pic, in->room, in->obj };
    pass(ps[ms][P_Z], &zbuf, &cbuf, t, NULL);
    t[3] = zbuf.sv; t[4] = cbuf.sv;
    if (light) pass(ps[ms][P_LIGHT], &lbuf, NULL, t, NULL);
    else if (need(&lbuf, lw, lh, F16)) { static const float full[4] = { 0, 0, 0, 1 }; ID3D11DeviceContext_ClearRenderTargetView(ctx, lbuf.rv, full); }
    if (mirror) pass(ps[ms][P_MIRROR], &mbuf, NULL, t, NULL);
    if (gn) {
        ID3D11ShaderResourceView *g[8] = { NULL };
        for (int i = 0; i < gn; i++) {
            if (i == 1) { const float keep = c.e[2]; c.e[2] = 0; ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &c, 0, 0); c.e[2] = keep; }
            g[7] = i ? glow[i - 1].sv : cbuf.sv;
            pass(ps[ms][P_DOWN], &glow[i], NULL, g, NULL);
        }
        for (int i = gn - 1; i > 0; i--) { g[7] = glow[i].sv; pass(ps[ms][P_UP], &glow[i - 1], NULL, g, add); }
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &c, 0, 0);
    }
    t[5] = lbuf.sv; t[6] = mirror ? mbuf.sv : NULL; t[7] = gn ? glow[0].sv : NULL;
    pass(ps[ms][P_PUT], &out, NULL, t, NULL);
    shown = out.t;
    if (!opt.dof || !shader(ms, P_FOCUS) || !shader(ms, P_DOF) || !need(&focus, 1, 1, DXGI_FORMAT_R32G32_FLOAT) ||
        !need(&out2, in->w, in->h, DXGI_FORMAT_R8G8B8A8_UNORM)) return out.sv;
    pass(ps[ms][P_FOCUS], &focus, NULL, t, slow);
    ID3D11ShaderResourceView *f[8] = { out.sv, in->room, in->obj, focus.sv };
    pass(ps[ms][P_DOF], &out2, NULL, f, NULL);
    shown = out2.t;
    return out2.sv;
}
#endif /* PLAT_D3D11 */
