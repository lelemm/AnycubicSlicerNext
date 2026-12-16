// Adding a LAN printer, as the official Workbench does it:
//  1. discovery (host SSDP: ssdp/device_notify + ssdp/search_device) or "by IP" (GET http://<ip>:18910/info)
//     gives {ctrlInfoUrl, token, ...};
//  2. POST <ctrlInfoUrl>?ts&nonce&sign&did — sign = encodeURI(encodeURIComponent(md5(md5(token[0..16]) + ts + nonce))),
//     did = host config pc_device_id; reply {code:200, data:{token, info}};
//  3. decrypt data.info: AES-CBC/PKCS7, key = token[16..32] (UTF-8), iv = data.token (UTF-8), base64 → JSON record
//     {broker, username, password, devicecrt, devicepk, modeId, deviceId, modelName, ip, version, ...};
//  4. store the record in host config machine_list_of_LAN and connect with it.
import { configRead, configWrite, host, lanUrl } from './bridge';
import { md5 } from './md5';

export interface Discovered { uuid: string; name: string; model: string; cn: string; ip: string; url: string; mac: string; ctrlType: string }

export function macFromUsn(usn: string): string {
  const m = /^uuid:fdm:((?:[0-9a-f]{2}[-:]){5}[0-9a-f]{2})$/i.exec(usn || '');
  return m ? m[1].toLowerCase().replace(/-/g, ':') : '';
}

/** Start an SSDP search; `onFound` is called per device; resolves when the host reports the search is over (or 10 s). */
export function discover(onFound: (d: Discovered) => void): Promise<void> {
  return new Promise((resolve) => {
    const done = setTimeout(resolve, 10000);
    (window as unknown as Record<string, unknown>).device_notify = (usn: string, _model: string, url: string, last: number) => {
      if (Number(last) === 1) { clearTimeout(done); resolve(); return; }
      try {
        const u = new URL(url);
        const q = u.searchParams;
        onFound({ uuid: String(usn), name: q.get('deviceName') || '', model: q.get('modelName') || '', cn: q.get('cn') || '',
          ip: q.get('ip') || u.hostname, url, mac: macFromUsn(String(usn)), ctrlType: q.get('ctrlType') || '' });
      } catch { /* ignore malformed */ }
    };
    host.post('ssdp', 'device_notify', { script: 'window.device_notify' })
      .then(() => host.post('ssdp', 'search_device', { st: 'fdm', count: 2, timeout: 5000 }))
      .catch(() => { clearTimeout(done); resolve(); });
  });
}

export class PairError extends Error { constructor(readonly key: string, readonly code?: number) { super(key); } }

async function getJson(url: string, ms: number): Promise<any> {
  const ac = new AbortController();
  const timer = setTimeout(() => ac.abort(), ms);
  try { const r = await fetch(lanUrl(url), { signal: ac.signal }); return await r.json(); } finally { clearTimeout(timer); }
}

function b64bytes(s: string): Uint8Array<ArrayBuffer> { const bin = atob(s); const out = new Uint8Array(new ArrayBuffer(bin.length)); for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i); return out; }

async function decrypt(info: string, keyStr: string, ivStr: string): Promise<any> {
  const enc = new TextEncoder();
  const key = await crypto.subtle.importKey('raw', enc.encode(keyStr), { name: 'AES-CBC' }, false, ['decrypt']);
  const plain = await crypto.subtle.decrypt({ name: 'AES-CBC', iv: enc.encode(ivStr) }, key, b64bytes(info));
  return JSON.parse(new TextDecoder().decode(plain));
}

/** Pair with a printer given its ctrlInfo URL and token. Returns the record to persist. */
export async function pair(ctrlInfoUrl: string, token: string, uuid: string, name: string, mac: string): Promise<Record<string, any>> {
  if (!uuid) throw new PairError('add.fwRequired');
  const did = await configRead('pc_device_id');
  const ts = Date.now();
  const abc = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789';
  const nonce = Array.from(crypto.getRandomValues(new Uint8Array(6)), (b) => abc[b % abc.length]).join('');
  const sign = encodeURI(encodeURIComponent(md5(md5(token.slice(0, 16)) + ts + nonce)));
  const sep = ctrlInfoUrl.includes('?') ? '&' : '?';
  let res: any;
  try {
    const r = await fetch(lanUrl(`${ctrlInfoUrl}${sep}ts=${ts}&nonce=${nonce}&sign=${sign}&did=${encodeURIComponent(did)}`), { method: 'POST' });
    res = await r.json();
  } catch { throw new PairError('add.connError'); }
  if (res?.code === 19002) throw new PairError('add.limit', 19002);
  if (res?.code !== 200 || !res?.data?.info) throw new PairError('add.connErrorCode', Number(res?.code));
  let rec: Record<string, any>;
  try { rec = await decrypt(res.data.info, token.slice(16, 32), String(res.data.token)); } catch { throw new PairError('add.connError'); }
  return { ...rec, uuid, name: name || rec.modelName || '', machine_mac: mac, status: 'free', create_time: Math.floor(Date.now() / 1000) };
}

export async function fromDiscovery(d: Discovered) {
  let j: any;
  try { j = await getJson(d.url, 10000); } catch { throw new PairError('add.connError'); }
  return pair(j.ctrlInfoUrl, j.token, d.uuid, d.name, d.mac);
}

export async function fromIp(ip: string) {
  let j: any;
  try { j = await getJson(`http://${ip}:18910/info`, 30000); } catch {
    throw new PairError((await configRead('has_proxies')) === '1' ? 'add.ipErrorProxy' : 'add.ipError');
  }
  const usn = String(j.usn || '');
  return pair(j.ctrlInfoUrl, j.token, usn, j.deviceName || '', macFromUsn(usn));
}

const STRIP = ['project', 'isConnect', 'haveTip', 'retryCount', 'retriesNumber'];
export async function readLanList(): Promise<Record<string, any>[]> {
  const raw = await configRead('machine_list_of_LAN');
  try { const l = raw ? JSON.parse(raw) : []; return Array.isArray(l) ? l : []; } catch { return []; }
}
export async function writeLanList(list: Record<string, any>[]) {
  const clean = list.map((e) => { const c = { ...e }; for (const k of STRIP) delete c[k]; return c; });
  await configWrite('machine_list_of_LAN', JSON.stringify(clean));
}
export const isValidIPv4 = (s: string) => /^(25[0-5]|2[0-4]\d|1?\d?\d)(\.(25[0-5]|2[0-4]\d|1?\d?\d)){3}$/.test(s.trim());
