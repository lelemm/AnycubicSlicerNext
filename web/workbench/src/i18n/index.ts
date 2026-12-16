import { ref } from 'vue';
import en from './en-US.json';
import pt from './pt-BR.json';

export type Locale = 'en-US' | 'pt-BR';
const MESSAGES: Record<Locale, Record<string, string>> = { 'en-US': en, 'pt-BR': pt };

export const locale = ref<Locale>('en-US');

/** Host language values look like "en", "en_US", "pt_BR", "pt-BR". Anything Portuguese → pt-BR, else en-US. */
export function normalizeLocale(raw: string | null | undefined): Locale {
  const v = String(raw || '').toLowerCase().replace('_', '-');
  return v.startsWith('pt') ? 'pt-BR' : 'en-US';
}

export function setLocale(l: Locale) {
  locale.value = l;
  document.documentElement.lang = l;
}

/** t('key', { n: 3 }) — `{n}` placeholders. Missing keys fall back to English, then to the key. */
export function t(key: string, params?: Record<string, string | number>): string {
  let s = MESSAGES[locale.value][key] ?? MESSAGES['en-US'][key] ?? key;
  if (params) for (const [k, v] of Object.entries(params)) s = s.split('{' + k + '}').join(String(v));
  return s;
}

export function fmtNumber(n: number, digits = 0) {
  return new Intl.NumberFormat(locale.value, { maximumFractionDigits: digits, minimumFractionDigits: digits }).format(n);
}

/** minutes → "1 h 05 min" / "46 min" */
export function fmtDuration(min: number | null | undefined): string {
  if (min == null || !Number.isFinite(min) || min < 0) return '—';
  const m = Math.round(min);
  const h = Math.floor(m / 60), r = m % 60;
  if (h === 0) return t('dur.min', { m: r });
  return t('dur.hmin', { h, m: String(r).padStart(2, '0') });
}

export function fmtClock(d: Date): string {
  const now = new Date();
  const sameDay = d.toDateString() === now.toDateString();
  const time = new Intl.DateTimeFormat(locale.value, { hour: '2-digit', minute: '2-digit' }).format(d);
  if (sameDay) return time;
  const day = new Intl.DateTimeFormat(locale.value, { weekday: 'short' }).format(d);
  return `${day} ${time}`;
}

export function fmtDate(sec: number | null | undefined): string {
  if (!sec) return '—';
  return new Intl.DateTimeFormat(locale.value, { dateStyle: 'medium', timeStyle: 'short' }).format(new Date(sec * 1000));
}
