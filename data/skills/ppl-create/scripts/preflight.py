#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Pre-board static self-check for a generated PPL scene.

Run this AFTER the scene compiles and BEFORE deploying to a board. It catches the class of
defects that compile cleanly but crash or no-op at boot:

  A. a pruned module's config pointer is dereferenced with no NULL guard (SIGSEGV at boot)
  B. a pruned init() used to set an output field that nobody sets any more (e.g. u32RtspChnCnt,
     which made VENC refuse to start and RTSP stay empty)
  C. the ini enables fewer sensor paths than sensor_num (the scene silently runs N-k cameras)
  D. the ini's sensor timing differs from the known-good baseline for the same model
     (e.g. sdrDataRate 799 vs 1499 -> MIPI carries no data, VIN counters stay 0)
  E. a geometry (grid tile / canvas) is still derived from a macro that the scene no longer uses
  F. frame pixels are read through u64VirAddr without an AX_SYS_Mmap fallback.  On AX637 the
     public VB pool is not mapped, so IVPS GetChnFrame returns u64VirAddr=0 and the first
     direct dereference SIGSEGVs (PC-637-10)
  G. AX_VENC_JpegEncodeOneFrame is called while bJpegOneShotEnable stays FALSE: the caller-owned
     bitstream buffer is never allocated, so snapshots fail at runtime

Usage:
    python3 scripts/preflight.py --scene grid_native \
        --plan out/grid_native/plan.json \
        --ini data/skills/tmp/ppl-create/grid_native/cfg_grid_native_og02c10_stitch.ini

Exit codes: 0 = clean (warnings allowed); 1 = at least one FAIL.
"""

import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_plan as cp          # reuse MODULE_POINTERS / _deref_is_guarded

def _find_root():
    env = os.environ.get("FLEX_VISION_ROOT")
    if env and os.path.isdir(os.path.join(env, "src", "media_front_ppl")):
        return os.path.abspath(env)
    # scripts -> ppl-create -> skills -> data -> <flex_vision>
    cand = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))
    if os.path.isdir(os.path.join(cand, "src", "media_front_ppl")):
        return cand
    return cand


ROOT = _find_root()

# init() calls that the scene may skip, and the *runtime output fields* they own. A pruned
# module's own pointer is expected to stay NULL; what matters is a field the rest of the
# program needs (RTSP channel count, for instance). Keep this table narrow and evidence-based.
INIT_OWNS = {
    # uvc_init used to compute the RTSP channel count even when UVC was not selected.
    # Skipping it left u32RtspChnCnt == 0: VENC refused to start and RTSP stayed empty.
    "media_cfg_uvc_init": ["u32RtspChnCnt"],
}

fails = []
warns = []


def ok(msg):
    print("  [ OK ] " + msg)


def warn(msg):
    print("  [WARN] " + msg)
    warns.append(msg)


def bad(msg):
    print("  [FAIL] " + msg)
    fails.append(msg)


def read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def parse_ini(path):
    """Return {section: {key: (value, lineno)}} plus the raw line list."""
    secs, cur = {}, "__head__"
    lines = read(path).splitlines()
    secs[cur] = {}
    for i, l in enumerate(lines, 1):
        s = l.strip()
        m = re.match(r"^\[(.+?)\]", s)
        if m:
            cur = m.group(1)
            secs.setdefault(cur, {})
            continue
        m = re.match(r"^([A-Za-z0-9_]+)\s*=\s*([^;]*)(;.*)?$", s)
        if m:
            secs.setdefault(cur, {})[m.group(1)] = (m.group(2).strip(), i)
    return secs, lines


def _plan_active_modules(plan):
    """Modules the plan actually uses; a module in use is not "pruned" and must not
    be forced to have NULL guards on the baseline pattern."""
    active = set()
    for n in (plan or {}).get("nodes") or []:
        kind = str(n.get("kind", "")).lower()
        role = str(n.get("role", "")).upper()
        if kind in ("skel", "ives", "rgn"):
            active.add(kind)
        if kind == "ivps_chn" and role in ("JPEG", "JPEG_MANUAL", "AVS"):
            active.add("jpeg")
        if kind == "venc" and (role == "JPEG" or str(n.get("codec", "")).upper() in ("JPEG", "MJPEG")):
            active.add("jpeg")
    return active


def check_unguarded_deref(scene_dir, plan):
    print("== A. pruned-module dereference guards ==")
    active = _plan_active_modules(plan)
    hits = 0
    for mod, ptrs in cp.MODULE_POINTERS.items():
        if mod in active:
            ok("%s is in the plan data flow; guard check skipped" % mod)
            continue
        for p in sorted(glob.glob(os.path.join(scene_dir, "*.c"))):
            raw = read(p).splitlines()
            for idx, line in enumerate(raw):
                for ptr in ptrs:
                    if not re.search(re.escape(ptr) + r"\s*->", line):
                        continue
                    if not cp._deref_is_guarded(raw, idx, ptr):
                        bad("%s:%d dereferences %s with no NULL guard (%s pruned)"
                            % (os.path.basename(p), idx + 1, ptr, mod))
                        hits += 1
    if not hits:
        ok("every dereference of a pruned-module pointer is guarded")


def _fn_range(lines, name):
    """Return (start, end) line indexes of a function definition, or None."""
    start = None
    for i, l in enumerate(lines):
        if re.match(r"^(?:static\s+)?\w[\w \*]*\b" + re.escape(name) + r"\s*\(", l):
            start = i
            break
    if start is None:
        return None
    for j in range(start + 1, len(lines)):
        if lines[j].startswith("}"):
            return (start, j)
    return None


def check_init_side_effects(scene_dir):
    print("== B. fields owned by skipped init() calls ==")
    src = read(os.path.join(scene_dir, "media_cfg.c"))
    if not src:
        warn("media_cfg.c not found")
        return
    lines = src.splitlines()
    skipped = set(re.findall(r"/\*[^\n]*?\b(media_cfg_\w+_init)\s*\(", src))
    skipped |= set(re.findall(r"//[^\n]*?\b(media_cfg_\w+_init)\s*\(", src))
    if not skipped:
        ok("no init() call is commented out")
        return
    print("       skipped init: %s" % ", ".join(sorted(skipped)))
    print("       (a pruned module's own pointer staying NULL is expected; only runtime fields are checked)")
    for init in sorted(skipped):
        rng = _fn_range(lines, init)
        for field in INIT_OWNS.get(init, []):
            # A replacement must live OUTSIDE the pruned init()'s own body -- the body still
            # contains the original assignment even though it is never called.
            assigned = False
            for i, l in enumerate(lines):
                if rng and rng[0] <= i <= rng[1]:
                    continue
                if re.search(r"->\s*%s\s*=\s*(?!NULL)" % re.escape(field), l):
                    assigned = True
                    break
            if assigned:
                ok("%s: %s is assigned elsewhere" % (init, field))
            else:
                bad("%s was skipped but %s is never assigned a real value outside it; the runtime "
                    "sees 0 (this is how RTSP stayed empty)" % (init, field))


def check_sensor_enable(secs):
    print("== C. sensor enable count vs sensor_num ==")
    top = secs.get("sensor_top", {})
    num = top.get("sensor_num")
    if not num:
        warn("no [sensor_top] sensor_num in ini")
        return
    try:
        n = int(num[0], 0)
    except ValueError:
        warn("sensor_num is not an integer: %r" % num[0])
        return
    enabled = []
    for name, kv in secs.items():
        m = re.match(r"^sensor(\d+)$", name)
        if not m:
            continue
        v = kv.get("enable", ("1", 0))[0]
        if str(v).strip() in ("1", "true", "TRUE"):
            enabled.append(int(m.group(1)))
    if len(enabled) < n:
        bad("sensor_num=%d but only %d [sensorN] paths are enabled (%s); the scene silently "
            "runs with fewer cameras" % (n, len(enabled), enabled))
    else:
        ok("sensor_num=%d, %d path(s) enabled" % (n, len(enabled)))


SENSOR_TIMING_KEYS = ("sdrSettingIndex", "sdrDataRate", "hdrDataRate",
                      "eLaneNum", "nRxDev", "eRawType")


def _ini_model(path):
    secs, _ = parse_ini(path)
    lib = secs.get("sensor0", {}).get("nSensorLibName", ("", 0))[0]
    m = re.search(r"libsns_(\w+)\.so", lib)
    return m.group(1) if m else None


def _ini_fps(path):
    secs, _ = parse_ini(path)
    v = secs.get("sensor_top", {}).get("sync_fps", ("0", 0))[0]
    try:
        return int(str(v).split()[0], 0)
    except (ValueError, IndexError):
        return None


def check_sensor_timing(secs, ini_path):
    print("== D. sensor timing vs known-good baseline ==")
    model = None
    kv = secs.get("sensor0", {})
    lib = kv.get("nSensorLibName", ("", 0))[0]
    m = re.search(r"libsns_(\w+)\.so", lib)
    if m:
        model = m.group(1)
    if not model or not ini_path:
        warn("cannot identify the sensor model from [sensor0]; skipped")
        return

    fps = None
    v = secs.get("sensor_top", {}).get("sync_fps", ("0", 0))[0]
    try:
        fps = int(str(v).split()[0], 0)
    except (ValueError, IndexError):
        pass
    if fps is None:
        warn("sync_fps is not numeric; skipped")
        return

    ini_dir = os.path.dirname(os.path.abspath(ini_path))
    # Identify the model from [sensor0]'s driver, not the file name: a baseline such as
    # case1_4cam_stitch.ini does not carry the model in its name but is a valid 60fps profile.
    cands = []
    for p in glob.glob(os.path.join(ini_dir, "*.ini")):
        if os.path.abspath(p) == os.path.abspath(ini_path):
            continue
        if _ini_model(p) == model:
            cands.append(p)
    if not cands:
        warn("no other ini in %s mentions %s; cannot cross-check timing" % (ini_dir, model))
        return

    # Frame rate decides the sensor mode: 30fps and 60fps are different setting index / data
    # rate pairs for the same sensor. Compare only against a baseline that runs the same fps.
    same = [p for p in cands if _ini_fps(p) == fps]
    if same:
        base_path = max(same, key=lambda p: len(re.findall(r"^\[sensor\d+\]", read(p), re.M)))
    else:
        base_path = max(cands, key=lambda p: len(re.findall(r"^\[sensor\d+\]", read(p), re.M)))
        warn("no baseline in %s runs sync_fps=%d; comparing against %s anyway"
             % (ini_dir, fps, os.path.basename(base_path)))

    base, _ = parse_ini(base_path)
    b0 = base.get("sensor0", {})
    s0 = secs.get("sensor0", {})
    diffs = []
    for k in SENSOR_TIMING_KEYS:
        if k in b0 and k in s0 and b0[k][0] != s0[k][0]:
            diffs.append("%s: %s (baseline %s)" % (k, s0[k][0], b0[k][0]))
    if diffs:
        bad("sensor timing differs from %s (%dfps): %s. A mismatched setting index or lane "
            "rate means MIPI carries no data (VIN counters stay 0) or the frame rate is wrong."
            % (os.path.basename(base_path), fps, "; ".join(diffs)))
    else:
        ok("sensor timing matches %s (%dfps)" % (os.path.basename(base_path), fps))


def check_geometry_source(scene_dir, plan):
    print("== E. geometry single source ==")
    has_grid = False
    for name, cfg in ((plan or {}).get("sw") or {}).items():
        if isinstance(cfg, dict) and str(cfg.get("kind", "")).lower() in ("grid", "merge"):
            has_grid = True
    if plan and not has_grid:
        ok("no grid/merge pipeline in the plan; tile geometry not applicable")
        return
    src = read(os.path.join(scene_dir, "media_cfg.c"))
    header = read(os.path.join(scene_dir, "media_cfg.h"))
    if "MEDIA_GRIDDISP_TILE_WIDTH" not in header:
        ok("no legacy tile macro in media_cfg.h")
        return
    # Only the three functions that size the grid pipeline matter; stereo visualization also
    # uses the macro and is unrelated to the canvas.
    relevant = {"media_cfg_ivps_init", "media_cfg_mem_init", "media_cfg_griddisp_init"}
    lines = src.splitlines()
    ranges, start, name = [], None, None
    for i, l in enumerate(lines):
        m = re.match(r"^(?:static\s+)?AX_S32\s+(media_cfg_\w+)\(", l)
        if m:
            start, name = i, m.group(1)
        elif start is not None and l.startswith("}"):
            ranges.append((name, start, i))
            start, name = None, None
    uses = []
    for fn, a, b in ranges:
        if fn not in relevant:
            continue
        for i in range(a, b + 1):
            if "MEDIA_GRIDDISP_TILE_WIDTH" in lines[i]:
                uses.append(i + 1)
    if uses:
        bad("MEDIA_GRIDDISP_TILE_WIDTH still sizes the grid pipeline at media_cfg.c:%s; "
            "the tile geometry must come from one place, otherwise the pool and the IVPS output "
            "disagree (this caused an OOM)" % ", ".join(str(u) for u in uses))
    else:
        ok("grid tile geometry has a single source")


def check_frame_pixel_access(scene_dir):
    """F: any user-space pixel read must survive u64VirAddr == 0 (AX637 public pool is unmapped)."""
    print("== F. frame pixel access (u64VirAddr / AX_SYS_Mmap) ==")
    hits = []
    files_with_map = 0
    files_with_guard = 0
    for p in sorted(glob.glob(os.path.join(scene_dir, "*.c"))):
        txt = read(p)
        for m in re.finditer(r"u64VirAddr\s*\[", txt):
            hits.append("%s:%d" % (os.path.basename(p), txt.count("\n", 0, m.start()) + 1))
        if "AX_SYS_Mmap" in txt:
            files_with_map += 1
        if re.search(r"u64VirAddr\s*\[\s*0\s*\]\s*\)", txt) or \
           re.search(r"!\s*[A-Za-z0-9_\.\->]*u64VirAddr", txt):
            files_with_guard += 1

    if not hits:
        ok("no direct u64VirAddr access")
        return
    if files_with_map == 0:
        bad("scene reads frame pixels via u64VirAddr (%s) but never uses AX_SYS_Mmap; "
            "IVPS GetChnFrame may return vir=0 and the first frame SIGSEGVs (PC-637-10)"
            % ", ".join(hits[:6]))
    elif files_with_guard == 0:
        warn("u64VirAddr access found (%s) with AX_SYS_Mmap but no explicit zero check; "
             "confirm the physical-address fallback is reachable" % ", ".join(hits[:6]))
    else:
        ok("u64VirAddr access has a zero check and an AX_SYS_Mmap fallback (%d site(s))"
           % len(hits))


def check_jpeg_oneshot(scene_dir):
    """G: AX_VENC_JpegEncodeOneFrame needs the setup-time bitstream buffer."""
    print("== G. one-frame JPEG buffer ==")
    txt = "".join(read(p) for p in glob.glob(os.path.join(scene_dir, "*.c")))
    if "sdk_hal_venc_jpegEncodeOneFrame" not in txt:
        ok("no AX_VENC_JpegEncodeOneFrame caller")
        return
    assigns = re.findall(r"bJpegOneShotEnable\s*=\s*([^;]+);", txt)
    if any("APP_TRUE" in a for a in assigns):
        ok("bJpegOneShotEnable can be TRUE for the snapshot path")
    else:
        bad("scene calls sdk_hal_venc_jpegEncodeOneFrame but bJpegOneShotEnable is never TRUE; "
            "the one-shot bitstream buffer is not allocated and snapshots fail at runtime")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scene", required=True, help="scene name, e.g. grid_native")
    ap.add_argument("--plan", default="", help="out/<scene>/plan.json (optional)")
    ap.add_argument("--ini", default="", help="scene ini path (optional but recommended)")
    args = ap.parse_args()

    scene_dir = os.path.join(ROOT, "src", "media_" + args.scene)
    if not os.path.isdir(scene_dir):
        print("ERROR: scene dir not found: %s" % scene_dir)
        return 2

    ini = args.ini
    plan = {}
    if not ini and args.plan or args.plan:
        try:
            import json
            plan = json.load(open(args.plan, encoding="utf-8"))
            if not ini:
                ini = plan.get("ini_plan", {}).get("new_file", "")
                if ini:
                    ini = os.path.join(ROOT, ini)
        except (OSError, ValueError):
            pass

    print("== preflight: %s ==" % args.scene)
    print("   scene: %s" % scene_dir)
    print("   ini  : %s" % (ini or "(not given)"))

    check_unguarded_deref(scene_dir, plan)

    if ini and os.path.isfile(ini):
        secs, _ = parse_ini(ini)
        check_sensor_enable(secs)
        check_sensor_timing(secs, ini)
    else:
        warn("ini not found; C/D skipped")
    check_init_side_effects(scene_dir)
    check_geometry_source(scene_dir, plan)
    check_frame_pixel_access(scene_dir)
    check_jpeg_oneshot(scene_dir)

    print("\nResult: FAIL=%d WARN=%d" % (len(fails), len(warns)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
