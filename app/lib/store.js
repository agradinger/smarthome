// IndexedDB store of paired lights:
//   { dev_id, name, ble_id, phone_id, key: CryptoKey (HKDF, non-extractable), role }
// The CryptoKey is stored as is (structured clone); its bytes never leave Web Crypto.
// And of BLE gateways (DB_VERSION 2): { ble_id, name }. A gateway holds no keys, it is only a route to a light.

const DB_NAME = "outdoor-light-app";
const DB_VERSION = 2;
const STORE = "lights";
const GATEWAYS = "gateways";

let dbPromise = null;

function open() {
  if (!dbPromise) {
    dbPromise = new Promise((resolve, reject) => {
      const req = indexedDB.open(DB_NAME, DB_VERSION);
      // version 1 had only "lights": an upgrade adds "gateways" and keeps the lights
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(STORE)) db.createObjectStore(STORE, { keyPath: "dev_id" });
        if (!db.objectStoreNames.contains(GATEWAYS)) db.createObjectStore(GATEWAYS, { keyPath: "ble_id" });
      };
      req.onsuccess = () => {
        const db = req.result;
        // a newer app version in another tab wants to upgrade: let it, and open again on the next call
        db.onversionchange = () => {
          db.close();
          dbPromise = null;
        };
        resolve(db);
      };
      req.onerror = () => {
        dbPromise = null;
        reject(req.error);
      };
    });
  }
  return dbPromise;
}

async function run(mode, fn, store = STORE) {
  const db = await open();
  return new Promise((resolve, reject) => {
    const tx = db.transaction(store, mode);
    const req = fn(tx.objectStore(store));
    tx.oncomplete = () => resolve(req.result);
    tx.onerror = () => reject(tx.error);
    tx.onabort = () => reject(tx.error);
  });
}

export const listLights = () => run("readonly", (s) => s.getAll());
export const getLight = (devId) => run("readonly", (s) => s.get(devId));
export const deleteLight = (devId) => run("readwrite", (s) => s.delete(devId));

export function putLight(light) {
  for (const k of ["dev_id", "name", "phone_id", "role"]) {
    if (typeof light[k] !== "string" || !light[k]) throw new TypeError("light." + k + " missing");
  }
  if (!light.key || light.key.extractable !== false) throw new TypeError("light.key must be a non-extractable CryptoKey");
  return run("readwrite", (s) => s.put(light));
}

export const listGateways = () => run("readonly", (s) => s.getAll(), GATEWAYS);
export const deleteGateway = (bleId) => run("readwrite", (s) => s.delete(bleId), GATEWAYS);

export function putGateway(gateway) {
  for (const k of ["ble_id", "name"]) {
    if (typeof gateway[k] !== "string" || !gateway[k]) throw new TypeError("gateway." + k + " missing");
  }
  return run("readwrite", (s) => s.put({ ble_id: gateway.ble_id, name: gateway.name }), GATEWAYS);
}
