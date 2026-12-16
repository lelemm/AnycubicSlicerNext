// Kobra 2 forced stop (cloud): proves the three paths and writes what was sent to <out>/r2-k2-stop.log.
//  (the mock delays the cloud's reply to order 4 by 1.5 s so the printer's "stopping" report arrives first)
//  A: printer reports "stopping" then "stopped" within 15 s  -> order 4 only, no 44
//  B: printer reports "stopping" and never finishes          -> order 4, then 44 exactly once after ~15 s
//  C: cloud refuses order 4 (second Kobra 2 in the dataset)  -> order 4, then 44 at once, exactly once
//  D: no report at all (official quirk: counts as confirmed)  -> order 4 only
import fs from 'node:fs';
import path from 'node:path';
import { boot } from './lib.mjs';
const LOG = new URL('../api.log', import.meta.url).pathname;
const lang = process.env.LANG_UI || 'en';
export default async function (p) {
  const out = [];
  const orders = (from, pid) => fs.readFileSync(LOG, 'utf8').slice(from).split('\n').filter((l) => l.includes('/work/operation/sendOrder') && l.includes(`"printer_id":${pid}`))
    .map((l) => JSON.parse(l.split('body=')[1]).order_id).filter((o) => o === 4 || o === 44);
  const size = () => fs.statSync(LOG).size;
  const push = (key, state, code = 200) => p.eval(`__mock.cloud(${JSON.stringify(key)}, 20021, 'print', 'stop', ${JSON.stringify(state)}, { taskid: '880007' }, ${code})`);
  const endAndConfirm = async () => { await p.clickSel('.job .btn.danger'); await p.sleep(500); await p.clickSel('.dlg .btn.danger.solid'); };
  const tag = `${lang === 'en' ? 'en' : 'pt'}-${p.W}x${p.H}`;
  const K = 'k2pro-demo-key-07';

  // A
  await boot(p, { data: 'k2', lang, select: 'Garage' }); let at = size();
  await endAndConfirm(); await p.sleep(400); await push(K, 'stoping'); await p.sleep(1500);
  await p.shot(`r2-k2-A1-stopping--${tag}`);
  await p.sleep(2000); await push(K, 'stoped'); await p.sleep(17000);
  await p.shot(`r2-k2-A2-confirmed--${tag}`);
  out.push(`A stopping then stopped within 15 s: orders ${JSON.stringify(orders(at, 70007))}  (expected [4])`);

  // B
  await boot(p, { data: 'k2', lang, select: 'Garage' }); at = size();
  await endAndConfirm(); const t0 = Date.now(); await p.sleep(400); await push(K, 'stoping');
  await p.sleep(8000); await p.shot(`r2-k2-B1-waiting--${tag}`);
  const before = orders(at, 70007);
  await p.sleep(9000); await p.shot(`r2-k2-B2-forced--${tag}`);
  await p.sleep(5000);
  out.push(`B stopping, never finished: orders after 8 s ${JSON.stringify(before)}, after ${Math.round((Date.now() - t0) / 1000)} s ${JSON.stringify(orders(at, 70007))}  (expected [4] then [4,44])`);

  // C
  await boot(p, { data: 'k2', lang, select: 'Lab' }); at = size();
  await endAndConfirm(); await p.sleep(3000);
  await p.shot(`r2-k2-C-refused--${tag}`);
  await p.sleep(16000);
  out.push(`C cloud refused order 4: orders ${JSON.stringify(orders(at, 70008))}  (expected [4,44])`);

  // D
  await boot(p, { data: 'k2', lang, select: 'Garage' }); at = size();
  await endAndConfirm(); await p.sleep(17000);
  out.push(`D no report at all: orders ${JSON.stringify(orders(at, 70007))}  (expected [4]; official quirk)`);

  console.log(out.join('\n'));
  fs.writeFileSync(path.join(p.OUT, `r2-k2-stop-${lang}.log`), out.join('\n') + '\n');
}
