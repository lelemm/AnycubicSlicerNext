// Application state: login, the unified printer list (cloud + LAN), the selected printer,
// and the single `send()` entry point for device commands.
import { computed, reactive, ref } from 'vue';
import { host, readLogin, registerStatusNotify, type LoginState } from '../host/bridge';
import { readLanList, writeLanList } from '../host/lanPair';
import { cloud, cloudAvailable, initCloud, isOk } from '../host/cloud';
import { CloudChannel, LanChannel, buildPayload, lanReportTopic, newMsgId, parseTopic, webTopic, type ReportEnvelope } from '../host/mqtt';
import { COMMANDS, type CommandArgs, type CommandName } from '../host/commands';
import { applyProject, applyReport, boxFrom, statusFromCloud, statusFromLan, toRgb } from './reports';
import { emptyPrinter, type Printer } from './types';
import { K2_MODELS } from './limits';
import { initPrint } from '../host/print';

export const login = ref<LoginState>({ loggedIn: false, user: null, token: null });
export const booted = ref(false);
export const printers = reactive(new Map<string, Printer>());
export const selectedKey = ref<string | null>(null);
export const cloudLinked = ref(false);
/** Error code → {text, help_url}, from the cloud reason list (GET /portal/index/reason). */
export const reasons = reactive(new Map<number, { text: string; url: string }>());
export const toasts = reactive<{ id: number; kind: 'ok' | 'err' | 'info'; text: string }[]>([]);

const lanChannels = new Map<string, LanChannel>();
let cloudChannel: CloudChannel | null = null;

const ORDER: Record<string, number> = { busy: 0, free: 1, offline: 2 };
export const printerList = computed(() =>
  [...printers.values()].sort((a, b) => ORDER[a.status] - ORDER[b.status] || a.name.localeCompare(b.name)));
export const selected = computed<Printer | null>(() => (selectedKey.value ? printers.get(selectedKey.value) ?? null : null));

export function toast(kind: 'ok' | 'err' | 'info', text: string) {
  const id = Date.now() + Math.random();
  toasts.push({ id, kind, text });
  setTimeout(() => { const i = toasts.findIndex((x) => x.id === id); if (i >= 0) toasts.splice(i, 1); }, 4000);
}

// ---------------------------------------------------------------- commands
export interface SendResult { ok: boolean; reply?: unknown; msg?: string }

/** Send one command from the table to a printer, over the right transport. */
export async function send<K extends CommandName>(p: Printer, name: K, ...args: CommandArgs<K>): Promise<SendResult> {
  const built = (COMMANDS[name].build as (...a: unknown[]) => ReturnType<(typeof COMMANDS)[K]['build']>)(...args);
  if (p.status === 'offline') return { ok: false, msg: 'offline' };
  if (p.source === 'cloud') {
    if (!built.cloud) return { ok: false, msg: 'unsupported' };
    const body: Record<string, unknown> = { order_id: Number(built.cloud.order_id), printer_id: Number(p.id) };
    if (built.cloud.project_id !== undefined) body.project_id = built.cloud.project_id;
    if (built.cloud.data !== undefined && built.cloud.data !== null) body.data = built.cloud.data;
    const r = await cloud('POST', '/work/operation/sendOrder', body);
    return { ok: isOk(r), reply: r.data, msg: r.msg };
  }
  const ch = lanChannels.get(p.id);
  if (!ch) return { ok: false, msg: 'no channel' };
  const m = built.lan;
  if (!m) return { ok: false, msg: 'unsupported' };
  const res = await ch.publish(webTopic(p.modelId, p.deviceId, m.suffix), buildPayload(m.type, m.action, m.data));
  return { ok: res !== -1 };
}

// ---------------------------------------------------------------- cloud
function findByDevice(deviceId: string): Printer | undefined {
  for (const p of printers.values()) if (p.deviceId === deviceId) return p;
  return undefined;
}

type Waiter = { key: string; type: string; actions?: string[]; resolve: (e: ReportEnvelope | null) => void; timer: number };
const waiters = new Set<Waiter>();

/** Wait for the next report of `type` (optionally one of `actions`) from printer `p`; null on timeout. */
export function waitReport(p: Printer, type: string, actions?: string[], timeoutMs = 15000): Promise<ReportEnvelope | null> {
  return new Promise((resolve) => {
    const w: Waiter = { key: p.key, type, actions, resolve, timer: 0 };
    w.timer = window.setTimeout(() => { waiters.delete(w); resolve(null); }, timeoutMs);
    waiters.add(w);
  });
}

/** Every report, for components that follow a running process (calibration, firmware, feeding). */
export const reportListeners = new Set<(p: Printer, env: ReportEnvelope) => void>();

/** Called whenever a printer goes offline: nothing may keep waiting for it. */
export function onWentOffline(p: Printer) {
  p.pending = null;
  for (const w of [...waiters]) if (w.key === p.key) { waiters.delete(w); clearTimeout(w.timer); w.resolve(null); }
}

/** Mark a command as pending; it clears itself after `ms` if the printer never reacts. */
export function setPending(p: Printer, kind: NonNullable<Printer['pending']>['kind'], ms = 10000) {
  const since = Date.now();
  p.pending = { kind, since };
  setTimeout(() => { const live = printers.get(p.key); if (live?.pending?.since === since) live.pending = null; }, ms);
}

function onReport(source: 'cloud' | 'lan', topic: string, env: ReportEnvelope, lanUuid?: string) {
  const p = lanUuid ? printers.get('lan:' + lanUuid) : findByDevice(parseTopic(topic).deviceId);
  if (!p || p.source !== source) return;
  const before = { status: p.status, state: p.job?.state ?? null };
  applyReport(p, env);
  const after = { status: p.status, state: p.job?.state ?? null };
  if (after.status === 'offline' && before.status !== 'offline') onWentOffline(p);
  // The printer reacted (job state changed or the job ended): a pending pause/resume/stop is over.
  else if (p.pending && p.pending.kind !== 'forceStop' && (after.state !== before.state || !p.job)) {
    if (!(p.pending.kind === 'stop' && after.state === 'stopping')) p.pending = null;
  }
  for (const w of [...waiters]) {
    if (w.key === p.key && w.type === env.type && (!w.actions || w.actions.includes(String(env.action)))) {
      waiters.delete(w); clearTimeout(w.timer); w.resolve(env);
    }
  }
  for (const l of reportListeners) l(p, env);
}

async function loadCloudList() {
  const r = await cloud<{ printers?: any[] } | any[]>('GET', '/v5/printer/list');
  if (!isOk(r)) return;
  const list: any[] = Array.isArray(r.data) ? r.data : r.data?.printers || [];
  const seen = new Set<string>();
  for (const c of list) {
    const id = String(c.id);
    const key = 'cloud:' + id;
    seen.add(key);
    const p = printers.get(key) || emptyPrinter('cloud', id);
    p.deviceId = String(c.key || '');
    p.modelId = String(c.model_id || c.machine_type || '');
    p.name = String(c.name || '');
    p.model = String(c.model_name || c.model || '');
    p.properties.modelName = String(c.model_name ?? ''); // exact record value, for the print model check
    p.status = statusFromCloud(c.device_status, c.is_printing);
    if (c.img) p.properties.img = c.img;
    printers.set(key, p);
    if (cloudChannel && p.deviceId) cloudChannel.subscribePrinter(p.modelId, p.deviceId);
  }
  for (const k of [...printers.keys()]) if (k.startsWith('cloud:') && !seen.has(k)) printers.delete(k);
  // Busy printers: load their job once so the list can show progress.
  for (const p of [...printers.values()].filter((x) => x.source === 'cloud' && x.status === 'busy' && !x.loaded).slice(0, 10)) loadCloudHome(p, false);
}

/** /v5/printer/home for one cloud printer: job, temperatures, material, firmware, features. */
export async function loadCloudHome(p: Printer, full = true) {
  const r = await cloud('GET', '/v5/printer/home', { printer_id: p.id });
  if (!isOk(r) || !r.data?.printer) return;
  const h = r.data.printer;
  const wasOnline = p.status !== 'offline';
  p.status = statusFromCloud(h.device_status, h.is_printing);
  if (wasOnline && p.status === 'offline') onWentOffline(p);
  p.cn = h.cn_code || p.cn;
  p.properties.is_queue_task = h.is_queue_task;
  if (Array.isArray(h.type_function_ids)) p.properties.type_function_ids = h.type_function_ids;
  p.hasCamera = Number(h.has_camera) === 1 || Number(h.features?.camera_support) === 1;
  // `features` is an object here; the official SDK parser also reads a [{name, value}] list.
  if (Array.isArray(h.features)) p.features = Object.fromEntries(h.features.filter((f: any) => f && f.name).map((f: any) => [String(f.name), Number(f.value)]));
  else if (h.features) p.features = { ...h.features };
  p.properties.versionRaw = h.version || null;
  p.properties.boxVersionsRaw = h.material_shelves?.multi_color_box_version || [];
  if (h.version) p.firmware = {
    version: String(h.version.firmware_version || ''), needUpdate: Number(h.version.need_update) === 1,
    target: h.version.target_version, desc: h.version.update_desc, updateStatus: Number(h.version.update_status) || 0,
  };
  const t = h.temperature || {};
  p.temps.nozzle = { cur: t.curr_nozzle_temp ?? null, target: t.target_nozzle_temp ?? null };
  p.temps.bed = { cur: t.curr_hotbed_temp ?? null, target: t.target_hotbed_temp ?? null };
  if (t.curr_chamber_temp !== undefined) p.temps.chamber = { cur: t.curr_chamber_temp, target: t.target_chamber_temp ?? null };
  if (h.fan_speed_pct !== undefined) p.fans.model = h.fan_speed_pct;
  if (h.aux_fan_speed_pct !== undefined) p.fans.aux = h.aux_fan_speed_pct;
  if (h.box_fan_level !== undefined) p.fans.box = h.box_fan_level;
  const ms = h.material_shelves || {};
  if (Array.isArray(ms.multi_color_box)) {
    p.boxes = ms.multi_color_box.map((b: any) => boxFrom(b));
    for (const v of ms.multi_color_box_version || []) {
      const b = p.boxes.find((x) => x.id === Number(v.box_id));
      if (b) b.firmware = { version: v.firmware_version, needUpdate: Number(v.need_update) === 1, target: v.target_version, desc: v.update_desc };
    }
  }
  const ext = ms.external_shelves;
  if (ext?.slots?.[0]) { const s = ext.slots[0]; p.rack = { index: 0, type: String(s.type || ''), color: toRgb(s.color), status: Number(s.status) || 0 }; }
  if (h.statistics) p.stats = { printCount: h.statistics.print_count, totalTime: h.statistics.print_totaltime, bindTime: h.create_time };
  if (h.current_project) applyProject(p, h.current_project);
  else p.job = null;
  p.loaded = true;
  if (!full) return;
  const pr = await cloud('POST', '/v5/printer/properties/query', { printer_id: Number(p.id), properties: [] });
  if (isOk(pr) && pr.data && typeof pr.data === 'object') {
    for (const [k, v] of Object.entries(pr.data as Record<string, any>)) p.properties[k] = v && typeof v === 'object' && 'value' in v ? v.value : v;
    // As the official client: properties `camera` (0/1 or {value}) is the printer's has_camera.
    if (p.properties.camera !== undefined && p.properties.camera !== null) p.hasCamera = Number(p.properties.camera) === 1 || p.hasCamera;
  }
  // Official central init after SUBACK: temperature, fan, light, calibration, extruder and peripheral queries.
  for (const q of ['queryTemps', 'queryFans', 'queryLights', 'calibrationQuery', 'queryPeripherals'] as const) send(p, q);
}

// ---------------------------------------------------------------- LAN
function lanFromRecord(m: any): Printer | null {
  const uuid = String(m.uuid || m.deviceId || '');
  if (!uuid) return null;
  const key = 'lan:' + uuid;
  const p = printers.get(key) || emptyPrinter('lan', uuid);
  p.deviceId = String(m.deviceId || '');
  p.modelId = String(m.modeId || m.model_id || '');
  p.name = String(m.name || m.deviceName || '');
  p.model = String(m.modelName || '');
  p.ip = String(m.ip || '');
  // A LAN printer counts as offline until its MQTT link is up (the stored status is only a hint).
  if (!lanChannels.get(uuid)?.connected) p.status = 'offline';
  p.lan = { broker: String(m.broker || ''), username: m.username, password: m.password, raw: m };
  if (m.machine_mac) p.mac = String(m.machine_mac);
  if (m.version?.firmware_version) p.firmware = { version: String(m.version.firmware_version), needUpdate: false };
  if (m.create_time) p.stats = { ...(p.stats || {}), bindTime: Number(m.create_time) };
  printers.set(key, p);
  return p;
}

async function loadLanList() {
  for (const m of await readLanList()) { const p = lanFromRecord(m); if (p) connectLan(p); }
}

/** Persist a newly paired LAN printer and connect to it. */
export async function addLanPrinter(rec: Record<string, any>) {
  const list = await readLanList();
  if (list.some((e) => e.uuid === rec.uuid)) throw new Error('exists');
  list.push(rec);
  await writeLanList(list);
  const p = lanFromRecord(rec);
  if (p) { connectLan(p); await select(p.key); }
}

/** Bind a cloud printer by its 16-character CN code. */
export async function addCloudPrinter(cn: string) {
  const r = await cloud('POST', '/work/work/addprinter', { key: cn, support_fdm: '1' });
  if (!isOk(r)) return r.msg || 'error';
  await loadCloudList();
  if (r.data?.id) await select('cloud:' + r.data.id);
  return null;
}

export async function renamePrinter(p: Printer, name: string): Promise<boolean> {
  const n = name.trim().slice(0, 60);
  if (!n) return false;
  if (p.source === 'cloud') {
    const r = await cloud('POST', '/work/printer/Info', { id: Number(p.id), name: n });
    if (!isOk(r)) return false;
  } else {
    const r = await send(p, 'renameLan', n);
    if (!r.ok) return false;
    const list = await readLanList();
    for (const e of list) if (e.uuid === p.id) e.name = n;
    await writeLanList(list);
  }
  p.name = n;
  return true;
}

/** Cloud: unbind (GET /work/printer/unsetprinters?id). LAN: forget locally and disconnect. */
export async function removePrinter(p: Printer): Promise<boolean> {
  if (p.source === 'cloud') {
    const r = await cloud('GET', '/work/printer/unsetprinters', { id: p.id });
    if (!isOk(r)) return false;
  } else {
    await writeLanList((await readLanList()).filter((e) => e.uuid !== p.id));
    const ch = lanChannels.get(p.id);
    if (ch) { await ch.disconnect(); lanChannels.delete(p.id); }
  }
  printers.delete(p.key);
  selectedKey.value = null;
  const next = printerList.value[0];
  if (next) await select(next.key);
  return true;
}

function connectLan(p: Printer) {
  if (lanChannels.has(p.id) || !p.lan?.broker) return;
  const ch = new LanChannel(p.id, (topic, env) => onReport('lan', topic, env, p.id), (up) => {
    const live = printers.get(p.key);
    if (!live) return;
    live.connected = up;
    live.properties.connecting = false;
    if (!up) { live.status = 'offline'; onWentOffline(live); }
    else {
      ch.subscribe(lanReportTopic(live.modelId, live.deviceId));
      if (live.status === 'offline') live.status = 'free';
      lanQueryOnConnect(live);
    }
  });
  lanChannels.set(p.id, ch);
  p.properties.connecting = true;
  setTimeout(() => { const live = printers.get(p.key); if (live) live.properties.connecting = false; }, 30000);
  const raw = p.lan.raw as Record<string, string>;
  // As the official app: a fresh client id per connection; TLS client cert/key from the stored printer record.
  ch.connect({ uuid: p.id, broker: p.lan.broker, username: p.lan.username, password: p.lan.password, clientId: newMsgId(),
    certificate: raw.devicecrt || '', privateKey: raw.devicepk || '' });
}

/** LAN queries after connecting (official queryLanDeviceOnConnect + queryLanMaterialsOnConnect). */
function lanQueryOnConnect(p: Printer) {
  for (const q of ['queryLastWill', 'queryStatus', 'queryInfo', 'queryTemps', 'queryFans', 'queryLights', 'queryPeripherals',
    'queryProperties', 'queryPrint', 'queryNet', 'queryStatistics', 'queryBoxes', 'queryRack'] as const) send(p, q);
}

// ---------------------------------------------------------------- boot
export async function boot(language: string) {
  login.value = await readLogin();
  registerStatusNotify('status_notify', async () => {
    login.value = await readLogin();
    if (login.value.loggedIn) { await startCloudChannel(); loadCloudList(); return; }
    // Signed out: the host has closed the cloud MQTT connection; drop cloud printers, keep LAN ones.
    cloudChannel = null; cloudLinked.value = false;
    for (const k of [...printers.keys()]) if (k.startsWith('cloud:')) printers.delete(k);
    if (selectedKey.value?.startsWith('cloud:')) { const first = printerList.value[0]; selectedKey.value = null; if (first) await select(first.key); }
  });
  await initCloud(language, () => { login.value = { loggedIn: false, user: null, token: null }; });
  cloudOffered.value = cloudAvailable();
  if (login.value.loggedIn && cloudAvailable()) {
    await startCloudChannel();
    await loadCloudList();
  }
  if (cloudAvailable()) loadReasons();
  await loadLanList();
  const first = printerList.value[0];
  if (first && !selectedKey.value) await select(first.key);
  booted.value = true;
  // A sliced plate the user clicked "Print" for (the host may hand it over before this page was loaded).
  await initPrint();
}

/** Cloud MQTT: started at boot when signed in, or after signing in from the host. */
async function startCloudChannel() {
  if (cloudChannel || !cloudAvailable()) return;
  cloudChannel = new CloudChannel((topic, env) => onReport('cloud', topic, env), (up) => {
    cloudLinked.value = up;
  });
  await cloudChannel.start();
}

/** Ask the host to open its sign-in dialog, or to sign out (only offered when the host provides the cloud). */
export function accountAction(action: 'login' | 'logout') { host.post('account', action, {}).catch(() => undefined); }
/** True when the host provides the cloud (set at boot). */
export const cloudOffered = ref(false);

export async function select(key: string) {
  selectedKey.value = key;
  const p = printers.get(key);
  if (p?.source === 'cloud') await loadCloudHome(p);
}

export function forgetCloudToken() { login.value = { loggedIn: false, user: null, token: null }; }

/** Send a query and return its answer: the cloud HTTP reply when it carries the data, else the next matching report. */
export async function ask<K extends CommandName>(p: Printer, name: K, reportType: string, actions: string[], pick: (d: any) => any, timeoutMs = 15000, ...args: CommandArgs<K>): Promise<any> {
  const wait = waitReport(p, reportType, actions, timeoutMs);
  const r = await send(p, name, ...args);
  if (!r.ok) return null;
  const direct = r.reply != null ? pick(r.reply) ?? pick((r.reply as any)?.data) : null;
  if (direct != null) return direct;
  const env = await wait;
  return env ? pick(env.data) : null;
}

async function loadReasons() {
  const r = await cloud<any>('GET', '/portal/index/reason');
  const list: any[] = Array.isArray(r.data) ? r.data : r.data?.list || [];
  if (!isOk(r)) return;
  for (const e of list) {
    const code = Number(e.reason ?? e.code);
    if (Number.isFinite(code)) reasons.set(code, { text: String(e.desc || e.desc_en || ''), url: String(e.help_url || '') });
  }
}

// ---------------------------------------------------------------- stopping a print
export const K2_STOP_CONFIRM_MS = 15000;
const K2_STOP_POLL_MS = 400;

export function isK2(p: Printer) {
  return K2_MODELS.includes(p.modelId) || /kobra\s*2/i.test(p.model);
}

/** The official client's test for "the normal stop worked" (TaskModuleV3.isK2NormalStopSucceeded):
 *  the job is gone or ended, or the printer is (still) busy without reporting "stopping".
 *  Note the last clause: if the printer sends no report at all, the official client treats the stop as done. */
export function k2StopConfirmed(p: Printer): boolean {
  const j = p.job;
  if (!j) return true;
  if (j.state === 'finished' || j.state === 'stopped' || j.state === 'failed') return true;
  if (j.state === 'stopping') return false;
  return p.status === 'busy';
}

export type StopOutcome = 'sent' | 'confirmed' | 'forced' | 'failed' | 'offline';

/** End the running print. Kobra 2 on the cloud: order 4, then up to 15 s waiting for confirmation (polled
 *  every 400 ms); if order 4 is refused or not confirmed, order 44 (forced stop) is sent exactly once. */
export async function stopPrint(p: Printer): Promise<StopOutcome> {
  const taskId = p.job?.taskId || '';
  const k2 = p.source === 'cloud' && isK2(p);
  setPending(p, 'stop', k2 ? K2_STOP_CONFIRM_MS + 15000 : 10000);
  const r = await send(p, 'stop', taskId);
  if (!k2) { if (!r.ok) p.pending = null; return r.ok ? 'sent' : 'failed'; }
  let confirmed = false;
  if (r.ok) {
    const start = Date.now();
    while (Date.now() - start < K2_STOP_CONFIRM_MS) {
      if (p.status === 'offline') return 'offline';
      if (k2StopConfirmed(p)) { confirmed = true; break; }
      await new Promise((res) => setTimeout(res, K2_STOP_POLL_MS));
    }
  }
  if (confirmed) { p.pending = null; return 'confirmed'; }
  if (p.status === 'offline') return 'offline';
  p.pending = { kind: 'forceStop', since: Date.now() };
  const f = await send(p, 'forceStop', taskId);
  if (f.ok) await loadCloudHome(p, false);
  const since = p.pending?.since;
  setTimeout(() => { if (p.pending?.since === since) p.pending = null; }, 2000);
  return f.ok ? 'forced' : 'failed';
}

/** Pause / resume with a pending state that clears on the printer's reaction, offline, or after 10 s. */
export async function pauseResume(p: Printer, resume: boolean): Promise<boolean> {
  setPending(p, resume ? 'resume' : 'pause');
  const r = await send(p, resume ? 'resume' : 'pause', p.job?.taskId || '');
  if (!r.ok) p.pending = null;
  return r.ok;
}
