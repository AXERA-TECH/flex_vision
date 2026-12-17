#!/usr/bin/env python3
"""IMU zero-bias calibration for the DigiAcq board (single file).

Reads the BMI088 / SCS3302 records the board streams over USB CDC ACM, averages
them while the sensor is held still, and writes `imu_calibration.json` in the
format DigiAcqClient expects:

    {"version": 1, "acc_bias_g": [x, y, z], "gyro_bias_dps": [x, y, z]}

Only pyserial is needed (for the serial port itself). Everything else is the
Python standard library, so this file replaces python_ref/imu_acm_receiver.py for
calibration purposes and can be shipped on its own.

Why a separate tool exists
--------------------------
The viewer applies the bias but cannot measure it: measuring requires the
operator to promise the sensor is motionless for N seconds, which a GUI that also
renders video cannot enforce or verify.  This script does one job.

Wire protocol (unchanged from the board)
----------------------------------------
    0xAA 0x55 | payload_len (u16 LE) | payload | crc8
    payload = N * 20-byte records
    record  = timestamp (u64 LE), acc xyz (i16 LE), gyro xyz (i16 LE)
    crc8    = poly 0x07, init 0x00, over payload_len bytes + payload

Usage
-----
    # Board must stream IMU. Keep the sensor completely still while it runs.
    python imu_calibrate.py --port COM36

    # Longer average, custom output, and an explicit gravity axis.
    python imu_calibrate.py --port COM36 --seconds 30 `
        --output cpp\\build\\Release\\imu_calibration.json --gravity-axis +z

    # Check what the sensor reports without writing a file.
    python imu_calibrate.py --port COM36 --seconds 5 --dry-run

The gravity axis is the one pointing at the sky while the sensor is still.  It is
subtracted from the accelerometer mean so the stored bias is the *error* the
hardware introduces, not gravity itself.
"""
from __future__ import annotations

import argparse
import json
import math
import statistics
import struct
import sys
import time
from pathlib import Path

try:
    import serial  # pyserial
except ImportError:  # reported with an actionable message when a port is needed
    serial = None

PACKET_HEADER = b"\xaa\x55"
RECORD_FORMAT = "<Qhhhhhh"
RECORD_SIZE = struct.calcsize(RECORD_FORMAT)  # 20
MAX_PAYLOAD = 4096
CRC_POLY = 0x07

# BMI088 full-scale defaults (match the board's configuration and the viewer).
ACC_LSB_PER_G = {3: 10920.0, 6: 5460.0, 12: 2730.0, 24: 1365.0}
GYRO_LSB_PER_DPS = {125: 262.144, 250: 131.072, 500: 65.536, 1000: 32.768, 2000: 16.384}
# SCS3302 defaults.
SCS3302_ACC_LSB_PER_G = 2048.0
SCS3302_GYRO_LSB_PER_DPS = 28.571428571428573


def crc8(data: bytes) -> int:
    """CRC-8, polynomial 0x07, initial value 0x00."""
    crc = 0
    for value in data:
        crc ^= value
        for _ in range(8):
            crc = ((crc << 1) ^ CRC_POLY) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


class Record:
    __slots__ = ("timestamp", "acc", "gyro")

    def __init__(self, buf: bytes, offset: int) -> None:
        (self.timestamp, ax, ay, az, gx, gy, gz) = struct.unpack_from(RECORD_FORMAT, buf, offset)
        self.acc = (ax, ay, az)
        self.gyro = (gx, gy, gz)


def parse_stream(buf: bytearray, stats: dict) -> list:
    """Extracts every complete, CRC-valid record from `buf`, consuming its bytes."""
    records = []

    while True:
        pos = buf.find(PACKET_HEADER)
        if pos < 0:
            # Keep a trailing 0xAA: the next read may complete the pair.
            keep = 1 if buf and buf[-1] == PACKET_HEADER[0] else 0
            if len(buf) > keep:
                del buf[: len(buf) - keep]
            return records
        if pos > 0:
            del buf[:pos]

        if len(buf) < 4:
            return records
        payload_len = buf[2] | (buf[3] << 8)
        if payload_len == 0 or payload_len > MAX_PAYLOAD or payload_len % RECORD_SIZE != 0:
            stats["format_errors"] += 1
            del buf[0]  # resync one byte at a time
            continue

        packet_len = 2 + 2 + payload_len + 1
        if len(buf) < packet_len:
            return records
        crc_start = 2
        crc_end = 2 + 2 + payload_len
        if crc8(bytes(buf[crc_start:crc_end])) != buf[crc_end]:
            stats["crc_errors"] += 1
            del buf[0]
            continue

        for off in range(4, 4 + payload_len, RECORD_SIZE):
            records.append(Record(buf, off))
        del buf[:packet_len]
        stats["packets"] += 1


def open_port(port: str, baud: int):
    """Opens the CDC serial port, with a message that says what to install."""
    if serial is None:
        raise SystemExit(
            "pyserial is required to open a serial port:\n"
            "  python -m pip install pyserial"
        )
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 0.2
    ser.write_timeout = 1.0
    try:
        ser.open()
    except Exception as exc:  # noqa: BLE001 - report the OS message verbatim
        raise SystemExit(
            "cannot open {}: {}\n"
            "  Use --list-ports to find the right name, and make sure no other\n"
            "  program (including DigiAcqClient) has the port open.".format(port, exc)
        ) from exc
    return ser


def list_serial_ports() -> None:
    if serial is None:
        raise SystemExit("pyserial is required: python -m pip install pyserial")
    from serial.tools import list_ports  # noqa: PLC0415 - only for --list-ports

    ports = list(list_ports.comports())
    if not ports:
        print("no serial ports found (is the board's USB CDC link plugged in?)")
        return
    print("{} serial port(s):".format(len(ports)))
    for info in ports:
        print("  {:<10} {}".format(info.device, info.description))


def gravity_reference(axis: str):
    """Unit vector, in g, of the axis that points at the sky."""
    sign = -1.0 if axis.startswith("-") else 1.0
    index = {"x": 0, "y": 1, "z": 2}[axis[-1]]
    vector = [0.0, 0.0, 0.0]
    vector[index] = sign
    return (vector[0], vector[1], vector[2])


def collect(ser, seconds, acc_lsb, gyro_lsb, gravity):
    """Averages the stream for `seconds`, rejecting samples taken while moving."""
    buf = bytearray()
    stats = {"packets": 0, "crc_errors": 0, "format_errors": 0}
    acc_samples = []
    gyro_samples = []
    skipped_moving = 0

    print("calibration: keep the IMU completely still for {:.1f} s ...".format(seconds))
    deadline = time.monotonic() + seconds
    last_report = time.monotonic()
    while time.monotonic() < deadline:
        chunk = ser.read(4096)
        if chunk:
            buf.extend(chunk)
        for record in parse_stream(buf, stats):
            ax = record.acc[0] / acc_lsb
            ay = record.acc[1] / acc_lsb
            az = record.acc[2] / acc_lsb
            gx = record.gyro[0] / gyro_lsb
            gy = record.gyro[1] / gyro_lsb
            gz = record.gyro[2] / gyro_lsb

            # Reject samples taken while the sensor moved.  Without this the gyro
            # mean would be polluted by real rotation and the saved "bias" would
            # then be subtracted forever.
            norm = math.sqrt(ax * ax + ay * ay + az * az)
            rate = math.sqrt(gx * gx + gy * gy + gz * gz)
            if abs(norm - 1.0) > 0.10 or rate > 3.0:
                skipped_moving += 1
                continue
            acc_samples.append((ax, ay, az))
            gyro_samples.append((gx, gy, gz))

        now = time.monotonic()
        if now - last_report >= 1.0:
            last_report = now
            remaining = max(0.0, deadline - now)
            print("  ... {} samples kept, {} rejected (moving), {:.0f} s left".format(
                len(acc_samples), skipped_moving, remaining))

    if not acc_samples or not gyro_samples:
        raise SystemExit(
            "calibration did not receive usable samples.\n"
            "  packets={} crc_errors={} format_errors={}\n"
            "  If packets is 0, check --port and that the board streams IMU data.\n"
            "  If crc_errors is high, check the baud rate (default 921600).".format(
                stats["packets"], stats["crc_errors"], stats["format_errors"])
        )

    def mean(values):
        return (
            statistics.fmean(v[0] for v in values),
            statistics.fmean(v[1] for v in values),
            statistics.fmean(v[2] for v in values),
        )

    acc_mean = mean(acc_samples)
    gyro_mean = mean(gyro_samples)
    acc_std = tuple(statistics.pstdev(v[i] for v in acc_samples) for i in range(3))
    gyro_std = tuple(statistics.pstdev(v[i] for v in gyro_samples) for i in range(3))

    # The stored accelerometer bias is the ERROR, so gravity is removed from the
    # mean first.  Skipping this made the viewer subtract 1 g from Z forever.
    acc_bias = tuple(acc_mean[i] - gravity[i] for i in range(3))

    return {
        "acc_bias_g": acc_bias,
        "gyro_bias_dps": gyro_mean,
        "acc_mean": acc_mean,
        "gyro_mean": gyro_mean,
        "acc_std": acc_std,
        "gyro_std": gyro_std,
        "count": len(acc_samples),
        "skipped": skipped_moving,
        "stats": stats,
    }


def print_report(result, gravity):
    """Prints the measurement and returns True when it looks trustworthy."""
    print("")
    print("---- measurement ----")
    print("  gravity reference : {}".format(gravity))
    print("  samples used      : {} (rejected {} as moving)".format(
        result["count"], result["skipped"]))
    print("  packets / crc     : {} / {}".format(
        result["stats"]["packets"], result["stats"]["crc_errors"]))
    print("  acc  mean (g)     : {:+.4f} {:+.4f} {:+.4f}".format(*result["acc_mean"]))
    print("  acc  stddev (g)   : {:.4f} {:.4f} {:.4f}".format(*result["acc_std"]))
    print("  acc  bias  (g)    : {:+.6f} {:+.6f} {:+.6f}".format(*result["acc_bias_g"]))
    print("  gyro mean (dps)   : {:+.4f} {:+.4f} {:+.4f}".format(*result["gyro_mean"]))
    print("  gyro stddev (dps) : {:.4f} {:.4f} {:.4f}".format(*result["gyro_std"]))

    ok = True
    # The |acc| should read 1 g; anything far from it means the sensor was not
    # still, or a full-scale assumption is wrong.
    norm = math.sqrt(sum(v * v for v in result["acc_mean"]))
    if abs(norm - 1.0) > 0.05:
        print("")
        print("  WARNING accelerometer magnitude is {:.3f} g, expected ~1.000 g.".format(norm))
        print("          The sensor was probably moving, or --acc-range does not match")
        print("          the board's full-scale setting. The saved bias would be wrong.")
        ok = False
    worst_std = max(result["gyro_std"])
    if worst_std > 0.5:
        print("")
        print("  WARNING gyro noise is {:.2f} dps while 'still'.".format(worst_std))
        print("          That is too high for a good calibration - the sensor moved.")
        ok = False
    if max(result["acc_bias_g"], key=abs) > 0.25:
        print("")
        print("  WARNING accelerometer bias exceeds 0.25 g, which is far more than a")
        print("          healthy BMI088 shows. Check --acc-range and --gravity-axis.")
        ok = False
    return ok


def build_parser():
    parser = argparse.ArgumentParser(
        description="Measure IMU zero bias and write imu_calibration.json.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--port", help="Windows COM port, for example COM36")
    parser.add_argument("--list-ports", action="store_true", help="list serial ports and exit")
    parser.add_argument("--seconds", type=float, default=20.0,
                        help="how long to average while still (default: 20)")
    parser.add_argument("--baud", type=int, default=921600,
                        help="CDC line coding (default: 921600)")
    parser.add_argument("--imu-device", choices=("bmi088", "scs3302"), default="bmi088",
                        help="payload layout selected on the board (default: bmi088)")
    parser.add_argument("--acc-range", type=int, choices=sorted(ACC_LSB_PER_G), default=3,
                        help="BMI088 accelerometer full scale in g (default: 3)")
    parser.add_argument("--gyro-range", type=int, choices=sorted(GYRO_LSB_PER_DPS), default=2000,
                        help="BMI088 gyroscope full scale in dps (default: 2000)")
    parser.add_argument("--gravity-axis", choices=("+x", "-x", "+y", "-y", "+z", "-z"),
                        default="+z",
                        help="axis pointing at the sky while still (default: +z)")
    parser.add_argument("--output", default="imu_calibration.json",
                        help="file to write (default: imu_calibration.json)")
    parser.add_argument("--dry-run", action="store_true",
                        help="measure and report, but do not write a file")
    parser.add_argument("--force", action="store_true",
                        help="write the file even when the measurement looks bad")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)

    if args.list_ports:
        list_serial_ports()
        return 0
    if not args.port:
        raise SystemExit("--port is required (use --list-ports to find the name)")
    if args.seconds <= 0:
        raise SystemExit("--seconds must be positive")

    if args.imu_device == "scs3302":
        acc_lsb = SCS3302_ACC_LSB_PER_G
        gyro_lsb = SCS3302_GYRO_LSB_PER_DPS
    else:
        acc_lsb = ACC_LSB_PER_G[args.acc_range]
        gyro_lsb = GYRO_LSB_PER_DPS[args.gyro_range]

    gravity = gravity_reference(args.gravity_axis)

    ser = open_port(args.port, args.baud)
    try:
        result = collect(ser, args.seconds, acc_lsb, gyro_lsb, gravity)
    finally:
        ser.close()

    trustworthy = print_report(result, gravity)

    payload = {
        "version": 1,
        "acc_bias_g": [round(v, 9) for v in result["acc_bias_g"]],
        "gyro_bias_dps": [round(v, 9) for v in result["gyro_bias_dps"]],
    }

    if args.dry_run:
        print("")
        print("--dry-run: nothing written. The file would contain:")
        print(json.dumps(payload, indent=2))
        return 0 if trustworthy else 1

    if not trustworthy and not args.force:
        print("")
        print("Refusing to write a bad calibration. Fix the cause, or re-run with")
        print("--force to save it anyway, or --dry-run to inspect only.")
        return 1

    path = Path(args.output)
    if path.parent and not path.parent.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8") as stream:
        json.dump(payload, stream, indent=2)
        stream.write("\n")

    print("")
    print("calibration: saved {}".format(path.resolve()))
    print("  Place this file next to DigiAcqClient.exe, or pass it with")
    print('  --calibration-file "{}"'.format(path.resolve()))
    return 0 if trustworthy else 1


if __name__ == "__main__":
    sys.exit(main())
