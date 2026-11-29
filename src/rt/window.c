/* The game's window, its message queue, input and presentation.
 *
 * The game registers a window class and runs a classic PeekMessage /
 * GetMessage loop; its window procedure (guest code) gets the messages a
 * Windows 95 window would: WM_ACTIVATEAPP, keys, WM_CHAR, mouse in 640x480
 * coordinates.  The real window here is ours: resizable, the 640x480
 * picture scaled into it at 4:3.
 *
 * Test switches: NH_HIDDEN=1 (no window shown, no dialogs), NH_KEYS=
 * "ms:vk[:hold];..." (virtual-key presses), NH_CLICK="x,y,ms;..." (left
 * clicks at game coordinates), NH_SHOT="ms;ms..." (frames -> shots\),
 * NH_QUIT=ms (close after that time). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

void wm_mouse(u32 msg, u32 keys, int x, int y);
void wm_key(u32 msg, u32 vk, u32 lp);
void wm_activate_app(int on);
void wm_close(void);
static HCURSOR host_cursor;
void di_mouse_move(int dx, int dy);
void di_mouse_button(int b, int down);
void di_mouse_wheel(int dz);
void di_key(int dik, int down);
u8 dik_state[256];
u32 win_input_count;   /* key presses and clicks (game_tweaks.c) */
static int last_gx = -1, last_gy = -1;

/* DirectInput mouse: motion in guest pixels between host mouse messages */
void di_mouse_to(int x, int y);
static void di_motion(u32 glp)
{
    int gx = glp & 0xffff, gy = glp >> 16;
    di_mouse_to(gx, gy);
    last_gx = gx; last_gy = gy;
}

/* ---------------- mouse look (Game menu, Q in away missions) ----------------
   The game turns only when its cursor reaches the edge of the view.  With
   mouse look on, the real pointer (the game's crosshair cursor) is locked on
   the centre of the view - clipped to that one pixel, so it never moves and
   never lags behind a fast turn - and the mouse's own motion (raw input,
   WM_INPUT) turns and tilts the view directly (game_tweaks.c applies it
   once a frame through the game's own turn / look functions); the game's
   cursor stays on the centre of the view, as a crosshair for firing and
   using.  Off again: the cursor comes back in the middle of the lower screen. */
int dre_active(void);
extern int opt_mouselook, opt_mousemode;
int look_dx, look_dy;            /* host pixels of motion not applied yet */
static int look_state;           /* the lock as it is set up now */
extern int win_wide_gx, win_wide_gy;   /* the pointer in game coordinates, not clamped */
static int aim_clamp_x(int gx, int gy);
extern int win_on_3d;
static HCURSOR shown_cursor(void);
static void dest_rect(int cw, int ch, int *x, int *y, int *w, int *h);
static int hidden;
static int in_menu_flag(void);
int mouselook_on(void) { return opt_mouselook && dre_active() && !in_menu_flag(); }
static void mouselook_update(void);
static POINT look_centre(void);
static int look_raw;             /* raw mouse input registered: the pointer is locked, WM_INPUT gives the motion */
/* mouse look: the right button takes what is under the crosshair
   (game_tweaks.c, look_take) instead of going to the game */
static int look_button(int right, int down)
{
    extern int look_take;
    extern u32 look_take_ms;
    if (!look_state || !right) return 0;
    if (down) { look_take = 1; look_take_ms = now_ms(); }
    return 1;
}

/* away missions: W A S D move like the arrow keys (forward, turn left, back,
   turn right) - with mouse look, A and D step sideways (the game's numpad
   / and * strafe keys).  Only while the away-mission 3D runs - elsewhere
   letters stay letters (save names).  A key keeps the meaning it had when
   pressed. */
static u8 wasd_down[256], wasd_to[256], wasd_sc[256];
static int wasd_held;
static void wasd_map(WPARAM *wp, LPARAM *lp, int down)
{
    static const struct { u8 vk, to, sc, look_to, look_sc; } m[] = {
        {'W', VK_UP, 0x48, VK_UP, 0x48}, {'A', VK_LEFT, 0x4b, VK_DIVIDE, 0x35},
        {'S', VK_DOWN, 0x50, VK_DOWN, 0x50}, {'D', VK_RIGHT, 0x4d, VK_MULTIPLY, 0x37} };
    for (int i = 0; i < 4; i++) {
        if (*wp != m[i].vk) continue;
        if (down && !wasd_down[m[i].vk] && dre_active()) {
            int look = mouselook_on();
            wasd_down[m[i].vk] = 1; wasd_held++;
            wasd_to[m[i].vk] = look ? m[i].look_to : m[i].to;
            wasd_sc[m[i].vk] = look ? m[i].look_sc : m[i].sc;
        }
        if (!wasd_down[m[i].vk]) return;
        if (!down) { wasd_down[m[i].vk] = 0; if (wasd_held) wasd_held--; }
        *wp = wasd_to[m[i].vk];
        *lp = (*lp & ~(LPARAM)0x01ff0000) | ((LPARAM)wasd_sc[m[i].vk] << 16) | (1 << 24);
        return;
    }
}

static void dik_event(LPARAM lp, int down)
{
    int sc = (lp >> 16) & 0xff;
    if (lp & (1 << 24)) sc |= 0x80;
    dik_state[sc] = down ? 0x80 : 0;
    di_key(sc, down);
}

u32 g_hwnd;
u32 g_wndproc;
int quit_requested;
static HWND hwnd;
static int hidden, cursor_hidden, game_cursor_hidden, in_menu;
static int guest_cursor_count = 0;
static u8 keys[256];
static u32 t0;

/* ---------------- message queue ---------------- */
typedef struct { u32 hwnd, msg, wp, lp, time, x, y; } GMsg;
#define QN 512
static GMsg q[QN];
static int qh, qt;
static int quit_posted, quit_code;

void msgq_post(u32 h, u32 msg, u32 wp, u32 lp)
{
    if ((qt + 1) % QN == qh) return;
    q[qt] = (GMsg){ h, msg, wp, lp, now_ms(), 0, 0 };
    qt = (qt + 1) % QN;
}

void msgq_quit(int code) { quit_posted = 1; quit_code = code; }

/* ---------------- scripted input / screenshots (tests) ---------------- */
typedef struct { u32 at, kind, a, b, hold; int done; } Ev;
static Ev evs[256];
static int nev;
static u32 shots[64];
static int nshots, shot_next;
static u32 quit_at;

static void script_init(void)
{
    const char *k = getenv(ENV("KEYS"));
    while (k && *k && nev < 256) {
        unsigned ms, vk, hold = 100;
        int used = 0;
        if (sscanf(k, "%u:%x%n", &ms, &vk, &used) < 2) break;
        k += used;
        if (*k == ':') { sscanf(k + 1, "%u%n", &hold, &used); k += 1 + used; }
        evs[nev++] = (Ev){ ms, 0, vk, 0, hold, 0 };
        if (*k == ';') k++;
    }
    const char *c = getenv(ENV("CLICK"));
    while (c && *c && nev < 256) {
        int x; unsigned y, ms;   /* x may be outside 0..639: the widescreen sides */
        int used = 0;
        if (sscanf(c, "%d,%u,%u%n", &x, &y, &ms, &used) < 3) break;
        c += used;
        int kind = 1;
        if (c[0] == ',' && c[1] == 'r') { kind = 2; c += 2; }   /* "x,y,ms,r": right button */
        else if (c[0] == ',' && (c[1] == 'h' || c[1] == 'g')) { kind = c[1] == 'h' ? 3 : 4; c += 2; }
        else if (c[0] == ',' && (c[1] == 'w' || c[1] == 'v')) { kind = c[1] == 'w' ? 5 : 6; c += 2; }   /* wheel up / down */   /* through the window: left / right */
        evs[nev++] = (Ev){ ms, kind, x, y, 150, 0 };
        if (*c == ';') c++;
    }
    const char *s = getenv(ENV("SHOT"));
    while (s && *s && nshots < 64) {
        shots[nshots++] = (u32)strtoul(s, (char **)&s, 10);
        if (*s == ';' || *s == ',') s++; else break;
    }
    if (getenv(ENV("QUIT"))) quit_at = (u32)atoi(getenv(ENV("QUIT")));
}

static void key_event(u32 vk, int down)
{
    if ((vk == VK_TAB || vk == VK_F1 || vk == VK_F3 || vk == 'Q') && hwnd) {   /* ours: through the window procedure */
        SendMessageA(hwnd, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? 1 : (LPARAM)0xc0000001u);
        return;
    }
    WPARAM w = vk;
    /* the scan code too (bits 16-23, 24 = extended), like a real key: the
       game also reads the keyboard through DirectInput (dik_event) */
    u32 sc = MapVirtualKeyA(vk, 0 /* MAPVK_VK_TO_VSC */) & 0xff;
    int ext = vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_INSERT || vk == VK_DELETE ||
              vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_RCONTROL;
    LPARAM l = (LPARAM)(1u | (sc << 16) | (ext ? 1u << 24 : 0) | (down ? 0 : 0xc0000000u));
    wasd_map(&w, &l, down);
    int mapped = w != vk;
    vk = (u32)w;
    keys[vk & 0xff] = down ? 0x80 : 0;
    dik_event(l, down);
    wm_key(down ? WM_KEYDOWN : WM_KEYUP, vk, (u32)l);
    if (down && !mapped) {
        u32 ch = 0;
        if (vk >= 'A' && vk <= 'Z') ch = vk + 32;
        else if ((vk >= '0' && vk <= '9') || vk == ' ' || vk == 13 || vk == 8 || vk == 27) ch = vk;
        if (ch) wm_key(WM_CHAR, ch, 1);
    }
}

static void save_shot(u32 t);
static int have_frame;
static void script_poll(void)
{
    u32 t = now_ms() - t0;
    while (have_frame && shot_next < nshots && t >= shots[shot_next]) { save_shot(shots[shot_next]); shot_next++; }
    for (int i = 0; i < nev; i++) {
        Ev *e = &evs[i];
        if (e->done == 2) continue;
        if (e->kind >= 3) {   /* a click through the window procedure, as a real mouse */
            RECT cr; GetClientRect(hwnd, &cr);
            int x, y, w, h;
            dest_rect(cr.right, cr.bottom, &x, &y, &w, &h);
            LPARAM lp = MAKELPARAM(x + (int)e->a * w / 640, y + (int)e->b * h / 480);
            int r = e->kind == 4;
            if (e->kind >= 5) {
                if (!e->done && t >= e->at) { e->done = 2; SendMessageA(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, e->kind == 5 ? 120 : -120), lp); }
                continue;
            }
            if (!e->done && t >= e->at) { e->done = 1; SendMessageA(hwnd, WM_MOUSEMOVE, 0, lp); }
            else if (e->done == 1 && t >= e->at + 300) { e->done = 3; SendMessageA(hwnd, r ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, r ? MK_RBUTTON : MK_LBUTTON, lp); }
            else if (e->done == 3 && t >= e->at + 300 + e->hold) { e->done = 2; SendMessageA(hwnd, r ? WM_RBUTTONUP : WM_LBUTTONUP, 0, lp); }
            continue;
        }
        if (!e->done && t >= e->at) {
            e->done = 1;
            if (e->kind == 0) key_event(e->a, 1);
            else {   /* a click: move there, press 300 ms later, release after the hold */
                win_wide_gx = (int)e->a; win_wide_gy = (int)e->b;
                if ((int)e->a < 0) e->a = 0;
                if ((int)e->a > 639) e->a = 639;
                e->a = (u32)aim_clamp_x((int)e->a, (int)e->b);
                di_motion(e->a | (e->b << 16));
                wm_mouse(WM_MOUSEMOVE, 0, e->a, e->b);
            }
        } else if (e->done == 1 && e->kind != 0 && t >= e->at + 300) {
            int r = e->kind == 2;
            e->done = 3;
            if (look_button(r, 1)) continue;
            keys[r ? VK_RBUTTON : VK_LBUTTON] = 0x80;
            win_input_count++;
            di_mouse_button(r, 1);
            wm_mouse(r ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, r ? 2 : 1, e->a, e->b);
        } else if ((e->done == 1 && e->kind == 0 && t >= e->at + e->hold) || (e->done == 3 && t >= e->at + 300 + e->hold)) {
            e->done = 2;
            if (e->kind == 0) key_event(e->a, 0);
            else {
                int r = e->kind == 2;
                if (look_button(r, 0)) continue;
                keys[r ? VK_RBUTTON : VK_LBUTTON] = 0; di_mouse_button(r, 0); wm_mouse(r ? WM_RBUTTONUP : WM_LBUTTONUP, 0, e->a, e->b);
            }
        }
    }
    {   /* test: <ENV>LOOK="ms:dx:dy;..." - mouse look on, that much motion at that time */
        static const char *lp;
        static int init;
        if (!init) { init = 1; lp = getenv(ENV("LOOK")); if (lp) opt_mouselook = 1; }
        while (lp && *lp) {
            unsigned ms; int dx, dy, used = 0;
            if (sscanf(lp, "%u:%d:%d%n", &ms, &dx, &dy, &used) < 3) { lp = NULL; break; }
            if (t < ms) break;
            look_dx += dx; look_dy += dy;
            lp += used;
            if (*lp == ';') lp++;
        }
    }
    {   /* test: <ENV>ALTTAB=ms does what Alt+Tab away and back does */
        static int done;
        const char *a = getenv(ENV("ALTTAB"));
        if (a && !done && t >= (u32)atoi(a)) {
            void wm_activate_app(int on);
            done = 1;
            rt_log("test: alt-tab\n");
            wm_activate_app(0);
            wm_activate_app(1);
        }
    }
    if (quit_at && t >= quit_at) {
        void thr_dump(void);
        rt_log("test quit at %u ms\n", t);
        thr_dump();
        void api_stats_dump(void);
        api_stats_dump();
        reg_save();
        if (rt_logf) fflush(rt_logf);
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

/* ---------------- presentation (present.c: Direct3D 9; GDI fallback here) ---------------- */
int present_init(HWND h);
int present_rgb(const u32 *pix, int sw, int sh);
void present_dest_rect(int cw, int ch, int *dx, int *dy, int *dw, int *dh);
int present_menu_command(int id);
void present_set_fullscreen(int on);
void present_fps(double fps);
void settings_load(void);
extern int opt_fullscreen;
static int d3d_ok;
/* the last frame, 32-bit XRGB; fw x fh is 640x480 times the internal resolution */
#define FMAX (640 * 480 * 16)
static u32 *frame;
static int fw = 640, fh = 480;
static BITMAPINFOHEADER bmi;

static void dest_rect(int cw, int ch, int *x, int *y, int *w, int *h) { present_dest_rect(cw, ch, x, y, w, h); }

static void paint(HDC dc)
{
    if (!have_frame) return;
    if (d3d_ok && present_rgb(frame, fw, fh)) return;
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    bmi.biSize = sizeof bmi;
    bmi.biWidth = fw;
    bmi.biHeight = -fh;
    bmi.biPlanes = 1;
    bmi.biBitCount = 32;
    bmi.biCompression = BI_RGB;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, x, y, w, h, 0, 0, fw, fh, frame, (BITMAPINFO *)&bmi, DIB_RGB_COLORS, SRCCOPY);
    HBRUSH b = GetStockObject(BLACK_BRUSH);
    RECT bars[4] = { {0, 0, x, r.bottom}, {x + w, 0, r.right, r.bottom}, {x, 0, x + w, y}, {x, y + h, x + w, r.bottom} };
    for (int i = 0; i < 4; i++) if (bars[i].right > bars[i].left && bars[i].bottom > bars[i].top) FillRect(dc, &bars[i], b);
}

void present_shot(const char *path);
static void save_shot(u32 t)
{
    char dir[700], p[760];
    snprintf(dir, sizeof dir, "%s\\shots", rt_exe_dir);
    CreateDirectoryA(dir, NULL);
    snprintf(p, sizeof p, "%s\\shot_%06u.bmp", dir, t);
    if (getenv(ENV("SHOTOUT")) && d3d_ok) {
        present_rgb(frame, fw, fh);
        present_shot(p);
        rt_log("shot %s (presented)\n", p);
        return;
    }
    FILE *f = fopen(p, "wb");
    if (!f) return;
    BITMAPFILEHEADER fh2 = { 0x4d42, sizeof fh2 + 40 + fw * fh * 4, 0, 0, sizeof fh2 + 40 };
    BITMAPINFOHEADER ih = { 40, fw, -fh, 1, 32, 0, fw * fh * 4, 0, 0, 0, 0 };
    fwrite(&fh2, sizeof fh2, 1, f);
    fwrite(&ih, 40, 1, f);
    fwrite(frame, 4, (size_t)fw * fh, f);
    fclose(f);
    rt_log("shot %s\n", p);
}

static int frames;
static void power_track(void);
static void frame_done(void)
{
    have_frame = 1;
    power_track();
    frames++;
    u32 t = now_ms() - t0;
    while (shot_next < nshots && t >= shots[shot_next]) { save_shot(shots[shot_next]); shot_next++; }
    if (hwnd && !hidden && !IsIconic(hwnd)) {
        if (!(d3d_ok && present_rgb(frame, fw, fh))) {
            HDC dc = GetDC(hwnd);
            paint(dc);
            ReleaseDC(hwnd, dc);
        }
    }
    static u32 last_fps;
    static int last_frames;
    if (t - last_fps >= 5000) {
        rt_log("fps %.1f\n", (frames - last_frames) * 1000.0 / (t - last_fps));
        present_fps((frames - last_frames) * 1000.0 / (t - last_fps));
        last_fps = t;
        last_frames = frames;
    }
    mouselook_update();
    script_poll();
}

static void frame_alloc(void) { if (!frame) frame = calloc(FMAX, 4); }

/* 640x480 8-bit with a palette (0x00BBGGRR entries) */
void present_frame(const u8 *pix, int pitch, const u32 *pal)
{
    frame_alloc();
    fw = 640; fh = 480;
    for (int y = 0; y < 480; y++)
        for (int x = 0; x < 640; x++) {
            u32 c = pal[pix[y * pitch + x]];
            frame[y * 640 + x] = ((c & 0xff) << 16) | (c & 0xff00) | ((c >> 16) & 0xff);
        }
    frame_done();
}

/* RGB565, w x h (640x480 times the internal resolution) */
void present_frame16(const u8 *pix, int pitch, int w, int h)
{
    frame_alloc();
    if (w * h > FMAX) return;
    fw = w; fh = h;
    for (int y = 0; y < h; y++) {
        const u16 *s = (const u16 *)(pix + y * pitch);
        u32 *d = frame + y * w;
        for (int x = 0; x < w; x++) {
            u32 c = s[x];
            u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
            d[x] = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
        }
    }
    frame_done();
}

/* already 32-bit XRGB (movies decoded at full colour) */
void present_frame32(const u32 *pix, int w, int h)
{
    frame_alloc();
    if (w * h > FMAX) return;
    fw = w; fh = h;
    memcpy(frame, pix, (size_t)w * h * 4);
    frame_done();
}

/* ---------------- host window ---------------- */
int win_wide_gx = -100000;   /* the pointer's game x, not clamped (the widescreen sides) */
int win_wide_gy;
int win_panel_dead;   /* the pointer is on the console art: clicks are not the game's */
int win_compact_inv;   /* the pointer is on the compact HUD's inventory */
int win_on_3d;         /* the pointer is on the 3D (not a panel) */
/* aim / pointer modes: a take reaches for the clicked place (hires_dre.c N_dre_pick) */
static int take_px, take_py;
static u32 take_ms;
int win_take_ptr(int *x, int *y)
{
    if (!take_ms || now_ms() - take_ms > 3000) return 0;
    take_ms = 0; *x = take_px; *y = take_py;
    return 1;
}
/* widescreen 3D, free aim: beside the view (the wide sides, and the 4:3
   screen's own columns left and right of it, 3D too now) the game gets the
   view's edge, so the view keeps the crosshair and the clicks; the aim
   itself goes out to the real place (game_tweaks.c wide_aim) */
int dre_view_rect(int *l, int *t, int *r, int *b);
static int aim_clamp_x(int gx, int gy)
{
    int l, t, r, b;
    if (!look_state && dre_view_rect(&l, &t, &r, &b) && gy >= t && gy < b) {
        if (gx < l) gx = l;
        if (gx >= r) gx = r - 1;
    }
    return gx;
}
static int map_mouse(LPARAM lp, u32 *out)
{
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    int mx = (short)LOWORD(lp), my = (short)HIWORD(lp);
    int gx = w ? (mx - x) * 640 / w : 0, gy = h ? (my - y) * 480 / h : 0;
    win_panel_dead = 0;
    win_on_3d = 0;
    {   /* widescreen panels moved (present.c): split - the officer panel at the
           window's left edge, the inventory at its right edge, the console art
           between them takes no clicks; hidden - the panel rows are 3D */
        int present_hud_mode(void), l, t, r, b, mode = present_hud_mode();
        int present_compact_hit(int mx, int my, int *gx, int *gy);
        win_compact_inv = 0;
        if (!look_state && mode == 2 && dre_view_rect(&l, &t, &r, &b)) {
            /* compact HUD: the inventory (Tab) takes clicks, the other pieces
               none, the rest is 3D - below the view it aims at the view's last row */
            int hx, hy, hit = present_compact_hit(mx, my, &hx, &hy);
            if (hit == 1) { gx = hx; gy = hy; win_compact_inv = 1; }
            else if (hit == 3) { gx = hx; gy = hy; }   /* the viewscreen */
            else if (hit == 2) win_panel_dead = 1;
            else {   /* the 3D: the view is shown dre_view_shift() rows lower */
                int dre_view_shift(void);
                gy -= dre_view_shift();
                if (gy < t) gy = t;
                if (gy >= b) gy = b - 1;
                win_on_3d = 1;
            }
            if (win_panel_dead) { gx = 320; gy = 470; }
        } else if (!look_state && mode == 1 && dre_view_rect(&l, &t, &r, &b) && gy >= 252 && gy < 480 && x > 0) {
            RECT cr; GetClientRect(hwnd, &cr);
            if (gy < 460) {
                int lx = mx * 640 / w, rx = (cr.right - mx) * 640 / w;
                if (lx < 207) gx = lx;
                else if (rx <= 640 - 434) gx = 640 - rx;
                else if (gx < 207 || gx >= 434) win_panel_dead = 1;
            } else if (mx < x || mx >= x + w) win_panel_dead = 1;
            if (win_panel_dead) { gx = 320; gy = 470; }
        }
    }
    win_wide_gx = w ? (int)((mx - x) * 640 + (mx < x ? -(w - 1) : 0)) / w : 0;
    if (gx < 0) gx = 0;
    if (gx > 639) gx = 639;
    if (gy < 0) gy = 0;
    if (gy > 479) gy = 479;
    win_wide_gy = gy;
    {
        int present_hud_mode(void), dre_view_rect_any(int *l, int *t, int *r, int *b), l, t, r, b;
        if (present_hud_mode() != 2 && !win_panel_dead && dre_view_rect_any(&l, &t, &r, &b) && gy >= t && gy < b) win_on_3d = 1;
    }
    gx = aim_clamp_x(gx, gy);
    *out = (u32)gx | ((u32)gy << 16);
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

/* the mouse wheel steps the away missions' power: the marker (a white
   triangle over the power bar, rows 256..259, it blinks) is followed in
   every frame it shows in, then the bar is clicked one segment (11 pixels)
   to its side */
static int force_cur_x, force_cur_y;
static u32 force_cur_until;
static int power_marker = -1;
static u32 power_marker_ms;
static void power_track(void)
{
    if (!frame || fw != 640 || fh < 300 || !dre_active()) return;
    int sx = 0, n = 0;
    for (int y = 256; y <= 259; y++)
        for (int x = 240; x < 434; x++) {
            u32 c = frame[y * fw + x];
            if (((c >> 16) & 255) > 200 && ((c >> 8) & 255) > 200 && (c & 255) > 200) { sx += x; n++; }
        }
    if (n >= 4 && now_ms() >= power_marker_ms) power_marker = sx / n;
}
static void power_step(int dir)
{
    if (power_marker < 0) { rt_log("power: marker not seen yet\n"); return; }
    int tx = power_marker + dir * 11;
    if (tx < 253) tx = 253;
    if (tx > 426) tx = 426;
    int ty = 270;
    /* where the game's cursor is now (the crosshair): it goes back there right
       after the click, and the game's cursor shape is not changed meanwhile */
    int bx = look_state ? 320 : last_gx >= 0 ? last_gx : 320, by = look_state ? 126 : last_gy >= 0 ? last_gy : 126;
    force_cur_x = tx; force_cur_y = ty; force_cur_until = now_ms() + 150;
    di_motion((u32)tx | ((u32)ty << 16));
    wm_mouse(WM_MOUSEMOVE, 0, tx, ty);
    wm_mouse(WM_LBUTTONDOWN, 1, tx, ty);
    wm_mouse(WM_LBUTTONUP, 0, tx, ty);
    di_motion((u32)bx | ((u32)by << 16));
    wm_mouse(WM_MOUSEMOVE, 0, bx, by);
    rt_log("power: marker at %d, clicked %d\n", power_marker, tx);
    power_marker = tx;                    /* where it goes - quick steps stack up */
    power_marker_ms = now_ms() + 300;     /* until the game has drawn it there */
}

static LRESULT CALLBACK host_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    u32 glp;
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: wm_close(); return 0;
    case WM_ACTIVATEAPP:   /* the game pauses when it loses focus (hidden test runs: never) */
        rt_log("host: app %s at %u ms\n", wp ? "activated" : "deactivated", now_ms() - t0);
        if (!hidden) wm_activate_app(wp ? 1 : 0);
        return 0;
    case WM_SETFOCUS: rt_log("host: focus in at %u ms\n", now_ms() - t0); break;
    case WM_KILLFOCUS: rt_log("host: focus out at %u ms\n", now_ms() - t0); break;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) { present_set_fullscreen(!opt_fullscreen); return 0; }   /* Alt+Enter */
        break;
    case WM_SYSCHAR: if (wp == VK_RETURN) return 0; break;
    case WM_COMMAND: if (present_menu_command(LOWORD(wp))) { InvalidateRect(h, NULL, FALSE); return 0; } break;
    case WM_KEYDOWN:
        if (wp == VK_F1) {   /* widescreen on / off */
            void present_toggle_wide(void);
            if (!(lp & (1 << 30))) present_toggle_wide();
            return 0;
        }
        if (wp == VK_TAB && dre_active()) {   /* compact HUD: the inventory */
            int present_hud_mode(void);
            void present_toggle_inventory(void);
            if (present_hud_mode() == 2) { if (!(lp & (1 << 30))) present_toggle_inventory(); return 0; }
        }
        if (wp == VK_F3) {   /* the compact HUD on / off */
            void present_toggle_hud(void);
            if (!(lp & (1 << 30))) present_toggle_hud();
            return 0;
        }
        if (wp == 'Q' && dre_active()) {   /* mouse look on / off */
            void present_toggle_mouselook(void);
            if (!(lp & (1 << 30))) present_toggle_mouselook();
            return 0;
        }
        win_input_count++; wasd_map(&wp, &lp, 1); keys[wp & 0xff] = 0x80; dik_event(lp, 1); wm_key(WM_KEYDOWN, (u32)wp, (u32)lp); return 0;
    case WM_KEYUP:
        if (wp == VK_F1 || wp == VK_F3 || (wp == 'Q' && dre_active())) return 0;
        wasd_map(&wp, &lp, 0); keys[wp & 0xff] = 0; dik_event(lp, 0); wm_key(WM_KEYUP, (u32)wp, (u32)lp); return 0;
    case WM_MOUSEWHEEL:
        if (dre_active()) { power_step((short)HIWORD(wp) > 0 ? 1 : -1); return 0; }   /* the game has no use for it */
        di_mouse_wheel((short)HIWORD(wp)); return 0;
    case WM_CHAR: if (wasd_held || ((wp == 'q' || wp == 'Q') && dre_active())) return 0; wm_key(WM_CHAR, (u32)wp, (u32)lp); return 0;
    case WM_MOUSEMOVE:
        if (look_state) {   /* mouse look: the motion turns the view, the pointer stays on the centre */
            if (look_raw) return 0;          /* the motion comes as WM_INPUT */
            POINT c = look_centre(), p;
            GetCursorPos(&p);
            if (p.x != c.x || p.y != c.y) { look_dx += p.x - c.x; look_dy += p.y - c.y; SetCursorPos(c.x, c.y); }
            return 0;
        }
        {   /* Windows also sends moves that go nowhere: they are no input for the game */
            static LPARAM last_lp = -1;
            static WPARAM last_wp;
            if (lp == last_lp && wp == last_wp) return 0;
            last_lp = lp; last_wp = wp;
        }
        map_mouse(lp, &glp); di_motion(glp); wm_mouse(WM_MOUSEMOVE, (u32)wp, glp & 0xffff, glp >> 16);
        if (hidden) shown_cursor();   /* tests: no WM_SETCURSOR in a hidden window - the choice is logged */
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        if (look_button(m == WM_RBUTTONDOWN || m == WM_RBUTTONUP, m == WM_RBUTTONDOWN)) return 0;
        if (look_state) glp = 320u | (126u << 16);   /* mouse look: clicks go to the crosshair */
        else {
            map_mouse(lp, &glp);
            if (win_panel_dead && (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN || m == WM_MBUTTONDOWN)) return 0;
            if (win_compact_inv && m == WM_LBUTTONUP) { void present_inventory_clicked(void); present_inventory_clicked(); }
            /* aim: right takes what is under the pointer; pointer: left takes /
               uses it, right is the game's left (the item in hand) */
            if (win_on_3d && dre_active() && opt_mousemode >= 1) {
                int r = m == WM_RBUTTONDOWN || m == WM_RBUTTONUP, down = m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN;
                if ((opt_mousemode == 1 && r) || (opt_mousemode == 2 && !r && m != WM_MBUTTONDOWN && m != WM_MBUTTONUP)) {
                    if (down) {
                        extern int look_take;
                        extern u32 look_take_ms;
                        int dre_view_rect_any(int *l, int *t, int *r2, int *b), l, t, r2, b;
                        if (dre_view_rect_any(&l, &t, &r2, &b)) {
                            int wx = win_wide_gx > -100000 ? win_wide_gx : (int)(glp & 0xffff);
                            take_px = wx - l; take_py = (int)(glp >> 16) - t; take_ms = now_ms();
                        }
                        look_take = 1; look_take_ms = now_ms();
                    }
                    return 0;
                }
                if (opt_mousemode == 2 && r) m = m == WM_RBUTTONDOWN ? WM_LBUTTONDOWN : WM_LBUTTONUP;
            }
        }
        di_motion(glp);
        di_mouse_button(m <= WM_LBUTTONUP ? 0 : m <= WM_RBUTTONUP ? 1 : 2, m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN || m == WM_MBUTTONDOWN);
        if (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) { win_input_count++; SetCapture(h); keys[m == WM_LBUTTONDOWN ? VK_LBUTTON : VK_RBUTTON] = 0x80; }
        if (m == WM_LBUTTONUP || m == WM_RBUTTONUP) { ReleaseCapture(); keys[m == WM_LBUTTONUP ? VK_LBUTTON : VK_RBUTTON] = 0; }
        wm_mouse(m, (u32)wp, glp & 0xffff, glp >> 16);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(shown_cursor()); return TRUE; }
        break;
    case WM_SIZE: InvalidateRect(h, NULL, FALSE); return 0;
    case WM_INPUT:   /* raw mouse motion: mouse look */
        if (look_state && look_raw) {
            RAWINPUT ri;
            UINT sz = sizeof ri;
            if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
                ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                look_dx += ri.data.mouse.lLastX;
                look_dy += ri.data.mouse.lLastY;
            }
        }
        break;
    case WM_ENTERMENULOOP: in_menu = 1; win_cursor(1); break;
    case WM_EXITMENULOOP: in_menu = 0; win_cursor(!game_cursor_hidden); break;
    }
    return DefWindowProcA(h, m, wp, lp);
}

void win_create(u32 wndproc, const char *title)
{
    g_wndproc = wndproc;
    hidden = getenv(ENV("HIDDEN")) != NULL;
    t0 = now_ms();
    script_init();
    settings_load();
    WNDCLASSA wc = { 0 };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = host_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(1));
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "GenerationsPC";
    RegisterClassA(&wc);
    /* default size: the largest whole multiple of 640x480 that fits the work area */
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int k = 1;
    while (640 * (k + 1) <= wa.right - wa.left - 40 && 480 * (k + 1) <= wa.bottom - wa.top - 80) k++;
    RECT r = { 0, 0, 640 * k, 480 * k };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
    hwnd = CreateWindowExA(0, "GenerationsPC", title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    rt_log("window %dx%d (x%d)%s\n", 640 * k, 480 * k, k, hidden ? " hidden" : "");
    d3d_ok = present_init(hwnd);
    int ww, wh;   /* NH_WINSIZE=WxH: client size for test runs / screenshots */
    const char *ws = getenv(ENV("WINSIZE"));
    if (ws && sscanf(ws, "%dx%d", &ww, &wh) == 2) {
        RECT c = { 0, 0, ww, wh };
        AdjustWindowRect(&c, (DWORD)GetWindowLongA(hwnd, GWL_STYLE), GetMenu(hwnd) != NULL);
        SetWindowPos(hwnd, NULL, 0, 0, c.right - c.left, c.bottom - c.top, SWP_NOMOVE | SWP_NOZORDER);
    }
}

void ddraw_flush(void);
int win_pump(int wait)
{
    MSG m;
    ddraw_flush();
    if (wait && qh == qt && !quit_posted) MsgWaitForMultipleObjects(0, NULL, FALSE, 5, QS_ALLINPUT);
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    script_poll();
    timers_poll();
    return !quit_posted;
}

/* the pointer image now, if the pointer is over the game picture.  Never by
   SetCursorPos: Windows answers that with WM_MOUSEMOVE, which goes to the
   game, whose cursor code calls SetCursor again - an endless stream of
   messages while the pointer is on the window.  A briefing waits for the
   queue to be empty before it loads the mission and makes PROCEED live, so
   PROCEED never flashed until Alt+Tab took the pointer away (issue #2). */
HCURSOR res_cursor(u32 id);
static HCURSOR shown_cursor_pick(void);
static HCURSOR shown_cursor(void)
{
    HCURSOR c = shown_cursor_pick();
    static HCURSOR last;
    if (c != last && getenv(ENV("DREDEBUG"))) {
        rt_log("cursor shown: %s\n", c == res_cursor(140) ? "game crosshair" : c == res_cursor(103) ? "game arrow" : c ? "other" : "none");
        last = c;
    }
    return c;
}
static HCURSOR shown_cursor_pick(void)
{
    if (cursor_hidden) return NULL;
    /* away missions, the game's own cursors only: aim - its crosshair (140)
       over the 3D from the first moment; pointer - its own arrow (103) */
    if (!look_state && dre_active()) {
        if (opt_mousemode == 1 && win_on_3d) { HCURSOR c = res_cursor(140); if (c) return c; }
        if (opt_mousemode == 2) { HCURSOR c = res_cursor(103); if (c) return c; }
    }
    return host_cursor ? host_cursor : LoadCursorA(NULL, IDC_ARROW);
}
static void cursor_refresh(void);
void win_cursor_refresh(void) { cursor_refresh(); }
static void cursor_refresh(void)
{
    if (!hwnd) return;
    POINT p;
    GetCursorPos(&p);
    if (WindowFromPoint(p) != hwnd) return;
    ScreenToClient(hwnd, &p);
    RECT r;
    GetClientRect(hwnd, &r);
    if (!PtInRect(&r, p)) return;
    SetCursor(shown_cursor());
}

void win_cursor(int show)
{
    if (!in_menu) game_cursor_hidden = !show;
    cursor_hidden = in_menu ? 0 : !show;
    cursor_refresh();
}

u32 win_key_state(int vk) { return keys[vk & 0xff]; }

static int in_menu_flag(void) { return in_menu; }

/* the centre of the 3D view (game 320,126) on the screen: mouse look holds
   the pointer there - the pointer is the game's crosshair cursor, and
   clicks / aiming go to that point */
static POINT look_centre(void)
{
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    int dre_view_shift(void);   /* compact HUD: the view is shown lower (the horizon in the middle) */
    POINT p = { x + (320 * w + w / 2) / 640, y + ((126 + dre_view_shift()) * h + h / 2) / 480 };
    ClientToScreen(hwnd, &p);
    return p;
}

/* where the pointer is held: the one pixel on the view's centre (raw
   input), or the window (motion read from the pointer) */
static void look_clip_rect(RECT *r)
{
    if (look_raw) {
        POINT c = look_centre();
        *r = (RECT){ c.x, c.y, c.x + 1, c.y + 1 };
    } else {
        GetClientRect(hwnd, r);
        MapWindowPoints(hwnd, NULL, (POINT *)r, 2);
    }
}

/* once a frame: set the pointer lock up or take it down as the mode and
   the away mission come and go */
static void mouselook_update(void)
{
    static u32 last_on;
    int want = mouselook_on();
    if (want) last_on = now_ms();
    /* a loading pause in the away mission is not the end of it */
    else if (look_state && opt_mouselook && !in_menu && now_ms() - last_on < 1500) want = 1;
    if (look_state && hwnd && !hidden && GetForegroundWindow() == hwnd) {
        /* keep the lock: Windows drops the clip when the focus goes, and the
           window may have moved or changed size */
        RECT want_r, cur;
        look_clip_rect(&want_r);
        GetClipCursor(&cur);
        if (memcmp(&cur, &want_r, sizeof cur)) ClipCursor(&want_r);
    }
    if (want == look_state) return;
    look_state = want;
    look_dx = look_dy = 0;
    if (want) {
        rt_log("mouse look on\n");
        if (hwnd && !hidden) {
            if (!look_raw) {
                RAWINPUTDEVICE rid = { 1, 2, 0, hwnd };   /* generic desktop: mouse */
                look_raw = RegisterRawInputDevices(&rid, 1, sizeof rid) ? 1 : 0;
                rt_log("mouse look: raw input %s\n", look_raw ? "on" : "unavailable (pointer motion)");
            }
            RECT r;
            look_clip_rect(&r);
            ClipCursor(&r);
            POINT c = look_centre();
            SetCursorPos(c.x, c.y);
        }
        /* the pointer stays as the game has it: in the away mission it is
           the game's crosshair cursor (hiding it here left no crosshair at
           a mission start, until Q off and on made the game set it again) */
        cursor_hidden = game_cursor_hidden;
        cursor_refresh();
    } else {
        rt_log("mouse look off\n");
        if (hwnd && !hidden) ClipCursor(NULL);
        cursor_hidden = game_cursor_hidden;
        /* switched off by the player: the cursor back in the middle of the
           lower screen (the panel) */
        if (!opt_mouselook && dre_active()) {
            /* the compact HUD's inventory (Tab): the pointer to the middle of
               its small viewscreen (looting), the game's cursor on the same thing */
            int present_compact_viewscreen(int *wx, int *wy), wx, wy;
            if (present_compact_viewscreen(&wx, &wy)) {
                if (hwnd && !hidden) { POINT p = { wx, wy }; ClientToScreen(hwnd, &p); SetCursorPos(p.x, p.y); }
                rt_log("mouse look off: pointer to the viewscreen at %d,%d\n", wx, wy);
                di_motion(324 | (381u << 16));
                wm_mouse(WM_MOUSEMOVE, 0, 324, 381);
            } else {
                if (hwnd && !hidden) {
                    RECT r;
                    GetClientRect(hwnd, &r);
                    int x, y, w, h;
                    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
                    POINT p = { x + 320 * w / 640, y + 360 * h / 480 };
                    ClientToScreen(hwnd, &p);
                    SetCursorPos(p.x, p.y);
                }
                di_motion(320 | (360u << 16));
                wm_mouse(WM_MOUSEMOVE, 0, 320, 360);
            }
        }
    }
    cursor_refresh();
}

/* ---------------- USER32 natives (queue, cursor, keys) ---------------- */
void wm_mouse_fetched(u32 h, u32 msg);
int wm_paint_pending(u32 msg_addr);
void wm_get_cursor(int *x, int *y);

static void write_msg(u32 a, GMsg *m)
{
    WR32(a, m->hwnd); WR32(a + 4, m->msg); WR32(a + 8, m->wp); WR32(a + 12, m->lp);
    WR32(a + 16, m->time); WR32(a + 20, m->x); WR32(a + 24, m->y);
}

int msgq_pending(void) { return qh != qt || quit_posted; }

int msgq_get(u32 msg_addr, u32 h, u32 lo, u32 hi, int remove)
{
    (void)h;
    for (int i = qh; i != qt; i = (i + 1) % QN) {
        if ((lo || hi) && (q[i].msg < lo || q[i].msg > hi)) continue;
        GMsg m = q[i];
        int mx, my;
        wm_get_cursor(&mx, &my);
        m.x = mx; m.y = my;
        write_msg(msg_addr, &m);
        if (remove) {
            for (int j = i; j != qh; ) { int p = (j - 1 + QN) % QN; q[j] = q[p]; j = p; }
            qh = (qh + 1) % QN;
            if (m.msg >= WM_MOUSEFIRST && m.msg <= WM_MOUSELAST) wm_mouse_fetched(m.hwnd, m.msg);
        }
        return 1;
    }
    if (quit_posted && (!lo || lo <= WM_QUIT) && (!hi || hi >= WM_QUIT)) {
        GMsg m = { 0, WM_QUIT, (u32)quit_code, 0, now_ms(), 0, 0 };
        write_msg(msg_addr, &m);
        return 1;
    }
    if ((!lo && !hi) || (lo <= WM_PAINT && hi >= WM_PAINT)) return wm_paint_pending(msg_addr);
    return 0;
}

/* GetMessageA(msg, hwnd, min, max) */
void api_GetMessageA(void)
{
    for (;;) {
        win_pump(0);
        if (msgq_get(ARG(0), ARG(1), ARG(2), ARG(3), 1)) RET(RD32(ARG(0) + 4) != WM_QUIT, 4);
        thr_yield();
        if (!msgq_pending()) win_pump(1);
    }
}

/* PeekMessageA(msg, hwnd, min, max, remove) */
void api_PeekMessageA(void)
{
    static u32 n;
    win_pump(0);
    if ((++n & 3) == 0) thr_yield();
    RET(msgq_get(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4) & 1), 5);
}

void api_TranslateMessage(void) { RET(0, 1); }   /* WM_CHAR comes from the host window */
void api_PostQuitMessage(void) { extern int rt_closing; rt_closing = 1; rt_log("PostQuitMessage(%d)\n", ARG(0)); msgq_quit((int)ARG(0)); RET(0, 1); }
void api_GetMessageTime(void) { RET(now_ms(), 0); }
void api_GetMessagePos(void) { int x, y; wm_get_cursor(&x, &y); RET((u32)(x & 0xffff) | ((u32)y << 16), 0); }

/* show the host window when the game first shows one of its own */
void win_guest_shown(void)
{
    static int shown;
    if (shown) return;
    shown = 1;
    if (!hwnd) win_create(0, GAME_TITLE);
    if (hwnd && !hidden) { ShowWindow(hwnd, SW_SHOWNORMAL); SetForegroundWindow(hwnd); }
}

/* cursors: the game's own (resources of sgens.exe) become host cursors */
HCURSOR res_cursor(u32 id);
static u32 guest_cursor;
void win_set_guest_cursor(u32 c)
{
    guest_cursor = c;
    host_cursor = (c >= 0x00050000u && c < 0x00060000u) ? res_cursor(c & 0xffff) : c ? LoadCursorA(NULL, IDC_ARROW) : NULL;
    win_cursor(c != 0 && guest_cursor_count >= 0);
}
u32 win_guest_cursor(void) { return guest_cursor; }
int mouselook_locked(void) { return look_state; }
void api_SetCursor(void)
{
    u32 o = guest_cursor;
    if (now_ms() < force_cur_until + 300) RET(o, 1);   /* our power click on the panel: the crosshair stays */
    win_set_guest_cursor(ARG(0));
    RET(o, 1);
}
void api_ShowCursor(void) { guest_cursor_count += ARG(0) ? 1 : -1; win_cursor(guest_cursor_count >= 0); RET(guest_cursor_count, 1); }
/* cursor handles: 0x5xxxx = resource id of sgens.exe, 0x6xxxx = system cursor */
void api_LoadCursorA(void) { u32 id = ARG(1); RET(ARG(0) ? 0x00050000u | (id & 0xffff) : 0x00060000u | (id & 0xffff), 2); }
void api_LoadIconA(void) { RET(0x00070000u | (ARG(1) & 0xffff), 2); }
void api_GetKeyState(void) { u32 s = keys[ARG(0) & 0xff]; RET(s ? 0xff80u : 0, 1); }
void api_GetAsyncKeyState(void) { u32 s = keys[ARG(0) & 0xff]; RET(s ? 0x8000u : 0, 1); }
void api_GetKeyboardState(void) { memcpy(MEM + ARG(0), keys, 256); RET(1, 1); }
void api_GetCursorPos(void)
{
    int x, y;
    wm_get_cursor(&x, &y);
    if (now_ms() < force_cur_until) {   /* a click of ours on a panel (power_step) */
        x = force_cur_x; y = force_cur_y;
        WR32(ARG(0), x); WR32(ARG(0) + 4, y);
        RET(1, 1);
    }
    /* mouse look: the pointer is the crosshair on the view's centre - the
       away mission picks the crosshair or the arrow from this position */
    if (look_state) { x = 320; y = 126; }
    WR32(ARG(0), x); WR32(ARG(0) + 4, y);
    RET(1, 1);
}
void api_SetCursorPos(void)
{
    int gx = (s32)ARG(0), gy = (s32)ARG(1);
    if (hwnd && !hidden && GetForegroundWindow() == hwnd) {
        RECT r;
        GetClientRect(hwnd, &r);
        int x, y, w, h;
        dest_rect(r.right, r.bottom, &x, &y, &w, &h);
        POINT p = { x + gx * w / 640, y + gy * h / 480 };
        ClientToScreen(hwnd, &p);
        SetCursorPos(p.x, p.y);
    }
    wm_mouse(WM_MOUSEMOVE, 0, gx, gy);
    RET(1, 2);
}
void api_GetWindowThreadProcessId(void) { if (ARG(1)) WR32(ARG(1), 0x40); RET(0x44, 2); }
void api_GetSystemMetrics(void)
{
    u32 i = ARG(0);
    RET(i == SM_CXSCREEN ? 640 : i == SM_CYSCREEN ? 480 : i == SM_CXCURSOR || i == SM_CYCURSOR ? 32 :
        i == SM_MOUSEPRESENT ? 1 : i == SM_CXFULLSCREEN ? 640 : i == SM_CYFULLSCREEN ? 460 : i == SM_CMOUSEBUTTONS ? 3 : 0, 1);
}

/* whole-number scale of the presented picture (cursor size) */
int win_scale(void)
{
    if (!hwnd) return 1;
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    int s = (w + 320) / 640;
    return s < 1 ? 1 : s > 4 ? 4 : s;
}

/* ms since the window was created (test timeline) */
u32 win_time(void) { return now_ms() - t0; }
int keys_down_left(void) { return keys[VK_LBUTTON] != 0; }
