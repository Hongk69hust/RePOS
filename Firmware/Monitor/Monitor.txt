/*
   RePOS — Monitor (ESP32 3.5" ST7796 + GT911 Touch)
   Monitor is a part of RePOS ecosystem, which is released on 24/11/2026
   This section allows you to view GPU and CPU metrics, case temperatures, 
  and PC power status. You can also monitor performance while running games,
  control PC power (turning it on or off), manage the LCD backlight remotely, 
  receive and view notifications, and customize settings such as brightness 
  and color—all via the touchscreen. 
   Author: Chu Xuan Hong (Chu Xuân Hồng)
*/
#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <Update.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <LovyanGFX.hpp>
#include <lvgl.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <time.h>
#include <sys/time.h>
#include <math.h>
#include <strings.h>
#include <esp_task_wdt.h>
static_assert(sizeof(time_t) >= 8, "Chose ESP32 Board Core 3.x (64-bit time_t)!");
#define DEBUG_TOUCH 0
// CONFIGURATION
const char* WIFI_SSID       = "YOUR_WIFI_SSID"; // Enter your wifi name
const char* WIFI_PASS       = "YOUR_WIFI_PASS"; // Enter your wifi password
// Static IP matching Receiver's monitorAllowedIP (192.168.1.116)
IPAddress local_IP(192, 168, 1, 116); // You can also adjust IP if you want, 116 is just an example
IPAddress gateway(192, 168, 1, 1); // Address of the Wi-Fi access point / router
IPAddress subnet(255, 255, 255, 0); // Most home networks default to 255, 255, 255, 0
IPAddress primaryDNS(192, 168, 1, 1); // Enter the same value as IP gateway, or use 8, 8, 8, 8; this will work on any network.
const char* API_URL         = "http://192.168.1.115/summary";
const char* EVENTS_URL      = "http://192.168.1.115/events";
const char* EVENTS_CLR_URL  = "http://192.168.1.115/events/clear";
const char* POWER_URL       = "http://192.168.1.115/pc/power";
const char* LCD_CONTROL_URL = "http://192.168.1.115/lcd/control";
const char* RTSS_PC_URL     = "http://192.168.1.12:5055"; // http://Your PC IP:5055
const char* OTA_USER        = "Monitor"; // You can change username if you want
const char* OTA_PASS        = "YOUR_OTA_PASS"; // Enter password for update web OTA
const long  GMT_OFFSET_SEC      = 7 * 3600;
const int   DAYLIGHT_OFFSET_SEC = 0;
const uint32_t REFRESH_INTERVAL    = 1000;
const uint32_t WIFI_RETRY_INTERVAL = 15000;
const uint32_t WIFI_WDT_RESTART_MS = 180000;
const uint32_t BOOT_TIMEOUT_MS     = 10000;
const uint8_t  MCU_FAIL_THRESHOLD  = 6;   // 6s debounce to prevent false drops when Receiver serves Web UI
#define BACKLIGHT_PIN 27
#define BAT_ADC_PIN   39
#define CHG_SENSE_PIN 36
const float BAT_DIVIDER_RATIO = 2.0f; /* You should change this if you can, why? The voltage divider resistor 
pair you soldered to GPIO 39 (VN) usually has an error of ±1% to ±5%, plus the ADC error of each ESP32 chip. 
If the actual resistor pair divides to 2.06 instead of 2.00, a full battery voltage of 4.20V but the ESP32 
only sees 4.07V → no matter how good the battery is, it will still only show ~85-90% and may never reach 100%.
How to adjust:
1. Measure the actual voltage across the battery terminals on the UPS circuit using a multimeter (for example, measure 4.18V).
2. Check the batFilteredV value that the ESP32 reads via Serial (e.g., 4.05V).
3. Recalculate: 2.0 * (4.18 / 4.05) = 2.064f → Correct BAT_DIVIDER_RATIO = 2.064f; this is the permanent standard for all battery types.*/
const float TEMP_YELLOW    = 75.0f;
const float TEMP_RED       = 95.0f;
const float AMBIENT_YELLOW = 45.0f;
const float AMBIENT_RED    = 55.0f;
const float POWER_YELLOW   = 800.0f;
const float POWER_RED      = 900.0f;
#define CMD_IDLE    0
#define CMD_SENDING 1
#define CMD_OK      2
#define CMD_ERR     3
#define TAB_LIVE  0
#define TAB_CHART 1
#define TAB_FPS   2
#define MAX_FPS_GAMES     6
#define ICON_CACHE_SIZE   4
#define GAME_ICON_W       36
#define GAME_ICON_H       36
#define GAME_ICON_BYTES   (GAME_ICON_W * GAME_ICON_H * 2)
#define MAX_RX_EVENTS     16
#define MAX_MON_EVENTS    12
#define MAX_KNOWN_OTA_IPS 8
// Monitor local event codes (100+ so they never collide with Receiver codes 1..11)
enum MonErrCode : uint8_t {
  MERR_MON_MCU_OFFLINE   = 100,
  MERR_MON_RTSS_OFFLINE  = 101,
  MERR_MON_OTA_NEW_DEV   = 102,
  MERR_MON_OTA_FAIL_5    = 103,
  MERR_MON_ABNORMAL_RST  = 104
};
struct AlertEventItem {
  uint8_t  code;
  uint8_t  count;
  uint32_t agoSec;
  char     meta[32];
};
struct FpsGameInfo {
  int   pid = 0;
  char  title[42] = {0};
  char  api[12] = {0};
  char  start[8] = {0};
  char  dur[12] = {0};
  char  iconHash[12] = {0};
  float fps = NAN, low1 = NAN, low01 = NAN, avg = NAN, maxFps = NAN, frametime = NAN;
};
struct TelemetryData {
  float caseTemp = NAN, cpuTemp = NAN, gpuTemp = NAN, pcPower = NAN;
  bool wifiConnected = false, mcuOnline = false, pcOnline = false;
  int8_t wifiRssi = -127;
  uint32_t sampleSeq = 0;
  uint32_t pcOnlineSinceMs = 0;
  float lastPcAgeMs = NAN;
  bool powerCmdRequested = false; int powerCmdResult = CMD_IDLE; uint32_t powerCmdSeq = 0;
  bool lcdKnown = false, lcdEnabled = true, lcdCmdRequested = false, lcdCmdTarget = false;
  int lcdCmdResult = CMD_IDLE; uint32_t lcdSeq = 0, lcdCmdSeq = 0;
  bool bridgeOnline = false, rtssRunning = false;
  float rtssCpuLoad = NAN, rtssCpuClk = NAN, rtssGpuLoad = NAN, rtssGpuTemp = NAN;
  float rtssGpuClk = NAN, rtssGpuPwr = NAN, rtssGpuFan = NAN;
  float rtssVramUsed = NAN, rtssVramTotal = NAN, rtssRamUsed = NAN, rtssRamPct = NAN;
  uint8_t gameCount = 0;
  FpsGameInfo games[MAX_FPS_GAMES];
  uint32_t fpsSeq = 0;
  int wantedIconPid = 0;
  char wantedIconHash[12] = {0};
  uint32_t iconSeq = 0;
  uint16_t rxErrUnread = 0, monErrUnread = 0;
  uint32_t rxErrSeq = 0, uiAlertSeq = 0;
  bool     rxErrSeqKnown = false;
  uint8_t  rxEventCount = 0, monEventCount = 0;
  AlertEventItem rxEvents[MAX_RX_EVENTS];
  AlertEventItem monEvents[MAX_MON_EVENTS];
  bool     fetchEventsRequested = false;
  bool     clearEventsRequested = false;
  bool     localPowerSuppressActive = false;
  uint32_t lastLocalPowerCmdMs = 0;
};
struct IconCacheEntry {
  int      pid = 0;
  char     iconHash[12] = {0};
  bool     valid = false;
  uint32_t lastUsedSeq = 0;
  uint8_t  buf[GAME_ICON_BYTES];
};
// CUSTOM DARK OTA PAGE (/update)
const char MON_UPDATE_HTML[] PROGMEM =
  "<!DOCTYPE html><html lang='en'><head><meta charset='UTF-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1'>"
  "<link rel='icon' type='image/svg+xml' href='/favicon.svg'>"
  "<title>RePOS — Monitor OTA</title>"
  "<style>"
  "*{box-sizing:border-box}"
  "body{margin:0;min-height:100vh;display:grid;place-items:center;padding:20px;background:radial-gradient(circle at top right,#152137,#0b1120 55%);color:#e8eef8;font-family:Inter,'Segoe UI',system-ui,sans-serif}"
  ".card{width:100%;max-width:460px;padding:24px;border-radius:14px;border:1px solid #29374c;background:#151f30;box-shadow:0 24px 60px rgba(0,0,0,.5)}"
  ".head{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:16px;padding-bottom:14px;border-bottom:1px solid #29374c}"
  ".title{display:flex;align-items:center;gap:10px;font-size:1.1rem;font-weight:750}"
  ".badge{width:34px;height:34px;display:grid;place-items:center;border-radius:9px;background:rgba(16,41,30,1);border:1px solid #216b48;color:#4ade80;font-size:1.1rem}"
  ".back{color:#93a4bb;text-decoration:none;font-size:.82rem;padding:6px 10px;border:1px solid #29374c;border-radius:8px;background:rgba(17,26,41,.7)}"
  ".back:hover{color:#e8eef8;border-color:#60a5fa}"
  ".field{margin-bottom:14px}"
  "label{display:block;font-size:.74rem;font-weight:700;text-transform:uppercase;letter-spacing:.04em;color:#93a4bb;margin-bottom:5px}"
  "input[type=password]{width:100%;padding:10px 12px;border-radius:9px;border:1px solid #29374c;background:#0b1120;color:#e8eef8;font:inherit;font-size:.88rem;outline:none}"
  "input:focus{border-color:#60a5fa}"
  ".drop{display:block;position:relative;padding:22px 16px;border:1.5px dashed #3b4f6e;border-radius:11px;background:rgba(11,17,32,.65);text-align:center;cursor:pointer;transition:.15s;margin-bottom:14px;text-transform:none;letter-spacing:normal;font-weight:normal}"
  ".drop:hover,.drop.drag{border-color:#4ade80;background:rgba(16,41,30,.35)}"
  ".file-hidden{position:fixed;left:-9999px;top:-9999px;opacity:0}"
  ".drop-main{font-size:.9rem;font-weight:650;color:#e8eef8}"
  ".drop-sub{margin-top:4px;font-size:.76rem;color:#93a4bb}"
  ".bar-wrap{height:10px;border-radius:999px;background:#0b1120;border:1px solid #29374c;overflow:hidden;margin-bottom:10px}"
  ".bar{height:100%;width:0%;background:linear-gradient(90deg,#22c55e,#4ade80);transition:width .15s}"
  ".btn{width:100%;padding:11px;border:1px solid #216b48;border-radius:10px;background:rgba(16,41,30,1);color:#4ade80;font:inherit;font-size:.92rem;font-weight:750;cursor:pointer;transition:.15s}"
  ".btn:hover:not(:disabled){filter:brightness(1.15)}"
  ".btn:disabled{opacity:.55;cursor:not-allowed}"
  ".msg{margin-top:12px;font-size:.82rem;text-align:center;color:#93a4bb;min-height:1.2em}"
  ".msg.ok{color:#4ade80}.msg.err{color:#fb7185}"
  "</style></head><body>"
  "<div class='card'>"
  "<div class='head'><div class='title'><span class='badge'>&#8984;</span><span>Monitor OTA</span></div>"
  "<a class='back' href='http://192.168.1.115/'>&#8592; Dashboard</a></div>"
  "<form id='f'>"
  "<div class='field'><label for='p'>Confirm Password</label>"
  "<input id='p' type='password' placeholder='Enter access password' autocomplete='current-password' required></div>"
  "<label class='drop' id='drop' for='file'>"
  "<input class='file-hidden' id='file' type='file' accept='.bin'>"
  "<div class='drop-main' id='fname'>Drop .bin firmware here or click to browse</div>"
  "<div class='drop-sub'>Arduino IDE: Sketch &#8594; Export Compiled Binary (Ctrl+Alt+S)</div>"
  "</label>"
  "<div class='bar-wrap'><div class='bar' id='bar'></div></div>"
  "<button class='btn' id='btn' type='submit'>Upload &amp; Flash Firmware</button>"
  "<div class='msg' id='msg'>Ready</div>"
  "</form></div>"
  "<script>\n"
  "const $=id=>document.getElementById(id);\n"
  "const drop=$('drop'),fileIn=$('file'),msg=$('msg'),bar=$('bar'),btn=$('btn');\n"
  "let selectedFile=null;\n"
  "function showFile(f){\n"
  "  if(!f)return;\n"
  "  if(f.name.toLowerCase().endsWith('.ino')){\n"
  "    selectedFile=null;fileIn.value='';\n"
  "    msg.className='msg err';\n"
  "    msg.textContent='Source .ino files cannot be flashed! Press Ctrl+Alt+S in Arduino IDE to export a .bin file.';\n"
  "    $('fname').textContent='Drop .bin firmware here or click to browse';return;\n"
  "  }\n"
  "  selectedFile=f;\n"
  "  $('fname').textContent=f.name+' ('+(f.size/1024).toFixed(1)+' KB)';\n"
  "  msg.className='msg';msg.textContent='Ready to upload';\n"
  "}\n"
  "fileIn.addEventListener('change',()=>showFile(fileIn.files[0]));\n"
  "['dragenter','dragover'].forEach(ev=>drop.addEventListener(ev,e=>{e.preventDefault();e.stopPropagation();drop.classList.add('drag');}));\n"
  "['dragleave','drop'].forEach(ev=>drop.addEventListener(ev,e=>{e.preventDefault();e.stopPropagation();drop.classList.remove('drag');}));\n"
  "drop.addEventListener('drop',e=>{if(e.dataTransfer&&e.dataTransfer.files.length)showFile(e.dataTransfer.files[0]);});\n"
  "$('f').addEventListener('submit',e=>{\n"
  "  e.preventDefault();\n"
  "  const f=selectedFile||fileIn.files[0];\n"
  "  if(!f){msg.className='msg err';msg.textContent='Please choose a .bin file first!';return;}\n"
  "  btn.disabled=true;bar.style.width='0%';msg.className='msg';msg.textContent='Authenticating & uploading...';\n"
  "  const fd=new FormData();fd.append('update',f,f.name);\n"
  "  const xhr=new XMLHttpRequest();\n"
  "  xhr.open('POST','/update',true);\n"
  "  xhr.setRequestHeader('X-OTA-Pass',$('p').value);\n"
  "  xhr.upload.onprogress=ev=>{\n"
  "    if(ev.lengthComputable){\n"
  "      const pct=Math.round(ev.loaded*100/ev.total);\n"
  "      bar.style.width=pct+'%';\n"
  "      msg.textContent='Uploading: '+Math.round(ev.loaded/1024)+' / '+Math.round(ev.total/1024)+' KB ('+pct+'%)';\n"
  "    }\n"
  "  };\n"
  "  xhr.onload=()=>{\n"
  "    let d={};try{d=JSON.parse(xhr.responseText);}catch{}\n"
  "    if(xhr.status===200&&d.ok){\n"
  "      bar.style.width='100%';msg.className='msg ok';\n"
  "      let sec=6;\n"
  "      const iv=setInterval(()=>{\n"
  "        msg.textContent='Flash successful! Rebooting ('+sec+'s)...';\n"
  "        if(--sec<=0){clearInterval(iv);location.href='http://192.168.1.115/';}\n"
  "      },1000);\n"
  "    }else{\n"
  "      btn.disabled=false;msg.className='msg err';\n"
  "      msg.textContent=d.error||('Upload failed (HTTP '+xhr.status+')');\n"
  "    }\n"
  "  };\n"
  "  xhr.onerror=()=>{btn.disabled=false;msg.className='msg err';msg.textContent='Connection lost during upload.';};\n"
  "  xhr.send(fd);\n"
  "});\n"
  "</script></body></html>";
// DISPLAY & TOUCH HARDWARE (ST7796 + GT911)
class LGFX_Escreen : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 _panel;
  lgfx::Bus_SPI      _bus;
  lgfx::Touch_GT911  _touch;
public:
  LGFX_Escreen() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = VSPI_HOST; cfg.spi_mode = 0;
      cfg.freq_write = 40000000; cfg.freq_read = 16000000;
      cfg.pin_sclk = 18; cfg.pin_mosi = 23; cfg.pin_miso = 19; cfg.pin_dc = 2;
      _bus.config(cfg); _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = 15; cfg.pin_rst = 4;
      cfg.panel_width = 320; cfg.panel_height = 480;
      cfg.offset_x = 0; cfg.offset_y = 0;
      cfg.readable = true; cfg.invert = true; cfg.rgb_order = false;
      cfg.dlen_16bit = false; cfg.bus_shared = false;
      _panel.config(cfg);
    }
    {
      auto cfg = _touch.config();
      cfg.x_min = 0; cfg.x_max = 319; cfg.y_min = 0; cfg.y_max = 479;
      cfg.pin_sda = 21; cfg.pin_scl = 22; cfg.pin_int = 32; cfg.pin_rst = 33;
      cfg.i2c_port = 1; cfg.freq = 200000;
      _touch.config(cfg); _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};
LGFX_Escreen lcd;
Preferences prefs;
WebServer monServer(80);
volatile bool otaInProgress = false;
volatile uint32_t otaLastMs = 0;
TelemetryData sharedData;
static TelemetryData uiSnap;
SemaphoreHandle_t dataMutex = nullptr;
SemaphoreHandle_t prefsMutex = nullptr;
static IconCacheEntry* iconCache = nullptr;
static uint8_t iconCacheCount = 0;
static uint32_t iconLruCounter = 0;
uint8_t  currentBrightness  = 100;
uint8_t  actualBacklightPct = 100;
bool     autoDimmed         = false;
bool     autoAsleep         = false;
uint32_t lastTouchActivityMs = 0;
uint32_t pcOfflineSinceMs    = 0;
uint32_t accentRgb         = 0x45EB81;
uint32_t mainBgRgb         = 0x060A13;
uint32_t subBgRgb          = 0x151F30;
uint32_t fpsMetricMask     = 0x1FFFFUL;
uint8_t  colorEditTarget   = 0;
volatile uint8_t  activeTab           = TAB_LIVE;
volatile bool     screenAsleep        = false;
static char       netJsonBuf[3072];
uint32_t wakeIgnoreUntilMs = 0;
bool     waitTouchRelease  = false;
uint8_t  mcuFailCount      = 0;
bool     wasMcuDown        = false;
bool     wasRtssDown       = false;
// OTA Security Audit State
char     knownOtaIps[MAX_KNOWN_OTA_IPS][16];
uint8_t  knownOtaIpCount   = 0;
uint8_t  otaConsecFails    = 0;
bool     otaFail5Alerted   = false;
bool     otaUploadStarted  = false;
bool     otaUploadAuthed   = false;
static portMUX_TYPE uptimeMux = portMUX_INITIALIZER_UNLOCKED;
uint64_t getUptimeSeconds() {
  static uint32_t lastMs = 0;
  static uint64_t totalMs = 0;
  portENTER_CRITICAL(&uptimeMux);
  uint32_t now = millis();
  totalMs += (uint32_t)(now - lastMs);
  lastMs = now;
  uint64_t sec = totalMs / 1000ULL;
  portEXIT_CRITICAL(&uptimeMux);
  return sec;
}
void pushMonEvent(uint8_t code, const char* meta = nullptr) {
  if (!dataMutex || xSemaphoreTake(dataMutex, pdMS_TO_TICKS(30)) != pdTRUE) return;
  uint32_t nowSec = (uint32_t)getUptimeSeconds();
  bool sameMeta = (!meta && !sharedData.monEvents[0].meta[0]) ||
                  (meta && strcmp(sharedData.monEvents[0].meta, meta) == 0);
  if (sharedData.monEventCount > 0 && sharedData.monEvents[0].code == code && sameMeta) {
    if (sharedData.monEvents[0].count < 255) sharedData.monEvents[0].count++;
    sharedData.monEvents[0].agoSec = nowSec;
    sharedData.uiAlertSeq++;
    xSemaphoreGive(dataMutex);
    return;
  }
  uint8_t moveN = min((int)sharedData.monEventCount, MAX_MON_EVENTS - 1);
  for (int i = moveN; i > 0; i--) sharedData.monEvents[i] = sharedData.monEvents[i - 1];
  sharedData.monEvents[0].code = code;
  sharedData.monEvents[0].count = 1;
  sharedData.monEvents[0].agoSec = nowSec;
  if (meta) strlcpy(sharedData.monEvents[0].meta, meta, sizeof(sharedData.monEvents[0].meta));
  else sharedData.monEvents[0].meta[0] = '\0';
  if (sharedData.monEventCount < MAX_MON_EVENTS) sharedData.monEventCount++;
  if (sharedData.monErrUnread < 999) sharedData.monErrUnread++;
  sharedData.uiAlertSeq++;
  xSemaphoreGive(dataMutex);
}
void loadKnownOtaIps() {
  memset(knownOtaIps, 0, sizeof(knownOtaIps));
  knownOtaIpCount = constrain((int)prefs.getUChar("otaIpCnt", 0), 0, MAX_KNOWN_OTA_IPS);
  for (uint8_t i = 0; i < knownOtaIpCount; i++) {
    char key[12];
    snprintf(key, sizeof(key), "otaIp%u", (unsigned)i);
    String ip = prefs.getString(key, "");
    strlcpy(knownOtaIps[i], ip.c_str(), sizeof(knownOtaIps[i]));
  }
}
void recordOtaSecurity(const String& clientIp, bool authed) {
  if (authed) {
    otaConsecFails = 0;
    otaFail5Alerted = false;
    if (clientIp.length() == 0) return;
    bool found = false;
    for (uint8_t i = 0; i < knownOtaIpCount; i++) {
      if (strcmp(knownOtaIps[i], clientIp.c_str()) == 0) {
        found = true;
        break;
      }
    }
    if (!found) {
      if (!prefsMutex || xSemaphoreTake(prefsMutex, portMAX_DELAY) == pdTRUE) {
        if (knownOtaIpCount < MAX_KNOWN_OTA_IPS) {
          strlcpy(knownOtaIps[knownOtaIpCount], clientIp.c_str(), sizeof(knownOtaIps[0]));
          char key[12];
          snprintf(key, sizeof(key), "otaIp%u", (unsigned)knownOtaIpCount);
          prefs.putString(key, clientIp);
          knownOtaIpCount++;
          prefs.putUChar("otaIpCnt", knownOtaIpCount);
        } else {
          for (uint8_t i = 0; i < MAX_KNOWN_OTA_IPS - 1; i++) {
            strcpy(knownOtaIps[i], knownOtaIps[i + 1]);
            char key[12];
            snprintf(key, sizeof(key), "otaIp%u", (unsigned)i);
            prefs.putString(key, knownOtaIps[i]);
          }
          strlcpy(knownOtaIps[MAX_KNOWN_OTA_IPS - 1], clientIp.c_str(), sizeof(knownOtaIps[0]));
          char key[12];
          snprintf(key, sizeof(key), "otaIp%u", (unsigned)(MAX_KNOWN_OTA_IPS - 1));
          prefs.putString(key, clientIp);
        }
        if (prefsMutex) xSemaphoreGive(prefsMutex);
      }
      pushMonEvent(MERR_MON_OTA_NEW_DEV, clientIp.c_str());
    }
  } else {
    if (otaConsecFails < 255) otaConsecFails++;
    if (otaConsecFails >= 5 && !otaFail5Alerted) {
      otaFail5Alerted = true;
      pushMonEvent(MERR_MON_OTA_FAIL_5, clientIp.c_str());
    }
  }
}
bool equalsIgnoreCase(const char* a, const char* b) { return a && b && strcasecmp(a, b) == 0; }
JsonVariantConst getMember(JsonObjectConst obj, const char* target) {
  for (JsonPairConst pair : obj) if (equalsIgnoreCase(pair.key().c_str(), target)) return pair.value();
  return JsonVariantConst();
}
float jsonToFloat(JsonVariantConst value) {
  if (value.isNull()) return NAN;
  if (value.is<float>() || value.is<int>() || value.is<double>()) {
    float r = value.as<float>(); return isfinite(r) ? r : NAN;
  }
  if (value.is<const char*>()) {
    const char* s = value.as<const char*>();
    if (s && s[0]) { char* e; float r = strtof(s, &e); if (e != s && isfinite(r)) return r; }
  }
  return NAN;
}
float findRootValue(JsonDocument& doc, const char* name) { return jsonToFloat(getMember(doc.as<JsonObjectConst>(), name)); }
time_t daysFromCivil(int y, int m, int d) {
  y -= (m <= 2);
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (time_t)era * 146097L + (time_t)doe - 719468L;
}
bool syncTimeViaHttp() {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(1500); http.setTimeout(1500);
  const char* keys[] = { "Date" }; http.collectHeaders(keys, 1);
  http.begin("http://connectivitycheck.gstatic.com/generate_204");
  int code = http.sendRequest("HEAD");
  String dateStr = http.header("Date"); http.end();
  if (code <= 0 || dateStr.length() < 20) return false;
  int day, year, hour, min, sec; char monStr[4] = {0};
  if (sscanf(dateStr.c_str(), "%*3s, %d %3s %d %d:%d:%d", &day, monStr, &year, &hour, &min, &sec) != 6) return false;
  const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  const char* p = strstr(months, monStr);
  if (!p || ((p - months) % 3) != 0) return false;
  time_t utcSec = daysFromCivil(year, (int)((p - months) / 3) + 1, day) * 86400L + hour * 3600L + min * 60L + sec;
  struct timeval tv = { .tv_sec = utcSec, .tv_usec = 0 };
  settimeofday(&tv, nullptr);
  return true;
}
void markMcuFail(bool wifiOk) {
  if (mcuFailCount < 255) mcuFailCount++;
  if (mcuFailCount >= MCU_FAIL_THRESHOLD) {
    if (!wasMcuDown) {
      wasMcuDown = true;
      pushMonEvent(MERR_MON_MCU_OFFLINE);
    }
    if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
      sharedData.wifiConnected = wifiOk;
      sharedData.mcuOnline = false;
      sharedData.pcOnline = false;
      sharedData.pcOnlineSinceMs = 0;
      sharedData.lastPcAgeMs = NAN;
      sharedData.caseTemp = NAN; sharedData.cpuTemp = NAN;
      sharedData.gpuTemp  = NAN; sharedData.pcPower = NAN;
      if (sharedData.lcdKnown) { sharedData.lcdKnown = false; sharedData.lcdSeq++; }
      sharedData.sampleSeq++;
      xSemaphoreGive(dataMutex);
    }
  }
}
bool readHttpPayload(HTTPClient& http, char* buf, size_t bufSize) {
  int expectedLen = http.getSize();
  if (expectedLen == 0) {
    buf[0] = '\0';
    return true;
  }
  if (expectedLen > 0 && (size_t)expectedLen >= bufSize) {
    return false;
  }
  WiFiClient* stream = http.getStreamPtr();
  if (!stream) return false;
  size_t total = 0;
  uint32_t t0 = millis();
  uint32_t lastDataMs = t0;
  while (total < bufSize - 1) {
    int avail = stream->available();
    if (avail > 0) {
      size_t toRead = min((size_t)avail, (bufSize - 1) - total);
      size_t got = stream->readBytes((uint8_t*)(buf + total), toRead);
      total += got;
      lastDataMs = millis();
      if (expectedLen > 0 && (int)total >= expectedLen) break;
    } else {
      if (!http.connected()) break;
      if ((millis() - lastDataMs >= 2000) || (millis() - t0 >= 3000)) break;
      vTaskDelay(pdMS_TO_TICKS(2));
    }
  }
  buf[total] = '\0';
  if (expectedLen > 0 && (int)total != expectedLen) return false;
  return (total > 0);
}
bool fetchOnce(char* buf, size_t bufSize) {
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(800); http.setTimeout(2500);
  http.begin(API_URL);
  int httpCode = http.GET();
  if (httpCode != HTTP_CODE_OK) { http.end(); return false; }
  bool ok = readHttpPayload(http, buf, bufSize);
  http.end();
  return ok;
}
bool fetchData() {
  static uint8_t pcFailCount = 0;
  if (WiFi.status() != WL_CONNECTED) { markMcuFail(false); return false; }
  uint32_t t0 = millis();
  bool ok = fetchOnce(netJsonBuf, sizeof(netJsonBuf));
  if (!ok && (millis() - t0 < 1500)) {
    vTaskDelay(pdMS_TO_TICKS(150));
    if (WiFi.status() == WL_CONNECTED) ok = fetchOnce(netJsonBuf, sizeof(netJsonBuf));
  }
  if (!ok) { markMcuFail(true); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, netJsonBuf)) { markMcuFail(true); return false; }
  mcuFailCount = 0;
  wasMcuDown = false;
  float newCase  = findRootValue(doc, "ambientTempC");
  float newPower = findRootValue(doc, "realPowerWatts");
  float ageMs    = findRootValue(doc, "lastPcDataAgeMs");
  float newCPU   = findRootValue(doc, "cpuTemp");
  float newGPU   = findRootValue(doc, "gpuTemp");
  bool sampleLive = isfinite(ageMs) && (ageMs <= 8000.0f);
  if (sampleLive) pcFailCount = 0;
  else if (pcFailCount < 255) pcFailCount++;
  bool pcIsLive = (pcFailCount < 2);
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    sharedData.wifiConnected = true;
    sharedData.caseTemp = newCase;
    sharedData.cpuTemp = pcIsLive ? newCPU : NAN;
    sharedData.gpuTemp = pcIsLive ? newGPU : NAN;
    sharedData.pcPower = pcIsLive ? newPower : NAN;
    sharedData.mcuOnline = true;
    sharedData.lastPcAgeMs = ageMs;
    if (pcIsLive) {
      if (!sharedData.pcOnline) sharedData.pcOnlineSinceMs = millis();
    } else {
      sharedData.pcOnlineSinceMs = 0;
    }
    sharedData.pcOnline = pcIsLive;
    if (doc["lcdEnabled"].is<bool>()) {
      bool en = doc["lcdEnabled"].as<bool>();
      if (!sharedData.lcdKnown || sharedData.lcdEnabled != en) {
        sharedData.lcdKnown = true; sharedData.lcdEnabled = en; sharedData.lcdSeq++;
      }
    }
    static bool powerSeqInit = false;
    static uint32_t lastKnownPowerSeq = 0;
    if (!doc["powerSeq"].isNull()) {
      uint32_t pSeq = doc["powerSeq"].as<uint32_t>();
      if (!powerSeqInit) {
        powerSeqInit = true;
        lastKnownPowerSeq = pSeq;
      } else if (pSeq != lastKnownPowerSeq) {
        lastKnownPowerSeq = pSeq;
        bool suppress = false;
        if (sharedData.localPowerSuppressActive) {
          if ((uint32_t)(millis() - sharedData.lastLocalPowerCmdMs) <= 3000UL) suppress = true;
          else sharedData.localPowerSuppressActive = false;
        }
        if (!suppress) {
          sharedData.powerCmdResult = CMD_OK;
          sharedData.powerCmdSeq++;
        }
      }
    }
    if (!doc["errSeq"].isNull()) {
      uint16_t rxUn = doc["errUnread"] | 0;
      uint32_t rxSq = doc["errSeq"] | 0;
      if (!sharedData.rxErrSeqKnown || sharedData.rxErrSeq != rxSq || sharedData.rxErrUnread != rxUn) {
        sharedData.rxErrSeqKnown = true;
        sharedData.rxErrSeq = rxSq;
        sharedData.rxErrUnread = rxUn;
        sharedData.fetchEventsRequested = true;
        sharedData.uiAlertSeq++;
      }
    }
    sharedData.sampleSeq++;
    xSemaphoreGive(dataMutex);
  }
  return true;
}
void fetchRxEvents() {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(800); http.setTimeout(2500);
  http.begin(EVENTS_URL);
  if (http.GET() != HTTP_CODE_OK) { http.end(); return; }
  bool ok = readHttpPayload(http, netJsonBuf, sizeof(netJsonBuf));
  http.end();
  if (!ok) return;
  JsonDocument doc;
  if (deserializeJson(doc, netJsonBuf)) return;
  JsonArray arr = doc["events"].as<JsonArray>();
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    sharedData.rxErrUnread = doc["unread"] | sharedData.rxErrUnread;
    uint8_t cnt = 0;
    if (!arr.isNull()) {
      for (JsonObject o : arr) {
        if (cnt >= MAX_RX_EVENTS) break;
        AlertEventItem& item = sharedData.rxEvents[cnt++];
        item.code   = (uint8_t)(o["c"] | 0);
        item.count  = (uint8_t)(o["n"] | 1);
        item.agoSec = (uint32_t)(o["ago"] | 0);
        const char* m = o["d"] | (o["ip"] | (o["m"] | ""));
        strlcpy(item.meta, m, sizeof(item.meta));
      }
    }
    sharedData.rxEventCount = cnt;
    sharedData.uiAlertSeq++;
    xSemaphoreGive(dataMutex);
  }
}
void clearRxEvents() {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(800); http.setTimeout(2000);
  http.begin(EVENTS_CLR_URL);
  http.POST("");
  http.end();
}
bool fetchRtssData() {
  static bool rtssEverPolled = false;
  static uint8_t rtssFailCount = 0;
  static uint32_t rtssDownSinceMs = 0;
  auto markRtssFail = [&]() {
    if (rtssFailCount < 255) rtssFailCount++;
    if (rtssFailCount >= 3) {
      bool pcStableUp = false;
      if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
        pcStableUp = sharedData.mcuOnline && sharedData.pcOnline &&
                     (sharedData.pcOnlineSinceMs != 0) &&
                     (millis() - sharedData.pcOnlineSinceMs >= 10000) &&
                     isfinite(sharedData.lastPcAgeMs) && (sharedData.lastPcAgeMs <= 4000.0f);
        if (!rtssEverPolled || sharedData.bridgeOnline || sharedData.gameCount > 0) {
          rtssEverPolled = true; sharedData.bridgeOnline = false; sharedData.rtssRunning = false;
          sharedData.gameCount = 0; sharedData.fpsSeq++;
        }
        xSemaphoreGive(dataMutex);
      }
      if (pcStableUp) {
        if (rtssDownSinceMs == 0) rtssDownSinceMs = millis();
        if ((millis() - rtssDownSinceMs >= 12000) && !wasRtssDown) {
          wasRtssDown = true;
          pushMonEvent(MERR_MON_RTSS_OFFLINE);
        }
      } else {
        rtssDownSinceMs = 0;
      }
    }
  };
  if (WiFi.status() != WL_CONNECTED) { markRtssFail(); return false; }
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(800); http.setTimeout(1500);
  char url[64];
  snprintf(url, sizeof(url), "%s/fps", RTSS_PC_URL);
  http.begin(url);
  if (http.GET() != HTTP_CODE_OK) { http.end(); markRtssFail(); return false; }
  bool ok = readHttpPayload(http, netJsonBuf, sizeof(netJsonBuf));
  http.end();
  if (!ok) { markRtssFail(); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, netJsonBuf)) { markRtssFail(); return false; }
  rtssEverPolled = true;
  rtssFailCount = 0;
  rtssDownSinceMs = 0;
  wasRtssDown = false;
  bool rtssOk = doc["rtss"] | false;
  float cpuL  = doc["cpu"].isNull()    ? NAN : doc["cpu"].as<float>();
  float cpuC  = doc["cclk"].isNull()   ? NAN : doc["cclk"].as<float>();
  float gpuL  = doc["gpu"].isNull()    ? NAN : doc["gpu"].as<float>();
  float gTemp = doc["gtemp"].isNull()  ? NAN : doc["gtemp"].as<float>();
  float gClk  = doc["gclk"].isNull()   ? NAN : doc["gclk"].as<float>();
  float gPwr  = doc["gpwr"].isNull()   ? NAN : doc["gpwr"].as<float>();
  float gFan  = doc["gfan"].isNull()   ? NAN : doc["gfan"].as<float>();
  float vramU = doc["vram_u"].isNull() ? NAN : doc["vram_u"].as<float>();
  float vramT = doc["vram_t"].isNull() ? NAN : doc["vram_t"].as<float>();
  float ramU  = doc["ram_u"].isNull()  ? NAN : doc["ram_u"].as<float>();
  float ramP  = doc["ram_p"].isNull()  ? NAN : doc["ram_p"].as<float>();
  JsonArray arr = doc["games"].as<JsonArray>();
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    sharedData.bridgeOnline = true; sharedData.rtssRunning = rtssOk;
    sharedData.rtssCpuLoad = cpuL; sharedData.rtssCpuClk = cpuC;
    sharedData.rtssGpuLoad = gpuL; sharedData.rtssGpuTemp = gTemp;
    sharedData.rtssGpuClk = gClk; sharedData.rtssGpuPwr = gPwr; sharedData.rtssGpuFan = gFan;
    sharedData.rtssVramUsed = vramU; sharedData.rtssVramTotal = vramT;
    sharedData.rtssRamUsed = ramU; sharedData.rtssRamPct = ramP;
    uint8_t cnt = 0;
    if (!arr.isNull()) {
      for (JsonObject g : arr) {
        if (cnt >= MAX_FPS_GAMES) break;
        FpsGameInfo& info = sharedData.games[cnt];
        info.pid = g["pid"] | 0;
        strlcpy(info.title,    g["title"] | "Unknown",  sizeof(info.title));
        strlcpy(info.api,      g["api"]   | "3D",       sizeof(info.api));
        strlcpy(info.start,    g["start"] | "--:--",    sizeof(info.start));
        strlcpy(info.dur,      g["dur"]   | "00:00:00", sizeof(info.dur));
        strlcpy(info.iconHash, g["icon"]  | "",         sizeof(info.iconHash));
        info.fps = g["fps"].isNull() ? NAN : g["fps"].as<float>();
        info.low1 = g["low1"].isNull() ? NAN : g["low1"].as<float>();
        info.low01 = g["low01"].isNull() ? NAN : g["low01"].as<float>();
        info.avg = g["avg"].isNull() ? NAN : g["avg"].as<float>();
        info.maxFps = g["max"].isNull() ? NAN : g["max"].as<float>();
        info.frametime = g["ft"].isNull() ? NAN : g["ft"].as<float>();
        cnt++;
      }
    }
    sharedData.gameCount = cnt; sharedData.fpsSeq++;
    xSemaphoreGive(dataMutex);
  }
  return true;
}
void fetchGameIconIfNeeded() {
  if (WiFi.status() != WL_CONNECTED || !iconCache || iconCacheCount == 0) return;
  static uint32_t lastIconNetErrMs = 0;
  static uint8_t  stagingBuf[GAME_ICON_BYTES];
  uint32_t now = millis();
  if (lastIconNetErrMs != 0 && (now - lastIconNetErrMs < 2000)) return;
  int  targetPid = 0;
  char targetHash[12] = {0};
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    auto isCached = [](int pid, const char* hash) -> bool {
      for (int i = 0; i < iconCacheCount; i++) {
        if (iconCache[i].pid == pid && strcmp(iconCache[i].iconHash, hash) == 0) return true;
      }
      return false;
    };
    if (sharedData.wantedIconPid > 0 && sharedData.wantedIconHash[0]) {
      if (!isCached(sharedData.wantedIconPid, sharedData.wantedIconHash)) {
        targetPid = sharedData.wantedIconPid;
        strlcpy(targetHash, sharedData.wantedIconHash, sizeof(targetHash));
      }
    }
    if (targetPid == 0 && sharedData.bridgeOnline && sharedData.rtssRunning) {
      for (uint8_t i = 0; i < sharedData.gameCount; i++) {
        const FpsGameInfo& g = sharedData.games[i];
        if (g.pid > 0 && g.iconHash[0] && !isCached(g.pid, g.iconHash)) {
          targetPid = g.pid;
          strlcpy(targetHash, g.iconHash, sizeof(targetHash));
          break;
        }
      }
    }
    xSemaphoreGive(dataMutex);
  }
  if (targetPid <= 0) return;
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(800); http.setTimeout(2000);
  char url[72];
  snprintf(url, sizeof(url), "%s/icon?pid=%d", RTSS_PC_URL, targetPid);
  http.begin(url);
  int code = http.GET();
  if (code <= 0) { http.end(); lastIconNetErrMs = millis(); return; }
  lastIconNetErrMs = 0;
  bool ok = false;
  if (code == HTTP_CODE_OK && http.getSize() == GAME_ICON_BYTES) {
    WiFiClient* stream = http.getStreamPtr();
    size_t totalRead = 0; uint32_t t0 = millis();
    while (totalRead < GAME_ICON_BYTES && (millis() - t0 < 1500)) {
      int avail = stream->available();
      if (avail > 0) totalRead += stream->readBytes(stagingBuf + totalRead, min((size_t)avail, (size_t)(GAME_ICON_BYTES - totalRead)));
      else if (!http.connected()) break;
      else vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (totalRead == GAME_ICON_BYTES) {
#if LV_COLOR_16_SWAP
      for (size_t i = 0; i < GAME_ICON_BYTES; i += 2) {
        uint8_t tmp = stagingBuf[i]; stagingBuf[i] = stagingBuf[i + 1]; stagingBuf[i + 1] = tmp;
      }
#endif
      ok = true;
    }
  }
  http.end();
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    int slot = -1;
    for (int i = 0; i < iconCacheCount; i++) if (iconCache[i].pid == targetPid) { slot = i; break; }
    if (slot < 0) {
      for (int i = 0; i < iconCacheCount; i++) if (iconCache[i].pid == 0) { slot = i; break; }
    }
    if (slot < 0) {
      for (int i = 0; i < iconCacheCount; i++) {
        bool stillRunning = false;
        for (uint8_t j = 0; j < sharedData.gameCount; j++) if (sharedData.games[j].pid == iconCache[i].pid) { stillRunning = true; break; }
        if (!stillRunning) { slot = i; break; }
      }
    }
    if (slot < 0) {
      slot = 0;
      for (int i = 1; i < iconCacheCount; i++) if (iconCache[i].lastUsedSeq < iconCache[slot].lastUsedSeq) slot = i;
    }
    IconCacheEntry& e = iconCache[slot];
    e.pid = targetPid; strlcpy(e.iconHash, targetHash, sizeof(e.iconHash));
    e.valid = ok; e.lastUsedSeq = ++iconLruCounter;
    if (ok) memcpy(e.buf, stagingBuf, GAME_ICON_BYTES);
    sharedData.iconSeq++;
    xSemaphoreGive(dataMutex);
  }
}
bool sendPcPowerCommand() {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(1500); http.setTimeout(2500);
  http.begin(POWER_URL); http.addHeader("Content-Type", "application/json");
  int code = http.POST("{\"press\":true}"); http.end();
  return (code == 202 || code == 200);
}
bool sendLcdControlCommand(bool targetState, bool* outEnabled) {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http; http.useHTTP10(true); http.setReuse(false);
  http.setConnectTimeout(1500); http.setTimeout(2500);
  http.begin(LCD_CONTROL_URL); http.addHeader("Content-Type", "application/json");
  int code = http.POST(targetState ? "{\"enabled\":true}" : "{\"enabled\":false}");
  if (code != HTTP_CODE_OK) { http.end(); return false; }
  bool ok = readHttpPayload(http, netJsonBuf, sizeof(netJsonBuf));
  http.end();
  if (!ok) return false;
  JsonDocument doc;
  if (deserializeJson(doc, netJsonBuf) || !(doc["ok"] | false) || !doc["lcdEnabled"].is<bool>()) return false;
  *outEnabled = doc["lcdEnabled"].as<bool>();
  return true;
}
void setupMonitorWebServer() {
  const char* otaHeaders[] = { "X-OTA-User", "X-OTA-Pass" };
  monServer.collectHeaders(otaHeaders, 2);
  monServer.enableDelay(false);
  monServer.on("/", HTTP_GET, []() { monServer.sendHeader("Location", "/update"); monServer.send(302, "text/plain", ""); });
  monServer.on("/favicon.ico", HTTP_GET, []() { monServer.send(204); });
  monServer.on("/favicon.svg", HTTP_GET, []() {
    monServer.send_P(200, "image/svg+xml",
      R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><rect width="64" height="64" rx="12" fill="#0b1120"/><text x="32" y="46" font-family="Arial,sans-serif" font-size="44" text-anchor="middle" fill="#4ade80">&#8984;</text></svg>)SVG");
  });
  monServer.on("/health", HTTP_GET, []() {
    bool mcuOk = false, pcOk = false;
    if (xSemaphoreTake(dataMutex, pdMS_TO_TICKS(20)) == pdTRUE) { mcuOk = sharedData.mcuOnline; pcOk = sharedData.pcOnline; xSemaphoreGive(dataMutex); }
    char buf[290];
    snprintf(buf, sizeof(buf),
      "{\"ok\":true,\"device\":\"ESP32-Monitor\",\"uptimeSec\":%llu,\"rssi\":%d,"
      "\"freeHeap\":%u,\"minFreeHeap\":%u,\"maxAllocHeap\":%u,\"resetReason\":%d,"
      "\"mcuOnline\":%s,\"pcOnline\":%s}",
      (unsigned long long)getUptimeSeconds(), WiFi.RSSI(),
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
      (int)esp_reset_reason(), mcuOk ? "true" : "false", pcOk ? "true" : "false");
    monServer.sendHeader("Cache-Control", "no-store");
    monServer.sendHeader("Access-Control-Allow-Origin", "*");
    monServer.send(200, "application/json", buf);
  });
  monServer.on("/update", HTTP_GET, []() {
    monServer.sendHeader("Cache-Control", "no-store");
    monServer.sendHeader("Connection", "close");
    monServer.send_P(200, "text/html; charset=utf-8", MON_UPDATE_HTML);
  });
  monServer.on("/update", HTTP_POST,
    []() {
      String clientIp = monServer.client().remoteIP().toString();
      bool authed = (monServer.header("X-OTA-Pass") == OTA_PASS) &&
                    (!monServer.hasHeader("X-OTA-User") || monServer.header("X-OTA-User") == OTA_USER);
      if (!otaUploadStarted) recordOtaSecurity(clientIp, authed);
      otaUploadStarted = false;
      monServer.sendHeader("Connection", "close");
      if (!authed) {
        monServer.send(401, "application/json", "{\"ok\":false,\"error\":\"Invalid password!\"}");
        return;
      }
      bool ok = !Update.hasError();
      if (ok) {
        monServer.send(200, "application/json", "{\"ok\":true}");
        delay(400);
        ESP.restart();
      } else {
        otaInProgress = false;
        char errBuf[96];
        snprintf(errBuf, sizeof(errBuf), "{\"ok\":false,\"error\":\"%s (free=%u)\"}",
                 Update.errorString(), (unsigned)ESP.getFreeSketchSpace());
        monServer.send(500, "application/json", errBuf);
      }
    },
    []() {
      HTTPUpload& upload = monServer.upload();
      if (upload.status == UPLOAD_FILE_START) {
        otaUploadStarted = true;
        String clientIp = monServer.client().remoteIP().toString();
        otaUploadAuthed = (monServer.header("X-OTA-Pass") == OTA_PASS) &&
                          (!monServer.hasHeader("X-OTA-User") || monServer.header("X-OTA-User") == OTA_USER);
        recordOtaSecurity(clientIp, otaUploadAuthed);
        if (!otaUploadAuthed) return;
        Serial.printf("Monitor OTA Start: %s from %s\n", upload.filename.c_str(), clientIp.c_str());
        if (Update.begin(UPDATE_SIZE_UNKNOWN)) {
          otaLastMs = millis();
          otaInProgress = true;
        } else {
          otaInProgress = false;
          Update.printError(Serial);
        }
      } else if (upload.status == UPLOAD_FILE_WRITE) {
        otaLastMs = millis();
        esp_task_wdt_reset();
        if (otaUploadAuthed && Update.isRunning()) {
          if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) Update.printError(Serial);
        }
      } else if (upload.status == UPLOAD_FILE_END) {
        if (otaUploadAuthed && Update.isRunning()) {
          if (Update.end(true)) Serial.printf("Monitor OTA Success: %u bytes\n", (unsigned)upload.totalSize);
          else Update.printError(Serial);
        }
        if (Update.hasError() || !otaUploadAuthed) otaInProgress = false;
      } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (otaUploadAuthed) Update.abort();
        otaInProgress = false;
        otaUploadStarted = false;
        Serial.println("Monitor OTA Aborted");
      }
    }
  );
  monServer.begin();
}
void webServerTask(void* param) {
  esp_task_wdt_add(NULL);
  while (true) {
    esp_task_wdt_reset();
    if (WiFi.status() == WL_CONNECTED) {
      monServer.handleClient();
    }
    if (otaInProgress && (uint32_t)(millis() - otaLastMs) > 20000UL) {
      if (Update.isRunning()) Update.abort();
      otaInProgress = false;
      otaUploadStarted = false;
      Serial.println(F("Monitor OTA Timeout -> aborted"));
    }
    vTaskDelay(pdMS_TO_TICKS(otaInProgress ? 1 : 10));
  }
}
void networkTask(void* param) {
  esp_task_wdt_add(NULL);
  uint32_t lastWiFiCheck = 0, wifiLostSince = 0, lowHeapSinceMs = 0;
  uint32_t lastFetch = 0, lastRtssFetch = 0, ntpStartMs = 0, lastHttpTimeTry = 0;
  uint8_t  wifiRetryCnt = 0;
  bool firstFetch = true, firstRtssFetch = true;
  bool ntpStarted = false, rtssBridgeUp = false, serverStarted = false;
  WiFi.persistent(false);
  WiFi.disconnect(false, false);
  delay(80);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_17dBm);
  WiFi.setAutoReconnect(true);
  WiFi.config(local_IP, gateway, subnet, primaryDNS);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (true) {
    esp_task_wdt_reset();
    uint32_t now = millis();
    getUptimeSeconds();
    bool wifiOk = (WiFi.status() == WL_CONNECTED);
    if (wifiOk) {
      wifiLostSince = 0;
      wifiRetryCnt = 0;
      if (!serverStarted) {
        serverStarted = true;
        esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
        setupMonitorWebServer();
        xTaskCreatePinnedToCore(webServerTask, "WebTask", 8192, NULL, 1, NULL, 0);
        Serial.printf("Monitor IP: %s | FreeHeap: %u\n", WiFi.localIP().toString().c_str(), (unsigned)ESP.getFreeHeap());
      }
      if (otaInProgress) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
      if (!ntpStarted) {
        ntpStarted = true; ntpStartMs = now;
        configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET_SEC, "time.google.com", "time.cloudflare.com", "vn.pool.ntp.org");
      }
      if (time(nullptr) <= 1700000000 && (now - ntpStartMs >= 300) && (lastHttpTimeTry == 0 || (now - lastHttpTimeTry >= 5000))) {
        lastHttpTimeTry = now;
        syncTimeViaHttp();
      }
    } else {
      if (wifiLostSince == 0) wifiLostSince = now;
      else if (now - wifiLostSince >= WIFI_WDT_RESTART_MS) {
        Serial.println(F("[WDT] Wi-Fi down 3m -> restarting ESP32"));
        vTaskDelay(pdMS_TO_TICKS(100));
        ESP.restart();
      }
    }
    if (!otaInProgress && (ESP.getMaxAllocHeap() < 10240 || ESP.getFreeHeap() < 20480)) {
      if (lowHeapSinceMs == 0) lowHeapSinceMs = now;
      else if (now - lowHeapSinceMs >= 60000UL) {
        Serial.printf("[WDT] Low/frag heap (free=%u maxBlk=%u) -> restarting\n",
                      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
        vTaskDelay(pdMS_TO_TICKS(100));
        ESP.restart();
      }
    } else {
      lowHeapSinceMs = 0;
    }
    if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
      sharedData.wifiConnected = wifiOk;
      sharedData.wifiRssi = wifiOk ? (int8_t)constrain((int)WiFi.RSSI(), -127, 0) : -127;
      xSemaphoreGive(dataMutex);
    }
    bool doPower = false, doLcd = false, lcdTarget = false, doFetchEv = false, doClearEv = false;
    if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
      if (sharedData.powerCmdRequested)    { sharedData.powerCmdRequested = false; doPower = true; }
      if (sharedData.lcdCmdRequested)      { sharedData.lcdCmdRequested = false; lcdTarget = sharedData.lcdCmdTarget; doLcd = true; }
      if (sharedData.clearEventsRequested) { sharedData.clearEventsRequested = false; doClearEv = true; }
      if (sharedData.fetchEventsRequested) { sharedData.fetchEventsRequested = false; doFetchEv = true; }
      xSemaphoreGive(dataMutex);
    }
    if (doPower) {
      bool ok = sendPcPowerCommand();
      if (xSemaphoreTake(dataMutex, portMAX_DELAY)) { sharedData.powerCmdResult = ok ? CMD_OK : CMD_ERR; sharedData.powerCmdSeq++; xSemaphoreGive(dataMutex); }
    }
    if (doLcd) {
      bool actual = lcdTarget;
      bool ok = sendLcdControlCommand(lcdTarget, &actual);
      if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
        sharedData.lcdCmdResult = ok ? CMD_OK : CMD_ERR;
        if (ok) { sharedData.lcdKnown = true; sharedData.lcdEnabled = actual; sharedData.lcdSeq++; }
        sharedData.lcdCmdSeq++; xSemaphoreGive(dataMutex);
      }
    }
    if (doClearEv) { clearRxEvents(); fetchRxEvents(); }
    else if (doFetchEv) { fetchRxEvents(); }
    esp_task_wdt_reset();
    if (!wifiOk && (now - lastWiFiCheck >= WIFI_RETRY_INTERVAL)) {
      lastWiFiCheck = now;
      wifiRetryCnt++;
      if (wifiRetryCnt >= 4) {
        wifiRetryCnt = 0;
        WiFi.disconnect(false, false);
        vTaskDelay(pdMS_TO_TICKS(50));
        WiFi.config(local_IP, gateway, subnet, primaryDNS);
        WiFi.begin(WIFI_SSID, WIFI_PASS);
      } else {
        WiFi.reconnect();
      }
    }
    if (wifiOk && (firstFetch || (now - lastFetch >= REFRESH_INTERVAL))) {
      firstFetch = false; lastFetch = now;
      fetchData();
      esp_task_wdt_reset();
    }
    uint32_t rtssInt = !rtssBridgeUp ? 5000 : ((activeTab == TAB_FPS && !screenAsleep) ? 600 : 2000);
    if (wifiOk && (firstRtssFetch || (now - lastRtssFetch >= rtssInt))) {
      firstRtssFetch = false; lastRtssFetch = now;
      rtssBridgeUp = fetchRtssData();
      esp_task_wdt_reset();
    }
    if (wifiOk && rtssBridgeUp && !screenAsleep) fetchGameIconIfNeeded();
    vTaskDelay(pdMS_TO_TICKS(25));
  }
}
// LVGL UI, THEME, ALERTS & MAIN LOOP
#if LV_FONT_MONTSERRAT_28
  #define FONT_BOOT (&lv_font_montserrat_28)
#elif LV_FONT_MONTSERRAT_22
  #define FONT_BOOT (&lv_font_montserrat_22)
#else
  #define FONT_BOOT LV_FONT_DEFAULT
#endif
#if LV_FONT_MONTSERRAT_22
  #define FONT_VAL (&lv_font_montserrat_22)
#elif LV_FONT_MONTSERRAT_20
  #define FONT_VAL (&lv_font_montserrat_20)
#else
  #define FONT_VAL LV_FONT_DEFAULT
#endif
#if LV_FONT_MONTSERRAT_16
  #define FONT_TITLE (&lv_font_montserrat_16)
#else
  #define FONT_TITLE LV_FONT_DEFAULT
#endif
#if LV_FONT_MONTSERRAT_14
  #define FONT_CARD (&lv_font_montserrat_14)
#else
  #define FONT_CARD LV_FONT_DEFAULT
#endif
#if LV_FONT_MONTSERRAT_12
  #define FONT_SM (&lv_font_montserrat_12)
#else
  #define FONT_SM LV_FONT_DEFAULT
#endif
#define COL_BORDER_BASE lv_color_hex(0x1E293B)
#define COL_TEXT        lv_color_hex(0xE8EEF8)
#define COL_MUTED       lv_color_hex(0x93A4BB)
#define COL_BLACK       lv_color_hex(0x000000)
#define COL_WARN_BG     lv_color_hex(0x30270E)
#define COL_WARN_BORDER lv_color_hex(0x8D711B)
#define COL_WARN_TRACK  lv_color_hex(0x453915)
#define COL_WARN_VAL    lv_color_hex(0xFACC15)
#define COL_CRIT_BG     lv_color_hex(0x351717)
#define COL_CRIT_BORDER lv_color_hex(0x963B42)
#define COL_CRIT_TRACK  lv_color_hex(0x4C2123)
#define COL_CRIT_VAL    lv_color_hex(0xFB7185)
#define COL_BULB_ON_BG  lv_color_hex(0x0E291D)
#define COL_BULB_ON_BRD lv_color_hex(0x237A4B)
#define COL_BULB_ON_FG  lv_color_hex(0x4ADE80)
#define COL_NONE_BORDER lv_color_hex(0x475569)
#define COL_NONE_VAL    lv_color_hex(0xCBD5E1)
#define COL_LINE_CPU    lv_color_hex(0x4ADE80)
#define COL_LINE_GPU    lv_color_hex(0x60A5FA)
#define COL_LINE_CASE   lv_color_hex(0xFACC15)
const uint32_t ACCENT_PRESETS[8] = {
  0x45EB81, 0x30D5E8, 0x3B82F6, 0x9D4EDD, 0xEC4899, 0xEF4444, 0xF59E0B, 0xE8EEF8
};
const uint32_t MAIN_BG_PRESETS[8] = {
  0x060A13, 0x000000, 0x12161F, 0x07140D, 0x071418, 0x110B1A, 0x18090C, 0x161108
};
const uint32_t SUB_BG_PRESETS[8] = {
  0x151F30, 0x141414, 0x222936, 0x132B1E, 0x122A32, 0x241936, 0x30171B, 0x2E2314
};
const uint8_t PRESET_COUNT = 8;
inline uint8_t rgbR(uint32_t c) { return (c >> 16) & 0xFF; }
inline uint8_t rgbG(uint32_t c) { return (c >> 8) & 0xFF; }
inline uint8_t rgbB(uint32_t c) { return c & 0xFF; }
inline uint32_t packRgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
inline lv_color_t autoContrastText(uint32_t rgb) {
  int lum = (rgbR(rgb) * 299 + rgbG(rgb) * 587 + rgbB(rgb) * 114) / 1000;
  return (lum > 140) ? lv_color_hex(0x0B111E) : COL_TEXT;
}
inline lv_color_t mainBgColor()    { return lv_color_hex(mainBgRgb); }
inline lv_color_t subBgColor()     { return lv_color_hex(subBgRgb); }
inline lv_color_t subBorderColor() { return lv_color_mix(COL_TEXT, subBgColor(), 42); }
inline lv_color_t subTrackColor()  { return lv_color_mix(COL_TEXT, subBgColor(), 24); }
inline lv_color_t themeVal()       { return lv_color_hex(accentRgb); }
inline lv_color_t themeBg()        { return lv_color_mix(themeVal(), mainBgColor(), 38); }
inline lv_color_t themeBorder()    { return lv_color_mix(themeVal(), subBgColor(), 120); }
inline lv_color_t themeTrack()     { return lv_color_mix(themeVal(), subBgColor(), 55); }
#define FPS_TILE_COUNT   16
#define FPS_METRIC_COUNT 17
#define FM_GRAPH         (1UL << 16)
const char* FPS_METRIC_LABELS[FPS_METRIC_COUNT] = {
  "FPS", "1% Low", "0.1% Low", "Frametime", "Avg FPS", "Max FPS",
  "Render API", "CPU Load", "CPU Clock", "GPU Load", "GPU Temp", "GPU Clock",
  "GPU Power", "GPU Fan", "VRAM", "RAM", "FPS Graph"
};
static uint8_t uiIconBuf[GAME_ICON_BYTES];
static lv_img_dsc_t gameIconDsc;
static const uint8_t BELL_ALPHA_18x18[18 * 18] = {
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x90,0xFF,0xFF,0x90,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x70,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x70,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x90,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x90,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0xA0,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xA0,0x00,0x00,0x00,
  0x00,0x00,0xC0,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xC0,0x00,0x00,
  0x00,0xC0,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xC0,0x00,
  0x00,0xA0,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xA0,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xB0,0xFF,0xFF,0xB0,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x50,0xE0,0xE0,0x50,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};
static lv_img_dsc_t bellIconDsc;
static lv_style_t styleHeaderBtn, styleFpsTile, styleFpsTileTitle, styleFpsTileVal;
static lv_style_t styleFilterOn, styleFilterOff, styleModalOverlay, styleModalDlg;
static lv_style_t styleModalBtn, styleSwatchBtn, styleSliderMain, styleSliderInd, styleSliderKnob;
uint32_t lastRenderedSeq = 0, lastFpsSeq = 0, lastIconSeq = 0, lastPowerSeq = 0;
uint32_t lastChartSampleSeq = 0, lastFpsChartSeq = 0;
uint32_t powerFeedbackUntil = 0, lastLcdSeq = 0, lastLcdCmdSeq = 0, lcdFeedbackUntil = 0;
uint32_t lastAlertSeq = 0;
bool powerSending = false, lcdSending = false, uiLcdKnown = false, uiLcdEnabled = true;
inline uint32_t nonZeroDeadline(uint32_t t) { return (t == 0) ? 1 : t; }
int lastConnState = -1;
int lastWifiLevel = -1;
int curWifiLevel  = 0;
int selectedFpsPid = 0, lastChartGamePid = 0;
uint16_t fpsChartMaxY = 120;
float fpsChartHist[30];
uint8_t fpsChartHistIdx = 0;
time_t lastClockSec = -1;
int lastClockDay = -1;
uint32_t bootStartMs = 0, bootCompleteMs = 0, gaugeSweepAtMs = 0;
bool bootDone = false;
int lastBootStage = -1; int32_t lastBootPct = -1;
float batFilteredV = NAN, batRefV = NAN;
const float BAT_LOAD_SAG_100PCT = 0.06f; // Voltage drop at 100% screen brightness (good battery ~0.04, weak battery ~0.08)
const float BAT_CHG_OFFSET_MAX  = 0.08f; // Initial voltage spike upon plugging in the charger (good battery ~0.10, weak battery ~0.16)
volatile bool batResetOnWake    = false;
uint32_t batRefMs = 0, lastBatSampleMs = 0;
bool batEstCharging = false;
int lastBatPctShown = -2, lastBatChgShown = -1;
void setBacklightRaw(uint8_t pct) {
  pct = constrain((int)pct, 0, 100);
  actualBacklightPct = pct;
  uint32_t duty = (pct == 0) ? 0 : (uint32_t)roundf(pct * 2.55f);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(BACKLIGHT_PIN, duty);
#else
  ledcWrite(0, duty);
#endif
}
void applyBacklightPwm(uint8_t pct) {
  pct = constrain((int)pct, 5, 100);
  currentBrightness = pct;
  if (!screenAsleep) setBacklightRaw(autoDimmed ? min<uint8_t>(pct, 15) : pct);
}
void sleepScreen() { screenAsleep = true; setBacklightRaw(0); }
void wakeScreen() {
  screenAsleep = false;
  autoDimmed = false;
  autoAsleep = false;
  lastTouchActivityMs = millis();
  batResetOnWake = true;
  setBacklightRaw(currentBrightness);
  wakeIgnoreUntilMs = millis() + 280;
  waitTouchRelease  = true;
  lastClockSec = -1; lastRenderedSeq = 0; lastFpsSeq = 0; lastAlertSeq = 0; lastWifiLevel = -1;
}
static lv_disp_draw_buf_t draw_buf;
static lv_color_t* buf1 = nullptr;
static lv_color_t* buf2 = nullptr;
void my_disp_flush(lv_disp_drv_t* disp, const lv_area_t* area, lv_color_t* color_p) {
  uint32_t w = (area->x2 - area->x1 + 1);
  uint32_t h = (area->y2 - area->y1 + 1);
  lcd.startWrite();
#if LV_COLOR_16_SWAP
  lcd.pushImageDMA(area->x1, area->y1, w, h, (lgfx::swap565_t*)&color_p->full);
#else
  lcd.pushImageDMA(area->x1, area->y1, w, h, (lgfx::rgb565_t*)&color_p->full);
#endif
  lcd.waitDMA();
  lcd.endWrite();
  lv_disp_flush_ready(disp);
}
void my_touchpad_read(lv_indev_drv_t* indev_driver, lv_indev_data_t* data) {
  static bool lastPressed = false; static uint16_t lastX = 0, lastY = 0; static uint32_t lastTouchMs = 0;
  uint16_t tx = 0, ty = 0; bool touched = lcd.getTouch(&tx, &ty); uint32_t now = millis();
  if (touched) {
    if (screenAsleep) {
      wakeScreen(); lastPressed = false;
      data->state = LV_INDEV_STATE_REL; data->point.x = lastX; data->point.y = lastY; return;
    }
    if (waitTouchRelease || ((int32_t)(now - wakeIgnoreUntilMs) < 0)) {
      lastPressed = false;
      data->state = LV_INDEV_STATE_REL; data->point.x = lastX; data->point.y = lastY; return;
    }
    lastTouchActivityMs = now;
    if (autoDimmed) {
      autoDimmed = false;
      setBacklightRaw(currentBrightness);
    }
    tx = (uint16_t)constrain((int)tx, 0, 479); ty = (uint16_t)constrain((int)ty, 0, 319);
    if (lastPressed && abs((int)tx - (int)lastX) <= 3 && abs((int)ty - (int)lastY) <= 3) { tx = lastX; ty = lastY; }
    lastPressed = true; lastX = tx; lastY = ty; lastTouchMs = now;
    data->state = LV_INDEV_STATE_PR; data->point.x = tx; data->point.y = ty;
  } else {
    if (waitTouchRelease && ((int32_t)(now - wakeIgnoreUntilMs) >= 0)) waitTouchRelease = false;
    if (lastPressed && (now - lastTouchMs < 45)) { data->state = LV_INDEV_STATE_PR; data->point.x = lastX; data->point.y = lastY; }
    else { lastPressed = false; data->state = LV_INDEV_STATE_REL; data->point.x = lastX; data->point.y = lastY; }
  }
}
#define STATUS_INIT -1
#define STATUS_NONE  0
#define STATUS_NORMAL 1
#define STATUS_WARNING 2
#define STATUS_CRITICAL 3
#define CARD_CPU 0
#define CARD_GPU 1
#define CARD_CASE 2
#define CARD_PWR 3
struct GaugeCard {
  lv_obj_t *card, *dot, *arc, *valLbl, *unitLbl, *alertPill, *alertLbl;
  int32_t minRange, maxRange; int currentStatus; char lastText[16];
};
struct UIHandles {
  lv_obj_t* header;
  lv_obj_t* pageSplash = nullptr; lv_obj_t* bootBar = nullptr; lv_obj_t* bootStatusLbl = nullptr;
  lv_obj_t* iconBox; lv_obj_t* iconParts[5];
  lv_obj_t *batBody, *batNub, *batFill, *batBoltLbl, *batPctLbl, *statusDot, *statusLbl, *clockLbl, *dateLbl;
  lv_obj_t *wifiBox = nullptr, *wifiParts[4] = {nullptr};
  lv_obj_t *btnTabLive, *liveIconLbl, *btnTabChart, *chartBars[3], *btnTabFps, *padParts[6];
  lv_obj_t *btnPower, *btnPowerLbl, *btnLcd, *bulbParts[3], *bulbRays[5], *btnSleep, *moonCut;
  lv_obj_t *btnBell, *bellImg = nullptr, *bellBadge = nullptr, *bellBadgeLbl = nullptr;
  lv_obj_t* powerModal = nullptr; lv_obj_t* btnPowerConfirm = nullptr;
  lv_obj_t* alertModal = nullptr; lv_obj_t* alertList = nullptr;
  lv_obj_t* btnAlertRefresh = nullptr; lv_obj_t* btnAlertClear = nullptr; lv_obj_t* btnAlertClose = nullptr;
  lv_obj_t* brightModal = nullptr; lv_obj_t* brightDlg = nullptr;
  lv_obj_t* brightSlider = nullptr; lv_obj_t* brightValLbl = nullptr;
  lv_obj_t* colorPreview = nullptr; lv_obj_t* previewHexLbl = nullptr;
  lv_obj_t* rgbSliders[3] = {nullptr}; lv_obj_t* rgbValLbls[3] = {nullptr};
  lv_obj_t* targetBtns[3] = {nullptr};
  lv_obj_t* btnThemeReset = nullptr; lv_obj_t* btnBrightDone = nullptr; lv_obj_t* lblBrightDone = nullptr;
  lv_obj_t* swatchBtns[8] = {nullptr}; lv_obj_t* swatchCheck = nullptr;
  lv_obj_t* fpsFilterModal = nullptr; lv_obj_t* btnFpsFilterDone = nullptr;
  lv_obj_t* fpsFilterBtns[FPS_METRIC_COUNT] = {nullptr};
  lv_obj_t *pageLive, *pageChart, *pageFps;
  GaugeCard cards[4];
  lv_obj_t *chartCard, *chart, *legCpuLbl, *legGpuLbl, *legCaseLbl;
  lv_chart_series_t *serCpu, *serGpu, *serCase;
  lv_obj_t *fpsCard, *fpsEmptyBox, *fpsEmptyTitle, *fpsEmptySub, *fpsActiveBox;
  lv_obj_t *fpsIconBox, *fpsIconImg, *fpsIconFallback, *fpsGameTitle, *fpsGameSub;
  lv_obj_t *fpsSwitcherBox, *fpsBtnPrev, *fpsBtnNext, *fpsSwitchLbl, *fpsBtnFilter, *fpsGrid;
  lv_obj_t *fpsTiles[FPS_TILE_COUNT], *fpsTileVals[FPS_TILE_COUNT], *fpsGraphWrap, *fpsChart;
  lv_chart_series_t* serFps;
} ui;
bool isAnyModalOpen() { return ui.powerModal || ui.brightModal || ui.fpsFilterModal || ui.alertModal; }
void arcAnimExecCb(void* obj, int32_t v) { lv_arc_set_value((lv_obj_t*)obj, v); }
void setArcAnimated(lv_obj_t* arc, int32_t targetVal) {
  int32_t cur = lv_arc_get_value(arc);
  if (cur == targetVal) return;
  lv_anim_del(arc, arcAnimExecCb);
  lv_anim_t a; lv_anim_init(&a); lv_anim_set_var(&a, arc); lv_anim_set_exec_cb(&a, arcAnimExecCb);
  lv_anim_set_time(&a, 320); lv_anim_set_values(&a, cur, targetVal);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out); lv_anim_start(&a);
}
void drawCommandIcon(lv_obj_t* parent, lv_color_t col, lv_obj_t** outParts) {
  const int p[4][2] = { {6, 5}, {19, 5}, {6, 18}, {19, 18} };
  for (int i = 0; i < 4; i++) {
    lv_obj_t* l = lv_obj_create(parent);
    lv_obj_set_pos(l, p[i][0], p[i][1]); lv_obj_set_size(l, 7, 7);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(l, col, 0);
    lv_obj_set_style_border_width(l, 2, 0); lv_obj_set_style_radius(l, 3, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    if (outParts) outParts[i] = l;
  }
  lv_obj_t* c = lv_obj_create(parent);
  lv_obj_set_pos(c, 11, 10); lv_obj_set_size(c, 10, 10);
  lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(c, col, 0);
  lv_obj_set_style_border_width(c, 2, 0); lv_obj_set_style_radius(c, 0, 0);
  lv_obj_set_style_pad_all(c, 0, 0);
  lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  if (outParts) outParts[4] = c;
}
void drawCommandIconLarge(lv_obj_t* parent, lv_color_t col) {
  const int p[4][2] = { {6, 6}, {28, 6}, {6, 28}, {28, 28} };
  for (int i = 0; i < 4; i++) {
    lv_obj_t* l = lv_obj_create(parent);
    lv_obj_set_pos(l, p[i][0], p[i][1]); lv_obj_set_size(l, 12, 12);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(l, col, 0);
    lv_obj_set_style_border_width(l, 3, 0); lv_obj_set_style_radius(l, 5, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  }
  lv_obj_t* c = lv_obj_create(parent);
  lv_obj_set_pos(c, 15, 15); lv_obj_set_size(c, 16, 16);
  lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(c, col, 0);
  lv_obj_set_style_border_width(c, 3, 0); lv_obj_set_style_radius(c, 0, 0);
  lv_obj_set_style_pad_all(c, 0, 0);
  lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}
void drawChartTabIcon(lv_obj_t* parent) {
  const int bars[3][4] = { {6, 17, 4, 8}, {13, 9, 4, 16}, {20, 13, 4, 12} };
  for (int i = 0; i < 3; i++) {
    lv_obj_t* b = lv_obj_create(parent);
    lv_obj_set_pos(b, bars[i][0], bars[i][1]); lv_obj_set_size(b, bars[i][2], bars[i][3]);
    lv_obj_set_style_border_width(b, 0, 0); lv_obj_set_style_radius(b, 1, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ui.chartBars[i] = b;
  }
}
void drawGamepadTabIcon(lv_obj_t* parent) {
  const int body[3][5] = { {4, 10, 22, 10, 5}, {3, 14, 7, 10, 3}, {20, 14, 7, 10, 3} };
  for (int i = 0; i < 3; i++) {
    lv_obj_t* p = lv_obj_create(parent);
    lv_obj_set_pos(p, body[i][0], body[i][1]); lv_obj_set_size(p, body[i][2], body[i][3]);
    lv_obj_set_style_radius(p, body[i][4], 0); lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ui.padParts[i] = p;
  }
  const int btns[3][5] = { {7, 13, 4, 4, 1}, {19, 12, 3, 3, LV_RADIUS_CIRCLE}, {22, 15, 3, 3, LV_RADIUS_CIRCLE} };
  for (int i = 0; i < 3; i++) {
    lv_obj_t* p = lv_obj_create(parent);
    lv_obj_set_pos(p, btns[i][0], btns[i][1]); lv_obj_set_size(p, btns[i][2], btns[i][3]);
    lv_obj_set_style_radius(p, btns[i][4], 0); lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ui.padParts[3 + i] = p;
  }
}
void drawLightbulbIcon(lv_obj_t* parent) {
  ui.bulbParts[0] = lv_obj_create(parent);
  lv_obj_set_pos(ui.bulbParts[0], 10, 7); lv_obj_set_size(ui.bulbParts[0], 12, 12);
  lv_obj_set_style_radius(ui.bulbParts[0], LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(ui.bulbParts[0], 2, 0); lv_obj_set_style_pad_all(ui.bulbParts[0], 0, 0);
  lv_obj_clear_flag(ui.bulbParts[0], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.bulbParts[1] = lv_obj_create(parent);
  lv_obj_set_pos(ui.bulbParts[1], 12, 17); lv_obj_set_size(ui.bulbParts[1], 8, 4);
  lv_obj_set_style_radius(ui.bulbParts[1], 1, 0);
  lv_obj_set_style_border_width(ui.bulbParts[1], 1, 0); lv_obj_set_style_pad_all(ui.bulbParts[1], 0, 0);
  lv_obj_clear_flag(ui.bulbParts[1], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.bulbParts[2] = lv_obj_create(parent);
  lv_obj_set_pos(ui.bulbParts[2], 13, 22); lv_obj_set_size(ui.bulbParts[2], 6, 4);
  lv_obj_set_style_radius(ui.bulbParts[2], 1, 0); lv_obj_set_style_border_width(ui.bulbParts[2], 0, 0);
  lv_obj_set_style_bg_opa(ui.bulbParts[2], LV_OPA_COVER, 0);
  lv_obj_clear_flag(ui.bulbParts[2], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  const int rays[5][4] = { {15, 2, 2, 3}, {7, 6, 3, 2}, {22, 6, 3, 2}, {5, 12, 3, 2}, {24, 12, 3, 2} };
  for (int i = 0; i < 5; i++) {
    ui.bulbRays[i] = lv_obj_create(parent);
    lv_obj_set_pos(ui.bulbRays[i], rays[i][0], rays[i][1]); lv_obj_set_size(ui.bulbRays[i], rays[i][2], rays[i][3]);
    lv_obj_set_style_radius(ui.bulbRays[i], 1, 0); lv_obj_set_style_border_width(ui.bulbRays[i], 0, 0);
    lv_obj_set_style_bg_opa(ui.bulbRays[i], LV_OPA_COVER, 0);
    lv_obj_clear_flag(ui.bulbRays[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  }
}
void drawSleepMoonIcon(lv_obj_t* parent) {
  lv_obj_t* outer = lv_obj_create(parent);
  lv_obj_set_pos(outer, 8, 8); lv_obj_set_size(outer, 15, 15);
  lv_obj_set_style_radius(outer, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(outer, COL_MUTED, 0); lv_obj_set_style_bg_opa(outer, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(outer, 0, 0);
  lv_obj_clear_flag(outer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.moonCut = lv_obj_create(parent);
  lv_obj_set_pos(ui.moonCut, 13, 6); lv_obj_set_size(ui.moonCut, 13, 13);
  lv_obj_set_style_radius(ui.moonCut, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(ui.moonCut, subBgColor(), 0); lv_obj_set_style_bg_opa(ui.moonCut, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(ui.moonCut, 0, 0);
  lv_obj_clear_flag(ui.moonCut, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}
void drawBellIcon(lv_obj_t* parent) {
  memset(&bellIconDsc, 0, sizeof(bellIconDsc));
  bellIconDsc.header.cf = LV_IMG_CF_ALPHA_8BIT;
  bellIconDsc.header.w  = 18;
  bellIconDsc.header.h  = 18;
  bellIconDsc.data_size = sizeof(BELL_ALPHA_18x18);
  bellIconDsc.data      = BELL_ALPHA_18x18;
  ui.bellImg = lv_img_create(parent);
  lv_img_set_src(ui.bellImg, &bellIconDsc);
  lv_obj_set_style_img_recolor(ui.bellImg, COL_MUTED, 0);
  lv_obj_set_style_img_recolor_opa(ui.bellImg, LV_OPA_COVER, 0);
  lv_obj_center(ui.bellImg);
}
void drawWifiIcon(lv_obj_t* parent) {
  ui.wifiParts[0] = lv_obj_create(parent);
  lv_obj_set_pos(ui.wifiParts[0], 12, 13);
  lv_obj_set_size(ui.wifiParts[0], 4, 4);
  lv_obj_set_style_radius(ui.wifiParts[0], LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(ui.wifiParts[0], 0, 0);
  lv_obj_set_style_bg_opa(ui.wifiParts[0], LV_OPA_COVER, 0);
  lv_obj_set_style_pad_all(ui.wifiParts[0], 0, 0);
  lv_obj_clear_flag(ui.wifiParts[0], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  const int sizes[3] = { 12, 20, 28 };
  for (int i = 0; i < 3; i++) {
    int s = sizes[i];
    lv_obj_t* arc = lv_arc_create(parent);
    lv_obj_set_pos(arc, 14 - s / 2, 15 - s / 2);
    lv_obj_set_size(arc, s, s);
    lv_arc_set_rotation(arc, 0);
    lv_arc_set_bg_angles(arc, 225, 315);
    lv_arc_set_angles(arc, 0, 0);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(arc, 0, 0);
    lv_obj_set_style_pad_all(arc, 0, 0);
    lv_obj_set_style_arc_width(arc, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ui.wifiParts[i + 1] = arc;
  }
}
void updateWifiVisual(int level, bool force = false) {
  level = constrain(level, 0, 4);
  curWifiLevel = level;
  if (!force && level == lastWifiLevel) return;
  lastWifiLevel = level;
  lv_color_t onCol  = themeVal();
  lv_color_t offCol = subBgColor();
  if (ui.wifiParts[0]) {
    lv_obj_set_style_bg_color(ui.wifiParts[0], (level >= 1) ? onCol : offCol, 0);
  }
  for (int i = 1; i <= 3; i++) {
    if (ui.wifiParts[i]) {
      lv_obj_set_style_arc_color(ui.wifiParts[i], (level >= i + 1) ? onCol : offCol, LV_PART_MAIN);
    }
  }
}
// SYNCED ALERT DICTIONARY (1..11 = Receiver Web, 100..103 = Monitor Local)
const char* getErrTitle(uint8_t c) {
  switch (c) {
    // Receiver codes (1..11) — synced with Receiver Web Dashboard
    case 1:   return "Watchdog / Exception / Brownout";
    case 2:   return "Receiver Wi-Fi Dropped";
    case 3:   return "BMP280 Sensor Failed";
    case 4:   return "Receiver Low Heap (<16KB)";
    case 5:   return "Payload Rejected (413/503)";
    case 6:   return "ESP-NOW Channel Mismatch";
    case 7:   return "PC Telemetry Stale (>8s)";
    case 8:   return "Temperature Critical (>=95C)";
    case 9:   return "Power Critical (>=900W)";
    case 10:  return "Device Logged In";
    case 11:  return "5+ Failed Logins (Locked)";
    // Monitor local codes (100..103)
    case 100: return "Monitor -> Receiver Offline";
    case 101: return "RTSS Port 5055 Offline";
    case 102: return "Monitor OTA New Device";
    case 103: return "Monitor OTA Auth Fail (5x)";
    case 104: return "Monitor Unexpected Reboot";
    default:  return "System Notice";
  }
}
const char* getErrDesc(uint8_t c) {
  switch (c) {
    case 1:   return "Receiver ESP32 rebooted unexpectedly.";
    case 2:   return "Receiver lost connection to the Wi-Fi router.";
    case 3:   return "Failed to read case temperature/pressure sensor.";
    case 4:   return "Receiver heap memory is unusually low.";
    case 5:   return "Incoming /data JSON exceeded Receiver buffer.";
    case 6:   return "Router Wi-Fi channel does not match Channel 8.";
    case 7:   return "No telemetry received from PC for over 8 seconds.";
    case 8:   return "CPU or GPU temperature reached critical limit.";
    case 9:   return "PC DC load is near PSU critical threshold.";
    case 10:  return "A browser signed in to the RePOS Web Dashboard.";
    case 11:  return "Wrong password entered 5 times (locked 15s).";
    case 100: return "Monitor cannot reach Receiver at 192.168.1.115.";
    case 101: return "RivaTuner / RePOS FPS bridge on PC (.12:5055) stopped.";
    case 102: return "A new IP authenticated on Monitor /update.";
    case 103: return "5 consecutive failed OTA login attempts on Monitor.";
    case 104: return "Monitor ESP32 restarted by WDT, panic or brownout.";
    default:  return "System alert event logged.";
  }
}
const char* getErrFix(uint8_t c) {
  switch (c) {
    case 1:   return "Note: Check 5V PSU (add 470uF cap on VIN/GND).";
    case 2:   return "Note: Check 2.4GHz Wi-Fi signal or router stability.";
    case 3:   return "Note: Check BMP280 SDA(21), SCL(22) & 3.3V power.";
    case 4:   return "Note: Check network load or reboot Receiver.";
    case 5:   return "Note: Enable Nuvoton filtering on PC sender.";
    case 6:   return "Note: Lock 2.4GHz router Wi-Fi to Channel 8.";
    case 7:   return "Note: Check RePOS on PC, sleep mode, or .115 IP.";
    case 8:   return "Note: Check PC cooling fans, heatsink & paste.";
    case 9:   return "Note: Check CPU/GPU power load & PSU cables.";
    case 10:  return "Note: If unfamiliar, change WEB_AUTH_PASS now.";
    case 11:  return "Note: Check device IP above & Wi-Fi security.";
    case 100: return "Note: Check Receiver (.115) power & Wi-Fi link.";
    case 101: return "Note: Open RePOS & RTSS on PC (192.168.1.12).";
    case 102: return "Note: If unfamiliar, change OTA_PASS in Monitor.";
    case 103: return "Note: Inspect IP above & verify LAN security.";
    case 104: return "Note: Check 5V PSU, decoupling capacitor & Wi-Fi heat.";
    default:  return "Note: Inspect Serial / Web Dashboard for details.";
  }
}
uint8_t getErrSeverity(uint8_t c) {
  if (c == 10 || c == 102) return 0;
  if (c == 1 || c == 8 || c == 9 || c == 11 || c == 100 || c == 103 || c == 104) return 2;
  return 1;
}
void updateBellBadgeUI(uint16_t unread) {
  if (!ui.bellBadge || !ui.bellBadgeLbl || !ui.btnBell || !ui.bellImg) return;
  bool hasAlert = (unread > 0);
  lv_color_t bgCol  = hasAlert ? themeBg()     : subBgColor();
  lv_color_t brdCol = hasAlert ? themeBorder() : COL_BORDER_BASE;
  lv_color_t fgCol  = hasAlert ? themeVal()    : COL_MUTED;
  lv_obj_set_style_bg_color(ui.btnBell, bgCol, 0);
  lv_obj_set_style_border_color(ui.btnBell, brdCol, 0);
  lv_obj_set_style_img_recolor(ui.bellImg, fgCol, 0);
  if (!hasAlert) {
    lv_obj_add_flag(ui.bellBadge, LV_OBJ_FLAG_HIDDEN);
  } else {
    char b[8];
    if (unread > 99) strcpy(b, "99+");
    else snprintf(b, sizeof(b), "%u", (unsigned)unread);
    lv_label_set_text(ui.bellBadgeLbl, b);
    lv_obj_set_style_bg_color(ui.bellBadge, themeVal(), 0);
    lv_obj_set_style_text_color(ui.bellBadgeLbl, autoContrastText(accentRgb), 0);
    lv_obj_clear_flag(ui.bellBadge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align_to(ui.bellBadge, ui.btnBell, LV_ALIGN_TOP_RIGHT, 4, -3);
    lv_obj_move_foreground(ui.bellBadge);
  }
}
void setPowerBtnVisual(int state) {
  if (state == CMD_SENDING) {
    lv_obj_set_style_bg_color(ui.btnPower, COL_WARN_BG, 0);
    lv_obj_set_style_border_color(ui.btnPower, COL_WARN_BORDER, 0);
    lv_obj_set_style_text_color(ui.btnPowerLbl, COL_WARN_VAL, 0);
    lv_label_set_text(ui.btnPowerLbl, "...");
  } else if (state == CMD_OK) {
    lv_obj_set_style_bg_color(ui.btnPower, themeBg(), 0);
    lv_obj_set_style_border_color(ui.btnPower, themeVal(), 0);
    lv_obj_set_style_text_color(ui.btnPowerLbl, themeVal(), 0);
    lv_label_set_text(ui.btnPowerLbl, LV_SYMBOL_OK);
  } else if (state == CMD_ERR) {
    lv_obj_set_style_bg_color(ui.btnPower, COL_CRIT_BG, 0);
    lv_obj_set_style_border_color(ui.btnPower, COL_CRIT_BORDER, 0);
    lv_obj_set_style_text_color(ui.btnPowerLbl, COL_CRIT_VAL, 0);
    lv_label_set_text(ui.btnPowerLbl, "!");
  } else {
    lv_obj_set_style_bg_color(ui.btnPower, themeBg(), 0);
    lv_obj_set_style_border_color(ui.btnPower, themeBorder(), 0);
    lv_obj_set_style_text_color(ui.btnPowerLbl, themeVal(), 0);
    lv_label_set_text(ui.btnPowerLbl, LV_SYMBOL_POWER);
  }
}
void setLcdBtnVisual(int cmdState, bool known, bool enabled) {
  bool lit = (known && enabled);
  if (cmdState == CMD_ERR) {
    lv_obj_set_style_bg_color(ui.btnLcd, COL_CRIT_BG, 0);
    lv_obj_set_style_border_color(ui.btnLcd, COL_CRIT_BORDER, 0);
    for (int i = 0; i < 2; i++) { lv_obj_set_style_bg_opa(ui.bulbParts[i], LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(ui.bulbParts[i], COL_CRIT_VAL, 0); }
    lv_obj_set_style_bg_color(ui.bulbParts[2], COL_CRIT_VAL, 0);
    for (int i = 0; i < 5; i++) lv_obj_add_flag(ui.bulbRays[i], LV_OBJ_FLAG_HIDDEN);
  } else if (cmdState == CMD_SENDING) {
    lv_obj_set_style_bg_color(ui.btnLcd, subBgColor(), 0);
    lv_obj_set_style_border_color(ui.btnLcd, COL_TEXT, 0);
    for (int i = 0; i < 2; i++) { lv_obj_set_style_bg_opa(ui.bulbParts[i], LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(ui.bulbParts[i], COL_TEXT, 0); }
    lv_obj_set_style_bg_color(ui.bulbParts[2], COL_TEXT, 0);
    for (int i = 0; i < 5; i++) lv_obj_add_flag(ui.bulbRays[i], LV_OBJ_FLAG_HIDDEN);
  } else if (lit) {
    lv_color_t fg = themeVal();
    lv_obj_set_style_bg_color(ui.btnLcd, themeBg(), 0);
    lv_obj_set_style_border_color(ui.btnLcd, themeBorder(), 0);
    for (int i = 0; i < 2; i++) {
      lv_obj_set_style_bg_color(ui.bulbParts[i], fg, 0);
      lv_obj_set_style_bg_opa(ui.bulbParts[i], LV_OPA_COVER, 0);
      lv_obj_set_style_border_color(ui.bulbParts[i], fg, 0);
    }
    lv_obj_set_style_bg_color(ui.bulbParts[2], fg, 0);
    for (int i = 0; i < 5; i++) { lv_obj_set_style_bg_color(ui.bulbRays[i], fg, 0); lv_obj_clear_flag(ui.bulbRays[i], LV_OBJ_FLAG_HIDDEN); }
  } else {
    lv_obj_set_style_bg_color(ui.btnLcd, subBgColor(), 0);
    lv_obj_set_style_border_color(ui.btnLcd, COL_BORDER_BASE, 0);
    for (int i = 0; i < 2; i++) { lv_obj_set_style_bg_opa(ui.bulbParts[i], LV_OPA_TRANSP, 0); lv_obj_set_style_border_color(ui.bulbParts[i], COL_MUTED, 0); }
    lv_obj_set_style_bg_color(ui.bulbParts[2], COL_MUTED, 0);
    for (int i = 0; i < 5; i++) lv_obj_add_flag(ui.bulbRays[i], LV_OBJ_FLAG_HIDDEN);
  }
}
int batteryVoltageToPercent(float v) {
  static const float vT[] = { 4.20f, 4.10f, 4.00f, 3.90f, 3.80f, 3.70f, 3.60f, 3.50f, 3.40f, 3.25f };
  static const int   pT[] = {   100,    92,    82,    70,    56,    42,    26,    14,     6,     0 };
  if (v >= vT[0]) return 100; if (v <= vT[9]) return 0;
  for (int i = 0; i < 9; i++) if (v >= vT[i + 1]) return (int)roundf(pT[i + 1] + (v - vT[i + 1]) / (vT[i] - vT[i + 1]) * (pT[i] - pT[i + 1]));
  return 0;
}
void renderBatteryVisual(int pct, bool charging) {
  if (pct < 0) {
    lv_obj_set_width(ui.batFill, 0);
    lv_obj_set_style_border_color(ui.batBody, COL_NONE_BORDER, 0);
    lv_obj_set_style_bg_color(ui.batNub, COL_NONE_BORDER, 0);
    lv_obj_set_style_text_color(ui.batPctLbl, COL_MUTED, 0);
    lv_label_set_text(ui.batPctLbl, "--%");
    lv_obj_add_flag(ui.batBoltLbl, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  lv_color_t col = charging ? themeVal() : (pct <= 15 ? COL_CRIT_VAL : (pct <= 35 ? COL_WARN_VAL : themeVal()));
  int fillW = (pct * 22 + 50) / 100; if (pct > 0 && fillW < 2) fillW = 2;
  lv_obj_set_width(ui.batFill, fillW);
  lv_obj_set_style_bg_color(ui.batFill, col, 0);
  lv_obj_set_style_bg_opa(ui.batFill, charging ? LV_OPA_30 : LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(ui.batBody, col, 0);
  lv_obj_set_style_bg_color(ui.batNub, col, 0);
  lv_obj_set_style_text_color(ui.batPctLbl, col, 0);
  lv_obj_set_style_text_color(ui.batBoltLbl, themeVal(), 0);
  if (charging) lv_obj_clear_flag(ui.batBoltLbl, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(ui.batBoltLbl, LV_OBJ_FLAG_HIDDEN);
  char buf[8]; snprintf(buf, sizeof(buf), "%d%%", pct); lv_label_set_text(ui.batPctLbl, buf);
}
void updateBattery() {
  if (screenAsleep || (bootDone && isAnyModalOpen())) return;
  if (BAT_ADC_PIN < 0) {
    if (lastBatPctShown != -1) { lastBatPctShown = -1; lastBatChgShown = 0; renderBatteryVisual(-1, false); }
    return;
  }
  uint32_t now = millis();
  bool needInstantDraw = (bootDone && lastBatPctShown < 0 && isfinite(batFilteredV));
  if (!needInstantDraw && lastBatSampleMs != 0 && (now - lastBatSampleMs < 50)) return;
  lastBatSampleMs = now;
  static uint16_t batRing[21];
  static uint8_t  batRingIdx = 0, batRingCnt = 0, badBatCnt = 0, tickDiv = 0;
  static uint8_t  chgScore = 0;
  static bool     chgStable = false;
  static uint32_t lastPctStepMs = 0, cvFullSinceMs = 0;
  static bool     snapOnLock = false;
  static int      prevChgState = -1;
  static bool     chgStabilizing = false, needLearnOffset = false;
  static uint32_t chgChangedMs = 0, lastUnpluggedOcvMs = 0;
  static float    lastUnpluggedOcv = NAN, learnedChgOffset = NAN, learnedChgAtV = NAN;
  if (batResetOnWake) {
    batResetOnWake = false;
    snapOnLock = true;
    batRingCnt = 0;
    batRingIdx = 0;
    batFilteredV = NAN;
    tickDiv = 0;
    cvFullSinceMs = 0;
    chgStabilizing = false;
    needLearnOffset = false;
  }
  bool chgNow = false;
  if (CHG_SENSE_PIN >= 0) {
    uint32_t cs = 0;
    for (int i = 0; i < 4; i++) cs += analogReadMilliVolts(CHG_SENSE_PIN);
    bool rawChg = ((cs / 4) > 1350);
    if (rawChg) { if (chgScore < 4) chgScore++; }
    else        { if (chgScore > 0) chgScore--; }
    if (chgScore >= 3) chgStable = true;
    else if (chgScore <= 1) chgStable = false;
    chgNow = chgStable;
  }
  if (lastBatPctShown >= 0 && prevChgState != -1 && (int)chgNow != prevChgState) {
    prevChgState = (int)chgNow;
    chgChangedMs = now;
    chgStabilizing = true;
    batRingCnt = 0;
    batRingIdx = 0;
    batFilteredV = NAN;
    tickDiv = 0;
    needLearnOffset = chgNow && isfinite(lastUnpluggedOcv) &&
                      ((uint32_t)(now - lastUnpluggedOcvMs) <= 15000UL);
    if (bootDone) {
      lastBatChgShown = (int)chgNow;
      renderBatteryVisual(lastBatPctShown, chgNow);
    }
    return;
  }
  if (chgStabilizing) {
    uint32_t waitMs = chgNow ? 3500UL : 1500UL;
    if ((uint32_t)(now - chgChangedMs) < waitMs) return;
    chgStabilizing = false;
  }
  uint32_t rawSum = 0;
  for (int i = 0; i < 4; i++) rawSum += analogReadMilliVolts(BAT_ADC_PIN);
  uint16_t rawMv = (uint16_t)(rawSum / 4);
  float vQuick = (rawMv / 1000.0f) * BAT_DIVIDER_RATIO;
  if (vQuick < 2.50f || vQuick > 4.35f) {
    if (badBatCnt < 25) badBatCnt++;
    if (badBatCnt >= 20) {
      batRingCnt = 0; batRingIdx = 0; batFilteredV = NAN; cvFullSinceMs = 0;
      prevChgState = -1; chgStabilizing = false; needLearnOffset = false;
      learnedChgOffset = NAN; lastUnpluggedOcv = NAN;
      if (lastBatPctShown != -1) { lastBatPctShown = -1; lastBatChgShown = 0; renderBatteryVisual(-1, false); }
    }
    return;
  }
  badBatCnt = 0;
  batRing[batRingIdx] = rawMv;
  batRingIdx = (batRingIdx + 1) % 21;
  if (batRingCnt < 21) batRingCnt++;
  if (batRingCnt < 9) return;
  tickDiv++;
  bool firstLock = (lastBatPctShown < 0) || !isfinite(batFilteredV);
  if (!firstLock && tickDiv < 10 && (int)chgNow == lastBatChgShown) return;
  tickDiv = 0;
  uint16_t sorted[21];
  for (uint8_t i = 0; i < batRingCnt; i++) sorted[i] = batRing[i];
  for (uint8_t i = 1; i < batRingCnt; i++) {
    uint16_t k = sorted[i];
    int j = i - 1;
    while (j >= 0 && sorted[j] > k) { sorted[j + 1] = sorted[j]; j--; }
    sorted[j + 1] = k;
  }
  uint8_t mid = batRingCnt / 2;
  uint8_t lo = (mid >= 2) ? (mid - 2) : 0;
  uint8_t hi = (mid + 2 < batRingCnt) ? (mid + 2) : (batRingCnt - 1);
  uint32_t mvSum = 0;
  for (uint8_t i = lo; i <= hi; i++) mvSum += sorted[i];
  float batV = ((float)mvSum / ((hi - lo + 1) * 1000.0f)) * BAT_DIVIDER_RATIO;
  if (!isfinite(batFilteredV)) {
    batFilteredV = batV;
    batRefV = batV;
    batRefMs = now;
  } else {
    batFilteredV = batFilteredV * 0.92f + batV * 0.08f;
  }
  if (CHG_SENSE_PIN < 0) {
    if (batFilteredV >= 4.17f) batEstCharging = true;
    else if (now - batRefMs >= 20000) {
      float d = batFilteredV - batRefV;
      if (d >= 0.015f) batEstCharging = true; else if (d <= -0.015f) batEstCharging = false;
      batRefV = batFilteredV; batRefMs = now;
    }
    chgNow = batEstCharging;
  }
  float vComp = batFilteredV;
  if (chgNow) {
    if (needLearnOffset) {
      needLearnOffset = false;
      learnedChgOffset = constrain(batFilteredV - lastUnpluggedOcv, 0.0f, 0.20f);
      learnedChgAtV    = batFilteredV;
    }
    if (isfinite(learnedChgOffset)) {
      float span = max(0.04f, 4.20f - learnedChgAtV);
      float taper = constrain((4.20f - batFilteredV) / span, 0.0f, 1.10f);
      vComp -= learnedChgOffset * taper;
    } else {
      float ratio = constrain((4.20f - batFilteredV) / 0.35f, 0.15f, 1.0f);
      vComp -= BAT_CHG_OFFSET_MAX * ratio;
    }
  } else {
    vComp += (actualBacklightPct / 100.0f) * BAT_LOAD_SAG_100PCT;
    lastUnpluggedOcv   = vComp;
    lastUnpluggedOcvMs = now;
    learnedChgOffset   = NAN;
    cvFullSinceMs      = 0;
  }
  int targetPct = batteryVoltageToPercent(vComp);
  if (chgNow) {
    if (batFilteredV >= 4.18f) {
      if (cvFullSinceMs == 0) cvFullSinceMs = now;
      if (now - cvFullSinceMs >= 180000UL) targetPct = 100;
      else if (targetPct > 99) targetPct = 99;
    } else {
      cvFullSinceMs = 0;
      if (targetPct > 99) targetPct = 99;
    }
  }
  if (!bootDone) return;

  if (prevChgState == -1) prevChgState = (int)chgNow;

  int nextPct = (lastBatPctShown < 0) ? targetPct : lastBatPctShown;
  if (lastBatPctShown < 0 || snapOnLock) {
    nextPct = targetPct;
    snapOnLock = false;
    lastPctStepMs = now;
  } else if (chgNow) {
    if (targetPct > lastBatPctShown && ((uint32_t)(now - lastPctStepMs) >= 15000UL)) {
      nextPct = lastBatPctShown + 1;
      lastPctStepMs = now;
    } else if ((chgChangedMs == 0 || (uint32_t)(now - chgChangedMs) >= 30000UL) &&
               targetPct <= lastBatPctShown - 12 && ((uint32_t)(now - lastPctStepMs) >= 10000UL)) {
      nextPct = lastBatPctShown - 1;
      lastPctStepMs = now;
    }
  } else {
    if (targetPct < lastBatPctShown && ((uint32_t)(now - lastPctStepMs) >= 8000UL)) {
      nextPct = lastBatPctShown - 1;
      lastPctStepMs = now;
    }
  }
  if (nextPct != lastBatPctShown || (int)chgNow != lastBatChgShown) {
    lastBatPctShown = nextPct;
    lastBatChgShown = (int)chgNow;
    renderBatteryVisual(lastBatPctShown, chgNow);
  }
}
void applyCardTheme(int idx, int lvl) {
  GaugeCard& gc = ui.cards[idx];
  if (gc.currentStatus == lvl) return;
  gc.currentStatus = lvl;
  lv_color_t bg, border, track, valCol; const char* st;
  switch (lvl) {
    case STATUS_NORMAL:   bg = themeBg(); border = themeBorder(); track = themeTrack(); valCol = themeVal(); st = "NORMAL"; break;
    case STATUS_WARNING:  bg = COL_WARN_BG; border = COL_WARN_BORDER; track = COL_WARN_TRACK; valCol = COL_WARN_VAL; st = "WARNING"; break;
    case STATUS_CRITICAL: bg = COL_CRIT_BG; border = COL_CRIT_BORDER; track = COL_CRIT_TRACK; valCol = COL_CRIT_VAL; st = "CRITICAL"; break;
    default:              bg = subBgColor(); border = subBorderColor(); track = subTrackColor(); valCol = COL_NONE_VAL; st = "NONE"; break;
  }
  lv_obj_set_style_bg_color(gc.card, bg, 0); lv_obj_set_style_border_color(gc.card, border, 0);
  lv_obj_set_style_bg_color(gc.dot, valCol, 0);
  lv_obj_set_style_arc_color(gc.arc, track, LV_PART_MAIN); lv_obj_set_style_arc_color(gc.arc, valCol, LV_PART_INDICATOR);
  lv_obj_set_style_text_color(gc.valLbl, valCol, 0);
  lv_obj_set_style_bg_color(gc.alertPill, track, 0); lv_obj_set_style_border_color(gc.alertPill, border, 0);
  lv_obj_set_style_text_color(gc.alertLbl, valCol, 0); lv_label_set_text(gc.alertLbl, st);
}
void createGaugeCard(lv_obj_t* parent, int idx, int x, int y, int w, int h, const char* title, const char* unit, int32_t minVal, int32_t maxVal) {
  GaugeCard& gc = ui.cards[idx];
  gc.minRange = minVal; gc.maxRange = maxVal; gc.currentStatus = STATUS_INIT; strcpy(gc.lastText, "--.-");
  gc.card = lv_obj_create(parent);
  lv_obj_set_pos(gc.card, x, y); lv_obj_set_size(gc.card, w, h);
  lv_obj_set_style_bg_opa(gc.card, LV_OPA_COVER, 0); lv_obj_set_style_border_width(gc.card, 1, 0);
  lv_obj_set_style_radius(gc.card, 12, 0); lv_obj_set_style_pad_all(gc.card, 0, 0);
  lv_obj_clear_flag(gc.card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  gc.dot = lv_obj_create(gc.card);
  lv_obj_set_size(gc.dot, 7, 7); lv_obj_set_pos(gc.dot, 12, 13);
  lv_obj_set_style_radius(gc.dot, LV_RADIUS_CIRCLE, 0); lv_obj_set_style_border_width(gc.dot, 0, 0);
  lv_obj_clear_flag(gc.dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* lblTitle = lv_label_create(gc.card);
  lv_label_set_text(lblTitle, title); lv_obj_set_style_text_font(lblTitle, FONT_CARD, 0);
  lv_obj_set_style_text_color(lblTitle, COL_MUTED, 0); lv_obj_set_pos(lblTitle, 24, 9);
  gc.arc = lv_arc_create(gc.card);
  lv_obj_set_size(gc.arc, 86, 86); lv_obj_align(gc.arc, LV_ALIGN_BOTTOM_MID, -12, -5);
  lv_arc_set_rotation(gc.arc, 135); lv_arc_set_bg_angles(gc.arc, 0, 270);
  lv_arc_set_range(gc.arc, minVal, maxVal); lv_arc_set_value(gc.arc, minVal);
  lv_obj_remove_style(gc.arc, NULL, LV_PART_KNOB); lv_obj_clear_flag(gc.arc, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_arc_width(gc.arc, 8, LV_PART_MAIN); lv_obj_set_style_arc_rounded(gc.arc, true, LV_PART_MAIN);
  lv_obj_set_style_arc_width(gc.arc, 8, LV_PART_INDICATOR); lv_obj_set_style_arc_rounded(gc.arc, true, LV_PART_INDICATOR);
  gc.valLbl = lv_label_create(gc.card);
  lv_label_set_text(gc.valLbl, "--.-"); lv_obj_set_style_text_font(gc.valLbl, FONT_VAL, 0);
  lv_obj_align_to(gc.valLbl, gc.arc, LV_ALIGN_CENTER, 0, -4);
  gc.unitLbl = lv_label_create(gc.card);
  lv_label_set_text(gc.unitLbl, unit); lv_obj_set_style_text_font(gc.unitLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(gc.unitLbl, COL_MUTED, 0); lv_obj_align_to(gc.unitLbl, gc.arc, LV_ALIGN_CENTER, 0, 19);
  gc.alertPill = lv_obj_create(gc.card);
  lv_obj_set_size(gc.alertPill, LV_SIZE_CONTENT, 20);
  lv_obj_set_style_pad_hor(gc.alertPill, 7, 0); lv_obj_set_style_pad_ver(gc.alertPill, 0, 0);
  lv_obj_set_style_border_width(gc.alertPill, 1, 0); lv_obj_set_style_radius(gc.alertPill, 6, 0);
  lv_obj_set_style_bg_opa(gc.alertPill, LV_OPA_COVER, 0);
  lv_obj_clear_flag(gc.alertPill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_align(gc.alertPill, LV_ALIGN_BOTTOM_RIGHT, -8, -8);
  gc.alertLbl = lv_label_create(gc.alertPill);
  lv_label_set_text(gc.alertLbl, "NONE"); lv_obj_set_style_text_font(gc.alertLbl, FONT_SM, 0);
  lv_obj_center(gc.alertLbl);
  applyCardTheme(idx, STATUS_NONE);
}
void updateGaugeCard(int idx, float value, float warnThresh, float critThresh) {
  GaugeCard& gc = ui.cards[idx];
  if (!isfinite(value)) {
    applyCardTheme(idx, STATUS_NONE);
    if (strcmp(gc.lastText, "--.-") != 0) {
      strcpy(gc.lastText, "--.-"); lv_label_set_text(gc.valLbl, "--.-");
      lv_obj_align_to(gc.valLbl, gc.arc, LV_ALIGN_CENTER, 0, -4);
    }
    setArcAnimated(gc.arc, gc.minRange); return;
  }
  int lvl = (value >= critThresh) ? STATUS_CRITICAL : ((value >= warnThresh) ? STATUS_WARNING : STATUS_NORMAL);
  applyCardTheme(idx, lvl);
  char buf[16]; snprintf(buf, sizeof(buf), "%.1f", value);
  if (strcmp(gc.lastText, buf) != 0) {
    strcpy(gc.lastText, buf); lv_label_set_text(gc.valLbl, buf);
    lv_obj_align_to(gc.valLbl, gc.arc, LV_ALIGN_CENTER, 0, -4);
  }
  setArcAnimated(gc.arc, constrain((int32_t)roundf(value), gc.minRange, gc.maxRange));
}
void applyFpsMetricLayout() {
  bool showGraph = (fpsMetricMask & FM_GRAPH) != 0;
  if (showGraph) {
    lv_obj_clear_flag(ui.fpsGraphWrap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(ui.fpsGrid, 276, 188);
  } else {
    lv_obj_add_flag(ui.fpsGraphWrap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(ui.fpsGrid, 434, 188);
  }
  for (int i = 0; i < FPS_TILE_COUNT; i++) {
    if (fpsMetricMask & (1UL << i)) lv_obj_clear_flag(ui.fpsTiles[i], LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ui.fpsTiles[i], LV_OBJ_FLAG_HIDDEN);
  }
}
void updateHeaderTabsVisual() {
  lv_color_t activeBg = themeVal(), activeFg = autoContrastText(accentRgb);
  lv_color_t idleBg = subBgColor(), idleFg = COL_MUTED;
  bool liveSel = (activeTab == TAB_LIVE);
  lv_obj_set_style_bg_color(ui.btnTabLive, liveSel ? activeBg : idleBg, 0);
  lv_obj_set_style_border_color(ui.btnTabLive, liveSel ? activeBg : COL_BORDER_BASE, 0);
  lv_obj_set_style_text_color(ui.liveIconLbl, liveSel ? activeFg : idleFg, 0);
  bool chartSel = (activeTab == TAB_CHART);
  lv_obj_set_style_bg_color(ui.btnTabChart, chartSel ? activeBg : idleBg, 0);
  lv_obj_set_style_border_color(ui.btnTabChart, chartSel ? activeBg : COL_BORDER_BASE, 0);
  lv_color_t cCol = chartSel ? activeFg : idleFg;
  for (int i = 0; i < 3; i++) lv_obj_set_style_bg_color(ui.chartBars[i], cCol, 0);
  bool fpsSel = (activeTab == TAB_FPS);
  lv_color_t pBg = fpsSel ? activeBg : idleBg, pFg = fpsSel ? activeFg : idleFg;
  lv_obj_set_style_bg_color(ui.btnTabFps, pBg, 0);
  lv_obj_set_style_border_color(ui.btnTabFps, fpsSel ? activeBg : COL_BORDER_BASE, 0);
  for (int i = 0; i < 3; i++) lv_obj_set_style_bg_color(ui.padParts[i], pFg, 0);
  for (int i = 3; i < 6; i++) lv_obj_set_style_bg_color(ui.padParts[i], pBg, 0);
}
void switchTab(uint8_t tab) {
  activeTab = tab;
  if (tab == TAB_LIVE)  lv_obj_clear_flag(ui.pageLive, LV_OBJ_FLAG_HIDDEN);  else lv_obj_add_flag(ui.pageLive, LV_OBJ_FLAG_HIDDEN);
  if (tab == TAB_CHART) lv_obj_clear_flag(ui.pageChart, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(ui.pageChart, LV_OBJ_FLAG_HIDDEN);
  if (tab == TAB_FPS)   lv_obj_clear_flag(ui.pageFps, LV_OBJ_FLAG_HIDDEN);   else lv_obj_add_flag(ui.pageFps, LV_OBJ_FLAG_HIDDEN);
  updateHeaderTabsVisual();
}
const uint32_t* getActivePresetArray() {
  return (colorEditTarget == 1) ? MAIN_BG_PRESETS : ((colorEditTarget == 2) ? SUB_BG_PRESETS : ACCENT_PRESETS);
}
uint32_t getActiveEditedRgb() {
  return (colorEditTarget == 1) ? mainBgRgb : ((colorEditTarget == 2) ? subBgRgb : accentRgb);
}
void setActiveEditedRgb(uint32_t rgb) {
  if (colorEditTarget == 1) mainBgRgb = rgb;
  else if (colorEditTarget == 2) subBgRgb = rgb;
  else accentRgb = rgb;
}
void updateColorPresetsUI() {
  if (!ui.brightModal || !ui.brightDlg) return;
  const uint32_t* presets = getActivePresetArray();
  uint32_t cur = getActiveEditedRgb();
  int matched = -1;
  for (uint8_t i = 0; i < PRESET_COUNT; i++) {
    lv_obj_set_style_bg_color(ui.swatchBtns[i], lv_color_hex(presets[i]), 0);
    bool m = (presets[i] == cur);
    if (m && matched < 0) matched = i;
    lv_obj_set_style_border_color(ui.swatchBtns[i], m ? COL_TEXT : COL_BORDER_BASE, 0);
    lv_obj_set_style_border_width(ui.swatchBtns[i], m ? 2 : 1, 0);
  }
  if (ui.swatchCheck) {
    if (matched >= 0) {
      lv_obj_set_style_text_color(ui.swatchCheck, autoContrastText(presets[matched]), 0);
      lv_obj_align_to(ui.swatchCheck, ui.swatchBtns[matched], LV_ALIGN_CENTER, 0, 0);
      lv_obj_move_foreground(ui.swatchCheck);
      lv_obj_clear_flag(ui.swatchCheck, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(ui.swatchCheck, LV_OBJ_FLAG_HIDDEN);
    }
  }
}
void syncRgbControlsToTarget() {
  if (!ui.brightModal) return;
  uint32_t rgb = getActiveEditedRgb();
  uint8_t vals[3] = { rgbR(rgb), rgbG(rgb), rgbB(rgb) };
  char buf[10];
  for (int i = 0; i < 3; i++) {
    lv_slider_set_value(ui.rgbSliders[i], vals[i], LV_ANIM_OFF);
    snprintf(buf, sizeof(buf), "%u", vals[i]);
    lv_label_set_text(ui.rgbValLbls[i], buf);
  }
}
void applyThemePreviewToModal() {
  if (!ui.brightModal) return;
  lv_color_t bg = themeBg(), brd = themeBorder(), val = themeVal(), mainBg = mainBgColor();
  uint32_t edited = getActiveEditedRgb();
  lv_color_t edCol = lv_color_hex(edited);
  lv_style_set_bg_color(&styleSliderMain, mainBg);
  lv_style_set_bg_color(&styleSliderInd, val);
  lv_style_set_border_color(&styleSliderKnob, val);
  lv_obj_report_style_change(&styleSliderMain);
  lv_obj_report_style_change(&styleSliderInd);
  lv_obj_report_style_change(&styleSliderKnob);
  lv_obj_set_style_bg_color(ui.brightDlg, subBgColor(), 0);
  lv_obj_set_style_border_color(ui.brightDlg, brd, 0);
  lv_obj_set_style_text_color(ui.brightValLbl, val, 0);
  lv_obj_set_style_bg_color(ui.colorPreview, edCol, 0);
  char hbuf[10]; snprintf(hbuf, sizeof(hbuf), "#%06lX", (unsigned long)edited);
  lv_label_set_text(ui.previewHexLbl, hbuf);
  lv_obj_set_style_text_color(ui.previewHexLbl, autoContrastText(edited), 0);
  lv_obj_set_style_bg_color(ui.btnBrightDone, bg, 0);
  lv_obj_set_style_border_color(ui.btnBrightDone, brd, 0);
  lv_obj_set_style_text_color(ui.lblBrightDone, val, 0);
  lv_obj_set_style_bg_color(ui.btnThemeReset, mainBg, 0);
  lv_color_t tFg = autoContrastText(accentRgb);
  for (int i = 0; i < 3; i++) {
    bool sel = (colorEditTarget == i);
    lv_obj_set_style_bg_color(ui.targetBtns[i], sel ? val : mainBg, 0);
    lv_obj_set_style_border_color(ui.targetBtns[i], sel ? val : COL_BORDER_BASE, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(ui.targetBtns[i], 0), sel ? tFg : COL_MUTED, 0);
  }
  updateColorPresetsUI();
}
void applyThemeToUI() {
  lv_color_t bg = themeBg(), brd = themeBorder(), val = themeVal(), mainBg = mainBgColor(), subBg = subBgColor();
  lv_obj_set_style_bg_color(lv_scr_act(), mainBg, 0);
  lv_obj_set_style_bg_color(ui.header, mainBg, 0);
  if (ui.pageSplash) lv_obj_set_style_bg_color(ui.pageSplash, mainBg, 0);
  lv_obj_set_style_bg_color(ui.chart, mainBg, 0);
  lv_obj_set_style_bg_color(ui.fpsChart, mainBg, 0);
  lv_obj_set_style_bg_color(ui.chartCard, subBg, 0);
  lv_obj_set_style_bg_color(ui.fpsCard, subBg, 0);
  lv_obj_set_style_bg_color(ui.fpsIconBox, subBg, 0);
  lv_obj_set_style_bg_color(ui.batBody, subBg, 0);
  lv_obj_set_style_bg_color(ui.btnSleep, subBg, 0);
  lv_obj_set_style_bg_color(ui.moonCut, subBg, 0);
  if (ui.bootBar) lv_obj_set_style_bg_color(ui.bootBar, subBg, LV_PART_MAIN);
  lv_style_set_bg_color(&styleFpsTile, mainBg);
  lv_style_set_bg_color(&styleFilterOff, mainBg);
  lv_style_set_bg_color(&styleFilterOn, bg);
  lv_style_set_border_color(&styleFilterOn, brd);
  lv_style_set_text_color(&styleFilterOn, val);
  lv_style_set_bg_color(&styleModalDlg, subBg);
  lv_style_set_border_color(&styleModalDlg, brd);
  lv_obj_report_style_change(&styleFpsTile);
  lv_obj_report_style_change(&styleFilterOff);
  lv_obj_report_style_change(&styleFilterOn);
  lv_obj_report_style_change(&styleModalDlg);
  lv_obj_set_style_bg_color(ui.iconBox, bg, 0);
  lv_obj_set_style_bg_color(ui.iconBox, brd, LV_STATE_PRESSED);
  lv_obj_set_style_border_color(ui.iconBox, brd, 0);
  for (int i = 0; i < 5; i++) if (ui.iconParts[i]) lv_obj_set_style_border_color(ui.iconParts[i], val, 0);
  updateHeaderTabsVisual();
  updateWifiVisual(curWifiLevel, true);
  if (powerFeedbackUntil == 0) setPowerBtnVisual(CMD_IDLE);
  if (!lcdSending && lcdFeedbackUntil == 0) setLcdBtnVisual(CMD_IDLE, uiLcdKnown, uiLcdEnabled);
  updateBellBadgeUI(uiSnap.rxErrUnread + uiSnap.monErrUnread);
  if (lastConnState == 2) {
    lv_obj_set_style_bg_color(ui.statusDot, val, 0);
    lv_obj_set_style_text_color(ui.statusLbl, val, 0);
  }
  if (lastBatPctShown >= 0) renderBatteryVisual(lastBatPctShown, lastBatChgShown == 1);
  for (int i = 0; i < 4; i++) {
    int prev = ui.cards[i].currentStatus;
    if (prev == STATUS_NORMAL || prev == STATUS_NONE) {
      ui.cards[i].currentStatus = STATUS_INIT;
      applyCardTheme(i, prev);
    }
  }
  lv_obj_set_style_bg_color(ui.fpsBtnFilter, bg, 0);
  lv_obj_set_style_border_color(ui.fpsBtnFilter, brd, 0);
  lv_obj_set_style_text_color(lv_obj_get_child(ui.fpsBtnFilter, 0), val, 0);
  lv_chart_set_series_color(ui.fpsChart, ui.serFps, val);
  applyThemePreviewToModal();
  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  Serial.printf("[THEME] heap=%u lv_free=%u lv_used=%u%%\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)mon.free_size, (unsigned)mon.used_pct);
}
void saveThemeToPrefs() {
  if (prefsMutex && xSemaphoreTake(prefsMutex, portMAX_DELAY) != pdTRUE) return;
  prefs.putUChar("bright", currentBrightness);
  prefs.putULong("accentRgb", accentRgb);
  prefs.putULong("mainBgRgb", mainBgRgb);
  prefs.putULong("subBgRgb", subBgRgb);
  if (prefsMutex) xSemaphoreGive(prefsMutex);
}
void onTabClick(lv_event_t* e) {
  uint8_t tab = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (tab <= TAB_FPS) {
    if (activeTab == tab) return;
    switchTab(tab);
    if (!prefsMutex || xSemaphoreTake(prefsMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      prefs.putUChar("activeTab", (uint8_t)activeTab);
      if (prefsMutex) xSemaphoreGive(prefsMutex);
    }
    if (tab == TAB_FPS) lastFpsSeq = 0;
  }
}
void onSleepBtnClick(lv_event_t* e) {
  if (!screenAsleep) {
    autoAsleep = false;
    sleepScreen();
  }
}
void onPowerCancelClick(lv_event_t* e) {
  if (!ui.powerModal) return;
  lv_obj_del_async(ui.powerModal);
  ui.powerModal = nullptr; ui.btnPowerConfirm = nullptr;
  lastRenderedSeq = 0; lastFpsSeq = 0; lastClockSec = -1;
}
void onPowerConfirmClick(lv_event_t* e) {
  if (!ui.powerModal) return;
  lv_obj_del_async(ui.powerModal);
  ui.powerModal = nullptr; ui.btnPowerConfirm = nullptr;
  lastRenderedSeq = 0; lastFpsSeq = 0; lastClockSec = -1;
  powerSending = true;
  setPowerBtnVisual(CMD_SENDING); powerFeedbackUntil = 0;
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    sharedData.lastLocalPowerCmdMs = millis();
    sharedData.localPowerSuppressActive = true;
    sharedData.powerCmdRequested = true;
    xSemaphoreGive(dataMutex);
  }
}
void onPowerBtnClick(lv_event_t* e) {
  if (ui.powerModal || powerSending || powerFeedbackUntil != 0) return;
  ui.powerModal = lv_obj_create(lv_scr_act());
  if (!ui.powerModal) return;
  lv_obj_set_pos(ui.powerModal, 0, 0); lv_obj_set_size(ui.powerModal, 480, 320);
  lv_obj_add_style(ui.powerModal, &styleModalOverlay, 0); lv_obj_clear_flag(ui.powerModal, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* dlg = lv_obj_create(ui.powerModal);
  if (!dlg) { lv_obj_del_async(ui.powerModal); ui.powerModal = nullptr; return; }
  lv_obj_set_size(dlg, 300, 152); lv_obj_center(dlg);
  lv_obj_add_style(dlg, &styleModalDlg, 0);
  lv_obj_set_style_bg_color(dlg, subBgColor(), 0); lv_obj_set_style_border_color(dlg, themeBorder(), 0);
  lv_obj_clear_flag(dlg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* t = lv_label_create(dlg);
  lv_label_set_text(t, LV_SYMBOL_POWER "  PC POWER CONTROL");
  lv_obj_set_style_text_font(t, FONT_TITLE, 0); lv_obj_set_style_text_color(t, COL_TEXT, 0);
  lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 18);
  lv_obj_t* m = lv_label_create(dlg);
  lv_label_set_text(m, "Trigger POWER BUTTON?");
  lv_obj_set_style_text_font(m, FONT_SM, 0); lv_obj_set_style_text_color(m, COL_MUTED, 0);
  lv_obj_align(m, LV_ALIGN_TOP_MID, 0, 50);
  lv_obj_t* btnC = lv_btn_create(dlg);
  lv_obj_set_pos(btnC, 20, 88); lv_obj_set_size(btnC, 120, 44);
  lv_obj_add_style(btnC, &styleModalBtn, 0);
  lv_obj_set_style_bg_color(btnC, mainBgColor(), 0); lv_obj_set_style_border_color(btnC, COL_BORDER_BASE, 0);
  lv_obj_add_event_cb(btnC, onPowerCancelClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lC = lv_label_create(btnC); lv_label_set_text(lC, "CANCEL");
  lv_obj_set_style_text_font(lC, FONT_CARD, 0); lv_obj_set_style_text_color(lC, COL_MUTED, 0); lv_obj_center(lC);
  ui.btnPowerConfirm = lv_btn_create(dlg);
  lv_obj_set_pos(ui.btnPowerConfirm, 160, 88); lv_obj_set_size(ui.btnPowerConfirm, 120, 44);
  lv_obj_add_style(ui.btnPowerConfirm, &styleModalBtn, 0);
  lv_obj_set_style_bg_color(ui.btnPowerConfirm, themeBg(), 0); lv_obj_set_style_border_color(ui.btnPowerConfirm, themeBorder(), 0);
  lv_obj_add_event_cb(ui.btnPowerConfirm, onPowerConfirmClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lP = lv_label_create(ui.btnPowerConfirm); lv_label_set_text(lP, "PRESS");
  lv_obj_set_style_text_font(lP, FONT_CARD, 0); lv_obj_set_style_text_color(lP, themeVal(), 0); lv_obj_center(lP);
}
void onLcdBtnClick(lv_event_t* e) {
  if (lcdSending) return;
  bool target = !uiLcdEnabled; lcdSending = true; lcdFeedbackUntil = 0;
  setLcdBtnVisual(CMD_SENDING, uiLcdKnown, uiLcdEnabled);
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) { sharedData.lcdCmdTarget = target; sharedData.lcdCmdRequested = true; xSemaphoreGive(dataMutex); }
}
void formatAgoShort(uint32_t sec, char* out, size_t len) {
  if (sec < 60) snprintf(out, len, "%lus ago", (unsigned long)sec);
  else if (sec < 3600) snprintf(out, len, "%lum ago", (unsigned long)(sec / 60));
  else snprintf(out, len, "%luh ago", (unsigned long)(sec / 3600));
}
void populateAlertModalList() {
  if (!ui.alertList) return;
  lv_obj_clean(ui.alertList);
  uint8_t total = uiSnap.rxEventCount + uiSnap.monEventCount;
  if (total == 0) {
    lv_obj_t* ok = lv_label_create(ui.alertList);
    if (!ok) return;
    lv_label_set_text(ok, LV_SYMBOL_OK "  All Clear. No system alerts logged.");
    lv_obj_set_style_text_font(ok, FONT_CARD, 0);
    lv_obj_set_style_text_color(ok, themeVal(), 0);
    return;
  }
  uint32_t nowSec = (uint32_t)getUptimeSeconds();
  auto addRow = [&](uint8_t c, uint8_t n, uint32_t agoSec, const char* meta) -> bool {
    lv_obj_t* row = lv_obj_create(ui.alertList);
    if (!row) return false;
    lv_obj_set_size(row, 404, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(row, mainBgColor(), 0);
    lv_obj_set_style_border_color(row, COL_BORDER_BASE, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_set_style_pad_all(row, 8, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(row, 3, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    char agoBuf[16];
    formatAgoShort(agoSec, agoBuf, sizeof(agoBuf));
    char tbuf[76];
    if (n > 1) snprintf(tbuf, sizeof(tbuf), "%s (x%u) - %s", getErrTitle(c), (unsigned)n, agoBuf);
    else       snprintf(tbuf, sizeof(tbuf), "%s - %s", getErrTitle(c), agoBuf);
    uint8_t sev = getErrSeverity(c);
    lv_color_t titleCol = (sev == 0) ? lv_color_hex(0x60A5FA) : ((sev == 2) ? COL_CRIT_VAL : COL_WARN_VAL);
    lv_obj_t* l1 = lv_label_create(row);
    if (l1) {
      lv_label_set_text(l1, tbuf);
      lv_obj_set_style_text_font(l1, FONT_CARD, 0);
      lv_obj_set_style_text_color(l1, titleCol, 0);
    }
    lv_obj_t* lDesc = lv_label_create(row);
    if (lDesc) {
      lv_label_set_text(lDesc, getErrDesc(c));
      lv_obj_set_style_text_font(lDesc, FONT_SM, 0);
      lv_obj_set_style_text_color(lDesc, COL_MUTED, 0);
    }
    if (meta && meta[0] != '\0') {
      char mbuf[52];
      snprintf(mbuf, sizeof(mbuf), "Device: %s", meta);
      lv_obj_t* lDev = lv_label_create(row);
      if (lDev) {
        lv_label_set_text(lDev, mbuf);
        lv_obj_set_style_text_font(lDev, FONT_SM, 0);
        lv_obj_set_style_text_color(lDev, lv_color_hex(0x60A5FA), 0);
      }
    }
    lv_obj_t* lFix = lv_label_create(row);
    if (lFix) {
      lv_label_set_text(lFix, getErrFix(c));
      lv_obj_set_style_text_font(lFix, FONT_SM, 0);
      lv_obj_set_style_text_color(lFix, themeVal(), 0);
    }
    return true;
  };
  for (uint8_t i = 0; i < uiSnap.monEventCount; i++) {
    uint32_t ago = (nowSec >= uiSnap.monEvents[i].agoSec) ? (nowSec - uiSnap.monEvents[i].agoSec) : 0;
    if (!addRow(uiSnap.monEvents[i].code, uiSnap.monEvents[i].count, ago, uiSnap.monEvents[i].meta)) return;
  }
  for (uint8_t i = 0; i < uiSnap.rxEventCount; i++) {
    if (!addRow(uiSnap.rxEvents[i].code, uiSnap.rxEvents[i].count, uiSnap.rxEvents[i].agoSec, uiSnap.rxEvents[i].meta)) return;
  }
}
void onAlertCloseClick(lv_event_t* e) {
  lv_obj_t* target = lv_event_get_target(e);
  if (ui.alertModal && (target == ui.alertModal || target == ui.btnAlertClose)) {
    lv_obj_del_async(ui.alertModal);
    ui.alertModal = nullptr; ui.alertList = nullptr;
    ui.btnAlertRefresh = nullptr; ui.btnAlertClear = nullptr; ui.btnAlertClose = nullptr;
    lastRenderedSeq = 0; lastFpsSeq = 0; lastClockSec = -1;
  }
}
void onAlertRefreshClick(lv_event_t* e) {
  if (xSemaphoreTake(dataMutex, pdMS_TO_TICKS(15)) == pdTRUE) {
    sharedData.fetchEventsRequested = true;
    xSemaphoreGive(dataMutex);
  }
}
void onAlertClearClick(lv_event_t* e) {
  if (!ui.alertModal) return;
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    sharedData.monErrUnread = 0;
    sharedData.rxErrUnread = 0;
    sharedData.monEventCount = 0;
    sharedData.rxEventCount = 0;
    sharedData.uiAlertSeq++;
    sharedData.clearEventsRequested = true;
    uiSnap = sharedData;
    xSemaphoreGive(dataMutex);
  }
  updateBellBadgeUI(0);
  lv_obj_del_async(ui.alertModal);
  ui.alertModal = nullptr; ui.alertList = nullptr;
  ui.btnAlertRefresh = nullptr; ui.btnAlertClear = nullptr; ui.btnAlertClose = nullptr;
  lastRenderedSeq = 0; lastFpsSeq = 0; lastClockSec = -1;
}
void onBellBtnClick(lv_event_t* e) {
  if (ui.alertModal) return;
  if (xSemaphoreTake(dataMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
    sharedData.fetchEventsRequested = true;
    uiSnap = sharedData;
    xSemaphoreGive(dataMutex);
  }
  ui.alertModal = lv_obj_create(lv_scr_act());
  if (!ui.alertModal) return;
  lv_obj_set_pos(ui.alertModal, 0, 0); lv_obj_set_size(ui.alertModal, 480, 320);
  lv_obj_add_style(ui.alertModal, &styleModalOverlay, 0);
  lv_obj_clear_flag(ui.alertModal, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(ui.alertModal, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(ui.alertModal, onAlertCloseClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* dlg = lv_obj_create(ui.alertModal);
  if (!dlg) { lv_obj_del_async(ui.alertModal); ui.alertModal = nullptr; return; }
  lv_obj_set_size(dlg, 444, 270); lv_obj_center(dlg);
  lv_obj_add_style(dlg, &styleModalDlg, 0);
  lv_obj_set_style_bg_color(dlg, subBgColor(), 0);
  lv_obj_set_style_border_color(dlg, themeBorder(), 0);
  lv_obj_clear_flag(dlg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* title = lv_label_create(dlg);
  lv_label_set_text(title, LV_SYMBOL_WARNING "  SYSTEM ALERTS & FIX GUIDE");
  lv_obj_set_style_text_font(title, FONT_TITLE, 0);
  lv_obj_set_style_text_color(title, COL_TEXT, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);
  ui.alertList = lv_obj_create(dlg);
  lv_obj_set_pos(ui.alertList, 12, 36); lv_obj_set_size(ui.alertList, 420, 180);
  lv_obj_set_style_bg_opa(ui.alertList, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(ui.alertList, 0, 0);
  lv_obj_set_style_pad_all(ui.alertList, 0, 0);
  lv_obj_set_flex_flow(ui.alertList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(ui.alertList, 6, 0);
  lv_obj_add_flag(ui.alertList, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(ui.alertList, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(ui.alertList, LV_SCROLLBAR_MODE_AUTO);
  populateAlertModalList();
  ui.btnAlertRefresh = lv_btn_create(dlg);
  lv_obj_set_pos(ui.btnAlertRefresh, 32, 224); lv_obj_set_size(ui.btnAlertRefresh, 114, 34);
  lv_obj_add_style(ui.btnAlertRefresh, &styleModalBtn, 0);
  lv_obj_set_style_bg_color(ui.btnAlertRefresh, mainBgColor(), 0);
  lv_obj_set_style_border_color(ui.btnAlertRefresh, COL_BORDER_BASE, 0);
  lv_obj_add_event_cb(ui.btnAlertRefresh, onAlertRefreshClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lRef = lv_label_create(ui.btnAlertRefresh);
  lv_label_set_text(lRef, LV_SYMBOL_REFRESH " SYNC"); lv_obj_set_style_text_font(lRef, FONT_SM, 0);
  lv_obj_set_style_text_color(lRef, COL_TEXT, 0); lv_obj_center(lRef);
  ui.btnAlertClear = lv_btn_create(dlg);
  lv_obj_set_pos(ui.btnAlertClear, 165, 224); lv_obj_set_size(ui.btnAlertClear, 114, 34);
  lv_obj_add_style(ui.btnAlertClear, &styleModalBtn, 0);
  lv_obj_set_style_bg_color(ui.btnAlertClear, mainBgColor(), 0);
  lv_obj_set_style_border_color(ui.btnAlertClear, COL_BORDER_BASE, 0);
  lv_obj_add_event_cb(ui.btnAlertClear, onAlertClearClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lClr = lv_label_create(ui.btnAlertClear);
  lv_label_set_text(lClr, "CLEAR ALL"); lv_obj_set_style_text_font(lClr, FONT_SM, 0);
  lv_obj_set_style_text_color(lClr, COL_MUTED, 0); lv_obj_center(lClr);
  ui.btnAlertClose = lv_btn_create(dlg);
  lv_obj_set_pos(ui.btnAlertClose, 298, 224); lv_obj_set_size(ui.btnAlertClose, 114, 34);
  lv_obj_add_style(ui.btnAlertClose, &styleModalBtn, 0);
  lv_obj_set_style_bg_color(ui.btnAlertClose, themeBg(), 0);
  lv_obj_set_style_border_color(ui.btnAlertClose, themeBorder(), 0);
  lv_obj_add_event_cb(ui.btnAlertClose, onAlertCloseClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lCls = lv_label_create(ui.btnAlertClose);
  lv_label_set_text(lCls, "CLOSE"); lv_obj_set_style_text_font(lCls, FONT_CARD, 0);
  lv_obj_set_style_text_color(lCls, themeVal(), 0); lv_obj_center(lCls);
}
void updateBrightnessLabel(uint8_t pct) {
  if (!ui.brightValLbl) return;
  char buf[8]; snprintf(buf, sizeof(buf), "%u%%", pct); lv_label_set_text(ui.brightValLbl, buf);
}
void onBrightSliderChanged(lv_event_t* e) {
  autoDimmed = false;
  uint8_t val = (uint8_t)lv_slider_get_value(ui.brightSlider);
  applyBacklightPwm(val); updateBrightnessLabel(val);
}
void onBrightSliderReleased(lv_event_t* e) {
  if (!prefsMutex || xSemaphoreTake(prefsMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    prefs.putUChar("bright", currentBrightness);
    if (prefsMutex) xSemaphoreGive(prefsMutex);
  }
}
void onColorTargetClick(lv_event_t* e) {
  uint8_t idx = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (idx > 2) return;
  colorEditTarget = idx;
  syncRgbControlsToTarget();
  applyThemePreviewToModal();
}
void onRgbSliderChanged(lv_event_t* e) {
  if (!ui.brightModal) return;
  uint8_t r = (uint8_t)constrain((int)lv_slider_get_value(ui.rgbSliders[0]), 0, 255);
  uint8_t g = (uint8_t)constrain((int)lv_slider_get_value(ui.rgbSliders[1]), 0, 255);
  uint8_t b = (uint8_t)constrain((int)lv_slider_get_value(ui.rgbSliders[2]), 0, 255);
  setActiveEditedRgb(packRgb(r, g, b));
  char buf[6];
  uint8_t v[3] = { r, g, b };
  for (int i = 0; i < 3; i++) {
    snprintf(buf, sizeof(buf), "%u", v[i]);
    lv_label_set_text(ui.rgbValLbls[i], buf);
  }
  applyThemePreviewToModal();
}
void onRgbSliderReleased(lv_event_t* e) {
  applyThemeToUI();
}
void onPresetClick(lv_event_t* e) {
  uint8_t idx = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (idx >= PRESET_COUNT) return;
  setActiveEditedRgb(getActivePresetArray()[idx]);
  syncRgbControlsToTarget();
  applyThemeToUI();
}
void onThemeResetClick(lv_event_t* e) {
  accentRgb = 0x45EB81; mainBgRgb = 0x060A13; subBgRgb = 0x151F30;
  syncRgbControlsToTarget();
  applyThemeToUI();
  saveThemeToPrefs();
}
void onBrightCloseClick(lv_event_t* e) {
  lv_obj_t* target = lv_event_get_target(e);
  if (ui.brightModal && (target == ui.brightModal || target == ui.btnBrightDone)) {
    applyThemeToUI(); saveThemeToPrefs();
    lv_obj_del_async(ui.brightModal);
    ui.brightModal = nullptr; ui.brightDlg = nullptr; ui.brightSlider = nullptr; ui.brightValLbl = nullptr;
    ui.colorPreview = nullptr; ui.previewHexLbl = nullptr;
    ui.btnThemeReset = nullptr; ui.btnBrightDone = nullptr; ui.lblBrightDone = nullptr; ui.swatchCheck = nullptr;
    for (int i = 0; i < 3; i++) { ui.targetBtns[i] = nullptr; ui.rgbSliders[i] = nullptr; ui.rgbValLbls[i] = nullptr; }
    for (int i = 0; i < PRESET_COUNT; i++) ui.swatchBtns[i] = nullptr;
    lastRenderedSeq = 0; lastFpsSeq = 0; lastClockSec = -1;
  }
}
void onIconClick(lv_event_t* e) {
  if (ui.brightModal) return;
  ui.brightModal = lv_obj_create(lv_scr_act());
  if (!ui.brightModal) return;
  lv_obj_set_pos(ui.brightModal, 0, 0); lv_obj_set_size(ui.brightModal, 480, 320);
  lv_obj_add_style(ui.brightModal, &styleModalOverlay, 0);
  lv_obj_clear_flag(ui.brightModal, LV_OBJ_FLAG_SCROLLABLE); lv_obj_add_flag(ui.brightModal, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(ui.brightModal, onBrightCloseClick, LV_EVENT_CLICKED, NULL);
  ui.brightDlg = lv_obj_create(ui.brightModal);
  if (!ui.brightDlg) { lv_obj_del_async(ui.brightModal); ui.brightModal = nullptr; return; }
  lv_obj_set_size(ui.brightDlg, 376, 270); lv_obj_center(ui.brightDlg);
  lv_obj_add_style(ui.brightDlg, &styleModalDlg, 0); lv_obj_clear_flag(ui.brightDlg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* bTitle = lv_label_create(ui.brightDlg);
  lv_label_set_text(bTitle, LV_SYMBOL_SETTINGS "  DISPLAY & THEME");
  lv_obj_set_style_text_font(bTitle, FONT_TITLE, 0); lv_obj_set_style_text_color(bTitle, COL_TEXT, 0);
  lv_obj_align(bTitle, LV_ALIGN_TOP_MID, 0, 8);
  lv_obj_t* bLbl = lv_label_create(ui.brightDlg);
  lv_label_set_text(bLbl, "Brightness"); lv_obj_set_style_text_font(bLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(bLbl, COL_MUTED, 0); lv_obj_set_pos(bLbl, 20, 30);
  ui.brightValLbl = lv_label_create(ui.brightDlg);
  lv_obj_set_style_text_font(ui.brightValLbl, FONT_CARD, 0);
  lv_obj_align(ui.brightValLbl, LV_ALIGN_TOP_RIGHT, -20, 28);
  updateBrightnessLabel(currentBrightness);
  ui.brightSlider = lv_slider_create(ui.brightDlg);
  lv_obj_set_size(ui.brightSlider, 336, 12); lv_obj_align(ui.brightSlider, LV_ALIGN_TOP_MID, 0, 48);
  lv_slider_set_range(ui.brightSlider, 5, 100); lv_slider_set_value(ui.brightSlider, currentBrightness, LV_ANIM_OFF);
  lv_obj_set_ext_click_area(ui.brightSlider, 10);
  lv_obj_add_style(ui.brightSlider, &styleSliderMain, LV_PART_MAIN);
  lv_obj_add_style(ui.brightSlider, &styleSliderInd, LV_PART_INDICATOR);
  lv_obj_add_style(ui.brightSlider, &styleSliderKnob, LV_PART_KNOB);
  lv_obj_add_event_cb(ui.brightSlider, onBrightSliderChanged, LV_EVENT_VALUE_CHANGED, NULL);
  lv_obj_add_event_cb(ui.brightSlider, onBrightSliderReleased, LV_EVENT_RELEASED, NULL);
  const char* tNames[3] = { "Accent", "Main", "Sub" };
  for (int i = 0; i < 3; i++) {
    ui.targetBtns[i] = lv_btn_create(ui.brightDlg);
    lv_obj_set_pos(ui.targetBtns[i], 20 + i * 88, 70); lv_obj_set_size(ui.targetBtns[i], 82, 26);
    lv_obj_add_style(ui.targetBtns[i], &styleModalBtn, 0);
    lv_obj_set_style_radius(ui.targetBtns[i], 6, 0); lv_obj_set_style_pad_all(ui.targetBtns[i], 0, 0);
    lv_obj_add_event_cb(ui.targetBtns[i], onColorTargetClick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_t* tl = lv_label_create(ui.targetBtns[i]);
    lv_label_set_text(tl, tNames[i]); lv_obj_set_style_text_font(tl, FONT_SM, 0); lv_obj_center(tl);
  }
  ui.colorPreview = lv_obj_create(ui.brightDlg);
  lv_obj_set_pos(ui.colorPreview, 286, 70); lv_obj_set_size(ui.colorPreview, 70, 26);
  lv_obj_set_style_border_color(ui.colorPreview, COL_TEXT, 0); lv_obj_set_style_border_width(ui.colorPreview, 1, 0);
  lv_obj_set_style_radius(ui.colorPreview, 6, 0); lv_obj_set_style_pad_all(ui.colorPreview, 0, 0);
  lv_obj_clear_flag(ui.colorPreview, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.previewHexLbl = lv_label_create(ui.colorPreview);
  lv_obj_set_style_text_font(ui.previewHexLbl, FONT_SM, 0); lv_obj_center(ui.previewHexLbl);
  const char* chLbls[3] = { "R", "G", "B" };
  const lv_color_t chCols[3] = { lv_color_hex(0xEF4444), lv_color_hex(0x22C55E), lv_color_hex(0x3B82F6) };
  for (int i = 0; i < 3; i++) {
    int y = 106 + i * 24;
    lv_obj_t* cl = lv_label_create(ui.brightDlg);
    lv_label_set_text(cl, chLbls[i]); lv_obj_set_style_text_font(cl, FONT_SM, 0);
    lv_obj_set_style_text_color(cl, chCols[i], 0); lv_obj_set_pos(cl, 20, y - 1);
    ui.rgbSliders[i] = lv_slider_create(ui.brightDlg);
    lv_obj_set_pos(ui.rgbSliders[i], 38, y); lv_obj_set_size(ui.rgbSliders[i], 282, 12);
    lv_slider_set_range(ui.rgbSliders[i], 0, 255); lv_obj_set_ext_click_area(ui.rgbSliders[i], 8);
    lv_obj_add_style(ui.rgbSliders[i], &styleSliderMain, LV_PART_MAIN);
    lv_obj_add_style(ui.rgbSliders[i], &styleSliderInd, LV_PART_INDICATOR);
    lv_obj_add_style(ui.rgbSliders[i], &styleSliderKnob, LV_PART_KNOB);
    lv_obj_set_style_bg_color(ui.rgbSliders[i], chCols[i], LV_PART_INDICATOR);
    lv_obj_set_style_border_color(ui.rgbSliders[i], chCols[i], LV_PART_KNOB);
    lv_obj_add_event_cb(ui.rgbSliders[i], onRgbSliderChanged, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ui.rgbSliders[i], onRgbSliderReleased, LV_EVENT_RELEASED, NULL);
    ui.rgbValLbls[i] = lv_label_create(ui.brightDlg);
    lv_obj_set_style_text_font(ui.rgbValLbls[i], FONT_SM, 0);
    lv_obj_set_style_text_color(ui.rgbValLbls[i], COL_TEXT, 0);
    lv_obj_align(ui.rgbValLbls[i], LV_ALIGN_TOP_RIGHT, -20, y - 1);
  }
  for (uint8_t i = 0; i < PRESET_COUNT; i++) {
    ui.swatchBtns[i] = lv_btn_create(ui.brightDlg);
    lv_obj_set_pos(ui.swatchBtns[i], 20 + i * 43, 180); lv_obj_set_size(ui.swatchBtns[i], 33, 28);
    lv_obj_add_style(ui.swatchBtns[i], &styleSwatchBtn, 0); lv_obj_set_ext_click_area(ui.swatchBtns[i], 4);
    lv_obj_add_event_cb(ui.swatchBtns[i], onPresetClick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
  }
  ui.swatchCheck = lv_label_create(ui.brightDlg);
  lv_label_set_text(ui.swatchCheck, LV_SYMBOL_OK); lv_obj_set_style_text_font(ui.swatchCheck, FONT_SM, 0);
  lv_obj_add_flag(ui.swatchCheck, LV_OBJ_FLAG_HIDDEN);
  ui.btnThemeReset = lv_btn_create(ui.brightDlg);
  lv_obj_set_pos(ui.btnThemeReset, 68, 220); lv_obj_set_size(ui.btnThemeReset, 110, 36);
  lv_obj_add_style(ui.btnThemeReset, &styleModalBtn, 0);
  lv_obj_set_style_border_color(ui.btnThemeReset, COL_BORDER_BASE, 0);
  lv_obj_add_event_cb(ui.btnThemeReset, onThemeResetClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lR = lv_label_create(ui.btnThemeReset); lv_label_set_text(lR, "RESET");
  lv_obj_set_style_text_font(lR, FONT_CARD, 0); lv_obj_set_style_text_color(lR, COL_MUTED, 0); lv_obj_center(lR);
  ui.btnBrightDone = lv_btn_create(ui.brightDlg);
  lv_obj_set_pos(ui.btnBrightDone, 198, 220); lv_obj_set_size(ui.btnBrightDone, 110, 36);
  lv_obj_add_style(ui.btnBrightDone, &styleModalBtn, 0);
  lv_obj_add_event_cb(ui.btnBrightDone, onBrightCloseClick, LV_EVENT_CLICKED, NULL);
  ui.lblBrightDone = lv_label_create(ui.btnBrightDone);
  lv_label_set_text(ui.lblBrightDone, "DONE"); lv_obj_set_style_text_font(ui.lblBrightDone, FONT_CARD, 0); lv_obj_center(ui.lblBrightDone);
  syncRgbControlsToTarget();
  applyThemePreviewToModal();
}
void onFpsSwitchGameClick(lv_event_t* e) {
  int dir = (int)(intptr_t)lv_event_get_user_data(e);
  if (xSemaphoreTake(dataMutex, portMAX_DELAY)) {
    uint8_t cnt = sharedData.gameCount;
    if (cnt > 1) {
      int curIdx = 0;
      for (uint8_t i = 0; i < cnt; i++) if (sharedData.games[i].pid == selectedFpsPid) { curIdx = i; break; }
      selectedFpsPid = sharedData.games[(curIdx + dir + cnt) % cnt].pid;
    }
    xSemaphoreGive(dataMutex);
  }
  lastFpsSeq = 0;
}
void updateFilterBtnLook(int i) {
  lv_obj_t* btn = ui.fpsFilterBtns[i]; if (!btn) return;
  bool on = (fpsMetricMask & (1UL << i)) != 0;
  lv_obj_remove_style(btn, &styleFilterOn, 0); lv_obj_remove_style(btn, &styleFilterOff, 0);
  lv_obj_add_style(btn, on ? &styleFilterOn : &styleFilterOff, 0);
  lv_obj_t* lbl = lv_obj_get_child(btn, 0);
  char buf[32];
  if (on) { snprintf(buf, sizeof(buf), LV_SYMBOL_OK " %s", FPS_METRIC_LABELS[i]); lv_label_set_text(lbl, buf); }
  else lv_label_set_text(lbl, FPS_METRIC_LABELS[i]);
}
void onFpsFilterBtnClick(lv_event_t* e) {
  uint8_t bit = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (fpsMetricMask & (1UL << bit)) {
    uint32_t next = fpsMetricMask & ~(1UL << bit);
    if (next == 0) return;
    fpsMetricMask = next;
  } else fpsMetricMask |= (1UL << bit);
  updateFilterBtnLook(bit); applyFpsMetricLayout();
}
void onFpsFilterCloseClick(lv_event_t* e) {
  lv_obj_t* target = lv_event_get_target(e);
  if (ui.fpsFilterModal && (target == ui.fpsFilterModal || target == ui.btnFpsFilterDone)) {
    if (!prefsMutex || xSemaphoreTake(prefsMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      prefs.putULong("fpsMask32", fpsMetricMask);
      if (prefsMutex) xSemaphoreGive(prefsMutex);
    }
    applyFpsMetricLayout();
    lv_obj_del_async(ui.fpsFilterModal);
    ui.fpsFilterModal = nullptr; ui.btnFpsFilterDone = nullptr;
    for (int i = 0; i < FPS_METRIC_COUNT; i++) ui.fpsFilterBtns[i] = nullptr;
    lastRenderedSeq = 0; lastFpsSeq = 0; lastClockSec = -1;
  }
}
void onFpsFilterOpenClick(lv_event_t* e) {
  if (ui.fpsFilterModal) return;
  lv_style_set_bg_color(&styleFilterOn, themeBg()); lv_style_set_border_color(&styleFilterOn, themeBorder());
  lv_style_set_text_color(&styleFilterOn, themeVal()); lv_style_set_bg_color(&styleFilterOff, mainBgColor());
  lv_style_set_bg_color(&styleModalDlg, subBgColor()); lv_style_set_border_color(&styleModalDlg, themeBorder());
  ui.fpsFilterModal = lv_obj_create(lv_scr_act());
  if (!ui.fpsFilterModal) return;
  lv_obj_set_pos(ui.fpsFilterModal, 0, 0); lv_obj_set_size(ui.fpsFilterModal, 480, 320);
  lv_obj_add_style(ui.fpsFilterModal, &styleModalOverlay, 0);
  lv_obj_clear_flag(ui.fpsFilterModal, LV_OBJ_FLAG_SCROLLABLE); lv_obj_add_flag(ui.fpsFilterModal, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(ui.fpsFilterModal, onFpsFilterCloseClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* dlg = lv_obj_create(ui.fpsFilterModal);
  if (!dlg) { lv_obj_del_async(ui.fpsFilterModal); ui.fpsFilterModal = nullptr; return; }
  lv_obj_set_size(dlg, 444, 260); lv_obj_center(dlg);
  lv_obj_add_style(dlg, &styleModalDlg, 0); lv_obj_clear_flag(dlg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* fT = lv_label_create(dlg);
  lv_label_set_text(fT, LV_SYMBOL_SETTINGS "  SELECT METRICS");
  lv_obj_set_style_text_font(fT, FONT_TITLE, 0); lv_obj_set_style_text_color(fT, COL_TEXT, 0);
  lv_obj_align(fT, LV_ALIGN_TOP_MID, 0, 10);
  for (int i = 0; i < FPS_METRIC_COUNT; i++) {
    lv_obj_t* btn = lv_btn_create(dlg); if (!btn) break;
    lv_obj_set_pos(btn, 14 + (i / 6) * 140, 38 + (i % 6) * 28); lv_obj_set_size(btn, 134, 24);
    lv_obj_add_event_cb(btn, onFpsFilterBtnClick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_t* lbl = lv_label_create(btn); lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
    ui.fpsFilterBtns[i] = btn; updateFilterBtnLook(i);
  }
  ui.btnFpsFilterDone = lv_btn_create(dlg);
  if (ui.btnFpsFilterDone) {
    lv_obj_set_size(ui.btnFpsFilterDone, 140, 34); lv_obj_align(ui.btnFpsFilterDone, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_add_style(ui.btnFpsFilterDone, &styleModalBtn, 0);
    lv_obj_set_style_bg_color(ui.btnFpsFilterDone, themeBg(), 0); lv_obj_set_style_border_color(ui.btnFpsFilterDone, themeBorder(), 0);
    lv_obj_add_event_cb(ui.btnFpsFilterDone, onFpsFilterCloseClick, LV_EVENT_CLICKED, NULL);
    lv_obj_t* lD = lv_label_create(ui.btnFpsFilterDone); lv_label_set_text(lD, "SAVE");
    lv_obj_set_style_text_font(lD, FONT_CARD, 0); lv_obj_set_style_text_color(lD, themeVal(), 0); lv_obj_center(lD);
  }
}
void buildUI() {
  lv_color_t mainBg = mainBgColor(), subBg = subBgColor();
  memset(&gameIconDsc, 0, sizeof(gameIconDsc));
  gameIconDsc.header.cf = LV_IMG_CF_TRUE_COLOR; gameIconDsc.header.w = GAME_ICON_W;
  gameIconDsc.header.h = GAME_ICON_H; gameIconDsc.data_size = GAME_ICON_BYTES; gameIconDsc.data = uiIconBuf;
  lv_style_init(&styleHeaderBtn); lv_style_set_radius(&styleHeaderBtn, 8);
  lv_style_set_border_width(&styleHeaderBtn, 1); lv_style_set_shadow_width(&styleHeaderBtn, 0); lv_style_set_pad_all(&styleHeaderBtn, 0);
  lv_style_init(&styleFpsTile); lv_style_set_bg_color(&styleFpsTile, mainBg); lv_style_set_bg_opa(&styleFpsTile, LV_OPA_COVER);
  lv_style_set_border_color(&styleFpsTile, COL_BORDER_BASE); lv_style_set_border_width(&styleFpsTile, 1);
  lv_style_set_radius(&styleFpsTile, 8); lv_style_set_pad_all(&styleFpsTile, 6);
  lv_style_set_shadow_width(&styleFpsTile, 0); lv_style_set_shadow_ofs_y(&styleFpsTile, 0);
  lv_style_init(&styleFpsTileTitle); lv_style_set_text_font(&styleFpsTileTitle, FONT_SM); lv_style_set_text_color(&styleFpsTileTitle, COL_MUTED);
  lv_style_init(&styleFpsTileVal); lv_style_set_text_font(&styleFpsTileVal, FONT_CARD); lv_style_set_text_color(&styleFpsTileVal, COL_TEXT);
  lv_style_init(&styleFilterOn); lv_style_set_bg_color(&styleFilterOn, themeBg()); lv_style_set_bg_opa(&styleFilterOn, LV_OPA_COVER);
  lv_style_set_border_color(&styleFilterOn, themeBorder()); lv_style_set_border_width(&styleFilterOn, 1);
  lv_style_set_radius(&styleFilterOn, 6); lv_style_set_shadow_width(&styleFilterOn, 0);
  lv_style_set_pad_hor(&styleFilterOn, 8); lv_style_set_pad_ver(&styleFilterOn, 0);
  lv_style_set_text_font(&styleFilterOn, FONT_SM); lv_style_set_text_color(&styleFilterOn, themeVal());
  lv_style_init(&styleFilterOff); lv_style_set_bg_color(&styleFilterOff, mainBg); lv_style_set_bg_opa(&styleFilterOff, LV_OPA_COVER);
  lv_style_set_border_color(&styleFilterOff, COL_BORDER_BASE); lv_style_set_border_width(&styleFilterOff, 1);
  lv_style_set_radius(&styleFilterOff, 6); lv_style_set_shadow_width(&styleFilterOff, 0);
  lv_style_set_pad_hor(&styleFilterOff, 8); lv_style_set_pad_ver(&styleFilterOff, 0);
  lv_style_set_text_font(&styleFilterOff, FONT_SM); lv_style_set_text_color(&styleFilterOff, COL_MUTED);
  lv_style_init(&styleModalOverlay); lv_style_set_bg_color(&styleModalOverlay, COL_BLACK);
  lv_style_set_bg_opa(&styleModalOverlay, LV_OPA_70); lv_style_set_border_width(&styleModalOverlay, 0); lv_style_set_radius(&styleModalOverlay, 0);
  lv_style_init(&styleModalDlg); lv_style_set_bg_color(&styleModalDlg, subBg); lv_style_set_bg_opa(&styleModalDlg, LV_OPA_COVER);
  lv_style_set_border_color(&styleModalDlg, themeBorder()); lv_style_set_border_width(&styleModalDlg, 1);
  lv_style_set_radius(&styleModalDlg, 14); lv_style_set_pad_all(&styleModalDlg, 0);
  lv_style_init(&styleModalBtn); lv_style_set_border_width(&styleModalBtn, 1); lv_style_set_radius(&styleModalBtn, 8); lv_style_set_shadow_width(&styleModalBtn, 0);
  lv_style_init(&styleSwatchBtn); lv_style_set_radius(&styleSwatchBtn, 8); lv_style_set_shadow_width(&styleSwatchBtn, 0);
  lv_style_init(&styleSliderMain); lv_style_set_bg_color(&styleSliderMain, mainBg); lv_style_set_bg_opa(&styleSliderMain, LV_OPA_COVER);
  lv_style_set_border_color(&styleSliderMain, COL_BORDER_BASE); lv_style_set_border_width(&styleSliderMain, 1); lv_style_set_radius(&styleSliderMain, 6);
  lv_style_init(&styleSliderInd); lv_style_set_bg_color(&styleSliderInd, themeVal()); lv_style_set_radius(&styleSliderInd, 6);
  lv_style_init(&styleSliderKnob); lv_style_set_bg_color(&styleSliderKnob, COL_TEXT);
  lv_style_set_border_color(&styleSliderKnob, themeVal()); lv_style_set_border_width(&styleSliderKnob, 2); lv_style_set_pad_all(&styleSliderKnob, 4);
  lv_obj_t* scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, mainBg, 0); lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0); lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  ui.header = lv_obj_create(scr);
  lv_obj_set_pos(ui.header, 0, 0); lv_obj_set_size(ui.header, 480, 48);
  lv_obj_set_style_bg_color(ui.header, mainBg, 0); lv_obj_set_style_border_side(ui.header, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_border_color(ui.header, COL_BORDER_BASE, 0); lv_obj_set_style_border_width(ui.header, 1, 0);
  lv_obj_set_style_radius(ui.header, 0, 0); lv_obj_set_style_pad_all(ui.header, 0, 0);
  lv_obj_clear_flag(ui.header, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.iconBox = lv_obj_create(ui.header);
  lv_obj_set_pos(ui.iconBox, 4, 7); lv_obj_set_size(ui.iconBox, 33, 34);
  lv_obj_add_style(ui.iconBox, &styleHeaderBtn, 0);
  lv_obj_set_style_bg_color(ui.iconBox, themeBg(), 0); lv_obj_set_style_bg_color(ui.iconBox, themeBorder(), LV_STATE_PRESSED);
  lv_obj_set_style_border_color(ui.iconBox, themeBorder(), 0);
  lv_obj_clear_flag(ui.iconBox, LV_OBJ_FLAG_SCROLLABLE); lv_obj_add_flag(ui.iconBox, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(ui.iconBox, 2); lv_obj_add_event_cb(ui.iconBox, onIconClick, LV_EVENT_CLICKED, NULL);
  drawCommandIcon(ui.iconBox, themeVal(), ui.iconParts);
  ui.btnTabLive = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnTabLive, 40, 7); lv_obj_set_size(ui.btnTabLive, 33, 34);
  lv_obj_add_style(ui.btnTabLive, &styleHeaderBtn, 0); lv_obj_set_style_bg_opa(ui.btnTabLive, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnTabLive, 2); lv_obj_add_event_cb(ui.btnTabLive, onTabClick, LV_EVENT_CLICKED, (void*)(intptr_t)TAB_LIVE);
  ui.liveIconLbl = lv_label_create(ui.btnTabLive); lv_label_set_text(ui.liveIconLbl, LV_SYMBOL_VIDEO);
  lv_obj_set_style_text_font(ui.liveIconLbl, FONT_TITLE, 0); lv_obj_center(ui.liveIconLbl);
  ui.btnTabChart = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnTabChart, 76, 7); lv_obj_set_size(ui.btnTabChart, 33, 34);
  lv_obj_add_style(ui.btnTabChart, &styleHeaderBtn, 0); lv_obj_set_style_bg_opa(ui.btnTabChart, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnTabChart, 2); lv_obj_add_event_cb(ui.btnTabChart, onTabClick, LV_EVENT_CLICKED, (void*)(intptr_t)TAB_CHART);
  drawChartTabIcon(ui.btnTabChart);
  ui.btnTabFps = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnTabFps, 112, 7); lv_obj_set_size(ui.btnTabFps, 33, 34);
  lv_obj_add_style(ui.btnTabFps, &styleHeaderBtn, 0); lv_obj_set_style_bg_opa(ui.btnTabFps, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnTabFps, 2); lv_obj_add_event_cb(ui.btnTabFps, onTabClick, LV_EVENT_CLICKED, (void*)(intptr_t)TAB_FPS);
  drawGamepadTabIcon(ui.btnTabFps);
  ui.btnPower = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnPower, 148, 7); lv_obj_set_size(ui.btnPower, 33, 34);
  lv_obj_add_style(ui.btnPower, &styleHeaderBtn, 0); lv_obj_set_style_bg_opa(ui.btnPower, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnPower, 2); lv_obj_add_event_cb(ui.btnPower, onPowerBtnClick, LV_EVENT_CLICKED, NULL);
  ui.btnPowerLbl = lv_label_create(ui.btnPower); lv_obj_set_style_text_font(ui.btnPowerLbl, FONT_TITLE, 0); lv_obj_center(ui.btnPowerLbl);
  setPowerBtnVisual(CMD_IDLE);
  ui.btnLcd = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnLcd, 184, 7); lv_obj_set_size(ui.btnLcd, 33, 34);
  lv_obj_add_style(ui.btnLcd, &styleHeaderBtn, 0); lv_obj_set_style_bg_opa(ui.btnLcd, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnLcd, 2); lv_obj_add_event_cb(ui.btnLcd, onLcdBtnClick, LV_EVENT_CLICKED, NULL);
  drawLightbulbIcon(ui.btnLcd); setLcdBtnVisual(CMD_IDLE, false, true);
  ui.btnSleep = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnSleep, 220, 7); lv_obj_set_size(ui.btnSleep, 33, 34);
  lv_obj_add_style(ui.btnSleep, &styleHeaderBtn, 0);
  lv_obj_set_style_bg_color(ui.btnSleep, subBg, 0); lv_obj_set_style_border_color(ui.btnSleep, COL_BORDER_BASE, 0);
  lv_obj_set_style_bg_opa(ui.btnSleep, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnSleep, 2); lv_obj_add_event_cb(ui.btnSleep, onSleepBtnClick, LV_EVENT_CLICKED, NULL);
  drawSleepMoonIcon(ui.btnSleep);
  ui.btnBell = lv_btn_create(ui.header);
  lv_obj_set_pos(ui.btnBell, 256, 7); lv_obj_set_size(ui.btnBell, 33, 34);
  lv_obj_add_style(ui.btnBell, &styleHeaderBtn, 0);
  lv_obj_set_style_bg_color(ui.btnBell, subBg, 0); lv_obj_set_style_border_color(ui.btnBell, COL_BORDER_BASE, 0);
  lv_obj_set_style_bg_opa(ui.btnBell, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(ui.btnBell, 2); lv_obj_add_event_cb(ui.btnBell, onBellBtnClick, LV_EVENT_CLICKED, NULL);
  drawBellIcon(ui.btnBell);
  ui.bellBadge = lv_obj_create(ui.header);
  lv_obj_set_size(ui.bellBadge, LV_SIZE_CONTENT, 16);
  lv_obj_set_style_min_width(ui.bellBadge, 16, 0);
  lv_obj_set_style_pad_hor(ui.bellBadge, 4, 0); lv_obj_set_style_pad_ver(ui.bellBadge, 0, 0);
  lv_obj_set_style_radius(ui.bellBadge, 8, 0); lv_obj_set_style_border_width(ui.bellBadge, 0, 0);
  lv_obj_set_style_bg_color(ui.bellBadge, lv_color_hex(0xEF4444), 0);
  lv_obj_set_style_bg_opa(ui.bellBadge, LV_OPA_COVER, 0);
  lv_obj_clear_flag(ui.bellBadge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_align_to(ui.bellBadge, ui.btnBell, LV_ALIGN_TOP_RIGHT, 4, -3);
  ui.bellBadgeLbl = lv_label_create(ui.bellBadge);
  lv_obj_set_style_text_font(ui.bellBadgeLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(ui.bellBadgeLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(ui.bellBadgeLbl);
  lv_obj_add_flag(ui.bellBadge, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t* div1 = lv_obj_create(ui.header);
  lv_obj_set_pos(div1, 295, 10); lv_obj_set_size(div1, 1, 28);
  lv_obj_set_style_bg_color(div1, COL_BORDER_BASE, 0); lv_obj_set_style_bg_opa(div1, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(div1, 0, 0); lv_obj_clear_flag(div1, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.batBody = lv_obj_create(ui.header);
  lv_obj_set_pos(ui.batBody, 301, 7); lv_obj_set_size(ui.batBody, 28, 15);
  lv_obj_set_style_bg_color(ui.batBody, subBg, 0); lv_obj_set_style_bg_opa(ui.batBody, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(ui.batBody, COL_NONE_BORDER, 0); lv_obj_set_style_border_width(ui.batBody, 1, 0);
  lv_obj_set_style_radius(ui.batBody, 3, 0); lv_obj_set_style_pad_all(ui.batBody, 0, 0);
  lv_obj_clear_flag(ui.batBody, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.batNub = lv_obj_create(ui.header);
  lv_obj_set_pos(ui.batNub, 329, 11); lv_obj_set_size(ui.batNub, 2, 7);
  lv_obj_set_style_bg_color(ui.batNub, COL_NONE_BORDER, 0); lv_obj_set_style_bg_opa(ui.batNub, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(ui.batNub, 0, 0); lv_obj_set_style_radius(ui.batNub, 1, 0);
  lv_obj_clear_flag(ui.batNub, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.batFill = lv_obj_create(ui.batBody);
  lv_obj_set_pos(ui.batFill, 2, 2); lv_obj_set_size(ui.batFill, 0, 9);
  lv_obj_set_style_bg_color(ui.batFill, themeVal(), 0); lv_obj_set_style_bg_opa(ui.batFill, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(ui.batFill, 0, 0); lv_obj_set_style_radius(ui.batFill, 2, 0);
  lv_obj_clear_flag(ui.batFill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.batBoltLbl = lv_label_create(ui.batBody);
  lv_label_set_text(ui.batBoltLbl, LV_SYMBOL_CHARGE); lv_obj_set_style_text_font(ui.batBoltLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(ui.batBoltLbl, COL_WARN_VAL, 0); lv_obj_center(ui.batBoltLbl);
  lv_obj_add_flag(ui.batBoltLbl, LV_OBJ_FLAG_HIDDEN);
  ui.batPctLbl = lv_label_create(ui.header);
  lv_label_set_text(ui.batPctLbl, "--%"); lv_obj_set_style_text_font(ui.batPctLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(ui.batPctLbl, COL_MUTED, 0); lv_obj_set_pos(ui.batPctLbl, 335, 8);
  ui.wifiBox = lv_obj_create(ui.header);
  lv_obj_set_pos(ui.wifiBox, 371, 5); lv_obj_set_size(ui.wifiBox, 28, 18);
  lv_obj_set_style_bg_opa(ui.wifiBox, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(ui.wifiBox, 0, 0);
  lv_obj_set_style_pad_all(ui.wifiBox, 0, 0);
  lv_obj_clear_flag(ui.wifiBox, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  drawWifiIcon(ui.wifiBox);
  updateWifiVisual(0, true);
  ui.statusDot = lv_obj_create(ui.header);
  lv_obj_set_size(ui.statusDot, 7, 7); lv_obj_set_pos(ui.statusDot, 301, 30);
  lv_obj_set_style_radius(ui.statusDot, LV_RADIUS_CIRCLE, 0); lv_obj_set_style_bg_color(ui.statusDot, COL_CRIT_VAL, 0);
  lv_obj_set_style_border_width(ui.statusDot, 0, 0); lv_obj_clear_flag(ui.statusDot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.statusLbl = lv_label_create(ui.header);
  lv_label_set_text(ui.statusLbl, "MCU OFFLINE"); lv_obj_set_style_text_font(ui.statusLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(ui.statusLbl, COL_CRIT_VAL, 0); lv_obj_set_pos(ui.statusLbl, 312, 26);
  lv_obj_t* div2 = lv_obj_create(ui.header);
  lv_obj_set_pos(div2, 401, 10); lv_obj_set_size(div2, 1, 28);
  lv_obj_set_style_bg_color(div2, COL_BORDER_BASE, 0); lv_obj_set_style_bg_opa(div2, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(div2, 0, 0); lv_obj_clear_flag(div2, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.clockLbl = lv_label_create(ui.header);
  lv_label_set_text(ui.clockLbl, "--:--:--"); lv_obj_set_style_text_font(ui.clockLbl, FONT_CARD, 0);
  lv_obj_set_style_text_color(ui.clockLbl, COL_TEXT, 0); lv_obj_align(ui.clockLbl, LV_ALIGN_TOP_RIGHT, -6, 5);
  ui.dateLbl = lv_label_create(ui.header);
  lv_label_set_text(ui.dateLbl, "--/--/----"); lv_obj_set_style_text_font(ui.dateLbl, FONT_SM, 0);
  lv_obj_set_style_text_color(ui.dateLbl, COL_MUTED, 0); lv_obj_align(ui.dateLbl, LV_ALIGN_TOP_RIGHT, -6, 26);
  // PAGE 1: GAUGES
  ui.pageLive = lv_obj_create(scr);
  lv_obj_set_pos(ui.pageLive, 0, 48); lv_obj_set_size(ui.pageLive, 480, 272);
  lv_obj_set_style_bg_opa(ui.pageLive, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.pageLive, 0, 0);
  lv_obj_set_style_pad_all(ui.pageLive, 0, 0); lv_obj_clear_flag(ui.pageLive, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  createGaugeCard(ui.pageLive, CARD_CPU,   10,   7, 225, 123, "CPU Temperature",  "°C", 20,  100);
  createGaugeCard(ui.pageLive, CARD_GPU,  245,   7, 225, 123, "GPU Temperature",  "°C", 20,  100);
  createGaugeCard(ui.pageLive, CARD_CASE,  10, 139, 225, 123, "Case Temperature", "°C", 15,   65);
  createGaugeCard(ui.pageLive, CARD_PWR,  245, 139, 225, 123, "PC Power",         "W",   0, 1000);
  // PAGE 2: CHART
  ui.pageChart = lv_obj_create(scr);
  lv_obj_set_pos(ui.pageChart, 0, 48); lv_obj_set_size(ui.pageChart, 480, 272);
  lv_obj_set_style_bg_opa(ui.pageChart, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.pageChart, 0, 0);
  lv_obj_set_style_pad_all(ui.pageChart, 0, 0); lv_obj_clear_flag(ui.pageChart, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.chartCard = lv_obj_create(ui.pageChart);
  lv_obj_set_pos(ui.chartCard, 10, 7); lv_obj_set_size(ui.chartCard, 460, 255);
  lv_obj_set_style_bg_color(ui.chartCard, subBg, 0); lv_obj_set_style_border_color(ui.chartCard, COL_BORDER_BASE, 0);
  lv_obj_set_style_border_width(ui.chartCard, 1, 0); lv_obj_set_style_radius(ui.chartCard, 12, 0);
  lv_obj_set_style_pad_all(ui.chartCard, 0, 0); lv_obj_clear_flag(ui.chartCard, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.legCpuLbl = lv_label_create(ui.chartCard); lv_label_set_text(ui.legCpuLbl, "CPU: --.-°C");
  lv_obj_set_style_text_font(ui.legCpuLbl, FONT_SM, 0); lv_obj_set_style_text_color(ui.legCpuLbl, COL_LINE_CPU, 0); lv_obj_set_pos(ui.legCpuLbl, 16, 12);
  ui.legGpuLbl = lv_label_create(ui.chartCard); lv_label_set_text(ui.legGpuLbl, "GPU: --.-°C");
  lv_obj_set_style_text_font(ui.legGpuLbl, FONT_SM, 0); lv_obj_set_style_text_color(ui.legGpuLbl, COL_LINE_GPU, 0); lv_obj_set_pos(ui.legGpuLbl, 130, 12);
  ui.legCaseLbl = lv_label_create(ui.chartCard); lv_label_set_text(ui.legCaseLbl, "Case: --.-°C");
  lv_obj_set_style_text_font(ui.legCaseLbl, FONT_SM, 0); lv_obj_set_style_text_color(ui.legCaseLbl, COL_LINE_CASE, 0); lv_obj_set_pos(ui.legCaseLbl, 244, 12);
  lv_obj_t* spanLbl = lv_label_create(ui.chartCard); lv_label_set_text(spanLbl, "60s");
  lv_obj_set_style_text_font(spanLbl, FONT_SM, 0); lv_obj_set_style_text_color(spanLbl, COL_MUTED, 0);
  lv_obj_align(spanLbl, LV_ALIGN_TOP_RIGHT, -14, 12);
  ui.chart = lv_chart_create(ui.chartCard);
  lv_obj_set_pos(ui.chart, 42, 36); lv_obj_set_size(ui.chart, 404, 205);
  lv_chart_set_type(ui.chart, LV_CHART_TYPE_LINE); lv_chart_set_point_count(ui.chart, 60);
  lv_chart_set_range(ui.chart, LV_CHART_AXIS_PRIMARY_Y, 20, 100); lv_chart_set_div_line_count(ui.chart, 5, 6);
  lv_chart_set_axis_tick(ui.chart, LV_CHART_AXIS_PRIMARY_Y, 5, 2, 5, 2, true, 36);
  lv_chart_set_update_mode(ui.chart, LV_CHART_UPDATE_MODE_SHIFT); lv_obj_clear_flag(ui.chart, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(ui.chart, mainBg, 0); lv_obj_set_style_border_color(ui.chart, COL_BORDER_BASE, 0);
  lv_obj_set_style_line_color(ui.chart, lv_color_hex(0x131C2B), LV_PART_MAIN);
  lv_obj_set_style_text_color(ui.chart, COL_MUTED, LV_PART_TICKS); lv_obj_set_style_text_font(ui.chart, FONT_SM, LV_PART_TICKS);
  lv_obj_set_style_size(ui.chart, 0, LV_PART_INDICATOR); lv_obj_set_style_line_width(ui.chart, 2, LV_PART_ITEMS);
  ui.serCpu = lv_chart_add_series(ui.chart, COL_LINE_CPU, LV_CHART_AXIS_PRIMARY_Y);
  ui.serGpu = lv_chart_add_series(ui.chart, COL_LINE_GPU, LV_CHART_AXIS_PRIMARY_Y);
  ui.serCase = lv_chart_add_series(ui.chart, COL_LINE_CASE, LV_CHART_AXIS_PRIMARY_Y);
  // PAGE 3: RTSS FPS
  ui.pageFps = lv_obj_create(scr);
  lv_obj_set_pos(ui.pageFps, 0, 48); lv_obj_set_size(ui.pageFps, 480, 272);
  lv_obj_set_style_bg_opa(ui.pageFps, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.pageFps, 0, 0);
  lv_obj_set_style_pad_all(ui.pageFps, 0, 0); lv_obj_clear_flag(ui.pageFps, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.fpsCard = lv_obj_create(ui.pageFps);
  lv_obj_set_pos(ui.fpsCard, 10, 7); lv_obj_set_size(ui.fpsCard, 460, 255);
  lv_obj_set_style_bg_color(ui.fpsCard, subBg, 0); lv_obj_set_style_border_color(ui.fpsCard, COL_BORDER_BASE, 0);
  lv_obj_set_style_border_width(ui.fpsCard, 1, 0); lv_obj_set_style_radius(ui.fpsCard, 12, 0);
  lv_obj_set_style_pad_all(ui.fpsCard, 0, 0); lv_obj_clear_flag(ui.fpsCard, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.fpsBtnFilter = lv_btn_create(ui.fpsCard);
  lv_obj_set_pos(ui.fpsBtnFilter, 404, 10); lv_obj_set_size(ui.fpsBtnFilter, 44, 30);
  lv_obj_set_style_bg_color(ui.fpsBtnFilter, themeBg(), 0); lv_obj_set_style_border_color(ui.fpsBtnFilter, themeBorder(), 0);
  lv_obj_set_style_border_width(ui.fpsBtnFilter, 1, 0); lv_obj_set_style_radius(ui.fpsBtnFilter, 7, 0);
  lv_obj_set_style_shadow_width(ui.fpsBtnFilter, 0, 0); lv_obj_set_ext_click_area(ui.fpsBtnFilter, 4);
  lv_obj_add_event_cb(ui.fpsBtnFilter, onFpsFilterOpenClick, LV_EVENT_CLICKED, NULL);
  lv_obj_t* lblFilter = lv_label_create(ui.fpsBtnFilter); lv_label_set_text(lblFilter, LV_SYMBOL_SETTINGS);
  lv_obj_set_style_text_font(lblFilter, FONT_CARD, 0); lv_obj_set_style_text_color(lblFilter, themeVal(), 0); lv_obj_center(lblFilter);
  ui.fpsEmptyBox = lv_obj_create(ui.fpsCard);
  lv_obj_set_pos(ui.fpsEmptyBox, 0, 44); lv_obj_set_size(ui.fpsEmptyBox, 458, 208);
  lv_obj_set_style_bg_opa(ui.fpsEmptyBox, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.fpsEmptyBox, 0, 0);
  lv_obj_clear_flag(ui.fpsEmptyBox, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* emptyIcon = lv_label_create(ui.fpsEmptyBox); lv_label_set_text(emptyIcon, LV_SYMBOL_VIDEO);
  lv_obj_set_style_text_font(emptyIcon, FONT_BOOT, 0); lv_obj_set_style_text_color(emptyIcon, COL_MUTED, 0);
  lv_obj_align(emptyIcon, LV_ALIGN_CENTER, 0, -34);
  ui.fpsEmptyTitle = lv_label_create(ui.fpsEmptyBox); lv_label_set_text(ui.fpsEmptyTitle, "No Active Game");
  lv_obj_set_style_text_font(ui.fpsEmptyTitle, FONT_TITLE, 0); lv_obj_set_style_text_color(ui.fpsEmptyTitle, COL_TEXT, 0);
  lv_obj_align(ui.fpsEmptyTitle, LV_ALIGN_CENTER, 0, 2);
  ui.fpsEmptySub = lv_label_create(ui.fpsEmptyBox); lv_label_set_text(ui.fpsEmptySub, "Waiting for RivaTuner on PC...");
  lv_obj_set_style_text_font(ui.fpsEmptySub, FONT_SM, 0); lv_obj_set_style_text_color(ui.fpsEmptySub, COL_MUTED, 0);
  lv_obj_align(ui.fpsEmptySub, LV_ALIGN_CENTER, 0, 28);
  ui.fpsActiveBox = lv_obj_create(ui.fpsCard);
  lv_obj_set_pos(ui.fpsActiveBox, 0, 0); lv_obj_set_size(ui.fpsActiveBox, 458, 253);
  lv_obj_set_style_bg_opa(ui.fpsActiveBox, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.fpsActiveBox, 0, 0);
  lv_obj_set_style_pad_all(ui.fpsActiveBox, 0, 0); lv_obj_clear_flag(ui.fpsActiveBox, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.fpsIconBox = lv_obj_create(ui.fpsActiveBox);
  lv_obj_set_pos(ui.fpsIconBox, 12, 9); lv_obj_set_size(ui.fpsIconBox, 40, 40);
  lv_obj_set_style_bg_color(ui.fpsIconBox, subBg, 0); lv_obj_set_style_border_color(ui.fpsIconBox, COL_BORDER_BASE, 0);
  lv_obj_set_style_border_width(ui.fpsIconBox, 1, 0); lv_obj_set_style_radius(ui.fpsIconBox, 8, 0);
  lv_obj_set_style_pad_all(ui.fpsIconBox, 0, 0); lv_obj_clear_flag(ui.fpsIconBox, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.fpsIconFallback = lv_label_create(ui.fpsIconBox); lv_label_set_text(ui.fpsIconFallback, LV_SYMBOL_PLAY);
  lv_obj_set_style_text_font(ui.fpsIconFallback, FONT_CARD, 0); lv_obj_set_style_text_color(ui.fpsIconFallback, COL_MUTED, 0); lv_obj_center(ui.fpsIconFallback);
  ui.fpsIconImg = lv_img_create(ui.fpsIconBox); lv_obj_center(ui.fpsIconImg); lv_obj_add_flag(ui.fpsIconImg, LV_OBJ_FLAG_HIDDEN);
  ui.fpsGameTitle = lv_label_create(ui.fpsActiveBox); lv_label_set_text(ui.fpsGameTitle, "Game");
  lv_label_set_long_mode(ui.fpsGameTitle, LV_LABEL_LONG_DOT); lv_obj_set_width(ui.fpsGameTitle, 232);
  lv_obj_set_style_text_font(ui.fpsGameTitle, FONT_TITLE, 0); lv_obj_set_style_text_color(ui.fpsGameTitle, COL_TEXT, 0);
  lv_obj_set_pos(ui.fpsGameTitle, 60, 10);
  ui.fpsGameSub = lv_label_create(ui.fpsActiveBox); lv_label_set_text(ui.fpsGameSub, "Started: --:-- | Played: 00:00:00");
  lv_label_set_long_mode(ui.fpsGameSub, LV_LABEL_LONG_DOT); lv_obj_set_width(ui.fpsGameSub, 232);
  lv_obj_set_style_text_font(ui.fpsGameSub, FONT_SM, 0); lv_obj_set_style_text_color(ui.fpsGameSub, COL_MUTED, 0);
  lv_obj_set_pos(ui.fpsGameSub, 60, 31);
  ui.fpsSwitcherBox = lv_obj_create(ui.fpsActiveBox);
  lv_obj_set_pos(ui.fpsSwitcherBox, 298, 10); lv_obj_set_size(ui.fpsSwitcherBox, 100, 30);
  lv_obj_set_style_bg_opa(ui.fpsSwitcherBox, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.fpsSwitcherBox, 0, 0);
  lv_obj_set_style_pad_all(ui.fpsSwitcherBox, 0, 0); lv_obj_clear_flag(ui.fpsSwitcherBox, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  ui.fpsBtnPrev = lv_btn_create(ui.fpsSwitcherBox); lv_obj_set_pos(ui.fpsBtnPrev, 0, 0); lv_obj_set_size(ui.fpsBtnPrev, 30, 30);
  lv_obj_add_style(ui.fpsBtnPrev, &styleFpsTile, 0); lv_obj_set_style_pad_all(ui.fpsBtnPrev, 0, 0);
  lv_obj_set_style_shadow_width(ui.fpsBtnPrev, 0, 0); lv_obj_set_style_shadow_opa(ui.fpsBtnPrev, LV_OPA_TRANSP, 0); lv_obj_set_style_outline_width(ui.fpsBtnPrev, 0, 0);
  lv_obj_add_event_cb(ui.fpsBtnPrev, onFpsSwitchGameClick, LV_EVENT_CLICKED, (void*)(intptr_t)-1);
  lv_obj_t* lPrev = lv_label_create(ui.fpsBtnPrev); lv_label_set_text(lPrev, LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(lPrev, FONT_SM, 0); lv_obj_center(lPrev);
  ui.fpsSwitchLbl = lv_label_create(ui.fpsSwitcherBox); lv_label_set_text(ui.fpsSwitchLbl, "1/1");
  lv_obj_set_style_text_font(ui.fpsSwitchLbl, FONT_SM, 0); lv_obj_set_style_text_color(ui.fpsSwitchLbl, COL_TEXT, 0);
  lv_obj_align(ui.fpsSwitchLbl, LV_ALIGN_CENTER, 0, 0);
  ui.fpsBtnNext = lv_btn_create(ui.fpsSwitcherBox); lv_obj_set_pos(ui.fpsBtnNext, 70, 0); lv_obj_set_size(ui.fpsBtnNext, 30, 30);
  lv_obj_add_style(ui.fpsBtnNext, &styleFpsTile, 0); lv_obj_set_style_pad_all(ui.fpsBtnNext, 0, 0);
  lv_obj_set_style_shadow_width(ui.fpsBtnNext, 0, 0); lv_obj_set_style_shadow_opa(ui.fpsBtnNext, LV_OPA_TRANSP, 0); lv_obj_set_style_outline_width(ui.fpsBtnNext, 0, 0);
  lv_obj_add_event_cb(ui.fpsBtnNext, onFpsSwitchGameClick, LV_EVENT_CLICKED, (void*)(intptr_t)1);
  lv_obj_t* lNext = lv_label_create(ui.fpsBtnNext); lv_label_set_text(lNext, LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(lNext, FONT_SM, 0); lv_obj_center(lNext);
  lv_obj_move_foreground(ui.fpsBtnFilter);
  ui.fpsGrid = lv_obj_create(ui.fpsActiveBox);
  lv_obj_set_pos(ui.fpsGrid, 12, 56); lv_obj_set_size(ui.fpsGrid, 276, 188);
  lv_obj_set_style_bg_opa(ui.fpsGrid, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(ui.fpsGrid, 0, 0);
  lv_obj_set_style_pad_all(ui.fpsGrid, 0, 0); lv_obj_set_flex_flow(ui.fpsGrid, LV_FLEX_FLOW_ROW_WRAP);
  lv_obj_set_style_pad_row(ui.fpsGrid, 6, 0); lv_obj_set_style_pad_column(ui.fpsGrid, 6, 0);
  lv_obj_add_flag(ui.fpsGrid, LV_OBJ_FLAG_SCROLLABLE); lv_obj_set_scroll_dir(ui.fpsGrid, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(ui.fpsGrid, LV_SCROLLBAR_MODE_AUTO);
  lv_obj_set_style_width(ui.fpsGrid, 3, LV_PART_SCROLLBAR); lv_obj_set_style_bg_color(ui.fpsGrid, COL_MUTED, LV_PART_SCROLLBAR);
  const char* tileNames[FPS_TILE_COUNT] = {
    "FPS", "1% LOW", "0.1% LOW", "FRAMETIME", "AVERAGE FPS", "MAX FPS",
    "API", "CPU LOAD", "CPU CLOCK", "GPU LOAD", "GPU TEMP", "GPU CLOCK",
    "GPU POWER", "GPU FAN", "VRAM", "RAM"
  };
  for (int i = 0; i < FPS_TILE_COUNT; i++) {
    ui.fpsTiles[i] = lv_obj_create(ui.fpsGrid);
    lv_obj_add_style(ui.fpsTiles[i], &styleFpsTile, 0); lv_obj_set_size(ui.fpsTiles[i], 132, 58);
    lv_obj_clear_flag(ui.fpsTiles[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* lblN = lv_label_create(ui.fpsTiles[i]); lv_obj_add_style(lblN, &styleFpsTileTitle, 0);
    lv_label_set_text(lblN, tileNames[i]); lv_obj_align(lblN, LV_ALIGN_TOP_LEFT, 0, 0);
    ui.fpsTileVals[i] = lv_label_create(ui.fpsTiles[i]); lv_obj_add_style(ui.fpsTileVals[i], &styleFpsTileVal, 0);
    if (i == 0) lv_obj_set_style_text_font(ui.fpsTileVals[i], FONT_VAL, 0);
    lv_label_set_text(ui.fpsTileVals[i], "--"); lv_obj_align(ui.fpsTileVals[i], LV_ALIGN_BOTTOM_LEFT, 0, 0);
  }
  ui.fpsGraphWrap = lv_obj_create(ui.fpsActiveBox);
  lv_obj_add_style(ui.fpsGraphWrap, &styleFpsTile, 0);
  lv_obj_set_pos(ui.fpsGraphWrap, 294, 56); lv_obj_set_size(ui.fpsGraphWrap, 154, 188);
  lv_obj_clear_flag(ui.fpsGraphWrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* gLbl = lv_label_create(ui.fpsGraphWrap); lv_obj_add_style(gLbl, &styleFpsTileTitle, 0);
  lv_label_set_text(gLbl, "FPS GRAPH"); lv_obj_align(gLbl, LV_ALIGN_TOP_LEFT, 0, 0);
  ui.fpsChart = lv_chart_create(ui.fpsGraphWrap);
  lv_obj_set_pos(ui.fpsChart, 36, 22); lv_obj_set_size(ui.fpsChart, 104, 150);
  lv_chart_set_type(ui.fpsChart, LV_CHART_TYPE_LINE); lv_chart_set_point_count(ui.fpsChart, 30);
  lv_chart_set_range(ui.fpsChart, LV_CHART_AXIS_PRIMARY_Y, 0, fpsChartMaxY); lv_chart_set_div_line_count(ui.fpsChart, 5, 4);
  lv_chart_set_axis_tick(ui.fpsChart, LV_CHART_AXIS_PRIMARY_Y, 4, 2, 5, 1, true, 36);
  lv_chart_set_update_mode(ui.fpsChart, LV_CHART_UPDATE_MODE_SHIFT); lv_obj_clear_flag(ui.fpsChart, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(ui.fpsChart, mainBg, 0); lv_obj_set_style_border_width(ui.fpsChart, 0, 0);
  lv_obj_set_style_line_color(ui.fpsChart, lv_color_hex(0x131C2B), LV_PART_MAIN);
  lv_obj_set_style_text_color(ui.fpsChart, COL_MUTED, LV_PART_TICKS); lv_obj_set_style_text_font(ui.fpsChart, FONT_SM, LV_PART_TICKS);
  lv_obj_set_style_size(ui.fpsChart, 0, LV_PART_INDICATOR); lv_obj_set_style_line_width(ui.fpsChart, 2, LV_PART_ITEMS);
  ui.serFps = lv_chart_add_series(ui.fpsChart, themeVal(), LV_CHART_AXIS_PRIMARY_Y);
  lv_obj_add_flag(ui.fpsActiveBox, LV_OBJ_FLAG_HIDDEN);
  applyFpsMetricLayout();
  // SPLASH SCREEN
  ui.pageSplash = lv_obj_create(scr);
  lv_obj_set_pos(ui.pageSplash, 0, 0); lv_obj_set_size(ui.pageSplash, 480, 320);
  lv_obj_set_style_bg_color(ui.pageSplash, mainBg, 0); lv_obj_set_style_bg_opa(ui.pageSplash, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(ui.pageSplash, 0, 0); lv_obj_set_style_radius(ui.pageSplash, 0, 0);
  lv_obj_set_style_pad_all(ui.pageSplash, 0, 0); lv_obj_clear_flag(ui.pageSplash, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* bIcon = lv_obj_create(ui.pageSplash);
  lv_obj_set_size(bIcon, 48, 48); lv_obj_align(bIcon, LV_ALIGN_CENTER, 0, -56);
  lv_obj_set_style_bg_color(bIcon, themeBg(), 0); lv_obj_set_style_border_color(bIcon, themeBorder(), 0);
  lv_obj_set_style_border_width(bIcon, 1, 0); lv_obj_set_style_radius(bIcon, 12, 0);
  lv_obj_set_style_pad_all(bIcon, 0, 0); lv_obj_clear_flag(bIcon, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  drawCommandIconLarge(bIcon, themeVal());
  lv_obj_t* bT = lv_label_create(ui.pageSplash); lv_label_set_text(bT, "RePOS");
  lv_obj_set_style_text_font(bT, FONT_BOOT, 0); lv_obj_set_style_text_color(bT, COL_TEXT, 0); lv_obj_align(bT, LV_ALIGN_CENTER, 0, -4);
  lv_obj_t* bS = lv_label_create(ui.pageSplash); lv_label_set_text(bS, "REMOTE PC & SCADA MONITOR");
  lv_obj_set_style_text_font(bS, FONT_SM, 0); lv_obj_set_style_text_color(bS, COL_MUTED, 0); lv_obj_align(bS, LV_ALIGN_CENTER, 0, 22);
  ui.bootBar = lv_bar_create(ui.pageSplash);
  lv_obj_set_size(ui.bootBar, 280, 8); lv_obj_align(ui.bootBar, LV_ALIGN_CENTER, 0, 56);
  lv_bar_set_range(ui.bootBar, 0, 100); lv_bar_set_value(ui.bootBar, 5, LV_ANIM_OFF); lv_obj_set_style_anim_time(ui.bootBar, 220, 0);
  lv_obj_set_style_bg_color(ui.bootBar, subBg, LV_PART_MAIN); lv_obj_set_style_bg_opa(ui.bootBar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_color(ui.bootBar, COL_BORDER_BASE, LV_PART_MAIN); lv_obj_set_style_border_width(ui.bootBar, 1, LV_PART_MAIN);
  lv_obj_set_style_radius(ui.bootBar, 4, LV_PART_MAIN);
  lv_obj_set_style_bg_color(ui.bootBar, themeVal(), LV_PART_INDICATOR); lv_obj_set_style_radius(ui.bootBar, 4, LV_PART_INDICATOR);
  lv_obj_clear_flag(ui.bootBar, LV_OBJ_FLAG_CLICKABLE);
  ui.bootStatusLbl = lv_label_create(ui.pageSplash);
  lv_label_set_text(ui.bootStatusLbl, "Initializing system...");
  lv_obj_set_style_text_font(ui.bootStatusLbl, FONT_SM, 0); lv_obj_set_style_text_color(ui.bootStatusLbl, COL_MUTED, 0);
  lv_obj_align(ui.bootStatusLbl, LV_ALIGN_CENTER, 0, 78);
  switchTab((uint8_t)activeTab);
}
void updateClock() {
  if (!bootDone || screenAsleep || isAnyModalOpen()) return;
  time_t nowSec = time(nullptr);
  if (nowSec <= 1700000000 || nowSec == lastClockSec) return;
  lastClockSec = nowSec;
  struct tm tmInfo; localtime_r(&nowSec, &tmInfo);
  char tb[16]; snprintf(tb, sizeof(tb), "%02d:%02d:%02d", tmInfo.tm_hour, tmInfo.tm_min, tmInfo.tm_sec);
  lv_label_set_text(ui.clockLbl, tb);
  if (tmInfo.tm_mday != lastClockDay) {
    lastClockDay = tmInfo.tm_mday;
    char db[16]; snprintf(db, sizeof(db), "%02d/%02d/%04d", tmInfo.tm_mday, tmInfo.tm_mon + 1, tmInfo.tm_year + 1900);
    lv_label_set_text(ui.dateLbl, db);
  }
}
void updateSplash() {
  if (bootDone) return;
  bool wifiOk = false, mcuOk = false;
  if (xSemaphoreTake(dataMutex, 0) == pdTRUE) { wifiOk = sharedData.wifiConnected; mcuOk = sharedData.mcuOnline; xSemaphoreGive(dataMutex); }
  uint32_t now = millis(), elapsed = now - bootStartMs; bool timeReady = (time(nullptr) > 1700000000);
  int stage = 0; int32_t pct = 10;
  if (mcuOk && (timeReady || elapsed >= 6000)) { stage = 3; pct = 100; if (!bootCompleteMs) bootCompleteMs = now; }
  else if (elapsed >= BOOT_TIMEOUT_MS)        { stage = 2; pct = 100; if (!bootCompleteMs) bootCompleteMs = now; }
  else if (mcuOk)                             { stage = 4; pct = 92; }
  else if (wifiOk)                            { stage = 1; pct = min(88, 45 + (int)(elapsed / 120)); }
  else                                        { stage = 0; pct = min(40, 10 + (int)(elapsed / 140)); }
  if (pct != lastBootPct) { lastBootPct = pct; lv_bar_set_value(ui.bootBar, pct, LV_ANIM_ON); }
  if (stage != lastBootStage) {
    lastBootStage = stage;
    if (stage == 3)      { lv_label_set_text(ui.bootStatusLbl, "Connected! Launching dashboard..."); lv_obj_set_style_text_color(ui.bootStatusLbl, themeVal(), 0); }
    else if (stage == 4) { lv_label_set_text(ui.bootStatusLbl, "Syncing clock..."); lv_obj_set_style_text_color(ui.bootStatusLbl, COL_MUTED, 0); }
    else if (stage == 2) { lv_label_set_text(ui.bootStatusLbl, "Offline mode - Entering dashboard..."); lv_obj_set_style_text_color(ui.bootStatusLbl, COL_WARN_VAL, 0); }
    else if (stage == 1) lv_label_set_text(ui.bootStatusLbl, "Connecting to 192.168.1.115...");
    else                 lv_label_set_text(ui.bootStatusLbl, "Connecting to Wi-Fi...");
  }
  if (bootCompleteMs != 0 && (now - bootCompleteMs >= 350)) {
    if (ui.pageSplash) { lv_obj_del_async(ui.pageSplash); ui.pageSplash = nullptr; ui.bootBar = nullptr; ui.bootStatusLbl = nullptr; }
    bootDone = true; updateClock(); updateBattery(); gaugeSweepAtMs = nonZeroDeadline(now + 60);
  }
}
void updateFpsUI(bool iconUpdated) {
  static int  uiLoadedPid = 0;
  static char uiLoadedHash[12] = {0};
  const TelemetryData& snap = uiSnap;
  if (!snap.bridgeOnline || !snap.rtssRunning || snap.gameCount == 0) {
    lv_obj_add_flag(ui.fpsActiveBox, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(ui.fpsEmptyBox, LV_OBJ_FLAG_HIDDEN);
    selectedFpsPid = 0; lastChartGamePid = 0;
    uiLoadedPid = 0; uiLoadedHash[0] = '\0';
    if (!snap.bridgeOnline)      { lv_label_set_text(ui.fpsEmptyTitle, "PC Data Offline"); lv_label_set_text(ui.fpsEmptySub, "Turn ON PC or open RePOS"); }
    else if (!snap.rtssRunning)  { lv_label_set_text(ui.fpsEmptyTitle, "RivaTuner Not Running"); lv_label_set_text(ui.fpsEmptySub, "Open RivaTuner Statistics Server"); }
    else                         { lv_label_set_text(ui.fpsEmptyTitle, "No Active Game"); lv_label_set_text(ui.fpsEmptySub, "Launch a game to view metrics"); }
    return;
  }
  lv_obj_add_flag(ui.fpsEmptyBox, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(ui.fpsActiveBox, LV_OBJ_FLAG_HIDDEN);
  int idx = 0;
  for (uint8_t i = 0; i < snap.gameCount; i++) if (snap.games[i].pid == selectedFpsPid) { idx = i; break; }
  const FpsGameInfo& g = snap.games[idx];
  selectedFpsPid = g.pid;
  bool needIcon = (g.pid != uiLoadedPid) || (strcmp(g.iconHash, uiLoadedHash) != 0) ||
                  (iconUpdated && lv_obj_has_flag(ui.fpsIconImg, LV_OBJ_FLAG_HIDDEN));
  if (needIcon) {
    bool foundInCache = false;
    bool foundValid = false;
    if (xSemaphoreTake(dataMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
      sharedData.wantedIconPid = g.pid;
      strlcpy(sharedData.wantedIconHash, g.iconHash, sizeof(sharedData.wantedIconHash));
      for (int i = 0; i < iconCacheCount; i++) {
        if (iconCache[i].pid == g.pid && strcmp(iconCache[i].iconHash, g.iconHash) == 0) {
          foundInCache = true;
          iconCache[i].lastUsedSeq = ++iconLruCounter;
          if (iconCache[i].valid) {
            memcpy(uiIconBuf, iconCache[i].buf, GAME_ICON_BYTES);
            foundValid = true;
          }
          break;
        }
      }
      xSemaphoreGive(dataMutex);
    }
    if (foundValid) {
      uiLoadedPid = g.pid;
      strlcpy(uiLoadedHash, g.iconHash, sizeof(uiLoadedHash));
      lv_img_set_src(ui.fpsIconImg, &gameIconDsc);
      lv_obj_clear_flag(ui.fpsIconImg, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(ui.fpsIconFallback, LV_OBJ_FLAG_HIDDEN);
      lv_obj_invalidate(ui.fpsIconImg);
    } else {
      if (foundInCache) { uiLoadedPid = g.pid; strlcpy(uiLoadedHash, g.iconHash, sizeof(uiLoadedHash)); }
      else { uiLoadedPid = 0; uiLoadedHash[0] = '\0'; }
      lv_obj_add_flag(ui.fpsIconImg, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(ui.fpsIconFallback, LV_OBJ_FLAG_HIDDEN);
    }
  }
  lv_label_set_text(ui.fpsGameTitle, g.title);
  char subBuf[64];
  snprintf(subBuf, sizeof(subBuf), "Started: %s | Played: %s", g.start, g.dur);
  lv_label_set_text(ui.fpsGameSub, subBuf);
  lv_obj_clear_flag(ui.fpsSwitcherBox, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_width(ui.fpsGameTitle, 232);
  lv_obj_set_width(ui.fpsGameSub, 232);
  char sw[12];
  snprintf(sw, sizeof(sw), "%d/%d", idx + 1, snap.gameCount);
  lv_label_set_text(ui.fpsSwitchLbl, sw);
  lv_color_t navCol = (snap.gameCount > 1) ? COL_TEXT : COL_MUTED;
  lv_obj_set_style_text_color(lv_obj_get_child(ui.fpsBtnPrev, 0), navCol, 0);
  lv_obj_set_style_text_color(lv_obj_get_child(ui.fpsBtnNext, 0), navCol, 0);
  char buf[24];
  if (isfinite(g.fps)) {
    snprintf(buf, sizeof(buf), "%.0f", g.fps);
    lv_obj_set_style_text_color(ui.fpsTileVals[0], (g.fps >= 60.0f) ? themeVal() : ((g.fps >= 30.0f) ? COL_WARN_VAL : COL_CRIT_VAL), 0);
  } else { strcpy(buf, "--"); lv_obj_set_style_text_color(ui.fpsTileVals[0], COL_MUTED, 0); }
  lv_label_set_text(ui.fpsTileVals[0], buf);
  snprintf(buf, sizeof(buf), isfinite(g.low1) ? "%.0f" : "--", g.low1);               lv_label_set_text(ui.fpsTileVals[1], buf);
  snprintf(buf, sizeof(buf), isfinite(g.low01) ? "%.0f" : "--", g.low01);             lv_label_set_text(ui.fpsTileVals[2], buf);
  snprintf(buf, sizeof(buf), isfinite(g.frametime) ? "%.1f ms" : "--", g.frametime);  lv_label_set_text(ui.fpsTileVals[3], buf);
  snprintf(buf, sizeof(buf), isfinite(g.avg) ? "%.0f" : "--", g.avg);                 lv_label_set_text(ui.fpsTileVals[4], buf);
  snprintf(buf, sizeof(buf), isfinite(g.maxFps) ? "%.0f" : "--", g.maxFps);           lv_label_set_text(ui.fpsTileVals[5], buf);
  lv_label_set_text(ui.fpsTileVals[6], g.api); lv_obj_set_style_text_color(ui.fpsTileVals[6], themeVal(), 0);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssCpuLoad) ? "%.0f%%" : "--%%", snap.rtssCpuLoad); lv_label_set_text(ui.fpsTileVals[7], buf);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssCpuClk) ? "%.2f GHz" : "N/A", snap.rtssCpuClk); lv_label_set_text(ui.fpsTileVals[8], buf);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssGpuLoad) ? "%.0f%%" : "N/A", snap.rtssGpuLoad); lv_label_set_text(ui.fpsTileVals[9], buf);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssGpuTemp) ? "%.0f°C" : "N/A", snap.rtssGpuTemp); lv_label_set_text(ui.fpsTileVals[10], buf);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssGpuClk) ? "%.0f MHz" : "N/A", snap.rtssGpuClk); lv_label_set_text(ui.fpsTileVals[11], buf);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssGpuPwr) ? "%.0f W" : "N/A", snap.rtssGpuPwr);   lv_label_set_text(ui.fpsTileVals[12], buf);
  snprintf(buf, sizeof(buf), isfinite(snap.rtssGpuFan) ? "%.0f%%" : "N/A", snap.rtssGpuFan);   lv_label_set_text(ui.fpsTileVals[13], buf);
  if (isfinite(snap.rtssVramUsed) && isfinite(snap.rtssVramTotal)) snprintf(buf, sizeof(buf), "%.1f/%.0fG", snap.rtssVramUsed, snap.rtssVramTotal);
  else strcpy(buf, "N/A");
  lv_label_set_text(ui.fpsTileVals[14], buf);
  if (isfinite(snap.rtssRamUsed) && isfinite(snap.rtssRamPct)) snprintf(buf, sizeof(buf), "%.1fG (%.0f%%)", snap.rtssRamUsed, snap.rtssRamPct);
  else strcpy(buf, "--");
  lv_label_set_text(ui.fpsTileVals[15], buf);
  if (lastChartGamePid != g.pid) {
    lastChartGamePid = g.pid; lastFpsChartSeq = 0;
    memset(fpsChartHist, 0, sizeof(fpsChartHist)); fpsChartHistIdx = 0; fpsChartMaxY = 120;
    lv_chart_set_range(ui.fpsChart, LV_CHART_AXIS_PRIMARY_Y, 0, fpsChartMaxY);
    lv_chart_set_all_value(ui.fpsChart, ui.serFps, LV_CHART_POINT_NONE);
  }
  if (isfinite(g.fps) && snap.fpsSeq != lastFpsChartSeq) {
    lastFpsChartSeq = snap.fpsSeq;
    fpsChartHist[fpsChartHistIdx] = g.fps; fpsChartHistIdx = (fpsChartHistIdx + 1) % 30;
    float peak = 0.0f; for (int i = 0; i < 30; i++) if (fpsChartHist[i] > peak) peak = fpsChartHist[i];
    uint16_t tm = (peak > 1000.0f) ? 1600 : ((peak > 480.0f) ? 1000 : ((peak > 240.0f) ? 480 : ((peak > 120.0f) ? 240 : 120)));
    if (tm != fpsChartMaxY) { fpsChartMaxY = tm; lv_chart_set_range(ui.fpsChart, LV_CHART_AXIS_PRIMARY_Y, 0, fpsChartMaxY); }
    lv_chart_set_next_value(ui.fpsChart, ui.serFps, (lv_coord_t)roundf(g.fps));
  }
}
void updateUI() {
  uint32_t now = millis();
  if (gaugeSweepAtMs != 0 && (int32_t)(now - gaugeSweepAtMs) >= 0) { gaugeSweepAtMs = 0; lastRenderedSeq = 0; }
  if (powerFeedbackUntil != 0 && (int32_t)(now - powerFeedbackUntil) >= 0) { powerFeedbackUntil = 0; setPowerBtnVisual(CMD_IDLE); }
  if (lcdFeedbackUntil != 0 && (int32_t)(now - lcdFeedbackUntil) >= 0) { lcdFeedbackUntil = 0; if (!lcdSending) setLcdBtnVisual(CMD_IDLE, uiLcdKnown, uiLcdEnabled); }
  if (screenAsleep) return;
  bool modalOpen = isAnyModalOpen();
  TelemetryData& snap = uiSnap;
  bool sChg = false, fChg = false, iChg = false, pChg = false, lChg = false, lcChg = false, aChg = false;
  bool wOk = false; int8_t wRssi = -127;
  if (xSemaphoreTake(dataMutex, pdMS_TO_TICKS(5)) != pdTRUE) return;
  wOk = sharedData.wifiConnected;
  wRssi = sharedData.wifiRssi;
  if (sharedData.uiAlertSeq != lastAlertSeq) { aChg = true; lastAlertSeq = sharedData.uiAlertSeq; }
  if (!modalOpen) {
    if (sharedData.sampleSeq   != lastRenderedSeq) { sChg = true;  lastRenderedSeq = sharedData.sampleSeq; }
    if (sharedData.fpsSeq      != lastFpsSeq)      { fChg = true;  lastFpsSeq      = sharedData.fpsSeq; }
    if (sharedData.iconSeq     != lastIconSeq)     { iChg = true;  lastIconSeq     = sharedData.iconSeq; }
    if (sharedData.powerCmdSeq != lastPowerSeq)    { pChg = true;  lastPowerSeq    = sharedData.powerCmdSeq; }
    if (sharedData.lcdSeq      != lastLcdSeq)      { lChg = true;  lastLcdSeq      = sharedData.lcdSeq; }
    if (sharedData.lcdCmdSeq   != lastLcdCmdSeq)   { lcChg = true; lastLcdCmdSeq   = sharedData.lcdCmdSeq; }
  }
  if (sChg || fChg || iChg || pChg || lChg || lcChg || aChg) snap = sharedData;
  xSemaphoreGive(dataMutex);
  if (aChg) {
    updateBellBadgeUI(snap.rxErrUnread + snap.monErrUnread);
    if (ui.alertModal && ui.alertList) populateAlertModalList();
  }
  if (modalOpen) return;
  static uint32_t lastWifiUiMs = 0;
  static bool prevWifiOk = false;
  if (wOk != prevWifiOk || lastWifiUiMs == 0 || (uint32_t)(now - lastWifiUiMs) >= 1500UL) {
    prevWifiOk = wOk;
    lastWifiUiMs = now;
    int wLvl = 0;
    if (wOk) {
      if (wRssi >= -60)      wLvl = 4;
      else if (wRssi >= -70) wLvl = 3;
      else if (wRssi >= -80) wLvl = 2;
      else                   wLvl = 1;
    }
    updateWifiVisual(wLvl);
  }
  if (pChg)  { powerSending = false; setPowerBtnVisual(snap.powerCmdResult); powerFeedbackUntil = nonZeroDeadline(now + 1800); }
  if (lChg)  { uiLcdKnown = snap.lcdKnown; uiLcdEnabled = snap.lcdEnabled; if (!lcdSending && !lcdFeedbackUntil) setLcdBtnVisual(CMD_IDLE, uiLcdKnown, uiLcdEnabled); }
  if (lcChg) {
    lcdSending = false; uiLcdKnown = snap.lcdKnown; uiLcdEnabled = snap.lcdEnabled;
    if (snap.lcdCmdResult == CMD_ERR) { setLcdBtnVisual(CMD_ERR, uiLcdKnown, uiLcdEnabled); lcdFeedbackUntil = nonZeroDeadline(now + 2500); }
    else { lcdFeedbackUntil = 0; setLcdBtnVisual(CMD_IDLE, uiLcdKnown, uiLcdEnabled); }
  }
  if (fChg || iChg) updateFpsUI(iChg);
  if (!sChg) return;
  int cs = (snap.mcuOnline && snap.pcOnline) ? 2 : (snap.mcuOnline ? 1 : 0);
  if (cs != lastConnState) {
    lastConnState = cs;
    if (cs == 2)      { lv_obj_set_style_bg_color(ui.statusDot, themeVal(), 0); lv_obj_set_style_text_color(ui.statusLbl, themeVal(), 0); lv_label_set_text(ui.statusLbl, "PC ONLINE"); }
    else if (cs == 1) { lv_obj_set_style_bg_color(ui.statusDot, COL_WARN_VAL, 0); lv_obj_set_style_text_color(ui.statusLbl, COL_WARN_VAL, 0); lv_label_set_text(ui.statusLbl, "PC OFFLINE"); }
    else              { lv_obj_set_style_bg_color(ui.statusDot, COL_CRIT_VAL, 0); lv_obj_set_style_text_color(ui.statusLbl, COL_CRIT_VAL, 0); lv_label_set_text(ui.statusLbl, "MCU OFFLINE"); }
  }
  if (bootDone) {
    updateGaugeCard(CARD_CPU,  snap.cpuTemp,  TEMP_YELLOW,    TEMP_RED);
    updateGaugeCard(CARD_GPU,  snap.gpuTemp,  TEMP_YELLOW,    TEMP_RED);
    updateGaugeCard(CARD_CASE, snap.caseTemp, AMBIENT_YELLOW, AMBIENT_RED);
    updateGaugeCard(CARD_PWR,  snap.pcPower,  POWER_YELLOW,   POWER_RED);
  }
  char buf[32];
  bool pushChart = (snap.sampleSeq != lastChartSampleSeq);
  if (pushChart) lastChartSampleSeq = snap.sampleSeq;
  if (isfinite(snap.cpuTemp))  {
    snprintf(buf, sizeof(buf), "CPU: %.1f°C", snap.cpuTemp); lv_label_set_text(ui.legCpuLbl, buf);
    if (pushChart) lv_chart_set_next_value(ui.chart, ui.serCpu, (lv_coord_t)roundf(snap.cpuTemp));
  } else {
    lv_label_set_text(ui.legCpuLbl, "CPU: --.-°C");
    if (pushChart) lv_chart_set_next_value(ui.chart, ui.serCpu, LV_CHART_POINT_NONE);
  }
  if (isfinite(snap.gpuTemp))  {
    snprintf(buf, sizeof(buf), "GPU: %.1f°C", snap.gpuTemp); lv_label_set_text(ui.legGpuLbl, buf);
    if (pushChart) lv_chart_set_next_value(ui.chart, ui.serGpu, (lv_coord_t)roundf(snap.gpuTemp));
  } else {
    lv_label_set_text(ui.legGpuLbl, "GPU: --.-°C");
    if (pushChart) lv_chart_set_next_value(ui.chart, ui.serGpu, LV_CHART_POINT_NONE);
  }
  if (isfinite(snap.caseTemp)) {
    snprintf(buf, sizeof(buf), "Case: %.1f°C", snap.caseTemp); lv_label_set_text(ui.legCaseLbl, buf);
    if (pushChart) lv_chart_set_next_value(ui.chart, ui.serCase, (lv_coord_t)roundf(snap.caseTemp));
  } else {
    lv_label_set_text(ui.legCaseLbl, "Case: --.-°C");
    if (pushChart) lv_chart_set_next_value(ui.chart, ui.serCase, LV_CHART_POINT_NONE);
  }
}
void setup() {
  pinMode(BACKLIGHT_PIN, OUTPUT);
  digitalWrite(BACKLIGHT_PIN, LOW);
  Serial.begin(115200);
  analogReadResolution(12);
  if (BAT_ADC_PIN >= 0)   analogSetPinAttenuation(BAT_ADC_PIN, ADC_11db);
  if (CHG_SENSE_PIN >= 0) analogSetPinAttenuation(CHG_SENSE_PIN, ADC_11db);
  prefs.begin("repos_cfg", false);
  loadKnownOtaIps();
  currentBrightness = constrain((int)prefs.getUChar("bright", 100), 5, 100);
  accentRgb         = prefs.getULong("accentRgb", 0x45EB81) & 0xFFFFFFUL;
  mainBgRgb         = prefs.getULong("mainBgRgb", 0x060A13) & 0xFFFFFFUL;
  subBgRgb          = prefs.getULong("subBgRgb",  0x151F30) & 0xFFFFFFUL;
  uint8_t savedTab  = prefs.getUChar("activeTab", TAB_LIVE);
  activeTab         = (savedTab <= TAB_FPS) ? savedTab : TAB_LIVE;
  if (prefs.isKey("fpsMask32")) fpsMetricMask = prefs.getULong("fpsMask32", 0x1FFFFUL) & 0x1FFFFUL;
  else if (prefs.isKey("fpsMask")) {
    uint16_t om = prefs.getUShort("fpsMask", 0x1FFF) & 0x1FFF; uint32_t m = (om & 0xFF);
    if (om & (1 << 8)) m |= (1UL << 9); if (om & (1 << 9)) m |= (1UL << 10);
    if (om & (1 << 10)) m |= (1UL << 14); if (om & (1 << 11)) m |= (1UL << 15); if (om & (1 << 12)) m |= (1UL << 16);
    fpsMetricMask = m | (1UL << 8) | (1UL << 11) | (1UL << 12) | (1UL << 13);
  } else fpsMetricMask = 0x1FFFFUL;
  if (fpsMetricMask == 0) fpsMetricMask = 0x1FFFFUL;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(BACKLIGHT_PIN, 5000, 8);
#else
  ledcSetup(0, 5000, 8); ledcAttachPin(BACKLIGHT_PIN, 0);
#endif
  setBacklightRaw(0);
  lcd.init();
  lcd.setRotation(1);
  lcd.fillScreen(0x0000);
  lv_init();
  size_t bufPixels = 480 * 20;
  buf1 = (lv_color_t*)heap_caps_malloc(bufPixels * sizeof(lv_color_t), MALLOC_CAP_DMA);
  buf2 = (lv_color_t*)heap_caps_malloc(bufPixels * sizeof(lv_color_t), MALLOC_CAP_DMA);
  if (!buf1 || !buf2) {
    if (buf1) free(buf1); if (buf2) free(buf2); bufPixels = 480 * 14;
    buf1 = (lv_color_t*)heap_caps_malloc(bufPixels * sizeof(lv_color_t), MALLOC_CAP_DMA);
    buf2 = (lv_color_t*)heap_caps_malloc(bufPixels * sizeof(lv_color_t), MALLOC_CAP_DMA);
  }
  if (!buf1 || !buf2) { Serial.println("LVGL DMA buffer alloc failed!"); while (true) delay(1000); }
  lv_disp_draw_buf_init(&draw_buf, buf1, buf2, bufPixels);
  size_t free8 = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  uint8_t wantCache = (free8 >= 90000) ? ICON_CACHE_SIZE : 2;
  while (wantCache > 0) {
    iconCache = (IconCacheEntry*)heap_caps_calloc(wantCache, sizeof(IconCacheEntry), MALLOC_CAP_8BIT);
    if (iconCache) { iconCacheCount = wantCache; break; }
    wantCache /= 2;
  }
  Serial.printf("DMA px: %u | Icon cache: %u | Free heap: %u\n",
                (unsigned)bufPixels, iconCacheCount, (unsigned)ESP.getFreeHeap());
  static lv_disp_drv_t disp_drv; lv_disp_drv_init(&disp_drv);
  disp_drv.hor_res = 480; disp_drv.ver_res = 320; disp_drv.flush_cb = my_disp_flush; disp_drv.draw_buf = &draw_buf;
  lv_disp_drv_register(&disp_drv);
  static lv_indev_drv_t indev_drv; lv_indev_drv_init(&indev_drv);
  indev_drv.type = LV_INDEV_TYPE_POINTER; indev_drv.read_cb = my_touchpad_read;
  lv_indev_drv_register(&indev_drv);
  bootStartMs = millis();
  buildUI();
  lv_refr_now(NULL);
  for (int b = 0; b <= (int)currentBrightness; b += 5) {
    setBacklightRaw((uint8_t)b);
    delay(8);
  }
  setBacklightRaw(currentBrightness);
  dataMutex = xSemaphoreCreateMutex();
  prefsMutex = xSemaphoreCreateMutex();
  lastTouchActivityMs = millis();
  pcOfflineSinceMs    = millis();
  esp_reset_reason_t rr = esp_reset_reason();
  if (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT ||
      rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT || rr == ESP_RST_BROWNOUT) {
    char rbuf[24];
    snprintf(rbuf, sizeof(rbuf), "Reset code: %d", (int)rr);
    pushMonEvent(MERR_MON_ABNORMAL_RST, rbuf);
  }
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t twdt_cfg = {
    .timeout_ms = 30000,
    .idle_core_mask = 0,
    .trigger_panic = true
  };
  if (esp_task_wdt_reconfigure(&twdt_cfg) == ESP_ERR_INVALID_STATE) {
    esp_task_wdt_init(&twdt_cfg);
  }
#else
  esp_task_wdt_init(30, true);
#endif
  esp_task_wdt_add(NULL);
  xTaskCreatePinnedToCore(networkTask, "NetTask", 10240, NULL, 1, NULL, 0);
}
void updateAutoDim() {
  if (!bootDone || isAnyModalOpen()) return;
  uint32_t now = millis();
  if (screenAsleep) {
    if (autoAsleep && dataMutex && xSemaphoreTake(dataMutex, 0) == pdTRUE) {
      bool pcUp = (sharedData.mcuOnline && sharedData.pcOnline);
      xSemaphoreGive(dataMutex);
      if (pcUp) {
        wakeScreen();
        pcOfflineSinceMs = now;
      }
    }
    return;
  }

  if ((uint32_t)(now - lastTouchActivityMs) >= 300000UL) {
    lastTouchActivityMs = now - 300000UL;
  }
  if (lastConnState == 2) {
    pcOfflineSinceMs = now;
    if (autoDimmed) {
      autoDimmed = false;
      setBacklightRaw(currentBrightness);
    }
    return;
  }
  if ((uint32_t)(now - pcOfflineSinceMs) >= 300000UL) {
    pcOfflineSinceMs = now - 300000UL;
  }
  if (((uint32_t)(now - lastTouchActivityMs) < 300000UL) ||
      ((uint32_t)(now - pcOfflineSinceMs) < 300000UL)) {
    return;
  }
  autoAsleep = true;
  sleepScreen();
}
void loop() {
  esp_task_wdt_reset();
  if (otaInProgress) {
    delay(10);
    return;
  }
  static uint32_t lastTickMs = 0, lastMaintChkMs = 0;
  uint32_t now = millis();
  if (lastTickMs == 0) lastTickMs = now;
  uint32_t el = now - lastTickMs;
  if (el > 0) { lv_tick_inc(el); lastTickMs = now; }
  lv_timer_handler();
  updateSplash(); updateClock(); updateBattery(); updateUI(); updateAutoDim();

  if (now - lastMaintChkMs >= 10000UL) {
    lastMaintChkMs = now;
    time_t nowSec = time(nullptr);
    if (nowSec > 1700000000 && getUptimeSeconds() >= 30ULL * 86400ULL) {
      struct tm tmInfo; localtime_r(&nowSec, &tmInfo);
      if (tmInfo.tm_hour == 4 && tmInfo.tm_min == 0 && !isAnyModalOpen() && lastConnState != 2) {
        Serial.println(F("[MAINT] 30-day scheduled clean reboot"));
        delay(100);
        ESP.restart();
      }
    }
  }
  delay(screenAsleep ? 35 : 5);
}
