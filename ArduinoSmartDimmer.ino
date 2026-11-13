/*
  ArduinoSmartDimmer - native HomeKit control
  ---------------------------------------------
  ESP32 + Jaycar/Duinotech XC4488 (24V 5A IRF520N MOSFET driver module)
  Exposes the 12V LED strip as a HomeKit dimmable light bulb using the
  HomeSpan library. The ESP32 IS the HomeKit accessory - no Homebridge,
  hub, or bridge is needed; it joins your home Wi-Fi and the Home app
  talks to it directly.

  LIBRARY REQUIRED
    Arduino IDE > Tools > Manage Libraries... > search "HomeSpan" >
    install (by Gregg E. Berman). Requires the ESP32 Arduino board
    package (2.x or 3.x both work) - already what this project targets.

  WIRING - unchanged from the serial-control version:
    XC4488 SIG                  -> ESP32 GPIO (PWM_PIN below)
    XC4488 VCC                  -> ESP32 5V
    XC4488 GND                  -> ESP32 GND (common with the 12V supply GND too)
    XC4488 VIN, GND (power-in)  -> 12V supply +, -
    XC4488 V+,  V-  (load-out)  -> LED strip +12V, GND

  ONE-TIME SETUP AFTER FLASHING
    1. Open the Serial Monitor at 115200 baud, line ending "Newline".
    2. Type W and press Enter, then follow the prompts to join your
       home Wi-Fi. SSID/password are stored on the ESP32 itself (in
       flash), not in this file - nothing to hardcode or accidentally
       commit to git.
    3. Note the 8-digit pairing code HomeSpan prints on boot (set
       below in PAIRING_CODE; default here is 466-37-726 written
       without dashes).
    4. In the Home app: tap + > Add Accessory > More options... >
       the device should appear as "LED Dimmer" - tap it and enter
       the pairing code. It must be on the same Wi-Fi network as your
       HomeKit hub/iPhone; a guest network with client isolation won't
       work.

  POLARITY NOTE
    If turning the brightness UP in the Home app makes the strip get
    DIMMER instead, the module is wired active-low on your board.
    Flip INVERT_OUTPUT to true below and re-upload - no rewiring needed.
*/

#include "HomeSpan.h"
#include <WiFi.h>

const int   PWM_PIN       = 4;          // ESP32 GPIO wired to XC4488 SIG
const int   PWM_FREQ_HZ   = 5000;       // 5 kHz: above audible range, avoids MOSFET whine
const bool  INVERT_OUTPUT = false;      // see "POLARITY NOTE" above
const char *PAIRING_CODE  = "46637726"; // 8 digits, no dashes - shown on Serial at boot too

struct DEV_DimmableLED : Service::LightBulb {

  LedPin *ledPin;                 // HomeSpan's PWM helper - handles the ESP32 LEDC
                                   // peripheral (and the invert option) internally
  SpanCharacteristic *power;      // On/off
  SpanCharacteristic *level;      // Brightness, 1-100%

  DEV_DimmableLED(int pin) : Service::LightBulb() {
    power = new Characteristic::On();

    level = new Characteristic::Brightness(50);   // starting value shown in Home app
    level->setRange(1, 100, 1);                   // 1-100%, in 1% steps

    ledPin = new LedPin(pin, 0, PWM_FREQ_HZ, INVERT_OUTPUT); // start at 0% (off)
  }

  boolean update() override {
    // HomeKit tracks on/off and brightness separately, so it can turn the
    // light off while remembering the brightness to return to. Multiplying
    // the two gives 0% whenever it's off, and the stored level when it's on.
    ledPin->set(power->getNewVal() * level->getNewVal());
    return true;
  }
};

void setup() {
  Serial.begin(115200);

  homeSpan.setPairingCode(PAIRING_CODE);
  homeSpan.begin(Category::Lighting, "LED Dimmer", "led-dimmer");

  new SpanAccessory();
    new Service::AccessoryInformation();
      new Characteristic::Identify();
    new DEV_DimmableLED(PWM_PIN);
}

void loop() {
  homeSpan.poll();

  // Disable ESP32 Wi-Fi power saving ("modem sleep") whenever we (re)connect.
  // With it on (the ESP32 default), the radio dozes between router beacons and
  // drops mDNS/Bonjour queries and HomeKit hub keep-alives, so the Home app
  // intermittently shows "Not responding" even though the device is on the
  // network. Checked every loop so it's re-applied after any reconnect.
  static bool wasConnected = false;
  bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected && !wasConnected) {
    WiFi.setSleep(false);
    Serial.printf("Wi-Fi connected (RSSI %d dBm) - power save disabled\n", WiFi.RSSI());
  } else if (!connected && wasConnected) {
    Serial.println("Wi-Fi lost - HomeSpan will reconnect automatically");
  }
  wasConnected = connected;
}
