#!/usr/bin/env node
// Packs a game folder for static hosting (Cloudflare R2 or any CDN with CORS):
//   node tools/pack-game.mjs game [build/r2] [--from build/r2/<old id>]
// Writes <out>/<id>/index.json plus chunk-NNN.gz files. Each chunk is a gzip of several
// whole game files back to back, about 32 MB before compression, so a broken download
// resumes per chunk. <id> is a content hash: a changed game folder gets a new folder, and
// every file can be cached forever. Upload the <id> folder as is, without a Content-Encoding
// header (the page unpacks the gzip itself), then point web/game-source.json at it.
// --from OLD_PACK adds an update from that earlier pack: up-<old id>-NNN.gz chunks with only the
// files that changed or are new, listed in index.json "updates". A browser that has the old pack
// downloads just those (web/main.js importPack) and keeps its saves and settings. The player's own
// files (settings, saves, the track copies) are never in an update.
import { createHash } from 'node:crypto';
import { createReadStream, mkdirSync, readdirSync, readFileSync, renameSync, statSync, writeFileSync, createWriteStream } from 'node:fs';
import { join, resolve } from 'node:path';
import { createGunzip, createGzip } from 'node:zlib';
import { pipeline } from 'node:stream/promises';
import { PassThrough } from 'node:stream';

const args = process.argv.slice(2), at = args.indexOf('--from');
const from = at >= 0 ? resolve(args.splice(at, 2)[1] || '') : null;
const [src, outArg = 'build/r2'] = args;
if (!src || (at >= 0 && !from)) { console.error('usage: node tools/pack-game.mjs GAME_DIR [OUT_DIR] [--from OLD_PACK_DIR]'); process.exit(1); }
const gameDir = resolve(src), out = resolve(outArg);
const CHUNK = 32 << 20;
const junk = (n) => n.startsWith('._') || n === '.DS_Store' || n === 'Thumbs.db';

function list(dir, pre = '') {
  return readdirSync(dir, { withFileTypes: true }).sort((a, b) => (a.name < b.name ? -1 : 1)).flatMap((e) => {
    if (junk(e.name)) return [];
    const p = join(dir, e.name), st = statSync(p);
    return st.isDirectory() ? list(p, pre + e.name + '/') : st.isFile() ? [[pre + e.name, st.size]] : [];
  });
}
const files = list(gameDir);
// empty folders (gamedata/tmptrk, where the game copies the current track) are kept too
const emptyDirs = (function walk(dir, pre = '') {
  const es = readdirSync(dir, { withFileTypes: true }).filter((e) => !junk(e.name));
  if (pre && !es.length) return [pre.slice(0, -1)];
  return es.filter((e) => statSync(join(dir, e.name)).isDirectory()).flatMap((e) => walk(join(dir, e.name), pre + e.name + '/'));
})(gameDir);
// Verok's patch v1.0.5 with SilentPatch (tools/verok-patch.py): the web build is recompiled from its nfs2se.exe
const exe = files.find(([p]) => p.toLowerCase() === 'nfs2se.exe');
if (!exe || !files.some(([p]) => p.toLowerCase() === 'nfs2se.p')) { console.error(`${gameDir} has no nfs2se.exe and nfs2se.p (run tools/verok-patch.py on it first)`); process.exit(1); }

// group whole files into chunks of about CHUNK bytes
const chunks = [];
for (const [path, size] of files) {
  let c = chunks.at(-1);
  if (!c || (c.raw >= CHUNK)) chunks.push(c = { files: [], raw: 0 });
  c.files.push([path, size]); c.raw += size;
}

const tmp = join(out, '.tmp');
mkdirSync(tmp, { recursive: true });
const all = createHash('sha256');
let exeSha = '', done = 0;
const sums = new Map();                 // path -> sha256, for --from
const total = files.reduce((s, f) => s + f[1], 0);
for (let i = 0; i < chunks.length; i++) {
  const c = chunks[i], name = `chunk-${String(i).padStart(3, '0')}.gz`;
  const raw = new PassThrough(), gz = createGzip({ level: 9 }), dst = createWriteStream(join(tmp, name));
  const writing = pipeline(raw, gz, dst);
  for (const [path, size] of c.files) {
    const h = createHash('sha256');
    all.update(`${path}\0${size}\0`);
    for await (const b of createReadStream(join(gameDir, path))) {
      h.update(b); all.update(b);
      if (!raw.write(b)) await new Promise((r) => raw.once('drain', r));
    }
    sums.set(path, h.digest('hex'));
    if (path === exe[0]) exeSha = sums.get(path);
    done += size;
  }
  raw.end(); await writing;
  c.name = name; c.gz = statSync(join(tmp, name)).size;
  process.stdout.write(`\r${name}: ${(done / 2 ** 20).toFixed(0)} / ${(total / 2 ** 20).toFixed(0)} MB`);
}
for (const d of emptyDirs) all.update(`dir\0${d}\0`);
const id = all.digest('hex').slice(0, 16);
const index = {
  format: 1, id, exe_sha256: exeSha, total, gz: chunks.reduce((s, c) => s + c.gz, 0), dirs: emptyDirs,
  chunks: chunks.map((c) => ({ name: c.name, raw: c.raw, gz: c.gz, files: c.files })),
};
const dest = join(out, id);
let exists = false;
try { statSync(dest); exists = true; } catch {}
const at_ = exists ? dest : tmp;       // an update is added to a pack that is already there

// the update from an earlier pack: its files are hashed straight from its chunks, as players have them
const mine = (p) => /^(fedata\/pc\/(config|save)|gamedata\/tmptrk)\//i.test(p);
if (from) {
  const old = JSON.parse(readFileSync(join(from, 'index.json'), 'utf8'));
  if (old.id === id) { console.error('--from is this same pack'); process.exit(1); }
  const oldSums = new Map();
  for (const c of old.chunks) {
    const files = [...c.files];
    let h = null, left = 0;
    const next = () => { while (!left && files.length) { const [p, size] = files.shift(); h = createHash('sha256'); left = size; if (!size) oldSums.set(p, h.digest('hex')); h.p = p; } };
    next();
    for await (const b of createReadStream(join(from, c.name)).pipe(createGunzip())) {
      for (let o = 0; o < b.length;) {
        const n = Math.min(left, b.length - o);
        h.update(b.subarray(o, o + n)); o += n; left -= n;
        if (!left) { oldSums.set(h.p, h.digest('hex')); next(); }
      }
    }
    if (left || files.length) { console.error(`${from}/${c.name}: shorter than its index says`); process.exit(1); }
  }
  const changed = files.filter(([p]) => !mine(p) && oldSums.get(p) !== sums.get(p));
  const remove = [...oldSums.keys()].filter((p) => !mine(p) && !sums.has(p));
  const ups = [];
  for (const [path, size] of changed) {
    let c = ups.at(-1);
    if (!c || (c.raw >= CHUNK)) ups.push(c = { files: [], raw: 0 });
    c.files.push([path, size]); c.raw += size;
  }
  for (let i = 0; i < ups.length; i++) {
    const c = ups[i];
    c.name = `up-${old.id}-${String(i).padStart(3, '0')}.gz`;
    const raw = new PassThrough(), writing = pipeline(raw, createGzip({ level: 9 }), createWriteStream(join(at_, c.name)));
    for (const [path] of c.files) for await (const b of createReadStream(join(gameDir, path))) if (!raw.write(b)) await new Promise((r) => raw.once('drain', r));
    raw.end(); await writing;
    c.gz = statSync(join(at_, c.name)).size;
  }
  index.updates = { [old.id]: { chunks: ups.map((c) => ({ name: c.name, raw: c.raw, gz: c.gz, files: c.files })), remove } };
  const gz = ups.reduce((s, c) => s + c.gz, 0);
  console.log(`\nupdate from ${old.id}: ${changed.length} files changed or new (${(gz / 2 ** 20).toFixed(1)} MB gzip), ${remove.length} removed`);
  for (const [p] of changed) console.log(`  ${oldSums.has(p) ? 'changed' : 'new    '} ${p}`);
  for (const p of remove) console.log(`  removed ${p}`);
}
writeFileSync(join(at_, 'index.json'), JSON.stringify(index));
if (exists) console.log(`\n${dest} already exists (same content)${from ? ', update added' : ', nothing new'}`);
else { renameSync(tmp, dest); console.log(`\n${files.length} files, ${(total / 2 ** 20).toFixed(0)} MB -> ${chunks.length} chunks, ${(index.gz / 2 ** 20).toFixed(0)} MB gzip`); }
console.log(`pack: ${dest}`);
console.log(`nfs2se.exe sha256 ${exeSha}${(() => { try { const b = JSON.parse(readFileSync(resolve('web/dist/build-info.json'), 'utf8')); return b.exe_sha256 === exeSha ? ' (matches web/dist)' : ' (DOES NOT match web/dist/build-info.json)'; } catch { return ''; } })()}`);
