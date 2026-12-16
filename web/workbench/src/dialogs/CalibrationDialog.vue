<script setup lang="ts">
// Calibration (printer idle, feature calibration_support). Items are gated by feature flags; estimated minutes
// are the official fallback values. Starting needs confirmation: it cannot be cancelled once started.
import { computed, onBeforeUnmount, onMounted, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Confirm from '../components/Confirm.vue';
import { caps } from '../model/caps';
import { ask, reportListeners, send, toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';
import type { ReportEnvelope } from '../host/mqtt';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const ITEMS = [
  { id: 'pid_calibration', key: 'cal.pid', min: 12, feature: 'calibration_support' },
  { id: 'shaper_calibration', key: 'cal.shaper', min: 2, feature: 'vibration_compensation_support' },
  { id: 'auto_leveling', key: 'cal.leveling', min: 5, feature: 'auto_leveling_support' },
  { id: 'active_noise_reduction', key: 'cal.noise', min: 16, feature: 'calibration_support' },
];
const items = computed(() => ITEMS.filter((i) => Number(props.p.features[i.feature]) === 1));
const picked = ref<string[]>([]);
const total = computed(() => items.value.filter((i) => picked.value.includes(i.id)).reduce((a, i) => a + i.min, 0));
const asking = ref(false);
const run = ref<{ status: string; current?: string; remain?: number } | null>(null);
const busy = ref(false);

function applyStatus(d: any) {
  if (!d || typeof d !== 'object') return;
  const st = String(d.status || '');
  if (st) run.value = { status: st, current: d.current_item, remain: Number(d.remain_time_s) || undefined };
}
const listener = (p: Printer, env: ReportEnvelope) => { if (p.key === props.p.key && env.type === 'calibration') applyStatus(env.data); };
onMounted(async () => {
  reportListeners.add(listener);
  const d = await ask(props.p, 'calibrationQuery', 'calibration', ['getInfo', 'reportStatus'], (x) => (x && x.status ? x : null), 8000);
  applyStatus(d);
});
onBeforeUnmount(() => reportListeners.delete(listener));

async function start() {
  asking.value = false;
  busy.value = true;
  const ids = ITEMS.map((i) => i.id).filter((id) => picked.value.includes(id));
  const r = await send(props.p, 'calibrationStart', ids);
  busy.value = false;
  if (r.ok) { run.value = { status: 'running', current: ids[0] }; toast('info', t('cal.started')); } else toast('err', t('cmd.failed'));
}
const curLabel = computed(() => { const i = ITEMS.find((x) => x.id === run.value?.current); return i ? t(i.key) : ''; });
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('more.calibration')" :width="500" @close="emit('close')">
    <div v-if="run && run.status === 'running'" class="run">
      <div class="row"><div class="spin"></div><b>{{ t('cal.running') }}</b></div>
      <p class="mut">{{ curLabel }}<span v-if="run.remain"> · {{ t('cal.remainS', { s: run.remain }) }}</span></p>
    </div>
    <div v-else-if="run && run.status === 'completed'" class="run ok">{{ t('cal.done') }}</div>
    <div v-else-if="run && run.status === 'failed'" class="run bad">{{ t('cal.failed') }}</div>
    <p class="mut" style="margin:0 0 8px">{{ t('cal.intro') }}</p>
    <div class="lst">
      <label v-for="i in items" :key="i.id" class="r">
        <input type="checkbox" :value="i.id" v-model="picked" :disabled="!c.calibration || run?.status === 'running'" />
        <span class="grow">{{ t(i.key) }}</span>
        <span class="mut num">{{ t('cal.about', { m: i.min }) }}</span>
      </label>
    </div>
    <p v-if="!items.length" class="mut">{{ t('cal.none') }}</p>
    <template #foot>
      <span class="grow mut">{{ picked.length ? t('cal.total', { m: total }) : '' }}</span>
      <button class="btn" @click="emit('close')">{{ t('common.close') }}</button>
      <button class="btn pri" :disabled="!picked.length || !c.calibration || busy || run?.status === 'running'" @click="asking = true">{{ t('cal.start') }}</button>
    </template>
    <Confirm v-if="asking" :title="t('cal.confirmTitle')" :text="t('cal.confirmText', { m: total })" :ok-label="t('cal.start')" @ok="start" @cancel="asking = false" />
  </Modal>
</template>
<style scoped>
.r{display:flex;align-items:center;gap:10px;min-height:44px;cursor:pointer}
.r input{width:16px;height:16px;accent-color:var(--brand)}
.run{padding:10px 12px;border-radius:10px;background:var(--brand-soft);margin-bottom:12px}
.run p{margin:4px 0 0}
.run.ok{background:var(--ok-soft);color:var(--ok)}.run.bad{background:var(--bad-soft);color:var(--bad)}
</style>
