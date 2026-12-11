import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import http from 'node:http';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const web = path.join(root, 'engine/web');
const original = fs.readFileSync(path.join(web, 'app.js'), 'utf8');
const askStart = original.indexOf('function ask(title,');
const askEnd = original.indexOf('\n// Supprimer la sauvegarde', askStart);
assert(askStart >= 0 && askEnd > askStart, 'production confirmation helper must be present');
const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const status = { console_id: 'test-console-001', enabled: true, sync_ready: false, message: 'Pending saves or setup requirements', runtime: { pending_uploads: true }, recovery: {}, plan_revision: 'fixture-v1', window_open: false, window_id: '' };
const profiles = { generation: 3, profiles: [], new_profile_id: 'profile-fixture-02', inventories: {} };
for (const [id, name, users] of [['test-console-001', 'Living Room PS5', ['00000001', '00000002']], ['test-console-002', 'Bedroom PS5', ['00000009', '0000000a']]]) {
  profiles.inventories[id] = { name, complete: true, accounts: users.map((user_id) => ({ user_id, name: 'Example Player' })) };
}
const prefs = { private_root: '/PS5Backups/console1', remote_id: 'synthetic-smb', decisions: {}, prefs_revision: 'prefs-0', follow_all: true, replacement_permissions: {}, validated: { 'profile-fixture-01': { PS5: { recovery: true, gameplay: true, full_set_titles: { PPSA00001: true } } } } };
const plan = { console_id: status.console_id, generation: 3, revision: 'fixture-v1', rows: [
  { key: 'fixture-row-1', profile_id: 'profile-fixture-01', user_id: '00000001', title_id: 'PPSA00001', platform: 'PS5', action: 'publish', local: { title: 'Example Adventure', fingerprint: 'a'.repeat(64) }, depot: { fingerprint: 'b'.repeat(64), archive: { path: '/PS5Backups/native-save-sync/archives/example.pbck' } } },
  { key: 'fixture-row-2', profile_id: 'profile-fixture-02', user_id: '00000002', title_id: 'CUSA00001', platform: 'PS4', action: 'blocked', pending_action: 'pull', blocker: 'platform_validation_required', message: 'Incoming saves await ownership, database and gameplay validation.', local: { title: 'Example PS4 Game', fingerprint: 'c'.repeat(64) }, depot: { fingerprint: 'd'.repeat(64) } },
  { key: 'fixture-row-3', profile_id: 'profile-fixture-02', user_id: '00000002', title_id: 'PPSA00002', platform: 'PS5', action: 'blocked', repair_required: true, blocker: 'receiving_repair_review', message: 'Local ownership or database registration is not verified. Review repair from the NAS depot.', local: { title: 'Example Save Repair', fingerprint: 'e'.repeat(64), ownership_verified: false, database_verified: true }, depot: { fingerprint: 'e'.repeat(64), archive: { path: '/PS5Backups/native-save-sync/archives/repair.pbck' } } }
] };
const html = `<!doctype html><html lang="en"><head><meta name="viewport" content="width=device-width, initial-scale=1"><link rel="stylesheet" href="/app.css"><title>Native save sync fixture</title></head><body><main style="padding:30px"><h1>Native save sync fixture</h1><button data-native-open>Native save sync</button></main><div id="toast"></div><script>
const state={token:'fixture-token',places:[{id:'synthetic-smb',protocol:'smb',label:'Authenticated test NAS'}]};
const T=(s)=>String(s); const esc=(s)=>String(s??'').replaceAll('&','&amp;').replaceAll('<','&lt;').replaceAll('>','&gt;').replaceAll('"','&quot;');
const toast=(s)=>{document.getElementById('toast').textContent=s;};
const api=async(p,o={})=>{const r=await fetch('/api/v2'+p,o),j=await r.json();if(!r.ok)throw new Error(j.error);return j;};
const post=(p,b)=>api(p,{method:'POST',body:JSON.stringify(b)});
${original.slice(askStart, askEnd)}
</script><script src="/native-sync.js"></script></body></html>`;
const posts = [];
let deferPrefs = false, pendingPrefs, preferenceChanges = 0, profileFloor = profiles.generation;
const completePrefs = (body) => {
  const { prefs_revision, ...changes } = body;
  Object.assign(prefs, changes, { prefs_revision: `prefs-${++preferenceChanges}` });
  status.last_command = { id: `command-${preferenceChanges}` }; status.last_command_result = 'completed';
};
const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://localhost');
  let data = ''; for await (const chunk of req) data += chunk;
  const body = data ? JSON.parse(data) : {};
  const respond = (value, code = 200, type = 'application/json') => { res.writeHead(code, { 'Content-Type': type }); res.end(typeof value === 'string' ? value : JSON.stringify(value)); };
  if (url.pathname === '/') return respond(html, 200, 'text/html');
  if (['/native-sync.js', '/app.css'].includes(url.pathname)) return respond(fs.readFileSync(path.join(web, url.pathname.slice(1)), 'utf8'), 200, url.pathname.endsWith('.js') ? 'application/javascript' : 'text/css');
  const operation = url.pathname.split('/').at(-1);
  if (req.method === 'GET') return respond({ status, prefs, profiles, plan }[operation] || {});
  posts.push({ operation, body });
  if (operation === 'prefs' && body.prefs_revision && body.prefs_revision !== prefs.prefs_revision) return respond({ error: 'Native sync preferences changed; refresh before saving' }, 409);
  if (operation === 'profiles') {
    if (body.generation < profileFloor) return respond({ error: 'Native depot generations disappeared; review recovery before publishing' }, 409);
    if (body.generation !== profiles.generation) return respond({ error: 'Profile inventory changed; review mappings again' }, 409);
    profiles.profiles = body.profiles;
  }
  if (operation === 'window') {
    if (body.action === 'enter') Object.assign(status, { window_open: true, window_id: 'fixture-owned-window' });
    if (body.action === 'close') Object.assign(status, { window_open: false, window_id: '', sync_ready: false });
    return respond({ window_id: status.window_id });
  }
  if (operation === 'start') {
    if (body.revision !== plan.revision) return respond({ error: 'Save plan changed; review again' }, 409);
    if (body.keys.includes('fixture-row-3')) {
      status.message = 'Save repair complete; incoming validation remains pending'; plan.rows[2].action = 'none'; plan.rows[2].local.ownership_verified = true;
      delete plan.rows[2].repair_required; status.plan_revision = plan.revision = 'fixture-repair-complete';
    } else {
      status.message = 'Save upload complete; incoming validation remains pending'; status.runtime.pending_uploads = false;
      plan.rows[0].action = 'none'; status.plan_revision = plan.revision = 'fixture-v2';
    }
  }
  if (operation === 'prefs' && body.decisions && body.decisions['fixture-row-3']) {
    const repair = body.decisions['fixture-row-3'], row = plan.rows[2];
    if (!repair.repair || repair.source !== 'depot' || repair.generation !== plan.generation || repair.local_fingerprint !== row.local.fingerprint || repair.depot_fingerprint !== row.depot.fingerprint) {
      return respond({ error: 'Save repair changed; review again' }, 409);
    }
    row.action = 'pull'; delete row.blocker;
    row.message = 'Repair local save ownership and registration'; status.plan_revision = plan.revision = 'fixture-repair-reviewed';
  }
  if (operation === 'prefs') {
    if (deferPrefs) pendingPrefs = body;
    else completePrefs(body);
  }
  return respond({ accepted: true });
});
await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
const temporary = fs.mkdtempSync(path.join(os.tmpdir(), 'pbc-native-browser-'));
const executable = process.env.PBC_CHROME || (process.platform === 'darwin' ? '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome' : 'google-chrome');
const ciFlags = process.platform === 'linux' && process.env.CI === 'true' ? ['--no-sandbox', '--disable-dev-shm-usage'] : [];
const browser = process.env.PBC_CHROME_DEBUG_PORT ? null : spawn(executable, ['--headless=new', ...ciFlags, '--no-first-run', '--disable-default-apps', '--disable-background-networking', '--remote-debugging-port=0', '--remote-debugging-address=127.0.0.1', `--user-data-dir=${temporary}`, 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
let browserLog = '';
if (browser) browser.stderr.on('data', (chunk) => { browserLog = (browserLog + chunk).slice(-8192); });
let browserError; if (browser) browser.on('error', (error) => { browserError = error; });
let socket, port = process.env.PBC_CHROME_DEBUG_PORT, target;
try {
  if (!port) {
    const portFile = path.join(temporary, 'DevToolsActivePort');
    for (let i = 0; !fs.existsSync(portFile) && i < 600; ++i) {
      if (browserError) throw browserError;
      assert(browser.exitCode === null && browser.signalCode === null, 'Chrome could not start: ' + browserLog);
      await delay(50);
    }
    assert(fs.existsSync(portFile), 'Chrome debugging endpoint did not start: ' + browserLog);
    port = fs.readFileSync(portFile, 'utf8').split('\n')[0];
  }
  target = await (await fetch(`http://127.0.0.1:${port}/json/new?about:blank`, { method: 'PUT', signal: AbortSignal.timeout(10000) })).json();
  socket = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => { const timer = setTimeout(() => reject(new Error('DevTools connection timed out')), 10000); socket.addEventListener('open', () => { clearTimeout(timer); resolve(); }); socket.addEventListener('error', () => { clearTimeout(timer); reject(new Error('DevTools connection failed')); }); });
  let next = 1; const waiting = new Map();
  socket.addEventListener('message', (event) => { const message = JSON.parse(event.data); if (message.id) { const promise = waiting.get(message.id); waiting.delete(message.id); if (promise) message.error ? promise.reject(new Error(JSON.stringify(message.error))) : promise.resolve(message.result); } });
  const call = (method, params = {}) => new Promise((resolve, reject) => {
    const id = next++, timer = setTimeout(() => { waiting.delete(id); reject(new Error('DevTools timed out: ' + method)); }, 15000);
    waiting.set(id, { resolve: (value) => { clearTimeout(timer); resolve(value); }, reject: (error) => { clearTimeout(timer); reject(error); } });
    socket.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async (expression) => { const result = await call('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true }); assert(!result.exceptionDetails, JSON.stringify(result.exceptionDetails)); return result.result.value; };
  const until = async (expression) => { for (let i = 0; i < 200; ++i) { if (await evaluate(expression)) return; await delay(50); } throw new Error('UI condition timed out: ' + expression); };
  const screenshot = async (name) => {
    if (!process.env.PBC_UI_SCREENSHOTS) return;
    fs.mkdirSync(process.env.PBC_UI_SCREENSHOTS, { recursive: true });
    const result = await call('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false });
    fs.writeFileSync(path.join(process.env.PBC_UI_SCREENSHOTS, name + '.png'), Buffer.from(result.data, 'base64'));
  };
  await call('Page.enable'); await call('Runtime.enable');
  await call('Emulation.setDeviceMetricsOverride', { width: 1440, height: 1000, deviceScaleFactor: 1, mobile: false });
  await call('Page.navigate', { url: `http://127.0.0.1:${server.address().port}/` });
  await until('typeof nativeSyncOpen === "function"'); await evaluate('nativeSyncOpen()'); await until('!!document.querySelector("[data-native-enter]")');
  deferPrefs = true;
  await evaluate('document.querySelector("[data-native-follow]").click()');
  for (let i = 0; !pendingPrefs && i < 100; ++i) await delay(10);
  assert(pendingPrefs, 'follow preference reaches the durable asynchronous queue');
  await delay(100); completePrefs(pendingPrefs); pendingPrefs = undefined; deferPrefs = false;
  await until('document.querySelector("[data-native-follow]").textContent==="Follow this save"');
  assert.equal(plan.revision, 'fixture-v1', 'preference completion does not require a changed save plan');
  await evaluate('document.querySelector("[data-native-follow]").click()');
  await until('document.querySelector("[data-native-follow]").textContent==="Stop following this save"');
  assert.deepEqual(posts.filter((request) => request.operation === 'prefs').slice(0, 2).map((request) => request.body.followed_saves['fixture-row-1']), [false, true], 'successive clicks use completed preference values');
  await evaluate('document.querySelector("[data-native-replacement]").click()'); await until('!!document.querySelectorAll(".modal")[1]');
  const reviewedPreferences = prefs.prefs_revision;
  completePrefs({ replacement_permissions: { 'another-reviewed-save': true } });
  await delay(1700);
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()');
  await until('document.getElementById("toast").textContent.includes("preferences changed")');
  assert.equal(posts.filter((request) => request.operation === 'prefs').at(-1).body.prefs_revision, reviewedPreferences, 'a replacement dialog binds the preferences it displayed');
  assert.deepEqual(prefs.replacement_permissions, { 'another-reviewed-save': true }, 'stale settings confirmation cannot erase newer title permissions');
  assert(await evaluate('document.querySelectorAll("[data-native-row]")[1].disabled'), 'unvalidated incoming profile cannot be selected');
  assert(!await evaluate('document.querySelector(".native-sync").textContent.includes("NAS checked;")'), 'an unchecked/offline depot must not be described as checked');
  await screenshot('native-sync-desktop-fixture');
  await evaluate('document.querySelector("[data-native-enter]").click()'); await until('document.querySelectorAll(".modal").length===2');
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()'); await until('!!document.querySelector("[data-native-end]:not([disabled])")');
  await evaluate('document.querySelector("[data-native-row]").checked=true;document.querySelector("[data-native-start]").click()'); await until('document.querySelectorAll(".modal").length===2');
  assert(await evaluate('[...document.querySelectorAll(".modal")].at(-1).textContent.includes("00000001")'), 'review identifies the exact receiving user');
  plan.revision = status.plan_revision = 'changed-behind-preview';
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()'); await until('document.getElementById("toast").textContent.includes("plan changed")');
  assert.equal(posts.find((request) => request.operation === 'start').body.revision, 'fixture-v1', 'web confirmation cannot silently upgrade its reviewed revision');
  await evaluate('document.querySelector("[data-native-refresh]").click()'); await delay(100);
  await evaluate('document.querySelector("[data-native-row]").checked=true;document.querySelector("[data-native-start]").click()'); await until('document.querySelectorAll(".modal").length===2');
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()'); await until('document.querySelector(".native-sync").textContent.includes("upload complete")');
  assert.deepEqual(posts.filter((request) => request.operation === 'start').at(-1).body.keys, ['fixture-row-1'], 'only explicitly selected eligible rows are sent');
  assert(!await evaluate('document.querySelector(".native-sync").textContent.includes("Sync ready")'), 'remaining validation blockers do not imply readiness');
  assert(await evaluate('document.querySelectorAll("[data-native-row]")[2].disabled'), 'unverified equal content is blocked pending explicit repair review');
  await evaluate('document.querySelector("[data-native-repair]").click()'); await until('document.querySelectorAll(".modal").length===2');
  const reviewedDecisionPreferences = prefs.prefs_revision;
  completePrefs({ decisions: { 'newer-title-choice': { source: 'local' } } }); await delay(1700);
  await evaluate('document.getElementById("toast").textContent="";[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()');
  await until('document.getElementById("toast").textContent.includes("preferences changed")');
  assert.equal(posts.filter((request) => request.operation === 'prefs').at(-1).body.prefs_revision, reviewedDecisionPreferences, 'repair dialog captures its preference revision before later choices arrive');
  assert.deepEqual(prefs.decisions, { 'newer-title-choice': { source: 'local' } }, 'stale repair confirmation preserves newer source choices');
  const repairPosts = posts.filter((request) => request.operation === 'prefs').length;
  await evaluate('document.querySelector("[data-native-repair]").click()'); await until('document.querySelectorAll(".modal").length===2');
  assert(await evaluate('[...document.querySelectorAll(".modal")].at(-1).textContent.includes("00000002")'), 'repair review identifies the receiving profile');
  assert.equal(posts.filter((request) => request.operation === 'prefs').length, repairPosts, 'opening repair review authorizes no mutation');
  const repairGeneration = plan.generation;
  plan.generation += 1; plan.rows[2].local.fingerprint = plan.rows[2].depot.fingerprint = 'f'.repeat(64);
  status.plan_revision = plan.revision = 'fixture-repair-changed';
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()'); await until('document.getElementById("toast").textContent.includes("repair changed")');
  const staleRepair = posts.filter((request) => request.operation === 'prefs').at(-1).body.decisions['fixture-row-3'];
  assert.deepEqual(staleRepair, { generation: repairGeneration, source: 'depot', repair: true, local_fingerprint: 'e'.repeat(64), depot_fingerprint: 'e'.repeat(64) }, 'repair confirmation cannot substitute a newer generation or either fingerprint');
  await evaluate('document.querySelector("[data-native-refresh]").click()'); await delay(100);
  await evaluate('document.querySelector("[data-native-repair]").click()'); await until('document.querySelectorAll(".modal").length===2');
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()'); await until('!document.querySelectorAll("[data-native-row]")[2].disabled');
  assert(await evaluate('document.querySelector(".native-sync").textContent.includes("Repair local save ownership and registration")'), 'reviewed repair is labeled as a live repair');
  await evaluate('document.querySelectorAll("[data-native-row]")[2].checked=true;document.querySelector("[data-native-start]").click()'); await until('document.querySelectorAll(".modal").length===2');
  assert(await evaluate('[...document.querySelectorAll(".modal")].at(-1).textContent.includes("Repair local save ownership and registration")'), 'final apply confirmation retains the repair intent');
  await evaluate('[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()'); await until('document.querySelector(".native-sync").textContent.includes("repair complete")');
  const appliedRepair = posts.filter((request) => request.operation === 'start').at(-1).body;
  assert.deepEqual(appliedRepair.keys, ['fixture-row-3'], 'only the explicitly reviewed repair is applied');
  assert.equal(appliedRepair.window_id, 'fixture-owned-window', 'repair uses the same explicit incoming-window authority as ordinary restores');
  Object.assign(plan.rows[2], { action: 'blocked', blocker: 'receiving_identity_unreadable', repair_required: true, message: 'The destination profile identity is unreadable. Incoming repair is blocked.' });
  status.plan_revision = plan.revision = 'fixture-identity-unknown';
  await evaluate('document.querySelector("[data-native-refresh]").click()'); await until('document.querySelector(".native-sync").textContent.includes("identity is unreadable")');
  assert(await evaluate('document.querySelectorAll("[data-native-row]")[2].disabled && !document.querySelector("[data-native-repair]")'), 'unknown identity offers no web repair action');
  await call('Emulation.setDeviceMetricsOverride', { width: 390, height: 844, deviceScaleFactor: 1, mobile: true }); await delay(100);
  assert(await evaluate('document.querySelector(".native-sync > .dialog").getBoundingClientRect().width <= innerWidth'), 'mobile dialog fits its viewport'); await screenshot('native-sync-mobile-fixture');
  await evaluate('document.querySelector("[data-native-map]").click()'); await until('!!document.querySelector("#native-first")');
  await evaluate('document.querySelector("#native-first").value="0";document.querySelector("#native-second").value="1";[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()');
  await until('document.getElementById("toast").textContent.includes("one explicit profile from each console")');
  assert(!posts.some((request) => request.operation === 'profiles'), 'invalid pairing sends no mapping request');
  await evaluate('document.querySelector("[data-native-map]").click()'); await until('!!document.querySelector("#native-first")');
  const reviewedProfileGeneration = profiles.generation; profileFloor = profiles.generation + 1;
  await evaluate('document.querySelector("#native-first").value="0";document.querySelector("#native-second").value="2";[...document.querySelectorAll(".modal")].at(-1).querySelectorAll("[data-r]")[1].click()');
  await until('document.getElementById("toast").textContent.includes("generations disappeared")');
  assert.equal(posts.filter((request) => request.operation === 'profiles').at(-1).body.generation, reviewedProfileGeneration, 'an ordinary profile dialog submits its captured generation after a NAS rollback');
  assert.equal(profiles.profiles.length, 0, 'generation-floor rejection leaves mappings untouched');
  await evaluate('document.querySelector("[data-native-dismiss]").click()'); await until('!document.querySelector(".native-sync")');
  for (let i = 0; !posts.some((request) => request.operation === 'window' && request.body.action === 'close') && i < 100; ++i) await delay(10);
  assert(posts.some((request) => request.operation === 'window' && request.body.action === 'close' && request.body.window_id === 'fixture-owned-window'), 'closing the flow revokes its recorded window');
  console.log('native desktop/mobile UI tests passed: blockers, explicit repair, windows, stale review, profile selection and close revocation');
} finally {
  if (socket) socket.close();
  if (target) await fetch(`http://127.0.0.1:${port}/json/close/${target.id}`, { signal: AbortSignal.timeout(3000) }).catch(() => {});
  if (browser && browser.exitCode === null && browser.signalCode === null && !browserError) {
    browser.kill('SIGTERM'); await Promise.race([new Promise((resolve) => browser.once('exit', resolve)), delay(3000)]);
    if (browser.exitCode === null && browser.signalCode === null) browser.kill('SIGKILL');
  }
  await new Promise((resolve) => server.close(resolve));
  await fs.promises.rm(temporary, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
}
