<script setup lang="ts">
// Skip objects of the running print. Flow as in the official app: ask which objects are already skipped
// (1236 / skip.query_obj), load the file's object list + plate picture (cloud: getPrinterFileDetails; LAN:
// file.fileDetails), then send the cumulative list (already skipped + newly picked) with 1238 / skip.start.
import { computed, nextTick, onMounted, ref, watch } from 'vue';
import { sanitizeSvg, svgText } from '../model/svgSafe';
import Modal from '../components/Modal.vue';
import Confirm from '../components/Confirm.vue';
import { caps } from '../model/caps';
import { ask, send, toast } from '../model/store';
import { cloud, isOk } from '../host/cloud';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const state = ref<'loading' | 'ready' | 'unsupported' | 'error'>('loading');
const objects = ref<string[]>([]);
const skipped = ref<string[]>([]);
const picked = ref<string[]>([]);
const picture = ref<string | null>(null);
const svgRaw = ref<string | null>(null);
const svgHost = ref<HTMLElement | null>(null);
const reason = ref('');
const asking = ref(false);
const busy = ref(false);

function toPicture(svg: unknown, png: unknown): string | null {
  const s = typeof svg === 'string' ? svg.trim() : '';
  if (s.startsWith('data:image/')) return s;
  if (s.startsWith('<')) return 'data:image/svg+xml;base64,' + btoa(unescape(encodeURIComponent(s)));
  if (s) return 'data:image/svg+xml;base64,' + s;
  const pn = typeof png === 'string' ? png.trim() : '';
  if (pn) return pn.startsWith('data:') ? pn : 'data:image/png;base64,' + pn;
  return null;
}

onMounted(async () => {
  const p = props.p, taskId = p.job?.taskId || null;
  const q = ask(p, 'skipQuery', 'skip', ['query_obj'], (d) => (Array.isArray(d?.objects_skip_parts) ? d.objects_skip_parts.map(String) : null), 10000, taskId);
  let details: any = null;
  if (p.source === 'cloud') {
    const r = await cloud('POST', '/v3/printer/getPrinterFileDetails', { taskid: taskId, printer_id: Number(p.id) });
    details = isOk(r) ? r.data : null;
    if (details && (Number(details.file_support_skip) === 0 || Number(details.firmware_support_skip) === 0)) {
      reason.value = details.error_message || (Number(details.file_support_skip) === 0 ? t('skip.fileNo') : t('skip.fwNo'));
      state.value = 'unsupported';
      return;
    }
  } else {
    details = await ask(p, 'fileDetails', 'file', ['fileDetails'], (d) => d?.file_details || null, 10000, p.job?.name || '');
  }
  const already = await q;
  if (!details || !Array.isArray(details.objects_skip_parts)) { state.value = 'error'; return; }
  objects.value = details.objects_skip_parts.map(String);
  skipped.value = already || [];
  svgRaw.value = svgText(details.svg_image);
  if (!svgRaw.value) picture.value = toPicture(details.svg_image, details.png_image);
  state.value = objects.value.length <= 1 ? 'unsupported' : 'ready';
  if (objects.value.length <= 1) reason.value = t('skip.single');
});
const remaining = computed(() => objects.value.filter((o) => !skipped.value.includes(o) && !picked.value.includes(o)).length);
function toggle(o: string) {
  if (skipped.value.includes(o)) return;
  picked.value = picked.value.includes(o) ? picked.value.filter((x) => x !== o) : [...picked.value, o];
}
// Inline the (sanitised) plate SVG so objects can be highlighted and clicked; list and picture select each other.
const objEls = new Map<string, Element>();
async function mountSvg() {
  await nextTick();
  const host = svgHost.value;
  if (!host || !svgRaw.value) return;
  const svg = sanitizeSvg(svgRaw.value);
  if (!svg) { picture.value = toPicture(svgRaw.value, null); svgRaw.value = null; return; }
  svg.removeAttribute('width'); svg.removeAttribute('height');
  host.replaceChildren(svg);
  objEls.clear();
  for (const o of objects.value) {
    const el = [...svg.querySelectorAll('[id]')].find((e) => e.getAttribute('id') === o);
    if (el) { objEls.set(o, el); el.setAttribute('data-obj', o); }
  }
  paint();
}
function paint() {
  for (const [o, el] of objEls) el.setAttribute('data-state', skipped.value.includes(o) ? 'skipped' : picked.value.includes(o) ? 'picked' : hover.value === o ? 'hover' : 'idle');
}
const hover = ref<string | null>(null);
function onSvgClick(e: MouseEvent) {
  const el = (e.target as Element).closest('[data-obj]');
  if (el) toggle(el.getAttribute('data-obj')!);
}
function onSvgMove(e: MouseEvent) {
  const el = (e.target as Element).closest('[data-obj]');
  hover.value = el ? el.getAttribute('data-obj') : null;
}
watch(state, (s) => { if (s === 'ready') mountSvg(); });
watch([picked, skipped, hover], paint, { deep: true });

async function go() {
  asking.value = false;
  busy.value = true;
  const all = [...skipped.value, ...picked.value];
  const r = await send(props.p, 'skipObjects', all);
  busy.value = false;
  if (r.ok) { toast('ok', t('skip.sent')); emit('close'); } else toast('err', t('cmd.failed'));
}
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('job.skip')" :width="640" @close="emit('close')">
    <div v-if="state === 'loading'" class="empty"><div class="spin"></div></div>
    <p v-else-if="state === 'unsupported'" class="mut">{{ reason }}</p>
    <p v-else-if="state === 'error'" class="mut">{{ p.status === 'offline' ? t('more.offlineWhy') : t('common.noAnswer') }}</p>
    <div v-else class="wrap">
      <div class="pic">
        <div v-if="svgRaw" ref="svgHost" class="svg" @click="onSvgClick" @mousemove="onSvgMove" @mouseleave="hover = null"></div>
        <img v-else-if="picture" :src="picture" alt="" />
        <span v-else class="mut">{{ t('skip.noPicture') }}</span>
      </div>
      <div class="lst scroll objs">
        <label v-for="o in objects" :key="o" :class="['r', { done: skipped.includes(o), on: picked.includes(o), hov: hover === o }]" @mouseenter="hover = o" @mouseleave="hover = null">
          <input type="checkbox" :checked="skipped.includes(o) || picked.includes(o)" :disabled="skipped.includes(o)" @change="toggle(o)" />
          <span class="grow one">{{ o }}</span>
          <span v-if="skipped.includes(o)" class="mut small">{{ t('skip.already') }}</span>
        </label>
      </div>
    </div>
    <template #foot>
      <span v-if="state === 'ready' && remaining === 0" class="grow bad small">{{ t('skip.allWarn') }}</span>
      <span v-else class="grow"></span>
      <button class="btn" @click="emit('close')">{{ t('common.cancel') }}</button>
      <button class="btn danger solid" :disabled="state !== 'ready' || !picked.length || remaining === 0 || busy || !c.skip" @click="asking = true">{{ t('skip.go', { n: picked.length }) }}</button>
    </template>
    <Confirm v-if="asking" :title="t('job.skip')" :text="t('skip.confirm', { n: picked.length })" :ok-label="t('skip.go', { n: picked.length })" danger @ok="go" @cancel="asking = false" />
  </Modal>
</template>
<style scoped>
.wrap{display:grid;grid-template-columns:240px 1fr;gap:16px;min-height:240px}
.pic{background:var(--surface-3);border-radius:10px;display:grid;place-items:center;padding:8px;aspect-ratio:1}
.pic img{max-width:100%;max-height:100%}
.svg{width:100%;height:100%;display:grid;place-items:center}
.svg :deep(svg){width:100%;height:100%}
.svg :deep([data-obj]){cursor:pointer}
.svg :deep([data-state="hover"] *),.svg :deep([data-state="hover"]){stroke:var(--brand)!important;stroke-width:3px!important}
.svg :deep([data-state="picked"] *),.svg :deep([data-state="picked"]){fill:#E5484D!important;stroke:#FFFFFF!important;stroke-width:3px!important;stroke-dasharray:8 4}
.svg :deep([data-state="skipped"] *),.svg :deep([data-state="skipped"]){fill:#454848!important;stroke:#6F6F6F!important;cursor:not-allowed}
.r.on{color:var(--bad);font-weight:600}
.r.hov{background:var(--surface-2)}
.objs{max-height:320px}
.r{display:flex;align-items:center;gap:10px;min-height:38px;cursor:pointer}
.r.done{color:var(--ink-4)}
.r input{accent-color:var(--bad)}
.small{font-size:12px}.bad{color:var(--bad)}
.empty{min-height:160px}
</style>
