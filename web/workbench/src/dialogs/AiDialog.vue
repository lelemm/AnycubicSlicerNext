<script setup lang="ts">
// AI detection settings (cloud printers with the fod_support feature key, printer idle).
// ai_settings: status bitmask (1 spaghetti, 2 foreign object, 4 shell); sensitivity_level [foreign, spaghetti, shell]
// 0 low / 1 mid / 2 high; notice_type [0, spaghetti 1 pause | 2 notify, shell]; type 2 + count 60 when any detector is on.
import { computed, onMounted, reactive, ref } from 'vue';
import Modal from '../components/Modal.vue';
import { caps } from '../model/caps';
import { ask, send, toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';
import type { AiSettings } from '../host/commands';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const fod = computed(() => Number(props.p.features.fod_support) === 1);
const state = ref<'loading' | 'ready' | 'error'>('loading');
const v = reactive({ spaghetti: false, pause: false, spaghettiLevel: 1, foreign: false, foreignLevel: 1 });
const busy = ref(false);

onMounted(load);
async function load() {
  state.value = 'loading';
  const a = await ask(props.p, 'aiQuery', 'aiSettings', ['query', 'set'], (d) => d?.ai_settings, 30000);
  if (!a) { state.value = 'error'; return; }
  const st = Number(a.status) || 0, lv = Array.isArray(a.sensitivity_level) ? a.sensitivity_level : [], nt = Array.isArray(a.notice_type) ? a.notice_type : [];
  v.spaghetti = (st & 1) === 1; v.foreign = (st & 2) === 2;
  v.spaghettiLevel = v.spaghetti ? Number(lv[1] ?? 1) : 1; v.foreignLevel = v.foreign ? Number(lv[0] ?? 1) : 1;
  v.pause = Number(nt[1]) === 1;
  state.value = 'ready';
}
async function save() {
  const any = v.spaghetti || (fod.value && v.foreign);
  const s: AiSettings = {
    status: (v.spaghetti ? 1 : 0) | (fod.value && v.foreign ? 2 : 0),
    type: any ? 2 : 1,
    count: any ? 60 : 1,
    sensitivity_level: [fod.value && v.foreign ? v.foreignLevel : 0, v.spaghetti ? v.spaghettiLevel : 0, 0],
    notice_type: [0, v.spaghetti ? (v.pause ? 1 : 2) : 0, 0],
  };
  busy.value = true;
  const r = await send(props.p, 'aiSet', s);
  busy.value = false;
  if (r.ok) { toast('ok', t('common.saved')); emit('close'); } else toast('err', t('cmd.failed'));
}
const LV = ['ai.low', 'ai.mid', 'ai.high'];
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('ai.title')" :width="500" @close="emit('close')">
    <div v-if="state === 'loading'" class="empty"><div class="spin"></div></div>
    <div v-else-if="state === 'error'" class="empty col"><span>{{ p.status === 'offline' ? t('more.offlineWhy') : t('common.noAnswer') }}</span><button class="btn sm" @click="load">{{ t('common.retry') }}</button></div>
    <template v-else>
      <div class="blk">
        <div class="row"><b class="grow">{{ t('ai.spaghetti') }}</b><button :class="['sw', { on: v.spaghetti }]" role="switch" :aria-checked="v.spaghetti" :aria-label="t('ai.spaghetti')" @click="v.spaghetti = !v.spaghetti"></button></div>
        <p class="mut small">{{ t('ai.spaghettiText') }}</p>
        <template v-if="v.spaghetti">
          <div class="row line"><span class="grow">{{ t('ai.when') }}</span>
            <div class="seg"><button :class="{ on: !v.pause }" @click="v.pause = false">{{ t('ai.notify') }}</button><button :class="{ on: v.pause }" @click="v.pause = true">{{ t('ai.pause') }}</button></div></div>
          <div class="row line"><span class="grow">{{ t('ai.sensitivity') }}</span>
            <div class="seg"><button v-for="(k, i) in LV" :key="k" :class="{ on: v.spaghettiLevel === i }" @click="v.spaghettiLevel = i">{{ t(k) }}</button></div></div>
        </template>
      </div>
      <div v-if="fod" class="blk">
        <div class="row"><b class="grow">{{ t('ai.foreign') }}</b><button :class="['sw', { on: v.foreign }]" role="switch" :aria-checked="v.foreign" :aria-label="t('ai.foreign')" @click="v.foreign = !v.foreign"></button></div>
        <p class="mut small">{{ t('ai.foreignText') }}</p>
        <div v-if="v.foreign" class="row line"><span class="grow">{{ t('ai.sensitivity') }}</span>
          <div class="seg"><button v-for="(k, i) in LV" :key="k" :class="{ on: v.foreignLevel === i }" @click="v.foreignLevel = i">{{ t(k) }}</button></div></div>
      </div>
    </template>
    <template #foot>
      <button class="btn" @click="emit('close')">{{ t('common.cancel') }}</button>
      <button class="btn pri" :disabled="state !== 'ready' || busy || !c.ai" @click="save">{{ t('common.save') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.blk{padding:12px 0}.blk+.blk{border-top:1px solid var(--line)}
.small{font-size:12px;margin:4px 0 0}
.line{margin-top:10px;flex-wrap:wrap}
.empty{min-height:120px}
</style>
