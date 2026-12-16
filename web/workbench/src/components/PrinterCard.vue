<script setup lang="ts">
// Shown where the camera would be when there is no camera stream (cloud printers, printers without camera):
// the printer picture and one line saying why there is no video.
import { computed } from 'vue';
import Icon from './Icon.vue';
import { printerPicture } from '../model/pictures';
import { t } from '../i18n';
import type { Printer } from '../model/types';
const props = defineProps<{ p: Printer }>();
const pic = computed(() => printerPicture(props.p.model));
</script>
<template>
  <section class="card pc">
    <div class="pic"><img v-if="pic" :src="pic" alt="" :class="{ off: p.status === 'offline' }" /><Icon v-else name="printer" size="xl" /></div>
    <div class="mut row note"><Icon name="camoff" size="s" />{{ p.source === 'cloud' ? t('cam.cloudOnly') : p.status === 'offline' && !p.loaded ? t('cam.offline') : t('cam.none') }}</div>
  </section>
</template>
<style scoped>
.pc{display:flex;flex-direction:column;align-items:center;justify-content:center;gap:10px;min-height:150px}
.pic{flex:1;min-height:0;display:grid;place-items:center;color:var(--ink-4);width:100%}
.pic img{max-height:min(260px,100%);max-width:70%;object-fit:contain}
.pic img.off{filter:grayscale(1);opacity:.6}
.note{font-size:12px;flex:none}
</style>
