<script setup lang="ts">
// Error notification (bottom-right): printer, file, code, message and the help link of that code when known.
import { computed, ref } from 'vue';
import Icon from './Icon.vue';
import { printers, reasons } from '../model/store';
import { t } from '../i18n';
const dismissed = ref(new Set<string>());
const items = computed(() => [...printers.values()].filter((p) => p.error && !dismissed.value.has(p.key + ':' + p.error.at)).map((p) => ({ p, e: p.error!, r: reasons.get(p.error!.code) })));
function close(key: string) { dismissed.value = new Set([...dismissed.value, key]); }
function openUrl(u: string) { window.open(u, '_blank'); }
</script>
<template>
  <div class="en" aria-live="assertive">
    <div v-for="x in items" :key="x.p.key" class="card note" role="alert">
      <div class="row"><Icon name="warn" /><b class="grow">{{ t('err.title') }}</b>
        <button class="iconbtn" :aria-label="t('common.close')" @click="close(x.p.key + ':' + x.e.at)"><Icon name="x" size="s" /></button></div>
      <dl class="kv">
        <dt>{{ t('err.printer') }}</dt><dd>{{ x.p.name }}</dd>
        <template v-if="x.e.file"><dt>{{ t('err.file') }}</dt><dd class="one">{{ x.e.file }}</dd></template>
        <dt>{{ t('err.codeL') }}</dt><dd class="num">{{ x.e.code }}</dd>
      </dl>
      <p>{{ x.r?.text || x.e.message || t('err.unknown', { c: x.e.code }) }}</p>
      <button v-if="x.r?.url" class="btn sm" @click="openUrl(x.r.url)"><Icon name="link" size="s" />{{ t('err.help') }}</button>
    </div>
  </div>
</template>
<style scoped>
.en{position:fixed;right:20px;bottom:20px;display:flex;flex-direction:column;gap:10px;z-index:70;width:360px;max-height:calc(100vh - 40px);overflow:auto}
.note{border-color:color-mix(in srgb,var(--bad) 40%,var(--line));box-shadow:var(--shadow-3)}
.note .row{color:var(--bad)}
.kv{margin:8px 0;grid-template-columns:auto 1fr;font-size:12.5px}
p{margin:0 0 8px}
</style>
