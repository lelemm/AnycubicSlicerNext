<script setup lang="ts">
import Modal from './Modal.vue';
import { t } from '../i18n';
defineProps<{ title: string; text: string; okLabel: string; danger?: boolean; busy?: boolean }>();
const emit = defineEmits<{ ok: []; cancel: [] }>();
</script>
<template>
  <Modal :title="title" :width="440" @close="emit('cancel')">
    <p style="margin:4px 0 0;color:var(--ink-2)">{{ text }}</p>
    <template #foot>
      <button class="btn" @click="emit('cancel')">{{ t('common.cancel') }}</button>
      <button :class="['btn', danger ? 'danger solid' : 'pri']" :disabled="busy" @click="emit('ok')">{{ okLabel }}</button>
    </template>
  </Modal>
</template>
