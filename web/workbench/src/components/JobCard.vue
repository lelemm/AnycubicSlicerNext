<script setup lang="ts">
import { computed, ref, watch } from 'vue';
import Icon from './Icon.vue';
import Confirm from './Confirm.vue';
import { caps } from '../model/caps';
import { pauseResume as doPauseResume, reasons, stopPrint, toast } from '../model/store';
import { openDialog } from '../model/ui';
import { now } from '../model/now';
import { t, fmtDuration, fmtClock, fmtNumber } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const c = computed(() => caps(props.p));
const job = computed(() => props.p.job);
const asking = ref(false);

const remain = computed(() => {
  const j = job.value;
  if (!j || j.remainMin == null) return null;
  if (j.state !== 'printing') return j.remainMin;
  return Math.max(0, j.remainMin - (now.value - j.updatedAt) / 60000);
});
const endsAt = computed(() => (remain.value == null || job.value?.state !== 'printing' ? null : fmtClock(new Date(now.value + remain.value * 60000))));
const thumbOk = computed(() => !!job.value?.thumbnail && /^(https?:|data:)/.test(job.value.thumbnail));
const thumbFailed = ref(false);

const pending = computed(() => props.p.pending);
// As in the official app, a pending pause/resume locks only Pause/Resume; a pending stop locks End and Skip too.
const stopping = computed(() => pending.value?.kind === 'stop' || pending.value?.kind === 'forceStop');
// What the line under the file name says: the job state, or the command we are waiting on.
const stateText = computed(() => {
  const k = pending.value?.kind;
  if (k === 'stop') return t('job.stopping');
  if (k === 'forceStop') return t('job.forceStopping');
  if (k === 'pause') return t('job.pausing');
  if (k === 'resume') return t('job.resuming');
  return t('job.' + (job.value?.state || 'unknown'));
});

async function pauseResume() {
  const j = job.value;
  if (!j || pending.value) return;
  if (!(await doPauseResume(props.p, j.state === 'paused'))) toast('err', t('cmd.failed'));
}
async function stop() {
  asking.value = false;
  if (!job.value || stopping.value) return;
  const r = await stopPrint(props.p);
  if (r === 'failed') toast('err', t('cmd.failed'));
  else if (r === 'forced') toast('info', t('job.forceStopSent'));
  else if (r === 'offline') toast('err', t('job.offlineWhileStopping'));
}
// If the print ends on its own, or the printer drops, while the confirmation is open: close it and say why.
watch(() => [job.value?.state, props.p.status, !!job.value] as const, () => {
  if (!asking.value) return;
  if (props.p.status === 'offline') { asking.value = false; toast('err', t('job.offlineNow')); }
  else if (!job.value || ['finished', 'stopped', 'failed'].includes(job.value.state)) { asking.value = false; toast('info', t('job.alreadyEnded')); }
});
</script>
<template>
  <section class="card job">
    <template v-if="job">
      <div class="row top">
        <div class="thumb">
          <img v-if="thumbOk && !thumbFailed" :src="job.thumbnail!" alt="" @error="thumbFailed = true" />
          <Icon v-else name="printer" size="xl" />
        </div>
        <div class="grow" style="min-width:0">
          <div class="row"><span class="t2 one grow" :title="job.name">{{ job.name || t('job.untitled') }}</span>
            <button class="btn ghost sm" @click="openDialog('details')">{{ t('job.details') }}<Icon name="right" size="s" /></button></div>
          <div class="prog">
            <span class="big num">{{ Math.floor(job.progress) }}<small>%</small></span>
            <div class="grow" style="min-width:0">
              <div class="row num line"><b class="one"><span v-if="pending" class="spin sm"></span>{{ !pending && job.state === 'printing' ? t('job.left', { d: fmtDuration(remain) }) : stateText }}<span v-if="(pending || job.state !== 'printing') && job.state !== 'failed' && remain != null" class="mut sub"> · {{ t('job.left', { d: fmtDuration(remain) }) }}</span></b><span class="grow"></span>
                <span v-if="endsAt" class="mut one">{{ t('job.endsAt', { t: endsAt }) }}</span></div>
              <div :class="['bar', job.state]" style="height:8px;margin-top:6px"><i :style="{ width: job.progress + '%' }"></i></div>
            </div>
          </div>
          <div class="mut num meta">
            <span v-if="job.layer != null && job.totalLayers">{{ t('job.layer', { a: fmtNumber(job.layer), b: fmtNumber(job.totalLayers) }) }}</span>
            <span v-if="job.elapsedMin != null">{{ t('job.elapsed', { d: fmtDuration(job.elapsedMin) }) }}</span>
          </div>
        </div>
      </div>
      <div v-if="job.state === 'failed' && p.error" class="err row"><Icon name="warn" size="s" /><span class="grow">{{ t('err.code', { c: p.error.code }) }} {{ reasons.get(p.error.code)?.text || p.error.message }}</span></div>
      <div class="row acts">
        <template v-if="job.state === 'failed'"></template>
        <button v-else-if="job.state === 'paused' || job.state === 'resuming'" class="btn pri" :disabled="!c.resume || !!pending" @click="pauseResume"><Icon name="play" size="s" />{{ t('job.resume') }}</button>
        <button v-else class="btn" :disabled="!c.pause || !!pending" @click="pauseResume"><Icon name="pause" size="s" />{{ t('job.pause') }}</button>
        <button v-if="job.state !== 'failed' && c.skipVisible" class="btn ghost" :disabled="!c.skip || stopping" @click="openDialog('skip')"><Icon name="skip" size="s" />{{ t('job.skip') }}</button>
        <span class="grow"></span>
        <button v-if="job.state === 'failed'" class="btn" @click="p.job = null; p.error = null">{{ t('job.dismiss') }}</button>
        <button v-else class="btn danger" :disabled="!c.stop || stopping" @click="asking = true"><Icon name="stop" size="s" />{{ t('job.end') }}</button>
      </div>
    </template>
    <template v-else>
      <div class="idle">
        <div class="thumb"><Icon name="printer" size="xl" /></div>
        <div class="grow">
          <div class="t2">{{ p.status === 'offline' ? t('idle.offlineTitle') : t('idle.title') }}</div>
          <div class="mut" style="margin-top:4px">{{ p.status === 'offline' ? (p.source === 'lan' ? t('offline.lan', { ip: p.ip || '—' }) : t('offline.cloud')) : t('idle.text') }}</div>
          <div v-if="p.status !== 'offline' && p.stats?.printCount != null" class="mut num" style="margin-top:10px;font-size:12px">{{ t('idle.stats', { n: fmtNumber(p.stats.printCount), h: p.stats.totalMinutes != null ? fmtDuration(p.stats.totalMinutes) : p.stats.totalTime || '—' }) }}</div>
        </div>
      </div>
    </template>
    <Confirm v-if="asking" :title="t('stop.title')" :text="t('stop.text', { f: job?.name || '' })" :ok-label="t('stop.ok')" danger :busy="stopping" @ok="stop" @cancel="asking = false" />
  </section>
</template>
<style scoped>
.top{align-items:flex-start;gap:16px}
.thumb{width:112px;height:96px;flex:none;border-radius:10px;background:var(--surface-3);display:grid;place-items:center;color:var(--ink-4);overflow:hidden}
.thumb img{max-width:90%;max-height:90%;object-fit:contain}
.prog{display:flex;align-items:flex-end;gap:12px;margin-top:8px}
.big{font-size:40px;font-weight:700;letter-spacing:-.04em;line-height:1}
.big small{font-size:20px}
.line{padding-bottom:0}
.sub{font-weight:400}
.spin.sm{width:12px;height:12px;border-width:2px;display:inline-block;vertical-align:-1px;margin-right:6px}
.meta{display:flex;gap:16px;margin-top:8px;font-size:12.5px;flex-wrap:wrap}
.acts{margin-top:14px;flex-wrap:wrap}
.bar.paused>i{background:var(--warn)}
.bar.failed>i{background:var(--bad)}
.err{margin-top:12px;padding:8px 10px;border-radius:8px;background:var(--bad-soft);color:var(--bad);font-size:12.5px}
.idle{display:flex;gap:16px;align-items:center}
</style>
