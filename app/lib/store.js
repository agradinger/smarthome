// IndexedDB store of paired lights:
//   { dev_id, name, ble_id, phone_id, key: CryptoKey (HKDF, non-extractable), role }
// The CryptoKey is stored as is (structured clone); its bytes never leave Web Crypto.

const DB_NAME = "outdoor-light-app";
const DB_VERSION = 1;
const STORE = "lights";

let dbPromise = null;

function open() {
  if (!dbPromise) {
    dbPromise = new Promise((resolve, reject) => {
      const req = indexedDB.open(DB_NAME, DB_VERSION);
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(STORE)) db.createObjectStore(STORE, { keyPath: "dev_id" });
      };
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => {
        dbPromise = null;
        reject(req.error);
      };
    });
  }
  return dbPromise;
}

async function run(mode, fn) {
  const db = await open();
  return new Promise((resolve, reject) => {
    const tx = db.transaction(STORE, mode);
    const req = fn(tx.objectStore(STORE));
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
