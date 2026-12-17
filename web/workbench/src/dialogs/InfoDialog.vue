<script setup lang="ts">
// More information: name (rename), model, CN code, firmware, address, MAC, added on, statistics; remove printer.
import { computed, onMounted, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Confirm from '../components/Confirm.vue';
import { removePrinter, renamePrinter, send, toast } from '../model/store';
import { t, fmtDate, fmtDuration, fmtNumber } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const name = ref(props.p.name);
const busy = ref(false);
const asking = ref(false);
onMounted(() => { if (props.p.source === 'lan') for (const q of ['queryInfo', 'queryNet', 'queryStatistics'] as const) send(props.p, q); });
const rows = computed(() => {
  const p = props.p, r: [string, string][] = [[t('info.model'), p.model || '—']];
  if (p.source === 'cloud') r.push([t('info.cn'), p.cn || '—']);
  r.push([t('info.firmware'), p.firmware?.version || '—']);
  if (p.ip) r.push([t('info.ip'), p.ip]);
  if (p.mac) r.push([t('info.mac'), p.mac.toUpperCase()]);
  r.push([t('info.connection'), p.source === 'lan' ? t('source.lan') : t('source.cloud')]);
  if (p.stats?.bindTime) r.push([p.source === 'lan' ? t('info.added') : t('info.bound'), fmtDate(p.stats.bindTime)]);
  if (p.stats?.printCount != null) r.push([t('info.count'), fmtNumber(p.stats.printCount)]);
  if (p.stats?.totalMinutes != null) r.push([t('info.time'), fmtDuration(p.stats.totalMinutes)]);
  else if (p.stats?.totalTime) r.push([t('info.time'), p.stats.totalTime]);
  if (p.stats?.materialGrams != null) r.push([t('info.material'), fmtNumber(p.stats.materialGrams) + ' g']);
  return r;
});
async function rename() {
  busy.value = true;
  const ok = await renamePrinter(props.p, name.value);
  busy.value = false;
  toast(ok ? 'ok' : 'err', ok ? t('info.renamed') : t('cmd.failed'));
}
async function remove() {
  asking.value = false; busy.value = true;
  const ok = await removePrinter(props.p);
  busy.value = false;
  if (ok) { toast('ok', t('info.removed')); emit('close'); } else toast('err', t('cmd.failed'));
}
const changed = computed(() => name.value.trim() && name.value.trim() !== props.p.name);
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('menu.info')" :width="520" @close="emit('close')">
    <div class="field">
      <label for="nm">{{ t('info.name') }}</label>
      <div class="row"><input id="nm" class="input" v-model="name" maxlength="60" @keydown.enter="changed && rename()" />
        <button class="btn" :disabled="!changed || busy || p.status === 'offline'" @click="rename">{{ t('info.rename') }}</button></div>
    </div>
    <dl class="kv" style="margin-top:16px">
      <template v-for="r in rows" :key="r[0]"><dt>{{ r[0] }}</dt><dd class="num">{{ r[1] }}</dd></template>
    </dl>
    <template #foot>
      <button class="btn danger" :disabled="busy || p.status === 'busy'" :title="p.status === 'busy' ? t('common.busyHint') : ''" @click="asking = true">{{ t('info.remove') }}</button>
      <span class="grow"></span>
      <button class="btn pri" @click="emit('close')">{{ t('common.done') }}</button>
    </template>
    <Confirm v-if="asking" :title="t('info.remove')" :text="p.source === 'cloud' ? t('info.removeCloud', { n: p.name }) : t('info.removeLan', { n: p.name })" :ok-label="t('info.remove')" danger @ok="remove" @cancel="asking = false" />
  </Modal>
</template>
