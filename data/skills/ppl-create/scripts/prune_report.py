#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Two-stage pruning report for a new PPL scene.

Stage pre  (before generating the scene):
    show which baseline features the plan actually needs, and which ones are
    redundant for this data flow.  The user decides what to prune BEFORE the
    scene is copied/modified.

Stage post (after the scene is generated):
    scan the actual scene files for feature-specific symbols and show what is
    still present but not required.  The user makes the second decision.

This script never edits code.  It writes:
    out/<scene>/prune_pre.md / .json
    out/<scene>/prune_post.md / .json

Usage:
    python3 scripts/prune_report.py --stage pre  --plan out/<scene>/plan.json
    python3 scripts/prune_report.py --stage post --scene <scene>
    python3 scripts/prune_report.py --stage post --scene <scene> --plan out/<scene>/plan.json

Exit codes: 0 = report generated; 2 = usage/environment error.
"""

import os
import sys
import json
import glob
import re

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
_SKILLS_DIR = os.path.dirname(os.path.dirname(SCRIPT_DIR))
SKILL_TMP_ROOT = os.environ.get("PPL_TMP_ROOT") or os.path.join(_SKILLS_DIR, "tmp", "ppl-create")
sys.path.insert(0, SCRIPT_DIR)
import validate_input as vi  # noqa: E402


# feature id -> human name, search symbols, description
FEATURES = [
    ("skel", "SKEL 智能检测", ["sdk_hal_skel", "media_skel_", "MEIDA_IVPS_CHN_FUNC_SKEL"],
     "NPU 目标检测；本场景需要"),
    ("ives", "IVES 移动侦测", ["sdk_hal_ives", "media_ives_", "MEIDA_IVPS_CHN_FUNC_IVES"],
     "运动检测；本场景未使用"),
    ("rgn", "RGN/OSD 叠加", ["media_cfg_rgn_init", "media_rgn_", "sdk_hal_rgn"],
     "时间戳/检测框叠加；本场景未要求 OSD"),
    ("merge", "多路拼接/宫格", ["media_multigridedisp", "pstGridDispCfg", "MEIDA_IVPS_CHN_FUNC_AVS"],
     "平铺/宫格画布；本场景不拼接"),
    ("jpeg_manual", "手动抓拍 JPEG", ["media_jpeg_manual", "MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL", "capjpeg"],
     "按命令抓拍；本场景未要求"),
    ("uvc", "UVC 输出", ["media_cfg_uvc_init", "pstUvcChnCfg", "com_uvc"],
     "USB 摄像头输出；本场景只用 RTSP"),
    ("audio", "音频 AI/AO/AENC", ["media_audio_", "pstAudioAiArgs", "sdk_hal_audio"],
     "音频采集/播放；本场景未要求"),
    ("imu", "IMU 采集", ["media_imu_", "stImuThread", "com_imu"],
     "IMU 数据；本场景未要求"),
    ("stereo", "双目/深度", ["media_stereo_", "stStereoThread", "sdk_hal_stereo"],
     "双目深度；本场景未要求"),
    ("nt", "NT 调试服务", ["pstNtCfg", "com_nt"],
     "网络调试服务；本场景未要求"),
]


def load_plan(path):
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def required_features(plan):
    """Derive the required feature set from the plan."""
    req = set()
    nodes = plan.get("nodes") or []
    recipes = set(plan.get("recipes") or [])
    kinds = {n.get("kind") for n in nodes}

    if "skel" in kinds or "skel_infer" in recipes:
        req.add("skel")
    if "ives" in kinds:
        req.add("ives")
    if "rgn" in kinds:
        req.add("rgn")
    if "grid_compose" in recipes:
        req.add("merge")
    if "jpeg_manual" in recipes:
        req.add("jpeg_manual")
    if any(str(n.get("codec", "")).upper() in ("JPEG", "MJPEG")
           for n in nodes if n.get("kind") == "venc"):
        req.add("jpeg_manual")

    outs = plan.get("outputs") or []
    if any(isinstance(o, dict) and o.get("kind") == "uvc" for o in outs):
        req.add("uvc")
    if any(isinstance(o, dict) and isinstance(o.get("uvc"), dict) and o["uvc"].get("enable")
           for o in outs):
        req.add("uvc")

    per = plan.get("peripherals") or {}
    audio = per.get("audio") or {}
    if isinstance(audio, dict) and (audio.get("ai") or audio.get("ao")):
        req.add("audio")
    imu = per.get("imu") or {}
    if isinstance(imu, dict) and imu.get("enable"):
        req.add("imu")
    nt = per.get("nt") or {}
    if isinstance(nt, dict) and nt.get("enable"):
        req.add("nt")

    # Stereo is never expressed by the current intent card.  If a card ever
    # adds it, extend this function.
    return req


def scene_files(scene_dir):
    out = []
    for pat in ("*.c", "*.h"):
        out.extend(glob.glob(os.path.join(scene_dir, pat)))
    return out


def scan(scene_dir, symbols):
    hits = []
    for p in scene_files(scene_dir):
        try:
            with open(p, "r", encoding="utf-8", errors="replace") as f:
                for i, line in enumerate(f, 1):
                    if any(s in line for s in symbols):
                        hits.append((os.path.basename(p), i, line.strip()[:120]))
        except OSError:
            pass
    return hits


def line_count(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return sum(1 for _ in f)
    except OSError:
        return 0


# What must be touched when a feature is pruned. Pruning is not "delete one init call":
# the baseline references each module from several layers, and a missed dereference is a
# boot-time SIGSEGV while a missed assignment is a silently dead output path.
SIDE_EFFECTS = {
    "skel": [
        "media_cfg_init：注释 media_cfg_skel_init 调用",
        "media_cfg_parse：u32SkelChnCnt 计数与 StreamChnMap 的 SKEL 分支",
        "media_flow_check_cfg：删除 pstSkelArgs->u32ChnCnt 解引用（曾导致 SIGSEGV）",
        "media_cmd：switch_res/命令里 SKEL 通道重建分支加 pstSkelArgs 非空判断",
        "media_flow：SKEL→RGN 绑定、SKEL 线程启停改为条件执行",
    ],
    "ives": [
        "media_cfg_init：注释 media_cfg_ives_init 调用",
        "media_cfg_parse：u32IvesMdChnCnt 计数与 StreamChnMap 的 IVES 分支",
        "media_flow：IVES 线程启停在 pstIvesMdArgs 为 NULL 时直接返回",
        "media_cmd：switch_res 里 IVES 通道重建分支加非空判断",
    ],
    "rgn": [
        "media_cfg_init：注释 media_cfg_rgn_init 调用",
        "media_cfg_parse：u32RgnHandleCnt 用三元表达式保护",
        "media_cfg_deinit：free 前判空",
        "media_thread_base：composer 不注册 OSD 组（bOsdReady 保持 FALSE）",
        "media_flow：media_rgn_timeUpdateStart 仅在 hRgn 非空时调用",
    ],
    "jpeg_manual": [
        "media_cfg_init：注释 media_cfg_jpeg_manual_init 调用",
        "media_thread_base：media_jpeg_manual_trigger 已判空（确认保留）",
        "media_cmd：capjpeg 命令改为“未启用”，删除对 media_jpeg_manual_trigger 的调用",
        "media_flow：删除 PT_JPEG 探测循环，不启动 JPEG 取流线程",
    ],
    "uvc": [
        "media_cfg_init：注释 media_cfg_uvc_init 调用",
        "media_cfg_init：**必须补 u32RtspChnCnt = stOutput.u32H26xChnCnt**（原由 uvc_init 赋值，漏了会导致 VENC 不启动、RTSP 为空）",
        "media_flow：UVC 分支已由 pstUvcChnCfg 判空保护",
    ],
    "audio": [
        "media_cfg_init：注释 media_cfg_audio_init 调用",
        "media_flow：sdk_hal_audio_ai_setup/ao_setup 加 NULL 保护（原本无条件调用）",
        "media_cfg_rtsp_nt_init：RTSP 通道的音频字段（bEnableAudio 等）加 NULL 保护",
        "media_flow：media_audio_*Start/Stop 在句柄为 NULL 时直接返回",
    ],
    "imu": [
        "ini [IMU] enable=0 即可，无需改代码",
        "确认 pstBaseArgs.bImuEnable=0，避免 sdk_hal_base_init 去加载 IMU 驱动",
    ],
    "stereo": [
        "media_cfg_init：注释 media_cfg_stereo_init 调用",
        "ini [StereoDepth] enable=0",
        "media_flow：stStereo.bEnable 为 0 时跳过启动（已存在该判断）",
        "注意 stStereo 是值成员，memset 清零即禁用，不需要额外赋值",
    ],
    "merge": [
        "若删除拼接：注释 media_cfg_griddisp_init，ini [multiGrideDisplay] enable=0",
        "media_flow：pstGridDispCfg 判空后跳过 composer",
        "VENC 画布通道不创建",
    ],
    "nt": [
        "media_flow：跳过 com_nt_init，hNt 保持 NULL（teardown 已判空）",
        "media_cfg：pstNtCfg 仍需分配或改为 NULL，注意 media_cfg_parse 不得强制非空",
    ],
}


def write_report(out_dir, stage, scene, rows):
    os.makedirs(out_dir, exist_ok=True)
    md = []
    md.append("# 冗余裁剪报告（%s）\n" % ("生成前" if stage == "pre" else "生成后"))
    md.append("- 场景：`%s`" % scene)
    md.append("- 阶段：`%s`" % stage)
    md.append("- 说明：本报告只列候选，不自动删代码；由用户决定 keep/prune。\n")
    md.append("| 功能 | 是否必需 | 当前是否存在 | 建议 | 证据 |")
    md.append("|---|---|---|---|---|")
    for r in rows:
        md.append("| %s | %s | %s | %s | %s |" % (
            r["name"],
            "是" if r["required"] else "否",
            "-" if r["present"] is None else ("是" if r["present"] else "否"),
            r["recommendation"],
            r["evidence"],
        ))
    md.append("")
    md.append("## 删除某功能时必须同步处理的位置\n")
    md.append("裁剪不是“删掉一个 init 调用”：基线在配置、检查、线程、命令四层都引用了同一模块。")
    md.append("漏掉解引用会在开机时 SIGSEGV；漏掉赋值会让输出静默失效（例如 RTSP 通道数为 0）。\n")
    for r in rows:
        if r["required"]:
            continue
        se = SIDE_EFFECTS.get(r["id"])
        if not se:
            continue
        md.append("### %s（%s）\n" % (r["name"], r["id"]))
        for item in se:
            md.append("- %s" % item)
        md.append("")
    md.append("## 决策\n")
    md.append("请对每个 `可裁剪` 项回答 keep 或 prune。Agent 把结果写入")
    md.append("`ppl_design.md` 的 `pruning.pre_decisions` / `pruning.post_decisions`，")
    md.append("然后只删除用户确认的项。\n")
    path = os.path.join(out_dir, "prune_%s.md" % stage)
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(md) + "\n")

    js = {
        "stage": stage,
        "scene": scene,
        "items": [
            {
                "feature": r["id"],
                "name": r["name"],
                "required": r["required"],
                "present": r["present"],
                "recommendation": r["recommendation"],
                "evidence": r["evidence"],
                "decision": None,
            }
            for r in rows
        ],
    }
    jpath = os.path.join(out_dir, "prune_%s.json" % stage)
    with open(jpath, "w", encoding="utf-8") as f:
        json.dump(js, f, ensure_ascii=False, indent=2)
        f.write("\n")
    return path, jpath


def main():
    args = sys.argv[1:]
    stage = "pre"
    plan_path = None
    scene = None
    i = 0
    while i < len(args):
        if args[i] == "--stage" and i + 1 < len(args):
            stage = args[i + 1]; i += 2
        elif args[i] == "--plan" and i + 1 < len(args):
            plan_path = args[i + 1]; i += 2
        elif args[i] == "--scene" and i + 1 < len(args):
            scene = args[i + 1]; i += 2
        else:
            i += 1
    if stage not in ("pre", "post"):
        sys.stderr.write("ERROR: --stage must be pre or post\n")
        return 2

    proj = vi.find_proj_root()
    if not proj:
        sys.stderr.write("ERROR: cannot find flex_vision project root\n")
        return 2
    skill_dir = os.path.dirname(SCRIPT_DIR)

    if plan_path is None and scene:
        plan_path = os.path.join(SKILL_TMP_ROOT, scene, "plan.json")
    if plan_path is None or not os.path.isfile(plan_path):
        sys.stderr.write("ERROR: plan not found: %s\n" % plan_path)
        return 2
    plan = load_plan(plan_path)
    scene = scene or plan.get("scene")
    req = required_features(plan)

    scene_dir = os.path.join(proj, "src", "media_%s" % scene)
    out_dir = os.path.join(SKILL_TMP_ROOT, scene)

    rows = []
    for fid, name, symbols, desc in FEATURES:
        required = fid in req
        present = None
        evidence = ""
        if stage == "post":
            if not os.path.isdir(scene_dir):
                sys.stderr.write("ERROR: scene directory not found: %s\n" % scene_dir)
                return 2
            hits = scan(scene_dir, symbols)
            present = bool(hits)
            if hits:
                files = sorted({h[0] for h in hits})
                evidence = "%d 处，文件：%s" % (len(hits), ", ".join(files[:4]))
                if fid in ("stereo", "imu"):
                    p = os.path.join(scene_dir, "media_%s.c" % fid)
                    if os.path.isfile(p):
                        evidence += "；media_%s.c %d 行" % (fid, line_count(p))
            else:
                evidence = "未命中"
        else:
            evidence = desc

        if required:
            rec = "保留（数据流需要）"
        elif stage == "post" and not present:
            rec = "已不存在"
        else:
            rec = "可裁剪（用户决定）"
        rows.append({
            "id": fid, "name": name, "required": required,
            "present": present, "recommendation": rec, "evidence": evidence,
        })

    # required first, then candidates
    rows.sort(key=lambda r: (not r["required"], r["id"]))
    path, jpath = write_report(out_dir, stage, scene, rows)

    print("== 冗余裁剪报告（%s）：%s ==" % (stage, scene))
    print("%-18s %-8s %-8s %s" % ("功能", "必需", "存在", "建议"))
    for r in rows:
        print("%-18s %-8s %-8s %s" % (
            r["name"],
            "是" if r["required"] else "否",
            "-" if r["present"] is None else ("是" if r["present"] else "否"),
            r["recommendation"],
        ))
    print("\ngenerated: %s" % path)
    print("generated: %s" % jpath)
    print("\n请让用户对每个“可裁剪”项选择 keep 或 prune；不要自动删除。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
