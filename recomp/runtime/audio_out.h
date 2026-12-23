/* The last step of the sound, shared by the Windows and SDL hosts: the emulated SPU pushes a block per vblank, the sound
   card pulls small ones at its own pace. No platform code here; the host serialises push and pull. */
#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H
#include <stdint.h>

void ao_push(const int16_t *lr, int frames);
void ao_pull(int16_t *lr, int frames);   /* always fills lr */
int ao_queued(void);                     /* frames waiting */

typedef struct {
    uint32_t stretched;   /* repeats spliced in because the game was running late */
    uint32_t cut;         /* pieces spliced out because it was ahead (fast-forward) */
    uint32_t stalls;      /* faded to silence: nothing had come for ~1/6 s */
} AoStats;
extern AoStats ao_stats;
#endif
