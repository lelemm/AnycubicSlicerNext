// Cloud camera (ui-next camera): the host sends order 1001 itself, runs the Agora helper and serves its live FLV on a
// one-time local path; this page never sees the Agora session. Host module `camera` (HOST-CONTRACT.md §11):
//   cloud_state                    → {helper, sdk:{state: ready|missing|downloading|failed, version, size, host, percent, error?}}
//   sdk_install                    → 0 (starts the download the user agreed to; poll cloud_state)
//   cloud_open {printer_id}        → {stream: 'cloudcam/<id>', id} | code −1 {reason, msg?, sdk?}
//   cloud_status {id}              → {state: ready|starting|playing|ended|failed, reason}
//   cloud_close {id}               → 0
import { HOST_BASE, host } from './bridge';

export interface SdkInfo { state: 'ready' | 'missing' | 'downloading' | 'failed'; version: string; size: number; host: string; percent: number; error?: string }
export interface OpenResult { ok: boolean; url?: string; id?: string; reason?: string; msg?: string; sdk?: SdkInfo }

/** The H.264 profile the printers send (High@4.0); WebKitGTK needs a GStreamer H.264 decoder for it. */
export function h264Playable(codec = 'avc1.640028'): boolean {
  const ms = (window as any).MediaSource;
  try { return !!(ms && ms.isTypeSupported && ms.isTypeSupported(`video/mp4; codecs="${codec}"`)); } catch { return false; }
}

/** host-relative stream path → absolute URL on the host's origin (…/<token>/cloudcam/<id>). */
function streamUrl(path: string): string {
  const root = HOST_BASE.replace(/api\/v1\/?$/, '');
  return root + path;
}

export async function cloudOpen(printerId: string): Promise<OpenResult> {
  try {
    const r = await host.post<any>('camera', 'cloud_open', { printer_id: Number(printerId) });
    const d = r.data || {};
    if (r.code === 0 && d.stream) return { ok: true, url: streamUrl(String(d.stream)), id: String(d.id) };
    return { ok: false, reason: String(d.reason || 'error'), msg: d.msg ? String(d.msg) : undefined, sdk: d.sdk };
  } catch {
    return { ok: false, reason: 'host' };
  }
}

export async function cloudStatus(id: string): Promise<{ state: string; reason: string }> {
  try {
    const r = await host.get<any>('camera', 'cloud_status', { id });
    return { state: String(r.data?.state || 'unknown'), reason: String(r.data?.reason || '') };
  } catch {
    return { state: 'unknown', reason: '' };
  }
}

export async function cloudClose(id: string) {
  await host.post('camera', 'cloud_close', { id }).catch(() => undefined);
}

export async function sdkState(): Promise<SdkInfo | null> {
  try {
    const r = await host.get<any>('camera', 'cloud_state');
    return r.code === 0 && r.data?.sdk ? (r.data.sdk as SdkInfo) : null;
  } catch {
    return null;
  }
}

export async function sdkInstall(): Promise<boolean> {
  try { return (await host.post('camera', 'sdk_install', {})).code === 0; } catch { return false; }
}
