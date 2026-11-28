/* The console band of the split panel layout (widescreen, Video > Panels >
 * Split to the sides): between the officer panel, the middle panels and the
 * inventory the gaps get LCARS-style console art in the Next Generation
 * colours - elbows, coloured bars, numbered buttons, number readouts that
 * tick, status lights and a level bar.  Drawn in software at the window's
 * own pixel size (no scaling), redrawn when the size or the tick changes. */
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "console_art.h"

#define C_ORANGE 0xffff9c3cu
#define C_PEACH  0xffffcc99u
#define C_LILAC  0xffcc99ccu
#define C_PURPLE 0xff9977bbu
#define C_BLUE   0xff99aaffu
#define C_RED    0xffcc6666u
#define C_GOLD   0xffffaa00u
#define C_TAN    0xffd6a463u
#define C_DARK   0xff15151cu
#define C_EDGE   0xff4a4a55u
#define C_BLACK  0xff000000u

typedef struct { uint32_t *px; int w, h, pitch; } Canvas;

static void fill(Canvas *c, int x0, int y0, int x1, int y1, uint32_t col)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) c->px[(size_t)y * c->pitch + x] = col;
}

/* corner masks for round(): 1 top-left, 2 top-right, 4 bottom-left, 8 bottom-right */
static void round_rect(Canvas *c, int x0, int y0, int x1, int y1, int r, int corners, uint32_t col)
{
    if (x1 <= x0 || y1 <= y0) return;
    if (r * 2 > x1 - x0) r = (x1 - x0) / 2;
    if (r * 2 > y1 - y0) r = (y1 - y0) / 2;
    for (int y = y0; y < y1; y++) {
        if (y < 0 || y >= c->h) continue;
        for (int x = x0; x < x1; x++) {
            if (x < 0 || x >= c->w) continue;
            int cx = -1, cy = -1;
            if ((corners & 1) && x < x0 + r && y < y0 + r) { cx = x0 + r; cy = y0 + r; }
            else if ((corners & 2) && x >= x1 - r && y < y0 + r) { cx = x1 - r - 1; cy = y0 + r; }
            else if ((corners & 4) && x < x0 + r && y >= y1 - r) { cx = x0 + r; cy = y1 - r - 1; }
            else if ((corners & 8) && x >= x1 - r && y >= y1 - r) { cx = x1 - r - 1; cy = y1 - r - 1; }
            if (cx >= 0) {
                float dx = x - cx + (x < cx ? 0.5f : -0.5f), dy = y - cy + (y < cy ? 0.5f : -0.5f);
                if (dx * dx + dy * dy > (float)r * r) continue;
            }
            c->px[(size_t)y * c->pitch + x] = col;
        }
    }
}

/* the concave fillet inside an elbow: the square (x0..x0+r, y0..y0+r) filled
   except a quarter circle around its far corner (dir: +1/-1 in x and y) */
static void fillet(Canvas *c, int x0, int y0, int r, int sx, int sy, uint32_t col)
{
    for (int j = 0; j < r; j++)
        for (int i = 0; i < r; i++) {
            float dx = r - i - 0.5f, dy = r - j - 0.5f;
            if (dx * dx + dy * dy <= (float)r * r) continue;
            int x = x0 + i * sx, y = y0 + j * sy;
            if (x >= 0 && x < c->w && y >= 0 && y < c->h) c->px[(size_t)y * c->pitch + x] = col;
        }
}

static const uint8_t digits[11][5] = {
    {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
    {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}, {0, 0, 7, 0, 0},
};
static const uint8_t letters[26][5] = {
    {2, 5, 7, 5, 5}, {6, 5, 6, 5, 6}, {3, 4, 4, 4, 3}, {6, 5, 5, 5, 6}, {7, 4, 6, 4, 7}, {7, 4, 6, 4, 4},
    {3, 4, 5, 5, 3}, {5, 5, 7, 5, 5}, {7, 2, 2, 2, 7}, {1, 1, 1, 5, 2}, {5, 5, 6, 5, 5}, {4, 4, 4, 4, 7},
    {5, 7, 7, 5, 5}, {6, 5, 5, 5, 5}, {2, 5, 5, 5, 2}, {6, 5, 6, 4, 4}, {2, 5, 5, 6, 3}, {6, 5, 6, 5, 5},
    {3, 4, 2, 1, 6}, {7, 2, 2, 2, 2}, {5, 5, 5, 5, 7}, {5, 5, 5, 5, 2}, {5, 5, 7, 7, 5}, {5, 5, 2, 5, 5},
    {5, 5, 2, 2, 2}, {7, 1, 2, 4, 7},
};
static const uint8_t *glyph(char ch)
{
    static const uint8_t dot[5] = {0, 0, 0, 0, 2}, colon[5] = {0, 2, 0, 2, 0};
    if (ch >= '0' && ch <= '9') return digits[ch - '0'];
    if (ch == '-') return digits[10];
    if (ch >= 'A' && ch <= 'Z') return letters[ch - 'A'];
    if (ch >= 'a' && ch <= 'z') return letters[ch - 'a'];
    if (ch == '.') return dot;
    if (ch == ':') return colon;
    return NULL;
}
/* text (digits, letters, - . :) at scale k; returns the width */
static int text(Canvas *c, int x, int y, int k, const char *s, uint32_t col, int draw)
{
    int x0 = x;
    for (; *s; s++) {
        const uint8_t *g = glyph(*s);
        if (g && draw)
            for (int r = 0; r < 5; r++)
                for (int b = 0; b < 3; b++)
                    if (g[r] & (4 >> b)) fill(c, x + b * k, y + r * k, x + (b + 1) * k, y + (r + 1) * k, col);
        x += 4 * k;
    }
    return x - x0 - k;
}

static uint32_t hash(uint32_t v) { v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; v ^= v >> 16; return v; }

/* one gap: x0..x1, rows 0..h; the button column on the left (flip 0) or right */
static void gap(Canvas *c, int x0, int x1, int h, float s, int flip, int tick, uint32_t seed)
{
    int w = x1 - x0;
    if (w < 24 || h < 40) return;
    int m = (int)(3 * s + 0.5f); if (m < 2) m = 2;
    int g = m;                                     /* gap between pieces */
    int col = (int)(w * 0.24f); if (col < 10) col = 10;
    int bar = (int)(h * 0.075f); if (bar < 4) bar = 4;
    int r = col < 3 * bar ? col : 3 * bar;         /* outer elbow radius */
    int ri = bar;                                  /* inner fillet */
    int k = (int)(s + 0.5f); if (k < 1) k = 1;     /* digit scale */
    /* the column's x range, the content's x range */
    int cx0 = flip ? x1 - m - col : x0 + m, cx1 = cx0 + col;
    int ax0 = flip ? x0 + m : cx1, ax1 = flip ? cx0 : x1 - m;   /* bars run from the column to here */
    int top = m, bot = h - m;
    int eh = (int)(h * 0.26f);                     /* elbow height */
    /* top elbow: orange; the bar split into a lilac end piece */
    round_rect(c, cx0, top, cx1, top + eh, r, flip ? 2 : 1, C_ORANGE);
    int split = flip ? ax0 + (ax1 - ax0) * 35 / 100 : ax0 + (ax1 - ax0) * 65 / 100;
    if (flip) {
        fill(c, split + g, top, cx0, top + bar, C_ORANGE);
        round_rect(c, ax0, top, split, top + bar, bar / 2, 1 | 4, C_LILAC);
        fillet(c, cx0 - 1, top + bar, ri, -1, 1, C_ORANGE);
    } else {
        fill(c, cx1, top, split - g, top + bar, C_ORANGE);
        round_rect(c, split, top, ax1, top + bar, bar / 2, 2 | 8, C_LILAC);
        fillet(c, cx1, top + bar, ri, 1, 1, C_ORANGE);
    }
    /* bottom elbow: purple, with a tan end piece */
    round_rect(c, cx0, bot - eh, cx1, bot, r, flip ? 8 : 4, C_PURPLE);
    int split2 = flip ? ax0 + (ax1 - ax0) * 55 / 100 : ax0 + (ax1 - ax0) * 45 / 100;
    if (flip) {
        fill(c, split2 + g, bot - bar, cx0, bot, C_PURPLE);
        round_rect(c, ax0, bot - bar, split2, bot, bar / 2, 1 | 4, C_TAN);
        fillet(c, cx0 - 1, bot - bar - 1, ri, -1, -1, C_PURPLE);
    } else {
        fill(c, cx1, bot - bar, split2 - g, bot, C_PURPLE);
        round_rect(c, split2, bot - bar, ax1, bot, bar / 2, 2 | 8, C_TAN);
        fillet(c, cx1, bot - bar - 1, ri, 1, -1, C_PURPLE);
    }
    /* the column between the elbows: numbered buttons */
    static const uint32_t bcol[4] = {C_PEACH, C_BLUE, C_RED, C_GOLD};
    int by0 = top + eh + g, by1 = bot - eh - g, nb = 3;
    for (int i = 0; i < nb; i++) {
        int y0 = by0 + (by1 - by0) * i / nb, y1 = by0 + (by1 - by0) * (i + 1) / nb - g;
        if (y1 - y0 < 3) continue;
        uint32_t cc = bcol[(i + seed) % 4];
        if (i == 1 && (tick % 6) < 1) cc = C_ORANGE;   /* now and then one lights up */
        fill(c, cx0, y0, cx1, y1, cc);
        char num[8];
        uint32_t v = hash(seed * 7 + i) % 100;
        num[0] = '0' + v / 10; num[1] = '0' + v % 10; num[2] = 0;
        int tw = text(c, 0, 0, k, num, 0, 0);
        if (tw + 2 * k < col && 5 * k + 2 * k < y1 - y0)
            text(c, flip ? cx0 + 2 * k : cx1 - tw - 2 * k, y1 - 6 * k, k, num, C_BLACK, 1);
    }
    /* the content area */
    int qx0 = (flip ? ax0 : ax0 + 2 * g + ri / 2), qx1 = (flip ? ax1 - 2 * g - ri / 2 : ax1);
    int qy0 = top + bar + 2 * g, qy1 = bot - bar - 2 * g;
    if (qx1 - qx0 < 12 || qy1 - qy0 < 12) return;
    int lh = 9 * k;                                 /* readout line height */
    int y = qy0 + g;
    /* readout lines: groups of digits, some of them ticking */
    static const uint32_t tcol[3] = {C_ORANGE, C_PEACH, C_BLUE};
    int lines = (qy1 - qy0) * 34 / 100 / lh;
    for (int l = 0; l < lines && y + 5 * k <= qy1; l++, y += lh) {
        char line[40]; int n = 0;
        int maxc = (qx1 - qx0) / (4 * k) * (70 + (int)(hash(seed + l) % 25)) / 100;
        uint32_t hv = hash(seed * 131 + l * 17);
        int grp = 0;
        while (n < maxc && n < 38) {
            int gl = 2 + (int)((hv >> (grp * 3)) % 3);
            for (int d = 0; d < gl && n < maxc && n < 38; d++) {
                uint32_t dv = hash(seed * 977 + l * 61 + n * 13 + ((l + d) % 3 == 0 ? tick : 0));
                line[n++] = '0' + dv % 10;
            }
            if (n < maxc - 2 && n < 36) { line[n++] = ' '; line[n++] = ' '; }
            grp++;
        }
        line[n] = 0;
        text(c, qx0, y, k, line, tcol[(l + seed) % 3], 1);
    }
    /* status lights */
    y += g;
    int lw = 4 * k + 2, lhh = 3 * k + 1, nl = (qx1 - qx0) / (lw + k);
    for (int row = 0; row < 2 && y + lhh <= qy1; row++, y += lhh + k)
        for (int i = 0; i < nl; i++) {
            uint32_t hv = hash(seed * 31 + row * 101 + i);
            int on = ((hv >> 3) + (uint32_t)tick * ((hv & 3) + 1) / 2) % 3 != 0;
            fill(c, qx0 + i * (lw + k), y, qx0 + i * (lw + k) + lw, y + lhh, on ? (hv & 8 ? C_ORANGE : C_BLUE) : C_DARK);
        }
    /* a level bar like the phaser's: thin columns, heights moving slowly */
    y += g;
    int bh = qy1 - y;
    if (bh > 4 * k) {
        int bw = k + 1, nbar = (qx1 - qx0) / (bw + 1);
        for (int i = 0; i < nbar; i++) {
            float ph = (float)tick * 0.35f + i * 0.45f + (float)(seed % 7);
            float lv = 0.35f + 0.3f * sinf(ph) + 0.2f * sinf(ph * 0.37f + i);
            int hh = (int)(bh * lv); if (hh < 1) hh = 1; if (hh > bh) hh = bh;
            uint32_t cc = i * 3 < nbar ? C_BLUE : i * 3 < nbar * 2 ? C_LILAC : C_PEACH;
            fill(c, qx0 + i * (bw + 1), qy1 - hh, qx0 + i * (bw + 1) + bw, qy1, cc);
        }
    }
}

/* a thin bar along the bottom strip (under the side panels) */
static void strip(Canvas *c, int x0, int x1, int y0, int y1, int flip, int k, uint32_t seed)
{
    int h = y1 - y0, w = x1 - x0;
    if (w < 20 || h < 4) return;
    int m = h / 5 < 1 ? 1 : h / 5, bh = h - 2 * m;
    int seg = w * 18 / 100;
    if (flip) {
        round_rect(c, x0 + m, y0 + m, x0 + m + seg, y0 + m + bh, bh / 2, 1 | 4, C_ORANGE);
        fill(c, x0 + 2 * m + seg, y0 + m, x1, y0 + m + bh, C_PURPLE);
    } else {
        fill(c, x0, y0 + m, x1 - 2 * m - seg, y0 + m + bh, C_PURPLE);
        round_rect(c, x1 - m - seg, y0 + m, x1 - m, y0 + m + bh, bh / 2, 2 | 8, C_ORANGE);
    }
    if (5 * k + 2 <= bh) {
        char num[12]; uint32_t v = hash(seed) % 100000;
        for (int i = 0; i < 5; i++) { num[4 - i] = '0' + v % 10; v /= 10; }
        num[2] = '-'; num[5] = 0;
        int tw = text(c, 0, 0, k, num, 0, 0);
        int tx = flip ? x0 + 3 * m + seg + 2 * k : x1 - 3 * m - seg - tw - 2 * k;
        text(c, tx, y0 + m + (bh - 5 * k) / 2, k, num, C_BLACK, 1);
    }
}

void console_art_draw(uint32_t *px, int w, int h, int pitch, const ConsoleGeom *gm, int tick)
{
    Canvas c = {px, w, h, pitch};
    fill(&c, 0, 0, w, h, C_BLACK);
    float s = gm->scale;
    int k = (int)(s + 0.5f); if (k < 1) k = 1;
    /* a thin metal edge along the top, like the game's own panel frames */
    int e = (int)(s + 0.5f); if (e < 1) e = 1;
    fill(&c, 0, 0, w, e, C_EDGE);
    gap(&c, gm->l0, gm->l1, gm->gap_h, s, 0, tick, 3);
    gap(&c, gm->r0, gm->r1, gm->gap_h, s, 1, tick, 8);
    strip(&c, 0, gm->mid0, gm->gap_h, h, 0, k, 47213);
    strip(&c, gm->mid1, w, gm->gap_h, h, 1, k, 90377);
}

/* ---- the compact HUD's frames (Video > Panels > Compact HUD) ----
   An LCARS frame around a widget: a bar along the top with a label, a
   column down the outer side joined by a rounded elbow, a short foot at
   the bottom. Drawn into a transparent overlay (alpha 0 elsewhere). */
void hud_clear(uint32_t *px, int w, int h, int pitch)
{
    for (int y = 0; y < h; y++) memset(px + (size_t)y * pitch, 0, (size_t)w * 4);
}

void hud_frame(uint32_t *px, int w, int h, int pitch, int x0, int y0, int x1, int y1,
               int right, const char *label, float s, int tick, int hot)
{
    Canvas c = {px, w, h, pitch};
    int k = (int)(s + 0.5f); if (k < 1) k = 1;
    int g = 2 * k, bar = 7 * k, col = 9 * k, r = 2 * bar;
    uint32_t main = hot && (tick & 1) ? C_GOLD : C_ORANGE;
    int fy0 = y0 - g - bar;                      /* top bar */
    int cx0 = right ? x1 + g : x0 - g - col, cx1 = cx0 + col;   /* outer column */
    /* the black plate behind the widget and the frame, a little transparent */
    for (int y = fy0; y < y1 + g + bar / 2; y++) {
        if (y < 0 || y >= h) continue;
        for (int x = (right ? x0 - g : cx0); x < (right ? cx1 : x1 + g); x++)
            if (x >= 0 && x < w) px[(size_t)y * pitch + x] = 0xd0000000u;
    }
    /* elbow + column */
    round_rect(&c, cx0, fy0, cx1, y1 - 3 * bar, r, right ? 2 : 1, main);
    if (right) fillet(&c, cx0 - 1, fy0 + bar, bar, -1, 1, main);
    else fillet(&c, cx1, fy0 + bar, bar, 1, 1, main);
    /* the column's lower pieces */
    fill(&c, cx0, y1 - 3 * bar + g, cx1, y1 - bar, C_LILAC);
    round_rect(&c, cx0, y1 - bar + g, cx1, y1 + g + bar / 2, bar / 2, right ? 8 : 4, C_PURPLE);
    /* top bar with the label */
    int tw = label ? text(&c, 0, 0, k, label, 0, 0) : 0;
    int bx0 = right ? x0 - g : cx1, bx1 = right ? cx0 : x1 + g;
    if (label && tw + 6 * g < bx1 - bx0) {
        int ty = fy0 + (bar - 5 * k) / 2;
        if (right) {
            int lx = bx0 + 2 * g;
            round_rect(&c, bx0, fy0, lx - g / 2, fy0 + bar, bar / 2, 1 | 4, C_LILAC);
            text(&c, lx, ty, k, label, main, 1);
            fill(&c, lx + tw + g, fy0, bx1, fy0 + bar, main);
        } else {
            int lx = bx1 - 2 * g - tw;
            fill(&c, bx0, fy0, lx - g, fy0 + bar, main);
            text(&c, lx, ty, k, label, main, 1);
            round_rect(&c, lx + tw + g, fy0, bx1, fy0 + bar, bar / 2, 2 | 8, C_LILAC);
        }
    } else fill(&c, bx0, fy0, bx1, fy0 + bar, main);
}

/* a short label on its own (a hint), in LCARS colours on a black pill */
void hud_label(uint32_t *px, int w, int h, int pitch, int x, int y, const char *label, float s, int right)
{
    Canvas c = {px, w, h, pitch};
    int k = (int)(s + 0.5f); if (k < 1) k = 1;
    int tw = text(&c, 0, 0, k, label, 0, 0), bar = 7 * k, g = 2 * k;
    int x0 = right ? x - tw - 4 * g - bar : x, x1 = x0 + tw + 4 * g + bar;
    round_rect(&c, x0, y, x1, y + bar, bar / 2, 1 | 2 | 4 | 8, 0xd0000000u);
    round_rect(&c, right ? x1 - bar : x0, y, right ? x1 : x0 + bar, y + bar, bar / 2, right ? (2 | 8) : (1 | 4), C_BLUE);
    text(&c, right ? x0 + 2 * g : x0 + bar + 2 * g, y + (bar - 5 * k) / 2, k, label, C_PEACH, 1);
}
