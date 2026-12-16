export const PORT = 8770;
export const BASE = `http://127.0.0.1:${PORT}/index.html?api=http://127.0.0.1:${PORT}/api/v1/`;
/** Load the app against a dataset, push the fake host events, select a printer. */
export async function boot(p, { data = '', lang = 'en', dark = false, select = null, lan = true, lanMode = {} } = {}) {
  await fetch(`http://127.0.0.1:${PORT}/mock/use?name=${data}`);
  await p.ua(dark);
  await p.goto('about:blank', 200);
  await p.goto(`${BASE}&language=${lang}`, 1800);
  await p.eval(`__mock.cloudConnect()`);
  await p.sleep(300);
  if (lan) {
    await p.eval(`__mock.lanConnect('ks1'); __mock.lanConnect('k3'); __mock.lanConnect('k3m', 1);`);
    await p.sleep(300);
    await p.eval(`__mock.lanAll('ks1', ${JSON.stringify(lanMode.ks1 || 'printing')}); __mock.lanAll('k3', ${JSON.stringify(lanMode.k3 || 'idle')});`);
  }
  await p.sleep(500);
  if (select) { await p.clickText(select, '.dev'); await p.sleep(1200); }
}
export async function cloudBasics(p, key, model, printing) { await p.eval(`__mock.cloudBasics(${JSON.stringify(key)}, ${model}, ${printing})`); await p.sleep(300); }
