<script setup lang="ts">
// Number input with − / + steppers, clamped to [min, max]. Emits the clamped value on blur/enter.
import { ref, watch } from 'vue';
const props = defineProps<{ modelValue: number; min: number; max: number; step?: number; unit?: string; disabled?: boolean; label: string }>();
const emit = defineEmits<{ 'update:modelValue': [number] }>();
const text = ref(String(props.modelValue));
watch(() => props.modelValue, (v) => { text.value = String(v); });
const clamp = (v: number) => Math.max(props.min, Math.min(props.max, Math.round(v)));
function commit() {
  const n = Number(text.value.replace(',', '.'));
  const v = Number.isFinite(n) ? clamp(n) : props.modelValue;
  text.value = String(v);
  emit('update:modelValue', v);
}
function bump(d: number) { emit('update:modelValue', clamp(props.modelValue + d * (props.step || 1))); }
</script>
<template>
  <div :class="['nf', { dis: disabled }]">
    <button type="button" class="st" :disabled="disabled || modelValue <= min" :aria-label="label + ' −'" @click="bump(-1)">−</button>
    <input class="num" inputmode="numeric" :aria-label="label" :disabled="disabled" v-model="text" @blur="commit" @keydown.enter="commit" />
    <span v-if="unit" class="u mut">{{ unit }}</span>
    <button type="button" class="st" :disabled="disabled || modelValue >= max" :aria-label="label + ' +'" @click="bump(1)">+</button>
  </div>
</template>
<style scoped>
.nf{display:inline-flex;align-items:center;border:1px solid var(--line-strong);border-radius:8px;height:32px;background:var(--surface);overflow:hidden}
.nf.dis{opacity:.5}
.nf input{width:52px;border:0;background:transparent;text-align:right;height:100%;padding:0 2px;outline:none}
.u{padding:0 6px 0 2px;font-size:12px}
.st{width:28px;height:100%;font-size:16px;color:var(--ink-2)}
.st:hover:not(:disabled){background:var(--surface-3)}
.st:disabled{opacity:.35}
</style>
