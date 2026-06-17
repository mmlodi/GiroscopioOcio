#!/usr/bin/env python3
"""
Sensor HUD - backend
====================

Reads BMP180 + BMP280 (pressure/temperature -> altitude) and the MPU6050
accelerometer (-> attitude / G-load), fuses everything into a single flight
state, and streams it to the browser HUD over Server-Sent Events (SSE).

This file reuses YOUR existing sensor modules unchanged:
    bmp180_sensor.py, bmp280_sensor.py, mpu6050_sensor.py
They must sit in the same folder as this script.

Run on the Raspberry Pi:
    python3 app.py                 # real sensors
    python3 app.py --simulate      # no hardware needed (test the HUD anywhere)
    python3 app.py --qnh 1014.2     # set local sea-level pressure for accurate altitude

Then open  http://<pi-ip>:5000/  in any browser on the network.
"""

import argparse
import json
import math
import threading
import time

from flask import Flask, Response, send_from_directory

# ----------------------------------------------------------------------
# I2C addresses (same as your original script)
# ----------------------------------------------------------------------
MPU6050_ADDR = 0x68
BMP180_ADDR = 0x77
BMP280_ADDR = 0x76

# Reference sea-level pressure in Pa. 101325 Pa = 1013.25 hPa (standard).
# Override at runtime with --qnh <hPa> for an accurate altitude reading.
DEFAULT_QNH_PA = 101325.0

app = Flask(__name__, static_folder=None)

# Shared flight state: written by the reader thread, read by the SSE stream.
state = {
    "pitch": 0.0,      # degrees, nose up positive
    "roll": 0.0,       # degrees, right wing down positive
    "alt": 0.0,        # metres
    "vspeed": 0.0,     # metres / second (climb positive)
    "g": 1.0,          # normal load factor (g), ~1.0 at rest
    "temp": 0.0,       # deg C
    "pressure": 0.0,   # Pa
    "live": False,     # True once a real/sim reading exists
    "bmp180": False,   # per-sensor health flags
    "bmp280": False,
    "mpu6050": False,
}
state_lock = threading.Lock()


def pressure_to_altitude(p_pa, qnh_pa):
    """International barometric formula: pressure (Pa) -> altitude (m)."""
    if p_pa <= 0:
        return 0.0
    return 44330.0 * (1.0 - (p_pa / qnh_pa) ** (1.0 / 5.255))


# ----------------------------------------------------------------------
# Real-sensor loop
# ----------------------------------------------------------------------
def sensor_loop(qnh_pa):
    import bmp180_sensor as bmp180
    import bmp280_sensor as bmp280
    import mpu6050_sensor as mpu6050

    have = {"bmp180": False, "bmp280": False, "mpu6050": False}
    bmp180_calib = None
    bmp280_calib = None

    # --- one-time init, each guarded so a missing sensor never crashes the HUD ---
    try:
        mpu6050.init_mpu6050(MPU6050_ADDR)
        have["mpu6050"] = True
    except Exception as e:
        print("MPU6050 init failed:", e)
    try:
        bmp180_calib = bmp180.read_bmp180_calibration(BMP180_ADDR)
        have["bmp180"] = True
    except Exception as e:
        print("BMP180 init failed:", e)
    try:
        bmp280.init_bmp280(BMP280_ADDR)
        bmp280_calib = bmp280.read_bmp280_calibration(BMP280_ADDR)
        have["bmp280"] = True
    except Exception as e:
        print("BMP280 init failed:", e)

    # smoothing / state-tracking variables
    pitch_s = 0.0
    roll_s = 0.0
    alt_s = None
    vs_s = 0.0
    last_alt = None
    last_t = None
    A = 0.15            # attitude low-pass factor (higher = snappier, noisier)
    counter = 0

    while True:
        t = time.monotonic()

        # ---- MPU6050: attitude + G from the accelerometer ----
        gforce = state["g"]
        if have["mpu6050"]:
            try:
                ax, ay, az = mpu6050.read_mpu6050_accel(MPU6050_ADDR)
                gx = mpu6050.convert_accel_to_g(ax)
                gy = mpu6050.convert_accel_to_g(ay)
                gz = mpu6050.convert_accel_to_g(az)
                # Tilt angles from gravity. If your board is mounted differently,
                # swap/negate axes here until level reads ~0/0.
                roll = math.degrees(math.atan2(gy, gz))
                pitch = math.degrees(math.atan2(-gx, math.sqrt(gy * gy + gz * gz)))
                roll_s = (1 - A) * roll_s + A * roll
                pitch_s = (1 - A) * pitch_s + A * pitch
                gforce = gz  # normal load factor, like a real G-meter
            except Exception:
                pass

        # ---- Barometers: altitude + temperature (slower; read every 5th loop) ----
        if counter % 5 == 0:
            pressures, temps = [], []

            if have["bmp180"]:
                try:
                    UT = bmp180.bmp180_read_raw_temp(BMP180_ADDR)
                    t180, B5 = bmp180.bmp180_get_temperature(bmp180_calib, UT)
                    UP = bmp180.bmp180_read_raw_pressure(BMP180_ADDR, oss=0)
                    p180 = bmp180.bmp180_get_pressure(bmp180_calib, B5, UP, oss=0)
                    pressures.append(p180)
                    temps.append(t180)
                except Exception:
                    pass

            if have["bmp280"]:
                try:
                    rt, rp = bmp280.bmp280_read_raw(BMP280_ADDR)
                    t280, t_fine = bmp280.bmp280_compensate_temp(rt, bmp280_calib)
                    temps.append(t280)
                    # Use BMP280 pressure too if your module exposes the function.
                    try:
                        p280 = bmp280.bmp280_compensate_pressure(rp, bmp280_calib, t_fine)
                        if p280 and p280 > 0:
                            pressures.append(p280)
                    except Exception:
                        pass
                except Exception:
                    pass

            if pressures:
                p_avg = sum(pressures) / len(pressures)
                alt = pressure_to_altitude(p_avg, qnh_pa)
                alt_s = alt if alt_s is None else 0.8 * alt_s + 0.2 * alt
                if last_alt is not None and last_t is not None:
                    dt = t - last_t
                    if dt > 0:
                        vs = (alt_s - last_alt) / dt
                        vs_s = 0.9 * vs_s + 0.1 * vs   # heavy smoothing; baro is noisy
                last_alt = alt_s
                last_t = t

                with state_lock:
                    state["alt"] = round(alt_s, 1)
                    state["vspeed"] = round(vs_s, 2)
                    state["pressure"] = round(p_avg, 1)
                    if temps:
                        state["temp"] = round(sum(temps) / len(temps), 1)

        with state_lock:
            state["pitch"] = round(pitch_s, 2)
            state["roll"] = round(roll_s, 2)
            state["g"] = round(gforce, 2)
            state["live"] = True
            state["bmp180"] = have["bmp180"]
            state["bmp280"] = have["bmp280"]
            state["mpu6050"] = have["mpu6050"]

        counter += 1
        # ~25 Hz loop
        rest = 0.04 - (time.monotonic() - t)
        if rest > 0:
            time.sleep(rest)


# ----------------------------------------------------------------------
# Simulation loop (no hardware) - gentle aerobatics so you can see the HUD
# ----------------------------------------------------------------------
def sim_loop():
    t0 = time.monotonic()
    while True:
        t = time.monotonic() - t0
        alt = 500 + 80 * math.sin(t * 0.15)
        with state_lock:
            state.update({
                "pitch": round(12 * math.sin(t * 0.5), 2),
                "roll": round(28 * math.sin(t * 0.3), 2),
                "alt": round(alt, 1),
                "vspeed": round(80 * 0.15 * math.cos(t * 0.15), 2),
                "g": round(1 + 0.5 * math.sin(t * 0.7), 2),
                "temp": round(24 + 0.5 * math.sin(t * 0.1), 1),
                "pressure": round(101325 - alt * 12, 1),
                "live": True,
                "bmp180": True, "bmp280": True, "mpu6050": True,
            })
        time.sleep(0.04)


# ----------------------------------------------------------------------
# Routes
# ----------------------------------------------------------------------
@app.route("/")
def index():
    return send_from_directory("templates", "hud.html")


@app.route("/stream")
def stream():
    def gen():
        while True:
            with state_lock:
                payload = json.dumps(state)
            yield f"data: {payload}\n\n"
            time.sleep(0.05)  # 20 Hz to the browser
    return Response(gen(), mimetype="text/event-stream")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="Raspberry Pi sensor HUD")
    ap.add_argument("--simulate", action="store_true",
                    help="run without hardware using fake data")
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=5000)
    ap.add_argument("--qnh", type=float, default=DEFAULT_QNH_PA / 100.0,
                    help="local sea-level pressure in hPa (default 1013.25)")
    args = ap.parse_args()

    qnh_pa = args.qnh * 100.0
    worker = sim_loop if args.simulate else (lambda: sensor_loop(qnh_pa))
    threading.Thread(target=worker, daemon=True).start()

    mode = "SIMULATION" if args.simulate else "LIVE SENSORS"
    print(f"\n  Sensor HUD [{mode}]  ->  http://<pi-ip>:{args.port}/  (Ctrl+C to stop)\n")
    app.run(host=args.host, port=args.port, threaded=True)
