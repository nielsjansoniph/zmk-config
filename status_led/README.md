# Status-LED für die Corne-Hälften

Kleines ZMK-Modul (wird über `zephyr/module.yml` automatisch eingebunden).
Es nutzt die LED an P0.15 (Node-Label `blue_led`) und ist nur auf den Hälften
aktiv (Split-Peripherals), nicht auf dem Dongle.

**Achtung, Farbe:** Bei den verbauten Pro-Micro-Nachbauten ist P0.15 die
**rote** LED. Die blaue LED ist dort die Lade-Anzeige des Ladechips und wird
nicht von der Firmware gesteuert (ohne Akku blinkt sie dauerhaft – normal).

| Muster                                   | Bedeutung                                     |
|------------------------------------------|-----------------------------------------------|
| schnelles Blinken (100 ms an/aus)        | nicht gekoppelt – wartet auf Kopplung         |
| langsames Blinken (alle 1,5 s)           | gekoppelt, aber Verbindung zum Dongle verloren |
| einmal lang (0,8 s)                      | Verbindung (wieder) hergestellt               |
| Doppelblitz alle 10 s                    | Akku unter 20 %                               |
| aus                                      | alles in Ordnung                              |

Um Akku zu sparen, zeigt die LED nur etwas an, solange die Hälfte aktiv ist
(Tastendruck innerhalb der letzten 30 s, `CONFIG_ZMK_IDLE_TIMEOUT`).
Danach geht sie aus – ein beliebiger Tastendruck zeigt den Zustand wieder an.
Nach einem Verbindungsabbruch wird 3 s gewartet, bevor „Verbindung verloren“
blinkt, damit kurze Wiederverbindungen (z. B. nach dem Aufwachen) nicht stören.

Diagnose: `./build-local.sh build --log corne_left` baut eine Variante mit
USB-Log (`/dev/ttyACM*`). Mit
`EXTRA_CMAKE_ARGS="-DCONFIG_ZMK_STATUS_LED_SELFTEST_MS=5000"` leuchtet die LED
nach dem Start 5 s durchgehend – so lässt sich prüfen, welche LED am Pin hängt.

Einstellungen (z. B. in `config/corne.conf`):

```
# CONFIG_ZMK_STATUS_LED=n                         # Modul abschalten
CONFIG_ZMK_STATUS_LED_LOW_BATTERY_PERCENT=20
CONFIG_ZMK_STATUS_LED_LOW_BATTERY_INTERVAL_MS=10000
CONFIG_ZMK_STATUS_LED_LOST_GRACE_MS=3000
```
