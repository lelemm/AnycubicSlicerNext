<script setup lang="ts">
// Unified control: temperatures, fans, speed mode and lights.
// Save sends, like the official app: while printing one print_update (order 6 / print.update) with only the
// changed settings; while idle one order per changed heater (1216) and per changed fan (1221).
// Lights toggle immediately (1233 / light.control), as the official tiles do.
import { computed, nextTick, onMounted, reactive, ref } from 'vue';
import Modal from '../components/Modal.vue';
import NumField from '../components/NumField.vue';
import { caps, isPrinting } from '../model/caps';
import { limitsFor, boxFanToPct, pctToBoxFan, K2_MODELS } from '../model/limits';
import { send, toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';
import type { PrintSettings } from '../host/commands';

const props = defineProps<{ p: Printer; mode?: string; focus?: string }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const lim = computed(() => limitsFor(props.p));
const printing = computed(() => isPrinting(props.p));
const job = computed(() => props.p.job);

const base = {
  nozzle: Math.round(props.p.temps.nozzle.target ?? 0),
  bed: Math.round(props.p.temps.bed.target ?? 0),
  chamber: props.p.temps.chamber ? Math.round(props.p.temps.chamber.target ?? 0) : null,
  modelFan: props.p.fans.model,
  auxFan: props.p.fans.aux,
  boxFan: lim.value.boxFan ? boxFanToPct(props.p.fans.box, lim.value.boxFanPct) : null,
  speed: props.p.job?.speedMode ?? null,
};
const v = reactive({ ...base, modelFan: base.modelFan ?? 0, auxFan: base.auxFan ?? 0, boxFan: base.boxFan ?? 0, chamber: base.chamber ?? 0, speed: base.speed ?? 2 });
const speedOptions = computed(() => {
  const o = job.value?.speedOptions || [];
  return o.length ? o : [1, 2, 3].map((m) => ({ mode: m, title: '' }));
});
// Our own words for the known modes (the cloud only localises titles for a few languages); the printer's title otherwise.
const speedLabel = (m: { mode: number; title: string }) => (m.mode >= 1 && m.mode <= 4 ? t('speed.' + m.mode) : m.title || String(m.mode));
const saving = ref(false);

const changed = computed(() => {
  const ch: PrintSettings = {};
  if (c.value.nozzleBed && v.nozzle !== base.nozzle) ch.target_nozzle_temp = v.nozzle;
  if (c.value.nozzleBed && v.bed !== base.bed) ch.target_hotbed_temp = v.bed;
  if (base.chamber != null && c.value.fans && v.chamber !== base.chamber) ch.target_chamber_temp = v.chamber;
  if (base.modelFan != null && c.value.fans && v.modelFan !== base.modelFan) ch.fan_speed_pct = v.modelFan;
  if (base.auxFan != null && c.value.fans && v.auxFan !== base.auxFan) ch.aux_fan_speed_pct = v.auxFan;
  if (base.boxFan != null && c.value.fans && v.boxFan !== base.boxFan) ch.box_fan_level = pctToBoxFan(v.boxFan, lim.value.boxFanPct, props.p.fans.box);
  if (c.value.speed && v.speed !== base.speed) ch.print_speed_mode = v.speed;
  return ch;
});
const dirty = computed(() => Object.keys(changed.value).length > 0);

async function save() {
  const p = props.p, ch = { ...changed.value };
  saving.value = true;
  const results: boolean[] = [];
  if (printing.value) {
    // In this path the official planner only sends nozzle/bed targets > 0.
    if (ch.target_nozzle_temp !== undefined && ch.target_nozzle_temp <= 0) delete ch.target_nozzle_temp;
    if (ch.target_hotbed_temp !== undefined && ch.target_hotbed_temp <= 0) delete ch.target_hotbed_temp;
    if (Object.keys(ch).length) results.push((await send(p, 'printUpdate', job.value?.taskId ?? null, ch)).ok);
  } else {
    if (ch.target_nozzle_temp !== undefined) results.push((await send(p, 'setNozzleTemp', ch.target_nozzle_temp)).ok);
    if (ch.target_hotbed_temp !== undefined) results.push((await send(p, 'setBedTemp', ch.target_hotbed_temp)).ok);
    if (ch.target_chamber_temp !== undefined) results.push((await send(p, 'setChamberTemp', ch.target_chamber_temp)).ok);
    if (ch.fan_speed_pct !== undefined) results.push((await send(p, 'setFan', { fan_speed_pct: ch.fan_speed_pct })).ok);
    if (ch.aux_fan_speed_pct !== undefined) results.push((await send(p, 'setFan', { aux_fan_speed_pct: ch.aux_fan_speed_pct })).ok);
    if (ch.box_fan_level !== undefined) results.push((await send(p, 'setFan', { box_fan_level: ch.box_fan_level })).ok);
  }
  saving.value = false;
  if (results.every(Boolean)) { toast('ok', t('ctl.sent')); emit('close'); } else toast('err', t('cmd.failed'));
}

const LIGHTS: Record<number, string> = { 1: 'light.head', 2: 'light.box', 3: 'light.camera' };
const lightBusy = ref<number | null>(null);
async function toggleLight(type: number, on: boolean) {
  const p = props.p;
  lightBusy.value = type;
  let r;
  if (type === 3 && K2_MODELS.includes(p.modelId) && printing.value) r = await send(p, 'printUpdate', job.value?.taskId ?? null, { light: on ? 1 : 0 });
  else r = await send(p, 'setLight', type, on);
  lightBusy.value = null;
  if (r.ok) { const l = p.lights.find((x) => x.type === type); if (l) { l.status = on ? 1 : 0; l.brightness = on ? 100 : 0; } }
  else toast('err', t('cmd.failed'));
}
const lights = computed(() => [...props.p.lights].sort((a, b) => a.type - b.type).filter((l) => LIGHTS[l.type]));
// Each entry point opens the same dialog at its own section: "Adjust" (temperatures), "Fans and lights", "Speed".
const section = computed(() => props.focus || (props.mode === 'lights' ? 'fans' : 'temps'));
const title = computed(() => section.value === 'fans' ? t('more.fansLights') : section.value === 'speed' ? t('more.speed') : t('ctl.title'));
// The door's own sections come first, so they are what the user sees on opening (no scrolling, no cut labels).
const ORDER: Record<string, string[]> = { temps: ['temps', 'fans', 'speed', 'lights'], fans: ['fans', 'lights', 'temps', 'speed'], speed: ['speed', 'temps', 'fans', 'lights'] };
const ord = (k: string) => ORDER[section.value].indexOf(k);
onMounted(async () => {
  await nextTick();
  if (section.value === 'temps') return;
  const el = document.querySelector<HTMLElement>(`.dlg [data-sec="${section.value === 'fans' ? 'fans' : 'speed'}"]`) || document.querySelector<HTMLElement>('.dlg [data-sec="lights"]');
  el?.classList.add('focus');
});
const range = (r: [number, number]) => t('ctl.range', { a: r[0], b: r[1] });
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="title" :width="520" @close="emit('close')">
    <p v-if="printing" class="note mut">{{ t('ctl.printingNote') }}</p>
    <div class="secs">
    <div class="blk" :style="{ order: ord('temps') }">
    <h4 class="sec" data-sec="temps">{{ t('ctl.temps') }}</h4>
    <div class="lst">
      <div class="r"><span class="grow">{{ t('temp.nozzle') }}<small class="mut">{{ t('temp.now', { v: Math.round(p.temps.nozzle.cur ?? 0) }) }} · {{ range(lim.nozzle) }}</small></span>
        <NumField v-model="v.nozzle" :min="lim.nozzle[0]" :max="lim.nozzle[1]" unit="°C" :label="t('temp.nozzle')" :disabled="!c.nozzleBed" /></div>
      <div class="r"><span class="grow">{{ t('temp.bed') }}<small class="mut">{{ t('temp.now', { v: Math.round(p.temps.bed.cur ?? 0) }) }} · {{ range(lim.bed) }}</small></span>
        <NumField v-model="v.bed" :min="lim.bed[0]" :max="lim.bed[1]" unit="°C" :label="t('temp.bed')" :disabled="!c.nozzleBed" /></div>
      <div v-if="base.chamber != null" class="r"><span class="grow">{{ t('temp.chamber') }}<small class="mut">{{ range(lim.chamber) }}</small></span>
        <NumField v-model="v.chamber" :min="lim.chamber[0]" :max="lim.chamber[1]" unit="°C" :label="t('temp.chamber')" :disabled="!c.fans" /></div>
    </div>
    <p v-if="!c.nozzleBed && p.status !== 'offline'" class="mut small">{{ t('ctl.heatLocked') }}</p>
    </div>

    <div v-if="base.modelFan != null || base.auxFan != null || base.boxFan != null" class="blk" :style="{ order: ord('fans') }">
      <h4 class="sec" data-sec="fans">{{ t('ctl.fans') }}</h4>
      <div class="lst">
        <div v-if="base.modelFan != null" class="r"><span class="grow">{{ t('fan.model') }}</span>
          <input type="range" min="0" max="100" step="5" v-model.number="v.modelFan" :disabled="!c.fans" :aria-label="t('fan.model')" /><b class="num pct">{{ v.modelFan }}%</b></div>
        <div v-if="base.auxFan != null" class="r"><span class="grow">{{ t('fan.aux') }}</span>
          <input type="range" min="0" max="100" step="5" v-model.number="v.auxFan" :disabled="!c.fans" :aria-label="t('fan.aux')" /><b class="num pct">{{ v.auxFan }}%</b></div>
        <div v-if="base.boxFan != null" class="r"><span class="grow">{{ t('fan.box') }}</span>
          <input type="range" min="0" max="100" :step="lim.boxFanPct ? 5 : 25" v-model.number="v.boxFan" :disabled="!c.fans" :aria-label="t('fan.box')" /><b class="num pct">{{ v.boxFan }}%</b></div>
      </div>
    </div>

    <div class="blk" :style="{ order: ord('speed') }">
    <h4 class="sec" data-sec="speed">{{ t('more.speed') }}</h4>
    <div v-if="c.speed" class="seg wide" role="radiogroup">
      <button v-for="o in speedOptions" :key="o.mode" :class="{ on: v.speed === o.mode }" role="radio" :aria-checked="v.speed === o.mode" @click="v.speed = o.mode">{{ speedLabel(o) }}</button>
    </div>
    <p v-else class="mut small">{{ t('more.speedWhy') }}</p>
    </div>

    <div v-if="lights.length" class="blk" :style="{ order: ord('lights') }">
      <h4 class="sec" data-sec="lights">{{ t('ctl.lights') }}</h4>
      <div class="lst">
        <div v-for="l in lights" :key="l.type" class="r"><span class="grow">{{ t(LIGHTS[l.type]) }}</span>
          <button :class="['sw', { on: l.status === 1 }]" role="switch" :aria-checked="l.status === 1" :aria-label="t(LIGHTS[l.type])" :disabled="!c.control || lightBusy === l.type" @click="toggleLight(l.type, l.status !== 1)"></button></div>
      </div>
    </div>
    </div>
    <template #foot>
      <span class="mut grow small">{{ dirty ? t('ctl.pending', { n: Object.keys(changed).length }) : '' }}</span>
      <button class="btn" @click="emit('close')">{{ t('common.cancel') }}</button>
      <button class="btn pri" :disabled="!dirty || saving || !c.control" @click="save">{{ t('common.apply') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.sec{margin:16px 0 4px;font-size:12px;text-transform:uppercase;letter-spacing:.04em;color:var(--ink-3);font-weight:650}
.secs{display:flex;flex-direction:column}
.blk .sec{margin-top:16px}
.blk[style*="order: 0"] .sec{margin-top:4px}
.sec.focus{color:var(--brand);animation:flash 1.6s ease-out}
@keyframes flash{0%{background:var(--brand-soft)}100%{background:transparent}}
.r{display:flex;align-items:center;gap:12px;min-height:48px;padding:4px 0}
.r small{display:block;font-size:11.5px}
.r input[type=range]{width:160px;accent-color:var(--brand)}
.pct{width:44px;text-align:right}
.note{margin:0 0 6px;padding:8px 10px;border-radius:8px;background:var(--surface-2);font-size:12.5px}
.small{font-size:12px;margin:6px 0 0}
.seg.wide{display:flex}.seg.wide button{flex:1;height:30px}
</style>
