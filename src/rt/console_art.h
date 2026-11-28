#ifndef CONSOLE_ART_H
#define CONSOLE_ART_H
#include <stdint.h>
/* the console band under the 3D in the split panel layout, in window pixels */
typedef struct {
    float scale;          /* window pixels per 640-screen pixel */
    int l0, l1, r0, r1;   /* the left and the right gap (x) */
    int gap_h;            /* height of the panel rows (the gaps); below them the bottom strip */
    int mid0, mid1;       /* the bottom strip's middle (the subtitle line) */
} ConsoleGeom;
void console_art_draw(uint32_t *px, int w, int h, int pitch, const ConsoleGeom *g, int tick);
void hud_clear(uint32_t *px, int w, int h, int pitch);
void hud_frame(uint32_t *px, int w, int h, int pitch, int x0, int y0, int x1, int y1,
               int right, const char *label, float s, int tick, int hot);
void hud_label(uint32_t *px, int w, int h, int pitch, int x, int y, const char *label, float s, int right);
#endif
