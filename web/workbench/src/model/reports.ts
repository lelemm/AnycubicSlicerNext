// Applies MQTT reports ({type, action, state, code, data}) and cloud REST objects to our Printer model.
// The same report format arrives from the cloud bridge and from LAN printers.
import type { Box, Job, JobState, Printer, Slot, Status } from './types';
import type { ReportEnvelope } from '../host/mqtt';

const num = (v: unknown): number | null => {
  if (v === undefined || v === null || v === '') return null;
  const n = Number(v);
  return Number.isFinite(n) ? n : null;
};

export function statusFromCloud(deviceStatus: unknown, isPrinting: unknown): Status {
  if (Number(deviceStatus) !== 1) return 'offline';
  return Number(isPrinting) === 2 ? 'busy' : 'free';
}

export function statusFromLan(p: { status?: unknown; is_printing?: unknown; device_status?: unknown }): Status {
  const s = String(p.status || '').toLowerCase();
  if (s === 'free' || s === 'online') return Number(p.is_printing) === 1 ? 'busy' : 'free';
  if (s === 'busy' || s === 'printing') return 'busy';
  if (s === 'offline') return 'offline';
  return statusFromCloud(p.device_status, p.is_printing);
}

/** LAN print `state` strings and cloud print_status/pause codes → one JobState. */
export function jobStateFrom(stateStr: unknown, printStatus: unknown, pause: unknown): JobState {
  const s = String(stateStr || '').toLowerCase();
  const map: Record<string, JobState> = {
    printing: 'printing', paused: 'paused', pausing: 'pausing', resuming: 'resuming', stoping: 'stopping', stopping: 'stopping',
    stoped: 'stopped', stopped: 'stopped', failed: 'failed', finished: 'finished', complete: 'finished', preheating: 'preheating',
    downloading: 'downloading', checking: 'checking', waiting: 'waiting', resumed: 'printing', nozzle_purging: 'purging',
  };
  if (map[s]) return map[s];
  const pz = Number(pause);
  if (pz === 1) return 'paused';
  if (pz === 2) return 'pausing';
  if (pz === 3) return 'resuming';
  if (pz === 4) return 'stopping';
  if (pz === 5) return 'waiting';
  const ps = Number(printStatus);
  if (ps === 1) return 'printing';
  if (ps === 2) return 'finished';
  if (ps === 3) return 'stopped';
  if (ps === 4) return 'downloading';
  if (ps === 5 || ps === 15) return 'checking';
  if (ps === 6) return 'preheating';
  if (ps === 27) return 'purging';
  if (ps > 6) return 'printing';
  return 'unknown';
}

export function toRgb(c: unknown): [number, number, number] | null {
  if (Array.isArray(c) && c.length >= 3) return [Number(c[0]) | 0, Number(c[1]) | 0, Number(c[2]) | 0];
  if (typeof c === 'string' && /^#?[0-9a-f]{6}/i.test(c)) {
    const h = c.replace('#', '');
    return [parseInt(h.slice(0, 2), 16), parseInt(h.slice(2, 4), 16), parseInt(h.slice(4, 6), 16)];
  }
  return null;
}

function slotFrom(s: any, i: number): Slot {
  return { index: num(s?.index) ?? i, type: String(s?.type || ''), color: toRgb(s?.color), status: num(s?.status) ?? 0, name: s?.name };
}

export function boxFrom(b: any, prev?: Box): Box {
  const ds = b?.drying_status || {};
  return {
    id: num(b?.id) ?? 0,
    modelId: num(b?.model_id) ?? undefined,
    status: num(b?.status) ?? undefined,
    temp: num(b?.temp) ?? prev?.temp ?? null,
    humidity: num(b?.humidity) ?? prev?.humidity ?? null,
    loadedSlot: b?.loaded_slot === undefined ? prev?.loadedSlot ?? null : num(b.loaded_slot),
    autoFeed: b?.auto_feed === undefined ? !!prev?.autoFeed : Number(b.auto_feed) === 1,
    drying: {
      status: num(ds.status) ?? prev?.drying.status ?? 0,
      targetTemp: num(ds.target_temp) ?? prev?.drying.targetTemp ?? 0,
      duration: num(ds.duration) ?? prev?.drying.duration ?? 0,
      remain: num(ds.remain_time) ?? prev?.drying.remain ?? 0,
    },
    slots: Array.isArray(b?.slots) ? b.slots.map(slotFrom) : prev?.slots ?? [],
    firmware: prev?.firmware,
  };
}

function applyBoxes(p: Printer, list: any[]) {
  p.boxes = list.map((b) => boxFrom(b, p.boxes.find((x) => x.id === Number(b?.id))));
}

function applyTemps(p: Printer, d: any) {
  if (!d) return;
  if (d.curr_nozzle_temp !== undefined) p.temps.nozzle.cur = num(d.curr_nozzle_temp);
  if (d.target_nozzle_temp !== undefined) p.temps.nozzle.target = num(d.target_nozzle_temp);
  if (d.curr_hotbed_temp !== undefined) p.temps.bed.cur = num(d.curr_hotbed_temp);
  if (d.target_hotbed_temp !== undefined) p.temps.bed.target = num(d.target_hotbed_temp);
  if (d.curr_chamber_temp !== undefined || d.target_chamber_temp !== undefined) {
    p.temps.chamber = p.temps.chamber || { cur: null, target: null };
    if (d.curr_chamber_temp !== undefined) p.temps.chamber.cur = num(d.curr_chamber_temp);
    if (d.target_chamber_temp !== undefined) p.temps.chamber.target = num(d.target_chamber_temp);
  }
}

function applyFans(p: Printer, d: any) {
  if (!d) return;
  const v = (x: unknown) => { const n = num(x); return n === null || n < 0 ? null : n; };
  if (d.fan_speed_pct !== undefined) p.fans.model = v(d.fan_speed_pct);
  if (d.aux_fan_speed_pct !== undefined) p.fans.aux = v(d.aux_fan_speed_pct);
  if (d.box_fan_level !== undefined) p.fans.box = v(d.box_fan_level);
  // Limit is reported as [min, max]; we keep the max. A missing/empty limit means no controllable box fan.
  if (d.box_fan_level_limit !== undefined) p.fans.boxLimit = Array.isArray(d.box_fan_level_limit) ? num(d.box_fan_level_limit[1]) : num(d.box_fan_level_limit);
}

/** Merge a project object (cloud current_project / LAN print data) into the job. */
export function applyProject(p: Printer, d: any, stateStr?: string) {
  if (!d) return;
  const prev: Job | null = p.job;
  const job: Job = prev ? { ...prev } : {
    taskId: null, name: '', progress: 0, layer: null, totalLayers: null, remainMin: null, elapsedMin: null,
    state: 'unknown', thumbnail: null, speedMode: null, speedOptions: [], updatedAt: Date.now(),
  };
  const tid = d.taskid ?? d.task_id ?? d.id;
  if (tid !== undefined && tid !== null && String(tid) !== '0') job.taskId = String(tid);
  const name = d.filename ?? d.name ?? d.gcode_name;
  if (name) job.name = String(name);
  if (d.progress !== undefined) job.progress = Math.max(0, Math.min(100, num(d.progress) ?? 0));
  if (d.curr_layer !== undefined) job.layer = num(d.curr_layer);
  if (d.total_layers !== undefined) job.totalLayers = num(d.total_layers);
  if (d.remain_time !== undefined) {
    let r = num(d.remain_time);
    // Cloud sends remain_time in minutes, but the official client guards against seconds: if it is more than
    // three times the sliced estimate (seconds) in minutes, it is taken as seconds.
    const est = num(d.estimate);
    if (r != null && est && r > Math.ceil(est / 60) * 3) r = r / 60;
    job.remainMin = r; job.updatedAt = Date.now();
  }
  if (d.print_time !== undefined) job.elapsedMin = num(d.print_time);
  const img = d.model_image ?? d.img ?? d.image_id ?? d.thumbnail;
  if (img) job.thumbnail = String(img);
  if (d.print_speed_mode !== undefined) job.speedMode = num(d.print_speed_mode);
  const opts = d.print_speed_model_des;
  if (Array.isArray(opts)) job.speedOptions = opts.map((o: any) => ({ mode: Number(o.print_speed_mode), title: String(o.title || '') }));
  const st = jobStateFrom(stateStr ?? d.state, d.print_status, d.pause);
  if (st !== 'unknown') job.state = st;
  else if (job.state === 'unknown') job.state = 'printing';
  p.job = job;
}

export const ERROR_BLACKLIST = new Set([11401, 11402, 10502, 10348, 10349, 10347, 11305, 11306, 11307, 11308, 11309, 11400, 11404, 11408, 11409, 11410, 11810, 10609, 10601, 11501, 11601]);

const ENDED: JobState[] = ['finished', 'stopped'];

/** Apply one MQTT report. Returns true if something changed that the UI should know about. */
export function applyReport(p: Printer, env: ReportEnvelope): void {
  const d = env.data;
  switch (env.type) {
    case 'info': {
      if (!d) break;
      const nm = d.printerName ?? d.printer_name;
      if (nm && p.source === 'lan') p.name = String(nm);
      const fw = d.firmware_version ?? d.machine_version ?? d.version;
      if (fw && typeof fw === 'string') p.firmware = { ...(p.firmware || { needUpdate: false }), version: fw } as Printer['firmware'];
      const mac = d.machine_mac ?? d.mac;
      if (mac) p.mac = String(mac);
      if (d.urls?.rtspUrl) p.properties.viewUrl = String(d.urls.rtspUrl);
      if (d.print_count !== undefined || d.print_total_minutes !== undefined) p.stats = { ...(p.stats || {}), printCount: num(d.print_count) ?? p.stats?.printCount, totalMinutes: num(d.print_total_minutes) ?? p.stats?.totalMinutes, materialGrams: num(d.material_used_gram_value ?? d.material_used_value) ?? p.stats?.materialGrams };
      if (env.action === 'net' || env.action === 'statistic-query') break;
      if (d.ip) p.ip = String(d.ip);
      if (d.features && typeof d.features === 'object') p.features = { ...p.features, ...d.features };
      if (d.temp) applyTemps(p, d.temp);
      if (d.state !== undefined || d.is_printing !== undefined) p.status = statusFromLan({ status: d.state, is_printing: d.is_printing, device_status: 1 });
      if (d.project) applyProject(p, d.project);
      else if (p.status === 'free') p.job = null;
      p.hasCamera = p.hasCamera || Number(p.features.camera_support) === 1;
      p.loaded = true;
      break;
    }
    case 'status': {
      const s = String(env.state || '').toLowerCase();
      if (s === 'busy' || s === 'free') p.status = s as Status;
      if (s === 'offline') p.status = 'offline';
      if (s === 'free' && p.job && ['finished', 'stopped', 'failed'].includes(p.job.state)) p.job = null;
      if (d && d.action_type !== undefined) p.properties.actionType = num(d.action_type);
      break;
    }
    case 'lastWill': {
      const s = String(env.state || '').toLowerCase();
      if (s === 'offline') p.status = 'offline';
      else if (s === 'busy' || s === 'free') p.status = s as Status;
      else if (s === 'online' && p.status === 'offline') p.status = 'free';
      break;
    }
    case 'print': {
      if (d) applyProject(p, d, env.state);
      const okCode = env.code === undefined || env.code === 200 || env.code === 0;
      // A finished/stopped report ends the job and frees the printer (the official LAN handler sets is_printing 0 too).
      if (p.job && ENDED.includes(p.job.state) && okCode) { p.job = null; if (p.status === 'busy') p.status = 'free'; }
      if (p.job && p.status !== 'offline') p.status = 'busy';
      break;
    }
    case 'tempature': applyTemps(p, d); break;
    case 'fan': applyFans(p, d); break;
    case 'light': if (Array.isArray(d?.lights)) p.lights = d.lights.map((l: any) => ({ type: Number(l.type), status: Number(l.status), brightness: Number(l.brightness) })); break;
    case 'peripherie': if (d) { if (d.camera !== undefined) p.hasCamera = Number(d.camera) === 1; } break;
    case 'aiSettings': if (d?.ai_settings) p.properties.ai_settings = d.ai_settings; break;
    case 'multiColorBox': if (Array.isArray(d?.multi_color_box)) applyBoxes(p, d.multi_color_box); break;
    case 'extfilbox': if (d) p.rack = slotFrom(d.slots?.[0] ?? d, 0); break;
    case 'properties': if (d && typeof d === 'object' && !Array.isArray(d)) { p.properties = { ...p.properties, ...d }; if (d.camera !== undefined) p.hasCamera = Number(d.camera?.value ?? d.camera) === 1 || p.hasCamera; } break;
    case 'ota': if (d && p.firmware) { if (d.progress !== undefined) p.firmware.progress = num(d.progress) ?? undefined; if (d.status !== undefined) p.firmware.updateStatus = num(d.status) ?? undefined; } break;
    default: break;
  }
  // Device error codes 10000–19999 surface as a notification (minus the official blacklist).
  const code = Number(env.code);
  if (Number.isFinite(code) && code >= 10000 && code < 20000 && !ERROR_BLACKLIST.has(code) && !(env.type === 'set' && env.action === 'factoryReset')) {
    p.error = { code, message: String(env.msg || d?.msg || ''), file: p.job?.name || d?.filename, at: Date.now() };
  }
}
