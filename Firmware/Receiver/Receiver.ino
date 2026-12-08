/*
   RePOS — Receiver (ESP32 24/7 Hardened)
   Receiver is a part of RePOS ecosystem which was released on 08/10/2026
   Initial, Receiver is built using an ESP8266, which retrieves data from 
  LibreHardwareMonitor (LHM) and hosts a web dashboard. It communicates 
  with the Sender via the ESP-NOW protocol, enabling remote power control 
  (turning the computer on or off). The Receiver manages a 16x2 I2C LCD, 
  a BMP280 sensor, and an opto-isolated relay. The web dashboard displays 
  various metrics—including CPU, GPU, and case temperatures; CPU and GPU 
  power consumption; total DC power; estimated AC power (calculated using 
  a non-linear model); air pressure; system efficiency; fan speeds; and 
  voltage levels. It also supports over-the-air (OTA) firmware updates 
  directly through the web interface (provided the code is compatible with 
  the Monitor/Receiver architecture I’ve developed or modified to include OTA 
  functionality). Additionally, the dashboard allows for controlling the LCD 
  backlight and the computer’s power state, monitoring the MCU’s health, viewing 
  error logs for troubleshooting, and customizing the interface—such as adjusting 
  colors and font sizes. For security, the system requires a password to prevent 
  unauthorized users on the local network (LAN) from accessing RePOS system, 
  controlling the hardware, or retrieving sensitive system information. However, 
  after some testing, I found ESP8266 to be quite underpowered. Even after 
  optimizing it to keep fragmentation to a minimum—around 3% — data packets from 
  RePOS app would still cause it to become congested after just a few ON/OFF cycles.
   It would occasionally freeze, and both the Monitor and the web interface would 
   intermittently show MCU OFFLINE. Consequently, I decided to switch 
   to the ESP32 Dev Module (for both the Monitor and the Receiver).
   Author: Chu Xuan Hong (Chu Xuân Hồng)
*/
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Adafruit_BMP280.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_timer.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include <math.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>
static_assert(sizeof(time_t) >= 8, "Use ESP32 Board Core 3.x (64-bit time_t)!");
// ======================== WIFI & SECURITY CONFIG ========================
const char* WIFI_SSID = "YOUR_WIFI_SSID"; // Enter your wifi name
const char* WIFI_PASS = "YOUR_WIFI_PASS"; // Enter your wifi password 
// Single password for Web Dashboard & OTA (/update)
const char* WEB_AUTH_PASS = "YOUR_OTA_PASS"; // Set new password for yours
// Secret API key for Wi-Fi HTTP Sender (POST /pc/power)
const char* SENDER_API_KEY = "CHANGE_ME_API_KEY"; //Set your new API key
// Enforce static IP allowlist for PC telemetry (/data) & Monitor polling (/summary)
#define ENFORCE_PC_IP      true
#define ENFORCE_MONITOR_IP true
IPAddress pcAllowedIP(192, 168, 1, 12);       // Static IP of the PC
IPAddress monitorAllowedIP(192, 168, 1, 116); // Static IP of the Monitor
// ESP-NOW shared secret key (if using ESP-NOW in parallel)
const uint8_t ESPNOW_SECRET[8] = {
  0x52, 0x45, 0x50, 0x32, 0x9A, 0x4F, 0x71, 0xC8 
};
#define CHECK_SENDER_MAC false
const uint8_t ALLOWED_SENDER_MAC[6] = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
// STATIC IP CONFIGURATION
IPAddress local_IP(192, 168, 1, 115);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
IPAddress primaryDNS(192, 168, 1, 1);
// HARDWARE CONFIGURATION (ADJUST TO MATCH YOUR RELAY/OPTO WIRING)
#define SDA_PIN 21
#define SCL_PIN 22
#define OPTO_PIN 26            // GPIO 26
#define RELAY_OFF LOW          // LOW/HIGH (active-high) or HIGH/LOW (active-low)
#define RELAY_ON  HIGH
#define ESPNOW_CHANNEL 8
#define PULSE_MS 600
#define MAX_PENDING_COMMANDS 1
// NVS PERSISTENT STORAGE
#define SETTINGS_MAGIC 0x52455033UL // "REP3"
struct PersistentSettings {
  uint32_t magic;
  uint8_t lcdEnabled;
  uint8_t transparency;
  uint8_t fontSize;
  uint8_t filterMask;
  char themeMode[12];
  char bg[8];
  char panel[8];
  char text[8];
  char muted[8];
  char accent[8];
};
PersistentSettings appSettings;
PersistentSettings storedSettings;
Preferences prefs;
WebServer server(80);
LiquidCrystal_I2C lcd(0x27, 16, 2);
Adafruit_BMP280 bmp;
DynamicJsonDocument pcDoc(12288);
static char rxInBuf[9600];
static char latestJsonBuf[10240] = "{\"sensors\":[]}";
static size_t latestJsonLen = 14;
inline void safeWdtReset() {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  if (esp_task_wdt_status(NULL) == ESP_OK) esp_task_wdt_reset();
#else
  esp_task_wdt_reset();
#endif
}
bool bmpAvailable = false;
uint8_t bmpFailCount = 0;
char macStr[18]         = "00:00:00:00:00:00";
char ipStr[16]          = "0.0.0.0";
char gwStr[16]          = "0.0.0.0";
char monitorIpStr[16]   = "0.0.0.0";
char resetReasonStr[48] = "Unknown";
int64_t nowMs() {
  return esp_timer_get_time() / 1000LL;
}
int64_t lastMonitorSeenMs = -1;
int64_t lastPcDataMs      = -1;
int64_t lastBmpReadMs     = 0;
int64_t lastLcdPageMs     = 0;
int64_t pulseStartMs      = 0;
int64_t otaLastChunkMs    = 0;
// PERMANENT SESSION COOKIE AUTH (Valid until ESP32 reboot/reflash or Sign Out)
#define MAX_SESSIONS 6
struct AuthSession {
  bool active;
  char token[33];
};
AuthSession sessions[MAX_SESSIONS];
uint8_t sessionNextSlot = 0;
uint8_t loginFailCount = 0;
int64_t loginLockUntilMs = 0;
// ESP-NOW & POWER SWITCH STATE
portMUX_TYPE cmdMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint8_t pendingCommands = 0;
volatile uint32_t powerEventSeq = 0;
volatile bool dbgRxFlag = false;
volatile uint8_t dbgRxLen = 0;
volatile bool dbgRxValid = false;
volatile uint8_t dbgRxMac[6] = {0};
bool pulseActive = false;
bool espNowAvailable = false;
// SENSOR (BMP280) & TELEMETRY STATE
float ambientTemp = NAN;
float pressureHpa = NAN;
uint8_t lcdPage = 0;
bool lcdEnabled = true;
float cpuPowerWatts = NAN;
float gpuPowerWatts = NAN;
float totalPowerWatts = NAN;
float dcOutputWatts = NAN;
float realPowerWatts = NAN;
float psuEfficiency = NAN;
float cpuCoreMaxTemp = NAN;
float gpuCoreTemp = NAN;
const float PSU_RATED_WATTS = 1000.0;
const float CASE_FANS_WATTS = 40.0;
const float RAM_WATTS = 10.0;
const float COOLER_WATTS = 6.0;
const float HDD_WATTS = 9.0;
const float SATA_SSD_WATTS = 4.5;
const float NVME_WATTS = 6.0;
const float OTHER_WATTS = 50.0;
const float OTHER_DC_WATTS =
    CASE_FANS_WATTS + RAM_WATTS + COOLER_WATTS +
    HDD_WATTS + SATA_SSD_WATTS + NVME_WATTS + OTHER_WATTS;
const float PSU_LOAD_POINTS[] = {
  5, 10, 20, 30, 40, 50,
  60, 70, 80, 90, 100, 110
};
const float PSU_EFF_POINTS[] = {
  83.38, 88.81, 91.80, 92.78,
  92.95, 92.81, 92.49, 92.19,
  91.79, 91.49, 91.17, 90.82
};
const int PSU_POINTS_COUNT =
    sizeof(PSU_LOAD_POINTS) / sizeof(PSU_LOAD_POINTS[0]);
// ALERT RING BUFFER (64-bit uptime safe for multi-year operation)
enum RxErrCode : uint8_t {
  ERR_NONE = 0,
  ERR_RX_REBOOT_WDT  = 1,
  ERR_RX_WIFI_DROP   = 2,
  ERR_RX_BMP280_FAIL = 3,
  ERR_RX_HEAP_LOW    = 4,
  ERR_RX_PAYLOAD_503 = 5,
  ERR_RX_ESPNOW_CH   = 6,
  ERR_PC_OFFLINE     = 7,
  ERR_TEMP_CRIT      = 8,
  ERR_PWR_CRIT       = 9,
  ERR_AUTH_LOGIN_OK  = 10,
  ERR_AUTH_BRUTE_5X  = 11
};
struct AlertEvent {
  uint8_t  code;
  uint8_t  count;
  uint64_t lastUptimeSec;
  char     detail[32];
};
#define MAX_EVENTS 16
AlertEvent eventLog[MAX_EVENTS];
uint8_t  eventCount = 0;
uint8_t  eventHead  = 0;
uint16_t errUnread  = 0;
uint32_t errSeq     = 0;
uint64_t getUptimeSeconds() {
  return (uint64_t)(esp_timer_get_time() / 1000000ULL);
}
void pushEvent(uint8_t code, const char* detail = "") {
  if (code == ERR_NONE) return;
  char clean[32];
  strlcpy(clean, detail ? detail : "", sizeof(clean));
  for (size_t i = 0; clean[i]; i++) {
    if (clean[i] == '"' || clean[i] == '\\' || clean[i] < 0x20) clean[i] = ' ';
  }
  uint64_t nowSec = getUptimeSeconds();
  if (eventCount > 0) {
    uint8_t lastIdx = (eventHead + MAX_EVENTS - 1) % MAX_EVENTS;
    if (eventLog[lastIdx].code == code && strcmp(eventLog[lastIdx].detail, clean) == 0) {
      if (eventLog[lastIdx].count < 255) eventLog[lastIdx].count++;
      eventLog[lastIdx].lastUptimeSec = nowSec;
      errSeq++;
      return;
    }
  }
  AlertEvent ev;
  ev.code = code;
  ev.count = 1;
  ev.lastUptimeSec = nowSec;
  strlcpy(ev.detail, clean, sizeof(ev.detail));
  eventLog[eventHead] = ev;
  eventHead = (eventHead + 1) % MAX_EVENTS;
  if (eventCount < MAX_EVENTS) eventCount++;
  if (errUnread < 999) errUnread++;
  errSeq++;
}
// CLIENT TAG HELPER
void buildClientTag(char* out, size_t outSize) {
  IPAddress ip = server.client().remoteIP();
  const char* os = "Device";
  if (server.hasHeader("User-Agent")) {
    const String& ua = server.header("User-Agent");
    if (ua.indexOf("Android") >= 0)         os = "Android";
    else if (ua.indexOf("iPhone") >= 0)     os = "iPhone";
    else if (ua.indexOf("iPad") >= 0)       os = "iPad";
    else if (ua.indexOf("Windows") >= 0)    os = "Windows";
    else if (ua.indexOf("Macintosh") >= 0)  os = "Mac";
    else if (ua.indexOf("Linux") >= 0)      os = "Linux";
  }
  snprintf(out, outSize, "%u.%u.%u.%u (%s)", ip[0], ip[1], ip[2], ip[3], os);
}
// SECURITY HELPERS
bool isTrustedPc() {
#if ENFORCE_PC_IP
  return server.client().remoteIP() == pcAllowedIP;
#else
  return true;
#endif
}
bool isTrustedMonitor() {
#if ENFORCE_MONITOR_IP
  return server.client().remoteIP() == monitorAllowedIP;
#else
  return true;
#endif
}
bool isTrustedSenderKey() {
  return server.hasHeader("X-Sender-Key") &&
         server.header("X-Sender-Key") == SENDER_API_KEY;
}
bool extractCookieSid(const String& cookieHdr, char* out, size_t outSize) {
  if (cookieHdr.length() == 0 || outSize < 33) return false;
  const char* s = cookieHdr.c_str();
  const char* key = "repos_sid=";
  const size_t keyLen = 10;
  const char* p = s;
  while ((p = strstr(p, key)) != nullptr) {
    if (p == s || *(p - 1) == ';' || *(p - 1) == ' ') {
      p += keyLen;
      size_t i = 0;
      while (p[i] && p[i] != ';' && p[i] != ' ' && i < outSize - 1) {
        out[i] = p[i];
        i++;
      }
      out[i] = '\0';
      return (i == 32);
    }
    p += keyLen;
  }
  return false;
}
int findValidSessionIndex() {
  if (!server.hasHeader("Cookie")) return -1;
  char sid[33];
  if (!extractCookieSid(server.header("Cookie"), sid, sizeof(sid))) return -1;
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (sessions[i].active && strcmp(sessions[i].token, sid) == 0) {
      return i;
    }
  }
  return -1;
}
bool hasValidSession() {
  return findValidSessionIndex() >= 0;
}
void createNewSession(char* outToken) {
  for (int i = 0; i < 4; i++) {
    uint32_t r = esp_random();
    snprintf(outToken + i * 8, 9, "%08lx", (unsigned long)r);
  }
  outToken[32] = '\0';
  int slot = -1;
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (!sessions[i].active) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    slot = sessionNextSlot;
    sessionNextSlot = (sessionNextSlot + 1) % MAX_SESSIONS;
  }
  sessions[slot].active = true;
  strlcpy(sessions[slot].token, outToken, sizeof(sessions[slot].token));
}
bool requireAdminApi() {
  if (hasValidSession()) return true;
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.send(401, "application/json", "{\"ok\":false,\"error\":\"Unauthorized\"}");
  return false;
}
bool requireAdminOrMonitorApi() {
  if (isTrustedMonitor() || hasValidSession()) return true;
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.send(401, "application/json", "{\"ok\":false,\"error\":\"Unauthorized\"}");
  return false;
}
// RESET REASON HELPER
void initResetReason() {
  esp_reset_reason_t r = esp_reset_reason();
  switch (r) {
    case ESP_RST_POWERON:  strlcpy(resetReasonStr, "Power-On Reset", sizeof(resetReasonStr)); break;
    case ESP_RST_EXT:      strlcpy(resetReasonStr, "External Pin Reset", sizeof(resetReasonStr)); break;
    case ESP_RST_SW:       strlcpy(resetReasonStr, "Software Reset", sizeof(resetReasonStr)); break;
    case ESP_RST_PANIC:    strlcpy(resetReasonStr, "Exception / Panic Reboot", sizeof(resetReasonStr)); pushEvent(ERR_RX_REBOOT_WDT); break;
    case ESP_RST_INT_WDT:  strlcpy(resetReasonStr, "Interrupt Watchdog Reboot", sizeof(resetReasonStr)); pushEvent(ERR_RX_REBOOT_WDT); break;
    case ESP_RST_TASK_WDT: strlcpy(resetReasonStr, "Task Watchdog Reboot", sizeof(resetReasonStr)); pushEvent(ERR_RX_REBOOT_WDT); break;
    case ESP_RST_WDT:      strlcpy(resetReasonStr, "RTC Watchdog Reboot", sizeof(resetReasonStr)); pushEvent(ERR_RX_REBOOT_WDT); break;
    case ESP_RST_BROWNOUT: strlcpy(resetReasonStr, "Brownout Reset (Low 5V/3.3V!)", sizeof(resetReasonStr)); pushEvent(ERR_RX_REBOOT_WDT); break;
    default:               strlcpy(resetReasonStr, "Other Reset", sizeof(resetReasonStr)); break;
  }
}
// ZERO-ALLOCATION & CASE-INSENSITIVE JSON HELPERS
bool strContainsCI(const char* haystack, const char* needle) {
  if (!haystack || !needle || !*needle) return false;
  for (const char* h = haystack; *h; h++) {
    const char* a = h;
    const char* b = needle;
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
      a++;
      b++;
    }
    if (!*b) return true;
  }
  return false;
}
float variantToFloat(JsonVariantConst v) {
  if (v.isNull()) return NAN;
  if (v.is<float>() || v.is<int>() || v.is<double>()) {
    float f = v.as<float>();
    return isfinite(f) ? f : NAN;
  }
  if (v.is<const char*>()) {
    const char* s = v.as<const char*>();
    if (s && s[0] != '\0') {
      char* endPtr;
      float f = strtof(s, &endPtr);
      if (endPtr != s && isfinite(f)) return f;
    }
  }
  return NAN;
}
JsonVariantConst getMemberCI(JsonObjectConst obj, const char* target) {
  for (JsonPairConst pair : obj) {
    if (strcasecmp(pair.key().c_str(), target) == 0) {
      return pair.value();
    }
  }
  return JsonVariantConst();
}
float findSensorRecursive(JsonVariantConst node, const char* targetName, int depth = 0) {
  if (depth > 15) return NAN;
  if (node.is<JsonObjectConst>()) {
    JsonObjectConst obj = node.as<JsonObjectConst>();
    JsonVariantConst nameValue = getMemberCI(obj, "name");
    if (nameValue.isNull()) nameValue = getMemberCI(obj, "sensorName");
    if (nameValue.is<const char*>()) {
      if (strcasecmp(nameValue.as<const char*>(), targetName) == 0) {
        JsonVariantConst value = getMemberCI(obj, "value");
        if (value.isNull()) value = getMemberCI(obj, "ValueFormatted");
        float result = variantToFloat(value);
        if (isfinite(result)) return result;
      }
    }
    for (JsonPairConst pair : obj) {
      float result = findSensorRecursive(pair.value(), targetName, depth + 1);
      if (isfinite(result)) return result;
    }
  } else if (node.is<JsonArrayConst>()) {
    for (JsonVariantConst item : node.as<JsonArrayConst>()) {
      float result = findSensorRecursive(item, targetName, depth + 1);
      if (isfinite(result)) return result;
    }
  }
  return NAN;
}
// SETTINGS PERSISTENCE HELPERS (Flash wear-leveled: writes ONLY on user Save)
bool isValidHexColor(const char* s) {
  if (!s || strlen(s) != 7 || s[0] != '#') return false;
  for (int i = 1; i < 7; i++) {
    if (!isxdigit((unsigned char)s[i])) return false;
  }
  return true;
}
void setDefaultSettings() {
  appSettings.magic = SETTINGS_MAGIC;
  appSettings.lcdEnabled = 1;
  appSettings.transparency = 0;
  appSettings.fontSize = 14;
  appSettings.filterMask = 0x1F;
  strlcpy(appSettings.themeMode, "dark", sizeof(appSettings.themeMode));
  strlcpy(appSettings.bg, "#0b1120", sizeof(appSettings.bg));
  strlcpy(appSettings.panel, "#151f30", sizeof(appSettings.panel));
  strlcpy(appSettings.text, "#e8eef8", sizeof(appSettings.text));
  strlcpy(appSettings.muted, "#93a4bb", sizeof(appSettings.muted));
  strlcpy(appSettings.accent, "#60a5fa", sizeof(appSettings.accent));
}
void saveSettings() {
  appSettings.magic = SETTINGS_MAGIC;
  appSettings.lcdEnabled = lcdEnabled ? 1 : 0;
  if (memcmp(&storedSettings, &appSettings, sizeof(PersistentSettings)) != 0) {
    prefs.putBytes("cfg", &appSettings, sizeof(PersistentSettings));
    storedSettings = appSettings;
  }
}
void loadSettings() {
  prefs.begin("repos", false);
  size_t len = prefs.getBytes("cfg", &appSettings, sizeof(PersistentSettings));
  bool validFont = (appSettings.fontSize == 12 || appSettings.fontSize == 14 ||
                    appSettings.fontSize == 16 || appSettings.fontSize == 18);
  if (len != sizeof(PersistentSettings) ||
      appSettings.magic != SETTINGS_MAGIC ||
      appSettings.transparency > 100 ||
      !validFont ||
      !isValidHexColor(appSettings.bg) ||
      !isValidHexColor(appSettings.panel) ||
      !isValidHexColor(appSettings.text) ||
      !isValidHexColor(appSettings.muted) ||
      !isValidHexColor(appSettings.accent)) {
    setDefaultSettings();
    prefs.putBytes("cfg", &appSettings, sizeof(PersistentSettings));
    Serial.println(F("NVS initialized with default settings"));
  } else {
    Serial.println(F("Settings loaded from NVS"));
  }
  storedSettings = appSettings;
  lcdEnabled = (appSettings.lcdEnabled != 0);
}
// I2C BUS RECOVERY
void initI2CBus() {
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);
  Wire.setTimeOut(50);
}
void recoverI2CBus() {
  Wire.end();
  pinMode(SDA_PIN, INPUT_PULLUP);
  pinMode(SCL_PIN, OUTPUT);
  for (int i = 0; i < 9; i++) {
    digitalWrite(SCL_PIN, LOW);
    delayMicroseconds(10);
    digitalWrite(SCL_PIN, HIGH);
    delayMicroseconds(10);
  }
  initI2CBus();
  lcd.init();
  if (lcdEnabled) lcd.backlight();
  else lcd.noBacklight();
  bmpAvailable = bmp.begin(0x76) || bmp.begin(0x77);
  bmpFailCount = 0;
  Serial.printf("I2C bus recovered. BMP280=%s\n", bmpAvailable ? "OK" : "MISSING");
}
// LCD HELPERS
void lcdLine(byte row, const char* text) {
  char buf[17];
  size_t len = strlen(text);
  for (size_t i = 0; i < 16; i++) {
    buf[i] = (i < len) ? text[i] : ' ';
  }
  buf[16] = '\0';
  lcd.setCursor(0, row);
  lcd.print(buf);
}
void showLcdPage() {
  char line1[17];
  char line2[17];
  int64_t now = nowMs();
  bool pcLive = (lastPcDataMs >= 0 && (now - lastPcDataMs) <= 8000LL);
  switch (lcdPage) {
    case 0:
      strlcpy(line1, "CPU Power", sizeof(line1));
      if (pcLive && isfinite(cpuPowerWatts)) snprintf(line2, sizeof(line2), "%.1f W", cpuPowerWatts);
      else strlcpy(line2, "Waiting for PC", sizeof(line2));
      break;
    case 1:
      strlcpy(line1, "GPU Power", sizeof(line1));
      if (pcLive && isfinite(gpuPowerWatts)) snprintf(line2, sizeof(line2), "%.1f W", gpuPowerWatts);
      else strlcpy(line2, "Waiting for PC", sizeof(line2));
      break;
    case 2:
      strlcpy(line1, "CPU + GPU Total", sizeof(line1));
      if (pcLive && isfinite(totalPowerWatts)) snprintf(line2, sizeof(line2), "%.1f W", totalPowerWatts);
      else strlcpy(line2, "Waiting for PC", sizeof(line2));
      break;
    case 3:
      strlcpy(line1, "Real Power AC", sizeof(line1));
      if (pcLive && isfinite(realPowerWatts)) snprintf(line2, sizeof(line2), "%.1f W EST", realPowerWatts);
      else strlcpy(line2, "Waiting for PC", sizeof(line2));
      break;
    case 4:
      if (isfinite(ambientTemp)) snprintf(line1, sizeof(line1), "Temp: %.1f C", ambientTemp);
      else strlcpy(line1, "Temp: --.- C", sizeof(line1));
      if (isfinite(pressureHpa)) snprintf(line2, sizeof(line2), "Pres: %.1f hPa", pressureHpa);
      else strlcpy(line2, "Pres: ---- hPa", sizeof(line2));
      break;
    default:
      lcdPage = 0;
      strlcpy(line1, "CPU Power", sizeof(line1));
      if (pcLive && isfinite(cpuPowerWatts)) snprintf(line2, sizeof(line2), "%.1f W", cpuPowerWatts);
      else strlcpy(line2, "Waiting for PC", sizeof(line2));
      break;
  }
  lcdLine(0, line1);
  lcdLine(1, line2);
}
// PSU EFFICIENCY CALCULATION
float getPsuEfficiency(float loadPercent) {
  if (!isfinite(loadPercent) || PSU_RATED_WATTS <= 0) return NAN;
  if (loadPercent <= PSU_LOAD_POINTS[0]) return PSU_EFF_POINTS[0];
  if (loadPercent >= PSU_LOAD_POINTS[PSU_POINTS_COUNT - 1]) {
    return PSU_EFF_POINTS[PSU_POINTS_COUNT - 1];
  }
  for (int i = 0; i < PSU_POINTS_COUNT - 1; i++) {
    float x0 = PSU_LOAD_POINTS[i];
    float x1 = PSU_LOAD_POINTS[i + 1];
    if (loadPercent >= x0 && loadPercent <= x1) {
      float y0 = PSU_EFF_POINTS[i];
      float y1 = PSU_EFF_POINTS[i + 1];
      return y0 + ((loadPercent - x0) / (x1 - x0)) * (y1 - y0);
    }
  }
  return NAN;
}
void calculateRealPower(JsonDocument &doc) {
  cpuPowerWatts = doc["cpuPowerWatts"] | NAN;
  gpuPowerWatts = doc["gpuPowerWatts"] | NAN;
  if (!isfinite(cpuPowerWatts) || !isfinite(gpuPowerWatts) ||
      cpuPowerWatts < 0 || gpuPowerWatts < 0) {
    totalPowerWatts = NAN;
    dcOutputWatts = NAN;
    realPowerWatts = NAN;
    psuEfficiency = NAN;
    doc["totalPowerWatts"] = nullptr;
    doc["dcOutputWatts"] = nullptr;
    doc["realPowerWatts"] = nullptr;
    doc["psuEfficiencyPercent"] = nullptr;
    return;
  }
  totalPowerWatts = cpuPowerWatts + gpuPowerWatts;
  doc["totalPowerWatts"] = totalPowerWatts;
  dcOutputWatts = totalPowerWatts + OTHER_DC_WATTS;
  float loadPercent = (dcOutputWatts / PSU_RATED_WATTS) * 100.0;
  psuEfficiency = getPsuEfficiency(loadPercent);
  if (!isfinite(psuEfficiency) || psuEfficiency <= 0) {
    realPowerWatts = NAN;
    doc["dcOutputWatts"] = dcOutputWatts;
    doc["realPowerWatts"] = nullptr;
    doc["psuEfficiencyPercent"] = nullptr;
    return;
  }
  realPowerWatts = dcOutputWatts / (psuEfficiency / 100.0);
  doc["dcOutputWatts"] = dcOutputWatts;
  doc["realPowerWatts"] = realPowerWatts;
  doc["psuEfficiencyPercent"] = psuEfficiency;
}
bool writeClientAll(WiFiClient& client, const uint8_t* data, size_t len) {
  size_t sent = 0;
  int64_t lastProgress = nowMs();
  while (sent < len) {
    if (!client.connected()) return false;
    size_t chunk = len - sent;
    if (chunk > 1024) chunk = 1024;
    size_t w = client.write(data + sent, chunk);
    if (w > 0) {
      sent += w;
      lastProgress = nowMs();
    } else {
      if (nowMs() - lastProgress > 1500) return false;
      delay(1);
    }
    safeWdtReset();
  }
  return true;
}
// CUSTOM DARK LOGIN PAGE (Password-Only, Clean SCADA Style)
const char LOGIN_HTML[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="theme-color" content="#0b1120">
<link rel="icon" type="image/svg+xml" href="/favicon.svg">
<title>RePOS — Sign In</title>
<style>
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:grid;place-items:center;padding:20px;background:radial-gradient(circle at top right,#152137,#0b1120 55%);color:#e8eef8;font-family:Inter,"Segoe UI",system-ui,-apple-system,sans-serif}
.card{width:100%;max-width:400px;padding:26px 24px;border-radius:16px;border:1px solid #29374c;background:rgba(21,31,48,.96);box-shadow:0 24px 64px rgba(0,0,0,.55)}
.brand{display:flex;align-items:center;gap:13px;margin-bottom:20px;padding-bottom:16px;border-bottom:1px solid #29374c}
.badge{width:44px;height:44px;flex:0 0 44px;display:grid;place-items:center;border-radius:12px;background:rgba(16,41,30,1);border:1px solid #216b48;color:#4ade80;font-size:1.45rem;box-shadow:0 0 20px rgba(74,222,128,.14)}
h1{margin:0;font-size:1.15rem;font-weight:750;letter-spacing:-.01em}
.sub{margin-top:2px;font-size:.78rem;color:#93a4bb}
.field{margin-bottom:16px}
label{display:block;font-size:.73rem;font-weight:700;text-transform:uppercase;letter-spacing:.05em;color:#93a4bb;margin-bottom:7px}
.pw-wrap{position:relative}
input{width:100%;padding:12px 48px 12px 14px;border-radius:10px;border:1px solid #29374c;background:#0b1120;color:#e8eef8;font:inherit;font-size:.95rem;outline:none;transition:border-color .15s,box-shadow .15s}
input:focus{border-color:#60a5fa;box-shadow:0 0 0 3px rgba(96,165,250,.15)}
.eye{position:absolute;right:8px;top:50%;transform:translateY(-50%);border:0;background:transparent;color:#93a4bb;cursor:pointer;padding:6px;font-size:.76rem;font-weight:700}
.eye:hover{color:#e8eef8}
.btn{width:100%;padding:11px;border:1px solid #216b48;border-radius:10px;background:rgba(16,41,30,1);color:#4ade80;font:inherit;font-size:.94rem;font-weight:750;cursor:pointer;transition:.15s}
.btn:hover:not(:disabled){filter:brightness(1.15);box-shadow:0 0 20px rgba(74,222,128,.16)}
.btn:disabled{opacity:.55;cursor:not-allowed}
.msg{margin-top:12px;min-height:1.2em;text-align:center;font-size:.82rem;color:#93a4bb}
.msg.err{color:#fb7185}.msg.ok{color:#4ade80}
.foot{margin-top:16px;padding-top:12px;border-top:1px solid #29374c;text-align:center;font-size:.73rem;color:#64748b}
</style>
</head>
<body>
<div class="card">
  <div class="brand">
    <div class="badge">&#8984;</div>
    <div>
      <h1>RePOS SCADA Access</h1>
      <div class="sub">Remote Power Operation &amp; Telemetry</div>
    </div>
  </div>
  <form id="f">
    <div class="field">
      <label for="p">Access Password</label>
      <div class="pw-wrap">
        <input id="p" type="password" placeholder="Enter password" autocomplete="current-password" autofocus required>
        <button type="button" id="togglePw" class="eye" tabindex="-1">SHOW</button>
      </div>
    </div>
    <button class="btn" id="btn" type="submit">Unlock Dashboard</button>
    <div class="msg" id="msg"></div>
  </form>
  <div class="foot"> Author: Chu Xuan Hong</div>
</div>
<script>
const $=id=>document.getElementById(id);
$('togglePw').addEventListener('click',()=>{
  const p=$('p'),show=p.type==='password';
  p.type=show?'text':'password';
  $('togglePw').textContent=show?'HIDE':'SHOW';
});
$('f').addEventListener('submit',async e=>{
  e.preventDefault();
  const btn=$('btn'),msg=$('msg');
  btn.disabled=true;msg.className='msg';msg.textContent='Verifying...';
  try{
    const res=await fetch('/login',{
      method:'POST',
      headers:{'Content-Type':'application/json'},
      body:JSON.stringify({pass:$('p').value})
    });
    const d=await res.json().catch(()=>({}));
    if(res.ok&&d.ok){
      msg.className='msg ok';msg.textContent='Access granted. Loading...';
      location.replace('/');
    }else{
      btn.disabled=false;msg.className='msg err';
      msg.textContent=d.error||('Login failed (HTTP '+res.status+')');
      $('p').select();
    }
  }catch{
    btn.disabled=false;msg.className='msg err';msg.textContent='Connection error. Try again.';
  }
});
</script>
</body>
</html>
)HTML";
// CUSTOM DARK OTA PAGE (/update - Password Only)
const char UPDATE_HTML[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<link rel="icon" type="image/svg+xml" href="/favicon.svg">
<title>RePOS — Receiver OTA</title>
<style>
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:grid;place-items:center;padding:20px;background:radial-gradient(circle at top right,#152137,#0b1120 55%);color:#e8eef8;font-family:Inter,"Segoe UI",system-ui,sans-serif}
.card{width:100%;max-width:460px;padding:24px;border-radius:14px;border:1px solid #29374c;background:#151f30;box-shadow:0 24px 60px rgba(0,0,0,.5)}
.head{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:16px;padding-bottom:14px;border-bottom:1px solid #29374c}
.title{display:flex;align-items:center;gap:10px;font-size:1.1rem;font-weight:750}
.badge{width:34px;height:34px;display:grid;place-items:center;border-radius:9px;background:rgba(16,41,30,1);border:1px solid #216b48;color:#4ade80;font-size:1.1rem}
.back{color:#93a4bb;text-decoration:none;font-size:.82rem;padding:6px 10px;border:1px solid #29374c;border-radius:8px;background:rgba(17,26,41,.7)}
.back:hover{color:#e8eef8;border-color:#60a5fa}
.field{margin-bottom:14px}
label{display:block;font-size:.74rem;font-weight:700;text-transform:uppercase;letter-spacing:.04em;color:#93a4bb;margin-bottom:5px}
input[type=password]{width:100%;padding:10px 12px;border-radius:9px;border:1px solid #29374c;background:#0b1120;color:#e8eef8;font:inherit;font-size:.88rem;outline:none}
input:focus{border-color:#60a5fa}
.drop{position:relative;padding:22px 16px;border:1.5px dashed #3b4f6e;border-radius:11px;background:rgba(11,17,32,.65);text-align:center;cursor:pointer;transition:.15s;margin-bottom:14px}
.drop:hover,.drop.drag{border-color:#4ade80;background:rgba(16,41,30,.35)}
.drop input{position:absolute;inset:0;opacity:0;cursor:pointer}
.drop-main{font-size:.9rem;font-weight:650;color:#e8eef8}
.drop-sub{margin-top:4px;font-size:.76rem;color:#93a4bb}
.bar-wrap{height:10px;border-radius:999px;background:#0b1120;border:1px solid #29374c;overflow:hidden;margin-bottom:10px}
.bar{height:100%;width:0%;background:linear-gradient(90deg,#22c55e,#4ade80);transition:width .15s}
.btn{width:100%;padding:11px;border:1px solid #216b48;border-radius:10px;background:rgba(16,41,30,1);color:#4ade80;font:inherit;font-size:.92rem;font-weight:750;cursor:pointer;transition:.15s}
.btn:hover:not(:disabled){filter:brightness(1.15)}
.btn:disabled{opacity:.55;cursor:not-allowed}
.msg{margin-top:12px;font-size:.82rem;text-align:center;color:#93a4bb;min-height:1.2em}
.msg.ok{color:#4ade80}.msg.err{color:#fb7185}
</style>
</head>
<body>
<div class="card">
  <div class="head">
    <div class="title"><span class="badge">&#8984;</span><span>Receiver OTA</span></div>
    <a class="back" href="/">&#8592; Dashboard</a>
  </div>
  <form id="f">
    <div class="field"><label for="p">Confirm Password</label><input id="p" type="password" placeholder="Enter access password" autocomplete="current-password" required></div>
    <div class="drop" id="drop">
      <input id="file" type="file" accept=".bin" required>
      <div class="drop-main" id="fname">Drop .bin firmware here or click to browse</div>
      <div class="drop-sub">Arduino IDE: Sketch &#8594; Export Compiled Binary (Ctrl+Alt+S)</div>
    </div>
    <div class="bar-wrap"><div class="bar" id="bar"></div></div>
    <button class="btn" id="btn" type="submit">Upload &amp; Flash Firmware</button>
    <div class="msg" id="msg">Ready</div>
  </form>
</div>
<script>
const $=id=>document.getElementById(id);
const drop=$('drop'),fileIn=$('file'),msg=$('msg'),bar=$('bar'),btn=$('btn');
function showFile(f){
  if(!f)return;
  if(f.name.toLowerCase().endsWith('.ino')){
    msg.className='msg err';
    msg.textContent='Source .ino files cannot be flashed! Press Ctrl+Alt+S in Arduino IDE to export a .bin file.';
    fileIn.value='';$('fname').textContent='Drop .bin firmware here or click to browse';return;
  }
  $('fname').textContent=`${f.name} (${(f.size/1024).toFixed(1)} KB)`;
  msg.className='msg';msg.textContent='Ready to upload';
}
fileIn.addEventListener('change',()=>showFile(fileIn.files[0]));
['dragenter','dragover'].forEach(ev=>drop.addEventListener(ev,e=>{e.preventDefault();drop.classList.add('drag');}));
['dragleave','drop'].forEach(ev=>drop.addEventListener(ev,e=>{e.preventDefault();drop.classList.remove('drag');}));
drop.addEventListener('drop',e=>{if(e.dataTransfer.files.length){fileIn.files=e.dataTransfer.files;showFile(fileIn.files[0]);}});
$('f').addEventListener('submit',e=>{
  e.preventDefault();
  const f=fileIn.files[0];if(!f)return;
  btn.disabled=true;bar.style.width='0%';msg.className='msg';msg.textContent='Authenticating & uploading...';
  const fd=new FormData();fd.append('update',f,f.name);
  const xhr=new XMLHttpRequest();
  xhr.open('POST','/update',true);
  xhr.setRequestHeader('X-OTA-Pass',$('p').value);
  xhr.upload.onprogress=ev=>{
    if(ev.lengthComputable){
      const pct=Math.round(ev.loaded*100/ev.total);
      bar.style.width=pct+'%';
      msg.textContent=`Uploading: ${Math.round(ev.loaded/1024)} / ${Math.round(ev.total/1024)} KB (${pct}%)`;
    }
  };
  xhr.onload=()=>{
    let d={};try{d=JSON.parse(xhr.responseText);}catch{}
    if(xhr.status===200&&d.ok){
      bar.style.width='100%';msg.className='msg ok';
      let sec=6;
      const iv=setInterval(()=>{
        msg.textContent=`Flash successful! Rebooting (${sec}s)...`;
        if(--sec<=0){clearInterval(iv);location.href='/';}
      },1000);
    }else{
      btn.disabled=false;msg.className='msg err';
      msg.textContent=d.error||('Upload failed (HTTP '+xhr.status+')');
    }
  };
  xhr.onerror=()=>{btn.disabled=false;msg.className='msg err';msg.textContent='Connection lost during upload.';};
  xhr.send(fd);
});
</script>
</body>
</html>
)HTML";
// WEB DASHBOARD
const char INDEX_HTML[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="theme-color" content="#0b1120">
<link rel="icon" type="image/svg+xml" href="/favicon.svg">
<title>RePOS — PC Monitor &amp; SCADA</title>
<style>
:root{
  --dashboard-font-size:14px;color-scheme:dark;
  --bg:#0b1120;--bg-glow:#152137;--panel:#151f30;--panel-glass:rgba(21,31,48,1);
  --panel-hover:#1b2940;--border:#29374c;--text:#e8eef8;--muted:#93a4bb;
  --text-secondary:#b9c8dc;--accent:#60a5fa;--button-bg:rgba(17,26,41,.72);
  --button-hover:rgba(32,45,64,.9);--button-active-bg:rgba(16,48,35,.9);
  --button-active-border:#28664b;--table-header:#1a2639;--table-border:#293548;
  --green:#4ade80;--yellow:#facc15;--red:#fb7185;--gray:#94a3b8;
  --status-green-bg:rgba(16,41,30,1);--status-green-border:#216b48;
  --status-yellow-bg:rgba(48,39,14,1);--status-yellow-border:#8d711b;
  --status-red-bg:rgba(53,23,23,1);--status-red-border:#963b42;--radius:12px;
}
html{font-size:var(--dashboard-font-size)}
*{box-sizing:border-box}
body{margin:0;padding:20px;min-height:100vh;background:radial-gradient(circle at top right,var(--bg-glow),var(--bg) 55%);background-color:var(--bg);color:var(--text);font-family:Inter,"Segoe UI",system-ui,-apple-system,sans-serif;font-size:1rem;line-height:1.5;transition:background-color .2s,color .2s}
main{max-width:1240px;margin:0 auto}
.num{font-variant-numeric:tabular-nums}
.header{display:flex;justify-content:space-between;align-items:center;gap:16px;flex-wrap:wrap;padding-bottom:18px;border-bottom:1px solid var(--border)}
.brand{display:flex;align-items:center;gap:14px;min-width:0}
.brand-icon{position:relative;width:48px;height:48px;flex:0 0 48px;display:grid;place-items:center;border:1px solid var(--status-green-border);border-radius:13px;background:var(--status-green-bg);color:var(--green);font-size:1.6rem;cursor:pointer;box-shadow:0 0 20px rgba(74,222,128,.14);transition:transform .15s,box-shadow .2s,border-color .2s}
.brand-icon:hover{transform:translateY(-1px) scale(1.03);border-color:var(--green);box-shadow:0 0 24px rgba(74,222,128,.28)}
.brand-icon:active{transform:scale(.96)}
.brand-icon::after{content:"\2699";position:absolute;right:-4px;bottom:-4px;width:18px;height:18px;border-radius:50%;background:var(--panel);border:1px solid var(--border);color:var(--text-secondary);font-size:.65rem;display:grid;place-items:center}
h1{margin:0;font-size:clamp(1.25rem,2.4vw,1.65rem);font-weight:750;letter-spacing:-.02em;line-height:1.25}
.sub{margin-top:3px;color:var(--muted);font-size:.85rem}
.sub strong{color:var(--text-secondary);font-weight:600}
.header-meta{display:flex;flex-direction:column;align-items:flex-end;gap:4px;color:var(--muted);font-size:.82rem}
.header-top-right{display:flex;align-items:center;gap:8px}
.bell-btn{position:relative;padding:5px 10px;border-radius:999px;line-height:1}
.bell-btn svg{width:15px;height:15px;display:block;fill:currentColor}
.bell-badge{position:absolute;top:-5px;right:-5px;min-width:17px;height:17px;padding:0 4px;border-radius:999px;background:#ef4444;color:#fff;font-size:.66rem;font-weight:800;display:grid;place-items:center;line-height:1;box-shadow:0 0 0 2px var(--bg)}
.bell-badge[hidden]{display:none !important}
.conn-badge{display:inline-flex;align-items:center;gap:7px;padding:4px 11px;border-radius:999px;border:1px solid var(--border);background:var(--panel-glass);font-size:.78rem;font-weight:700;color:var(--text)}
.connection-dot{width:8px;height:8px;border-radius:50%;background:var(--yellow)}
.connection-dot.online{background:var(--green);box-shadow:0 0 8px var(--green)}
.connection-dot.offline{background:var(--red);box-shadow:0 0 8px var(--red)}
.btn{display:inline-flex;align-items:center;justify-content:center;gap:7px;padding:9px 14px;border:1px solid var(--border);border-radius:9px;background:var(--button-bg);color:var(--text-secondary);font:inherit;font-size:.85rem;font-weight:650;text-decoration:none;cursor:pointer;transition:background .15s,border-color .15s,color .15s,transform .1s}
.btn:hover:not(:disabled):not(.is-disabled){background:var(--button-hover);color:var(--text)}
.btn:active:not(:disabled):not(.is-disabled){transform:scale(.98)}
.btn:disabled,.btn.is-disabled{opacity:.5;cursor:not-allowed}
.btn.active{background:var(--button-active-bg);border-color:var(--button-active-border);color:var(--green)}
.btn-power{background:var(--status-green-bg);border-color:var(--status-green-border);color:var(--green);font-weight:750}
.btn-power:hover:not(:disabled){filter:brightness(1.15);background:var(--status-green-bg);color:var(--green)}
.btn-accent{border-color:var(--accent);color:var(--accent)}
.alert{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:12px 20px;margin:18px 0 14px;padding:13px 17px;border:1px solid var(--border);border-radius:var(--radius);background:var(--panel-glass);backdrop-filter:blur(8px);-webkit-backdrop-filter:blur(8px)}
.alert-left{display:flex;align-items:center;gap:12px}
.alert-icon{font-size:1.15rem;line-height:1}
.alert-title{font-size:.92rem;font-weight:750;letter-spacing:.02em}
.alert-message{font-size:.84rem;color:var(--text-secondary)}
.legend{display:flex;flex-wrap:wrap;gap:12px;color:var(--muted);font-size:.78rem}
.legend span{display:inline-flex;align-items:center;gap:5px}
.dot{width:8px;height:8px;border-radius:50%;display:inline-block}
.dot-green{background:var(--green)}.dot-yellow{background:var(--yellow)}.dot-red{background:var(--red)}.dot-gray{background:var(--gray)}
.grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:12px;margin:14px 0}
.card{display:flex;flex-direction:column;justify-content:space-between;min-width:0;padding:15px 16px;border:1px solid var(--border);border-radius:var(--radius);background:var(--panel-glass);backdrop-filter:blur(8px);-webkit-backdrop-filter:blur(8px);transition:transform .15s,border-color .15s,filter .15s}
.card:hover{transform:translateY(-1px);filter:brightness(1.06)}
.card-head{display:flex;align-items:flex-start;justify-content:space-between;gap:8px}
.label{color:var(--muted);font-size:.84rem;font-weight:500}
.value{margin-top:8px;font-size:clamp(1.4rem,2.1vw,1.85rem);font-weight:750;line-height:1.2;letter-spacing:-.02em}
.unit{color:var(--muted);font-size:.84rem;font-weight:500;margin-left:2px}
.note{margin-top:8px;color:var(--muted);font-size:.76rem;line-height:1.4}
.remote-card{grid-column:span 3;display:flex;flex-direction:column;justify-content:space-between;gap:10px}
.remote-card:hover{transform:none;filter:none}
.remote-grid{display:grid;grid-template-columns:1fr 1fr;gap:12px;flex:1}
.remote-item{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:10px 14px;border-radius:10px;border:1px solid var(--border);background:var(--button-bg)}
.remote-item-label{font-size:.85rem;font-weight:650;color:var(--text)}
.remote-item .btn{min-width:130px;min-height:36px;padding:7px 12px}
.tools-grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:12px;margin:12px 0 14px}
.tool-card{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:12px 14px;border:1px solid var(--border);border-radius:var(--radius);background:var(--panel-glass);backdrop-filter:blur(8px);-webkit-backdrop-filter:blur(8px)}
.tool-card .btn{min-width:108px;min-height:36px;padding:7px 12px}
.level-green{background:var(--status-green-bg);border-color:var(--status-green-border);color:var(--green)}
.level-yellow{background:var(--status-yellow-bg);border-color:var(--status-yellow-border);color:var(--yellow)}
.level-red{background:var(--status-red-bg);border-color:var(--status-red-border);color:var(--red)}
.level-gray{background:var(--panel-glass);border-color:var(--border);color:var(--text-secondary)}
.filter-bar{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:12px 18px;margin:14px 0;padding:13px 16px;border:1px solid var(--border);border-radius:var(--radius);background:var(--panel-glass);backdrop-filter:blur(8px);-webkit-backdrop-filter:blur(8px)}
.filter-bar-title{font-size:.9rem;font-weight:700;color:var(--text)}
.filter-chips{display:flex;flex-wrap:wrap;gap:8px}
.chip{position:relative;display:inline-flex;align-items:center;gap:7px;padding:7px 13px;border-radius:9px;border:1px solid var(--border);background:var(--button-bg);color:var(--muted);font-size:.84rem;font-weight:600;cursor:pointer;user-select:none;transition:all .15s}
.chip input{position:absolute;opacity:0;pointer-events:none}
.chip:hover{background:var(--button-hover);color:var(--text)}
.chip.checked{background:var(--button-active-bg);border-color:var(--button-active-border);color:var(--green)}
.chip-dot{width:7px;height:7px;border-radius:50%;background:currentColor}
.modal-backdrop{position:fixed;inset:0;z-index:100;display:grid;place-items:center;padding:16px;background:rgba(5,8,16,.72);backdrop-filter:blur(6px);-webkit-backdrop-filter:blur(6px)}
.modal-backdrop[hidden]{display:none !important}
.modal-card{width:100%;max-width:560px;max-height:90vh;overflow-y:auto;padding:22px;border-radius:16px;border:1px solid var(--border);background:var(--panel);color:var(--text);box-shadow:0 24px 64px rgba(0,0,0,.55)}
.modal-header{display:flex;align-items:center;justify-content:space-between;padding-bottom:14px;border-bottom:1px solid var(--border)}
.modal-title{display:flex;align-items:center;gap:10px;font-size:1.05rem;font-weight:750}
.modal-title-badge{width:30px;height:30px;display:grid;place-items:center;border-radius:8px;background:var(--status-green-bg);border:1px solid var(--status-green-border);color:var(--green)}
.health-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px;margin-top:16px}
.health-item{padding:11px 13px;border-radius:10px;border:1px solid var(--border);background:var(--button-bg)}
.health-item.wide{grid-column:1/-1}
.health-k{font-size:.75rem;font-weight:650;text-transform:uppercase;letter-spacing:.04em;color:var(--muted)}
.health-v{margin-top:4px;font-size:1rem;font-weight:750;color:var(--text)}
.health-sub{margin-top:2px;font-size:.74rem;color:var(--muted)}
.setting-group{margin-top:18px}
.setting-label{display:flex;align-items:center;justify-content:space-between;margin-bottom:8px;font-size:.78rem;font-weight:700;text-transform:uppercase;letter-spacing:.05em;color:var(--muted)}
.segmented{display:grid;grid-template-columns:repeat(4,1fr);gap:6px;padding:4px;border-radius:10px;border:1px solid var(--border);background:var(--button-bg)}
.seg-btn{padding:8px 6px;border:1px solid transparent;border-radius:7px;background:transparent;color:var(--muted);font:inherit;font-size:.82rem;font-weight:650;cursor:pointer;transition:.15s}
.seg-btn:hover{color:var(--text)}
.seg-btn.active{background:var(--panel);border-color:var(--accent);color:var(--text);box-shadow:0 2px 8px rgba(0,0,0,.2)}
.swatch-grid{display:grid;grid-template-columns:repeat(5,minmax(0,1fr));gap:8px}
.swatch-card{display:flex;flex-direction:column;align-items:center;gap:6px;padding:10px 6px;border-radius:10px;border:1px solid var(--border);background:var(--button-bg);cursor:pointer;transition:border-color .15s,transform .1s}
.swatch-card:hover{border-color:var(--accent);transform:translateY(-1px)}
.swatch-card input[type="color"]{width:34px;height:34px;padding:0;border:2px solid var(--border);border-radius:50%;background:transparent;cursor:pointer;overflow:hidden}
.swatch-card input[type="color"]::-webkit-color-swatch-wrapper{padding:0}
.swatch-card input[type="color"]::-webkit-color-swatch{border:none;border-radius:50%}
.swatch-name{font-size:.75rem;font-weight:650;color:var(--text-secondary)}
.swatch-hex{font-size:.7rem;font-family:monospace;color:var(--muted)}
.slider-wrap{display:flex;align-items:center;gap:12px;padding:10px 14px;border-radius:10px;border:1px solid var(--border);background:var(--button-bg)}
.slider-wrap input[type="range"]{flex:1;accent-color:var(--accent);cursor:pointer}
.slider-pill{min-width:48px;text-align:center;padding:3px 8px;border-radius:6px;background:var(--panel);border:1px solid var(--border);font-size:.8rem;font-weight:700;color:var(--accent)}
.modal-footer{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:10px;margin-top:20px;padding-top:14px;border-top:1px solid var(--border)}
.view-toolbar{display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap;margin:22px 0 12px}
.view-title{display:flex;align-items:center;gap:10px}
.view-title h2{margin:0;font-size:1.1rem;font-weight:750}
.count-badge{padding:3px 9px;border-radius:999px;border:1px solid var(--border);background:var(--panel-glass);color:var(--muted);font-size:.78rem;font-weight:600}
.view-switch{display:inline-flex;gap:4px;padding:4px;border:1px solid var(--border);border-radius:10px;background:var(--button-bg)}
.view-btn{padding:7px 12px;border:1px solid transparent;border-radius:7px;background:transparent;color:var(--muted);font:inherit;font-size:.82rem;font-weight:650;cursor:pointer;transition:.15s}
.view-btn:hover{color:var(--text);background:var(--button-hover)}
.view-btn.active{color:var(--green);background:var(--button-active-bg);border-color:var(--button-active-border)}
.wrap{width:100%;overflow-x:auto;border:1px solid var(--border);border-radius:var(--radius);background:var(--panel-glass);backdrop-filter:blur(8px)}
table{width:100%;border-collapse:collapse;min-width:580px}
th,td{padding:11px 14px;border-bottom:1px solid var(--table-border);text-align:left;font-size:.86rem}
th{background:var(--table-header);color:var(--muted);font-weight:650;white-space:nowrap}
th.num-col,td.num-col{text-align:right}
tbody tr:last-child td{border-bottom:0}
tbody tr:hover{filter:brightness(1.1)}
.sensor-row-green{background:var(--status-green-bg)}.sensor-row-yellow{background:var(--status-yellow-bg)}.sensor-row-red{background:var(--status-red-bg)}.sensor-row-gray{background:transparent}
.status-pill{display:inline-block;padding:3px 8px;border:1px solid transparent;border-radius:6px;font-size:.72rem;font-weight:750;letter-spacing:.03em;white-space:nowrap}
.status{margin-top:18px;padding:11px 14px;border:1px solid var(--border);border-radius:9px;background:var(--panel-glass);color:var(--muted);font-size:.78rem;line-height:1.6}
footer{margin-top:22px;padding:16px 0 4px;border-top:1px solid var(--border);color:var(--muted);font-size:.78rem;text-align:center}
footer strong{color:var(--text-secondary)}
@media(max-width:960px){.grid{grid-template-columns:repeat(3,minmax(0,1fr))}.remote-card{grid-column:1/-1}.tools-grid{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media(max-width:760px){.tools-grid{grid-template-columns:1fr}}
@media(max-width:640px){body{padding:12px}.header-meta{align-items:flex-start}.grid{grid-template-columns:repeat(2,minmax(0,1fr));gap:9px}.remote-grid{grid-template-columns:1fr}.swatch-grid{grid-template-columns:repeat(3,minmax(0,1fr))}.health-grid{grid-template-columns:1fr}.card{padding:13px}}
@media(max-width:480px){.tools-grid{grid-template-columns:1fr}}
@media(max-width:380px){.grid{grid-template-columns:1fr}}
</style>
</head>
<body>
<main>
  <header class="header">
    <div class="brand">
      <button type="button" id="btnToggleAppearance" class="brand-icon" title="Appearance &amp; Theme Settings" aria-label="Open Appearance Settings">&#8984;</button>
      <div>
        <h1>RePOS: Remote Power Operation &amp; SCADA</h1>
        <div class="sub">Real-time PC Hardware Monitoring &amp; Remote Control &middot; <strong>LibreHardwareMonitor</strong></div>
      </div>
    </div>
    <div class="header-meta">
      <div class="header-top-right">
        <button type="button" id="btnLogout" class="btn" style="padding:4px 10px;border-radius:999px;font-size:.74rem" title="Sign Out">Sign Out</button>
        <button type="button" id="btnWebBell" class="btn bell-btn" title="System Alerts &amp; Fix Guide" aria-label="System Alerts">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 22a2.5 2.5 0 0 0 2.45-2h-4.9A2.5 2.5 0 0 0 12 22zm6.36-5.29L17 15.35V10a5 5 0 0 0-4-4.9V4a1 1 0 0 0-2 0v1.1A5 5 0 0 0 7 10v5.35l-1.36 1.36A1 1 0 0 0 6.34 18h11.32a1 1 0 0 0 .7-1.71z"/></svg>
          <span id="webBellBadge" class="bell-badge" hidden></span>
        </button>
        <div class="conn-badge">
          <span id="connectionDot" class="connection-dot"></span>
          <span id="connectionText">CONNECTING...</span>
        </div>
      </div>
      <div>IP: <strong id="deviceIpLabel">--</strong> &middot; Update: <span id="lastUpdate">--</span></div>
    </div>
  </header>
  <div id="alertBox" class="alert level-gray">
    <div class="alert-left">
      <div class="alert-icon" id="alertIcon">&#9679;</div>
      <div>
        <div class="alert-title" id="alertTitle">WAITING FOR DATA</div>
        <div class="alert-message" id="alertMessage">Waiting for hardware sensor data...</div>
      </div>
    </div>
    <div class="legend">
      <span><i class="dot dot-green"></i> Normal</span>
      <span><i class="dot dot-yellow"></i> Warning</span>
      <span><i class="dot dot-red"></i> Critical</span>
      <span><i class="dot dot-gray"></i> None</span>
    </div>
  </div>
  <div class="grid" id="metricGrid">
    <div class="card power-card" id="cardCpuPower"><div class="card-head"><div class="label">CPU Power</div><span class="status-pill level-gray" id="pillCpuPower">NONE</span></div><div class="value num"><span id="cpuPower">--</span><span class="unit">W</span></div></div>
    <div class="card power-card" id="cardGpuPower"><div class="card-head"><div class="label">GPU Power</div><span class="status-pill level-gray" id="pillGpuPower">NONE</span></div><div class="value num"><span id="gpuPower">--</span><span class="unit">W</span></div></div>
    <div class="card power-card" id="cardTotalPower"><div class="card-head"><div class="label">CPU + GPU Total</div><span class="status-pill level-gray" id="pillTotalPower">NONE</span></div><div class="value num"><span id="totalPower">--</span><span class="unit">W</span></div></div>
    <div class="card power-card" id="cardDcPower"><div class="card-head"><div class="label">PC Power (DC)</div><span class="status-pill level-gray" id="pillDcPower">NONE</span></div><div class="value num"><span id="dcOutput">--</span><span class="unit">W</span></div></div>
    <div class="card power-card" id="cardRealPower"><div class="card-head"><div class="label">Actual Power (AC)</div><span class="status-pill level-gray" id="pillRealPower">NONE</span></div><div class="value num"><span id="realPower">--</span><span class="unit">W</span></div></div>
    <div class="card power-card" id="cardEfficiency"><div class="card-head"><div class="label">PSU Efficiency</div><span class="status-pill level-gray" id="pillEfficiency">NONE</span></div><div class="value num"><span id="psuEfficiency">--</span><span class="unit">%</span></div></div>
    <div class="card env-card" id="cardAmbient"><div class="card-head"><div class="label">PC Case Temperature</div><span class="status-pill level-gray" id="pillAmbient">NONE</span></div><div class="value num"><span id="ambient">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card env-card" id="cardPressure"><div class="card-head"><div class="label">PC Case Pressure</div><span class="status-pill level-gray" id="pillPressure">NONE</span></div><div class="value num"><span id="pressure">--</span><span class="unit">hPa</span></div></div>
    <div class="card" id="cardCpuCoreMax"><div class="card-head"><div class="label">CPU Core Max</div><span class="status-pill level-gray" id="pillCpuCoreMax">NONE</span></div><div class="value num"><span id="cpuCoreMax">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card" id="cardCpuCoreAvg"><div class="card-head"><div class="label">CPU Core Average</div><span class="status-pill level-gray" id="pillCpuCoreAvg">NONE</span></div><div class="value num"><span id="cpuCoreAvg">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card" id="cardCpuPackage"><div class="card-head"><div class="label">CPU Package</div><span class="status-pill level-gray" id="pillCpuPackage">NONE</span></div><div class="value num"><span id="cpuPackage">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card" id="cardGpuCoreTemp"><div class="card-head"><div class="label">GPU Core</div><span class="status-pill level-gray" id="pillGpuCoreTemp">NONE</span></div><div class="value num"><span id="gpuCoreTemp">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card" id="cardGpuHotspot"><div class="card-head"><div class="label">GPU Hot Spot</div><span class="status-pill level-gray" id="pillGpuHotspot">NONE</span></div><div class="value num"><span id="gpuHotspot">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card" id="cardGpuMemJunction"><div class="card-head"><div class="label">GPU Memory Junction</div><span class="status-pill level-gray" id="pillGpuMemJunction">NONE</span></div><div class="value num"><span id="gpuMemJunction">--</span><span class="unit">&#176;C</span></div></div>
    <div class="card" id="cardCpuFan"><div class="card-head"><div class="label">CPU Fan</div><span class="status-pill level-gray" id="pillCpuFan">NONE</span></div><div class="value num"><span id="cpuFan">--</span><span class="unit">RPM</span></div></div>
    <div class="card" id="cardCaseFan"><div class="card-head"><div class="label">Case Fan</div><span class="status-pill level-gray" id="pillCaseFan">NONE</span></div><div class="value num"><span id="caseFan">--</span><span class="unit">RPM</span></div></div>
    <div class="card" id="cardGpuFan"><div class="card-head"><div class="label">GPU Fan</div><span class="status-pill level-gray" id="pillGpuFan">NONE</span></div><div class="value num"><span id="gpuFan">--</span><span class="unit">RPM</span></div></div>
    <section class="card remote-card">
      <div class="label" style="font-weight:700;color:var(--text)">Remote Hardware Control</div>
      <div class="remote-grid">
        <div class="remote-item"><span class="remote-item-label">Power Switch</span><button type="button" id="btnPcPower" class="btn btn-power">PC POWER</button></div>
        <div class="remote-item"><span class="remote-item-label">LCD</span><button type="button" id="btnLcdToggle" class="btn active">LCD: ON</button></div>
      </div>
    </section>
  </div>
  <section class="tools-grid">
  <div class="tool-card"><span class="remote-item-label">Receiver Health</span><button type="button" id="btnOpenHealth" class="btn btn-accent">HEALTH</button></div>
  <div class="tool-card"><span class="remote-item-label">Monitor Health</span><button type="button" id="btnOpenMonHealth" class="btn btn-accent">HEALTH</button></div>
  <div class="tool-card"><span class="remote-item-label">Receiver OTA</span><a id="btnUpdateRx" class="btn" href="/update" target="_blank" rel="noopener" title="Upload firmware for Receiver">UPDATE</a></div>
  <div class="tool-card"><span class="remote-item-label">Monitor OTA</span><a id="btnUpdateMon" class="btn is-disabled" href="#" target="_blank" rel="noopener" title="Waiting for Monitor IP...">UPDATE</a></div>
</section>
  <section class="filter-bar">
    <span class="filter-bar-title">Display Filters</span>
    <div class="filter-chips">
      <label class="chip checked" for="optPower"><input type="checkbox" id="optPower" checked><span class="chip-dot"></span> Power</label>
      <label class="chip checked" for="optVoltage"><input type="checkbox" id="optVoltage" checked><span class="chip-dot"></span> Voltage</label>
      <label class="chip checked" for="optTemp"><input type="checkbox" id="optTemp" checked><span class="chip-dot"></span> Temperature</label>
      <label class="chip checked" for="optFan"><input type="checkbox" id="optFan" checked><span class="chip-dot"></span> Fan Speed</label>
      <label class="chip checked" for="optEnv"><input type="checkbox" id="optEnv" checked><span class="chip-dot"></span> Environment</label>
    </div>
  </section>
  <div class="view-toolbar">
    <div class="view-title"><h2>Hardware Monitoring (Details)</h2><span class="count-badge" id="sensorCount">0 sensors</span></div>
    <div class="view-switch" role="group" aria-label="Dashboard display mode">
      <button type="button" class="view-btn active" id="btnCardView" aria-pressed="true">&#8862; Card View</button>
      <button type="button" class="view-btn" id="btnTableView" aria-pressed="false">&#8801; Table View</button>
    </div>
  </div>
  <section id="sensorCardView"><div class="grid" id="sensorCards"><div class="card"><div class="label">Sensor data</div><div class="note">Waiting for sensor data...</div></div></div></section>
  <section id="sensorTableView" hidden><div class="wrap"><table><thead><tr><th>Device</th><th>Sensor</th><th class="num-col">Value</th><th>Unit</th><th>Status</th></tr></thead><tbody id="rows"><tr><td colspan="5">Waiting for sensor data...</td></tr></tbody></table></div></section>
  <div class="status" id="status">Connecting to MCU...</div>
  <footer>RePOS: Remote Power Operation &amp; SCADA &middot; Developed by <strong>Chu Xuan Hong</strong></footer>
</main>
<div class="modal-backdrop" id="healthModal" hidden>
  <div class="modal-card" role="dialog" aria-modal="true" aria-labelledby="healthTitle">
    <div class="modal-header"><div class="modal-title" id="healthTitle"><span class="modal-title-badge">&#9829;</span><span>Receiver System Health</span></div><button type="button" id="btnCloseHealth" class="btn" style="padding:5px 10px">&#10005;</button></div>
    <div class="health-grid">
      <div class="health-item"><div class="health-k">Uptime</div><div class="health-v num" id="hUptime">--</div><div class="health-sub" id="hDevice">Device: Receiver (ESP32)</div></div>
      <div class="health-item"><div class="health-k">Wi-Fi Signal (RSSI)</div><div class="health-v num" id="hRssi">--</div><div class="health-sub" id="hRssiQuality">--</div></div>
      <div class="health-item"><div class="health-k">Free Heap</div><div class="health-v num" id="hFreeHeap">--</div><div class="health-sub" id="hOtaSpace">Free OTA: --</div></div>
      <div class="health-item"><div class="health-k">Max Free Block</div><div class="health-v num" id="hMaxBlock">--</div><div class="health-sub" id="hFrag">Fragmentation: --</div></div>
      <div class="health-item"><div class="health-k">PC Telemetry Age</div><div class="health-v num" id="hPcAge">--</div><div class="health-sub" id="hJsonBytes">JSON payload: --</div></div>
      <div class="health-item"><div class="health-k">Monitor</div><div class="health-v num" id="hMonitor">--</div><div class="health-sub" id="hMonitorIp">IP: --</div></div>
      <div class="health-item wide"><div class="health-k">Last Reset Reason</div><div class="health-v" id="hResetReason">--</div></div>
    </div>
    <div class="modal-footer"><span class="note" id="healthStatus" style="margin:0">Live polling: 1s</span><div style="display:flex;gap:8px"><button type="button" id="btnRefreshHealth" class="btn">Refresh Now</button><button type="button" id="btnDoneHealth" class="btn active">Close</button></div></div>
  </div>
</div>
<div class="modal-backdrop" id="monHealthModal" hidden>
  <div class="modal-card" role="dialog" aria-modal="true" aria-labelledby="monHealthTitle">
    <div class="modal-header"><div class="modal-title" id="monHealthTitle"><span class="modal-title-badge">&#9829;</span><span>Monitor System Health</span></div><button type="button" id="btnCloseMonHealth" class="btn" style="padding:5px 10px">&#10005;</button></div>
    <div class="health-grid">
      <div class="health-item"><div class="health-k">Uptime</div><div class="health-v num" id="mhUptime">--</div><div class="health-sub" id="mhDevice">Device: ESP32-Monitor</div></div>
      <div class="health-item"><div class="health-k">Wi-Fi Signal (RSSI)</div><div class="health-v num" id="mhRssi">--</div><div class="health-sub" id="mhRssiQuality">--</div></div>
      <div class="health-item"><div class="health-k">Free Heap</div><div class="health-v num" id="mhFreeHeap">--</div><div class="health-sub" id="mhMinHeap">Min Free: --</div></div>
      <div class="health-item"><div class="health-k">Max Free Block</div><div class="health-v num" id="mhMaxBlock">--</div><div class="health-sub" id="mhFrag">Fragmentation: --</div></div>
      <div class="health-item"><div class="health-k">Receiver Link</div><div class="health-v" id="mhMcuOnline">--</div><div class="health-sub" id="mhIp">IP: --</div></div>
      <div class="health-item"><div class="health-k">PC Status (Monitor)</div><div class="health-v" id="mhPcOnline">--</div><div class="health-sub">Live polling: 1s</div></div>
    </div>
    <div class="modal-footer"><span class="note" id="monHealthStatus" style="margin:0">Live polling: 1s</span><div style="display:flex;gap:8px"><button type="button" id="btnRefreshMonHealth" class="btn">Refresh Now</button><button type="button" id="btnDoneMonHealth" class="btn active">Close</button></div></div>
  </div>
</div>
<div class="modal-backdrop" id="alertModal" hidden>
  <div class="modal-card" role="dialog" aria-modal="true" aria-labelledby="alertModalTitle">
    <div class="modal-header"><div class="modal-title" id="alertModalTitle"><span class="modal-title-badge" style="color:var(--yellow);border-color:var(--status-yellow-border);background:var(--status-yellow-bg)">!</span><span>System Alerts &amp; Fix Guide</span></div><button type="button" id="btnCloseAlert" class="btn" style="padding:5px 10px">&#10005;</button></div>
    <div id="alertList" style="margin-top:14px;display:flex;flex-direction:column;gap:8px;max-height:52vh;overflow-y:auto"><div class="health-item">Loading...</div></div>
    <div class="modal-footer"><span class="note" id="alertStatus" style="margin:0">System healthy</span><div style="display:flex;gap:8px"><button type="button" id="btnClearAlerts" class="btn">Clear All</button><button type="button" id="btnDoneAlert" class="btn active">Close</button></div></div>
  </div>
</div>
<div class="modal-backdrop" id="appearanceModal" hidden>
  <div class="modal-card" role="dialog" aria-modal="true" aria-labelledby="appearanceTitle">
    <div class="modal-header"><div class="modal-title" id="appearanceTitle"><span class="modal-title-badge">&#8984;</span><span>Appearance Settings</span></div><button type="button" id="btnCloseAppearance" class="btn" style="padding:5px 10px">&#10005;</button></div>
    <div class="setting-group"><div class="setting-label"><span>Theme Preset</span></div><div class="segmented" id="themePresetGroup"><button type="button" class="seg-btn active" data-mode="dark">Dark</button><button type="button" class="seg-btn" data-mode="midnight">Midnight</button><button type="button" class="seg-btn" data-mode="light">Light</button><button type="button" class="seg-btn" data-mode="custom">Custom</button></div></div>
    <div class="setting-group"><div class="setting-label"><span>Color Palette</span></div>
      <div class="swatch-grid">
        <label class="swatch-card"><input type="color" id="bgColor" value="#0b1120"><span class="swatch-name">Background</span><span class="swatch-hex" id="bgColorHex">#0b1120</span></label>
        <label class="swatch-card"><input type="color" id="panelColor" value="#151f30"><span class="swatch-name">Panels</span><span class="swatch-hex" id="panelColorHex">#151f30</span></label>
        <label class="swatch-card"><input type="color" id="textColor" value="#e8eef8"><span class="swatch-name">Text</span><span class="swatch-hex" id="textColorHex">#e8eef8</span></label>
        <label class="swatch-card"><input type="color" id="mutedColor" value="#93a4bb"><span class="swatch-name">Muted</span><span class="swatch-hex" id="mutedColorHex">#93a4bb</span></label>
        <label class="swatch-card"><input type="color" id="accentColor" value="#60a5fa"><span class="swatch-name">Accent</span><span class="swatch-hex" id="accentColorHex">#60a5fa</span></label>
      </div>
    </div>
    <div class="setting-group"><div class="setting-label"><span>Font Size</span></div><div class="segmented" id="fontSizeGroup"><button type="button" class="seg-btn" data-size="12px">Small</button><button type="button" class="seg-btn active" data-size="14px">Normal</button><button type="button" class="seg-btn" data-size="16px">Large</button><button type="button" class="seg-btn" data-size="18px">XL</button></div></div>
    <div class="setting-group"><div class="setting-label"><span>Panel Transparency</span><span style="text-transform:none;font-weight:500">0% solid &#8211; 100% clear</span></div><div class="slider-wrap"><input type="range" id="transparency" min="0" max="100" step="1" value="0"><span id="transparencyValue" class="slider-pill num">0%</span></div></div>
    <div class="modal-footer"><div style="display:flex;gap:8px;align-items:center"><button type="button" id="resetTheme" class="btn">Reset Default</button><span class="note" id="themeMessage" style="margin:0"></span></div><button type="button" id="saveTheme" class="btn active">Save</button></div>
  </div>
</div>
<script>
const $=id=>document.getElementById(id);
const esc=v=>{const d=document.createElement('div');d.textContent=v;return d.innerHTML;};
let current=null,currentView='card',currentMode='dark',currentFontSize='14px',isRefreshing=false,apiFailCount=0;
let lastCardSig='',cardRefs=[],lastTableSig='',rowRefs=[];
let lastPowerSeq=null,lastLocalPowerClickMs=0,externalPowerFeedbackTimer=null,knownMonitorIp='',healthTimer=null,monHealthTimer=null;
const SENSOR_FILTERS={power:'optPower',voltage:'optVoltage',temperature:'optTemp',fan:'optFan'};
function num(v){if(v===null||v===undefined||v==='')return NaN;const r=Number(v);return Number.isFinite(r)?r:NaN;}
function fmt(v){return Number.isFinite(v)?v.toFixed(2):'--';}
function getLevel(v,y,r){if(!Number.isFinite(v))return -1;if(v>=r)return 2;if(v>=y)return 1;return 0;}
function levelClass(l){return l===0?'level-green':l===1?'level-yellow':l===2?'level-red':'level-gray';}
function rowClass(l){return l===0?'sensor-row-green':l===1?'sensor-row-yellow':l===2?'sensor-row-red':'sensor-row-gray';}
function alertText(l){return l===0?'NORMAL':l===1?'WARNING':l===2?'CRITICAL':'NONE';}
function setTextIfChanged(el,txt){if(el&&el.textContent!==txt)el.textContent=txt;}
function updateCard(id,level,pillId){
  const card=$(id),lc=levelClass(level);
  if(card&&!card.classList.contains(lc)){card.classList.remove('level-green','level-yellow','level-red','level-gray');card.classList.add(lc);}
  if(pillId){const pill=$(pillId);if(pill){const nc='status-pill '+lc;if(pill.className!==nc)pill.className=nc;setTextIfChanged(pill,alertText(level));}}
}
function updatePinnedMetric(cardId,valueId,pillId,value,yellow,red){setTextIfChanged($(valueId),fmt(value));const l=getLevel(value,yellow,red);updateCard(cardId,l,pillId);return l;}
function setConnection(online,message){$('connectionDot').className='connection-dot '+(online?'online':'offline');setTextIfChanged($('connectionText'),message);}
function updateMainAlert(level,message){
  const nc='alert '+levelClass(level);if($('alertBox').className!==nc)$('alertBox').className=nc;
  setTextIfChanged($('alertIcon'),level===0?'\u25CF':level===1?'\u25B2':level===2?'\u25A0':'\u25CB');
  setTextIfChanged($('alertTitle'),level===0?'SYSTEM NORMAL':level===1?'WARNING DETECTED':level===2?'CRITICAL CONDITION':'WAITING FOR DATA');
  setTextIfChanged($('alertMessage'),message);
}
function getSensorLevel(s){
  const t=String(s.type??s.Type??'').toLowerCase(),n=String(s.name??s.Name??'').toLowerCase(),v=num(s.value??s.Value);
  if(!Number.isFinite(v))return -1;
  if(t==='temperature')return getLevel(v,75,95);
  if(t==='fan')return getLevel(v,2000,2700);
  if(t==='voltage'){
    if(n.includes('12v')||n.includes('12 v'))return getLevel(v,12.60,12.90);
    if(n.includes('5v')||n.includes('5 v'))return getLevel(v,5.25,5.50);
    if(n.includes('3.3v')||n.includes('3.3 v')||n.includes('3v'))return getLevel(v,3.465,3.60);
  }
  return -1;
}
function getSensorType(s){return String(s.type??s.Type??'Other');}
function getSensorName(s){return String(s.name??s.Name??'Unknown');}
function getSensorDevice(s){return String(s.device??s.Device??'Unknown');}
function getSensorValue(s){return num(s.value??s.Value);}
function getSensorUnit(s){
  if(s.unit||s.Unit)return String(s.unit||s.Unit);
  const t=getSensorType(s).toLowerCase();
  return t==='power'?'W':t==='voltage'?'V':t==='temperature'?'°C':t==='fan'?'RPM':t==='clock'?'MHz':t==='load'?'%':'';
}
function getSensorCategory(s){const t=getSensorType(s).toLowerCase();return(t==='power'||t==='voltage'||t==='temperature'||t==='fan')?t:'other';}
function sensorPassesFilter(s){const c=getSensorCategory(s);if(c==='other')return true;const id=SENSOR_FILTERS[c];return id?$(id).checked:true;}
function isCpuDev(d){return d.includes('ryzen')||d.includes('epyc')||d.includes('threadripper')||d.includes('athlon')||d.includes('cpu')||(d.includes('intel')&&!d.includes('arc'));}
function isGpuDev(d){return d.includes('nvidia')||d.includes('geforce')||d.includes('quadro')||d.includes('rtx')||d.includes('gtx')||d.includes('radeon')||d.includes('arc');}
function isNuvotonDev(d){return d.includes('nuvoton')||d.includes('nct6798d');}
function findSensorVal(sensors,pred){for(const s of sensors){if(pred(getSensorType(s).toLowerCase(),getSensorDevice(s).toLowerCase(),getSensorName(s).toLowerCase())){const v=getSensorValue(s);if(Number.isFinite(v))return v;}}return NaN;}
function showMetricCards(){const p=$('optPower').checked,e=$('optEnv').checked;document.querySelectorAll('.power-card').forEach(c=>c.style.display=p?'':'none');document.querySelectorAll('.env-card').forEach(c=>c.style.display=e?'':'none');}
function setView(view){
  currentView=view==='table'?'table':'card';const isCard=currentView==='card';
  $('sensorCardView').hidden=!isCard;$('sensorTableView').hidden=isCard;
  $('btnCardView').classList.toggle('active',isCard);$('btnTableView').classList.toggle('active',!isCard);
  $('btnCardView').setAttribute('aria-pressed',String(isCard));$('btnTableView').setAttribute('aria-pressed',String(!isCard));
  if(current)renderSensorViews(current);
}
function addCell(row,text,cls){const td=document.createElement('td');if(cls)td.className=cls;td.textContent=String(text);row.appendChild(td);return td;}
function renderSensorCards(sensors){
  const c=$('sensorCards');
  if(sensors.length===0){if(lastCardSig!=='__empty__'){lastCardSig='__empty__';cardRefs=[];const e=document.createElement('div');e.className='card';e.textContent='No sensors available for the selected filters.';c.replaceChildren(e);}return;}
  const sig=sensors.map(s=>getSensorDevice(s)+'\0'+getSensorName(s)+'\0'+getSensorUnit(s)).join('\n');
  if(sig!==lastCardSig){
    lastCardSig=sig;cardRefs=[];const frag=document.createDocumentFragment();
    sensors.forEach(s=>{
      const card=document.createElement('div');card.className='card level-gray';
      const head=document.createElement('div');head.className='card-head';
      const lbl=document.createElement('div');lbl.className='label';lbl.textContent=getSensorName(s);
      const pill=document.createElement('span');pill.className='status-pill level-gray';pill.textContent='NONE';
      head.appendChild(lbl);head.appendChild(pill);
      const reading=document.createElement('div');reading.className='value num';
      const valNode=document.createTextNode('--');reading.appendChild(valNode);
      const unit=getSensorUnit(s);if(unit){const us=document.createElement('span');us.className='unit';us.textContent=unit;reading.appendChild(us);}
      const note=document.createElement('div');note.className='note';note.textContent=getSensorDevice(s)+' \u00B7 '+getSensorType(s);
      card.appendChild(head);card.appendChild(reading);card.appendChild(note);frag.appendChild(card);
      cardRefs.push({card,pill,valNode});
    });
    c.replaceChildren(frag);
  }
  for(let i=0;i<sensors.length;i++){
    const s=sensors[i],ref=cardRefs[i],l=getSensorLevel(s),lc=levelClass(l);
    const ncc='card '+lc;if(ref.card.className!==ncc)ref.card.className=ncc;
    const npc='status-pill '+lc;if(ref.pill.className!==npc)ref.pill.className=npc;
    const tl=alertText(l);if(ref.pill.textContent!==tl)ref.pill.textContent=tl;
    const tv=fmt(getSensorValue(s));if(ref.valNode.nodeValue!==tv)ref.valNode.nodeValue=tv;
  }
}
function renderSensorTable(sensors){
  const rows=$('rows');
  if(sensors.length===0){if(lastTableSig!=='__empty__'){lastTableSig='__empty__';rowRefs=[];const tr=document.createElement('tr'),td=addCell(tr,'No sensors available for the selected filters.');td.colSpan=5;rows.replaceChildren(tr);}return;}
  const sig=sensors.map(s=>getSensorDevice(s)+'\0'+getSensorName(s)+'\0'+getSensorUnit(s)).join('\n');
  if(sig!==lastTableSig){
    lastTableSig=sig;rowRefs=[];const frag=document.createDocumentFragment();
    sensors.forEach(s=>{
      const tr=document.createElement('tr');addCell(tr,getSensorDevice(s));addCell(tr,getSensorName(s));
      const vc=addCell(tr,'--','num num-col');addCell(tr,getSensorUnit(s));
      const sc=document.createElement('td'),pill=document.createElement('span');pill.className='status-pill level-gray';pill.textContent='NONE';
      sc.appendChild(pill);tr.appendChild(sc);frag.appendChild(tr);rowRefs.push({tr,valCell:vc,pill});
    });
    rows.replaceChildren(frag);
  }
  for(let i=0;i<sensors.length;i++){
    const s=sensors[i],ref=rowRefs[i],l=getSensorLevel(s),nrc=rowClass(l);
    if(ref.tr.className!==nrc)ref.tr.className=nrc;
    setTextIfChanged(ref.valCell,fmt(getSensorValue(s)));
    const npc='status-pill '+levelClass(l);if(ref.pill.className!==npc)ref.pill.className=npc;
    setTextIfChanged(ref.pill,alertText(l));
  }
}
function renderSensorViews(data){
  const all=Array.isArray(data.sensors)?data.sensors:[],filtered=all.filter(sensorPassesFilter);
  setTextIfChanged($('sensorCount'),filtered.length+(filtered.length===1?' sensor':' sensors'));
  if(currentView==='card')renderSensorCards(filtered);else renderSensorTable(filtered);
}
function updateMonitorButton(ip,online){
  const btn=$('btnUpdateMon');
  if(ip&&ip!=='0.0.0.0'){knownMonitorIp=ip;btn.href=`http://${ip}/update`;btn.classList.remove('is-disabled');btn.title=`Upload firmware for Monitor (${ip})${online?'':' [Offline]'}`;}
  else{knownMonitorIp='';btn.href='#';btn.classList.add('is-disabled');btn.title='Waiting for Monitor to connect...';}
}
$('btnUpdateMon').addEventListener('click',e=>{if(!knownMonitorIp){e.preventDefault();alert('Monitor IP not detected yet. Make sure Monitor is powered on and connected.');}});
function render(data){
  const age=num(data.lastPcDataAgeMs),pcOffline=!Number.isFinite(age)||age>8000;
  const cpu=pcOffline?NaN:num(data.cpuPowerWatts),gpu=pcOffline?NaN:num(data.gpuPowerWatts),total=pcOffline?NaN:num(data.totalPowerWatts),dc=pcOffline?NaN:num(data.dcOutputWatts),real=pcOffline?NaN:num(data.realPowerWatts),eff=pcOffline?NaN:num(data.psuEfficiencyPercent),ambient=num(data.ambientTempC),pressure=num(data.pressureHpa);
  setTextIfChanged($('cpuPower'),fmt(cpu));setTextIfChanged($('gpuPower'),fmt(gpu));setTextIfChanged($('totalPower'),fmt(total));
  setTextIfChanged($('dcOutput'),fmt(dc));setTextIfChanged($('realPower'),fmt(real));setTextIfChanged($('psuEfficiency'),fmt(eff));
  setTextIfChanged($('ambient'),fmt(ambient));setTextIfChanged($('pressure'),fmt(pressure));
  const cpuLevel=getLevel(cpu,300,400),gpuLevel=getLevel(gpu,300,450),totalLevel=getLevel(total,600,800),dcLevel=getLevel(dc,800,900),ambientLevel=getLevel(ambient,45,55);
  updateCard('cardCpuPower',cpuLevel,'pillCpuPower');updateCard('cardGpuPower',gpuLevel,'pillGpuPower');
  updateCard('cardTotalPower',totalLevel,'pillTotalPower');updateCard('cardDcPower',dcLevel,'pillDcPower');
  updateCard('cardRealPower',dcLevel,'pillRealPower');updateCard('cardEfficiency',-1,'pillEfficiency');
  updateCard('cardAmbient',ambientLevel,'pillAmbient');updateCard('cardPressure',-1,'pillPressure');
  const sensors=(!pcOffline&&Array.isArray(data.sensors))?data.sensors:[];
  updatePinnedMetric('cardCpuCoreMax','cpuCoreMax','pillCpuCoreMax',findSensorVal(sensors,(t,d,n)=>t==='temperature'&&isCpuDev(d)&&n.includes('core max')),75,95);
  updatePinnedMetric('cardCpuCoreAvg','cpuCoreAvg','pillCpuCoreAvg',findSensorVal(sensors,(t,d,n)=>t==='temperature'&&isCpuDev(d)&&n.includes('core average')),75,95);
  updatePinnedMetric('cardCpuPackage','cpuPackage','pillCpuPackage',findSensorVal(sensors,(t,d,n)=>t==='temperature'&&isCpuDev(d)&&(n==='cpu package'||n==='package'||n.includes('package'))),75,95);
  updatePinnedMetric('cardGpuCoreTemp','gpuCoreTemp','pillGpuCoreTemp',findSensorVal(sensors,(t,d,n)=>t==='temperature'&&isGpuDev(d)&&(n==='gpu core'||n.includes('gpu core'))),75,95);
  updatePinnedMetric('cardGpuHotspot','gpuHotspot','pillGpuHotspot',findSensorVal(sensors,(t,d,n)=>t==='temperature'&&isGpuDev(d)&&(n.includes('hot spot')||n.includes('hotspot'))),75,95);
  updatePinnedMetric('cardGpuMemJunction','gpuMemJunction','pillGpuMemJunction',findSensorVal(sensors,(t,d,n)=>t==='temperature'&&isGpuDev(d)&&(n.includes('memory junction')||n.includes('gpu memory')||n.includes('vram'))),75,95);
  updatePinnedMetric('cardCpuFan','cpuFan','pillCpuFan',findSensorVal(sensors,(t,d,n)=>t==='fan'&&(n==='cpu fan'||(isNuvotonDev(d)&&n==='fan #2'))),2000,2700);
  updatePinnedMetric('cardCaseFan','caseFan','pillCaseFan',findSensorVal(sensors,(t,d,n)=>t==='fan'&&(n==='case fan'||(isNuvotonDev(d)&&n==='fan #3'))),2000,2700);
  updatePinnedMetric('cardGpuFan','gpuFan','pillGpuFan',findSensorVal(sensors,(t,d,n)=>t==='fan'&&(isGpuDev(d)||n.includes('gpu fan'))),2000,2700);
  showMetricCards();renderSensorViews({sensors});
  let highest=Math.max(cpuLevel,gpuLevel,totalLevel,dcLevel,ambientLevel);
  for(const s of sensors){const l=getSensorLevel(s);if(l>highest)highest=l;}
  if(pcOffline)updateMainAlert(-1,'PC data is missing or stale. Check the PC monitoring application.');
  else if(highest===2)updateMainAlert(2,'At least one monitored value has reached its critical threshold.');
  else if(highest===1)updateMainAlert(1,'At least one monitored value has reached its warning threshold.');
  else if(highest===0)updateMainAlert(0,'All monitored values are within their configured thresholds.');
  else updateMainAlert(-1,'No valid sensor readings are currently available.');
}
async function refresh(){
  if(isRefreshing||document.hidden)return;
  isRefreshing=true;const ctrl=new AbortController(),timer=setTimeout(()=>ctrl.abort(),4000);
  try{
    const res=await fetch('/api',{cache:'no-store',signal:ctrl.signal});
    if(res.status===401){location.replace('/');return;}
    if(!res.ok)throw new Error('HTTP '+res.status);
    const data=await res.json();
    apiFailCount=0;
    current=data;render(data);
    if(typeof data.lcdEnabled==='boolean'&&!lcdRequestPending)updateLcdButton(data.lcdEnabled);
    if(typeof data.powerSeq==='number'){
      if(lastPowerSeq===null)lastPowerSeq=data.powerSeq;
      else if(data.powerSeq!==lastPowerSeq){
        lastPowerSeq=data.powerSeq;
        if(!pcPowerRequestPending&&(Date.now()-lastLocalPowerClickMs>3000)){
          const btn=$('btnPcPower');btn.textContent='\u2713 SENT';clearTimeout(externalPowerFeedbackTimer);
          externalPowerFeedbackTimer=setTimeout(()=>{if(!pcPowerRequestPending)btn.textContent='PC POWER';},1500);
        }
      }
    }
    updateMonitorButton(data.monitorIp||'',data.monitorOnline===true);
    if(typeof data.errUnread==='number')updateWebBell(data.errUnread);
    const age=num(data.lastPcDataAgeMs),pcOnline=Number.isFinite(age)&&age<=8000;
    setConnection(pcOnline,pcOnline?'PC ONLINE':'PC OFFLINE');
    setTextIfChanged($('deviceIpLabel'),data.deviceIp||location.hostname);
    setTextIfChanged($('lastUpdate'),new Date().toLocaleTimeString());
    setTextIfChanged($('status'),`Wi-Fi Channel: ${data.wifiChannel??'--'} | Interval: 1s | MAC: ${data.macAddress??'--'} | Gateway: ${data.gatewayIp??'--'}`);
  }catch(error){
    apiFailCount++;
    if(apiFailCount>=3){
      current=null;render({});updateMonitorButton('',false);setConnection(false,'MCU OFFLINE');
      setTextIfChanged($('status'),'Dashboard connection error: '+(error.name==='AbortError'?'Timeout':error.message));
      updateMainAlert(-1,'Cannot connect to the Receiver. Check Wi-Fi and the device IP address.');
    }
  }finally{clearTimeout(timer);isRefreshing=false;}
}
$('btnLogout').addEventListener('click',async()=>{try{await fetch('/logout',{method:'POST'});}catch{}location.replace('/');});
document.addEventListener('visibilitychange',()=>{if(!document.hidden)refresh();});
let lcdIsEnabled=true,lcdRequestPending=false;
function updateLcdButton(enabled){lcdIsEnabled=enabled;const b=$('btnLcdToggle');setTextIfChanged(b,enabled?'LCD: ON':'LCD: OFF');b.classList.toggle('active',enabled);b.disabled=lcdRequestPending;}
$('btnLcdToggle').addEventListener('click',async()=>{
  if(lcdRequestPending)return;lcdRequestPending=true;const b=$('btnLcdToggle');b.disabled=true;
  try{
    const res=await fetch('/lcd/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({enabled:!lcdIsEnabled})});
    if(res.status===401){location.replace('/');return;}
    if(!res.ok)throw new Error('HTTP '+res.status);const d=await res.json();if(d.ok!==true)throw new Error('LCD command failed');
    updateLcdButton(d.lcdEnabled===true);
  }catch{b.textContent='\u2715 FAILED';setTimeout(()=>updateLcdButton(lcdIsEnabled),1500);}
  finally{lcdRequestPending=false;b.disabled=false;}
});
let pcPowerRequestPending=false;
$('btnPcPower').addEventListener('click',async()=>{
  if(pcPowerRequestPending)return;pcPowerRequestPending=true;lastLocalPowerClickMs=Date.now();clearTimeout(externalPowerFeedbackTimer);
  const b=$('btnPcPower');b.disabled=true;b.textContent='SENDING...';
  try{
    const res=await fetch('/pc/power',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({press:true})});
    if(res.status===401){location.replace('/');return;}
    const d=await res.json();if(!res.ok||d.ok!==true)throw new Error(d.error||('HTTP '+res.status));b.textContent='\u2713 SENT';
  }catch{b.textContent='\u2715 FAILED';}
  finally{setTimeout(()=>{pcPowerRequestPending=false;b.disabled=false;b.textContent='PC POWER';},1200);}
});
$('btnCardView').addEventListener('click',()=>setView('card'));
$('btnTableView').addEventListener('click',()=>setView('table'));
function formatUptime(sec){
  const s=Math.max(0,Math.floor(Number(sec)||0));
  const y=Math.floor(s/31536000);
  const d=Math.floor((s%31536000)/86400);
  const h=Math.floor((s%86400)/3600);
  const m=Math.floor((s%3600)/60);
  const r=s%60;
  return y+'y '+d+'d '+String(h).padStart(2,'0')+'h '+String(m).padStart(2,'0')+'m '+String(r).padStart(2,'0')+'s';}
function rssiLabel(r){if(!Number.isFinite(r))return'--';return r>=-55?'Signal: Excellent':r>=-67?'Signal: Good':r>=-75?'Signal: Fair':'Signal: Weak';}
async function fetchHealth(){
  const ctrl=new AbortController(),t=setTimeout(()=>ctrl.abort(),2500);
  try{
    const res=await fetch('/health',{cache:'no-store',signal:ctrl.signal});
    if(res.status===401){location.replace('/');return;}
    if(!res.ok)throw new Error('HTTP '+res.status);const h=await res.json();
    setTextIfChanged($('hUptime'),formatUptime(h.uptimeSec));setTextIfChanged($('hDevice'),'Device: '+(h.device||'Receiver'));
    const rssi=num(h.rssi);setTextIfChanged($('hRssi'),Number.isFinite(rssi)?`${rssi} dBm`:'--');setTextIfChanged($('hRssiQuality'),rssiLabel(rssi));
    const fh=num(h.freeHeap),mb=num(h.maxFreeBlock);
    setTextIfChanged($('hFreeHeap'),Number.isFinite(fh)?`${fh.toLocaleString()} B`:'--');
    setTextIfChanged($('hMaxBlock'),Number.isFinite(mb)?`${mb.toLocaleString()} B`:'--');
    setTextIfChanged($('hFrag'),(Number.isFinite(fh)&&fh>0&&Number.isFinite(mb))?`Fragmentation: ${Math.max(0,Math.round(100-(mb*100/fh)))}%`:'Fragmentation: --');
    const ota=num(h.freeOtaBytes);setTextIfChanged($('hOtaSpace'),Number.isFinite(ota)?`Free OTA: ${Math.round(ota/1024)} KB`:'Free OTA: --');
    const pcAge=num(h.pcAgeMs);setTextIfChanged($('hPcAge'),Number.isFinite(pcAge)?(pcAge<=8000?`${pcAge} ms`:`${Math.round(pcAge/1000)}s (Stale)`):'Waiting');
    setTextIfChanged($('hJsonBytes'),`JSON payload: ${h.jsonBytes??'--'} B`);
    const monAge=num(h.monitorAgeMs),monOn=Number.isFinite(monAge)&&monAge<=5000;
    setTextIfChanged($('hMonitor'),Number.isFinite(monAge)?(monOn?`ONLINE (${monAge} ms)`:`OFFLINE (${Math.round(monAge/1000)}s)`):'NOT SEEN');
    setTextIfChanged($('hMonitorIp'),`IP: ${h.monitorIp&&h.monitorIp!=='0.0.0.0'?h.monitorIp:'--'}`);
    setTextIfChanged($('hResetReason'),h.resetReason||'--');setTextIfChanged($('healthStatus'),'Updated: '+new Date().toLocaleTimeString());
  }catch(err){setTextIfChanged($('healthStatus'),'Health check failed: '+(err.name==='AbortError'?'Timeout':err.message));}
  finally{clearTimeout(t);}
}
function openHealthModal(){$('healthModal').hidden=false;fetchHealth();clearInterval(healthTimer);healthTimer=setInterval(()=>{if(!$('healthModal').hidden&&!document.hidden)fetchHealth();},1000);}
function closeHealthModal(){$('healthModal').hidden=true;clearInterval(healthTimer);healthTimer=null;}
$('btnOpenHealth').addEventListener('click',openHealthModal);$('btnCloseHealth').addEventListener('click',closeHealthModal);
$('btnDoneHealth').addEventListener('click',closeHealthModal);$('btnRefreshHealth').addEventListener('click',fetchHealth);
$('healthModal').addEventListener('click',e=>{if(e.target===$('healthModal'))closeHealthModal();});
async function fetchMonHealth(){
  const ip=knownMonitorIp;
  setTextIfChanged($('mhIp'),'IP: '+(ip||'Not detected'));
  if(!ip){
    setTextIfChanged($('mhUptime'),'--');setTextIfChanged($('mhRssi'),'--');setTextIfChanged($('mhRssiQuality'),'--');
    setTextIfChanged($('mhFreeHeap'),'--');setTextIfChanged($('mhMinHeap'),'Min Free: --');
    setTextIfChanged($('mhMaxBlock'),'--');setTextIfChanged($('mhFrag'),'Fragmentation: --');
    setTextIfChanged($('mhMcuOnline'),'NOT SEEN');setTextIfChanged($('mhPcOnline'),'--');
    setTextIfChanged($('monHealthStatus'),'Waiting for Monitor to connect...');
    return;
  }
  const ctrl=new AbortController(),t=setTimeout(()=>ctrl.abort(),2500);
  try{
    const res=await fetch(`http://${ip}/health`,{cache:'no-store',signal:ctrl.signal});
    if(!res.ok)throw new Error('HTTP '+res.status);
    const h=await res.json();
    setTextIfChanged($('mhUptime'),formatUptime(h.uptimeSec));
    setTextIfChanged($('mhDevice'),'Device: '+(h.device||'ESP32-Monitor'));
    const rssi=num(h.rssi);
    setTextIfChanged($('mhRssi'),Number.isFinite(rssi)?`${rssi} dBm`:'--');
    setTextIfChanged($('mhRssiQuality'),rssiLabel(rssi));
    const fh=num(h.freeHeap),mfh=num(h.minFreeHeap),mb=num(h.maxAllocHeap);
    setTextIfChanged($('mhFreeHeap'),Number.isFinite(fh)?`${fh.toLocaleString()} B`:'--');
    setTextIfChanged($('mhMinHeap'),Number.isFinite(mfh)?`Min Free: ${mfh.toLocaleString()} B`:'Min Free: --');
    setTextIfChanged($('mhMaxBlock'),Number.isFinite(mb)?`${mb.toLocaleString()} B`:'--');
    setTextIfChanged($('mhFrag'),(Number.isFinite(fh)&&fh>0&&Number.isFinite(mb))?`Fragmentation: ${Math.max(0,Math.round(100-(mb*100/fh)))}%`:'Fragmentation: --');
    const mcuEl=$('mhMcuOnline'),pcEl=$('mhPcOnline');
    setTextIfChanged(mcuEl,h.mcuOnline?'ONLINE':'OFFLINE');
    mcuEl.style.color=h.mcuOnline?'var(--green)':'var(--red)';
    setTextIfChanged(pcEl,h.pcOnline?'PC ONLINE':'PC OFFLINE');
    pcEl.style.color=h.pcOnline?'var(--green)':'var(--yellow)';
    setTextIfChanged($('monHealthStatus'),'Updated: '+new Date().toLocaleTimeString());
  }catch(err){
    setTextIfChanged($('mhMcuOnline'),'UNREACHABLE');$('mhMcuOnline').style.color='var(--red)';
    setTextIfChanged($('monHealthStatus'),'Monitor offline: '+(err.name==='AbortError'?'Timeout':err.message));
  }finally{clearTimeout(t);}
}
function openMonHealthModal(){$('monHealthModal').hidden=false;fetchMonHealth();clearInterval(monHealthTimer);monHealthTimer=setInterval(()=>{if(!$('monHealthModal').hidden&&!document.hidden)fetchMonHealth();},1000);}
function closeMonHealthModal(){$('monHealthModal').hidden=true;clearInterval(monHealthTimer);monHealthTimer=null;}
$('btnOpenMonHealth').addEventListener('click',openMonHealthModal);$('btnCloseMonHealth').addEventListener('click',closeMonHealthModal);
$('btnDoneMonHealth').addEventListener('click',closeMonHealthModal);$('btnRefreshMonHealth').addEventListener('click',fetchMonHealth);
$('monHealthModal').addEventListener('click',e=>{if(e.target===$('monHealthModal'))closeMonHealthModal();});
const ERR_DICT={
  1:['Watchdog / Exception / Brownout','ESP32 rebooted unexpectedly.','Check 5V power supply (add 470uF capacitor on VIN/GND) or wiring.'],
  2:['Receiver Wi-Fi Dropped','ESP32 lost connection to the router.','Check 2.4GHz Wi-Fi signal strength or router stability.'],
  3:['BMP280 Sensor Failed','Failed to read case temperature/pressure sensor.','Check SDA (GPIO21), SCL (GPIO22) wiring and 3.3V power to BMP280.'],
  4:['Receiver Low Heap (<16KB)','ESP32 heap memory is unusually low.','Check for network floods or reboot Receiver.'],
  5:['Payload Rejected (413/503)','Incoming /data JSON was too large for buffer.','Enable Nuvoton filtering on PC or reduce reported sensors.'],
  6:['ESP-NOW Channel Mismatch','Router Wi-Fi channel does not match Channel 8.','Lock your 2.4GHz router Wi-Fi to Channel 8 for remote power control.'],
  7:['PC Telemetry Stale (>8s)','No telemetry received from PC for over 8 seconds.','Check RePOS on PC, network sleep settings, or Receiver IP (.115).'],
  8:['Temperature Critical (>=95\u00B0C)','CPU or GPU temperature reached critical threshold.','Check PC cooling fans, heatsink mount, and thermal paste.'],
  9:['Power Critical (>=900W)','PC DC load is near PSU critical threshold.','Check CPU/GPU power load and PSU power cables.'],
  10:['Device Logged In','A browser signed in to the RePOS Dashboard.','If this device is unfamiliar, change WEB_AUTH_PASS immediately.'],
  11:['5+ Failed Logins (Locked)','Wrong password entered 5 times (locked 15s).','Check the device IP below and verify your Wi-Fi security.']
};
function updateWebBell(unread){
  const b=$('webBellBadge'),btn=$('btnWebBell');if(!b||!btn)return;
  if(unread>0){b.hidden=false;b.textContent=unread>99?'99+':String(unread);btn.style.borderColor='#eab308';}
  else{b.hidden=true;btn.style.borderColor='';}
}
function fmtAgo(sec){
  const s=Math.max(0,Math.floor(Number(sec)||0));
  if(s<60)return s+'s ago';
  if(s<3600)return Math.floor(s/60)+'m ago';
  if(s<86400)return Math.floor(s/3600)+'h ago';
  if(s<31536000)return Math.floor(s/86400)+'d ago';
  return Math.floor(s/31536000)+'y ago';
}
async function loadWebAlerts(){
  const list=$('alertList');
  try{
    const res=await fetch('/events',{cache:'no-store'});
    if(res.status===401){location.replace('/');return;}
    const d=await res.json();updateWebBell(d.unread||0);
    const evs=Array.isArray(d.events)?d.events:[];
    if(!evs.length){list.innerHTML='<div class="health-item"><div class="health-v" style="color:var(--green)">All Clear</div><div class="health-sub">No system alerts logged.</div></div>';$('alertStatus').textContent='System healthy';return;}
    list.innerHTML=evs.map(e=>{
      const info=ERR_DICT[e.c]||['Unknown Error #'+e.c,'System alert event.','Check Receiver Serial output for details.'];
      const devLine=e.d?`<div class="health-sub" style="color:var(--accent);margin-top:3px"><b>Device:</b> ${esc(e.d)}</div>`:'';
      const col=e.c===10?'var(--accent)':e.c===11?'var(--red)':'var(--yellow)';
      return `<div class="health-item"><div class="health-k" style="display:flex;justify-content:space-between"><span style="color:${col}">${info[0]}${Number(e.n)>1?' (\u00D7'+Number(e.n)+')':''}</span><span>${fmtAgo(Number(e.ago)||0)}</span></div><div class="health-sub" style="color:var(--text-secondary);margin-top:4px">${info[1]}</div>${devLine}<div class="health-sub" style="color:var(--green);margin-top:4px"><b>Note:</b> ${info[2]}</div></div>`;
    }).join('');
    $('alertStatus').textContent=`Unread: ${d.unread||0} \u00B7 Logged: ${evs.length}`;
  }catch{list.innerHTML='<div class="health-item">Failed to load /events</div>';}
}
$('btnWebBell').addEventListener('click',()=>{$('alertModal').hidden=false;loadWebAlerts();});
$('btnCloseAlert').addEventListener('click',()=>{$('alertModal').hidden=true;});
$('btnDoneAlert').addEventListener('click',()=>{$('alertModal').hidden=true;});
$('alertModal').addEventListener('click',e=>{if(e.target===$('alertModal'))$('alertModal').hidden=true;});
$('btnClearAlerts').addEventListener('click',async()=>{
  try{
    await fetch('/events/clear',{method:'POST'});
    updateWebBell(0);
    $('alertList').innerHTML='<div class="health-item"><div class="health-v" style="color:var(--green)">All Clear</div><div class="health-sub">No system alerts logged.</div></div>';
    $('alertStatus').textContent='All alerts cleared';
  }catch{}
});

function getFiltersState(){return{power:$('optPower').checked,voltage:$('optVoltage').checked,temperature:$('optTemp').checked,fan:$('optFan').checked,env:$('optEnv').checked};}
function applyFiltersState(f){
  if(!f||typeof f!=='object')return;
  Object.entries({optPower:f.power!==false,optVoltage:f.voltage!==false,optTemp:f.temperature!==false,optFan:f.fan!==false,optEnv:f.env!==false}).forEach(([id,chk])=>{
    const cb=$(id);if(!cb)return;cb.checked=chk;const chip=cb.closest('.chip');if(chip)chip.classList.toggle('checked',chk);
  });
}
async function saveFiltersToMcu(f){try{localStorage.setItem('pcDashboardFilters',JSON.stringify(f));}catch{}try{await fetch('/filters',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(f)});}catch{}}
['optPower','optVoltage','optTemp','optFan','optEnv'].forEach(id=>{
  const cb=$(id),chip=cb.closest('.chip');
  cb.addEventListener('change',()=>{if(chip)chip.classList.toggle('checked',cb.checked);if(current)render(current);else showMetricCards();saveFiltersToMcu(getFiltersState());});
});
function openAppearance(){$('appearanceModal').hidden=false;}function closeAppearance(){$('appearanceModal').hidden=true;}
$('btnToggleAppearance').addEventListener('click',()=>{$('appearanceModal').hidden?openAppearance():closeAppearance();});
$('btnCloseAppearance').addEventListener('click',closeAppearance);
$('appearanceModal').addEventListener('click',e=>{if(e.target===$('appearanceModal'))closeAppearance();});
document.addEventListener('keydown',e=>{
  if(e.key==='Escape'){
    if(!$('appearanceModal').hidden)closeAppearance();
    if(!$('healthModal').hidden)closeHealthModal();
    if(!$('monHealthModal').hidden)closeMonHealthModal();
    if(!$('alertModal').hidden)$('alertModal').hidden=true;
  }
});
const PRESETS={
  dark:{mode:'dark',bg:'#0b1120',panel:'#151f30',text:'#e8eef8',muted:'#93a4bb',accent:'#60a5fa',fontSize:'14px',transparency:0},
  midnight:{mode:'midnight',bg:'#060913',panel:'#0f172a',text:'#f1f5f9',muted:'#94a3b8',accent:'#38bdf8',fontSize:'14px',transparency:15},
  light:{mode:'light',bg:'#f1f5f9',panel:'#ffffff',text:'#172033',muted:'#64748b',accent:'#2563eb',fontSize:'14px',transparency:0}
};
function hexToRgba(hex,a){const c=hex.replace('#','');return `rgba(${parseInt(c.substring(0,2),16)},${parseInt(c.substring(2,4),16)},${parseInt(c.substring(4,6),16)},${a})`;}
function isLightHex(hex){const c=hex.replace('#',''),r=parseInt(c.substring(0,2),16),g=parseInt(c.substring(2,4),16),b=parseInt(c.substring(4,6),16);return(0.299*r+0.587*g+0.114*b)>145;}
function syncSegmentedButtons(mode,fs){
  currentMode=mode;currentFontSize=fs;
  document.querySelectorAll('#themePresetGroup .seg-btn').forEach(b=>b.classList.toggle('active',b.dataset.mode===mode));
  document.querySelectorAll('#fontSizeGroup .seg-btn').forEach(b=>b.classList.toggle('active',b.dataset.size===fs));
}
function applyTheme(s){
  const root=document.documentElement,tr=Math.min(100,Math.max(0,Number(s.transparency??0))),op=+(1-tr/100).toFixed(2);
  const mode=s.mode||'custom',fs=['12px','14px','16px','18px'].includes(s.fontSize)?s.fontSize:'14px';
  syncSegmentedButtons(mode,fs);
  root.style.setProperty('--bg',s.bg);root.style.setProperty('--panel',s.panel);root.style.setProperty('--panel-glass',hexToRgba(s.panel,op));
  root.style.setProperty('--text',s.text);root.style.setProperty('--muted',s.muted);root.style.setProperty('--accent',s.accent);
  root.style.setProperty('--dashboard-font-size',fs);
  $('bgColor').value=s.bg;$('bgColorHex').textContent=s.bg;$('panelColor').value=s.panel;$('panelColorHex').textContent=s.panel;
  $('textColor').value=s.text;$('textColorHex').textContent=s.text;$('mutedColor').value=s.muted;$('mutedColorHex').textContent=s.muted;
  $('accentColor').value=s.accent;$('accentColorHex').textContent=s.accent;$('transparency').value=tr;$('transparencyValue').textContent=tr+'%';
  if(mode==='light'||isLightHex(s.bg)){
    root.style.setProperty('color-scheme','light');root.style.setProperty('--bg-glow','#dbeafe');root.style.setProperty('--border','#cbd5e1');
    root.style.setProperty('--button-bg',`rgba(226,232,240,${Math.max(.25,op)})`);root.style.setProperty('--button-hover','#cbd5e1');
    root.style.setProperty('--button-active-bg',`rgba(220,252,231,${Math.max(.35,op)})`);root.style.setProperty('--button-active-border','#22c55e');
    root.style.setProperty('--table-header','#e2e8f0');root.style.setProperty('--table-border','#cbd5e1');root.style.setProperty('--text-secondary','#334155');
    root.style.setProperty('--status-green-bg',`rgba(220,252,231,${op})`);root.style.setProperty('--status-yellow-bg',`rgba(254,249,195,${op})`);root.style.setProperty('--status-red-bg',`rgba(255,228,230,${op})`);
  }else{
    root.style.setProperty('color-scheme','dark');root.style.setProperty('--bg-glow','#152137');root.style.setProperty('--border','#29374c');
    root.style.setProperty('--button-bg',`rgba(17,26,41,${Math.max(.2,op*.85)})`);root.style.setProperty('--button-hover','rgba(32,45,64,.9)');
    root.style.setProperty('--button-active-bg',`rgba(16,48,35,${Math.max(.25,op)})`);root.style.setProperty('--button-active-border','#28664b');
    root.style.setProperty('--table-header','#1a2639');root.style.setProperty('--table-border','#293548');root.style.setProperty('--text-secondary','#b9c8dc');
    root.style.setProperty('--status-green-bg',`rgba(16,41,30,${op})`);root.style.setProperty('--status-yellow-bg',`rgba(48,39,14,${op})`);root.style.setProperty('--status-red-bg',`rgba(53,23,23,${op})`);
  }
}
function getThemeSettings(){return{mode:currentMode,bg:$('bgColor').value,panel:$('panelColor').value,text:$('textColor').value,muted:$('mutedColor').value,accent:$('accentColor').value,fontSize:currentFontSize,transparency:Number($('transparency').value)};}
function sanitizeSettings(s){
  const vh=v=>typeof v==='string'&&/^#[0-9a-fA-F]{6}$/.test(v),vs=['12px','14px','16px','18px'];
  return{mode:['dark','midnight','light','custom'].includes(s.mode)?s.mode:'custom',bg:vh(s.bg)?s.bg:PRESETS.dark.bg,panel:vh(s.panel)?s.panel:PRESETS.dark.panel,text:vh(s.text)?s.text:PRESETS.dark.text,muted:vh(s.muted)?s.muted:PRESETS.dark.muted,accent:vh(s.accent)?s.accent:PRESETS.dark.accent,fontSize:vs.includes(s.fontSize)?s.fontSize:'14px',transparency:Number.isFinite(Number(s.transparency))?Math.min(100,Math.max(0,Number(s.transparency))):0};
}
async function saveSettingsToMcu(s){
  try{localStorage.setItem('pcDashboardTheme',JSON.stringify(s));}catch{}
  const res=await fetch('/settings',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(s)});
  if(res.status===401){location.replace('/');return;}
  if(!res.ok)throw new Error('HTTP '+res.status);const d=await res.json();if(d.ok!==true)throw new Error('Save failed');
}
document.querySelectorAll('#themePresetGroup .seg-btn').forEach(b=>b.addEventListener('click',()=>{const m=b.dataset.mode;if(PRESETS[m])applyTheme({...PRESETS[m],fontSize:currentFontSize});else{currentMode='custom';applyTheme(getThemeSettings());}$('themeMessage').textContent='Preview updated — click Save to MCU.';}));
document.querySelectorAll('#fontSizeGroup .seg-btn').forEach(b=>b.addEventListener('click',()=>{currentFontSize=b.dataset.size;applyTheme(getThemeSettings());$('themeMessage').textContent='Unsaved changes.';}));
['bgColor','panelColor','textColor','mutedColor','accentColor','transparency'].forEach(id=>$(id).addEventListener('input',()=>{if(id!=='transparency')currentMode='custom';applyTheme(getThemeSettings());$('themeMessage').textContent='Unsaved changes.';}));
$('saveTheme').addEventListener('click',async()=>{const b=$('saveTheme');b.disabled=true;$('themeMessage').textContent='Saving to Receiver...';try{await saveSettingsToMcu(getThemeSettings());$('themeMessage').textContent='Saved to MCU NVS!';}catch(err){$('themeMessage').textContent='Save failed: '+err.message;}finally{b.disabled=false;}});
$('resetTheme').addEventListener('click',async()=>{const b=$('resetTheme');b.disabled=true;const def={...PRESETS.dark};applyTheme(def);try{await saveSettingsToMcu(def);$('themeMessage').textContent='Reset & saved to MCU.';}catch{$('themeMessage').textContent='Reset locally (MCU offline).';}finally{b.disabled=false;}});
(function(){
  try{const st=localStorage.getItem('pcDashboardTheme');applyTheme(st?sanitizeSettings(JSON.parse(st)):PRESETS.dark);}catch{applyTheme(PRESETS.dark);}
  try{const sf=localStorage.getItem('pcDashboardFilters');if(sf)applyFiltersState(JSON.parse(sf));}catch{}
})();
async function loadSettingsFromMcu(){
  try{
    const res=await fetch('/settings',{cache:'no-store'});
    if(res.status===401){location.replace('/');return;}
    if(!res.ok)return;const d=await res.json();const s=sanitizeSettings(d);
    applyTheme(s);try{localStorage.setItem('pcDashboardTheme',JSON.stringify(s));}catch{}
    if(typeof d.lcdEnabled==='boolean')updateLcdButton(d.lcdEnabled);
    if(d.filters){applyFiltersState(d.filters);try{localStorage.setItem('pcDashboardFilters',JSON.stringify(d.filters));}catch{}if(current)render(current);else showMetricCards();}
  }catch{}
}
setView('card');showMetricCards();loadSettingsFromMcu();
(async function loopRefresh(){await refresh();setTimeout(loopRefresh,1000);})();
</script>
</body>
</html>
)HTML";
// ESP-NOW RECEIVE CALLBACK
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
void onEspNowReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  const uint8_t* srcMac = info ? info->src_addr : nullptr;
#else
void onEspNowReceive(const uint8_t *mac, const uint8_t *data, int len) {
  const uint8_t* srcMac = mac;
#endif
  bool validToken = (len == (int)sizeof(ESPNOW_SECRET)) &&
                    (memcmp(data, ESPNOW_SECRET, sizeof(ESPNOW_SECRET)) == 0);
#if CHECK_SENDER_MAC
  bool validMac = (srcMac != nullptr) && (memcmp(srcMac, ALLOWED_SENDER_MAC, 6) == 0);
#else
  bool validMac = true;
#endif
  bool accepted = validToken && validMac;
  if (srcMac != nullptr) {
    for (int i = 0; i < 6; i++) dbgRxMac[i] = srcMac[i];
  }
  dbgRxLen = (uint8_t)len;
  dbgRxValid = accepted;
  dbgRxFlag = true;
  if (!accepted) return;
  portENTER_CRITICAL(&cmdMux);
  if (!pulseActive && pendingCommands < MAX_PENDING_COMMANDS) {
    pendingCommands++;
  }
  portEXIT_CRITICAL(&cmdMux);
}
bool initEspNow() {
  uint8_t currentChannel = WiFi.channel();
  if (currentChannel != ESPNOW_CHANNEL) {
    Serial.println(F("ESP-NOW channel mismatch"));
    return false;
  }
  if (esp_now_init() != ESP_OK) return false;
  if (esp_now_register_recv_cb(onEspNowReceive) != ESP_OK) {
    esp_now_deinit();
    return false;
  }
  Serial.println(F("ESP-NOW receiver ready (ESP32 Secured)"));
  return true;
}
// RELAY / OPTOCOUPLER CONTROL
void processOptoCommands() {
  int64_t now = nowMs();
  if (pulseActive && (now - pulseStartMs >= PULSE_MS)) {
    digitalWrite(OPTO_PIN, RELAY_OFF);
    portENTER_CRITICAL(&cmdMux);
    pulseActive = false;
    portEXIT_CRITICAL(&cmdMux);
    Serial.println(F("PWR_SW released"));
  }
  bool triggerNow = false;
  portENTER_CRITICAL(&cmdMux);
  if (!pulseActive && pendingCommands > 0) {
    pendingCommands--;
    pulseActive = true;
    powerEventSeq++;
    triggerNow = true;
  }
  portEXIT_CRITICAL(&cmdMux);
  if (triggerNow) {
    digitalWrite(OPTO_PIN, RELAY_ON);
    pulseStartMs = now;
    Serial.println(F("PWR_SW pressed"));
  }
}
// LOGIN & LOGOUT HANDLERS (Password-Only, Permanent Session + Alert Bell Logging)
void handleLogin() {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  int64_t now = nowMs();
  if (now < loginLockUntilMs) {
    long waitSec = (long)((loginLockUntilMs - now + 999LL) / 1000LL);
    char errBuf[96];
    snprintf(errBuf, sizeof(errBuf),
             "{\"ok\":false,\"error\":\"Locked for %lds due to failed attempts.\"}", waitSec);
    server.send(429, "application/json", errBuf);
    return;
  }
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing password\"}");
    return;
  }
  StaticJsonDocument<192> doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err || !doc.is<JsonObject>()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid JSON\"}");
    return;
  }
  char tag[32];
  buildClientTag(tag, sizeof(tag));
  const char* p = doc["pass"] | "";
  if (strcmp(p, WEB_AUTH_PASS) == 0) {
    loginFailCount = 0;
    char tok[33];
    createNewSession(tok);
    char cookieHdr[112];
    // Permanent cookie until ESP32 reboots/reflashes or user clicks Sign Out
    snprintf(cookieHdr, sizeof(cookieHdr),
             "repos_sid=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=315360000", tok);
    server.sendHeader("Set-Cookie", cookieHdr);
    server.send(200, "application/json", "{\"ok\":true}");
    pushEvent(ERR_AUTH_LOGIN_OK, tag);
    Serial.printf("[AUTH] Login OK -> %s\n", tag);
  } else {
    loginFailCount++;
    if (loginFailCount >= 5) {
      loginFailCount = 0;
      loginLockUntilMs = now + 15000LL;
      pushEvent(ERR_AUTH_BRUTE_5X, tag);
      Serial.printf("[AUTH] 5x FAILED LOGIN (LOCKED 15s) -> %s\n", tag);
      server.send(429, "application/json",
                  "{\"ok\":false,\"error\":\"Wrong password 5 times! Locked for 15s.\"}");
      return;
    }
    char errMsg[80];
    snprintf(errMsg, sizeof(errMsg),
             "{\"ok\":false,\"error\":\"Wrong password (%u/5)\"}", (unsigned)loginFailCount);
    server.send(401, "application/json", errMsg);
    Serial.printf("[AUTH] Failed login (%u/5) -> %s\n", (unsigned)loginFailCount, tag);
  }
}
void handleLogout() {
  int idx = findValidSessionIndex();
  if (idx >= 0) {
    sessions[idx].active = false;
    memset(sessions[idx].token, 0, sizeof(sessions[idx].token));
  }
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.sendHeader("Set-Cookie", "repos_sid=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0");
  server.send(200, "application/json", "{\"ok\":true}");
}
// RECEIVE PC TELEMETRY DATA (Zero-String-Copy Direct Stream Parser)
void handleData() {
  server.sendHeader("Connection", "close");
  if (!isTrustedPc()) {
    IPAddress rip = server.client().remoteIP();
    Serial.printf("[SEC] Blocked /data from %u.%u.%u.%u\n", rip[0], rip[1], rip[2], rip[3]);
    server.send(403, "application/json", "{\"ok\":false,\"error\":\"Forbidden IP\"}");
    return;
  }
  WiFiClient client = server.client();
  DeserializationError err;
  pcDoc.clear();
  pcDoc.garbageCollect();
  if (server.hasArg("plain")) {
    const String& body = server.arg("plain");
    size_t len = body.length();
    if (len >= sizeof(rxInBuf)) {
      pushEvent(ERR_RX_PAYLOAD_503);
      server.send(413, "application/json", "{\"ok\":false,\"error\":\"Payload too large\"}");
      return;
    }
    memcpy(rxInBuf, body.c_str(), len);
    rxInBuf[len] = '\0';
    err = deserializeJson(pcDoc, rxInBuf, len);
  } else {
    err = deserializeJson(pcDoc, client);
  }
  if (err || !pcDoc.is<JsonObject>() || !pcDoc["sensors"].is<JsonArray>()) {
    Serial.printf("JSON parse error: %s\n", err ? err.c_str() : "Missing sensors array");
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid JSON\"}");
    return;
  }
  JsonArray sensors = pcDoc["sensors"].as<JsonArray>();
  for (int i = (int)sensors.size() - 1; i >= 0; --i) {
    JsonObject sensor = sensors[i];
    const char* device = sensor["device"] | "";
    const char* name   = sensor["name"]   | "";
    const char* type   = sensor["type"]   | "";
    if (strContainsCI(device, "nuvoton") || strContainsCI(device, "nct6798d")) {
      if (strcmp(type, "Fan") == 0 && strcmp(name, "Fan #2") == 0) {
        sensor["name"] = "CPU Fan";
      } else if (strcmp(type, "Fan") == 0 && strcmp(name, "Fan #3") == 0) {
        sensor["name"] = "Case Fan";
      } else {
        sensors.remove(i);
      }
    }
  }
  calculateRealPower(pcDoc);
  cpuCoreMaxTemp = findSensorRecursive(pcDoc.as<JsonVariantConst>(), "Core Max");
  gpuCoreTemp    = findSensorRecursive(pcDoc.as<JsonVariantConst>(), "GPU Core");
  static bool wasTempCrit = false;
  bool tempCrit = (isfinite(cpuCoreMaxTemp) && cpuCoreMaxTemp >= 95.0f) ||
                  (isfinite(gpuCoreTemp) && gpuCoreTemp >= 95.0f);
  if (tempCrit && !wasTempCrit) pushEvent(ERR_TEMP_CRIT);
  wasTempCrit = tempCrit;
  static bool wasPwrCrit = false;
  bool pwrCrit = (isfinite(dcOutputWatts) && dcOutputWatts >= 900.0f);
  if (pwrCrit && !wasPwrCrit) pushEvent(ERR_PWR_CRIT);
  wasPwrCrit = pwrCrit;
  size_t needed = measureJson(pcDoc);
  if (needed < 2 || needed >= sizeof(latestJsonBuf)) {
    Serial.printf("JSON too large (%u / %u bytes)\n", (unsigned)needed, (unsigned)sizeof(latestJsonBuf));
    pushEvent(ERR_RX_PAYLOAD_503);
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"Buffer overflow\"}");
    return;
  }
  latestJsonLen = serializeJson(pcDoc, latestJsonBuf, sizeof(latestJsonBuf));
  pcDoc.clear();
  pcDoc.garbageCollect();
  lastPcDataMs = nowMs();
  server.send(200, "application/json", "{\"ok\":true}");
}
// LIGHTWEIGHT SUMMARY API (Synced 1:1 with Monitor 192.168.1.116)
void handleSummary() {
  if (!requireAdminOrMonitorApi()) return;
  WiFiClient client = server.client();
  IPAddress mip = client.remoteIP();
  if (mip[0] != 0) {
    snprintf(monitorIpStr, sizeof(monitorIpStr), "%u.%u.%u.%u", mip[0], mip[1], mip[2], mip[3]);
    lastMonitorSeenMs = nowMs();
  }
  char buf[320];
  char amb[16], pwr[16], cpu[16], gpu[16], age[24];
  if (isfinite(ambientTemp))    snprintf(amb, sizeof(amb), "%.2f", ambientTemp);    else strcpy(amb, "null");
  if (isfinite(realPowerWatts)) snprintf(pwr, sizeof(pwr), "%.2f", realPowerWatts); else strcpy(pwr, "null");
  if (isfinite(cpuCoreMaxTemp)) snprintf(cpu, sizeof(cpu), "%.2f", cpuCoreMaxTemp); else strcpy(cpu, "null");
  if (isfinite(gpuCoreTemp))    snprintf(gpu, sizeof(gpu), "%.2f", gpuCoreTemp);    else strcpy(gpu, "null");
  if (lastPcDataMs < 0)         strcpy(age, "null");
  else                          snprintf(age, sizeof(age), "%lld", (long long)(nowMs() - lastPcDataMs));
  snprintf(buf, sizeof(buf),
    "{\"ambientTempC\":%s,\"realPowerWatts\":%s,\"cpuTemp\":%s,\"gpuTemp\":%s,"
    "\"lastPcDataAgeMs\":%s,\"lcdEnabled\":%s,\"powerSeq\":%lu,"
    "\"errUnread\":%u,\"errSeq\":%lu}",
    amb, pwr, cpu, gpu, age,
    lcdEnabled ? "true" : "false",
    (unsigned long)powerEventSeq,
    (unsigned)errUnread,
    (unsigned long)errSeq);
  client.setNoDelay(true);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.send(200, "application/json", buf);
}
// FULL WEB API
void handleApi() {
  if (!requireAdminApi()) return;
  if (latestJsonLen < 2 || latestJsonBuf[latestJsonLen - 1] != '}') {
    server.sendHeader("Connection", "close");
    server.send(500, "application/json", "{\"error\":\"Invalid stored JSON\"}");
    return;
  }
  int64_t now = nowMs();
  char tail[440];
  char ambBuf[16], presBuf[16], ageBuf[24];
  if (isfinite(ambientTemp)) snprintf(ambBuf, sizeof(ambBuf), "%.2f", ambientTemp);
  else strcpy(ambBuf, "null");
  if (isfinite(pressureHpa)) snprintf(presBuf, sizeof(presBuf), "%.2f", pressureHpa);
  else strcpy(presBuf, "null");
  if (lastPcDataMs < 0) strcpy(ageBuf, "null");
  else snprintf(ageBuf, sizeof(ageBuf), "%lld", (long long)(now - lastPcDataMs));
  bool monOnline = (lastMonitorSeenMs >= 0 && (now - lastMonitorSeenMs) <= 5000LL);
  int tailLen = snprintf(
    tail, sizeof(tail),
    ",\"ambientTempC\":%s,\"pressureHpa\":%s,\"lastPcDataAgeMs\":%s,"
    "\"lcdEnabled\":%s,\"powerSeq\":%lu,\"errUnread\":%u,\"errSeq\":%lu,"
    "\"monitorIp\":\"%s\",\"monitorOnline\":%s,\"deviceIp\":\"%s\","
    "\"wifiChannel\":%d,\"macAddress\":\"%s\",\"gatewayIp\":\"%s\"}",
    ambBuf, presBuf, ageBuf,
    lcdEnabled ? "true" : "false",
    (unsigned long)powerEventSeq,
    (unsigned)errUnread,
    (unsigned long)errSeq,
    monitorIpStr,
    monOnline ? "true" : "false",
    ipStr,
    WiFi.channel(),
    macStr,
    gwStr
  );
  if (tailLen <= 0 || tailLen >= (int)sizeof(tail)) {
    server.sendHeader("Connection", "close");
    server.send(500, "application/json", "{\"error\":\"Tail buffer error\"}");
    return;
  }
  size_t prefixLen = latestJsonLen - 1;
  WiFiClient client = server.client();
  client.setNoDelay(true);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.setContentLength(prefixLen + (size_t)tailLen);
  server.send(200, "application/json", "");

  if (writeClientAll(client, (const uint8_t*)latestJsonBuf, prefixLen)) {
    writeClientAll(client, (const uint8_t*)tail, (size_t)tailLen);
  }
}
// SETTINGS API
void handleGetSettings() {
  if (!requireAdminApi()) return;
  StaticJsonDocument<512> doc;
  doc["lcdEnabled"] = lcdEnabled;
  doc["mode"] = appSettings.themeMode;
  doc["bg"] = appSettings.bg;
  doc["panel"] = appSettings.panel;
  doc["text"] = appSettings.text;
  doc["muted"] = appSettings.muted;
  doc["accent"] = appSettings.accent;
  char fsBuf[8];
  snprintf(fsBuf, sizeof(fsBuf), "%upx", (unsigned)appSettings.fontSize);
  doc["fontSize"] = fsBuf;
  doc["transparency"] = appSettings.transparency;
  JsonObject filters = doc.createNestedObject("filters");
  filters["power"]       = (appSettings.filterMask & (1 << 0)) != 0;
  filters["voltage"]     = (appSettings.filterMask & (1 << 1)) != 0;
  filters["temperature"] = (appSettings.filterMask & (1 << 2)) != 0;
  filters["fan"]         = (appSettings.filterMask & (1 << 3)) != 0;
  filters["env"]         = (appSettings.filterMask & (1 << 4)) != 0;
  char out[512];
  serializeJson(doc, out, sizeof(out));
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.send(200, "application/json", out);
}
void handleSaveSettings() {
  if (!requireAdminApi()) return;
  server.sendHeader("Connection", "close");
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing JSON body\"}");
    return;
  }
  StaticJsonDocument<512> doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err || !doc.is<JsonObject>()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid JSON\"}");
    return;
  }
  const char* mode   = doc["mode"]   | "";
  const char* bg     = doc["bg"]     | "";
  const char* panel  = doc["panel"]  | "";
  const char* text   = doc["text"]   | "";
  const char* muted  = doc["muted"]  | "";
  const char* accent = doc["accent"] | "";
  if (!isValidHexColor(bg) || !isValidHexColor(panel) ||
      !isValidHexColor(text) || !isValidHexColor(muted) ||
      !isValidHexColor(accent)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid hex color\"}");
    return;
  }
  int t = doc["transparency"] | 0;
  if (t < 0) t = 0;
  if (t > 100) t = 100;
  uint8_t fs = 14;
  if (doc["fontSize"].is<int>()) {
    fs = (uint8_t)doc["fontSize"].as<int>();
  } else if (doc["fontSize"].is<const char*>()) {
    fs = (uint8_t)atoi(doc["fontSize"].as<const char*>());
  }
  if (fs != 12 && fs != 14 && fs != 16 && fs != 18) fs = 14;
  if (strlen(mode) > 0) {
    strlcpy(appSettings.themeMode, mode, sizeof(appSettings.themeMode));
  } else {
    strlcpy(appSettings.themeMode, "custom", sizeof(appSettings.themeMode));
  }
  strlcpy(appSettings.bg, bg, sizeof(appSettings.bg));
  strlcpy(appSettings.panel, panel, sizeof(appSettings.panel));
  strlcpy(appSettings.text, text, sizeof(appSettings.text));
  strlcpy(appSettings.muted, muted, sizeof(appSettings.muted));
  strlcpy(appSettings.accent, accent, sizeof(appSettings.accent));
  appSettings.fontSize = fs;
  appSettings.transparency = (uint8_t)t;
  saveSettings();
  Serial.println(F("Appearance settings saved to NVS"));
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", "{\"ok\":true}");
}
void handleSaveFilters() {
  if (!requireAdminApi()) return;
  server.sendHeader("Connection", "close");
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing JSON body\"}");
    return;
  }
  StaticJsonDocument<192> doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err || !doc.is<JsonObject>()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid JSON\"}");
    return;
  }
  uint8_t mask = 0;
  if (doc["power"] | true)       mask |= (1 << 0);
  if (doc["voltage"] | true)     mask |= (1 << 1);
  if (doc["temperature"] | true) mask |= (1 << 2);
  if (doc["fan"] | true)         mask |= (1 << 3);
  if (doc["env"] | true)         mask |= (1 << 4);
  appSettings.filterMask = mask;
  saveSettings();
  Serial.printf("Display filters saved to NVS (mask=0x%02X)\n", mask);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", "{\"ok\":true}");
}
// LCD WEB CONTROL
void handleLcdStatus() {
  if (!requireAdminOrMonitorApi()) return;
  char buf[32];
  snprintf(buf, sizeof(buf), "{\"lcdEnabled\":%s}", lcdEnabled ? "true" : "false");
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.send(200, "application/json", buf);
}
void handleLcdControl() {
  if (!requireAdminOrMonitorApi()) return;
  server.sendHeader("Connection", "close");
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing JSON body\"}");
    return;
  }
  StaticJsonDocument<64> doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err || !doc["enabled"].is<bool>()) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid enabled value\"}");
    return;
  }
  lcdEnabled = doc["enabled"].as<bool>();
  if (lcdEnabled) {
    lcd.backlight();
    showLcdPage();
  } else {
    lcd.noBacklight();
  }
  saveSettings();
  char buf[48];
  snprintf(buf, sizeof(buf), "{\"ok\":true,\"lcdEnabled\":%s}", lcdEnabled ? "true" : "false");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", buf);
  Serial.printf("LCD backlight saved to NVS: %s\n", lcdEnabled ? "ON" : "OFF");
}
// PC POWER CONTROL (Admin Web, Monitor IP, or Wi-Fi Sender with X-Sender-Key)
void handlePcPowerControl() {
  if (!isTrustedMonitor() && !hasValidSession() && !isTrustedSenderKey()) {
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Connection", "close");
    server.send(401, "application/json", "{\"ok\":false,\"error\":\"Unauthorized\"}");
    return;
  }
  server.sendHeader("Connection", "close");
  if (!server.hasArg("plain")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Missing JSON body\"}");
    return;
  }
  StaticJsonDocument<64> doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err || !doc["press"].is<bool>() || doc["press"].as<bool>() != true) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"Invalid command\"}");
    return;
  }
  bool queued = false;
  portENTER_CRITICAL(&cmdMux);
  if (!pulseActive && pendingCommands < MAX_PENDING_COMMANDS) {
    pendingCommands++;
    queued = true;
  }
  portEXIT_CRITICAL(&cmdMux);
  server.sendHeader("Cache-Control", "no-store");
  if (!queued) {
    server.send(200, "application/json", "{\"ok\":true,\"alreadyActive\":true,\"pulseMs\":600}");
    return;
  }
  server.send(202, "application/json", "{\"ok\":true,\"queued\":true,\"pulseMs\":600}");
  Serial.println(F("PC power command queued"));
}
// BMP280 SENSOR READ
void readBmp() {
  int64_t now = nowMs();
  if (now - lastBmpReadMs < 1000LL) return;
  lastBmpReadMs = now;
  if (!bmpAvailable) {
    static int64_t lastReinitMs = -30000LL;
    if (now - lastReinitMs >= 30000LL) {
      lastReinitMs = now;
      recoverI2CBus();
    }
    return;
  }
  float temperature = bmp.readTemperature();
  float pressure = bmp.readPressure() / 100.0F;
  if (isfinite(temperature) && temperature > -40.0F && temperature < 85.0F &&
      isfinite(pressure) && pressure >= 300.0F && pressure <= 1100.0F) {
    ambientTemp = temperature;
    pressureHpa = pressure;
    bmpFailCount = 0;
  } else if (++bmpFailCount >= 10) {
    bmpAvailable = false;
    ambientTemp = NAN;
    pressureHpa = NAN;
    pushEvent(ERR_RX_BMP280_FAIL);
    recoverI2CBus();
  }
}
// WIFI CONNECTION (24/7 Hardened)
static volatile uint8_t lastWifiDiscReason = 0;
static volatile bool wifiEventHooked = false;
void onWifiDiagEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    Serial.println(F("\n[WIFI] Associated with AP"));
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    Serial.println(F("\n[WIFI] Static IP assigned"));
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    lastWifiDiscReason = info.wifi_sta_disconnected.reason;
    Serial.printf("\n[WIFI] Disconnected! reason=%u\n", (unsigned)lastWifiDiscReason);
  }
}
bool connectWiFi() {
  WiFi.persistent(false); // Prevent Flash NVS writes on reconnect loops
  if (!wifiEventHooked) {
    WiFi.onEvent(onWifiDiagEvent);
    wifiEventHooked = true;
  }
  WiFi.disconnect(false, false);
  delay(100);
  WiFi.mode(WIFI_STA);
  // Limit TX power to 17 dBm to prevent RF calibration voltage sags during handshake
  WiFi.setTxPower(WIFI_POWER_17dBm);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  if (!WiFi.config(local_IP, gateway, subnet, primaryDNS)) {
    Serial.println(F("Static IP configuration failed"));
    return false;
  }
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print(F("Connecting to Wi-Fi"));
  int64_t startMs = nowMs();
  while (WiFi.status() != WL_CONNECTED && (nowMs() - startMs) < 20000LL) {
    delay(300);
    safeWdtReset();
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[WIFI] Connection failed! status=%d, last_reason=%u\n",
                  (int)WiFi.status(), (unsigned)lastWifiDiscReason);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);
    delay(200);
    int n = WiFi.scanNetworks();
    Serial.printf("[WIFI] Scan found %d networks:\n", n);
    for (int i = 0; i < n; i++) {
      Serial.printf("  %d) %s | %d dBm | Ch:%d\n",
                    i + 1, WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.channel(i));
    }
    return false;
  }
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  strlcpy(macStr, WiFi.macAddress().c_str(), sizeof(macStr));
  IPAddress ip = WiFi.localIP();
  IPAddress gw = WiFi.gatewayIP();
  snprintf(ipStr, sizeof(ipStr), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
  snprintf(gwStr, sizeof(gwStr), "%u.%u.%u.%u", gw[0], gw[1], gw[2], gw[3]);
  uint8_t pri = 0;
  wifi_second_chan_t sec = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&pri, &sec);
  Serial.println(F("Wi-Fi connected"));
  Serial.print(F("Receiver IP: ")); Serial.println(ipStr);
  Serial.print(F("Gateway: ")); Serial.println(gwStr);
  Serial.printf("Wi-Fi channel: %d | RSSI: %d dBm | sec=%d\n", WiFi.channel(), WiFi.RSSI(), (int)sec);
  return true;
}
// INDUSTRIAL WATCHDOG
void systemWatchdog() {
  if (Update.isRunning()) return;
  static int64_t lastCheckMs = 0;
  static int64_t wifiLostSinceMs = -1;
  static uint8_t wifiRetryStage = 0;
  static uint8_t lowHeapCount = 0;
  static bool wasPcOffline = false;
  int64_t now = nowMs();
  if (now - lastCheckMs < 5000LL) return;
  lastCheckMs = now;
  if (WiFi.status() != WL_CONNECTED) {
    if (wifiLostSinceMs < 0) {
      wifiLostSinceMs = now;
      wifiRetryStage = 0;
      pushEvent(ERR_RX_WIFI_DROP);
      Serial.println(F("[WDT] Wi-Fi lost, waiting auto-reconnect..."));
    } else if ((now - wifiLostSinceMs) >= 60000LL && wifiRetryStage == 0) {
      wifiRetryStage = 1;
      Serial.println(F("[WDT] Wi-Fi down 60s -> reconnect"));
      WiFi.reconnect();
    } else if ((now - wifiLostSinceMs) >= 120000LL && wifiRetryStage == 1) {
      wifiRetryStage = 2;
      Serial.println(F("[WDT] Wi-Fi down 120s -> deep reconnect #2"));
      WiFi.disconnect(false, false);
      delay(50);
      WiFi.config(local_IP, gateway, subnet, primaryDNS);
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    } else if ((now - wifiLostSinceMs) >= 180000LL) {
      Serial.println(F("[WDT] Wi-Fi dead 3m -> restarting ESP32"));
      delay(100);
      ESP.restart();
    }
  } else {
    wifiLostSinceMs = -1;
    wifiRetryStage = 0;
  }
  if (ESP.getMaxAllocHeap() < 16384) {
    lowHeapCount++;
    if (lowHeapCount == 1) pushEvent(ERR_RX_HEAP_LOW);
    Serial.printf("[WDT] Low maxAllocHeap=%u (%u/3)\n",
                  (unsigned)ESP.getMaxAllocHeap(), lowHeapCount);
    if (lowHeapCount >= 3) {
      Serial.println(F("[WDT] Critical heap fragmentation -> restarting ESP32"));
      delay(100);
      ESP.restart();
    }
  } else {
    lowHeapCount = 0;
  }
  bool pcStale = (lastPcDataMs >= 0 && (now - lastPcDataMs > 8000LL));
  if (pcStale && !wasPcOffline) {
    wasPcOffline = true;
    pushEvent(ERR_PC_OFFLINE);
  } else if (!pcStale && lastPcDataMs >= 0) {
    wasPcOffline = false;
  }
  if (getUptimeSeconds() >= 30ULL * 86400ULL) {
    bool pcIdle = (lastPcDataMs < 0) || ((now - lastPcDataMs) > 600000LL);
    bool relayIdle = false;
    portENTER_CRITICAL(&cmdMux);
    relayIdle = !pulseActive && (pendingCommands == 0);
    portEXIT_CRITICAL(&cmdMux);
    if (pcIdle && relayIdle) {
      Serial.println(F("[MAINT] 30-day scheduled clean reboot"));
      delay(100);
      ESP.restart();
    }
  }
}
// SETUP
void setup() {
  digitalWrite(OPTO_PIN, RELAY_OFF);
  pinMode(OPTO_PIN, OUTPUT);
  Serial.begin(115200);
  delay(100);
  Serial.println();
  Serial.println(F("RePOS - Receiver (ESP32 24/7 Secured)"));
  initResetReason();
  loadSettings();
  initI2CBus();
  lcd.init();
  if (lcdEnabled) lcd.backlight();
  else lcd.noBacklight();
  lcdLine(0, "PC Monitor");
  lcdLine(1, "Starting...");
  bmpAvailable = bmp.begin(0x76) || bmp.begin(0x77);
  if (!bmpAvailable) {
    pushEvent(ERR_RX_BMP280_FAIL);
  }
  Serial.printf("BMP280 status: %s\n", bmpAvailable ? "FOUND" : "NOT FOUND");
  lcdLine(0, "Connecting WiFi");
  lcdLine(1, "Please wait");
  if (!connectWiFi()) {
    lcdLine(0, "WiFi Wait 20s");
    lcdLine(1, "Cooldown...");
    Serial.println(F("Wi-Fi failed at boot. Cooling down 20s before restart..."));
    for (int i = 0; i < 20; i++) {
      delay(1000);
      safeWdtReset();
    }
    ESP.restart();
  }
  espNowAvailable = initEspNow();
  if (!espNowAvailable) {
    pushEvent(ERR_RX_ESPNOW_CH);
    Serial.println(F("Warning: ESP-NOW remote control is unavailable"));
  }
  lcdLine(0, "WiFi Connected");
  lcdLine(1, ipStr);
  delay(1200);
  pcDoc.clear();
  const char* headerKeys[] = {"X-OTA-Pass", "X-Sender-Key", "Cookie", "User-Agent"};
  server.collectHeaders(headerKeys, 4);
  server.enableDelay(false); // Low-latency TCP_NODELAY for Monitor polling
  server.on("/", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Connection", "close");
    if (hasValidSession()) {
      server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
    } else {
      server.send_P(200, "text/html; charset=utf-8", LOGIN_HTML);
    }
  });
  server.on("/login", HTTP_POST, handleLogin);
  server.on("/logout", HTTP_POST, handleLogout);
  server.on("/favicon.svg", HTTP_GET, []() {
    server.sendHeader("Connection", "close");
    server.send_P(
      200,
      "image/svg+xml",
      R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
<rect width="64" height="64" rx="12" fill="#0b1120"/>
<text x="32" y="46" font-family="Arial,sans-serif" font-size="44" text-anchor="middle" fill="#4ade80">&#8984;</text>
</svg>)SVG"
    );
  });
  server.on("/summary", HTTP_GET, handleSummary);
  server.on("/api", HTTP_GET, handleApi);
  server.on("/data", HTTP_POST, handleData);
  server.on("/settings", HTTP_GET, handleGetSettings);
  server.on("/settings", HTTP_POST, handleSaveSettings);
  server.on("/filters", HTTP_POST, handleSaveFilters);
  server.on("/pc/power", HTTP_POST, handlePcPowerControl);
  server.on("/lcd/status", HTTP_GET, handleLcdStatus);
  server.on("/lcd/control", HTTP_POST, handleLcdControl);
  server.on("/events", HTTP_GET, []() {
    if (!requireAdminOrMonitorApi()) return;
    static char buf[1280];
    int pos = 0;
    uint64_t nowSec = getUptimeSeconds();
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      "{\"unread\":%u,\"seq\":%lu,\"events\":[",
      (unsigned)errUnread, (unsigned long)errSeq);
    for (uint8_t i = 0; i < eventCount; i++) {
      uint8_t idx = (eventHead + MAX_EVENTS - 1 - i) % MAX_EVENTS;
      uint64_t ago = (nowSec >= eventLog[idx].lastUptimeSec)
                       ? (nowSec - eventLog[idx].lastUptimeSec) : 0ULL;
      if (eventLog[idx].detail[0] != '\0') {
        pos += snprintf(buf + pos, sizeof(buf) - pos,
          "%s{\"c\":%u,\"n\":%u,\"ago\":%llu,\"d\":\"%s\"}",
          (i > 0 ? "," : ""),
          (unsigned)eventLog[idx].code,
          (unsigned)eventLog[idx].count,
          (unsigned long long)ago,
          eventLog[idx].detail);
      } else {
        pos += snprintf(buf + pos, sizeof(buf) - pos,
          "%s{\"c\":%u,\"n\":%u,\"ago\":%llu}",
          (i > 0 ? "," : ""),
          (unsigned)eventLog[idx].code,
          (unsigned)eventLog[idx].count,
          (unsigned long long)ago);
      }
      if (pos >= (int)sizeof(buf) - 80) break;
    }
    snprintf(buf + pos, sizeof(buf) - pos, "]}");
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Connection", "close");
    server.send(200, "application/json", buf);
  });
  server.on("/events/clear", HTTP_POST, []() {
    if (!requireAdminOrMonitorApi()) return;
    errUnread = 0;
    eventCount = 0;
    eventHead = 0;
    errSeq++;
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Connection", "close");
    server.send(200, "application/json", "{\"ok\":true}");
  });
  server.on("/health", HTTP_GET, []() {
    if (!requireAdminApi()) return;
    int64_t now = nowMs();
    char buf[400];
    char pcAgeBuf[24];
    char monAgeBuf[24];
    if (lastPcDataMs < 0) strcpy(pcAgeBuf, "null");
    else snprintf(pcAgeBuf, sizeof(pcAgeBuf), "%lld", (long long)(now - lastPcDataMs));
    if (lastMonitorSeenMs < 0) strcpy(monAgeBuf, "null");
    else snprintf(monAgeBuf, sizeof(monAgeBuf), "%lld", (long long)(now - lastMonitorSeenMs));
    snprintf(buf, sizeof(buf),
      "{\"ok\":true,\"device\":\"Receiver\",\"uptimeSec\":%llu,\"rssi\":%d,"
      "\"freeHeap\":%u,\"maxFreeBlock\":%u,\"jsonBytes\":%u,\"pcAgeMs\":%s,"
      "\"monitorIp\":\"%s\",\"monitorAgeMs\":%s,\"freeOtaBytes\":%u,\"resetReason\":\"%s\"}",
      (unsigned long long)getUptimeSeconds(),
      WiFi.RSSI(),
      (unsigned)ESP.getFreeHeap(),
      (unsigned)ESP.getMaxAllocHeap(),
      (unsigned)latestJsonLen,
      pcAgeBuf,
      monitorIpStr,
      monAgeBuf,
      (unsigned)ESP.getFreeSketchSpace(),
      resetReasonStr
    );
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Connection", "close");
    server.send(200, "application/json", buf);
  });
  server.on("/update", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Connection", "close");
    if (!hasValidSession()) {
      server.sendHeader("Location", "/");
      server.send(302, "text/plain", "Redirecting to login...");
      return;
    }
    server.send_P(200, "text/html; charset=utf-8", UPDATE_HTML);
  });
  server.on("/update", HTTP_POST,
    []() {
      int64_t now = nowMs();
      server.sendHeader("Connection", "close");
      if (now < loginLockUntilMs) {
        server.send(429, "application/json", "{\"ok\":false,\"error\":\"Too many failed attempts. Locked 15s!\"}");
        return;
      }
      bool authed = (server.header("X-OTA-Pass") == WEB_AUTH_PASS);
      if (!authed) {
        char tag[32];
        buildClientTag(tag, sizeof(tag));
        loginFailCount++;
        if (loginFailCount >= 5) {
          loginFailCount = 0;
          loginLockUntilMs = now + 15000LL;
          pushEvent(ERR_AUTH_BRUTE_5X, tag);
          server.send(429, "application/json", "{\"ok\":false,\"error\":\"Wrong password 5x! Locked 15s.\"}");
          return;
        }
        server.send(401, "application/json", "{\"ok\":false,\"error\":\"Invalid password!\"}");
        return;
      }
      loginFailCount = 0;
      bool ok = !Update.hasError();
      server.send(ok ? 200 : 500, "application/json",
        ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"Flash write failed!\"}");
      if (ok) {
        delay(400);
        ESP.restart();
      } else {
        showLcdPage();
      }
    },
    []() {
      static bool otaAuthed = false;
      HTTPUpload& upload = server.upload();
      safeWdtReset();
      if (upload.status == UPLOAD_FILE_START) {
        otaAuthed = (nowMs() >= loginLockUntilMs) && (server.header("X-OTA-Pass") == WEB_AUTH_PASS);
        if (!otaAuthed) return;
        otaLastChunkMs = nowMs();
        lcdLine(0, "Web OTA");
        lcdLine(1, "Updating...");
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
          Update.printError(Serial);
        }
            } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (otaAuthed && Update.isRunning()) {
          otaLastChunkMs = nowMs();
          if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            Update.printError(Serial);
          }
        }
      } else if (upload.status == UPLOAD_FILE_END) {
        if (otaAuthed && Update.isRunning()) {
          if (!Update.end(true)) {
            Update.printError(Serial);
          }
        }
      } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (otaAuthed && Update.isRunning()) {
          Update.abort();
          showLcdPage();
        }
      }
      yield();
    }
  );
  server.onNotFound([]() {
    server.sendHeader("Connection", "close");
    server.send(404, "text/plain", "404 - Endpoint not found");
  });
  server.begin();
  Serial.println(F("HTTP server started"));
  Serial.print(F("Dashboard URL: http://"));
  Serial.println(ipStr);
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  esp_task_wdt_config_t twdt_config = {
    .timeout_ms = 15000,
    .idle_core_mask = 0,
    .trigger_panic = true
  };
  if (esp_task_wdt_reconfigure(&twdt_config) != ESP_OK) {
    esp_task_wdt_init(&twdt_config);
  }
  if (esp_task_wdt_status(NULL) != ESP_OK) {
    esp_task_wdt_add(NULL);
  }
#else
  esp_task_wdt_init(15, true);
  esp_task_wdt_add(NULL);
#endif

  lastLcdPageMs = nowMs();
  lastBmpReadMs = -1000LL;
  lcdPage = 0;
  readBmp();
  showLcdPage();
}
// MAIN LOOP
void loop() {
  esp_task_wdt_reset();
  if (dbgRxFlag) {
    dbgRxFlag = false;
    Serial.printf("[ESP-NOW RX] MAC=%02X:%02X:%02X:%02X:%02X:%02X len=%u -> %s\n",
                  dbgRxMac[0], dbgRxMac[1], dbgRxMac[2], dbgRxMac[3], dbgRxMac[4], dbgRxMac[5],
                  dbgRxLen, dbgRxValid ? "ACCEPTED" : "REJECTED");
  }
  server.handleClient();
  if (Update.isRunning() && (nowMs() - otaLastChunkMs > 20000LL)) {
    Update.abort();
    showLcdPage();
    Serial.println(F("[OTA] Timeout -> aborted"));
  }
  if (!Update.isRunning()) {
    processOptoCommands();
    readBmp();
    int64_t now = nowMs();
    if (now - lastLcdPageMs >= 3000LL) {
      lastLcdPageMs = now;
      lcdPage = (lcdPage + 1) % 5;
      showLcdPage();
    }
  }
  systemWatchdog();
  yield();
}