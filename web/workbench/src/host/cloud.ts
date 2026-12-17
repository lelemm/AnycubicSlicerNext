// Cloud REST client. Base URL comes from host config `Workbench_App_Base_Api`; request headers
// (auth / signature) come from the host (`account/headers`) on every request. Success is `code: 1`.
import { configRead, readPublicHeaders } from './bridge';

export interface CloudReply<T = any> { code: number; msg?: string; data: T; pageData?: unknown }

let base = '';
let lang = 'US';
let onExpired: (() => void) | null = null;

export async function initCloud(language: string, expired: () => void) {
  const b = await configRead('Workbench_App_Base_Api');
  base = b && b.startsWith('http') ? b.replace(/\/$/, '') : '';
  lang = language.toLowerCase().startsWith('zh') ? 'CN' : language.toLowerCase().startsWith('de') ? 'DE' : language.toLowerCase().startsWith('ru') ? 'RU' : 'US';
  onExpired = expired;
}

export function cloudAvailable() { return !!base; }

export async function cloud<T = any>(method: 'GET' | 'POST' | 'DELETE', path: string, body?: Record<string, unknown>): Promise<CloudReply<T>> {
  if (!base) return { code: -1, msg: 'no cloud base', data: null as T };
  const pub = await readPublicHeaders();
  const headers: Record<string, string> = { 'XX-LANGUAGE': lang, ...(pub?.headers || {}) };
  let url = base + path;
  const init: RequestInit = { method, headers };
  if (method === 'GET' && body) {
    const qs = new URLSearchParams();
    for (const [k, v] of Object.entries(body)) if (v !== undefined && v !== null) qs.set(k, String(v));
    url += '?' + qs.toString();
  } else if (method !== 'GET') {
    headers['Content-Type'] = 'application/json';
    init.body = JSON.stringify(body || {});
  }
  // Device orders get 45 s (as the official client), everything else 30 s; a hung request never blocks the UI.
  const ac = new AbortController();
  const timer = setTimeout(() => ac.abort(), path === '/work/operation/sendOrder' ? 45000 : 30000);
  init.signal = ac.signal;
  try {
    const r = await fetch(url, init);
    const j = (await r.json()) as CloudReply<T>;
    if (j.code === 10001 && onExpired) onExpired();
    return j;
  } catch (e) {
    return { code: -1, msg: String(e), data: null as T };
  } finally {
    clearTimeout(timer);
  }
}

export const isOk = (r: CloudReply | null | undefined) => !!r && r.code === 1;
