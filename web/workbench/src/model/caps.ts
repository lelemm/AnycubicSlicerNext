// What the selected printer allows right now. All enable/disable rules live here; they follow the
// official Workbench 2.0.0.7 rules (see HOST-CONTRACT.md §5).
import type { Printer } from './types';

export const isOnline = (p: Printer) => p.status !== 'offline';
export const isPrinting = (p: Printer) => p.status === 'busy' && !!p.job;
export const isIdle = (p: Printer) => p.status === 'free';
const feat = (p: Printer, k: string) => Number(p.features[k]) === 1;
export const KOBRA_X = '20030';

/** Assist options the printer reports (from properties.assistant_settings). */
export function assistOptions(p: Printer): { option: number; value: number }[] {
  let v = p.properties.assistant_settings;
  if (v && !Array.isArray(v) && Array.isArray(v.value)) v = v.value;
  if (!Array.isArray(v)) return [];
  return v.map((x: any) => ({ option: Number(x.option), value: Number(x.value ?? x.status ?? 0) }));
}

export function isKxLocked(p: Printer) {
  if (p.modelId !== KOBRA_X && !/kobra x/i.test(p.model)) return false;
  return !!p.job && (p.job.state === 'preheating' || p.job.state === 'purging');
}

export function caps(p: Printer) {
  const online = isOnline(p);
  const job = p.job;
  const st = job?.state;
  const transient = st === 'pausing' || st === 'resuming' || st === 'stopping';
  const kxLock = isKxLocked(p);
  return {
    pause: online && !!job && (st === 'printing' || st === 'preheating') && !(st === 'preheating' && /kobra s1/i.test(p.model)),
    resume: online && !!job && st === 'paused',
    stop: online && !!job && !transient && st !== 'finished' && st !== 'stopped' && st !== 'failed',
    skip: online && !!job && (st === 'printing' || st === 'paused'),
    // Cloud: the model must list function id 48 (part skip); LAN: always offered (decided by the file's object list).
    skipVisible: p.source === 'lan' || (Array.isArray(p.properties.type_function_ids) && p.properties.type_function_ids.map(Number).includes(48)),
    control: online,
    nozzleBed: online && feat(p, 'preheating_support') && !kxLock,
    fans: online && !kxLock,
    lights: online && p.lights.length > 0,
    material: online && p.boxes.length + (p.rack ? 1 : 0) > 0,
    editSlot: online && !isPrinting(p),
    drying: online && p.boxes.length > 0,
    ai: p.source === 'cloud' && online && isIdle(p) && 'fod_support' in p.features,
    aiVisible: p.source === 'cloud' && 'fod_support' in p.features,
    calibration: online && isIdle(p) && feat(p, 'calibration_support'),
    calibrationVisible: feat(p, 'calibration_support'),
    assist: online && assistOptions(p).length > 0,
    assistVisible: assistOptions(p).length > 0,
    axis: p.source === 'lan' && online && isIdle(p),
    camera: p.hasCamera, // LAN: HTTP-FLV from the printer; cloud: Agora through the host's helper (CameraCard)
    firmware: p.source === 'cloud',
    queue: p.source === 'cloud' && Number(p.properties.is_queue_task) === 1,
    speed: online && isPrinting(p) && !!job && job.speedMode != null && job.speedMode !== 0,
  };
}
