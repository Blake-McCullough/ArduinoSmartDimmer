/*
  ArduinoSmartDimmer - Matter dimmable light with over-the-air updates
  ---------------------------------------------------------------------
  ESP32 + Jaycar/Duinotech XC4488 (24V 5A IRF520N MOSFET driver module)
  Exposes the 12V LED strip as a Matter "Dimmable Light". Because it is
  Matter, it works with Apple Home, Google Home, Amazon Alexa, Home
  Assistant and SmartThings - no Homebridge or bridge needed. The ESP32
  joins your home Wi-Fi and your Matter controller talks to it directly.

  REQUIREMENTS
    - ESP32 Arduino board package 3.3.x or 4.x (Tools > Board > Boards
      Manager > "esp32" by Espressif). The Matter, ArduinoOTA, WebServer
      and Update libraries all ship with it - nothing extra to install.
    - A Matter controller/hub on your network (Apple TV/HomePod, Google
      Nest hub, Echo 4th gen, Home Assistant, etc.).

  ARDUINO IDE SETTINGS (Tools menu) - IMPORTANT FOR OTA
    OTA needs two firmware slots in flash (one running, one receiving).
      - 8MB+ flash board:  Partition Scheme > "Matter 8MB with spiffs"
      - 4MB flash board:   Partition Scheme > "No FS 4MB (2MB APP x2)"
        If the compile says the sketch is too big for that scheme, the
        Matter firmware won't fit twice in 4MB: use an 8MB+ board (e.g.
        an ESP32-S3 N8/N16) or "Matter 4MB with spiffs" without OTA.
    The sketch checks this at boot and prints a warning if OTA can't work.

  WIRING - unchanged:
    XC4488 SIG                  -> ESP32 GPIO (PWM_PIN below)
    XC4488 VCC                  -> ESP32 5V
    XC4488 GND                  -> ESP32 GND (common with the 12V supply GND too)
    XC4488 VIN, GND (power-in)  -> 12V supply +, -
    XC4488 V+,  V-  (load-out)  -> LED strip +12V, GND

  ONE-TIME SETUP AFTER FLASHING (Serial Monitor, 115200 baud, "Newline")
    1. Type W, press Enter, and follow the prompts to join your Wi-Fi.
    2. Type O, press Enter, and set an OTA password (8+ characters).
       Wi-Fi and OTA passwords are stored on the ESP32 itself (in flash),
       not in this file - nothing secret ends up in git.
    3. After it reboots, the Serial Monitor shows a Matter manual pairing
       code and a QR-code URL (open it in a browser to get a QR to scan).
    4. In your Home app: Add Accessory / Add Device > Matter > scan the
       QR or enter the code. Phone must be on the same Wi-Fi network.

    Classic ESP32 boards commission "on-network" (Matter over Wi-Fi, no
    Bluetooth step), which is why step 1 is needed first.

  OVER-THE-AIR UPDATES (once Wi-Fi + OTA password are set)
    Option A - Arduino IDE: Tools > Port > pick the network port
      "led-dimmer at 192.168.x.x", then Upload as normal. Enter the OTA
      password when asked.
    Option B - Web browser: Sketch > Export Compiled Binary, then go to
      http://<device-ip>/  (user "admin", password = your OTA password),
      choose the ArduinoSmartDimmer.ino.bin file and press Update.
    Bump FW_VERSION below each release so you can see what's running.
    Matter pairing survives OTA updates - no need to re-add the device.

  SERIAL COMMANDS
    W  set Wi-Fi          O  set OTA password     S  show status/pairing code
    D  decommission (remove from all Matter controllers, re-pair needed)
    R  reboot
    Holding the BOOT button for 5 seconds also decommissions.

  POLARITY NOTE
    If turning brightness UP makes the strip get DIMMER instead, the
    module is wired active-low on your board. Flip INVERT_OUTPUT to true
    below and re-upload - no rewiring needed.
*/

#include <Arduino.h>
#include <Matter.h>
#include <WiFi.h>
#include <Preferences.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <mdns.h>

// ---------------------------------------------------------------- settings
const char    *FW_VERSION      = "2.0.0";   // shown in Matter apps, Serial and web page
const uint32_t FW_VERSION_NUM  = 20000;     // numeric form of the above (major*10000 + minor*100 + patch)

const int      PWM_PIN         = 4;         // ESP32 GPIO wired to XC4488 SIG
const uint32_t PWM_FREQ_HZ     = 5000;      // 5 kHz: above audible range, avoids MOSFET whine
const uint8_t  PWM_BITS        = 10;        // 0-1023 duty steps for smooth low-end dimming
const bool     INVERT_OUTPUT   = false;     // see "POLARITY NOTE" above

const int      BOOT_BUTTON_PIN = 0;         // BOOT button on most ESP32 dev boards
const char    *DEVICE_NAME     = "LED Dimmer";
const char    *HOSTNAME        = "led-dimmer";
const uint16_t OTA_PORT        = 3232;      // Arduino IDE network-upload port
const char    *WEB_USER        = "admin";   // web OTA page username

// ------------------------------------------------------------------ globals
MatterDimmableLight DimmableLight;
Preferences prefs;
WebServer   web(80);

String wifiSsid, wifiPass, otaPass;
bool   otaAvailable   = false;   // flash has a second app slot AND a password is set
bool   matterStarted  = false;
bool   wasCommissioned = false;   // true only after pairing fully completed
volatile bool pairingDone     = false;  // set from Matter's event task,
volatile bool pairingTimedOut = false;  // printed from loop()

// Brightness from Matter changes many times a second while a slider is dragged,
// so remember it and write to flash only once things settle.
volatile bool     stateDirty     = false;
volatile uint32_t stateChangedAt = 0;
volatile bool     curOn          = false;
volatile uint8_t  curBrightness  = 0;

// ---------------------------------------------------------------- LED output
void applyOutput(bool on, uint8_t brightness) {
  const uint32_t maxDuty = (1u << PWM_BITS) - 1;
  uint32_t duty = 0;
  if (on) {
    // Matter level is 1-254 (254 = 100%). Keep "on" visibly on.
    if (brightness > 254) brightness = 254;
    duty = map(brightness, 0, 254, 0, maxDuty);
    if (duty == 0) duty = 1;
  }
  if (INVERT_OUTPUT) duty = maxDuty - duty;
  ledcWrite(PWM_PIN, duty);
}

// Called by the Matter stack whenever a controller changes on/off or level.
bool onLightChange(bool on, uint8_t brightness) {
  applyOutput(on, brightness);
  curOn = on;
  curBrightness = brightness;
  stateChangedAt = millis();
  stateDirty = true;
  Serial.printf("Light %s, brightness %u%%\n", on ? "ON" : "OFF",
                (unsigned)((brightness * 100 + 127) / 254));
  return true;  // tell Matter the hardware accepted the change
}

void saveStateIfSettled() {
  if (stateDirty && millis() - stateChangedAt > 2000) {
    stateDirty = false;
    prefs.putBool("on", curOn);
    prefs.putUChar("bri", curBrightness);
  }
}

// ------------------------------------------------------------ serial console
// Non-blocking line reader so Matter/OTA keep running while you type.
enum ConsoleMode { CMD, ASK_SSID, ASK_WIFI_PASS, ASK_OTA_PASS };
ConsoleMode consoleMode = CMD;
String      consoleLine, pendingSsid;

void printStatus() {
  Serial.println();
  Serial.printf("ArduinoSmartDimmer v%s\n", FW_VERSION);
  Serial.printf("Wi-Fi: %s", wifiSsid.length() ? wifiSsid.c_str() : "(not set - type W)");
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("  connected, IP %s, RSSI %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else {
    Serial.println("  not connected");
  }
  if (otaAvailable) {
    Serial.printf("OTA: ready - IDE port \"%s\" or http://%s/\n", HOSTNAME, WiFi.localIP().toString().c_str());
  } else if (!otaPass.length()) {
    Serial.println("OTA: disabled - set a password with O");
  } else {
    Serial.println("OTA: disabled - no second app slot; change Tools > Partition Scheme (see top of sketch)");
  }
  if (!matterStarted) {
    Serial.println("Matter: waiting for Wi-Fi");
  } else if (Matter.isDeviceCommissioned()) {
    Serial.println("Matter: commissioned (paired). Type D to unpair.");
  } else {
    Serial.println("Matter: NOT commissioned yet - add it in your Home app with:");
    Serial.printf("  Manual pairing code: %s\n", Matter.getManualPairingCode().c_str());
    Serial.printf("  QR code (open in browser): %s\n", Matter.getOnboardingQRCodeUrl().c_str());
  }
  Serial.printf("Light: %s, brightness %u%%\n", curOn ? "ON" : "OFF",
                (unsigned)((curBrightness * 100 + 127) / 254));
  Serial.println("Commands: W wifi, O ota password, S status, D decommission, R reboot");
  Serial.println();
}

void decommission() {
  if (!matterStarted) {
    Serial.println("Matter isn't running yet - nothing to decommission.");
    return;
  }
  Serial.println("Decommissioning: removing this light from all Matter controllers...");
  Matter.decommission();  // the loop() notices and reboots into pairing mode
}

void handleConsoleLine(String line) {
  line.trim();
  switch (consoleMode) {
    case CMD: {
      if (!line.length()) return;
      char c = toupper(line[0]);
      if (c == 'W') {
        Serial.println("Enter Wi-Fi network name (SSID):");
        consoleMode = ASK_SSID;
      } else if (c == 'O') {
        Serial.println("Enter new OTA password (8+ characters):");
        consoleMode = ASK_OTA_PASS;
      } else if (c == 'S') {
        printStatus();
      } else if (c == 'D') {
        decommission();
      } else if (c == 'R') {
        Serial.println("Rebooting...");
        delay(200);
        ESP.restart();
      } else {
        Serial.println("Unknown command. W wifi, O ota password, S status, D decommission, R reboot");
      }
      break;
    }
    case ASK_SSID:
      if (!line.length()) { Serial.println("SSID can't be empty - cancelled."); consoleMode = CMD; return; }
      pendingSsid = line;
      Serial.println("Enter Wi-Fi password (blank for an open network):");
      consoleMode = ASK_WIFI_PASS;
      break;
    case ASK_WIFI_PASS:
      prefs.putString("ssid", pendingSsid);
      prefs.putString("wpass", line);
      Serial.printf("Saved Wi-Fi \"%s\". Rebooting to connect...\n", pendingSsid.c_str());
      delay(300);
      ESP.restart();
      break;
    case ASK_OTA_PASS:
      if (line.length() < 8) { Serial.println("Too short (need 8+ characters) - cancelled."); consoleMode = CMD; return; }
      prefs.putString("otapass", line);
      Serial.println("OTA password saved. Rebooting to apply...");
      delay(300);
      ESP.restart();
      break;
  }
}

void pollConsole() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\r') continue;
    if (ch == '\n') {
      String line = consoleLine;
      consoleLine = "";
      handleConsoleLine(line);
    } else if (consoleLine.length() < 128) {
      consoleLine += ch;
    }
  }
}

// --------------------------------------------------------------- BOOT button
void pollBootButton() {
  static uint32_t pressedAt = 0;
  static bool     fired     = false;
  if (digitalRead(BOOT_BUTTON_PIN) == LOW) {
    if (!pressedAt) pressedAt = millis();
    if (!fired && millis() - pressedAt > 5000) {
      fired = true;
      decommission();
    }
  } else {
    pressedAt = 0;
    fired = false;
  }
}

// ------------------------------------------------------------- OTA: shared
bool hasOtaSlot() {
  // NULL means the partition table only has one app slot -> OTA impossible.
  return esp_ota_get_next_update_partition(NULL) != NULL;
}

void otaStarting(const char *how) {
  Serial.printf("OTA update started (%s) - don't power off\n", how);
}

// ------------------------------------------------------- OTA: Arduino IDE
// Matter on ESP32 owns the device's mDNS responder (it sets the hostname and
// advertises _matter._tcp). ArduinoOTA's own MDNS.begin() would overwrite
// that and break Matter discovery, so ArduinoOTA's mDNS is turned off and we
// add just the "_arduino._tcp" advert to Matter's responder ourselves. Re-checked
// periodically because the responder can be restarted on Wi-Fi reconnects.
#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)

void advertiseIdeOta() {
  if (!otaAvailable || WiFi.status() != WL_CONNECTED) return;
  if (mdns_service_exists("_arduino", "_tcp", NULL)) return;
  mdns_txt_item_t txt[4] = {
    {(char *)"board",       (char *)STR(ARDUINO_VARIANT)},
    {(char *)"tcp_check",   (char *)"no"},
    {(char *)"ssh_upload",  (char *)"no"},
    {(char *)"auth_upload", (char *)"yes"},
  };
  // Fails harmlessly (and is retried) if Matter hasn't started mDNS yet.
  mdns_service_add(HOSTNAME, "_arduino", "_tcp", OTA_PORT, txt, 4);
}

void setupIdeOta() {
  ArduinoOTA.setPort(OTA_PORT);
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(otaPass.c_str());
  ArduinoOTA.setMdnsEnabled(false);  // see comment above advertiseIdeOta()
  ArduinoOTA.onStart([]() { otaStarting("Arduino IDE"); });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static int lastPct = -1;
    int pct = total ? (int)(done * 100ULL / total) : 0;
    if (pct / 10 != lastPct / 10) Serial.printf("OTA %d%%\n", pct);
    lastPct = pct;
  });
  ArduinoOTA.onEnd([]() { Serial.println("OTA done - rebooting into new firmware"); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("OTA failed (error %u)\n", e); });
  ArduinoOTA.begin();
}

// ----------------------------------------------------------- OTA: browser
bool webUploadAuthorised = false;

const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head>
<meta name="viewport" content="width=device-width,initial-scale=1"><title>LED Dimmer</title>
<style>body{font-family:system-ui,sans-serif;max-width:32rem;margin:2rem auto;padding:0 1rem}
code{background:#eee;padding:.1rem .3rem;border-radius:3px}button{padding:.5rem 1rem}</style></head><body>
<h2>LED Dimmer</h2><p>Firmware <code>%VER%</code> &middot; Matter %MATTER%</p>
<h3>Firmware update</h3>
<p>In Arduino IDE use <b>Sketch &gt; Export Compiled Binary</b>, then pick the <code>.ino.bin</code> file
(not <code>.merged.bin</code> or <code>.bootloader.bin</code>).</p>
<form method="POST" action="/update" enctype="multipart/form-data">
<input type="file" name="firmware" accept=".bin" required> <button>Update</button></form>
</body></html>)HTML";

bool requireWebAuth() {
  if (web.authenticate(WEB_USER, otaPass.c_str())) return true;
  web.requestAuthentication(BASIC_AUTH, "LED Dimmer");
  return false;
}

void setupWebOta() {
  web.on("/", HTTP_GET, []() {
    if (!requireWebAuth()) return;
    String page = FPSTR(WEB_PAGE);
    page.replace("%VER%", FW_VERSION);
    page.replace("%MATTER%", (matterStarted && Matter.isDeviceCommissioned()) ? "paired" : "not paired");
    web.send(200, "text/html", page);
  });

  web.on("/update", HTTP_POST,
    // Runs after the upload finishes.
    []() {
      if (!requireWebAuth()) return;
      bool ok = webUploadAuthorised && !Update.hasError();
      web.sendHeader("Connection", "close");
      web.send(ok ? 200 : 500, "text/plain",
               ok ? "Update OK - rebooting into new firmware. This page can be closed."
                  : String("Update FAILED: ") + Update.errorString());
      if (ok) {
        Serial.println("Web OTA done - rebooting into new firmware");
        delay(500);
        ESP.restart();
      }
    },
    // Runs for each chunk of the uploaded file.
    []() {
      HTTPUpload &up = web.upload();
      if (up.status == UPLOAD_FILE_START) {
        webUploadAuthorised = web.authenticate(WEB_USER, otaPass.c_str());
        if (!webUploadAuthorised) return;
        otaStarting("web browser");
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) Update.printError(Serial);
      } else if (!webUploadAuthorised) {
        return;
      } else if (up.status == UPLOAD_FILE_WRITE) {
        if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
      } else if (up.status == UPLOAD_FILE_END) {
        if (!Update.end(true)) Update.printError(Serial);  // true = size wasn't known up front
      } else if (up.status == UPLOAD_FILE_ABORTED) {
        Update.abort();
        Serial.println("Web OTA aborted");
      }
    });

  web.onNotFound([]() { web.send(404, "text/plain", "Not found"); });
  web.begin();
}

// --------------------------------------------------------------------- Wi-Fi
// Disable ESP32 Wi-Fi power saving ("modem sleep") whenever we (re)connect.
// With it on (the ESP32 default) the radio dozes between router beacons and
// drops mDNS queries and controller keep-alives, so the Home app shows
// "Not responding" even though the device is on the network.
void watchWifi() {
  static bool wasConnected = false;
  bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected && !wasConnected) {
    WiFi.setSleep(false);
    Serial.printf("Wi-Fi connected, IP %s (RSSI %d dBm) - power save disabled\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else if (!connected && wasConnected) {
    Serial.println("Wi-Fi lost - reconnecting automatically");
  }
  wasConnected = connected;
}

// --------------------------------------------------------------------- setup
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n\nArduinoSmartDimmer v%s (Matter)\n", FW_VERSION);

  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  prefs.begin("dimmer", false);
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("wpass", "");
  otaPass  = prefs.getString("otapass", "");

  // Restore the last light state straight away so a power blip doesn't leave
  // the room dark while Wi-Fi and Matter start up.
  curOn         = prefs.getBool("on", true);
  curBrightness = prefs.getUChar("bri", 128);
  ledcAttach(PWM_PIN, PWM_FREQ_HZ, PWM_BITS);
  applyOutput(curOn, curBrightness);

  // Matter on classic ESP32 commissions over the existing Wi-Fi network, so
  // the board must be on Wi-Fi before Matter starts.
  if (!wifiSsid.length()) {
    Serial.println("No Wi-Fi saved. Type W and press Enter to set it up.");
    while (true) {  // only Serial setup is possible until Wi-Fi is known
      pollConsole();
      delay(10);
    }
  }

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
#if CONFIG_LWIP_IPV6
  WiFi.enableIPv6(true);  // Matter uses IPv6 on the local network
#endif
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  Serial.printf("Connecting to Wi-Fi \"%s\" (type W to change)", wifiSsid.c_str());
  uint32_t lastDot = 0;
  while (WiFi.status() != WL_CONNECTED) {
    pollConsole();
    if (millis() - lastDot > 1000) { Serial.print('.'); lastDot = millis(); }
    delay(10);
  }
  Serial.println();
  watchWifi();

  // ---- Matter
  DimmableLight.begin(curOn, curBrightness);
  DimmableLight.onChange(onLightChange);

  Matter.setVendorName("ArduinoSmartDimmer");
  Matter.setProductName(DEVICE_NAME);
  Matter.setDeviceName(DEVICE_NAME);
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 3, 13)
  // Firmware version shown in Matter apps - only available in board package 3.3.13+.
  Matter.setSoftwareVersion(FW_VERSION_NUM);
  Matter.setSoftwareVersionString(FW_VERSION);
#endif
  Matter.onEvent([](matterEvent_t ev, const chip::DeviceLayer::ChipDeviceEvent *) {
    if (ev == MATTER_COMMISSIONING_COMPLETE) pairingDone = true;
    if (ev == MATTER_FAIL_SAFE_TIMER_EXPIRED && !wasCommissioned) pairingTimedOut = true;
  });
  Matter.begin();
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 3, 13)
  matterStarted = Matter.isStackStarted();
#else
  matterStarted = true;  // 3.3.12 has no public "did it start" check
#endif
  if (!matterStarted) {
    Serial.println("ERROR: Matter failed to start. Check Tools > Partition Scheme (see top of sketch).");
  } else {
    wasCommissioned = Matter.isDeviceCommissioned();
    DimmableLight.updateAccessory();  // push restored state through onLightChange
  }

  // ---- OTA
  if (!otaPass.length()) {
    Serial.println("OTA disabled until you set a password: type O and press Enter.");
  } else if (!hasOtaSlot()) {
    Serial.println("OTA disabled: this partition scheme has only one app slot (see top of sketch).");
  } else {
    otaAvailable = true;
    setupIdeOta();
    setupWebOta();
  }

  printStatus();
}

// ---------------------------------------------------------------------- loop
void loop() {
  pollConsole();
  pollBootButton();
  watchWifi();
  saveStateIfSettled();

  if (otaAvailable) {
    ArduinoOTA.handle();
    web.handleClient();
    static uint32_t lastAdvert = 0;
    if (millis() - lastAdvert > 10000) {
      lastAdvert = millis();
      advertiseIdeOta();
    }
  }

  // If the light was removed from its last Matter controller (D command, BOOT
  // button, or deleted in a Home app), reboot so it comes back up ready to pair.
  // wasCommissioned only becomes true once pairing has FULLY finished, so a
  // half-finished attempt that times out doesn't trigger this.
  if (matterStarted) {
    if (pairingDone) {
      pairingDone = false;
      wasCommissioned = true;
      Serial.println("Matter: paired successfully!");
    }
    if (pairingTimedOut) {
      pairingTimedOut = false;
      Serial.println("Matter: pairing didn't finish (controller never confirmed it). Still ready to pair - try again.");
      Serial.println("  Usual cause: your controller can't reach the light over IPv6/mDNS. In Home Assistant check");
      Serial.println("  Settings > System > Network has IPv6 enabled, and that the light and HA are on the same network.");
    }
    if (wasCommissioned && !Matter.isDeviceCommissioned()) {
      Serial.println("Matter pairing removed - rebooting into pairing mode");
      delay(500);
      ESP.restart();
    }
  }

  delay(5);
}
