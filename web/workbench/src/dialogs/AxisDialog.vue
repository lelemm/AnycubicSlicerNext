<script setup lang="ts">
// Axis move (LAN printers, idle only). Every command but "motors off" is preceded, like in the official app,
// by a camera start request so the user can watch the printer. No confirmation (as in the official app),
// but every button is disabled unless the printer is online and idle, and one command runs at a time.
import { computed, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Icon from '../components/Icon.vue';
import { caps } from '../model/caps';
import { send, toast } from '../model/store';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const props = defineProps<{ p: Printer }>();
const emit = defineEmits<{ close: [] }>();
const c = computed(() => caps(props.p));
const step = ref(1);
const pending = ref(false);
const s1 = computed(() => /kobra s1/i.test(props.p.model));
let cameraAsked = false;

async function run(fn: () => Promise<{ ok: boolean }>, withCamera = true) {
  if (pending.value || !c.value.axis) return;
  pending.value = true;
  if (withCamera && !cameraAsked && props.p.hasCamera) { cameraAsked = true; await send(props.p, 'startCamera'); }
  const r = await fn();
  pending.value = false;
  if (!r.ok) toast('err', t('cmd.failed'));
}
const move = (axis: number, dir: 0 | 1 | 2) => run(() => send(props.p, 'moveAxis', axis, dir, dir === 2 ? 0 : step.value));
// Z: the official app inverts the direction codes for the Kobra S1 family.
const zUp = () => move(3, s1.value ? 0 : 1);
const zDown = () => move(3, s1.value ? 1 : 0);
const off = () => run(() => send(props.p, 'motorsOff'), false);
const extrude = (dir: 0 | 1) => run(() => send(props.p, 'extrude', 1, dir));
const dis = computed(() => !c.value.axis || pending.value);
</script>
<template>
  <Modal :offline="p.status === 'offline'" :title="t('more.axis')" :width="520" @close="emit('close')">
    <p class="warn">{{ t('axis.warning') }}</p>
    <div class="row" style="margin:12px 0">
      <span class="grow">{{ t('axis.step') }}</span>
      <div class="seg"><button v-for="s in [1, 15, 50]" :key="s" :class="{ on: step === s }" @click="step = s">{{ s }} mm</button></div>
    </div>
    <div class="pad">
      <div class="xy">
        <button class="k up" :disabled="dis" :aria-label="t('axis.yPlus')" @click="move(2, 1)"><Icon name="up" />Y+</button>
        <button class="k lf" :disabled="dis" :aria-label="t('axis.xMinus')" @click="move(1, 0)"><Icon name="left" />X−</button>
        <button class="k ct" :disabled="dis" :title="t('axis.homeXY')" :aria-label="t('axis.homeXY')" @click="move(4, 2)"><Icon name="home" />XY</button>
        <button class="k rt" :disabled="dis" :aria-label="t('axis.xPlus')" @click="move(1, 1)">X+<Icon name="right" /></button>
        <button class="k dn" :disabled="dis" :aria-label="t('axis.yMinus')" @click="move(2, 0)"><Icon name="down" />Y−</button>
      </div>
      <div class="z">
        <button class="k" :disabled="dis" :aria-label="t('axis.zUp')" @click="zUp"><Icon name="up" />Z</button>
        <button class="k" :disabled="dis" :title="t('axis.homeZ')" :aria-label="t('axis.homeZ')" @click="move(3, 2)"><Icon name="home" />Z</button>
        <button class="k" :disabled="dis" :aria-label="t('axis.zDown')" @click="zDown"><Icon name="down" />Z</button>
      </div>
      <div class="z">
        <button class="k" :disabled="dis" @click="extrude(1)"><Icon name="extrude" />{{ t('axis.extrude') }}</button>
        <button class="k" :disabled="dis" @click="extrude(0)"><Icon name="up" />{{ t('axis.retract') }}</button>
      </div>
    </div>
    <template #foot>
      <button class="btn ghost" :disabled="dis" @click="off">{{ t('axis.motorsOff') }}</button>
      <span class="grow"></span>
      <button class="btn" :disabled="dis" @click="move(5, 2)"><Icon name="home" size="s" />{{ t('axis.homeAll') }}</button>
      <button class="btn pri" @click="emit('close')">{{ t('common.done') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.warn{margin:0;padding:8px 10px;border-radius:8px;background:var(--warn-soft);color:var(--warn);font-size:12.5px}
.pad{display:flex;gap:18px;justify-content:center;align-items:center;flex-wrap:wrap}
.xy{display:grid;grid-template-columns:repeat(3,64px);grid-template-rows:repeat(3,52px);gap:6px}
.up{grid-column:2;grid-row:1}.lf{grid-column:1;grid-row:2}.ct{grid-column:2;grid-row:2}.rt{grid-column:3;grid-row:2}.dn{grid-column:2;grid-row:3}
.z{display:flex;flex-direction:column;gap:6px}
.z .k{width:auto;min-width:84px;height:52px;padding:0 8px}
.k{border:1px solid var(--line-strong);border-radius:10px;background:var(--surface-2);display:flex;align-items:center;justify-content:center;gap:4px;font-weight:600;font-size:12px}
.k:hover:not(:disabled){background:var(--surface-3)}
.k:disabled{opacity:.4}
</style>
