// Every state and dialog. Env: LANG=en|pt_BR, DARK=1, ONLY=<substring of shot names to run>.
import { boot, cloudBasics, PORT } from './lib.mjs';
const lang = process.env.LANG_UI || 'en';
const dark = process.env.DARK === '1';
const only = process.env.ONLY || '';
const tag = `${lang === 'en' ? 'en' : 'pt'}-${dark ? 'dark' : 'light'}`;

export default async function (p) {
  const sz = `${p.W}x${p.H}`;
  const shot = (n) => p.shot(`${n}--${tag}-${sz}`);
  const want = (n) => !only || only.split(',').some((o) => n.includes(o));
  const B = (o) => boot(p, { lang, dark, ...o });
  const esc = () => p.key('Escape');

  // ---- main states ----
  if (want('01-cloud-printing')) { await B({ select: 'Workshop' }); await cloudBasics(p, 'ks1-demo-key-01', 20025, true); await shot('01-cloud-printing'); }
  if (want('02-cloud-paused')) { await B({ select: 'Office' }); await shot('02-cloud-paused'); }
  if (want('03-cloud-idle')) { await B({ select: 'Kobra 3 Combo' }); await cloudBasics(p, 'k3-demo-key-02', 20024, false); await shot('03-cloud-idle-fw'); }
  if (want('04-cloud-offline')) { await B({ select: 'Kobra 3 Max' }); await shot('04-cloud-offline'); }
  if (want('05-lan-printing')) { await B({ select: 'Kobra S1 (LAN)' }); await shot('05-lan-printing'); }
  if (want('06-lan-camera')) {
    await B({ select: 'Kobra S1 (LAN)' }); await p.clickSel('.cam .play'); await p.sleep(1500); await shot('06a-lan-camera-connecting');
    await p.eval('__mock.camera()'); await p.sleep(800); await shot('06b-lan-camera-mock-stream');
  }
  if (want('14-cloud-camera')) {
    const cam = (m) => fetch(`http://127.0.0.1:${PORT}/mock/camera?open=${m}`);
    await cam('consent'); await B({ select: 'Workshop' }); await shot('14a-cloud-camera-idle');
    await p.clickSel('.cam .play'); await p.sleep(800); await shot('14b-cloud-camera-consent');
    await p.clickSel('.cam .btn.pri'); await p.sleep(1200); await shot('14c-cloud-camera-downloading');
    await cam('order'); await B({ select: 'Workshop' }); await p.clickSel('.cam .play'); await p.sleep(800); await shot('14d-cloud-camera-refused');
    await cam('ok'); await B({ select: 'Workshop' }); await p.clickSel('.cam .play'); await p.sleep(800); await shot('14e-cloud-camera-connecting');
    await cam('consent');
  }
  if (want('07-lan-idle')) { await B({ select: 'Kobra 3 (LAN)' }); await shot('07-lan-idle-drying'); }
  if (want('08-lan-paused')) { await B({ select: 'Kobra S1 (LAN)', lanMode: { ks1: 'paused' } }); await shot('08-lan-paused'); }
  if (want('09-lan-failed')) { await B({ select: 'Kobra S1 (LAN)', lanMode: { ks1: 'failed' } }); await shot('09-lan-failed-error'); }
  if (want('10-lan-offline')) { await B({ select: 'Kobra 3 Max (LAN)' }); await shot('10-lan-offline'); }
  if (want('11-no-printers')) { await B({ data: 'empty', lan: false }); await shot('11-no-printers'); }
  if (want('12-logged-out')) { await B({ data: 'loggedout', lan: false }); await shot('12-logged-out'); }
  if (want('13-logged-out-lan')) { await B({ data: 'lanonly' }); await shot('13-logged-out-lan-only'); }

  // ---- dialogs ----
  if (want('20-control')) {
    await B({ select: 'Workshop' }); await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
    await p.clickText('Adjust') || await p.clickText('Ajustar'); await p.sleep(500); await shot('20-control-printing');
    await esc();
    await B({ select: 'Kobra 3 (LAN)' }); await p.clickSel('.btn.adj'); await p.sleep(500); await shot('20b-control-idle');
  }
  if (want('21-stop')) { await B({ select: 'Workshop' }); await p.clickSel('.job .btn.danger'); await p.sleep(400); await shot('21-stop-confirm'); }
  if (want('22-slot')) { await B({ select: 'Kobra 3 (LAN)' }); await p.clickSel('.spool', 1); await p.sleep(500); await shot('22-slot-settings'); }
  if (want('23-drying')) { await B({ select: 'Kobra 3 (LAN)' }); await p.clickSel('.dry .btn'); await p.sleep(500); await shot('23-drying-running');
    await esc(); await B({ select: 'Kobra 3 Combo' }); await p.clickSel('.dry .sw'); await p.sleep(500); await shot('23b-drying-start'); }
  if (want('24-ai')) {
    await B({ select: 'Kobra 3 Combo' }); await p.clickSel('.more .nav', 3); await p.sleep(400);
    await p.eval(`__mock.cloud('k3-demo-key-02', 20024, 'aiSettings', 'query', 'done', { ai_settings: { status: 3, type: 2, count: 60, sensitivity_level: [2, 1, 0], notice_type: [0, 1, 0] } })`);
    await p.sleep(500); await shot('24-ai-detection');
  }
  if (want('25-calibration')) { await B({ select: 'Kobra 3 (LAN)' }); await p.clickSel('.more .nav', 4); await p.sleep(400); await p.clickSel('.r input', 0); await p.clickSel('.r input', 2); await shot('25-calibration'); }
  if (want('26-assist')) { await B({ select: 'Kobra S1 (LAN)' }); await p.clickSel('.more .nav', 2); await p.sleep(600); await shot('26-print-assist'); }
  if (want('27-axis')) { await B({ select: 'Kobra 3 (LAN)' }); await p.clickSel('.more .nav', 5); await p.sleep(500); await shot('27-axis-move'); }
  if (want('28-add')) {
    await B({ select: 'Workshop' }); await p.clickSel('.pl .hd .iconbtn'); await p.sleep(400); await p.eval(`__mock.ssdp(${PORT})`); await p.sleep(400); await shot('28-add-find');
    await p.clickSel('.found .btn.pri', 0); await p.sleep(2500); await shot('28b-add-lan-paired');
    await B({ select: 'Workshop' }); await p.clickSel('.pl .hd .iconbtn'); await p.sleep(300); await p.sleep(600); await p.clickSel('.dlg [role=tab]', 1); await p.sleep(400); await shot('28c-add-ip');
    await p.clickSel('.dlg [role=tab]', 2); await p.sleep(400); await shot('28d-add-cn');
  }
  if (want('29-info')) { await B({ select: 'Workshop' }); await p.clickSel('.ph .iconbtn'); await p.sleep(300); await shot('29a-menu');
    await p.clickSel('.menu .mi', 3); await p.sleep(500); await shot('29-more-info');
    await esc(); await B({ select: 'Kobra S1 (LAN)' }); await p.clickSel('.ph .iconbtn'); await p.clickSel('.menu .mi', 1); await p.sleep(800); await shot('29b-more-info-lan'); }
  if (want('30-firmware')) { await B({ select: 'Kobra 3 Combo' }); await p.clickSel('.fwb'); await p.sleep(500); await shot('30-firmware'); }
  if (want('31-details')) { await B({ select: 'Workshop' }); await p.clickSel('.job .btn.ghost.sm'); await p.sleep(800); await shot('31-task-details'); }
  if (want('32-queue')) { await B({ select: 'Workshop' }); await p.clickSel('.ph .iconbtn'); await p.clickSel('.menu .mi', 1); await p.sleep(800); await shot('32-task-queue'); }
  if (want('33-skip')) {
    await B({ select: 'Workshop' }); await p.clickSel('.job .btn.ghost', 1); await p.sleep(300);
    await p.eval(`__mock.cloud('ks1-demo-key-01', 20025, 'skip', 'query_obj', 'done', { objects_skip_parts: ['Benchy_2'] })`);
    await p.sleep(800); await p.clickSel('.objs input:not(:disabled)', 1); await shot('33-skip-objects');
  }
  if (want('34-error')) {
    await B({ select: 'Workshop' });
    await p.eval(`__mock.cloud('ks1-demo-key-01', 20025, 'multiColorBox', 'feedFilament', 'failed', { taskid: '880001' }, 10213)`);
    await p.sleep(500); await shot('34-error-notice');
  }
}
