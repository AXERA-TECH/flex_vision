#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Print the fps / lane / settingIndex matrix of a sensor driver, plus verified MIPI rates.

Usage:
    fps_matrix.py --driver <.../component/isp_proton/sensor/ov_og02c10> [--fps 60]
                  [--ini-root <flex_vision>]

Why this exists:
    On AX650 the frame rate alone does NOT select the sensor register set, and the
    MIPI lane rate must match the selected set.  Measured on OG02C10 (2026-11-22):
        30fps -> sdrSettingIndex=6  sdrDataRate=1499
        60fps -> sdrSettingIndex=10 sdrDataRate=799
    Copying 30fps values into a 60fps ini opens the camera but VIN produces 0-1
    frames.  This script extracts the matrix from <sensor>_settings.h and reads
    the verified sdrDataRate values from the project's data/ini.

Exit codes: 0 ok; 2 usage/driver error.
"""

import argparse
import glob
import os
import re
import sys


def parse_enum(settings_h):
    """[(index, name, width, height, lanes, fps, mode)] from the e_<MODEL> enum."""
    text = open(settings_h, encoding="utf-8", errors="ignore").read()
    m = re.search(r"typedef\s+enum[^{]*\{([^}]*)\}", text, re.S)
    if not m:
        return []
    rows, cur = [], -1
    for raw in m.group(1).split(","):
        item = raw.split("/*")[0].strip()
        if not item:
            continue
        name, _, val = item.partition("=")
        name = name.strip()
        if val.strip():
            try:
                cur = int(val.strip(), 0)
            except ValueError:
                continue
        else:
            cur += 1
        if not name.startswith("e_"):
            continue
        w = re.search(r"(\d{3,5})[xX](\d{3,5})", name)
        lanes = re.search(r"(\d)lane", name, re.I)
        fps = re.search(r"(\d{2,3})fps", name, re.I)
        mode = "HDR" if "hdr" in name.lower() else "SDR"
        rows.append((cur, name,
                     int(w.group(1)) if w else None,
                     int(w.group(2)) if w else None,
                     int(lanes.group(1)) if lanes else None,
                     int(fps.group(1)) if fps else None,
                     mode))
    return rows


def verified_rates(ini_root, model):
    """{fps: (sdrDataRate, sdrSettingIndex, ini)} from data/ini."""
    out = {}
    if not ini_root:
        return out
    for path in sorted(glob.glob(os.path.join(ini_root, "data", "ini", "*.ini"))):
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        if model and model not in text.lower():
            continue
        fps_m = re.search(r"(?m)^\s*sync_fps\s*=\s*(\d+)", text)
        rate_m = re.search(r"(?m)^\s*sdrDataRate\s*=\s*(\d+)", text)
        idx_m = re.search(r"(?m)^\s*sdrSettingIndex\s*=\s*(\d+)", text)
        if not (fps_m and rate_m):
            continue
        fps = int(fps_m.group(1))
        out.setdefault(fps, (int(rate_m.group(1)),
                             int(idx_m.group(1)) if idx_m else None,
                             os.path.basename(path)))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--driver", required=True, help="sensor driver directory")
    ap.add_argument("--fps", type=int, help="only show entries for this fps")
    ap.add_argument("--ini-root", default=os.getcwd(),
                    help="flex_vision root used to read verified data/ini values")
    args = ap.parse_args()

    driver = os.path.abspath(args.driver)
    if not os.path.isdir(driver):
        sys.stderr.write("ERROR: not a directory: %s\n" % driver)
        return 2
    settings = glob.glob(os.path.join(driver, "*_settings.h"))
    if not settings:
        sys.stderr.write("ERROR: no *_settings.h under %s\n" % driver)
        return 2

    model = os.path.basename(driver).split("_")[-1]
    rows = parse_enum(settings[0])
    print("## %s settings matrix (%s)\n" % (model, os.path.basename(settings[0])))
    print("| idx | lanes | mode | size | fps | enum |")
    print("|---:|---:|---|---|---:|---|")
    for idx, name, w, h, lanes, fps, mode in rows:
        if args.fps and fps != args.fps:
            continue
        print("| %d | %s | %s | %s | %s | `%s` |"
              % (idx, lanes if lanes else "-", mode,
                 ("%dx%d" % (w, h)) if w else "-", fps if fps else "-", name))

    rates = verified_rates(args.ini_root, model)
    if rates:
        print("\n### Verified sdrDataRate in data/ini (same sensor)\n")
        print("| fps | sdrDataRate | sdrSettingIndex | ini |")
        print("|---:|---:|---:|---|")
        for fps in sorted(rates):
            rate, idx, ini = rates[fps]
            print("| %d | %d | %s | `%s` |" % (fps, rate, idx if idx is not None else "-", ini))
        print("\nPut the matching (sdrSettingIndex, sdrDataRate) pair into the sensor "
              "section; never copy the 30fps rate into a 60fps ini (PC-127).")
    else:
        print("\nNo verified ini for this sensor under %s/data/ini." % args.ini_root)
        print("Run a 30fps baseline first, then derive 60fps values from the driver's "
              "own sample ini or the vendor; do not extrapolate linearly (PC-127).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
