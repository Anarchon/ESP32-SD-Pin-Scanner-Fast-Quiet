# ESP32 SD Pin Scanner (Fast & Quiet)

Scannt SD_MMC- und SPI-Pinbelegungen, um den Anschluss eines unbekannten microSD-Slots an einem ESP32(-CAM) Board zu finden.

**Features**
- Testet mehrere SD_MMC-Konfigurationen (1-bit & 4-bit).
- Fallback: probiert SPI-Kombinationen (mit sicheren Pin-Filtern).
- Speichert Fortschritt in Preferences (NVS) — bei Reset/Absturz wird zurückgesetzt/fortgesetzt.
- Speichert positive Ergebnisse in Preferences und optional in `/scan_results.txt`.
- Quiet mode: nur bei Erfolg wird Ausgabe erzeugt (schneller).
- Fast default: SPI 20 MHz

**Usage**
1. Öffne das Sketch in der Arduino-IDE.
2. Optional: `QUIET_MODE` oder `SPI_TEST_FREQ` anpassen.
3. Flashen und Serial Monitor (115200) öffnen.
4. Das Programm speichert den letzten Erfolg in Preferences (NVS) — beim nächsten Start wird dieser angezeigt.

**Warnungen**
- Einige GPIOs werden bewusst ausgeschlossen (SPI-Flash pins, Bootstrap pins) um Bootprobleme zu vermeiden.
- Bei Hardware-Fehlern (Kurzschluss, 5V an GPIO) kann Schaden entstehen — Vorsicht.

**License**
MIT
