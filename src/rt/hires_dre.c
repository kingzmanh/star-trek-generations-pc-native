/* Real higher internal resolution for the away missions' 3D (the DRE engine).
 *
 * DRE renders 8-bit into a buffer the game hands it each frame
 * (4b5a90(buffer, pitch)); its screen size is set by 4b58a0(width, height,
 * flip), which derives every projection constant and per-column / per-row
 * table from those two numbers.  So DRE is told it has an N x screen, renders
 * the frame once into an N x scratch buffer, and the game's own 1x buffer gets
 * the centre sample of every N x N block - the game (and its 8->16-bit copy to
 * the screen) sees the same picture as before.  The copy routine is watched to
 * learn where the view lands on the screen and with which 8->16-bit colour
 * table; the presenter then draws the N x picture over that rectangle wherever
 * the screen still shows what the copy put there (HUD sprites drawn later win). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rt.h"

#define HR_BUF 0x38000000u          /* guest scratch for the N x 8-bit picture */
#define HR_SIDE_L 0x40000000u       /* widescreen: the view turned 45 degrees left / right */
#define HR_SIDE_R 0x42000000u
static int wide_ext;                /* widescreen: base pixels beyond each side of the 640 frame this frame */
static double side_hr, main_hr;     /* the horizon rows (N x) the sides and the view were rendered with */
static int side_h;                  /* the sides' rows (N x): tall, down to the screen's bottom */

static int base_w, base_h, base_flip, set_n = 1;   /* the game's own DRE size, the N it was set to */
static u32 lo_buf, lo_pitch;                       /* this frame's 1x buffer */
static int frame_n;
static u32 dre_last_ms;
/* the away-mission 3D is running (window.c: WASD) */
int dre_active(void) { return dre_last_ms && now_ms() - dre_last_ms < 500; }
int dre_hires_debug;
static u8 *lo_copy;                 /* the 1x picture as the game got it */
static u32 frame_ms;
/* where the picture was blitted: destination surface memory, pitch, origin */
static u32 dst_mem;
static int dst_pitch, dst_x, dst_y;

static int want_n(void)
{
    extern int opt_render;
    int n = opt_render < 1 ? 1 : opt_render > 4 ? 4 : opt_render;
    return n;
}

/* ---- field of view (Game > Field of view) ----
   DRE's setsize derives the projection from the screen size: the focal
   length is half the width (90 degrees across).  The values it sets, with
   f = focal in pixels, W x H the screen:
     57d840 = f (16.16)          57bee0 = f (float)
     57bec0 = 1/f (16.16)        57bed8 = (H/2)/f
     575ec4 / 575ed4 = (W/2+0.5)/f, -(W/2-0.5)/f    right / left edge slopes
     575ec8 / 575ecc = (H/2+0.5)/f, -(H/2-0.5)/f    top / bottom edge slopes
   Another field of view is these values for another f, written before
   every frame - plus the floor / ceiling polygons' clipper (4c2740), which
   clips at fixed 45-degree planes (|x| <= w, |y| <= w): it is given the
   vertices scaled to those planes and its output scaled back.  4b4e10
   ("use") reads 57d840 as the screen centre - it gets the original. */
static u32 proj_orig[8];          /* the values setsize made (90 degrees) */
static double proj_f, proj_t = 1.0;   /* this frame's focal length (pixels), tan(fov / 2) */
/* Widescreen: the turned side views also fill the screen below the view
   (beside the panels), so the engine is set up for a screen twice as tall
   (tall_h rows, its row tables sized for that) and each render is told its
   own height: the normal view the original one, the sides tall - same
   focal length, the horizon on the same row.  The values setsize derives
   from the height: */
static const u32 hdep_addr[7] = { 0x57bed0u, 0x57aa6cu, 0x57bec4u, 0x57aeb0u, 0x57bed8u, 0x575ec8u, 0x575eccu };
static u32 hdep_norm[7];          /* for the original height */
static int tall_h;                /* rows the engine is sized for (0: the original only) */
static int tall_now;              /* this render is a tall one */
static int tall_shift;            /* its centre row is this much lower (whole rows) */
static void proj_apply(void);
static void set_height(int tall)
{
    if (!tall_h) return;
    if (!tall) { proj_apply(); return; }   /* the original height, this field of view */
    tall_now = 1;
    int H = base_h * set_n;
    double f = proj_f, h2 = H * 0.5;
    WR32(0x57bed0u, (u32)tall_h);
    WR32(0x57aa6cu, (u32)tall_h << 16);
    WR32(0x575eccu, (u32)(s32)(-(tall_h - h2 - 0.5) / f * 65536.0));   /* the bottom edge, further down */
}
static const u32 proj_addr[8] = { 0x57d840u, 0x57bee0u, 0x57bec0u, 0x57bed8u, 0x575ec4u, 0x575ed4u, 0x575ec8u, 0x575eccu };
static int proj_fov = 90;
static void proj_apply(void)
{
    extern int opt_fov;
    int fov = opt_fov < 90 ? 90 : opt_fov > 120 ? 120 : opt_fov;
    double W = base_w * set_n, H = base_h * set_n;
    if (!proj_orig[0]) return;
    if (tall_h) for (int i = 0; i < 7; i++) WR32(hdep_addr[i], hdep_norm[i]);
    tall_now = 0;
    if (fov == 90) {
        for (int i = 0; i < 8; i++) WR32(proj_addr[i], proj_orig[i]);
        proj_f = W * 0.5; proj_t = 1.0;
    } else {
        double t = tan(fov * 3.14159265358979 / 360.0), f = W * 0.5 / t, w2 = W * 0.5, h2 = H * 0.5;
        float ff = (float)f;
        u32 fb;
        memcpy(&fb, &ff, 4);
        WR32(0x57d840u, (u32)(s32)(f * 65536.0 + 0.5));
        WR32(0x57bee0u, fb);
        WR32(0x57bec0u, (u32)(s32)(65536.0 / f + 0.5));
        WR32(0x57bed8u, (u32)(s32)(h2 / f * 65536.0 + 0.5));
        WR32(0x575ec4u, (u32)(s32)((w2 + 0.5) / f * 65536.0));
        WR32(0x575ed4u, (u32)(s32)(-(w2 - 0.5) / f * 65536.0));
        WR32(0x575ec8u, (u32)(s32)((h2 + 0.5) / f * 65536.0));
        WR32(0x575eccu, (u32)(s32)(-(h2 - 0.5) / f * 65536.0));
        proj_f = f; proj_t = t;
    }
    if (fov != proj_fov) { proj_fov = fov; rt_log("dre: field of view %d degrees\n", fov); }
}

/* 4c2740 (fastcall in, count; out): clip a polygon of [x, y, z, w] vertices */
void N_dre_clip(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_clip", NULL);
    u32 in = cpu.r[R_ECX], cnt = cpu.r[R_EDX], out = ARG(0);
    /* the screen's edges as slopes: across tan(fov / 2), down (a tall
       render reaches further than 45 degrees below) */
    double ty = (s32)RD32(0x575ecc) / -65536.0, tt = (s32)RD32(0x575ec8) / 65536.0;
    if (tt > ty) ty = tt;
    if (ty < 1.0) ty = 1.0;
    if ((proj_t == 1.0 && ty == 1.0) || cnt > 64) { orig(); return; }
    s32 save[64][2];
    double kx = 1.0 / proj_t, ky = 1.0 / ty;
    for (u32 i = 0; i < cnt; i++) {
        u32 v = in + i * 16;
        save[i][0] = (s32)RD32(v); save[i][1] = (s32)RD32(v + 4);
        WR32(v, (u32)(s32)floor(save[i][0] * kx + 0.5));
        WR32(v + 4, (u32)(s32)floor(save[i][1] * ky + 0.5));
    }
    orig();
    s32 n = (s32)cpu.r[R_EAX];
    for (s32 i = 0; i < n && i < 128; i++) {
        u32 v = out + (u32)i * 16;
        WR32(v, (u32)(s32)floor((s32)RD32(v) * proj_t + 0.5));
        WR32(v + 4, (u32)(s32)floor((s32)RD32(v + 4) * ty + 0.5));
    }
    for (u32 i = 0; i < cnt; i++) { WR32(in + i * 16, (u32)save[i][0]); WR32(in + i * 16 + 4, (u32)save[i][1]); }
}

/* The walls are clipped the same way, inline in 4c7d00: it tests the
   view-space vertices (a588, [x, y, z, w] each, a580 of them) against
   |x| <= w and keeps the wall records (575f00, 0x7c each) with their
   clipped ends' x at +0x5c / +0x6c; 4c8f80(count, records) then projects
   them.  So 4c7d00 sees the vertices' x scaled to the 45-degree planes, and
   4c8f80 gets them and the records' ends scaled back. */
static int walls_scaled;
static void walls_vertices(double k)
{
    u32 v = RD32(0x57a588u);
    s32 cnt = (s32)RD32(0x57a580u);
    for (s32 i = 0; v && i < cnt; i++, v += 16) WR32(v, (u32)(s32)floor((s32)RD32(v) * k + 0.5));
}

/* 4c7d00: build the wall list */
void N_dre_walls(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_walls", NULL);
    if (proj_t == 1.0) { orig(); return; }
    walls_vertices(1.0 / proj_t);
    walls_scaled = 1;
    orig();
    if (walls_scaled) { walls_vertices(proj_t); walls_scaled = 0; }   /* 4c8f80 not reached */
}

/* 4c8f80 (fastcall count, records): project the walls */
void N_dre_wallproj(void)
{
    if (walls_scaled) {
        walls_scaled = 0;
        walls_vertices(proj_t);
        s32 cnt = (s32)cpu.r[R_ECX];
        u32 r = cpu.r[R_EDX];
        for (s32 i = 0; i < cnt; i++, r += 0x7c) {
            WR32(r + 0x5c, (u32)(s32)floor((s32)RD32(r + 0x5c) * proj_t + 0.5));
            WR32(r + 0x6c, (u32)(s32)floor((s32)RD32(r + 0x6c) * proj_t + 0.5));
        }
    }
    rt_wrap_orig("N_dre_wallproj", NULL)();
}

/* 4c1a50 (fastcall span): a floor / ceiling plane's texture gradients for
   the span drawer (4c84a0), which starts each row at column 0.  The ray
   through column 0 is (X, 1) with X = -1 built in - the left edge at 45
   degrees.  The same code with X = -tan(fov / 2); at 90 degrees the
   original runs.  (Products are 16.16: (a * b) >> 16.) */
static s32 FM(s32 a, s32 b) { return (s32)(((s64)a * b) >> 16); }
void N_dre_floor(void)
{
    static int force = -1;   /* test: <ENV>FLOORNATIVE runs this at 90 degrees too (must match the original) */
    if (force < 0) force = getenv(ENV("FLOORNATIVE")) != NULL;
    if (proj_t == 1.0 && !force) { rt_wrap_orig("N_dre_floor", NULL)(); return; }
    u32 p = cpu.r[R_ECX], o = RD32(p + 0x104);
    s32 sinv = (s32)RD32(0x57d9cc), cosv = (s32)RD32(0x57d9d0), camx = (s32)RD32(0x57d9b8), camz = (s32)RD32(0x57d9c0);
    s32 pit = (s32)RD32(0x57d9d8), top = (s32)RD32(0x57bed8), k = (s32)RD32(0x57bec0);
    s32 hgt = ((s32)RD32(o + 0x20) - (s32)RD32(0x57d9bc)) - pit;
    s32 zc = (pit - top) + hgt;
    s32 s0 = -(pit - top);
    s32 xc = (s32)floor(hgt * proj_t + 0.5);          /* the original: hgt (X = -1) */
    s32 a7 = FM(s0, camx) + FM(zc, cosv) + FM(-xc, sinv);
    s32 a15 = (FM(zc, sinv) - FM(-xc, cosv)) + FM(s0, camz);
    s32 cstep = FM(hgt, k);
    s32 c20 = -FM(cstep, cosv);
    s32 c8 = FM(cstep, sinv);
    s32 rstep = -k;
    s32 r10 = FM(rstep, camx) + FM(k, cosv);
    s32 r16 = FM(k, sinv) + FM(rstep, camz);
    s32 ts = (s32)RD32(o + 0x48), tv = (s32)RD32(o + 0x50);
    s32 u0 = (s32)RD32(o + 0x44), v0 = (s32)RD32(o + 0x4c);
    if (RD16(o + 0x60)) u0 += (s32)((((u32)((s32)(s16)RD16(o + 0x60) * (s32)RD32(0x57a034))) & 0x1ffffu) * 0x40u);
    if (RD16(o + 0x62)) v0 += (s32)((((u32)((s32)(s16)RD16(o + 0x62) * (s32)RD32(0x57a034))) & 0x1ffffu) * 0x40u);
    s32 o11c, o120, o124, o128, o12c, o130;
    u16 rot = RD16(o + 0x11e);
    if (!rot) {
        o11c = FM(s0, u0) + FM(a7, ts);
        o120 = FM(c8, ts);
        o124 = FM(rstep, u0) + FM(r10, ts);
        o128 = FM(s0, v0) + FM(a15, tv);
        o12c = FM(c20, tv);
        o130 = FM(rstep, v0) + FM(r16, tv);
    } else {   /* the texture turned on the plane */
        u32 e = RD32(0x55215c) + ((rot >> 4) & 0xfff8u);
        s32 rs = (s32)RD32(e), rc = (s32)RD32(e + 4);
        s32 u12 = FM(ts, rc), u13 = FM(ts, rs), v17 = -FM(tv, rs), v14 = FM(tv, rc);
        o11c = FM(s0, u0) + FM(a15, u13) + FM(a7, u12);
        o120 = FM(c8, u12) + FM(c20, u13);
        o124 = FM(r10, u12) + FM(r16, u13) + FM(rstep, u0);
        o128 = FM(s0, v0) + FM(a15, v14) + FM(a7, v17);
        o12c = FM(c8, v17) + FM(c20, v14);
        o130 = FM(r10, v17) + FM(r16, v14) + FM(rstep, v0);
    }
    o11c >>= 2; o120 >>= 2; o124 >>= 2; o128 >>= 2; o12c >>= 2; o130 >>= 2;
    s32 o134 = s0;
    s32 z = (s32)RD32(p + 0x10c) * 0x10000;
    if (z > 0xffff) { o11c += FM(o124, z); o128 += FM(o130, z); o134 += FM(rstep, z); }
    WR32(p + 0x11c, (u32)o11c); WR32(p + 0x120, (u32)o120); WR32(p + 0x124, (u32)o124);
    WR32(p + 0x128, (u32)o128); WR32(p + 0x12c, (u32)o12c); WR32(p + 0x130, (u32)o130);
    WR32(p + 0x134, (u32)o134); WR32(p + 0x138, (u32)rstep);
    RET(cpu.r[R_EAX], 0);
}

/* 4b58a0(width, height, flip): DRE screen size */
void N_dre_setsize(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_setsize", NULL);
    base_w = (int)(ARG(0) & 0xffff);
    base_h = (int)(ARG(1) & 0xffff);
    base_flip = (int)ARG(2);
    int n = want_n();
    if (base_w * n > 2560 || base_h * n > 2048) n = 1;
    set_n = n;
    rt_log("dre: screen %dx%d -> rendering at %dx\n", base_w, base_h, n);
    if (n > 1) {
        u32 sp = cpu.r[R_ESP];
        WR32(sp + 4, (u32)(base_w * n));
        WR32(sp + 8, (u32)(base_h * n));
    }
    tall_h = 0;
    tall_now = 0;
    if (n > 1 && !base_flip && !getenv(ENV("NOTALL"))) {   /* test: <ENV>NOTALL = the sides only as tall as the view */
        /* once with the original size (its height's values), then again
           twice as tall: the row tables have room for the tall renders */
        u32 sp = cpu.r[R_ESP], ra = RD32(sp), a2 = ARG(2);
        guest_call_fn(orig, 3, (u32)(base_w * n), (u32)(base_h * n), a2);
        for (int i = 0; i < 7; i++) hdep_norm[i] = RD32(hdep_addr[i]);
        for (int i = 0; i < 8; i++) proj_orig[i] = RD32(proj_addr[i]);
        WR32(sp + 8, (u32)(base_h * n * 2));
        (void)ra;
        orig();
        tall_h = base_h * n * 2;
        for (int i = 0; i < 7; i++) WR32(hdep_addr[i], hdep_norm[i]);
        for (int i = 0; i < 8; i++) WR32(proj_addr[i], proj_orig[i]);
    } else {
        orig();
        for (int i = 0; i < 8; i++) proj_orig[i] = RD32(proj_addr[i]);
    }
    proj_fov = 90; proj_t = 1.0; proj_f = base_w * set_n * 0.5;
}

/* 4c2f50: the backdrop (space, sky), centred on the screen's rows - in a
   tall render on the original screen's, so it joins the normal view */
void N_dre_backdrop(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_backdrop", NULL);
    if (!tall_now) { orig(); return; }
    u32 off = RD32(0x579f94);
    WR32(0x579f94, off + (u32)((tall_h - base_h * set_n) / 2 - tall_shift));
    orig();
    WR32(0x579f94, off);
}

/* 4b5a90(buffer, pitch): render a frame */
void N_dre_render(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_render", NULL);
    int n = set_n;
    lo_buf = ARG(0);
    lo_pitch = ARG(1);
    if (dre_hires_debug) {   /* game time (546d68 = this frame's step, ms) vs real time */
        static u32 t0, frames, game_ms;
        u32 t = now_ms();
        if (!t0) t0 = t;
        frames++; game_ms += RD32(0x546d68);
        if (t - t0 >= 5000) {
            rt_log("dre clock: %u frames in %u ms real, %u ms game (x%.2f), min step %u\n", frames, t - t0, game_ms,
                   (double)game_ms / (t - t0), RD32(0x546d6c));
            t0 = t; frames = 0; game_ms = 0;
        }
    }
    dre_last_ms = now_ms();
    proj_apply();
    if (n < 2) { frame_n = 1; orig(); return; }
    int W = base_w * n, H = base_h * n;
    VirtualAlloc(MEM + HR_BUF, (size_t)W * H + 0x10000, MEM_COMMIT, PAGE_READWRITE);
    if (dre_hires_debug) {   /* what the game left in its buffer before DRE draws */
        static int nlog;
        int nz = 0;
        for (int y = base_h - 40; y < base_h; y++)
            for (int x = base_w / 2 - 40; x < base_w / 2 + 40; x++) nz += RD8(lo_buf + (u32)y * lo_pitch + x) != 0;
        if (nlog++ < 5) rt_log("dre: before render %d non-zero pixels at the weapon spot\n", nz);
    }
    /* Game > Widescreen 3D: the view turned 45 degrees each way, rendered
       first (the normal view last, so the engine is left as it expects);
       dre_compose fills the pillarbox from them.  A pure turn maps one
       picture onto the other exactly, so the edges join without a seam. */
    wide_ext = 0;
    {
        extern int opt_wide;
        int present_pillar_640(void);
        int ext = opt_wide ? present_pillar_640() : 0;
        if (ext > 0) {
            int Hs = tall_h ? tall_h : H;            /* the sides go down to the screen's bottom */
            VirtualAlloc(MEM + HR_SIDE_L, (size_t)W * Hs + 0x10000, MEM_COMMIT, PAGE_READWRITE);
            VirtualAlloc(MEM + HR_SIDE_R, (size_t)W * Hs + 0x10000, MEM_COMMIT, PAGE_READWRITE);
            u16 head = RD16(0x57d9c8);
            u32 sinv = RD32(0x57d9cc), cosv = RD32(0x57d9d0);
            u32 posx = RD32(0x57d9b8), posz = RD32(0x57d9c0), along = RD32(0x57d9c4);
            u32 pick = RD32(0x552164), counter = RD32(0x57d83c);
            u32 pick_x = RD32(0x579fd0), pick_y = RD32(0x579fd4), tilt = RD32(0x57d9d8);
            WR32(0x552164, 0);           /* no aiming / using in these, */
            WR32(0x579fd0, 0xffffffffu); /* and nothing recorded under the crosshair: the */
            WR32(0x579fd4, 0xffffffffu); /* drawers note the thing at that point in any render */
            set_height(1);
            /* The sides get their own centre row, so that every row the
               screen needs from them lies inside them - looking down or up
               included.  (Not their own tilt: the engine tilts around a point
               one unit ahead of the eye, so near things would not join.)
               A screen row y (N x, view rows) at a column X across maps into a
               turned view at row hs + (y - hm) / Z', Z' = (|X| + 1) / sqrt 2. */
            {
                double f = proj_f > 0 ? proj_f : W * 0.5, cy = H * 0.5 - 0.5, r2 = sqrt(0.5);
                double hm = cy - f * ((s32)tilt / 65536.0);
                int split = Hs > H, oy = split ? dst_y * n : 0;
                double xv = W * 0.5 / f, xf = 320.0 * n / f, xe = (320.0 + ext) * n / f;
                /* columns beside the view inside the 640 frame (split: rows
                   of the view), and outside the frame (split: all rows) */
                double sets[2][4] = {
                    { xv, xf, (double)-oy, (double)H },
                    { xf, xe, (double)-oy, (double)(split ? 480 * n - oy : H) },
                };
                double lo = 1e9, hi = -1e9;
                for (int k = split ? 0 : 1; k < 2; k++)
                    for (int a = 0; a < 2; a++)
                        for (int b = 0; b < 2; b++) {
                            double iz = 1.0 / ((sets[k][a] + 1) * r2), v = (sets[k][2 + b] - hm) * iz;
                            if (v < lo) lo = v;
                            if (v > hi) hi = v;
                        }
                double hs = -lo + ((Hs - 2) - (hi - lo)) * 0.5;
                if (hi - lo > Hs - 2) hs = -lo + 1;
                /* the centre row that puts the horizon there (whole rows) */
                double cs = floor(hs + f * ((s32)tilt / 65536.0) + 0.5);
                WR32(0x57bec4u, (u32)(s32)floor(cs * 65536.0 + 0.5));
                WR32(0x57bed8u, (u32)(s32)floor((cs + 0.5) / f * 65536.0 + 0.5));
                WR32(0x575ec8u, (u32)(s32)((cs + 1.0) / f * 65536.0));
                WR32(0x575eccu, (u32)(s32)(-(Hs - 1 - cs) / f * 65536.0));
                tall_shift = (int)(cs - cy - 0.5 + 1000) - 1000;   /* rows the picture moved down */
                side_hr = cs - f * ((s32)tilt / 65536.0);
                main_hr = hm;
            }
            for (int side = 0; side < 2; side++) {
                u16 h = (u16)(head + (side ? -0x2000 : 0x2000));   /* heading down = turning right */
                u32 e = RD32(0x55215c) + ((h >> 4) & 0xfff8u);     /* 4b5340: sin / cos from the table */
                WR16(0x57d9c8, h);
                WR32(0x57d9cc, RD32(e));
                WR32(0x57d9d0, RD32(e + 4));
                /* the eye is one unit behind the position along the heading
                   (pos - (cos, sin)): turned, it would move - near things
                   would not join the view.  The position moves instead, so
                   the eye stays where it is. */
                WR32(0x57d9b8, posx - cosv + RD32(e + 4));
                WR32(0x57d9c0, posz - sinv + RD32(e));
                /* and the position along the heading, which 4b46a0 keeps
                   (pos x * cos + pos z * sin, 16.16) for the wall pass */
                WR32(0x57d9c4, (u32)((s32)(((s64)(s32)RD32(0x57d9b8) * (s32)RD32(e + 4)) >> 16) +
                                     (s32)(((s64)(s32)RD32(0x57d9c0) * (s32)RD32(e)) >> 16)));
                guest_call_fn(orig, 2, side ? HR_SIDE_R : HR_SIDE_L, (u32)W);
                WR32(0x57d83c, counter);
            }
            set_height(0);
            tall_shift = 0;
            WR32(0x579fd0, pick_x);
            WR32(0x579fd4, pick_y);
            WR32(0x57d9b8, posx);
            WR32(0x57d9c0, posz);
            WR32(0x57d9c4, along);
            WR16(0x57d9c8, head);
            WR32(0x57d9cc, sinv);
            WR32(0x57d9d0, cosv);
            WR32(0x552164, pick);
            wide_ext = ext;
            side_h = Hs;
        }
    }
    u32 sp = cpu.r[R_ESP];
    WR32(sp + 4, HR_BUF);
    WR32(sp + 8, (u32)W);
    orig();
    {   /* test: <ENV>DUMPDRE=ms - the N x view and the turned side views as raw 8-bit files */
        static int done;
        const char *d = getenv(ENV("DUMPDRE"));
        extern u32 win_time(void);
        if (d && !done && wide_ext > 0 && win_time() >= (u32)atoi(d)) {
            done = 1;
            char path[700];
            const u32 bufs[3] = { HR_BUF, HR_SIDE_L, HR_SIDE_R };
            const int rows[3] = { H, side_h, side_h };
            for (int i = 0; i < 3; i++) {
                snprintf(path, sizeof path, "%s/shots/dre_%d_%dx%d.raw", rt_exe_dir, i, W, rows[i]);
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(MEM + bufs[i], 1, (size_t)W * rows[i], f); fclose(f); }
            }
            rt_log("dre dump: heading %04x pitch tan %08x f %.3f\n", RD16(0x57d9c8), RD32(0x57d9d8), proj_f);
        }
    }
    /* the game's 1x picture: centre sample of every block */
    for (int y = 0; y < base_h; y++) {
        const u8 *s = MEM + HR_BUF + (u32)((y * n + n / 2) * W) + n / 2;
        u8 *d = MEM + lo_buf + (u32)y * lo_pitch;
        for (int x = 0; x < base_w; x++) d[x] = s[x * n];
    }
    frame_n = n;
    lo_copy = realloc(lo_copy, (size_t)base_w * base_h);
    for (int y = 0; y < base_h; y++) memcpy(lo_copy + y * base_w, MEM + lo_buf + (u32)y * lo_pitch, base_w);
    frame_ms = now_ms();
    dst_mem = 0;
}

/* 4bc740 (fastcall x, y): the screen point DRE picks / aims at (phaser
   fire, using things).  The game gives it in its own 1x view coordinates;
   DRE's screen is N x - aim at the centre of the same N x N block. */
void N_dre_pick(void)
{
    int n = set_n;
    if (dre_hires_debug) rt_log("dre pick: type %u at %d,%d\n", RD32(0x552164), (s32)cpu.r[R_ECX], (s32)cpu.r[R_EDX]);
    if (n > 1) {
        s32 x = (s32)cpu.r[R_ECX], y = (s32)cpu.r[R_EDX];
        if (x >= 0) cpu.r[R_ECX] = (u32)(x * n + n / 2);
        if (y >= 0) cpu.r[R_EDX] = (u32)(y * n + n / 2);
    }
    rt_wrap_orig("N_dre_pick", NULL)();
}

/* 4b4e10: "use" at the picked point (STG_DREDEBUG logs its inputs) */
void N_dre_use(void)
{
    if (dre_hires_debug)
        rt_log("dre use: n %d pick %d,%d depth %08x near %08x cx %08x cy %08x k %08x pos %08x %08x %08x item %08x\n", set_n,
               (s32)RD32(0x579fd0), (s32)RD32(0x579fd4), RD32(0x579fc4), RD32(0x57d998), RD32(0x57d840), RD32(0x57aeb0),
               RD32(0x57bec0), RD32(0x57d9b8), RD32(0x57d9c0), RD32(0x57d9c4), RD32(0x57d960));
    u32 f = RD32(0x57d840);
    if (proj_orig[0]) WR32(0x57d840, proj_orig[0]);
    rt_wrap_orig("N_dre_use", NULL)();
    WR32(0x57d840, f);
}

/* ddraw.c: every blit.  The DRE picture goes to an offscreen composite
   first, which is then copied on - follow it to the surface that is shown. */
static u32 chain_mem;          /* surface memory that currently holds the picture */
static int chain_x, chain_y;
void dre_note_blit(u32 src_mem, u32 dmem, int dpitch, int dx, int dy, int sx, int sy)
{
    if (!lo_buf || frame_n < 2) return;
    if (src_mem == lo_buf) {
        chain_mem = dmem; chain_x = dx - sx; chain_y = dy - sy;
        dst_mem = dmem; dst_pitch = dpitch; dst_x = chain_x; dst_y = chain_y;
    } else if (chain_mem && src_mem == chain_mem && dmem != chain_mem) {
        chain_x += dx - sx; chain_y += dy - sy; chain_mem = dmem;
        dst_mem = dmem; dst_pitch = dpitch; dst_x = chain_x; dst_y = chain_y;
    }
}

/* ddraw.c, Flip: the back buffer that held the picture is now the front */
void dre_note_flip(u32 old_back, u32 new_front)
{
    if (dst_mem == old_back) dst_mem = new_front;
}

/* ddraw.c, presenting an 8-bit frame: the N x layer over the view, shown
   where the frame still has the pixel the game's picture put there */
static u32 *layer;
void dre_compose(u32 mem, int pitch, const u32 *pal)
{
    hires_layer.valid = 0;
    int n = frame_n;
    if (n < 2 || !dst_mem || dst_mem != mem || now_ms() - frame_ms > 250 || !lo_copy) return;
    int W = base_w * n, H = base_h * n;
    layer = realloc(layer, (size_t)W * H * 4);
    u32 argb[256];
    for (int i = 0; i < 256; i++) { u32 c = pal[i]; argb[i] = 0xff000000u | (c & 0xff) << 16 | (c & 0xff00) | ((c >> 16) & 0xff); }
    int any = 0;
    for (int y = 0; y < base_h; y++) {
        int sy = dst_y + y;
        const u8 *scr = sy >= 0 && sy < 480 ? MEM + mem + (u32)sy * pitch : NULL;
        for (int x = 0; x < base_w; x++) {
            int sx = dst_x + x;
            int on = scr && sx >= 0 && sx < 640 && scr[sx] == lo_copy[y * base_w + x];
            any |= on;
            for (int yy = 0; yy < n; yy++) {
                u32 *o = layer + (size_t)(y * n + yy) * W + x * n;
                if (!on) { for (int xx = 0; xx < n; xx++) o[xx] = 0; continue; }
                const u8 *h = MEM + HR_BUF + (u32)((y * n + yy) * W + x * n);
                for (int xx = 0; xx < n; xx++) o[xx] = argb[h[xx]];
            }
        }
    }
    if (!any) return;
    if (dre_hires_debug) {
        static int nlog;
        int x = base_w / 2 + 10, y = base_h - 15;
        if (nlog++ < 6)
            rt_log("dre: weapon spot screen %02x lo_copy %02x lo_buf %02x hr %02x\n",
                   RD8(mem + (u32)(dst_y + y) * pitch + dst_x + x), lo_copy[y * base_w + x],
                   RD8(lo_buf + (u32)y * lo_pitch + x), RD8(HR_BUF + (u32)((y * n + n / 2) * W + x * n + n / 2)));
    }
    hires_layer = (HiresLayer){ layer, W, H, dst_x, dst_y, base_w, base_h, 1 };
    if (wide_ext > 0) {
        /* widescreen: one layer from 640 frame column -ext to 640 + ext.  The
           game's view in its place as above, the game's own side bars left
           to the picture (transparent), the pillarbox from the turned views:
           a direction (X, Y/Z) in the view maps into the view turned by a
           as X' = X cos a - sin a, Z' = X sin a + cos a (Z = 1), columns at
           cx + f X'/Z', rows around the horizon scaled by 1/Z'. */
        static u32 *wl;
        int ext = wide_ext, Wl = (640 + 2 * ext) * n, ox = (ext + dst_x) * n;
        /* tall sides: the layer is the whole screen height - the 3D also
           over the game's own side bars and below the view beside the
           panels, which present.c draws over it in their place */
        int split = side_h > H;
        int Hl = split ? 480 * n : H, oy = split ? dst_y * n : 0;   /* layer row of the view's first row */
        wl = realloc(wl, (size_t)Wl * Hl * 4);
        double f = proj_f > 0 ? proj_f : W * 0.5, cx = W * 0.5 - 0.5, cy = H * 0.5 - 0.5, r2 = sqrt(0.5);
        double hr = main_hr, hs = side_hr;   /* v = hs + (y - hr) / Z' */
        /* per column: where in which turned view, and the row mapping
           v = hr - (hr - y) / Z' as a + y * b in 16.16 */
        static const u8 **col_src; static s64 *col_a, *col_b; static int cols;
        if (cols != Wl) {
            col_src = realloc(col_src, Wl * sizeof *col_src);
            col_a = realloc(col_a, Wl * sizeof *col_a); col_b = realloc(col_b, Wl * sizeof *col_b); cols = Wl;
        }
        for (int lc = 0; lc < Wl; lc++) {
            int fx = lc / n - ext;                        /* 640 frame column */
            col_src[lc] = NULL;
            if (!split && fx >= 0 && fx < 640) continue;  /* the game's picture there */
            double X = (lc - ox - cx) / f, Xp, Zp;
            int right = X >= 0;
            if (right) { Xp = (X - 1) * r2; Zp = (X + 1) * r2; }
            else { Xp = (X + 1) * r2; Zp = (1 - X) * r2; }
            int u = (int)floor(cx + f * Xp / Zp + 0.5);
            if (u < 0 || u >= W) continue;
            double iz = 1.0 / Zp;
            col_src[lc] = MEM + (right ? HR_SIDE_R : HR_SIDE_L) + u;
            col_a[lc] = (s64)floor((hs - hr * iz + 0.5) * 65536.0);
            col_b[lc] = (s64)floor(iz * 65536.0 + 0.5);
        }
        /* under the panels (split: drawn over it) nothing is needed */
        int p_top = 252 * n, p_bot = 480 * n;
        int pm0 = ext * n, pm1 = (ext + 640) * n;
        const u32 blank = split ? 0xff000000u : 0;
        for (int lr = 0; lr < Hl; lr++) {
            u32 *o = wl + (size_t)lr * Wl;
            int y = lr - oy;                              /* row in the view (N x) */
            int in_view = y >= 0 && y < H;
            int under = split && lr >= p_top && lr < p_bot;
            for (int lc = 0; lc < Wl; lc++) {
                if (in_view && lc == ox) {                /* the game's view: as it is */
                    memcpy(o + lc, layer + (size_t)y * W, (size_t)W * 4);
                    lc += W - 1;
                    continue;
                }
                if (under && lc >= pm0 && lc < pm1) { o[lc] = 0xff000000u; continue; }
                const u8 *src = col_src[lc];
                if (!src) { o[lc] = blank; continue; }
                s64 v = (col_a[lc] + (s64)y * col_b[lc]) >> 16;
                o[lc] = (u64)v < (u64)side_h ? argb[src[(size_t)v * W]] : 0xff000000u;
            }
        }
        if (split) hires_layer = (HiresLayer){ wl, Wl, Hl, -ext, 0, 640 + 2 * ext, 480, 1, 1 };
        else hires_layer = (HiresLayer){ wl, Wl, H, -ext, dst_y, 640 + 2 * ext, base_h, 1, 0 };
    }
    static int shot_done;
    const char *hs = getenv(ENV("HRSHOT"));
    extern u32 win_time(void);
    if (hs && !shot_done && win_time() >= (u32)atoi(hs)) {   /* test: the N x layer as a BMP */
        shot_done = 1;
        char path[700];
        snprintf(path, sizeof path, "%s/shots/hires_%dx.bmp", rt_exe_dir, n);
        FILE *f = fopen(path, "wb");
        if (f) {
            BITMAPFILEHEADER fh = { 0x4d42, (DWORD)(sizeof fh + 40 + (size_t)W * H * 4), 0, 0, sizeof fh + 40 };
            BITMAPINFOHEADER ih = { 40, W, -H, 1, 32, 0, (DWORD)((size_t)W * H * 4), 0, 0, 0, 0 };
            fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, 40, 1, f); fwrite(layer, 4, (size_t)W * H, f);
            fclose(f);
            rt_log("hires layer saved: %s (at %d,%d)\n", path, dst_x, dst_y);
        }
    }
}
