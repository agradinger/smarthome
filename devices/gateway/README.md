# BLE Gateway

A small ESP32-S3 on USB power that lets Athena Home reach a paired light where Bluetooth does not reach it
(e.g. two walls between the office and the outdoor light). The phone talks Bluetooth to the gateway, the gateway talks
to the light over the home Wi-Fi:

```
phone ──BLE── gateway ──Wi-Fi (TCP 4280)── light
```

The gateway **holds no keys of the light**. It forwards the light's OLP1 messages byte for byte and never parses them: it
**sees only sealed frames plus the plain hello/session.start metadata** (the light's id, name, firmware and op
list; the phone id and the session nonces). It cannot read, change or replay a sealed message (the light checks the
tag and the counter), and pairing over the gateway is impossible: the light answers every pairing step that comes
over Wi-Fi with `ble_only`. Pair a phone once next to the light, then use it through the gateway.

**Status:** built, not yet tested on hardware. The light's side is its LAN link (see the light's
[firmware README](../outdoor-light/firmware/README.md#gateway-link-lan)); the gateway firmware is in
[`firmware/`](firmware/), the app support in [`app/`](../../app/README.md).

## Set up a gateway

1. **Flash it once over USB** (see "Build and flash"), then plug it into any USB power supply where both the phone's
   Bluetooth and the home Wi-Fi reach it.
2. In the app: home → **Add a gateway** → pick "Athena Gateway XXXX". Hold the phone close to the gateway.
3. The gateway's card opens by itself while it has no Wi-Fi: pick your home network (**Search**), enter the password,
   **Save**. After a few seconds the card says "connected".
4. The light must be **paired with this phone** (do that next to the light) and **on the same Wi-Fi** (light:
   Settings → Wi-Fi).
5. Open the light as always. If Bluetooth does not reach it, the app tries each saved gateway; the light then shows
   "· via gateway".

**What does not work through a gateway:**

- **Pairing a phone.** Pair next to the light (the app says "Pairing works only over Bluetooth, next to the light").
- **Lights without Wi-Fi** (Bluetooth only, or still in the setup hotspot): the app says the gateway could not find
  the light.
- **Changing the gateway's Wi-Fi from far away or later:** only near the gateway, and only while no Wi-Fi is saved or
  within 10 minutes after plugging it in (see "Setup window").

## Hardware

- ESP32-S3-WROOM-1 board with USB (4 MB flash used, no PSRAM needed), on any USB power supply.
- Place it where both the phone (Bluetooth) and the home Wi-Fi reach it.

## Build and flash

ESP-IDF v6.0.1, flashed over USB (no OTA: the gateway stays reachable by USB, updates are flashed the same way).
One factory app (partition table "single factory app, large"), 4 MB flash.

```powershell
. 'C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1'
cd C:\workspace\smarthome\devices\gateway\firmware
idf.py set-target esp32s3   # first time only
idf.py build
idf.py -p COMx flash monitor
```

## Wi-Fi

The Wi-Fi is set **in the app** over Bluetooth (home → tap the gateway, see "Wi-Fi from the app" below), or as a
fallback over USB. With a saved network the gateway reconnects forever: first after 2 s, doubling up to 60 s. The
network is kept in NVS (namespace `gateway`) **in plain text**, as on the light: whoever has the board in hand can read
it out over USB.

### Setup window

Setting or forgetting the Wi-Fi from the app is allowed only while

- **no Wi-Fi is saved**, or
- **within 10 minutes after a power-on** (unplug the gateway and plug it in again; the reset button and the USB
  reset count too, see "Physical access"),

and in both cases only with the phone near the gateway: Bluetooth RSSI at least **-75 dBm** on that connection (an
unknown RSSI counts as too far). Otherwise the gateway answers `locked` ("Unplug the gateway, plug it in again, then
change Wi-Fi within 10 minutes.") or `too_far` ("Hold the phone closer to the gateway."). Scanning is always allowed.

### Physical access

Whoever can touch the gateway can open the setup window: besides unplugging it, **the reset button and the USB
auto-reset (flashing, opening `idf.py monitor`) count as a power-on on this devkit**, so they reopen the 10 minutes
too. The window and the RSSI check keep out someone who is only nearby with a phone, not someone with the board in
hand (who can also read the saved Wi-Fi over USB). Put the gateway where strangers cannot reach it.

### USB console (fallback)

In `idf.py -p COMx monitor` (an `esp_console` prompt `gateway>`, UART0 at 115200 baud):

- `wifi_set <ssid> [password]` saves the network in NVS and connects. Without a password the network is open. An SSID
  or password with spaces goes in double quotes: `wifi_set "My Wi-Fi" "my password"`.
- `wifi_status` shows the state (`connected`, `connecting` or `none`), the SSID, the IP and the signal.
- `wifi_forget` disconnects and erases the saved network.

The console needs no setup window (USB means the board is in hand). The password is never logged and never printed
back; the console keeps **no history** (every line may hold a password, also a mistyped command) and wipes each line
after it ran. Logs go to UART0 only (no mirror on the native USB port).

## Bluetooth (GATT)

- Service `e42c0011-3a56-4cf2-afc4-d02c9b039f77`; RX `…0012…` (the phone writes, with or without response), TX
  `…0013…` (the gateway notifies).
- The packet framing is the light's (`lamp_ble_frame.h`, `app/lib/frame.js`): header byte FIRST/LAST/index, the
  total length in the FIRST packet, messages of 1–4096 bytes, any error drops the whole message.
- Advertising carries the service UUID; the scan response carries the name `Athena Gateway XXXX` (XXXX: the last two
  bytes of the Bluetooth address, hex).
- At most 2 phones at a time, preferred ATT MTU 517, transmit power +20 dBm, no Bluetooth bonding.

## Messages

The first byte of a message is its kind:

- `0x10` **gateway control**: `[0x10][JSON]`, requests `{id, op, args}` and responses `{id, ok, data|error}` as in
  OLP1. The gateway answers them itself and never forwards them.
- `0x01` (plain) and `0x02` (sealed): forwarded byte for byte to the routed light; every `0x01` and `0x02` message
  from the light comes back byte for byte, any other kind from the light is dropped (a light can never pose as the
  gateway). Without a route they are dropped.
- Any other kind from the phone is dropped.

### Control ops

| Op             | Args → reply                                                                                       |
| -------------- | -------------------------------------------------------------------------------------------------- |
| `gateway.hello` | → `{proto:1, mtu, name, fw, wifi, ssid?, ip?, wifi_error?, pk, setup_open, setup_min_left}`; `mtu` is the ATT MTU of this connection (packets: `mtu − 3`); `wifi` is `connected`, `connecting` or `none`; `ssid` while a network is saved, `ip` while connected; `wifi_error` (`auth`, `no_ap` or `failed`) while connecting after a failed try; `pk` the gateway's public key of this connection (below); `setup_open` whether set and forget are allowed now (without the RSSI check), `setup_min_left` the whole minutes left of the power-on window (0 when closed) |
| `gateway.route` | `{dev}` → `{dev, name}`: connects this Bluetooth connection to the light with id `dev` (`hello.dev.id`); answered once TCP is up |
| `gateway.wifi.scan` | → `{networks:[{ssid, rssi, secure}]}`: strongest first, each SSID once (its strongest), only valid UTF-8 names, at most 20 and within about 3.5 KB of JSON; blocks a few seconds; always allowed |
| `gateway.wifi.set` | `{ssid, box}` → `{message}`: setup window and RSSI as above; the reply comes first, then the gateway leaves the old network and connects in the background (the app reads `gateway.hello` again for the result) |
| `gateway.wifi.forget` | → `{message}`: setup window and RSSI as above; disconnects and erases the saved network |

Wording of the errors the app shows is in `app/app.js` (`GATEWAY_MESSAGES`).

`gateway.route`: the gateway looks up `_outdoor-light._tcp` by mDNS for at most 3 s and stops as soon as a service with
TXT `id` = `dev` is seen; it reads the LAN port from TXT `olp` and connects over TCP within at most 3 s. One route per
Bluetooth connection; it lasts until either side ends.

| Error         | When                                                                    |
| ------------- | ----------------------------------------------------------------------- |
| `no_wifi`     | the gateway has no Wi-Fi connection                                      |
| `not_found`   | no light with this id answered mDNS within 3 s                          |
| `light_old`   | the light was found but has no TXT `olp` (firmware without a LAN link)  |
| `unreachable` | the TCP connection to the light failed or took longer than 3 s          |
| `busy`        | this Bluetooth connection already has a route; a scan is not possible right now |
| `locked`      | `gateway.wifi.set` or `.forget` outside the setup window                 |
| `too_far`     | `gateway.wifi.set` or `.forget` with an RSSI below -75 dBm (or unknown)  |
| `bad_request` | `dev` missing or not a string, an unknown op, a box that does not open, an SSID outside 1–32 bytes or a password not 0 or 8–63 characters (or 64 hex digits) |

### Wi-Fi from the app (`box`)

Bluetooth here has no link encryption, so the password travels sealed:

1. Per Bluetooth connection the gateway makes an ephemeral P-256 key pair (on the first `gateway.hello`) and sends
   its public key as `pk` (uncompressed point, 65 bytes, base64url). It is destroyed when the connection ends.
2. The app makes its own ephemeral P-256 key pair, computes the ECDH secret Z (32 bytes, x-coordinate) and
   K = HKDF-SHA256(IKM = Z, salt = `pk` ‖ `pk_app`, info = `athena-gw-wifi-v1`), 32 bytes, an AES-256-GCM key.
3. `box` = `{pk_app, iv, ct}` (base64url without padding): `pk_app` the app's public key (65 bytes), `iv` 12 random
   bytes, `ct` = AES-256-GCM(K, iv, AAD = the SSID as UTF-8, plaintext = JSON `{"ssid","pass"}`) with the 16-byte tag
   appended. The SSID inside must equal `args.ssid`.
4. The gateway wipes Z, K and the plaintext right after use.

This protects the password against **passive** sniffing. It does not authenticate the gateway: someone who can
**actively** impersonate the gateway next to the phone could receive the password. The setup window (a power-on
less than 10 minutes ago, or no Wi-Fi saved) and the RSSI check keep that chance small; set the Wi-Fi next to the
gateway right after plugging it in. Test vectors: `app/test/vectors/gw-wifi-v1.json`.

### Forwarding

- Each forwarded message becomes one LAN frame `[len u16 BE][message]` to the light, each LAN frame from the light one
  Bluetooth message to the phone; the order is kept in both directions.
- If the TCP connection ends, the gateway ends that Bluetooth connection (the app connects again).
- If the Bluetooth connection ends, the gateway closes its TCP connection; the light then wipes the session.
- The gateway never logs message contents, only sizes and errors.
- RAM: the free heap and the stack high-water marks of its tasks are logged once after the start and once after the
  first route closed.

## App

The app treats the gateway as a route, not as a light: Add a light pairs directly over
Bluetooth as before; a light is then opened either directly or "via gateway" (the app chooses the gateway in the
browser's Bluetooth chooser and sends `gateway.hello` and `gateway.route`). Tapping a gateway on the home screen opens
its card (Wi-Fi state, setup window, scan, password, Save, Forget network, Forget gateway). See
[`app/`](../../app/README.md).

## Tests

`firmware\test_apps\host\build.bat` builds the pure part (`firmware/components/gw_core`: setup window and RSSI gate,
UTF-8 check, base64url, scan list) with MSVC and runs its tests.
