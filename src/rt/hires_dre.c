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
 * the screen still shows what the copy put there (HUD sprites drawn later win).
 *
 * Widescreen (Game > Widescreen 3D, a window wider than 4:3): DRE is told its
 * screen is as wide as the window and reaches down to the screen's bottom -
 * ONE picture, the view's focal length and centre kept, so the view's own
 * part is exactly the original and everything else simply goes on.  The
 * panels are drawn over it in their place (present.c). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rt.h"

#define HR_BUF 0x38000000u          /* guest scratch for the N x 8-bit picture */
#define WIDE_MAX 8192               /* widest picture DRE is given (N x pixels) */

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

static int eng_w, eng_h;            /* the screen DRE is set to now (N x) */
static int view_x0;                 /* the view's first column in that picture */
static u32 frame_seq, reach_seq;   /* this frame's number; the frame the arm was caught in */
static int view_y0;                 /* compact HUD: its first row (the horizon in the screen's middle) */
static int wide_ext;                /* widescreen: 640-frame pixels beyond each side, 0 = off */

static int want_n(void)
{
    extern int opt_render;
    int n = opt_render < 1 ? 1 : opt_render > 4 ? 4 : opt_render;
    return n;
}

/* ---- projection: field of view, widescreen ----
   DRE's setsize derives the projection from the screen size: the focal
   length is half the width (90 degrees across), the centre the middle.
   The values, with f = focal in pixels, W x H the screen:
     57d840 = f (16.16)          57bee0 = f (float)          57bec0 = 1/f (16.16)
     57bed4 / 57bec4 = centre column / row (16.16)        57aeb0 = H/2 (16.16)
     57bed8 = (H/2)/f            the top row's slope
     575ec4 / 575ed4 = (W/2+0.5)/f, -(W/2-0.5)/f    right / left edge slopes
     575ec8 / 575ecc = (H/2+0.5)/f, -(H/2-0.5)/f    top / bottom edge slopes
   Another field of view, or a wider / taller screen around the same view,
   is these values written before every frame - plus three places that
   assume the edges at 45 degrees: the floor / ceiling clipper (4c2740), the
   wall builder (4c7d00) and the floor texture setup (4c1a50), below.
   4b4e10 ("use") reads 57d840 as the view's centre - it gets the original. */
static u32 proj_orig[8];            /* the values setsize made for the plain N x screen */
static const u32 proj_addr[8] = { 0x57d840u, 0x57bee0u, 0x57bec0u, 0x57bed8u, 0x575ec4u, 0x575ed4u, 0x575ec8u, 0x575eccu };
static double proj_f, proj_t = 1.0; /* focal length (pixels); the side edges' slope (1 = the original 45 degrees) */
static int proj_fov = 90;
static void proj_apply(void)
{
    extern int opt_fov;
    int fov = opt_fov < 90 ? 90 : opt_fov > 120 ? 120 : opt_fov;
    double W = base_w * set_n, H = base_h * set_n;
    if (!proj_orig[0]) return;
    if (fov == 90 && eng_w == (int)W && eng_h == (int)H) {
        for (int i = 0; i < 8; i++) WR32(proj_addr[i], proj_orig[i]);
        proj_f = W * 0.5; proj_t = 1.0;
        dre_near = 0x10000;
    } else {
        double t = tan(fov * 3.14159265358979 / 360.0), f = W * 0.5 / t;
        double r = eng_w * 0.5, cy = (H - 1) * 0.5 + view_y0;   /* the horizon row stays the view's */
        float ff = (float)f;
        u32 fb;
        memcpy(&fb, &ff, 4);
        WR32(0x57d840u, (u32)(s32)(f * 65536.0 + 0.5));
        WR32(0x57bee0u, fb);
        WR32(0x57bec0u, (u32)(s32)(65536.0 / f + 0.5));
        WR32(0x57bec4u, (u32)(s32)(cy * 65536.0 + 0.5));
        WR32(0x57aeb0u, (u32)(s32)((H * 0.5 + view_y0) * 65536.0 + 0.5));
        WR32(0x57bed8u, (u32)(s32)((cy + 0.5) / f * 65536.0 + 0.5));
        WR32(0x575ec4u, (u32)(s32)((r + 0.5) / f * 65536.0));
        WR32(0x575ed4u, (u32)(s32)(-(r - 0.5) / f * 65536.0));
        WR32(0x575ec8u, (u32)(s32)((cy + 1.0) / f * 65536.0));
        WR32(0x575eccu, (u32)(s32)(-(eng_h - 1 - cy) / f * 65536.0));
        proj_f = f; proj_t = r / f;
        dre_near = proj_t > 1.0 ? (u32)(65536.0 / proj_t) : 0x10000;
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
    orig();
    for (int i = 0; i < 8; i++) proj_orig[i] = RD32(proj_addr[i]);
    eng_w = base_w * n; eng_h = base_h * n; view_x0 = 0; wide_ext = 0;
    proj_fov = 90; proj_t = 1.0; proj_f = base_w * n * 0.5;
}

/* DRE told another screen size between frames (its tables are made anew) */
static void eng_size(int w, int h)
{
    guest_call_fn(rt_wrap_orig("N_dre_setsize", NULL), 3, (u32)w, (u32)h, (u32)base_flip);
    eng_w = w; eng_h = h;
    rt_log("dre: picture %dx%d (view %dx%d)\n", w, h, base_w * set_n, base_h * set_n);
}

/* 4c2f50: the backdrop (space, sky), centred on the screen's rows - in a
   taller picture on the view's, so it stays where the view has it */
void N_dre_backdrop(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_backdrop", NULL);
    int extra = eng_h - base_h * set_n;
    if (extra <= 0) { orig(); return; }
    u32 off = RD32(0x579f94);
    WR32(0x579f94, off + (u32)(extra / 2 - view_y0));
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
    {   /* test: <ENV>FPSCAP=ms - at least that long per frame (a 1997 PC's frame rate) */
        static int cap = -1;
        static u32 last;
        if (cap < 0) cap = getenv(ENV("FPSCAP")) ? atoi(getenv(ENV("FPSCAP"))) : 0;
        if (cap > 0) { u32 t = now_ms(); if (last && t - last < (u32)cap) Sleep(cap - (t - last)); last = now_ms(); }
    }
    if (n < 2) { frame_n = 1; proj_apply(); orig(); return; }
    int W = base_w * n, H = base_h * n;
    /* widescreen: the picture reaches the window's sides and the screen's
       bottom (the panels go over it); the view is its middle part */
    int Wr = W, Hr = H, ext = 0;
    {
        extern int opt_wide;
        int present_pillar_640(void);
        ext = opt_wide && !base_flip ? present_pillar_640() : 0;
        if (ext > 0) {
            int vx = (640 - base_w) / 2, vy = dst_y > 0 ? dst_y : 0;
            int m = (vx + ext) * n;
            if (W + 2 * m > WIDE_MAX) { m = (WIDE_MAX - W) / 2; ext = m / n - vx; }
            if (ext > 0) { Wr = W + 2 * m; Hr = (480 - vy) * n; if (Hr < H) Hr = H; }
            else ext = 0;
        }
    }
    /* compact HUD (no panels): the horizon in the screen's middle, like a
       shooter - the picture gets rows above the view, the view moves down */
    {
        int present_hud_mode(void);
        int vy = dst_y > 0 ? dst_y : 0;
        int T = ext > 0 && vy == 0 && present_hud_mode() == 2 ? (240 - base_h / 2) * n : 0;
        if (T < 0) T = 0;
        view_y0 = T;
    }
    if (Wr != eng_w || Hr != eng_h) eng_size(Wr, Hr);
    view_x0 = (Wr - W) / 2;
    wide_ext = ext;
    proj_apply();
    VirtualAlloc(MEM + HR_BUF, (size_t)Wr * Hr + 0x10000, MEM_COMMIT, PAGE_READWRITE);
    u32 sp = cpu.r[R_ESP];
    WR32(sp + 4, HR_BUF);
    WR32(sp + 8, (u32)Wr);
    orig();
    {   /* test: <ENV>DUMPDRE=ms - the N x picture as a raw 8-bit file */
        static int done;
        const char *d = getenv(ENV("DUMPDRE"));
        extern u32 win_time(void);
        if (d && !done && win_time() >= (u32)atoi(d)) {
            done = 1;
            char path[700];
            snprintf(path, sizeof path, "%s/shots/dre_%dx%d.raw", rt_exe_dir, Wr, Hr);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(MEM + HR_BUF, 1, (size_t)Wr * Hr, f); fclose(f); }
            rt_log("dre dump: %s, view at column %d\n", path, view_x0);
        }
    }
    /* the game's 1x picture: centre sample of every block of the view */
    for (int y = 0; y < base_h; y++) {
        const u8 *s = MEM + HR_BUF + (u32)((view_y0 + y * n + n / 2) * Wr) + view_x0 + n / 2;
        u8 *d = MEM + lo_buf + (u32)y * lo_pitch;
        for (int x = 0; x < base_w; x++) d[x] = s[x * n];
    }
    frame_n = n;
    lo_copy = realloc(lo_copy, (size_t)base_w * base_h);
    for (int y = 0; y < base_h; y++) memcpy(lo_copy + y * base_w, MEM + lo_buf + (u32)y * lo_pitch, base_w);
    frame_ms = now_ms();
    dst_mem = 0;
    frame_seq++;
}

/* 4bc740 (fastcall x, y): the screen point DRE picks / aims at (phaser
   fire, using things).  The game gives it in its own 1x view coordinates;
   DRE's screen is N x (and wider) - aim at the centre of the same N x N block. */
int dre_wide_ext(void) { return wide_ext; }
/* compact HUD: how far down the view is shown (640x480 rows) */
int dre_view_shift(void) { return dre_active() && wide_ext > 0 && set_n ? view_y0 / set_n : 0; }
/* a 3D frame is rendered but not on the screen yet (the game copies it
   there next): showing the screen now would show the old picture with the
   new one - e.g. a palette change (the hit flash) in between */
int dre_frame_pending(void) { return frame_n >= 2 && lo_copy && !dst_mem && now_ms() - frame_ms < 200; }

/* compact HUD: the view's weapon is lifted out of the 3D and drawn at the
   screen's bottom (present.c).  40a556 = the surface's sprite draw; from
   430d89 (ra 430d8c) it is the weapon, at (x, y) in the view. */
DreWeapon dre_weapon;
u32 dre_fire_ms, dre_player;
u32 dre_near = 0x10000;
static int wpn_x, wpn_y;
static u32 wpn_ms;
#define WPN_LIFT 60   /* compact HUD: drawn this much higher, so the part below the view is there too */
/* compact HUD: the weapon is caught at its draw - drawn once on a blank
   view of index 0, once on 255, everything that changed is the weapon
   (no colour can hide it), then the view goes back to the 3D alone */
static u8 *wc_idx, *wc_msk;
static int wc_x0, wc_y0, wc_w, wc_h;
static u32 wc_ms;
static unsigned long long wc_hash;
/* 40d1f4: the surface's animation draw - from 432071 (ra 432077) it is the
   hand reaching out (a take); it draws through 40a556, caught as the weapon */
static int reach_drawing;
void N_dre_anim(void)
{
    int r = RD32(cpu.r[R_ESP]) == 0x432077u;
    reach_drawing += r;
    rt_wrap_orig("N_dre_anim", NULL)();
    reach_drawing -= r;
}
void N_dre_weapon(void)
{
    void (*orig)(void) = rt_wrap_orig("N_dre_weapon", NULL);
    if (RD32(cpu.r[R_ESP]) != 0x430d8cu && !reach_drawing) { orig(); return; }
    int present_hud_mode(void);
    int lift = wide_ext > 0 && present_hud_mode() == 2 ? WPN_LIFT : 0;
    if (lift) WR32(cpu.r[R_ESP] + 8, ARG(1) - lift);
    wpn_x = (s32)ARG(0); wpn_y = (s32)ARG(1); wpn_ms = now_ms();
    { static int c; if (dre_hires_debug && c++ < 3) rt_log("weapon draw: lift %d lo_buf %08x base %dx%d ext %d\n", lift, lo_buf, base_w, base_h, wide_ext); }
    if (!lift || !lo_buf || !base_w || !base_h) { orig(); return; }
    if (!reach_drawing && reach_seq == frame_seq) { RET(cpu.r[R_EAX], 7); return; }   /* the arm is out this frame: no weapon */
    u32 a[7], ths = cpu.r[R_ECX];
    for (int i = 0; i < 7; i++) a[i] = ARG(i);
    int bw = base_w, bh = base_h;
    size_t N = (size_t)bw * bh;
    static u8 *bk, *p1, *p2;
    bk = realloc(bk, N); p1 = realloc(p1, N); p2 = realloc(p2, N);
    u8 *v = MEM + lo_buf;
    for (int y = 0; y < bh; y++) memcpy(bk + (size_t)y * bw, v + (size_t)y * lo_pitch, bw);
    for (int pass = 0; pass < 2; pass++) {
        u8 fillv = pass ? 0xff : 0x00, *pp = pass ? p2 : p1;
        for (int y = 0; y < bh; y++) memset(v + (size_t)y * lo_pitch, fillv, bw);
        cpu.r[R_ECX] = ths;
        guest_call_fn(orig, 7, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
        for (int y = 0; y < bh; y++) memcpy(pp + (size_t)y * bw, v + (size_t)y * lo_pitch, bw);
    }
    for (int y = 0; y < bh; y++) memcpy(v + (size_t)y * lo_pitch, bk + (size_t)y * bw, bw);
    int x0 = bw, x1 = -1, y0 = bh, y1 = -1;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            size_t i = (size_t)y * bw + x;
            if (p1[i] != 0x00 || p2[i] != 0xff) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
    {
        static u32 lastlog;
        if (dre_hires_debug && now_ms() - lastlog > 1000) {
            lastlog = now_ms();
            rt_log("weapon catch: x %d..%d y %d..%d (lo_buf %08x pitch %u)\n", x0, x1, y0, y1, lo_buf, lo_pitch);
        }
    }
    if (x1 >= x0) {
        wc_w = x1 - x0 + 1; wc_h = y1 - y0 + 1; wc_x0 = x0; wc_y0 = y0;
        wc_idx = realloc(wc_idx, (size_t)wc_w * wc_h);
        wc_msk = realloc(wc_msk, (size_t)wc_w * wc_h);
        unsigned long long hsh = 1469598103934665603ull;
        for (int y = 0; y < wc_h; y++)
            for (int x = 0; x < wc_w; x++) {
                size_t i = (size_t)(y0 + y) * bw + x0 + x, o = (size_t)y * wc_w + x;
                int on = p1[i] != 0x00 || p2[i] != 0xff;
                wc_msk[o] = (u8)on;
                wc_idx[o] = on ? (p1[i] != 0x00 ? p1[i] : p2[i]) : 0;
                hsh = (hsh ^ (on ? wc_idx[o] + 1u : 0u)) * 1099511628211ull;
            }
        hsh = (hsh ^ (unsigned)wc_w) * 1099511628211ull;
        hsh = (hsh ^ (unsigned)wc_h) * 1099511628211ull;
        wc_hash = hsh;
        wc_ms = now_ms();
        if (reach_drawing) reach_seq = frame_seq;
    }
    cpu.r[R_ECX] = ths;
    RET(cpu.r[R_EAX], 7);
}
/* the 3D on screen now (any layout): the view's place in the 640x480 screen */
int dre_view_rect_any(int *l, int *t, int *r, int *b)
{
    if (!base_w || !dre_active()) return 0;
    *l = (640 - base_w) / 2; *t = dst_y > 0 ? dst_y : 0;
    *r = *l + base_w; *b = *t + base_h;
    return 1;
}
/* widescreen 3D on screen now: the view's place in the 640x480 screen */
int dre_view_rect(int *l, int *t, int *r, int *b)
{
    if (wide_ext <= 0 || !base_w || !dre_active()) return 0;
    *l = (640 - base_w) / 2; *t = dst_y > 0 ? dst_y : 0;
    *r = *l + base_w; *b = *t + base_h;
    return 1;
}

void N_dre_pick(void)
{
    int n = set_n;
    if (dre_hires_debug) rt_log("dre pick: type %u at %d,%d\n", RD32(0x552164), (s32)cpu.r[R_ECX], (s32)cpu.r[R_EDX]);
    if (RD32(0x552164) == 2) dre_fire_ms = now_ms();
    if (RD32(0x552164) == 1) {   /* a take: in aim / pointer mode at the clicked place, not the middle */
        int win_take_ptr(int *x, int *y), tx, ty;
        if (win_take_ptr(&tx, &ty)) { cpu.r[R_ECX] = (u32)tx; cpu.r[R_EDX] = (u32)ty; rt_log("take at %d,%d\n", tx, ty); }
    }
    if (n > 1) {
        s32 x = (s32)cpu.r[R_ECX], y = (s32)cpu.r[R_EDX];
        /* widescreen: the aim can be beyond the 4:3 view, into the sides */
        if (x >= 0 || (wide_ext > 0 && x >= -(view_x0 / n))) cpu.r[R_ECX] = (u32)(x * n + n / 2 + view_x0);
        if (y >= 0) cpu.r[R_EDX] = (u32)(y * n + n / 2 + view_y0);
    }
    rt_wrap_orig("N_dre_pick", NULL)();
}

/* 4b4e10: "use" at the picked point - it reads 57d840 as the view's centre
   column and the pick in the view's columns (STG_DREDEBUG logs its inputs) */
void N_dre_use(void)
{
    if (dre_hires_debug)
        rt_log("dre use: n %d pick %d,%d depth %08x near %08x cx %08x cy %08x k %08x pos %08x %08x %08x item %08x\n", set_n,
               (s32)RD32(0x579fd0), (s32)RD32(0x579fd4), RD32(0x579fc4), RD32(0x57d998), RD32(0x57d840), RD32(0x57aeb0),
               RD32(0x57bec0), RD32(0x57d9b8), RD32(0x57d9c0), RD32(0x57d9c4), RD32(0x57d960));
    u32 f = RD32(0x57d840), px = RD32(0x579fd0);
    if (proj_orig[0]) WR32(0x57d840, proj_orig[0]);
    if ((s32)px >= 0) WR32(0x579fd0, px - (u32)view_x0);
    rt_wrap_orig("N_dre_use", NULL)();
    WR32(0x57d840, f);
    WR32(0x579fd0, px);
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
    {   /* debug: why the N x picture is not used this time (logged when it changes) */
        static int last_why = -1;
        int why = n < 2 ? 1 : !dst_mem ? 2 : dst_mem != mem ? 3 : now_ms() - frame_ms > 250 ? 4 : !lo_copy ? 5 : 0;
        if (dre_hires_debug && why != last_why) { rt_log("dre compose: %s (dst %08x mem %08x age %u)\n", why ? (const char *[]){"", "n<2", "no dst", "other surface", "old frame", "no copy"}[why] : "ok", dst_mem, mem, now_ms() - frame_ms); last_why = why; }
    }
    if (n < 2 || !dst_mem || dst_mem != mem || now_ms() - frame_ms > 250 || !lo_copy) return;
    int W = base_w * n, H = base_h * n, Wr = eng_w;
    layer = realloc(layer, (size_t)W * H * 4);
    u32 argb[256];
    for (int i = 0; i < 256; i++) { u32 c = pal[i]; argb[i] = 0xff000000u | (c & 0xff) << 16 | (c & 0xff00) | ((c >> 16) & 0xff); }
    int any = 0;
    /* compact HUD: the weapon's pixels (the game's own, not the 3D's, from
       the weapon's top down) go to dre_weapon, the 3D fills in for them */
    int present_hud_mode(void);
    int compact = wide_ext > 0 && present_hud_mode() == 2;
    int caught = compact && wc_ms && now_ms() - wc_ms < 300;
    int lift = compact && !caught && now_ms() - wpn_ms < 300;   /* the old way, if the draw was not caught */
    static u32 *wbuf;
    int wx0 = base_w, wx1 = -1, wy0 = base_h, wy1 = -1, wtop = wpn_y - 1;
    if (lift) { wbuf = realloc(wbuf, (size_t)base_w * base_h * 4); memset(wbuf, 0, (size_t)base_w * base_h * 4); }
    for (int y = 0; y < base_h; y++) {
        int sy = dst_y + y;
        const u8 *scr = sy >= 0 && sy < 480 ? MEM + mem + (u32)sy * pitch : NULL;
        for (int x = 0; x < base_w; x++) {
            int sx = dst_x + x;
            int on = scr && sx >= 0 && sx < 640 && scr[sx] == lo_copy[y * base_w + x];
            if (caught) on = 1;
            if (!on && lift && scr && sx >= 0 && sx < 640 && y >= wtop) {
                wbuf[y * base_w + x] = argb[scr[sx]];
                if (x < wx0) wx0 = x;
                if (x > wx1) wx1 = x;
                if (y < wy0) wy0 = y;
                if (y > wy1) wy1 = y;
                on = 1;
            }
            any |= on;
            for (int yy = 0; yy < n; yy++) {
                u32 *o = layer + (size_t)(y * n + yy) * W + x * n;
                if (!on) { for (int xx = 0; xx < n; xx++) o[xx] = 0; continue; }
                const u8 *h = MEM + HR_BUF + (u32)((view_y0 + y * n + yy) * Wr + view_x0 + x * n);
                for (int xx = 0; xx < n; xx++) o[xx] = argb[h[xx]];
            }
        }
    }
    {
        static int last_any = -1;
        if (dre_hires_debug && any != last_any) { rt_log("dre compose: %s\n", any ? "picture matches" : "NO pixel matches the screen"); last_any = any; }
    }
    if (!any) return;
    dre_weapon.valid = 0;
    if (caught) {
        static u32 *wp;
        wp = realloc(wp, (size_t)wc_w * wc_h * 4);
        for (int i = 0; i < wc_w * wc_h; i++) wp[i] = wc_msk[i] ? argb[wc_idx[i]] : 0;
        dre_weapon = (DreWeapon){ wp, wc_w, wc_h, wc_x0, wc_y0, base_w, base_h, WPN_LIFT, 1, wc_hash };
        void present_weapon_dump(void);
        present_weapon_dump();
    } else if (lift && wx1 >= wx0) {
        static u32 *wp;
        int ww = wx1 - wx0 + 1, wh = wy1 - wy0 + 1;
        wp = realloc(wp, (size_t)ww * wh * 4);
        for (int y = 0; y < wh; y++) memcpy(wp + (size_t)y * ww, wbuf + (size_t)(wy0 + y) * base_w + wx0, (size_t)ww * 4);
        dre_weapon = (DreWeapon){ wp, ww, wh, wx0, wy0, base_w, base_h, WPN_LIFT, 1, 0 };
    }
    hires_layer = (HiresLayer){ layer, W, H, dst_x, dst_y, base_w, base_h, 1, 0 };
    if (wide_ext > 0 && eng_w > W) {
        /* widescreen: one layer over the whole screen, 640-frame column -ext
           to 640 + ext and all its rows - the view as above, the rest of the
           wide picture around it; the panels (present.c) go over it */
        static u32 *wl;
        int ext = wide_ext, Wl = (640 + 2 * ext) * n, Hl = 480 * n, oy = dst_y * n;
        int c0 = view_x0 - (ext + dst_x) * n;          /* the picture's column for layer column 0 */
        int present_hud_mode(void);
        int p_top = present_hud_mode() == 2 ? Hl : 252 * n, pm0 = ext * n, pm1 = (ext + 640) * n;
        wl = realloc(wl, (size_t)Wl * Hl * 4);
        for (int lr = 0; lr < Hl; lr++) {
            u32 *o = wl + (size_t)lr * Wl;
            int y = lr - oy;                              /* the picture's row */
            if (y < 0 || y >= eng_h) { for (int lc = 0; lc < Wl; lc++) o[lc] = 0xff000000u; continue; }
            const u8 *src = MEM + HR_BUF + (size_t)y * Wr;
            int vr = y - view_y0;                         /* the view's row */
            int in_view = vr >= 0 && vr < H, under = lr >= p_top;
            for (int lc = 0; lc < Wl; lc++) {
                int c = lc + c0;
                if (in_view && c == view_x0) {            /* the game's view: as above */
                    memcpy(o + lc, layer + (size_t)vr * W, (size_t)W * 4);
                    lc += W - 1;
                    continue;
                }
                if (under && lc >= pm0 && lc < pm1) { o[lc] = 0xff000000u; continue; }   /* the panels go there */
                o[lc] = c >= 0 && c < Wr ? argb[src[c]] : 0xff000000u;
            }
        }
        hires_layer = (HiresLayer){ wl, Wl, Hl, -ext, 0, 640 + 2 * ext, 480, 1, 1 };
    }
}
