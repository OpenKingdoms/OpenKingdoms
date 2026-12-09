/* Does the page keep a player's saved games, and does it stop reading
 * every one of them before the main menu draws?
 *
 * Three things, none of which a test without a browser can see.
 *
 *  - Booting no longer copies the saved games in. The engine used to
 *    wait for all of them before main() ran.
 *  - Asking for them brings them in, which is what the load and save
 *    dialogs do when they open.
 *  - The panel writes one out as a file and reads one back, which is
 *    the only way a save in this browser becomes a save the player
 *    owns.
 *  - Options writes the whole profile out as one file, and a browser
 *    that has never seen this player reads it back and plays the save
 *    it carried. A file that is not a profile changes nothing.
 *
 * Not part of CI: it needs a browser, a served build and the player's
 * own game files.
 *
 *   python -m http.server 8082 -d <wasm build>/src
 *   node scripts/saves-browser-smoke.js <repo root>
 */
const fs = require('fs');
const path = require('path');
const os = require('os');
const root = process.argv[2] || '.';
const { chromium } = require(path.join(root, 'node_modules', 'playwright'));

const URL_BASE = process.argv[3] || 'http://localhost:8082/tak-re.html';
const GAME_DIR = process.argv[4] || 'C:/GOG Games/Total Annihilation Kingdoms';
const OUT = path.join(root, 'saves-shots');

function archives(dir) {
  return fs.readdirSync(dir)
    .filter(f => /\.(hpi|ufo|ccx|gpf|gp3)$/i.test(f))
    .map(f => path.join(dir, f));
}

let failures = 0;
function check(what, ok) {
  console.log((ok ? '  ok   ' : '  FAIL ') + what);
  if (!ok) failures++;
}

async function boot(page, log, url) {
  await page.goto(url || URL_BASE, { waitUntil: 'load' });
  await page.waitForSelector('#picker:not([hidden])', { timeout: 60000 });
  await page.setInputFiles('#hpi-input', archives(GAME_DIR));
  await page.waitForSelector('#btn-start:visible', { timeout: 60000 });
  await page.click('#btn-start');
  await page.waitForFunction(() =>
    document.getElementById('picker').hidden &&
    window.Module && window.Module.canvas && window.Module.canvas.width > 0,
    null, { timeout: 180000 });
  await page.waitForTimeout(3000);
}

/* ── the whole profile ─────────────────────────────────────────────── */

/* verbose: the page mutes the engine's log after 300 lines, and the line
 * a load writes comes later than that. */
function withArgs(args) {
  return URL_BASE + (URL_BASE.indexOf('?') < 0 ? '?' : '&') + 'verbose&args=' + encodeURIComponent(args);
}
/* A point on the 640x480 menu, pressed the way the menu reads a press. */
async function menuClick(page, mx, my) {
  const p = await page.evaluate(([mx, my]) => {
    const r = window.Module.canvas.getBoundingClientRect();
    return { x: r.left + mx * r.width / 640, y: r.top + my * r.height / 480 };
  }, [mx, my]);
  await page.mouse.move(p.x, p.y);
  await page.waitForTimeout(100);
  await page.mouse.move(p.x + 1, p.y + 1);
  await page.waitForTimeout(100);
  await page.mouse.down();
  await page.waitForTimeout(150);
  await page.mouse.up();
}
async function press(page, key) {
  await page.keyboard.down(key);
  await page.waitForTimeout(200);
  await page.keyboard.up(key);
}
async function chord(page, mod, key) {
  await page.keyboard.down(mod);
  await page.keyboard.down(key);
  await page.waitForTimeout(150);
  await page.keyboard.up(key);
  await page.keyboard.up(mod);
}
const title = (page, re) => page.waitForFunction((re) => new RegExp(re).test(document.title), re, { timeout: 180000 });
/* A boot from storage stops at Start, which the browser wants before it
 * plays sound. The picker starts hidden, so only the engine naming its
 * window says it runs. */
async function startGame(page) {
  const which = await Promise.race([
    page.waitForSelector('#btn-start:visible', { timeout: 180000 }).then(() => 'start'),
    title(page, 'OpenKingdoms \\|').then(() => 'running')]);
  if (which === 'start') await page.click('#btn-start');
}
function stored(page) {
  return page.evaluate(async () => {
    const out = {};
    try {
      const prefs = await (await navigator.storage.getDirectory()).getDirectoryHandle('prefs');
      for await (const [n, h] of prefs.entries()) if (h.kind === 'file') out[n] = await (await h.getFile()).text();
      for await (const [n] of (await prefs.getDirectoryHandle('saves')).entries()) out['saves/' + n] = 1;
    } catch (e) {}
    return out;
  });
}
/* Options from the main menu, then the Interface page's plates under
 * Key Binds: Export Profile at the left, Import Profile beside it. */
const OPTIONS = [553, 434], EXPORT = [215, 358], IMPORT = [330, 358];
async function toOptions(page) {
  await page.goto(withArgs('--skip-logo'), { waitUntil: 'load' });
  await startGame(page);
  await title(page, 'Main Menu');
  await page.waitForTimeout(1500);
  await menuClick(page, OPTIONS[0], OPTIONS[1]);
  await title(page, 'Options');
  await page.waitForTimeout(1000);
}

async function profileRoundTrip(browser, page, log) {
  /* The planted saves are blank bytes no game loads, so they go first,
   * deleted the way the game deletes one, and the mirror follows. */
  await page.evaluate(async () => {
    const FS = Module.FS || window.FS, dir = '/libsdl/OpenKingdoms/OpenKingdoms/saves';
    for (const n of FS.readdir(dir)) if (/\.oksave$/i.test(n)) FS.unlink(dir + '/' + n);
    await Module.syncPrefs();
  });
  console.log('a real save, through the game\'s own dialog');
  await page.goto(withArgs('--skirmish --skip-logo'), { waitUntil: 'load' });
  await startGame(page);
  await title(page, 'In Game');
  await page.waitForTimeout(6000);
  await chord(page, 'Control', 's');
  await page.waitForTimeout(2000);
  /* At a typist's pace: a burst inside one frame loses letters. */
  await page.keyboard.type('Round Trip', { delay: 120 });
  await press(page, 'Enter');
  await page.waitForTimeout(3000);
  const mine = await stored(page);
  check('the save is in storage', !!mine['saves/Round Trip.oksave']);
  const token = (mine['options.cfg'] || '').match(/^DeviceToken=.*$/m);

  console.log('Export Profile, from Options');
  await toOptions(page);
  await page.screenshot({ path: path.join(OUT, '3-options.png') });
  const dl = page.waitForEvent('download', { timeout: 30000 });
  await menuClick(page, EXPORT[0], EXPORT[1]);
  const got = await dl;
  const zip = path.join(OUT, got.suggestedFilename());
  await got.saveAs(zip);
  await page.waitForTimeout(1000);
  await page.screenshot({ path: path.join(OUT, '4-exported.png') });
  const zbytes = fs.readFileSync(zip);
  check('one zip came out: ' + got.suggestedFilename(), /^openkingdoms-profile-.*\.zip$/.test(got.suggestedFilename()));
  check('it holds the save', zbytes.indexOf('saves/Round Trip.oksave') >= 0);
  check('it does not carry this browser\'s device token', zbytes.indexOf('DeviceToken') < 0);
  await press(page, 'Enter');

  console.log('Import Profile, in a browser that has never seen this player');
  const ctx2 = await browser.newContext({ acceptDownloads: true });
  const page2 = await ctx2.newPage();
  const log2 = [];
  page2.on('console', m => log2.push(m.text()));
  page2.on('pageerror', e => log2.push('PAGEERROR ' + e.message));
  await boot(page2, log2, withArgs('--skip-logo'));
  const theirs = await stored(page2);
  const theirToken = (theirs['options.cfg'] || '').match(/^DeviceToken=.*$/m);

  /* Not a profile: a zip of something else changes nothing. */
  await toOptions(page2);
  const junk = path.join(OUT, 'not-a-profile.zip');
  fs.writeFileSync(junk, zbytes.slice(0, 200));
  let chooser = page2.waitForEvent('filechooser', { timeout: 30000 });
  await menuClick(page2, IMPORT[0], IMPORT[1]);
  await (await chooser).setFiles(junk);
  await page2.waitForTimeout(2000);
  await page2.screenshot({ path: path.join(OUT, '5-refused.png') });
  await press(page2, 'Enter');
  const after = await stored(page2);
  check('a file that is not a profile changed nothing',
        JSON.stringify(Object.keys(after).sort()) === JSON.stringify(Object.keys(theirs).sort()) &&
        after['options.cfg'] === theirs['options.cfg']);

  chooser = page2.waitForEvent('filechooser', { timeout: 30000 });
  await menuClick(page2, IMPORT[0], IMPORT[1]);
  await (await chooser).setFiles(zip);
  await page2.waitForTimeout(2000);
  await page2.screenshot({ path: path.join(OUT, '6-question.png') });
  await press(page2, 'Enter');                   /* Yes */
  await page2.waitForTimeout(2000);
  await page2.screenshot({ path: path.join(OUT, '7-loaded.png') });
  const reloaded = page2.waitForEvent('load', { timeout: 60000 });
  await press(page2, 'Enter');                   /* Ok, and the page reloads */
  await reloaded;
  const now = await stored(page2);
  check('the save arrived', !!now['saves/Round Trip.oksave']);
  check('the settings arrived, with this browser\'s own token kept',
        !!now['options.cfg'] && String((now['options.cfg'].match(/^DeviceToken=.*$/m) || [''])[0]) === String((theirToken || [''])[0]));
  check('the token of the other browser did not', !token || now['options.cfg'].indexOf(token[0]) < 0);

  console.log('the save loads and plays in the new browser');
  await page2.goto(withArgs('--skirmish --skip-logo'), { waitUntil: 'load' });
  await startGame(page2);
  await title(page2, 'In Game');
  await page2.waitForTimeout(4000);
  await chord(page2, 'Control', 'l');
  await page2.waitForTimeout(3000);
  await press(page2, 'Enter');
  await title(page2, 'Loading').catch(() => {});
  await title(page2, 'In Game');
  await page2.waitForTimeout(3000);
  check('the imported save loaded', log2.some(l => /restoring from a save/.test(l)));
  const a = await page2.screenshot({ path: path.join(OUT, '8-playing-a.png') });
  await page2.waitForTimeout(3000);
  const b = await page2.screenshot({ path: path.join(OUT, '8-playing-b.png') });
  check('and it plays: the battle moves', !a.equals(b));
  const errs = log2.filter(t => t.indexOf('PAGEERROR') === 0);
  check('the new browser\'s page threw nothing: ' + JSON.stringify(errs.slice(0, 3)), errs.length === 0);
  await ctx2.close();
}

(async () => {
  fs.mkdirSync(OUT, { recursive: true });
  const browser = await chromium.launch({ channel: process.env.WEB_SMOKE_CHANNEL || 'msedge', headless: true });
  const ctx = await browser.newContext({ acceptDownloads: true });
  const page = await ctx.newPage();
  let log = [];
  page.on('console', m => log.push(m.text()));
  page.on('pageerror', e => log.push('PAGEERROR ' + e.message));

  console.log('first boot, to fill the caches');
  await boot(page, log);

  /* Two saved games, put where a real save would land. Real bytes are
   * not needed: nothing here opens one, and what is being measured is
   * whether the page reads them and when. */
  console.log('planting two saved games in storage');
  await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const prefs = await root.getDirectoryHandle('prefs', { create: true });
    const saves = await prefs.getDirectoryHandle('saves', { create: true });
    for (const name of ['Alpha.oksave', 'Bravo.oksave']) {
      const h = await saves.getFileHandle(name, { create: true });
      const w = await h.createWritable();
      await w.write(new Uint8Array(400 * 1024));
      await w.close();
    }
  });

  console.log('second boot, with the saved games in storage');
  log = [];
  await boot(page, log);

  const bootLines = log.filter(t => /openkingdoms/.test(t));
  for (const l of bootLines) console.log('    > ' + l);
  check('the boot did not read the saved games',
        !bootLines.some(t => /saved game\(s\) from browser storage/.test(t)));

  const before = await page.evaluate(() => {
    const FS = Module.FS || window.FS;
    try { return FS.readdir('/libsdl/OpenKingdoms/OpenKingdoms/saves')
      .filter(n => n !== '.' && n !== '..'); } catch (e) { return ['ERR ' + e]; }
  });
  check('the filesystem holds no saved games yet: ' + JSON.stringify(before),
        before.length === 0);

  console.log('asking for them, the way a load dialog does');
  const after = await page.evaluate(async () => {
    Module.restoreSaves();
    const pending = Module.savesPending;
    for (let i = 0; i < 200 && Module.savesPending; i++) {
      await new Promise(r => setTimeout(r, 50));
    }
    const FS = Module.FS || window.FS;
    let names = [];
    try { names = FS.readdir('/libsdl/OpenKingdoms/OpenKingdoms/saves')
      .filter(n => n !== '.' && n !== '..'); } catch (e) { names = ['ERR ' + e]; }
    return { pending: pending, names: names.sort(), stillPending: Module.savesPending };
  });
  check('it said it was working', after.pending === 1);
  check('it finished', after.stillPending === 0);
  check('both arrived: ' + JSON.stringify(after.names),
        after.names.length === 2 &&
        after.names[0] === 'Alpha.oksave' && after.names[1] === 'Bravo.oksave');

  console.log('the panel');
  await page.click('#saves-link');
  await page.waitForTimeout(1500);
  await page.screenshot({ path: path.join(OUT, '1-panel.png') });
  const rows = await page.$$eval('#saves-list li .name', els => els.map(e => e.textContent));
  check('it lists both: ' + JSON.stringify(rows),
        rows.length === 2 && rows.indexOf('Alpha') >= 0 && rows.indexOf('Bravo') >= 0);

  const dl = page.waitForEvent('download', { timeout: 20000 });
  await page.click('#saves-list li:first-child a.get');
  const got = await dl;
  const saved = path.join(OUT, got.suggestedFilename());
  await got.saveAs(saved);
  const size = fs.existsSync(saved) ? fs.statSync(saved).size : -1;
  check('a save came out as a file, ' + size + ' bytes', size === 400 * 1024);

  console.log('putting one back');
  const incoming = path.join(os.tmpdir(), 'Charlie.oksave');
  fs.writeFileSync(incoming, Buffer.alloc(1234, 7));
  await page.setInputFiles('#saves-input', incoming);
  await page.waitForTimeout(2500);
  await page.screenshot({ path: path.join(OUT, '2-imported.png') });
  const after2 = await page.$$eval('#saves-list li .name', els => els.map(e => e.textContent));
  check('the panel lists it: ' + JSON.stringify(after2), after2.indexOf('Charlie') >= 0);
  const inFs = await page.evaluate(() => {
    const FS = Module.FS || window.FS;
    try { return FS.readdir('/libsdl/OpenKingdoms/OpenKingdoms/saves')
      .filter(n => n !== '.' && n !== '..').sort(); } catch (e) { return ['ERR ' + e]; }
  });
  check('the game can see it too: ' + JSON.stringify(inFs),
        inFs.indexOf('Charlie.oksave') >= 0);

  /* And a second import of the same name keeps both rather than
     writing over someone's game. */
  await page.setInputFiles('#saves-input', incoming);
  await page.waitForTimeout(2500);
  const after3 = await page.$$eval('#saves-list li .name', els => els.map(e => e.textContent));
  check('a repeat import kept both: ' + JSON.stringify(after3),
        after3.indexOf('Charlie') >= 0 && after3.indexOf('Charlie (2)') >= 0);

  await profileRoundTrip(browser, page, log);

  console.log('--- every page line ---');
  for (const l of log.filter(t => /openkingdoms|PAGEERROR|Error|error/i.test(t))) {
    console.log('    > ' + l);
  }
  const errs = log.filter(t => t.indexOf('PAGEERROR') === 0);
  check('the page threw nothing: ' + JSON.stringify(errs.slice(0, 3)), errs.length === 0);

  await browser.close();
  console.log(failures ? failures + ' failure(s)' : 'all good');
  process.exit(failures ? 1 : 0);
})().catch(e => { console.log('FAILED ' + (e && e.stack || e)); process.exit(2); });
