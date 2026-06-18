/*
 * Sensor HUD - ESP32 port
 * =======================
 * Standalone version of the Raspberry Pi sensor HUD. The ESP32 reads
 * BMP180 + BMP280 (pressure/temperature -> altitude) and the MPU6050
 * accelerometer (-> attitude / G-load), fuses everything into a single
 * flight state, and serves the HUD to any browser over WiFi using
 * Server-Sent Events (SSE) -- the exact same /stream contract the Flask
 * backend used, so templates/hud.html runs unchanged (a copy is embedded
 * below in HUD_HTML).
 *
 * Open  http://<esp32-ip>/  from any device on the same network.
 * The IP is printed to the Serial Monitor (115200 baud) at boot.
 *
 * ---------------------------------------------------------------------
 * LIBRARIES (install via Arduino IDE -> Tools -> Manage Libraries):
 *   - "ESP Async WebServer"      (by ESP32Async / me-no-dev)
 *   - "Async TCP"                (by ESP32Async / me-no-dev)  -- dependency
 *   - "Adafruit MPU6050"
 *   - "Adafruit BMP280 Library"
 *   - "Adafruit BMP085 Library"  (BMP085 is register-compatible with BMP180)
 *   - "Adafruit Unified Sensor"  (pulled in as a dependency)
 * Board: any ESP32 dev board (Tools -> Board -> ESP32 Arduino).
 *
 * WIRING (shared I2C bus):
 *   sensor VCC -> 3V3,  GND -> GND,  SDA -> GPIO21,  SCL -> GPIO22
 *   (GPIO21/22 are the ESP32 default I2C pins; change in Wire.begin() below)
 * ---------------------------------------------------------------------
 */

#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_BMP280.h>

#if defined(__has_include)
  #if __has_include(<Adafruit_BMP085.h>)
    #include <Adafruit_BMP085.h>
    #define HAVE_BMP180_LIB 1
  #else
    #define HAVE_BMP180_LIB 0
  #endif
#else
  #include <Adafruit_BMP085.h>
  #define HAVE_BMP180_LIB 1
#endif

#if !HAVE_BMP180_LIB
class Adafruit_BMP085 {
public:
  bool begin() { return false; }
  float readPressure() { return 0.0f; }
  float readTemperature() { return 0.0f; }
};
#endif

#include <math.h>

// ===================== USER CONFIG ===================================
// WiFi credentials live in secrets.h (gitignored) so they're never committed.
// Copy secrets.h.example -> secrets.h and fill in your network. If secrets.h is
// absent, the placeholders below are used -- just edit them before flashing.
#if defined(__has_include)
  #if __has_include("secrets.h")
    #include "secrets.h"
  #endif
#endif
#ifndef WIFI_SSID
  #define WIFI_SSID "YOUR_WIFI_SSID"
#endif
#ifndef WIFI_PASS
  #define WIFI_PASS "YOUR_WIFI_PASSWORD"
#endif

// 1 = generate fake data so you can test the HUD with no sensors wired.
// 0 = read the real sensors.
#define SIMULATE 0

// Local sea-level pressure in Pa for accurate altitude.
// 101325 Pa = 1013.25 hPa (standard). Set to your local QNH * 100.
float QNH_PA = 101325.0;

// I2C pins. Classic ESP32 defaults are 21/22, but the ESP32-S3 has NO GPIO22
// (valid S3 GPIOs are 0-21 and 26-48). 8/9 is the S3 I2C default and is safe.
// Avoid GPIO 35/36/37 on the N16R8 -- those drive the octal PSRAM.
#define I2C_SDA 8
#define I2C_SCL 9

// I2C addresses (same as the Pi version)
#define MPU6050_ADDR 0x68
#define BMP180_ADDR  0x77  // fixed inside the Adafruit_BMP085 library
#define BMP280_ADDR  0x76  // change to 0x77 if your BMP280 sits there
// =====================================================================

AsyncWebServer server(80);
AsyncEventSource events("/stream");

Adafruit_MPU6050 mpu;
Adafruit_BMP280  bmp280;
Adafruit_BMP085  bmp180;

bool haveMpu = false, haveBmp280 = false, haveBmp180 = false;

// --- fused / smoothed flight state ---
float pitch_s = 0.0f, roll_s = 0.0f, gforce = 1.0f;
float alt_s = NAN, vs_s = 0.0f, last_alt = NAN;
float temp_out = 0.0f, press_out = 0.0f;
unsigned long last_baro_ms = 0;
const float A = 0.15f;  // attitude low-pass factor (higher = snappier, noisier)

// International barometric formula: pressure (Pa) -> altitude (m).
float pressureToAltitude(float p_pa) {
  if (p_pa <= 0) return 0.0f;
  return 44330.0f * (1.0f - powf(p_pa / QNH_PA, 1.0f / 5.255f));
}

// ---- The HUD page: a copy of templates/hud.html, served from flash. ----
//      Only the corner tag text differs ("ESP32" instead of "RPi4").
//      It talks to /stream via EventSource exactly like the Flask version.
const char HUD_HTML[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1, user-scalable=no">
<title>Sensor HUD</title>
<style>
  :root { --hud: #25ff7a; --hud-dim: #119a48; --warn: #ff5a3c; --bg: #02060a; }
  * { margin: 0; padding: 0; box-sizing: border-box; }
  html, body { width: 100%; height: 100%; background: var(--bg); overflow: hidden; }
  body { cursor: none; }
  #hud { display: block; width: 100vw; height: 100vh; }
  #scan {
    position: fixed; inset: 0; pointer-events: none; z-index: 2;
    background: repeating-linear-gradient(0deg,
      rgba(0,0,0,0) 0px, rgba(0,0,0,0) 2px,
      rgba(0,0,0,0.16) 3px, rgba(0,0,0,0.16) 3px);
    mix-blend-mode: multiply;
  }
  #tag {
    position: fixed; left: 14px; top: 12px; z-index: 3;
    font: 600 13px/1.2 ui-monospace, "DejaVu Sans Mono", monospace;
    letter-spacing: 2px; color: var(--hud-dim);
  }
  @media (prefers-reduced-motion: reduce) { #scan { display: none; } }
</style>
</head>
<body>
  <canvas id="hud"></canvas>
  <div id="scan"></div>
  <div id="tag">SENSOR&nbsp;HUD&nbsp;//&nbsp;ESP32</div>

<script>
(() => {
  "use strict";

  const target = { pitch:0, roll:0, alt:0, vspeed:0, g:1,
                   temp:0, pressure:0, bmp180:false, bmp280:false, mpu6050:false };
  const view   = { pitch:0, roll:0, alt:0, vspeed:0, g:1 };

  let live = false, lastLive = 0;

  function connect() {
    try {
      const es = new EventSource("/stream");
      es.onmessage = (ev) => {
        try {
          const d = JSON.parse(ev.data);
          if (!d.live) return;
          Object.assign(target, d);
          live = true; lastLive = performance.now();
        } catch (_) {}
      };
      es.onerror = () => {};
    } catch (_) {}
  }
  connect();

  const t0 = performance.now();
  function simulate(now) {
    if (live && now - lastLive < 1500) return;
    live = false;
    const t = (now - t0) / 1000;
    const alt = 500 + 80 * Math.sin(t * 0.15);
    target.pitch    = 12 * Math.sin(t * 0.5);
    target.roll     = 28 * Math.sin(t * 0.3);
    target.alt      = alt;
    target.vspeed   = 80 * 0.15 * Math.cos(t * 0.15);
    target.g        = 1 + 0.5 * Math.sin(t * 0.7);
    target.temp     = 24 + 0.5 * Math.sin(t * 0.1);
    target.pressure = 101325 - alt * 12;
    target.bmp180 = target.bmp280 = target.mpu6050 = true;
  }

  const cv = document.getElementById("hud");
  const ctx = cv.getContext("2d");
  let W = 0, H = 0, DPR = 1;
  function resize() {
    DPR = Math.min(window.devicePixelRatio || 1, 2);
    W = cv.clientWidth; H = cv.clientHeight;
    cv.width = Math.round(W * DPR); cv.height = Math.round(H * DPR);
    ctx.setTransform(DPR, 0, 0, DPR, 0, 0);
  }
  window.addEventListener("resize", resize);
  resize();

  const HUD  = "#25ff7a";
  const DIM  = "#119a48";
  const WARN = "#ff5a3c";
  const lerp  = (a, b, f) => a + (b - a) * f;
  const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));
  const rad   = (d) => d * Math.PI / 180;

  function drawHorizon(cx, cy, pxDeg, pitch, roll, clipR) {
    ctx.save();
    ctx.beginPath(); ctx.arc(cx, cy, clipR, 0, Math.PI * 2); ctx.clip();
    ctx.translate(cx, cy);
    ctx.rotate(rad(-roll));
    ctx.strokeStyle = HUD; ctx.fillStyle = HUD;
    ctx.font = "600 13px ui-monospace, monospace";
    ctx.textBaseline = "middle";
    ctx.textAlign = "left";

    for (let a = -90; a <= 90; a += 5) {
      const y = (pitch - a) * pxDeg;
      if (Math.abs(y) > clipR + 40) continue;

      if (a === 0) {
        ctx.lineWidth = 2.4;
        ctx.beginPath();
        ctx.moveTo(-clipR * 0.95, 0); ctx.lineTo(-22, 0);
        ctx.moveTo(22, 0); ctx.lineTo(clipR * 0.95, 0);
        ctx.stroke();
        continue;
      }
      if (a % 10 !== 0 && Math.abs(a) >= 30) continue;

      const major = (a % 10 === 0);
      const half  = major ? 70 : 38;
      const climb = a > 0;
      ctx.lineWidth = major ? 1.8 : 1.2;
      ctx.setLineDash(climb ? [] : [6, 5]);
      ctx.beginPath();
      ctx.moveTo(-half, y); ctx.lineTo(-22, y);
      ctx.moveTo(22, y);    ctx.lineTo(half, y);
      const tick = climb ? 9 : -9;
      ctx.moveTo(-half, y); ctx.lineTo(-half, y + tick);
      ctx.moveTo(half, y);  ctx.lineTo(half, y + tick);
      ctx.stroke();
      ctx.setLineDash([]);

      if (major) {
        const lbl = String(Math.abs(a));
        ctx.textAlign = "right"; ctx.fillText(lbl, -half - 8, y);
        ctx.textAlign = "left";  ctx.fillText(lbl, half + 8, y);
      }
    }
    ctx.restore();
  }

  function drawBank(cx, cy, R, roll) {
    ctx.save();
    ctx.strokeStyle = HUD; ctx.fillStyle = HUD; ctx.lineWidth = 1.6;
    const ticks = [-60,-45,-30,-20,-10,0,10,20,30,45,60];
    ctx.beginPath();
    ctx.arc(cx, cy, R, rad(-90 - 60), rad(-90 + 60)); ctx.stroke();
    for (const tk of ticks) {
      const ang = rad(-90 + tk);
      const len = (tk % 30 === 0) ? 14 : 9;
      const x1 = cx + R * Math.cos(ang), y1 = cy + R * Math.sin(ang);
      const x2 = cx + (R + len) * Math.cos(ang), y2 = cy + (R + len) * Math.sin(ang);
      ctx.lineWidth = (tk === 0) ? 0 : 1.6;
      if (tk !== 0) { ctx.beginPath(); ctx.moveTo(x1, y1); ctx.lineTo(x2, y2); ctx.stroke(); }
    }
    ctx.beginPath();
    ctx.moveTo(cx, cy - R - 2);
    ctx.lineTo(cx - 8, cy - R - 15);
    ctx.lineTo(cx + 8, cy - R - 15);
    ctx.closePath(); ctx.stroke();
    const ang = rad(-90 + clamp(roll, -60, 60));
    const px = cx + R * Math.cos(ang), py = cy + R * Math.sin(ang);
    const nx = Math.cos(ang), ny = Math.sin(ang);
    ctx.fillStyle = HUD;
    ctx.beginPath();
    ctx.moveTo(px, py);
    ctx.lineTo(px - 7 * ny - 11 * nx, py + 7 * nx - 11 * ny);
    ctx.lineTo(px + 7 * ny - 11 * nx, py - 7 * nx - 11 * ny);
    ctx.closePath(); ctx.fill();
    ctx.restore();
  }

  function drawBoresight(cx, cy) {
    ctx.save();
    ctx.strokeStyle = HUD; ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.moveTo(cx - 60, cy); ctx.lineTo(cx - 22, cy);
    ctx.lineTo(cx - 12, cy + 12);
    ctx.moveTo(cx + 60, cy); ctx.lineTo(cx + 22, cy);
    ctx.lineTo(cx + 12, cy + 12);
    ctx.stroke();
    ctx.fillStyle = HUD;
    ctx.beginPath(); ctx.arc(cx, cy, 2.5, 0, Math.PI * 2); ctx.fill();
    ctx.restore();
  }

  function drawTape(x, cy, h, value, opts) {
    const { step, majorEvery, pxPerUnit, label, unit, side, decimals } = opts;
    const half = h / 2;
    ctx.save();
    ctx.beginPath(); ctx.rect(x - 70, cy - half, 70, h); ctx.clip();
    ctx.strokeStyle = DIM; ctx.fillStyle = HUD;
    ctx.font = "600 12px ui-monospace, monospace";
    ctx.textBaseline = "middle";
    const railX = side === "right" ? x - 66 : x - 4;
    ctx.lineWidth = 1.5;
    ctx.beginPath(); ctx.moveTo(railX, cy - half); ctx.lineTo(railX, cy + half); ctx.stroke();

    const first = Math.ceil((value - half / pxPerUnit) / step) * step;
    const last  = value + half / pxPerUnit;
    ctx.lineWidth = 1.2;
    for (let v = first; v <= last; v += step) {
      const y = cy + (value - v) * pxPerUnit;
      const isMaj = (Math.abs(v % majorEvery) < 1e-6);
      const tlen = isMaj ? 12 : 7;
      ctx.strokeStyle = isMaj ? HUD : DIM;
      ctx.beginPath();
      if (side === "right") { ctx.moveTo(railX, y); ctx.lineTo(railX + tlen, y); }
      else { ctx.moveTo(railX, y); ctx.lineTo(railX - tlen, y); }
      ctx.stroke();
      if (isMaj) {
        ctx.fillStyle = HUD;
        ctx.textAlign = side === "right" ? "left" : "right";
        ctx.fillText(String(Math.round(v)), side === "right" ? railX + 16 : railX - 16, y);
      }
    }
    ctx.restore();

    ctx.save();
    ctx.strokeStyle = HUD; ctx.fillStyle = "#02060a";
    ctx.lineWidth = 2;
    const bw = 70, bh = 30;
    const bx = side === "right" ? x - 66 : x - bw + 4;
    ctx.beginPath(); ctx.rect(bx, cy - bh/2, bw, bh); ctx.fill(); ctx.stroke();
    ctx.fillStyle = HUD;
    ctx.font = "700 17px ui-monospace, monospace";
    ctx.textAlign = "center"; ctx.textBaseline = "middle";
    ctx.fillText(value.toFixed(decimals || 0), bx + bw/2, cy + 1);
    ctx.restore();

    ctx.save();
    ctx.fillStyle = DIM; ctx.font = "600 12px ui-monospace, monospace";
    ctx.textAlign = "center";
    ctx.fillText(label, side === "right" ? x - 31 : x - 31, cy - half - 12);
    ctx.fillText(unit, side === "right" ? x - 31 : x - 31, cy + half + 18);
    ctx.restore();
  }

  function drawVSI(x, cy, h, vs) {
    const range = 10, half = h / 2;
    const pxPer = half / range;
    ctx.save();
    ctx.strokeStyle = DIM; ctx.fillStyle = DIM; ctx.lineWidth = 1.4;
    ctx.beginPath(); ctx.moveTo(x, cy - half); ctx.lineTo(x, cy + half); ctx.stroke();
    ctx.font = "600 11px ui-monospace, monospace"; ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    for (let v = -range; v <= range; v += 2) {
      const y = cy - v * pxPer;
      const maj = (v % 4 === 0);
      ctx.beginPath(); ctx.moveTo(x, y); ctx.lineTo(x + (maj ? 10 : 6), y); ctx.stroke();
      if (maj && v !== 0) ctx.fillText(String(v), x + 13, y);
    }
    const yv = cy - clamp(vs, -range, range) * pxPer;
    ctx.strokeStyle = HUD; ctx.fillStyle = HUD; ctx.lineWidth = 2.5;
    ctx.beginPath(); ctx.moveTo(x, cy); ctx.lineTo(x, yv); ctx.stroke();
    ctx.beginPath();
    ctx.moveTo(x, yv); ctx.lineTo(x + 9, yv - 5); ctx.lineTo(x + 9, yv + 5);
    ctx.closePath(); ctx.fill();
    ctx.fillStyle = DIM; ctx.font = "600 12px ui-monospace, monospace";
    ctx.textAlign = "left";
    ctx.fillText("VS m/s", x - 4, cy - half - 12);
    ctx.restore();
  }

  function drawReadouts(g, temp, pressure, sensors) {
    ctx.save();
    ctx.font = "700 15px ui-monospace, monospace";
    ctx.textBaseline = "alphabetic";

    ctx.fillStyle = DIM; ctx.font = "600 12px ui-monospace, monospace";
    ctx.textAlign = "left";
    ctx.fillText("G LOAD", 16, H - 64);
    ctx.fillStyle = HUD; ctx.font = "700 26px ui-monospace, monospace";
    ctx.fillText(g.toFixed(2), 16, H - 38);

    ctx.font = "600 13px ui-monospace, monospace";
    ctx.textAlign = "left";
    const y = H - 16;
    let x = 130;
    const cell = (lbl, val, warn) => {
      ctx.fillStyle = DIM; ctx.fillText(lbl, x, y);
      const lw = ctx.measureText(lbl + " ").width;
      ctx.fillStyle = warn ? WARN : HUD;
      ctx.fillText(val, x + lw, y);
      x += lw + ctx.measureText(val).width + 28;
    };
    cell("TEMP", temp.toFixed(1) + "C");
    cell("QNH", (pressure / 100).toFixed(1) + "hPa");

    ctx.textAlign = "right";
    let xr = W - 16;
    const dot = (lbl, ok) => {
      const txt = lbl + (ok ? " OK" : " --");
      ctx.fillStyle = ok ? HUD : WARN;
      ctx.fillText(txt, xr, y);
      xr -= ctx.measureText(txt).width + 22;
    };
    dot("MPU6050", sensors.mpu6050);
    dot("BMP280", sensors.bmp280);
    dot("BMP180", sensors.bmp180);

    ctx.textAlign = "right";
    ctx.font = "700 13px ui-monospace, monospace";
    ctx.fillStyle = live ? HUD : WARN;
    ctx.fillText(live ? "LIVE" : "SIM", W - 16, 24);
    ctx.restore();
  }

  function frameOutline(cx, cy, r) {
    ctx.strokeStyle = DIM; ctx.lineWidth = 1.5;
    ctx.beginPath(); ctx.arc(cx, cy, r, 0, Math.PI * 2); ctx.stroke();
  }

  function frame(now) {
    simulate(now);

    view.pitch  = lerp(view.pitch,  target.pitch,  0.18);
    view.roll   = lerp(view.roll,   target.roll,   0.18);
    view.alt    = lerp(view.alt,    target.alt,    0.12);
    view.vspeed = lerp(view.vspeed, target.vspeed, 0.10);
    view.g      = lerp(view.g,      target.g,      0.20);

    ctx.clearRect(0, 0, W, H);
    ctx.fillStyle = "#02060a"; ctx.fillRect(0, 0, W, H);

    const cx = W / 2, cy = H / 2;
    const clipR = Math.min(W, H) * 0.36;
    const pxDeg = clipR / 30;

    drawHorizon(cx, cy, pxDeg, view.pitch, view.roll, clipR);
    frameOutline(cx, cy, clipR);
    drawBank(cx, cy, clipR + 4, view.roll);
    drawBoresight(cx, cy);

    const tapeH = Math.min(H * 0.6, clipR * 2.2);
    drawVSI(cx - clipR - 70, cy, tapeH, view.vspeed);
    drawTape(cx + clipR + 130, cy, tapeH, view.alt, {
      step: 10, majorEvery: 50, pxPerUnit: tapeH / 200,
      label: "ALT", unit: "m", side: "left", decimals: 0
    });

    drawReadouts(view.g, target.temp, target.pressure,
      { bmp180: target.bmp180, bmp280: target.bmp280, mpu6050: target.mpu6050 });

    requestAnimationFrame(frame);
  }

  requestAnimationFrame(frame);
})();
</script>
</body>
</html>
)rawliteral";

// ---- Sensor init, each guarded so a missing chip never blocks the HUD ----
void initSensors() {
#if SIMULATE
  Serial.println("SIMULATE=1 -> generating fake data, sensors not used.");
  haveMpu = haveBmp280 = haveBmp180 = true;  // light up the health row
#else
  Wire.begin(I2C_SDA, I2C_SCL);

  if (mpu.begin(MPU6050_ADDR)) {
    mpu.setAccelerometerRange(MPU6050_RANGE_8_G);
    mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
    haveMpu = true;
    Serial.println("MPU6050 OK");
  } else {
    Serial.println("MPU6050 init failed");
  }

  if (bmp280.begin(BMP280_ADDR)) {
    haveBmp280 = true;
    Serial.println("BMP280 OK");
  } else {
    Serial.println("BMP280 init failed");
  }

  if (bmp180.begin()) {  // Adafruit_BMP085 is fixed at 0x77 (== BMP180)
    haveBmp180 = true;
    Serial.println("BMP180 OK");
  } else {
    Serial.println("BMP180 init failed");
  }
#endif
}

// ---- MPU6050: attitude + G from the accelerometer (~25 Hz) ----
void readAttitude() {
#if !SIMULATE
  if (!haveMpu) return;
  sensors_event_t a, g, t;
  mpu.getEvent(&a, &g, &t);  // acceleration in m/s^2
  float gx = a.acceleration.x / 9.80665f;
  float gy = a.acceleration.y / 9.80665f;
  float gz = a.acceleration.z / 9.80665f;
  // Tilt angles from gravity. If your board is mounted differently,
  // swap/negate axes here until level reads ~0/0.
  float roll  = atan2f(gy, gz) * 180.0f / PI;
  float pitch = atan2f(-gx, sqrtf(gy * gy + gz * gz)) * 180.0f / PI;
  roll_s  = (1 - A) * roll_s  + A * roll;
  pitch_s = (1 - A) * pitch_s + A * pitch;
  gforce  = gz;  // normal load factor, like a real G-meter
#endif
}

// ---- Barometers: altitude + temperature + vertical speed (~5 Hz) ----
void readBaro(unsigned long now) {
#if !SIMULATE
  float pressures[2];
  float temps[2];
  int np = 0, nt = 0;

  if (haveBmp180) {
    pressures[np++] = bmp180.readPressure();       // Pa
    temps[nt++]     = bmp180.readTemperature();     // degC
  }
  if (haveBmp280) {
    float p = bmp280.readPressure();                // Pa
    if (p > 0) pressures[np++] = p;
    temps[nt++] = bmp280.readTemperature();         // degC
  }

  if (np > 0) {
    float p_avg = 0;
    for (int i = 0; i < np; i++) p_avg += pressures[i];
    p_avg /= np;

    float alt = pressureToAltitude(p_avg);
    alt_s = isnan(alt_s) ? alt : 0.8f * alt_s + 0.2f * alt;

    if (!isnan(last_alt) && last_baro_ms != 0) {
      float dt = (now - last_baro_ms) / 1000.0f;
      if (dt > 0) {
        float vs = (alt_s - last_alt) / dt;
        vs_s = 0.9f * vs_s + 0.1f * vs;  // heavy smoothing; baro is noisy
      }
    }
    last_alt = alt_s;
    last_baro_ms = now;

    press_out = p_avg;
  }
  if (nt > 0) {
    float t_avg = 0;
    for (int i = 0; i < nt; i++) t_avg += temps[i];
    temp_out = t_avg / nt;
  }
#endif
}

// ---- Build the JSON payload and push it to all SSE clients ----
void pushState(unsigned long now) {
  char buf[256];

#if SIMULATE
  float t = now / 1000.0f;
  float alt = 500.0f + 80.0f * sinf(t * 0.15f);
  float pitch = 12.0f * sinf(t * 0.5f);
  float roll  = 28.0f * sinf(t * 0.3f);
  float vs    = 80.0f * 0.15f * cosf(t * 0.15f);
  float g     = 1.0f + 0.5f * sinf(t * 0.7f);
  float temp  = 24.0f + 0.5f * sinf(t * 0.1f);
  float press = 101325.0f - alt * 12.0f;
  snprintf(buf, sizeof(buf),
    "{\"pitch\":%.2f,\"roll\":%.2f,\"alt\":%.1f,\"vspeed\":%.2f,\"g\":%.2f,"
    "\"temp\":%.1f,\"pressure\":%.1f,\"live\":true,"
    "\"bmp180\":true,\"bmp280\":true,\"mpu6050\":true}",
    pitch, roll, alt, vs, g, temp, press);
#else
  float alt_o = isnan(alt_s) ? 0.0f : alt_s;
  snprintf(buf, sizeof(buf),
    "{\"pitch\":%.2f,\"roll\":%.2f,\"alt\":%.1f,\"vspeed\":%.2f,\"g\":%.2f,"
    "\"temp\":%.1f,\"pressure\":%.1f,\"live\":true,"
    "\"bmp180\":%s,\"bmp280\":%s,\"mpu6050\":%s}",
    pitch_s, roll_s, alt_o, vs_s, gforce, temp_out, press_out,
    haveBmp180 ? "true" : "false",
    haveBmp280 ? "true" : "false",
    haveMpu    ? "true" : "false");
#endif

  events.send(buf, NULL, now);  // NULL event name -> arrives as onmessage
}

void setup() {
  Serial.begin(115200);
  delay(200);

  initSensors();

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connecting to WiFi");
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("Sensor HUD ready ->  http://");
    Serial.print(WiFi.localIP());
    Serial.println("/");
  } else {
    Serial.println("WiFi failed. Check WIFI_SSID / WIFI_PASS.");
  }

  server.on("/", HTTP_GET, [](AsyncWebServerRequest *req) {
    req->send_P(200, "text/html", HUD_HTML);
  });
  server.addHandler(&events);
  server.begin();
}

void loop() {
  unsigned long now = millis();
  static unsigned long tAtt = 0, tBaro = 0, tPush = 0;

  if (now - tAtt >= 40)  { tAtt  = now; readAttitude(); }   // ~25 Hz
  if (now - tBaro >= 200){ tBaro = now; readBaro(now); }    // ~5 Hz
  if (now - tPush >= 50) { tPush = now; pushState(now); }   // 20 Hz to browser
}
