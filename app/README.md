# Athena Home (app)

**Athena Home** is the one app for the devices of the home: the devices only offer an API, the app shows
everything. Today it is a web app (PWA) that controls the outdoor light over Bluetooth Low Energy. It is
published on GitHub Pages, works offline once opened, and needs no Wi-Fi on the light (gateways: see below).

**Supported** (the app needs Web Bluetooth):

- Chrome on Android; Chrome or Edge on Windows: works properly. Open the app there and install it.
- Other browsers (Samsung Internet, Firefox): no Web Bluetooth, the app does not work.
- iPhone and iPad: no browser there has Web Bluetooth, so the PWA cannot work. Using iOS? Really bad luck ;-)

**Use:**

- Add a light: the browser's Bluetooth chooser, then a one-time pairing. Light and phone each show
  a picture of red, green, blue and white stripes; if they look the same (the light's may be turned
  around), tap **Matches**. Hold the phone close to the light.
- Pairing works only for 5 minutes after the light is plugged in (3 tries), or after an admin presses
  **Open pairing** in the app on an admin phone (Settings → Phones) or on the light's web page (Admin
  area → Phones). If the app says "Pairing is closed", unplug the light and plug it back in once
  (not several times quickly: 5 quick power cycles are a factory reset), or use **Open pairing**.
- A new light is set up completely in the app: pair it (the first phone becomes the admin phone), then
  Settings → Wi-Fi.
- Afterwards the phone reconnects on its own and shows the same controls as the light's web page.
  The controls come from the light (`schema.json`) and are drawn by `ui.js`, which the light's own
  page uses as well. Light modes (Colour, Gradient, Rainbow, Christmas) are such controls: a control with
  `show` appears only while every field it lists has one of its values (e.g. Speed only in Gradient and Christmas).
  Colours are pills (ten colours in Colour mode, five gradients in Gradient mode); the last pill of each row,
  **Custom**, is a local view switch (never sent) that shows the colour wheel(s). It opens by itself when the light's
  colour matches no pill and closes when a pill is tapped. Gradient, Rainbow and Christmas have a **Spread / Fade**
  row: Spread draws the picture across the matrix, Fade turns the whole matrix into one colour that runs through
  the picture over time (Rainbow then gets its own speed slider). Over Bluetooth the compact `schema.get` reply
  must fit one 4 KB message (`test/ui.test.mjs` checks it), which is the limit for the size of `schema.json`.
- **Settings** below the controls come from the light as well (`settings_schema.json`, drawn by
  `OLUI.renderSettings`). Admin phones: Wi-Fi (status, Search, Connect, Forget Wi-Fi), Name (Rename),
  Phones (status, Open pairing, Forget all phones, Sign out as admin), Admin password, User password (set, remove), Matrix
  test, Diagnostics (Show diagnostics, Show log) and Reset (Reset accounts & settings). User phones:
  Become admin. **Sign out as admin** asks first ("Sign out as admin on this phone? You can become admin again with
  the admin password."), then the phone is stored as a user phone, the light screen reads "User · …" and the
  settings show only Become admin. Everything except the firmware update works in the app; the update stays on the
  light's web page. Shown only if the light lists `settings.schema` in `hello.ops`.
- **Gateways** ([BLE gateway](../devices/gateway/README.md)): where Bluetooth does not reach a paired light, the
  app reaches it through a gateway over the home Wi-Fi. To set one up: flash the gateway once over USB and plug it
  in; home → **Add a gateway**; set its Wi-Fi in its card (it opens by itself while the gateway has none); the light
  must be paired with this phone (next to the light) and on the same Wi-Fi. **Not possible through a gateway:**
  pairing a phone, and lights without Wi-Fi. A gateway is a route, not a light: it is kept in a list with
  **Forget**. Opening a light tries it directly, then each gateway in turn; a gateway that worked is tried first
  again for the rest of the page session. With gateways saved, a light
  whose advertisement does not come within 6 s is not tried directly; where the browser cannot watch advertisements
  at all (nothing known), it is tried directly for at most 8 s. If nothing works, the browser's Bluetooth chooser
  offers lights and gateways. Over a gateway everything works as directly (the light is shown "· via gateway"), also
  changing or forgetting the light's Wi-Fi (the reply comes first, then the link drops), except pairing: pair a
  phone next to the light first.
- **Gateway card**: tap a gateway on the home screen. It shows the gateway's Wi-Fi (state, network, address, the
  last failure), whether its setup window is open (and for how many minutes), and offers Search (networks seen by
  the gateway), a password field, **Save**, **Forget network** and **Forget gateway** (on this phone only). Save
  and Forget network work only in the gateway's setup window (no Wi-Fi saved yet, or the first 10 minutes after
  plugging it in) and with the phone near the gateway; after Save the card reads the gateway's state for up to
  30 s and shows connecting, connected (with its address) or the failure. The password is sealed for the gateway
  (`box`, see the [gateway README](../devices/gateway/README.md#wi-fi-from-the-app-box)) and never stored.

## Files

| Path                                | Contents                                                                   |
| ----------------------------------- | -------------------------------------------------------------------------- |
| `index.html`, `app.js`, `style.css` | App shell: views, pairing screen, light screen                             |
| `ui.js`                             | Shared renderer `OLUI` (classic script; also used by the light's web page) |
| `sw.js`                             | Service worker: precache, cache-first, "Update available"                  |
| `lib/ble.js`                        | The only Web Bluetooth code (thin)                                         |
| `lib/client.js`                     | Requests, responses, events over any packet transport                      |
| `lib/frame.js`                      | GATT fragmentation and reassembly                                          |
| `lib/proto.js`                      | Plain and sealed messages, session keys, counters                          |
| `lib/pairing.js`                    | OLP1 pairing (ECDH P-256, HKDF, HMAC, SHA-256 via Web Crypto)              |
| `lib/patterns.js`                   | Comparison pictures                                                        |
| `lib/route.js`                      | Direct or via a gateway: `gateway.hello`, `gateway.route`, page-session memory |
| `lib/gateway.js`                    | Gateway card: settings description, status text, Wi-Fi `box` (ECDH, HKDF, AES-GCM via Web Crypto), polling |
| `lib/store.js`                      | IndexedDB `lights` (key stored as a non-extractable CryptoKey); `gateways` `{ble_id, name}` (DB_VERSION 2) |
| `test/`                             | Node tests, test vectors (`vectors/pair-v1.json`, `vectors/gw-wifi-v1.json`) and their generators |

No dependencies, no build step.

## Publishing

The workflow `.github/workflows/pages.yml` tests and publishes the app on every push to `main`
that touches `app/`. **One-time manual step:** in the repository, *Settings → Pages → Source:
GitHub Actions*. Each deploy stamps `sw.js` with the commit, so open apps show "Update available".

## Local testing

```
node --test "app/test/*.test.mjs"
python -m http.server 8000 -d app
```

Open http://localhost:8000 in Chrome. `localhost` counts as a secure context, so Web Bluetooth and
the service worker work without HTTPS. The local `sw.js` keeps `VERSION = "dev"` and serves from its
cache: while editing, tick *DevTools → Application → Service workers → Update on reload*.

Test vectors: `node app/test/gen-vectors.mjs --write` regenerates `test/vectors/pair-v1.json`
from fixed inputs with `node:crypto` (independent of `lib/`). The firmware tests use the same file.
`node app/test/gen-gw-vectors.mjs --write` does the same for the gateway's Wi-Fi box (`test/vectors/gw-wifi-v1.json`).

## Protocol overview

**GATT.** Service `e42c0001-3a56-4cf2-afc4-d02c9b039f77`; RX `…0002…` (phone writes, with response),
TX `…0003…` (light notifies).

**Framing.** Each packet starts with a header byte: bit 7 FIRST, bit 6 LAST, bits 0–5 the fragment
index mod 64. The FIRST packet carries the total message length (2 bytes, big-endian) after the
header. Messages are 1–4096 bytes; any error drops the whole message. Packets are 20 bytes until the
light's `hello` reports its ATT MTU (`mtu`), then `mtu − 3` (at most 512).

**Messages.** First byte `0x01` = plain JSON, `0x02` = sealed:
`[0x02][counter u64 BE][AES-256-GCM ciphertext ‖ tag]`, nonce = 4 zero bytes ‖ counter,
AAD = the first 9 bytes. Requests `{"id","op","args"}`, responses `{"id","ok","data"|"error"}`,
events `{"ev":"state","values"}` and `{"ev":"settings","ids":[...]}`. Binary fields are base64url
without padding.

**Pairing (OLP1).** Fresh P-256 keys on both sides per run. The light commits to its key and nonce
(`pair.start`), then reveals the nonce (`pair.nonce`); the phone checks the commitment. Both derive
two pattern numbers A and B (0–34) from a hash of keys and nonces and show them as a picture
(A in the outer rows, B in the middle, each as mirrored stripes). On **Matches** the phone sends a
MAC over the transcript (`pair.confirm`); the light stores the phone and answers with its id, the
role (admin/user) and its own MAC. The phone keeps `K_phone` (from HKDF over the ECDH secret)
as a non-extractable key. A mismatch, **Does not match**, 120 s or a disconnect abort the run.

**Session.** `session.start{phone_id, n_p}` → `{n_d}`; both sides derive one AES key per direction
from `K_phone` and the two nonces. Counters start at 1 and must strictly increase. After that every
request except `hello` is sealed.

| Op                                             | Role         | Args → reply                                                                                                                           |
| ---------------------------------------------- | ------------ | -------------------------------------------------------------------------------------------------------------------------------------- |
| `hello`                                        | none (plain) | → `{proto, mtu, dev, pairing{open, runs_left, window_min}, ops}`; no `mtu` over a gateway link                                         |
| `schema.get`, `state.get`, `state.set{values}` | user         | light controls and values                                                                                                              |
| `auth.elevate`                                 | user         | `{password}` → `{role:"admin"}`; a wrong one counts toward the login block                                                             |
| `auth.drop`                                    | admin        | → `{role:"user", message}`; this phone becomes a user phone (saved); `last_admin` without an admin password while it is the only admin phone |
| `settings.schema`                              | user         | → the settings description (below)                                                                                                     |
| `pair.open`                                    | admin        | → `{open, runs_left, window_min, message}`                                                                                             |
| `phones.get`                                   | admin        | → `{text}`: number of phones and admin phones, pairing open or closed                                                                  |
| `phones.forget_all`                            | admin        | → `{message, forget:true}`; every phone is forgotten, this one too                                                                     |
| `wifi.get`                                     | admin        | → `{state, ssid, ip, rssi, text}`; state `connected`, `connecting`, `testing`, `none` or `hotspot`; `text` is a ready sentence         |
| `wifi.scan`                                    | admin        | → `{networks:[{ssid, rssi, secure}]}` (blocks a few seconds)                                                                           |
| `wifi.set`                                     | admin        | `{ssid, password}` → `{message}` at once; the result follows as a `settings` event                                                     |
| `wifi.forget`                                  | admin        | → `{message}`; the light runs on Bluetooth only                                                                                        |
| `auth.set_admin`                               | admin        | `{password}` → `{message}`; sets or changes the web admin password, web admin logins end                                               |
| `auth.user_get`                                | admin        | → `{text}`: whether a user password is set                                                                                             |
| `auth.set_user`                                | admin        | `{password}` → `{message}`; sets or changes the user password (must differ from the admin password), web user logins end               |
| `auth.clear_user`                              | admin        | → `{message}`; removes the user password, web user logins end                                                                          |
| `device.get`                                   | admin        | → `{text}`: name, host names and addresses                                                                                             |
| `name.set`                                     | admin        | `{name}` → `{message, restart:true, host, host_local}`; 1–32 bytes, no control characters; the light restarts after the answer         |
| `matrix.test`                                  | admin        | → `{message}`; red left, blue right for 10 s; `busy` ("A phone is pairing right now") while pairing pictures are shown               |
| `diag.get`                                     | admin        | → `{text}`: several lines (firmware, uptime, last restart, Wi-Fi, memory, NVS, Bluetooth)                                              |
| `diag.log`                                     | admin        | → `{text}`: the end of the RAM log (about 3 KB, from a line start, control characters except newlines replaced, valid UTF-8)           |
| `reset.accounts`                               | admin        | → `{message, restart:true, forget:true}`; erases passwords, phones, name, certificate and the saved light (Wi-Fi stays), then restarts |

Every op except `hello`, `session.start` and `pair.*` (without `pair.open`) is sealed; all ops added
for the settings are admin only. `wifi.set`, `wifi.forget`, `name.set` and `reset.accounts` answer
`busy` while a new firmware is not yet confirmed (nothing may restart it before HTTPS confirmed it).
While a restart is pending (after `name.set` or `reset.accounts`) every request answers `busy`.
`auth.set_user` and `auth.clear_user` answer `no_admin` ("Set the admin password first") without an
admin password. `auth.drop` answers `last_admin` ("Set an admin password first, so you can become admin again.")
when no admin password is set and this phone is the only admin phone. The log tail over Bluetooth is cut so the whole sealed answer fits into 4096 bytes;
the full 16 KB log stays on the web page (`/api/log`).

**Gateway and LAN link** (see the [BLE gateway](../devices/gateway/README.md)). The gateway has its own GATT service
`e42c0011-3a56-4cf2-afc4-d02c9b039f77` (RX `…0012…`, TX `…0013…`) with the same packet framing. Message kind
`0x10` + plain JSON is a gateway control message (`gateway.hello`, `gateway.route{dev}` → `{dev, name}`,
`gateway.wifi.scan`, `gateway.wifi.set{ssid, box}`, `gateway.wifi.forget`; see the gateway README), answered by the
gateway and never forwarded; kinds `0x01` and `0x02` go byte for byte to the routed light and back. Errors of the
gateway itself carry `source: "gateway"` in the app and have their own wording (e.g. `busy`: this gateway connection
is already routed; `timeout`: the gateway did not answer). Between gateway and light each message travels over TCP (port 4280, TXT `olp` of
the light's mDNS service) as `[len u16 BE][message]`, len 1–4096. Over a gateway the light's `hello` has no `mtu`
(the client keeps the gateway's packet size from `gateway.hello`), and `pair.start`, `pair.nonce`, `pair.confirm`
and `pair.cancel` answer `ble_only` ("Pairing works only over Bluetooth, next to the light"); `pair.open`,
`auth.elevate` and every sealed op work as over Bluetooth.

The event `{"ev":"settings","ids":[...]}` tells the app to read the info items with these ids again.
Ids: `wifi` (Wi-Fi connected, lost, test result, forgotten), `phones` (pairing opened, a phone paired,
a phone became admin, all phones forgotten) and `user_pw` (user password set or removed). The light's
web page gets the same ids as a Server-Sent Event `event: settings` with `data: {"ids":[...]}`.

**Settings description** (`settings_schema.json`, under 3.5 KB, so the `settings.schema` answer fits into
one 4096-byte message with its envelope):
`{"settings":1,"groups":[{id, label, role:"admin"|"user", items:[...]}]}`. A group shows only on phones
of exactly that role. Items:

- `{"type":"info", id, op}`: shows `data.text` of `op`; read again on a `settings` event naming `id`.
- `{"type":"action", id, op, label, confirm?}`: a button, `confirm` asks first; shows `data.message`.
- `{"type":"form", id, op, submit, confirm?, inputs:[{name, label, kind, scan?, optional?, repeat?}]}`: sends
  `{name: value}` as args and shows `data.message`; `confirm` asks first. `kind` is `text`, `password` or `network` (a text
  field plus **Search**, which calls the `scan` op and offers the networks found). Empty inputs are
  refused unless `optional`. `repeat: true` adds a second field that must match; it is never sent.
  Password fields are cleared after sending.

Replies of actions and forms: `data.message` shows below the item; `data.text` (e.g. diagnostics, log)
shows in a `<pre class="log">`, always as plain text. A reply with `role` changes the phone's stored
role. A reply with `forget: true` calls `onForget(data)`: the app removes the light from its list and
goes home with the message (it wins over `restart`). Otherwise a reply with `restart: true` calls
`onRestart(data)`: the app waits, reconnects and shows the light's name from `hello` (a rename shows
the new name). Unknown item types are skipped, malformed ones reject the description.
