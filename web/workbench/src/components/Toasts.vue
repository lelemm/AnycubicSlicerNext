<script setup lang="ts">
import { toasts } from '../model/store';
</script>
<template>
  <div class="ts" aria-live="polite">
    <div v-for="x in toasts" :key="x.id" :class="['tst', x.kind]">{{ x.text }}</div>
  </div>
</template>
<style scoped>
.ts{position:fixed;left:50%;bottom:20px;transform:translateX(-50%);display:flex;flex-direction:column;gap:6px;z-index:80;pointer-events:none}
.tst{background:var(--ink);color:var(--surface);padding:8px 14px;border-radius:10px;box-shadow:var(--shadow-3);font-weight:550;max-width:520px}
.tst.err{background:var(--bad);color:#fff}
</style>
