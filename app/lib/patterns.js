// Comparison pictures for pairing (OLP1).
//
// Colours R=0, G=1, B=2, W=3. A pattern is a multiset of 4 colours, kept as a sorted tuple
// a<=b<=c<=d; the 35 tuples are numbered lexicographically (0 = RRRR, 34 = WWWW).
// The picture puts pattern A in the outer bands and pattern B in the centre band, each as the
// palindrome a b c d d c b a in 8 stripes, so it looks the same when the matrix is rotated 180°
// or mirrored.

export const COLORS = ["R", "G", "B", "W"];
export const PATTERN_COUNT = 35;
export const SAS_SPACE = PATTERN_COUNT * PATTERN_COUNT; // 1225

const TABLE = [];
for (let a = 0; a < 4; a++) {
  for (let b = a; b < 4; b++) {
    for (let c = b; c < 4; c++) {
      for (let d = c; d < 4; d++) TABLE.push([a, b, c, d]);
    }
  }
}

export function patternFromIndex(i) {
  if (!Number.isInteger(i) || i < 0 || i >= PATTERN_COUNT) throw new RangeError("pattern index 0..34");
  return TABLE[i].slice();
}

// Index of a multiset of 4 colours; the order of the input does not matter.
export function patternIndex(colors) {
  if (!Array.isArray(colors) || colors.length !== 4 || !colors.every((c) => Number.isInteger(c) && c >= 0 && c < 4)) {
    throw new RangeError("pattern must be 4 colours 0..3");
  }
  const s = colors.slice().sort((x, y) => x - y);
  return TABLE.findIndex((t) => t[0] === s[0] && t[1] === s[1] && t[2] === s[2] && t[3] === s[3]);
}

export const patternName = (i) => patternFromIndex(i).map((c) => COLORS[c]).join("");

// First 8 bytes of the sas digest as big-endian u64; v = u64 mod 1225; A = v / 35, B = v % 35.
export function sasFromDigest(bytes) {
  if (!bytes || bytes.length < 8) throw new RangeError("need 8 digest bytes");
  let n = 0n;
  for (let i = 0; i < 8; i++) n = (n << 8n) | BigInt(bytes[i]);
  const v = Number(n % BigInt(SAS_SPACE));
  return { a: Math.floor(v / PATTERN_COUNT), b: v % PATTERN_COUNT };
}

// Colour letter of the LED at (x, y) on a W x H matrix.
export function colorAt(W, H, a, b, x, y) {
  const q = Math.floor(H / 4);
  const s = Math.floor((x * 8) / W);
  const slot = s < 4 ? s : 7 - s;
  const outer = y < q || y >= H - q;
  return COLORS[patternFromIndex(outer ? a : b)[slot]];
}

// H rows of W letters ('R', 'G', 'B', 'W'); row 0 first.
export function layout(W, H, a, b) {
  if (!Number.isInteger(W) || !Number.isInteger(H) || W < 8 || H < 4) throw new RangeError("matrix at least 8 x 4");
  patternFromIndex(a);
  patternFromIndex(b);
  const rows = [];
  for (let y = 0; y < H; y++) {
    let r = "";
    for (let x = 0; x < W; x++) r += colorAt(W, H, a, b, x, y);
    rows.push(r);
  }
  return rows;
}
