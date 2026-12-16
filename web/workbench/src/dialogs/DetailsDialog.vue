<script setup lang="ts">
// Task details. Cloud: GET /v5/project/printHistory/detail?task_id. LAN: live job fields only.
import { computed, onMounted, ref } from 'vue';
import Modal from '../components/Modal.vue';
import { cloud, isOk } from '../host/cloud';
import { now } from '../model/now';
import { t, fmtDuration, fmtNumber, fmtClock, fmtDate } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const d = ref<any>(null);
const loading = ref(false);
onMounted(async () => {
  const id = props.p.job?.taskId;
  if (props.p.source !== 'cloud' || !id) return;
  loading.value = true;
  const r = await cloud('GET', '/v5/project/printHistory/detail', { task_id: id });
  if (isOk(r)) d.value = r.data;
  loading.value = false;
});
const j = computed(() => props.p.job);
const rows = computed(() => {
  const r: [string, string][] = [];
  const job = j.value, x = d.value || {};
  r.push([t('det.file'), job?.name || x.gcode_name || x.file_name || x.name || '—']);
  r.push([t('det.status'), job ? t('job.' + job.state) : '—']);
  if (job?.layer != null && job.totalLayers) r.push([t('det.layers'), `${fmtNumber(job.layer)} / ${fmtNumber(job.totalLayers)}`]);
  if (job?.remainMin != null) r.push([t('det.remaining'), fmtDuration(job.remainMin)]);
  if (job?.elapsedMin != null) r.push([t('det.elapsed'), fmtDuration(job.elapsedMin)]);
  if (job?.remainMin != null && job.state === 'printing') r.push([t('det.ends'), fmtClock(new Date(now.value + job.remainMin * 60000))]);
  const start = x.start_time || x.create_time;
  if (start) r.push([t('det.started'), fmtDate(Number(start))]);
  const est = Number(x.estimated_time_s || x.estimate);
  if (est) r.push([t('det.estimate'), fmtDuration(est / 60)]);
  const md = x.model_dimensions;
  if (md) r.push([t('det.size'), `${fmtNumber(+md.length, 1)} × ${fmtNumber(+md.width, 1)} × ${fmtNumber(+md.height, 1)} mm`]);
  const used = Number(x.total_filament_used ?? x.material_used ?? x.estimate_supplies_usage);
  if (used) r.push([t('det.filament'), fmtNumber(used, 1) + ' g']);
  return r;
});
const sp = computed(() => {
  const s = { ...(d.value?.slice_param || {}), ...(d.value?.print_params || {}) };
  const L: [string, string, (v: any) => string][] = [
    ['layer_height', 'det.sp.layer', (v) => fmtNumber(+v, 2) + ' mm'],
    ['wall_loops', 'det.sp.walls', (v) => String(v)],
    ['sparse_infill_density', 'det.sp.infill', (v) => String(v)],
    ['enable_support', 'det.sp.support', (v) => (Number(v) ? t('common.on') : t('common.off'))],
    ['brim_type', 'det.sp.brim', (v) => (v === 'no_brim' ? t('common.off') : t('common.on'))],
    ['nozzle_temperature', 'det.sp.nozzle', (v) => v + ' °C'],
    ['hot_plate_temp', 'det.sp.bed', (v) => v + ' °C'],
    ['outer_wall_speed', 'det.sp.wallSpeed', (v) => v + ' mm/s'],
  ];
  return L.filter(([k]) => s[k] !== undefined && s[k] !== null && s[k] !== '').map(([k, label, f]) => [t(label), f(s[k])] as [string, string]);
});
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('menu.details')" :width="520" @close="emit('close')">
    <div v-if="!j" class="mut">{{ t('det.none') }}</div>
    <template v-else>
      <dl class="kv"><template v-for="r in rows" :key="r[0]"><dt>{{ r[0] }}</dt><dd class="num">{{ r[1] }}</dd></template></dl>
      <div v-if="loading" class="row mut" style="margin-top:12px"><div class="spin"></div>{{ t('common.loading') }}</div>
      <template v-if="sp.length">
        <h4 class="sec">{{ t('det.slicing') }}</h4>
        <dl class="kv"><template v-for="r in sp" :key="r[0]"><dt>{{ r[0] }}</dt><dd class="num">{{ r[1] }}</dd></template></dl>
      </template>
    </template>
    <template #foot><button class="btn pri" @click="emit('close')">{{ t('common.done') }}</button></template>
  </Modal>
</template>
<style scoped>.sec{margin:18px 0 8px;font-size:12px;text-transform:uppercase;letter-spacing:.04em;color:var(--ink-3)}</style>
