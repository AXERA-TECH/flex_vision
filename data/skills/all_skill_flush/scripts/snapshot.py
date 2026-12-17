#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Snapshot the flex_vision baseline facts that the application skills depend on.

Usage:
    snapshot.py --root <flex_vision> --write [--out <file>] [--quiet]
    snapshot.py --root <flex_vision> --print          # print to stdout, write nothing

Behaviour:
    * first run  -> creates <skill>/state/snapshot.json
    * later runs -> copies the previous file to state/backup/<timestamp>/snapshot.json
                    and then writes the new one (backups are never overwritten)

Standard library only. Read-only with respect to the project tree.
"""

import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from datetime import datetime

SCHEMA = 1
SKILL_REL = "data/skills"

# Files whose content the application skills cite or mirror.
FILE_GLOBS = [
    "src/sdk_hal/*.h",
    "src/sdk_hal/*.c",
    "src/sdk_hal/common_sdk_hal/*.h",
    "src/common/*.h",
    "src/common/*.c",
    "src/media_front_ppl/*.h",
    "src/media_front_ppl/*.c",
    "data/ini/*/*.ini",
    "data/skills/modify-ini/input/*.ini",
    "data/skills/sensor-adapt/input/*.ini",
]

SYMBOL_PREFIXES = ("media_cfg_", "com_cfg_parse_", "sdk_hal_", "media_")
STRUCT_PREFIXES = ("SDK_HAL_", "COM_CFG_", "MEDIA_CFG_", "MEIDA_CFG_", "AX_VENC_", "AX_IVPS_")

FUNC_RE = re.compile(
    r"^[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\(([^;{}]*)\)\s*\{", re.M)
DECL_RE = re.compile(
    r"^[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\(([^;{}]*)\)\s*;", re.M)
STRUCT_TAIL_RE = re.compile(r"\}\s*([A-Z][A-Z0-9_]*)\s*;")
FIELD_RE = re.compile(r"^\s*[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*;", re.M)
INI_SEC_RE = re.compile(r"^\s*\[([^\]]+)\]\s*$", re.M)
INI_KEY_RE = re.compile(r"^\s*([A-Za-z_][\w\.\-]*)\s*=", re.M)


def log(msg, quiet=False):
    if not quiet:
        print(msg)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def rel(root, path):
    return os.path.relpath(path, root).replace(os.sep, "/")


def collect_files(root):
    files = {}
    for pat in FILE_GLOBS:
        for path in sorted(glob.glob(os.path.join(root, pat))):
            if os.path.isfile(path):
                files[rel(root, path)] = sha256(path)
    return files


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def collect_symbols(root, files):
    """Functions and struct fields from the dependency surface."""
    funcs, structs = {}, {}
    for rpath in files:
        if not (rpath.endswith(".c") or rpath.endswith(".h")):
            continue
        if not (rpath.startswith("src/sdk_hal") or rpath.startswith("src/common")
                or rpath.startswith("src/media_front_ppl")):
            continue
        try:
            text = strip_comments(open(os.path.join(root, rpath), encoding="utf-8", errors="ignore").read())
        except OSError:
            continue

        for m in FUNC_RE.finditer(text):
            name = m.group(1)
            if name.startswith(SYMBOL_PREFIXES):
                sig = re.sub(r"\s+", " ", m.group(2)).strip()
                funcs.setdefault(name, {"file": rpath, "signature": sig})

        # Header declarations count too: a declared-but-not-yet-implemented API is
        # still a valid reference for the skills (e.g. sdk_hal_ivps_setparams).
        if rpath.endswith(".h"):
            for m in DECL_RE.finditer(text):
                name = m.group(1)
                if name.startswith(SYMBOL_PREFIXES):
                    sig = re.sub(r"\s+", " ", m.group(2)).strip()
                    funcs.setdefault(name, {"file": rpath, "signature": sig, "declared_only": True})

        for m in STRUCT_TAIL_RE.finditer(text):
            name = m.group(1)
            if not name.startswith(STRUCT_PREFIXES):
                continue
            head = text.rfind("typedef struct", 0, m.start())
            if head == -1:
                continue
            fields = []
            for fm in FIELD_RE.finditer(text[head:m.start()]):
                fname = fm.group(1)
                if fname not in ("struct", "union", "typedef"):
                    fields.append(fname)
            structs.setdefault(name, {"file": rpath, "fields": fields})
    return funcs, structs


def collect_ini(root, files):
    out = {}
    for rpath in files:
        if not rpath.endswith(".ini"):
            continue
        try:
            text = open(os.path.join(root, rpath), encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        sections, cur = {}, None
        for line in text.splitlines():
            sm = INI_SEC_RE.match(line)
            if sm:
                cur = sm.group(1).strip()
                sections.setdefault(cur, [])
                continue
            km = INI_KEY_RE.match(line)
            if km and cur is not None:
                sections[cur].append(km.group(1))
        out[rpath] = {k: sorted(set(v)) for k, v in sections.items()}
    return out


def resolve_repo_root(root):
    d = os.path.abspath(root)
    while d and d != "/":
        if os.path.isdir(os.path.join(d, "build", "projects")):
            return d
        d = os.path.dirname(d)
    return os.path.abspath(os.path.join(root, "..", "..", ".."))


def collect_sensor(root):
    repo = resolve_repo_root(root)
    # The sensor tree lives under <repo>/msp/component on this SDK layout; keep a
    # fallback for trees that put it directly under <repo>/component.
    sensor_dir = os.path.join(repo, "msp", "component", "isp_proton", "sensor")
    if not os.path.isdir(sensor_dir):
        sensor_dir = os.path.join(repo, "component", "isp_proton", "sensor")
    drivers, libs = [], []
    # Non-sensor directories that also live in the sensor tree.
    excluded = {"common", "haps", "i2c", "include", "makebin", "tools", "bin", "vsync_ctrl"}
    if os.path.isdir(sensor_dir):
        for d in sorted(os.listdir(sensor_dir)):
            full = os.path.join(sensor_dir, d)
            if not os.path.isdir(full) or d in excluded:
                continue
            settings = glob.glob(os.path.join(full, "*_settings.h"))
            drivers.append({
                "dir": d,
                "settings_h": os.path.basename(settings[0]) if settings else None,
            })
    for lib_dir in (os.path.join(repo, "msp", "out", "lib"), os.path.join(repo, "out", "lib")):
        for so in sorted(glob.glob(os.path.join(lib_dir, "libsns_*.so"))):
            libs.append(os.path.basename(so))
        if libs:
            break
    return {"sensor_dir": rel(repo, sensor_dir), "drivers": drivers, "built_libs": libs}


def git(root, *args):
    try:
        out = subprocess.run(["git", "-C", root] + list(args), capture_output=True,
                             text=True, timeout=15)
        return out.stdout.strip() if out.returncode == 0 else ""
    except Exception:
        return ""


def build(root):
    files = collect_files(root)
    funcs, structs = collect_symbols(root, files)
    # Record portable relative paths only: an absolute home directory or machine-specific
    # tree name must not leak into the snapshot or the reports generated from it.
    repo = resolve_repo_root(root)
    return {
        "schema": SCHEMA,
        "generated_at": datetime.now().astimezone().isoformat(timespec="seconds"),
        "project_root": os.path.relpath(os.path.abspath(root), repo),
        "repo_root": ".",
        "git_rev": git(root, "rev-parse", "HEAD") or "unknown",
        "git_branch": git(root, "rev-parse", "--abbrev-ref", "HEAD") or "unknown",
        "read_only": ["src/sdk_hal/", "src/common/", "data/ini/"],
        "files": files,
        "symbols": {"functions": funcs, "structs": structs},
        "ini": collect_ini(root, files),
        "sensor": collect_sensor(root),
        "skills": sorted(
            os.path.basename(p) for p in glob.glob(os.path.join(root, SKILL_REL, "*"))
            if os.path.isdir(p)),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--print", dest="print_only", action="store_true")
    ap.add_argument("--out")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    root = os.path.abspath(args.root)
    if not (os.path.isdir(os.path.join(root, "src", "media_front_ppl"))
            and os.path.isfile(os.path.join(root, "Makefile.dynamic"))):
        sys.stderr.write("ERROR: %s is not a flex_vision project root\n" % root)
        return 2

    snap = build(root)
    payload = json.dumps(snap, indent=2, sort_keys=True) + "\n"

    if args.print_only:
        sys.stdout.write(payload)
        return 0
    if not args.write:
        sys.stderr.write("ERROR: pass --write or --print\n")
        return 2

    skill_dir = os.path.join(root, SKILL_REL, "all_skill_flush")
    state = os.path.join(skill_dir, "state")
    os.makedirs(state, exist_ok=True)
    out_path = args.out or os.path.join(state, "snapshot.json")

    if os.path.isfile(out_path):
        stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
        backup_dir = os.path.join(state, "backup", stamp)
        os.makedirs(backup_dir, exist_ok=True)
        shutil.copy2(out_path, os.path.join(backup_dir, os.path.basename(out_path)))
        action = "updated (backup: %s)" % rel(root, backup_dir)
    else:
        action = "created"

    with open(out_path, "w", encoding="utf-8") as f:
        f.write(payload)
    log("[OK] snapshot %s -> %s" % (action, rel(root, out_path)), args.quiet)
    log("     git=%s files=%d funcs=%d structs=%d ini=%d drivers=%d" % (
        snap["git_rev"][:12], len(snap["files"]), len(snap["symbols"]["functions"]),
        len(snap["symbols"]["structs"]), len(snap["ini"]), len(snap["sensor"]["drivers"])),
        args.quiet)
    return 0


if __name__ == "__main__":
    sys.exit(main())
