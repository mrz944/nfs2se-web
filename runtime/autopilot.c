/* Autopilot (NFS II SE): gets the game into the online race the page started (docs/web-lobby-plan.md
 * in ../nfs3-webgl: the room is the race's lobby), without anyone touching the game's menus.
 *
 * The page (web/main.js):  rt_auto_start(role, seats, race, run)  role 1 host, 2 client; seats: players;
 *                                                       run: the page's number for this start
 *                          rt_auto_go(players)                host: start once this many are in and ready
 *                          rt_auto_leave()                    after a race, not in the next: out of its game
 *                          rt_auto_stop()                     the menus are the player's again
 *   and hears Module.onAuto(state, run): AUTO_* below, and Module.onRaceResults(json, run) after a
 *   race. run is the start's own, as the game's thread had it.
 * Natively: RT_AUTO=host|client, RT_AUTO_SEATS=n, RT_AUTO_RACE="track=4,laps=4,car=2",
 *   RT_AUTO_GO=ms (the host starts that long after its lobby opened), RT_AUTO_LOG=1 (each key it presses);
 *   for tests, RT_AUTO_FINISH=s (every car finishes s seconds into the race) and RT_AUTO_AGAIN=s (the
 *   next race, s seconds after the race summary).
 *
 * How the game's front end works (nfs2se.exe, Verok's 1.0.5; found 2026-12-11):
 *  - Menus are records in the data (main menu 0x4d3ec4, Game Setup 0x4d2790, Connect 0x4d26a0,
 *    the network lobby 0x4d403c): +8 a 16-bit type, +0xa the focused item, +0xc the items, 0x14
 *    bytes each: +0 the text id (16 bits at +2), +4 the menu its button leads to (-3 the race, -1
 *    back), +8 its kind, +0xc the setting it changes (in the settings block 0x512da0, config.dat),
 *    +0x10 its list of choices (text ids, 0 ends it; the setting holds the position in the list).
 *    The loop (0x40f5c0) runs a menu by calling its type's handler, from the table at 0x4d40c0, with
 *    eax = the menu; the handler runs the menu (its own frames) and returns the next one. The
 *    autopilot puts its own function in that table, so it knows which menu is up and its focus.
 *  - The settings the race takes: game type 0x512da9 (0 one player ... 4 network), race type
 *    0x512daa (single race, tournament, knockout), style 0x512dab (simulation, wild, arcade),
 *    backwards 0x512dba, mirrored 0x512dbb, track 0x512db0 (Proving Grounds, Outback, Last Resort,
 *    North Country, Pacific Spirit, Mediterraneo, Mystic Peaks, Monolithic Studios), laps 0x512db9
 *    (4, 8, 2), car class 0x512f43 (A, B, C), opponents 0x512f42 (12 cars, class A, B, C, none),
 *    traffic 0x512df8 (on, off), player car 0x512dbf (the 12 cars, then the bonus ones), transmission
 *    0x512dc0 (manual, automatic); Connect's players 0x51345f (2 / peer-peer, 2-8 / client-server).
 *    Written before CONNECT, so the lobby starts with them and the others get the host's.
 *  - Host: main menu CONNECT (item 5 in network) -> the name prompt (0x402c40, the page's name
 *    already in it) -> Connect: create game (item 2) -> the lobby. Client: the same, join game
 *    (item 3) -> the game list (the picker 0x401090; one game per relay room, so the first entry,
 *    clicked at 505,113) -> the lobby. Lobby: RACE is item 10 (the focus starts on player car,
 *    item 7). A client's RACE says it's ready; the host's starts the race once everyone is, and
 *    the lobby returns -3.
 *  - After the race: "congratulations", then the race summary (0x4d3d90: continue, restart, save
 *    replay, view records), where the game waits; a record asks for a name first (the name prompt,
 *    Enter). The results go to the page as cars finish (the cars are gone by the summary). The next
 *    race starts from there: continue, two screens, the lobby, quit (its "quit the current network
 *    game?" box answered yes, auto_confirm), the main menu, then the same walk as the first race.
 *  - The menus are walked the game's own way, with key presses: arrows until the focus is on the
 *    item, then Enter. */
#define _GNU_SOURCE
#include "rt.h"
#include "cpu.h"
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <pthread.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#define MENU_HANDLERS 0x4d40c0u
#define MENU_TYPES    23
#define MENU_MAIN     0x4d3ec4u
#define MENU_SETUP    0x4d2790u
#define MENU_CONNECT  0x4d26a0u
#define MENU_LOBBY    0x4d403cu
#define MENU_SUMMARY  0x4d3d90u    /* after a race: continue, restart, save replay, view records */
#define ITEM_CONNECT  5            /* main menu, network: CONNECT */
#define ITEM_CREATE   2            /* Connect: create game, join game */
#define ITEM_JOIN     3
#define ITEM_RACE     10           /* lobby: RACE, quit */
#define ITEM_QUIT     11
#define ITEM_CONTINUE 0            /* race summary: continue (back to the lobby) */

#define S_GAMETYPE  0x512da9u
#define S_RACETYPE  0x512daau
#define S_STYLE     0x512dabu
#define S_TRACK     0x512db0u
#define S_LAPS      0x512db9u
#define S_BACKWARD  0x512dbau
#define S_MIRRORED  0x512dbbu
#define S_CAR       0x512dbfu
#define S_TRANS     0x512dc0u
#define S_TRAFFIC   0x512df8u
#define S_OPPONENTS 0x512f42u
#define S_CLASS     0x512f43u
#define S_PLAYERS   0x51345fu
#define S_UNLOCKED  0x512dbcu      /* bit 0: Monolithic Studios (game.c unlock_all); +1 the bonus car level */
#define S_COLOR     0x512dc1u      /* + car: the car's paint, an index in the paints table (0x4d62c8) */
#define CAR_PAINTS  0x4d407cu      /* 2 bytes a car: its first paint, how many */
#define S_CATCHUP   0x512daeu      /* Game Setup's catch up (game.c turns it off when Game Setup leaves one player) */

void call_indirect(CPU *c, uint32_t t);
void input_key_name(const char *n, int down);
void input_click_async(int x, int y);
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static uint32_t gcall(CPU *c, uint32_t fn, uint32_t eax, uint32_t edx, uint32_t ebx, uint32_t ecx) {
    uint32_t save[8]; memcpy(save, c->r, sizeof save);
    uint32_t fl[5] = { c->cf, c->zf, c->sf, c->of, c->pf };
    c->r[EAX] = eax; c->r[EDX] = edx; c->r[EBX] = ebx; c->r[ECX] = ecx;
    PUSH32(RET_SENTINEL);
    call_indirect(c, fn);
    uint32_t ret = c->r[EAX];
    memcpy(c->r, save, sizeof save);
    c->cf = fl[0]; c->zf = fl[1]; c->sf = fl[2]; c->of = fl[3]; c->pf = fl[4];
    return ret;
}

static int role;                                  /* 0 not yet, -1 off, 1 host, 2 client, 3 leaving the last race's game */
static int leaving;                               /* out of the last race's game to the main menu first */
static double hold_until;                         /* a client back from the last game waits for the host to have left it too */
static int catchup_off;                           /* hold Game Setup's catch up off (the race asked for none) */

/* ---------------------------------------------------------------- which menu is up */
static uint32_t orig_handler[MENU_TYPES], menu_thunk;
#define DEPTH 16
static uint32_t shown[DEPTH]; static int depth;
static volatile uint32_t last_out, last_next;    /* the last menu that ended, and where it led */
static volatile int name_prompt, picker;         /* entered since the walk last looked (the hooks below) */
static double shown_since;
static volatile int menus_seen;                  /* a menu has been up (the game is past its start) */
static uint32_t menu_up(void) { return depth > 0 && depth <= DEPTH ? shown[depth - 1] : 0; }
static uint32_t menu_hook(CPU *c, const uint32_t *a) {
    (void)a;
    uint32_t menu = c->r[EAX], type = RD16(menu + 8);
    if (type >= MENU_TYPES) return 0;
    menus_seen = 1;
    if (depth < DEPTH) shown[depth] = menu;
    depth++; shown_since = now_ms();
    uint32_t next = gcall(c, orig_handler[type], menu, c->r[EDX], c->r[EBX], c->r[ECX]);
    depth--; shown_since = now_ms();
    last_out = menu; last_next = next;
    if (role > 0) rt_log("auto: menu %#x -> %#x", menu, next);
    return next;
}
static void hook_menus(void) {
    if (menu_thunk || RD32(MENU_HANDLERS) != 0x4101c0u) return;
    menu_thunk = thunk_new("autopilot_menu", menu_hook, 0);
    for (int i = 0; i < MENU_TYPES; i++) { orig_handler[i] = RD32(MENU_HANDLERS + 4u * (uint32_t)i); WR32(MENU_HANDLERS + 4u * (uint32_t)i, menu_thunk); }
}
/* HOOK_ENTRY (tools/lift.py): they only look, the game's function runs on */
int auto_name_prompt(CPU *c) { (void)c; name_prompt = 1; if (role > 0) rt_log("auto: the name prompt"); return 0; }
/* The game's yes/no box (0x401ae0(flags, text id), cdecl; eax non-zero for yes). The lobby's quit
 * asks "quit the current network game?" with it: while the autopilot leaves the last race's game,
 * the answer is yes without the box (returning 1 here returns from the function). Otherwise the
 * box is the player's. */
int auto_confirm(CPU *c) {
    if (!leaving || menu_up() != MENU_LOBBY) return 0;
    rt_log("auto: quit the last race's game? yes (text %#x)", RD32(c->r[ESP] + 8));
    c->r[EAX] = 1;
    return 1;
}
int auto_picker(CPU *c) { picker = 1; if (role > 0) rt_log("auto: a list to pick from (%u entries)", c->r[EDX] & 0xffff); return 0; }
static int focus(uint32_t menu) { return (int16_t)RD16(menu + 0xa); }

/* ---------------------------------------------------------------- reporting */
enum { AUTO_OFF = 0, AUTO_MENUS = 1, AUTO_CREATED = 2, AUTO_JOINED = 3, AUTO_READY = 4, AUTO_RACING = 5, AUTO_LOBBY = 6, AUTO_RESULTS = 7, AUTO_FAILED = 9 };
static int state, run;
static void report(int s) {
    if (s == state) return;
    state = s;
    rt_log("auto: state %d", s);
#ifdef __EMSCRIPTEN__
    MAIN_THREAD_ASYNC_EM_ASM({ if (Module.onAuto) Module.onAuto($0, $1); }, s, run);
#endif
}

/* ---------------------------------------------------------------- the race's settings
 * "track=4,laps=4,back=0,mirror=0,style=1,cls=0,opp=0,traffic=0,car=2,trans=1": track is the track
 * file (as the lap records have it), laps the count (2, 4, 8), opp 1 computer cars of the class,
 * traffic 1 on, car 0..14 in the settings' order (12..14 the bonus cars), trans 0 manual, 1 automatic, color the car's k-th paint. */
static char race_spec[256];
/* the lobby's track list in menu order, as track files (the game's table at 0x405d8c) */
static const uint8_t TRACK_FILE[8] = { 0, 2, 4, 5, 3, 6, 7, 8 };
/* the car classes (0x407c10 A, 0x407be0 B, 0x407bb0 C), a bonus car in each; online the lobby moves
 * a car of another class (0x40f370). It would put a bonus car (12..14) back to the McLaren (0x4114ed)
 * and list 12 cars: tools/lift.py's bonuscars variant, on here, keeps it and lists all 15. */
int g_variant_bonuscars = 1;
static int car_class(int car) {
    switch (car) { case 0: case 1: case 3: case 7: case 12: return 0; case 4: case 6: case 9: case 11: case 13: return 1; default: return 2; }
}
static void apply_race(int host) {
    char buf[256]; snprintf(buf, sizeof buf, "%s", race_spec);
    WR8(S_GAMETYPE, 4); WR8(S_PLAYERS, 1);
    /* Everyone takes the whole race, from defaults (the game keeps its last settings in
     * config.dat): the host's lobby sends the others the style, track, class, laps and opponents
     * (the copy it compares at 0x40e909), but not backwards or mirrored; a client that kept its
     * own backwards setting loaded the track the other way and stopped on the track streamer's
     * assertion. A single race; no traffic, catch-up or computer opponents unless asked. */
    WR8(S_RACETYPE, 0); WR8(S_STYLE, 1); WR8(S_TRACK, 0); WR8(S_LAPS, 2); WR8(S_BACKWARD, 0); WR8(S_MIRRORED, 0);
    WR8(S_CLASS, 0); WR8(S_OPPONENTS, 15); WR8(S_TRAFFIC, 1); WR8(S_CATCHUP, 0); catchup_off = 1;
    int car = -1, opp = 0, color = 0;
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '='); if (!eq) continue; *eq = 0;
        int v = atoi(eq + 1);
        if (!strcmp(tok, "car") && v >= 0 && v < 15) car = v;
        else if (!strcmp(tok, "trans") && (v == 0 || v == 1)) WR8(S_TRANS, (uint8_t)v);
        else if (!strcmp(tok, "color") && v >= 0 && v < 16) color = v;
        else if (!strcmp(tok, "track")) { for (int i = 0; i < 8; i++) if (TRACK_FILE[i] == v) WR8(S_TRACK, (uint8_t)i); }
        else if (!strcmp(tok, "laps")) WR8(S_LAPS, v >= 8 ? 1 : v >= 4 ? 0 : 2);
        else if (!strcmp(tok, "back")) WR8(S_BACKWARD, v ? 1 : 0);
        else if (!strcmp(tok, "mirror")) WR8(S_MIRRORED, v ? 1 : 0);
        else if (!strcmp(tok, "style") && v >= 0 && v < 3) WR8(S_STYLE, (uint8_t)v);
        else if (!strcmp(tok, "cls") && v >= 0 && v < 3) WR8(S_CLASS, (uint8_t)v);
        else if (!strcmp(tok, "opp")) opp = v ? 1 : 0;                 /* 1: computer cars of the race's class */
        else if (!strcmp(tok, "traffic")) WR8(S_TRAFFIC, v ? 0 : 1);
        else if (!strcmp(tok, "free")) { extern void net_free_run(int on); net_free_run(v); }     /* the room's Smooth online (runtime/net.c) */
        else if (!strcmp(tok, "catchup")) { WR8(S_CATCHUP, v ? 1 : 0); catchup_off = !v; }
    }
    int cls = RD8(S_CLASS);
    if (opp) WR8(S_OPPONENTS, (uint8_t)(12 + cls));
    if (car < 0) car = RD8(S_CAR);
    if (car > 14 || car_class(car) != cls) {                         /* the class's first car, as the lobby would pick one */
        int k = 0; while (car_class(k) != cls) k++;
        rt_log("auto: car %d isn't in class %c, car %d instead", car, 'A' + cls, k); car = k;
    }
    WR8(S_CAR, (uint8_t)car);
    /* the paint: the lobby sends it to the others (0x40e71e), each game paints the car with it */
    int first = RD8(CAR_PAINTS + 2 * car), paints = RD8(CAR_PAINTS + 2 * car + 1);
    if (paints) WR8(S_COLOR + car, (uint8_t)(first + (color < paints ? color : 0)));
    /* Monolithic Studios is in the lobby's track list only when it's unlocked (0x4113b5), and a
     * game without it moves the race to Proving Grounds (0x411542): the host and the others would
     * load different tracks. Online, every game has it (the page's Unlock setting is for one player). */
    WR8(S_UNLOCKED, RD8(S_UNLOCKED) | 1);
    rt_log("auto: race set (%s): track %u (file %u) laps %u back %u mirror %u style %u class %u opponents %u traffic %u car %u trans %u paint %u",
           host ? "host" : "client", RD8(S_TRACK), TRACK_FILE[RD8(S_TRACK) & 7], RD8(S_LAPS), RD8(S_BACKWARD), RD8(S_MIRRORED), RD8(S_STYLE), RD8(S_CLASS), RD8(S_OPPONENTS), RD8(S_TRAFFIC), RD8(S_CAR), RD8(S_TRANS), RD8(S_COLOR + car));
}

/* ---------------------------------------------------------------- the results
 * For the page (Module.onRaceResults) and the log. Each car (the table at 0x511b48, car k = slot
 * k) counts its finished laps at +0x230 and keeps the lap times at +0x238 (1/64 s); +0x280 is 2
 * once it has finished (0x474c00); +0x220 is how far it has got (the game's places compare it);
 * +0x1dc its model code. The players are the slots with a name in the race's parameters
 * (0x512270 + 0x40 * slot, the name at +0x34; the computer's slots have none). Places: finished
 * first by time, then by laps and distance. Every game has the same cars, so every page reports
 * the same race; the room keeps the report with the most finished (lobby.mjs raceResults). */
#define CAR_TABLE   0x511b48u
#define RACE_PARAMS 0x512270u
#define RACE_LAPS   0x5121fcu
#define RACE_TRACK  0x51221cu
static char results_json[2048];
static int results_finished = -1;                 /* finished players at the last report */
static int results_have;                          /* results_json is this race's (the race summary comes after the cars are gone) */
static int finished_players(void) {
    int n = 0;
    for (uint32_t k = 0; k < 8; k++) {
        uint32_t p = RD32(CAR_TABLE + 4 * k);
        if (p && p < GUEST_SIZE - 0x1000 && RD8(RACE_PARAMS + 0x40 * k + 0x34) && RD32(p + 0x280) == 2) n++;
    }
    return n;
}
static void results(void) {
    extern int net_local_car(void);
    struct { int slot, done, laps; uint32_t time, best, dist; char name[16], car[5]; } r[8];
    int n = 0, me = net_local_car();
    uint32_t race_laps = RD32(RACE_LAPS);
    for (uint32_t k = 0; k < 8; k++) {
        uint32_t p = RD32(CAR_TABLE + 4 * k), nm = RACE_PARAMS + 0x40 * k + 0x34;
        if (!p || p >= GUEST_SIZE - 0x1000 || !RD8(nm)) continue;
        r[n].slot = (int)k; r[n].done = RD32(p + 0x280) == 2; r[n].laps = (int)RD32(p + 0x230); r[n].dist = RD32(p + 0x220);
        if (r[n].laps > 8) r[n].laps = 8;
        r[n].time = 0; r[n].best = 0;
        for (int i = 0; i < r[n].laps; i++) { uint32_t lt = RD32(p + 0x238 + 4u * (uint32_t)i); r[n].time += lt; if (lt && (!r[n].best || lt < r[n].best)) r[n].best = lt; }
        uint32_t code = RD32(p + 0x1dc); memcpy(r[n].car, &code, 4); r[n].car[4] = 0;
        for (int i = 0; i < 4; i++) { char ch = r[n].car[i]; r[n].car[i] = ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ? ch : '0'; }
        int j = 0; for (; j < 12; j++) { uint8_t ch = RD8(nm + (uint32_t)j); if (!ch) break; r[n].name[j] = ch < 32 || ch > 126 || ch == '"' || ch == '\\' ? '?' : (char)ch; }
        r[n].name[j] = 0;
        n++;
    }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {   /* finished by time, then the others by laps and distance */
        int sw = r[j].done && !r[i].done ? 1 : r[i].done && !r[j].done ? 0
               : r[i].done ? r[j].time < r[i].time
               : r[j].laps != r[i].laps ? r[j].laps > r[i].laps : r[j].dist > r[i].dist;
        if (sw) { __typeof__(r[0]) x = r[i]; r[i] = r[j]; r[j] = x; }
    }
    if (!n && results_have) {                      /* the cars are gone: the last report again */
        rt_log("auto: results (again) %s", results_json);
#ifdef __EMSCRIPTEN__
        MAIN_THREAD_ASYNC_EM_ASM({ if (Module.onRaceResults) Module.onRaceResults(UTF8ToString($0), $1); }, results_json, run);
#endif
        return;
    }
    if (!n) return;
    results_have = 1;
    int k = snprintf(results_json, sizeof results_json, "{\"me\":%d,\"laps\":%u,\"track\":%u,\"players\":[", me < 0 ? 0 : me, race_laps, RD32(RACE_TRACK));
    for (int i = 0; i < n && k < (int)sizeof results_json - 160; i++)
        k += snprintf(results_json + k, sizeof results_json - (size_t)k, "%s{\"slot\":%d,\"place\":%d,\"name\":\"%s\",\"car\":\"%s\",\"done\":%d,\"laps\":%d,\"time\":%u,\"best\":%u}",
                      i ? "," : "", r[i].slot, i + 1, r[i].name, r[i].car, r[i].done, r[i].laps, r[i].time, r[i].best);
    snprintf(results_json + k, sizeof results_json - (size_t)k, "]}");
    rt_log("auto: results %s", results_json);
#ifdef __EMSCRIPTEN__
    MAIN_THREAD_ASYNC_EM_ASM({ if (Module.onRaceResults) Module.onRaceResults(UTF8ToString($0), $1); }, results_json, run);
#endif
}

/* ---------------------------------------------------------------- key presses
 * one at a time: down now, up a few frames later, then a pause before the next */
static const char *key_held; static double key_up, key_next;
static int key_busy(void) { return key_held || now_ms() < key_next; }
static void key_tick(void) {
    if (key_held && now_ms() >= key_up) { input_key_name(key_held, 0); key_held = NULL; key_next = now_ms() + 150; }
}
static void tap(const char *k) {
    if (key_held) return;
    input_key_name(k, 1); key_held = k; key_up = now_ms() + 80;
    if (getenv("RT_AUTO_LOG")) rt_log("auto: key %s", k);
}
/* the focus onto an item with the arrows; 1 once it's there */
static int focus_on(uint32_t menu, int item) {
    int f = focus(menu);
    if (f == item) return 1;
    tap(f < item ? "DOWN" : "UP");
    return 0;
}

/* ---------------------------------------------------------------- the walk */
static int seats = 2, go_players, raced, applied;
static double go_after, stage_since, lobby_since, raced_at;
static int pressed_race, logged;
static void begin(int r, int n, const char *race, int rn) {
    /* a game from the race before (its race summary, or its lobby): out of that game first, so
     * the new race is set up and connected from the main menu like the first */
    leaving = menu_up() && menu_up() != MENU_MAIN;      /* (no menu yet: the game is still starting) */
    role = r; seats = n < 2 ? 2 : n; go_players = 0; raced = 0; applied = 0; pressed_race = 0; results_finished = -1; results_have = 0;
    last_out = last_next = 0;                       /* the race before's start isn't this one's */
    run = rn; state = -1; stage_since = now_ms(); lobby_since = 0;
    snprintf(race_spec, sizeof race_spec, "%s", race ? race : "");
    rt_log("auto: %s, %d players, race %s%s", r == 1 ? "host" : "client", seats, race_spec[0] ? race_spec : "(the game's)", leaving ? " (leaving the last game first)" : "");
    report(AUTO_MENUS);
}
static void step(void) {
    uint32_t m = menu_up();
    double t = now_ms();
    if (key_busy()) return;
    if (m && t - shown_since < 400) return;               /* a menu just came up: let it settle */
    if (raced) {
        if (!m && name_prompt) {                          /* a lap or race record: the name's in, Enter */
            if (t - stage_since > 600) { tap("RETURN"); stage_since = t; }
            return;
        }
        if (m == MENU_SUMMARY) {                          /* the race summary: it waits here for the next race */
            if (state != AUTO_RESULTS) { results(); report(AUTO_RESULTS); }
            return;
        }
        if (m == MENU_LOBBY || m == MENU_MAIN || m == MENU_CONNECT) {
            rt_log("auto: back in the menus (%#x) after the race, done", m);
            if (state != AUTO_RESULTS) results();
            report(AUTO_LOBBY); role = -1;
        }
        return;
    }
    if (leaving) {                                        /* out of the last race's game, to the main menu */
        if (m == MENU_MAIN) {
            leaving = 0; rt_log("auto: out of the last game");
            if (role == 3) { role = -1; report(AUTO_OFF); }
            /* the game list shows a game until its host has left it: a client quick out of the
             * last race could join that one instead of the host's new game */
            if (role == 2) hold_until = t + 4000;
            return;
        }
        if (m == MENU_SUMMARY) { if (focus_on(m, ITEM_CONTINUE)) tap("RETURN"); return; }
        if (m == MENU_LOBBY) { if (focus_on(m, ITEM_QUIT) && t - stage_since > 1500) { tap("RETURN"); stage_since = t; } return; }
        if (!m && name_prompt) { if (t - stage_since > 600) { tap("RETURN"); stage_since = t; } return; }
        if (t - stage_since > 1500) { tap("ESCAPE"); stage_since = t; }   /* Connect, a dialog, anything else: back */
        return;
    }
    if (t < hold_until) return;
    if (m == MENU_SETUP) { tap("ESCAPE"); return; }      /* someone opened Game Setup: back out */
    if (m == MENU_MAIN) {
        if (!applied) { apply_race(role == 1); applied = 1; return; }
        if (focus_on(m, ITEM_CONNECT)) { name_prompt = 0; tap("RETURN"); }
        return;
    }
    if (!m && name_prompt && last_out == MENU_MAIN) {      /* the name prompt: the name is in, Enter */
        if (t - stage_since > 600) { tap("RETURN"); stage_since = t; }
        return;
    }
    if (m == MENU_CONNECT) {
        name_prompt = 0;
        if (picker) {                                     /* join game's list is up (picker() as it opened) */
            if (t - stage_since > 1500) { rt_log("auto: the game list: the first game"); input_click_async(505, 113); stage_since = t; key_next = t + 1500; }
            return;
        }
        WR8(S_PLAYERS, 1);
        if (focus_on(m, role == 1 ? ITEM_CREATE : ITEM_JOIN)) { tap("RETURN"); stage_since = t; }
        return;
    }
    if (m == MENU_LOBBY) {
        picker = 0;
        if (catchup_off && RD8(S_CATCHUP)) { WR8(S_CATCHUP, 0); rt_log("auto: catch-up off again in the lobby"); }
        if (!lobby_since) { lobby_since = t; report(role == 1 ? AUTO_CREATED : AUTO_JOINED); }
        if (role == 2) {
            if (pressed_race) return;
            if (focus_on(m, ITEM_RACE)) { tap("RETURN"); pressed_race = 1; report(AUTO_READY); }
            return;
        }
        if (go_after > 0 && !go_players && t - lobby_since > go_after) { go_players = seats; rt_log("auto: go (RT_AUTO_GO)"); }
        if (!go_players) return;
        if (focus_on(m, ITEM_RACE) && t - stage_since > 2000) { tap("RETURN"); stage_since = t; }   /* again every 2 s, until the race starts */
        return;
    }
}

/* the race is on: the lobby gave -3 */
static void race_watch(void) {
    if (role <= 0) return;
    if (!raced && last_out == MENU_LOBBY && last_next == 0xfffffffdu) { raced = 1; raced_at = now_ms(); logged = 0; report(AUTO_RACING); }
    if (raced && !logged && now_ms() - raced_at > 3000) {         /* the race is loaded: what it got */
        logged = 1;
        char cars[160]; int k = 0;
        for (uint32_t i = 0; i < 8; i++) {
            uint32_t p = RD32(0x511b48u + 4 * i);
            if (!p || p >= GUEST_SIZE - 0x1000) continue;
            uint32_t code = RD32(p + 0x1dc); char cc[5]; memcpy(cc, &code, 4); cc[4] = 0;
            for (int j = 0; j < 4; j++) if (cc[j] < 33 || cc[j] > 126) cc[j] = '?';
            k += snprintf(cars + k, sizeof cars - (size_t)k, " %u:%s", i, cc);
        }
        rt_log("auto: racing: track %u laps %u backward %u mirrored %u catch-up %u, cars%s", RD32(0x51221cu), RD32(0x5121fcu), RD32(0x512228u), RD32(0x51222cu), RD32(0x512210u), cars);
    }
    if (raced && state == AUTO_RACING) {                           /* a player finished: the results so far */
        int f = finished_players();
        if (f > 0 && f != results_finished) { results_finished = f; results(); }
    }
    static double fin_at = -1;                                     /* RT_AUTO_FINISH=s (testing): the cars "finish" then */
    if (fin_at < 0) fin_at = getenv("RT_AUTO_FINISH") ? atof(getenv("RT_AUTO_FINISH")) * 1000 : 0;
    static double finished;                                       /* the race it was done for (raced_at) */
    if (raced && fin_at > 0 && finished != raced_at && now_ms() - raced_at > fin_at) {
        finished = raced_at;
        uint32_t laps = RD32(0x5121fcu), clock = RD32(0x540f48u);
        for (uint32_t i = 0; i < 8; i++) {
            uint32_t p = RD32(0x511b48u + 4 * i);
            if (!p || p >= GUEST_SIZE - 0x1000) continue;
            extern int net_player_ghost(int slot); if (net_player_ghost((int)i)) continue;      /* (who left doesn't get there) */
            for (uint32_t l = 0; l < laps; l++) WR32(p + 0x238 + 4 * l, 64 * 60 + 64 * i + l * 7);
            WR32(p + 0x230, laps); WR32(p + 0x1f8, laps); WR32(p + 0x224, clock); WR32(p + 0x280, 2);
        }
        rt_log("auto: test: every car finished (clock %u)", clock);
    }
}

static void do_stop(void) { if (role > 0) rt_log("auto: stopped"); role = -1; report(AUTO_OFF); }

/* The page's calls come on the browser's thread; each becomes a command, carried out on the
 * game's thread (autopilot_frame) in order. */
enum { CMD_START = 1, CMD_GO, CMD_LEAVE, CMD_STOP };
typedef struct { int kind, r, n, run; char race[256]; } AutoCmd;
#define NCMD 8
static AutoCmd cmds[NCMD];
static unsigned cmd_in, cmd_out;
static pthread_mutex_t cmd_mu = PTHREAD_MUTEX_INITIALIZER;
static void cmd_put(int kind, int r, int n, const char *race, int rn) {
    pthread_mutex_lock(&cmd_mu);
    if (cmd_in - cmd_out < NCMD) {
        AutoCmd *c = &cmds[cmd_in++ % NCMD];
        c->kind = kind; c->r = r; c->n = n; c->run = rn; snprintf(c->race, sizeof c->race, "%s", race ? race : "");
    } else rt_log("auto: too many commands, one dropped");
    pthread_mutex_unlock(&cmd_mu);
}
static void cmd_run(void) {
    for (;;) {
        AutoCmd c;
        pthread_mutex_lock(&cmd_mu);
        int any = cmd_out != cmd_in;
        if (any) c = cmds[cmd_out++ % NCMD];
        pthread_mutex_unlock(&cmd_mu);
        if (!any) return;
        if (c.kind == CMD_START) begin(c.r, c.n, c.race, c.run);
        else if (c.kind == CMD_GO && role == 1) go_players = c.n < 2 ? 2 : c.n;
        else if (c.kind == CMD_LEAVE) {                            /* not in the next race: out of the last one's game */
            if (menu_up() != MENU_MAIN) { role = 3; leaving = 1; raced = 0; last_out = last_next = 0; stage_since = now_ms(); rt_log("auto: leaving the last race's game"); }
            else role = -1;
        }
        else if (c.kind == CMD_STOP) do_stop();
    }
}
#ifdef __EMSCRIPTEN__
#define EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define EXPORT
#endif
EXPORT void rt_auto_start(int r, int n, const char *race, int rn) { cmd_put(CMD_START, r, n, race, rn); }
EXPORT void rt_auto_go(int players) { cmd_put(CMD_GO, 0, players, NULL, 0); }
EXPORT void rt_auto_leave(void) { cmd_put(CMD_LEAVE, 0, 0, NULL, 0); }
EXPORT void rt_auto_stop(void) { cmd_put(CMD_STOP, 0, 0, NULL, 0); }
/* for the page's perf log (main.js startPerfLog): a race (or a replay) is on, i.e. the game is past
 * its first menu and none is up. Its picture is as big as the menus', so the size doesn't tell. */
EXPORT int rt_in_race(void) { return menus_seen && depth == 0; }

/* The walk runs on a thread of its own, every 50 ms: the menus don't present a frame each time
 * round (the lobby and the game list sit still until something changes), and the walk only
 * reads the menus and settings and presses keys. */
static void tick(void) {
    key_tick();
    cmd_run();
    static uint32_t last_menu = 1;
    uint32_t m = menu_up();
    if (m != last_menu) { rt_log("auto: menu %#x (focus %d)", m, m ? focus(m) : 0); last_menu = m; }
    if (!role) {                                                     /* natively: RT_AUTO */
        const char *e = getenv("RT_AUTO");
        role = -1;
        if (e && (!strcmp(e, "host") || !strcmp(e, "client"))) {
            if (getenv("RT_AUTO_GO")) go_after = atof(getenv("RT_AUTO_GO"));
            begin(!strcmp(e, "host") ? 1 : 2, getenv("RT_AUTO_SEATS") ? atoi(getenv("RT_AUTO_SEATS")) : 2, getenv("RT_AUTO_RACE"), 1);
        }
    }
    {   /* RT_AUTO_AGAIN=s (testing): s seconds after the race summary, the next race, as the page would start it */
        static double again = -1, at; static int again_role; static char again_race[256];
        if (again < 0) { again = getenv("RT_AUTO_AGAIN") ? atof(getenv("RT_AUTO_AGAIN")) * 1000 : 0; }
        if (again > 0 && state == AUTO_RESULTS && role > 0 && !at) { at = now_ms() + again; again_role = role; snprintf(again_race, sizeof again_race, "%s", race_spec); }
        if (at && now_ms() > at) { at = 0; again = 0; rt_log("auto: test: the next race"); begin(again_role, seats, again_race, run + 1); }
    }
    if (role <= 0) return;
    race_watch();
    step();
}
static void *walk_main(void *unused) {
    (void)unused;
    for (;;) { tick(); struct timespec ts = { 0, 50 * 1000000L }; nanosleep(&ts, NULL); }
    return NULL;
}
/* every presented frame (game_frame, on the game's thread): the menu hook, once the table is in */
void autopilot_frame(void) {
    static int started;
    hook_menus();
    if (menu_thunk && !started) { started = 1; pthread_t t; if (!pthread_create(&t, NULL, walk_main, NULL)) pthread_detach(t); }
}
