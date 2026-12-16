// Printer pictures: cover images already in this repository (resources/profiles/Anycubic/*_cover.png),
// copied to public/printers/. Unknown models fall back to a neutral drawing (null here).
const FILES: [RegExp, string][] = [
  [/kobra\s*s1/i, 'kobra-s1.png'],
  [/kobra\s*3/i, 'kobra-3.png'],
  [/kobra\s*2\s*pro/i, 'kobra-2-pro.png'],
  [/kobra\s*2\s*plus/i, 'kobra-2-plus.png'],
  [/kobra\s*2\s*max/i, 'kobra-2-max.png'],
  [/kobra\s*2\s*neo/i, 'kobra-2-neo.png'],
  [/kobra\s*2/i, 'kobra-2.png'],
];
export function printerPicture(model: string): string | null {
  for (const [re, f] of FILES) if (re.test(model)) return 'printers/' + f;
  return null;
}
