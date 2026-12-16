<script setup lang="ts">
// Firmware update (cloud printers only, as in the official app). Printer: GET /work/printer/update_version
// {id, target_version}; ACE box: POST /v2/printer/update_multi_color_box_version {id, box_id}; "Update all" (feature
// one_click_update_support): order 1258 with the version records. Progress arrives as `ota` reports.
import { computed, onBeforeUnmount, onMounted, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Confirm from '../components/Confirm.vue';
import Icon from '../components/Icon.vue';
import { cloud, isOk } from '../host/cloud';
import { loadCloudHome, reportListeners, toast } from '../model/store';
import { printerPicture } from '../model/pictures';
import { t } from '../i18n';
import type { Printer } from '../model/types';
import type { ReportEnvelope } from '../host/mqtt';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const pic = computed(() => printerPicture(props.p.model));
const busyPrinter = computed(() => props.p.status !== 'free');
const progress = ref<Record<string, { state: string; pct?: number }>>({});
const asking = ref<null | { kind: 'main' } | { kind: 'box'; id: number } | { kind: 'all' }>(null);
const OTA_STATE: Record<string, string> = { start: 'fw.s.start', downloading: 'fw.s.downloading', 'update-success': 'fw.s.success', 'update-failed': 'fw.s.failed', 'download-failed': 'fw.s.dlFailed', updating: 'fw.s.updating', canceled: 'fw.s.canceled' };
const listener = (p: Printer, env: ReportEnvelope) => {
  if (p.key !== props.p.key || env.type !== 'ota') return;
  const d = env.data || {};
  const k = d.box_id !== undefined && d.box_id !== null && Number(d.box_id) >= 0 ? 'box' + d.box_id : 'main';
  progress.value = { ...progress.value, [k]: { state: String(env.state || ''), pct: Number(d.progress ?? d.current_progress) || undefined } };
  if (env.state === 'update-success') loadCloudHome(props.p);
};
onMounted(() => reportListeners.add(listener));
onBeforeUnmount(() => reportListeners.delete(listener));

const rows = computed(() => {
  const r: { key: string; label: string; version: string; target?: string; desc?: string; need: boolean; box?: number }[] = [];
  const f = props.p.firmware;
  r.push({ key: 'main', label: props.p.name || props.p.model, version: f?.version || '—', target: f?.target, desc: f?.desc, need: !!f?.needUpdate });
  for (const b of props.p.boxes) if (b.firmware) r.push({ key: 'box' + b.id, label: t('mat.ace', { n: b.id + 1 }), version: b.firmware.version || '—', target: b.firmware.target, desc: b.firmware.desc, need: !!b.firmware.needUpdate, box: b.id });
  return r;
});
const anyNeed = computed(() => rows.value.some((r) => r.need));
const oneClick = computed(() => Number(props.p.features.one_click_update_support) === 1 && rows.value.filter((r) => r.need).length > 1);

const OTA_KEYS = ['id', 'model_id', 'machine_version', 'peripheral_version', 'firmware_version', 'firmware_name', 'firmware_url', 'firmware_size', 'firmware_md5', 'parent_id', 'force_update', 'time_cost', 'update_desc', 'create_date'];
const pickOta = (v: any) => Object.fromEntries(OTA_KEYS.filter((k) => v?.[k] !== undefined && v?.[k] !== null).map((k) => [k, v[k]]));

async function go() {
  const a = asking.value; asking.value = null;
  if (!a) return;
  let r;
  if (a.kind === 'main') r = await cloud('GET', '/work/printer/update_version', { id: props.p.id, target_version: props.p.firmware?.target });
  else if (a.kind === 'box') r = await cloud('POST', '/v2/printer/update_multi_color_box_version', { id: Number(props.p.id), box_id: a.id });
  else {
    const items = [props.p.properties.versionRaw, ...(props.p.properties.boxVersionsRaw || [])].filter((v: any) => v && Number(v.need_update) === 1).map(pickOta);
    r = await cloud('POST', '/work/operation/sendOrder', { order_id: 1258, printer_id: Number(props.p.id), data: items });
  }
  if (isOk(r)) {
    if (r.data && Number(r.data.need_update) === 0) toast('info', t('fw.already'));
    else { const k = a.kind === 'box' ? 'box' + a.id : 'main'; progress.value = { ...progress.value, [k]: { state: 'start' } }; toast('ok', t('fw.startedToast')); }
  } else toast('err', r.msg || t('cmd.failed'));
}
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('menu.firmware')" :width="560" @close="emit('close')">
    <p v-if="busyPrinter" class="mut note">{{ p.status === 'offline' ? t('fw.offline') : t('fw.busy') }}</p>
    <div class="lst">
      <div v-for="r in rows" :key="r.key" class="r">
        <div class="ico"><img v-if="r.key === 'main' && pic" :src="pic" alt="" /><Icon v-else :name="r.key === 'main' ? 'printer' : 'drop'" size="l" /></div>
        <div class="grow" style="min-width:0">
          <b class="one">{{ r.label }}</b>
          <div class="mut num small">{{ t('fw.current', { v: r.version }) }}<template v-if="r.need && r.target"> → <b class="new">{{ r.target }}</b></template></div>
          <div v-if="progress[r.key]" class="small prog">{{ t(OTA_STATE[progress[r.key].state] || 'fw.s.start') }}<span v-if="progress[r.key].pct"> · {{ progress[r.key].pct }}%</span></div>
          <p v-if="r.need && r.desc" class="desc">{{ r.desc }}</p>
        </div>
        <button v-if="r.need" class="btn sm pri" :disabled="busyPrinter || !!progress[r.key]" @click="asking = r.box === undefined ? { kind: 'main' } : { kind: 'box', id: r.box }">{{ t('fw.update') }}</button>
        <span v-else class="pill free">{{ t('fw.upToDate') }}</span>
      </div>
    </div>
    <template #foot>
      <button v-if="oneClick" class="btn" :disabled="busyPrinter" @click="asking = { kind: 'all' }">{{ t('fw.updateAll') }}</button>
      <span class="grow"></span>
      <button class="btn pri" @click="emit('close')">{{ anyNeed ? t('common.later') : t('common.done') }}</button>
    </template>
    <Confirm v-if="asking" :title="t('fw.confirmTitle')" :text="t('fw.confirmText')" :ok-label="t('fw.update')" @ok="go" @cancel="asking = null" />
  </Modal>
</template>
<style scoped>
.r{display:flex;align-items:flex-start;gap:12px;padding:12px 0}
.ico{width:48px;height:48px;border-radius:10px;background:var(--surface-3);display:grid;place-items:center;flex:none;color:var(--ink-3);overflow:hidden}
.ico img{width:100%;height:100%;object-fit:contain}
.small{font-size:12px}
.new{color:var(--brand)}
.prog{color:var(--brand);margin-top:2px}
.desc{white-space:pre-line;font-size:12px;color:var(--ink-2);margin:6px 0 0;max-height:120px;overflow:auto}
.note{margin:0 0 8px;padding:8px 10px;border-radius:8px;background:var(--surface-2);font-size:12.5px}
</style>
