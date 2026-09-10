/*
  ArduinoSmartDimmer
  -------------------
  ESP32 + Jaycar/Duinotech XC4488 (24V 5A IRF520N MOSFET driver module)
  PWM-dims a 12V LED strip. Brightness is set over Serial.

  WIRING
    XC4488 3-pin input header:
      SIG -> ESP32 GPIO (PWM_PIN below)
      VCC -> ESP32 5V pin        (powers the module's own gate-drive circuit)
      GND -> ESP32 GND           (also common with the 12V supply GND below)

    XC4488 screw terminals:
      VIN, GND (power-in block) -> 12V supply +, 12V supply -
      V+,  V-  (load-out block) -> LED strip +12V, LED strip GND

    All three grounds (ESP32, 12V supply, module) must be tied together
    even though the ESP32 and the LED strip are on separate power rails.

  SERIAL COMMANDS (open the Serial Monitor at 115200 baud, newline ending)
    0-100    set brightness in percent, e.g. "75" + Enter
    on       full brightness
    off      lights off
    invert   flips output polarity - use this if turning the level UP
             makes the strip get DIMMER (see note below)
    help     show this list again

  NOTE ON POLARITY
    Some IRF520 driver boards (including clones of this design) drive the
    gate through a small transistor stage fed from VCC, which can make the
    output active-low (SIG low = MOSFET on). The datasheet doesn't say
    which way this particular board behaves, so this sketch defaults to
    normal (active-high) and gives you an "invert" command to flip it at
    runtime without touching any wiring - just try it and see which way
    is correct for your board, then leave INVERT_OUTPUT set that way below
    so it's correct after a reset.
*/

#include <Arduino.h>

// ---------------- user-configurable settings ----------------
const int PWM_PIN       = 4;      // ESP32 GPIO wired to XC4488 SIG
const int PWM_FREQ_HZ   = 5000;   // 5 kHz: above the audible range, avoids MOSFET whine
const int PWM_RES_BITS  = 10;     // 10-bit duty cycle: 0-1023
bool INVERT_OUTPUT       = false;  // toggle with the "invert" serial command; set the
                                   // result here once you know which way is correct
const long SERIAL_BAUD  = 115200;
// --------------------------------------------------------------

// Compatibility shim: Arduino-ESP32 core 3.x replaced ledcSetup/ledcAttachPin
// with a simpler ledcAttach/ledcWrite(pin, ...) API. This works either way.
#if defined(ESP_ARDUINO_VERSION) && defined(ESP_ARDUINO_VERSION_VAL) && \
    ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  #define USE_NEW_LEDC_API 1
#else
  #define USE_NEW_LEDC_API 0
  const int PWM_CHANNEL = 0;
#endif

int brightnessPercent = 0; // last commanded value, 0-100

void pwmBegin() {
#if USE_NEW_LEDC_API
  ledcAttach(PWM_PIN, PWM_FREQ_HZ, PWM_RES_BITS);
#else
  ledcSetup(PWM_CHANNEL, PWM_FREQ_HZ, PWM_RES_BITS);
  ledcAttachPin(PWM_PIN, PWM_CHANNEL);
#endif
}

void pwmWrite(uint32_t duty) {
#if USE_NEW_LEDC_API
  ledcWrite(PWM_PIN, duty);
#else
  ledcWrite(PWM_CHANNEL, duty);
#endif
}

void applyBrightness(int percent) {
  percent = constrain(percent, 0, 100);
  brightnessPercent = percent;

  const uint32_t maxDuty = (1u << PWM_RES_BITS) - 1;
  uint32_t duty = (uint32_t)((uint64_t)percent * maxDuty / 100);
  if (INVERT_OUTPUT) duty = maxDuty - duty;

  pwmWrite(duty);
  Serial.printf("Brightness set to %d%%\n", brightnessPercent);
}

void printHelp() {
  Serial.println(F("Commands: 0-100 (percent), on, off, invert, help"));
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(200);
  pwmBegin();
  applyBrightness(0);
  Serial.println(F("ArduinoSmartDimmer ready."));
  printHelp();
}

void loop() {
  static String line;

  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      line.trim();
      if (line.length() > 0) {
        if (line.equalsIgnoreCase("on")) {
          applyBrightness(100);
        } else if (line.equalsIgnoreCase("off")) {
          applyBrightness(0);
        } else if (line.equalsIgnoreCase("invert")) {
          INVERT_OUTPUT = !INVERT_OUTPUT;
          Serial.printf("INVERT_OUTPUT = %s\n", INVERT_OUTPUT ? "true" : "false");
          applyBrightness(brightnessPercent); // re-apply at the new polarity
        } else if (line.equalsIgnoreCase("help")) {
          printHelp();
        } else {
          bool numeric = line.length() > 0;
          for (unsigned int i = 0; i < line.length(); i++) {
            if (!isDigit(line[i])) { numeric = false; break; }
          }
          if (numeric) {
            applyBrightness(line.toInt());
          } else {
            Serial.println(F("Unrecognized command."));
            printHelp();
          }
        }
      }
      line = "";
    } else {
      line += c;
    }
  }
}
