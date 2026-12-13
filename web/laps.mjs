// Lap records for the start page: the best lap per player on every track, each direction.
//
// The game page reports each lap the player finishes (POST /__lap, see reportLap() in main.js;
// the runtime reads the lap off the game, runtime/game.c). Every lap is appended to
// build/laps/laps-YYYY-MM.jsonl; GET /__laps gives the boards: per track and direction, each
// player's best lap, fastest first, under the player's current name. Times are in the game's
// own 1/64 s ticks.
//
// Players (players.mjs): a lap comes with the page's player key, and is stored with the
// player's public id (p) and the name it had then. Laps from before player keys have only a
// name: they count for the player who took that name (players.mjs 'legacy'), else they stay
// one row per (folded) name until someone does. A lap without a key (a page from before keys,
// still open) is taken only for a name no player has.
// Replays (replays.mjs): each lap carries its race's id (race, made by the page); when the
// game's replay of that race comes in, the boards link it on that race's laps (rp, lap, laps).
// Two kinds of boards: the standard ones, and "catch-up & mods" (key "track:dir:x") for laps
// driven with catch-up on (split screen and network races, Game Setup; the runtime flags them,
// runtime/game.c) or with mods (the page flags them). Those are labelled on the board. Pages from
// before the catch-up flag (no v) send online laps as plain ones: a lap from a racer who is in a
// race in a room right now (racing(), serve.mjs) counts as catch-up then; every online race had
// it until then. Laps from before it were sorted out by tools/catchup-laps.mjs. The page sends
// the laps, so a determined cheat can post anything: the checks below only keep out nonsense.
// A replay played in the game isn't a race: builds before 2026-11-19 sent its laps as the
// watcher's (runtime/game.c now doesn't). A race whose every lap is, to the tick, the same lap of
// an earlier race (same track, settings and car) is such a replay, and doesn't count (copies).
// Each lap also keeps the start of the game exe's sha256 (x): laps from Verok's patch (nfs2se.exe,
// docs/verok-plan.md) stay on the same boards, but can be told apart if that ever turns out to matter.
// Filters (as on NFS3 Web's Open board): the standard boards can hide the laps driven with instant
// steering or on a mirrored track, or show only those (GET /__laps?hide=bits of HIDE&only=bits of
// HIDE): each player's best lap of the ones left. NFS II SE has no driving assists, car tuning or
// smarter automatic to tell apart, so there is no Stock board: the standard boards are NFS3's Open.
import { appendFileSync, mkdirSync, readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { badName, cleanName, clientIp, notOurPage } from './relay.mjs';
import { foldName, TOKEN } from './players.mjs';

export const FLAG = { backward: 1, mirrored: 2, instant: 16, catchUp: 32, mods: 64 };   // NFS II SE has no night or weather (4, 8 in NFS3 Web)
const APART = FLAG.catchUp | FLAG.mods;   // laps on the catch-up & mods boards
const boardKey = (r) => `${r.track}:${r.f & FLAG.backward ? 'b' : 'f'}${r.f & APART ? ':x' : ''}`;
const TOP = 20;
export const HIDE = { instant: 8, mirrored: 32 };   // what the standard boards can hide (NFS3 Web's bits)
const HIDE_ALL = HIDE.instant | HIDE.mirrored;
const kindOf = (r) => (r.f & FLAG.instant ? HIDE.instant : 0) | (r.f & FLAG.mirrored ? HIDE.mirrored : 0);
const MIN_TICKS = 64 * 20, MAX_TICKS = 64 * 60 * 20;   // 20 s .. 20 min a lap

export function createLaps(dir, players) {
  mkdirSync(dir, { recursive: true });
  const laps = [];                    // every lap, oldest first
  const legacy = new Map();           // folded name -> laps from before player keys under it
  const races = new Map();            // race id -> its laps
  const sameLap = new Map();          // "track:f:car:lap:ticks" -> the races with that lap
  const copies = new Map();           // race id -> the earlier race it is a replay of
  const api = { hasReplay: () => false,      // replays.mjs: is there a replay of this race?
    racing: () => false };                  // serve.mjs: is a racer with this name in a race in a room?
  let cache = null, cacheFor = '', json = null, kinds = null;
  const hidden = new Map();           // "hide:only" bits -> those standard boards, and their JSON

  const lapKey = (r) => `${r.track}:${r.f & 3}:${r.car}:${r.lap}:${r.ticks}`;
  // the earlier race whose laps a race's laps all are (a replay of it), or null
  function copyOf(id) {
    const own = races.get(id), first = own[0];
    for (const q of sameLap.get(lapKey(first)) || []) {
      const qs = races.get(q);
      if (q === id || qs[0].t >= first.t) continue;
      const at = new Map(qs.map((r) => [r.lap, r.ticks]));
      if (own.every((r) => at.get(r.lap) === r.ticks)) return q;   // same track, settings, car: by the key
    }
    return null;
  }
  function keep(r) {
    laps.push(r);
    if (r.race) {
      if (!races.has(r.race)) races.set(r.race, []);
      races.get(r.race).push(r);
      const k = lapKey(r);
      if (!sameLap.has(k)) sameLap.set(k, []);
      sameLap.get(k).push(r.race);
      const q = copyOf(r.race);
      if (q) copies.set(r.race, q); else copies.delete(r.race);
    }
    if (!r.p) { const f = foldName(r.n); legacy.set(f, (legacy.get(f) || 0) + 1); }
  }
  for (const f of readdirSync(dir).filter((f) => /^laps-.*\.jsonl$/.test(f)).sort()) {
    for (const line of readFileSync(join(dir, f), 'utf8').split('\n')) {
      if (!line) continue;
      try { keep(JSON.parse(line)); } catch {}
    }
  }
  players.legacyLaps = (f) => legacy.has(f);

  // whose a lap is now: a player's id, or "n:<folded name>" for old laps nobody has taken
  // (null: its player was deleted)
  function owner(r) {
    if (r.p) return players.resolve(r.p);
    const f = foldName(r.n), lo = players.legacyOwner(f);
    return lo === undefined ? 'n:' + f : lo;
  }
  const hasRp = (r) => !!r.race && api.hasReplay(r.race);
  // the same time again: the lap with a replay
  const better = (r, had) => !had || r.ticks < had.r.ticks || (r.ticks === had.r.ticks && hasRp(r) && !hasRp(had.r));
  // "track:f|b[:x]" -> Map(owner -> best lap); and for the standard boards, each owner's best of
  // each kind (kinds: "track:f|b" -> Map(owner -> [best of kind 0..63], kindOf))
  function boards() {
    const stamp = `${laps.length}:${players.version}`;
    if (cache && cacheFor === stamp) return cache;
    const b = new Map(), k = new Map();
    for (const r of laps) {
      if (r.race && copies.has(r.race)) continue;
      const o = owner(r); if (!o) continue;
      const key = boardKey(r);
      if (!b.has(key)) b.set(key, new Map());
      const m = b.get(key);
      if (better(r, m.get(o))) m.set(o, { o, r });
      if (r.f & APART) continue;
      if (!k.has(key)) k.set(key, new Map());
      const km = k.get(key), c = kindOf(r);
      if (!km.has(o)) km.set(o, []);
      const best = km.get(o);
      if (better(r, best[c])) best[c] = { o, r };
    }
    cacheFor = stamp; cache = b; kinds = k; json = null; hidden.clear();
    return b;
  }
  // the standard boards without the laps of these kinds (HIDE bits), and with only the laps of
  // those: "track:f|b" -> Map(owner -> best)
  function openWithout(hide, only = 0) {
    boards();
    const hk = `${hide}:${only}`;
    if (hidden.has(hk)) return hidden.get(hk).b;
    const b = new Map();
    for (const [key, km] of kinds) {
      const m = new Map();
      for (const [o, best] of km) {
        let pick = null;
        for (let c = 0; c < best.length; c++) if (best[c] && !(c & hide) && (c & only) === only && better(best[c].r, pick)) pick = best[c];
        if (pick) m.set(o, pick);
      }
      if (m.size) b.set(key, m);
    }
    hidden.set(hk, { b, json: null });
    return b;
  }
  const row = ({ o, r }) => ({ ...(o.startsWith('n:') ? {} : { p: o }), n: o.startsWith('n:') ? r.n : players.nameOf(o) || r.n, car: r.car, ticks: r.ticks, f: r.f, t: r.t,
    ...(r.race && api.hasReplay(r.race) ? { rp: r.race, lap: r.lap, laps: r.laps } : {}) });
  const top = (m) => [...m.values()].sort((x, y) => x.r.ticks - y.r.ticks || x.r.t - y.r.t).slice(0, TOP).map(row);
  // all boards (standard, catch-up & mods ":x"); with hide or only, just those standard boards
  function boardsJson(hide = 0, only = 0) {
    const b = boards();
    if (hide || only) {
      openWithout(hide, only);
      const h = hidden.get(`${hide}:${only}`);
      if (!h.json) { const out = {}; for (const [key, m] of h.b) out[key] = top(m); h.json = JSON.stringify({ boards: out, hide, only }); }
      return h.json;
    }
    if (json) return json;
    const out = {};
    for (const [key, m] of b) out[key] = top(m);
    json = JSON.stringify({ boards: out });
    return json;
  }

  const recent = new Map();           // ip -> [count, 10-minute window]
  function handlePost(req, res) {
    if (notOurPage(req)) { res.writeHead(403).end(); req.resume(); return; }
    let body = '';
    req.setEncoding('utf8');
    req.on('data', (d) => { body += d; if (body.length > 1024) req.destroy(); });
    req.on('end', () => {
      const ip = clientIp(req), win = Math.floor(Date.now() / 600e3), c = recent.get(ip);
      if (c && c[1] === win && c[0] >= 40) { res.writeHead(429).end(); return; }
      if (recent.size > 10000) recent.clear();
      recent.set(ip, [c && c[1] === win ? c[0] + 1 : 1, win]);
      let m; try { m = JSON.parse(body); } catch { res.writeHead(400).end(); return; }
      const int = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
      let n = cleanName(m?.n);
      if (!n || badName(n) || !int(m.track, 0, 63) || !int(m.f, 0, 127) || !int(m.lap, 1, 8) || !int(m.laps, 1, 99) || m.lap > m.laps
          || !int(m.ticks, MIN_TICKS, MAX_TICKS) || typeof m.car !== 'string' || !/^[a-z0-9]{1,4}$/.test(m.car)) { res.writeHead(400).end(); return; }
      const send = (code, o) => { res.writeHead(code, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' }); res.end(JSON.stringify(o)); };
      let p = null, taken = null;
      if (TOKEN.test(m.k || '')) {
        // another player's name doesn't lose the lap: it counts under this player's own name
        // (a new player gets a free PlayerNNNN, players.mjs use), and the page says so
        const u = players.use(m.k, n, ip, { fallback: true });
        if (u.error) { send(u.error === 'busy' ? 429 : 409, { error: u.error }); return; }
        if (u.taken) taken = u.taken;
        else if (foldName(u.pl.n) !== foldName(n) && players.nameState(n, u.pl.p).state === 'taken') taken = n;
        p = u.pl.p; n = u.pl.n;
        players.session(u.pl, m.s);
      } else if (players.nameState(n).state === 'taken') { send(409, { error: 'taken' }); return; }
      if (!m.v && api.racing(n)) m.f |= FLAG.catchUp;      // an older page, in an online race
      const race = typeof m.race === 'string' && /^[a-z0-9]{8,16}$/.test(m.race) ? m.race : null;
      const r = { t: Date.now(), n, ...(p ? { p } : {}), ...(race ? { race } : {}), track: m.track, f: m.f, car: m.car, ticks: m.ticks, lap: m.lap, laps: m.laps, b: String(m.b || '').slice(0, 24), ...(/^[0-9a-f]{8}$/.test(m.x || '') ? { x: m.x } : {}) };
      const o = owner(r), had = o && boards().get(boardKey(r))?.get(o);
      try { appendFileSync(join(dir, `laps-${new Date().toISOString().slice(0, 7)}.jsonl`), JSON.stringify(r) + '\n'); } catch (e) { console.log('[laps] write failed:', e.message); }
      keep(r);
      const copy = race && copies.get(race);
      if (copy) console.log(`[laps] ${n}: race ${race} is a replay of race ${copy} (lap ${r.lap}), not counted`);
      send(200, { best: !copy && (!had || r.ticks < had.r.ticks), ...(r.f & APART ? { apart: true } : {}), ...(p ? { p, n } : {}), ...(taken ? { taken } : {}) });
    });
  }

  function handleGet(req, res) {
    const q = new URL(req.url, 'http://x').searchParams, bits = (k) => (Number(q.get(k)) | 0) & HIDE_ALL;
    const hide = bits('hide'), only = bits('only') & ~hide;
    const body = boardsJson(hide, only);
    res.writeHead(200, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store', 'Cross-Origin-Resource-Policy': 'same-origin' });
    res.end(body);
  }
  // for the stats page and tools/players.mjs: a player's laps (their own and the old ones they took)
  const lapsOf = (p) => laps.filter((r) => owner(r) === p);
  // replays.mjs: a race's laps, and the races whose laps are someone's best on a board (their
  // replays are kept, the others go)
  const lapsOfRace = (id) => races.get(id) || [];
  function bestRaces() {
    const out = new Set();
    for (const m of boards().values()) for (const { r } of m.values()) if (r.race) out.add(r.race);
    for (const km of kinds.values()) for (const best of km.values()) for (const x of best) if (x?.r.race) out.add(x.r.race);   // the filters
    return out;
  }
  const changed = () => { json = null; cache = null; };     // a replay came or went
  return Object.assign(api, { handlePost, handleGet, lapsOf, owner, lapsOfRace, bestRaces, changed });
}
