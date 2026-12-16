// Headless-Chrome driver for the mock: node mock/drive.mjs <scene.mjs> [width height] [outDir]
// External hosts are blocked; only 127.0.0.1/localhost resolve. The scene gets a small page API.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
const HERE = path.dirname(new URL(import.meta.url).pathname);
const scene = path.resolve(process.argv[2]);
const W = +(process.argv[3] || 1600), H = +(process.argv[4] || 900);
const OUT = process.argv[5] || process.env.OUT || path.join(HERE, 'shots');
fs.mkdirSync(OUT, { recursive: true });
const port = 9300 + Math.floor(Math.random() * 500);
const prof = fs.mkdtempSync('/tmp/wbnext-');
const chrome = spawn('google-chrome-stable', ['--headless=new', '--disable-gpu', '--hide-scrollbars', '--no-first-run', '--no-default-browser-check',
  `--user-data-dir=${prof}`, `--window-size=${W},${H}`, `--remote-debugging-port=${port}`, '--autoplay-policy=no-user-gesture-required',
  '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1, EXCLUDE localhost', 'about:blank'], { stdio: 'ignore' });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let ws, id = 0; const pending = new Map(); const logs = [];
async function connect() {
  for (let i = 0; i < 50; i++) {
    try { const l = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json(); const p = l.find((t) => t.type === 'page'); if (p) return p.webSocketDebuggerUrl; } catch {}
    await sleep(200);
  }
  throw new Error('no chrome');
}
const send = (method, params = {}) => new Promise((res, rej) => { const i = ++id; pending.set(i, { res, rej }); ws.send(JSON.stringify({ id: i, method, params })); });
ws = new WebSocket(await connect());
await new Promise((r) => (ws.onopen = r));
ws.onmessage = (ev) => {
  const m = JSON.parse(ev.data);
  if (m.id && pending.has(m.id)) { const p = pending.get(m.id); pending.delete(m.id); m.error ? p.rej(new Error(JSON.stringify(m.error))) : p.res(m.result); }
  else if (m.method === 'Runtime.consoleAPICalled') logs.push(m.params.type + ': ' + m.params.args.map((a) => a.value ?? a.description ?? '').join(' ').slice(0, 300));
  else if (m.method === 'Runtime.exceptionThrown') logs.push('EXCEPTION: ' + JSON.stringify(m.params.exceptionDetails).slice(0, 500));
  else if (m.method === 'Log.entryAdded') logs.push('log.' + m.params.entry.level + ': ' + m.params.entry.text.slice(0, 300) + ' ' + (m.params.entry.url || ''));
};
await send('Page.enable'); await send('Runtime.enable'); await send('Log.enable');
await send('Emulation.setDeviceMetricsOverride', { width: W, height: H, deviceScaleFactor: 1, mobile: false });
await send('Page.addScriptToEvaluateOnNewDocument', { source: fs.readFileSync(path.join(HERE, 'helpers.js'), 'utf8') });
const page = {
  W, H, send, sleep, logs, OUT,
  async ua(dark) { await send('Emulation.setUserAgentOverride', { userAgent: 'Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0 Safari/537.36 AnycubicSlicer' + (dark ? ' dark' : '') }); },
  async goto(url, wait = 2500) { await send('Page.navigate', { url }); await sleep(wait); },
  async eval(expr) { const r = await send('Runtime.evaluate', { expression: `(async()=>{${expr}})()`, awaitPromise: true, returnByValue: true }); if (r.exceptionDetails) throw new Error('eval: ' + JSON.stringify(r.exceptionDetails).slice(0, 600)); return r.result.value; },
  async shot(name) { const r = await send('Page.captureScreenshot', { format: 'png' }); fs.writeFileSync(path.join(OUT, name + '.png'), Buffer.from(r.data, 'base64')); console.log('shot', name); },
  async click(x, y) { for (const type of ['mouseMoved', 'mousePressed', 'mouseReleased']) await send('Input.dispatchMouseEvent', { type, x, y, button: 'left', clickCount: 1 }); await sleep(400); },
  async clickSel(sel, idx = 0) { const b = await page.eval(`const e=[...document.querySelectorAll(${JSON.stringify(sel)})].filter(e=>e.offsetParent!==null)[${idx}]; if(!e) return null; const r=e.getBoundingClientRect(); return [r.x+r.width/2, r.y+r.height/2];`); if (!b) { console.log('noclick', sel); return false; } await page.click(b[0], b[1]); return true; },
  async clickText(text, sel = 'button, [role=tab], label, a', idx = 0) { const b = await page.eval(`const es=[...document.querySelectorAll(${JSON.stringify(sel)})].filter(e=>e.offsetParent!==null && e.textContent.replace(/\\s+/g,' ').trim().includes(${JSON.stringify(text)})); const e=es[${idx}]; if(!e) return null; const r=e.getBoundingClientRect(); return [r.x+r.width/2, r.y+r.height/2];`); if (!b) { console.log('notext', text); return false; } await page.click(b[0], b[1]); return true; },
  async key(k) { await send('Input.dispatchKeyEvent', { type: 'keyDown', key: k, code: k, windowsVirtualKeyCode: k === 'Escape' ? 27 : 13 }); await send('Input.dispatchKeyEvent', { type: 'keyUp', key: k, code: k }); await sleep(300); },
};
let failed = false;
try { const mod = await import(pathToFileURL(scene).href); await mod.default(page); }
catch (e) { failed = true; console.error('SCENE ERROR', e.message); }
finally {
  fs.writeFileSync(path.join(OUT, 'console-' + path.basename(scene, '.mjs') + `-${W}x${H}-${process.env.LANG_UI || 'en'}-${process.env.DARK === '1' ? 'dark' : 'light'}.log`), logs.join('\n'));
  try { await send('Browser.close'); } catch {}
  chrome.kill(); await sleep(300); try { fs.rmSync(prof, { recursive: true, force: true, maxRetries: 5 }); } catch {}
  process.exit(failed ? 1 : 0);
}
