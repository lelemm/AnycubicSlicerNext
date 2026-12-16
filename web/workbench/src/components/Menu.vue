<script setup lang="ts">
// Small popup menu anchored to its trigger.
import { onBeforeUnmount, onMounted, ref } from 'vue';
import Icon from './Icon.vue';
export interface MenuItem { label: string; icon?: string; disabled?: boolean; hint?: string; badge?: string; run: () => void }
defineProps<{ items: MenuItem[]; title: string }>();
const open = ref(false);
const root = ref<HTMLElement | null>(null);
const away = (e: MouseEvent) => { if (root.value && !root.value.contains(e.target as Node)) open.value = false; };
onMounted(() => document.addEventListener('mousedown', away));
onBeforeUnmount(() => document.removeEventListener('mousedown', away));
</script>
<template>
  <div ref="root" class="mw">
    <button class="iconbtn" :title="title" :aria-label="title" @click="open = !open"><Icon name="more" /></button>
    <div v-if="open" class="menu" role="menu">
      <button v-for="it in items" :key="it.label" role="menuitem" class="mi" :disabled="it.disabled" :title="it.hint" @click="open = false; it.run()">
        <Icon v-if="it.icon" :name="it.icon" size="s" />
        <span class="grow">{{ it.label }}</span>
        <span v-if="it.badge" class="pill warn">{{ it.badge }}</span>
      </button>
    </div>
  </div>
</template>
<style scoped>
.mw{position:relative}
.menu{position:absolute;right:0;top:34px;min-width:240px;background:var(--surface);border:1px solid var(--line);border-radius:12px;box-shadow:var(--shadow-3);padding:6px;z-index:40}
.mi{display:flex;align-items:center;gap:10px;width:100%;padding:8px 10px;border-radius:8px;text-align:left;white-space:nowrap}
.mi:hover:not(:disabled){background:var(--surface-3)}
.mi:disabled{opacity:.45}
</style>
