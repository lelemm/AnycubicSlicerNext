// Material names and drying presets. The preset values are the official app's bundled LAN fallback list
// (temperature °C, hours); the cloud has a per-box list at /portal/machine_material/getMaterialDryList.
export interface DryPreset { name: string; temp: number; hours: number }
export const DRY_PRESETS: DryPreset[] = [
  { name: 'PLA', temp: 50, hours: 8 }, { name: 'PLA+', temp: 50, hours: 8 }, { name: 'PLA High Speed', temp: 50, hours: 8 },
  { name: 'PLA Silk', temp: 55, hours: 8 }, { name: 'PLA Matte', temp: 55, hours: 8 }, { name: 'PLA-CF', temp: 55, hours: 8 },
  { name: 'PETG', temp: 60, hours: 8 }, { name: 'PETG-CF', temp: 65, hours: 8 },
  { name: 'TPU', temp: 60, hours: 8 }, { name: 'TPU for ACE', temp: 65, hours: 8 },
  { name: 'ABS', temp: 65, hours: 24 }, { name: 'ASA', temp: 65, hours: 24 }, { name: 'PA', temp: 65, hours: 24 },
  { name: 'PC', temp: 65, hours: 24 }, { name: 'PVA', temp: 65, hours: 24 },
];
export const DRY_TEMP: [number, number] = [40, 65];
export const DRY_MIN_MINUTES = 5;
export const DRY_MAX_MINUTES = 24 * 60;
export const DRY_DEFAULT = { temp: 45, minutes: 240 };

/** The most conservative preset among loaded materials (lowest temperature, then shortest time). */
export function defaultDryFor(types: string[]): { temp: number; minutes: number } {
  const hits = DRY_PRESETS.filter((p) => types.some((t) => t && t.toUpperCase() === p.name.toUpperCase()));
  if (!hits.length) return { ...DRY_DEFAULT };
  hits.sort((a, b) => a.temp - b.temp || a.hours - b.hours);
  return { temp: hits[0].temp, minutes: hits[0].hours * 60 };
}

export const MATERIAL_TYPES = ['PLA', 'PLA+', 'PLA High Speed', 'PLA Silk', 'PLA Matte', 'PLA-CF', 'PETG', 'PETG-CF', 'ABS', 'ASA', 'TPU', 'PA', 'PC', 'PVA'];

/** A neutral colour palette for quick picks; any colour can be chosen with the colour input. */
export const SWATCHES: [number, number, number][] = [
  [255, 255, 255], [161, 161, 161], [33, 39, 33], [230, 46, 46], [255, 127, 50], [255, 214, 0],
  [0, 150, 57], [0, 120, 200], [0, 53, 148], [128, 64, 160], [240, 128, 170], [140, 90, 50],
];
export const rgbHex = (c: [number, number, number] | null) => (c ? '#' + c.map((x) => Math.max(0, x).toString(16).padStart(2, '0')).join('') : '#000000');
export const hexRgb = (h: string): [number, number, number] => [parseInt(h.slice(1, 3), 16), parseInt(h.slice(3, 5), 16), parseInt(h.slice(5, 7), 16)];
