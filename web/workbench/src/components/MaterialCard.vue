<script setup lang="ts">
import { computed, ref, watch } from 'vue';
import Icon from './Icon.vue';
import { caps } from '../model/caps';
import { send, toast } from '../model/store';
import { openDialog } from '../model/ui';
import { t, fmtDuration } from '../i18n';
import type { Printer, Slot } from '../model/types';

const props = defineProps<{ p: Printer }>();
const c = computed(() => caps(props.p));
// tab: 'rack' or box id
const tab = ref<string>('');
const tabs = computed(() => {
  const list: { id: string; label: string }[] = [];
  if (props.p.rack) list.push({ id: 'rack', label: t('mat.rack') });
  for (const b of props.p.boxes) list.push({ id: 'b' + b.id, label: t('mat.ace', { n: b.id + 1 }) });
  return list;
});
watch(tabs, (l) => { if (!l.find((x) => x.id === tab.value)) tab.value = (l.find((x) => x.id !== 'rack') || l[0])?.id || ''; }, { immediate: true });
const box = computed(() => (tab.value.startsWith('b') ? props.p.boxes.find((b) => 'b' + b.id === tab.value) || null : null));
const slots = computed<Slot[]>(() => (box.value ? box.value.slots : props.p.rack ? [props.p.rack] : []));
const rgb = (s: Slot) => (s.color ? `rgb(${s.color[0]},${s.color[1]},${s.color[2]})` : 'transparent');
const empty = (s: Slot) => s.status === 4 || (!s.type && !s.color);
const dryOn = computed(() => !!box.value && box.value.drying.status === 1);

function openSlot(s: Slot) {
  if (!c.value.editSlot) { toast('info', t('mat.busyEdit')); return; }
  openDialog('slot', { boxId: box.value ? box.value.id : -1, index: s.index });
}
async function toggleDry() {
  const b = box.value;
  if (!b) return;
  if (dryOn.value) {
    const r = await send(props.p, 'setDrying', b.id, false);
    if (!r.ok) toast('err', t('cmd.failed'));
  } else openDialog('drying', { boxId: b.id });
}
</script>
<template>
  <section class="card mat">
    <div class="row hd">
      <span class="t2 grow one">{{ t('mat.title') }}</span>
      <div v-if="tabs.length > 1" class="seg" role="tablist">
        <button v-for="x in tabs" :key="x.id" role="tab" :class="{ on: x.id === tab }" @click="tab = x.id">{{ x.label }}</button>
      </div>
    </div>
    <div v-if="!slots.length" class="mut" style="padding:8px 0">{{ p.loaded ? t('mat.none') : p.status === 'offline' ? t('mat.offline') : t('common.loading') }}</div>
    <div v-else class="spools" :style="{ gridTemplateColumns: `repeat(${Math.max(4, slots.length)}, minmax(0,1fr))` }">
      <button v-for="s in slots" :key="s.index" :class="['spool', { act: box && box.loadedSlot === s.index, dim: !c.editSlot }]" :title="c.editSlot ? t('mat.edit') : t('mat.busyEdit')" @click="openSlot(s)">
        <span :class="['reel', { none: empty(s) }]" :style="{ background: empty(s) ? undefined : rgb(s) }"></span>
        <b class="one">{{ empty(s) ? t('mat.emptySlot') : s.type && s.type !== '?' ? s.type : t('mat.unknown') }}</b>
        <span class="mut num idx">{{ box ? s.index + 1 : t('mat.ext') }}</span>
      </button>
    </div>
    <div v-if="box" class="dry row">
      <span class="grow one">{{ t('dry.title') }}
        <span class="mut num" style="margin-left:6px">
          <template v-if="dryOn">{{ t('dry.running', { t: box.drying.targetTemp, d: fmtDuration(box.drying.remain) }) }}</template>
          <template v-else-if="box.temp != null">{{ t('dry.ambient', { t: Math.round(box.temp), h: box.humidity ?? '—' }) }}</template>
        </span>
      </span>
      <button v-if="dryOn" class="btn ghost sm" :disabled="!c.drying" @click="openDialog('drying', { boxId: box.id })">{{ t('dry.settings') }}</button>
      <button :class="['sw', { on: dryOn }]" role="switch" :aria-checked="dryOn" :aria-label="t('dry.title')" :disabled="!c.drying" @click="toggleDry"></button>
    </div>
  </section>
</template>
<style scoped>
.hd{margin-bottom:12px;gap:12px}
.spools{display:grid;gap:8px}
.spool{border:1px solid var(--line);border-radius:10px;padding:8px 4px;text-align:center;display:flex;flex-direction:column;align-items:center;gap:2px;min-width:0}
.spool:hover{background:var(--surface-2)}
.spool.dim{cursor:default}
.spool.act{border-color:var(--brand);box-shadow:0 0 0 3px color-mix(in srgb,var(--brand) 16%,transparent)}
.spool b{max-width:100%}
.reel{width:40px;height:40px;border-radius:50%;position:relative;box-shadow:inset 0 0 0 1px rgba(0,0,0,.18);margin-bottom:4px}
.reel::after{content:"";position:absolute;inset:13px;border-radius:50%;background:var(--surface);box-shadow:inset 0 0 0 1px var(--line)}
.reel.none{background:repeating-linear-gradient(45deg,var(--surface-3) 0 4px,var(--surface) 4px 8px)!important}
.idx{font-size:11px}
.dry{margin-top:12px}
@media (max-height:820px){.hd{margin-bottom:8px}.spool{padding:6px 4px}.reel{width:34px;height:34px}.reel::after{inset:11px}.dry{margin-top:8px}}
</style>
