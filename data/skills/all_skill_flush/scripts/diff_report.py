#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Diff the current baseline against the last snapshot and map the impact per skill.

Usage:
    diff_report.py --root <flex_vision> [--snapshot <file>] [--out <file>]

Exit codes: 0 = report written (differences may still exist), 2 = usage/environment error.
The report is written to <skill>/state/report-<timestamp>.md.
"""

import argparse
import json
import os
import subprocess
import sys
from datetime import datetime

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import snapshot as snapmod  # noqa: E402

# (predicate, skill, hint).  predicate(kind, key, detail) -> bool
IMPACT_RULES = [
    (lambda k, key, d: k.startswith("file_") and key.startswith("src/common/com_cfg_parse.h"),
     "modify-ini", "Step 1/2/4 的结构体成员与解析示例；ppl-create 的资源限额"),
    (lambda k, key, d: k.startswith("file_") and key.startswith("src/common/com_cfg_parse.c"),
     "modify-ini", "Step 2 的解析代码示例与键名"),
    (lambda k, key, d: k.startswith("file_") and key.startswith("src/media_front_ppl/media_cfg."),
     "ppl-create", "references/repo-map.md、integration-seams.md；modify-ini Step 4 的消费点"),
    (lambda k, key, d: k.startswith("file_") and key.startswith("src/sdk_hal/"),
     "ppl-create", "capability-matrix.md / integration-seams.md；modify-ini Step 3 的 HAL 结构"),
    (lambda k, key, d: k.startswith("file_") and key.startswith("data/ini/"),
     "sensor-adapt", "模板 ini 的字段与 Step 5 字段映射；modify-ini 也需同步"),
    (lambda k, key, d: k.startswith("file_") and "/input/" in key,
     "modify-ini / sensor-adapt", "skill 自带模板 ini 漂移（不自动覆盖）"),
    (lambda k, key, d: k == "func_added" and key.startswith("media_cfg_"),
     "ppl-create", "repo-map 的 L2 函数清单（apply_refresh 可重生成）"),
    (lambda k, key, d: k == "func_removed" and key.startswith("media_cfg_"),
     "ppl-create / modify-ini", "SKILL 与 references 中对旧函数的引用"),
    (lambda k, key, d: k == "func_sig" and key.startswith("sdk_hal_"),
     "ppl-create", "integration-seams 与 capability-matrix 的接口签名"),
    (lambda k, key, d: k == "func_sig" and key.startswith("com_cfg_parse_"),
     "modify-ini", "parse 函数签名与调用示例"),
    (lambda k, key, d: k == "struct_added" or k == "struct_removed",
     "modify-ini / ppl-create", "结构体清单与字段映射"),
    (lambda k, key, d: k == "struct_fields",
     "modify-ini / sensor-adapt / ppl-create", "字段示例、INI 字段映射、HAL 结构说明"),
    (lambda k, key, d: k == "ini_sec" or k == "ini_key",
     "modify-ini / sensor-adapt", "模板段/键与 Step 5 字段表"),
    (lambda k, key, d: k == "sensor_driver",
     "sensor-adapt", "Step 1/4 的 driver 目录与 settings.h 路径"),
]


def load_old(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def git_log(root, old_rev, new_rev):
    if not old_rev or not new_rev or "unknown" in (old_rev, new_rev) or old_rev == new_rev:
        return []
    try:
        out = subprocess.run(
            ["git", "-C", root, "log", "--oneline", "%s..%s" % (old_rev, new_rev)],
            capture_output=True, text=True, timeout=20)
        return out.stdout.strip().splitlines()[:20] if out.returncode == 0 else []
    except Exception:
        return []


def diff_all(old, new):
    d = {"file_added": [], "file_removed": [], "file_modified": [],
         "func_added": [], "func_removed": [], "func_sig": [],
         "struct_added": [], "struct_removed": [], "struct_fields": [],
         "ini_sec": [], "ini_key": [], "sensor_driver": []}

    of, nf = old["files"], new["files"]
    d["file_added"] = sorted(set(nf) - set(of))
    d["file_removed"] = sorted(set(of) - set(nf))
    d["file_modified"] = sorted(k for k in set(of) & set(nf) if of[k] != nf[k])

    ofn, nfn = old["symbols"]["functions"], new["symbols"]["functions"]
    d["func_added"] = sorted(set(nfn) - set(ofn))
    d["func_removed"] = sorted(set(ofn) - set(nfn))
    for name in sorted(set(ofn) & set(nfn)):
        if ofn[name]["signature"] != nfn[name]["signature"]:
            d["func_sig"].append("%s: %s -> %s" % (
                name, ofn[name]["signature"], nfn[name]["signature"]))

    ost, nst = old["symbols"]["structs"], new["symbols"]["structs"]
    d["struct_added"] = sorted(set(nst) - set(ost))
    d["struct_removed"] = sorted(set(ost) - set(nst))
    for name in sorted(set(ost) & set(nst)):
        o, n = set(ost[name]["fields"]), set(nst[name]["fields"])
        if o != n:
            d["struct_fields"].append("%s: +%s -%s" % (
                name, sorted(n - o), sorted(o - n)))

    for ini in sorted(set(old["ini"]) | set(new["ini"])):
        o = old["ini"].get(ini, {})
        n = new["ini"].get(ini, {})
        for sec in sorted(set(o) | set(n)):
            if sec not in o or sec not in n:
                d["ini_sec"].append("%s [%s] %s" % (ini, sec, "added" if sec in n else "removed"))
                continue
            add = sorted(set(n[sec]) - set(o[sec]))
            rem = sorted(set(o[sec]) - set(n[sec]))
            if add or rem:
                d["ini_key"].append("%s [%s]: +%s -%s" % (ini, sec, add, rem))

    od = {x["dir"]: x for x in old["sensor"]["drivers"]}
    nd = {x["dir"]: x for x in new["sensor"]["drivers"]}
    for k in sorted(set(od) | set(nd)):
        if k not in od:
            d["sensor_driver"].append("added: %s" % k)
        elif k not in nd:
            d["sensor_driver"].append("removed: %s" % k)
        elif od[k] != nd[k]:
            d["sensor_driver"].append("changed: %s %s -> %s" % (k, od[k], nd[k]))
    return d


def impact_rows(diff):
    rows = []
    for kind, items in diff.items():
        for item in items:
            key = item.split(":")[0].split(" ")[0]
            for pred, skill, hint in IMPACT_RULES:
                try:
                    if pred(kind, key, item):
                        rows.append((kind, item, skill, hint))
                        break
                except Exception:
                    continue
    return rows


def write_report(root, old, new, diff, rows, verify_out):
    skill_dir = os.path.join(root, "data", "skills", "all_skill_flush")
    state = os.path.join(skill_dir, "state")
    os.makedirs(state, exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    path = os.path.join(state, "report-%s.md" % stamp)

    order = [("file_added", "新增文件"), ("file_removed", "删除文件"), ("file_modified", "修改文件"),
             ("func_added", "新增函数"), ("func_removed", "删除函数"), ("func_sig", "函数签名变化"),
             ("struct_added", "新增结构体"), ("struct_removed", "删除结构体"),
             ("struct_fields", "结构体字段变化"), ("ini_sec", "INI 段变化"),
             ("ini_key", "INI 键变化"), ("sensor_driver", "sensor driver 变化")]

    L = []
    L.append("# flex_vision 基线刷新报告")
    L.append("")
    L.append("- 生成时间：%s" % new["generated_at"])
    L.append("- 工程：`%s`" % new["project_root"])
    L.append("- 版本：`%s` → `%s`（%s）" % (
        old.get("git_rev", "?")[:12], new.get("git_rev", "?")[:12], new.get("git_branch", "?")))
    L.append("")
    L.append("## A. 提交范围")
    L.append("")
    commits = git_log(root, old.get("git_rev"), new.get("git_rev"))
    L.extend(["```", *commits, "```"] if commits else ["（无 git 历史，或版本未变）"])
    L.append("")

    L.append("## B-G. 差异")
    L.append("")
    total = 0
    for key, title in order:
        items = diff.get(key, [])
        total += len(items)
        L.append("### %s（%d）" % (title, len(items)))
        L.append("")
        L.extend(["```", *items, "```"] if items else ["无"])
        L.append("")
    L.append("- 差异合计：**%d**" % total)
    L.append("")

    L.append("## F. 影响矩阵")
    L.append("")
    L.append("| 类别 | 差异 | 受影响 skill | 建议动作 |")
    L.append("|---|---|---|---|")
    for kind, item, skill, hint in rows:
        L.append("| %s | `%s` | %s | %s |" % (kind, item.replace("|", "\\|"), skill, hint))
    if not rows:
        L.append("| - | 无差异 | - | - |")
    L.append("")

    L.append("## G. 引用校验")
    L.append("")
    L.append("```")
    L.append(verify_out.strip() or "(未运行)")
    L.append("```")
    L.append("")

    L.append("## H. 修改总结（由执行者补齐）")
    L.append("")
    L.append("- 基线范围：")
    L.append("- 已改动的 skill 文件：")
    L.append("- 未处理项与原因：")
    L.append("- 校验结果：")
    L.append("- 下一步：")
    L.append("")

    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(L))
    return path, total


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--snapshot")
    ap.add_argument("--out")
    ap.add_argument("--no-verify", action="store_true")
    args = ap.parse_args()

    root = os.path.abspath(args.root)
    state = os.path.join(root, "data", "skills", "all_skill_flush", "state")
    snap_path = args.snapshot or os.path.join(state, "snapshot.json")
    if not os.path.isfile(snap_path):
        sys.stderr.write("ERROR: no snapshot at %s; run snapshot.py --write first\n" % snap_path)
        return 2

    old = load_old(snap_path)
    new = snapmod.build(root)
    diff = diff_all(old, new)
    rows = impact_rows(diff)

    verify_out = ""
    if not args.no_verify:
        verify = os.path.join(os.path.dirname(os.path.abspath(__file__)), "flush_verify.py")
        if os.path.isfile(verify):
            out = subprocess.run([sys.executable, verify, "--root", root],
                                 capture_output=True, text=True)
            verify_out = (out.stdout + out.stderr).strip()

    path, total = write_report(root, old, new, diff, rows, verify_out)
    print("[OK] report -> %s" % os.path.relpath(path, root))
    print("     differences=%d impacted_rules=%d" % (total, len(rows)))
    for kind, item, skill, _ in rows[:12]:
        print("     - %-14s %-60s -> %s" % (kind, item[:60], skill))
    if total > 12:
        print("     ... (%d more in the report)" % (total - 12))
    return 0


if __name__ == "__main__":
    sys.exit(main())
