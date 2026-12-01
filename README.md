<div align="center">

# ⌘ RePOS Ecosystem — Remote Power Operation & SCADA

**Wireless PC Power Control, Real-Time Hardware Telemetry, RTSS Gaming Monitor & Automated Windows Hub**

[![Download V3](https://img.shields.io/badge/Download-RePOS_setup.exe%20(V3)-22c55e?style=for-the-badge&logo=windows)](https://github.com/Hongk69hust/RePOS/releases/latest)
[![Platform](https://img.shields.io/badge/MCU-ESP32%20%2B%20ESP8266-blue?style=for-the-badge&logo=espressif)](#)
[![UI](https://img.shields.io/badge/Display-LVGL%208%20%2B%20LovyanGFX-38bdf8?style=for-the-badge)](#)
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

<div align="center">

### Demo Video
[![Watch Demo on YouTube](https://img.shields.io/badge/YouTube-Watch%20Demo%20Video-FF0000?style=for-the-badge&logo=youtube)](https://www.youtube.com/shorts/Dwcu6_AF_p4)

<a href="https://www.youtube.com/shorts/Dwcu6_AF_p4">
  <img src="https://img.youtube.com/vi/Dwcu6_AF_p4/hqdefault.jpg" width="360" alt="RePOS Ecosystem Demo Video" />
</a>

</div>
---

## Concept & Evolution

**RePOS** (*Remote Power Operation & SCADA*) started from a simple goal: toggling my PC's power wirelessly without settling for a basic RF switch. Instead, I built a small-scale PC SCADA & real-time alert ecosystem using spare microcontrollers—monitoring power, temperatures, voltages, fan speeds, case pressure, and estimating real AC wall power using non-linear PSU load-efficiency curves.

> **Note:** This project uses my personal PC as the test load, but the firmware and desktop hub are modular—you can adapt and fine-tune thresholds, PSU efficiency curves, and UI settings for any desktop build.

### Ecosystem Progression (`V1` → `V2` → `V3`)

- **V1 — Wireless Sender + Receiver & Web SCADA Dashboard**
  - Originally built on ESP8266 with VBScript + Task Scheduler; later **upgraded to ESP32** for rock-solid 24/7 uptime (zero heap fragmentation, Task Watchdog, I2C bus recovery).
  - **Sender (ESP8266):** Uses `LIGHT_SLEEP_T` instead of Deep Sleep (eliminating the need for a second manual wake button) paired with a physical key-switch & early-press ISR latch, transmitting 8-byte authenticated `ESP-NOW` packets.
  - **Receiver (ESP32):** Triggers an opto-isolated relay (`0.6s` pulse) to toggle `PWR_SW`, reads BMP280 case temperature/pressure, cycles a 16x2 I2C LCD, computes non-linear AC power, and hosts a password-protected Web SCADA Dashboard + Web OTA.
- **V2 — Portable 3.5" Touchscreen Monitor (ESP32 + ST7796 + GT911)**
  - Wireless console built with **LVGL 8.3.11** + **LovyanGFX** and powered via an external 5V 3A UPS (`2x 18650`).
  - Features Live Arc Gauges, a 60s Thermal History Chart, **RTSS Gaming FPS Dashboard** (1% Low, 0.1% Low, Frametime, VRAM/RAM, Clocks, Game Icons), synced Alert Bell, customizable RGB themes, Sleep/Wake, and calibrated battery telemetry.
- **V3 — Windows Telemetry Hub & One-Click Installer (`RePOS_setup.exe`)**
  - Replaces manual V1 scripts with a native **PySide6 Desktop App** + **Local Web Hub (`:5055`)** + **System Tray daemon**.
  - Bundles LibreHardwareMonitor 0.9.6 engine (`PCMonitorSender.exe`), `PawnIO` driver, optional `RTSS` auto-setup, firewall rules, EcoQoS power-throttling opt-out, and sleep/wake recovery in a single Inno Setup installer.

---


## System Architecture
```mermaid
flowchart LR
    SND["ESP8266 Sender<br/>Key-Switch + Light Sleep"]
    PC["Windows PC (RePOS V3 App)<br/>LHM 0.9.6 + RTSS Bridge (:5055)"]
    RX["ESP32 Receiver (.115)<br/>24/7 Core + BMP280 + 16x2 LCD + Relay"]
    MON["ESP32 Touch Monitor (.116)<br/>3.5-inch ST7796 + GT911 + 5V UPS"]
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
│   ├── Receiver/       # ESP32 24/7 Hardened Receiver + Web SCADA Dashboard
│   ├── Monitor/        # ESP32 3.5" ST7796 + GT911 Touch Monitor (LVGL 8.3.11)
│   └── Sender/         # ESP8266 Key-Switch + Forced Light Sleep ESP-NOW Sender
├── RePOS app/          # V3 Python Telemetry Hub, Inno Setup script (.iss) & icon
├── Hardware/           # 3D-printed enclosure files (STL/STEP)
├── Diagram/            # Wiring schematics & architecture diagrams
├── docs/               # Project screenshots & media
├── .gitignore
└── README.md
```

---

## What You Need To Do & Important Warnings

Before building or deploying **RePOS** on your own PC, carefully read the checklist below to avoid hardware damage or connection issues:

### 1. Network & Router Requirements
- **Lock 2.4 GHz Wi-Fi Channel to Channel 8:** Do **not** leave your router's 2.4 GHz channel on *Auto*. If the router switches channels after a reboot, `ESP-NOW` between the Sender and Receiver will stop working (`ERR_RX_ESPNOW_CH`).
- **Assign Static IPs:**
  - Reserve a static LAN IP for your **Windows PC** (default: `192.168.1.12`) in your router DHCP settings or Windows network adapter.
  - Ensure `local_IP`, `gateway`, `subnet`, `pcAllowedIP`, `monitorAllowedIP`, and `RTSS_PC_URL` in both `Receiver.ino` and `Monitor.ino` match your local subnet (defaults: Router `.1`, PC `.12`, Receiver `.115`, Monitor `.116`).

### 2. Security & Credentials (Mandatory)
- **Set Strong Passwords:** Before flashing, configure your own `WIFI_SSID`, `WIFI_PASS`, `WEB_AUTH_PASS` (Receiver Web UI & OTA), `OTA_USER` / `OTA_PASS` (Monitor OTA), and `SENDER_API_KEY`.
- **Change ESP-NOW Secret Key:** Update `ESPNOW_SECRET[8]` (Receiver) and `SECRET_TOKEN[8]` (Sender) to the **exact same 8 random bytes** so no unauthorized device nearby can trigger your PC power switch.

### 3. Hardware, BIOS & Power Safety
- **BIOS USB Standby Power (`5VSB`):** The Receiver is powered from a motherboard internal USB header (never a PCIe x1 slot) so it stays alive when the PC is off. You **must enable USB Standby Power / disable ErP Ready** in BIOS. Always verify `+5V` and `GND` pins with a **multimeter** before connecting!
- **Relay Trigger Polarity (`RELAY_ON` / `RELAY_OFF`):** Check whether your relay module is **Active-HIGH** or **Active-LOW** and adjust `#define RELAY_OFF` / `RELAY_ON` in `Receiver.ino` accordingly. If inverted, the relay will hold `PWR_SW` down continuously and force-shutdown your PC!
- **`PWR_SW` Y-Splitter Cable:** Make a Y-splitter to wire the relay (`COM` & `NO`) in **parallel** with your PC case's physical power button so both remote and physical buttons work.
- **Monitor `VIN` vs `VBAT` Warning:** If powering the 3.5" Monitor from an external 5V 3A UPS (`LX-2BUPS` with 2x 18650 cells in parallel), connect the 5V output strictly to **`VIN`**—**NEVER** plug 5V into `VBAT` (which only accepts a 3.7V–4.2V Li-ion cell).
- **Battery ADC & Charger Sense Protection:**
  - ESP32 GPIOs are **3.3V max (not 5V tolerant)**.
  - `BAT_ADC_PIN` (`GPIO 39`) must use a 1:1 voltage divider (`100kΩ + 100kΩ` + `100nF` ceramic cap to `GND`) and be calibrated via `BAT_DIVIDER_RATIO` against a multimeter.
  - `CHG_SENSE_PIN` (`GPIO 36`) must divide 5V down to `1.8V–2.5V` with a pull-down resistor to `GND` (GPIO 36 has no internal pull-down).

### 4. Calibration & PSU Customization
- **PSU Efficiency Curve:** The default AC power model in `Receiver.ino` is tuned for a `1000W` PSU (`PSU_RATED_WATTS`, `OTHER_DC_WATTS`, `PSU_LOAD_POINTS`, `PSU_EFF_POINTS`). Update these values to match your own PSU rating and efficiency curve for accurate AC wattage estimates.

---

## Pinout Reference

<details>
<summary><strong>1. Receiver (ESP32 Dev Module)</strong></summary>

| Peripheral | Signal | ESP32 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **16x2 I2C LCD** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | I2C Address `0x27` |
| **BMP280 Sensor** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | I2C Address `0x76` or `0x77` |
| **Opto-Relay (`PWR_SW`)** | `IN` | `GPIO 26` | `600ms` pulse (`RELAY_OFF` initialized before `pinMode`) |

</details>

<details>
<summary><strong>2. Monitor (ESCREEN ESP32 3.5" ST7796 + GT911)</strong></summary>

| Peripheral | Signal | ESP32 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **ST7796 TFT (VSPI)** | `SCLK` / `MOSI` / `MISO` | `18` / `23` / `19` | 40 MHz SPI + DMA |
| **ST7796 Control** | `DC` / `CS` / `RST` / `BL` | `2` / `15` / `4` / `27` | PWM Backlight on `GPIO 27` |
| **GT911 Touch (I2C1)** | `SDA` / `SCL` / `INT` / `RST` | `21` / `22` / `32` / `33` | 480x320 Landscape (`rot=3`) |
| **Battery Voltage** | `BAT_ADC_PIN` | `GPIO 39 (VN)` | 1:1 divider (`100kΩ + 100kΩ`) + `100nF` cap to GND |
| **Charger Sense** | `CHG_SENSE_PIN` | `GPIO 36 (VP)` | Divided 5V input (`> 1.35V` & `< 3.3V`) |

</details>

<details>
<summary><strong>3. Sender (ESP8266 NodeMCU / D1 Mini)</strong></summary>

| Peripheral | Signal | ESP8266 GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **Push Button** | `BUTTON_PIN` | `GPIO 14 (D5)` | Active LOW (`INPUT_PULLUP`), optional Key Switch in series |

</details>

---

## Setup & Installation

### Step 1 — Flash Firmware (Arduino IDE)
1. **Install Required Libraries:**
   - **Receiver:** `ArduinoJson` (**v6.x**), `LiquidCrystal_I2C`, `Adafruit BMP280 Library`
   - **Monitor:** `LovyanGFX`, `lvgl` (**v8.3.x** — *do not use v9.x*; enable `LV_FONT_MONTSERRAT_12`, `14`, `16`, `22`, `28` in `lv_conf.h`), `ArduinoJson`
   - **Sender:** ESP8266 Arduino Core (`ESP8266WiFi`, `espnow`)
2. **Board & Partition Settings (ESP32):**
   - Board: `ESP32 Dev Module`
   - Partition Scheme: **`Minimal SPIFFS (1.9MB APP with OTA / 190KB SPIFFS)`** *(required for Monitor OTA)*
3. Flash **Receiver**, **Monitor**, and **Sender** via USB for the first time. Future ESP32 updates can be flashed wirelessly via `/update` (Web OTA).

### Step 2 — Install Windows Companion App (V3)
1. Download **`RePOS_setup.exe`** from [**GitHub Releases**](https://github.com/Hongk69hust/RePOS/releases/latest) and run it as **Administrator**.
   - *Note:* Windows SmartScreen may show a warning because the installer is unsigned, and `PawnIO` kernel driver requires Administrator privileges to read CPU/GPU sensors. Full Python & Inno Setup source code is included in `RePOS app/` so you can inspect or rebuild it yourself.
2. The installer automatically sets up:
   - `PawnIO` hardware sensor driver & LibreHardwareMonitor worker
   - Optional **RivaTuner Statistics Server (RTSS)** (required for live gaming FPS & icons)
   - Windows Firewall rule for TCP port **`5055`** & auto-start Task Scheduler entries
3. Open **RePOS — Telemetry Hub** from the system tray, enter your Receiver URL (`http://192.168.1.115/data`), check **Send**, and click **Save**.

<details>
<summary><strong>Alert Codes Reference (Receiver 1–11 & Monitor 100–103)</strong></summary>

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

</details>

---

## Roadmap & Future Plans

- [x] **V1:** ESP32 24/7 Receiver, Web SCADA Dashboard, ESP8266 Key-Switch Sender
- [x] **V2:** Portable 3.5" ST7796 + GT911 Touch Monitor + RTSS FPS + UPS Telemetry
- [x] **V3:** Native Windows Telemetry Hub App & Automated `.exe` Installer
- [ ] Fix & finalize `MCU_BOX` enclosure STL/STEP files + add Monitor 3D-printed case
- [ ] Store 4-week historical telemetry data & plot charts by minute / hour / day / week
- [ ] Evaluate MQTT transport option alongside HTTP to further reduce network overhead

---

## Author & License

- **Author:** Chu Xuan Hong (Chu Xuân Hồng) — [GitHub](https://github.com/Hongk69hust)
- **License:** [MIT License](LICENSE) — *This is a personal SCADA/monitoring build, not an industrial SCADA system.*