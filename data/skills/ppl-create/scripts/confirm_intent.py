#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Confirm an intent card before a plan is generated.

The workflow is:
    natural language -> Agent writes input/<scene>.yaml
                     -> user reviews and confirms  (this script)
                     -> compile_plan.py generates plan.md

A confirmation marker `<card>.confirmed` stores the normalized YAML hash.
If the card changes afterwards, compile_plan.py refuses to run until it is
confirmed again.  This makes "modify YAML until the user agrees" mechanical
instead of a prompt-only convention.

Usage:
    python3 scripts/confirm_intent.py input/example/pow_test.yaml --show
    python3 scripts/confirm_intent.py input/example/pow_test.yaml
    python3 scripts/confirm_intent.py input/example/pow_test.yaml --yes
    python3 scripts/confirm_intent.py input/example/pow_test.yaml --revoke

Exit codes: 0 = confirmed; 1 = not confirmed / validation failed; 2 = usage.
"""

import os
import sys
import json
import hashlib
import getpass
import subprocess
from datetime import datetime

try:
    import yaml
except ImportError:
    sys.stderr.write("ERROR: PyYAML is required (pip install pyyaml)\n")
    sys.exit(2)

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))


def load_card(path):
    with open(path, "r", encoding="utf-8") as f:
        return yaml.safe_load(f) or {}


def card_hash(doc):
    """Hash the normalized YAML, so comments/formatting do not invalidate it."""
    norm = yaml.safe_dump(doc, allow_unicode=True, sort_keys=True)
    return hashlib.sha256(norm.encode("utf-8")).hexdigest()


def short(v):
    if isinstance(v, list):
        return ", ".join(str(x) for x in v)
    if isinstance(v, dict):
        return ", ".join("%s=%s" % (k, v[k]) for k in v)
    return str(v)


def summary(doc):
    lines = []
    lines.append("== 需求卡确认 ==")
    lines.append("场景      : %s" % doc.get("scene"))
    lines.append("平台/板型 : %s / %s" % (
        doc.get("platform"), (doc.get("sensors") or {}).get("board")))

    cams = (doc.get("sensors") or {}).get("cameras") or []
    cam_txt = ", ".join("%s x%s" % (c.get("model"), c.get("count")) for c in cams)
    ov = (doc.get("sensors") or {}).get("overrides") or {}
    lines.append("相机      : %s" % (cam_txt or "(未填)"))
    lines.append("同步      : %s, %sfps" % (ov.get("sync", "none"), ov.get("sync_fps", "?")))
    if doc.get("goal"):
        lines.append("目标      : %s" % doc.get("goal"))

    feats = doc.get("features") or []
    if feats:
        lines.append("能力      :")
        for f in feats:
            lines.append("  - %s: %s %s" % (
                f.get("id"), f.get("recipe"),
                json.dumps(f.get("params") or {}, ensure_ascii=False)))
    elif doc.get("vin") or doc.get("venc"):
        lines.append("能力      : 完整拓扑卡")
        vin = doc.get("vin") or {}
        pipes = len(vin.get("pipes") or [])
        vchns = len(vin.get("channels") or [])
        lines.append("VIN       : %d pipes / %d chns" % (pipes, vchns))

        ivps = doc.get("ivps") or {}
        groups = len(ivps.get("groups") or [])
        ichns = ivps.get("channels") or []
        if groups or ichns:
            lines.append("IVPS      : %d groups / %d chns" % (groups, len(ichns)))
            for c in ichns[:4]:
                lines.append("  - %s grp=%s chn=%s %s@%s" % (
                    c.get("id"), c.get("group"), c.get("chn"),
                    c.get("size", "?"), c.get("fps", "?")))
            if len(ichns) > 4:
                lines.append("  - ... (%d more)" % (len(ichns) - 4))

        vencs = (doc.get("venc") or {}).get("channels") or []
        if vencs:
            v = vencs[0]
            lines.append("VENC      : %d chns, %s %s@%s %s bitrate=%s" % (
                len(vencs), v.get("codec", "?"), v.get("size", "?"),
                v.get("fps", "?"), v.get("rc", "?"), v.get("bitrate", "?")))

        skels = (doc.get("ai") or {}).get("skel") or []
        if skels:
            s = skels[0]
            lines.append("SKEL      : %d chns, %s@%s model=%s" % (
                len(skels), s.get("size", "?"), s.get("fps", "?"),
                s.get("model", "?")))

        streams = ((doc.get("output") or {}).get("rtsp") or {}).get("streams") or []
        if streams:
            lines.append("RTSP      : %d streams (%s .. %s)" % (
                len(streams), streams[0].get("path"), streams[-1].get("path")))
    else:
        lines.append("能力      : (空卡)")

    outs = doc.get("outputs") or []
    if outs:
        lines.append("输出      :")
        for o in outs:
            lines.append("  - %s %s -> %s" % (
                o.get("kind"), o.get("source"), o.get("path")))

    cons = doc.get("constraints") or {}
    if cons:
        lines.append("约束      : fps=%s, board_verify=%s" % (
            cons.get("fps", "?"), cons.get("board_verify", "?")))
    if doc.get("accept"):
        lines.append("验收      :")
        for a in doc.get("accept") or []:
            lines.append("  - %s" % a)
    return "\n".join(lines)


def run_validate(path):
    v = os.path.join(SCRIPT_DIR, "validate_input.py")
    r = subprocess.run([sys.executable, v, path], text=True)
    return r.returncode == 0


def main():
    args = sys.argv[1:]
    if not args:
        sys.stderr.write("Usage: confirm_intent.py <card.yaml> [--show|--yes|--revoke]\n")
        return 2
    card = args[0]
    if not os.path.isfile(card):
        sys.stderr.write("ERROR: card not found: %s\n" % card)
        return 2
    marker = card + ".confirmed"
    show = "--show" in args
    yes = "--yes" in args
    revoke = "--revoke" in args

    if revoke:
        if os.path.isfile(marker):
            os.remove(marker)
            print("[OK] confirmation revoked: %s" % marker)
        else:
            print("[WARN] no confirmation marker: %s" % marker)
        return 0

    doc = load_card(card)
    print(summary(doc))
    h = card_hash(doc)

    if show:
        print("\ncard hash: %s" % h)
        return 0

    if not run_validate(card):
        print("\n[FAIL] validation failed; fix the card before confirming.")
        return 1

    if os.path.isfile(marker):
        try:
            old = json.load(open(marker, encoding="utf-8"))
            if old.get("sha256") == h:
                print("\n[OK] already confirmed (hash matches)")
                return 0
        except (OSError, ValueError):
            pass

    if not yes:
        try:
            ans = input("\n以上内容是否正确？(y/N): ").strip().lower()
        except EOFError:
            ans = ""
        if ans not in ("y", "yes"):
            print("[NOT CONFIRMED] 请告诉 Agent 哪里不对；修改 YAML 后重新运行本脚本。")
            return 1

    record = {
        "card": os.path.abspath(card),
        "sha256": h,
        "confirmed_at": datetime.now().astimezone().isoformat(timespec="seconds"),
        "confirmed_by": getpass.getuser(),
    }
    with open(marker, "w", encoding="utf-8") as f:
        json.dump(record, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print("\n[OK] confirmed: %s" % marker)
    print("下一步：先与用户确认执行模式（单步 / 连贯）已选定，")
    print("       再运行 python3 scripts/compile_plan.py %s" % card)
    return 0


if __name__ == "__main__":
    sys.exit(main())
