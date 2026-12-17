// THE device command table. Every order this app can send to a printer is listed here, once,
// with the exact cloud order (POST /work/operation/sendOrder) and the exact LAN MQTT message
// (topic suffix + {type, action, data}) that the official Workbench 2.0.0.7 sends for the same action.
// Nothing outside this file builds device payloads. See HOST-CONTRACT.md §4.
//
// `destructive: true` means the UI must ask for confirmation before sending.

export type Source = 'cloud' | 'lan';

export interface CloudOrder { order_id: number | string; data?: unknown; project_id?: string | number }
export interface LanMessage { suffix: string; type: string; action: string; data: unknown }
/** `null` = this transport has no such command (the UI must not offer it). */
export interface BuiltCommand { cloud: CloudOrder | null; lan: LanMessage | null }

const validTask = (t: unknown) => {
  if (t === undefined || t === null) return false;
  const s = String(t).trim();
  return s !== '' && s !== '0' && s !== 'undefined' && s !== 'null';
};

interface Def<A extends unknown[]> {
  destructive?: boolean;
  build: (...a: A) => BuiltCommand;
}
function def<A extends unknown[]>(d: Def<A>) { return d; }

function jobOrder(order_id: number, taskId: string): CloudOrder {
  const o: CloudOrder = { order_id };
  const n = Number(taskId);
  if (validTask(taskId) && Number.isFinite(n)) o.project_id = n;
  return o;
}

const lan = (suffix: string, action: string, data: unknown = null, type = suffix): LanMessage => ({ suffix, type, action, data });

export interface TempArgs { nozzle?: number; bed?: number; chamber?: number }
export interface FanEntry { fan_speed_pct?: number; aux_fan_speed_pct?: number; box_fan_level?: number }
export interface PrintSettings {
  target_nozzle_temp?: number; target_hotbed_temp?: number; target_chamber_temp?: number;
  fan_speed_pct?: number; aux_fan_speed_pct?: number; box_fan_level?: number; print_speed_mode?: number; light?: 0 | 1;
}
export interface AiSettings { status: number; type: number; count: number; sensitivity_level: number[]; notice_type: number[] }
export interface SlotInfo { index: number; type: string; color: [number, number, number]; extra?: Record<string, unknown> }

export const COMMANDS = {
  // ---- print job ----
  // Cloud: the task card sends {order_id, printer_id, project_id:Number(taskId)} (project_id only if numeric).
  pause: def({ build: (taskId: string) => ({ cloud: jobOrder(2, taskId), lan: lan('print', 'pause', { taskid: `${taskId}` }) }) }),
  resume: def({ build: (taskId: string) => ({ cloud: jobOrder(3, taskId), lan: lan('print', 'resume', { taskid: `${taskId}` }) }) }),
  /** Kobra 2 family, cloud only: forced stop, sent once when a normal stop (4) was refused or not confirmed within 15 s. */
  forceStop: def({ destructive: true, build: (taskId: string): BuiltCommand => ({ cloud: jobOrder(44, taskId), lan: null }) }),
  stop: def({ destructive: true, build: (taskId: string) => ({ cloud: jobOrder(4, taskId), lan: lan('print', 'stop', { taskid: `${taskId}` }) }) }),
  /** Change settings of the running job (temperatures, fans, speed, camera light). Only the changed keys are sent. */
  printUpdate: def({
    build: (taskId: string | null, settings: PrintSettings) => {
      const data: Record<string, unknown> = { settings };
      if (validTask(taskId)) data.taskid = String(taskId).trim();
      const cloud: CloudOrder = { order_id: 6, data };
      if (validTask(taskId)) cloud.project_id = Number.isFinite(Number(taskId)) ? Number(taskId) : String(taskId).trim();
      return { cloud, lan: lan('print', 'update', data) };
    },
  }),
  skipQuery: def({ build: (taskId: string | null) => { const d = validTask(taskId) ? { taskid: String(taskId) } : {}; return { cloud: { order_id: 1236, data: d }, lan: lan('skip', 'query_obj', d) }; } }),
  skipObjects: def({ destructive: true, build: (names: string[]) => ({ cloud: { order_id: 1238, data: { objects_skip_parts: [...names] } }, lan: lan('skip', 'start', { objects_skip_parts: [...names] }) }) }),

  // ---- printer idle controls ----
  /** One heater per order, as the official dialog does: nozzle → type 0, bed → type 1, chamber → type 0 + target_chamber_temp. */
  setNozzleTemp: def({ build: (t: number) => { const d = { type: 0, target_hotbed_temp: 0, target_nozzle_temp: t }; return { cloud: { order_id: 1216, data: d }, lan: lan('tempature', 'set', d) }; } }),
  setBedTemp: def({ build: (t: number) => { const d = { type: 1, target_hotbed_temp: t, target_nozzle_temp: 0 }; return { cloud: { order_id: 1216, data: d }, lan: lan('tempature', 'set', d) }; } }),
  setChamberTemp: def({ build: (t: number) => { const d = { type: 0, target_hotbed_temp: 0, target_nozzle_temp: 0, target_chamber_temp: t }; return { cloud: { order_id: 1216, data: d }, lan: lan('tempature', 'set', d) }; } }),
  /** One fan per order: {fan_speed_pct} | {aux_fan_speed_pct} | {box_fan_level}. */
  setFan: def({ build: (entry: FanEntry) => ({ cloud: { order_id: 1221, data: entry }, lan: lan('fan', 'setSpeed', entry) }) }),
  setSpeedMode: def({ build: (mode: number) => ({ cloud: { order_id: 1218, data: { speed_mode: mode } }, lan: lan('print', 'setSpeedMode', { speed_mode: mode }) }) }),
  /** Light types: 1 = print head, 2 = chamber/box, 3 = camera. */
  setLight: def({ build: (type: number, on: boolean) => { const d = { type, status: on ? 1 : 0, brightness: on ? 100 : 0 }; return { cloud: { order_id: '1233', data: d }, lan: lan('light', 'control', d) }; } }),
  /** axis: 1 X, 2 Y, 3 Z, 4 XY, 5 XYZ; move_type 0 = negative, 1 = positive, 2 = home (distance 0). Kobra S1 inverts Z (see AxisDialog). */
  moveAxis: def({ build: (axis: number, moveType: number, distance: number) => { const d = { axis, move_type: moveType, distance }; return { cloud: { order_id: 201, data: d }, lan: lan('axis', 'move', d) }; } }),
  /** Extruder cycle (fixed amount chosen by the firmware, preheats if cold): operate_type 1 + move_type 1 extrude / 0 retract; operate_type 0 = stop. */
  extrude: def({ build: (operateType: 0 | 1, moveType?: 0 | 1) => { const d: Record<string, number> = { operate_type: operateType }; if (operateType === 1 && moveType !== undefined) d.move_type = moveType; return { cloud: { order_id: 1261, data: d }, lan: lan('extrudeControl', 'set', d) }; } }),
  motorsOff: def({ build: () => ({ cloud: { order_id: 1213 }, lan: lan('axis', 'turnOff') }) }),

  // ---- material (ACE / rack) ----
  setSlot: def({ build: (boxId: number, s: SlotInfo) => {
    const slot = { index: s.index, type: s.type, color: s.color, ...(s.extra || {}) };
    const d = { multi_color_box: [{ id: boxId, slots: [slot] }] };
    return { cloud: { order_id: 1211, data: d }, lan: lan('multiColorBox', 'setInfo', d) };
  } }),
  /** External rack load/unload: same type codes as feedFilament. */
  rackFeed: def({ build: (type: number) => ({ cloud: { order_id: 1215, data: { type } }, lan: lan('filament', 'replace', { type }) }) }),
  setRack: def({ build: (type: string, color: [number, number, number]) => ({ cloud: { order_id: 1229, data: { type, color } }, lan: lan('extfilbox', 'setInfo', { type, color }) }) }),
  /** ACE feed type: 1 = load (feed), 2 = unload (unfeed), 3 = cancel a running load/unload. */
  feedFilament: def({ build: (boxId: number, slotIndex: number, type: number) => { const d = { multi_color_box: [{ id: boxId, feed_status: { slot_index: slotIndex, type } }] }; return { cloud: { order_id: 1208, data: d }, lan: lan('multiColorBox', 'feedFilament', d) }; } }),
  setAutoFeed: def({ build: (boxId: number, on: boolean) => { const d = { multi_color_box: [{ id: boxId, auto_feed: on ? 1 : 0 }] }; return { cloud: { order_id: 1212, data: d }, lan: lan('multiColorBox', 'setAutoFeed', d) }; } }),
  /** Drying: on = {status 1, target_temp °C (40–65), duration total minutes (5–1440)}; off = {status 0}. */
  setDrying: def({ build: (boxId: number, on: boolean, targetTemp?: number, durationMin?: number) => {
    const st = on ? { status: 1, target_temp: targetTemp, duration: durationMin } : { status: 0 };
    const d = { multi_color_box: [{ id: boxId, drying_status: st }] };
    return { cloud: { order_id: 1207, data: d }, lan: lan('multiColorBox', 'setDry', d) };
  } }),

  // ---- settings one level down ----
  /** AI detection is cloud-only in the official app (the entry is hidden for LAN printers). */
  aiQuery: def({ build: () => ({ cloud: { order_id: 1242 }, lan: lan('aiSettings', 'query') }) }),
  aiSet: def({ build: (ai_settings: AiSettings) => ({ cloud: { order_id: 1243, data: { ai_settings } }, lan: lan('aiSettings', 'set', { ai_settings }) }) }),
  assistQuery: def({ build: () => ({ cloud: { order_id: 1252, data: ['assistant_settings'] }, lan: lan('properties', 'read', ['assistant_settings']) }) }),
  /** Only changed options: [{option, value: 0|1}]. Options 0 belt, 3 break alert, 4 jam alert, 5 remaining detection (2 = auto-feed goes through setAutoFeed). */
  assistSet: def({ build: (changes: { option: number; value: number }[]) => { const d = { assistant_settings: changes }; return { cloud: { order_id: 1253, data: d }, lan: lan('properties', 'write', d) }; } }),
  /** target_items in this order: pid_calibration, shaper_calibration, auto_leveling, active_noise_reduction. */
  calibrationStart: def({ destructive: true, build: (items: string[]) => { const d = { target_items: [...items] }; return { cloud: { order_id: 1259, data: d }, lan: lan('calibration', 'start', d) }; } }),
  calibrationQuery: def({ build: () => ({ cloud: { order_id: 1260, data: {} }, lan: lan('calibration', 'getInfo') }) }),

  // ---- queries (no side effects) ----
  queryTemps: def({ build: () => ({ cloud: { order_id: 1222 }, lan: lan('tempature', 'query') }) }),
  queryFans: def({ build: () => ({ cloud: { order_id: 1241 }, lan: lan('fan', 'query') }) }),
  queryLights: def({ build: () => ({ cloud: { order_id: 1232 }, lan: lan('light', 'query') }) }),
  queryPeripherals: def({ build: () => ({ cloud: { order_id: 1231 }, lan: lan('peripherie', 'query') }) }),
  queryBoxes: def({ build: () => ({ cloud: { order_id: 1206 }, lan: lan('multiColorBox', 'getInfo') }) }),
  queryRack: def({ build: () => ({ cloud: { order_id: 1230 }, lan: lan('extfilbox', 'getInfo') }) }),
  queryPrint: def({ build: (): BuiltCommand => ({ cloud: null /* cloud uses GET /v5/printer/home */, lan: lan('print', 'query') }) }),
  startCamera: def({ build: (): BuiltCommand => ({ cloud: null, lan: lan('video', 'startCapture') }) }),
  stopCamera: def({ build: (): BuiltCommand => ({ cloud: null, lan: lan('video', 'stopCapture') }) }),
  fileDetails: def({ build: (filename: string): BuiltCommand => ({ cloud: null /* cloud: POST /v3/printer/getPrinterFileDetails */, lan: lan('file', 'fileDetails', { root: 'local', filename }) }) }),
  queryLastWill: def({ build: (): BuiltCommand => ({ cloud: null, lan: lan('lastWill', 'query') }) }),
  queryStatus: def({ build: (): BuiltCommand => ({ cloud: null, lan: lan('status', 'query') }) }),
  queryNet: def({ build: (): BuiltCommand => ({ cloud: null, lan: lan('info', 'net', {}) }) }),
  queryStatistics: def({ build: (): BuiltCommand => ({ cloud: null, lan: lan('info', 'statistic-query') }) }),
  queryProperties: def({ build: (): BuiltCommand => ({ cloud: null /* cloud: POST /v5/printer/properties/query */, lan: lan('properties', 'read',
    ['assistant_settings', 'hardware_settings', 'hotbed_settings', 'option_settings', 'head_channel_count', 'camera']) }) }),
  /** LAN rename (cloud rename is POST /work/printer/Info {id, name}). */
  renameLan: def({ build: (name: string): BuiltCommand => ({ cloud: null, lan: lan('info', 'setPrinterName', { printerName: name }) }) }),
  queryInfo: def({ build: (): BuiltCommand => ({ cloud: null /* cloud uses GET /v5/printer/home */, lan: lan('info', 'query') }) }),
} as const;

export type CommandName = keyof typeof COMMANDS;
export type CommandArgs<K extends CommandName> = Parameters<(typeof COMMANDS)[K]['build']>;

export function isDestructive(k: CommandName): boolean {
  return !!(COMMANDS[k] as Def<never>).destructive;
}
