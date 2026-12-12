#!/usr/bin/env node
/* Checks the community models that ship with the game, models3d/ at the
   top of the repository, the way the engine reads them and with no game
   files. A model fails when the engine would refuse it, when it is far
   from a sane size or off the ground, or when docs/CUSTOM_MODELS.md does
   not credit it. The guards are Stars of Darien's scripts/check-models.py
   in pixels, but for the smallest size, which is stricter here.

     node scripts/check-models.js                  check every shipped model
     node scripts/check-models.js --index FILE     and write the list the site loads
     node scripts/check-models.js some/model.glb   check any file */
'use strict';
const fs = require('fs');
const path = require('path');

const ROOT = path.join(__dirname, '..');
const A = require(path.join(ROOT, 'web', 'atlas.js'));
const G = require(path.join(ROOT, 'web', 'atlas-3d.js'));

const FOLDER = 'models3d';
const CREDITS = 'docs/CUSTOM_MODELS.md';
/* The engine's own limits (tak_gltf.h, model_gltf.c, docs/CUSTOM_MODELS.md). */
const MAX_NODES = 128, MAX_PRIMS = 256, MAX_MATERIALS = 32, MAX_IMAGES = 32, MAX_VERTS = 65535;
/* Guards that catch a mistake, and the advice a reviewer sees. */
const GUARD_TRIANGLES = 100000, ADVICE_TRIANGLES = 3000, GUARD_TEXTURE = 4096, ADVICE_TEXTURE = 2048;
/* The no-game-data job's limit on any committed file. */
const MAX_BYTES = 8000000;
/* World pixels. Far past the biggest building. The least is a cell, not
   Stars of Darien's sixteenth of one, since a unit or scenery model made
   a unit a cell, that game's scale, lands under it here. */
const BIGGEST = 150 * A.CELL, SMALLEST = A.CELL;
/* Off the ground by more than this floats. A foundation may reach a
   quarter of the model's whole height below it. */
const FLOATS = 0.15 * A.CELL, FOUNDATION = 0.25;
const UNREADABLE = ['KHR_draco_mesh_compression', 'EXT_meshopt_compression', 'KHR_meshopt_compression',
                    'KHR_mesh_quantization', 'KHR_texture_basisu', 'EXT_texture_webp', 'EXT_texture_avif'];

function picture(b) {
  if (b.length >= 24 && b[0] === 0x89 && b[1] === 0x50 && b[2] === 0x4E && b[3] === 0x47) {
    const s = A.imageSize(b, 'png');
    return { fmt: 'PNG', w: s.w, h: s.h };
  }
  if (b.length >= 4 && b[0] === 0xFF && b[1] === 0xD8) {
    const s = A.imageSize(b, 'jpg') || { w: 0, h: 0 };
    return { fmt: 'JPEG', w: s.w, h: s.h };
  }
  return null;
}

/* One model's verdict: {problems, notes, size, tris, scale}. name is the
   file's name in the folder, bytes its contents. */
function checkModel(name, bytes) {
  const out = { problems: [], notes: [], size: null, tris: 0, scale: 1 };
  const fail = s => out.problems.push(s), note = s => out.notes.push(s);
  if (!/^[a-z0-9_]+\.glb$/.test(name)) {
    fail('is not named as the engine asks for it: the object or sequence name in lower case, then .glb, such as aralode.glb.');
  }
  if (bytes.length > MAX_BYTES) fail('is ' + (bytes.length / 1e6).toFixed(1) + ' MB, more than the 8 MB a committed file may be.');
  const b = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (b.length < 20 || A.readGlb(b) === null) { fail('is not a glTF binary. Export as glTF Binary (.glb).'); return out; }
  const dv = new DataView(b.buffer, b.byteOffset, b.byteLength);
  if (dv.getUint32(4, true) !== 2) fail('is glTF version ' + dv.getUint32(4, true) + ', and the engine reads version 2.');
  if (dv.getUint32(8, true) !== b.length) fail('is cut short or has extra bytes after it.');
  const g = A.readGlb(b), j = g.json;
  const used = (j.extensionsUsed || []).concat(j.extensionsRequired || []);
  UNREADABLE.filter(e => used.indexOf(e) >= 0).forEach(e => fail('uses ' + e + ', which the engine cannot read. Leave Compression unticked in the export.'));
  (j.extensionsRequired || []).filter(e => UNREADABLE.indexOf(e) < 0).forEach(e => fail('requires ' + e + ', which the engine does not read.'));
  if ((j.buffers || []).some(x => x && x.uri !== undefined)) fail('keeps its data in another file. Export as glTF Binary so everything travels inside.');
  (j.images || []).forEach((im, k) => {
    im = im || {};
    const label = im.name || 'picture ' + k, v = (j.bufferViews || [])[im.bufferView];
    if (!v || !g.bin) { fail('names the picture ' + label + ' outside the file. Export as glTF Binary.'); return; }
    const p = picture(g.bin.subarray(v.byteOffset || 0, (v.byteOffset || 0) + (v.byteLength || 0)));
    if (!p) fail('has the picture ' + label + ' in a format the engine cannot read. Use PNG or JPEG.');
    else if (Math.max(p.w, p.h) > GUARD_TEXTURE) fail('has the picture ' + label + ' at ' + p.w + ' by ' + p.h + ', past ' + GUARD_TEXTURE + ' on a side.');
    else if (Math.max(p.w, p.h) > ADVICE_TEXTURE) note('its picture ' + label + ' is ' + p.w + ' by ' + p.h + '. 1024 or 2048 square is plenty at the game\'s zoom.');
  });
  (j.materials || []).forEach(m => {
    if (m && m.extras && m.extras.okPaint) fail('has the material ' + (m.name || '?') + ' painted at load from the player\'s files, which the engine does not do. A shipped model carries its own pictures.');
  });

  const m = G.measureGlb(b);
  if (!m || m.empty || m.tris === 0) { fail('has nothing to draw. Check that the export included the meshes.'); return out; }
  out.tris = m.tris;
  if (m.nodes > MAX_NODES) fail('has ' + m.nodes + ' objects, more than the ' + MAX_NODES + ' a model holds.');
  if (m.prims > MAX_PRIMS) fail('has ' + m.prims + ' mesh parts, more than the ' + MAX_PRIMS + ' a model holds.');
  if (m.materials > MAX_MATERIALS) fail('has ' + m.materials + ' materials, more than the ' + MAX_MATERIALS + ' a model holds.');
  if (m.images > MAX_IMAGES) fail('has ' + m.images + ' pictures, more than the ' + MAX_IMAGES + ' a model holds.');
  if (m.verts > MAX_VERTS) fail('has ' + m.verts.toLocaleString('en-US') + ' vertices, more than the ' + MAX_VERTS.toLocaleString('en-US') + ' a model holds.');
  if (m.tris > GUARD_TRIANGLES) fail('has ' + m.tris.toLocaleString('en-US') + ' triangles. So many usually means a modifier was applied by mistake.');
  else if (m.tris > ADVICE_TRIANGLES) note('it has ' + m.tris.toLocaleString('en-US') + ' triangles, more than the ' + ADVICE_TRIANGLES.toLocaleString('en-US') + ' suggested for a model a map shows many of.');

  const s = out.scale = A.takScale(j);
  const lo = m.min.map(v => v * s), hi = m.max.map(v => v * s);
  const size = out.size = [hi[0] - lo[0], hi[2] - lo[2], hi[1] - lo[1]];
  const big = Math.max(size[0], size[1], size[2]);
  if (big > BIGGEST) fail('is ' + Math.round(big) + ' px at its biggest. One unit is one pixel here, so it was probably exported in centimetres or at the wrong scale.');
  else if (big < SMALLEST) fail('is ' + big.toFixed(1) + ' px at its biggest, smaller than one cell. One unit is one pixel here, so a model made at one unit a cell, as Stars of Darien reads it, needs tak_scale 16.');
  const tall = size[2];
  if (lo[1] > FLOATS) fail('floats ' + lo[1].toFixed(1) + ' px above the ground. Put its lowest point at the origin\'s height.');
  else if (-lo[1] > Math.max(FLOATS, FOUNDATION * tall) + 1e-6) fail('reaches ' + (-lo[1]).toFixed(1) + ' px into the ground, more than the quarter of its height a foundation may take.');
  const off = Math.hypot((lo[0] + hi[0]) / 2, (lo[2] + hi[2]) / 2);
  if (off > Math.max(5, 0.2 * Math.max(size[0], size[1]))) note('its middle is ' + off.toFixed(1) + ' px from the origin. The origin should be the middle of its base.');
  return out;
}

/* The files the credits table names, from the rows' `models3d/x.glb`
   under the heading Models that ship with the game. */
function credited(text) {
  const out = new Set();
  let inside = false;
  String(text).split('\n').forEach(line => {
    if (/^## /.test(line)) inside = /^## Models that ship with the game\s*$/.test(line);
    if (!inside || !/^\s*\|/.test(line)) return;
    const re = /`models3d\/([^`]+)`/g;
    let k;
    while ((k = re.exec(line)) !== null) out.add(k[1]);
  });
  return out;
}

function main(argv) {
  let index = null;
  const files = [];
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === '--index') index = argv[++i];
    else files.push(argv[i]);
  }
  const dir = path.join(ROOT, FOLDER);
  const shipped = !files.length;
  const list = shipped ? (fs.existsSync(dir) ? fs.readdirSync(dir).sort() : []) : files;
  const credits = credited(fs.readFileSync(path.join(ROOT, CREDITS), 'utf8'));
  let bad = 0;
  const ok = [];
  list.forEach(f => {
    const full = shipped ? path.join(dir, f) : f;
    const label = shipped ? FOLDER + '/' + f : f;
    let r;
    if (!fs.statSync(full).isFile() || !/\.glb$/i.test(f)) r = { problems: ['is not a .glb model, and only those go in ' + FOLDER + '/.'], notes: [] };
    else r = checkModel(path.basename(f), fs.readFileSync(full));
    if (shipped && !credits.has(f)) r.problems.push('has no row in the credits table in ' + CREDITS + '.');
    r.problems.forEach(p => console.log('FAIL ' + label + ': ' + p));
    r.notes.forEach(n => console.log('note ' + label + ': ' + n));
    if (r.size) console.log('size ' + label + ': ' + A.lengthsText(r.size) + ' across, deep and tall, ' + r.tris + ' triangles' + (r.scale !== 1 ? ', tak_scale ' + r.scale : ''));
    if (r.problems.length) bad++;
    else ok.push({ name: path.basename(f), bytes: fs.statSync(full).size });
  });
  if (shipped) credits.forEach(c => {
    if (list.indexOf(c) < 0) { console.log('FAIL ' + CREDITS + ': credits models3d/' + c + ', which is not in ' + FOLDER + '/.'); bad++; }
  });
  console.log('MODEL_CHECK ' + list.length + ' files, ' + bad + ' failed');
  if (index && !bad) {
    fs.mkdirSync(path.dirname(index), { recursive: true });
    fs.writeFileSync(index, JSON.stringify({ okShippedModels: 1, models: ok }) + '\n');
  }
  return bad ? 1 : 0;
}

module.exports = { checkModel, credited };
if (require.main === module) process.exit(main(process.argv.slice(2)));
