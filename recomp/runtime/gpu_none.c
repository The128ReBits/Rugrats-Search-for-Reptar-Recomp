/* Builds without the D3D11 renderer (every non-Windows build, and Windows with build.py --no-d3d11): the entry points
   gpu_d3d11.c and texpack.c give the rest of the runtime, as stubs. hw_begin says "not available", so gpu.c draws
   with the CPU renderer (gpu_set_scale) and never calls the other hw_* functions; texture packs need the GPU
   renderer, so a pack folder counts 0 textures and dump mode does nothing. A portable GPU renderer (SDL_GPU or
   OpenGL ES) would replace this file. Compiles to nothing when PLAT_D3D11 is set (plat.h) or PLAT_SDLGPU (build.py
   --sdlgpu: gpu_sdl.c gives the hw_* part, texpack.c the texture packs). */
#include "plat.h"
#if !defined(PLAT_D3D11) && !defined(PLAT_SDLGPU)
#include <stddef.h>
#include "hw.h"
#include "gpu_d3d11.h"
#include "savestate.h"

/* ---- gpu_d3d11.c ---- */
int hw_begin(int s) { (void)s; return 0; }
void hw_end(void) {}
int hw_scale(void) { return 0; }
int hw_samples_req(void) { return 1; }
int hw_samples(void) { return 0; }
void hw_add(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1) {
    (void)v; (void)n; (void)sub; (void)dm; (void)cx0; (void)cy0; (void)cx1; (void)cy1;
}
void hw_note_read(int x0, int y0, int x1, int y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
void hw_guard(int x0, int y0, int x1, int y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
void hw_mark(int y0, int y1) { (void)y0; (void)y1; }
void hw_copy(int sx, int sy, int dx, int dy, int w, int h) { (void)sx; (void)sy; (void)dx; (void)dy; (void)w; (void)h; }
void hw_flush(void) {}
const uint16_t *hw_readback(void) { return NULL; }   /* gpu_vram_hr falls back to the CPU picture */
int hw_read_rgb32(int x, int y, int w, int h, uint32_t *out) { (void)x; (void)y; (void)w; (void)h; (void)out; return 0; }
int hw_read_native(int x0, int y0, int x1, int y1, uint16_t *out) { (void)x0; (void)y0; (void)x1; (void)y1; (void)out; return 0; }
void hw_present(int sx, int sy, int w, int h, int dx, int dy, int dw, int dh, int smooth, int sync, int tear) {
    (void)sx; (void)sy; (void)w; (void)h; (void)dx; (void)dy; (void)dw; (void)dh; (void)smooth; (void)sync; (void)tear;
}
void hw_occl_add(uint32_t id, const HwVert *v, int n, int cx0, int cy0, int cx1, int cy1) {
    (void)id; (void)v; (void)n; (void)cx0; (void)cy0; (void)cx1; (void)cy1;
}
int hw_occl_hidden(uint32_t id, int hold) { (void)id; (void)hold; return 0; }
int hw_occl_seen(uint32_t id, int age) { (void)id; (void)age; return 0; }
void hw_occl_reset(void) {}
double hw_gpu_ms(void) { return 0; }

/* ---- texpack.c ---- */
int tex_add_folder(const char *dir) {
    static int said;
    if (!said++) rt_logf("textures: texture packs need the D3D11 renderer, not in this build (%s skipped)\n", dir);
    return 0;
}
void tex_init(int dump) { if (dump) rt_logf("textures: dump mode needs the D3D11 renderer, not in this build\n"); }
void tex_set_dump(int on) { (void)on; }
int tex_count(void) { return 0; }
void tex_level(void) {}
void tex_frame(void) {}
void tex_upload(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void tex_fill(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void tex_copy(int sx, int sy, int dx, int dy, int w, int h) { (void)sx; (void)sy; (void)dx; (void)dy; (void)w; (void)h; }
void tex_tag(HwVert *t, int dx0, int dy0, int dx1, int dy1) { (void)t; (void)dx0; (void)dy0; (void)dx1; (void)dy1; }
void tex_bind(void *ctx) { (void)ctx; }
void tex_state(StateIO *s) { (void)s; }   /* texpack.c stores no fields (it only drops its cache on a load) */
#endif
