// The plate picture of a print comes from the printer / cloud as SVG text. Before inlining it (needed to
// highlight objects) we drop everything that can run code or load anything: scripts, foreignObject, event
// handler attributes, and any href/src that is not an in-document #reference.
const BANNED = ['script', 'foreignObject', 'iframe', 'object', 'embed', 'audio', 'video', 'link', 'meta', 'style'];

export function sanitizeSvg(text: string): SVGSVGElement | null {
  let doc: Document;
  try { doc = new DOMParser().parseFromString(text, 'image/svg+xml'); } catch { return null; }
  const root = doc.documentElement;
  if (!root || root.nodeName.toLowerCase() !== 'svg' || doc.getElementsByTagName('parsererror').length) return null;
  for (const tag of BANNED) for (const el of [...doc.getElementsByTagName(tag)]) el.remove();
  for (const el of [root, ...root.querySelectorAll('*')]) {
    for (const a of [...el.attributes]) {
      const n = a.name.toLowerCase();
      const v = a.value.trim().toLowerCase();
      if (n.startsWith('on')) el.removeAttribute(a.name);
      else if ((n === 'href' || n === 'xlink:href' || n === 'src') && !v.startsWith('#')) el.removeAttribute(a.name);
      else if (v.includes('javascript:') || (n === 'style' && v.includes('url('))) el.removeAttribute(a.name);
    }
  }
  return document.importNode(root, true) as unknown as SVGSVGElement;
}

/** Decode the svg_image field: raw SVG, base64 SVG, or a data: URL. */
export function svgText(raw: unknown): string | null {
  const s = typeof raw === 'string' ? raw.trim() : '';
  if (!s) return null;
  if (s.startsWith('<')) return s;
  try {
    if (s.startsWith('data:image/svg+xml')) {
      const i = s.indexOf(',');
      const body = s.slice(i + 1);
      return s.slice(0, i).includes(';base64') ? decodeURIComponent(escape(atob(body))) : decodeURIComponent(body);
    }
    return decodeURIComponent(escape(atob(s)));
  } catch { return null; }
}
