import test from "node:test";
import assert from "node:assert/strict";
import { colorAt, layout, patternFromIndex, patternIndex, patternName, sasFromDigest } from "../lib/patterns.js";
import { fromHex } from "../lib/bytes.js";
import { vectors } from "./helpers.mjs";

// Fixed layouts for the C host tests (32 wide x 8 high, row 0 first).
// LAYOUT_1 = layout(32, 8, 14 = RGBW, 9 = RRWW); LAYOUT_2 = layout(32, 8, 27 = GBBW, 4 = RRGG), the SAS of pair-v1.json.
export const LAYOUT_1 = [
  "RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR",
  "RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR",
  "RRRRRRRRWWWWWWWWWWWWWWWWRRRRRRRR",
  "RRRRRRRRWWWWWWWWWWWWWWWWRRRRRRRR",
  "RRRRRRRRWWWWWWWWWWWWWWWWRRRRRRRR",
  "RRRRRRRRWWWWWWWWWWWWWWWWRRRRRRRR",
  "RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR",
  "RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR",
];
export const LAYOUT_2 = [
  "GGGGBBBBBBBBWWWWWWWWBBBBBBBBGGGG",
  "GGGGBBBBBBBBWWWWWWWWBBBBBBBBGGGG",
  "RRRRRRRRGGGGGGGGGGGGGGGGRRRRRRRR",
  "RRRRRRRRGGGGGGGGGGGGGGGGRRRRRRRR",
  "RRRRRRRRGGGGGGGGGGGGGGGGRRRRRRRR",
  "RRRRRRRRGGGGGGGGGGGGGGGGRRRRRRRR",
  "GGGGBBBBBBBBWWWWWWWWBBBBBBBBGGGG",
  "GGGGBBBBBBBBWWWWWWWWBBBBBBBBGGGG",
];

test("all 35 patterns round trip and are sorted, distinct multisets", () => {
  const seen = new Set();
  for (let i = 0; i < 35; i++) {
    const p = patternFromIndex(i);
    assert.deepEqual([...p].sort(), p);
    assert.equal(patternIndex(p), i);
    assert.equal(patternIndex([...p].reverse()), i, "order of the input does not matter");
    seen.add(p.join(""));
  }
  assert.equal(seen.size, 35);
});

test("index 0 is RRRR, 34 is WWWW, lexicographic order", () => {
  assert.deepEqual(patternFromIndex(0), [0, 0, 0, 0]);
  assert.deepEqual(patternFromIndex(34), [3, 3, 3, 3]);
  assert.equal(patternName(0), "RRRR");
  assert.equal(patternName(34), "WWWW");
  assert.equal(patternName(1), "RRRG");
  assert.equal(patternName(14), "RGBW");
  assert.equal(patternName(27), "GBBW");
  for (let i = 1; i < 35; i++) assert.ok(patternName(i - 1).replace(/./g, (c) => "RGBW".indexOf(c)) < patternName(i).replace(/./g, (c) => "RGBW".indexOf(c)));
});

test("bad indices and patterns throw", () => {
  assert.throws(() => patternFromIndex(35));
  assert.throws(() => patternFromIndex(-1));
  assert.throws(() => patternFromIndex(1.5));
  assert.throws(() => patternIndex([0, 1, 2]));
  assert.throws(() => patternIndex([0, 1, 2, 4]));
});

test("sasFromDigest: u64 BE mod 1225, A = v/35, B = v%35", () => {
  assert.deepEqual(sasFromDigest(new Uint8Array(8)), { a: 0, b: 0 });
  assert.deepEqual(sasFromDigest(Uint8Array.of(0, 0, 0, 0, 0, 0, 0x04, 0xc8)), { a: 34, b: 34 }); // 1224
  assert.deepEqual(sasFromDigest(Uint8Array.of(0, 0, 0, 0, 0, 0, 0x04, 0xc9)), { a: 0, b: 0 }); // 1225
  assert.deepEqual(sasFromDigest(Uint8Array.of(0, 0, 0, 0, 0, 0, 0, 36)), { a: 1, b: 1 });
  // 2^64 - 1 mod 1225 = 540 -> 15, 15
  assert.deepEqual(sasFromDigest(new Uint8Array(8).fill(0xff)), { a: 15, b: 15 });
  const p = vectors.pairing;
  assert.deepEqual(sasFromDigest(fromHex(p.sas_digest)), { a: p.A, b: p.B });
  assert.throws(() => sasFromDigest(new Uint8Array(7)));
});

test("fixed layouts for the C host tests", () => {
  assert.deepEqual(layout(32, 8, 14, 9), LAYOUT_1);
  assert.deepEqual(layout(32, 8, vectors.pairing.A, vectors.pairing.B), LAYOUT_2);
  assert.equal(vectors.pairing.A, 27);
  assert.equal(vectors.pairing.B, 4);
});

test("layout is mirror symmetric in x and y", () => {
  for (const [W, H] of [[32, 8], [8, 32], [16, 16], [8, 8], [64, 12]]) {
    for (const [a, b] of [[14, 9], [27, 4], [0, 34], [5, 21]]) {
      const g = layout(W, H, a, b);
      assert.equal(g.length, H);
      for (let y = 0; y < H; y++) {
        assert.equal(g[y].length, W);
        for (let x = 0; x < W; x++) {
          assert.equal(g[y][x], g[y][W - 1 - x], `x mirror ${W}x${H} ${x},${y}`);
          assert.equal(g[y][x], g[H - 1 - y][x], `y mirror ${W}x${H} ${x},${y}`);
          assert.equal(g[y][x], colorAt(W, H, a, b, x, y));
        }
      }
    }
  }
});

test("outer bands show A, centre band shows B, palindrome stripes", () => {
  const g = layout(32, 8, 14, 9);
  const stripes = (row) => Array.from({ length: 8 }, (_, s) => row[s * 4]).join("");
  for (const y of [0, 1, 6, 7]) assert.equal(stripes(g[y]), "RGBWWBGR");
  for (const y of [2, 3, 4, 5]) assert.equal(stripes(g[y]), "RRWWWWRR");
  assert.throws(() => layout(4, 8, 0, 0));
});
