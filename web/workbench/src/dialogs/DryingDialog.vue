<script setup lang="ts">
// Drying settings for one ACE box: preset by material, temperature 40–65 °C, duration 5 min–24 h.
import { computed, ref } from 'vue';
import Modal from '../components/Modal.vue';
import NumField from '../components/NumField.vue';
import { caps } from '../model/caps';
import { send, toast } from '../model/store';
import { DRY_PRESETS, DRY_TEMP, DRY_MAX_MINUTES, DRY_MIN_MINUTES, defaultDryFor } from '../model/materials';
import { t, fmtDuration } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer; boxId: number }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const box = computed(() => props.p.boxes.find((b) => b.id === props.boxId) || null);
const running = computed(() => box.value?.drying.status === 1);
const def = defaultDryFor((box.value?.slots || []).filter((s) => s.status !== 4).map((s) => s.type));
const temp = ref(running.value ? box.value!.drying.targetTemp : def.temp);
const startMin = running.value ? box.value!.drying.duration || def.minutes : def.minutes;
const hours = ref(Math.floor(startMin / 60));
const mins = ref(startMin % 60);
const total = computed(() => Math.max(DRY_MIN_MINUTES, Math.min(DRY_MAX_MINUTES, hours.value * 60 + mins.value)));
const busy = ref(false);
function pick(name: string) { const pr = DRY_PRESETS.find((x) => x.name === name); if (pr) { temp.value = pr.temp; hours.value = pr.hours; mins.value = 0; } }
async function start() {
  busy.value = true;
  const r = await send(props.p, 'setDrying', props.boxId, true, temp.value, total.value);
  busy.value = false;
  if (r.ok) { toast('ok', t('dry.started')); emit('close'); } else toast('err', t('cmd.failed'));
}
async function stop() {
  busy.value = true;
  const r = await send(props.p, 'setDrying', props.boxId, false);
  busy.value = false;
  if (r.ok) { toast('ok', t('dry.stopped')); emit('close'); } else toast('err', t('cmd.failed'));
}
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('dry.dialogTitle', { n: boxId + 1 })" :width="480" @close="emit('close')">
    <div v-if="running" class="state row"><span class="grow">{{ t('dry.running', { t: box!.drying.targetTemp, d: fmtDuration(box!.drying.remain) }) }}</span></div>
    <div class="field">
      <label for="pr">{{ t('dry.preset') }}</label>
      <select id="pr" class="input" @change="pick(($event.target as HTMLSelectElement).value)">
        <option value="">{{ t('dry.presetPick') }}</option>
        <option v-for="x in DRY_PRESETS" :key="x.name" :value="x.name">{{ t('dry.presetItem', { n: x.name, t: x.temp, h: x.hours }) }}</option>
      </select>
    </div>
    <div class="grid">
      <div class="field"><label>{{ t('dry.temp') }}</label><NumField v-model="temp" :min="DRY_TEMP[0]" :max="DRY_TEMP[1]" unit="°C" :label="t('dry.temp')" /></div>
      <div class="field"><label>{{ t('dry.time') }}</label>
        <div class="row"><NumField v-model="hours" :min="0" :max="24" unit="h" :label="t('dry.hours')" /><NumField v-model="mins" :min="0" :max="59" :step="5" unit="min" :label="t('dry.minutes')" /></div></div>
    </div>
    <p class="mut small">{{ t('dry.hint', { a: DRY_TEMP[0], b: DRY_TEMP[1], d: fmtDuration(total) }) }}</p>
    <template #foot>
      <button v-if="running" class="btn danger" :disabled="busy || !c.drying" @click="stop">{{ t('dry.stop') }}</button>
      <span class="grow"></span>
      <button class="btn" @click="emit('close')">{{ t('common.cancel') }}</button>
      <button class="btn pri" :disabled="busy || !c.drying" @click="start">{{ running ? t('dry.restart') : t('dry.start') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.grid{display:grid;grid-template-columns:auto 1fr;gap:16px;margin-top:14px}
.state{padding:8px 10px;border-radius:8px;background:var(--brand-soft);color:var(--brand);margin-bottom:12px;font-weight:550}
.small{font-size:12px;margin:12px 0 0}
</style>
