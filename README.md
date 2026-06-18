# Raspberry Pi Sensor HUD

A fighter-jet-style head-up display for a Raspberry Pi 4 B reading a **BMP180**,
a **BMP280**, and an **MPU6050**. It shows an artificial horizon with a pitch
ladder, a bank scale, an altitude tape, a vertical-speed indicator, a G-meter,
and live temperature / pressure — all updating in real time in a browser.

The backend reuses **your existing** `bmp180_sensor.py`, `bmp280_sensor.py`, and
`mpu6050_sensor.py` modules unchanged. Drop them next to `app.py`.

> **No Raspberry Pi?** There's a standalone **ESP32 port** in [`esp32/`](esp32/)
> that reads the same sensors and serves the identical HUD over WiFi — see
> [esp32/README.md](esp32/README.md).

```
sensor-hud/
├── app.py                 # reads sensors, fuses data, streams over SSE
├── templates/hud.html     # the HUD (canvas) — also runs standalone in a browser
├── requirements.txt
├── README.md
├── bmp180_sensor.py       # <- your module
├── bmp280_sensor.py       # <- your module
└── mpu6050_sensor.py      # <- your module
```

## What each sensor can and cannot do (read this first)

These three sensors give you a genuine **attitude + altitude** HUD, but a HUD
also traditionally shows airspeed and heading, and those need hardware you don't
have yet. Being clear up front so nothing on screen is faked:

| Instrument            | Source                                   | Real? |
|-----------------------|------------------------------------------|-------|
| Artificial horizon (pitch & roll) | MPU6050 accelerometer (tilt vs. gravity) | yes |
| Altitude              | BMP180 + BMP280 pressure → barometric formula | yes |
| Vertical speed        | rate of change of barometric altitude    | yes |
| G-load                | MPU6050 vertical acceleration            | yes |
| Temperature / pressure| BMP180 + BMP280                           | yes |
| **Airspeed / velocity** | needs a **pitot tube + differential pressure sensor** (e.g. MS4525DO / MPXV7002DP) | not possible with these parts |
| **Compass heading**   | needs a **magnetometer** (HMC5883L / QMC5883L) | not possible with these parts |

The accelerometer-only horizon is rock-solid when the board is still or tilted by
hand. On a *moving* vehicle, linear acceleration leans on the same axis as
gravity and the horizon will lag/lean — fixing that needs the gyro (see
**Upgrades** below). For a desk demo and slow movement it looks great as-is.

## 1. Wire it up (I2C)

All three sensors share the I2C bus. Connect every VCC→3.3V, GND→GND,
SDA→GPIO2 (pin 3), SCL→GPIO3 (pin 5). Addresses used by the code:

- MPU6050 → `0x68`
- BMP180  → `0x77`
- BMP280  → `0x76`

If your BMP280 sits on `0x77`, change `BMP280_ADDR` at the top of `app.py`.

Enable I2C and confirm the chips are seen:

```bash
sudo raspi-config        # Interface Options → I2C → Enable, then reboot
sudo apt install -y i2c-tools python3-smbus
i2cdetect -y 1           # you should see 68, 76 and 77
```

## 2. Install

```bash
cd sensor-hud
python3 -m venv venv && source venv/bin/activate   # optional but tidy
pip install -r requirements.txt
```

## 3. Run

Test the HUD with **no hardware** first — this proves the display works:

```bash
python3 app.py --simulate
```

Open `http://<pi-ip>:5000/` from any device on the network (or
`http://localhost:5000/` on the Pi itself). You'll see the gauges sweeping
through a gentle simulated flight, with a red `SIM` flag top-right.

Now run it for real (sensor modules must be present):

```bash
python3 app.py
# set your local sea-level pressure for an accurate altitude:
python3 app.py --qnh 1014.2
```

The flag flips to green `LIVE` and the sensor-health row at the bottom shows
`OK` / `--` for each chip. Tilt the board — the horizon banks and pitches.

## 4. Full-screen kiosk on the Pi's own display

To make the Pi boot straight into the HUD on an attached screen, run the server
on boot and open Chromium full-screen pointing at it:

```bash
chromium-browser --kiosk --noerrdialogs --disable-infobars http://localhost:5000/
```

A simple autostart (`~/.config/lxsession/LXDE-pi/autostart`, or a `systemd`
service for `app.py` plus the line above) launches both at login. Press the
mouse to a corner / `Alt+F4` to exit kiosk.

## 5. Calibration

- **Level/zero attitude:** place the board flat; pitch and roll should read ~0.
  If an axis is inverted or swapped (depends on how you mounted the IMU), edit the
  `roll = ...` / `pitch = ...` lines in `sensor_loop()` — swap `gx/gy/gz` or flip
  a sign until level reads zero.
- **Altitude:** absolute altitude depends on `--qnh`. Look up your airport/town's
  current QNH (hPa) and pass it in; or set it so a known altitude reads correctly.
- **Vertical speed** is heavily filtered on purpose — barometric altitude is
  noisy. Lower the smoothing constants in `sensor_loop()` for faster response.

## Upgrades (optional)

- **Gyro-fused horizon (recommended for motion):** read the MPU6050 gyro and run
  a complementary filter so the horizon stops leaning under acceleration:
  `angle = 0.98 * (angle + gyro_rate * dt) + 0.02 * accel_angle`. If your
  `mpu6050_sensor.py` exposes a gyro read, plug it into `sensor_loop()`; the gyro
  rate also gives a *relative* heading by integrating the Z axis (it drifts).
- **Real heading:** add an HMC5883L / QMC5883L magnetometer for an absolute
  compass tape.
- **Real airspeed:** add a pitot tube + differential pressure sensor
  (MPXV7002DP or MS4525DO) and convert dynamic pressure to speed.

Each of these only needs a few lines added to `sensor_loop()` and one more gauge
in `hud.html` — the data path (SSE → `target` object → draw) is already there.
