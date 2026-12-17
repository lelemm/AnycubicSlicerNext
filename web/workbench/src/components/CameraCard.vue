<script setup lang="ts">
import { lanUrl } from '../host/bridge';
// LAN camera: HTTP-FLV stream at the URL the printer reports in its `info` report (urls.rtspUrl, e.g.
// http://<ip>:18088/flv). Play: create the player, then ask the printer to start streaming (video.startCapture).
// Stop: video.stopCapture. Camera light: light type 3.
import { computed, onBeforeUnmount, ref, watch } from 'vue';
import Icon from './Icon.vue';
import { reportListeners, send, toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';
import type { ReportEnvelope } from '../host/mqtt';

const props = defineProps<{ p: Printer }>();
const state = ref<'idle' | 'connecting' | 'playing' | 'error'>('idle');
const video = ref<HTMLVideoElement | null>(null);
const box = ref<HTMLElement | null>(null);
const url = computed(() => String(props.p.properties.viewUrl || ''));
const light = computed(() => props.p.lights.find((l) => l.type === 3) || null);
let player: any = null;
let timer = 0;

const listener = (p: Printer, env: ReportEnvelope) => {
  if (p.key !== props.p.key || env.type !== 'video' || state.value === 'idle') return;
  const s = String(env.state || '');
  if (['pushFailed', 'initFailed', 'connectError'].includes(s)) fail();
  if (s === 'pushStopped' && Number(env.code) === 11404) stop(false);
};
reportListeners.add(listener);

function destroy() {
  clearTimeout(timer);
  const pl = player;
  player = null;
  if (pl) for (const step of ['pause', 'unload', 'detachMediaElement', 'destroy']) { try { const r = pl[step](); if (r && r.catch) r.catch(() => undefined); } catch { /* ignore */ } }
}
function fail() { destroy(); state.value = 'error'; }

async function play() {
  if (!url.value || props.p.status === 'offline') { state.value = 'error'; return; }
  state.value = 'connecting';
  const mod: any = await import('mpegts.js');
  const mpegts = mod.default || mod;
  // The printer stream is video-only: mpegts.isSupported() also requires AAC, which some WebKitGTK builds lack.
  const ms = (window as any).MediaSource;
  if (!(ms && ms.isTypeSupported && ms.isTypeSupported('video/mp4; codecs="avc1.42E01E"'))) { fail(); return; }
  try { mpegts.LoggingControl.applyConfig({ enableAll: false, enableError: true, enableWarn: true }); } catch { /* older API */ }
  timer = window.setTimeout(async () => {
    try {
      player = mpegts.createPlayer({ type: 'flv', isLive: true, cors: true, hasAudio: false, url: lanUrl(url.value) }, { enableWorker: false, enableStashBuffer: false });
      player.on(mpegts.Events.ERROR, (type: string, detail: string) => { console.warn('camera stream error', type, detail); fail(); });
      player.attachMediaElement(video.value);
      player.load();
      const pr = player.play();
      if (pr && pr.catch) pr.catch(() => undefined);
    } catch { fail(); }
  }, 1000);
  const r = await send(props.p, 'startCamera');
  if (!r.ok) fail();
  setTimeout(() => { if (state.value === 'connecting') fail(); }, 20000);
}
function onPlaying() { if (state.value === 'connecting') state.value = 'playing'; }
async function stop(sendStop = true) {
  destroy();
  state.value = 'idle';
  if (sendStop) await send(props.p, 'stopCamera');
}
async function toggleLight() {
  const l = light.value;
  if (!l) return;
  const r = await send(props.p, 'setLight', 3, l.status !== 1);
  if (r.ok) { l.status = l.status === 1 ? 0 : 1; l.brightness = l.status ? 100 : 0; } else toast('err', t('cmd.failed'));
}
function fullscreen() { if (document.fullscreenElement) document.exitFullscreen(); else box.value?.requestFullscreen?.(); }
watch(() => props.p.status, (s) => { if (s === 'offline' && state.value !== 'idle') stop(false); });
onBeforeUnmount(() => { reportListeners.delete(listener); if (state.value !== 'idle') stop(); });
</script>
<template>
  <section ref="box" class="card cam">
    <video ref="video" muted playsinline :class="{ on: state === 'playing' }" @playing="onPlaying"></video>
    <div class="cbar row">
      <span class="lbl grow">{{ t('cam.title') }}<span v-if="state === 'playing'" class="live">● {{ t('cam.live') }}</span></span>
      <button v-if="light" :class="['iconbtn', 'w', { lit: light.status === 1 }]" :title="t('light.camera')" :aria-label="t('light.camera')" :aria-pressed="light.status === 1" :disabled="p.status === 'offline'" @click="toggleLight"><Icon name="light" size="s" /></button>
      <button v-if="state === 'playing'" class="iconbtn w" :title="t('cam.stop')" :aria-label="t('cam.stop')" @click="stop()"><Icon name="stop" size="s" /></button>
      <button class="iconbtn w" :title="t('cam.fullscreen')" :aria-label="t('cam.fullscreen')" @click="fullscreen"><Icon name="max" size="s" /></button>
    </div>
    <div v-if="state !== 'playing'" class="mid">
      <template v-if="p.status === 'offline'"><Icon name="camoff" size="l" /><span>{{ t('cam.offline') }}</span></template>
      <template v-else-if="state === 'idle'">
        <button class="play" :aria-label="t('cam.play')" :disabled="!url" @click="play"><Icon name="play" size="l" /></button>
        <span>{{ url ? t('cam.play') : t('cam.noUrl') }}</span>
      </template>
      <template v-else-if="state === 'connecting'"><div class="spin"></div><span>{{ t('cam.connecting') }}</span></template>
      <template v-else><Icon name="camoff" size="l" /><span>{{ t('cam.error') }}</span><button class="btn sm" @click="play">{{ t('common.retry') }}</button></template>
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
.spin{border-color:rgba(255,255,255,.25);border-top-color:#fff}
</style>
