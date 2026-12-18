/* SDL 3.4 names for builds against older SDL3 headers (Linux: the distro's SDL 3.2, so the game runs with any
   SDL3 >= 3.2 the player has). With 3.4 headers this file adds nothing.
   The GPU renderer (gpu_sdl.c, texture packs) needs SDL 3.4 at run time: host_sdl.c only turns it on with
   SDL_GetVersion() >= 3.4, so the functions below, looked up in the loaded libSDL3 on first use, are then there.
   Without them they fail like SDL does (NULL / false + SDL_GetError). */
#ifndef SDL34_H
#define SDL34_H
#include <SDL3/SDL.h>
#if !SDL_VERSION_ATLEAST(3, 4, 0)
#define SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN "SDL.gpu.device.create.feature.clip_distance"
#define SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN "SDL.gpu.device.create.feature.depth_clamping"
#define SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN "SDL.gpu.device.create.feature.indirect_draw_first_instance"
#define SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN "SDL.gpu.device.create.feature.anisotropy"
#define SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER "SDL.texture.create.gpu.texture"

static inline SDL_FunctionPointer sdl34_fn(const char *name) {
    static SDL_SharedObject *so;
    if (!so) so = SDL_LoadObject("libSDL3.so.0");
    SDL_FunctionPointer f = so ? SDL_LoadFunction(so, name) : NULL;
    if (!f) SDL_SetError("%s needs SDL 3.4", name);
    return f;
}
static inline SDL_Renderer *sdl34_CreateGPURenderer(SDL_GPUDevice *d, SDL_Window *w) {
    static SDL_Renderer *(SDLCALL *f)(SDL_GPUDevice *, SDL_Window *);
    if (!f) f = (SDL_Renderer *(SDLCALL *)(SDL_GPUDevice *, SDL_Window *))sdl34_fn("SDL_CreateGPURenderer");
    return f ? f(d, w) : NULL;
}
static inline SDL_Surface *sdl34_LoadPNG(const char *file) {
    static SDL_Surface *(SDLCALL *f)(const char *);
    if (!f) f = (SDL_Surface *(SDLCALL *)(const char *))sdl34_fn("SDL_LoadPNG");
    return f ? f(file) : NULL;
}
static inline bool sdl34_SavePNG(SDL_Surface *s, const char *file) {
    static bool (SDLCALL *f)(SDL_Surface *, const char *);
    if (!f) f = (bool (SDLCALL *)(SDL_Surface *, const char *))sdl34_fn("SDL_SavePNG");
    return f ? f(s, file) : false;
}
static inline SDL_Surface *sdl34_LoadPNG_IO(SDL_IOStream *src, bool closeio) {
    static SDL_Surface *(SDLCALL *f)(SDL_IOStream *, bool);
    if (!f) f = (SDL_Surface *(SDLCALL *)(SDL_IOStream *, bool))sdl34_fn("SDL_LoadPNG_IO");
    if (!f && closeio) SDL_CloseIO(src);
    return f ? f(src, closeio) : NULL;
}
#define SDL_CreateGPURenderer sdl34_CreateGPURenderer
#define SDL_LoadPNG_IO sdl34_LoadPNG_IO
#define SDL_LoadPNG sdl34_LoadPNG
#define SDL_SavePNG sdl34_SavePNG
#endif
#endif
