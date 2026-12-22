/* SDL_GPU hardware renderer for the hi-res picture: the portable counterpart of gpu_d3d11.c (same hw_* interface,
   gpu_d3d11.h), for builds without D3D11 (build.py --sdlgpu: Vulkan on Windows / Linux / Android, later Metal and
   D3D12). Shaders: gpu_sdl.hlsl, compiled to SPIR-V by build.py (dxc) into gpu_sdl_spv.h.

   Same design as gpu_d3d11.c (read its header comment): the native VRAM is drawn exactly on the CPU and copied to
   the GPU (here a storage buffer, dirty rows at each flush); draws are batched into runs with the same run merging;
   the hi-res VRAM is an RGBA8 colour target (5-bit value / 31, mask bit in alpha) with a D32 depth target.

   Semi-transparency without dual-source blending (SDL_GPU has none): a run with semi-transparent primitives is drawn
   twice, colour (alpha out = the per-pixel destination factor, blend src + dst * src alpha, alpha not written) then
   mask (alpha only, no blend); a run without any is one plain draw. Mode 2 (subtract) is drawn as in gpu_d3d11.c.

   Object depth (oz, R32_FLOAT, object sort fix + room over object) and the early-Z room pass are ported as in
   gpu_d3d11.c; a run that draws into oz ends the colour render pass and opens one on oz (and back), where D3D11
   switches render targets. oz is MAX / MIN blended: R32_FLOAT blending is optional in Vulkan (desktop GPUs have it;
   check before mobile). Anti-aliasing (opt.msaa) is supersampling, not MSAA (SDL_GPU cannot read multi-sample
   textures in shaders, which gpu_d3d11.c's MSAA needs for oz, VRAM copies and its resolve): rt / dtex / otex are made
   F times the scale (msaa 2 / 4 -> F 2, 8 -> F 3; lower when the GPU refuses the size) and drawn as scale s * F;
   rt1 (scale s) gets the F x F average (ps_res, linear light, like gpu_d3d11.c's resolve) for present and readback.
   Texture packs: texpack.c (shared with D3D11) tags the triangles and loads the pictures; the atlas (2D array,
   texb_grow / texb_put) and the record buffer (tex_recs) live here.
   Occlusion boxes (hooks.c low-wall rule): SDL_GPU has no occlusion queries, so a compute pass (cs_occ in
   gpu_sdl.hlsl) tests the boxes against the depth target right after the room depth pass, where gpu_d3d11.c draws
   its queries; the answers come back through a fence a present or more later, kept as in gpu_d3d11.c. hw_present draws the target straight to the window through the host's SDL GPU renderer (an SDL_Texture
   wrapping the target, no copy to the CPU). gpu_d3d11.c with RUGRATS_OCCL=0 RUGRATS_MSAA=1 draws the same frames. */
#include "plat.h"
#ifdef PLAT_SDLGPU
#include <SDL3/SDL.h>
#include "sdl34.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_d3d11.h"
#include "gpu_sdl_spv.h"   /* build.py: spv_<entry>[] and spv_<entry>_len for every shader of gpu_sdl.hlsl */
#ifdef SDLGPU_DXIL
#include "gpu_sdl_dxil.h"  /* build.py on Windows: the same as signed DXIL (dxil_<entry>), for the D3D12 driver */
#endif

void rt_logf(const char *fmt, ...);
void *host_gpu_device(void);   /* host_sdl.c: the SDL_GPUDevice the window's renderer uses, NULL = none */
int host_gpu_depth_clamp(void); /* host_sdl.c: 0 = the device has no depth clamping (depth clipped, z clamped on upload) */
void *host_gpu_renderer(void); /* host_sdl.c: that SDL_Renderer (hw_present draws with it) */
extern uint16_t vram[512 * 1024];
int gpu_msaa(void);
int gpu_room_test(void);
int gpu_room_obj(void);
int gpu_objsort_on(void);
int gpu_room_obj_wnt(void);
int gpu_room_obj_span(void);
int gpu_propsort(void);
int gpu_aniso(void);
float gpu_room_obj_k(void);
float gpu_floor_k(void);
float gpu_depth_k(void);
float gpu_objsort_k(void);
float gpu_posed_k(void);
float gpu_depth_slope(void);

static SDL_GPUDevice *dev;
/* fragment shaders, in build.py SDLGPU_SHADERS order (gpu_d3d11.c names); ozt: draws into oz (R32_FLOAT) */
enum { SH_MAIN, SH_TEST, SH_H, SH_TO, SH_OW, SH_OC, SH_OCH, SH_RT, SH_RH, SH_R, SH_OM, SH_OMH,
       SH_PW, SH_TOE, SH_OWE, SH_OCE, SH_OME, NSH };
/* the device's shader format: SPIR-V (Vulkan) or DXIL (D3D12, builds with SDLGPU_DXIL) */
static int use_dxil;
#ifdef SDLGPU_DXIL
#define SPV(e) { #e, spv_##e, sizeof spv_##e, dxil_##e, sizeof dxil_##e }
#define CODE(e) use_dxil ? dxil_##e : spv_##e, use_dxil ? sizeof dxil_##e : sizeof spv_##e
#define CODE_DX(e) dxil_##e
#define CODE_DXLEN(e) sizeof dxil_##e
#else
#define SPV(e) { #e, spv_##e, sizeof spv_##e, spv_##e, sizeof spv_##e }
#define CODE(e) spv_##e, sizeof spv_##e
#define CODE_DX(e) spv_##e
#define CODE_DXLEN(e) sizeof spv_##e
#endif
static const struct { const char *name; const unsigned char *code; size_t len; const unsigned char *dx; size_t dxlen; } sh_src[NSH] = {
    SPV(ps_main), SPV(ps_test), SPV(ps_h), SPV(ps_to), SPV(ps_ow), SPV(ps_oc), SPV(ps_och), SPV(ps_rt), SPV(ps_rh),
    SPV(ps_r), SPV(ps_om), SPV(ps_omh), SPV(ps_pw), SPV(ps_toe), SPV(ps_owe), SPV(ps_oce), SPV(ps_ome) };
static int ozt(int sh) { return sh == SH_OW || sh == SH_OC || sh == SH_OCH || sh == SH_OM || sh == SH_OMH || sh == SH_OWE || sh == SH_OCE || sh == SH_OME; }
static SDL_GPUShader *vs, *fs[NSH];
enum { BL_OPAQUE, BL_SEMI, BL_MASK, BL_SUB, BL_NONE, BL_MAX, BL_MIN, BL_N };   /* colour target writes */
enum { DS_OFF, DS_WRITE, DS_TEST, DS_PRE, DS_N };
static SDL_GPUGraphicsPipeline *pipes[NSH][BL_N][DS_N][2];    /* [shader][blend][depth][slope bias], made when first used */
static SDL_GPUTexture *otex, *odummy;                         /* oz (object depth, R32_FLOAT, size of rt); 1x1 stand-in */
static SDL_GPUSampler *osamp;                                 /* oz is only Load()ed; SDL wants a sampler with it */
static int early_z(void) { static int z = -1; if (z < 0) { const char *e = getenv("RUGRATS_EARLYZ"); z = e ? atoi(e) != 0 : 1; } return z; }
static int pipe_bias_s;                                       /* scale the bias pipelines were made for */
static SDL_GPUBuffer *vbuf, *vrbuf;                           /* vertices, native VRAM (storage, 1 MB) */
static SDL_GPUTransferBuffer *vup, *vrup, *down;              /* uploads, readback */
static uint32_t down_size;
static SDL_GPUTexture *rt, *dtex, *scratch;                   /* hi-res VRAM, depth, copy scratch */
static int scratch_w, scratch_h;
static uint16_t *rb_buf;
static SDL_Texture *ptex;                                     /* the target as a texture of the host's renderer */
/* S: the scale gpu.c asked for (vertices come in scale-S pixels); F: supersampling factor; SI = S * F: the scale the
   targets are drawn at, W x H their size; WS x HS = the scale-S size (rt1, readback, present) */
static int S, F = 1, SI, W, H, WS, HS, ns_req = 1, inited;
static SDL_GPUTexture *rt1;                                   /* scale-S average of rt (F > 1), else NULL */
static SDL_GPUShader *vs_r, *fs_r;                            /* resolve (vs_res, ps_res) */
static SDL_GPUGraphicsPipeline *pipe_res;
/* present filters (opt.aa, present_d3d11.c aa_present): FXAA into fx (source size), area into ar (window rect size);
   ar / fx are shown 1:1 by the host's renderer through their SDL_Textures */
static SDL_GPUShader *vs_p, *fs_area, *fs_fxaa;
static SDL_GPUGraphicsPipeline *pipe_area, *pipe_fxaa;
static SDL_GPUSampler *lsamp;                                 /* linear (FXAA, texture pack atlas) */
/* texture packs (texpack.c): atlas = 2D array of 4096 x 4096 RGBA8 slices, recbuf = its records (2 float4 each) */
#define TEX_ATLAS 4096
#define TEX_RECS_SIZE (4096 * 2 * 16)
static SDL_GPUTexture *atlas, *adummy;
static SDL_GPUBuffer *recbuf;
static int atlas_n;
const float *tex_recs(size_t *size);
static SDL_GPUTexture *fx, *ar;
static SDL_Texture *fx_ptex, *ar_ptex;
static int fx_w, fx_h, ar_w, ar_h;

#define VB_MAX (1 << 18)
#define RUN_MAX 16384
static HwVert *verts;
static int nverts;
static struct { int sub, dm, semi, x0, y0, x1, y1, first, n; } runs[RUN_MAX];
static int nruns, nsegs;
static int rd_x0 = 1 << 30, rd_y0, rd_x1 = -1, rd_y1;
static int dirty_y0 = 0, dirty_y1 = 511;
/* occlusion boxes (see oc_upload) */
static void oc_read(int wait_all);
#define OC_IDS 4096
#define OC_BOX 256
#define OC_V (OC_BOX * 72)
#define OC_SLOTS 8
static SDL_GPUComputePipeline *oc_pipe;
static SDL_GPUBuffer *oc_vb, *oc_db, *oc_res;
static SDL_GPUTransferBuffer *oc_up;
static struct { SDL_GPUTransferBuffer *tb; SDL_GPUFence *fence; uint32_t id[OC_BOX]; int n; uint32_t tick; } ocs[OC_SLOTS];
static struct { uint32_t id; int first, n, x0, y0, x1, y1, r[4]; } ocb[OC_BOX];   /* r: oc_upload's rect */
static float ocv[OC_V][4];
static int oc_nb, oc_nv, oc_sync = -1, oc_dsamp;   /* oc_dsamp: dtex can be sampled */
static uint32_t oc_tick;
static struct { uint32_t key, res, vis; uint8_t have, hid, seen; } oci[OC_IDS];   /* by key (0 = free), linear probing */

static SDL_GPUShader *make_shader(const char *entry, const unsigned char *code, size_t len, int frag, int nsamp, int nbuf) {
    SDL_GPUShaderCreateInfo i = { 0 };
    i.code_size = len; i.code = code; i.entrypoint = entry;
    i.format = use_dxil ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
    i.stage = frag ? SDL_GPU_SHADERSTAGE_FRAGMENT : SDL_GPU_SHADERSTAGE_VERTEX;
    i.num_samplers = (Uint32)nsamp;         /* main shaders: oz, texture pack atlas (set 2 bindings 0, 1) */
    i.num_storage_buffers = (Uint32)nbuf;   /* main shaders: native VRAM, texture pack records (bindings 2, 3) */
    i.num_uniform_buffers = 1;
    SDL_GPUShader *s = SDL_CreateGPUShader(dev, &i);
    if (!s) rt_logf("sdlgpu: shader %s: %s\n", entry, SDL_GetError());
    return s;
}

/* texpack.c backend: the atlas becomes n slices (the old ones copied over) */
int texb_grow(int n) {
    if (!dev || inited <= 0) return 0;
    SDL_GPUTextureCreateInfo t = { 0 };
    t.type = SDL_GPU_TEXTURETYPE_2D_ARRAY; t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    t.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    t.width = t.height = TEX_ATLAS; t.layer_count_or_depth = (Uint32)n; t.num_levels = 1;
    t.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTexture *nt = SDL_CreateGPUTexture(dev, &t);
    if (!nt) { rt_logf("sdlgpu: no texture atlas of %d slices (%s)\n", n, SDL_GetError()); return 0; }
    if (atlas) {
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        if (!cb) { SDL_ReleaseGPUTexture(dev, nt); return 0; }
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
        for (int s = 0; s < atlas_n && s < n; s++) {
            SDL_GPUTextureLocation a = { atlas, 0, (Uint32)s, 0, 0, 0 }, b = { nt, 0, (Uint32)s, 0, 0, 0 };
            SDL_CopyGPUTextureToTexture(cp, &a, &b, TEX_ATLAS, TEX_ATLAS, 1, false);
        }
        SDL_EndGPUCopyPass(cp);
        SDL_SubmitGPUCommandBuffer(cb);
        SDL_ReleaseGPUTexture(dev, atlas);   /* freed by SDL once the GPU is done with it */
    }
    atlas = nt; atlas_n = n;
    return 1;
}
/* texpack.c backend: an RGBA8 rect (pitch w * 4) into slice sl at x, y */
int texb_put(int lv, int sl, int x, int y, int w, int h, const uint8_t *rgba) {
    if (lv || !atlas || w <= 0 || h <= 0) return 0;   /* one mip level here */
    SDL_GPUTransferBufferCreateInfo ti = { 0 };
    ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; ti.size = (Uint32)w * (Uint32)h * 4u;
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(dev, &ti);
    if (!tb) return 0;
    uint8_t *m = SDL_MapGPUTransferBuffer(dev, tb, false);
    if (!m) { SDL_ReleaseGPUTransferBuffer(dev, tb); return 0; }
    memcpy(m, rgba, ti.size);
    SDL_UnmapGPUTransferBuffer(dev, tb);
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    if (cb) {
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
        SDL_GPUTextureTransferInfo src = { tb, 0, (Uint32)w, (Uint32)h };
        SDL_GPUTextureRegion dst = { atlas, 0, (Uint32)sl, (Uint32)x, (Uint32)y, 0, (Uint32)w, (Uint32)h, 1 };
        SDL_UploadToGPUTexture(cp, &src, &dst, false);
        SDL_EndGPUCopyPass(cp);
        SDL_SubmitGPUCommandBuffer(cb);
    }
    SDL_ReleaseGPUTransferBuffer(dev, tb);   /* freed by SDL after the upload */
    return cb != NULL;
}

static int init_shared(void) {
    if (inited) return inited > 0;
    inited = -1;
    dev = (SDL_GPUDevice *)host_gpu_device();
    if (!dev) return 0;
    const SDL_GPUShaderFormat sf = SDL_GetGPUShaderFormats(dev);
#ifdef SDLGPU_DXIL
    use_dxil = !(sf & SDL_GPU_SHADERFORMAT_SPIRV) && (sf & SDL_GPU_SHADERFORMAT_DXIL);
#endif
    if (!use_dxil && !(sf & SDL_GPU_SHADERFORMAT_SPIRV)) {
        rt_logf("sdlgpu: driver %s takes none of this build's shader formats\n", SDL_GetGPUDeviceDriver(dev));
        return 0;
    }
    vs = make_shader("vs_main", CODE(vs_main), 0, 0, 0);
    for (int k = 0; k < NSH; k++)
        fs[k] = make_shader(sh_src[k].name, use_dxil ? sh_src[k].dx : sh_src[k].code, use_dxil ? sh_src[k].dxlen : sh_src[k].len, 1, 2, 2);
    vs_r = make_shader("vs_res", CODE(vs_res), 0, 0, 0);
    fs_r = make_shader("ps_res", CODE(ps_res), 1, 1, 0);
    vs_p = make_shader("vs_pres", CODE(vs_pres), 0, 0, 0);
    fs_area = make_shader("ps_area", CODE(ps_area), 1, 1, 0);
    fs_fxaa = make_shader("ps_fxaa", CODE(ps_fxaa), 1, 1, 0);
    SDL_GPUSamplerCreateInfo sc = { 0 };
    sc.min_filter = sc.mag_filter = SDL_GPU_FILTER_NEAREST;
    sc.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sc.address_mode_u = sc.address_mode_v = sc.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    osamp = SDL_CreateGPUSampler(dev, &sc);
    sc.min_filter = sc.mag_filter = SDL_GPU_FILTER_LINEAR;
    lsamp = SDL_CreateGPUSampler(dev, &sc);
    SDL_GPUTextureCreateInfo tc = { 0 };
    tc.type = SDL_GPU_TEXTURETYPE_2D; tc.format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
    tc.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tc.width = tc.height = 1; tc.layer_count_or_depth = 1; tc.num_levels = 1; tc.sample_count = SDL_GPU_SAMPLECOUNT_1;
    odummy = SDL_CreateGPUTexture(dev, &tc);
    if (odummy) {   /* 0 = no object pixel */
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        SDL_GPUColorTargetInfo c = { 0 };
        c.texture = odummy; c.load_op = SDL_GPU_LOADOP_CLEAR; c.store_op = SDL_GPU_STOREOP_STORE;
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &c, 1, NULL));
        SDL_SubmitGPUCommandBuffer(cb);
    }
    SDL_GPUBufferCreateInfo b = { 0 };
    b.usage = SDL_GPU_BUFFERUSAGE_VERTEX; b.size = VB_MAX * sizeof(HwVert);
    vbuf = SDL_CreateGPUBuffer(dev, &b);
    b.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ; b.size = sizeof vram;
    vrbuf = SDL_CreateGPUBuffer(dev, &b);
    b.size = TEX_RECS_SIZE;
    recbuf = SDL_CreateGPUBuffer(dev, &b);
    tc.type = SDL_GPU_TEXTURETYPE_2D_ARRAY; tc.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tc.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    adummy = SDL_CreateGPUTexture(dev, &tc);   /* bound while no pack picture is loaded (never sampled then) */
    SDL_GPUTransferBufferCreateInfo t = { 0 };
    t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; t.size = VB_MAX * sizeof(HwVert);
    vup = SDL_CreateGPUTransferBuffer(dev, &t);
    t.size = sizeof vram;
    vrup = SDL_CreateGPUTransferBuffer(dev, &t);
    verts = malloc(VB_MAX * sizeof(HwVert));
    {   /* occlusion test (optional: without it no box is ever hidden) */
        SDL_GPUComputePipelineCreateInfo ci = { 0 };
        ci.code = use_dxil ? CODE_DX(cs_occ) : spv_cs_occ; ci.code_size = use_dxil ? CODE_DXLEN(cs_occ) : sizeof spv_cs_occ;
        ci.entrypoint = "cs_occ";
        ci.format = use_dxil ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
        ci.num_samplers = 1; ci.num_readonly_storage_buffers = 2; ci.num_readwrite_storage_buffers = 1; ci.num_uniform_buffers = 1;
        ci.threadcount_x = 8; ci.threadcount_y = 8; ci.threadcount_z = 1;
        oc_pipe = SDL_CreateGPUComputePipeline(dev, &ci);
        b.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ; b.size = OC_V * 16;
        oc_vb = oc_pipe ? SDL_CreateGPUBuffer(dev, &b) : NULL;
        b.size = OC_BOX * 16;
        oc_db = oc_pipe ? SDL_CreateGPUBuffer(dev, &b) : NULL;
        b.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE; b.size = OC_BOX * 4;
        oc_res = oc_pipe ? SDL_CreateGPUBuffer(dev, &b) : NULL;
        t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; t.size = OC_V * 16 + OC_BOX * 16 + OC_BOX * 4;
        oc_up = oc_pipe ? SDL_CreateGPUTransferBuffer(dev, &t) : NULL;
        int ok = oc_pipe && oc_vb && oc_db && oc_res && oc_up;
        t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD; t.size = OC_BOX * 4;
        for (int k = 0; k < OC_SLOTS && ok; k++) ok = (ocs[k].tb = SDL_CreateGPUTransferBuffer(dev, &t)) != NULL;
        if (!ok) {
            rt_logf("sdlgpu: no occlusion test (%s): boxes never hidden\n", SDL_GetError());
            if (oc_pipe) SDL_ReleaseGPUComputePipeline(dev, oc_pipe);
            oc_pipe = NULL;
        }
    }
    if (!vs || !fs[SH_MAIN] || !fs[SH_TEST] || !fs[SH_H] || !osamp || !lsamp || !odummy || !adummy || !recbuf || !vbuf || !vrbuf || !vup || !vrup || !verts) {
        rt_logf("sdlgpu: setup failed (%s)\n", SDL_GetError());
        return 0;
    }
    rt_logf("sdlgpu: device %s\n", SDL_GetGPUDeviceDriver(dev));
    inited = 1;
    return 1;
}

static SDL_GPUGraphicsPipeline *pipe(int sh, int bl, int ds, int bias) {
    if (!dtex) ds = DS_OFF;
    if (bias && pipe_bias_s != SI) {   /* slope bias per drawn pixel = slope * SI native pixels */
        for (int a = 0; a < NSH; a++)
            for (int c = 0; c < BL_N; c++)
                for (int d = 0; d < DS_N; d++)
                    if (pipes[a][c][d][1]) { SDL_ReleaseGPUGraphicsPipeline(dev, pipes[a][c][d][1]); pipes[a][c][d][1] = NULL; }
        pipe_bias_s = SI;
    }
    SDL_GPUGraphicsPipeline **p = &pipes[sh][bl][ds][bias];
    if (*p) return *p;
    if (!fs[sh]) return NULL;
    SDL_GPUVertexBufferDescription vb = { 0, sizeof(HwVert), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0 };
    SDL_GPUVertexAttribute va[8] = {
        { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 0 }, { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 8 },
        { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 20 }, { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, 28 },
        { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 44 }, { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 48 },
        { 6, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 52 }, { 7, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT2, 56 },
    };
    SDL_GPUColorTargetDescription ct = { 0 };
    ct.format = ozt(sh) ? SDL_GPU_TEXTUREFORMAT_R32_FLOAT : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUColorTargetBlendState *b = &ct.blend_state;
    b->enable_color_write_mask = true;
    b->color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A;
    b->src_color_blendfactor = b->src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    b->dst_color_blendfactor = b->dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    b->color_blend_op = b->alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    if (bl == BL_SEMI) {   /* src + dst * factor (alpha out), alpha kept */
        b->enable_blend = true;
        b->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        b->color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    } else if (bl == BL_MASK) {
        b->color_write_mask = SDL_GPU_COLORCOMPONENT_A;
    } else if (bl == BL_SUB) {   /* back - front; alpha = the mask bit as is */
        b->enable_blend = true;
        b->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
    } else if (bl == BL_NONE) {
        b->color_write_mask = 0;
    } else if (bl == BL_MAX || bl == BL_MIN) {   /* oz store: keep the nearest (MAX) / room mark 2 (MIN) */
        b->enable_blend = true;
        b->dst_color_blendfactor = b->dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        b->color_blend_op = b->alpha_blend_op = bl == BL_MAX ? SDL_GPU_BLENDOP_MAX : SDL_GPU_BLENDOP_MIN;
    }
    SDL_GPUGraphicsPipelineCreateInfo i = { 0 };
    i.vertex_shader = vs; i.fragment_shader = fs[sh];
    i.vertex_input_state.vertex_buffer_descriptions = &vb; i.vertex_input_state.num_vertex_buffers = 1;
    i.vertex_input_state.vertex_attributes = va; i.vertex_input_state.num_vertex_attributes = 8;
    i.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    i.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    i.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    i.rasterizer_state.enable_depth_clip = !host_gpu_depth_clamp();   /* off = clamp (the PS1 clips nothing by depth) */
    if (bias) {
        i.rasterizer_state.enable_depth_bias = true;
        i.rasterizer_state.depth_bias_slope_factor = -gpu_depth_slope() * (float)SI;
    }
    i.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUDepthStencilState *d = &i.depth_stencil_state;
    d->enable_depth_test = ds != DS_OFF;
    d->enable_depth_write = ds == DS_WRITE || ds == DS_PRE;
    d->compare_op = ds == DS_WRITE ? SDL_GPU_COMPAREOP_ALWAYS : SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
    i.target_info.color_target_descriptions = &ct;
    i.target_info.num_color_targets = 1;
    i.target_info.has_depth_stencil_target = dtex != NULL;
    i.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    *p = SDL_CreateGPUGraphicsPipeline(dev, &i);
    if (!*p) rt_logf("sdlgpu: pipeline %d/%d/%d/%d: %s\n", sh, bl, ds, bias, SDL_GetError());
    return *p;
}

static void free_aa(void) {
    if (fx_ptex) SDL_DestroyTexture(fx_ptex);
    if (ar_ptex) SDL_DestroyTexture(ar_ptex);
    if (fx) SDL_ReleaseGPUTexture(dev, fx);
    if (ar) SDL_ReleaseGPUTexture(dev, ar);
    fx_ptex = ar_ptex = NULL; fx = ar = NULL;
    fx_w = fx_h = ar_w = ar_h = 0;
}

static void free_target(void) {
    if (ptex) SDL_DestroyTexture(ptex);
    ptex = NULL;
    free_aa();
    if (rt) SDL_ReleaseGPUTexture(dev, rt);
    if (dtex) SDL_ReleaseGPUTexture(dev, dtex);
    if (otex) SDL_ReleaseGPUTexture(dev, otex);
    if (rt1) SDL_ReleaseGPUTexture(dev, rt1);
    otex = rt1 = NULL;
    if (scratch) SDL_ReleaseGPUTexture(dev, scratch);
    if (down) SDL_ReleaseGPUTransferBuffer(dev, down);
    rt = dtex = scratch = NULL; down = NULL;
    scratch_w = scratch_h = 0; down_size = 0;
    free(rb_buf); rb_buf = NULL;
    /* pipelines know whether there is a depth target */
    for (int a = 0; a < NSH; a++)
        for (int c = 0; c < BL_N; c++)
            for (int d = 0; d < DS_N; d++)
                for (int e = 0; e < 2; e++)
                    if (pipes[a][c][d][e]) { SDL_ReleaseGPUGraphicsPipeline(dev, pipes[a][c][d][e]); pipes[a][c][d][e] = NULL; }
}

int hw_scale(void) { return S; }
int hw_samples_req(void) { return ns_req; }
int hw_samples(void) { return !S ? 0 : F == 1 ? 1 : ns_req < F * F ? ns_req : F * F; }   /* samples per pixel */

void hw_end(void) {
    if (!S) return;
    hw_flush();
    SDL_WaitForGPUIdle(dev);
    oc_read(1);
    free_target();
    S = 0;
}

static void quad(HwVert *o, float x0, float y0, float x1, float y1, uint32_t a0, uint32_t fl) {
    HwVert c[4];
    memset(c, 0, sizeof c);
    for (int k = 0; k < 4; k++) {
        c[k].x = (k & 1) ? x1 : x0; c[k].y = (k & 2) ? y1 : y0;
        c[k].clut = a0; c[k].flags = fl;
    }
    o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = c[1]; o[4] = c[3]; o[5] = c[2];
}

/* targets for scale s, supersampling f; 0 = not all made (the caller frees and tries a lower f) */
static int make_targets(int s, int f) {
    SDL_GPUTextureCreateInfo t = { 0 };
    t.type = SDL_GPU_TEXTURETYPE_2D;
    t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    t.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    t.width = 1024u * (Uint32)(s * f); t.height = 512u * (Uint32)(s * f);
    t.layer_count_or_depth = 1; t.num_levels = 1;
    t.sample_count = SDL_GPU_SAMPLECOUNT_1;
    rt = SDL_CreateGPUTexture(dev, &t);
    if (!rt) { rt_logf("sdlgpu: no %ux%u target (%s)\n", t.width, t.height, SDL_GetError()); return 0; }
    t.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    t.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;   /* sampled: occlusion test */
    oc_dsamp = SDL_GPUTextureSupportsFormat(dev, t.format, t.type, t.usage);
    if (!oc_dsamp) t.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    if (SDL_GPUTextureSupportsFormat(dev, t.format, t.type, t.usage)) dtex = SDL_CreateGPUTexture(dev, &t);
    if (dtex) {   /* object depth (object sort fix) */
        t.format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
        t.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (SDL_GPUTextureSupportsFormat(dev, t.format, t.type, t.usage)) otex = SDL_CreateGPUTexture(dev, &t);
    }
    if (f > 1) {   /* supersampled: every piece or none (a missing one = memory, try a lower f) */
        t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        t.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        t.width = 1024u * (Uint32)s; t.height = 512u * (Uint32)s;
        rt1 = SDL_CreateGPUTexture(dev, &t);
        if (!rt1 || !dtex || !otex) { rt_logf("sdlgpu: %dx supersampling targets incomplete (memory?)\n", f); return 0; }
    }
    if (!dtex) rt_logf("sdlgpu: no depth target, depth check off\n");
    else if (!otex) rt_logf("sdlgpu: no object depth target, object sort fix off\n");
    return 1;
}

int hw_begin(int s) {
    const int want = gpu_msaa();
    if (S == s && rt && ns_req == want) return 1;
    hw_end();
    if (!init_shared()) return 0;
    ns_req = want;
    int f = want >= 8 ? 3 : want >= 2 ? 2 : 1;
    if (!vs_r || !fs_r) f = 1;
    while (!make_targets(s, f)) {
        free_target();
        if (f == 1) return 0;
        rt_logf("sdlgpu: no %dx supersampling at %dx, trying %dx\n", f, s, f - 1);
        f--;
    }
    S = s; F = f; SI = s * f; W = 1024 * SI; H = 512 * SI; WS = 1024 * s; HS = 512 * s;
    nverts = nruns = nsegs = 0;
    rd_x0 = 1 << 30; rd_x1 = -1;
    {   /* clear: colour and depth 0 */
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        SDL_GPUColorTargetInfo c = { 0 };
        c.texture = rt; c.load_op = SDL_GPU_LOADOP_CLEAR; c.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPUDepthStencilTargetInfo d = { 0 };
        d.texture = dtex; d.clear_depth = 0; d.load_op = SDL_GPU_LOADOP_CLEAR; d.store_op = SDL_GPU_STOREOP_STORE;
        d.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE; d.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &c, 1, dtex ? &d : NULL));
        if (otex) { c.texture = otex; SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &c, 1, NULL)); }
        if (rt1) { c.texture = rt1; SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &c, 1, NULL)); }
        SDL_SubmitGPUCommandBuffer(cb);
    }
    /* start as a nearest-neighbour copy of the native VRAM */
    dirty_y0 = 0; dirty_y1 = 511;
    HwVert q[6];
    quad(q, 0, 0, (float)WS, (float)HS, 0, HWF_BLIT);
    hw_add(q, 6, 0, HW_DM_NONE, 0, 0, 1023, 511);
    hw_flush();
    if (F > 1) rt_logf("hwgpu: SDL_GPU renderer at %dx (%dx%d), %dx%d supersampling (drawn at %dx%d)\n", s, WS, HS, F, F, W, H);
    else rt_logf("hwgpu: SDL_GPU renderer at %dx (%dx%d)\n", s, W, H);
    return 1;
}

void hw_mark(int y0, int y1) {
    if (y1 > 511 || y0 < 0) { y0 = 0; y1 = 511; }
    if (dirty_y0 > dirty_y1) { dirty_y0 = y0; dirty_y1 = y1; return; }
    if (y0 < dirty_y0) dirty_y0 = y0;
    if (y1 > dirty_y1) dirty_y1 = y1;
}

void hw_note_read(int x0, int y0, int x1, int y1) {
    if (rd_x0 > rd_x1) { rd_x0 = x0; rd_x1 = x1; rd_y0 = y0; rd_y1 = y1; return; }
    if (x0 < rd_x0) rd_x0 = x0;
    if (x1 > rd_x1) rd_x1 = x1;
    if (y0 < rd_y0) rd_y0 = y0;
    if (y1 > rd_y1) rd_y1 = y1;
}

void hw_guard(int x0, int y0, int x1, int y1) {
    if (!S) return;
    if (x1 > 1023 || y1 > 511) { x0 = y0 = 0; x1 = 1023; y1 = 511; }
    if (rd_x0 <= rd_x1 && !(x1 < rd_x0 || x0 > rd_x1 || y1 < rd_y0 || y0 > rd_y1)) hw_flush();
    hw_mark(y0, y1);
}

/* ---- run merging: the same rules and code as gpu_d3d11.c (see there) ---- */
static int tri_overlap(const HwVert *a, const HwVert *b) {
    for (int t = 0; t < 2; t++) {
        const HwVert *p = t ? b : a;
        for (int e = 0; e < 3; e++) {
            float nx = p[(e + 1) % 3].y - p[e].y, ny = p[e].x - p[(e + 1) % 3].x;
            if (nx == 0 && ny == 0) continue;
            float a0 = a[0].x * nx + a[0].y * ny, a1 = a0, b0 = b[0].x * nx + b[0].y * ny, b1 = b0;
            for (int k = 1; k < 3; k++) {
                float d = a[k].x * nx + a[k].y * ny; if (d < a0) a0 = d; if (d > a1) a1 = d;
                d = b[k].x * nx + b[k].y * ny; if (d < b0) b0 = d; if (d > b1) b1 = d;
            }
            const float g2 = (nx * nx + ny * ny) * (1.0f / 16384.0f);
            if (a1 == b0 || b1 == a0 || (a1 < b0 && (b0 - a1) * (b0 - a1) >= g2) || (b1 < a0 && (a0 - b1) * (a0 - b1) >= g2)) return 0;
        }
    }
    return 1;
}

static int run_merge(void) { static int z = -1; if (z < 0) { const char *e = getenv("RUGRATS_RUNMERGE"); z = e ? atoi(e) : 1; } return z; }
#define SEG_MAX 32768
#define LOOK_RUNS 24
#define LOOK_TRIS 2048
static struct { int run, first, n, next; float x0, y0, x1, y1; } segs[SEG_MAX];
static int run_seg0[RUN_MAX], run_segl[RUN_MAX];
static float run_bb[RUN_MAX][4];

static void tri_box(const HwVert *t, int n, float *b) {
    b[0] = b[2] = t[0].x; b[1] = b[3] = t[0].y;
    for (int k = 1; k < n; k++) {
        if (t[k].x < b[0]) b[0] = t[k].x; if (t[k].x > b[2]) b[2] = t[k].x;
        if (t[k].y < b[1]) b[1] = t[k].y; if (t[k].y > b[3]) b[3] = t[k].y;
    }
}

static int box_apart(const float *a, const float *b) { return a[2] <= b[0] || b[2] <= a[0] || a[3] <= b[1] || b[3] <= a[1]; }

static int seg_clear(int K, int self, const HwVert *v, int n, const float *bb) {
    int budget = LOOK_TRIS;
    for (int r = self ? K : K + 1; r < nruns; r++) {
        if (box_apart(bb, run_bb[r])) continue;
        for (int s = run_seg0[r]; s >= 0; s = segs[s].next) {
            if (--budget < 0) return 0;
            const float sb[4] = { segs[s].x0, segs[s].y0, segs[s].x1, segs[s].y1 };
            if (box_apart(bb, sb)) continue;
            for (int t = 0; t + 3 <= segs[s].n; t += 3) {
                const HwVert *o = verts + segs[s].first + t;
                if (--budget < 0) return 0;
                float ob[4];
                tri_box(o, 3, ob);
                if (box_apart(bb, ob)) continue;
                for (int u = 0; u + 3 <= n; u += 3) {
                    float nb[4];
                    tri_box(v + u, 3, nb);
                    if (!box_apart(nb, ob) && tri_overlap(v + u, o)) return 0;
                }
            }
        }
    }
    return 1;
}

/* can runs a and b share a pixel? (oz queue in hw_flush) 1 = maybe: the same conservative test as run merging */
static int runs_overlap(int a, int b) {
    if (box_apart(run_bb[a], run_bb[b])) return 0;
    int budget = LOOK_TRIS;
    for (int s = run_seg0[a]; s >= 0; s = segs[s].next) {
        const float sa[4] = { segs[s].x0, segs[s].y0, segs[s].x1, segs[s].y1 };
        if (box_apart(sa, run_bb[b])) continue;
        for (int u = run_seg0[b]; u >= 0; u = segs[u].next) {
            const float sb[4] = { segs[u].x0, segs[u].y0, segs[u].x1, segs[u].y1 };
            if (box_apart(sa, sb)) continue;
            for (int i = 0; i + 3 <= segs[s].n; i += 3) {
                const HwVert *ta = verts + segs[s].first + i;
                float ba[4];
                tri_box(ta, 3, ba);
                if (box_apart(ba, sb)) continue;
                for (int j = 0; j + 3 <= segs[u].n; j += 3) {
                    const HwVert *tb = verts + segs[u].first + j;
                    if (--budget < 0) return 1;
                    float bb[4];
                    tri_box(tb, 3, bb);
                    if (!box_apart(ba, bb) && tri_overlap(ta, tb)) return 1;
                }
            }
        }
    }
    return 0;
}

void hw_add(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1) {
    if (!S || n <= 0) return;
    if (!dtex) dm = HW_DM_NONE;
    if (nverts + n > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    if (n > VB_MAX) return;
    int K = -1;
    for (int i = nruns - 1; i >= 0 && i >= nruns - LOOK_RUNS; i--)
        if (runs[i].sub == sub && runs[i].dm == dm && runs[i].x0 == cx0 && runs[i].y0 == cy0 && runs[i].x1 == cx1 && runs[i].y1 == cy1) { K = i; break; }
        else if (!run_merge()) break;
    float bb[4];
    tri_box(v, n, bb);
    int join = K >= 0 && K == nruns - 1 && dm != HW_DM_TW;
    if (!join && K >= 0 && run_merge()) join = seg_clear(K, dm == HW_DM_TW, v, n, bb);
    memcpy(verts + nverts, v, (size_t)n * sizeof *v);
    int semi = 0;
    for (int k = 0; k < n; k++) {
        semi |= (v[k].flags & HWF_SEMI) != 0;
    }
    for (int t = 0; t + 3 <= n; t += 3) tex_tag(verts + nverts + t, cx0, cy0, cx1, cy1);   /* texture packs; also clears rep for all */
    if (join) {
        runs[K].n += n;
        runs[K].semi |= semi;
        float *rb = run_bb[K];
        if (bb[0] < rb[0]) rb[0] = bb[0]; if (bb[1] < rb[1]) rb[1] = bb[1]; if (bb[2] > rb[2]) rb[2] = bb[2]; if (bb[3] > rb[3]) rb[3] = bb[3];
    } else {
        K = nruns++;
        runs[K].sub = sub; runs[K].dm = dm; runs[K].semi = semi;
        runs[K].x0 = cx0; runs[K].y0 = cy0; runs[K].x1 = cx1; runs[K].y1 = cy1;
        runs[K].n = n;
        run_seg0[K] = run_segl[K] = -1;
        memcpy(run_bb[K], bb, sizeof bb);
    }
    const int l = run_segl[K];
    if (l >= 0 && l == nsegs - 1 && segs[l].first + segs[l].n == nverts) {
        segs[l].n += n;
        if (bb[0] < segs[l].x0) segs[l].x0 = bb[0]; if (bb[2] > segs[l].x1) segs[l].x1 = bb[2];
        if (bb[1] < segs[l].y0) segs[l].y0 = bb[1]; if (bb[3] > segs[l].y1) segs[l].y1 = bb[3];
    } else {
        segs[nsegs].run = K; segs[nsegs].first = nverts; segs[nsegs].n = n; segs[nsegs].next = -1;
        segs[nsegs].x0 = bb[0]; segs[nsegs].y0 = bb[1]; segs[nsegs].x1 = bb[2]; segs[nsegs].y1 = bb[3];
        if (l >= 0) segs[l].next = nsegs; else run_seg0[K] = nsegs;
        run_segl[K] = nsegs++;
    }
    nverts += n;
}

static int aniso_show(void) { static int z = -1; if (z < 0) z = getenv("RUGRATS_ANISOSHOW") != NULL; return z; }

/* uniforms of the following draws (cbuffer C of gpu_sdl.hlsl); af: alpha = blend factor (colour draw of a semi run) */
static int last_pass, last_af;   /* pushed again after a render pass switch */
static void set_pass(SDL_GPUCommandBuffer *cb, int pass, int af) {
    last_pass = pass; last_af = af;
    const int an = gpu_aniso();
    struct { float rt[4]; uint32_t cfg[4]; float ex[4]; uint32_t cf2[4]; uint32_t cf3[4]; } c = {
        { 2.0f / WS, 2.0f / HS, 1.0f / SI, 0.5f / SI }, { (uint32_t)SI, (uint32_t)pass, 0, 0 },
        { gpu_room_obj_k(), 64.0f * SI * gpu_depth_slope(), (float)gpu_room_obj_span(), gpu_floor_k() },
        { (uint32_t)(an > 1 ? an : 1), (uint32_t)aniso_show(), (uint32_t)gpu_propsort(), 0 }, { (uint32_t)af, 0, (uint32_t)F, 0 } };
    const float hp = 0.5f / (float)F;   /* half a drawn pixel in vertex (scale-S) units */
    memcpy(&c.cf3[1], &hp, 4);
    float pk = gpu_posed_k(), k = gpu_depth_k(), k2 = gpu_objsort_k();
    memcpy(&c.cf2[3], &pk, 4);
    memcpy(&c.cfg[2], &k, 4);
    memcpy(&c.cfg[3], &k2, 4);
    SDL_PushGPUVertexUniformData(cb, 0, &c, sizeof c);
    SDL_PushGPUFragmentUniformData(cb, 0, &c, sizeof c);
}

/* Occlusion boxes (2026-12-13; gpu_d3d11.c hw_occl_add / oc_read, same keys, hash and hold rules): hw_occl_add
   keeps the boxes until the flush; hw_flush uploads them (vertices as float4, one uint4 per box: first vertex, count,
   native rect = vertex bound and scissor) with zeroed answers, and after the room depth pass (early-Z path only, as
   gpu_d3d11.c) ends the render pass for one dispatch of cs_occ over the boxes' area; the answers are copied to one
   of OC_SLOTS download buffers whose fence oc_read checks at the next presents. RUGRATS_OCCLSYNC=1 waits for them
   (same one-present delay every run, as gpu_d3d11.c). No compute pipeline / depth not sampleable = no answers
   (never hidden). */
static int oc_slot(uint32_t key, int make) {
    uint32_t h = (key * 2654435761u) >> 20;
    int old = -1;
    for (int i = 0; i < 16; i++) {
        const int k = (int)((h + (uint32_t)i) & (OC_IDS - 1));
        if (oci[k].key == key) return k;
        if (!oci[k].key || oc_tick - oci[k].res > 600) { if (old < 0) old = k; if (!oci[k].key) break; }
    }
    if (!make || old < 0) return -1;
    memset(&oci[old], 0, sizeof oci[old]); oci[old].key = key;
    return old;
}
void hw_occl_reset(void) {
    memset(oci, 0, sizeof oci);
    for (int k = 0; k < OC_SLOTS; k++) ocs[k].n = 0;   /* answers in flight are dropped */
}
void hw_occl_add(uint32_t id, const HwVert *v, int n, int cx0, int cy0, int cx1, int cy1) {
    if (!S || !oc_pipe || !id || n <= 0 || n > 72 || oc_nb >= OC_BOX || oc_nv + n > OC_V) return;
    for (int k = 0; k < n; k++) { ocv[oc_nv + k][0] = v[k].x; ocv[oc_nv + k][1] = v[k].y; ocv[oc_nv + k][2] = v[k].z; ocv[oc_nv + k][3] = 0; }
    ocb[oc_nb].id = id; ocb[oc_nb].first = oc_nv; ocb[oc_nb].n = n;
    ocb[oc_nb].x0 = cx0; ocb[oc_nb].y0 = cy0; ocb[oc_nb].x1 = cx1; ocb[oc_nb].y1 = cy1;
    oc_nb++; oc_nv += n;
}
int hw_occl_hidden(uint32_t key, int hold) {
    const int id = S && key ? oc_slot(key, 0) : -1;
    if (id < 0 || !oci[id].have || !oci[id].hid) return 0;
    if (oc_tick - oci[id].res > 6) return 0;
    return !oci[id].seen || oc_tick - oci[id].vis > (uint32_t)hold;
}
int hw_occl_seen(uint32_t key, int age) {
    const int id = S && key ? oc_slot(key, 0) : -1;
    return id >= 0 && oci[id].have && !oci[id].hid && oc_tick - oci[id].res <= (uint32_t)age;
}
static void oc_read(int wait_all) {
    if (oc_sync < 0) { const char *e = getenv("RUGRATS_OCCLSYNC"); oc_sync = e ? atoi(e) != 0 : 0; }
    for (int k = 0; k < OC_SLOTS; k++) {
        if (!ocs[k].fence) continue;
        if (oc_sync || wait_all) SDL_WaitForGPUFences(dev, true, &ocs[k].fence, 1);
        else if (!SDL_QueryGPUFence(dev, ocs[k].fence)) continue;
        SDL_ReleaseGPUFence(dev, ocs[k].fence);
        ocs[k].fence = NULL;
        const uint32_t *r = ocs[k].n ? SDL_MapGPUTransferBuffer(dev, ocs[k].tb, false) : NULL;
        if (!r) continue;
        for (int b = 0; b < ocs[k].n; b++) {
            const int id = oc_slot(ocs[k].id[b], 1);
            if (id < 0) continue;
            if (oci[id].have && (int32_t)(ocs[k].tick - oci[id].res) < 0) continue;   /* older than what we have */
            oci[id].have = 1; oci[id].res = ocs[k].tick; oci[id].hid = r[b] == 0;
            if (r[b]) { oci[id].seen = 1; oci[id].vis = ocs[k].tick; }
        }
        SDL_UnmapGPUTransferBuffer(dev, ocs[k].tb);
    }
    if (!wait_all) oc_tick++;
}
/* the box data, with the answers zeroed, in hw_flush's copy pass; 0 = nothing to test */
static int oc_upload(SDL_GPUCopyPass *cp) {
    if (!oc_nb || !oc_pipe || !oc_dsamp) return 0;
    uint8_t *m = SDL_MapGPUTransferBuffer(dev, oc_up, true);
    if (!m) return 0;
    const Uint32 vsz = (Uint32)oc_nv * 16u, dsz = (Uint32)oc_nb * 16u, rsz = (Uint32)oc_nb * 4u;
    memcpy(m, ocv, vsz);
    uint32_t *d = (uint32_t *)(m + OC_V * 16);
    for (int b = 0; b < oc_nb; b++) {   /* rect: the vertices' native bound inside the scissor (empty = never visible) */
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int k = 0; k < ocb[b].n; k++) {
            const float *v = ocv[ocb[b].first + k];
            if (v[0] < x0) x0 = v[0]; if (v[0] > x1) x1 = v[0];
            if (v[1] < y0) y0 = v[1]; if (v[1] > y1) y1 = v[1];
        }
        int a0 = (int)SDL_floorf(x0 / S), b0 = (int)SDL_floorf(y0 / S), a1 = (int)SDL_floorf(x1 / S), b1 = (int)SDL_floorf(y1 / S);
        if (a0 < ocb[b].x0) a0 = ocb[b].x0; if (b0 < ocb[b].y0) b0 = ocb[b].y0;
        if (a1 > ocb[b].x1) a1 = ocb[b].x1; if (b1 > ocb[b].y1) b1 = ocb[b].y1;
        if (a0 < 0) a0 = 0; if (b0 < 0) b0 = 0; if (a1 > 1023) a1 = 1023; if (b1 > 511) b1 = 511;
        ocb[b].r[0] = a0; ocb[b].r[1] = b0; ocb[b].r[2] = a1; ocb[b].r[3] = b1;
        d[b * 4] = (uint32_t)ocb[b].first; d[b * 4 + 1] = (uint32_t)ocb[b].n;
        if (a1 < a0 || b1 < b0) { d[b * 4 + 2] = 1u | 1u << 16; d[b * 4 + 3] = 0; }   /* x0 > x1: no cell */
        else { d[b * 4 + 2] = (uint32_t)a0 | (uint32_t)b0 << 16; d[b * 4 + 3] = (uint32_t)a1 | (uint32_t)b1 << 16; }
    }
    memset(m + OC_V * 16 + OC_BOX * 16, 0, rsz);
    SDL_UnmapGPUTransferBuffer(dev, oc_up);
    SDL_GPUTransferBufferLocation src = { oc_up, 0 };
    SDL_GPUBufferRegion r1 = { oc_vb, 0, vsz };
    SDL_UploadToGPUBuffer(cp, &src, &r1, true);
    src.offset = OC_V * 16; SDL_GPUBufferRegion r2 = { oc_db, 0, dsz };
    SDL_UploadToGPUBuffer(cp, &src, &r2, true);
    src.offset = OC_V * 16 + OC_BOX * 16; SDL_GPUBufferRegion r3 = { oc_res, 0, rsz };
    SDL_UploadToGPUBuffer(cp, &src, &r3, true);
    return 1;
}
/* the test (between render passes, after the room depth pass); returns the slot its answers go to, -1 = none */
static int oc_test(SDL_GPUCommandBuffer *cb) {
    int k = -1;
    for (int i = 0; i < OC_SLOTS && k < 0; i++) if (!ocs[i].fence) k = i;
    if (k < 0) return -1;
    int ax0 = 1 << 30, ay0 = 1 << 30, ax1 = -1, ay1 = -1;
    for (int b = 0; b < oc_nb; b++) {   /* the dispatch covers every box rect */
        const int *r = ocb[b].r;
        if (r[2] < r[0] || r[3] < r[1]) continue;
        if (r[0] < ax0) ax0 = r[0]; if (r[1] < ay0) ay0 = r[1]; if (r[2] > ax1) ax1 = r[2]; if (r[3] > ay1) ay1 = r[3];
    }
    if (ax1 >= ax0) {
        const float hp = 0.5f / (float)F;
        uint32_t u[8] = { (uint32_t)ax0, (uint32_t)ay0, (uint32_t)(ax1 - ax0 + 1), (uint32_t)(ay1 - ay0 + 1),
                          (uint32_t)SI, (uint32_t)oc_nb, 0, (uint32_t)F };
        memcpy(&u[6], &hp, 4);
        SDL_GPUStorageBufferReadWriteBinding rw = { 0 };
        rw.buffer = oc_res;
        SDL_GPUComputePass *c = SDL_BeginGPUComputePass(cb, NULL, 0, &rw, 1);
        if (!c) return -1;
        SDL_BindGPUComputePipeline(c, oc_pipe);
        const SDL_GPUTextureSamplerBinding sb = { dtex, osamp };
        SDL_BindGPUComputeSamplers(c, 0, &sb, 1);
        SDL_GPUBuffer *const ro[2] = { oc_vb, oc_db };
        SDL_BindGPUComputeStorageBuffers(c, 0, ro, 2);
        SDL_PushGPUComputeUniformData(cb, 0, u, sizeof u);
        SDL_DispatchGPUCompute(c, (u[2] + 7) / 8, (u[3] + 7) / 8, 1);
        SDL_EndGPUComputePass(c);
    }
    for (int b = 0; b < oc_nb; b++) ocs[k].id[b] = ocb[b].id;
    ocs[k].n = oc_nb; ocs[k].tick = oc_tick;
    return k;
}

/* RUGRATS_PROF counters (host_sdl.c prints and clears them): flushes, render passes, VRAM copies, downloads */
unsigned gsdl_n_flush, gsdl_n_pass, gsdl_n_copy, gsdl_n_down;
void hw_flush(void) {
    gsdl_n_flush++;
    rd_x0 = 1 << 30; rd_x1 = -1;
    if (!S || !nverts) return;
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    if (!cb) { nverts = nruns = nsegs = 0; return; }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    if (dirty_y0 <= dirty_y1) {
        const Uint32 off = (Uint32)dirty_y0 * 2048u, size = (Uint32)(dirty_y1 - dirty_y0 + 1) * 2048u;
        uint8_t *m = SDL_MapGPUTransferBuffer(dev, vrup, true);
        if (m) {
            memcpy(m, (const uint8_t *)vram + off, size);
            SDL_UnmapGPUTransferBuffer(dev, vrup);
            SDL_GPUTransferBufferLocation src = { vrup, 0 };
            SDL_GPUBufferRegion dst = { vrbuf, off, size };
            SDL_UploadToGPUBuffer(cp, &src, &dst, false);
        }
        dirty_y0 = 1; dirty_y1 = 0;
    }
    {   /* runs get consecutive vertex ranges; segments keep their add order within a run */
        HwVert *dst = SDL_MapGPUTransferBuffer(dev, vup, true);
        if (!dst) { SDL_EndGPUCopyPass(cp); SDL_SubmitGPUCommandBuffer(cb); nverts = nruns = nsegs = 0; return; }
        static int cur[RUN_MAX];
        int off = 0;
        for (int i = 0; i < nruns; i++) { runs[i].first = off; off += runs[i].n; cur[i] = 0; }
        for (int s = 0; s < nsegs; s++) {
            const int r = segs[s].run;
            HwVert *o = dst + runs[r].first + cur[r];
            memcpy(o, verts + segs[s].first, (size_t)segs[s].n * sizeof(HwVert));
            if (!host_gpu_depth_clamp())   /* no depth clamping: keep z inside 0..1 so nothing is clipped away */
                for (int k = 0; k < segs[s].n; k++) o[k].z = o[k].z < 0 ? 0 : o[k].z > 1 ? 1 : o[k].z;
            cur[r] += segs[s].n;
        }
        SDL_UnmapGPUTransferBuffer(dev, vup);
        SDL_GPUTransferBufferLocation src = { vup, 0 };
        SDL_GPUBufferRegion dr = { vbuf, 0, (Uint32)nverts * (Uint32)sizeof(HwVert) };
        SDL_UploadToGPUBuffer(cp, &src, &dr, false);
    }
    {   /* texture pack records, when texpack.c added some */
        size_t rsz = 0;
        const float *r = tex_recs(&rsz);
        if (r && rsz <= TEX_RECS_SIZE) {
            SDL_GPUTransferBufferCreateInfo ti = { 0 };
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; ti.size = (Uint32)rsz;
            SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(dev, &ti);
            uint8_t *m = tb ? SDL_MapGPUTransferBuffer(dev, tb, false) : NULL;
            if (m) {
                memcpy(m, r, rsz);
                SDL_UnmapGPUTransferBuffer(dev, tb);
                SDL_GPUTransferBufferLocation src = { tb, 0 };
                SDL_GPUBufferRegion dr = { recbuf, 0, (Uint32)rsz };
                SDL_UploadToGPUBuffer(cp, &src, &dr, false);
            }
            if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
        }
    }
    const int oc_up_ok = oc_upload(cp);
    int oc_k = -1;   /* readback slot of this flush's box answers */
    SDL_EndGPUCopyPass(cp);
    SDL_GPUBuffer *const fbufs[2] = { vrbuf, recbuf };

    /* render passes: colour (rt) or object depth (oz); oz is read (t1 in D3D11) only while colour is drawn */
    SDL_GPURenderPass *rp = NULL;
    SDL_GPUGraphicsPipeline *bound = NULL;
    int on_oz = -1;
    const SDL_GPUBufferBinding vbb = { vbuf, 0 };
    const SDL_GPUViewport vp = { 0, 0, (float)W, (float)H, 0, 1 };
#define OPEN(z) do { if (on_oz != (z)) { \
        if (rp) SDL_EndGPURenderPass(rp); \
        SDL_GPUColorTargetInfo c_ = { 0 }; \
        c_.texture = (z) ? otex : rt; c_.load_op = SDL_GPU_LOADOP_LOAD; c_.store_op = SDL_GPU_STOREOP_STORE; \
        SDL_GPUDepthStencilTargetInfo d_ = { 0 }; \
        d_.texture = dtex; d_.load_op = SDL_GPU_LOADOP_LOAD; d_.store_op = SDL_GPU_STOREOP_STORE; \
        d_.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE; d_.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE; \
        rp = SDL_BeginGPURenderPass(cb, &c_, 1, dtex ? &d_ : NULL); gsdl_n_pass++; \
        SDL_BindGPUVertexBuffers(rp, 0, &vbb, 1); \
        SDL_GPUTextureSamplerBinding sb_[2] = { { !(z) && otex ? otex : odummy, osamp }, { atlas ? atlas : adummy, lsamp } }; \
        SDL_BindGPUFragmentSamplers(rp, 0, sb_, 2); \
        SDL_BindGPUFragmentStorageBuffers(rp, 0, fbufs, 2); \
        SDL_SetGPUViewport(rp, &vp); \
        set_pass(cb, last_pass, last_af); \
        bound = NULL; on_oz = (z); } } while (0)
#define BIND(p) do { SDL_GPUGraphicsPipeline *p_ = (p); if (p_ && p_ != bound) { SDL_BindGPUGraphicsPipeline(rp, p_); bound = p_; } } while (0)
#define DRAW(i) do { if (bound) SDL_DrawGPUPrimitives(rp, (Uint32)runs[i].n, 1, (Uint32)runs[i].first, 0); } while (0)
    last_pass = last_af = 0;
    OPEN(0);
    /* room test: a depth-only pass of this batch's room pieces and fills first (gpu_d3d11.c hw_flush) */
    const int rtest = gpu_room_test() && dtex;
    /* early-Z depth check (see ps_pw in gpu_sdl.hlsl): only with the room test pass */
    const int ez = rtest && early_z() && fs[SH_PW] && fs[SH_TOE] && fs[SH_OWE] && fs[SH_OCE] && fs[SH_OME];
    if (rtest) {
        int any = 0;
        static int fc = -1;
        if (fc < 0) { const char *e = getenv("RUGRATS_FILLCLEAR"); fc = e ? atoi(e) != 0 : 1; }
        for (int i = 0; i < nruns && !any; i++)
            any = runs[i].dm == HW_DM_WRITE || runs[i].dm == HW_DM_WNT || (fc && runs[i].dm == HW_DM_CLEAR);
        if (any) {
            set_pass(cb, 0, 0);
            for (int i = 0; i < nruns; i++) {
                int m = runs[i].dm == HW_DM_WNT ? HW_DM_WRITE : runs[i].dm;
                if (m != HW_DM_WRITE && m != HW_DM_CLEAR) continue;
                SDL_Rect sc = { runs[i].x0 * SI, runs[i].y0 * SI, (runs[i].x1 - runs[i].x0 + 1) * SI, (runs[i].y1 - runs[i].y0 + 1) * SI };
                if (sc.w <= 0 || sc.h <= 0) continue;
                if (m == HW_DM_WRITE) BIND(pipe(ez ? SH_PW : SH_MAIN, BL_NONE, DS_PRE, !ez));
                else BIND(pipe(SH_MAIN, BL_NONE, DS_WRITE, 0));
                SDL_SetGPUScissor(rp, &sc);
                DRAW(i);
            }
            if (ez && oc_up_ok) {   /* occlusion boxes against this room depth (gpu_d3d11.c oc_draw) */
                SDL_EndGPURenderPass(rp); rp = NULL; on_oz = -1;
                oc_k = oc_test(cb);
                OPEN(0);
            }
        }
    }
    oc_nb = oc_nv = 0;   /* boxes without a room depth pass in this batch get no answer (= not hidden) */
    /* object sort fix (oz, see ps_to): objects test it, TW stores into it, room pieces and fills clear it */
    /* only DM_TW (opt.objsort) ever stores oz: without it the clears and the oz tests do nothing, so skip them all (on
       Android, where objsort is off by default, that is ~30 render passes a frame less). oz starts empty again when
       it comes back on. */
    static int ozon_was = 1;
    const int ozon = otex && fs[SH_TO] && fs[SH_OW] && fs[SH_OC] && fs[SH_OCH] && gpu_objsort_on();
    if (ozon && !ozon_was) {
        if (rp) { SDL_EndGPURenderPass(rp); rp = NULL; on_oz = -1; }
        SDL_GPUColorTargetInfo c0 = { 0 };
        c0.texture = otex; c0.load_op = SDL_GPU_LOADOP_CLEAR; c0.store_op = SDL_GPU_STOREOP_STORE;
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &c0, 1, NULL));
        OPEN(0);
    }
    ozon_was = ozon;
    const int ro = ozon && fs[SH_RT] && fs[SH_RH] && fs[SH_R] && fs[SH_OM] && fs[SH_OMH] && gpu_room_obj();   /* room over object */
    int pass = -1;
    /* oz queue (RUGRATS_OZBATCH, default 1; 0 = one colour <-> oz switch per draw). Each switch between the colour
       and oz targets is a new render pass, and tile GPUs (phones) load and store the whole targets per pass: ~250
       switches a gameplay frame took a Pixel 7 Pro to ~17 fps at 2x and ~4 fps at 5x. oz draws wait in a list and
       go out together in one oz pass only before a colour draw that needs them: one that reads oz (TO, TOE, R, RT,
       RH) or writes depth (the oz draws depth-test) over a pixel a queued oz draw covers (runs_overlap: triangle
       against triangle, as run merging; rectangles alone flushed ~110 times a frame, objects overlap their own
       earlier faces' boxes). Same pixels as 0: the order of the oz draws is kept and nothing in between touches
       their pixels. (2026-12-13: an "all oz first" mode was tried and dropped: faces vanished, e.g. Stu's crate.) */
    static int ozb = -1;
    if (ozb < 0) { const char *e = getenv("RUGRATS_OZBATCH"); ozb = e ? atoi(e) != 0 : 1; }
    static struct { int i, zp, bl, zt, bias, span; SDL_Rect sc; } ozq[RUN_MAX];
    int nozq = 0;
#define OZ_FLUSH() do { if (nozq) { \
        OPEN(1); \
        for (int q_ = 0; q_ < nozq; q_++) { \
            SDL_SetGPUScissor(rp, &ozq[q_].sc); \
            set_pass(cb, 0, 0); \
            BIND(pipe(ozq[q_].zp, ozq[q_].bl, ozq[q_].zt ? DS_TEST : DS_OFF, ozq[q_].bias)); \
            DRAW(ozq[q_].i); \
            if (ozq[q_].span) { set_pass(cb, 3, 0); BIND(pipe(ozq[q_].zp, BL_MIN, ozq[q_].zt ? DS_TEST : DS_OFF, ozq[q_].bias)); DRAW(ozq[q_].i); } \
        } \
        nozq = 0; pass = -1; } } while (0)
    for (int i = 0; i < nruns; i++) {
        const int dmode = runs[i].dm;
        const int tst = dmode == HW_DM_TEST || dmode == HW_DM_TW || (rtest && dmode == HW_DM_WRITE);
        const int wr = !rtest && (dmode == HW_DM_WRITE || dmode == HW_DM_WNT || dmode == HW_DM_CLEAR);
        const int hud = dmode == HW_DM_HUD, htst = dmode == HW_DM_HTEST || (rtest && dmode == HW_DM_WNT);
        const int ds = tst || htst ? DS_TEST : wr || hud ? DS_WRITE : DS_OFF;
        const int obj = dmode == HW_DM_TEST || dmode == HW_DM_TW;
        const int room = ro && (dmode == HW_DM_WRITE || (dmode == HW_DM_WNT && gpu_room_obj_wnt()));   /* skips nearer object pixels */
        const int sh = ez ? (htst ? (room ? SH_RH : SH_H) : obj && ozon ? SH_TOE : room ? SH_R : SH_MAIN)
                          : (htst ? (room ? SH_RH : SH_H) : obj && ozon ? SH_TO : tst ? (room ? SH_RT : SH_TEST) : room ? SH_R : SH_MAIN);
        const int bias = wr && dmode != HW_DM_CLEAR;
        SDL_Rect sc = { runs[i].x0 * SI, runs[i].y0 * SI, (runs[i].x1 - runs[i].x0 + 1) * SI, (runs[i].y1 - runs[i].y0 + 1) * SI };
        if (sc.w <= 0 || sc.h <= 0) continue;
        if (nozq && (sh == SH_TO || sh == SH_TOE || sh == SH_R || sh == SH_RT || sh == SH_RH || ds == DS_WRITE))
            for (int q = nozq - 1; q >= 0; q--)
                if (SDL_HasRectIntersection(&sc, &ozq[q].sc) && runs_overlap(i, ozq[q].i)) { OZ_FLUSH(); break; }
        OPEN(0);
        SDL_SetGPUScissor(rp, &sc);
        if (!runs[i].sub) {
            if (runs[i].semi) {
                if (pass != 10) { set_pass(cb, 0, 1); pass = 10; }
                BIND(pipe(sh, BL_SEMI, ds, bias));
                DRAW(i);
                set_pass(cb, 0, 0); pass = 0;
                BIND(pipe(sh, BL_MASK, ds, bias));
                DRAW(i);
            } else {
                if (pass != 0) { set_pass(cb, 0, 0); pass = 0; }
                BIND(pipe(sh, BL_OPAQUE, ds, bias));
                DRAW(i);
            }
        } else {
            set_pass(cb, 1, 0);   /* opaque texels */
            BIND(pipe(sh, BL_OPAQUE, ds, bias));
            DRAW(i);
            set_pass(cb, 2, 0);   /* semi texels: back - front */
            BIND(pipe(sh, BL_SUB, ds, bias));
            DRAW(i);
            pass = 2;
        }
        /* oz draw after the colour draw, with the same depth test: TW stores (MAX), room / fills clear (where painted) */
        const int m = dmode;
        if (ozon && !runs[i].sub && (m == HW_DM_TW || m == HW_DM_WRITE || m == HW_DM_WNT || m == HW_DM_CLEAR)) {
            const int rm = ro && (m == HW_DM_WRITE || (m == HW_DM_WNT && gpu_room_obj_wnt()));   /* room mark (MAX) instead of a clear */
            const int zp = m == HW_DM_TW ? (ez ? SH_OWE : SH_OW) : (m == HW_DM_WNT && rtest) ? (rm ? SH_OMH : SH_OCH) :
                           rm ? (ez ? SH_OME : SH_OM) : ez ? SH_OCE : SH_OC;
            const int zt = m == HW_DM_TW || (rtest && (m == HW_DM_WRITE || m == HW_DM_WNT));
            if (ozb) {
                ozq[nozq].i = i; ozq[nozq].zp = zp; ozq[nozq].bl = m == HW_DM_TW || rm ? BL_MAX : BL_OPAQUE;
                ozq[nozq].zt = zt; ozq[nozq].bias = bias; ozq[nozq].span = rm && gpu_room_obj_span(); ozq[nozq].sc = sc;
                nozq++;
                continue;
            }
            OPEN(1);
            SDL_SetGPUScissor(rp, &sc);
            if (pass != 0) { set_pass(cb, 0, 0); pass = 0; }
            BIND(pipe(zp, m == HW_DM_TW || rm ? BL_MAX : BL_OPAQUE, zt ? DS_TEST : DS_OFF, bias));
            DRAW(i);
            if (rm && gpu_room_obj_span()) {   /* second mark (MIN): object values nearer than the whole polygon */
                set_pass(cb, 3, 0); pass = -1;
                BIND(pipe(zp, BL_MIN, zt ? DS_TEST : DS_OFF, bias));
                DRAW(i);
            }
        }
    }
    OZ_FLUSH();
#undef OZ_FLUSH
#undef OPEN
#undef BIND
#undef DRAW
    if (rp) SDL_EndGPURenderPass(rp);
    if (oc_k >= 0) {   /* answers to the slot's download buffer; its fence says when they are there */
        SDL_GPUCopyPass *c2 = SDL_BeginGPUCopyPass(cb);
        SDL_GPUBufferRegion src = { oc_res, 0, (Uint32)ocs[oc_k].n * 4u };
        SDL_GPUTransferBufferLocation dst = { ocs[oc_k].tb, 0 };
        SDL_DownloadFromGPUBuffer(c2, &src, &dst);
        SDL_EndGPUCopyPass(c2);
        ocs[oc_k].fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    } else SDL_SubmitGPUCommandBuffer(cb);
    nverts = nruns = nsegs = 0;
}

static void copy_piece(SDL_GPUCommandBuffer *cb, int sx, int sy, int dx, int dy, int w, int h) {
    if (sx + w > 1024) { int a = 1024 - sx; copy_piece(cb, sx, sy, dx, dy, a, h); copy_piece(cb, 0, sy, (dx + a) & 1023, dy, w - a, h); return; }
    if (dx + w > 1024) { int a = 1024 - dx; copy_piece(cb, sx, sy, dx, dy, a, h); copy_piece(cb, (sx + a) & 1023, sy, 0, dy, w - a, h); return; }
    if (sy + h > 512) { int a = 512 - sy; copy_piece(cb, sx, sy, dx, dy, w, a); copy_piece(cb, sx, 0, dx, (dy + a) & 511, w, h - a); return; }
    if (dy + h > 512) { int a = 512 - dy; copy_piece(cb, sx, sy, dx, dy, w, a); copy_piece(cb, sx, (sy + a) & 511, dx, 0, w, h - a); return; }
    const int pw = w * SI, ph = h * SI;
    if (pw <= 0 || ph <= 0) return;
    gsdl_n_copy++;
    if (!scratch || scratch_w < pw || scratch_h < ph) {
        if (scratch) SDL_ReleaseGPUTexture(dev, scratch);
        int nw = pw > scratch_w ? pw : scratch_w, nh = ph > scratch_h ? ph : scratch_h;
        SDL_GPUTextureCreateInfo t = { 0 };
        t.type = SDL_GPU_TEXTURETYPE_2D; t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        t.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER; t.width = (Uint32)nw; t.height = (Uint32)nh;
        t.layer_count_or_depth = 1; t.num_levels = 1; t.sample_count = SDL_GPU_SAMPLECOUNT_1;
        scratch = SDL_CreateGPUTexture(dev, &t);
        if (!scratch) { scratch_w = scratch_h = 0; return; }
        scratch_w = nw; scratch_h = nh;
    }
    /* two copy passes: the second reads what the first wrote */
    SDL_GPUTextureLocation a = { rt, 0, 0, (Uint32)(sx * SI), (Uint32)(sy * SI), 0 }, b = { scratch, 0, 0, 0, 0, 0 };
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_CopyGPUTextureToTexture(cp, &a, &b, (Uint32)pw, (Uint32)ph, 1, false);
    SDL_EndGPUCopyPass(cp);
    SDL_GPUTextureLocation c = { rt, 0, 0, (Uint32)(dx * SI), (Uint32)(dy * SI), 0 };
    cp = SDL_BeginGPUCopyPass(cb);
    SDL_CopyGPUTextureToTexture(cp, &b, &c, (Uint32)pw, (Uint32)ph, 1, false);
    SDL_EndGPUCopyPass(cp);
}

/* VRAM -> VRAM copy of the detailed pixels (mask bits are not checked here) */
void hw_copy(int sx, int sy, int dx, int dy, int w, int h) {
    if (!S) return;
    hw_flush();
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    if (!cb) return;
    copy_piece(cb, sx, sy, dx, dy, w, h);
    SDL_SubmitGPUCommandBuffer(cb);
    hw_mark(dy, dy + h - 1);
}

/* supersampling: scale-S rect x, y, w, h of rt1 = the F x F average of rt (ps_res); nothing with F 1 */
static void resolve(SDL_GPUCommandBuffer *cb, int x, int y, int w, int h) {
    if (F <= 1 || !rt1) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > WS) w = WS - x;
    if (y + h > HS) h = HS - y;
    if (w <= 0 || h <= 0) return;
    if (!pipe_res) {
        SDL_GPUColorTargetDescription ct = { 0 };
        ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        SDL_GPUGraphicsPipelineCreateInfo i = { 0 };
        i.vertex_shader = vs_r; i.fragment_shader = fs_r;
        i.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        i.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        i.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        i.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        i.target_info.color_target_descriptions = &ct;
        i.target_info.num_color_targets = 1;
        pipe_res = SDL_CreateGPUGraphicsPipeline(dev, &i);
        if (!pipe_res) { rt_logf("sdlgpu: resolve pipeline: %s\n", SDL_GetError()); return; }
    }
    SDL_GPUColorTargetInfo c = { 0 };
    c.texture = rt1; c.load_op = SDL_GPU_LOADOP_LOAD; c.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &c, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, pipe_res);
    SDL_GPUTextureSamplerBinding sb = { rt, osamp };
    SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
    const SDL_GPUViewport vp = { 0, 0, (float)WS, (float)HS, 0, 1 };
    SDL_SetGPUViewport(rp, &vp);
    SDL_Rect sc = { x, y, w, h };
    SDL_SetGPUScissor(rp, &sc);
    set_pass(cb, 0, 0);   /* cf3.z = F */
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
}

/* the scale-S picture: rt1 with supersampling, else rt itself */
static SDL_GPUTexture *pic(void) { return F > 1 && rt1 ? rt1 : rt; }

/* rect x, y, w, h of the scale-S picture -> CPU (RGBA8, row pitch w * 4), resolved first; waits for the GPU.
   NULL = failed. */
static const uint8_t *download(int x, int y, int w, int h) {
    gsdl_n_down++;
    const Uint32 need = (Uint32)w * (Uint32)h * 4u;
    if (!down || down_size < need) {
        if (down) SDL_ReleaseGPUTransferBuffer(dev, down);
        SDL_GPUTransferBufferCreateInfo t = { 0 };
        t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD; t.size = need;
        down = SDL_CreateGPUTransferBuffer(dev, &t);
        down_size = down ? need : 0;
        if (!down) return NULL;
    }
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    if (!cb) return NULL;
    resolve(cb, x, y, w, h);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTextureRegion src = { pic(), 0, 0, (Uint32)x, (Uint32)y, 0, (Uint32)w, (Uint32)h, 1 };
    SDL_GPUTextureTransferInfo dst = { down, 0, (Uint32)w, (Uint32)h };
    SDL_DownloadFromGPUTexture(cp, &src, &dst);
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *f = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    if (!f) return NULL;
    SDL_WaitForGPUFences(dev, true, &f, 1);
    SDL_ReleaseGPUFence(dev, f);
    return SDL_MapGPUTransferBuffer(dev, down, false);
}

static inline uint16_t to15(const uint8_t *s) {
    unsigned r = (s[0] * 31u + 127) / 255, g = (s[1] * 31u + 127) / 255, b = (s[2] * 31u + 127) / 255;
    return (uint16_t)(r | g << 5 | b << 10 | (s[3] >= 128 ? 0x8000 : 0));
}

const uint16_t *hw_readback(void) {
    if (!S) return NULL;
    hw_flush();
    if (!rb_buf) rb_buf = malloc((size_t)WS * HS * 2);
    if (!rb_buf) return NULL;
    const uint8_t *m = download(0, 0, WS, HS);
    if (!m) return NULL;
    for (size_t i = 0, n = (size_t)WS * HS; i < n; i++) rb_buf[i] = to15(m + i * 4);
    SDL_UnmapGPUTransferBuffer(dev, down);
    return rb_buf;
}

int hw_read_rgb32(int x, int y, int w, int h, uint32_t *out) {   /* not here yet: the caller uses hw_readback */
    (void)x; (void)y; (void)w; (void)h; (void)out;
    return 0;
}

/* native rect x0..x1, y0..y1 as native 15-bit pixels (the top-left hi-res pixel of each S x S block), pitch 1024 */
int hw_read_native(int x0, int y0, int x1, int y1, uint16_t *out) {
    if (!S || x0 > x1 || y0 > y1) return 0;
    hw_flush();
    const int w = (x1 - x0 + 1) * S, h = (y1 - y0 + 1) * S;
    const uint8_t *m = download(x0 * S, y0 * S, w, h);
    if (!m) return 0;
    for (int y = y0; y <= y1; y++) {
        const uint8_t *row = m + (size_t)((y - y0) * S) * (size_t)w * 4;
        for (int x = x0; x <= x1; x++) out[y * 1024 + x] = to15(row + (size_t)((x - x0) * S) * 4);
    }
    SDL_UnmapGPUTransferBuffer(dev, down);
    return 1;
}

/* an RGBA8 texture w x h that our pipelines draw into and the renderer shows (*pt); kept while the size stays */
static int aa_tex(SDL_Renderer *ren, SDL_GPUTexture **t, SDL_Texture **pt, int *tw, int *th, int w, int h) {
    if (*t && *tw == w && *th == h) return 1;
    if (*pt) SDL_DestroyTexture(*pt);
    if (*t) { SDL_WaitForGPUIdle(dev); SDL_ReleaseGPUTexture(dev, *t); }
    *pt = NULL; *t = NULL; *tw = *th = 0;
    SDL_GPUTextureCreateInfo c = { 0 };
    c.type = SDL_GPU_TEXTURETYPE_2D; c.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    c.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    c.width = (Uint32)w; c.height = (Uint32)h; c.layer_count_or_depth = 1; c.num_levels = 1;
    c.sample_count = SDL_GPU_SAMPLECOUNT_1;
    if (!(*t = SDL_CreateGPUTexture(dev, &c))) return 0;
    SDL_PropertiesID pr = SDL_CreateProperties();
    SDL_SetPointerProperty(pr, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, *t);
    SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888);
    SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
    SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
    *pt = SDL_CreateTextureWithProperties(ren, pr);
    SDL_DestroyProperties(pr);
    if (!*pt) { SDL_ReleaseGPUTexture(dev, *t); *t = NULL; return 0; }
    SDL_SetTextureBlendMode(*pt, SDL_BLENDMODE_NONE);   /* colour already * 248/255 (cv), alpha 1 */
    *tw = w; *th = h;
    return 1;
}

static SDL_GPUGraphicsPipeline *aa_pipe(SDL_GPUShader *f) {
    SDL_GPUColorTargetDescription ct = { 0 };
    ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipelineCreateInfo i = { 0 };
    i.vertex_shader = vs_p; i.fragment_shader = f;
    i.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    i.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    i.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    i.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    i.target_info.color_target_descriptions = &ct;
    i.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(dev, &i);
    if (!p) rt_logf("sdlgpu: present filter pipeline: %s\n", SDL_GetError());
    return p;
}

/* one full-texture draw of filter p from src (sampler smp) into dst (w x h) with uniforms u (cbuffer A) */
static void aa_draw(SDL_GPUCommandBuffer *cb, SDL_GPUGraphicsPipeline *p, SDL_GPUTexture *src, SDL_GPUSampler *smp,
                    SDL_GPUTexture *dst, int w, int h, const void *u, Uint32 usize) {
    SDL_GPUColorTargetInfo c = { 0 };
    c.texture = dst; c.load_op = SDL_GPU_LOADOP_DONT_CARE; c.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &c, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, p);
    SDL_GPUTextureSamplerBinding sb = { src, smp };
    SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
    const SDL_GPUViewport vp = { 0, 0, (float)w, (float)h, 0, 1 };
    SDL_SetGPUViewport(rp, &vp);
    SDL_PushGPUFragmentUniformData(cb, 0, u, usize);
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
}

/* present_d3d11.c aa_present for the scale-S picture: rect (px, py, pw, ph) in its pixels into the window rect.
   smooth bits 1-2 = aa mode: 1 Downsample: area filter on the axes the window shrinks (the other axis Sharp /
   Smooth), only when something shrinks; 2 + FXAA at source size first. 0 = the plain path should draw. */
static int aa_present(SDL_Renderer *ren, int px, int py, int pw, int ph, int dx, int dy, int dw, int dh, int smooth) {
    const int aa = (smooth >> 1) & 3, sm = smooth & 1;
    if (!aa || dw <= 0 || dh <= 0 || !vs_p || !fs_area || !fs_fxaa || !lsamp) return 0;
    const int down = pw > dw || ph > dh;
    if (aa == 1 && !down) return 0;
    if (!pipe_area && !(pipe_area = aa_pipe(fs_area))) return 0;
    if (!pipe_fxaa && !(pipe_fxaa = aa_pipe(fs_fxaa))) return 0;
    if (aa >= 2 && !aa_tex(ren, &fx, &fx_ptex, &fx_w, &fx_h, pw, ph)) return 0;
    if (down && !aa_tex(ren, &ar, &ar_ptex, &ar_w, &ar_h, dw, dh)) return 0;
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    if (!cb) return 0;
    resolve(cb, px, py, pw, ph);
    struct { float sa[4], sb[4]; uint32_t sm[4]; } u = { { (float)px, (float)py, (float)pw, (float)ph }, { 0 }, { (uint32_t)sm, 2, 0, 0 } };
    SDL_GPUTexture *src = pic();
    int tw = WS, th = HS;
    if (aa >= 2) {
        u.sb[0] = (float)pw; u.sb[1] = (float)ph; u.sb[2] = (float)tw; u.sb[3] = (float)th;
        aa_draw(cb, pipe_fxaa, src, lsamp, fx, pw, ph, &u, sizeof u);
        src = fx; tw = pw; th = ph;
        u.sa[0] = u.sa[1] = 0; u.sm[1] = 0;
    }
    if (down) {
        u.sb[0] = (float)dw; u.sb[1] = (float)dh; u.sb[2] = (float)tw; u.sb[3] = (float)th;
        aa_draw(cb, pipe_area, src, osamp, ar, dw, dh, &u, sizeof u);
    }
    SDL_SubmitGPUCommandBuffer(cb);
    SDL_Texture *t = down ? ar_ptex : fx_ptex;
    SDL_SetTextureScaleMode(t, down ? SDL_SCALEMODE_NEAREST : sm ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_FRect dst = { (float)dx, (float)dy, (float)dw, (float)dh };
    SDL_RenderTexture(ren, t, NULL, &dst);
    return 1;
}

/* the native display rect sx, sy, w, h of the target into the window rect dx, dy, dw, dh (the host clears and
   presents around it). smooth: bit 0 = linear, bits 1-2 = anti-aliasing mode (D3D_AA, aa_present: area / FXAA as
   present_d3d11.c; Downsample with nothing to shrink draws plain, like it). The target holds
   5-bit value / 31: colour mod 248 shows 31 as 248 like the PS1 (present_d3d11.c * 248 / 255). sync / tear: the
   host sets the renderer's VSync. A rect past the VRAM edge is clamped. */
void hw_present(int sx, int sy, int w, int h, int dx, int dy, int dw, int dh, int smooth, int sync, int tear) {
    (void)sync; (void)tear;
    if (!S) return;
    oc_read(0);
    hw_flush();
    SDL_Renderer *ren = (SDL_Renderer *)host_gpu_renderer();
    if (!ren) return;
    if (!ptex) {
        SDL_PropertiesID pr = SDL_CreateProperties();
        SDL_SetPointerProperty(pr, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, pic());
        SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888);   /* = R8G8B8A8 */
        SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
        SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, WS);
        SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, HS);
        ptex = SDL_CreateTextureWithProperties(ren, pr);
        SDL_DestroyProperties(pr);
        if (!ptex) { rt_logf("sdlgpu: no present texture (%s)\n", SDL_GetError()); return; }
        SDL_SetTextureBlendMode(ptex, SDL_BLENDMODE_NONE);   /* alpha is the mask bit */
        SDL_SetTextureColorMod(ptex, 248, 248, 248);
    }
    SDL_SetTextureScaleMode(ptex, (smooth & 1) ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + w > 1024) w = 1024 - sx;
    if (sy + h > 512) h = 512 - sy;
    if (w <= 0 || h <= 0) return;
    if (aa_present(ren, sx * S, sy * S, w * S, h * S, dx, dy, dw, dh, smooth)) return;   /* resolves itself */
    if (F > 1) {   /* average only the shown rect */
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        if (cb) { resolve(cb, sx * S, sy * S, w * S, h * S); SDL_SubmitGPUCommandBuffer(cb); }
    }
    SDL_FRect src = { (float)(sx * S), (float)(sy * S), (float)(w * S), (float)(h * S) };
    SDL_FRect dst = { (float)dx, (float)dy, (float)dw, (float)dh };
    SDL_RenderTexture(ren, ptex, &src, &dst);
}

double hw_gpu_ms(void) { return 0; }
#endif /* PLAT_SDLGPU */
