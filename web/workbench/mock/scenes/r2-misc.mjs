// Round-2 checks. Env LANG_UI, DARK. Writes <out>/r2-misc-<lang>.log with the measured facts.
import fs from 'node:fs';
import path from 'node:path';
import { boot, cloudBasics, PORT } from './lib.mjs';
const lang = process.env.LANG_UI || 'en';
const dark = process.env.DARK === '1';
export default async function (p) {
  const tag = `${lang === 'en' ? 'en' : 'pt'}-${dark ? 'dark' : 'light'}-${p.W}x${p.H}`;
  const shot = (n) => p.shot(`r2-${n}--${tag}`);
  const B = (o) => boot(p, { lang, dark, ...o });
  const out = [];
  const q = (js) => p.eval(js);
  const dlgCount = () => q(`return document.querySelectorAll('.dlg').length`);
  const btnState = () => q(`const f=s=>{const e=document.querySelector(s);return e?(e.disabled?'disabled':'enabled'):'absent'};return JSON.stringify({pause:f('.job .acts .btn:not(.ghost):not(.danger)'), end:f('.job .btn.danger'), pending: !!document.querySelector('.job .spin')})`);

  // 4a. End's confirmation is open and the print finishes by itself
  await B({ select: 'Kobra S1 (LAN)' });
  await p.clickSel('.job .btn.danger'); await p.sleep(500);
  out.push(`4a confirmation open: dialogs=${await dlgCount()}`);
  await shot('4a1-confirm-open');
  await q(`__mock.lan('ks1', 'print', 'finished', 'finished', { taskid: '9001', filename: 'Phone_stand_PETG_0.2mm.gcode', progress: 100, print_status: 2 })`);
  await p.sleep(700);
  out.push(`4a after the printer reported "finished": dialogs=${await dlgCount()}, job card=${await q(`return document.querySelector('.job .idle') ? 'idle' : 'job'`)}`);
  await shot('4a2-print-ended-itself');

  // 4b. Same, but the printer drops off the network
  await B({ select: 'Kobra S1 (LAN)' });
  await p.clickSel('.job .btn.danger'); await p.sleep(500);
  await q(`__mock.lanConnect('ks1', 1); window['mach_event_call_v2_192045005'](2, 0, '')`); await p.sleep(600);
  out.push(`4b printer dropped with confirmation open: dialogs=${await dlgCount()}, buttons=${await btnState()}`);
  await shot('4b-offline-while-confirming');

  // 4c. Pause sent, then the printer drops before reacting: the pending state must clear at once
  await B({ select: 'Kobra S1 (LAN)' });
  await p.clickText(lang === 'en' ? 'Pause' : 'Pausar', '.job button'); await p.sleep(400);
  out.push(`4c pause sent, waiting: ${await btnState()}`);
  await shot('4c1-pause-pending');
  const t0 = Date.now();
  await q(`window['mach_event_call_v2_192045005'](4, 0, '')`); await p.sleep(300);
  out.push(`4c printer lost ${Date.now() - t0} ms later: ${await btnState()}`);
  await shot('4c2-offline-pending-cleared');

  // 4d. Pause sent, the printer never answers: the pending state clears by itself after 10 s
  await B({ select: 'Kobra S1 (LAN)' });
  await p.clickText(lang === 'en' ? 'Pause' : 'Pausar', '.job button'); await p.sleep(400);
  const a = await btnState(); await p.sleep(10500);
  out.push(`4d no answer: at 0.4 s ${a}, at 10.9 s ${await btnState()}`);

  // 4e. Control dialog open on a cloud printer that goes offline (lastWill): Apply and inputs disable
  await B({ select: 'Workshop' }); await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
  await p.clickSel('.btn.adj'); await p.sleep(600); await p.clickSel('.dlg .nf .st', 1); await p.sleep(200);
  const applyBefore = await q(`return document.querySelector('.dlg .btn.pri').disabled`);
  await q(`__mock.cloud('ks1-demo-key-01', 20025, 'lastWill', 'report', 'offline', {})`); await p.sleep(500);
  out.push(`4e control dialog, apply disabled before/after the printer went offline: ${applyBefore}/${await q(`return document.querySelector('.dlg .btn.pri').disabled`)}`);
  await shot('4e-control-offline');

  // 4f. Skip dialog waiting for the printer, printer goes offline: stops waiting at once
  await B({ select: 'Workshop' });
  await p.clickSel('.job .btn.ghost', 1); await p.sleep(300);
  const t1 = Date.now();
  await q(`__mock.cloud('ks1-demo-key-01', 20025, 'lastWill', 'report', 'offline', {})`);
  for (let i = 0; i < 20; i++) { if (await q(`return !document.querySelector('.dlg .spin')`)) break; await p.sleep(100); }
  out.push(`4f skip dialog stopped waiting ${Date.now() - t1} ms after the printer went offline: "${await q(`return document.querySelector('.dlg .db').innerText.trim()`)}"`);
  await shot('4f-skip-offline');

  // 3. Entry points open the control dialog on their own section
  await B({ select: 'Workshop' }); await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
  await p.clickSel('.more .nav', 1); await p.sleep(700);
  out.push(`3 "Fans and lights": title="${await q(`return document.querySelector('.dlg .dh .t2').textContent`)}", focused=${await q(`return document.querySelector('.dlg .sec.focus')?.dataset.sec`)}, top of body=${await q(`const b=document.querySelector('.dlg .db'), s=document.querySelector('.dlg .sec.focus'); return Math.round(s.getBoundingClientRect().top-b.getBoundingClientRect().top)`)} px`);
  await shot('3a-fans-and-lights');
  await p.key('Escape');
  await p.clickSel('.more .nav', 0); await p.sleep(700);
  out.push(`3 "Speed": title="${await q(`return document.querySelector('.dlg .dh .t2').textContent`)}", focused=${await q(`return document.querySelector('.dlg .sec.focus')?.dataset.sec`)}`);
  await shot('3b-speed');
  await p.key('Escape');
  await p.clickSel('.btn.adj'); await p.sleep(700);
  out.push(`3 "Adjust": title="${await q(`return document.querySelector('.dlg .dh .t2').textContent`)}", focused=${await q(`return document.querySelector('.dlg .sec.focus')?.dataset.sec || 'none (temperatures, top)'`)}`);
  await p.key('Escape');

  // 2. Skip objects: picture and list select each other
  await B({ select: 'Workshop' });
  await p.clickSel('.job .btn.ghost', 1); await p.sleep(600);
  await q(`__mock.cloud('ks1-demo-key-01', 20025, 'skip', 'query_obj', 'done', { objects_skip_parts: ['Benchy_2'] })`); await p.sleep(1200);
  const box = await q(`const e=document.querySelector('.svg [data-obj="Cube_20mm"]'); if(!e) return null; const r=e.getBoundingClientRect(); return [r.x+r.width/2, r.y+r.height/2]`);
  if (box) await p.click(box[0], box[1]);
  await p.sleep(300);
  out.push(`2 clicked Cube_20mm in the picture -> list checkbox checked=${await q(`return [...document.querySelectorAll('.objs label')].find(l=>l.textContent.includes('Cube_20mm')).querySelector('input').checked`)}`);
  await p.clickSel('.objs input:not(:disabled)', 0); await p.sleep(300);
  out.push(`2 ticked Benchy_1 in the list -> picture state=${await q(`return document.querySelector('.svg [data-obj="Benchy_1"]').getAttribute('data-state')`)}; Benchy_2 (already skipped)=${await q(`return document.querySelector('.svg [data-obj="Benchy_2"]').getAttribute('data-state')`)}`);
  out.push(`2 scripts/handlers in the inlined SVG: ${await q(`return document.querySelectorAll('.svg script, .svg foreignObject').length + [...document.querySelectorAll('.svg *')].filter(e=>[...e.attributes].some(a=>a.name.startsWith('on'))).length`)}`);
  const cyl = await q(`const e=document.querySelector('.svg [data-obj="Cylinder"]'); const r=e.getBoundingClientRect(); return [r.x+r.width/2, r.y+r.height/2]`);
  await p.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x: cyl[0], y: cyl[1] }); await p.sleep(300);
  await shot('2-skip-highlight');

  console.log(out.join('\n'));
  fs.writeFileSync(path.join(p.OUT, `r2-misc-${lang}-${dark ? 'dark' : 'light'}.log`), out.join('\n') + '\n');
}
