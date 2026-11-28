/* Small game-specific changes on top of the original code.
 *
 * Briefing -> away mission (460e3b): after PROCEED the game lets the briefing
 * music play its closing "tag" (ATAGn/CTAGn.WAV, 4-6 s) and waits for it in
 * a Sleep(0) loop before it loads the mission.  A key press or a click during
 * that wait ends it (the music is cut), and the wait's length is logged. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "rt.h"

extern u32 win_input_count;   /* window.c: key presses and clicks so far */

/* 4db4f9(code, what, line, file): the sound manager's error report - the
   game formats it and throws it away; log it */
void N_snd_error(void)
{
    char what[120] = "", file[120] = "";
    u32 w = ARG(1), f = ARG(3);
    for (int i = 0; w && i < 119 && RD8(w + i); i++) what[i] = (char)RD8(w + i), what[i + 1] = 0;
    for (int i = 0; f && i < 119 && RD8(f + i); i++) file[i] = (char)RD8(f + i), file[i + 1] = 0;
    rt_log("sound manager error %d: %s (%s line %d) from %08x\n", (s32)ARG(0), what, file, (int)ARG(2), RD32(cpu.r[R_ESP]));
    rt_wrap_orig("N_snd_error", NULL)();
}

/* 4d1620: the same for the resource manager (DAT archives) */
void N_res_error(void)
{
    char what[120] = "";
    u32 w = ARG(1);
    for (int i = 0; w && i < 119 && RD8(w + i); i++) what[i] = (char)RD8(w + i), what[i + 1] = 0;
    rt_log("resource manager error %d: %s (line %d) from %08x\n", (s32)ARG(0), what, (int)ARG(2), RD32(cpu.r[R_ESP]));
    rt_wrap_orig("N_res_error", NULL)();
}

/* 4271ce (thiscall): a slider bar draws itself - STG_FILLDEBUG logs its
   colour indices and the 16-bit colours they map to */
void N_slider_draw(void)
{
    static int dbg = -1;
    if (dbg < 0) dbg = getenv(ENV("FILLDEBUG")) != NULL;
    if (dbg) {
        u32 t = cpu.r[R_ECX];
        u32 surf = RD32(RD32(t + 4) + 0xb8), tab = RD32(surf + 0x49c);
        rt_log("slider %08x level %d segs %d colours %02x %02x %02x grad %02x %02x %02x %02x table %08x",
               t, (s32)RD32(t + 0x90), (s32)RD32(t + 0x5c), RD8(t + 0x94), RD8(t + 0x95), RD8(t + 0x96),
               RD8(t + 0x84), RD8(t + 0x85), RD8(t + 0x86), RD8(t + 0x87), tab);
        if (tab) rt_log(" -> %04x %04x %04x | %04x %04x", RD16(tab + 2 * RD8(t + 0x94)), RD16(tab + 2 * RD8(t + 0x95)),
                        RD16(tab + 2 * RD8(t + 0x96)), RD16(tab + 2 * RD8(t + 0x84)), RD16(tab + 2 * RD8(t + 0x85)));
        rt_log("\n");
    }
    rt_wrap_orig("N_slider_draw", NULL)();
}

/* 4622c6 (fastcall): a briefing's PROCEED becomes live (enabled, flashing) */
void N_brief_ready(void)
{
    rt_log("briefing: PROCEED live\n");
    rt_wrap_orig("N_brief_ready", NULL)();
}

/* Away missions: the player's forward and sideways speed ramp up / down by
 * accel * frame_ms / 100 per frame (43ad04), in whole numbers - the
 * remainder is dropped every frame.  At 1997 frame rates (60-70 ms) that
 * lost a little; at today's 20 ms it loses most of it, and crouched (half
 * the acceleration) the speed barely grows at all - so the crouch-run and
 * jump through the orifice on Antilios never gets the speed it needs.
 * tools/subst_sgens.txt makes the four divisions call this: the remainder is
 * carried to the next frame, so the ramp is the same at any frame rate. */
u32 rt_ramp_div(u32 *eax, int which)
{
    static u32 carry[4];
    static int old = -1;
    if (old < 0) old = getenv(ENV("RAMPOLD")) != NULL;   /* test: the original truncation */
    if (old) return 100u;
    u32 v = *eax + carry[which & 3];
    carry[which & 3] = v % 100u;
    *eax = v - carry[which & 3];
    return 100u;
}

/* Mouse look: the right button takes what is under the crosshair (window.c
 * sets look_take).  The game's take / use (Ctrl, a click: +0x254 / +0x258)
 * uses the item in hand (+0x2dc) if there is one - the phaser fires - and
 * reaches out with the empty hand otherwise (the hand animation, then a
 * pick at the view's centre).  Mouse look holds the pointer, so the item
 * cannot be put back in the inventory first: for this one request the
 * hand is empty, and the item is given back right after. */
int look_take;
u32 look_take_ms;                 /* when the right button asked */
static int take_running;          /* the reach below is ours */
int keys_down_left(void);   /* window.c: the left button held */
static void player_orig(u32 p)
{
    void (*orig)(void) = rt_wrap_orig("N_player_update", NULL);
    /* +0x2e8 locks the hand until the game sees the left button released
       (43a365) - our take is not the left button, so the release is ours:
       a moment after the take, else nothing could be taken or used again */
    static u32 release_at;
    if (release_at && now_ms() >= release_at) {
        release_at = 0;
        if (!(keys_down_left())) { WR32(p + 0x2e8, 0); rt_log("take: hand released\n"); }
        else release_at = now_ms() + 50;
    }
    /* a request made while a shot or a reach was still running is dropped
       after a moment - it must not reach out later on its own */
    if (look_take && now_ms() - look_take_ms > 300) { look_take = 0; rt_log("mouse look: take dropped (busy)\n"); }
    if (look_take && !RD32(p + 0x2e8)) {          /* +0x2e8: a take / use still running */
        u32 item = RD32(p + 0x2dc);
        look_take = 0;
        WR32(p + 0x2dc, 0);
        WR32(p + 0x254, 1);
        WR32(p + 0x258, 0);                       /* a click in the same frame is not a second request */
        take_running = 1;
        orig();
        take_running = 0;
        WR32(p + 0x2dc, item);
        release_at = now_ms() + 250;
        rt_log("mouse look: take (item %08x set aside)\n", item);
        return;
    }
    orig();
}

/* 431dc5 (thiscall view, from): the hand reaches out to take - logged with
   who asked, to tell the right button's take from the game's own */
void N_view_reach(void)
{
    rt_log("hand reach: %s, from %08x\n", take_running ? "mouse look take" : "the game", RD32(cpu.r[R_ESP]));
    rt_wrap_orig("N_view_reach", NULL)();
}

/* mouse look (window.c): the motion since the last frame turns (4b6790,
   heading += angle) and tilts (4b67a0, pitch -= angle) the view; the
   game's cursor stays on the centre of the view as the crosshair */
static void look_apply(void)
{
    int mouselook_on(void);
    extern int look_dx, look_dy;
    if (!mouselook_on()) return;
    int dx = look_dx, dy = look_dy;
    look_dx = look_dy = 0;
    u32 regs[8];
    memcpy(regs, cpu.r, sizeof regs);
    if (dx) guest_call(0x4b6790u, 1, (u32)(s32)(-dx * 24));
    if (dy) guest_call(0x4b67a0u, 1, (u32)(s32)(-dy * 24));   /* mouse down = look down */
    memcpy(cpu.r, regs, sizeof regs);
    WR32(GAME_MOUSE_XY, 320);
    WR32(GAME_MOUSE_XY + 4, 126);
}

/* Jumping, crouching and floating at the 1997 rate.  The away missions move
 * the player once a frame, and several parts of it count frames, not time:
 * crouching / standing changes the eye height by half a unit per frame and
 * that change becomes upward speed (the crouch-jump), the vertical position
 * moves by the speed once per frame (4b46a0) while gravity is scaled by the
 * time, the floating mode changes gravity and damping by a fixed amount per
 * frame.  Measured with the same keys: a crouch-jump goes 43 units up at a
 * 1997 PC's 18 frames a second, 33 at today's rates - the orifice on Antilios
 * (crouch, jump, two thirds into the level) cannot be reached; PCem players
 * lower the CPU clock for it.  So while the player crouches, jumps, is in the
 * air or floats, the frame driver (436c49) advances the game 20 times a
 * second with the time of those 50 ms - the controls (43ad04), the world
 * (4b5b10) and the time step - exactly like a 1997 PC; the picture is still
 * drawn every frame and mouse look still turns every frame. */
static int skip_world;            /* this frame draws only (4b5b10 left out) */
static int tick_jumpy(u32 p)
{
    u32 vy = RD32(0x57d96c);                      /* vertical speed (float) */
    return RD32(p + 0x148)                        /* floating mode */
        || RD32(p + 0x240) || RD32(p + 0x244)     /* crouch held, jump pressed */
        || RD32(p + 0x188) != RD32(p + 0x18c)     /* crouching / standing up */
        || (vy & 0x7fffffffu) != 0;               /* in the air */
}

/* 436c49 (thiscall player, advance): one away-mission frame */
void N_frame(void)
{
    void (*orig)(void) = rt_wrap_orig("N_frame", NULL);
    static u32 acc;
    static int old = -1;
    if (old < 0) old = getenv(ENV("TICKOLD")) != NULL;   /* test: every frame, as the original */
    u32 p = cpu.r[R_ECX], adv = ARG(0), dt = RD32(0x546d68);
    if (old || !adv || !p || (!acc && !tick_jumpy(p))) { acc = 0; orig(); return; }
    acc += dt;
    if (acc < 50) {                               /* draw only: no time passes */
        u32 sp = cpu.r[R_ESP];
        WR32(sp + 4, 0);
        skip_world = 1;
        look_apply();
        orig();
        skip_world = 0;
        return;
    }
    WR32(0x546d68, acc);
    acc = 0;
    orig();
    WR32(0x546d68, dt);
    extern int dre_hires_debug;
    static u32 n, t0;
    if (dre_hires_debug && ++n % 20 == 0) { rt_log("player: 1997 rate, %u steps/s\n", 20000u / (now_ms() - t0 + 1)); t0 = now_ms(); }
}

/* 4b5b10: the world's step (physics, objects) - left out on a draw-only frame */
void N_world_step(void)
{
    if (skip_world) { RET(0, 0); }
    rt_wrap_orig("N_world_step", NULL)();
}

/* 43ad04 (fastcall): the away-mission player's controls, once a frame -
   STG_DREDEBUG logs the forward / sideways speed */
/* widescreen, free aim: the game only knows its 640 screen and its view
   (504 wide in it); window.c gives the game the view's edge while the
   pointer is beside it, and the view's mouse point goes out to the pointer:
   +0xd8 (the shot reads it, 4597f0) and the x handed to the view's mouse
   handler 4310b8 (the weapon's place +0xc0).  In 4:3 nothing changes. */
static int wide_view_x(int *vx)
{
    extern int win_wide_gx, win_wide_gy;
    int dre_view_rect(int *l, int *t, int *r, int *b), dre_wide_ext(void), mouselook_locked(void);
    int l, t, r, b, ext = dre_wide_ext();
    if (mouselook_locked() || !dre_view_rect(&l, &t, &r, &b)) return 0;
    int wx = win_wide_gx, wy = win_wide_gy;
    if (wy < t || wy >= b || (wx >= l && wx < r)) return 0;   /* in the view itself, or down at the panels */
    if (wx < -ext) wx = -ext;
    if (wx > 639 + ext) wx = 639 + ext;
    *vx = wx - l;
    return 1;
}
static void wide_aim(u32 p)
{
    u32 v = RD32(p + 0x274);
    int x;
    if (!v || !wide_view_x(&x)) return;
    WR32(v + 0xd8, (u32)x);
    static u32 last;
    extern int dre_hires_debug;
    if (dre_hires_debug && now_ms() - last >= 200) {
        last = now_ms();
        rt_log("wide aim: view x %d\n", x);
    }
}
/* 4310b8: the view's mouse handler (x, y in the view) sets the weapon's
   place (+0xc0 = w/2 + 140 (x - w/2) / (w/2)).  The game draws the weapon
   into the view's own picture, so past the view's edges it would be cut
   off: beside the view the weapon goes on from where the original stops to
   the view's edge (fully seen) as the pointer goes out to the window's edge. */
#define WEAPON_HALF 60
void N_view_mouse(void)
{
    int x;
    u32 v = cpu.r[R_ECX];
    {   /* pointer mode (Q): the weapon stays in the middle, the pointer is for clicking */
        extern int opt_mousemode;
        if (opt_mousemode == 2) {
            WR32(cpu.r[R_ESP] + 4, (u32)((s16)RD16(v + 0x78) / 2));
            WR32(cpu.r[R_ESP] + 8, (u32)((s16)RD16(v + 0x7a) / 2));
            rt_wrap_orig("N_view_mouse", NULL)();
            return;
        }
    }
    {   /* test: <ENV>HITFLASH=ms - from then on every 2 s the view's hit flash
           (43199c: palette blended to red, slot 0 of view+0x4a4), as when hit */
        static int on = -1;
        static u32 next;
        extern u32 win_time(void);
        if (on < 0) on = getenv(ENV("HITFLASH")) ? atoi(getenv(ENV("HITFLASH"))) : 0;
        if (on > 0 && win_time() >= (u32)on && win_time() >= next) {
            u32 f = v + 0x4a4;
            WR32(f + 0x00, 0); WR32(f + 0x04, 255); WR32(f + 0x08, 0); WR32(f + 0x0c, 0);
            WR32(f + 0x10, 0x60); WR32(f + 0x14, 0); WR32(f + 0x18, 0);
            WR32(f + 0x1c, 80); WR32(f + 0x20, 250); WR32(f + 0x24, 700);
            next = win_time() + 2000;
            rt_log("test: hit flash\n");
        }
    }
    int in = wide_view_x(&x);
    rt_wrap_orig("N_view_mouse", NULL)();
    if (!in) return;
    extern int win_wide_gx;
    int dre_view_rect(int *l, int *t, int *r, int *b), dre_wide_ext(void);
    int l, t, r, b, ext = dre_wide_ext();
    dre_view_rect(&l, &t, &r, &b);
    int w = (s16)RD16(v + 0x78), hw = w / 2;
    if (hw < WEAPON_HALF + 140) return;
    int c;
    if (x < 0) {
        int span = l + ext, d = -x > span ? span : -x;
        int c0 = hw - 140, cm = WEAPON_HALF;
        c = c0 - (c0 - cm) * d / (span ? span : 1);
    } else {
        int span = 640 + ext - r, d = x - (w - 1) > span ? span : x - (w - 1);
        int c0 = hw + 140, cm = w - WEAPON_HALF;
        c = c0 + (cm - c0) * d / (span ? span : 1);
    }
    WR32(v + 0xc0, (u32)c);
    WR32(v + 0xd8, (u32)x);
}

void N_player_update(void)
{
    u32 p = cpu.r[R_ECX];
    dre_player = p;
    {   /* test: <ENV>FLOAT=ms switches the floating mode on (the player's 440c72, as the mission script does) */
        static int done;
        const char *f = getenv(ENV("FLOAT"));
        extern u32 win_time(void);
        if (f && !done && win_time() >= (u32)atoi(f)) {
            done = 1;
            u32 regs[8];
            memcpy(regs, cpu.r, sizeof regs);
            cpu.r[R_ECX] = p;
            guest_call(0x440c72u, 1, 1u);
            memcpy(cpu.r, regs, sizeof regs);
            rt_log("test: floating mode on\n");
        }
    }
    {   /* test: <ENV>PFLAGS=hex - these bits set in the player's mode flags (+0x1e4) */
        const char *f = getenv(ENV("PFLAGS"));
        if (f) WR8(p + 0x1e4, RD8(p + 0x1e4) | (u8)strtoul(f, NULL, 16));
    }
    wide_aim(p);
    player_orig(p);
    look_apply();
    {   /* test: <ENV>JUMPLOG - every frame: time, eye height, crouch / jump terms, vertical speed */
        static int on = -1;
        extern u32 win_time(void);
        if (on < 0) on = getenv(ENV("JUMPLOG")) != NULL;
        u32 body = RD32(0x57d950);
        if (on && body) {
            float vy; u32 vb = RD32(body + 16); memcpy(&vy, &vb, 4);
            rt_log("jump: t %u dt %u eye %.3f h98c %.3f c62 %.3f j5e %.3f vy %.3f air %d\n", win_time(), RD32(0x546d68),
                   (s32)RD32(0x57d9bc) / 65536.0, (s32)RD32(0x57d98c) / 65536.0, (s32)RD32(p + 0x188) / 65536.0,
                   (s32)RD32(p + 0x178) / 65536.0, vy, (int)RD32(p + 0x1a4));
        }
    }
    extern int dre_hires_debug;
    static u32 last;
    if (dre_hires_debug && now_ms() - last >= 200) {
        last = now_ms();
        rt_log("player: busy %08x speed %d side %d mode %d dt %u heading %04x pitch %d cursor %d,%d pos %.3f %.3f %.3f\n", RD32(p + 0x2e8), (s32)RD32(p + 0xf8), (s32)RD32(p + 0x100),
               (s32)RD32(p + 0x148), RD32(0x546d68), RD16(0x57d9c8), (s32)RD32(0x57d9d4), (s32)RD32(GAME_MOUSE_XY), (s32)RD32(GAME_MOUSE_XY + 4),
               (s32)RD32(0x57d9b8) / 65536.0, (s32)RD32(0x57d9c0) / 65536.0, (s32)RD32(0x57d9bc) / 65536.0);
    }
}

/* 46233f: a briefing's PROCEED flashes (its bleep) - the first few logged */
void N_brief_flash(void)
{
    static int n;
    if (n < 3) rt_log("briefing: PROCEED flash %d\n", ++n);
    rt_wrap_orig("N_brief_flash", NULL)();
}

/* 4cc6e0(path, archive, flag) "ResAttach": the resource manager serves the
   files of an archive under a path.  The music is one archive per disc
   (MUSIC.1 / MUSIC.2) under <hd>\DATA\MUSIC, and the game attaches only the
   one of the disc it thinks is in the drive - a track from the other disc
   is not found and the mission plays without music.  Both discs are here:
   with one music archive the other is attached under the same path too. */
void N_res_attach(void)
{
    void (*orig)(void) = rt_wrap_orig("N_res_attach", NULL);
    u32 dir = ARG(0), arc = ARG(1), flag = ARG(2);
    char name[300] = "";
    for (int i = 0; arc && i < 299 && RD8(arc + i); i++) name[i] = (char)RD8(arc + i), name[i + 1] = 0;
    orig();
    size_t l = strlen(name);
    if (l < 7 || _strnicmp(name + l - 7, "MUSIC.", 6) || (name[l - 1] != '1' && name[l - 1] != '2')) return;
    u32 keep = cpu.r[R_EAX];
    static const u32 scratch = 0x3ff00000u;
    VirtualAlloc(MEM + scratch, 0x1000, MEM_COMMIT, PAGE_READWRITE);
    name[l - 1] = name[l - 1] == '1' ? '2' : '1';
    memcpy(MEM + scratch, name, l + 1);
    u32 regs[8];
    memcpy(regs, cpu.r, sizeof regs);
    guest_call_fn(orig, 3, dir, scratch, flag);
    rt_log("music: %s attached too -> %08x\n", name, cpu.r[R_EAX]);
    memcpy(cpu.r, regs, sizeof regs);
    cpu.r[R_EAX] = keep;
}

/* 4d6b16(sound): is it still playing? */
void N_sound_playing(void)
{
    static u32 wait_start, wait_input, waiting;
    u32 ra = RD32(cpu.r[R_ESP]);
    if (ra != 0x46110cu) { rt_wrap_orig("N_sound_playing", NULL)(); return; }
    if (!waiting) { waiting = 1; wait_start = now_ms(); wait_input = win_input_count; }
    rt_wrap_orig("N_sound_playing", NULL)();
    if (cpu.r[R_EAX] && win_input_count != wait_input) {
        rt_log("briefing music tag skipped after %u ms\n", now_ms() - wait_start);
        cpu.r[R_EAX] = 0;
    }
    if (!cpu.r[R_EAX]) {
        rt_log("briefing music tag wait: %u ms\n", now_ms() - wait_start);
        waiting = 0;
    }
}

/* 430756 (fastcall view): once a frame the away mission picks its cursor -
   the crosshair (+0x120c) over the 3D view, the arrow (+0x1208) elsewhere -
   and calls SetCursor only when its choice (+0x1210: 1 / 2) changes.  When
   a mission starts, the loading screen's cursor can be up while the choice
   already says crosshair, so it never came back (mouse look: Q twice).  In
   mouse look the choice is forgotten whenever the cursor shown is not the
   one it names, and the game sets it again. */
void N_view_cursor(void)
{
    u32 v = cpu.r[R_ECX];
    int mouselook_locked(void);
    u32 win_guest_cursor(void);
    if (v && mouselook_locked()) {
        u32 st = RD32(v + 0x1210);
        u32 want = st == 1 ? RD32(v + 0x120c) : st == 2 ? RD32(v + 0x1208) : 0;
        if (want && win_guest_cursor() != want) WR32(v + 0x1210, 0);
    }
    rt_wrap_orig("N_view_cursor", NULL)();
}
