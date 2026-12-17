<script setup lang="ts">
// Cloud task queue: GET /farm/device/bulkProjectList?printer_id; move to top POST /farm/task/adjust;
// delete DELETE /farm/device/bulkPrinter (with confirmation).
import { onMounted, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Confirm from '../components/Confirm.vue';
import { cloud, isOk } from '../host/cloud';
import { toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const list = ref<any[]>([]);
const loading = ref(true);
const del = ref<any>(null);
async function load() {
  loading.value = true;
  const r = await cloud('GET', '/farm/device/bulkProjectList', { printer_id: props.p.id });
  list.value = isOk(r) ? r.data?.list || [] : [];
  loading.value = false;
}
onMounted(load);
async function toTop(item: any) {
  const target = Number(list.value[0]?.work_project_id) > 0 ? list.value[1] : list.value[0];
  if (!target || target.id === item.id) return;
  const r = await cloud('POST', '/farm/task/adjust', { bulk_printer_id: item.id, direction_printer_id: target.id });
  if (isOk(r)) load(); else toast('err', r.msg || t('cmd.failed'));
}
async function remove() {
  const item = del.value; del.value = null;
  const r = await cloud('DELETE', '/farm/device/bulkPrinter', { bulk_printer_ids: [item.id] });
  if (isOk(r)) load(); else toast('err', r.msg || t('cmd.failed'));
}
const STATUS: Record<number, string> = { 0: 'queue.s.clear', 1: 'queue.s.printing', 2: 'queue.s.paused', 3: 'queue.s.free', 4: 'queue.s.offline' };
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('menu.queue')" :width="560" @close="emit('close')">
    <div v-if="loading" class="empty"><div class="spin"></div></div>
    <div v-else-if="!list.length" class="mut empty">{{ t('queue.empty') }}</div>
    <div v-else class="lst">
      <div v-for="(it, i) in list" :key="it.id" class="r">
        <span class="n num mut">{{ i + 1 }}</span>
        <div class="grow" style="min-width:0"><b class="one">{{ it.name }}</b><div class="mut small">{{ t(STATUS[Number(it.printer_status)] || 'queue.s.waiting') }}</div></div>
        <button v-if="i > 0 && !(i === 1 && Number(list[0].work_project_id) > 0)" class="btn sm" @click="toTop(it)">{{ t('queue.top') }}</button>
        <button class="btn sm danger" :disabled="Number(it.work_project_id) > 0" @click="del = it">{{ t('queue.delete') }}</button>
      </div>
    </div>
    <template #foot><button class="btn pri" @click="emit('close')">{{ t('common.done') }}</button></template>
    <Confirm v-if="del" :title="t('queue.delete')" :text="t('queue.deleteText', { n: del.name })" :ok-label="t('queue.delete')" danger @ok="remove" @cancel="del = null" />
  </Modal>
</template>
<style scoped>
.r{display:flex;align-items:center;gap:12px;min-height:52px}
.n{width:20px;text-align:right}
.small{font-size:12px}
.empty{min-height:140px}
</style>
