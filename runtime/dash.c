/* The in-car dashboard (docs/verok-plan.md, P4). The 3dfx exe keeps the in-car view's
 * windshield window (0x42a010 -> 0x477700: rows 32-297 of 480) but its code for the
 * dashboard below it was compiled out; NFS2SEN.EXE (software) still draws one. This draws it
 * again from the same files, the player's own GAMEDATA/DASHHUD/PC/DSHnn.QFS (nn: the car):
 *   'dash'  640x480, palette index 255 see-through (the windshield), and attached to it a
 *           list of points: the rev counter's centre and its tips at 0..10 (x1000 rpm), then
 *           the speedometer's centre and its tips at 16 steps;
 *   '38cc'..'00cc'..'38cw'  eleven steering wheel pictures, by the wheel's angle;
 *   '!pal'  their palette.
 * NFS2SEN turns rpm into a rev counter step as rpm * 65 / 65536 and the speed (16.16, m/s)
 * into a speedometer step as speed * 0x1eb8 / 65536, and the needle turns between the angles
 * of the two tips around it.
 *
 * The files are packed (refpack, or EA's Huffman for some cars), so the game's own loader
 * (0x488064) reads them, called from the wrapped 0x477700 while the game draws the in-car view
 * (--wrap=f_00477700, build.sh): that also tells glide.c's grBufferSwap, which calls
 * dash_overlay(), that this frame is an in-car one. Dashboard=0 in nfs2se.ini turns it off
 * (then the in-car view fills the screen instead, game.c's g_variant_cockpitfull). */
#include "rt.h"
#include <math.h>
#include <string.h>

int glide_ovl_tex(int w, int h, uint32_t *rgba);
void glide_ovl_free(int slot);
void glide_ovl_size(int *w, int *h);
void glide_ovl_quad(int slot, const float xy[8], const float st[8], uint32_t rgba);

int g_dash_on = 1;                     /* nfs2se.ini Dashboard (game.c) */

#define CAMERA   0x4d5c74u             /* player 0's camera: +0 the car it shows (game.c) */
#define LOAD_QFS 0x488064u             /* eax = name, edx = 0 -> eax = the unpacked file (NFS2SEN 0x47bdc4) */
#define FREE_MEM 0x4848fcu             /* eax = block */
#define NWHEEL 11
static const char *const wheel_names[NWHEEL] = {   /* full left .. full right */
    "38cc", "27cc", "18cc", "12cc", "04cc", "00cc", "04cw", "12cw", "18cw", "27cw", "38cw" };
static const float wheel_deg[NWHEEL] = { -38, -27, -18, -12, -4, 0, 4, 12, 18, 27, 38 };

typedef struct { float cx, cy, ang[16], rad[16]; int n; } Gauge;
static struct {
    int car;                           /* loaded for this car, -1 none */
    int tried;                         /* car + 1 of a failed load */
    int dash, wheel[NWHEEL];           /* texture slots (glide.c), -1 none */
    int wx, wy, ww, wh;                /* where the wheel pictures go (640x480) */
    int roof;                          /* rows of roof above the windshield: not drawn, the game's top bar is there */
    Gauge g[2];                        /* rev counter, speedometer */
} D = { .car = -1, .dash = -1, .wheel = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 } };
static volatile int drawn_in_car;      /* the game drew the in-car view since the last swap */

static void unload(void) {
    glide_ovl_free(D.dash); D.dash = -1;
    for (int i = 0; i < NWHEEL; i++) { glide_ovl_free(D.wheel[i]); D.wheel[i] = -1; }
    D.car = -1;
}

/* an FSH ("SHPI") entry by name: its header's offset in the file, 0 if missing */
static uint32_t fsh_find(uint32_t p, uint32_t size, const char *name) {
    uint32_t n = RD32(p + 8);
    if (n > 512 || 16 + 8 * n > size) return 0;
    for (uint32_t i = 0; i < n; i++)
        if (!memcmp(G + p + 16 + 8 * i, name, 4)) { uint32_t o = RD32(p + 20 + 8 * i); return o + 16 <= size ? o : 0; }
    return 0;
}
/* an 8-bit picture (type 0x7b) as RGBA, index 255 see-through */
static int fsh_tex(uint32_t p, uint32_t size, uint32_t o, const uint32_t pal[256], int *w_, int *h_) {
    if (!o || G[p + o] != 0x7b) return -1;
    int w = RD16(p + o + 4), h = RD16(p + o + 6);
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || o + 16 + (uint32_t)(w * h) > size) return -1;
    uint32_t *rgba = malloc((size_t)w * h * 4);
    const uint8_t *s = G + p + o + 16;
    for (int i = 0; i < w * h; i++) rgba[i] = s[i] == 255 ? 0 : pal[s[i]];
    if (w_) *w_ = w;
    if (h_) *h_ = h;
    return glide_ovl_tex(w, h, rgba);
}

static uint32_t call_reg(CPU *c, uint32_t fn, uint32_t eax, uint32_t edx) {
    uint32_t saved[8]; memcpy(saved, c->r, sizeof saved);
    c->r[EAX] = eax; c->r[EDX] = edx; c->r[EBX] = 0;
    uint32_t r = guest_call(c, fn, 0);
    memcpy(c->r, saved, sizeof saved);
    return r;
}

static void load(CPU *c, int car) {
    unload();
    D.tried = car + 1;
    char name[64]; snprintf(name, sizeof name, "GAMEDATA\\DASHHUD\\PC\\DSH%02d.QFS", car);
    uint32_t s = galloc(sizeof name); memcpy(G + s, name, strlen(name) + 1);
    uint32_t p = call_reg(c, LOAD_QFS, s, 0);
    gfree(s);
    if (!p || p >= GUEST_SIZE - 16 || memcmp(G + p, "SHPI", 4)) { rt_log("dash: %s not loaded", name); return; }
    uint32_t size = RD32(p + 4);
    if (size < 16 || size > 8u << 20 || p + size > GUEST_SIZE) { rt_log("dash: %s: bad size %u", name, size); call_reg(c, FREE_MEM, p, 0); return; }

    uint32_t pal[256] = { 0 }, po = fsh_find(p, size, "!pal");
    if (po && RD16(p + po + 4) >= 256 && po + 16 + 1024 <= size)
        for (int i = 0; i < 256; i++) {          /* B, G, R, A */
            const uint8_t *e = G + p + po + 16 + 4 * i;
            pal[i] = 0xFF000000u | ((uint32_t)e[0] << 16) | ((uint32_t)e[1] << 8) | e[2];
        }
    uint32_t dobj = fsh_find(p, size, "dash");
    D.dash = fsh_tex(p, size, dobj, pal, NULL, NULL);
    D.roof = 0;
    if (D.dash >= 0) while (D.roof < 200 && G[p + dobj + 16 + (uint32_t)D.roof * 640 + 320] != 255) D.roof++;
    for (int i = 0; i < NWHEEL; i++) {
        uint32_t o = fsh_find(p, size, wheel_names[i]);
        D.wheel[i] = fsh_tex(p, size, o, pal, i == 5 ? &D.ww : NULL, i == 5 ? &D.wh : NULL);
        if (i == 5 && o) { D.wx = RD16(p + o + 12); D.wy = RD16(p + o + 14); }
    }
    /* the needles: the block attached to 'dash' (type 0x7c): count, then x,y pairs */
    D.g[0].n = D.g[1].n = 0;
    uint32_t next = dobj ? (RD32(p + dobj) >> 8) : 0, a = dobj + next;
    if (dobj && next && a + 8 <= size && G[p + a] == 0x7c) {
        uint32_t n = RD32(p + a + 4);
        if (n == 29 && a + 8 + 8 * n <= size) {
            const int first[2] = { 0, 12 }, steps[2] = { 11, 16 };
            for (int k = 0; k < 2; k++) {
                Gauge *g = &D.g[k];
                g->cx = (float)(int32_t)RD32(p + a + 8 + 8 * first[k]); g->cy = (float)(int32_t)RD32(p + a + 12 + 8 * first[k]);
                for (int i = 0; i < steps[k]; i++) {
                    float x = (float)(int32_t)RD32(p + a + 8 + 8 * (first[k] + 1 + i)) - g->cx;
                    float y = (float)(int32_t)RD32(p + a + 12 + 8 * (first[k] + 1 + i)) - g->cy;
                    g->ang[i] = atan2f(y, x); g->rad[i] = sqrtf(x * x + y * y);
                }
                g->n = steps[k];
            }
        }
    }
    call_reg(c, FREE_MEM, p, 0);
    D.car = car;
    rt_log("dash: car %d: dash %s (roof %d rows), %d wheel pictures, needles %s", car, D.dash >= 0 ? "yes" : "no", D.roof,
           (int)(D.wheel[0] >= 0) + (int)(D.wheel[1] >= 0) + (int)(D.wheel[2] >= 0) + (int)(D.wheel[3] >= 0) + (int)(D.wheel[4] >= 0) + (int)(D.wheel[5] >= 0) +
           (int)(D.wheel[6] >= 0) + (int)(D.wheel[7] >= 0) + (int)(D.wheel[8] >= 0) + (int)(D.wheel[9] >= 0) + (int)(D.wheel[10] >= 0),
           D.g[0].n ? "yes" : "no");
}

static int camera_car_model(uint32_t *car_) {
    uint32_t car = RD32(CAMERA);
    if (car < 0x400000u || car + 0x300 >= GUEST_SIZE) return -1;
    uint32_t spec = RD32(car + 0x21c);
    if (spec < 0x400000u || spec >= GUEST_SIZE) return -1;
    *car_ = car;
    static int test = -2;      /* RT_DASH_CAR=n: car n's dashboard on any car (testing) */
    if (test == -2) test = getenv("RT_DASH_CAR") ? atoi(getenv("RT_DASH_CAR")) : -1;
    return test >= 0 ? test : (int32_t)RD32(spec);
}

/* 0x477700: the car's windshield window, asked for while the game sets up the in-car view */
void __real_f_00477700(CPU *c);
void __wrap_f_00477700(CPU *c) {
    if (g_dash_on) {
        uint32_t car; int m = camera_car_model(&car);
        if (m >= 0 && m < 12 && m != D.car && D.tried != m + 1) load(c, m);
        drawn_in_car = 1;
    }
    __real_f_00477700(c);
}

static void quad(int slot, float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1) {
    const float xy[8] = { x0, y0, x1, y0, x1, y1, x0, y1 }, st[8] = { s0, t0, s1, t0, s1, t1, s0, t1 };
    glide_ovl_quad(slot, xy, st, 0xFFFFFFFFu);
}
static void needle(const Gauge *g, float step, float ox, float sc, float width, uint32_t rgba) {
    if (!g->n) return;
    if (!(step > 0)) step = 0;
    if (step > (float)(g->n - 1)) step = (float)(g->n - 1);
    int i = (int)step; float f = step - (float)i;
    float a = g->ang[i], r = g->rad[i];
    if (i + 1 < g->n) {
        float d = g->ang[i + 1] - a;
        while (d > (float)M_PI) d -= 2 * (float)M_PI;
        while (d < -(float)M_PI) d += 2 * (float)M_PI;
        a += d * f; r += (g->rad[i + 1] - r) * f;
    }
    float dx = cosf(a), dy = sinf(a), nx = -dy * width * 0.5f, ny = dx * width * 0.5f;
    float bx = ox + (g->cx - dx * r * 0.15f) * sc, by = (g->cy - dy * r * 0.15f) * sc;
    float tx = ox + (g->cx + dx * r) * sc, ty = (g->cy + dy * r) * sc;
    nx *= sc; ny *= sc;
    const float xy[8] = { bx + nx, by + ny, tx + nx * 0.4f, ty + ny * 0.4f, tx - nx * 0.4f, ty - ny * 0.4f, bx - nx, by - ny };
    glide_ovl_quad(-1, xy, NULL, rgba);
}

/* grBufferSwap: the dashboard over an in-car frame */
void dash_overlay(void) {
    if (!drawn_in_car) return;
    drawn_in_car = 0;
    uint32_t car; int m = camera_car_model(&car);
    if (m != D.car || D.dash < 0) return;
    int w, h; glide_ovl_size(&w, &h);
    float sc = (float)h / 480.f, dw = 640.f * sc, ox = ((float)w - dw) * 0.5f;
    float y0 = (float)D.roof * sc, t0 = (float)D.roof / 480.f;
    quad(D.dash, ox, y0, ox + dw, (float)h, 0, t0, 1, 1);
    if (ox > 0.5f) {           /* a wide screen: the dashboard's outer edges stretched to the sides */
        const float e = 12.f / 640.f;
        quad(D.dash, 0, y0, ox + 1, (float)h, 0, t0, e, 1);
        quad(D.dash, ox + dw - 1, y0, (float)w, (float)h, 1 - e, t0, 1, 1);
    }
    /* the steering wheel: [car+0x2e4] runs -124 (full left) .. 124 */
    float deg = (float)(int32_t)RD32(car + 0x2e4) * (38.f / 124.f);
    int best = 5;
    for (int i = 0; i < NWHEEL; i++) if (fabsf(wheel_deg[i] - deg) < fabsf(wheel_deg[best] - deg)) best = i;
    int ws = D.wheel[best] >= 0 ? D.wheel[best] : D.wheel[5];
    if (ws >= 0 && D.ww > 0)
        quad(ws, ox + (float)D.wx * sc, (float)D.wy * sc, ox + (float)(D.wx + D.ww) * sc, (float)(D.wy + D.wh) * sc, 0, 0, 1, 1);
    /* the needles, over the wheel (the gauges sit above its rim) */
    float rpm = (float)(int32_t)RD32(car + 0x2f0), speed = fabsf((float)(int32_t)RD32(car + 0x2b8) / 65536.f);
    float rs = rpm * 65.f / 65536.f, ss = speed * (float)0x1eb8 / 65536.f;
    needle(&D.g[0], rs, ox, sc, 3.2f, 0xFF101010u);
    needle(&D.g[0], rs, ox, sc, 2.0f, 0xFF1838E8u);
    needle(&D.g[1], ss, ox, sc, 3.2f, 0xFF101010u);
    needle(&D.g[1], ss, ox, sc, 2.0f, 0xFF1838E8u);
}
