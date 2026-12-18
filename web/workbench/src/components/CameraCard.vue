<script setup lang="ts">
import { lanUrl } from '../host/bridge';
// LAN camera: HTTP-FLV stream at the URL the printer reports in its `info` report (urls.rtspUrl, e.g.
// http://<ip>:18088/flv). Play: create the player, then ask the printer to start streaming (video.startCapture).
// Stop: video.stopCapture. Camera light: light type 3.
// Cloud camera: the host sends order 1001, runs the Agora helper and serves live FLV on a one-time local path
// (host/cloudcam.ts); the same player plays it. The first frame takes 2–5 s. No stop order: closing the stream is
// enough (the printer stops 30 s after its last viewer). The first time, Agora's library must be downloaded, which
// the user is asked about here.
import { computed, onBeforeUnmount, ref, watch } from 'vue';
import Icon from './Icon.vue';
import { reportListeners, send, toast } from '../model/store';
import { fmtNumber, t } from '../i18n';
import type { Printer } from '../model/types';
import type { ReportEnvelope } from '../host/mqtt';
import { cloudClose, cloudOpen, cloudStatus, h264Playable, sdkInstall, sdkState, type SdkInfo } from '../host/cloudcam';

const props = defineProps<{ p: Printer }>();
type State = 'idle' | 'connecting' | 'playing' | 'error' | 'consent' | 'downloading' | 'nodecoder';
const state = ref<State>('idle');
const errText = ref('');
const sdk = ref<SdkInfo | null>(null);
const video = ref<HTMLVideoElement | null>(null);
const box = ref<HTMLElement | null>(null);
const cloud = computed(() => props.p.source === 'cloud');
const url = computed(() => String(props.p.properties.viewUrl || ''));
const canPlay = computed(() => cloud.value || !!url.value);
const light = computed(() => props.p.lights.find((l) => l.type === 3) || null);
let player: any = null;
let timer = 0;
let poll = 0;
let streamId = '';
let run = 0; // bumps on every play/stop, so late answers of an old attempt are ignored

const listener = (p: Printer, env: ReportEnvelope) => {
  if (p.key !== props.p.key || env.type !== 'video' || state.value === 'idle' || cloud.value) return;
  const s = String(env.state || '');
  if (['pushFailed', 'initFailed', 'connectError'].includes(s)) fail();
  if (s === 'pushStopped' && Number(env.code) === 11404) stop(false);
};
reportListeners.add(listener);

function destroy() {
  clearTimeout(timer);
  clearInterval(statsTimer);
  clearInterval(poll);
  const pl = player;
  player = null;
  if (pl) for (const step of ['pause', 'unload', 'detachMediaElement', 'destroy']) { try { const r = pl[step](); if (r && r.catch) r.catch(() => undefined); } catch { /* ignore */ } }
  if (streamId) { cloudClose(streamId); streamId = ''; }
}
function fail(text = '') { destroy(); errText.value = text; state.value = 'error'; }

const REASONS: Record<string, string> = {
  signin: 'cam.err.signin', network: 'cam.err.network', host: 'cam.err.network', order: 'cam.err.order',
  'helper-missing': 'cam.err.helper', unsupported: 'cam.err.unsupported', 'no-video': 'cam.err.noVideo',
  'printer-left': 'cam.err.printerLeft', 'token-expired': 'cam.err.expired',
};
function reasonText(reason: string, msg?: string): string {
  if (reason === 'order' && msg) return `${t('cam.err.order')}: ${msg}`; // plus the cloud's own explanation (English)
  return t(REASONS[reason] || 'cam.err.helperFailed');
}

async function createPlayer(src: string, delay: number, my: number) {
  const mod: any = await import('mpegts.js');
  const mpegts = mod.default || mod;
  if (my !== run) return;
  try { mpegts.LoggingControl.applyConfig({ enableAll: false, enableError: true, enableWarn: true }); } catch { /* older API */ }
  timer = window.setTimeout(() => {
    if (my !== run) return;
    try {
      player = mpegts.createPlayer({ type: 'flv', isLive: true, cors: true, hasAudio: false, url: src }, { enableWorker: false, enableStashBuffer: false });
      player.on(mpegts.Events.ERROR, (type: string, detail: string) => { console.warn('camera stream error', type, detail); onStreamEnd(my); });
      player.attachMediaElement(video.value);
      player.load();
      const pr = player.play();
      if (pr && pr.catch) pr.catch(() => undefined);
    } catch { fail(); }
  }, delay);
}

// The cloud stream ended or broke: ask the host why (helper reason), then show it.
async function onStreamEnd(my: number) {
  if (my !== run || !cloud.value) { if (my === run) fail(); return; }
  const id = streamId;
  const st = id ? await cloudStatus(id) : { state: 'unknown', reason: '' };
  if (my !== run) return;
  fail(st.state === 'failed' || st.reason ? reasonText(st.reason) : '');
}

async function play() {
  const my = ++run;
  t0 = performance.now();
  errText.value = '';
  if (props.p.status === 'offline') { state.value = 'error'; return; }
  if (!h264Playable(cloud.value ? 'avc1.640028' : 'avc1.42E01E')) { state.value = 'nodecoder'; return; }
  if (!cloud.value) {
    if (!url.value) { state.value = 'error'; return; }
    state.value = 'connecting';
    createPlayer(lanUrl(url.value), 1000, my);
    const r = await send(props.p, 'startCamera');
    if (my !== run) return;
    if (!r.ok) fail();
    setTimeout(() => { if (my === run && state.value === 'connecting') fail(); }, 20000);
    return;
  }
  state.value = 'connecting';
  const r = await cloudOpen(props.p.id);
  if (my !== run) { if (r.ok && r.id) cloudClose(r.id); return; }
  if (!r.ok) {
    if (r.reason === 'sdk-missing') { sdk.value = r.sdk || null; state.value = r.sdk?.state === 'downloading' ? 'downloading' : 'consent'; if (state.value === 'downloading') watchDownload(my); return; }
    fail(reasonText(r.reason || '', r.msg));
    return;
  }
  streamId = r.id || '';
  createPlayer(r.url!, 0, my);
  // The helper can fail before any byte (no video, printer gone): its status says why.
  poll = window.setInterval(async () => {
    if (my !== run || !streamId) return;
    const st = await cloudStatus(streamId);
    if (my === run && st.state === 'failed') fail(reasonText(st.reason));
  }, 1500);
  setTimeout(() => { if (my === run && state.value === 'connecting') fail(t('cam.err.noVideo')); }, 35000);
}

async function download() {
  const my = ++run;
  state.value = 'downloading';
  if (sdk.value) sdk.value = { ...sdk.value, state: 'downloading', percent: 0 };
  if (!(await sdkInstall())) { fail(t('cam.sdk.failed', { why: t('cam.err.network') })); return; }
  watchDownload(my);
}
function watchDownload(my: number) {
  clearInterval(poll);
  poll = window.setInterval(async () => {
    if (my !== run) { clearInterval(poll); return; }
    const s = await sdkState();
    if (my !== run || !s) return;
    sdk.value = s;
    if (s.state === 'ready') { clearInterval(poll); play(); }
    else if (s.state === 'failed') { clearInterval(poll); fail(t('cam.sdk.failed', { why: s.error || '' })); }
  }, 500);
}

let t0 = 0;
let statsTimer = 0;
// Numbers only (never pixels): video size, playback time and decoder counters, in the console every 5 s while playing.
// The host writes the page console to its log in diagnostics mode (ACNEXT_WEBVIEW_CONSOLE=1).
function logStats(label: string) {
  const v = video.value;
  if (!v) return;
  const q: any = (v as any).getVideoPlaybackQuality ? (v as any).getVideoPlaybackQuality() : {};
  const ahead = v.buffered.length ? v.buffered.end(v.buffered.length - 1) - v.currentTime : 0;
  console.info(`camera ${cloud.value ? 'cloud' : 'lan'} ${label}: ${v.videoWidth}x${v.videoHeight} t=${v.currentTime.toFixed(2)} frames=${q.totalVideoFrames ?? '?'} dropped=${q.droppedVideoFrames ?? '?'} ahead=${ahead.toFixed(2)}s`);
}
function onPlaying() {
  if (state.value !== 'connecting') return;
  state.value = 'playing';
  logStats(`first frame after ${((performance.now() - t0) / 1000).toFixed(1)} s`);
  clearInterval(statsTimer);
  statsTimer = window.setInterval(() => { if (state.value === 'playing') logStats('playing'); else clearInterval(statsTimer); }, 5000);
}
async function stop(sendStop = true) {
  run++;
  destroy();
  state.value = 'idle';
  if (sendStop && !cloud.value) await send(props.p, 'stopCamera');
}
async function toggleLight() {
  const l = light.value;
  if (!l) return;
  const r = await send(props.p, 'setLight', 3, l.status !== 1);
  if (r.ok) { l.status = l.status === 1 ? 0 : 1; l.brightness = l.status ? 100 : 0; } else toast('err', t('cmd.failed'));
}
function fullscreen() { if (document.fullscreenElement) document.exitFullscreen(); else box.value?.requestFullscreen?.(); }
const sizeMb = computed(() => fmtNumber((sdk.value?.size || 33717514) / 1048576, 0));
watch(() => props.p.status, (s) => { if (s === 'offline' && state.value !== 'idle') stop(false); });
watch(() => props.p.key, () => { if (state.value !== 'idle') stop(); });
onBeforeUnmount(() => { reportListeners.delete(listener); if (state.value !== 'idle') stop(); });
</script>
<template>
  <section ref="box" class="card cam">
    <video ref="video" muted playsinline :class="{ on: state === 'playing' }" @playing="onPlaying"></video>
    <div class="cbar row">
      <span class="lbl grow">{{ cloud ? t('cam.titleCloud') : t('cam.title') }}<span v-if="state === 'playing'" class="live">● {{ t('cam.live') }}</span></span>
      <button v-if="light" :class="['iconbtn', 'w', { lit: light.status === 1 }]" :title="t('light.camera')" :aria-label="t('light.camera')" :aria-pressed="light.status === 1" :disabled="p.status === 'offline'" @click="toggleLight"><Icon name="light" size="s" /></button>
      <button v-if="state === 'playing'" class="iconbtn w" :title="t('cam.stop')" :aria-label="t('cam.stop')" @click="stop()"><Icon name="stop" size="s" /></button>
      <button class="iconbtn w" :title="t('cam.fullscreen')" :aria-label="t('cam.fullscreen')" @click="fullscreen"><Icon name="max" size="s" /></button>
    </div>
    <div v-if="state !== 'playing'" class="mid">
      <template v-if="p.status === 'offline'"><Icon name="camoff" size="l" /><span>{{ t('cam.offline') }}</span></template>
      <template v-else-if="state === 'idle'">
        <button class="play" :aria-label="t('cam.play')" :disabled="!canPlay" @click="play"><Icon name="play" size="l" /></button>
        <span>{{ canPlay ? t('cam.play') : t('cam.noUrl') }}</span>
      </template>
      <template v-else-if="state === 'connecting'"><div class="spin"></div><span>{{ t('cam.connecting') }}</span></template>
      <template v-else-if="state === 'consent'">
        <span class="ask">{{ t('cam.sdk.ask', { size: sizeMb, host: sdk?.host || 'download.agora.io' }) }}</span>
        <div class="row gap"><button class="btn sm pri" @click="download">{{ t('cam.sdk.download', { size: sizeMb }) }}</button><button class="btn sm" @click="stop(false)">{{ t('common.cancel') }}</button></div>
      </template>
      <template v-else-if="state === 'downloading'"><div class="spin"></div><span>{{ t('cam.sdk.downloading', { pct: sdk?.percent ?? 0 }) }}</span></template>
      <template v-else-if="state === 'nodecoder'"><Icon name="camoff" size="l" /><span class="ask">{{ t('cam.noDecoder') }}</span></template>
      <template v-else><Icon name="camoff" size="l" /><span class="ask">{{ errText || t('cam.error') }}</span><button class="btn sm" @click="play">{{ t('common.retry') }}</button></template>
    </div>
  </section>
</template>
<style scoped>
.cam{padding:0;overflow:hidden;position:relative;background:#0D1016;border-color:#0D1016;color:#fff;min-height:150px}
video{position:absolute;inset:0;width:100%;height:100%;object-fit:contain;opacity:0}
video.on{opacity:1}
.cbar{position:absolute;left:14px;right:8px;top:6px;z-index:2;font-size:12px}
.lbl{opacity:.8}
.live{margin-left:8px;color:#ff6b70}
.w{color:#fff}.w:hover:not(:disabled){background:rgba(255,255,255,.12)!important;color:#fff!important}
.lit{color:#ffd166}
.mid{position:absolute;inset:0;display:flex;flex-direction:column;gap:10px;align-items:center;justify-content:center;color:rgba(255,255,255,.75);font-size:12.5px;padding:24px;text-align:center}
.play{width:54px;height:54px;border-radius:50%;background:rgba(255,255,255,.14);display:grid;place-items:center;color:#fff}
.play:hover:not(:disabled){background:rgba(255,255,255,.22)}
.play:disabled{opacity:.4}
.mid .btn{color:var(--ink)}
.mid .btn.pri{color:#fff}
.spin{border-color:rgba(255,255,255,.25);border-top-color:#fff}
.ask{max-width:420px;line-height:1.45}
.gap{gap:8px}
</style>
