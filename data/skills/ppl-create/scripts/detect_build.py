#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Detect whether the local SDK project build is already complete.

The ppl-create skill must not ask the user for a build model when this SDK tree
already has a completed project build: the PPL compile should reuse that
project's key (the same keys `make plist` prints).

Detection is read-only:
  * SDK root = the nearest ancestor of the flex_vision root that contains both
    `build/` and `msp/`, or $FV_SDK_ROOT when set;
  * a project build is complete when `build/out/<key>/` has an `images/`
    payload, a `timestamp` marker, or a packaged image (*.axp/*.swu/*.img/*.zip);
  * `msp/out/lib` presence is reported separately because the PPL compile also
    needs the installed SDK libraries.

Usage:
    python3 detect_build.py --root <flex_vision> [--platform ax650] [--json]

Exit: 0 always (this is a state probe, not a gate).  Callers decide what to do.
"""

import argparse
import glob
import json
import os
import sys
import time

EXCLUDE = {"objs"}
IMG_EXT = (".axp", ".swu", ".img", ".zip")
SKILLS_PLATFORMS_REL = os.path.join("data", "skills", "platforms")


def find_sdk_root(root, env_root):
    if env_root:
        env_root = os.path.abspath(env_root)
        if os.path.isdir(os.path.join(env_root, "build")) and \
           os.path.isdir(os.path.join(env_root, "msp")):
            return env_root
    cur = os.path.abspath(root)
    for _ in range(8):
        if os.path.isdir(os.path.join(cur, "build")) and \
           os.path.isdir(os.path.join(cur, "msp")):
            return cur
        parent = os.path.dirname(cur)
        if parent == cur:
            break
        cur = parent
    return None


def load_profiles(root):
    """project key -> (platform, default_project) from the skill platform profiles."""
    out = {}
    defaults = {}
    for path in glob.glob(os.path.join(root, SKILLS_PLATFORMS_REL, "*", "profile.json")):
        try:
            prof = json.load(open(path, encoding="utf-8"))
        except (OSError, ValueError):
            continue
        platform = str(prof.get("platform") or "")
        default = str((prof.get("build") or {}).get("default_project") or "")
        if default:
            defaults[platform] = default
        for key in (prof.get("build") or {}).get("project_keys") or []:
            out[str(key)] = platform
        for alias in prof.get("aliases") or []:
            if alias not in out:
                out[str(alias)] = platform
    return out, defaults


def dir_complete(path):
    images = os.path.join(path, "images")
    if os.path.isdir(images):
        try:
            if any(True for _ in os.scandir(images)):
                return True
        except OSError:
            pass
    if os.path.isfile(os.path.join(path, "timestamp")):
        return True
    for ext in IMG_EXT:
        if glob.glob(os.path.join(path, "*" + ext)):
            return True
    return False


def scan_candidates(sdk_root, key_to_platform):
    out = []
    out_root = os.path.join(sdk_root, "build", "out")
    if not os.path.isdir(out_root):
        return out
    for name in sorted(os.listdir(out_root)):
        if name in EXCLUDE:
            continue
        path = os.path.join(out_root, name)
        if not os.path.isdir(path):
            continue
        try:
            mtime = int(os.path.getmtime(path))
        except OSError:
            mtime = 0
        out.append({
            "project": name,
            "platform": key_to_platform.get(name, ""),
            "complete": dir_complete(path),
            "out_dir": path,
            "mtime": mtime,
        })
    return out


def msp_libs_ready(sdk_root):
    lib_dir = os.path.join(sdk_root, "msp", "out", "lib")
    return bool(glob.glob(os.path.join(lib_dir, "libax_*.so")))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True, help="flex_vision project root")
    ap.add_argument("--platform", default=os.environ.get("FV_PLATFORM", ""))
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    root = os.path.abspath(args.root)
    sdk_root = find_sdk_root(root, os.environ.get("FV_SDK_ROOT", ""))
    want = str(args.platform or "").lower()
    if sdk_root:
        key_to_platform, defaults = load_profiles(root)
        candidates = scan_candidates(sdk_root, key_to_platform)
    else:
        key_to_platform, defaults = {}, {}
        candidates = []

    complete = [c for c in candidates if c["complete"]]
    pool = complete
    if want:
        by_plat = [c for c in complete if str(c["platform"]).lower() == want]
        if by_plat:
            pool = by_plat

    picked = None
    selected_by = "none"
    if pool:
        default_key = defaults.get(want or str(pool[0]["platform"]).lower(), "")
        for c in pool:
            if default_key and c["project"] == default_key:
                picked = c
                selected_by = "default"
                break
        if picked is None:
            picked = max(pool, key=lambda c: c["mtime"])
            selected_by = "recent"

    result = {
        "sdk_root": sdk_root or "",
        "ready": picked is not None,
        "project": picked["project"] if picked else "",
        "platform": (picked["platform"] if picked else (want or "")),
        "project_built": bool(picked),
        "out_dir": picked["out_dir"] if picked else "",
        "selected_by": selected_by,
        "msp_libs_ready": msp_libs_ready(sdk_root) if sdk_root else False,
        "candidates": candidates,
    }

    if args.json:
        print(json.dumps(result, ensure_ascii=False))
        return 0

    print("BUILD_READY=%d" % (1 if result["ready"] else 0))
    print("BUILD_PROJECT=%s" % result["project"])
    print("BUILD_PLATFORM=%s" % result["platform"])
    print("BUILD_OUT=%s" % result["out_dir"])
    print("BUILD_SELECTED_BY=%s" % result["selected_by"])
    print("MSP_LIBS_READY=%d" % (1 if result["msp_libs_ready"] else 0))
    print("BUILD_CANDIDATES=%s" % ",".join(c["project"] for c in candidates))
    print("BUILD_COMPLETE=%s" % ",".join(
        "%s:%d" % (c["project"], 1 if c["complete"] else 0) for c in candidates))
    if not result["ready"]:
        print("BUILD_HINT=no completed build/out project found; ask the user to pick "
              "a model from `make plist` or to skip compilation")
    return 0


if __name__ == "__main__":
    sys.exit(main())
