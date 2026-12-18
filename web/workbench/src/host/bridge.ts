// HTTP-style bridge to the native host (the slicer window that embeds this page).
// Every call is `<base><module>/<resource>`; the host answers JSON `{ code, data }`.
// See HOST-CONTRACT.md for the list of modules and resources we use.

export type HostModule = 'app' | 'account' | 'mach_mqtt' | 'cloud_mqtt' | 'ssdp' | 'downloader' | 'print' | 'camera';

export interface HostReply<T = unknown> {
  code?: number;
  data: T;
  msg?: string;
}

function detectBase(): string {
  const q = new URLSearchParams(location.search);
  const override = q.get('api');
  if (override) return override.endsWith('/') ? override : override + '/';
  const ua = navigator.userAgent || '';
  const isWindows = /Windows/i.test(ua) || /Win/i.test(navigator.platform || '');
  return isWindows ? 'http://ac.localhost/api/v1/' : 'anycubic://localhost/api/v1/';
}

export const HOST_BASE = detectBase();

/** Requests to printers on the LAN (pairing). A host that serves this page from its own origin can offer a proxy
 *  with `?lan=<base>` (the native bridge does, so the page does not depend on the printer sending CORS headers):
 *  http://<ip>:<port>/<path>?<q> becomes <base><ip>/<port>/<path>?<q>. Without it the URL is used as is. */
export function lanUrl(url: string): string {
  const base = new URLSearchParams(location.search).get('lan');
  if (!base) return url;
  try {
    const u = new URL(url);
    if (u.protocol !== 'http:') return url;
    return (base.endsWith('/') ? base : base + '/') + u.hostname + '/' + (u.port || '80') + u.pathname + u.search;
  } catch {
    return url;
  }
}

async function send<T>(method: string, module: HostModule, resource: string, body?: unknown): Promise<HostReply<T>> {
  let url = HOST_BASE + module + '/' + resource;
  const init: RequestInit = { method };
  if (method === 'GET') {
    if (body && typeof body === 'object') {
      const qs = new URLSearchParams();
      for (const [k, v] of Object.entries(body as Record<string, unknown>)) qs.set(k, String(v));
      const s = qs.toString();
      if (s) url += '?' + s;
    }
  } else {
    init.body = JSON.stringify(body ?? {});
    init.headers = { 'Content-Type': 'application/json' };
  }
  const r = await fetch(url, init);
  return (await r.json()) as HostReply<T>;
}

export const host = {
  get: <T = unknown>(m: HostModule, r: string, q?: Record<string, unknown>) => send<T>('GET', m, r, q),
  post: <T = unknown>(m: HostModule, r: string, b?: unknown) => send<T>('POST', m, r, b),
  put: <T = unknown>(m: HostModule, r: string, b?: unknown) => send<T>('PUT', m, r, b),
  del: <T = unknown>(m: HostModule, r: string, b?: unknown) => send<T>('DELETE', m, r, b),
};

/** `app/config_read?key=` — returns the raw string value ('' when missing). */
export async function configRead(key: string): Promise<string> {
  try {
    const r = await host.get<string>('app', 'config_read', { key });
    return r?.data == null ? '' : String(r.data);
  } catch {
    return '';
  }
}

export async function configWrite(key: string, value: string): Promise<void> {
  await host.post('app', 'config_write', { key, value: String(value) }).catch(() => undefined);
}

export interface LoginState {
  loggedIn: boolean;
  user: { nickname?: string; name?: string; avatar?: string } | null;
  token: string | null;
}

/** `account/logged` — `{ status: 1, user_info: "<json>", access_token }` when logged in. */
export async function readLogin(): Promise<LoginState> {
  try {
    const r = await host.get<{ status?: number; user_info?: string; access_token?: string }>('account', 'logged');
    const d = r?.data || {};
    if (Number(d.status) !== 1) return { loggedIn: false, user: null, token: null };
    let user = null;
    try { user = d.user_info ? JSON.parse(d.user_info) : null; } catch { user = null; }
    return { loggedIn: true, user, token: d.access_token || null };
  } catch {
    return { loggedIn: false, user: null, token: null };
  }
}

/** `account/headers` — public request headers (signature, token…) for the cloud REST API. */
export async function readPublicHeaders(): Promise<{ host: string | null; headers: Record<string, string> } | null> {
  try {
    const r = await host.get<{ status?: number; host?: string | null; headers?: Record<string, string> }>('account', 'headers');
    const d = r?.data;
    if (d && Number(d.status) === 1 && d.headers && typeof d.headers === 'object') return { host: d.host || null, headers: { ...d.headers } };
  } catch { /* host not available */ }
  return null;
}

/** Ask the host to call `window.<name>(...)` when the login state changes. */
export async function registerStatusNotify(name: string, fn: (...a: unknown[]) => void): Promise<void> {
  (window as unknown as Record<string, unknown>)[name] = fn;
  await host.post('account', 'status_notify', { script: 'window.' + name }).catch(() => undefined);
}
