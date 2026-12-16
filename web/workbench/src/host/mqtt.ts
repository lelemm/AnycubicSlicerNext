// MQTT bridges provided by the native host.
//  - cloud_mqtt: one connection for all cloud printers. Callbacks window.cloud_mqtt_event_func_v2 / _data_func_v2.
//    Event 500 with code 0 = connected. Printers are subscribed with DELETE cloud_mqtt/subscribe_printer {model_id, device}.
//  - mach_mqtt: one connection per LAN printer, keyed by identity = |crc32(uuid + uuid)|.
//    Callbacks window.mach_event_call_v2_<identity> / mach_data_call_v2_<identity>. Event 1 with code 0 = connected;
//    1 with code != 0, 2 and 4 = failed / disconnected.
import { host } from './bridge';
import { crc32str } from './crc32';

export const TOPIC_PREFIX = 'anycubic/anycubicCloud/v1';

export interface ReportEnvelope {
  type: string;
  action?: string;
  state?: string;
  code?: number;
  msg?: string;
  msgid?: string;
  timestamp?: number;
  data?: any;
}

export interface ParsedTopic { modelId: string; deviceId: string; suffix: string }

export function parseTopic(topic: string): ParsedTopic {
  const p = String(topic || '').split('/');
  return { modelId: p[5] || '', deviceId: p[6] || '', suffix: p[7] || '' };
}

/** Command topic for LAN: anycubic/anycubicCloud/v1/web/printer/<modelId>/<deviceId>/<suffix> */
export function webTopic(modelId: string, deviceId: string, suffix: string): string {
  return `${TOPIC_PREFIX}/web/printer/${modelId}/${deviceId}/${suffix}`;
}

/** LAN subscription: anycubic/anycubicCloud/v1/printer/+/<modelId>/<deviceId>/# */
export function lanReportTopic(modelId: string, deviceId: string): string {
  return `${TOPIC_PREFIX}/printer/+/${modelId}/${deviceId}/#`;
}
/** Cloud subscriptions per printer (model id + device key): all reports, box OTA reports, print reports. */
export function cloudReportTopics(modelId: string, key: string): string[] {
  return [
    `${TOPIC_PREFIX}/+/public/${modelId}/${key}/+/report`,
    `${TOPIC_PREFIX}/+/public/${modelId}/${key}/ota/multiColorBox/+/report`,
    `${TOPIC_PREFIX}/+/public/${modelId}/${key}/print/report`,
  ];
}

export function newMsgId(): string {
  if (crypto && 'randomUUID' in crypto) return crypto.randomUUID();
  return 'm' + Date.now().toString(16) + Math.random().toString(16).slice(2);
}

export function buildPayload(type: string, action: string, data: unknown = null): ReportEnvelope {
  return { type, action, timestamp: Date.now(), msgid: newMsgId(), data };
}

type DataHandler = (topic: string, payload: ReportEnvelope) => void;
type StateHandler = (connected: boolean) => void;

const W = window as unknown as Record<string, unknown>;

function parsePayload(raw: unknown): ReportEnvelope | null {
  if (raw && typeof raw === 'object') return raw as ReportEnvelope;
  try { return JSON.parse(String(raw)) as ReportEnvelope; } catch { return null; }
}

export class CloudChannel {
  connected = false;
  private onData: DataHandler;
  private onState: StateHandler;
  constructor(onData: DataHandler, onState: StateHandler) {
    this.onData = onData;
    this.onState = onState;
  }
  async start(): Promise<void> {
    W.cloud_mqtt_event_func_v2 = (action: number, code: number) => {
      if (Number(action) === 500) {
        const was = this.connected;
        this.connected = Number(code) === 0;
        if (this.connected && !was) this.resubscribe();
        this.onState(this.connected);
      }
    };
    W.cloud_mqtt_data_func_v2 = (topic: string, payload: unknown) => {
      const p = parsePayload(payload);
      if (p) this.onData(topic, p);
    };
    await host.post('cloud_mqtt', 'event_call', { script: 'window.cloud_mqtt_event_func_v2' }).catch(() => undefined);
    await host.post('cloud_mqtt', 'data_call', { script: 'window.cloud_mqtt_data_func_v2' }).catch(() => undefined);
    try {
      const r = await host.get<number>('cloud_mqtt', 'connected');
      if (r?.data) { this.connected = true; this.resubscribe(); this.onState(true); return; }
    } catch { /* ignore */ }
    await host.put('cloud_mqtt', 'connect', { device_type: 'fdm' }).catch(() => undefined);
  }
  private subs = new Set<string>();
  /** Subscribe (once) to the three report topics of a cloud printer. Replayed after (re)connect. */
  subscribePrinter(modelId: string | number, deviceKey: string) {
    for (const topic of cloudReportTopics(String(modelId), deviceKey)) {
      if (this.subs.has(topic)) continue;
      this.subs.add(topic);
      if (this.connected) host.post('cloud_mqtt', 'subscribe', { topic }).catch(() => undefined);
    }
  }
  resubscribe() { for (const topic of this.subs) host.post('cloud_mqtt', 'subscribe', { topic }).catch(() => undefined); }
}

export interface LanConnectParams {
  uuid: string;
  broker: string;
  username?: string;
  password?: string;
  clientId?: string;
  certificate?: string;
  privateKey?: string;
  keyStore?: string;
}

export class LanChannel {
  readonly identity: number;
  connected = false;
  private subs = new Set<string>();
  private onData: DataHandler;
  private onState: StateHandler;
  constructor(readonly uuid: string, onData: DataHandler, onState: StateHandler) {
    this.identity = Math.abs(crc32str(uuid + uuid));
    this.onData = onData;
    this.onState = onState;
  }
  get eventName() { return `mach_event_call_v2_${this.identity}`; }
  get dataName() { return `mach_data_call_v2_${this.identity}`; }

  async connect(p: LanConnectParams): Promise<void> {
    W[this.eventName] = (action: number, code: number) => {
      const a = Number(action), c = Number(code);
      if (a === 1 && c === 0) this.setConnected(true);
      else if ((a === 1 && c !== 0) || a === 2 || a === 4) this.setConnected(false);
    };
    W[this.dataName] = (topic: string, payload: unknown) => {
      const env = parsePayload(payload);
      if (env) this.onData(topic, env);
    };
    const id = this.identity;
    await host.post('mach_mqtt', 'create', { cn: this.uuid, identity: id }).catch(() => undefined);
    await host.post('mach_mqtt', 'event_call', { identity: id, script: 'window.' + this.eventName }).catch(() => undefined);
    await host.post('mach_mqtt', 'data_call', { identity: id, script: 'window.' + this.dataName }).catch(() => undefined);
    try {
      const r = await host.get<number>('mach_mqtt', 'connected', { identity: id });
      if (r?.data === 1) { this.setConnected(true); return; }
    } catch { /* ignore */ }
    await host.put('mach_mqtt', 'connect', {
      identity: id, url: p.broker, device_type: 'fdm', username: p.username, password: p.password,
      clientid: p.clientId, Certificate: p.certificate || '', PrivateKey: p.privateKey || '', KeyStore: p.keyStore || '',
    }).catch(() => undefined);
  }

  private setConnected(v: boolean) {
    const was = this.connected;
    this.connected = v;
    if (v && !was) for (const t of this.subs) this.sendSubscribe(t);
    this.onState(v);
  }

  subscribe(topic: string) {
    if (this.subs.has(topic)) return;
    this.subs.add(topic);
    if (this.connected) this.sendSubscribe(topic);
  }
  private sendSubscribe(topic: string) {
    host.post('mach_mqtt', 'subscribe', { identity: this.identity, topic }).catch(() => undefined);
  }
  async publish(topic: string, payload: ReportEnvelope): Promise<number> {
    if (!this.connected) return -1;
    try {
      const r = await host.post<number>('mach_mqtt', 'publish', { identity: this.identity, topic, payload: JSON.stringify(payload) });
      return Number(r?.data ?? 0);
    } catch { return -1; }
  }
  async disconnect() {
    await host.put('mach_mqtt', 'disconnect', { identity: this.identity }).catch(() => undefined);
    this.connected = false;
  }
}
