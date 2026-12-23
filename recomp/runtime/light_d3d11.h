/* Light over the finished picture (light_d3d11.c), D3D11 renderer only. */
#ifndef LIGHT_D3D11_H
#define LIGHT_D3D11_H
#include <d3d11.h>

typedef struct {
    ID3D11ShaderResourceView *pic, *room, *obj;   /* resolved picture; depth of the room / of the objects (iz, see gpu_d3d11.c) */
    int ms;                                       /* the depths have several samples per pixel */
    float room_k, obj_k;                          /* gaps the two depths were stored with */
    int s;                                        /* picture pixels per PS1 pixel */
    int x, y, w, h;                               /* the shown region, in picture pixels */
} LightIn;

/* the region with every light option that is on (w x h texture), NULL = none is on or possible: show the picture as it is */
ID3D11ShaderResourceView *light_view(const LightIn *in);
ID3D11Texture2D *light_picture(void);             /* what light_view drew last */
void light_free(void);                            /* the picture's size changed */
#endif
