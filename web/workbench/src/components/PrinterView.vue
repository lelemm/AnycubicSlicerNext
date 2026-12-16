<script setup lang="ts">
import { computed } from 'vue';
import Menu, { type MenuItem } from './Menu.vue';
import JobCard from './JobCard.vue';
import CameraCard from './CameraCard.vue';
import PrinterCard from './PrinterCard.vue';
import TempCard from './TempCard.vue';
import MaterialCard from './MaterialCard.vue';
import MoreList from './MoreList.vue';
import { caps } from '../model/caps';
import { openDialog } from '../model/ui';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const c = computed(() => caps(props.p));
const sub = computed(() => {
  const p = props.p;
  const parts = [p.model];
  if (p.source === 'lan' && p.ip) parts.push(p.ip);
  else if (p.firmware?.version) parts.push(t('head.firmware', { v: p.firmware.version }));
  parts.push(p.source === 'lan' ? t('source.lan') : t('source.cloud'));
  return parts.filter(Boolean).join(' · ');
});
const items = computed<MenuItem[]>(() => {
  const p = props.p;
  const busy = p.status === 'busy';
  const list: MenuItem[] = [];
  list.push({ label: t('menu.details'), icon: 'list', disabled: !p.job, run: () => openDialog('details') });
  if (c.value.queue) list.push({ label: t('menu.queue'), icon: 'list', run: () => openDialog('queue') });
  if (c.value.firmware) list.push({ label: t('menu.firmware'), icon: 'download', disabled: busy, hint: busy ? t('common.busyHint') : undefined, badge: p.firmware?.needUpdate ? t('fw.newShort') : undefined, run: () => openDialog('firmware') });
  list.push({ label: t('menu.info'), icon: 'info', run: () => openDialog('info') });
  return list;
});
const pillClass = computed(() => props.p.status === 'offline' ? 'offline' : props.p.job?.state === 'failed' ? 'bad' : props.p.job?.state === 'paused' ? 'warn' : props.p.status);
const pillText = computed(() => props.p.status === 'offline' ? t('status.offline') : props.p.job ? t('job.' + props.p.job.state) : t('status.' + props.p.status));
</script>
<template>
  <main :class="['pv', { nocam: !c.camera }]">
    <header class="ph">
      <div class="grow" style="min-width:0">
        <div class="row" style="gap:10px"><span class="t1 one">{{ p.name || p.model }}</span><span :class="['pill', pillClass]">{{ pillText }}</span>
          <button v-if="p.firmware?.needUpdate && c.firmware" class="pill warn fwb" @click="openDialog('firmware')">{{ t('fw.available') }}</button></div>
        <div class="mut one" style="margin-top:2px">{{ sub }}</div>
      </div>
      <Menu :items="items" :title="t('menu.more')" />
    </header>
    <div v-if="p.status === 'offline'" class="offline card">
      <b>{{ t('offline.title') }}</b>
      <span class="mut">{{ p.source === 'lan' ? t('offline.lan', { ip: p.ip || '—' }) : t('offline.cloud') }}</span>
    </div>
    <div class="cols">
      <div class="wcol c1">
        <JobCard :p="p" />
        <CameraCard v-if="c.camera" :p="p" class="fill" />
        <PrinterCard v-else :p="p" class="fill" />
      </div>
      <div class="wcol c2">
        <TempCard :p="p" />
        <MaterialCard :p="p" />
        <MoreList :p="p" class="fill" />
      </div>
    </div>
  </main>
</template>
<style scoped>
.pv{display:flex;flex-direction:column;gap:14px;padding:20px 24px;min-height:0;min-width:0;overflow:hidden}
.ph{display:flex;align-items:center;gap:12px;flex:none}
.fwb{cursor:pointer}
.offline{display:flex;flex-direction:column;gap:2px;padding:12px 16px;background:var(--surface-2);flex:none}
.cols{flex:1;min-height:0;display:grid;grid-template-columns:minmax(0,1.45fr) minmax(0,1fr);gap:14px}
.wcol{display:flex;flex-direction:column;gap:14px;min-height:0;min-width:0;overflow-y:auto;scrollbar-width:thin}
.wcol>*{flex:none}
.wcol>.fill{flex:1 1 0;min-height:0}
</style>
