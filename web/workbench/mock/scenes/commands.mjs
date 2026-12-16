// Clicks through every command path once and lets mock/api.log record what was sent.
import { boot, cloudBasics } from './lib.mjs';
export default async function (p) {
  const mark = (s) => fetch('http://127.0.0.1:8770/api/v1/app/log?mark=' + encodeURIComponent(s));
  const dlgBtn = (sel, i = 0) => p.clickSel('.dlg ' + sel, i);
  // cloud printing
  await boot(p, { select: 'Workshop' }); await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
  await mark('cloud skip 1 object (confirmed)'); await p.clickSel('.job .btn.ghost', 1); await p.sleep(900);
  await p.eval(`__mock.cloud('ks1-demo-key-01', 20025, 'skip', 'query_obj', 'done', { objects_skip_parts: ['Benchy_2'] })`); await p.sleep(1500);
  await p.clickSel('.objs input:not(:disabled)', 1); await p.sleep(200); await dlgBtn('.btn.danger.solid'); await p.sleep(500); await p.clickSel('.dlg .dlg .btn.danger.solid'); await p.sleep(2500);
  await boot(p, { select: 'Workshop' }); await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
  await mark('cloud pause'); await p.clickText('Pause', '.job button'); await p.sleep(500);
  await p.sleep(10500); // a pending pause locks Pause/Resume only; End stays available
  await mark('cloud end (confirmed)'); await p.clickSel('.job .btn.danger'); await p.sleep(400); await dlgBtn('.btn.danger.solid'); await p.sleep(500);
  await mark('cloud printing: nozzle +1, speed Sport (print_update)'); await p.clickText('Adjust'); await p.sleep(300);
  await dlgBtn('.nf .st', 1); await p.clickText('Sport', '.dlg button'); await dlgBtn('.btn.pri'); await p.sleep(500);
  await mark('cloud light head off'); await p.clickText('Adjust'); await p.sleep(300); await dlgBtn('.sw', 0); await p.sleep(400); await p.key('Escape');
  // cloud idle
  await boot(p, { select: 'Kobra 3 Combo' }); await cloudBasics(p, 'k3-demo-key-02', 20024, false);
  await mark('cloud idle: bed +1, model fan (separate orders)'); await p.clickText('Adjust'); await p.sleep(300);
  await dlgBtn('.nf .st', 3); await p.eval(`const r=document.querySelector('.dlg input[type=range]'); r.value=50; r.dispatchEvent(new Event('input'));`); await dlgBtn('.btn.pri'); await p.sleep(600);
  await mark('cloud AI detection save'); await p.clickSel('.more .nav', 3); await p.sleep(300);
  await p.eval(`__mock.cloud('k3-demo-key-02', 20024, 'aiSettings', 'query', 'done', { ai_settings: { status: 1, type: 2, count: 60, sensitivity_level: [0, 1, 0], notice_type: [0, 2, 0] } })`); await p.sleep(400);
  await dlgBtn('.sw', 1); await dlgBtn('.btn.pri'); await p.sleep(500);
  await mark('cloud firmware update printer (confirmed)'); await p.clickSel('.fwb'); await p.sleep(300); await dlgBtn('.btn.sm.pri', 0); await p.sleep(400); await p.clickSel('.dlg .dlg .btn.pri'); await p.sleep(500); await p.key('Escape');
  await mark('cloud drying start'); await p.clickSel('.dry .sw'); await p.sleep(300); await dlgBtn('.btn.pri'); await p.sleep(500);
  // LAN idle
  await boot(p, { select: 'Kobra 3 (LAN)' });
  await mark('LAN axis: Y+ 1mm, home all, motors off'); await p.clickSel('.more .nav', 5); await p.sleep(300);
  await dlgBtn('.k.up'); await p.sleep(300); await p.clickText('Home all', '.dlg button'); await p.sleep(300); await p.clickText('Release motors', '.dlg button'); await p.sleep(300); await p.key('Escape');
  await mark('LAN axis Z up on Kobra 3 (not S1)'); await p.clickSel('.more .nav', 5); await p.sleep(300); await dlgBtn('.z .k', 0); await p.sleep(300); await p.key('Escape');
  await mark('LAN drying stop'); await p.clickSel('.dry .sw'); await p.sleep(500);
  await mark('LAN slot 2 save colour'); await p.clickSel('.spool', 1); await p.sleep(300); await dlgBtn('.swc', 7); await dlgBtn('.btn.pri'); await p.sleep(500);
  await mark('LAN slot 1 load (confirmed)'); await p.clickSel('.spool', 0); await p.sleep(900); await p.clickText('Load', '.dlg button'); await p.sleep(600); await p.clickSel('.dlg .dlg .btn.pri'); await p.sleep(500);
  await mark('LAN calibration pid+leveling (confirmed)'); await p.clickSel('.more .nav', 4); await p.sleep(1200); await p.clickSel('.r input', 0); await p.clickSel('.r input', 2); await dlgBtn('.btn.pri'); await p.sleep(500); await p.clickSel('.dlg .dlg .btn.pri'); await p.sleep(800); await p.key('Escape');
  // LAN printing
  await boot(p, { select: 'Kobra S1 (LAN)' });
  await mark('LAN pause'); await p.clickText('Pause', '.job button'); await p.sleep(500);
  await mark('LAN print assist: jam alert on'); await p.clickSel('.more .nav', 2); await p.sleep(500); await dlgBtn('.sw', 3); await dlgBtn('.btn.pri'); await p.sleep(600);
  await mark('LAN camera play'); await p.clickSel('.cam .play'); await p.sleep(1500);
  await mark('end');
}
