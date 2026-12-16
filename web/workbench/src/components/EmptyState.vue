<script setup lang="ts">
import Icon from './Icon.vue';
import { login } from '../model/store';
import { openDialog } from '../model/ui';
import { t } from '../i18n';
</script>
<template>
  <main class="es">
    <div class="box">
      <Icon name="printer" size="xl" />
      <div class="t1">{{ t('empty.title') }}</div>
      <p class="mut">{{ login.loggedIn ? t('empty.textIn') : t('empty.textOut') }}</p>
      <div class="row" style="justify-content:center;flex-wrap:wrap">
        <button class="btn pri" @click="openDialog('add')"><Icon name="plus" size="s" />{{ t('empty.add') }}</button>
      </div>
      <p v-if="!login.loggedIn" class="mut small">{{ t('empty.loginHint') }}</p>
    </div>
  </main>
</template>
<style scoped>
.es{display:grid;place-items:center;padding:24px;min-height:0}
.box{max-width:440px;text-align:center;display:flex;flex-direction:column;align-items:center;gap:10px;color:var(--ink-2)}
.box p{margin:0}
.small{font-size:12px;margin-top:6px!important}
</style>
