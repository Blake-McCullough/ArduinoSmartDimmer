# ArduinoSmartDimmer

ESP32 + Jaycar XC4488 MOSFET module that dims a 12V LED strip and shows up as a
**Matter dimmable light**, so it works with Apple Home, Google Home, Amazon Alexa,
Home Assistant and SmartThings. Firmware updates can be sent **over Wi-Fi (OTA)**
from the Arduino IDE or from a web browser.

## Build

1. Arduino IDE → Boards Manager → install **esp32 by Espressif** (3.3.x or 4.x).
2. Tools → Partition Scheme (OTA needs two firmware slots):
   - 8MB+ flash: **Matter 8MB with spiffs**
   - 4MB flash: **No FS 4MB (2MB APP x2)**. If the sketch is too big for that, use an
     8MB board (e.g. ESP32-S3 N8/N16) or **Matter 4MB with spiffs** (no OTA).
3. Upload over USB the first time.

## First-time setup (Serial Monitor, 115200 baud, "Newline")

| Command | What it does |
|---|---|
| `W` | Set Wi-Fi network and password |
| `O` | Set OTA password (8+ characters) |
| `S` | Show status, IP, and Matter pairing code / QR link |
| `D` | Decommission (unpair from all controllers) |
| `R` | Reboot |

Then add it in your Home app: **Add Accessory / Add Device → Matter**, then scan the QR
(open the printed link in a browser) or type the manual pairing code.
Holding the BOOT button for 5 seconds also unpairs it.

## Over-the-air updates

- **Arduino IDE:** Tools → Port → `led-dimmer at 192.168.x.x`, then Upload and enter the OTA password.
- **Browser:** Sketch → Export Compiled Binary, open `http://<device-ip>/`
  (user `admin`, password = OTA password), and upload `ArduinoSmartDimmer.ino.bin`.

Bump `FW_VERSION` in the sketch each release. Matter pairing is kept across updates.

## Wiring

| XC4488 | Connects to |
|---|---|
| SIG | ESP32 GPIO 4 (`PWM_PIN`) |
| VCC / GND | ESP32 5V / GND |
| VIN / GND | 12V supply + / − |
| V+ / V− | LED strip + / − |

If brightness goes the wrong way, set `INVERT_OUTPUT = true`.
