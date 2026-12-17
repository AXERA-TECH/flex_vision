#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Resolve a flex_vision platform profile (ax615 / ax650 / ax637).

The profile directory is the single source of truth shared by every skill under
data/skills/.  Skills call this script at Step 0, then follow the resolved
profile.json / rules.md instead of hard-coded per-platform commands.

Usage:
    resolve.py --platform ax615
    resolve.py --project AX615_nand
    resolve.py --list
    resolve.py --platform ax615 --json
    eval "$(resolve.py --platform ax615 --export)"

Exit codes: 0 = resolved, 2 = missing/unknown/ambiguous platform (ask the user).
"""
import argparse
import json
import os
import shlex
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load_profiles():
    profiles = {}
    for path in sorted(HERE.glob("*/profile.json")):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            sys.stderr.write("ERROR: cannot read %s: %s\n" % (path, exc))
            sys.exit(1)
        data["_path"] = str(path)
        profiles[data["platform"]] = data
    if not profiles:
        sys.stderr.write("ERROR: no */profile.json under %s\n" % HERE)
        sys.exit(1)
    return profiles


def normalize(value):
    return str(value).strip().lower().replace("-", "_")


def match_profile(profiles, value):
    needle = normalize(value)
    hits = []
    for name, prof in profiles.items():
        tokens = {normalize(name), normalize(prof.get("display_name", ""))}
        tokens |= {normalize(x) for x in prof.get("aliases", [])}
        tokens |= {normalize(x) for x in prof.get("build", {}).get("project_keys", [])}
        if needle in tokens:
            hits.append(prof)
    return hits


def summary(prof):
    build = prof["build"]
    runtime = prof["runtime"]
    caps = prof["capabilities"]
    sensor = prof["sensor"]
    smoke = prof["smoke"]
    wheel = ", ".join(
        "%s=%s" % (k, "yes" if v else "no")
        for k, v in (
            ("skel", caps.get("skel")),
            ("ives", caps.get("ives")),
            ("stereo", caps.get("stereo")),
            ("serdes", caps.get("serdes")),
            ("tcm_sync", caps.get("tcm_sync")),
            ("imu", caps.get("imu")),
            ("h265", caps.get("venc_h265")),
        )
    )
    lines = [
        "PLATFORM      %s (%s)" % (prof["platform"], prof["display_name"]),
        "PROFILE       %s" % prof["_path"],
        "PROJECT       %s  (keys: %s)" % (build["default_project"], ", ".join(build["project_keys"])),
        "BUILD         %s" % build["command"],
        "OUTPUT        %s" % build["binary"],
        "TOOLCHAIN     %s  %s/%s %s-bit" % (build["toolchain"], build["arch"], build["libc"], build["bits"]),
        "RUNTIME LIBS  %s" % ":".join(runtime["lib_paths"]),
        "KERNEL HZ     %s" % (runtime.get("kernel_hz") or "unknown"),
        "CAPABILITIES  %s" % wheel,
        "SENSOR ROOT   %s" % sensor["driver_root"],
        "INI STYLE     %s" % sensor["ini_encode_convention"],
        "SMOKE         %s -> %s" % (smoke["ini"], smoke["expected_streams"]),
        "RULES         %s/rules.md" % Path(prof["_path"]).parent,
    ]
    return "\n".join(lines)


def exports(prof):
    build = prof["build"]
    runtime = prof["runtime"]
    values = {
        "PLATFORM": prof["platform"],
        "PLATFORM_PROFILE": prof["_path"],
        "PROJECT": build["default_project"],
        "BUILD_CMD": build["command"],
        "INSTALL_CMD": build.get("install_command", ""),
        "OUT_DIR": build["out_dir"],
        "BINARY": build["binary"],
        "LIB_PATH": ":".join(runtime["lib_paths"]),
        "SMOKE_INI": prof["smoke"]["ini"],
        "KERNEL_HZ": str(runtime.get("kernel_hz") or ""),
    }
    return "\n".join("export %s=%s" % (k, shlex.quote(str(v))) for k, v in values.items())


def main():
    ap = argparse.ArgumentParser(description="Resolve a flex_vision platform profile")
    ap.add_argument("--platform", help="ax615 / ax650 / ax637 (or an alias)")
    ap.add_argument("--project", help="build key, e.g. AX650_emmc / AX615_nand / ax637_demo_only_emmc")
    ap.add_argument("--chip", help="chip name, e.g. AX615")
    ap.add_argument("--list", action="store_true", help="list known platforms and exit")
    ap.add_argument("--json", action="store_true", help="print the full profile as JSON")
    ap.add_argument("--export", action="store_true", help="print shell export statements")
    args = ap.parse_args()

    profiles = load_profiles()

    if args.list:
        for name in sorted(profiles):
            prof = profiles[name]
            print("%-6s %-24s %s" % (name, prof["display_name"], ", ".join(prof["build"]["project_keys"][:4])))
        return 0

    value = args.platform or args.project or args.chip or os.environ.get("FV_PLATFORM")
    if not value:
        sys.stderr.write(
            "ERROR: platform not specified. Pass --platform/--project, or set FV_PLATFORM.\n"
            "Known platforms: %s\n" % ", ".join(sorted(profiles))
        )
        return 2

    hits = match_profile(profiles, value)
    if len(hits) != 1:
        if not hits:
            sys.stderr.write(
                "ERROR: unknown platform '%s'.\nKnown platforms: %s\n"
                % (value, ", ".join(sorted(profiles)))
            )
        else:
            sys.stderr.write(
                "ERROR: ambiguous platform '%s' -> %s. Pass --platform explicitly.\n"
                % (value, ", ".join(h["platform"] for h in hits))
            )
        return 2

    prof = hits[0]
    if args.json:
        print(json.dumps(prof, ensure_ascii=False, indent=2))
    elif args.export:
        print(exports(prof))
    else:
        print(summary(prof))
    return 0


if __name__ == "__main__":
    sys.exit(main())
