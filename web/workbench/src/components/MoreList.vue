<script setup lang="ts">
// Secondary controls, one level down. Every entry is always reachable: the list scrolls inside its card.
import { computed } from 'vue';
import Icon from './Icon.vue';
import { caps } from '../model/caps';
import { openDialog, type DialogName } from '../model/ui';
import { t } from '../i18n';
import type { Printer } from '../model/types';
const props = defineProps<{ p: Printer }>();
const c = computed(() => caps(props.p));
const speedTitle = computed(() => {
  const j = props.p.job;
  if (!j || j.speedMode == null) return '';
  return t('speed.' + j.speedMode, {}) !== 'speed.' + j.speedMode ? t('speed.' + j.speedMode) : j.speedOptions.find((o) => o.mode === j.speedMode)?.title || '';
});
const rows = computed(() => {
  const p = props.p;
  const off = p.status === 'offline';
  const r: { key: string; dlg: DialogName; label: string; value?: string; enabled: boolean; why?: string; hide?: boolean }[] = [
    { key: 'speed', dlg: 'control', label: t('more.speed'), value: c.value.speed ? speedTitle.value : t('more.speedIdle'), enabled: c.value.speed, why: t('more.speedWhy') },
    { key: 'fans', dlg: 'lights', label: t('more.fansLights'), enabled: c.value.control, why: t('more.offlineWhy') },
    { key: 'assist', dlg: 'assist', label: t('more.assist'), enabled: c.value.assist, why: t('more.offlineWhy'), hide: !c.value.assistVisible },
    { key: 'ai', dlg: 'ai', label: t('more.ai'), enabled: c.value.ai, why: off ? t('more.offlineWhy') : t('more.idleOnly'),
      value: p.source === 'lan' ? t('more.cloudOnlyShort') : !c.value.ai && !off ? t('more.idleOnlyShort') : '', hide: p.source === 'cloud' && !c.value.aiVisible },
    { key: 'cal', dlg: 'calibration', label: t('more.calibration'), enabled: c.value.calibration, why: off ? t('more.offlineWhy') : t('more.idleOnly'),
      value: !c.value.calibration && !off && p.status === 'busy' ? t('more.idleOnlyShort') : '', hide: p.loaded && !c.value.calibrationVisible },
    { key: 'axis', dlg: 'axis', label: t('more.axis'), enabled: c.value.axis, why: p.source !== 'lan' ? t('more.lanOnly') : t('more.idleOnly'),
      value: !c.value.axis ? (p.source !== 'lan' ? t('more.lanOnlyShort') : t('more.idleOnlyShort')) : '' },
  ];
  return r.filter((x) => !x.hide);
});
</script>
<template>
  <section class="card more">
    <div class="lst scroll">
      <button v-for="r in rows" :key="r.key" class="nav" :disabled="!r.enabled" :title="r.enabled ? '' : r.why" @click="openDialog(r.dlg, r.key === 'speed' ? { focus: 'speed' } : undefined)">
        <span class="grow one">{{ r.label }}</span>
        <span v-if="r.value" class="mut one val">{{ r.value }}</span>
        <Icon name="right" size="s" />
      </button>
    </div>
  </section>
</template>
<style scoped>
.more{padding:4px 16px;display:flex;flex-direction:column}
.lst{flex:1}
.nav{display:flex;align-items:center;gap:8px;min-height:42px;width:100%;text-align:left;font-weight:550;color:var(--ink)}
.nav:hover:not(:disabled){color:var(--brand)}
.nav:disabled{color:var(--ink-4)}
.val{font-weight:400;font-size:12px;max-width:50%}
/* scroll shadows: a visible cue when entries continue below/above */
.lst{background:linear-gradient(var(--surface) 30%,transparent) top/100% 24px no-repeat local,linear-gradient(transparent,var(--surface) 70%) bottom/100% 24px no-repeat local,
  radial-gradient(farthest-side at 50% 0,rgba(0,0,0,.14),transparent) top/100% 10px no-repeat scroll,radial-gradient(farthest-side at 50% 100%,rgba(0,0,0,.14),transparent) bottom/100% 10px no-repeat scroll}
@media (max-height:820px){.nav{min-height:36px}.more{padding:2px 16px}}
</style>
