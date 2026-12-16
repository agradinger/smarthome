# BalkonLampe – Firmware

Eigene Firmware für den XIAO ESP32-S3 (ESP-IDF v6.0). Nach jedem Einschalten leuchtet die Lampe, immer mit der
zuletzt eingestellten Helligkeit und Farbe (mindestens 5 % Helligkeit). Ohne gespeichertes Licht: Weiß, Helligkeit 60 %.
Gespeichert wird 3 s nach der letzten Änderung; An/Aus wird nicht gespeichert. Eine Änderung in den letzten 3 s vor
einem Stromausfall geht verloren, Neustarts über die Website speichern sie vorher.
Der Strom wird in der Firmware auf 10 A begrenzt (geschätzt, alle Kanäle gleich skaliert).

## Bauen

```powershell
. 'C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1'
cd C:\workspace\smarthome\devices\balkonlampe\firmware
idf.py set-target esp32s3   # nur beim ersten Mal
idf.py build
```

Einstellungen (GPIO, LED-Zahl, Farbreihenfolge, Stromgrenze, Zeiten, Matrix, PBKDF2): `idf.py menuconfig` → „BalkonLampe“.

Generiert und nicht von Hand zu ändern: `build/`, `managed_components/`, `sdkconfig`, `sdkconfig.old`, `dependencies.lock`,
`test_apps/host/build/`. Die Icons erzeugt `python tools/make_icons.py` (nur Standardbibliothek).

## Tests

- **Host-Tests** (Logik in `components/lamp_core`, ohne Gerät, MSVC): `test_apps\host\build.bat` – baut alle
  `components/lamp_core/*.c` und alle `test_apps/lamp_core/main/test_*.c`, Exit-Code 0 = alles grün.
- `test_apps/lamp_core`: dieselben Tests auf dem Gerät (bauen, flashen, Ergebnis auf der Konsole).
- `test_apps/lamp_crypto`: PBKDF2 (RFC-7914-Vektoren, Zeitmessung), SHA-256, Zertifikat. Schreibt kein NVS.
  Danach die normale Firmware wieder flashen (`idf.py -p COMx flash` im Ordner `firmware`, ohne erase-flash).

## Flashen (nur beim ersten Mal, danach per Update)

1. **Netzteil trennen** (Netzstecker ziehen). Nie USB zum PC, solange das Netzteil versorgt.
2. XIAO per USB-C an den PC, dann `idf.py -p COMx flash monitor` (COMx: Anschluss laut Geräte-Manager).
   Kein `erase-flash`: WLAN, Passwörter und Name bleiben so erhalten.

## Ersteinrichtung

1. Ohne gespeichertes WLAN öffnet die Lampe den offenen Hotspot **BalkonLampe-XXXX** (höchstens 15 Minuten).
2. Mit dem Handy verbinden, die Einrichtungsseite öffnet sich (sonst http://192.168.4.1).
3. WLAN antippen (oder Namen eines versteckten Netzes eintippen), Passwort, „Verbinden“.
4. Die Lampe testet die Verbindung, speichert sie erst, wenn sie klappt, und startet 15 s später neu.
5. Im Heim-WLAN **https://balkonlampe-xxxx.local** (oder https://IP) öffnen. Der Browser warnt beim ersten Mal vor
   dem Zertifikat – normal, die Lampe stellt es sich selbst aus: „Erweitert“ → „Weiter zu …“.
6. **Admin-Passwort festlegen**: nur solange keines existiert und nur in den ersten **30 Minuten** nach dem Einschalten.
   Danach erscheint „Zeitfenster abgelaufen – Lampe kurz aus- und einstecken“.

## Bedienung, Name und Rollen

- Es gibt keine Benutzernamen, nur zwei Passwörter (jede Länge von 1 bis 128 Zeichen, keine weiteren Regeln):
  - **Admin-Passwort**: alles (Name, Passwörter, Update, WLAN, Zurücksetzen, Matrix-Test).
  - **Benutzer-Passwort** (optional, setzt der Admin): nur Licht. Muss sich vom Admin-Passwort unterscheiden.
- Anmeldung bleibt 30 Tage gültig, auch über einen Stromausfall (die Uhr kommt per SNTP von pool.ntp.org oder dem
  Router). **Bekommt die Lampe nie eine Uhrzeit** (kein Internet, Router ohne NTP), laufen Anmeldungen nicht ab;
  abmelden oder ein Passwortwechsel beendet sie trotzdem.
  Ein Passwortwechsel meldet alle Geräte dieser Rolle ab. Ab dem 5. Fehlversuch ist die Anmeldung 60 s gesperrt,
  danach jeweils doppelt so lange, höchstens 15 Minuten. Die Sperre bleibt über einen Neustart erhalten (sie beginnt
  dann neu).
- Name: Admin-Bereich → „Name der Lampe“. Er bestimmt die Adresse (`Balkon Süd` → https://balkon-sued.local);
  die Lampe startet neu und erzeugt ein neues Zertifikat (Warnung einmal bestätigen).
- Bekommt die Lampe im Betrieb eine andere IP, passt das Zertifikat erst nach dem nächsten Einschalten wieder zur IP
  (dann einmal die Warnung bestätigen). `https://<name>.local` funktioniert durchgehend. Tipp: im Router eine feste
  IP für die Lampe vergeben.
- Nur **https://<name>.local** oder die **IP** werden angenommen. Router-Namen wie `…fritz.box` werden abgelehnt
  (DNS-Rebinding). http:// leitet auf https:// um.

## Matrix

Menuconfig: `BALKON_MATRIX_WIDTH`/`HEIGHT` (32 × 8), `BALKON_MATRIX_VERTICAL` (Datenleitung läuft spaltenweise),
`BALKON_MATRIX_SERPENTINE` (jede zweite Spalte/Zeile rückwärts). Prüfen: Admin-Bereich → „Matrix-Test“ zeigt 10 s
links Rot und rechts Blau.

## Zurücksetzen

- **Konten & Einstellungen** (Admin-Bereich): löscht Passwörter, Anmeldungen, Name, Zertifikat und das gespeicherte
  Licht. Das WLAN bleibt.
  Danach wieder in den ersten 30 Minuten ein Admin-Passwort festlegen.
- **WLAN zurücksetzen** (Admin-Bereich): Neustart in den Hotspot.
- **Werksreset ohne Website**: Stecker rein, innerhalb von 10 s wieder raus – das zweimal. Beim dritten Einstecken
  drinlassen: WLAN, Passwörter, Anmeldungen, Name, Zertifikat und das gespeicherte Licht sind gelöscht, der Hotspot
  startet.

## Update (OTA)

Admin-Bereich → „Firmware-Update“ → `build/BalkonLampe.bin` hochladen. Nur Images mit Projektname „BalkonLampe“
werden angenommen, die Prüfsumme wird vor dem Umschalten geprüft. Die Lampe startet danach neu.
Bricht ein abgelehnter Upload mit „Verbindung abgebrochen“ ab, war die Datei falsch.

## Rollback

Bekommt die neue Firmware innerhalb von 5 Minuten keine IP oder startet HTTPS nicht, läuft automatisch wieder die alte.
Bestätigt ist die neue erst mit IP und laufendem HTTPS-Server: Geht vorher der Strom weg, läuft beim nächsten Start
wieder die alte.
