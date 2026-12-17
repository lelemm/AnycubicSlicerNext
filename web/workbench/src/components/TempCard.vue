<script setup lang="ts">
import { computed } from 'vue';
import Icon from './Icon.vue';
import { caps } from '../model/caps';
import { openDialog } from '../model/ui';
import { t } from '../i18n';
import type { Printer, Temp } from '../model/types';
const props = defineProps<{ p: Printer }>();
const c = computed(() => caps(props.p));
const rows = computed(() => {
  const r: { key: string; v: Temp }[] = [{ key: 'nozzle', v: props.p.temps.nozzle }, { key: 'bed', v: props.p.temps.bed }];
  if (props.p.temps.chamber) r.push({ key: 'chamber', v: props.p.temps.chamber });
  return r;
});
const deg = (n: number | null) => (n == null ? '—' : Math.round(n) + '°');
</script>
<template>
  <section class="card">
    <div class="row" style="margin-bottom:4px">
      <span class="t2 grow">{{ t('temp.title') }}</span>
      <button class="btn ghost sm adj" :disabled="!c.control" @click="openDialog('control')">{{ t('temp.adjust') }}<Icon name="right" size="s" /></button>
    </div>
    <div class="lst">
      <div v-for="r in rows" :key="r.key" class="trow">
        <span class="grow one">{{ t('temp.' + r.key) }}</span>
        <b class="num">{{ deg(r.v.cur) }}</b>
        <span class="tgt num">{{ r.v.target ? t('temp.target', { v: deg(r.v.target) }) : t('temp.off') }}</span>
      </div>
    </div>
  </section>
</template>
<style scoped>
.trow{display:flex;align-items:center;gap:12px;height:40px}
@media (max-height:820px){.trow{height:34px}}
.trow b{font-size:17px;min-width:44px;text-align:right}
.tgt{display:inline-flex;align-items:center;height:22px;padding:0 8px;border-radius:6px;border:1px solid var(--line);font-size:12px;color:var(--ink-2);min-width:76px;justify-content:center;white-space:nowrap}
</style>
