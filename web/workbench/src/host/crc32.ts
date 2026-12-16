// CRC-32 (IEEE) over the UTF-8 bytes of a string, returned as a signed 32-bit integer
// (same convention as the common `crc-32` package's `str()`).
const TABLE = (() => {
  const t = new Int32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c;
  }
  return t;
})();

export function crc32str(s: string): number {
  const bytes = new TextEncoder().encode(s);
  let c = -1;
  for (const b of bytes) c = TABLE[(c ^ b) & 0xff] ^ (c >>> 8);
  return c ^ -1;
}
