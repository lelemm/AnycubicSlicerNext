import { createApp } from 'vue';
import App from './App.vue';
import './assets/app.css';
import { initTheme } from './theme';
import { configRead } from './host/bridge';
import { normalizeLocale, setLocale } from './i18n';
import { boot } from './model/store';

initTheme();
(async () => {
  const q = new URLSearchParams(location.search).get('language');
  const lang = q || (await configRead('language'));
  setLocale(normalizeLocale(lang));
  createApp(App).mount('#app');
  await boot(lang || 'en');
})();
