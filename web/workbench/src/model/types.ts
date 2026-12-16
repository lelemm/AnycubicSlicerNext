import type { Source } from '../host/commands';

export type Status = 'free' | 'busy' | 'offline';
export type JobState = 'purging' | 'checking' | 'waiting' | 'printing' | 'paused' | 'pausing' | 'resuming' | 'stopping' | 'preheating' | 'failed' | 'finished' | 'stopped' | 'downloading' | 'unknown';

export interface Temp { cur: number | null; target: number | null }

export interface Slot {
  index: number;
  type: string;
  color: [number, number, number] | null;
  status: number; // 5 = loaded with known material (as reported); 0 = empty
  name?: string;
}

export interface Drying { status: number; targetTemp: number; duration: number; remain: number }

export interface Box {
  id: number;
  modelId?: number;
  status?: number;
  temp: number | null;
  humidity: number | null;
  loadedSlot: number | null;
  autoFeed: boolean;
  drying: Drying;
  slots: Slot[];
  firmware?: { version?: string; needUpdate?: boolean; target?: string; desc?: string };
}

export interface Job {
  taskId: string | null;
  name: string;
  progress: number;          // 0..100
  layer: number | null;
  totalLayers: number | null;
  remainMin: number | null;
  elapsedMin: number | null;
  state: JobState;
  thumbnail: string | null;
  speedMode: number | null;
  speedOptions: { mode: number; title: string }[];
  updatedAt: number;         // ms, when remainMin was received
}

export interface Light { type: number; status: number; brightness: number }

export interface Firmware {
  version: string;
  needUpdate: boolean;
  target?: string;
  desc?: string;
  updateStatus?: number;
  progress?: number;
}

export interface PrinterError { code: number; message: string; file?: string; at: number }

export interface Printer {
  key: string;            // unique: `${source}:${id}`
  source: Source;
  id: string;             // cloud printer_id, or LAN uuid
  deviceId: string;       // cloud device key / LAN deviceId (topic segment)
  modelId: string;        // numeric model id as string (topic segment)
  name: string;
  model: string;
  status: Status;
  ip?: string;
  cn?: string;
  mac?: string;
  firmware: Firmware | null;
  job: Job | null;
  temps: { nozzle: Temp; bed: Temp; chamber: Temp | null };
  fans: { model: number | null; aux: number | null; box: number | null; boxLimit: number | null };
  lights: Light[];
  boxes: Box[];
  rack: Slot | null;
  features: Record<string, number>;
  properties: Record<string, any>;
  hasCamera: boolean;
  connected: boolean;     // LAN: MQTT link up; cloud: cloud MQTT up
  /** A command was sent and the UI waits for the printer to act on it (e.g. 'stop', 'pause'). Cleared by the
   *  printer's next state change, by going offline, or by a timeout — never left spinning. */
  pending: { kind: 'stop' | 'pause' | 'resume' | 'forceStop'; since: number } | null;
  loaded: boolean;        // detail data received at least once
  error: PrinterError | null;
  stats?: { printCount?: number | null; totalTime?: string; totalMinutes?: number | null; materialGrams?: number | null; bindTime?: number };
  lan?: { broker: string; username?: string; password?: string; clientId?: string; raw: Record<string, unknown> };
}

export function emptyPrinter(source: Source, id: string): Printer {
  return {
    key: `${source}:${id}`, source, id, deviceId: '', modelId: '', name: '', model: '', status: 'offline',
    firmware: null, job: null,
    temps: { nozzle: { cur: null, target: null }, bed: { cur: null, target: null }, chamber: null },
    fans: { model: null, aux: null, box: null, boxLimit: null },
    lights: [], boxes: [], rack: null, features: {}, properties: {}, hasCamera: false,
    connected: false, loaded: false, error: null, pending: null,
  };
}
