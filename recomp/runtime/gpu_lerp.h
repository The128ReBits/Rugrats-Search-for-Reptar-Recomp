/* Smooth motion (gpu_lerp.c): pictures between two frames of the game. */
#ifndef GPU_LERP_H
#define GPU_LERP_H
#include <stdint.h>
#include "gpu_d3d11.h"
#include "plat.h"

/* object-space vertex -> id carried with its screen position (gte.c rtp, gpu.c TagP); exact in a float, 0 = none */
static inline uint32_t lerp_vid(int x, int y, int z) {
    uint32_t h = ((uint32_t)(uint16_t)x | (uint32_t)(uint16_t)y << 16) * 0x9E3779B1u ^ (uint32_t)(uint16_t)z * 0x85EBCA6Bu;
    h ^= h >> 15; h *= 0xC2B2AE35u; h ^= h >> 13;
    return 1 + h % 0xFFFFFEu;
}

#ifdef PLAT_D3D11
int lerp_on(void);                                           /* the option, with a renderer that can do it */
void lerp_reset(void);                                       /* forget everything (renderer or scale change) */
void lerp_ids(uint32_t a, uint32_t b, uint32_t c);           /* vertex ids of the next triangle recorded */
int lerp_note(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1);   /* a draw goes to the picture; 1: kept for later, do not draw it now */
void lerp_read(int x0, int y0, int x1, int y1);              /* native VRAM the last draws read */
void lerp_write(int x0, int y0, int x1, int y1);             /* native VRAM is about to change */
void lerp_copy(int sx, int sy, int dx, int dy, int w, int h);   /* a VRAM copy of the detailed pixels is about to run */
void lerp_exact(void);                                       /* the detailed pixels are about to be read: as the game drew them */
void lerp_flip(uint64_t now);                                /* the game shows its other buffer */
int lerp_present(int s, int *sx, int *sy, int w, int h);   /* 1: the picture to show is at *sx, *sy */

/* the renderer: queue a draw as it is (no recording, no bookkeeping of the game's picture) */
void hw_queue(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1);
void hw_queue_read(int x0, int y0, int x1, int y1);
#else   /* the other renderers do not have it yet */
static inline void lerp_reset(void) {}
static inline void lerp_ids(uint32_t a, uint32_t b, uint32_t c) { (void)a; (void)b; (void)c; }
static inline void lerp_read(int x0, int y0, int x1, int y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
static inline void lerp_flip(uint64_t now) { (void)now; }
#endif
#endif
