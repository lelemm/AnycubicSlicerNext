// "Print" from the slicer: the host hands over a sliced plate (module `print`), this page lets the user pick the
// printer and options, and the host uploads and starts it natively (the page never sees credentials).
// Host resources: print/job (GET), print/send, print/discard, print/job_call, print/progress_call (callbacks).
import { ref } from 'vue';
import { host } from './bridge';

export interface JobFilament { index: number; color: [number, number, number]; type: string }
export interface PrintJob {
  id: string;
  task_name: string;
  printer_model: string;
  filaments: JobFilament[];
  has_3mf: boolean;
  size: number;
}
export type PrintStep = 'lock' | 'upload' | 'register' | 'parse' | 'start' | 'done';
export interface PrintProgress { job_id: string; step: PrintStep; state: 'running' | 'error' | 'done'; percent?: number; msg?: string; failed_step?: PrintStep; task_id?: number }

export interface AmsEntry { paint_index: number; ams_index: number; paint_color: number[]; ams_color: number[]; material_type: string }
export interface SendArgs {
  job_id: string;
  printer_id: number;
  task_name: string;
  use_3mf: boolean;
  settings: { auto_leveling: number; vibration_compensation: number; flow_calibration: number; camera_timelapse: number };
  ams: AmsEntry[];
}

export const printJob = ref<PrintJob | null>(null);
export const printProgress = ref<PrintProgress | null>(null);
export const printOffered = ref(false);

async function loadJob() {
  try {
    const r = await host.get<{ job: PrintJob | null; busy: boolean; last: PrintProgress | Record<string, never> }>('print', 'job');
    if (r.code !== 0 && r.code !== undefined) return;
    printJob.value = r.data?.job ?? null;
    const last = r.data?.last as PrintProgress | undefined;
    printProgress.value = r.data?.busy && last && last.job_id ? last : null;
  } catch { /* host without the print module */ }
}

/** Registers the host callbacks and reads a job that is already waiting (the page may load after the click). */
export async function initPrint() {
  const w = window as unknown as Record<string, unknown>;
  w.acnext_print_job = () => { loadJob(); };
  w.acnext_print_progress = (p: PrintProgress) => { if (p && typeof p === 'object') printProgress.value = p; };
  try {
    const a = await host.post('print', 'job_call', { script: 'window.acnext_print_job' });
    await host.post('print', 'progress_call', { script: 'window.acnext_print_progress' });
    printOffered.value = a.code === 0 || a.code === undefined;
  } catch { printOffered.value = false; }
  if (printOffered.value) await loadJob();
}

export async function sendPrint(args: SendArgs): Promise<{ ok: boolean; msg?: string }> {
  try {
    const r = await host.post<{ msg?: string } | number>('print', 'send', args);
    return { ok: r.code === 0, msg: typeof r.data === 'object' && r.data ? r.data.msg : undefined };
  } catch (e) {
    return { ok: false, msg: String(e) };
  }
}

export async function discardPrint() {
  const j = printJob.value;
  printJob.value = null;
  printProgress.value = null;
  if (j) await host.post('print', 'discard', { job_id: j.id }).catch(() => undefined);
}
