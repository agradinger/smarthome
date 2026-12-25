// Service worker: precaches the whole app, serves it cache-first, offers updates.
// CI replaces VERSION with the commit, so every deploy is a new cache and a new worker.
const VERSION = "dev";
// prefix of this app's caches: the github.io origin is shared with the owner's other Pages sites
const PREFIX = "outdoor-light-app-";
const CACHE = PREFIX + VERSION;
const FILES = [
  "./",
  "./index.html",
  "./app.js",
  "./ui.js",
  "./style.css",
  "./manifest.webmanifest",
  "./icons/icon-192.png",
  "./icons/icon-512.png",
  "./lib/ble.js",
  "./lib/bytes.js",
  "./lib/client.js",
  "./lib/frame.js",
  "./lib/pairing.js",
  "./lib/patterns.js",
  "./lib/proto.js",
  "./lib/gateway.js",
  "./lib/route.js",
  "./lib/store.js",
];

self.addEventListener("install", (event) => {
  // no skipWaiting here: the page shows "Update available" and the user decides
  event.waitUntil(caches.open(CACHE).then((c) => c.addAll(FILES.map((f) => new Request(f, { cache: "reload" })))));
});

self.addEventListener("activate", (event) => {
  event.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys.filter((k) => k.startsWith(PREFIX) && k !== CACHE).map((k) => caches.delete(k))))
      .then(() => self.clients.claim()),
  );
});

self.addEventListener("message", (event) => {
  if (event.data && event.data.type === "skip-waiting") self.skipWaiting();
});

self.addEventListener("fetch", (event) => {
  const req = event.request;
  if (req.method !== "GET" || new URL(req.url).origin !== self.location.origin) return;
  event.respondWith(
    caches.open(CACHE).then(async (c) => {
      const hit = await c.match(req, { ignoreSearch: true });
      return hit || fetch(req);
    }),
  );
});
