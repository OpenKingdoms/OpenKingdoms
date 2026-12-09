#!/usr/bin/env node
/* Which replays web/shell.html prunes from browser storage, and how it
   writes the whole profile out and reads one back in. Reads the page's
   own functions out of it, and its limits out of both the page and
   include/tak_replay.h, so the two cannot drift apart. No browser
   needed. */
'use strict';
const fs = require('fs');
const path = require('path');
const assert = require('assert');

const root = path.join(__dirname, '..');
const text = fs.readFileSync(path.join(root, 'web', 'shell.html'), 'utf8');
const header = fs.readFileSync(path.join(root, 'include', 'tak_replay.h'), 'utf8');

function block(src, start, name) {
  if (start < 0) throw new Error('no ' + name + ' in the page');
  let depth = 0;
  for (let j = src.indexOf('{', start); j < src.length; j++) {
    if (src[j] === '{') depth++;
    else if (src[j] === '}' && --depth === 0) return src.slice(start, j + 1);
  }
  throw new Error('no end to ' + name);
}

let failed = 0;
const pending = [];
function check(what, fn) { pending.push([what, fn]); }

/* The C limit as bytes: "(48u * 1024u * 1024u)" or "30". */
function cLimit(name) {
  const m = header.match(new RegExp('#define\\s+' + name + '\\s+(.+)'));
  if (!m) throw new Error('no ' + name + ' in tak_replay.h');
  return Function('return ' + m[1].replace(/\/\*.*$/, '').replace(/u/g, '') + ';')();
}
function pageVar(name) {
  const m = text.match(new RegExp('var\\s+' + name + '\\s*=\\s*([^;]+);'));
  if (!m) throw new Error('no ' + name + ' in the page');
  return Function('return ' + m[1] + ';')();
}

let prune = null;
check('the page has replaysToPrune', () => {
  const src = block(text, text.indexOf('function replaysToPrune('), 'replaysToPrune');
  prune = new Function(src + '\nreturn replaysToPrune;')();
});

check('the page keeps to the engine\'s own limits', () => {
  assert.strictEqual(pageVar('REPLAY_KEEP'), cLimit('TAK_REPLAY_KEEP'));
  assert.strictEqual(pageVar('REPLAY_BUDGET'), cLimit('TAK_REPLAY_BUDGET_BYTES'));
  assert.strictEqual(pageVar('REPLAY_MAX_BYTES'), cLimit('TAK_REPLAY_MAX_BYTES'));
});

function rep(name, at, size) { return { name: name + '.okreplay', at: at, size: size || 100 }; }

check('the newest replays stay and the oldest go', () => {
  const items = [];
  for (let i = 0; i < 35; i++) items.push(rep('r' + i, 1000 + i));
  const gone = prune(items, 30, 1e9, 16 * 1024 * 1024).sort();
  assert.deepStrictEqual(gone, ['r0', 'r1', 'r2', 'r3', 'r4'].map((n) => n + '.okreplay').sort());
});

check('a saved game is never pruned', () => {
  const items = [{ name: 'campaign.oksave', at: 1, size: 5e8 }];
  for (let i = 0; i < 40; i++) items.push(rep('r' + i, 1000 + i));
  const gone = prune(items, 30, 1e9, 16 * 1024 * 1024);
  assert.ok(gone.indexOf('campaign.oksave') < 0);
  assert.strictEqual(gone.length, 10);
});

check('the byte budget prunes from the oldest', () => {
  const items = [rep('a', 1, 400), rep('b', 2, 400), rep('c', 3, 400), rep('d', 4, 50)];
  assert.deepStrictEqual(prune(items, 30, 800, 16 * 1024 * 1024).sort(), ['a.okreplay', 'b.okreplay']);
});

check('a replay past the size guard is pruned whatever its age', () => {
  const items = [rep('huge', 9999, 17 * 1024 * 1024), rep('ok', 1, 100)];
  assert.deepStrictEqual(prune(items, 30, 64 * 1024 * 1024, pageVar('REPLAY_MAX_BYTES')), ['huge.okreplay']);
});

/* Every inline script compiles: a brace lost in an edit stops the whole
   page, and a test that lifts single functions out never sees it. Given
   a built page, which the build minifies, that one is checked too. */
function compiles(html) {
  const scripts = [...html.matchAll(/<script(?: [^>]*)?>([\s\S]*?)<\/script>/g)].map((m) => m[1])
    .filter((src) => src.trim());
  assert.ok(scripts.length >= 2);
  for (const src of scripts) new Function(src);
}
check('the page\'s own scripts compile', () => compiles(text));
if (process.argv[2]) {
  check('the built page\'s scripts compile', () => compiles(fs.readFileSync(process.argv[2], 'utf8')));
  /* The minifier once turned an escaped NUL in a pattern into the byte
     itself, which the browser reads as a character that breaks the
     pattern, and the whole script with it. */
  check('the built page carries no raw control characters', () => {
    const b = fs.readFileSync(process.argv[2]);
    const at = b.findIndex((c) => c < 0x20 && c !== 9 && c !== 10 && c !== 13);
    assert.strictEqual(at, -1, 'a control byte at ' + at + ': ' + JSON.stringify(b.slice(Math.max(0, at - 30), at + 10).toString()));
  });
}

/* ── the whole profile, out and in ── */

const M = require(path.join(root, 'web', 'mods.js'));
let P = null;
check('the page has the profile functions', () => {
  const fns = ['crc32', 'zipStore', 'optionLines', 'optionKey', 'isLocal', 'controlChars', 'profileOptionsOut',
               'profileOptionsIn', 'profilePlan', 'profileQuestion', 'freeName', 'plural'];
  const vars = ['PROFILE_MARK', 'PROFILE_HEAD', 'PROFILE_LOCAL', 'PROFILE_SAVE', 'PROFILE_ENTRY_MAX', 'SAVE_FILE'];
  const src = vars.map((v) => {
    const m = text.match(new RegExp('var\\s+' + v + '\\s*=\\s*([^;]+);'));
    if (!m) throw new Error('no ' + v + ' in the page');
    return 'var ' + v + ' = ' + m[1] + ';';
  }).concat(fns.map((f) => block(text, text.indexOf('function ' + f + '('), f))).join('\n');
  P = new Function(src + '\nreturn {' + fns.concat(vars).join(',') + '};')();
});

function u8(t) { return new Uint8Array(Buffer.from(t)); }
function entries(names, sizes) {
  return names.map((name, i) => ({ name, size: sizes ? sizes[i] : 10, method: 0 }));
}
const NONE = { count: 0, bytes: 0 };

check('a written profile reads back whole, with true checksums', async () => {
  assert.strictEqual(P.crc32(u8('123456789')), 0xcbf43926);
  const files = [{ name: P.PROFILE_MARK, data: u8(P.PROFILE_HEAD + '\n') },
                 { name: 'options.cfg', data: u8('MusicOn=1\n') },
                 { name: 'saves/Ünïcode game.oksave', data: new Uint8Array(3000).fill(9) }];
  const zip = Buffer.from(P.zipStore(files));
  const list = M.listZip(new Uint8Array(zip));
  assert.deepStrictEqual(list.map((e) => e.name), files.map((f) => f.name));
  for (let i = 0; i < files.length; i++) {
    const got = await M.readEntry(new Uint8Array(zip), list[i]);
    assert.deepStrictEqual(Buffer.from(got), Buffer.from(files[i].data));
    /* The central directory's CRC, which an unzip tool checks. */
    let at = zip.indexOf(Buffer.from([0x50, 0x4b, 1, 2]));
    for (let k = 0; k < i; k++) at = zip.indexOf(Buffer.from([0x50, 0x4b, 1, 2]), at + 4);
    assert.strictEqual(zip.readUInt32LE(at + 16), P.crc32(files[i].data));
  }
});

check('what belongs to this browser never leaves it and is kept on import', () => {
  const ours = 'DeviceToken=abc\nRejoinMatch=XYZ\nMusicOn=0\nGameDirectory=/game\n';
  const out = P.profileOptionsOut('DeviceToken=theirs\nMusicOn=1\nHighWater.Pat.aramon=4\nModSet=x\n');
  assert.strictEqual(out, 'MusicOn=1\nHighWater.Pat.aramon=4\n');
  const merged = P.profileOptionsIn(out + 'devicetoken=sneaked\n', ours);
  assert.ok(/^MusicOn=1$/m.test(merged) && /^HighWater\.Pat\.aramon=4$/m.test(merged));
  assert.ok(/^DeviceToken=abc$/m.test(merged) && /^RejoinMatch=XYZ$/m.test(merged));
  assert.ok(!/sneaked|MusicOn=0/.test(merged));
  /* Read as the game reads it: a padded key is the same key, and a line
     past 255 bytes is not one line. */
  const sly = P.profileOptionsIn(' DeviceToken =padded\nX=' + 'y'.repeat(300) + 'DeviceToken=long\n', '');
  assert.ok(!/padded|long/.test(sly), sly);
});

check('a file that is not a profile is refused before anything is written', () => {
  const why = (names) => P.profilePlan(entries(names), {}, NONE, 30, 1e9).why;
  assert.ok(why(['options.cfg', 'saves/a.oksave']));                       /* no mark */
  assert.ok(why([P.PROFILE_MARK, 'saves/a.oksave']));                      /* no settings */
  assert.ok(why([P.PROFILE_MARK, 'options.cfg', 'Mods/evil.hpi']));        /* foreign */
  assert.ok(why([P.PROFILE_MARK, P.PROFILE_MARK, 'options.cfg']));
  assert.ok(P.profilePlan([{ name: P.PROFILE_MARK, size: 9, method: 0 }, { name: 'options.cfg', size: 9, method: 0 },
    { name: 'saves/huge.oksave', size: P.PROFILE_ENTRY_MAX + 1, method: 0 }], {}, NONE, 30, 1e9).why);
  /* Export stores, so a packed entry is someone else's zip. */
  assert.ok(P.profilePlan([{ name: P.PROFILE_MARK, size: 9, method: 0 }, { name: 'options.cfg', size: 9, method: 8 }],
    {}, NONE, 30, 1e9).why);
  /* A save no game could open stays out and the rest come in. */
  const odd = P.profilePlan(entries([P.PROFILE_MARK, 'options.cfg', 'saves/../x.oksave',
    'saves/sub/x.oksave', 'saves/bell\u0007.oksave', 'saves/ok.oksave']), {}, NONE, 30, 1e9);
  assert.ok(!odd.why);
  assert.strictEqual(odd.odd, 3);
  assert.deepStrictEqual(odd.saves.map((x) => x.to), ['ok.oksave']);
  /* Re-zipped by hand, in a folder, with a Mac's leftovers. */
  const plan = P.profilePlan(entries(['p/', 'p/' + P.PROFILE_MARK, 'p/options.cfg', 'p/saves/',
    'p/saves/a.oksave', '__MACOSX/p/._a', 'p/.DS_Store']), {}, NONE, 30, 1e9);
  assert.ok(!plan.why, plan.why);
  assert.deepStrictEqual(plan.saves.map((x) => x.to), ['a.oksave']);
});

check('an import only adds saved games, and says so', () => {
  const have = { 'keep.oksave': 50, 'same.oksave': 10, 'clash.oksave': 99 };
  const plan = P.profilePlan(entries([P.PROFILE_MARK, 'options.cfg', 'keys.cfg', 'saves/same.oksave',
    'saves/clash.oksave', 'saves/new.oksave']), have, NONE, 30, 1e9);
  assert.strictEqual(plan.same, 1);
  assert.deepStrictEqual(plan.saves.map((x) => x.to).sort(), ['clash (2).oksave', 'new.oksave']);
  assert.ok(plan.keys);
  const q = P.profileQuestion(plan);
  assert.ok(/Settings, keys and campaign progress/.test(q) && /2 saved games join yours/.test(q), q);
  assert.ok(/none removed/.test(q) && /reloads/.test(q));
  assert.ok(q.length < 170, 'the game\'s box holds four lines: ' + q.length);
});

check('only the replays that fit beside the ones here come in, newest first', () => {
  const names = [P.PROFILE_MARK, 'options.cfg'];
  for (let i = 10; i < 15; i++) names.push('saves/202612' + i + '-000000.okreplay');
  const plan = P.profilePlan(entries(names), {}, { count: 27, bytes: 0 }, 30, 1e9);
  assert.deepStrictEqual(plan.replays.map((x) => x.to.slice(0, 8)), ['20261214', '20261213', '20261212']);
  assert.strictEqual(plan.leftOut, 2);
  assert.ok(/2 files stay out/.test(P.profileQuestion(plan)));
  assert.ok(/1 saved game joins yours/.test(P.profileQuestion({ saves: [1], replays: [], leftOut: 0 })));
  const most = P.profileQuestion({ saves: new Array(999), replays: new Array(30), leftOut: 999, odd: 9 });
  assert.ok(most.length < 190, 'the game\'s box holds four lines: ' + most.length);
  const byBytes = P.profilePlan(entries(names, [1, 1, 400, 400, 400, 400, 400]), {}, NONE, 30, 900);
  assert.strictEqual(byBytes.replays.length, 2);
});

(async () => {
  for (const [what, fn] of pending) {
    try { await fn(); console.log('ok   ' + what); }
    catch (e) { failed++; console.log('FAIL ' + what + '\n     ' + e.message); }
  }
  console.log(failed ? failed + ' failed' : 'the page prunes replays and carries profiles as the engine does');
  process.exit(failed ? 1 : 0);
})();
