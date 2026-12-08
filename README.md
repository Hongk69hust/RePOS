<div align="center">

# ⌘ RePOS — Remote Power Operation & SCADA

**Wireless PC Power Control, Real-Time Hardware Telemetry, RTSS Gaming Monitor & Automated Windows Hub**

[![Download V3](https://img.shields.io/badge/Download-RePOS_setup.exe%20(V3)-22c55e?style=for-the-badge&logo=windows)](https://github.com/Hongk69hust/RePOS/releases/latest)
[![MCU](https://img.shields.io/badge/MCU-ESP32%20DevKit%20V1%20(WROOM--32)%20%2B%20ESP8266-blue?style=for-the-badge&logo=espressif)](#)
[![UI](https://img.shields.io/badge/LVGL-8.3.11%20%2B%20LovyanGFX-38bdf8?style=for-the-badge)](#)
[![Core](https://img.shields.io/badge/ESP32%20Core-3.x%20(64--bit%20time__t)-orange?style=for-the-badge)](#)
[![License](https://img.shields.io/badge/License-MIT-yellow?style=for-the-badge)](LICENSE)

*Solo project by **Chu Xuan Hong (Chu Xuân Hồng)***

</div>

---

## Showcase

<p align="center">
  <img src="docs/Monitor.jpg" width="48%" alt="RePOS 3.5-inch Touch Monitor" />
  <img src="docs/Web%20dashboard.jpg" width="48%" alt="RePOS Web SCADA Dashboard" />
</p>
<p align="center">
  <img src="docs/RePOS%20app.jpg" width="48%" alt="RePOS V3 Windows Desktop Hub" />
  <img src="docs/RePOS%20telemetry%20web.jpg" width="48%" alt="RePOS Local Telemetry Web Hub" />
</p>
<p align="center">
  <img src="docs/Receiver.jpg" width="48%" alt="ESP32 Receiver Installed in PC Case" />
  <img src="docs/Sender.jpg" width="48%" alt="ESP8266 Key-Switch Wireless Sender" />
</p>

### Demo Video

https://github.com/user-attachments/assets/2dea6923-a362-48e8-bbd1-1ba16b483eea

[![Watch Demo on YouTube](https://img.shields.io/badge/YouTube-Watch%20in%20HD%20(Shorts)-FF0000?style=for-the-badge&logo=youtube)](https://www.youtube.com/shorts/Dwcu6_AF_p4)

---

## Concept & Evolution

**RePOS** (*Remote Power Operation & SCADA*) started from a simple goal: toggling my PC's power wirelessly without settling for a basic RF switch. Instead, I built a small-scale PC SCADA & real-time alert ecosystem using spare microcontrollers—monitoring power, temperatures, voltages, fan speeds, case pressure, and estimating real AC wall power using non-linear PSU load-efficiency curves.

> **Note:** This project uses my personal PC as the test load, but the firmware and desktop hub are modular—you can adapt and fine-tune thresholds, PSU efficiency curves, and UI settings for any desktop build.

### Ecosystem Progression (`V1` → `V2` → `V3`)

- **V1 — Wireless Sender + Receiver & Web SCADA Dashboard**
  - Originally prototyped on ESP8266 with VBScript + Task Scheduler; **upgraded Receiver to ESP32 DevKit V1 (ESP-WROOM-32)** for rock-solid 24/7 uptime (zero heap fragmentation, Task Watchdog, I2C bus recovery).
  - **Sender (ESP8266):** Uses `LIGHT_SLEEP_T` instead of Deep Sleep (eliminating the need for a second manual wake button) paired with a physical key-switch & early-press ISR latch, transmitting 8-byte authenticated `ESP-NOW` packets.
  - **Receiver (ESP32 DevKit V1):** Triggers an opto-isolated relay (`0.6s` pulse) to toggle `PWR_SW`, reads BMP280 case temperature/pressure, cycles a 16x2 I2C LCD, computes non-linear AC power, and hosts a password-protected Web SCADA Dashboard + Web OTA.
- **V2 — Portable 3.5" Touchscreen Monitor (ESP32 DevKit V1 + ST7796 + GT911)**
  - Wireless console powered by an **ESP32 DevKit V1 (ESP-WROOM-32)** running **LVGL 8.3.11** + **LovyanGFX** and backed by an external 5V 3A UPS (`2x 18650`).
  - Features Live Arc Gauges, a 60s Thermal History Chart, **RTSS Gaming FPS Dashboard** (1% Low, 0.1% Low, Frametime, VRAM/RAM, Clocks, Game Icons), synced Alert Bell, customizable RGB themes, Sleep/Wake, Auto-Dim, and calibrated battery telemetry.
- **V3 — Windows Telemetry Hub & One-Click Installer (`RePOS_setup.exe`)**
  - Replaces manual V1 scripts with a native **PySide6 Desktop App** + **Local Web Hub (`:5055`)** + **System Tray daemon**.
  - Bundles LibreHardwareMonitor 0.9.6 engine (`PCMonitorSender.exe`), `PawnIO` driver, optional `RTSS` auto-setup, firewall rules, EcoQoS power-throttling opt-out, and sleep/wake recovery in a single Inno Setup installer.

---

## Engineering Highlights (Multi-Decade 24/7 Architecture)

Both ESP32 nodes are engineered beyond hobby prototypes for continuous **24/7/365 multi-decade reliability**:

- **Post-2038 & Rollover-Proof Timing:**
  - Enforces **ESP32 Board Core 3.x** (`static_assert(sizeof(time_t) >= 8)`) for 64-bit `time_t` past the Year 2038.
  - Receiver uses 64-bit hardware `esp_timer_get_time()` (`int64_t` ms / `uint64_t` s — overflow-free for 292,000+ years).
  - Monitor uses rollover-safe unsigned `millis()` arithmetic, non-zero future deadline clamping, and idle-timer clamping past 49.7-day `uint32_t` boundaries.
- **Dual-Core FreeRTOS Isolation & Zero-Tear DMA Graphics (Monitor):**
  - **Core 0** isolates Wi-Fi, HTTP polling, RTSS game icon fetching, NTP/HTTP time sync, and the OTA WebServer (`WebTask`).
  - **Core 1** is dedicated strictly to **LVGL 8.3.11** UI rendering (`480×20` dual ping-pong DMA buffers at `40 MHz` SPI) and GT911 touch polling.
  - `36×36` RGB565 game icons are cached in an LRU slot cache; OTA uploads automatically pause Core 0 polling and Core 1 rendering, feed the WDT per chunk, and auto-abort if stalled >20s.
- **Zero-Allocation Streaming & Flash Wear Protection:**
  - Receiver streams `10 KB` JSON payloads directly from static buffers into TCP (`writeClientAll`) with `TCP_NODELAY` (`enableDelay(false)`) and strips noisy Nuvoton motherboard sensors on the fly.
  - `WiFi.persistent(false)` + dirty-checked NVS writes (`memcmp` before `prefs.putBytes`) prevent NVS Flash wear across multi-year Wi-Fi reconnect cycles.
- **Self-Healing Watchdogs & Hardware Longevity:**
  - Multi-task **ESP-IDF Task Watchdogs** (`15s` Receiver / `30s` Monitor), 3-minute Wi-Fi dead-link recovery, heap fragmentation watchdogs (`ESP.getMaxAllocHeap()`), 9-clock I2C bus recovery on BMP280/LCD lockups, abnormal reset logging (`esp_reset_reason()`), and 30-day idle maintenance reboots.
  - **Auto-Dim Backlight Longevity:** Monitor automatically dims to `15%` PWM when the PC stays offline and untouched for 5 minutes, extending ST7796 backlight LED lifespan beyond 10 years.
- **Physics-Calibrated Models & LAN Security:**
  - **Non-Linear AC Power Estimation:** 12-point piecewise PSU load-efficiency curve converting CPU + GPU + subsystem DC draw into AC wall wattage.
  - **Smart UPS Fuel Gauge:** 21-sample median-trimmed ADC filter + EMA smoothing + real-time PWM backlight sag compensation + CV-phase (`4.18V` 3-minute hold) anti-bounce logic.
  - **Defense-in-Depth Security:** `HttpOnly` session cookies, 5-attempt 15s brute-force lockout, static IP allowlists (`/data`, `/summary`), `X-Sender-Key` header verification, 8-byte ESP-NOW secret, and OTA unknown-IP audit alerts.

---

## System Architecture

```mermaid
flowchart LR
    SND["ESP8266 Sender<br/>Key-Switch + Light Sleep"]
    PC["Windows PC (RePOS V3 App)<br/>LHM 0.9.6 + RTSS Bridge (:5055)"]
    RX["ESP32 DevKit V1 Receiver (.115)<br/>24/7 Core + BMP280 + 16x2 LCD + Relay"]
    MON["ESP32 DevKit V1 Monitor (.116)<br/>3.5-inch ST7796 + GT911 + 5V UPS"]
    WEB["Web SCADA Dashboard<br/>Browser (LAN Auth)"]

    SND -->|"ESP-NOW Ch.8 (8-byte Secret)"| RX
    PC -->|"POST /data (1s)"| RX
    RX -->|"0.6s Pulse (Y-Splitter)"| PC
    MON -->|"GET /summary, /events + POST /pc/power, /lcd/control"| RX
    MON -->|"GET /fps, /icon?pid=..."| PC
    WEB -->|"Cookie Auth + /api, /health, /update"| RX
    WEB -->|"Monitor OTA"| MON
```

---

## Repository Structure

```text
RePOS Ecosystem/
├── Firmware/
│   ├── Receiver/       # ESP32 DevKit V1 (WROOM-32) 24/7 Receiver + Web SCADA Dashboard
│   ├── Monitor/        # ESP32 DevKit V1 (WROOM-32) 3.5" ST7796 + GT911 Monitor (LVGL 8.3.11)
│   └── Sender/         # ESP8266 Key-Switch + Forced Light Sleep ESP-NOW Sender
├── RePOS app/          # V3 Python Telemetry Hub, Inno Setup script (.iss) & icon
├── Hardware/           # 3D-printed enclosure files (STL/STEP)
├── Diagram/            # Wiring schematics & architecture diagrams
├── docs/               # Project screenshots & media
├── .gitignore
└── README.md
```

---

## Hardware Wiring & Schematics

### 1. Receiver — ESP32 DevKit V1 (ESP-WROOM-32)

```text
PC Motherboard USB 2.0 Header (5VSB)
  ├── +5V ──────────────► ESP32 VIN (or 5V pin) + 470uF/1000uF Low-ESR Cap + 100nF to GND
  └── GND ──────────────► ESP32 GND (Common Ground)

ESP32 DevKit V1 (WROOM-32)
  ├── GPIO 21 (SDA) ──┬──► 16x2 I2C LCD (0x27) SDA
  │                   └──► BMP280 (0x76/0x77) SDA
  ├── GPIO 22 (SCL) ──┬──► 16x2 I2C LCD (0x27) SCL
  │                   └──► BMP280 (0x76/0x77) SCL
  ├── 3V3 / 5V        ───► BMP280 VCC (3.3V!) & I2C LCD VCC (5V)
  └── GPIO 26         ───► Opto-Relay Module IN (Active-HIGH/LOW configurable)
                             ├── COM ──┐
                             └── NO  ──┴──► Parallel Y-Splitter to Motherboard PWR_SW Header
```

| Peripheral | Signal | ESP32 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **16x2 I2C LCD** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | I2C Address `0x27`, powered from `5V` |
| **BMP280 Sensor** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | I2C Address `0x76` or `0x77`, powered strictly from `3.3V` |
| **Opto-Relay (`PWR_SW`)** | `IN` | `GPIO 26` | `600ms` pulse (`RELAY_OFF` written before `pinMode`) |
| **5V Power Input** | `VIN` / `GND` | `VIN` / `GND` | Powered from Motherboard `5VSB` header; add `470uF` cap for 24/7 brownout protection |

---

### 2. Monitor — ESP32 DevKit V1 (ESP-WROOM-32) + 3.5" ST7796 + GT911 + 5V UPS

```text
LX-2BUPS (2x 18650 Parallel)
  ├── 5V Out (+) ───────► ESP32 VIN + ST7796 VCC (5V)   [NEVER connect 5V to VBAT!]
  ├── GND (-)    ───────► ESP32 GND + ST7796 GND
  ├── Battery (+) ──────► 100kΩ ──┬──► GPIO 39 (VN) [BAT_ADC_PIN]
  │                               ├──► 100kΩ ──► GND
  │                               └──► 100nF Ceramic Cap ──► GND
  └── 5V Input/USB (+) ─► Divider (e.g., 100kΩ + 68kΩ → ~2.0V) ──► GPIO 36 (VP) [CHG_SENSE_PIN]
                                   └── Pull-down Resistor to GND (GPIO 36 has no internal pull-down)
```

| Peripheral | Signal | ESP32 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **ST7796 TFT (VSPI)** | `SCLK` / `MOSI` / `MISO` | `18` / `23` / `19` | 40 MHz SPI + DMA (`480×320` Landscape, `setRotation(1)`) |
| **ST7796 Control** | `DC` / `CS` / `RST` / `BL` | `2` / `15` / `4` / `27` | `5 kHz` 8-bit PWM Backlight on `GPIO 27` |
| **GT911 Touch (I2C1)** | `SDA` / `SCL` / `INT` / `RST` | `21` / `22` / `32` / `33` | `200 kHz` I2C Bus 1 |
| **Battery Voltage** | `BAT_ADC_PIN` | `GPIO 39 (VN)` | ADC1 (Wi-Fi safe); 1:1 divider (`100kΩ + 100kΩ`) + `100nF` cap to GND |
| **Charger Sense** | `CHG_SENSE_PIN` | `GPIO 36 (VP)` | ADC1 (Wi-Fi safe); divided 5V input (`> 1.35V` & `< 3.3V`) |

> **Optional Standalone Mode:** If you do not solder the battery/charger divider circuits, set `#define BAT_ADC_PIN -1` and `#define CHG_SENSE_PIN -1` in `Monitor.ino` (or leave them floating and the auto-validation filter will display `--%`).

---

### 3. Sender — ESP8266 NodeMCU / D1 Mini

| Peripheral | Signal | ESP8266 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **Push Button + Key Switch** | `BUTTON_PIN` | `GPIO 14 (D5)` | Active LOW (`INPUT_PULLUP`); wire push button in series with key-switch to `GND` |

---

## What You Need To Do & Critical Warnings

Before building or flashing **RePOS**, review every checklist item below to prevent hardware damage or intermittent drops:

### 1. Network & Router Requirements
- **Lock 2.4 GHz Wi-Fi Channel to Channel 8:** Do **not** leave your router's 2.4 GHz channel on *Auto*. If the router hops channels after a reboot, `ESP-NOW` between Sender and Receiver stops working (`ERR_RX_ESPNOW_CH`).
- **Assign Static IPs:**
  - Reserve a static LAN IP for your **Windows PC** (default: `192.168.1.12`) in your router DHCP table or Windows adapter.
  - Ensure `local_IP`, `gateway`, `subnet`, `pcAllowedIP`, `monitorAllowedIP`, and `RTSS_PC_URL` in both `Receiver.ino` and `Monitor.ino` match your subnet (defaults: Router `.1`, PC `.12`, Receiver `.115`, Monitor `.116`).

### 2. Security & Credentials (Mandatory)
- **Change All Default Credentials:** Before flashing, customize `WIFI_SSID`, `WIFI_PASS`, `WEB_AUTH_PASS` (Receiver Web UI & OTA), `OTA_USER` / `OTA_PASS` (Monitor OTA), and `SENDER_API_KEY`.
- **Change ESP-NOW Secret Key:** Update `ESPNOW_SECRET[8]` (Receiver) and `SECRET_TOKEN[8]` (Sender) to the **exact same 8 random bytes** so nobody nearby can trigger your PC power switch.

### 3. Hardware, BIOS & Power Safety
- **BIOS USB Standby Power (`5VSB`):** Power the Receiver from an internal motherboard USB header (never a PCIe x1 slot) so it stays powered while the PC is off. **Enable USB Standby Power / disable ErP Ready** in BIOS, and verify `+5V` and `GND` polarity with a **multimeter** before plugging in!
- **Relay Polarity (`RELAY_ON` / `RELAY_OFF`):** Verify whether your opto-relay module is **Active-HIGH** or **Active-LOW** and update `#define RELAY_OFF` / `RELAY_ON` in `Receiver.ino`. Inverted polarity will hold `PWR_SW` down and force-shutdown your PC!
- **`PWR_SW` Y-Splitter Cable:** Wire the relay (`COM` & `NO`) in **parallel** with your PC case's physical power button so both remote and manual switches work.
- **Monitor `VIN` vs `VBAT` Warning:** Connect the 5V output of your UPS (`LX-2BUPS`) strictly to **`VIN`**—**NEVER** plug 5V into `VBAT` (which only accepts a 3.7V–4.2V Li-ion cell).
- **3.3V ADC Limit:** ESP32 GPIOs are **not 5V tolerant**. Always divide `BAT_ADC_PIN` and `CHG_SENSE_PIN` below `3.3V`, and calibrate `BAT_DIVIDER_RATIO` in `Monitor.ino` against a multimeter (`2.0 * (Actual_V / Serial_batFilteredV)`).

### 4. PSU Efficiency Calibration
- Update `PSU_RATED_WATTS`, `OTHER_DC_WATTS`, `PSU_LOAD_POINTS[]`, and `PSU_EFF_POINTS[]` in `Receiver.ino` to match your own power supply rating and 80 PLUS efficiency curve for accurate AC wall wattage estimates.

---

## Step-by-Step Build & Installation Guide

### Step 1 — Configure Arduino IDE & Libraries

1. **Install Board Packages (Boards Manager):**
   - **ESP32:** **`esp32` by Espressif Systems — Version `3.x`** *(Required! Enforces 64-bit `time_t` for post-2038 readiness and ESP-IDF 5.x Wi-Fi/TWDT APIs)*.
   - **ESP8266 (Sender only):** `esp8266` by ESP8266 Community.
2. **Install Libraries (Library Manager):**
   - `ArduinoJson` (**v7.x** — works for both Monitor and Receiver)
   - `LiquidCrystal_I2C` (Receiver)
   - `Adafruit BMP280 Library` (Receiver)
   - `LovyanGFX` (Monitor)
   - `lvgl` (**v8.3.11** — *strictly use v8.3.x; do NOT install v9.x*)

---

### Step 2 — Configure `lv_conf.h` for LVGL 8.3.11 (Monitor)

Copy `lv_conf_template.h` inside `Documents/Arduino/libraries/lvgl/` to `Documents/Arduino/libraries/lv_conf.h` (one level up, inside `libraries/`), change the top `#if 0` to `#if 1`, and ensure these exact settings are configured:

```c
/* Enable lv_conf.h */
#if 1

/* Color settings */
#define LV_COLOR_DEPTH     16
#define LV_COLOR_16_SWAP   0   /* Or 1; Monitor.ino handles both via #if LV_COLOR_16_SWAP */

/* Memory management — 48 KB recommended for 3 tabs + modals (~77 KB system heap still free) */
#define LV_MEM_CUSTOM      0
#define LV_MEM_SIZE        (48U * 1024U)

/* Tick source — Monitor.ino calls lv_tick_inc() manually in loop() */
#define LV_TICK_CUSTOM     0

/* Montserrat fonts required by Monitor.ino */
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_22 1
#define LV_FONT_MONTSERRAT_28 1

/* Widgets used in Monitor UI */
#define LV_USE_ARC    1
#define LV_USE_BAR    1
#define LV_USE_BTN    1
#define LV_USE_CHART  1
#define LV_USE_IMG    1
#define LV_USE_LABEL  1
#define LV_USE_SLIDER 1
```

> **Why `LV_MEM_SIZE (48U * 1024U)` and `LV_MEM_CUSTOM 0`?**
> Monitor's 3-tab UI (4 arc gauges + 60s chart + 16 FPS tiles + alert modal rows) uses ~30–32 KB of LVGL object memory. Setting `48 KB` prevents modal allocation failures while leaving ~77 KB of system DRAM free for Wi-Fi, HTTP, and OTA.

---

### Step 3 — Flash the Firmware

1. **ESP32 Settings (Apply to BOTH Receiver & Monitor):**
   - **Board:** `DOIT ESP32 DEVKIT V1` or `ESP32 Dev Module`
   - **Partition Scheme:** **`Minimal SPIFFS (1.9MB APP with OTA / 190KB SPIFFS)`** *(Required so OTA fits cleanly alongside LVGL + LovyanGFX + Wi-Fi)*
   - **Upload Speed:** `921600` (or `460800` if unstable)
2. Edit Wi-Fi, static IP, passwords, and hardware pin/relay settings in `Receiver.ino`, `Monitor.ino`, and `Sender.ino`.
3. Flash all three boards via USB for the first time.
4. Future ESP32 firmware updates can be uploaded wirelessly via browser at `http://192.168.1.115/update` (Receiver) or `http://192.168.1.116/update` (Monitor) by exporting a `.bin` file (`Sketch → Export Compiled Binary` / `Ctrl+Alt+S`).

---

### Step 4 — Install Windows Companion Hub (V3)

1. Download **`RePOS_setup.exe`** from [**GitHub Releases**](https://github.com/Hongk69hust/RePOS/releases/latest) and run it as **Administrator**.
   - *Note:* Windows SmartScreen may prompt because the installer is unsigned, and the `PawnIO` kernel driver requires Administrator privileges to read CPU/GPU hardware sensors. Full Python & Inno Setup source code is included in `RePOS app/` to inspect or rebuild it yourself.
2. The installer automatically configures:
   - `PawnIO` hardware sensor driver & LibreHardwareMonitor 0.9.6 engine
   - Optional **RivaTuner Statistics Server (RTSS)** (required for live gaming FPS, frametimes & game icons)
   - Windows Firewall inbound rule for TCP port **`5055`**, EcoQoS throttling opt-out, & Task Scheduler auto-start
3. Open **RePOS — Telemetry Hub** from the system tray, enter your Receiver URL (`http://192.168.1.115/data`), check **Send**, and click **Save**.

---

<details>
<summary><strong>Alert Codes Reference (Receiver 1–11 & Monitor 100–104)</strong></summary>

| Code | Source | Description |
| :--- | :--- | :--- |
| `1` | Receiver | Watchdog / Exception / Brownout reboot |
| `2` | Receiver | Receiver Wi-Fi dropped |
| `3` | Receiver | BMP280 sensor read failed |
| `4` | Receiver | Receiver low heap (`< 16 KB` max block) |
| `5` | Receiver | Incoming `/data` JSON rejected (`413` / `503`) |
| `6` | Receiver | Wi-Fi channel mismatch (not Channel 8) |
| `7` | Receiver | PC telemetry stale (`> 8s`) |
| `8` | Receiver | CPU or GPU temperature critical (`>= 95°C`) |
| `9` | Receiver | PC DC power critical (`>= 900W`) |
| `10` | Receiver | Device logged in to Web Dashboard |
| `11` | Receiver | 5+ failed login attempts (locked 15s) |
| `100` | Monitor | Monitor cannot reach Receiver (`.115` offline) |
| `101` | Monitor | PC RTSS FPS bridge (`.12:5055`) offline |
| `102` | Monitor | New IP authenticated on Monitor OTA (`/update`) |
| `103` | Monitor | 5 consecutive failed OTA login attempts on Monitor |
| `104` | Monitor | Monitor unexpected reboot (WDT / Panic / Brownout) |

</details>

---

## Roadmap & Future Plans

- [x] **V1:** ESP32 DevKit V1 24/7 Receiver, Web SCADA Dashboard, ESP8266 Key-Switch Sender
- [x] **V2:** Portable 3.5" ST7796 + GT911 Touch Monitor (ESP32 DevKit V1 + LVGL 8.3.11) + RTSS FPS + UPS Telemetry
- [x] **V3:** Native Windows Telemetry Hub App & Automated `.exe` Installer

---

## Author & License

- **Author:** Chu Xuan Hong (Chu Xuân Hồng) — [GitHub](https://github.com/Hongk69hust)
- **License:** [MIT License](LICENSE) — *This is a personal SCADA/monitoring build, not an industrial SCADA system.*