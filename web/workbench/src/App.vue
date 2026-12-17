<script setup lang="ts">
import { computed, defineAsyncComponent } from 'vue';
import PrinterList from './components/PrinterList.vue';
import PrinterView from './components/PrinterView.vue';
import EmptyState from './components/EmptyState.vue';
import Toasts from './components/Toasts.vue';
import ErrorNotice from './components/ErrorNotice.vue';
import { printJob } from './host/print';
import { booted, selected, printerList } from './model/store';
import { dialog, closeDialog } from './model/ui';
import { t } from './i18n';

const DIALOGS: Record<string, ReturnType<typeof defineAsyncComponent>> = {
  control: defineAsyncComponent(() => import('./dialogs/ControlDialog.vue')),
  lights: defineAsyncComponent(() => import('./dialogs/ControlDialog.vue')),
  slot: defineAsyncComponent(() => import('./dialogs/SlotDialog.vue')),
  drying: defineAsyncComponent(() => import('./dialogs/DryingDialog.vue')),
  ai: defineAsyncComponent(() => import('./dialogs/AiDialog.vue')),
  calibration: defineAsyncComponent(() => import('./dialogs/CalibrationDialog.vue')),
  assist: defineAsyncComponent(() => import('./dialogs/AssistDialog.vue')),
  add: defineAsyncComponent(() => import('./dialogs/AddPrinterDialog.vue')),
  info: defineAsyncComponent(() => import('./dialogs/InfoDialog.vue')),
  firmware: defineAsyncComponent(() => import('./dialogs/FirmwareDialog.vue')),
  details: defineAsyncComponent(() => import('./dialogs/DetailsDialog.vue')),
  queue: defineAsyncComponent(() => import('./dialogs/QueueDialog.vue')),
  axis: defineAsyncComponent(() => import('./dialogs/AxisDialog.vue')),
  skip: defineAsyncComponent(() => import('./dialogs/SkipDialog.vue')),
};
const PrintSheet = defineAsyncComponent(() => import('./dialogs/PrintSheet.vue'));
const dlg = computed(() => (dialog.value ? DIALOGS[dialog.value.name] : null));
</script>
<template>
  <div class="shell">
    <PrinterList />
    <div v-if="!booted" class="empty"><div class="spin"></div><span>{{ t('common.loading') }}</span></div>
    <PrinterView v-else-if="selected" :key="selected.key" :p="selected" />
    <EmptyState v-else-if="!printerList.length" />
    <div v-else class="empty mut">{{ t('list.pick') }}</div>
    <component :is="dlg" v-if="dlg && (selected || dialog?.name === 'add')" :p="selected" v-bind="dialog?.props" :mode="dialog?.name" @close="closeDialog" />
    <PrintSheet v-if="booted && printJob" :key="printJob.id" :job="printJob" />
    <ErrorNotice />
    <Toasts />
  </div>
</template>
<style>
.shell{display:grid;grid-template-columns:260px minmax(0,1fr);height:100vh;min-height:0}
.shell>.empty{display:flex;gap:10px;align-items:center;justify-content:center}
</style>
