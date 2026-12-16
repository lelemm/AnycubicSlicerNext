// Layout checks in pt-BR at the current size: text cut by ellipsis/overflow, page overflow, and whether every
// "more" entry can be reached (scrolled into view inside its card).
import { boot, cloudBasics } from './lib.mjs';
const CHECK = `
  const cut = [...document.querySelectorAll('body *')].filter(e => e.offsetParent !== null && e.children.length === 0 && e.textContent.trim()
    && (e.scrollWidth > e.clientWidth + 1 || e.scrollHeight > e.clientHeight + 2) && getComputedStyle(e).overflow !== 'visible')
    .map(e => e.textContent.trim().slice(0, 50));
  const page = { sw: document.documentElement.scrollWidth, sh: document.documentElement.scrollHeight, w: innerWidth, h: innerHeight };
  const navs = [...document.querySelectorAll('.more .nav')];
  const reach = navs.map(n => { n.scrollIntoView({ block: 'nearest' }); const r = n.getBoundingClientRect(); const c = n.closest('.more').getBoundingClientRect();
    return r.top >= c.top - 1 && r.bottom <= c.bottom + 1 && r.bottom <= innerHeight; });
  return JSON.stringify({ cut, page, navs: navs.length, reachable: reach.filter(Boolean).length });`;
export default async function (p) {
  const lang = process.env.LANG_UI || 'pt_BR';
  const out = [];
  for (const [name, o] of [['cloud-printing', { select: 'Workshop' }], ['cloud-idle', { select: 'Kobra 3 Combo' }], ['lan-printing', { select: 'Kobra S1 (LAN)' }],
    ['lan-idle', { select: 'Kobra 3 (LAN)' }], ['lan-offline', { select: 'Kobra 3 Max (LAN)' }], ['cloud-offline', { select: 'Kobra 3 Max' }]]) {
    await boot(p, { lang, ...o });
    if (name === 'cloud-printing') await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
    out.push(`${name} ${p.W}x${p.H}: ` + await p.eval(CHECK));
  }
  console.log(out.join('\n'));
  p.logs.push(...out);
}
