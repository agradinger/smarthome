// The service worker must precache every file the app ships, so the app works offline.

import test from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync, readdirSync, statSync } from "node:fs";
import { join, relative, sep } from "node:path";
import { fileURLToPath } from "node:url";
import vm from "node:vm";

const APP = fileURLToPath(new URL("..", import.meta.url));
const NOT_SHIPPED = new Set(["test", "package.json", "README.md", "sw.js"]); // sw.js is the worker itself

function shippedFiles(dir = APP) {
  const out = [];
  for (const name of readdirSync(dir)) {
    const p = join(dir, name);
    if (dir === APP && NOT_SHIPPED.has(name)) continue;
    if (statSync(p).isDirectory()) out.push(...shippedFiles(p));
    else out.push("./" + relative(APP, p).split(sep).join("/"));
  }
  return out;
}

function loadWorker(extra = {}) {
  const listeners = {};
  const self = { addEventListener: (t, f) => { listeners[t] = f; }, location: { origin: "https://x" }, clients: { claim: async () => {} } };
  const ctx = Object.assign({ self, URL }, extra);
  vm.createContext(ctx);
  vm.runInContext(readFileSync(join(APP, "sw.js"), "utf8"), ctx);
  return { files: vm.runInContext("FILES", ctx), version: vm.runInContext("VERSION", ctx), cache: vm.runInContext("CACHE", ctx), listeners };
}

test("sw.js precaches exactly the shipped files", () => {
  const { files } = loadWorker();
  const listed = new Set(files);
  for (const f of shippedFiles()) assert.ok(listed.has(f), "not precached: " + f);
  for (const f of files) {
    if (f === "./") continue;
    assert.ok(existsSync(join(APP, f)), "precached but missing: " + f);
  }
  assert.ok(listed.has("./"));
});

test("sw.js: VERSION placeholder for CI, versioned cache, all handlers", () => {
  const src = readFileSync(join(APP, "sw.js"), "utf8");
  assert.equal(src.match(/const VERSION = "dev";/g).length, 1, "CI replaces exactly this line");
  const { version, cache, listeners } = loadWorker();
  assert.equal(version, "dev");
  assert.equal(cache, "outdoor-light-app-dev");
  for (const t of ["install", "activate", "fetch", "message"]) assert.equal(typeof listeners[t], "function", t);
});

test("sw.js activate deletes only this app's old caches (github.io origin is shared)", async () => {
  const keys = ["app-old", "outdoor-light-app-old", "outdoor-light-app-dev", "other-site-v1", "outdoor-light-app-123"];
  const deleted = [];
  const caches = { keys: async () => keys, delete: async (k) => { deleted.push(k); return true; } };
  const { listeners } = loadWorker({ caches });
  let done = null;
  listeners.activate({ waitUntil: (p) => { done = p; } });
  await done;
  assert.deepEqual(deleted.sort(), ["outdoor-light-app-123", "outdoor-light-app-old"]);
});

test("index.html and the manifest use relative paths only", () => {
  const html = readFileSync(join(APP, "index.html"), "utf8");
  const refs = [...html.matchAll(/(?:src|href)="([^"]+)"/g)].map((m) => m[1]);
  assert.ok(refs.length > 0);
  for (const r of refs) {
    assert.ok(!r.startsWith("/") && !/^[a-z]+:/i.test(r), "absolute reference: " + r);
    assert.ok(existsSync(join(APP, r)), "missing: " + r);
  }
  const man = JSON.parse(readFileSync(join(APP, "manifest.webmanifest"), "utf8"));
  assert.equal(man.start_url, "./");
  assert.equal(man.scope, "./");
  for (const i of man.icons) assert.ok(existsSync(join(APP, i.src)), i.src);
  for (const f of ["app.js", ...readdirSync(join(APP, "lib")).map((f) => "lib/" + f)]) {
    const src = readFileSync(join(APP, f), "utf8");
    for (const m of src.matchAll(/from "([^"]+)"/g)) assert.ok(m[1].startsWith("./") || m[1].startsWith("../"), f + " imports " + m[1]);
  }
});
