<script setup lang="ts">
// Send sheet: the plate the user sliced and clicked "Print" for. Printer, task name, the options the printer
// reports, the ACE mapping for multi-material jobs, one primary button. The host does the upload and the start.
import { computed, onMounted, reactive, ref, watch } from 'vue';
import Modal from '../components/Modal.vue';
import { configRead, configWrite } from '../host/bridge';
import { discardPrint, printJob, printProgress, sendPrint, type PrintJob, type PrintStep } from '../host/print';
import { login, printerList, select, selected, toast } from '../model/store';
import { OPTION_KEYS, blockReason, defaultOptions, loadedSlots, needsMapping, prematch, printOptions, type OptionKey } from '../model/printSend';
import { rgbHex } from '../model/materials';
import { t } from '../i18n';

const props = defineProps<{ job: PrintJob }>();
const MEMORY_KEY = 'print_task_settings';

const cloudPrinters = computed(() => printerList.value.filter((p) => p.source === 'cloud'));
const printer = computed(() => (selected.value?.source === 'cloud' ? selected.value : null));
const name = ref(props.job.task_name);
const opts = reactive<Record<OptionKey, number>>(defaultOptions());
const mapping = reactive<Record<number, string>>({});
let memory: Record<string, Partial<Record<OptionKey, number>>> = {};

const sending = computed(() => printProgress.value?.job_id === props.job.id && printProgress.value.state === 'running');
const failed = computed(() => (printProgress.value?.job_id === props.job.id && printProgress.value.state === 'error' ? printProgress.value : null));
const available = computed(() => (printer.value ? printOptions(printer.value) : null));
const slots = computed(() => (printer.value ? loadedSlots(printer.value) : []));
const mapped = computed(() => needsMapping(slots.value)); // a box is connected: every filament gets a slot (§11)
const block = computed(() => (login.value.loggedIn ? blockReason(props.job, printer.value, name.value, mapping, slots.value) : 'print.block.signIn'));
// The model check names both sides, so a plate sliced with another printer profile is obvious at a glance.
const blockText = computed(() => block.value === 'print.block.model'
  ? t('print.block.model', { job: props.job.printer_model || '?', printer: printer.value?.properties.modelName || printer.value?.model || '?' })
  : block.value ? t(block.value) : '');

onMounted(async () => {
  try { memory = JSON.parse((await configRead(MEMORY_KEY)) || '{}') || {}; } catch { memory = {}; }
  if (!printer.value) {
    const first = cloudPrinters.value.find((p) => p.status === 'free') || cloudPrinters.value[0];
    if (first) await select(first.key);
  }
  applyMemory();
});
// Per printer: remembered options (as the official dialog), and a fresh pre-match of the slots.
function applyMemory() {
  const p = printer.value;
  Object.assign(opts, defaultOptions(), p ? memory[p.id] || {} : {});
}
watch(() => printer.value?.id, applyMemory);
watch([slots, () => printer.value?.id], () => {
  const m = prematch(props.job.filaments, slots.value);
  for (const k of Object.keys(mapping)) delete mapping[Number(k)];
  Object.assign(mapping, m);
}, { immediate: true });

const optionRows = computed(() => {
  const a = available.value;
  if (!a) return [];
  return OPTION_KEYS.filter((k) => a[k]).map((k) => ({
    key: k, label: t('print.opt.' + k),
    disabled: k === 'camera_timelapse' && !a.camera,
    hint: k === 'camera_timelapse' && !a.camera ? t('print.noCamera') : '',
  }));
});
const isOn = (k: OptionKey, disabled: boolean) => !disabled && opts[k] === 1;

const STEP_LABEL: Record<PrintStep, string> = { lock: 'print.step.lock', upload: 'print.step.upload', register: 'print.step.register', parse: 'print.step.parse', start: 'print.step.start', done: 'print.step.start' };
const progressText = computed(() => {
  const pr = printProgress.value;
  if (!pr || pr.job_id !== props.job.id || pr.state !== 'running') return '';
  return pr.step === 'upload' ? t('print.step.uploadPct', { p: pr.percent ?? 0 }) : t(STEP_LABEL[pr.step]);
});
const percent = computed(() => {
  const pr = printProgress.value;
  if (!pr || pr.state !== 'running') return 0;
  const base: Record<string, number> = { lock: 2, upload: 5, register: 80, parse: 85, start: 95 };
  return pr.step === 'upload' ? 5 + Math.round((pr.percent ?? 0) * 0.75) : base[pr.step] ?? 0;
});

async function start() {
  const p = printer.value;
  if (!p || block.value || sending.value) return;
  const a = available.value!;
  const settings = { auto_leveling: 0, vibration_compensation: 0, flow_calibration: 0, camera_timelapse: 0 };
  for (const r of optionRows.value) settings[r.key] = isOn(r.key, r.disabled) ? 1 : 0;
  memory[p.id] = { ...opts };
  configWrite(MEMORY_KEY, JSON.stringify(memory));
  // §11: with a box connected every filament is mapped and ams_info is sent, also for a single filament.
  const ams = mapped.value ? props.job.filaments.map((f) => {
    const s = slots.value.find((x) => x.key === mapping[f.index])!;
    return { paint_index: f.index, ams_index: s.amsIndex, paint_color: [...f.color], ams_color: [...s.color], material_type: f.type };
  }) : [];
  printProgress.value = { job_id: props.job.id, step: 'lock', state: 'running' };
  const r = await sendPrint({ job_id: props.job.id, printer_id: Number(p.id), task_name: name.value.trim(), use_3mf: a.gcode3mf, settings, ams });
  if (!r.ok) {
    // Refused by the host before anything was sent (another send running, signed out, ...).
    const known: Record<string, string> = { busy: 'print.err.busy', 'not signed in': 'print.err.signIn' };
    printProgress.value = { job_id: props.job.id, step: 'lock', state: 'error', failed_step: 'lock', msg: r.msg && known[r.msg] ? t(known[r.msg]) : r.msg };
  }
}
watch(printProgress, (pr) => {
  if (pr?.job_id === props.job.id && pr.state === 'done') {
    toast('ok', t('print.sent'));
    printJob.value = null;
    printProgress.value = null;
  }
});
function close() { if (!sending.value) discardPrint(); }
const slotLabel = (key: string) => {
  const s = slots.value.find((x) => x.key === key);
  return s ? t('print.slot', { b: s.box + 1, n: s.index + 1, type: s.type }) : '';
};
const statusText = (st: string) => t('status.' + st);
</script>
<template>
  <Modal :title="t('print.title')" :width="520" :closable="!sending" @close="close">
    <div class="field">
      <label for="ps-printer">{{ t('print.printer') }}</label>
      <select id="ps-printer" class="input" :value="printer?.key || ''" :disabled="sending || !cloudPrinters.length" @change="select(($event.target as HTMLSelectElement).value)">
        <option v-if="!printer" value="" disabled>{{ t('print.pickPrinter') }}</option>
        <option v-for="p in cloudPrinters" :key="p.key" :value="p.key">{{ (p.name || p.model) + ' · ' + statusText(p.status) }}</option>
      </select>
    </div>
    <div class="field" style="margin-top:12px">
      <label for="ps-name">{{ t('print.task') }}</label>
      <input id="ps-name" v-model="name" class="input" maxlength="120" :disabled="sending" />
    </div>

    <div v-if="mapped" class="sec">
      <div class="lbl">{{ t('print.material') }}</div>
      <div v-for="f in job.filaments" :key="f.index" class="maprow">
        <span class="chip" :style="{ background: rgbHex(f.color) }"></span>
        <span class="one ftype">{{ f.type || '?' }}</span>
        <span class="mut arrow">→</span>
        <span class="chip" :style="{ background: mapping[f.index] ? rgbHex(slots.find((s) => s.key === mapping[f.index])!.color) : 'transparent' }" :class="{ none: !mapping[f.index] }"></span>
        <select class="input grow" :value="mapping[f.index] || ''" :disabled="sending" :aria-label="t('print.slotFor', { n: f.index + 1 })" @change="mapping[f.index] = ($event.target as HTMLSelectElement).value">
          <option value="" disabled>{{ t('print.pickSlot') }}</option>
          <option v-for="s in slots" :key="s.key" :value="s.key">{{ slotLabel(s.key) }}</option>
        </select>
      </div>
    </div>

    <div v-if="optionRows.length" class="sec">
      <div class="lbl">{{ t('print.options') }}</div>
      <div v-for="r in optionRows" :key="r.key" class="optrow">
        <div class="grow"><div>{{ r.label }}</div><div v-if="r.hint" class="mut small">{{ r.hint }}</div></div>
        <button :class="['sw', { on: isOn(r.key, r.disabled) }]" role="switch" :aria-checked="isOn(r.key, r.disabled)" :aria-label="r.label"
          :disabled="sending || r.disabled" @click="opts[r.key] = opts[r.key] ? 0 : 1"></button>
      </div>
    </div>

    <div v-if="block && !sending" class="note warn" role="status">{{ blockText }}</div>
    <div v-if="failed && !sending" class="note bad" role="alert">
      <b>{{ t('print.failed', { step: t('print.stepName.' + (failed.failed_step || failed.step)) }) }}</b>
      <div v-if="failed.msg" class="msg">{{ failed.msg }}</div>
    </div>
    <div v-if="sending" class="prog" role="status">
      <div class="row"><span class="spin"></span><span class="grow">{{ progressText }}</span></div>
      <div class="bar"><i :style="{ width: percent + '%' }"></i></div>
    </div>

    <template #foot>
      <button class="btn" :disabled="sending" @click="close">{{ t('common.cancel') }}</button>
      <button class="btn pri" :disabled="!!block || sending" @click="start">{{ failed ? t('print.retry') : t('print.send') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.sec{margin-top:16px;display:flex;flex-direction:column;gap:8px}
.lbl{font-size:12px;color:var(--ink-3);font-weight:550}
.maprow{display:flex;align-items:center;gap:8px}
.ftype{width:64px;font-weight:550}
.arrow{flex:none}
.chip{width:18px;height:18px;border-radius:5px;box-shadow:inset 0 0 0 1px rgba(0,0,0,.2);flex:none}
.chip.none{box-shadow:inset 0 0 0 1px var(--line-strong);background:repeating-linear-gradient(45deg,transparent 0 3px,var(--line) 3px 5px)!important}
[data-theme="dark"] .chip{box-shadow:inset 0 0 0 1px rgba(255,255,255,.3)}
.optrow{display:flex;align-items:center;gap:12px;min-height:30px}
.small{font-size:12px}
.note{margin-top:14px;padding:9px 11px;border-radius:8px;font-weight:550}
.note.warn{background:var(--warn-soft);color:var(--warn)}
.note.bad{background:var(--bad-soft);color:var(--bad)}
.note .msg{font-weight:450;margin-top:3px;overflow-wrap:anywhere}
.prog{margin-top:14px;display:flex;flex-direction:column;gap:8px}
</style>
