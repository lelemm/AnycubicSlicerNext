// Rules of the send sheet, as the official "Start Print" dialog 2.0.0.7 (PRINT-SEND-FLOW.md §5, §6, §8).
import type { JobFilament, PrintJob } from '../host/print';
import type { Printer } from './types';

const feat = (p: Printer, k: string) => Number(p.features[k]) === 1;

/** Options the printer record reports (`features`). Time-lapse also needs a camera ("Camera not connected"). */
export function printOptions(p: Printer) {
  return {
    auto_leveling: feat(p, 'auto_leveling_support'),
    vibration_compensation: feat(p, 'vibration_compensation_support'),
    flow_calibration: feat(p, 'flow_calibration_support'),
    camera_timelapse: feat(p, 'camera_timelapse_support'),
    camera: p.hasCamera,
    gcode3mf: feat(p, 'gcode_3mf_support'),
  };
}
export type OptionKey = 'auto_leveling' | 'vibration_compensation' | 'flow_calibration' | 'camera_timelapse';
export const OPTION_KEYS: OptionKey[] = ['auto_leveling', 'vibration_compensation', 'flow_calibration', 'camera_timelapse'];

/** With no memory for the printer the official dialog turns bed leveling on and AI detection off. */
export function defaultOptions(): Record<OptionKey, number> {
  return { auto_leveling: 1, vibration_compensation: 0, flow_calibration: 0, camera_timelapse: 0 };
}

/** Sliced preset's printer model vs the printer's model (official check 0x180371890, PRINT-SEND-FLOW.md §6): the
 *  preset's `printer_model` (e.g. "Anycubic Kobra X") against the cloud record's `model_name`, compared as exact strings
 *  (the official function's comparison details were not decoded; equality is the reading of "≠"). */
export function modelMismatch(job: PrintJob, p: Printer): boolean {
  return (job.printer_model || '') !== (p.properties.modelName ?? p.model ?? '');
}

/** One loaded ACE slot. `amsIndex` is what the order carries: `4 * boxPosition + slotIndex`, 0-based, where
 *  boxPosition is the box's place in the printer's box list — not its `id`, which is -1 on a real Kobra X — and
 *  every listed box takes four numbers (official 0x181455190, PRINT-SEND-FLOW.md §11). `box` is that position. */
export interface SlotChoice { key: string; box: number; index: number; amsIndex: number; type: string; color: [number, number, number] }
export function loadedSlots(p: Printer): SlotChoice[] {
  const out: SlotChoice[] = [];
  p.boxes.forEach((b, pos) => {
    for (const s of b.slots)
      if (s.status !== 4 && s.type && s.color)
        out.push({ key: `${pos}:${s.index}`, box: pos, index: s.index, amsIndex: pos * 4 + s.index, type: s.type, color: s.color });
  });
  return out;
}

/** With a multi-colour box connected the official dialog maps EVERY filament of the plate to a slot, also when
 *  there is only one, and sends `ams_info` (§11). Without a box only a single-filament job can be sent. */
export const needsMapping = (slots: SlotChoice[]) => slots.length > 0;

const dist = (a: number[], b: number[]) => (a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2;
/** Pre-match: same material type, then nearest colour. No slot of the type: unmatched (the user must pick). */
export function prematch(filaments: JobFilament[], slots: SlotChoice[]): Record<number, string> {
  const m: Record<number, string> = {};
  for (const f of filaments) {
    const same = slots.filter((s) => s.type.toUpperCase() === (f.type || '').toUpperCase());
    same.sort((a, b) => dist(a.color, f.color) - dist(b.color, f.color));
    m[f.index] = same[0]?.key ?? '';
  }
  return m;
}

/** The message that blocks sending, or null. In the order of the official status text. */
export function blockReason(job: PrintJob, p: Printer | null, name: string, mapping: Record<number, string>, slots: SlotChoice[]): string | null {
  if (!p) return 'print.block.noPrinter';
  if (p.status === 'offline') return 'print.block.offline';
  if (p.status === 'busy') return 'print.block.busy';
  if (!p.loaded) return 'print.block.loading';
  if (modelMismatch(job, p)) return 'print.block.model';
  if (job.filaments.length >= 2 && !slots.length) return 'print.block.noAce';
  if (needsMapping(slots) && job.filaments.some((f) => !mapping[f.index])) return 'print.block.assign';
  if (printOptions(p).gcode3mf && !job.has_3mf) return 'print.block.no3mf';
  if (!name.trim()) return 'print.block.name';
  return null;
}
