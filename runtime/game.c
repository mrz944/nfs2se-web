/* Changes to how the game plays (NFS II SE). Called once per presented frame (gpu.c).
 *
 * RT_PLAYER_NAME=name: the name the game offers at CONNECT ("enter name") and uses in the
 * network lobby. The page passes the player's lobby name, so the in-game name matches the
 * room's without typing. It lives in the game's settings block (saved as
 * FEDATA/PC/CONFIG/config.dat, loaded at 0x510b70): this machine's own network name at +0x1ac,
 * 9 bytes (8 characters and a NUL). Found by saving two races with different typed names.
 * It is set once, after the game has loaded or defaulted its settings, so a name typed in the
 * game still counts for the rest of the session (and the game saves it as usual). */
#include "rt.h"
#include <strings.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/threading.h>
#endif

/* Addresses: Verok's nfs2se.exe (EA's 1997-11-27 patch exe). Its .bss is NFS2SEA.EXE's moved by
 * +0x2230 (each one found again from the instructions that use it, docs/verok-plan.md P2); the
 * NFS2SEA values the notes below were found at are in brackets. */
#define OWN_NAME 0x512f4cu         /* [0x510d1c] */
#define OWN_NAME_LEN 9

static int name_valid(const uint8_t *p) {           /* the settings are in: a printable name */
    int n = 0;
    while (n < OWN_NAME_LEN && p[n]) { if (p[n] < 32 || p[n] > 126) return 0; n++; }
    return n > 0 && n < OWN_NAME_LEN;
}

static void set_player_name(void) {
    static int done = -1;
    if (done < 0) done = !getenv("RT_PLAYER_NAME") || !*getenv("RT_PLAYER_NAME");
    if (done || !name_valid(G + OWN_NAME)) return;
    char name[OWN_NAME_LEN] = { 0 };
    int n = 0;
    for (const char *s = getenv("RT_PLAYER_NAME"); *s && n < OWN_NAME_LEN - 1; s++)
        if (*s >= 32 && *s <= 126) name[n++] = *s;
    while (n && name[n - 1] == ' ') name[--n] = 0;      /* "Bob the Racer" -> "Bob the" */
    if (n) { memcpy(G + OWN_NAME, name, OWN_NAME_LEN); rt_log("player name: %s", name); }
    done = 1;
}

/* Unlocks (on unless RT_LOCKED=1): the bonus track and cars the Tournament (or the main-menu
 * codes "hollywood", "bomber", "tombstone", "fzr2000") would open. Two bytes of the settings block,
 * found by snapshotting memory before and after each code: +0x1c Monolithic Studios (0/1) and
 * +0x1d the bonus car level (1 Bomber BFS, 2 + Tombstone, 3 + FZR 2000). The game saves them with
 * its settings, as it would after winning. */
#define SETTINGS 0x512da0u         /* [0x510b70] */
static void unlock_all(void) {
    static int done = -1;
    if (done < 0) { const char *e = getenv("RT_LOCKED"); done = e && *e && *e != '0'; }
    if (done || !name_valid(G + OWN_NAME)) return;
    if (G[SETTINGS + 0x1c] != 1 || G[SETTINGS + 0x1d] < 3) {
        G[SETTINGS + 0x1c] = 1;
        if (G[SETTINGS + 0x1d] < 3) G[SETTINGS + 0x1d] = 3;
        rt_log("unlocked: Monolithic Studios and the bonus cars");
    }
    done = 1;
}

/* The game's clock (0x5637f4, 128 a second) is moved by a thread of its own (0x4837d0). Starting
 * it (0x483c18), the game waits for the first tick, 10000 / 128 = 78 ms, and without one it stops
 * the clock (0x483b7c) and goes on: the title screen, which only ends when 500 ticks are over,
 * then stood there for good. Safari often starts a thread more than a second late: 160 of 282
 * starts on iPhones ended there in December 2026. So here the game waits on, up to CLOCK_WAIT_S.
 * Hooked in tools/lift.py (HOOK_ENTRY); every other way to stop the clock is the game's own. */
#define CLOCK_TICKS 0x5637f4u
#define CLOCK_WAIT_S 10
int clock_stop(CPU *c) {
    if (RD32(c->r[ESP]) != 0x483da1u) return 0;
    uint32_t first = RD32(CLOCK_TICKS); int ms = 0;
    int d = bgl_drop();
    while (RD32(CLOCK_TICKS) == first && ms < CLOCK_WAIT_S * 1000) { rt_usleep(2000); ms += 2; }
    bgl_restore(d);
    int late = RD32(CLOCK_TICKS) != first;
    rt_log(late ? "clock: the first tick came late, the game waited about %d ms more" : "clock: no tick after %d ms more, the game goes on without", ms);
    return late;
}

/* Lap times for the start page's lap records. Each car (pointers at 0x50f918, car k = player k)
 * counts its finished laps at +0x230 and keeps each lap's time at +0x238 + 4 * lap (in 1/64 s;
 * 8 laps at most); +0x1dc is its model code ("MCF1"). The race: track number at 0x50ffec (the
 * TRxx file: 0 Proving Grounds, 2 Outback ... 8 Monolithic Studios), laps at 0x50ffcc, backwards
 * at 0x50fff8, mirrored at 0x50fffc. Found by snapshotting the cars while the AI drove laps, and
 * races set up each way. Each lap the local player finishes goes to the page (Module.onLap).
 * Not while a replay plays (Options > Load/Save > View Replay): the cars drive their recorded
 * race again, laps and all. The race config's +0x1c (0x50ffe4) is 2 then (the replay writer
 * sets it in the file, and playing it loads that config); 0 in races. */
#define CAR_TABLE 0x511b48u        /* [0x50f918] */
#define RACE_TRACK 0x51221cu       /* [0x50ffec] */
#define RACE_LAPS 0x5121fcu        /* [0x50ffcc] */
#define RACE_BACKWARD 0x512228u    /* [0x50fff8] */
#define RACE_MIRRORED 0x51222cu    /* [0x50fffc] */
#define RACE_KIND 0x512214u        /* [0x50ffe4] 2: a replay plays */
/* Instant steering (RT_INSTANT_STEER=1, the start page's setting): the wheels reach full lock at
 * once instead of ramping. Each physics tick (0x468b10) the game moves a car's steering (+0x2e4)
 * toward where the controls point (+0x2e0) by at most the car's step (its spec +0x130/+0x134),
 * unless the player's race parameters say otherwise: with 0 at +0x10 of the block at
 * 0x510040 + 0x40 * slot (the car's +0x21c points at it) it sets the steering at once (0x468fe2),
 * as the AI's blocks do. The race setup (0x459890) writes 1 there for human players; nothing
 * saves it. So for the local players' slots it is held at 0 during races. Found by watching the
 * game's reads of the Left key through to the car (RT_RWATCH, a WWATCH=1 build). */
#define RACE_PARAMS 0x512270u           /* [0x510040] 8 x 0x40 */
#define SPLIT_SCREEN_PLAYERS 0x512208u  /* [0x50ffd8] the race mode: 0 one player, 1 split screen, 4 network */
static int instant = -1;
static void instant_steering(void) {
    if (instant < 0) { instant = getenv("RT_INSTANT_STEER") && atoi(getenv("RT_INSTANT_STEER")); if (instant) rt_log("game: instant steering"); }
    if (!instant) return;
    extern int net_local_car(void);
    int me = net_local_car();                                  /* -1 offline, -2 online but not known yet */
    if (me == -2) return;
    for (int k = 0; k < 8; k++) {
        int local = me >= 0 ? k == me : k == 0 || (k == 1 && RD32(SPLIT_SCREEN_PLAYERS) == 2);
        if (!local) continue;
        uint32_t a = RACE_PARAMS + 0x40u * (uint32_t)k + 0x10u;
        if (RD32(a)) WR32(a, 0);
    }
}

/* Catch-up (Game Setup's "catch up": cars that fall behind go faster). The game keeps it at
 * settings +0x0e (0x510b7e) and copies it into the race at 0x50ffe0 (0x405fc0); a race gives
 * the cars the catch-up handlers when that is on and the race mode (0x50ffd8) is split screen or
 * network (0x44e451). In one player the menu greys the row out and clears it; switching Game
 * Setup to split screen or network turns it back on (0x40f0e6), and the defaults have it on
 * (0x408e28), so every online race had it. Laps with it are much faster for whoever is behind:
 * each lap tells the page (flag 32, FLAG in web/laps.mjs), and the lap records keep them apart.
 * Here it starts off: when the settings are in and each time Game Setup leaves one player
 * (for a few frames, in case the menu catches up a frame later). Turning it on in Game Setup
 * still works. RT_CATCHUP=1 keeps the game's own way. */
#define GAME_TYPE (SETTINGS + 0x9u)     /* 0 one player, else split screen or network */
#define CATCH_UP (SETTINGS + 0xeu)
#define RACE_CATCH_UP 0x512210u    /* [0x50ffe0] */
static void catch_up_off(void) {
    static int keep = -1, type = -1, hold;
    if (keep < 0) { const char *e = getenv("RT_CATCHUP"); keep = e && *e && *e != '0'; }
    if (keep || !name_valid(G + OWN_NAME)) return;
    int t = G[GAME_TYPE];
    if (type < 0 || (type == 0 && t != 0)) hold = 10;
    type = t;
    if (hold > 0) {
        hold--;
        if (G[CATCH_UP]) { G[CATCH_UP] = 0; rt_log("game: catch-up off (turn it on in Game Setup)"); }
    }
}
static int race_catch_up(void) { return RD32(RACE_CATCH_UP) && (int32_t)RD32(SPLIT_SCREEN_PLAYERS) >= 1; }

static void lap_report(uint32_t car, int lap, uint32_t ticks) {
    uint32_t code = RD32(car + 0x1dc);
    int track = (int)RD32(RACE_TRACK), laps = (int)RD32(RACE_LAPS);
    /* 128: this runtime tells catch-up (32); the page knows older ones didn't */
    int flags = (RD32(RACE_BACKWARD) ? 1 : 0) | (RD32(RACE_MIRRORED) ? 2 : 0) | (instant > 0 ? 16 : 0) | (race_catch_up() ? 32 : 0) | 128;
    char cc[5] = { 0 }; memcpy(cc, &code, 4);
    for (int i = 0; i < 4; i++) if (cc[i] < 32 || cc[i] > 126) cc[i] = '?';
    rt_log("game: lap %d/%d %u:%02u.%02u (track %d, flags %#x, car %s)", lap, laps, ticks / 64 / 60, ticks / 64 % 60, ticks % 64 * 100 / 64, track, flags, cc);
#ifdef __EMSCRIPTEN__
    MAIN_THREAD_ASYNC_EM_ASM({ if (Module.onLap) Module.onLap($0, $1, $2, $3, $4, $5); }, track, flags, (int)code, lap, laps, (int)ticks);
#endif
}
static void lap_watch(void) {
    extern int net_local_car(void);
    static uint32_t seen_car; static int done;               /* laps of seen_car already reported */
    int me = net_local_car();
    if (me == -2) return;                                      /* online, own car not known yet */
    static int watch = -2;                                     /* RT_LAP_CAR=k: report car k's laps instead (testing with the AI) */
    if (watch == -2) watch = getenv("RT_LAP_CAR") ? atoi(getenv("RT_LAP_CAR")) & 7 : -1;
    uint32_t car = RD32(CAR_TABLE + 4u * (uint32_t)(watch >= 0 ? watch : me >= 0 ? me : 0));
    if (car < 0x400000u || car + 0x690 >= GUEST_SIZE) { seen_car = 0; return; }
    int n = (int)RD32(car + 0x230);
    if (n < 0 || n > 64) return;
    int replay = RD32(RACE_KIND) == 2;
    static int replay_was;
    if (replay != replay_was) rt_log("game: %s", replay ? "a replay plays: its laps aren't the player's" : "the replay is over");
    replay_was = replay;
    if (car != seen_car) {                                     /* laps from before: not now */
        if (RD32(SPLIT_SCREEN_PLAYERS) && !replay) rt_log("game: race mode %d, catch-up %s", (int)RD32(SPLIT_SCREEN_PLAYERS), race_catch_up() ? "on" : "off");
        seen_car = car; done = n; return;
    }
    if (n < done) done = n;                                    /* a new race, or a restart */
    if (replay) { done = n; return; }                          /* a replay: its laps were driven before */
    while (done < n && done < 8) {
        uint32_t ticks = RD32(car + 0x238 + 4u * (uint32_t)done);
        if (!ticks) break;                                     /* written a moment later */
        done++;
        lap_report(car, done, ticks);
    }
}

/* Partial steering from the page's touch controls (the thumb stick and tilting the phone). Each
 * input tick the game builds every local player's controls at 0x510800 (0x45a060), 4 bytes
 * [steer, gas, brake, buttons], from the bindings at 0x5106a0: steer = (right - left) / 2, each
 * read 0..255, so -127 (full left) .. 127 (full right); the car's steering target follows it
 * (0x456de0 writes car +0x2e0). Keys only ever give the ends. The link wraps 0x45a060
 * (--wrap=f_0045A060, build.sh and build-web.sh) so that, after it, player 1's steer byte takes
 * the page's value while the page steers (anything but 0); a centred stick leaves the keys'.
 * Online that block is also what goes to the host, so others see the same steering.
 * RT_TOUCH_STEER=-127..127 sets it natively (testing). */
#define CONTROLS 0x512a30u         /* [0x510800] */
static volatile int32_t touch_steer;
#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE volatile int32_t *rt_web_touch_steer(void) { return &touch_steer; }
#endif
void __real_f_0045BB50(CPU *c);        /* NFS2SEA's 0x45a060 */
void __wrap_f_0045BB50(CPU *c) {
    __real_f_0045BB50(c);
    static int test = -1000;
    if (test == -1000) test = getenv("RT_TOUCH_STEER") ? atoi(getenv("RT_TOUCH_STEER")) : 0;
    int32_t s = test ? test : __atomic_load_n(&touch_steer, __ATOMIC_RELAXED);
    if (!s) return;
    if (s > 127) s = 127; else if (s < -127) s = -127;
    G[CONTROLS] = (uint8_t)(int8_t)s;
}

/* Verok's NoMovies and our Cockpit (nfs2se.ini, written by the page): each is a patch of whole
 * instructions the lifter emits both ways (tools/verok-patch.py variants.json), and this picks
 * one. Cockpit=1 lets the view change reach the in-car view (view 0); Dashboard=1 draws the
 * dashboard under its windshield (dash.c), Dashboard=0 makes the view fill the screen. */
extern int g_dash_on;
int g_variant_nomovies = 1, g_variant_cockpit = 0, g_variant_cockpitfull = 0;
void verok_init(void) {
    char p[1100]; snprintf(p, sizeof p, "%s/nfs2se.ini", g_game_dir);
    FILE *f = fopen(p, "r"); char l[256];
    while (f && fgets(l, sizeof l, f)) {
        const char *e = strchr(l, '=');
        if (!e) continue;
        if (!strncasecmp(l, "NoMovies=", 9)) g_variant_nomovies = atoi(e + 1) != 0;
        if (!strncasecmp(l, "Cockpit=", 8)) g_variant_cockpit = atoi(e + 1) != 0;
        if (!strncasecmp(l, "Dashboard=", 10)) g_dash_on = atoi(e + 1) != 0;
    }
    if (f) fclose(f);
    g_variant_cockpitfull = g_variant_cockpit && !g_dash_on;   /* no dashboard: the in-car view fills the screen */
    rt_log("nfs2se.ini: NoMovies=%d Cockpit=%d Dashboard=%d", g_variant_nomovies, g_variant_cockpit, g_dash_on);
    /* RT_SCREEN=WxH (the page: one of the renderer's modes, glide.c res_w/res_h, with the
     * window's shape): the size of this PC's desktop. With Resolution=1 ("by desktop") in
     * nfs2se.ini, Verok's nfs2se.p picks that mode and sets the FOV for its aspect. */
    const char *scr = getenv("RT_SCREEN"); int sw = 0, sh = 0;
    if (scr && sscanf(scr, "%dx%d", &sw, &sh) == 2 && sw >= 640 && sh >= 480) {
        extern int g_screen_w, g_screen_h;
        g_screen_w = sw; g_screen_h = sh;
        rt_log("desktop %dx%d", sw, sh);
    }
}

/* The per-player camera (0x110 bytes each): byte +8 is the view, 0 in-car, 1-3 chase/far/bumper
 * (0xb/0xc around the start). */
#define CAMERA 0x4d5c74u
static void view_watch(void) {
    static int last = -1;
    int v = G[CAMERA + 8];
    if (v != last) { rt_log("game: view %d", v); last = v; }
}

/* Controls for a controller: when the game found one at start and player 1's controls are still
 * the keyboard defaults, they go to the controller, so it drives without a trip to Options >
 * controls > setup. Player 1's table is the settings block's +0x6c (config.dat's 0x6c), 10 entries
 * of 4 bytes, in this order: steer left, steer right, accelerate, brake, look behind, camera,
 * handbrake, horn, shift up, shift down. An entry is a key (04 scancode 00 vk), a button
 * (02 n 00 00) or an axis (01 dir threshold axis: dir 00 = below 0x68, ff = above 0x98 on the
 * game's 0..255 scale; axis 0 X, 2 Z, 3 Rz). Found by snapshotting memory while mapping each
 * control in the setup screen. web/main.js padState puts the left stick on X, the right trigger
 * (or a wheel's gas pedal) on Z and the left trigger (brake pedal) on Rz; buttons in the standard
 * order: A B X Y LB RB. A table the player changed is left alone, and the game saves the new one
 * with its settings as usual. RT_PAD_KEYS=1 keeps the keyboard. */
#define CONTROLS_P1 (SETTINGS + 0x6cu)
static const uint8_t keys_default[40] = {
    0x04,0x4b,0,0, 0x04,0x4d,0,0, 0x04,0x48,0,0, 0x04,0x50,0,0, 0x04,0x30,0,0x42,
    0x04,0x2e,0,0x43, 0x04,0x39,0,0x20, 0x04,0x23,0,0x48, 0x04,0x1e,0,0x41, 0x04,0x2c,0,0x5a };
static const uint8_t pad_default[40] = {
    0x01,0x00,0x68,0,  0x01,0xff,0x98,0,  0x01,0xff,0x98,2,  0x01,0xff,0x98,3,   /* stick X, RT, LT */
    0x02,1,0,0,  0x02,3,0,0,  0x02,0,0,0,  0x02,2,0,0,  0x02,5,0,0,  0x02,4,0,0 }; /* B look behind, Y camera, A handbrake, X horn, RB up, LB down */
static void pad_controls(void) {
    static int done = -1;
    if (done < 0) { const char *e = getenv("RT_PAD_KEYS"); done = e && *e && *e != '0'; }
    extern int dinput_pads_offered(void);
    if (done || !name_valid(G + OWN_NAME) || !dinput_pads_offered()) return;
    if (!memcmp(G + CONTROLS_P1, keys_default, sizeof keys_default)) {
        memcpy(G + CONTROLS_P1, pad_default, sizeof pad_default);
        rt_log("game: player 1's controls set for the controller (they were the keyboard defaults)");
    }
    done = 1;
}

void game_frame(void) {
    { void autopilot_frame(void); autopilot_frame(); }
    { void verok_patch_check(void); verok_patch_check(); }
    view_watch();
    set_player_name();
    unlock_all();
    pad_controls();
    catch_up_off();
    instant_steering();
    lap_watch();
}
