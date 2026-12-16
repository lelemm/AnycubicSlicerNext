<script lang="ts">
const STACK: symbol[] = [];
</script>
<script setup lang="ts">
// Base dialog: title bar, scrollable body (never clipped), footer for actions. Esc / scrim closes.
import { onBeforeUnmount, onMounted } from 'vue';
import Icon from './Icon.vue';
import { t } from '../i18n';
const props = withDefaults(defineProps<{ title: string; width?: number; closable?: boolean; offline?: boolean }>(), { closable: true, offline: false });
const emit = defineEmits<{ close: [] }>();
// Only the top-most dialog reacts to Esc.
const me = Symbol();
const onKey = (e: KeyboardEvent) => { if (e.key === 'Escape' && STACK[STACK.length - 1] === me && props.closable !== false) { e.stopPropagation(); emit('close'); } };
onMounted(() => { STACK.push(me); document.addEventListener('keydown', onKey); });
onBeforeUnmount(() => { STACK.splice(STACK.indexOf(me), 1); document.removeEventListener('keydown', onKey); });
</script>
<template>
  <div class="ov" @mousedown.self="closable !== false && emit('close')">
    <section class="dlg" role="dialog" aria-modal="true" :aria-label="title" :style="{ width: (width || 480) + 'px' }">
      <header class="dh">
        <span class="t2 grow one">{{ title }}</span>
        <button v-if="closable !== false" class="iconbtn" :title="t('common.close')" @click="emit('close')"><Icon name="x" /></button>
      </header>
      <div v-if="offline" class="offl" role="status">{{ t('dlg.offline') }}</div>
      <div class="db scroll"><slot /></div>
      <footer v-if="$slots.foot" class="df"><slot name="foot" /></footer>
    </section>
  </div>
</template>
<style scoped>
.ov{position:fixed;inset:0;background:var(--scrim);display:grid;place-items:center;z-index:50;padding:24px}
.dlg{background:var(--surface);border:1px solid var(--line);border-radius:16px;box-shadow:var(--shadow-3);display:flex;flex-direction:column;max-height:calc(100vh - 48px);max-width:calc(100vw - 48px);min-height:0}
.dh{display:flex;align-items:center;gap:8px;padding:14px 14px 10px 20px;flex:none}
.offl{margin:0 20px 6px;padding:8px 10px;border-radius:8px;background:var(--warn-soft);color:var(--warn);font-size:12.5px;font-weight:550;flex:none}
.db{padding:6px 20px 16px;flex:1;min-height:0}
.df{display:flex;justify-content:flex-end;align-items:center;gap:8px;padding:12px 20px 16px;border-top:1px solid var(--line);flex:none;flex-wrap:wrap}
</style>
