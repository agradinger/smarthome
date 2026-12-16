# BalkonLampe – Stückliste

Smarte LED-Deckenleuchte für außen: flexible 8×32 SK6812-RGBW-Matrix auf Alu-Träger hinter matter Acrylscheibe,
XIAO ESP32-S3 mit eigener Firmware ([firmware/](firmware/README.md)), Netzteil im Gehäuse, Gehäuse von JLC3DP.

- Zeichnung, Innenaufbau, Verdrahtung, Kabelliste: [gehaeuse-skizze.svg](gehaeuse-skizze.svg) (erzeugt von [tools/skizze.py](tools/skizze.py))
- Fusion-Modell: [fusion/BalkonLampeGehaeuse](fusion/BalkonLampeGehaeuse/BalkonLampeGehaeuse.py)
  - Fernstart über das Add-in FusionRemote aus dem globalen Claude-Skill `fusion` (einmalig: `python ~/.claude/skills/fusion/scripts/install_addin.py`, dann in Fusion Shift+S > Add-Ins > FusionRemote „Ausführen“ + „Beim Start ausführen“).
  - Neubau von außen: `python tools/fusion_run.py` (Exit 0 = ok, sonst Meldung bzw. Traceback).

Positionsnummern wie in der Zeichnung.

## Prinzip

```
230 V ─► ⑨ M16 ─► ⑲ WAGO L/N (PE nur isoliert) ─► ⑳ LPV-100-5 (im Gehäuse)
                                                     │ 5 V
                                  ⑰ WAGO +5V / GND ◄─┘
                                   ├─► ⑤ Matrix Einspeisung Mitte (rot/schwarz) + ⑮ 1000 µF
                                   ├─► ⑫ XIAO ESP32-S3, direkt am 5V-Pin / GND-Pin
                                   └─► ⑤ JST-Eingang GND
   ⑫ XIAO D0 ─► (⑬ 74AHCT125-Modul, optional) ─► (⑭ 330 Ω, optional) ─► ⑤ JST-Eingang DIN
```

## Elektronik

| Pos | Stk | Teil | Hinweis | ca. € |
|----|----|------|---------|------:|
| ⑤ | 1 | LED-Matrix 8×32 **SK6812 RGBW** (5050), flexibel, 320×80 mm | Eigene Weiß-LED. Einspeisung Mitte, JST an den Enden. Farbtemperatur der Weiß-LED beim Kauf prüfen | 39 |
| ⑳ | 1 | MeanWell **LPV-100-5** (5 V, 12 A, IP67, 190×52×37) | Hat Kurzschluss- und Überlastschutz, keine extra Sicherung | 30 |
| ⑫ | 1 | Seeed XIAO ESP32-S3, mit Stiftleisten | Eigene Firmware (firmware/). Strom über den 5V-Pin. **Kein USB zum PC anstecken, solange das Netzteil versorgt – zum Flashen Netzteil trennen.** | 10 |
| ⑬ | 1 | Pegelwandler-Modul mit 74AHCT125 – **optional** | Erst ohne testen: D0 direkt an DIN. Nur einbauen, wenn die Matrix flackert oder falsche Farben zeigt. Kein TXS0108E/BSS138 – zu langsam bzw. unsicher | 4 |
| ⑭ | 1 | Widerstand 330 Ω – **optional** | In die Datenader, Schrumpfschlauch. Die Matrix hat meist schon einen am Eingang; nachrüsten, wenn es flackert | 0,1 |
| ⑮ | 1 | Elko 1000 µF, ≥ 10 V | An der Einspeisung der Matrix | 1 |
| ⑰ | 2 | WAGO 221-415 (5-polig) | +5V und GND | 4 |
| ⑲ | 3 | WAGO 221-412 (2-polig) | 230 V: L, N, PE (PE nur isoliert) | 3 |
| ㉑ | 3 | Dupont-Kabel Buchse–Buchse, 10 cm | XIAO ↔ Modul | 2 |
| ⑯ | 1 | Montageband doppelseitig | XIAO und Modul festkleben | 3 |
| K1 | 1,5 m | Litze 1,5 mm² rot + schwarz (H07V-K) | 5 V zur Matrix | 4 |
| K2 | 0,5 m | Litze 0,25 mm² grün + rot + schwarz | Daten + JST-GND, rot/schwarz für XIAO 5V/GND | 1 |
| K3 | – | Gummikabel H07RN-F 3×1,0 + Schukostecker | 230 V, an IP44-Steckdose | 10 |

**Leistung:** Nur Weiß-LED: 256 × ~20 mA = ~5 A. Alle 4 Kanäle voll: bis ~20 A – über den 12 A des Netzteils.
Die Firmware begrenzt den Strom (**ABL 10 A**, Netzteil kann 12 A). Für Licht den Weiß-Kanal nutzen, nicht RGB-Weiß. Achtung: Das Harz hält nur ~51–60 °C – bei langem Volllicht im Sommer die Gehäusetemperatur prüfen.

## Gehäuse (JLC3DP) und Mechanik

| Pos | Stk | Teil | Hinweis | ca. € |
|----|----|------|---------|------:|
| ① | 1 | Gehäuse 382×126×86, **9000HE Resin** (JLC3DP), **UV-Klarlack** außen | Nie in direkter Sonne. Je eine Prägung Ø16,2 mittig an allen 4 Seiten (0,8 mm Restwand) – benötigte langsam mit Stufenbohrer öffnen | – |
| ② | 1 | Blende 382×126×4, 9000HE Resin, UV-Klarlack | 12 Löcher Ø3,4 mit Senkung 90° Ø6,3 | – |
| ㉒ | 2 | Klemmbügel 80×10×4, 9000HE Resin + Gummistreifen | Halten das Netzteil | – |
| ③ | 1 | Diffusor Acryl opal, 361×105×3 mm (Zuschnitt) | 20 mm vor den LEDs | 10 |
| ④ | 1 | Alu-Platte 344×88×2 (AlMg3), 4× Ø3,4 mit Senkung 90° Ø6,3 (Matrixseite), 6 Fenster 24×24 bei x = −121 / 0 / +121 und y = ±20 (beide Hälften), 2 Kerben 12×6 an den Stirnseiten | **Träger für die flexible Matrix** + Wärmespreizung. Lötpunkte und Kabel der Matrix gehen durch die Fenster, so klebt sie flach. Passt laut Produktfotos für WS2812B und SK6812 RGBW – **vor der Bestellung an der echten Matrix nachmessen**. Bei **JLCCNC** lasern lassen: `export/Alu-Platte.dxf` bzw. `.step`. Nur die Kerben benutzen, die passen | 15 |
| ㉓ | 1 | Wärmeleitkleber Silikon 2 W/mK, 100 g (z. B. HighTechCOM) | Matrix vollflächig, dünn mit Zahnspachtel. Flach beschweren, 24 h aushärten. Neutral vernetzend (riecht nicht nach Essig). Matrix danach nicht mehr lösbar | 15 |
| ⑥ | 1 | Silikon-Dichtschnur Ø3, 1 m | In die Nut unter dem Diffusor | 5 |
| ⑦ | 16 | Schraube M3×10 selbstschneidend, Senkkopf (aus dem Sortiment-Set) | 12 Blende, 4 Klemmbügel – direkt ins Harz, Vorbohrung Ø2,5. Handfest anziehen | 10 (Set) |
| ⑧ | 4 | Schraube M3×8 selbstschneidend, Senkkopf (aus dem Set) | Alu-Platte auf die Säulen, Löcher liegen neben der Matrix (±166 / ±36) | – |
| ⑨ | 1 | Kabelverschraubung M16, IP68 | 230-V-Kabel, in eine der 4 Prägungen | 3 |
| ⑩ | 1 | Druckausgleichselement **M16**, IP68 | Gegen Kondenswasser, in eine andere Prägung | 5 |
| ⑪ | 2 | **Linsenkopfschraube** 4×40 A2 (Kopf ≤ Ø8) + Betondübel 6 (z. B. Fischer SX 6) | Betondecke: Ø6 mit Schlagbohrer, 40 tief, 2 Löcher auf einer Linie im Abstand 127,3 mm. Köpfe 2,5 mm vorstehen lassen. Die fertig montierte Lampe in die 2 Schlüssellöcher einhängen und 10 mm schieben (Zeichnung Detail C). Sitzt sie locker, die Schrauben ¼ Umdrehung nachziehen | 4 |
| ㉔ | 1 | UV-Klarlack Spray (Acryl, für Kunststoff) | Gehäuse außen + Blende: leicht anschleifen (P400), 2–3 dünne Schichten. Nicht in Dichtnut, Tasche und Vorbohrungen | 10 |

## Montage

1. Lampe am Tisch komplett zusammenbauen und testen
2. 2 Löcher in die Decke bohren (Abstand 127,3 mm, auf einer Linie längs der Lampe), Dübel, Schrauben ⑪ mit 2,5 mm Überstand
3. Lampe einhängen, 10 mm schieben, Stecker in die Steckdose – über Kopf wird nichts verkabelt

## Software

- **Eigene Firmware** ([firmware/](firmware/README.md)) per USB auf den XIAO flashen, **bevor** er eingebaut wird. Danach Updates per WLAN (Website)
- **Kein USB zum PC anstecken, solange das Netzteil versorgt – zum Flashen Netzteil trennen.**
- Fest eingestellt: SK6812 RGBW, GPIO1 (D0), 256 LEDs, ABL 10 A in der Firmware. Nach dem Einschalten immer Weiß 60 %
- Einrichtung per Hotspot „BalkonLampe-XXXX“ (nur beim Erststart und nach WLAN-Reset, höchstens 15 min), danach http://balkonlampe.local oder per IP. Reset: Website oder 3× Strom (Details: [firmware/README.md](firmware/README.md))
- **Matter:** später

## Gesamt

ca. **180 €** für Elektronik und Kleinteile, dazu der Druck laut JLC3DP-Angebot (ohne Werkzeug).

## Sicherheit

- 230 V nur im linken Bereich des Gehäuses, nur WAGO 221 (fingersicher)
- Netzteil ist schutzisoliert, das Gehäuse aus Kunststoff → PE nur isoliert in eigener Klemme
- Vor dem Öffnen immer den Netzstecker ziehen
