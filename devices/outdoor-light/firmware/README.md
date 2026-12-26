# Outdoor Light – Firmware

Own firmware for the XIAO ESP32-S3 (ESP-IDF v6.0). After every power-on the light is on, always with the
last brightness, colour and mode set (at least 5 % brightness). Without a saved light: white, brightness 60 %.
It is saved 3 s after the last change; on/off is not saved. A change in the last 3 s before
a power cut is lost; restarts triggered from the website save it first.
The current is limited to 10 A in the firmware (estimated, all channels scaled equally).

## Build

```powershell
. 'C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1'
cd C:\workspace\smarthome\devices\outdoor-light\firmware
idf.py set-target esp32s3   # first time only
idf.py build
```

Settings (GPIO, LED count, colour order, current limit, times, matrix, PBKDF2, pairing window, pairing runs, pairing
RSSI): `idf.py menuconfig` → "Outdoor Light".

Generated, do not edit by hand: `build/`, `managed_components/`, `sdkconfig`, `sdkconfig.old`, `dependencies.lock`,
`test_apps/host/build/`. The icons are made by `python tools/make_icons.py` (standard library only).

## Tests

- **Host tests** (logic in `components/lamp_core` and `shared/components/olp_frame`, without a device, MSVC):
  `test_apps\host\build.bat` – builds all `components/lamp_core/*.c`, all `shared/components/olp_frame/*.c` and all
  `test_apps/lamp_core/main/test_*.c`, exit code 0 = all green. Among them:
  BLE framing, LAN framing (`test_lan_frame.c`: round trip in any chunks, length 0 and 4097, two messages in one
  chunk, a split header, end of stream mid-message, reset), pairing gate (window, runs, proximity, roles), phone table, op table and replay counter, the log tail of
  `diag.log` (`test_log_tail.c`: line start, plain text, valid UTF-8, size budget), the comparison
  pictures (`test_pair_matrix.c`), the light modes and their frame current (`test_light_fx.c`) and the OLP1 byte layouts against the app's vectors `app/test/vectors/pair-v1.json`
  (`test_olp1.c`: commitment, SAS, transcript, keys, MACs, session keys, both sealed frames, b64url).
- `test_apps/lamp_core`: the same tests on a device (build, flash, result on the console).
- `test_apps/lamp_crypto`: PBKDF2 (RFC 7914 vectors, timing), SHA-256, certificate, ECDH (NIST vectors and the app's
  keys), HKDF, HMAC, AES-GCM, the full OLP1 chain and tampered frames. Writes no NVS.
  **Build only** for the built-in light: its partition table differs, flashing it onto the light could damage the
  settings. Run it only on a spare XIAO.
- The app's own tests: `node --test "app/test/*.test.mjs"` in the repo root (pairing against the same vectors).
- **LAN link on the running light** (standard library only): `python tools/lan_probe.py <host>` checks that `hello`
  has `proto` 1 and no `mtu`, that `pair.start` answers `ble_only`, that a length of 0 closes the connection, that a
  third connection is not served while 2 are open, and that a link without an authenticated session closes after
  about 10 s. Exit code 0 = all passed.

## Flashing (first time only, afterwards by update)

Once the light is built into its housing there is no USB and no serial console any more: updates only by web
update (OTA), recovery only by the automatic rollback, logs only in the app or the admin area ("Diagnostics").


1. **Disconnect the power supply** (pull the mains plug). Never USB to a PC while the power supply is on.
2. XIAO over USB-C to the PC, then `idf.py -p COMx flash monitor` (COMx: port as shown in Device Manager).
   No `erase-flash`: Wi-Fi, passwords and name are kept that way.

## First setup

The light is set up with the app over Bluetooth (Chrome on Android, see [`app/`](../../../app/README.md)).

1. Plug the light in. Without a saved Wi-Fi it runs on **Bluetooth only**: no hotspot, the status LED is on with a
   short dark gap every 3 s.
2. Within 5 minutes open the app, tap **Add a light** and pair (compare the picture). The first phone of a light
   without an admin password and without an admin phone becomes the **admin phone**.
3. In the app: Settings → **Wi-Fi** → **Search**, pick your network (or type the name of a hidden one), enter the
   password, tap **Connect**. The light tests the connection and saves it only if it works; it does not restart.
   The status then reads "Connected to <network> (<IP>)".
4. Settings → **Admin password**: the password for the light's web page. Alternatively set it on the web page
   itself, only while none exists and only within the first **30 minutes** after power-on. After that the page shows
   "Time window expired – unplug the light briefly and plug it back in".
5. On your home Wi-Fi open **https://outdoor-light-xxxx** (or https://IP). If your router does not resolve device names,
   use https://outdoor-light-xxxx.local. The first time, the browser warns about
   the certificate – normal, the light creates it itself: "Advanced" → "Proceed to …".

**Emergency path, only if no Wi-Fi is saved and Bluetooth does not start** (the light is built in without USB): the
light opens the open hotspot **Outdoor-Light-XXXX** (at most 15 minutes). If Bluetooth starts but is not up 60 s
later, the light restarts once by itself into this hotspot; the next power-on tries Bluetooth again. Connect with
the phone, the setup page opens (otherwise http://192.168.4.1). Tap your Wi-Fi network (or type the name of a hidden
one), enter the password, tap "Connect". The light tests the connection, saves it only if it works, and restarts
15 s later.

**Saved Wi-Fi out of reach** (router off, light taken elsewhere): the light keeps working over Bluetooth. It retries
after 2 s, doubling up to 60 s, for 10 minutes after the start or after the Wi-Fi was lost, then every 5 minutes. The
status LED blinks fast only in the first 2 minutes of that (and while a connection test runs), then stays on with a
short dark gap every 3 s.

**Status LED** (on the board): steady = all fine; steady with a short dark gap every 3 s = Bluetooth only; fast
blink = testing a Wi-Fi, or searching for the saved one (first 2 minutes); slow blink = hotspot waiting for setup;
double flash every 2 s = Wi-Fi ok but the web page is not running; short flash every 5 s = hotspot timed out, unplug
the light and plug it in again.

## Use, name and roles

- There are no user names, only two passwords (any length from 1 to 128 characters, no further rules):
  - **Admin password**: everything (name, passwords, update, Wi-Fi, reset, matrix test).
  - **User password** (optional, set by the admin): light only. Must differ from the admin password.
- A login stays valid for 30 days, also across a power cut (the clock comes via SNTP from pool.ntp.org or the
  router). **If the light never gets the time** (no internet, router without NTP), logins do not expire;
  logging out or a password change still ends them.
  A password change logs out all devices of that role. From the 5th failed attempt the login is blocked for 60 s,
  then twice as long each time, at most 15 minutes. The block survives a restart (the countdown
  starts again).
- Name: app (admin phone) Settings → "Name", or Admin area → "Light name". It sets the address
  (`Front Door` → https://front-door); the light restarts and creates a new certificate (confirm the warning once).
- If the light gets a different IP while running, the certificate matches the IP again only after the next power-on
  (then confirm the warning once). `https://<name>` and `https://<name>.local` work throughout. Tip: give the light
  a fixed IP in the router.
- Only **https://<name>** (the exact DHCP name), **https://<name>.local** or the **IP** are accepted. Longer router
  names such as `<name>.fritz.box` are rejected (DNS rebinding). http:// redirects to https://.
- After a rename the router may need a moment to learn the new name; `.local` or the IP work right away.
- The light's page shows live changes (Server-Sent Events, at most 2 open pages; others poll every 5 s).

## Bluetooth app and phones

The app in [`app/`](../../../app/README.md) (on GitHub Pages) controls the light over Bluetooth LE, also without Wi-Fi.

- **Pairing**: the light accepts new phones only for **5 minutes after plugging it in** (a restart or crash does not
  count) or after an admin pressed **Open pairing** (app on an admin phone: Settings → "Phones"; web page: Admin area →
  "Phones").
  Within such a window there are **3 tries**. Hold the phone **close to the light** (signal at least -75 dBm,
  otherwise "too far").
  Light and phone show a picture of red, green, blue and white stripes: compare them and tap **Matches** if they
  look the same, otherwise **Does not match**. Each try ends after 2 minutes at the latest.
  If pairing is closed: unplug the light and plug it back in once (not several times quickly: 5 quick power
  cycles are a factory reset) or press **Open pairing**.
- **Phones and roles**: at most 8 phones. The first phone becomes an **admin phone** if the light has neither an
  admin password nor an admin phone yet; every other phone is a **user phone** (light only). A user phone becomes an
  admin phone with the admin password (app: Settings → "Become admin"; a wrong one counts toward the login block like
  a wrong login). An admin phone can give up its admin role (app: Settings → Phones → **Sign out as admin**): it is
  saved as a user phone and its very next request is a user request. Refused ("Set an admin password first, so you
  can become admin again.") while no admin password is set and this is the only admin phone.
- **Settings in the app**: everything except the firmware update works in the app. An admin phone sees **Wi-Fi**
  (status, Search, Connect, Forget Wi-Fi), **Name** (name, host names and addresses; Rename), **Phones** (number of
  phones and admin phones, pairing state, Open pairing, Forget all phones, Sign out as admin), **Admin password** (set or change it,
  without the 30-minute window; web logins as admin end), **User password** (whether one is set; set, change or
  remove it), **Matrix test**, **Diagnostics** (Show diagnostics, Show log) and **Reset** (Reset accounts &
  settings). A user phone sees only **Become admin**.
  Wi-Fi changes take effect without a restart. Rename and Reset restart the light after the answer. After a rename
  the app waits, connects again and shows the new name. After Reset the app forgets the light: unplug it, plug it in
  again and pair again (see "Reset"). While a new firmware is not yet confirmed (see Rollback)
  the light refuses Wi-Fi changes, Rename and Reset ("busy"), so nothing restarts an unconfirmed image. The user
  password needs an admin password first ("Set the admin password first").
  **Forget all phones** forgets this phone too: the app removes the light from its list. Without an admin password
  there is then no admin until the next pairing (the first phone paired again becomes the admin phone).
  The firmware update stays on the web page (Admin area → "Firmware update").
- Admin area → "Phones" on the web page offers the same: number of phones, **Open pairing** (5 min), **Forget all
  phones**. Forgotten phones must pair again. "Reset accounts & settings" and the factory reset forget all phones as
  well.
- If pairing seems to fail right at the end (Bluetooth dropped just as the light confirmed), the light may have kept
  a half-paired phone the app does not know. "Forget all phones" (app on an admin phone, or the web page) clears it.
- Every message after pairing is encrypted and protected against replay (OLP1, see `components/lamp_core/include/lamp_olp1.h`).
  Settings in menuconfig: pairing window, runs per window, minimum RSSI (-100 switches the proximity check off).

## Gateway link (LAN)

Where Bluetooth does not reach the light, the app can use it through a [BLE gateway](../../gateway/README.md): the
gateway forwards the app's messages over the home Wi-Fi to the light's LAN link. The gateway holds no keys; the light
treats a gateway link like a Bluetooth connection, with the rules below.

To use it, the light needs nothing but the **same Wi-Fi as the gateway** (Settings → Wi-Fi in the app) and a phone
paired with it next to the light. Setting up the gateway itself: see its README. A light without Wi-Fi (Bluetooth only
or in the setup hotspot) cannot be reached through a gateway, and a new phone cannot be paired through one.

- **Port and framing:** TCP port **4280**. Each message is `[len u16 big-endian][message]` with len 1–4096; the
  message is exactly an OLP1 message as over Bluetooth (`0x01` plain or `0x02` sealed), with no extra header. A length
  of 0 or above 4096, or the end of the stream in the middle of a message, closes the connection.
- **When:** only in station mode (saved Wi-Fi), and only after HTTPS runs; never in the setup hotspot. The LAN link
  never delays HTTPS, so an update is still confirmed by HTTPS alone (see Rollback). Until HTTPS runs (also in
  Bluetooth-only mode) the LAN link takes no memory.
- **Links:** at most 2 at a time; while 2 are open the light accepts no further connection (it waits unanswered).
- **Authenticated:** a link is authenticated while it has a session whose phone sent a sealed request that passed
  the tag, counter and phone checks (`session.start` alone does not count: a phone id is no secret). A link that is
  not authenticated for 10 s is closed: 10 s after it was accepted, or 10 s after its session ended (e.g. the phone
  was forgotten).
- **Connection:** TCP_NODELAY, keepalive after 30 s idle (every 10 s, 3 probes). A link that is not authenticated
  must take every answer at once, otherwise it is closed; an authenticated link gets at most 1 s per message, otherwise
  it is closed. So only a paired phone can make the light wait, once per session.
- **Queue:** each link has at most 2 messages waiting for the light (counted per link slot, also for messages of a
  link that already closed), so Bluetooth always keeps its own 6 places; a further one is dropped and answered with a
  plain `busy` (without id), as over Bluetooth when the light is busy. A dropped message is logged once per `busy`.
- **Sessions:** a session belongs to its link (link, connection, generation): it ends and its keys are wiped when the
  link closes, counters are per session, and a late answer never reaches a later link. The light keeps at most 4
  sessions (2 Bluetooth, 2 gateway links).
- **hello** over a gateway link has no `mtu` (the gateway has its own packet size).
- **Pairing only over Bluetooth:** `pair.start`, `pair.nonce`, `pair.confirm` and `pair.cancel` over a gateway link
  answer `ble_only` ("Pairing works only over Bluetooth, next to the light"); the RSSI check needs the phone at the
  light. `pair.open` (admin), `auth.elevate` and every other sealed op work over a gateway link with the same roles as
  over Bluetooth.
- **Not affected:** boot modes, the hotspot, the 60 s Bluetooth check, the OTA confirmation and the "busy" rules of an
  unconfirmed update stay as they are; a gateway link does not count as a Bluetooth request.
- **mDNS:** the service `_outdoor-light._tcp` carries TXT `olp=4280`; a light without it has no LAN link. The TXT is
  published as soon as the light has an IP, a few seconds before the port listens: a gateway may get `unreachable`
  for a few seconds after the light starts.
- **Sockets:** HTTPS 8 (6 connections, listener, control), redirect 5, LAN 3 (listener, 2 links) = 16 of 20
  (`CONFIG_LWIP_MAX_SOCKETS`); mDNS and SNTP use none.
- Check from a PC on the same network: `python tools/lan_probe.py <host>` (see Tests).

## Matrix

Menuconfig: `OUTDOOR_LIGHT_MATRIX_WIDTH`/`HEIGHT` (32 × 8), `OUTDOOR_LIGHT_MATRIX_VERTICAL` (data line runs by columns),
`OUTDOOR_LIGHT_MATRIX_SERPENTINE` (every second column/row reversed). Check: app (admin phone) Settings → "Matrix test", or Admin area →
"Matrix test" on the web page, shows red on the left and blue on the right for 10 s. Not possible while pairing
pictures are shown ("A phone is pairing right now").

## Light modes

The app and the web page offer four modes (pills on top):

- **Colour**: one colour on every LED. Pills: Warm white, Cozy, Red, Orange, Yellow, Green, Turquoise, Blue, Purple,
  Pink; each switches back to this mode. The last pill, **Custom**, opens the colour wheel (it is only a view switch,
  never sent to the light); it opens by itself when the colour matches no pill (after a wheel change or on loading)
  and closes when a pill is tapped. The white slider adds white.
- **Gradient**: colour A on the left (column 0, the red side of the matrix test) runs linearly to colour B on the
  right, along the 32 columns; the white slider adds the same white everywhere. Pills: Sunset, Ocean, Forest, Candy,
  Fire (both colours at once); **Custom** shows both wheels (A, and B "Gradient end"). It moves with the speed
  slider as a wave A → B → A over 62 columns (0 % stands still and shows the plain A → B picture).
- **Rainbow**: red, yellow, green, cyan, blue, magenta across the width, static (no wheel, no white slider).
- **Christmas**: bands of red, gold, green, gold (no white channel, so the colours stay clear behind the diffuser),
  each colour held for about 3 columns with a short blend, one cycle per 16 columns, scrolling; the speed slider sets
  the rate (full speed: about 8 columns per second, 0 % stands still).

**Spread / Fade** (pills under the modes, for Gradient, Rainbow and Christmas): **Spread** shows the picture across
the columns (as above). **Fade** shows the whole matrix in one colour that runs through the same picture over time,
so the change is visible from far away: Gradient A → B → A, Rainbow through all hues, Christmas red → gold → green →
gold. At 50 % speed one cycle takes about 15 s (Gradient), 8 s (Rainbow) and 4 s (Christmas; lower the speed for a
calmer change); 0 % stands still. Rainbow gets its speed slider only in Fade; in Spread it stays static.

Moving pictures are drawn at 25 frames per second on core 1.

The mode is saved like the colour (3 s after the last change, never per frame) and restored after a power cut; the
state (app, web page) carries `mode` (0 colour, 1 gradient, 2 rainbow, 3 christmas), `r2`/`g2`/`b2` (colour B),
`speed` (0..255) and `fade` (0 spread, 1 fade). The current limit covers every frame. Pairing pictures and the
matrix test replace any mode while they run; the mode comes back afterwards. A light saved before the modes comes
back in mode Colour, one saved before Spread / Fade comes back in Spread.
**Rollback note:** the saved light now has 11 bytes. If an update is rolled back (see "Rollback"), the older firmware
cannot read it (it expects another length) and starts with the default light (white, 60 %) until the light is set
again.

## Reset

- **Accounts & settings** (app on an admin phone: Settings → Reset; or Admin area on the web page): erases passwords,
  logins, paired phones, name, certificate and the saved light. Wi-Fi stays. The light restarts; the app removes it
  from its list. Afterwards **unplug the light and plug it in again** (that opens the pairing window), then pair a
  phone (the first one becomes the admin phone), or set an admin password on the web page within the first 30
  minutes. The app refuses it while a new firmware is not yet confirmed.
- **Reset Wi-Fi** (Admin area): erases the Wi-Fi and restarts; the light then runs on Bluetooth only, set a new Wi-Fi
  in the app. An admin phone can do the same without a restart: Settings → Wi-Fi → **Forget Wi-Fi**.
- **Factory reset without the website**: plug in, unplug again within 5 s – do that four times. Leave it plugged in
  the fifth time: Wi-Fi, passwords, logins, paired phones, name, certificate and the saved light are erased. The light
  starts on Bluetooth only with the pairing window open: set it up again as under "First setup".

## Update (OTA)

Admin area → "Firmware update" → upload `build/OutdoorLight.bin`. Only images with the project name `OutdoorLight`
are accepted; the checksum is checked before switching. The light restarts afterwards.
If a rejected upload ends with "Connection lost", the file was wrong.

## Rollback

A new firmware confirms itself only if the light started **and** HTTPS runs within 5 minutes (IP and server; the
setup hotspot and Bluetooth-only mode do not count). Otherwise the old firmware runs again automatically; also after
a crash or a power cut before the confirmation. The light is built in without USB, so the web update is the only way
to install a fix: an image must prove that HTTPS works before it is kept. Only HTTPS confirms an update, a Bluetooth
connection or a gateway link does not. A failed Bluetooth start does not stop Wi-Fi and HTTPS (it is only logged). Install updates at
home: the light confirms the update as soon as HTTPS runs (usually within 30 seconds), so once its web page loads
again, the update is kept. Until then the app cannot change or forget the Wi-Fi, rename or reset the light ("busy").

## Diagnostics

In the app (admin phone): Settings → **Diagnostics**. **Show diagnostics**: firmware version, partition, uptime,
reason of the last restart, clock, Wi-Fi address and signal, name and host names, free internal RAM and largest
block, free PSRAM, saved-settings (NVS) entries, Bluetooth connections, gateway links ("Gateway links: n", open LAN
links, see "Gateway link (LAN)") and the signal strength (RSSI) of the last pairing step. **Show log**: the last part
of the log in RAM (about 3 KB, starting at a line; the newest lines last).

On the web page: Admin area → "Diagnostics" (collapsed) shows the same values (without the gateway links), and **Show log** the last 16 KB of the
log (the full log stays web-only). The log is lost on every restart. Keys, passwords, tokens, op arguments and message
contents are never logged.
