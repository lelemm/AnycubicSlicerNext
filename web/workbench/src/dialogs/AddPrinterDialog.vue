<script setup lang="ts">
// Add a printer: LAN discovery, by IP (LAN), or by CN code (cloud account).
import { onMounted, ref } from 'vue';
import Modal from '../components/Modal.vue';
import Icon from '../components/Icon.vue';
import { addCloudPrinter, addLanPrinter, login, printers, toast } from '../model/store';
import { discover, fromDiscovery, fromIp, isValidIPv4, PairError, type Discovered } from '../host/lanPair';
import { t } from '../i18n';

const emit = defineEmits<{ close: [] }>();
const tab = ref<'find' | 'ip' | 'cn'>('find');
const found = ref<Discovered[]>([]);
const searching = ref(false);
const busy = ref<string | null>(null);
const ip = ref('');
const cn = ref('');
const err = ref('');

async function search() {
  found.value = []; searching.value = true;
  await discover((d) => { if (!found.value.some((x) => x.uuid === d.uuid)) found.value.push(d); });
  searching.value = false;
}
onMounted(search);
const known = (d: Discovered) => printers.has('lan:' + d.uuid) || [...printers.values()].some((p) => p.cn && p.cn === d.cn);
function pairErr(e: unknown) {
  if (e instanceof PairError) return t(e.key, { code: e.code ?? '' });
  if (e instanceof Error && e.message === 'exists') return t('add.exists');
  return t('add.connError');
}
async function addFound(d: Discovered) {
  err.value = ''; busy.value = d.uuid;
  try {
    if (d.ctrlType === 'lan') await addLanPrinter(await fromDiscovery(d));
    else { if (!login.value.loggedIn) throw new PairError('add.needLogin'); const m = await addCloudPrinter(d.cn); if (m) throw new Error(m); }
    toast('ok', t('add.added')); emit('close');
  } catch (e) { err.value = e instanceof Error && !(e instanceof PairError) && e.message !== 'exists' ? e.message : pairErr(e); }
  busy.value = null;
}
async function addIp() {
  err.value = '';
  if (!isValidIPv4(ip.value)) { err.value = t('add.ipInvalid'); return; }
  busy.value = 'ip';
  try { await addLanPrinter(await fromIp(ip.value.trim())); toast('ok', t('add.added')); emit('close'); } catch (e) { err.value = pairErr(e); }
  busy.value = null;
}
const cnNorm = () => cn.value.toUpperCase().replace(/[^A-Z0-9]/g, '');
async function addCn() {
  err.value = '';
  const code = cnNorm();
  if (code.length !== 16) { err.value = t('add.cnInvalid'); return; }
  busy.value = 'cn';
  const m = await addCloudPrinter(code);
  busy.value = null;
  if (m) err.value = m; else { toast('ok', t('add.added')); emit('close'); }
}
</script>
<template>
  <Modal :title="t('list.add')" :width="540" @close="emit('close')">
    <div class="seg wide" role="tablist">
      <button role="tab" :class="{ on: tab === 'find' }" @click="tab = 'find'; err = ''">{{ t('add.find') }}</button>
      <button role="tab" :class="{ on: tab === 'ip' }" @click="tab = 'ip'; err = ''">{{ t('add.byIp') }}</button>
      <button role="tab" :class="{ on: tab === 'cn' }" @click="tab = 'cn'; err = ''">{{ t('add.byCn') }}</button>
    </div>
    <div v-if="tab === 'find'" class="pane">
      <div class="row"><span class="grow mut">{{ searching ? t('add.searching') : t('add.foundN', { n: found.length }) }}</span>
        <button class="btn sm" :disabled="searching" @click="search"><Icon name="refresh" size="s" />{{ t('add.searchAgain') }}</button></div>
      <div class="lst found">
        <div v-for="d in found" :key="d.uuid" class="r">
          <Icon :name="d.ctrlType === 'lan' ? 'wifi' : 'cloud'" />
          <div class="grow" style="min-width:0"><b class="one">{{ d.name || d.model }}</b><div class="mut one small">{{ d.model }} · {{ d.ip }}</div></div>
          <span v-if="known(d)" class="mut small">{{ t('add.already') }}</span>
          <button v-else class="btn sm pri" :disabled="!!busy" @click="addFound(d)">{{ busy === d.uuid ? t('add.connecting') : t('add.add') }}</button>
        </div>
        <div v-if="!found.length && !searching" class="mut empty">{{ t('add.noneFound') }}</div>
        <div v-if="searching && !found.length" class="empty"><div class="spin"></div></div>
      </div>
    </div>
    <div v-else-if="tab === 'ip'" class="pane">
      <p class="mut">{{ t('add.ipText') }}</p>
      <div class="field"><label for="ip">{{ t('add.ipLabel') }}</label><input id="ip" class="input num" v-model="ip" placeholder="192.168.1.50" @keydown.enter="addIp" /></div>
    </div>
    <div v-else class="pane">
      <p class="mut">{{ login.loggedIn ? t('add.cnText') : t('add.needLogin') }}</p>
      <div class="field"><label for="cn">{{ t('add.cnLabel') }}</label><input id="cn" class="input num" v-model="cn" maxlength="24" :disabled="!login.loggedIn" @keydown.enter="addCn" /></div>
    </div>
    <p v-if="err" class="err">{{ err }}</p>
    <template #foot>
      <button class="btn" @click="emit('close')">{{ t('common.close') }}</button>
      <button v-if="tab === 'ip'" class="btn pri" :disabled="!!busy || !ip" @click="addIp">{{ busy ? t('add.connecting') : t('add.connect') }}</button>
      <button v-if="tab === 'cn'" class="btn pri" :disabled="!!busy || !login.loggedIn || !cn" @click="addCn">{{ t('add.add') }}</button>
    </template>
  </Modal>
</template>
<style scoped>
.seg.wide{display:flex;margin-bottom:14px}.seg.wide button{flex:1;height:30px}
.pane{display:flex;flex-direction:column;gap:10px;min-height:200px}
.pane p{margin:0}
.found{border:1px solid var(--line);border-radius:10px;padding:0 12px;min-height:150px}
.r{display:flex;align-items:center;gap:10px;min-height:52px}
.small{font-size:12px}
.empty{min-height:120px}
.err{color:var(--bad);margin:12px 0 0}
</style>
