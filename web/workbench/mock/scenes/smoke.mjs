import { boot, cloudBasics } from './lib.mjs';
export default async function (p) {
  await boot(p, { select: 'Kobra S1 - Workshop' });
  await cloudBasics(p, 'ks1-demo-key-01', 20025, true);
  await p.shot('smoke');
}
