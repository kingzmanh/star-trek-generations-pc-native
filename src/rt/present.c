/* Presentation: the game's 640x480 8-bit screen through Direct3D 9.
 *
 * Each frame: palette -> 32-bit texture, optional FXAA, upscale to the
 * window with the chosen filter (nearest, bilinear, Catmull-Rom bicubic,
 * sharp bilinear, xBR), optional contrast-adaptive sharpening - the same
 * post chain as our other ports (Dos tools kit).  Options are in the
 * window's menu bar (Video / View / Help) and neverhood.ini [video]. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "rt.h"
#include "console_art.h"

int opt_fullscreen = 1, opt_filter = 2, opt_sharpen = 1, opt_fxaa = 0, opt_aspect = 0, opt_showfps = 0;
/* Resolution: 0 = upscale straight to the window; 1-4 = upscale to N x
   640x480 first (the filter works at a whole multiple), then fit that
   picture to the window.  The game's art is 640x480: no extra detail. */
int opt_scale = 0;
int opt_moviecolor = 1;
int opt_moviefull = 1;     /* movies fill the screen (only the picture, no letterbox) */
int opt_wide = 0;           /* away missions: 3D in the pillarbox of a wide window */
int opt_mouselook = 0;      /* away missions: mouse look (Q) */
int opt_mousemode = 1;      /* Q: 0 look (crosshair in the middle), 1 aim (the weapon follows the mouse), 2 pointer (click things) */
static u32 mm_notice_ms;    /* the mode just changed: shown for a moment */
int opt_hud = 0;            /* widescreen panels: 0 = in the middle, 1 = split to the sides (console art between), 2 = compact HUD */
int present_hud_mode(void);
static int hud_prev = 0;    /* F3: the layout to go back to from the compact HUD */
int opt_fov = 90;           /* away missions: horizontal field of view, degrees (90 = original) */
int opt_render = 4;       /* internal resolution of the live 3D (1 = original) */   /* movies from the decoder in 24-bit colour instead of the game's 16-bit copy */
static char ini_path[700];
static HWND hwnd;
static IDirect3D9 *d3d;
static IDirect3DDevice9 *dev;
static D3DPRESENT_PARAMETERS pp;
static IDirect3DTexture9 *src_tex, *aa_tex, *up_tex;
HiresLayer hires_layer;
static IDirect3DTexture9 *ov_tex;   /* the N x 3D layer */
static IDirect3DTexture9 *con_tex;  /* the console band of the split panels */
static IDirect3DTexture9 *hud_tex, *wpn_tex;
static int hud_tw, hud_th, wpn_tw, wpn_th, hud_key = -1;
static int inv_open, inv_ml;
static u32 inv_close_at;
void present_toggle_inventory(void);
static int con_w, con_h, con_tick = -1, con_key = -1;
static int ov_w, ov_h;
static IDirect3DSurface9 *aa_surf, *up_surf;
static UINT up_w, up_h;
static IDirect3DVertexShader9 *vs_blit;
static IDirect3DPixelShader9 *ps_alpha, *ps_copy, *ps_bicubic, *ps_sharpbil, *ps_fxaa, *ps_sharpen, *ps_over, *ps_xbr;
static IDirect3DVertexDeclaration9 *blit_decl;
static int d3d_ok;

typedef HRESULT (WINAPI *D3DCompile_t)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, void **, void **);
typedef struct { void **vt; } Blob;

static void *compile(const char *src, const char *profile, SIZE_T *n)
{
    static D3DCompile_t comp;
    if (!comp) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        if (!m) m = LoadLibraryA("d3dcompiler_43.dll");
        if (m) comp = (D3DCompile_t)(void *)GetProcAddress(m, "D3DCompile");
        if (!comp) { rt_log("video: no HLSL compiler (d3dcompiler_47.dll)\n"); return NULL; }
    }
    Blob *code = NULL, *err = NULL;
    if (FAILED(comp(src, strlen(src), "post", NULL, NULL, "main", profile, 0, 0, (void **)&code, (void **)&err))) {
        if (err) { rt_log("video: shader error: %s\n", (const char *)((void *(WINAPI *)(void *))err->vt[3])(err)); ((ULONG(WINAPI *)(void *))err->vt[2])(err); }
        return NULL;
    }
    if (err) ((ULONG(WINAPI *)(void *))err->vt[2])(err);
    *n = ((SIZE_T(WINAPI *)(void *))code->vt[4])(code);
    void *p = malloc(*n);
    memcpy(p, ((void *(WINAPI *)(void *))code->vt[3])(code), *n);
    ((ULONG(WINAPI *)(void *))code->vt[2])(code);
    return p;
}

static const char *VS_BLIT =
    "float4 hp : register(c0);\n"
    "struct V { float4 p : POSITION; float2 t : TEXCOORD0; };\n"
    "V main(float4 p : POSITION, float2 t : TEXCOORD0) { V o; o.p = float4(p.xy + hp.xy, 0, 1); o.t = t; return o; }\n";
/* edge-directed pixel-art upscaler (own implementation of the xBR level-2
   rules: corner/edge detection on luma in a 5x5 neighbourhood, 30/45/60
   degree edges redrawn as smooth lines, blended over about one output
   pixel) - for 2D screens, fonts and the game's sprites */
static const char *PS_XBR =
    "sampler2D s : register(s0);\n"
    "float4 ts : register(c1);   // w, h, 1/w, 1/h of the source\n"
    "float4 k : register(c2);    // x = output pixels per source pixel\n"
    "static const float3 Y = float3(0.2126, 0.7152, 0.0722);\n"
    "static const float4 Ao = float4(1.0, -1.0, -1.0, 1.0);\n"
    "static const float4 Bo = float4(1.0, 1.0, -1.0, -1.0);\n"
    "static const float4 Co = float4(1.5, 0.5, -0.5, 0.5);\n"
    "static const float4 Ax = float4(1.0, -1.0, -1.0, 1.0);\n"
    "static const float4 Bx = float4(0.5, 2.0, -0.5, -2.0);\n"
    "static const float4 Cx = float4(1.0, 1.0, -0.5, 0.0);\n"
    "static const float4 Ay = float4(1.0, -1.0, -1.0, 1.0);\n"
    "static const float4 By = float4(2.0, 0.5, -2.0, -0.5);\n"
    "static const float4 Cy = float4(2.0, 0.0, -1.0, 0.5);\n"
    "float4 df(float4 a, float4 b) { return abs(a - b); }\n"
    "float cdf(float3 a, float3 b) { float3 d = abs(a - b); return d.r + d.g + d.b; }\n"
    "float4 neq(float4 a, float4 b) { return step(0.002, abs(a - b)); }\n"
    "float4 eqv(float4 a, float4 b) { return 1.0 - step(0.06, abs(a - b)); }\n"
    "float4 wdist(float4 a, float4 b, float4 c, float4 d, float4 e, float4 f, float4 g, float4 h)\n"
    "{\n"
    "    return df(a, b) + df(a, c) + df(d, e) + df(d, f) + 4.0 * df(g, h);\n"
    "}\n"
    "float3 T(float2 c, float x, float y) { return tex2D(s, c + float2(x, y) * ts.zw).rgb; }\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
    "    float2 p = uv * ts.xy;\n"
    "    float2 fp = frac(p);\n"
    "    float2 c = (floor(p) + 0.5) * ts.zw;\n"
    "    float3 A1 = T(c, -1, -2), B1 = T(c, 0, -2), C1 = T(c, 1, -2);\n"
    "    float3 A0 = T(c, -2, -1), A = T(c, -1, -1), B = T(c, 0, -1), C = T(c, 1, -1), C4 = T(c, 2, -1);\n"
    "    float3 D0 = T(c, -2, 0), D = T(c, -1, 0), E = T(c, 0, 0), F = T(c, 1, 0), F4 = T(c, 2, 0);\n"
    "    float3 G0 = T(c, -2, 1), G = T(c, -1, 1), H = T(c, 0, 1), I = T(c, 1, 1), I4 = T(c, 2, 1);\n"
    "    float3 G5 = T(c, -1, 2), H5 = T(c, 0, 2), I5 = T(c, 1, 2);\n"
    "    float4 b = float4(dot(B, Y), dot(D, Y), dot(H, Y), dot(F, Y));\n"
    "    float4 cc = float4(dot(C, Y), dot(A, Y), dot(G, Y), dot(I, Y));\n"
    "    float ee = dot(E, Y);\n"
    "    float4 e = float4(ee, ee, ee, ee);\n"
    "    float4 d = b.yzwx, f = b.wxyz, g = cc.zwxy, h = b.zwxy, i = cc.wxyz;\n"
    "    float4 i4 = float4(dot(I4, Y), dot(C1, Y), dot(A0, Y), dot(G5, Y));\n"
    "    float4 i5 = float4(dot(I5, Y), dot(C4, Y), dot(A1, Y), dot(G0, Y));\n"
    "    float4 h5 = float4(dot(H5, Y), dot(F4, Y), dot(B1, Y), dot(D0, Y));\n"
    "    float4 f4 = h5.yzwx;\n"
    "    float4 fx = Ao * fp.y + Bo * fp.x;\n"
    "    float4 fxl = Ax * fp.y + Bx * fp.x;\n"
    "    float4 fxu = Ay * fp.y + By * fp.x;\n"
    "    float4 lv0 = neq(e, f) * neq(e, h);\n"
    "    float4 lv1 = lv0 * saturate((1 - eqv(f, b)) * (1 - eqv(h, d)) + eqv(e, i) * (1 - eqv(f, i4)) * (1 - eqv(h, i5)) + eqv(e, g) + eqv(e, cc));\n"
    "    float4 lv2l = neq(e, g) * neq(d, g);\n"
    "    float4 lv2u = neq(e, cc) * neq(b, cc);\n"
    "    float dl = clamp(1.0 / k.x, 0.08, 0.5);   // blend width: about one output pixel\n"
    "    float4 delta = float4(dl, dl, dl, dl);\n"
    "    float4 fx45 = saturate((fx + delta - Co) / (2 * delta));\n"
    "    float4 fx30 = saturate((fxl + delta - Cx) / (2 * delta));\n"
    "    float4 fx60 = saturate((fxu + delta - Cy) / (2 * delta));\n"
    "    float4 wd1 = wdist(e, cc, g, i, h5, f4, h, f);\n"
    "    float4 wd2 = wdist(h, d, i5, f, i4, b, e, i);\n"
    "    float4 edr = step(wd1, wd2) * (1 - step(wd2, wd1)) * lv1;   // wd1 < wd2\n"
    "    float4 edrl = step(2.0 * df(f, g), df(h, cc)) * lv2l * edr;\n"
    "    float4 edru = step(2.0 * df(h, cc), df(f, g)) * lv2u * edr;\n"
    "    fx45 *= edr; fx30 *= edrl; fx60 *= edru;\n"
    "    float4 px = step(df(e, f), df(e, h));\n"
    "    float4 mx = max(max(fx30, fx60), fx45);\n"
    "    float3 r1 = lerp(E, lerp(H, F, px.x), mx.x);\n"
    "    r1 = lerp(r1, lerp(B, D, px.z), mx.z);\n"
    "    float3 r2 = lerp(E, lerp(F, B, px.y), mx.y);\n"
    "    r2 = lerp(r2, lerp(D, H, px.w), mx.w);\n"
    "    float3 r = lerp(r1, r2, step(cdf(E, r1), cdf(E, r2)));\n"
    "    return float4(r, 1);\n"
    "}\n";
static const char *PS_OVER =
    "sampler2D s : register(s0);\n"
    "float4 main(float2 t : TEXCOORD0) : COLOR { return tex2D(s, t); }\n";
/* the N x 3D layer: colour and coverage as they are (premultiplied) */
static const char *PS_ALPHA =
    "sampler2D s : register(s0);"
    "float4 main(float2 t : TEXCOORD0) : COLOR { return tex2D(s, t); }";
static const char *PS_COPY =
    "sampler2D s : register(s0);\n"
    "float4 main(float2 t : TEXCOORD0) : COLOR { return float4(tex2D(s, t).rgb, 1); }\n";
/* Catmull-Rom bicubic in 9 bilinear taps */
static const char *PS_BICUBIC =
    "sampler2D s : register(s0);\n"
    "float4 ts : register(c1);\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
    "  float2 sp = uv * ts.xy, t1 = floor(sp - 0.5) + 0.5, f = sp - t1;\n"
    "  float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  float2 w12 = w1 + w2, o12 = w2 / w12;\n"
    "  float2 p0 = (t1 - 1) * ts.zw, p3 = (t1 + 2) * ts.zw, p12 = (t1 + o12) * ts.zw;\n"
    "  float3 r = 0;\n"
    "  r += tex2D(s, float2(p0.x, p0.y)).rgb * w0.x * w0.y;  r += tex2D(s, float2(p12.x, p0.y)).rgb * w12.x * w0.y;  r += tex2D(s, float2(p3.x, p0.y)).rgb * w3.x * w0.y;\n"
    "  r += tex2D(s, float2(p0.x, p12.y)).rgb * w0.x * w12.y; r += tex2D(s, float2(p12.x, p12.y)).rgb * w12.x * w12.y; r += tex2D(s, float2(p3.x, p12.y)).rgb * w3.x * w12.y;\n"
    "  r += tex2D(s, float2(p0.x, p3.y)).rgb * w0.x * w3.y;  r += tex2D(s, float2(p12.x, p3.y)).rgb * w12.x * w3.y;  r += tex2D(s, float2(p3.x, p3.y)).rgb * w3.x * w3.y;\n"
    "  return float4(saturate(r), 1);\n"
    "}\n";
/* sharp bilinear: nearest inside each source pixel, a one-output-pixel
   bilinear seam at its edges (crisp pixels without uneven sizes) */
static const char *PS_SHARPBIL =
    "sampler2D s : register(s0);\n"
    "float4 ts : register(c1);\n"
    "float4 k : register(c2);   // xy = output pixels per source pixel\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
    "  float2 t = uv * ts.xy, fl = floor(t), c = t - fl - 0.5;\n"
    "  float2 r = 0.5 - 0.5 / k.xy;\n"
    "  float2 f = (c - clamp(c, -r, r)) * k.xy + 0.5;\n"
    "  return float4(tex2D(s, (fl + f) * ts.zw).rgb, 1);\n"
    "}\n";
static const char *PS_FXAA =
    "sampler2D s : register(s0);\n"
    "float4 ts : register(c1);\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
    "  float2 rcp = ts.zw;\n"
    "  float3 nw = tex2D(s, uv + float2(-1, -1) * rcp).rgb, ne = tex2D(s, uv + float2(1, -1) * rcp).rgb;\n"
    "  float3 sw = tex2D(s, uv + float2(-1, 1) * rcp).rgb, se = tex2D(s, uv + float2(1, 1) * rcp).rgb, m = tex2D(s, uv).rgb;\n"
    "  float3 L = float3(0.299, 0.587, 0.114);\n"
    "  float lnw = dot(nw, L), lne = dot(ne, L), lsw = dot(sw, L), lse = dot(se, L), lm = dot(m, L);\n"
    "  float lmin = min(lm, min(min(lnw, lne), min(lsw, lse))), lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));\n"
    "  float2 dir = float2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));\n"
    "  float red = max((lnw + lne + lsw + lse) * (0.25 / 8.0), 1.0 / 128.0);\n"
    "  float rmin = 1.0 / (min(abs(dir.x), abs(dir.y)) + red);\n"
    "  dir = clamp(dir * rmin, -8.0, 8.0) * rcp;\n"
    "  float3 a = 0.5 * (tex2D(s, uv + dir * (1.0 / 3.0 - 0.5)).rgb + tex2D(s, uv + dir * (2.0 / 3.0 - 0.5)).rgb);\n"
    "  float3 b = a * 0.5 + 0.25 * (tex2D(s, uv - dir * 0.5).rgb + tex2D(s, uv + dir * 0.5).rgb);\n"
    "  float lb = dot(b, L);\n"
    "  return float4((lb < lmin || lb > lmax) ? a : b, 1);\n"
    "}\n";
/* contrast-adaptive sharpening (own implementation of the CAS idea) */
static const char *PS_SHARPEN =
    "sampler2D s : register(s0);\n"
    "float4 ts : register(c1);\n"
    "float4 k : register(c2);   // x = sharpness 0..1\n"
    "float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
    "  float2 d = ts.zw;\n"
    "  float3 c = tex2D(s, uv).rgb, n = tex2D(s, uv + float2(0, -d.y)).rgb, so = tex2D(s, uv + float2(0, d.y)).rgb;\n"
    "  float3 e = tex2D(s, uv + float2(d.x, 0)).rgb, w = tex2D(s, uv + float2(-d.x, 0)).rgb;\n"
    "  float3 mn = min(c, min(min(n, so), min(e, w))), mx = max(c, max(max(n, so), max(e, w)));\n"
    "  float3 amp = sqrt(saturate(min(mn, 2.0 - mx) / max(mx, 1e-5)));\n"
    "  float3 wt = -amp / lerp(8.0, 5.0, k.x);\n"
    "  return float4(saturate((c + (n + so + e + w) * wt) / (1.0 + 4.0 * wt)), 1);\n"
    "}\n";

static IDirect3DPixelShader9 *mk_ps(const char *src)
{
    SIZE_T n;
    void *bc = compile(src, "ps_3_0", &n);
    IDirect3DPixelShader9 *ps = NULL;
    if (bc) { IDirect3DDevice9_CreatePixelShader(dev, (const DWORD *)bc, &ps); free(bc); }
    return ps;
}

static void release_targets(void)
{
    if (src_tex) { IDirect3DTexture9_Release(src_tex); src_tex = NULL; }
    if (ov_tex) { IDirect3DTexture9_Release(ov_tex); ov_tex = NULL; }
    if (con_tex) { IDirect3DTexture9_Release(con_tex); con_tex = NULL; }
    if (hud_tex) { IDirect3DTexture9_Release(hud_tex); hud_tex = NULL; hud_key = -1; }
    if (wpn_tex) { IDirect3DTexture9_Release(wpn_tex); wpn_tex = NULL; }
    if (aa_surf) { IDirect3DSurface9_Release(aa_surf); aa_surf = NULL; }
    if (aa_tex) { IDirect3DTexture9_Release(aa_tex); aa_tex = NULL; }
    if (up_surf) { IDirect3DSurface9_Release(up_surf); up_surf = NULL; }
    if (up_tex) { IDirect3DTexture9_Release(up_tex); up_tex = NULL; }
    up_w = up_h = 0;
}

static void desktop_size(UINT *w, UINT *h)
{
    *w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    *h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (*w < 640) *w = 640;
    if (*h < 480) *h = 480;
}

static int d3d_init(void)
{
    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return 0;
    memset(&pp, 0, sizeof pp);
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_COPY;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    desktop_size(&pp.BackBufferWidth, &pp.BackBufferHeight);
    pp.hDeviceWindow = hwnd;
    /* the game paces itself (Flip waits like the 60 Hz vertical blank): no blocking Present */
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    HRESULT h1 = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                         D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev), h2 = h1;
    if (FAILED(h1)) h2 = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev);
    if (FAILED(h2)) {
        static int nlog;
        if (nlog++ < 3) rt_log("video: CreateDevice failed %08lx / %08lx (back buffer %ux%u)\n", h1, h2, pp.BackBufferWidth, pp.BackBufferHeight);
        IDirect3D9_Release(d3d);
        d3d = NULL;
        return 0;
    }
    SIZE_T n;
    void *bc = compile(VS_BLIT, "vs_3_0", &n);
    if (bc) { IDirect3DDevice9_CreateVertexShader(dev, (const DWORD *)bc, &vs_blit); free(bc); }
    ps_copy = mk_ps(PS_COPY);
    ps_alpha = mk_ps(PS_ALPHA);
    ps_bicubic = mk_ps(PS_BICUBIC);
    ps_sharpbil = mk_ps(PS_SHARPBIL);
    ps_fxaa = mk_ps(PS_FXAA);
    ps_sharpen = mk_ps(PS_SHARPEN);
    ps_over = mk_ps(PS_OVER);
    ps_xbr = mk_ps(PS_XBR);
    (void)ps_over;
    D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_POSITION, 0},
                              {0, 8, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0}, D3DDECL_END()};
    IDirect3DDevice9_CreateVertexDeclaration(dev, el, &blit_decl);
    if (!vs_blit || !ps_copy) rt_log("video: post shaders unavailable, plain scaling only\n");
    rt_log("video: Direct3D 9, back buffer %ux%u\n", pp.BackBufferWidth, pp.BackBufferHeight);
    return 1;
}

static int src_w, src_h;
static int ensure_targets(UINT ow, UINT oh, int sw, int sh)
{
    if (src_tex && (sw != src_w || sh != src_h)) {
        IDirect3DTexture9_Release(src_tex); src_tex = NULL;
        if (aa_surf) { IDirect3DSurface9_Release(aa_surf); aa_surf = NULL; }
        if (aa_tex) { IDirect3DTexture9_Release(aa_tex); aa_tex = NULL; }
    }
    if (!src_tex) {
        if (FAILED(IDirect3DDevice9_CreateTexture(dev, sw, sh, 1, D3DUSAGE_DYNAMIC, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &src_tex, NULL))) return 0;
        if (SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, sw, sh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &aa_tex, NULL)))
            IDirect3DTexture9_GetSurfaceLevel(aa_tex, 0, &aa_surf);
        src_w = sw; src_h = sh;
    }
    if (ow != up_w || oh != up_h) {
        if (up_surf) { IDirect3DSurface9_Release(up_surf); up_surf = NULL; }
        if (up_tex) { IDirect3DTexture9_Release(up_tex); up_tex = NULL; }
        if (SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, ow, oh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &up_tex, NULL)))
            IDirect3DTexture9_GetSurfaceLevel(up_tex, 0, &up_surf);
        up_w = ow; up_h = oh;
    }
    return 1;
}

static void blit(IDirect3DTexture9 *src, UINT sw, UINT sh, IDirect3DPixelShader9 *ps, D3DVIEWPORT9 vp, int linear)
{
    IDirect3DDevice9_SetViewport(dev, &vp);
    float hp[4] = {-1.0f / vp.Width, 1.0f / vp.Height, 0, 0};
    float ts[4] = {(float)sw, (float)sh, 1.0f / sw, 1.0f / sh};
    IDirect3DDevice9_SetVertexShaderConstantF(dev, 0, hp, 1);
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 1, ts, 1);
    IDirect3DDevice9_SetPixelShader(dev, ps);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)src);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    float q[4][4] = {{-1, 1, 0, 0}, {1, 1, 1, 0}, {-1, -1, 0, 1}, {1, -1, 1, 1}};
    IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, 16);
}

/* part of a texture (u0..u1, v0..v1 of it) into a viewport */
static void blit_part(IDirect3DTexture9 *src, UINT sw, UINT sh, IDirect3DPixelShader9 *ps, D3DVIEWPORT9 vp, int linear,
                      float u0, float v0, float u1, float v1)
{
    IDirect3DDevice9_SetViewport(dev, &vp);
    float hp[4] = {-1.0f / vp.Width, 1.0f / vp.Height, 0, 0};
    float ts[4] = {(float)sw, (float)sh, 1.0f / sw, 1.0f / sh};
    IDirect3DDevice9_SetVertexShaderConstantF(dev, 0, hp, 1);
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 1, ts, 1);
    IDirect3DDevice9_SetPixelShader(dev, ps);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)src);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    float q[4][4] = {{-1, 1, u0, v0}, {1, 1, u1, v0}, {-1, -1, u0, v1}, {1, -1, u1, v1}};
    IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, 16);
}

/* Widescreen layout (Game > Widescreen 3D, away missions): the 3D fills the
   whole wide window, down to the bottom beside the panels; the panel rows
   of the 640x480 screen (officer, phaser bar, viewscreen, inventory,
   subtitles) stay in their 4:3 place in the middle, drawn over it. */
#define HUD_TOP 252

/* where the 640x480 picture goes in a cw x ch client area */
static int pic_w = 640, pic_h = 480;   /* shape of the picture being shown (a filling movie: 2:1) */
/* hires_dre.c: how far the pillarbox reaches on each side now, in 640-frame
   pixels (0: none - the picture fills the width) */
void present_dest_rect(int cw, int ch, int *dx, int *dy, int *dw, int *dh);
int present_pillar_640(void)
{
    if (!hwnd) return 0;
    RECT r;
    GetClientRect(hwnd, &r);
    int dx, dy, dw, dh;
    present_dest_rect(r.right, r.bottom, &dx, &dy, &dw, &dh);
    return dw > 0 && dx > 0 ? dx * 640 / dw : 0;
}

void present_dest_rect(int cw, int ch, int *dx, int *dy, int *dw, int *dh)
{
    *dx = 0; *dy = 0; *dw = cw; *dh = ch;
    /* a movie filling the screen (not 4:3) always fits the window, whatever the aspect setting */
    if (opt_aspect == 0 || pic_w * 3 != pic_h * 4) {
        if (cw * pic_h > ch * pic_w) { *dw = ch * pic_w / pic_h; *dx = (cw - *dw) / 2; }
        else { *dh = cw * pic_h / pic_w; *dy = (ch - *dh) / 2; }
    } else if (opt_aspect == 2) {
        int k = cw / 640 < ch / 480 ? cw / 640 : ch / 480;
        if (k < 1) k = 1;
        *dw = 640 * k; *dh = pic_h * 640 / pic_w * k;
        if (*dw > cw) *dw = cw;
        if (*dh > ch) *dh = ch;
        *dx = (cw - *dw) / 2; *dy = (ch - *dh) / 2;
    }
    if (*dw < 1) *dw = 1;
    if (*dh < 1) *dh = 1;
}

/* returns 0 when Direct3D is not available (window.c falls back to GDI) */
/* Split panels (widescreen, Video > Panels > Split to the sides): the
   officer panel at the window's left edge, the inventory at its right edge,
   the phaser bar / viewscreen and the subtitle line in place; the gaps
   between them get the console art (console_art.c). window.c maps clicks
   the same way (present_split_geom). */
#define HUD_BOTTOM 460
#define HUD_LEFT_END 207       /* officer panel: x 0..207 */
#define HUD_RIGHT_START 434    /* inventory: x 434..640 */
static uint32_t *con_px;
static void draw_split_panels(UINT cw, int dx, int dy, int dw, int dh, UINT uw, UINT uh)
{
    int wy0 = dy + HUD_TOP * dh / 480, wy1 = dy + HUD_BOTTOM * dh / 480, wb = dy + dh;
    int bw = (int)cw, bh = wb - wy0;
    if (bw <= 0 || bh <= 0) return;
    /* the console band behind */
    int tick = (int)(GetTickCount() / 500);
    int key = bw * 7919 + bh * 31 + dx;
    if (con_tex && (con_w != bw || con_h != bh)) { IDirect3DTexture9_Release(con_tex); con_tex = NULL; }
    if (!con_tex && SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, bw, bh, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &con_tex, NULL))) {
        con_w = bw; con_h = bh; con_tick = -1;
    }
    if (!con_tex) return;
    if (tick != con_tick || key != con_key) {
        con_px = realloc(con_px, (size_t)bw * bh * 4);
        float s = dw / 640.0f;
        ConsoleGeom g = { s, (int)(HUD_LEFT_END * s), dx + (int)(HUD_LEFT_END * s),
                          dx + (int)(HUD_RIGHT_START * s), bw - (int)((640 - HUD_RIGHT_START) * s),
                          wy1 - wy0, dx, dx + dw };
        console_art_draw(con_px, bw, bh, bw, &g, tick);
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DTexture9_LockRect(con_tex, 0, &lr, NULL, D3DLOCK_DISCARD))) {
            for (int y = 0; y < bh; y++) memcpy((u8 *)lr.pBits + y * lr.Pitch, con_px + (size_t)y * bw, (size_t)bw * 4);
            IDirect3DTexture9_UnlockRect(con_tex, 0);
        }
        con_tick = tick; con_key = key;
    }
    D3DVIEWPORT9 vb = {0, (DWORD)wy0, (DWORD)bw, (DWORD)bh, 0, 1};
    blit_part(con_tex, bw, bh, ps_copy, vb, 0, 0.0f, 0.0f, 1.0f, 1.0f);
    /* the panels over it */
    struct { int sx0, sy0, sx1, sy1, wx0; } part[4] = {
        { 0, HUD_TOP, HUD_LEFT_END, HUD_BOTTOM, 0 },
        { HUD_RIGHT_START, HUD_TOP, 640, HUD_BOTTOM, (int)cw - (640 - HUD_RIGHT_START) * dw / 640 },
        { HUD_LEFT_END, HUD_TOP, HUD_RIGHT_START, HUD_BOTTOM, dx + HUD_LEFT_END * dw / 640 },
        { 0, HUD_BOTTOM, 640, 480, dx },
    };
    for (int i = 0; i < 4; i++) {
        int py0 = dy + part[i].sy0 * dh / 480, py1 = dy + part[i].sy1 * dh / 480;
        int ww = (part[i].sx1 - part[i].sx0) * dw / 640;
        D3DVIEWPORT9 vp = {(DWORD)part[i].wx0, (DWORD)py0, (DWORD)ww, (DWORD)(py1 - py0), 0, 1};
        blit_part(up_tex, uw, uh, ps_copy, vp, 1, part[i].sx0 / 640.0f, part[i].sy0 / 480.0f,
                  part[i].sx1 / 640.0f, part[i].sy1 / 480.0f);
    }
}

/* Compact HUD (widescreen, Video > Panels > Compact HUD, F3): no panels -
   the 3D down to the bottom, the weapon at the screen's bottom like in a
   shooter (bobbing while walking, kicking on a shot, swaying on turns), and
   small LCARS-framed pieces of the game's own panels: the officer bottom
   left, the power bar bottom right, the viewscreen top right while its
   picture changes (someone calling), the subtitles at the top while there
   are any, the inventory on Tab.  Rectangles in the 640x480 screen: */
#define SRC_OFF   0, 252, 207, 460
#define SRC_PWR   218, 253, 432, 298
#define SRC_COMM  214, 302, 434, 460
#define SRC_INV   434, 252, 640, 460
typedef struct { int x0, y0, x1, y1; } Rect;
static struct { Rect off, pwr, comm, inv, hint; int comm_on, valid; } cl;
static u32 *hud_px;
static u32 comm_sum, comm_ms;

static void part_to(UINT uw, UINT uh, int sx0, int sy0, int sx1, int sy1, Rect d)
{
    if (d.x1 <= d.x0 || d.y1 <= d.y0) return;
    D3DVIEWPORT9 vp = {(DWORD)d.x0, (DWORD)d.y0, (DWORD)(d.x1 - d.x0), (DWORD)(d.y1 - d.y0), 0, 1};
    blit_part(up_tex, uw, uh, ps_copy, vp, 1, sx0 / 640.0f, sy0 / 480.0f, sx1 / 640.0f, sy1 / 480.0f);
}

/* a premultiplied ARGB texture drawn over what is there, clipped to the window */
static void draw_alpha(IDirect3DTexture9 *t, int tw, int th, float x0, float y0, float x1, float y1, UINT cw, UINT ch, int linear)
{
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    if (x1 <= x0 || y1 <= y0) return;
    if (x0 < 0) { u0 = -x0 / (x1 - x0); x0 = 0; }
    if (y0 < 0) { v0 = -y0 / (y1 - y0); y0 = 0; }
    if (x1 > cw) { u1 = 1 - (x1 - cw) / (x1 - x0) * (1 - u0); x1 = (float)cw; }
    if (y1 > ch) { v1 = 1 - (y1 - ch) / (y1 - y0) * (1 - v0); y1 = (float)ch; }
    if ((int)x1 - (int)x0 < 1 || (int)y1 - (int)y0 < 1) return;
    D3DVIEWPORT9 vp = {(DWORD)x0, (DWORD)y0, (DWORD)((int)x1 - (int)x0), (DWORD)((int)y1 - (int)y0), 0, 1};
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_ONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    blit_part(t, tw, th, ps_alpha, vp, linear, u0, v0, u1, v1);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
}

static int tex_upload(IDirect3DTexture9 **t, int *tw, int *th, int w, int h, const u32 *px, int pitch)
{
    if (*t && (*tw != w || *th != h)) { IDirect3DTexture9_Release(*t); *t = NULL; }
    if (!*t) {
        if (FAILED(IDirect3DDevice9_CreateTexture(dev, w, h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, t, NULL))) return 0;
        *tw = w; *th = h;
    }
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DTexture9_LockRect(*t, 0, &lr, NULL, D3DLOCK_DISCARD))) return 0;
    for (int y = 0; y < h; y++) memcpy((u8 *)lr.pBits + y * lr.Pitch, px + (size_t)y * pitch, (size_t)w * 4);
    IDirect3DTexture9_UnlockRect(*t, 0);
    return 1;
}

/* the game's 8-bit art is dithered: each opaque pixel becomes the average
   of itself and its neighbours of a similar colour (an edge-keeping blur),
   so dither turns into shading while outlines and lights stay sharp */
static void dither_smooth(const u32 *src, int w, int h, u32 *dst)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            u32 c = src[y * w + x];
            if (!(c >> 24)) { dst[y * w + x] = c; continue; }
            int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
            int r = cr * 4, g = cg * 4, b = cb * 4, n = 4;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    if ((!dx && !dy) || x + dx < 0 || x + dx >= w || y + dy < 0 || y + dy >= h) continue;
                    u32 q = src[(y + dy) * w + x + dx];
                    if (!(q >> 24)) continue;
                    int qr = (q >> 16) & 255, qg = (q >> 8) & 255, qb = q & 255;
                    if (abs(qr - cr) + abs(qg - cg) + abs(qb - cb) > 130) continue;
                    int wgt = dx && dy ? 1 : 2;
                    r += qr * wgt; g += qg * wgt; b += qb * wgt; n += wgt;
                }
            dst[y * w + x] = 0xff000000u | (u32)(r / n) << 16 | (u32)(g / n) << 8 | (u32)(b / n);
        }
}

/* Weapon HD pack: AI-upscaled versions of the game's weapon frames, found
   by the frame's hash (hires_dre.c catches the frame at its draw).
   hd\weapon_hd.pack next to the exe: "WHD1", count, then per frame
   hash (u64), w, h (u32), w*h premultiplied ARGB.  Made by
   tools/weapon_hd.py from frames dumped with <ENV>WPNDUMP=folder. */
typedef struct { unsigned long long h; int w, ht; u32 *px; } HdFrame;
static HdFrame *hd;
static int hd_n = -1;
static void hd_load(void)
{
    hd_n = 0;
    char path[800];
    snprintf(path, sizeof path, "%s\\hd\\weapon_hd.pack", rt_exe_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char mg[4];
    u32 n = 0;
    if (fread(mg, 1, 4, f) != 4 || memcmp(mg, "WHD1", 4) || fread(&n, 4, 1, f) != 1 || n > 100000) { fclose(f); return; }
    hd = calloc(n, sizeof *hd);
    for (u32 i = 0; i < n; i++) {
        HdFrame *e = &hd[hd_n];
        u32 w, h;
        if (fread(&e->h, 8, 1, f) != 1 || fread(&w, 4, 1, f) != 1 || fread(&h, 4, 1, f) != 1 || w > 4096 || h > 4096) break;
        e->w = (int)w; e->ht = (int)h;
        e->px = malloc((size_t)w * h * 4);
        if (fread(e->px, 4, (size_t)w * h, f) != (size_t)w * h) { free(e->px); break; }
        hd_n++;
    }
    fclose(f);
    rt_log("weapon hd: %d frames from %s\n", hd_n, path);
}
static HdFrame *hd_find(unsigned long long h)
{
    if (hd_n < 0) hd_load();
    for (int i = 0; i < hd_n; i++) if (hd[i].h == h) return &hd[i];
    return NULL;
}
/* test / pack making: every new weapon frame as <hash>.tga (32-bit, alpha) */
static void wpn_dump(void)
{
    static int init;
    static const char *dir;
    static unsigned long long seen[1024];
    static int ns;
    if (!init) { init = 1; dir = getenv(ENV("WPNDUMP")); if (dir) CreateDirectoryA(dir, NULL); rt_log("weapon dump: %s (valid %d hash %016llx)\n", dir ? dir : "off", dre_weapon.valid, dre_weapon.hash); }
    if (!dir || !dre_weapon.valid || !dre_weapon.hash) return;
    for (int i = 0; i < ns; i++) if (seen[i] == dre_weapon.hash) return;
    if (ns < 1024) seen[ns++] = dre_weapon.hash;
    char path[800];
    snprintf(path, sizeof path, "%s\\%016llx.tga", dir, dre_weapon.hash);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    u8 hdr[18] = {0};
    hdr[2] = 2;
    hdr[12] = (u8)dre_weapon.w; hdr[13] = (u8)(dre_weapon.w >> 8);
    hdr[14] = (u8)dre_weapon.h; hdr[15] = (u8)(dre_weapon.h >> 8);
    hdr[16] = 32; hdr[17] = 0x28;   /* top-left origin, 8 alpha bits */
    fwrite(hdr, 1, 18, f);
    fwrite(dre_weapon.pix, 4, (size_t)dre_weapon.w * dre_weapon.h, f);   /* ARGB in memory = B G R A */
    fclose(f);
    rt_log("weapon frame %016llx %dx%d dumped\n", dre_weapon.hash, dre_weapon.w, dre_weapon.h);
}

void present_weapon_dump(void) { wpn_dump(); }   /* hires_dre.c: right when a frame is caught */

/* Scale2x (EPX): src w x h -> dst 2w x 2h */
static void scale2x(const u32 *src, int w, int h, u32 *dst)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            u32 E = src[y * w + x];
            u32 B = y > 0 ? src[(y - 1) * w + x] : E, H = y < h - 1 ? src[(y + 1) * w + x] : E;
            u32 D = x > 0 ? src[y * w + x - 1] : E, F = x < w - 1 ? src[y * w + x + 1] : E;
            u32 e0 = E, e1 = E, e2 = E, e3 = E;
            if (B != H && D != F) {
                if (D == B) e0 = D;
                if (B == F) e1 = F;
                if (D == H) e2 = D;
                if (H == F) e3 = F;
            }
            u32 *o = dst + (size_t)(2 * y) * (2 * w) + 2 * x;
            o[0] = e0; o[1] = e1; o[2 * w] = e2; o[2 * w + 1] = e3;
        }
}

/* the weapon: anchored to the bottom, with the motion of a shooter's gun */
static void draw_weapon(UINT cw, UINT ch, int dy, int dh)
{
    static float phase, amp, kick, sway;
    static u32 last_t, last_fire;
    static u16 last_head;
    u32 t = now_ms();
    float dt = last_t ? (float)(t - last_t) : 16.0f;
    if (dt > 100) dt = 100;
    last_t = t;
    float s = dh / 480.0f;
    int moving = 0;
    if (dre_player) moving = RD32(dre_player + 0xf8) != 0 || RD32(dre_player + 0x100) != 0;
    amp += ((moving ? 1.0f : 0.0f) - amp) * (dt / 160.0f > 1 ? 1 : dt / 160.0f);
    phase += dt * 0.0095f;
    if (dre_fire_ms != last_fire) { last_fire = dre_fire_ms; kick = 1.0f; }
    kick *= expf(-dt / 110.0f);
    u16 head = RD16(0x57d9c8);
    float turn = (float)(s16)(u16)(head - last_head);
    last_head = head;
    float target = turn * 0.012f * s;
    if (target > 46 * s) target = 46 * s;
    if (target < -46 * s) target = -46 * s;
    sway += (target - sway) * (dt / 90.0f > 1 ? 1 : dt / 90.0f);
    if (!dre_weapon.valid || !dre_weapon.pix) return;
    /* the game's sprite is 1x: Scale2x twice (pixel-art edges rounded off,
       not blurred), then the texture is drawn smoothed */
    static u32 *s2, *s4;
    int w1 = dre_weapon.w, h1 = dre_weapon.h;
    HdFrame *hf = dre_weapon.hash ? hd_find(dre_weapon.hash) : NULL;
    if (hf) {   /* the AI-upscaled frame */
        if (!tex_upload(&wpn_tex, &wpn_tw, &wpn_th, hf->w, hf->ht, hf->px, hf->w)) return;
    } else {
    s2 = realloc(s2, (size_t)w1 * h1 * 16);
    s4 = realloc(s4, (size_t)w1 * h1 * 64);
    static u32 *sm;
    sm = realloc(sm, (size_t)w1 * h1 * 4);
    dither_smooth(dre_weapon.pix, w1, h1, sm);
    dither_smooth(sm, w1, h1, s2);   /* twice (s2 as scratch) */
    memcpy(sm, s2, (size_t)w1 * h1 * 4);
    scale2x(sm, w1, h1, s2);
    scale2x(s2, w1 * 2, h1 * 2, s4);
    if (!tex_upload(&wpn_tex, &wpn_tw, &wpn_th, w1 * 4, h1 * 4, s4, w1 * 4)) return;
    }
    float ws = s * 1.425f;   /* 3/4 of the size it had */
    float w = dre_weapon.w * ws, h = dre_weapon.h * ws;
    float off = (dre_weapon.x + dre_weapon.w * 0.5f) - dre_weapon.view_w * 0.5f;
    float A = 13 * s;
    float cx = cw * 0.5f + off * s * 1.3f + cosf(phase) * A * amp + sway;
    /* the game's own cut-off line (the view's bottom before the lift) goes
       REVEAL rows below the screen's bottom: that much more of the gun shows */
    const float REVEAL = 45;
    float cut = (float)(dre_weapon.view_h - dre_weapon.lift);
    float top = (float)(dy + dh) + (dre_weapon.y - cut - REVEAL) * ws;
    if (top + h < dy + dh + 2 * s) top = dy + dh + 2 * s - h;   /* never its own bottom edge on screen */
    top += fabsf(sinf(phase)) * A * 0.75f * amp + kick * 26 * s;
    draw_alpha(wpn_tex, wpn_tw, wpn_th, cx - w / 2, top, cx + w / 2, top + h, cw, ch, 1);
}

static void draw_compact(UINT cw, UINT ch, int dx, int dy, int dw, int dh, UINT uw, UINT uh, const u32 *pix, int sw, int sh)
{
    float s = dh / 480.0f;
    int k = (int)(s + 0.5f); if (k < 1) k = 1;
    int m = (int)(16 * s), fc = 12 * k;   /* margin, frame column */
    int bottom = dy + dh;
    if (inv_close_at && now_ms() >= inv_close_at) { inv_close_at = 0; if (inv_open) present_toggle_inventory(); }
    /* the viewscreen: shown while its picture changes, and 5 s after */
    if (pix && sw == 640 && sh >= 480) {
        u32 sum = 0;
        for (int y = 302; y < 460; y += 3)
            for (int x = 214; x < 434; x += 3) sum = sum * 31 + (pix[y * sw + x] & 0xf0f0f0);
        if (sum != comm_sum) { if (comm_sum) comm_ms = now_ms(); comm_sum = sum; }
    }
    int comm_on = (comm_ms && now_ms() - comm_ms < 5000) || inv_open;   /* with the inventory: looting goes through it */
    /* subtitles: the lit columns of the bottom line */
    int sx0 = 640, sx1 = -1;
    if (pix && sw == 640 && sh >= 480)
        for (int y = 462; y < 479; y += 2)
            for (int x = 0; x < 640; x++) {
                u32 c = pix[y * sw + x];
                if (((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255) > 150) { if (x < sx0) sx0 = x; if (x > sx1) sx1 = x; }
            }
    /* layout */
    float hs = s * 0.52f;
    cl.off = (Rect){ m + fc, bottom - m - (int)(208 * hs), m + fc + (int)(207 * hs), bottom - m };
    float ps = s * 0.72f;
    cl.pwr = (Rect){ (int)cw - m - fc - (int)(214 * ps), bottom - m - (int)(45 * ps), (int)cw - m - fc, bottom - m };
    float cs = s * 0.6f;
    cl.comm = (Rect){ (int)cw - m - fc - (int)(220 * cs), dy + m + 10 * k, (int)cw - m - fc, dy + m + 10 * k + (int)(158 * cs) };
    cl.inv = (Rect){ (int)cw - m - fc - (int)(206 * s), dy + (dh - (int)(208 * s)) / 2, (int)cw - m - fc, dy + (dh - (int)(208 * s)) / 2 + (int)(208 * s) };
    cl.comm_on = comm_on;
    cl.valid = 1;
    {
        static int logged;
        if (!logged && getenv(ENV("DREDEBUG"))) {
            logged = 1;
            rt_log("compact: window %ux%u frame %d,%d %dx%d officer %d,%d-%d,%d power %d,%d-%d,%d\n", cw, ch, dx, dy, dw, dh,
                   cl.off.x0, cl.off.y0, cl.off.x1, cl.off.y1, cl.pwr.x0, cl.pwr.y0, cl.pwr.x1, cl.pwr.y1);
        }
    }
    /* the weapon first: the HUD goes over it */
    draw_weapon(cw, ch, dy, dh);
    /* the frames (an overlay, redrawn when something about it changes) */
    int tick = (int)(now_ms() / 500);
    int notice = mm_notice_ms && now_ms() - mm_notice_ms < 2000;
    int key = (int)cw * 131 + (int)ch * 7 + comm_on * 3 + inv_open * 5 + (tick & 1) * 11 + notice * 17 + opt_mousemode * 19;
    if (key != hud_key || !hud_tex) {
        hud_px = realloc(hud_px, (size_t)cw * ch * 4);
        hud_clear(hud_px, cw, ch, cw);
        hud_frame(hud_px, cw, ch, cw, cl.off.x0, cl.off.y0, cl.off.x1, cl.off.y1, 0, "OFFICER", s, tick, 0);
        hud_frame(hud_px, cw, ch, cw, cl.pwr.x0, cl.pwr.y0, cl.pwr.x1, cl.pwr.y1, 1, "POWER", s, tick, 0);
        if (comm_on) hud_frame(hud_px, cw, ch, cw, cl.comm.x0, cl.comm.y0, cl.comm.x1, cl.comm.y1, 1, "VIEWSCREEN", s, tick, 1);
        if (inv_open) hud_frame(hud_px, cw, ch, cw, cl.inv.x0, cl.inv.y0, cl.inv.x1, cl.inv.y1, 1, "INVENTORY", s, tick, 0);
        else hud_label(hud_px, cw, ch, cw, cl.pwr.x1 + fc, cl.pwr.y0 - 24 * k, "TAB  INVENTORY", s, 1);
        if (notice) {
            static const char *mn[3] = { "MOUSE  LOOK", "MOUSE  AIM", "MOUSE  POINTER" };
            hud_label(hud_px, cw, ch, cw, (int)cw / 2 - 30 * k, dy + dh / 2 + 60 * k, mn[opt_mousemode], s, 0);
        }
        if (tex_upload(&hud_tex, &hud_tw, &hud_th, cw, ch, hud_px, cw)) hud_key = key;
    }
    if (hud_tex) draw_alpha(hud_tex, hud_tw, hud_th, 0, 0, (float)cw, (float)ch, cw, ch, 0);
    /* the game's own pieces in them */
    part_to(uw, uh, SRC_OFF, cl.off);
    part_to(uw, uh, SRC_PWR, cl.pwr);
    if (comm_on) part_to(uw, uh, SRC_COMM, cl.comm);
    if (inv_open) part_to(uw, uh, SRC_INV, cl.inv);
    if (sx1 >= sx0) {
        sx0 = sx0 > 4 ? sx0 - 4 : 0; sx1 = sx1 < 635 ? sx1 + 5 : 640;
        int w = (int)((sx1 - sx0) * s), x0 = ((int)cw - w) / 2;
        part_to(uw, uh, sx0, 460, sx1, 480, (Rect){ x0, dy + m / 2, x0 + w, dy + m / 2 + (int)(20 * s) });
    }
}

/* window.c: the compact HUD's inventory is open (Tab) - the middle of its
   small viewscreen in the window (cl.comm is laid out every frame) */
int present_compact_viewscreen(int *wx, int *wy)
{
    if (opt_hud != 2 || !inv_open || !cl.valid || !hires_layer.split) return 0;
    *wx = (cl.comm.x0 + cl.comm.x1) / 2;
    *wy = (cl.comm.y0 + cl.comm.y1) / 2;
    return 1;
}

/* window.c: what the pointer is on in the compact HUD - 1 the inventory,
   3 the viewscreen (gx, gy: there in the game's screen), 2 another piece
   (not the game's), 0 the 3D */
int present_compact_hit(int mx, int my, int *gx, int *gy)
{
    if (!cl.valid || opt_hud != 2) return 0;
    Rect r = cl.inv;
    if (inv_open && mx >= r.x0 && mx < r.x1 && my >= r.y0 && my < r.y1) {
        *gx = 434 + (mx - r.x0) * 206 / (r.x1 - r.x0);
        *gy = 252 + (my - r.y0) * 208 / (r.y1 - r.y0);
        return 1;
    }
    r = cl.off;    /* the officer panel: its buttons work as on the game's own panel */
    if (mx >= r.x0 && mx < r.x1 && my >= r.y0 && my < r.y1) {
        *gx = (mx - r.x0) * 207 / (r.x1 - r.x0);
        *gy = 252 + (my - r.y0) * 208 / (r.y1 - r.y0);
        return 3;
    }
    r = cl.pwr;    /* the power bar: set the power as on the game's own panel */
    if (mx >= r.x0 && mx < r.x1 && my >= r.y0 && my < r.y1) {
        *gx = 218 + (mx - r.x0) * 214 / (r.x1 - r.x0);
        *gy = 253 + (my - r.y0) * 45 / (r.y1 - r.y0);
        return 3;
    }
    r = cl.comm;   /* the viewscreen takes clicks too: looting (a body's things) goes through it */
    if (cl.comm_on && mx >= r.x0 && mx < r.x1 && my >= r.y0 && my < r.y1) {
        *gx = 214 + (mx - r.x0) * 220 / (r.x1 - r.x0);
        *gy = 302 + (my - r.y0) * 158 / (r.y1 - r.y0);
        return 3;
    }
    Rect pieces[1] = { cl.off };
    for (int i = 0; i < 1; i++) {
        Rect q = pieces[i];
        int e = 24;
        if (mx >= q.x0 - e && mx < q.x1 + e && my >= q.y0 - e && my < q.y1 + e) return 2;
    }
    return 0;
}

/* Level start in a wide layout: the game beams in with its own 4:3 layout
   before the 3D runs (no N x picture yet).  When the game's screen shows the
   away mission's panels (160 pixels of their frames, the same in every
   mission), its picture is drawn in the chosen layout instead: the view
   where the 3D view will be, the panels as split / compact pieces, black
   around - the game's own beam-in dots included. */
static const struct { short x, y; u32 rgb; } PANEL_FP[] = {
    {630, 293, 0x8b8b8b},
    {342, 453, 0x3f3f3f},
    {176, 286, 0x007f43},
    {195, 294, 0x3f3f3f},
    {560, 257, 0x3f3f3f},
    {14, 283, 0x0fc307},
    {380, 286, 0xffffff},
    {331, 274, 0xffff00},
    {522, 369, 0x5b5b5b},
    {167, 323, 0x007f43},
    {118, 323, 0x007f43},
    {624, 348, 0x6b6b6b},
    {561, 383, 0x5b5b5b},
    {625, 279, 0x9b9b9b},
    {51, 317, 0x87db00},
    {404, 306, 0x432f63},
    {395, 275, 0xab0b0b},
    {284, 306, 0x9b6fd7},
    {181, 399, 0x007f43},
    {10, 258, 0xdbdbdb},
    {159, 254, 0x8b8b8b},
    {180, 332, 0x007f43},
    {43, 423, 0x007f43},
    {196, 321, 0x3f3f3f},
    {459, 379, 0x3f3f3f},
    {166, 401, 0x007f43},
    {61, 377, 0x87db00},
    {436, 454, 0x3f3f3f},
    {493, 452, 0x4b4b4b},
    {549, 380, 0x5b5b5b},
    {154, 377, 0x007f43},
    {115, 314, 0x007f43},
    {488, 312, 0x3f3f3f},
    {375, 334, 0x3f403e},
    {183, 305, 0x007f43},
    {15, 405, 0xaf532b},
    {413, 303, 0x632f17},
    {9, 315, 0xababab},
    {325, 254, 0x9b9b9b},
    {490, 362, 0x4b4b4b},
    {44, 441, 0x007f43},
    {227, 306, 0x5f4387},
    {111, 296, 0x007f43},
    {472, 452, 0x4b4b4b},
    {630, 371, 0x5b5b5b},
    {511, 419, 0x4b4b4b},
    {195, 360, 0x3f3f3f},
    {40, 310, 0x0bab5b},
    {574, 437, 0x4b4b4b},
    {565, 384, 0x5b5b5b},
    {264, 255, 0x8b8b8b},
    {119, 450, 0xababab},
    {21, 296, 0x0fc307},
    {632, 255, 0x6d6d6d},
    {600, 453, 0x4b4b4b},
    {217, 455, 0x5f4387},
    {480, 283, 0x8f7f1b},
    {186, 409, 0x007f43},
    {521, 360, 0x5b5b5b},
    {509, 390, 0x4b4b4b},
    {343, 304, 0xff9f23},
    {101, 280, 0x007f43},
    {205, 385, 0x8b8b8b},
    {635, 449, 0x4b4b4b},
    {44, 458, 0x4b4b4b},
    {167, 298, 0x007f43},
    {180, 346, 0x007f43},
    {623, 289, 0x8b8b8b},
    {216, 255, 0x873f1f},
    {562, 295, 0x6b6b6b},
    {216, 352, 0x7b5baf},
    {488, 440, 0x4b4b4b},
    {44, 364, 0x007f43},
    {570, 413, 0x3f3f3f},
    {105, 264, 0x3f3f3f},
    {622, 340, 0x6b6b6b},
    {36, 293, 0xebebeb},
    {387, 296, 0x5b5b5b},
    {471, 287, 0x4a4a4a},
    {578, 255, 0x3f3f3f},
    {49, 389, 0x007f43},
    {248, 300, 0x632f17},
    {217, 330, 0x5f4387},
    {560, 362, 0x5b5b5b},
    {21, 455, 0x5b5b5b},
    {39, 258, 0xbbbbbb},
    {50, 443, 0x007f43},
    {600, 270, 0x7d7d7d},
    {10, 438, 0x873f1f},
    {45, 381, 0x007f43},
    {337, 254, 0x9b9b9b},
    {344, 270, 0xffff00},
    {194, 377, 0x3f3f3f},
    {211, 254, 0x873f1f},
    {613, 311, 0x7b7b7b},
    {512, 266, 0x3f3f3f},
    {474, 291, 0x4a4a4a},
    {570, 345, 0x3f3f3f},
    {143, 262, 0x3f3f3f},
    {462, 429, 0x4b4b4b},
    {556, 417, 0x4b4b4b},
    {440, 314, 0x3f3f3f},
    {79, 448, 0xababab},
    {356, 273, 0xffcf37},
    {166, 358, 0x007f43},
    {492, 346, 0x4b4b4b},
    {49, 254, 0xebebeb},
    {473, 388, 0x4b4b4b},
    {337, 303, 0xff9f23},
    {310, 255, 0xababab},
    {367, 258, 0x7b7b7b},
    {332, 267, 0xffffff},
    {18, 378, 0x1b5f93},
    {194, 273, 0x3f3f3f},
    {55, 448, 0xababab},
    {48, 408, 0x007f43},
    {82, 447, 0xababab},
    {270, 284, 0x595959},
    {438, 420, 0x3f3f3f},
    {482, 378, 0x4b4b4b},
    {266, 270, 0x0bab5b},
    {217, 349, 0x7b5baf},
    {87, 293, 0x87db00},
    {617, 255, 0x5c5c5c},
    {516, 285, 0x3f3f3f},
    {635, 402, 0x5b5b5b},
    {95, 281, 0x007f43},
    {65, 263, 0x6b6b6b},
    {306, 273, 0xffffff},
    {471, 318, 0x3f3f3f},
    {440, 347, 0x3f3f3f},
    {111, 424, 0x007f43},
    {152, 386, 0x007f43},
    {372, 300, 0x632f17},
    {217, 443, 0x5f4387},
    {200, 344, 0x4b4b4b},
    {166, 438, 0x007f43},
    {51, 424, 0x007f43},
    {49, 338, 0x46cf00},
    {382, 306, 0x5f4387},
    {196, 458, 0x4b4b4b},
    {573, 255, 0x3f3f3f},
    {505, 289, 0x3f3f3f},
    {386, 433, 0x3f3f3f},
    {167, 318, 0x007f43},
    {410, 259, 0x3f3f3f},
    {306, 306, 0x9b6fd7},
    {546, 431, 0x4b4b4b},
    {568, 313, 0x6b6b6b},
    {182, 358, 0x007f43},
    {106, 406, 0x007f43},
    {581, 406, 0x3f3f3f},
    {570, 326, 0x414141},
    {559, 449, 0x4b4b4b},
    {436, 359, 0x3f3f3f},
    {45, 327, 0x0bab5b},
    {610, 388, 0x5b5b5b},
    {551, 388, 0x5b5b5b},
    {177, 450, 0x9b9b9b},
    {589, 376, 0x5b5b5b}
};
static int mission_panels_shown(const u32 *pix, int sw, int sh)
{
    if (!pix || sw != 640 || sh != 480) return 0;
    int n = 0, tot = (int)(sizeof PANEL_FP / sizeof *PANEL_FP);
    for (int i = 0; i < tot; i++) {
        u32 c = pix[PANEL_FP[i].y * 640 + PANEL_FP[i].x], f = PANEL_FP[i].rgb;
        int d = abs((int)((c >> 16) & 255) - (int)((f >> 16) & 255)) + abs((int)((c >> 8) & 255) - (int)((f >> 8) & 255))
              + abs((int)(c & 255) - (int)(f & 255));
        if (d <= 30) n++;
    }
    return n * 100 >= tot * 15;   /* noise matches a few percent at most */
}

int present_rgb(const u32 *pix, int sw, int sh)
{
    /* the shape of the picture: 640x480 (or N x of it) is 4:3; anything else as it is */
    if (sw * 3 == sh * 4) { pic_w = 640; pic_h = 480; } else { pic_w = sw; pic_h = sh; }
    if (!d3d_ok) {
        /* the device can be unavailable for a while (another program in
           exclusive fullscreen): try again every 2 seconds, GDI meanwhile */
        static u32 last_try;
        u32 t = GetTickCount();
        if (t - last_try < 2000) return 0;
        last_try = t;
        if (!(d3d_ok = d3d_init())) return 0;
    }
    HRESULT hr = IDirect3DDevice9_TestCooperativeLevel(dev);
    if (hr == D3DERR_DEVICELOST) return 1;
    if (hr == D3DERR_DEVICENOTRESET) {
        release_targets();
        desktop_size(&pp.BackBufferWidth, &pp.BackBufferHeight);
        if (FAILED(IDirect3DDevice9_Reset(dev, &pp))) return 1;
    }
    RECT cr;
    GetClientRect(hwnd, &cr);
    UINT cw = cr.right > 0 ? (UINT)cr.right : 1, ch = cr.bottom > 0 ? (UINT)cr.bottom : 1;
    if (cw > pp.BackBufferWidth || ch > pp.BackBufferHeight) {
        release_targets();
        desktop_size(&pp.BackBufferWidth, &pp.BackBufferHeight);
        if (cw > pp.BackBufferWidth) pp.BackBufferWidth = cw;
        if (ch > pp.BackBufferHeight) pp.BackBufferHeight = ch;
        if (FAILED(IDirect3DDevice9_Reset(dev, &pp))) return 1;
    }
    int dx, dy, dw, dh;
    present_dest_rect(cw, ch, &dx, &dy, &dw, &dh);
    int uw = opt_scale ? 640 * opt_scale : dw, uh = opt_scale ? 640 * opt_scale * pic_h / pic_w : dh;
    if (!ensure_targets(uw, uh, sw, sh)) return 1;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(IDirect3DTexture9_LockRect(src_tex, 0, &lr, NULL, D3DLOCK_DISCARD))) {
        for (int y = 0; y < sh; y++) memcpy((u8 *)lr.pBits + y * lr.Pitch, pix + y * sw, sw * 4);
        IDirect3DTexture9_UnlockRect(src_tex, 0);
    }
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return 1;
    IDirect3DDevice9_BeginScene(dev);
    D3DRECT all = {0, 0, (LONG)cw, (LONG)ch};
    if (vs_blit && ps_copy && up_surf) {
        IDirect3DDevice9_SetVertexShader(dev, vs_blit);
        IDirect3DDevice9_SetVertexDeclaration(dev, blit_decl);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
        IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        IDirect3DTexture9 *cur = src_tex;
        D3DVIEWPORT9 vs = {0, 0, (DWORD)sw, (DWORD)sh, 0, 1};
        if (opt_fxaa && ps_fxaa && aa_surf) {
            IDirect3DDevice9_SetRenderTarget(dev, 0, aa_surf);
            blit(cur, sw, sh, ps_fxaa, vs, 1);
            cur = aa_tex;
        }
        IDirect3DDevice9_SetRenderTarget(dev, 0, up_surf);
        D3DVIEWPORT9 vu = {0, 0, (DWORD)uw, (DWORD)uh, 0, 1};
        float k[4] = {(float)uw / sw, (float)uh / sh, 0, 0};
        int fit = uw != dw || uh != dh;   /* the upscaled picture is fitted to the window (linear) */
        IDirect3DDevice9_SetPixelShaderConstantF(dev, 2, k, 1);
        if (opt_filter == 4 && ps_xbr) blit(cur, sw, sh, ps_xbr, vu, 0);
        else if (opt_filter == 2 && ps_bicubic) blit(cur, sw, sh, ps_bicubic, vu, 1);
        else if (opt_filter == 3 && ps_sharpbil) blit(cur, sw, sh, ps_sharpbil, vu, 1);
        else blit(cur, sw, sh, ps_copy, vu, opt_filter != 0);
        IDirect3DDevice9_SetRenderTarget(dev, 0, bb);
        IDirect3DDevice9_Clear(dev, 1, &all, D3DCLEAR_TARGET, 0, 1, 0);
        D3DVIEWPORT9 vd = {(DWORD)dx, (DWORD)dy, (DWORD)dw, (DWORD)dh, 0, 1};
        if (opt_sharpen && ps_sharpen) {
            float s[4] = {opt_sharpen == 1 ? 0.3f : opt_sharpen == 2 ? 0.6f : 1.0f, 0, 0, 0};
            IDirect3DDevice9_SetPixelShaderConstantF(dev, 2, s, 1);
            blit(up_tex, uw, uh, ps_sharpen, vd, fit);
        } else blit(up_tex, uw, uh, ps_copy, vd, fit);
    } else {
        IDirect3DDevice9_Clear(dev, 1, &all, D3DCLEAR_TARGET, 0, 1, 0);
        IDirect3DSurface9 *s = NULL;
        IDirect3DTexture9_GetSurfaceLevel(src_tex, 0, &s);
        RECT r = {dx, dy, dx + dw, dy + dh};
        IDirect3DDevice9_StretchRect(dev, s, NULL, bb, &r, opt_filter ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        IDirect3DSurface9_Release(s);
    }
    /* the N x 3D layer (hires_dre.c): over its rectangle, alpha = where it shows */
    if (hires_layer.valid && vs_blit && ps_alpha && up_surf) {
        if (ov_tex && (ov_w != hires_layer.w || ov_h != hires_layer.h)) { IDirect3DTexture9_Release(ov_tex); ov_tex = NULL; }
        if (!ov_tex && SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, hires_layer.w, hires_layer.h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &ov_tex, NULL))) {
            ov_w = hires_layer.w; ov_h = hires_layer.h;
        }
        D3DLOCKED_RECT ol;
        if (ov_tex && SUCCEEDED(IDirect3DTexture9_LockRect(ov_tex, 0, &ol, NULL, D3DLOCK_DISCARD))) {
            for (int y = 0; y < ov_h; y++) memcpy((u8 *)ol.pBits + y * ol.Pitch, hires_layer.pix + y * ov_w, ov_w * 4);
            IDirect3DTexture9_UnlockRect(ov_tex, 0);
            int vx0 = dx + hires_layer.x * dw / sw, vy0 = dy + hires_layer.y * dh / sh;
            int vx1 = dx + (hires_layer.x + hires_layer.rw) * dw / sw, vy1 = dy + (hires_layer.y + hires_layer.rh) * dh / sh;
            if (vx0 < 0) vx0 = 0;   /* the window narrowed since the widescreen layer was made */
            if (vx1 > (int)cw) vx1 = (int)cw;
            D3DVIEWPORT9 vo = {(DWORD)vx0, (DWORD)vy0, (DWORD)(vx1 - vx0), (DWORD)(vy1 - vy0), 0, 1};
            IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_ONE);   /* transparent texels are 0,0,0,0 */
            IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            blit(ov_tex, ov_w, ov_h, ps_alpha, vo, 1);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
            if (hires_layer.split && up_tex && present_hud_mode() == 1 && dx > 0)
                draw_split_panels(cw, dx, dy, dw, dh, uw, uh);
            else if (hires_layer.split && up_tex && present_hud_mode() == 2)
                draw_compact(cw, ch, dx, dy, dw, dh, uw, uh, pix, sw, sh);
            else if (hires_layer.split && up_tex && present_hud_mode() == 0) {
                /* the panels over the 3D, in their place */
                int wy0 = dy + HUD_TOP * dh / 480;
                D3DVIEWPORT9 vp = {(DWORD)dx, (DWORD)wy0, (DWORD)dw, (DWORD)(dy + dh - wy0), 0, 1};
                blit_part(up_tex, uw, uh, ps_copy, vp, 1, 0.0f, HUD_TOP / 480.0f, 1.0f, 1.0f);
            }
        }
    } else if (opt_wide && vs_blit && ps_copy && up_tex && present_pillar_640() > 0 && mission_panels_shown(pix, sw, sh)) {
        int mode = present_hud_mode();
        IDirect3DDevice9_Clear(dev, 1, &all, D3DCLEAR_TARGET, 0, 1, 0);
        int shift = mode == 2 ? 240 - 126 : 0;   /* compact: the view lower, the horizon in the middle */
        int vx0 = dx + 68 * dw / 640, vx1 = dx + 572 * dw / 640, vy0 = dy + shift * dh / 480, vy1 = dy + (shift + 252) * dh / 480;
        D3DVIEWPORT9 vv = {(DWORD)vx0, (DWORD)vy0, (DWORD)(vx1 - vx0), (DWORD)(vy1 - vy0), 0, 1};
        blit_part(up_tex, uw, uh, ps_copy, vv, 1, 68 / 640.0f, 0.0f, 572 / 640.0f, 252 / 480.0f);
        if (mode == 1 && dx > 0) draw_split_panels(cw, dx, dy, dw, dh, uw, uh);
        else if (mode == 2) { dre_weapon.valid = 0; draw_compact(cw, ch, dx, dy, dw, dh, uw, uh, pix, sw, sh); }
        else {
            int wy0 = dy + HUD_TOP * dh / 480;
            D3DVIEWPORT9 vp = {(DWORD)dx, (DWORD)wy0, (DWORD)dw, (DWORD)(dy + dh - wy0), 0, 1};
            blit_part(up_tex, uw, uh, ps_copy, vp, 1, 0.0f, HUD_TOP / 480.0f, 1.0f, 1.0f);
        }
    }
    IDirect3DDevice9_EndScene(dev);
    IDirect3DSurface9_Release(bb);
    RECT sr = {0, 0, (LONG)cw, (LONG)ch};
    IDirect3DDevice9_Present(dev, &sr, NULL, NULL, NULL);
    return 1;
}

/* ---------------- settings ---------------- */
static int ini_int(const char *sec, const char *key, int def, int lo, int hi)
{
    int v = GetPrivateProfileIntA(sec, key, def, ini_path);
    return v < lo || v > hi ? def : v;
}

static void put(const char *key, int v)
{
    char s[16];
    snprintf(s, sizeof s, "%d", v);
    WritePrivateProfileStringA("video", key, s, ini_path);
}

void settings_load(void)
{
    snprintf(ini_path, sizeof ini_path, "%s\\" GAME_SHORT ".ini", rt_exe_dir);
    opt_fullscreen = ini_int("video", "Fullscreen", 1, 0, 1);
    opt_filter = ini_int("video", "Filter", 2, 0, 4);
    opt_sharpen = ini_int("video", "Sharpen", 1, 0, 3);
    opt_fxaa = ini_int("video", "FXAA", 0, 0, 1);
    opt_aspect = ini_int("video", "Aspect", 0, 0, 2);
    opt_showfps = ini_int("video", "ShowFPS", 0, 0, 1);
    opt_scale = 0;   /* always the window's own size: the best */
    opt_moviecolor = ini_int("video", "MovieColor", 1, 0, 1);
    opt_moviefull = ini_int("video", "MovieFill", 1, 0, 1);
    opt_render = ini_int("video", "RenderScale", 4, 1, 4);
    opt_mouselook = ini_int("video", "MouseLook", 0, 0, 1);
    opt_mousemode = ini_int("video", "MouseMode", opt_mouselook ? 0 : 1, 0, 2);
    opt_wide = ini_int("video", "Widescreen3D", 1, 0, 1);
    opt_hud = ini_int("video", "Panels", 0, 0, 2);
    opt_fov = ini_int("video", "Fov", 90, 90, 120);
    if (getenv(ENV("ASPECT"))) opt_aspect = atoi(getenv(ENV("ASPECT"))) % 3;
    if (getenv(ENV("PANELS"))) opt_hud = atoi(getenv(ENV("PANELS"))) % 3;
    if (getenv(ENV("HUDHIDE")) && atoi(getenv(ENV("HUDHIDE")))) opt_hud = 2;
    if (getenv(ENV("MOUSELOOK"))) opt_mousemode = atoi(getenv(ENV("MOUSELOOK"))) ? 0 : 1;
    if (getenv(ENV("MOUSEMODE"))) opt_mousemode = atoi(getenv(ENV("MOUSEMODE"))) % 3;
    opt_mouselook = opt_mousemode == 0;
    if (getenv(ENV("MOVIECOLOR"))) opt_moviecolor = atoi(getenv(ENV("MOVIECOLOR"))) != 0;
    if (getenv(ENV("MOVIEFULL"))) opt_moviefull = atoi(getenv(ENV("MOVIEFULL"))) != 0;
    if (getenv(ENV("FOV"))) opt_fov = atoi(getenv(ENV("FOV")));
    if (getenv(ENV("WIDE"))) opt_wide = atoi(getenv(ENV("WIDE"))) != 0;
    if (getenv(ENV("RENDER"))) opt_render = atoi(getenv(ENV("RENDER")));
    if (getenv(ENV("SCALE"))) opt_scale = atoi(getenv(ENV("SCALE"))) & 7;
    if (opt_scale > 4) opt_scale = 4;
    if (getenv(ENV("HIDDEN"))) opt_fullscreen = 0;
    /* a fresh install: write every setting (best options on) so they are visible */
    if (GetFileAttributesA(ini_path) == INVALID_FILE_ATTRIBUTES && !getenv(ENV("HIDDEN"))) {
        void settings_save_all(void);
        settings_save_all();
    }
}

static void settings_save(void);
void settings_save_all(void) { settings_save(); }

static void settings_save(void)
{
    if (getenv(ENV("HIDDEN"))) return;
    put("Fullscreen", opt_fullscreen);
    put("Filter", opt_filter);
    put("Sharpen", opt_sharpen);
    put("FXAA", opt_fxaa);
    put("Aspect", opt_aspect);
    put("ShowFPS", opt_showfps);
    put("MovieColor", opt_moviecolor);
    put("MovieFill", opt_moviefull);
    put("RenderScale", opt_render);
    put("MouseLook", opt_mouselook);
    put("MouseMode", opt_mousemode);
    put("Widescreen3D", opt_wide);
    put("Panels", opt_hud);
    put("Fov", opt_fov);
}

/* ---------------- menu bar ---------------- */
enum { ID_FILTER = 1000, ID_SHARP = 1010, ID_FXAA = 1020, ID_ASPECT = 1030, ID_WIN = 1040, ID_FULLSCREEN = 1050,
       ID_SHOWFPS = 1051, ID_CONTROLS = 1060, ID_ABOUT = 1061, ID_SCALE = 1070, ID_MOVIECOLOR = 1080, ID_RENDER = 1090, ID_MOVIEFULL = 1081,
       ID_CLASSIC = 1100, ID_MOUSELOOK = 1101, ID_WIDE = 1102, ID_FOV = 1110, ID_HUD = 1120, ID_MMODE = 1130 };
static HMENU g_menu;
static WINDOWPLACEMENT wpl = { sizeof wpl };

static void update_checks(void)
{
    CheckMenuRadioItem(g_menu, ID_FILTER, ID_FILTER + 4, ID_FILTER + opt_filter, MF_BYCOMMAND);
    CheckMenuRadioItem(g_menu, ID_SHARP, ID_SHARP + 3, ID_SHARP + opt_sharpen, MF_BYCOMMAND);
    CheckMenuRadioItem(g_menu, ID_ASPECT, ID_ASPECT + 2, ID_ASPECT + opt_aspect, MF_BYCOMMAND);
    CheckMenuItem(g_menu, ID_FXAA, MF_BYCOMMAND | (opt_fxaa ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_menu, ID_MOVIECOLOR, MF_BYCOMMAND | (opt_moviecolor ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_menu, ID_MOVIEFULL, MF_BYCOMMAND | (opt_moviefull ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(g_menu, ID_RENDER + 1, ID_RENDER + 4, ID_RENDER + opt_render, MF_BYCOMMAND);
    CheckMenuItem(g_menu, ID_FULLSCREEN, MF_BYCOMMAND | (opt_fullscreen ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_menu, ID_SHOWFPS, MF_BYCOMMAND | (opt_showfps ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_menu, ID_WIDE, MF_BYCOMMAND | (opt_wide ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(g_menu, ID_HUD, ID_HUD + 2, ID_HUD + opt_hud, MF_BYCOMMAND);
    CheckMenuRadioItem(g_menu, ID_MMODE, ID_MMODE + 2, ID_MMODE + opt_mousemode, MF_BYCOMMAND);
    for (int k = 0; k < 4; k++) CheckMenuItem(g_menu, ID_FOV + k, MF_BYCOMMAND | (opt_fov == 90 + 10 * k ? MF_CHECKED : MF_UNCHECKED));
}

static HMENU build_menu(void)
{
    HMENU bar = CreateMenu(), video = CreatePopupMenu(), asp = CreatePopupMenu(), filt = CreatePopupMenu(),
          sharp = CreatePopupMenu(), pic = CreatePopupMenu(), view = CreatePopupMenu(), winm = CreatePopupMenu(),
          help = CreatePopupMenu(), rend = CreatePopupMenu();
    AppendMenuW(filt, MF_STRING, ID_FILTER + 2, L"Bicubic  (default)");
    AppendMenuW(filt, MF_STRING, ID_FILTER + 0, L"Nearest  (sharp pixels)");
    AppendMenuW(filt, MF_STRING, ID_FILTER + 1, L"Bilinear  (smooth)");
    AppendMenuW(filt, MF_STRING, ID_FILTER + 3, L"Sharp bilinear");
    AppendMenuW(filt, MF_STRING, ID_FILTER + 4, L"xBR  (smooth edges)");
    AppendMenuW(sharp, MF_STRING, ID_SHARP + 0, L"Off");
    AppendMenuW(sharp, MF_STRING, ID_SHARP + 1, L"Low");
    AppendMenuW(sharp, MF_STRING, ID_SHARP + 2, L"Medium");
    AppendMenuW(sharp, MF_STRING, ID_SHARP + 3, L"High");
    AppendMenuW(pic, MF_POPUP, (UINT_PTR)filt, L"&Filter");
    AppendMenuW(pic, MF_POPUP, (UINT_PTR)sharp, L"&Sharpening");
    AppendMenuW(pic, MF_STRING, ID_FXAA, L"&Anti-aliasing (FXAA)");
    AppendMenuW(asp, MF_STRING, ID_ASPECT + 0, L"Keep 4:3");
    AppendMenuW(asp, MF_STRING, ID_ASPECT + 1, L"Stretch to window");
    AppendMenuW(asp, MF_STRING, ID_ASPECT + 2, L"Integer scaling  (pixel-exact)");
    for (int s = 1; s <= 4; s++) {
        wchar_t t[48];
        swprintf(t, 48, L"%dx%ls", s, s == 1 ? L"  (original)" : s == 4 ? L"  (default)" : L"");
        AppendMenuW(rend, MF_STRING, ID_RENDER + s, t);
    }
    AppendMenuW(video, MF_STRING, ID_WIDE, L"&Widescreen\tF1");
    {
        HMENU hud = CreatePopupMenu();
        AppendMenuW(hud, MF_STRING, ID_HUD + 0, L"In the &middle");
        AppendMenuW(hud, MF_STRING, ID_HUD + 1, L"&Split to the sides");
        AppendMenuW(hud, MF_STRING, ID_HUD + 2, L"&Compact HUD\tF3");
        AppendMenuW(video, MF_POPUP, (UINT_PTR)hud, L"Pa&nels (widescreen)");
    }
    AppendMenuW(video, MF_POPUP, (UINT_PTR)rend, L"&3D quality");
    AppendMenuW(video, MF_POPUP, (UINT_PTR)asp, L"&Aspect Ratio");
    AppendMenuW(video, MF_POPUP, (UINT_PTR)pic, L"&Picture");
    AppendMenuW(video, MF_SEPARATOR, 0, NULL);
    AppendMenuW(video, MF_STRING, ID_MOVIECOLOR, L"Full-&colour movies");
    AppendMenuW(video, MF_STRING, ID_MOVIEFULL, L"Full-&screen movies");
    for (int k = 1; k <= 3; k++) { wchar_t t[32]; swprintf(t, 32, L"%d x %d", 640 * k, 480 * k); AppendMenuW(winm, MF_STRING, ID_WIN + k, t); }
    AppendMenuW(view, MF_POPUP, (UINT_PTR)winm, L"&Window Size");
    AppendMenuW(view, MF_STRING, ID_FULLSCREEN, L"&Fullscreen\tAlt+Enter");
    AppendMenuW(view, MF_SEPARATOR, 0, NULL);
    AppendMenuW(view, MF_STRING, ID_SHOWFPS, L"Show FPS in title");
    AppendMenuW(help, MF_STRING, ID_CONTROLS, L"&Controls...");
    AppendMenuW(help, MF_STRING, ID_ABOUT, L"&About...");
    HMENU game = CreatePopupMenu();
    {
        HMENU fov = CreatePopupMenu();
        for (int k = 0; k < 4; k++) {
            wchar_t t[48];
            swprintf(t, 48, L"%d degrees%ls", 90 + 10 * k, k == 0 ? L"  (original)" : L"");
            AppendMenuW(fov, MF_STRING, ID_FOV + k, t);
        }
        AppendMenuW(game, MF_POPUP, (UINT_PTR)fov, L"&Field of view");
    }
    {
        HMENU mm = CreatePopupMenu();
        AppendMenuW(mm, MF_STRING, ID_MMODE + 0, L"&Look  (crosshair in the middle)");
        AppendMenuW(mm, MF_STRING, ID_MMODE + 1, L"&Aim  (the weapon follows the mouse)");
        AppendMenuW(mm, MF_STRING, ID_MMODE + 2, L"&Pointer  (click things, loot)");
        AppendMenuW(game, MF_POPUP, (UINT_PTR)mm, L"&Mouse\tQ");
    }
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)video, L"&Video");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)game, L"&Game");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"Vie&w");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, L"&Help");
    return bar;
}

void present_set_fullscreen(int on)
{
    opt_fullscreen = on;
    DWORD st = GetWindowLongA(hwnd, GWL_STYLE);
    if (on) {
        MONITORINFO mi = { sizeof mi };
        if (st & WS_CAPTION) GetWindowPlacement(hwnd, &wpl);
        GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetMenu(hwnd, NULL);
        SetWindowLongA(hwnd, GWL_STYLE, (st & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongA(hwnd, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetMenu(hwnd, g_menu);
        if (wpl.rcNormalPosition.right > wpl.rcNormalPosition.left) SetWindowPlacement(hwnd, &wpl);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    settings_save();
    update_checks();
}

static void set_client_size(int w, int h)
{
    if (opt_fullscreen) present_set_fullscreen(0);
    ShowWindow(hwnd, SW_RESTORE);
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, (DWORD)GetWindowLongA(hwnd, GWL_STYLE), TRUE);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

static const char *controls_text =
    "Mouse: the game's own controls (Stellar Cartography, briefings, space combat panels).\n"
    "Away missions: arrow keys move and turn, the mouse aims and uses.\n"
    "Mouse (Game menu, Q switches): Look - the crosshair in the middle, the mouse turns;\n"
    "Aim - the mouse moves the crosshair and the weapon follows; Pointer - an arrow to click things\n"
    "(left takes / uses what is under it, right uses the item in hand).\n"
    "In Look: W/S/A/D move, the left button uses\n"
    "the item in hand (fires the phaser), the right button takes what is under the crosshair.\n"
    "F1 (Video menu): widescreen on / off in the away missions.  Video > Panels: in the middle or split to the sides.\n"
    "F3: the compact HUD on / off (widescreen): the weapon at the bottom, small panels; Tab: inventory\n"
    "and viewscreen (looting: click the things in the viewscreen), Tab again closes them.\n"
    "Mouse wheel (away missions): the power up / down (or click the power bar).\n"
    "Esc: skip a movie / open the game's Options menu (save, load, quit).\n\n"
    "Alt+Enter: fullscreen / window.\n"
    "The menu bar (Video, Game, View, Help) is shown in window mode.";
static const char *about_text =
    "Star Trek Generations - PC Native\n\n"
    "The original 1997 game's own code (sgens.exe) recompiled to run\n"
    "natively on modern Windows: no compatibility mode, no DirectDraw\n"
    "emulation, no registry entries, no disc swapping.\n\n"
    "Star Trek Generations (c) 1997 MicroProse / Paramount Pictures.";

/* window.c: Q in an away mission */
void present_toggle_mouselook(void)   /* Q: look -> aim -> pointer -> look */
{
    opt_mousemode = (opt_mousemode + 1) % 3;
    opt_mouselook = opt_mousemode == 0;
    mm_notice_ms = now_ms();
    { void win_cursor_refresh(void); win_cursor_refresh(); }
    rt_log("mouse mode %d (Q)\n", opt_mousemode);
    settings_save();
    update_checks();
}

void present_toggle_wide(void) { opt_wide = !opt_wide; settings_save(); update_checks(); }
void present_toggle_inventory(void)
{
    inv_open = !inv_open;
    inv_close_at = 0;
    if (inv_open) { inv_ml = opt_mousemode + 1; opt_mousemode = 2; opt_mouselook = 0; }   /* the pointer, to pick */
    else if (inv_ml) { opt_mousemode = inv_ml - 1; opt_mouselook = opt_mousemode == 0; inv_ml = 0; }
    update_checks();
}
void present_inventory_clicked(void) { }   /* the inventory stays open (looting moves things between it and the viewscreen); Tab closes it */
void present_toggle_hud(void)
{
    if (opt_hud == 2) opt_hud = hud_prev == 2 ? 0 : hud_prev;
    else { hud_prev = opt_hud; opt_hud = 2; }
    if (opt_hud != 2 && inv_open) present_toggle_inventory();
    rt_log("panels: layout %d (F3)\n", opt_hud);
    settings_save();
    update_checks();
}
/* the widescreen panel layout now: 0 in the middle, 1 split, 2 compact HUD */
int present_hud_mode(void) { return opt_hud; }

/* returns 1 if the command was ours */
int present_menu_command(int id)
{
    if (id >= ID_FILTER && id <= ID_FILTER + 4) opt_filter = id - ID_FILTER;
    else if (id >= ID_SHARP && id <= ID_SHARP + 3) opt_sharpen = id - ID_SHARP;
    else if (id >= ID_ASPECT && id <= ID_ASPECT + 2) opt_aspect = id - ID_ASPECT;
    else if (id == ID_FXAA) opt_fxaa = !opt_fxaa;
    else if (id == ID_MOVIECOLOR) opt_moviecolor = !opt_moviecolor;
    else if (id == ID_MOVIEFULL) opt_moviefull = !opt_moviefull;
    else if (id == ID_MOUSELOOK) opt_mouselook = !opt_mouselook;
    else if (id >= ID_MMODE && id <= ID_MMODE + 2) { opt_mousemode = id - ID_MMODE; opt_mouselook = opt_mousemode == 0; mm_notice_ms = now_ms(); }
    else if (id == ID_WIDE) opt_wide = !opt_wide;
    else if (id >= ID_HUD && id <= ID_HUD + 2) { if (opt_hud != 2) hud_prev = opt_hud; opt_hud = id - ID_HUD; }
    else if (id >= ID_FOV && id < ID_FOV + 4) opt_fov = 90 + 10 * (id - ID_FOV);
    else if (id > ID_RENDER && id <= ID_RENDER + 4) opt_render = id - ID_RENDER;
    else if (id >= ID_SCALE && id <= ID_SCALE + 4) opt_scale = id - ID_SCALE;
    else if (id == ID_SHOWFPS) { opt_showfps = !opt_showfps; if (!opt_showfps) SetWindowTextA(hwnd, GAME_TITLE); }
    else if (id > ID_WIN && id <= ID_WIN + 3) { set_client_size(640 * (id - ID_WIN), 480 * (id - ID_WIN)); return 1; }
    else if (id == ID_FULLSCREEN) { present_set_fullscreen(!opt_fullscreen); return 1; }
    else if (id == ID_CONTROLS) { MessageBoxA(hwnd, controls_text, GAME_TITLE " - Controls", MB_ICONINFORMATION); return 1; }
    else if (id == ID_ABOUT) { MessageBoxA(hwnd, about_text, "About", MB_ICONINFORMATION); return 1; }
    else return 0;
    settings_save();
    update_checks();
    return 1;
}

void present_fps(double fps)
{
    if (!opt_showfps || !hwnd) return;
    char t[96];
    snprintf(t, sizeof t, GAME_TITLE " - %.0f fps", fps);
    SetWindowTextA(hwnd, t);
}

int present_init(HWND h)
{
    hwnd = h;
    d3d_ok = d3d_init();
    if (!d3d_ok) rt_log("video: Direct3D 9 unavailable, GDI output\n");
    g_menu = build_menu();
    update_checks();
    if (!getenv(ENV("HIDDEN"))) {
        if (opt_fullscreen) present_set_fullscreen(1);
        else SetMenu(hwnd, g_menu);
    }
    return d3d_ok;
}

/* NH_SHOTOUT test switch: the presented picture (client area) as a 24-bit BMP */
void present_shot(const char *path)
{
    if (!d3d_ok) return;
    RECT cr;
    GetClientRect(hwnd, &cr);
    int w = cr.right, h = cr.bottom;
    IDirect3DSurface9 *bb = NULL, *sys = NULL;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, pp.BackBufferWidth, pp.BackBufferHeight, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL)) &&
        SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, bb, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
            FILE *f = fopen(path, "wb");
            if (f) {
                int stride = (w * 3 + 3) & ~3;
                BITMAPFILEHEADER fh = { 0x4d42, (DWORD)(sizeof fh + 40 + stride * h), 0, 0, sizeof fh + 40 };
                BITMAPINFOHEADER ih = { 40, w, h, 1, 24, 0, (DWORD)(stride * h), 0, 0, 0, 0 };
                fwrite(&fh, sizeof fh, 1, f);
                fwrite(&ih, 40, 1, f);
                u8 *row = calloc(1, stride);
                for (int y = h - 1; y >= 0; y--) {
                    const u8 *s = (const u8 *)lr.pBits + y * lr.Pitch;
                    for (int x = 0; x < w; x++) { row[3 * x] = s[4 * x]; row[3 * x + 1] = s[4 * x + 1]; row[3 * x + 2] = s[4 * x + 2]; }
                    fwrite(row, stride, 1, f);
                }
                free(row);
                fclose(f);
            }
            IDirect3DSurface9_UnlockRect(sys);
        }
    }
    if (sys) IDirect3DSurface9_Release(sys);
    IDirect3DSurface9_Release(bb);
}
