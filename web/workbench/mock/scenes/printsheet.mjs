// Send sheet (print/job handed over by the host), dataset "printjob": Kobra 3 Combo, two filaments.
// LANG_UI=en|pt_BR, DARK=0|1 as for all.mjs. The printer is chosen in the sheet (a click on the list would hit the scrim).
import { boot } from './lib.mjs';
const lang = process.env.LANG_UI || 'en';
const dark = process.env.DARK === '1';
export default async function (p) {
  await boot(p, { data: 'printjob', lang, dark });
  await p.sleep(800);
  await p.eval(`(() => { const s = document.querySelector('#ps-printer'); if (!s) return 'no sheet'; s.value = 'cloud:70002'; s.dispatchEvent(new Event('change')); return 'ok'; })()`);
  await p.sleep(1800);
  await p.shot(`printsheet-${lang}-${dark ? 'dark' : 'light'}`);
}
