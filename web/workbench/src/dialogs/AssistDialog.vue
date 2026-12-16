<script setup lang="ts">
// Print assist: options reported in properties.assistant_settings (0 belt, 2 auto-feed, 3 break alert, 4 jam alert,
// 5 remaining detection; 1 is hidden as in the official app). Changed options go in one properties write (1253);
// auto-feed is sent with setAutoFeed (1212) for every ACE box. Usable while printing.
import { computed, onMounted, reactive, ref } from 'vue';
import Modal from '../components/Modal.vue';
import { assistOptions, caps } from '../model/caps';
import { ask, send, toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const SHOWN = [0, 2, 3, 4, 5];
const loading = ref(true);
const base = reactive<Record<number, number>>({});
const v = reactive<Record<number, number>>({});
const autoFeedBase = computed(() => (props.p.boxes[0]?.autoFeed ? 1 : 0));

function fill(list: { option: number; value: number }[]) {
  for (const o of list) if (SHOWN.includes(o.option)) { base[o.option] = o.value; v[o.option] = o.value; }
  if (2 in base) { base[2] = autoFeedBase.value; v[2] = autoFeedBase.value; }
}
onMounted(async () => {
  fill(assistOptions(props.p));
  const d = await ask(props.p, 'assistQuery', 'properties', ['read', 'report', 'write'], (x) => x?.assistant_settings, 12000);
  if (d) { props.p.properties.assistant_settings = d; fill(assistOptions(props.p)); }
  loading.value = false;
});
const options = computed(() => SHOWN.filter((o) => o in base));
const dirty = computed(() => options.value.filter((o) => v[o] !== base[o]));
const busy = ref(false);
async function save() {
  busy.value = true;
  const ok: boolean[] = [];
  const opts = dirty.value.filter((o) => o !== 2).map((o) => ({ option: o, value: v[o] }));
  if (opts.length) ok.push((await send(props.p, 'assistSet', opts)).ok);
  if (dirty.value.includes(2)) for (const b of props.p.boxes) ok.push((await send(props.p, 'setAutoFeed', b.id, v[2] === 1)).ok);
  busy.value = false;
  if (ok.every(Boolean)) { toast('ok', t('common.saved')); emit('close'); } else toast('err', t('cmd.failed'));
}
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('more.assist')" :width="520" @close="emit('close')">
    <div v-if="loading && !options.length" class="empty"><div class="spin"></div></div>
    <div class="lst">
      <div v-for="o in options" :key="o" class="r">
        <div class="grow"><b>{{ t('assist.' + o) }}</b><div class="mut small">{{ t('assist.' + o + '.text') }}</div></div>
        <button :class="['sw', { on: v[o] === 1 }]" role="switch" :aria-checked="v[o] === 1" :aria-label="t('assist.' + o)" :disabled="!c.assist || (o === 2 && !p.boxes.length)" @click="v[o] = v[o] === 1 ? 0 : 1"></button>
      </div>
    </div>
    <template #foot>
      <button class="btn" @click="emit('close')">{{ t('common.cancel') }}</button>
      <button class="btn pri" :disabled="!dirty.length || busy || !c.assist" @click="save">{{ t('common.save') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.r{display:flex;align-items:center;gap:14px;padding:10px 0}
.small{font-size:12px;margin-top:2px}
</style>
