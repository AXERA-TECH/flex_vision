#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""中文问答向导：把客户的自然语言需求变成一张合法的意图卡。

客户不需要懂 YAML、grp/chn、recipe。回答 6~8 个问题即可生成
input/<scene>.yaml；随后由 Agent 展开拓扑并生成计划。

Usage:
    python3 scripts/new_intent.py
    python3 scripts/new_intent.py --out /tmp/pow_test.yaml
    python3 scripts/new_intent.py --non-interactive --out /tmp/x.yaml \
        --scene pow_test --model og02c10 --count 8 --goal "8 路编码" \
        --recipe scale_ivps --size 1600x1200 --fps 30 --output rtsp

非交互模式主要用于测试/自动化；正常使用时直接运行、按提示回答即可。
"""

import os
import sys
import glob
import json
import subprocess

try:
    import yaml
except ImportError:
    sys.stderr.write("ERROR: PyYAML is required (pip install pyyaml)\n")
    sys.exit(2)

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
import validate_input as vi  # noqa: E402


MENU = [
    ("scale_ivps", "只编码输出 / 改输出分辨率"),
    ("fanout_ivps", "一路输入出多路（主码流 + 子码流 / NPU 通道）"),
    ("crop_vin_dev", "VIN 裁剪 / 只看 ROI"),
    ("grid_compose", "多路平铺 / 宫格拼接"),
    ("jpeg_manual", "手动抓拍 / 按命令存 JPEG"),
    ("pip_alpha", "双摄画中画 / 小窗叠加"),
    ("ezoom", "电子变倍 / e-zoom"),
    ("flash_snap", "ITS 爆闪帧 / 外部触发抓拍"),
    ("avs_stitch", "AVS 拼接 / 多摄融合"),
    ("vin_venc_direct", "VIN 直接接编码器（条件能力）"),
    ("sw_sendframe", "取帧后软件送编码器"),
]

SHORT_ID = {
    "scale_ivps": "main",
    "fanout_ivps": "fanout",
    "crop_vin_dev": "crop",
    "grid_compose": "grid",
    "jpeg_manual": "snap",
    "pip_alpha": "pip",
    "ezoom": "zoom",
    "flash_snap": "flash",
    "avs_stitch": "avs",
    "vin_venc_direct": "direct",
    "sw_sendframe": "send",
}


def eof_default(prompt, default):
    try:
        s = input(prompt)
    except EOFError:
        print()
        return default
    s = s.strip()
    return s if s else default


def ask_scene(default="demo"):
    while True:
        s = eof_default("1) 场景名（英文/数字/下划线，例如 pow_test）[%s]: " % default, default)
        if s and "<" not in s and ">" not in s and all(c.isalnum() or c in "_-" for c in s):
            return s
        print("   场景名只能包含字母、数字、下划线、短横线，且不能有 <>。")


def default_project(proj):
    """Default build key from data/skills/platforms (FV_PLATFORM or the ax650 profile)."""
    want = os.environ.get("FV_PLATFORM", "").strip().lower()
    base = os.path.join(proj, "data", "skills", "platforms")
    fallback = None
    for path in sorted(glob.glob(os.path.join(base, "*", "profile.json"))):
        try:
            with open(path, encoding="utf-8") as f:
                prof = json.load(f)
        except (OSError, ValueError):
            continue
        build = prof.get("build", {})
        if build.get("default_project") and fallback is None and prof.get("platform") == "ax650":
            fallback = build["default_project"]
        if not want:
            continue
        tokens = [prof.get("platform", ""), prof.get("display_name", "")]
        tokens += prof.get("aliases", []) + build.get("project_keys", [])
        if want in [str(t).lower() for t in tokens]:
            return build.get("default_project") or fallback or "AX650_emmc"
    return fallback or "AX650_emmc"


def list_platforms(proj):
    repo = vi.find_repo_root(proj)
    out = []
    if repo:
        for p in glob.glob(os.path.join(repo, "build", "projects", "*.mak")):
            out.append(os.path.basename(p)[:-4])
        if not out:
            # AX637 (M57) keeps keys under build/platforms/<vendor>/<key>/config.mk.
            for p in glob.glob(os.path.join(repo, "build", "platforms", "*", "*", "config.mk")):
                out.append(os.path.basename(os.path.dirname(p)))
    return sorted(set(out)) or [default_project(proj)]


def list_models(proj):
    repo = vi.find_repo_root(proj)
    models = set()
    if repo:
        for p in glob.glob(os.path.join(repo, "msp", "out", "lib", "libsns_*.so")):
            models.add(os.path.basename(p)[len("libsns_"):-len(".so")])
    for p in glob.glob(os.path.join(proj, "data", "ini", "cfg_*.ini")):
        b = os.path.basename(p)[len("cfg_"):]
        models.add(b.split("_")[0])
    models.discard("dummy")
    models.discard("dummy_bittrue")
    return sorted(models)


def ask_cameras(proj):
    models = list_models(proj)
    print("   可用 sensor 型号：" + ", ".join(models))
    cams = []
    while True:
        model = eof_default("2) sensor 型号（例如 og02c10）[og02c10]: ", "og02c10")
        if model in models or model not in ("", "dummy", "dummy_bittrue"):
            if model not in models:
                print("   注意：%s 不在当前驱动/ini 列表里，sensor-adapt 可能会报错。" % model)
            break
        print("   型号不能为空或 dummy。")
    while True:
        n = eof_default("   数量 [1]: ", "1")
        if n.isdigit() and int(n) > 0:
            cams.append({"model": model, "count": int(n)})
            break
        print("   数量必须是正整数。")
    while True:
        more = eof_default("   还有其他型号吗？(y/N): ", "n").lower()
        if more not in ("y", "yes"):
            break
        model = eof_default("   另一个 sensor 型号: ", "")
        n = eof_default("   数量: ", "1")
        if model and n.isdigit() and int(n) > 0:
            cams.append({"model": model, "count": int(n)})
    return cams


def ask_sync():
    s = eof_default("3) 多摄同步方式：none / pwm35 / gpio [none]: ", "none").lower()
    return s if s in ("none", "pwm35", "pwm", "gpio") else "none"


def ask_goal():
    return eof_default("4) 一句话描述目标（例如：8 路相机各自编码，不拼接）: ",
                       "按相机路数编码并 RTSP 输出")


def ask_features(cams):
    print("5) 需要哪些能力？（可多选，输入编号，例如 1,3；直接回车 = 1）")
    for i, (_, desc) in enumerate(MENU, 1):
        print("   %2d) %s" % (i, desc))
    raw = eof_default("   选择: ", "1")
    picks = []
    for part in raw.replace("，", ",").split(","):
        part = part.strip()
        if part.isdigit() and 1 <= int(part) <= len(MENU):
            picks.append(int(part) - 1)
    if not picks:
        picks = [0]
    # 去重、保持顺序
    seen = set()
    feats = []
    for idx in picks:
        rid = MENU[idx][0]
        if rid in seen:
            continue
        seen.add(rid)
        feats.append({"id": SHORT_ID.get(rid, rid), "recipe": rid, "params": {}})
    return feats


def ask_size_fps():
    size = eof_default("6) 期望输出分辨率（例如 1920x1080，或 native）[native]: ", "native")
    fps_s = eof_default("   帧率 [30]: ", "30")
    fps = int(fps_s) if fps_s.isdigit() and int(fps_s) > 0 else 30
    return size, fps


def ask_outputs(feats, cams):
    print("7) 输出方式：rtsp / uvc / file / vo [rtsp]: ")
    kind = eof_default("   选择 [rtsp]: ", "rtsp").lower()
    if kind not in ("rtsp", "uvc", "file", "vo"):
        kind = "rtsp"
    path = eof_default("   流路径/文件名 [axstream0]: ", "axstream0")
    return [{"kind": kind, "source": feats[0]["id"] if feats else "main", "path": path}]


def ask_verify():
    s = eof_default("8) 是否允许上板验证？(Y/n): ", "y").lower()
    return s not in ("n", "no")


def build_doc(scene, platform, board, cameras, sync, fps, goal, feats, size, outputs, verify):
    if size and size.lower() != "native":
        for f in feats:
            if f["recipe"] == "scale_ivps":
                f["params"]["size"] = size
                f["params"]["fps"] = fps
                break
    return {
        "scene": scene,
        "platform": platform,
        "ppl_type": "video",
        "baseline": "media_front_ppl",
        "sensors": {
            "skill": "sensor-adapt",
            "board": board,
            "cameras": cameras,
            "overrides": {"sync": sync, "sync_fps": fps},
            "resolved": {},
        },
        "goal": goal,
        "features": feats,
        "outputs": outputs,
        "constraints": {
            "fps": fps,
            "board_verify": verify,
            "must_not_change": ["src/sdk_hal", "src/common", "data/ini/*/*.ini"],
        },
        "accept": ["%s 可拉流，分辨率/帧率符合预期" % outputs[0]["path"]],
    }


def _parse_opts(args):
    """Accept both --key=value and --key value."""
    opts = {}
    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("--"):
            i += 1
            continue
        if "=" in a:
            k, v = a[2:].split("=", 1)
            opts[k] = v
            i += 1
        elif i + 1 < len(args) and not args[i + 1].startswith("--"):
            opts[a[2:]] = args[i + 1]
            i += 2
        else:
            opts[a[2:]] = "true"
            i += 1
    return opts


def non_interactive(args):
    opts = _parse_opts(args)
    scene = opts.get("scene", "demo")
    model = opts.get("model", "og02c10")
    count = int(opts.get("count", "1"))
    goal = opts.get("goal", "按相机路数编码并 RTSP 输出")
    rid = opts.get("recipe", "scale_ivps")
    size = opts.get("size", "native")
    fps = int(opts.get("fps", "30"))
    out = opts.get("out", os.path.join(SCRIPT_DIR, "..", "input", "%s.yaml" % scene))
    cams = [{"model": model, "count": count}]
    feats = [{"id": SHORT_ID.get(rid, rid), "recipe": rid, "params": {}}]
    dflt = default_project(vi.find_proj_root() or "")
    doc = build_doc(scene, opts.get("platform", dflt),
                    opts.get("board", dflt), cams, opts.get("sync", "none"),
                    fps, goal, feats, size,
                    [{"kind": opts.get("output", "rtsp"),
                      "source": feats[0]["id"],
                      "path": opts.get("path", "axstream0")}],
                    opts.get("verify", "true").lower() != "false")
    return doc, out


def main():
    args = sys.argv[1:]
    proj = vi.find_proj_root()
    if not proj:
        sys.stderr.write("ERROR: cannot find flex_vision project root\n")
        return 2

    if "--non-interactive" in args:
        doc, out = non_interactive(args)
    else:
        print("== ppl-create 需求向导 ==")
        print("   不需要懂 YAML；回答几个问题即可。生成后 Agent 会先和你确认总结。\n")
        scene = ask_scene()
        platforms = list_platforms(proj)
        dflt = default_project(proj)
        print("   可用平台：" + ", ".join(platforms))
        platform = eof_default("   平台 [%s]: " % dflt, dflt)
        if platform not in platforms:
            print("   注意：%s 不在 build/projects 里，后续校验可能报错。" % platform)
        board = eof_default("   板型 [%s]: " % dflt, dflt)
        cams = ask_cameras(proj)
        sync = ask_sync()
        goal = ask_goal()
        feats = ask_features(cams)
        size, fps = ask_size_fps()
        outputs = ask_outputs(feats, cams)
        verify = ask_verify()
        doc = build_doc(scene, platform, board, cams, sync, fps, goal, feats, size, outputs, verify)
        out = os.path.join(SCRIPT_DIR, "..", "input", "%s.yaml" % scene)
        force_out = _parse_opts(args).get("out")
        if force_out:
            out = force_out

    out = os.path.abspath(out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        yaml.safe_dump(doc, f, allow_unicode=True, sort_keys=False)
    print("\n[OK] 已生成：%s" % out)

    # 立即校验，避免把明显错误的卡交给 Agent
    v = os.path.join(SCRIPT_DIR, "validate_input.py")
    r = subprocess.run([sys.executable, v, out], text=True)
    if r.returncode != 0:
        print("\n[WARN] 校验未通过；请按上面的提示修改，或重新运行向导。")
        return r.returncode
    print("\n下一步：对 Agent 说：")
    print('  “按 %s 生成场景；先展开拓扑，再生成计划。”' % out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
