# Sensor HUD — ESP32 port

A standalone version of the [Raspberry Pi sensor HUD](../README.md) that runs
entirely on an **ESP32**. The ESP32 reads the same three sensors (BMP180,
BMP280, MPU6050) over I2C, fuses them into a flight state, and serves the HUD
to any browser on the network over WiFi using **Server-Sent Events** — the
exact same `/stream` contract the Flask backend used, so the HUD front-end is
reused unchanged.

No Raspberry Pi, no Python, no operating system. Just flash and power it.

> The HUD page is embedded inside the sketch (`HUD_HTML`), so you only flash one
> file — there's no separate filesystem upload step.

## What carries over from the Pi version

| Part | ESP32 |
|------|-------|
| `templates/hud.html` (the canvas HUD) | embedded verbatim in the sketch, served from flash |
| `/stream` SSE transport | `AsyncEventSource` — same `EventSource("/stream")`, same JSON keys |
| Attitude math, barometric altitude, smoothing | reimplemented in C++ (same formulas) |
| `app.py` Flask backend / `*_sensor.py` | replaced by the Arduino sketch + Adafruit libraries |
| `--simulate` mode | `#define SIMULATE 1` |

## 1. Install the toolchain

1. **Arduino IDE** (2.x) — https://www.arduino.cc/en/software
2. **ESP32 board support:** File → Preferences → *Additional Boards Manager URLs*, add
   `https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json`,
   then Tools → Board → Boards Manager → install **esp32**.
3. **Libraries** (Tools → Manage Libraries → search & install):
   - `ESP Async WebServer` (by ESP32Async)
   - `Async TCP` (by ESP32Async) — dependency of the above
   - `Adafruit MPU6050`
   - `Adafruit BMP280 Library`
   - `Adafruit BMP085 Library` (BMP085 is register-compatible with the BMP180)
   - `Adafruit Unified Sensor` (installed automatically as a dependency)

## 2. Wire it up (shared I2C bus)

Every sensor: `VCC → 3V3`, `GND → GND`, `SDA → GPIO8`, `SCL → GPIO9`.
The pins are set by `I2C_SDA` / `I2C_SCL` at the top of the sketch — change them
if your board breaks out different pins.

> **Pin choice depends on your chip.** GPIO8/9 is the **ESP32-S3** I2C default.
> On a **classic ESP32** use 21/22 instead. ⚠️ The S3 has **no GPIO22** (valid
> GPIOs are 0–21 and 26–48), so the classic 21/22 pair won't work there. On the
> **N16R8** also avoid GPIO 35/36/37 — they drive the octal PSRAM.

Addresses used by the code (same as the Pi): MPU6050 `0x68`, BMP180 `0x77`,
BMP280 `0x76`. If your BMP280 sits on `0x77`, change `BMP280_ADDR` at the top of
the sketch.

## 3. Configure & flash

Open `GiroscopioOcio_ESP32/GiroscopioOcio_ESP32.ino` and edit the **USER CONFIG**
block at the top:

```cpp
const char *WIFI_SSID = "YOUR_WIFI_SSID";
const char *WIFI_PASS = "YOUR_WIFI_PASSWORD";
#define SIMULATE 0          // set to 1 to test with no sensors wired
float QNH_PA = 101325.0;    // local sea-level pressure in Pa (= hPa * 100)
```

Pick your board under Tools → Board (e.g. *ESP32 Dev Module*), select the COM
port, and click **Upload**.

### ESP32-S3-WROOM-1 N16R8 — board settings

For this specific module, set Tools → as follows (the defaults are often wrong):

| Setting | Value |
|---------|-------|
| Board | **ESP32S3 Dev Module** |
| Flash Size | **16MB (128Mb)** |
| PSRAM | **OPI PSRAM** |
| USB CDC On Boot | **Enabled** ← needed to see Serial over the native USB port |
| Upload Mode | UART0 / Hardware CDC |

- **USB CDC On Boot = Enabled** is the one people miss: if you plug into the
  S3's **native USB** port without it, the Serial Monitor stays blank and you
  never see the printed IP. (If your board has a *separate* UART/COM port via a
  CH340/CP210x chip, that one works without this setting.)
- **First upload won't start?** Hold **BOOT**, tap **RESET**, release BOOT to
  force download mode, then upload. After the first flash it's usually automatic.
- PSRAM isn't required by this sketch, but setting it correctly keeps the board
  from misbehaving on the N16R8.

## 4. Run

Open the **Serial Monitor** at **115200 baud**. After it joins WiFi it prints:

```
Sensor HUD ready ->  http://192.168.1.42/
```

Open that URL from any device on the same network. Tilt the board — the horizon
banks and pitches. The bottom row shows `OK` / `--` per sensor and the flag
reads `LIVE`.

**No hardware yet?** Set `#define SIMULATE 1`, re-upload, and the HUD sweeps
through a gentle simulated flight (flag reads `SIM`). Even without the SSE feed,
the HUD page has its own built-in JS simulator as a fallback.

## 5. Calibration

- **Level/zero attitude:** lay the board flat; pitch and roll should read ~0. If
  an axis is inverted or swapped (depends on how the IMU is mounted), edit the
  `roll = ...` / `pitch = ...` lines in `readAttitude()` — swap/negate
  `gx/gy/gz` until level reads zero.
- **Altitude:** absolute altitude depends on `QNH_PA`. Look up your local QNH in
  hPa and set `QNH_PA = <hPa> * 100`.
- **Vertical speed** is heavily smoothed on purpose (baro is noisy). Lower the
  smoothing constants in `readBaro()` for faster response.

## Notes & limits

- **WiFi only.** To view the HUD, the ESP32 and your browser must share a
  network. For a self-contained gauge with no router, switch `setup()` to AP
  mode (`WiFi.softAP("SensorHUD", "password")`) and connect to that hotspot.
- **No persistence.** The ESP32 only streams live data; it doesn't store
  history. To log, add an SD-card module or publish over MQTT/WiFi to a server.
- **Accelerometer-only horizon** leans under sustained acceleration, same caveat
  as the Pi version — fix it by fusing the MPU6050 gyro with a complementary
  filter.
