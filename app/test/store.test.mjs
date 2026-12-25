// IndexedDB upgrade to DB_VERSION 2 (lib/store.js) against a small in-memory IndexedDB: the saved lights survive,
// the gateways store appears; a fresh install gets both stores.

import test from "node:test";
import assert from "node:assert/strict";

// Just enough of IndexedDB for store.js: open with versions and onupgradeneeded, object stores with a keyPath,
// transactions with getAll/get/put/delete and oncomplete.
class FakeIndexedDB {
  constructor() {
    this.dbs = new Map(); // name -> { version, stores: Map(name -> { keyPath, data: Map }) }
    this.conns = []; // every connection handed out by open()
  }

  // Another tab opens a newer version: every open connection gets versionchange.
  versionChange() {
    for (const c of this.conns) if (!c.closed && c.onversionchange) c.onversionchange();
  }

  seed(name, version, stores) {
    const db = { version, stores: new Map() };
    for (const [s, { keyPath, rows }] of Object.entries(stores)) {
      db.stores.set(s, { keyPath, data: new Map(rows.map((r) => [r[keyPath], structuredClone(r)])) });
    }
    this.dbs.set(name, db);
  }

  open(name, version) {
    const req = {};
    setTimeout(() => {
      let db = this.dbs.get(name);
      if (!db) {
        db = { version: 0, stores: new Map() };
        this.dbs.set(name, db);
      }
      if (version < db.version) {
        req.error = new Error("VersionError");
        if (req.onerror) req.onerror();
        return;
      }
      req.result = this.connection(db);
      if (version > db.version) {
        const oldVersion = db.version;
        db.version = version;
        if (req.onupgradeneeded) req.onupgradeneeded({ oldVersion, newVersion: version });
      }
      if (req.onsuccess) req.onsuccess();
    }, 0);
    return req;
  }

  connection(db) {
    const conn = {
      closed: false,
      onversionchange: null,
      close: () => { conn.closed = true; },
      objectStoreNames: { contains: (n) => db.stores.has(n) },
      createObjectStore: (n, { keyPath }) => {
        if (db.stores.has(n)) throw new Error("ConstraintError");
        db.stores.set(n, { keyPath, data: new Map() });
      },
      transaction: (n) => {
        if (conn.closed) throw new Error("InvalidStateError: connection closed");
        const st = db.stores.get(n);
        if (!st) throw new Error("NotFoundError: " + n);
        const tx = {};
        const done = (result) => {
          const r = { result };
          setTimeout(() => tx.oncomplete && tx.oncomplete(), 0);
          return r;
        };
        tx.objectStore = () => ({
          getAll: () => done([...st.data.values()].map((v) => structuredClone(v))),
          get: (k) => done(st.data.has(k) ? structuredClone(st.data.get(k)) : undefined),
          put: (v) => { st.data.set(v[st.keyPath], structuredClone(v)); return done(v[st.keyPath]); },
          delete: (k) => { st.data.delete(k); return done(undefined); },
        });
        return tx;
      },
    };
    this.conns.push(conn);
    return conn;
  }
}

// structuredClone cannot copy a real CryptoKey into the fake; a stand-in with extractable: false is enough here.
const LIGHT = { dev_id: "3c84279a1f60", name: "Balcony", ble_id: "light-ble", phone_id: "0011223344556677", key: { extractable: false }, role: "admin" };

test("store: an upgrade from version 1 keeps the lights and adds the gateways", async () => {
  const idb = new FakeIndexedDB();
  idb.seed("outdoor-light-app", 1, { lights: { keyPath: "dev_id", rows: [LIGHT] } });
  globalThis.indexedDB = idb;
  const store = await import("../lib/store.js?upgrade");
  assert.deepEqual(await store.listLights(), [LIGHT]);
  assert.deepEqual(await store.listGateways(), []);
  assert.equal(idb.dbs.get("outdoor-light-app").version, 2);

  await store.putGateway({ ble_id: "gateway-1", name: "Athena Gateway 0A1B", extra: "dropped" });
  assert.deepEqual(await store.listGateways(), [{ ble_id: "gateway-1", name: "Athena Gateway 0A1B" }]);
  assert.throws(() => store.putGateway({ ble_id: "gateway-2" }), TypeError);
  assert.throws(() => store.putGateway({ ble_id: "", name: "x" }), TypeError);
  await store.deleteGateway("gateway-1");
  assert.deepEqual(await store.listGateways(), []);
  assert.deepEqual(await store.listLights(), [LIGHT], "lights untouched");
});

test("store: a fresh install gets both stores", async () => {
  const idb = new FakeIndexedDB();
  globalThis.indexedDB = idb;
  const store = await import("../lib/store.js?fresh");
  assert.deepEqual(await store.listLights(), []);
  assert.deepEqual(await store.listGateways(), []);
  assert.deepEqual([...idb.dbs.get("outdoor-light-app").stores.keys()].sort(), ["gateways", "lights"]);
  assert.deepEqual(idb.dbs.get("outdoor-light-app").stores.get("gateways").keyPath, "ble_id");
});

test("store: a newer version in another tab closes this connection; the next call opens again", async () => {
  const idb = new FakeIndexedDB();
  idb.seed("outdoor-light-app", 2, { lights: { keyPath: "dev_id", rows: [LIGHT] }, gateways: { keyPath: "ble_id", rows: [] } });
  globalThis.indexedDB = idb;
  const store = await import("../lib/store.js?versionchange");
  assert.deepEqual(await store.listLights(), [LIGHT]);
  assert.equal(idb.conns.length, 1);
  idb.versionChange();
  assert.equal(idb.conns[0].closed, true, "closed, so the other tab's upgrade is not blocked");
  assert.deepEqual(await store.listLights(), [LIGHT], "a fresh connection serves the next call");
  assert.equal(idb.conns.length, 2);
});
