// Per-model limits, as built into the official Workbench (`setting_list`), keyed by model id.
// temp: limits while printing; free: limits while idle. [min, max] °C. boxFanPct: box fan uses a 0–100 scale.
import type { Printer } from './types';

interface ModelLimits { name: string; nozzle: [number, number]; bed: [number, number]; freeNozzle: [number, number]; freeBed: [number, number]; chamber?: [number, number]; boxFanPct?: boolean }

export const MODEL_LIMITS: Record<string, ModelLimits> = {
  '20021': { name: 'Kobra 2 Pro', nozzle: [185, 260], bed: [45, 110], freeNozzle: [0, 260], freeBed: [45, 110] },
  '20022': { name: 'Kobra 2 Plus', nozzle: [185, 260], bed: [45, 90], freeNozzle: [0, 260], freeBed: [45, 90] },
  '20023': { name: 'Kobra 2 Max', nozzle: [185, 260], bed: [45, 90], freeNozzle: [0, 260], freeBed: [45, 90] },
  '20024': { name: 'Kobra 3', nozzle: [185, 300], bed: [35, 110], freeNozzle: [0, 300], freeBed: [0, 100] },
  '20025': { name: 'Kobra S1', nozzle: [185, 320], bed: [35, 120], freeNozzle: [0, 320], freeBed: [0, 120], boxFanPct: true },
  '20026': { name: 'Kobra 3 Max', nozzle: [185, 260], bed: [35, 100], freeNozzle: [0, 260], freeBed: [0, 90] },
  '20027': { name: 'Kobra 3 V2', nozzle: [185, 300], bed: [35, 110], freeNozzle: [0, 300], freeBed: [0, 110] },
  '20028': { name: 'Kobra 4', nozzle: [185, 300], bed: [35, 110], freeNozzle: [0, 300], freeBed: [0, 100] },
  '20029': { name: 'Kobra S1 Max', nozzle: [185, 350], bed: [35, 120], freeNozzle: [0, 350], freeBed: [0, 120], chamber: [0, 65], boxFanPct: true },
  '20030': { name: 'Kobra X', nozzle: [185, 300], bed: [35, 110], freeNozzle: [0, 300], freeBed: [0, 100] },
  '20031': { name: 'Kobra S1 V2', nozzle: [185, 300], bed: [35, 120], freeNozzle: [0, 300], freeBed: [0, 120], boxFanPct: true },
  '20032': { name: 'Kobra 3 Max V2', nozzle: [185, 260], bed: [35, 100], freeNozzle: [0, 260], freeBed: [0, 90] },
};
export const K2_MODELS = ['20021', '20022', '20023'];

export function limitsFor(p: Printer) {
  const m = MODEL_LIMITS[p.modelId];
  const free = p.status === 'free';
  return {
    nozzle: m ? (free ? m.freeNozzle : m.nozzle) : ([0, 320] as [number, number]),
    bed: m ? (free ? m.freeBed : m.bed) : ([0, 120] as [number, number]),
    chamber: m?.chamber ?? ([0, 65] as [number, number]),
    boxFanPct: !!m?.boxFanPct || (p.fans.boxLimit != null && p.fans.boxLimit > 3),
    /** Box (circulation) fan is controllable only with a valid limit: built-in for the S1 family, or reported by the device. */
    boxFan: !!m?.boxFanPct || (p.fans.boxLimit != null && p.fans.boxLimit > 0),
  };
}

const LEVEL_PCT = [0, 25, 50, 100];
/** Box (circulation) fan: device value → percent shown. */
export function boxFanToPct(level: number | null, pctScale: boolean): number | null {
  if (level == null || level < 0) return null;
  if (pctScale || level > 3) return Math.min(100, Math.round(level));
  return LEVEL_PCT[Math.max(0, Math.min(3, Math.round(level)))];
}
/** Box fan: percent edited → device value (percent on S1-family, level 0–3 elsewhere). */
export function pctToBoxFan(pct: number, pctScale: boolean, rawLevel: number | null): number {
  const c = Math.max(0, Math.min(100, Math.round(pct)));
  if (pctScale || (rawLevel != null && rawLevel > 3)) return c;
  return Math.max(0, Math.min(3, Math.round(c / 25)));
}
