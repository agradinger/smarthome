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

Settings (GPIO, LED count, colour order, current limit, times, matrix, PBKDF2): `idf.py menuconfig` → "Outdoor Light".

Generated, do not edit by hand: `build/`, `managed_components/`, `sdkconfig`, `sdkconfig.old`, `dependencies.lock`,
`test_apps/host/build/`. The icons are made by `python tools/make_icons.py` (standard library only).

## Tests

- **Host tests** (logic in `components/lamp_core`, without a device, MSVC): `test_apps\host\build.bat` – builds all
  `components/lamp_core/*.c` and all `test_apps/lamp_core/main/test_*.c`, exit code 0 = all green.
- `test_apps/lamp_core`: the same tests on the device (build, flash, result on the console).
- `test_apps/lamp_crypto`: PBKDF2 (RFC 7914 vectors, timing), SHA-256, certificate. Writes no NVS.
  Afterwards flash the normal firmware again (`idf.py -p COMx flash` in the `firmware` folder, without erase-flash).

## Flashing (first time only, afterwards by update)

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

## Matrix

Menuconfig: `OUTDOOR_LIGHT_MATRIX_WIDTH`/`HEIGHT` (32 × 8), `OUTDOOR_LIGHT_MATRIX_VERTICAL` (data line runs by columns),
`OUTDOOR_LIGHT_MATRIX_SERPENTINE` (every second column/row reversed). Check: Admin area → "Matrix test" shows red on
the left and blue on the right for 10 s.

## Reset

- **Accounts & settings** (Admin area): erases passwords, logins, name, certificate and the saved
  light. Wi-Fi stays.
  Afterwards set an admin password again within the first 30 minutes.
- **Reset Wi-Fi** (Admin area): restart into the hotspot.
- **Factory reset without the website**: plug in, unplug again within 5 s – do that four times. Leave it plugged in
  the fifth time: Wi-Fi, passwords, logins, name, certificate and the saved light are erased, the hotspot
  starts.

## Update (OTA)

Admin area → "Firmware update" → upload `build/OutdoorLight.bin`. Only images with the project name `OutdoorLight`
are accepted; the checksum is checked before switching. The light restarts afterwards.
If a rejected upload ends with "Connection lost", the file was wrong.

## Rollback

If the new firmware gets no IP or does not start HTTPS within 5 minutes, the old one runs again automatically.
The new one is confirmed only with an IP and a running HTTPS server: if the power goes off before that, the old one
runs again on the next start.
