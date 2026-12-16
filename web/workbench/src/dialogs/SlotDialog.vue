<script setup lang="ts">
// Material settings for one ACE slot (boxId >= 0) or the external rack (boxId = -1).
import { computed, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Confirm from '../components/Confirm.vue';
import { caps, isIdle } from '../model/caps';
import { send, toast } from '../model/store';
import { MATERIAL_TYPES, SWATCHES, hexRgb, rgbHex } from '../model/materials';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer; boxId: number; index: number }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const box = computed(() => props.p.boxes.find((b) => b.id === props.boxId) || null);
const slot = computed(() => (box.value ? box.value.slots.find((s) => s.index === props.index) : props.p.rack) || null);
const type = ref(slot.value?.type && slot.value.type !== '?' ? slot.value.type : 'PLA');
const color = ref<[number, number, number]>(slot.value?.color && slot.value.color[0] >= 0 ? [...slot.value.color] as [number, number, number] : [255, 255, 255]);
const types = computed(() => (MATERIAL_TYPES.includes(type.value) ? MATERIAL_TYPES : [type.value, ...MATERIAL_TYPES]));
const title = computed(() => (box.value ? t('slot.title', { n: props.index + 1, b: props.boxId + 1 }) : t('slot.rackTitle')));
const busy = ref(false);
const loaded = computed(() => (box.value ? box.value.loadedSlot === props.index : false));
const empty = computed(() => slot.value?.status === 4);
const canFeed = computed(() => c.value.editSlot && isIdle(props.p));
const asking = ref<null | 1 | 2>(null);

async function save() {
  busy.value = true;
  const r = box.value
    ? await send(props.p, 'setSlot', props.boxId, { index: props.index, type: type.value, color: color.value,
        extra: { brand_name: 'anycubic', edit_status: 1, status: slot.value?.status ?? 5, sku: '', icon_type: 0, color_group: [[...color.value, 255]] } })
    : await send(props.p, 'setRack', type.value, color.value);
  busy.value = false;
  if (r.ok) { toast('ok', t('slot.saved')); emit('close'); } else toast('err', t('cmd.failed'));
}
async function feed(kind: 1 | 2) {
  asking.value = null;
  busy.value = true;
  const r = box.value ? await send(props.p, 'feedFilament', props.boxId, props.index, kind) : await send(props.p, 'rackFeed', kind);
  busy.value = false;
  if (r.ok) { toast('info', kind === 1 ? t('slot.loading') : t('slot.unloading')); emit('close'); } else toast('err', t('cmd.failed'));
}
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="title" :width="500" @close="emit('close')">
    <div class="top row">
      <span class="reel" :style="{ background: rgbHex(color) }"></span>
      <div class="grow">
        <b class="t2">{{ type }}</b>
        <div class="mut num">{{ rgbHex(color).toUpperCase() }}<span v-if="loaded"> · {{ t('slot.inUse') }}</span></div>
      </div>
    </div>
    <div class="field" style="margin-top:14px">
      <label for="mt">{{ t('slot.type') }}</label>
      <select id="mt" class="input" v-model="type" :disabled="!c.editSlot">
        <option v-for="x in types" :key="x" :value="x">{{ x }}</option>
      </select>
    </div>
    <div class="field" style="margin-top:12px">
      <label>{{ t('slot.color') }}</label>
      <div class="sws">
        <button v-for="s in SWATCHES" :key="s.join()" :class="['swc', { on: rgbHex(s) === rgbHex(color) }]" :style="{ background: rgbHex(s) }" :aria-label="rgbHex(s)" :disabled="!c.editSlot" @click="color = [...s] as [number, number, number]"></button>
        <label class="swc custom" :title="t('slot.custom')"><input type="color" :value="rgbHex(color)" :disabled="!c.editSlot" @input="color = hexRgb(($event.target as HTMLInputElement).value)" />+</label>
      </div>
    </div>
    <p v-if="!c.editSlot" class="mut small">{{ t('mat.busyEdit') }}</p>
    <template #foot>
      <button class="btn ghost" :disabled="!canFeed || busy || empty" @click="asking = 1">{{ t('slot.load') }}</button>
      <button class="btn ghost" :disabled="!canFeed || busy" @click="asking = 2">{{ t('slot.unload') }}</button>
      <span class="grow"></span>
      <button class="btn" @click="emit('close')">{{ t('common.cancel') }}</button>
      <button class="btn pri" :disabled="!c.editSlot || busy" @click="save">{{ t('common.save') }}</button>
    </template>
    <Confirm v-if="asking" :title="asking === 1 ? t('slot.load') : t('slot.unload')" :text="asking === 1 ? t('slot.loadText') : t('slot.unloadText')"
      :ok-label="asking === 1 ? t('slot.load') : t('slot.unload')" @ok="feed(asking!)" @cancel="asking = null" />
  </Modal>
</template>
<style scoped>
.reel{width:56px;height:56px;border-radius:50%;position:relative;box-shadow:inset 0 0 0 1px rgba(0,0,0,.18);flex:none}
.reel::after{content:"";position:absolute;inset:18px;border-radius:50%;background:var(--surface);box-shadow:inset 0 0 0 1px var(--line)}
.top{gap:14px}
.sws{display:flex;flex-wrap:wrap;gap:8px}
.swc{width:28px;height:28px;border-radius:8px;box-shadow:inset 0 0 0 1px rgba(0,0,0,.18);position:relative;display:grid;place-items:center;color:var(--ink-2);cursor:pointer}
.swc.on{outline:2px solid var(--brand);outline-offset:2px}
.custom{border:1px dashed var(--line-strong);box-shadow:none;font-weight:700}
.custom input{position:absolute;inset:0;opacity:0;cursor:pointer}
.small{font-size:12px;margin:10px 0 0}
</style>
