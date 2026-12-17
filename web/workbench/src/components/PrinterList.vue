<script setup lang="ts">
import Icon from './Icon.vue';
import { printerList, selectedKey, select, login, accountAction, cloudOffered } from '../model/store';
import { openDialog } from '../model/ui';
import { t } from '../i18n';
import type { Printer } from '../model/types';

const connecting = (p: Printer) => p.source === 'lan' && !!p.properties.connecting;
function sub(p: Printer) {
  if (connecting(p)) return t('status.connecting');
  if (p.status === 'offline') return t('status.offline');
  if (p.job) return t('job.' + p.job.state);
  return t('status.' + p.status);
}
</script>
<template>
  <aside class="pl">
    <div class="row hd">
      <b class="grow t2">{{ t('list.title') }}</b>
      <button class="iconbtn" :title="t('list.add')" :aria-label="t('list.add')" @click="openDialog('add')"><Icon name="plus" /></button>
    </div>
    <div class="items scroll">
      <button v-for="p in printerList" :key="p.key" :class="['dev', { on: p.key === selectedKey }]" @click="select(p.key)">
        <span v-if="p.job && p.status === 'busy'" class="ring num" :class="{ warn: p.job.state === 'paused', bad: p.job.state === 'failed' }" :style="{ '--p': p.job.progress }"><span>{{ Math.round(p.job.progress) }}</span></span>
        <span v-else :class="['dot', p.status]"><Icon :name="p.status === 'offline' ? (connecting(p) ? 'wifi' : 'x') : p.status === 'busy' ? 'printer' : 'check'" size="s" /></span>
        <span class="grow txt">
          <b :class="['one', { mut: p.status === 'offline' }]">{{ p.name || p.model }}</b>
          <span class="mut one sub">
            <Icon :name="p.source === 'lan' ? 'wifi' : 'cloud'" size="s" />
            <span class="one">{{ sub(p) }}</span>
          </span>
        </span>
      </button>
      <p v-if="!printerList.length" class="mut none">{{ t('list.none') }}</p>
    </div>
    <div class="ft mut row">
      <Icon name="user" size="s" />
      <span class="one grow">{{ login.loggedIn ? (login.user?.nickname || login.user?.name || t('account.signedIn')) : (cloudOffered ? t('account.notSignedIn') : t('account.signedOut')) }}</span>
      <button v-if="cloudOffered" class="lnk" @click="accountAction(login.loggedIn ? 'logout' : 'login')">{{ login.loggedIn ? t('account.signOut') : t('account.signIn') }}</button>
    </div>
  </aside>
</template>
<style scoped>
.pl{background:var(--surface);border-right:1px solid var(--line);display:flex;flex-direction:column;min-height:0}
.hd{padding:16px 14px 10px 18px}
.items{flex:1;padding:0 10px;display:flex;flex-direction:column;gap:3px}
.dev{display:flex;gap:10px;align-items:center;padding:9px 10px;border-radius:10px;border:1px solid transparent;text-align:left;width:100%}
.dev:hover{background:var(--surface-2)}
.dev.on{background:var(--brand-soft);border-color:color-mix(in srgb,var(--brand) 35%,transparent)}
.txt{display:flex;flex-direction:column;min-width:0}
.sub{display:flex;align-items:center;gap:5px;font-size:12px}
.ring{--p:0;width:34px;height:34px;border-radius:50%;background:conic-gradient(var(--brand) calc(var(--p)*1%),var(--surface-3) 0);display:grid;place-items:center;flex:none;position:relative}
.ring.warn{background:conic-gradient(var(--warn) calc(var(--p)*1%),var(--surface-3) 0)}
.ring.bad{background:conic-gradient(var(--bad) calc(var(--p)*1%),var(--surface-3) 0)}
.ring::after{content:"";width:26px;height:26px;border-radius:50%;background:var(--surface);position:absolute}
.ring span{position:relative;z-index:1;font-size:10px;font-weight:700}
.dot{width:34px;height:34px;border-radius:50%;display:grid;place-items:center;flex:none;background:var(--surface-3);color:var(--ink-3)}
.dot.free{background:var(--ok-soft);color:var(--ok)}
.dot.busy{background:var(--brand-soft);color:var(--brand)}
.none{padding:8px 10px;margin:0}
.ft{padding:12px 18px;border-top:1px solid var(--line);font-size:12px}
.lnk{color:var(--brand);font-size:12px;font-weight:600;flex:none;white-space:nowrap}
.lnk:hover{text-decoration:underline}
</style>
