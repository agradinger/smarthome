# smarthome

Home-built smart home: own devices (ESP32) and later an own server.

## Layout

| Folder | Contents |
|---|---|
| [devices/](devices/) | One folder per device: firmware, CAD, exports, parts list |
| [devices/outdoor-light/](devices/outdoor-light/BOM.md) | LED ceiling light for outdoors (XIAO ESP32-S3, SK6812 RGBW matrix; colour, gradient, rainbow and Christmas modes) |
| [devices/gateway/](devices/gateway/README.md) | Bluetooth-to-Wi-Fi gateway for Athena Home (ESP32-S3-WROOM-1 on USB): reaches a paired light where Bluetooth does not; holds no keys of the light; its Wi-Fi is set in the app |
| [app/](app/README.md) | **Athena Home**: the one app (PWA) for all devices, today the outdoor light over Bluetooth; Chrome on Android, Chrome or Edge on Windows (iOS: really bad luck ;-)); published on GitHub Pages by `.github/workflows/pages.yml` |
| [shared/](shared/) | Parts used by several devices (e.g. ESP-IDF components) |
| [server/](server/) | Smart home server (to come) |
| [docs/](docs/) | Ideas and outlooks, e.g. [devices without a central server](docs/outlook-decentralized.md) |

## Conventions

- One device = one folder under `devices/`, name in lower case and without spaces.
- Per device: `firmware/` (ESP-IDF project), `fusion/` (Fusion scripts), `export/` (STEP/STL/DXF for manufacturing),
  `tools/`, plus a `BOM.md` or `README.md` as the entry point.
- A component only moves to `shared/` once a second device needs it.
- Not in the repo: build folders, `managed_components/`, logs and secrets (Wi-Fi passwords, keys, tokens).
