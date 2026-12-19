# Outdoor Light – Firmware

Own firmware for the XIAO ESP32-S3 (ESP-IDF v6.0). After every power-on the light is on, always with the
last brightness and colour set (at least 5 % brightness). Without a saved light: white, brightness 60 %.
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

- **Host tests** (logic in `components/lamp_core`, without a device, MSVC): `test_apps\host\build.bat` – builds all
  `components/lamp_core/*.c` and all `test_apps/lamp_core/main/test_*.c`, exit code 0 = all green. Among them:
  BLE framing, pairing gate (window, runs, proximity, roles), phone table, op table and replay counter, the comparison
  pictures (`test_pair_matrix.c`) and the OLP1 byte layouts against the app's vectors `app/test/vectors/pair-v1.json`
  (`test_olp1.c`: commitment, SAS, transcript, keys, MACs, session keys, both sealed frames, b64url).
- `test_apps/lamp_core`: the same tests on a device (build, flash, result on the console).
- `test_apps/lamp_crypto`: PBKDF2 (RFC 7914 vectors, timing), SHA-256, certificate, ECDH (NIST vectors and the app's
  keys), HKDF, HMAC, AES-GCM, the full OLP1 chain and tampered frames. Writes no NVS.
  **Build only** for the built-in light: its partition table differs, flashing it onto the light could damage the
  settings. Run it only on a spare XIAO.
- The app's own tests: `node --test "app/test/*.test.mjs"` in the repo root (pairing against the same vectors).

## Flashing (first time only, afterwards by update)

Once the light is built into its housing there is no USB and no serial console any more: updates only by web
update (OTA), recovery only by the automatic rollback, logs only in the admin area ("Diagnostics").


1. **Disconnect the power supply** (pull the mains plug). Never USB to a PC while the power supply is on.
2. XIAO over USB-C to the PC, then `idf.py -p COMx flash monitor` (COMx: port as shown in Device Manager).
   No `erase-flash`: Wi-Fi, passwords and name are kept that way.

## First setup

1. Without a saved Wi-Fi the light opens the open hotspot **Outdoor-Light-XXXX** (at most 15 minutes).
2. Connect with the phone, the setup page opens (otherwise http://192.168.4.1).
3. Tap your Wi-Fi network (or type the name of a hidden one), enter the password, tap "Connect".
4. The light tests the connection, saves it only if it works, and restarts 15 s later.
5. On your home Wi-Fi open **https://outdoor-light-xxxx** (or https://IP). If your router does not resolve device names,
   use https://outdoor-light-xxxx.local. The first time, the browser warns about
   the certificate – normal, the light creates it itself: "Advanced" → "Proceed to …".
6. **Set the admin password**: only while none exists and only within the first **30 minutes** after power-on.
   After that, "Time window expired – unplug the light briefly and plug it back in" appears.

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
- Name: Admin area → "Light name". It sets the address (`Front Door` → https://front-door);
  the light restarts and creates a new certificate (confirm the warning once).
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
  count) or after an admin pressed **Open pairing** (Admin area → "Phones"; the app has no button for it).
  Within such a window there are **3 tries**. Hold the phone **close to the light** (otherwise "too far").
  Light and phone show a picture of red, green, blue and white stripes: compare them and tap **Matches** if they
  look the same, otherwise **Does not match**. Each try ends after 2 minutes at the latest.
  If pairing is closed: unplug the light and plug it back in once (slowly: 5 quick power cycles are a factory
  reset) or press **Open pairing**.
- **Phones and roles**: at most 8 phones. The first phone becomes an **admin phone** if the light has neither an
  admin password nor an admin phone yet; every other phone is a **user phone** (light only). A user phone becomes an
  admin phone with the admin password (counts toward the login block like a wrong login).
- Admin area → "Phones": number of phones, **Open pairing** (5 min), **Forget all phones**. Forgotten phones must pair
  again. "Reset accounts & settings" and the factory reset forget all phones as well.
- If pairing seems to fail right at the end (Bluetooth dropped just as the light confirmed), the light may have kept
  a half-paired phone the app does not know. "Forget all phones" on the web page clears it.
- Every message after pairing is encrypted and protected against replay (OLP1, see `components/lamp_core/include/lamp_olp1.h`).
  Settings in menuconfig: pairing window, runs per window, minimum RSSI (-100 switches the proximity check off).

## Matrix

Menuconfig: `OUTDOOR_LIGHT_MATRIX_WIDTH`/`HEIGHT` (32 × 8), `OUTDOOR_LIGHT_MATRIX_VERTICAL` (data line runs by columns),
`OUTDOOR_LIGHT_MATRIX_SERPENTINE` (every second column/row reversed). Check: Admin area → "Matrix test" shows red on
the left and blue on the right for 10 s.

## Reset

- **Accounts & settings** (Admin area): erases passwords, logins, paired phones, name, certificate and the saved
  light. Wi-Fi stays.
  Afterwards set an admin password again within the first 30 minutes.
- **Reset Wi-Fi** (Admin area): restart into the hotspot.
- **Factory reset without the website**: plug in, unplug again within 5 s – do that four times. Leave it plugged in
  the fifth time: Wi-Fi, passwords, logins, paired phones, name, certificate and the saved light are erased, the
  hotspot starts.

## Update (OTA)

Admin area → "Firmware update" → upload `build/OutdoorLight.bin`. Only images with the project name `OutdoorLight`
are accepted; the checksum is checked before switching. The light restarts afterwards.
If a rejected upload ends with "Connection lost", the file was wrong.

## Rollback

A new firmware confirms itself only if the light started **and** HTTPS runs within 5 minutes (IP and server; the
setup hotspot does not count). Otherwise the old firmware runs again automatically; also after a crash or a power cut
before the confirmation. The light is built in without USB, so the web update is the only way to install a fix: an
image must prove that HTTPS works before it is kept. Only HTTPS confirms an update, a Bluetooth connection does not.
A failed Bluetooth start does not stop Wi-Fi and HTTPS (it is only logged). Install updates at home: the light
confirms the update as soon as HTTPS runs (usually within 30 seconds), so once its web page loads again, the update
is kept.

## Diagnostics

Admin area → "Diagnostics" (collapsed): free internal RAM and largest block, free PSRAM, saved-settings (NVS) entries, Bluetooth
connections, signal strength (RSSI) of the last pairing step, uptime, reason of the last restart, and **Show log**: the last 16 KB of
the log in RAM (lost on every restart). Keys, passwords, tokens and message contents are never logged.
