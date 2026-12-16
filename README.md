# smarthome

Selbstgebautes Smarthome: eigene Geräte (ESP32) und später ein eigener Server.

## Aufbau

| Ordner | Inhalt |
|---|---|
| [devices/](devices/) | Ein Ordner pro Gerät: Firmware, CAD, Exporte, Stückliste |
| [devices/balkonlampe/](devices/balkonlampe/STUECKLISTE.md) | LED-Deckenleuchte für den Balkon (XIAO ESP32-S3, SK6812-RGBW-Matrix) |
| [shared/](shared/) | Teile, die mehrere Geräte nutzen (z. B. ESP-IDF-Komponenten) |
| [server/](server/) | Smarthome-Server (folgt) |

## Konventionen

- Ein Gerät = ein Ordner unter `devices/`, Name klein und ohne Leerzeichen.
- Je Gerät: `firmware/` (ESP-IDF-Projekt), `fusion/` (Fusion-Skripte), `export/` (STEP/STL/DXF für die Fertigung),
  `tools/`, dazu eine `STUECKLISTE.md` oder `README.md` als Einstieg.
- Eine Komponente wandert erst nach `shared/`, wenn ein zweites Gerät sie braucht.
- Nicht ins Repo: Build-Ordner, `managed_components/`, Logs und Geheimnisse (WLAN-Passwörter, Schlüssel, Tokens).
