// Dark mode: the native host signals it by putting "dark" in the user agent. We check it at load and
// whenever the page regains focus or becomes visible (no polling), and also honour prefers-color-scheme.
// `?theme=dark|light` overrides both (development).
import { ref } from 'vue';

export const dark = ref(false);

function compute(): boolean {
  const q = new URLSearchParams(location.search).get('theme');
  if (q === 'dark') return true;
  if (q === 'light') return false;
  if (/dark/i.test(navigator.userAgent || '')) return true;
  return !!window.matchMedia?.('(prefers-color-scheme: dark)').matches;
}

function apply() {
  dark.value = compute();
  document.documentElement.dataset.theme = dark.value ? 'dark' : 'light';
}

export function initTheme() {
  apply();
  window.addEventListener('focus', apply);
  document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') apply(); });
  window.matchMedia?.('(prefers-color-scheme: dark)').addEventListener?.('change', apply);
}
