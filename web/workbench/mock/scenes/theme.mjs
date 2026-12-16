// Dark mode follows the host user agent: checked at load and on focus/visibility, no polling.
import { boot } from './lib.mjs';
export default async function (p) {
  await boot(p, { select: 'Workshop' });
  const th = () => p.eval(`return document.documentElement.dataset.theme`);
  const out = [];
  out.push('load, light UA: ' + await th());
  await p.ua(true); await p.sleep(1500);
  out.push('UA switched to dark, no event, 1.5 s later: ' + await th());
  await p.eval(`window.dispatchEvent(new Event('focus'))`); await p.sleep(200);
  out.push('after window focus event: ' + await th());
  await p.ua(false); await p.eval(`document.dispatchEvent(new Event('visibilitychange'))`); await p.sleep(200);
  out.push('UA light + visibilitychange: ' + await th());
  await p.send('Emulation.setEmulatedMedia', { features: [{ name: 'prefers-color-scheme', value: 'dark' }] }); await p.sleep(300);
  out.push('prefers-color-scheme: dark (light UA): ' + await th());
  const timers = await p.eval(`return String(window.setInterval).length > 0 ? 'n/a' : ''`);
  console.log(out.join('\n'));
  p.logs.push(...out);
}
