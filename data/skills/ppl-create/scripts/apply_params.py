#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""T0 fast path: change only existing INI keys, with value validation.

The skill's hard rule is "new scenes use a new ini, existing keys only".
This script enforces that rule mechanically instead of trusting a judgement call.

Usage:
    python3 apply_params.py --ini data/ini/base.ini --out /tmp/new.ini \
        --set sensor_top.sync_fps=30 --set Encode.u32Bitrate=8192
    python3 apply_params.py --ini data/ini/base.ini --out /tmp/new.ini --dry-run \
        --set Encode.nEncoderType=1
    python3 apply_params.py --card input/example/t0_config.yaml \
        --ini data/ini/ax650/cfg_og02c10_8cam_2lan.ini \
        --out data/skills/tmp/ppl-create/ex/cfg_ex_og02c10_1cam_2lan.ini

Exit codes: 0 = applied/dry-run clean; 1 = rejected values or unknown keys; 2 = usage.
"""

import glob
import os
import re
import sys

try:
    import yaml
except ImportError:
    sys.stderr.write("ERROR: PyYAML is required (pip install pyyaml)\n")
    sys.exit(2)

# section-prefix -> key -> (kind, lo, hi, enum)
KNOBS = {
    ("sensor_top", "sensor_num"):     ("int", 1, 8, None),
    ("sensor_top", "sync_mode"):      ("int", 0, 3, {0, 2, 3}),
    ("sensor_top", "sync_fps"):       ("int", 1, 120, None),
    ("Encode", "nEncoderType"):       ("int", 0, 2, {0, 1, 2}),
    ("Encode", "enRcMode"):           ("int", 0, 6, {1, 2, 3, 5, 6}),
    ("Encode", "u32Bitrate"):         ("int", 1, 200000, None),
    ("multiGrideDisplay", "enable"):  ("int", 0, 1, {0, 1}),
    ("multiGrideDisplay", "grideSource"): ("int", -1, 8, None),
    ("multiGrideDisplay", "grideLine"):   ("int", 0, 8, None),
    ("multiGrideDisplay", "grideRow"):    ("int", 0, 8, None),
}
SENSOR_KEYS = {
    "nWidth": ("int", 16, 8192, None),
    "nHeight": ("int", 16, 8192, None),
    "eSnsMode": ("int", 0, 4, None),
    "eLaneNum": ("int", 1, 4, None),
    "enable": ("int", 0, 1, {0, 1}),
    # Hardware wiring + MIPI timing. Leaving these at the template's values is how a new
    # scene silently ends up with the wrong lane rate (e.g. OG02C10 needs 1499, not 799).
    "nDevId": ("int", 0, 15, None),
    "nPipeId": ("int", 0, 15, None),
    "nRxDev": ("int", 0, 15, None),
    "nSnsClkIdx": ("int", 0, 3, None),
    "sdrDataRate": ("int", 100, 5000, None),
    "hdrDataRate": ("int", 100, 5000, None),
    "sdrSettingIndex": ("int", 0, 31, None),
    "hdrSettingIndex": ("int", 0, 31, None),
    "eRawType": ("int", 8, 16, {8, 10, 12, 14, 16}),
}

# Keys copied verbatim from a baseline ini's [sensorN] section when the card names one.
# These cannot be derived from width/height/lane count; they come from the board wiring and
# the sensor driver's timing tables.
BASELINE_SENSOR_KEYS = (
    "nDevId", "nPipeId", "nRxDev", "nSnsClkIdx",
    "sdrDataRate", "hdrDataRate", "eLaneNum", "eRawType",
    "sdrSettingIndex", "hdrSettingIndex",
    "sdrSensorTuningBinName", "hdrSensorTuningBinName",
)

LINE_RE = re.compile(r"^(\s*)([A-Za-z0-9_]+)(\s*=\s*)([^;]*?)(\s*;.*)?$")
SECTION_RE = re.compile(r"^\s*\[([^\]]+)\]\s*$")


def err(msg):
    print("[ERROR] " + msg)


def warn(msg):
    print("[WARN]  " + msg)


def knob_rule(section, key):
    if (section, key) in KNOBS:
        return KNOBS[(section, key)]
    if re.match(r"^sensor\d+$", section) and key in SENSOR_KEYS:
        return SENSOR_KEYS[key]
    return None


def check_value(section, key, raw):
    rule = knob_rule(section, key)
    if not rule:
        return None, "no validation rule for %s.%s (refusing to add/guess a key)" % (section, key)
    kind, lo, hi, enum = rule
    try:
        val = int(str(raw), 0)
    except ValueError:
        return None, "%s.%s must be an integer, got %r" % (section, key, raw)
    if val < lo or val > hi:
        return None, "%s.%s=%d out of range [%d,%d]" % (section, key, val, lo, hi)
    if enum is not None and val not in enum:
        return None, "%s.%s=%d not in %s" % (section, key, val, sorted(enum))
    if key in ("nWidth", "nHeight") and val % 16 != 0:
        return None, "%s.%s=%d is not 16-aligned; AX650 sensor/ISP requires 16" % (section, key, val)
    return val, None


def read_ini(path):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines(keepends=True)
    sections = {}
    cur = ""
    for i, line in enumerate(lines):
        s = line.rstrip("\r\n")
        m = SECTION_RE.match(s)
        if m:
            cur = m.group(1)
            sections.setdefault(cur, [])
            continue
        m = LINE_RE.match(s)
        if m and cur:
            sections.setdefault(cur, []).append((i, m.group(2), m))
    return lines, sections


def set_key(lines, sections, section, key, value):
    if section not in sections:
        return False, "section [%s] not found" % section
    for i, k, m in sections[section]:
        if k == key:
            old = m.group(4).strip()
            raw = lines[i]
            ending = "\r\n" if raw.endswith("\r\n") else ("\n" if raw.endswith("\n") else "")
            comment = m.group(5) or ""
            lines[i] = "%s%s%s%s%s%s" % (m.group(1), m.group(2), m.group(3),
                                         value, comment, ending or "\n")
            return True, old
    return False, "key %s not found in [%s] (the skill never adds parser keys)" % (key, section)


def read_sensor_section(path, idx):
    """Return {key: value} of [sensor<idx>] from an existing ini (values kept as strings)."""
    lines, sections = read_ini(path)
    out = {}
    for _, k, m in sections.get("sensor%d" % idx, []):
        out[k] = m.group(4).strip()
    return out


def read_section(path, name):
    """Return {key: value} of an arbitrary ini section."""
    lines, sections = read_ini(path)
    return {k: m.group(4).strip() for _, k, m in sections.get(name, [])}


def pick_sensor_profile(ini_dir, model, fps):
    """Find an existing ini whose [sensor_top] sync_fps matches and (optionally) the same model.

    Frame rate is not a free knob: 30fps and 60fps need different sdrSettingIndex /
    sdrDataRate pairs (e.g. OG02C10: 30fps -> idx 0 / 1499, 60fps -> idx 10 / 799).
    Deriving the pairing from an existing ini beats hard-coding a table that goes stale.
    """
    if not ini_dir or not os.path.isdir(ini_dir):
        return None, "ini directory not found"
    best = None
    for p in sorted(glob.glob(os.path.join(ini_dir, "*.ini"))):
        top = read_section(p, "sensor_top")
        try:
            f = int(str(top.get("sync_fps", "0")).split()[0], 0)
        except (ValueError, IndexError):
            continue
        if f != fps:
            continue
        s0 = read_sensor_section(p, 0)
        lib = s0.get("nSensorLibName", "")
        if model and model not in lib and model not in os.path.basename(p):
            continue
        best = p
        break
    if best:
        return best, None
    return None, "no existing ini with sync_fps=%d for model %s" % (fps, model or "?")


def card_sets(card_path, ini_dir=None, fps_override=None):
    """Translate an intent card into (section, key, value) tuples.

    Returns (sets, n_cam). `sets` values are ints for validated knobs and strings for
    baseline-copied sensor keys. The caller sets per-camera `enable` from `n_cam`.
    """
    with open(card_path, "r", encoding="utf-8") as f:
        doc = yaml.safe_load(f) or {}
    sets = []
    sensors = doc.get("sensors") or {}
    resolved = sensors.get("resolved") or {}
    cameras = resolved.get("cameras") or []
    n_cam = sum(int(x.get("count", 0)) for x in sensors.get("cameras") or [])

    # 1) Inherit wiring / MIPI timing from a known-good baseline ini. Width/height/lane count
    #    cannot reproduce these; copying them is what "reuse the existing N-camera config" means.
    #
    #    The frame rate decides the sensor mode: the same model needs different
    #    sdrSettingIndex / sdrDataRate at 30fps and 60fps. If the card names a base ini whose
    #    sync_fps disagrees with the requested fps, look for a profile that actually matches
    #    instead of silently inheriting the wrong timing.
    fps_req = fps_override if isinstance(fps_override, int) else (sensors.get("overrides") or {}).get("sync_fps")
    cams = sensors.get("cameras") or []
    model = str(cams[0].get("model", "")) if cams else ""
    search_dir = ini_dir

    base_ini = resolved.get("base_ini")
    base_src = None
    if base_ini and os.path.isfile(base_ini):
        search_dir = search_dir or os.path.dirname(os.path.abspath(base_ini))
        try:
            bfps = int(str(read_section(base_ini, "sensor_top").get("sync_fps", "0")).split()[0], 0)
        except (ValueError, IndexError):
            bfps = None
        if isinstance(fps_req, int) and bfps is not None and bfps != fps_req:
            warn("%s is a %dfps profile but the card asks for %dfps; searching for a matching one"
                 % (os.path.basename(base_ini), bfps, fps_req))
            hit, why = pick_sensor_profile(search_dir, model, fps_req)
            if hit:
                base_src = hit
                print("  [ INFO ] sensor timing from %s (%dfps)" % (os.path.basename(hit), fps_req))
            else:
                warn("%s; keeping %s (timing may not match the frame rate)"
                     % (why, os.path.basename(base_ini)))
                base_src = base_ini
        else:
            base_src = base_ini
    elif isinstance(fps_req, int) and search_dir:
        hit, why = pick_sensor_profile(search_dir, model, fps_req)
        if hit:
            base_src = hit
            print("  [ INFO ] sensor timing auto-selected: %s (%dfps)"
                  % (os.path.basename(hit), fps_req))
        else:
            warn(why + "; sensor timing stays at the template's values")
    elif base_ini:
        warn("resolved.base_ini not found: %s" % base_ini)

    if base_src:
        idxs = [int(c.get("cam")) for c in cameras if isinstance(c.get("cam"), int)] or list(range(n_cam))
        for idx in idxs:
            base = read_sensor_section(base_src, idx)
            if not base:
                warn("baseline %s has no [sensor%d]; left untouched" % (base_src, idx))
                continue
            sec = "sensor%d" % idx
            for k in BASELINE_SENSOR_KEYS:
                if k in base:
                    sets.append((sec, k, base[k]))

    # 2) Explicit per-camera overrides from the card win over the baseline.
    for c in cameras:
        sec = "sensor%s" % c.get("cam")
        for field, key in (("w", "nWidth"), ("h", "nHeight"), ("dev", "nDevId"),
                           ("pipe", "nPipeId"), ("rx", "nRxDev"), ("mclk", "nSnsClkIdx"),
                           ("lanes", "eLaneNum"), ("raw", "eRawType")):
            if isinstance(c.get(field), int):
                sets.append((sec, key, c[field]))
        if isinstance(c.get("data_rate"), int):
            sets.append((sec, "sdrDataRate", c["data_rate"]))
            sets.append((sec, "hdrDataRate", c["data_rate"]))
        if isinstance(c.get("fps"), int):
            # the sensor's own fps is not an [sensorN] key; sync_fps is the global knob
            pass
    if n_cam:
        sets.append(("sensor_top", "sensor_num", n_cam))
    sync = str((sensors.get("overrides") or {}).get("sync", "none")).lower()
    sync_mode = {"none": 0, "pwm35": 2, "pwm": 2, "gpio": 3}.get(sync)
    if sync_mode is not None:
        sets.append(("sensor_top", "sync_mode", sync_mode))
    if isinstance(fps_req, int) and fps_req > 0:
        sets.append(("sensor_top", "sync_fps", fps_req))
    vencs = (doc.get("venc") or {}).get("channels") or []
    if vencs:
        v = vencs[0]
        codec = str(v.get("codec", "")).upper()
        if codec in ("H264", "H265"):
            sets.append(("Encode", "nEncoderType", 1 if codec == "H265" else 0))
        if isinstance(v.get("bitrate"), int):
            sets.append(("Encode", "u32Bitrate", v["bitrate"]))
    sw = doc.get("sw") or {}
    has_grid = any(isinstance(c, dict) and str(c.get("kind", "")).lower() in ("grid", "merge")
                   for c in sw.values())
    if sw:
        sets.append(("multiGrideDisplay", "enable", 1 if has_grid else 0))
        # Grid layout belongs to the card when the user describes it (e.g. "1x4").
        grid = next((c for c in sw.values()
                     if isinstance(c, dict) and str(c.get("kind", "")).lower() in ("grid", "merge")), None)
        if grid:
            for field, key in (("columns", "grideLine"), ("rows", "grideRow"),
                               ("sources", "grideSource")):
                if isinstance(grid.get(field), int):
                    sets.append(("multiGrideDisplay", key, grid[field]))
    return sets, n_cam


def main():
    args = sys.argv[1:]
    if not args:
        sys.stderr.write(__doc__)
        return 2
    ini = out = card = None
    dry = False
    sets = []
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--ini" and i + 1 < len(args):
            ini = args[i + 1]; i += 2
        elif a == "--out" and i + 1 < len(args):
            out = args[i + 1]; i += 2
        elif a == "--card" and i + 1 < len(args):
            card = args[i + 1]; i += 2
        elif a == "--dry-run":
            dry = True; i += 1
        elif a == "--set" and i + 1 < len(args):
            sets.append(args[i + 1]); i += 2
        else:
            i += 1

    if not ini or not os.path.isfile(ini):
        sys.stderr.write("ERROR: --ini <existing.ini> is required\n")
        return 2
    if not out:
        out = ini + ".new"
    card_list = []
    n_cam = None
    if card:
        if not os.path.isfile(card):
            sys.stderr.write("ERROR: card not found: %s\n" % card)
            return 2
        _ov = {}
        for _item in sets:
            if "=" in _item and "." in _item.split("=", 1)[0]:
                _l, _v = _item.split("=", 1)
                _s, _k = _l.rsplit(".", 1)
                try:
                    _ov[(_s, _k)] = int(_v, 0)
                except ValueError:
                    _ov[(_s, _k)] = _v
        card_list, n_cam = card_sets(card, os.path.dirname(os.path.abspath(ini)),
                                     _ov.get(("sensor_top", "sync_fps")))

    lines, sections = read_ini(ini)
    changes = []
    failed = 0

    def apply_one(section, key, raw, literal=False):
        nonlocal failed
        if literal:
            val = raw
        else:
            val, why = check_value(section, key, raw)
            if why:
                err(why)
                failed += 1
                return
        ok, old = set_key(lines, sections, section, key, val)
        if not ok:
            err(old)
            failed += 1
            return
        changes.append((section, key, old, val))

    # Baseline-copied sensor keys are literals (strings such as tuning bin names included).
    for section, key, val in card_list:
        literal = isinstance(val, str)
        apply_one(section, key, val, literal=literal)

    for item in sets:
        if "=" not in item or "." not in item.split("=", 1)[0]:
            err("bad --set '%s' (expected section.key=value)" % item)
            failed += 1
            continue
        lhs, raw = item.split("=", 1)
        section, key = lhs.rsplit(".", 1)
        apply_one(section, key, raw)

    # Per-camera enable follows the card's camera count: the template may enable fewer paths
    # than the scene needs (this is how a 8-camera scene silently ran with 4).
    if n_cam is not None:
        for sec in sorted(sections):
            m = re.match(r"^sensor(\d+)$", sec)
            if not m:
                continue
            want = 1 if int(m.group(1)) < n_cam else 0
            ok, old = set_key(lines, sections, sec, "enable", want)
            if ok:
                changes.append((sec, "enable", old, want))

    print("== %s -> %s ==" % (ini, out))
    for section, key, old, new in changes:
        print("  [%s] %s: %r -> %r" % (section, key, old, new))
    if failed:
        print("[FAIL] %d rejected change(s); nothing written" % failed)
        return 1
    if not changes:
        print("[WARN] no changes")
    if dry:
        print("[OK] dry-run, not written")
        return 0
    with open(out, "w", encoding="utf-8") as f:
        f.writelines(lines)
    print("[OK] written: %s" % out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
