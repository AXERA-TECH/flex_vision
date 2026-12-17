#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Compile a normalized requirement card into a deterministic plan.

This is the missing "plan layer" between natural language and code:
    intent/card  ->  validate  ->  assign grp/chn  ->  resources  ->  ini plan
                 ->  code delta (recipe steps)  ->  runtime checks  ->  plan.json

It deliberately does NOT generate C code.  The Agent executes the plan and the
recipes; check_plan.py then verifies that the code, ini and Makefile agree with
the plan.

Usage:
    python3 compile_plan.py input/<scene>.yaml
    python3 compile_plan.py input/<scene>.yaml --out out/<scene>
    python3 compile_plan.py input/<scene>.yaml --json-only
    python3 compile_plan.py input/<scene>.yaml --no-confirm   # automation only

The default flow requires a matching `<card>.confirmed` marker created by
scripts/confirm_intent.py.  If the card changes after confirmation, the plan is
refused until the user confirms again.

Exit codes: 0 = plan emitted; 1 = card has errors; 2 = usage/environment error.
"""

import os
import sys
import json
import copy
import glob
import hashlib
from datetime import datetime

try:
    import yaml
except ImportError:
    sys.stderr.write("ERROR: PyYAML is required (pip install pyyaml)\n")
    sys.exit(2)

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
# Runtime artifacts go to <skills>/tmp/ppl-create by default so they can be wiped wholesale.
# Override with PPL_TMP_ROOT when a caller wants another location.
_SKILLS_DIR = os.path.dirname(os.path.dirname(SCRIPT_DIR))
SKILL_TMP_ROOT = os.environ.get("PPL_TMP_ROOT") or os.path.join(_SKILLS_DIR, "tmp", "ppl-create")
sys.path.insert(0, SCRIPT_DIR)
import validate_input as vi  # noqa: E402


# ---------------------------------------------------------------------------
# Recipe steps: the minimum code delta for a customer intent.
# The full rationale/preconditions live in recipes/<id>.md; this table is what
# the plan needs to hand the Agent a concrete edit list.
# ---------------------------------------------------------------------------
RECIPE_STEPS = {
    "crop_vin_dev": [
        {"file": "media_cfg.c", "fn": "media_cfg_sensor_init",
         "anchor": "pc[0].u32Depth",
         "change": "set stDevAttr.u32StartX/Y/Width/Height and chn width/height to the crop size"},
        {"file": "media_cfg.h", "fn": "",
         "anchor": "MEDIA_* crop macros",
         "change": "add MEDIA_<SCENE>_CROP_* macros and register them in unsupported_params"},
    ],
    "scale_ivps": [
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "pIvpsChn[idx].stIvpsFilter[0].u32Width",
         "change": "set the IVPS channel output size; keep u32DstFps <= group u32SrcFps"},
        {"file": "media_cfg.c", "fn": "media_cfg_venc_init",
         "anchor": "u32SrcFrameRate",
         "change": "make VENC u32SrcFrameRate equal the upstream IVPS u32DstFps (P-08)"},
    ],
    "fanout_ivps": [
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "pIvpsChn[idx].stIvpsFilter[0].bChnEnable",
         "change": "add one tap per downstream; keep per-group chn 0..N-1 contiguous"},
        {"file": "media_thread_base.c", "fn": "media_*_getFrameThread",
         "anchor": "while (pstThread->bRunning)",
         "change": "one throttled frame-fetch thread per non-link tap (usleep(1e6/fps))"},
    ],
    "vin_venc_direct": [
        {"file": "media_cfg.c", "fn": "media_cfg_link_init",
         "anchor": "pLinkTable->astLinks",
         "change": "add VIN chn0 -> VENC link only with FBC LOSSY4 + stride 256 + equal size"},
        {"file": "media_cfg.c", "fn": "media_cfg_sensor_init",
         "anchor": "pc[0].enCompressMode",
         "change": "set VIN chn FBC LOSSY4 and confirm the 256 stride in sdk_hal_sensor"},
        {"file": "media_cfg.c", "fn": "media_cfg_venc_init",
         "anchor": "enLinkMode",
         "change": "VENC LINK mode; no UNLINK send-frame thread"},
    ],
    "jpeg_manual": [
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL",
         "change": "add one non-link snapshot tap per camera"},
        {"file": "media_thread_base.c", "fn": "media_jpeg_manual_trigger",
         "anchor": "media_jpeg_manual_start",
         "change": "reuse the existing manual snapshot thread and trigger"},
        {"file": "media_cmd.c", "fn": "media_cmd_handle",
         "anchor": "capjpeg",
         "change": "keep/rename the capjpeg command and expose it in help/status"},
    ],
    "pip_alpha": [
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "main/overlay taps",
         "change": "add two non-link taps (main and overlay) at the required sizes"},
        {"file": "hal_add_pip.c", "fn": "hal_add_pip_setup/run/teardown",
         "anchor": "new file",
         "change": "CropResize the overlay then AX_IVPS_AlphaBlendingTdp/Vgp into the main canvas; "
                   "canvas must be non-FBC (P-32)"},
        {"file": "media_flow.c", "fn": "media_flow_setup",
         "anchor": "downstream modules",
         "change": "create the PIP module after IVPS setup; send frames to an UNLINK VENC"},
    ],
    "ezoom": [
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "crop-capable tap",
         "change": "prefer an L3 crop backport; otherwise use a full-size non-link tap"},
        {"file": "sdk_hal_add_ezoom.c", "fn": "hal_add_ezoom_set/apply",
         "anchor": "new file",
         "change": "keep the zoom rect; CropResizeVpp/Tdp the region to the VENC size; SendFrame"},
        {"file": "media_cmd.c", "fn": "media_cmd_handle",
         "anchor": "switch_res",
         "change": "add a zoom command with get/set; reuse the stop->reconfig->restart order"},
    ],
    "flash_snap": [
        {"file": "sdk_hal_add_vin_flash.c", "fn": "hal_add_vin_flash_setup/run",
         "anchor": "new file",
         "change": "AX_VIN_SetLightSyncInfo + SetStrobeTimingAttr + EnableStrobe; "
                   "shutter mode FLASH_SNAP; align capture by nTriggerPts"},
        {"file": "media_thread_base.c", "fn": "flash frame capture thread",
         "anchor": "new thread",
         "change": "capture the flash frame, tag the scene PTS, send to the snapshot/encode path"},
    ],
    "avs_stitch": [
        {"file": "sdk_hal_add_avs.c", "fn": "hal_add_avs_setup/sendFrame/getFrame/teardown",
         "anchor": "new file",
         "change": "port msp/sample/avs: input user pool + CreateGrp/SetChnAttr/EnableChn/StartGrp"},
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "AVS taps",
         "change": "feed the AVS inputs at the calibration resolution; canvas = AVS output size"},
    ],
    "sw_sendframe": [
        {"file": "media_cfg.c", "fn": "media_cfg_sensor_init",
         "anchor": "pc[0].u32Depth",
         "change": "make the frame-source VIN/IVPS tap non-link with depth >= 2"},
        {"file": "media_thread_base.c", "fn": "send-frame thread",
         "anchor": "new thread",
         "change": "GetYuvFrame -> VENC SendFrame -> ReleaseFrame immediately; throttle to the frame period"},
        {"file": "media_cfg.c", "fn": "media_cfg_venc_init",
         "anchor": "enLinkMode",
         "change": "VENC UNLINK; no link table entry (P-14/P-16)"},
    ],
    "grid_compose": [
        {"file": "media_cfg.c", "fn": "media_cfg_griddisp_init",
         "anchor": "u32CanvasWidth/Height",
         "change": "canvas = tileW*cols x tileH*rows from the ACTUAL tile count (P-18); "
                   "init black as Y=0,U=V=128 (P-17)"},
        {"file": "media_cfg.c", "fn": "media_cfg_mem_init",
         "anchor": "MEDIA_ADD_POOL",
         "change": "allocate 2-3 non-FBC rotating canvases at the canvas geometry (P-32)"},
        {"file": "media_thread_base.c", "fn": "media_griddisp_thread",
         "anchor": "while (pstThread->bRunning)",
         "change": "fetch one non-link tap per camera, compose, draw OSD, set canvas PTS, "
                   "SendFrame to the UNLINK VENC; throttle and handle PTS spread (I-16)"},
        {"file": "media_cfg.c", "fn": "media_cfg_venc_init",
         "anchor": "enLinkMode / size",
         "change": "UNLINK VENC at the canvas size; no link entry (P-14/P-16)"},
    ],
    "skel_infer": [
        {"file": "media_cfg.c", "fn": "media_cfg_ivps_init",
         "anchor": "MEIDA_IVPS_CHN_FUNC_SKEL",
         "change": "add one non-link SKEL tap per camera at the detection size/fps; "
                   "keep it out of the VENC link path"},
        {"file": "media_cfg.c", "fn": "media_cfg_skel_init",
         "anchor": "pSkelArgs->u32ChnCnt = 0;",
         "change": "REMOVE the early empty return; enable the legacy block with "
                   "u32ChnCnt=cam_cnt and per-channel W/H/FPS from the card "
                   "(legacy uses MEDIA_SKEL_* 3840x2160@12); the legacy RGN target "
                   "c*3+1 assumes three groups per camera - change it to group c/chn0 "
                   "for the one-group-per-camera layout"},
        {"file": "media_thread_base.c", "fn": "media_skel_ivps_chn_getFrameStart",
         "anchor": "one thread per SKEL chn",
         "change": "throttle to the SKEL fps; on QUEUE_FULL drop the frame and rate-limit "
                   "the log (P-12/P-26)"},
        {"file": "media_cfg.c", "fn": "media_cfg_mem_init",
         "anchor": "MEDIA_ADD_POOL",
         "change": "add a pool for the SKEL tap geometry (P-02)"},
        {"file": "media_cmd.c", "fn": "media_cmd_printStatus",
         "anchor": "SKEL status",
         "change": "show the SKEL channel and result counters"},
    ],
    "npu_infer": [
        {"file": "media_thread_base.c", "fn": "sdk_hal_add_npu_create",
         "anchor": "AX_ENGINE_CreateHandle",
         "change": "load the model, validate the raw output tensors (feat*feat*3*85*4 bytes "
                   "per stride 8/16/32), allocate input/output IO once; AX637 has AX_ENGINE "
                   "but no SKEL"},
        {"file": "media_thread_base.c", "fn": "sdk_hal_add_npu_preprocess",
         "anchor": "u64VirAddr",
         "change": "NV12 -> letterbox BGR; when u64VirAddr==0 map u64PhyAddr with AX_SYS_Mmap "
                   "and Munmap after the copy (PC-637-10)"},
        {"file": "media_thread_base.c", "fn": "sdk_hal_add_npu_postprocess",
         "anchor": "qsort proposals",
         "change": "decode stride 8/16/32 in letterbox space, run NMS there, then map boxes to "
                   "source coordinates; never mix the two coordinate systems"},
        {"file": "media_thread_base.c", "fn": "media_<scene>_npu_thread",
         "anchor": "new thread",
         "change": "fetch the func=user tap, infer, release the frame; log a heartbeat every N "
                   "inferences even when objs=0"},
        {"file": "media_cfg.h", "fn": "",
         "anchor": "MEDIA_<SCENE>_NPU_*",
         "change": "model path / input size / fps / thresholds are hard-coded; register them "
                   "in unsupported_params"},
    ],
}


def log(msg):
    print(msg)


def normalized_hash(doc):
    """Same normalized hash as confirm_intent.py; comments do not invalidate."""
    norm = yaml.safe_dump(doc, allow_unicode=True, sort_keys=True)
    return hashlib.sha256(norm.encode("utf-8")).hexdigest()


def confirmation_ok(card, doc):
    marker = card + ".confirmed"
    if not os.path.isfile(marker):
        sys.stderr.write(
            "[CONFIRM REQUIRED] 需求卡还没有经过用户确认。\n"
            "  1) 把上面的摘要给用户看；\n"
            "  2) 用户确认后运行：python3 scripts/confirm_intent.py %s\n"
            "  3) 用户指出问题时，修改 YAML 后重新确认。\n"
            "  自动化场景可加 --no-confirm 跳过。\n" % card)
        return False
    try:
        with open(marker, "r", encoding="utf-8") as f:
            rec = json.load(f)
    except (OSError, ValueError):
        sys.stderr.write("[CONFIRM REQUIRED] 确认标记损坏：%s；请重新确认。\n" % marker)
        return False
    if rec.get("sha256") != normalized_hash(doc):
        sys.stderr.write(
            "[CONFIRM STALE] 需求卡在确认之后被修改过；请重新给用户确认：\n"
            "  python3 scripts/confirm_intent.py %s\n" % card)
        return False
    return True


def err(msg):
    vi.err(msg)


def warn(msg):
    vi.warn(msg)


def deep_get(d, *keys, default=None):
    cur = d
    for k in keys:
        if not isinstance(cur, dict) or k not in cur:
            return default
        cur = cur[k]
    return cur


def assign_ids(doc):
    """Fill omitted grp/chn/id fields deterministically. Explicit values win."""
    used_grp = set()
    next_grp = 0
    for g in deep_get(doc, "ivps", "groups") or []:
        if isinstance(g.get("grp"), int):
            used_grp.add(g["grp"])
    for g in deep_get(doc, "ivps", "groups") or []:
        if not isinstance(g.get("grp"), int):
            while next_grp in used_grp:
                next_grp += 1
            g["grp"] = next_grp
            used_grp.add(next_grp)
            next_grp += 1

    for g in deep_get(doc, "ivps", "groups") or []:
        gid = g.get("id")
        chns = [c for c in (deep_get(doc, "ivps", "channels") or [])
                if c.get("group") == gid]
        used = {c.get("chn") for c in chns if isinstance(c.get("chn"), int)}
        nxt = 0
        for c in chns:
            if not isinstance(c.get("chn"), int):
                while nxt in used:
                    nxt += 1
                c["chn"] = nxt
                used.add(nxt)
                nxt += 1

    vencs = deep_get(doc, "venc", "channels") or []
    used_v = {v.get("chn") for v in vencs if isinstance(v.get("chn"), int)}
    n_cam = vi.sensor_count(doc) or len(deep_get(doc, "vin", "pipes") or [])

    def _family(v):
        codec = str(v.get("codec", "")).upper()
        return "jpeg" if codec in ("JPEG", "MJPEG") else "h26x"

    if vi.LIM.get("_platform") == "ax637":
        # AX637 has 8 VENC channels, and group=chn/2 must not mix H.26x and JPEG.
        # Allocate sequentially inside the platform ceiling; the AX650 2*cam+3 JPEG
        # offset would land beyond chn 8 with 4 cameras.
        max_v = int(vi.LIM.get("media_venc_chn_num") or 8)
        group_kind = {}
        for v in vencs:
            if isinstance(v.get("chn"), int):
                group_kind[v["chn"] // 2] = _family(v)
        nxt = 0
        for v in vencs:
            if isinstance(v.get("chn"), int):
                continue
            fam = _family(v)
            while nxt < max_v and (nxt in used_v or group_kind.get(nxt // 2, fam) != fam):
                nxt += 1
            if nxt >= max_v:
                vi.err("VENC channels exceed the platform limit %d; reduce channels"
                       % max_v)
                break
            v["chn"] = nxt
            used_v.add(nxt)
            group_kind[nxt // 2] = fam
            nxt += 1
    else:
        jenc = 2 * n_cam + 3
        nxt = 0
        for v in vencs:
            if isinstance(v.get("chn"), int):
                continue
            if _family(v) == "jpeg":
                while jenc in used_v:
                    jenc += 1
                v["chn"] = jenc
                used_v.add(jenc)
                jenc += 1
            else:
                while nxt in used_v:
                    nxt += 1
                v["chn"] = nxt
                used_v.add(nxt)
                nxt += 1

    for ai_key in ("skel", "ives"):
        items = deep_get(doc, "ai", ai_key) or []
        used = {x.get("chn") for x in items if isinstance(x.get("chn"), int)}
        nxt = 0
        for x in items:
            if not isinstance(x.get("chn"), int):
                while nxt in used:
                    nxt += 1
                x["chn"] = nxt
                used.add(nxt)
                nxt += 1

    for i, r in enumerate(doc.get("rgn") or []):
        if not isinstance(r.get("handle"), int):
            r["handle"] = i
    return doc


def platform_constraint(name):
    """One platform-scoped constraint from the resolved profile, or {}."""
    prof = vi.LIM.get("_profile") or {}
    return (prof.get("constraints") or {}).get(name) or {}


# Pitfalls whose evidence/value is chip-scoped.  They are only injected into a
# plan when the resolved platform matches; other platforms get the generic
# "UNVERIFIED" precondition on the link instead of a copied AX650 conclusion.
_PLATFORM_SCOPED_RISKS = {
    "P-24": {"ax650"},
    "P-31": {"ax650"},
    "P-38": {"ax650"},
    "P-43": {"ax650"},
    "P-44": {"ax650"},
    "P-45": {"ax650"},
}


def _risk_allowed(pid):
    scope = _PLATFORM_SCOPED_RISKS.get(pid)
    if not scope:
        return True
    return str(vi.LIM.get("_platform") or "").lower() in scope


def build_nodes(doc):
    nodes = {}
    for p in deep_get(doc, "vin", "pipes") or []:
        nodes[p.get("id")] = dict(p, kind="vin_pipe")
    for c in deep_get(doc, "vin", "channels") or []:
        nodes[c.get("id")] = dict(c, kind="vin_chn")
    for g in deep_get(doc, "ivps", "groups") or []:
        nodes[g.get("id")] = dict(g, kind="ivps_grp")
    for c in deep_get(doc, "ivps", "channels") or []:
        nodes[c.get("id")] = dict(c, kind="ivps_chn")
    for v in deep_get(doc, "venc", "channels") or []:
        nodes[v.get("id")] = dict(v, kind="venc")
    for s in deep_get(doc, "ai", "skel") or []:
        nodes[s.get("id")] = dict(s, kind="skel")
    for s in deep_get(doc, "ai", "ives") or []:
        nodes[s.get("id")] = dict(s, kind="ives")
    for r in doc.get("rgn") or []:
        nodes[r.get("id")] = dict(r, kind="rgn")
    return nodes


def find_camera(cameras, cam):
    for c in cameras:
        if c.get("cam") == cam:
            return c
    return None


def effective_size(nid, nodes, cameras):
    """Flat-node version of validate_input.vin_effective_size()."""
    n = nodes.get(nid)
    if not n:
        return None
    if n["kind"] == "vin_chn":
        crop = n.get("crop")
        if crop:
            w, h = crop.get("w"), crop.get("h")
            if isinstance(w, int) and isinstance(h, int):
                return (w, h)
            return None
        pipe = nodes.get(n.get("pipe"), {})
        cam = find_camera(cameras, pipe.get("cam"))
        if cam:
            w, h = cam.get("w"), cam.get("h")
            if isinstance(w, int) and isinstance(h, int):
                return (w, h)
        return None
    if n["kind"] == "ivps_chn":
        return vi.parse_size(n.get("size"))
    if n["kind"] == "venc":
        return vi.parse_size(n.get("size"))
    return None


def infer_roles(doc, nodes):
    """Derive IVPS eFunc / VENC role from the downstream links."""
    downstream = {}
    for lk in doc.get("links") or []:
        downstream.setdefault(lk.get("from"), []).append(lk.get("to"))
        downstream.setdefault(lk.get("to"), []).append(lk.get("from"))

    for nid, n in nodes.items():
        if n["kind"] == "ivps_chn":
            role = "UNKNOWN"
            for dst in downstream.get(nid, []):
                d = nodes.get(dst)
                if not d:
                    continue
                if d["kind"] == "venc":
                    codec = str(d.get("codec", "")).upper()
                    role = "JPEG" if codec in ("JPEG", "MJPEG") else "VENC_MAIN"
                elif d["kind"] == "skel":
                    role = "SKEL"
                elif d["kind"] == "ives":
                    role = "IVES"
                elif dst.startswith("sw:"):
                    role = "AVS"
            n["role"] = n.get("role") or role
        elif n["kind"] == "venc":
            codec = str(n.get("codec", "")).upper()
            if codec in ("JPEG", "MJPEG"):
                n["role"] = n.get("role") or "jpeg"
            elif n.get("chn") is not None:
                n["role"] = n.get("role") or "main"
        elif n["kind"] == "ivps_grp":
            # group input size = upstream VIN channel effective size
            for lk in doc.get("links") or []:
                if lk.get("to") == nid:
                    s = nodes.get(lk.get("from"))
                    if s and s["kind"] == "vin_chn":
                        n["src_size"] = n.get("src_size") or (
                            "%dx%d" % effective_size(lk["from"], nodes, vi.resolved_cameras(doc))
                            if effective_size(lk["from"], nodes, vi.resolved_cameras(doc)) else "")
    return nodes


def build_links(doc, nodes):
    out = []
    for lk in doc.get("links") or []:
        src, dst, mode = lk.get("from"), lk.get("to"), lk.get("mode")
        s = nodes.get(src)
        d = nodes.get(dst)
        item = {
            "from": src, "to": dst, "mode": mode,
            "src_kind": "sw" if str(src).startswith("sw:") else (s or {}).get("kind"),
            "dst_kind": "sw" if str(dst).startswith("sw:") else (d or {}).get("kind"),
        }
        if s:
            item["src_grp"] = s.get("grp", s.get("group"))
            item["src_chn"] = s.get("chn")
        if d:
            item["dst_grp"] = d.get("grp", d.get("group"))
            item["dst_chn"] = d.get("chn")
        pre = []
        if src and str(src).startswith("vin") and dst and str(dst).startswith("venc") and mode == "link":
            vv = platform_constraint("vin_to_venc_link")
            sup = str(vv.get("supported", "unknown")).lower()
            level = vv.get("level")
            stride = vv.get("stride_align", "?")
            if sup == "verified":
                pre.append("VIN chn0 + FBC %s%s + stride %s + equal size (P-31)"
                           % (vv.get("compress", "LOSSY"),
                              (" level=%s" % level) if level is not None else "",
                              stride))
            elif sup == "unsupported":
                pre.append("VIN->VENC direct is UNSUPPORTED on this platform; "
                           "use frame+sendframe")
            else:
                pre.append("VIN->VENC precondition is UNVERIFIED on this platform; "
                           "first-round experiment + verified fallback")
        if mode == "frame":
            pre.append("tap must be non-link; nOutFifoDepth>=1; throttle usleep(1e6/fps)")
        if mode == "sendframe":
            pre.append("VENC must be UNLINK; canvas size == VENC size; canvas must be non-FBC (P-14/P-16/P-32)")
        if src and str(src).startswith("ivps") and dst and str(dst).startswith("ivps"):
            pre.append("cascade size match; filter stage 1 only")
        item["preconditions"] = pre
        out.append(item)
    return out


def build_resources(doc, nodes, links):
    ivps_groups = sorted({n.get("grp") for n in nodes.values() if n["kind"] == "ivps_grp"})
    ivps_chns = [(n.get("group"), n.get("chn")) for n in nodes.values()
                 if n["kind"] == "ivps_chn"]
    venc_chns = sorted({n.get("chn") for n in nodes.values()
                        if n["kind"] == "venc" and isinstance(n.get("chn"), int)})
    rgn = [n.get("handle", i) for i, n in enumerate(doc.get("rgn") or [])]

    threads = []
    for lk in links:
        if lk["mode"] == "frame":
            threads.append({"name": "tap_%s" % lk["from"].replace(".", "_"),
                            "source": lk["from"], "fps": 0,
                            "throttle": "usleep(1e6/fps)"})
        elif lk["mode"] == "sendframe":
            threads.append({"name": "sendframe_%s" % lk["to"],
                            "source": lk["from"], "fps": 0,
                            "throttle": "driven by tap fetch"})
    for n in nodes.values():
        if n["kind"] == "venc" and n.get("role") != "jpeg":
            # link VENCs are consumed by the GetStream thread
            if any(l["to"] == n.get("id") and l["mode"] == "link" for l in links):
                threads.append({"name": "getstream_%s" % n.get("id"),
                                "source": n.get("id"), "fps": n.get("fps", 0),
                                "throttle": "blocking GetStream"})

    # VB pools: one entry per distinct geometry; block counts are a start point,
    # the contract must justify the final number (P-02/P-03).
    geoms = {}
    cameras = vi.resolved_cameras(doc)
    for nid, n in nodes.items():
        if n["kind"] == "vin_chn":
            size = effective_size(nid, nodes, cameras)
            if size:
                geoms.setdefault((size[0], size[1], str(n.get("fbc", "?"))), 0)
                geoms[(size[0], size[1], str(n.get("fbc", "?")))] += 1
        elif n["kind"] == "ivps_chn":
            size = vi.parse_size(n.get("size"))
            if size:
                geoms.setdefault((size[0], size[1], str(n.get("fbc", "?"))), 0)
                geoms[(size[0], size[1], str(n.get("fbc", "?")))] += 1
        elif n["kind"] == "venc":
            size = vi.parse_size(n.get("size"))
            if size:
                geoms.setdefault((size[0], size[1], "out"), 0)
                geoms[(size[0], size[1], "out")] += 1
    # Pool budget = sum over VIN channels of (chn depth + downstream in-flight)
    # + platform safety per camera.  Queue depths come from the platform profile;
    # when the platform model is unknown the recommendation is NOT fabricated.
    poolc = platform_constraint("vb_pool")
    fifo = poolc.get("venc_in_fifo_depth")
    skel_q = poolc.get("skel_queue_depth")
    safety = poolc.get("safety_per_camera")
    pipe_cam = {n.get("id"): n.get("cam") for n in nodes.values() if n["kind"] == "vin_pipe"}
    per_geom = {}
    cams_by_geom = {}
    per_cam_blocks = {}
    budget_known = (fifo is not None and skel_q is not None and safety is not None)
    if budget_known:
        for nid, n in nodes.items():
            if n["kind"] != "vin_chn":
                continue
            size = effective_size(nid, nodes, cameras)
            if not size:
                continue
            key = (size[0], size[1], str(n.get("fbc", "?")))
            outs = [l for l in links if l["from"] == nid]
            if any(l["dst_kind"] == "venc" and l["mode"] == "link" for l in outs):
                down = fifo
            elif any(l["dst_kind"] == "skel" for l in outs):
                down = skel_q
            else:
                down = 1
            depth = n.get("depth")
            if depth is None:
                depth = 2 if any(l["mode"] == "frame" for l in outs) else 1
            per_geom[key] = per_geom.get(key, 0) + int(depth) + int(down)
            cam = pipe_cam.get(n.get("pipe"))
            cam = cam if cam is not None else n.get("pipe")
            cams_by_geom.setdefault(key, set()).add(cam)
            per_cam_blocks[cam] = per_cam_blocks.get(cam, 0) + int(depth) + int(down)
    pools = []
    for (w, h, k), cnt in sorted(geoms.items()):
        key = (w, h, k)
        if key not in per_geom:
            # VENC output geometry owns no VB pool (it consumes the upstream frame).
            continue
        if budget_known:
            blocks = per_geom.get(key, 0)
            reason = ("distinct geometry; depth+downstream queue from the platform "
                      "profile (FIFO=%s, SKEL=%s); safety/cam=%s is carried once in "
                      "resources.pool_budget.total (P-02/P-03/P-18)"
                      % (fifo, skel_q, safety))
        else:
            blocks = None
            reason = ("distinct geometry; this platform's pool model is UNKNOWN - "
                      "derive the block count from the profile/board before coding "
                      "(P-02/P-03/P-18)")
        pools.append({"w": w, "h": h, "kind": k,
                      "recommended_blocks": blocks, "reason": reason})

    if budget_known:
        total_blocks = sum(per_cam_blocks.values()) + int(safety) * len(per_cam_blocks)
        uniq = set(per_cam_blocks.values())
        pool_budget = {
            "per_camera": (next(iter(uniq)) if len(uniq) == 1 else "mixed"),
            "per_camera_map": per_cam_blocks,
            "total": total_blocks,
            "known": True,
            "source": "profile.constraints.vb_pool",
        }
    else:
        pool_budget = {"per_camera": None, "total": None, "known": False,
                       "source": "platform pool model unknown; derive from board"}
    return {
        "pool_budget": pool_budget,
        "ivps_groups": ivps_groups,
        "ivps_channels": [{"group": g, "chn": c} for g, c in ivps_chns],
        "venc_channels": venc_chns,
        "rgn_handles": rgn,
        "link_count": len(links),
        "link_limit": vi.LIM["sdk_hal_max_link_num"],
        "threads": threads,
        "vb_pools": pools,
    }


def is_path_mode(doc, proj):
    """True when the target platform uses the data-driven [pathN] ini model.

    AX637 (M57) has no [Encode] section: codec/geometry/fps/bitrate live in one [pathN]
    per IVPS output channel.  The platform profile's sensor.ini_encode_convention is the
    authoritative signal; the resolved base_ini is the fallback.
    """
    try:
        prof = vi.find_platform_profile(proj, doc.get("platform"))
    except Exception:
        prof = None
    if prof and (prof.get("sensor") or {}).get("ini_encode_convention") == "pathN":
        return True
    base_ini = str(deep_get(doc, "sensors", "resolved", "base_ini") or "")
    return "/ax637/" in base_ini or "ax637" in str(doc.get("platform", "")).lower()


def _path_changed_keys(nodes, links):
    """Build the [pathN] key plan for a data-driven platform.

    One [pathN] == one IVPS output channel.  A channel linked to a VENC carries the
    encoder keys; any other channel (analysis tap / software consumer) is func=user and
    non-link.  path0 already exists in the baseline ini; later sections are new.
    """
    changed = []
    new_sections = []
    chans = [n for n in nodes.values() if n.get("kind") == "ivps_chn"]
    chans.sort(key=lambda n: (n.get("grp", 0), n.get("chn", 0)))
    dst = {}
    for l in links or []:
        dst[l.get("from")] = (l.get("to"), l.get("mode"))

    for idx, n in enumerate(chans):
        sec = "path%d" % idx
        size = vi.parse_size(n.get("size")) or (0, 0)
        fps = n.get("fps")
        target_id, mode = dst.get(n.get("id"), (None, None))
        target = nodes.get(target_id) if target_id else None

        if target and target.get("kind") == "venc":
            codec = str(target.get("codec", "H264")).lower()
            if codec in ("mjpeg",):
                codec = "jpeg"
            changed += [
                {"section": sec, "key": "codec", "new": codec, "reason": "encoder format"},
                {"section": sec, "key": "width", "new": str(size[0]), "reason": "output geometry"},
                {"section": sec, "key": "height", "new": str(size[1]), "reason": "output geometry"},
                {"section": sec, "key": "fps", "new": str(fps or 0), "reason": "output frame rate"},
                {"section": sec, "key": "link", "new": "1" if mode == "link" else "0",
                 "reason": "hardware link or user-space send"},
                {"section": sec, "key": "vencChn", "new": str(target.get("chn", idx)),
                 "reason": "VENC channel"},
            ]
            if isinstance(target.get("bitrate"), int):
                changed.append({"section": sec, "key": "bitrate",
                                "new": str(target["bitrate"]), "reason": "bitrate"})
            if isinstance(target.get("gop"), int):
                changed.append({"section": sec, "key": "gop",
                                "new": str(target["gop"]), "reason": "GOP"})
        else:
            changed += [
                {"section": sec, "key": "func", "new": "user", "reason": "user-space tap"},
                {"section": sec, "key": "width", "new": str(size[0]), "reason": "tap geometry"},
                {"section": sec, "key": "height", "new": str(size[1]), "reason": "tap geometry"},
                {"section": sec, "key": "fps", "new": str(fps or 0), "reason": "tap frame rate"},
                {"section": sec, "key": "link", "new": "0", "reason": "non-link tap"},
            ]
        if idx > 0:
            # path0 exists in the baseline; every later path is a whole new section.
            new_sections.append({"section": sec, "reason": "new data-driven output path"})

    return changed, new_sections


def build_ini_plan(doc, nodes, links):
    proj = vi.find_proj_root()
    path_mode = is_path_mode(doc, proj)
    n_cam = vi.sensor_count(doc) or len(deep_get(doc, "vin", "pipes") or [])
    # A plain sw:send node is not a stitched canvas.  Only grid/merge/canvas
    # configurations select a *_stitch.ini template and enable [multiGrideDisplay].
    sw_cfgs = doc.get("sw") or {}
    has_grid = False
    for _, cfg in sw_cfgs.items():
        if not isinstance(cfg, dict):
            continue
        kind = str(cfg.get("kind", "")).lower()
        if kind in ("grid", "merge"):
            has_grid = True
        elif cfg.get("canvas") and kind not in ("pip", "send"):
            # A canvas with no explicit kind is treated as a grid.  A plain
            # sendframe node (kind=send) also carries a canvas size, but that is
            # the SendFrame frame size, NOT a stitched canvas: it must not select
            # a *_stitch ini nor enable [multiGrideDisplay].
            has_grid = True
    topo = "stitch" if has_grid else "nostitch"
    sensor = ""
    cameras = (doc.get("sensors") or {}).get("cameras") or []
    if cameras:
        sensor = str(cameras[0].get("model", "sensor"))

    candidates = []
    if proj:
        # AX615/AX637 keep baselines under data/ini/<platform>/.
        candidates = sorted(glob.glob(os.path.join(proj, "data", "ini", "**", "*.ini"),
                                      recursive=True))

    def score(path):
        b = os.path.basename(path).lower()
        s = 0
        if ("%dcam" % n_cam) in b:
            s += 10
        if topo in b:
            s += 4
        if sensor and sensor.lower() in b:
            s += 3
        if "cfg_" in b:
            s += 1
        return s

    template = ""
    # The sensor-adapt output is the authoritative template when the card carries it:
    # it already contains the verified wiring / setting index / tuning bin of this sensor.
    resolved_ini = deep_get(doc, "sensors", "resolved", "base_ini")
    if isinstance(resolved_ini, str) and resolved_ini:
        cand = resolved_ini if os.path.isabs(resolved_ini) else os.path.join(proj or "", resolved_ini)
        if os.path.isfile(cand):
            template = os.path.relpath(cand, proj) if proj else cand
    if not template and candidates:
        best = max(candidates, key=score)
        template = os.path.relpath(best, proj) if score(best) > 0 else os.path.relpath(candidates[0], proj)
    # Scene inis are runtime products: they live under the skill tmp tree so the
    # read-only data/ini baseline is never touched. install_scene_ini.sh copies them
    # to the board / out/etc after `make install`.
    scene_name = str(doc.get("scene", "scene"))
    tmp_ini = os.path.join(SKILL_TMP_ROOT, scene_name,
                           "cfg_%s_%s_%s.ini" % (scene_name, sensor, topo))
    new_file = os.path.relpath(tmp_ini, proj) if proj else tmp_ini

    changed = [
        {"section": "sensor_top", "key": "sensor_num", "new": str(n_cam),
         "reason": "enabled camera count"},
    ]
    sync = deep_get(doc, "sensors", "overrides", "sync", default="none")
    sync_mode = {"none": "0", "pwm35": "2", "pwm": "2", "gpio": "3"}.get(str(sync).lower())
    if sync_mode is not None:
        changed.append({"section": "sensor_top", "key": "sync_mode", "new": sync_mode,
                        "reason": "multi-camera sync mode"})
    fps = deep_get(doc, "sensors", "overrides", "sync_fps")
    if isinstance(fps, int) and fps > 0:
        changed.append({"section": "sensor_top", "key": "sync_fps", "new": str(fps),
                        "reason": "sensor frame rate"})
    new_sections = []
    if path_mode:
        # Data-driven platform: one [pathN] per IVPS output channel, no [Encode].
        path_changed, new_sections = _path_changed_keys(nodes, links)
        changed.extend(path_changed)
    else:
        vencs = deep_get(doc, "venc", "channels") or []
        if vencs:
            v = vencs[0]
            codec = str(v.get("codec", "")).upper()
            if codec:
                changed.append({"section": "Encode", "key": "nEncoderType",
                                "new": "1" if codec == "H265" else "0",
                                "reason": "first encoder profile"})
            if isinstance(v.get("bitrate"), int):
                changed.append({"section": "Encode", "key": "u32Bitrate",
                                "new": str(v["bitrate"]), "reason": "first encoder bitrate"})

    # Only a real grid/merge canvas uses [multiGrideDisplay].  A plain
    # sw:send node forwards frames to an encoder and must not enable the grid.
    if has_grid:
        changed.append({"section": "multiGrideDisplay", "key": "enable", "new": "1",
                        "reason": "software composition canvas is present"})

    unsupported = []
    if any(n.get("crop") for n in nodes.values() if n["kind"] == "vin_chn"):
        unsupported.append({"name": "VIN crop", "handling": "media_cfg.h MEDIA_<SCENE>_CROP_*"})
    if any(n.get("crop") for n in nodes.values() if n["kind"] == "venc"):
        unsupported.append({"name": "VENC crop", "handling": "must be set at CreateChn time; "
                                                              "runtime SetChnAttr returns NOT_PERM"})
    if any(n.get("fbc") is not None or n.get("compress") is not None
           for n in nodes.values()):
        unsupported.append({"name": "FBC/compress mode", "handling": "media_cfg.c pool/chn fields"})
    if any(n["kind"] == "ivps_chn" for n in nodes.values()):
        unsupported.append({"name": "per-stream resolution", "handling": "IVPS filter u32Width/Height"})
    unsupported.append({"name": "link topology", "handling": "media_cfg_link_init + platform link table"})
    unsupported.append({"name": "runtime commands", "handling": "media_cmd.c (e.g. switch_res/ezoom)"})

    return {
        "template": template,
        "new_file": new_file,
        "mode": "pathN" if path_mode else "legacy",
        "changed_keys": changed,
        "new_sections": new_sections,
        "unsupported_params": unsupported,
    }


def recipe_ids(doc, nodes, links):
    ids = []
    vin_crop = any(n.get("crop") for n in nodes.values() if n["kind"] == "vin_chn")
    if vin_crop:
        ids.append("crop_vin_dev")
    if any(n["kind"] == "ivps_chn" for n in nodes.values()):
        ids.append("scale_ivps")

    # Only hardware taps count as IVPS fanout; a sw:send node feeding several
    # encoders is a software fanout, not a second IVPS output.
    fanout = {}
    for l in links:
        if l["src_kind"] in ("vin_chn", "ivps_chn"):
            fanout[l["from"]] = fanout.get(l["from"], 0) + 1
    if any(v > 1 for v in fanout.values()):
        ids.append("fanout_ivps")

    # Multiple output channels in one IVPS group is also a fanout, even when
    # each channel has a single downstream (e.g. main -> VENC, sub -> SKEL).
    per_group = {}
    for n in nodes.values():
        if n["kind"] == "ivps_chn":
            per_group[n.get("group")] = per_group.get(n.get("group"), 0) + 1
    if any(v > 1 for v in per_group.values()):
        ids.append("fanout_ivps")

    if any(n["kind"] == "skel" for n in nodes.values()):
        ids.append("skel_infer")

    if any(l["src_kind"] == "vin_chn" and l["dst_kind"] == "venc" and l["mode"] == "link"
           for l in links):
        ids.append("vin_venc_direct")
    if any(str(n.get("codec", "")).upper() in ("JPEG", "MJPEG")
           for n in nodes.values() if n["kind"] == "venc"):
        ids.append("jpeg_manual")

    # sw:* nodes: distinguish PIP / grid / plain send-frame.
    sw_names = {l["to"] for l in links if l["dst_kind"] == "sw"}
    sw_cfgs = doc.get("sw") or {}
    for sw in sorted(sw_names):
        cfg = sw_cfgs.get(sw)
        if not isinstance(cfg, dict) and sw.startswith("sw:"):
            cfg = sw_cfgs.get(sw[3:])
        if not isinstance(cfg, dict):
            cfg = {}
        kind = str(cfg.get("kind", "")).lower()
        # Do not infer PIP from "two inputs with different sizes": a grid may
        # also mix sizes, and a plain send node may need scaling.  The card must
        # declare the intent (kind: pip|grid|send) or provide overlay/canvas.
        is_pip = kind == "pip" or bool(cfg.get("overlay"))
        is_grid = kind in ("grid", "merge") or (bool(cfg.get("canvas")) and kind not in ("pip", "send"))
        if "npu" in sw.lower() or kind == "npu":
            ids.append("npu_infer")
        if is_pip:
            ids.append("pip_alpha")
        elif is_grid:
            ids.append("grid_compose")
        elif any(l["from"] == sw and l["mode"] == "sendframe" for l in links):
            ids.append("sw_sendframe")

    # Explicit feature recipes in the card are authoritative: topology inference cannot
    # see an on-demand JPEG tap (it has no VENC channel), so honor features[].recipe.
    for f in doc.get("features") or []:
        if isinstance(f, dict):
            rid = str(f.get("recipe", ""))
            if rid in vi.KNOWN_RECIPES:
                ids.append(rid)

    feat = " ".join(str(x) for x in (doc.get("features") or []))
    if "ezoom" in feat.lower() or "zoom" in feat.lower():
        ids.append("ezoom")
    if "flash" in feat.lower() or "its" in feat.lower():
        ids.append("flash_snap")
    if "avs" in feat.lower():
        ids.append("avs_stitch")
    # keep order, drop duplicates
    out = []
    for i in ids:
        if i not in out:
            out.append(i)
    return out


PATH_MODE_STEPS = [
    {"file": "media_cfg.c", "fn": "media_cfg_venc_init_paths",
     "anchor": "bJpegOneShotEnable",
     "change": "data-driven VENC init defaults this to FALSE; enable it when a snapshot/user tap "
               "exists, otherwise AX_VENC_JpegEncodeOneFrame has no bitstream buffer"},
    {"file": "media_thread_base.c", "fn": "media_<scene>_*_tap_thread",
     "anchor": "new thread",
     "change": "one throttled thread per [pathN] func=user tap; if pixels are read, resolve "
               "u64VirAddr or AX_SYS_Mmap(u64PhyAddr) + Munmap (PC-637-10)"},
    {"file": "media_flow.c", "fn": "media_flow_setup",
     "anchor": "VENC start",
     "change": "start user-tap threads after VENC start; stop them first in teardown"},
]


def build_code_delta(ids, doc=None, nodes=None, links=None):
    steps = []
    for rid in ids:
        for s in RECIPE_STEPS.get(rid, []):
            steps.append(dict(s, recipe=rid))
    if doc is not None:
        proj = vi.find_proj_root()
        if is_path_mode(doc, proj):
            dst = {l.get("from"): l.get("to") for l in links or []}
            has_user_tap = False
            for n in (nodes or {}).values():
                if n.get("kind") != "ivps_chn":
                    continue
                tgt = nodes.get(dst.get(n.get("id")))
                if not tgt or tgt.get("kind") != "venc":
                    has_user_tap = True
                    break
            if has_user_tap:
                steps.extend(dict(s, recipe="path_mode") for s in PATH_MODE_STEPS)
    return steps


def build_runtime_checks(doc, nodes):
    checks = []
    for nid, n in nodes.items():
        if n["kind"] == "venc":
            size = vi.parse_size(n.get("size")) or (0, 0)
            checks.append({
                "signal": "/proc/ax_proc/venc chn%d" % n.get("chn", -1),
                "expect": "%dx%d, fps~%s, DropCnt=0" % (size[0], size[1], n.get("fps", "?")),
                "command": "cat /proc/ax_proc/venc",
            })
        elif n["kind"] == "vin_chn":
            pipe_id = n.get("pipe")
            pipe_node = nodes.get(pipe_id) or {}
            pipe_num = pipe_node.get("pipe", pipe_id)
            checks.append({
                "signal": "/proc/ax_proc/vin/statistics pipe%s chn%s" % (pipe_num, n.get("chn")),
                "expect": "OutFrmCnt increases, OutFrmDrop=0",
                "command": "cat /proc/ax_proc/vin/statistics",
            })
        elif n["kind"] == "skel":
            checks.append({
                "signal": "SKEL chn%s callback" % n.get("chn"),
                "expect": "result/object count increases; QUEUE_FULL only rate-limited",
                "command": "grep -i skel <log>",
            })
    streams = ((doc.get("output") or {}).get("rtsp") or {}).get("streams") or []
    for s in streams:
        checks.append({
            "signal": "RTSP %s" % s.get("path"),
            "expect": "streamable at the VENC size/fps",
            "command": "ffprobe rtsp://<ip>:8554/%s" % s.get("path"),
        })
    if any(str(l.get("to", "")).startswith("sw:") for l in doc.get("links") or []):
        checks.append({
            "signal": "ivps-merge composer log",
            "expect": "composed frame count increases; no PTS out of sync; no green edge",
            "command": "dmesg/log | grep ivps-merge",
        })
    return checks


def build_risks(doc, nodes, links):
    risks = ["P-01", "P-13"]
    if any(n["kind"] == "ivps_chn" for n in nodes.values()):
        risks += ["P-07", "P-08"]
    if any(n["kind"] == "skel" for n in nodes.values()):
        risks += ["P-09", "P-12", "P-26"]
    if any(n["kind"] == "rgn" for n in nodes.values()):
        risks += ["P-04", "P-05", "P-06", "P-34"]
    if any(l["mode"] == "sendframe" for l in links):
        risks += ["P-14", "P-15", "P-16", "P-32"]
    if any(l["mode"] == "frame" for l in links):
        risks += ["P-23"]
    if any(l["src_kind"] == "vin_chn" and l["dst_kind"] == "venc" for l in links):
        risks += ["P-31"]
    if any(n["kind"] == "ivps_chn" and n.get("crop") for n in nodes.values()):
        risks += ["P-33"]
    if any(n["kind"] == "vin_chn" for n in nodes.values()):
        risks += ["P-02", "P-03", "P-10"]
    return [r for r in sorted(set(risks)) if _risk_allowed(r)]


def main():
    args = sys.argv[1:]
    if not args:
        sys.stderr.write("Usage: compile_plan.py <card.yaml> [--out DIR] [--project KEY] [--skip-build] [--json-only]\n")
        return 2
    card = args[0]
    out_dir = None
    json_only = False
    no_confirm = "--no-confirm" in args
    build_project = ""
    skip_build = "--skip-build" in args
    i = 1
    while i < len(args):
        if args[i] == "--out" and i + 1 < len(args):
            out_dir = args[i + 1]
            i += 2
        elif args[i] == "--project" and i + 1 < len(args):
            build_project = args[i + 1]
            i += 2
        elif args[i] == "--skip-build":
            skip_build = True
            i += 1
        elif args[i] == "--json-only":
            json_only = True
            i += 1
        else:
            i += 1

    if not os.path.isfile(card):
        sys.stderr.write("ERROR: file does not exist: %s\n" % card)
        return 2
    with open(card, "r", encoding="utf-8") as f:
        raw = yaml.safe_load(f) or {}
    if not isinstance(raw, dict):
        sys.stderr.write("ERROR: the top level must be a mapping\n")
        return 2

    # Follow the card's platform profile for channel ceilings and capabilities
    # (AX637: 4 cams / 6 VIN / 8 VENC, no H.265).
    vi.LIM = vi.load_limits(raw.get("platform"))

    # User-confirmation gate: no plan until the card has been explicitly
    # confirmed, and any later edit invalidates the confirmation.
    if not no_confirm and not confirmation_ok(card, raw):
        return 1

    if raw.get("features") and not (raw.get("vin") or raw.get("links")
                                    or raw.get("scenarios")):
        sys.stderr.write(
            "ERROR: intent card (features/outputs) needs the Agent to expand it "
            "into a full vin/ivps/venc/links topology first. Expand it, write the "
            "topology back to the card, then run compile_plan.py again.\n")
        return 1

    if raw.get("scenarios") and not (raw.get("vin") or raw.get("links")):
        sys.stderr.write(
            "ERROR: simplified card (scenarios + goal) needs the Agent to expand the "
            "topology first. Write the expanded vin/ivps/venc/links back to the card, "
            "then run compile_plan.py again.\n")
        return 1

    vi.errors.clear()
    vi.warnings.clear()
    doc = assign_ids(copy.deepcopy(raw))
    if "sensor" in doc and "sensors" not in doc:
        doc["sensors"] = doc.pop("sensor")

    cameras = vi.resolved_cameras(doc)
    nodes = vi.collect_nodes(doc)
    vi.validate_links(doc, nodes, cameras)
    vi.validate_misc(doc, nodes)

    if vi.errors:
        for e in vi.errors:
            print("[ERROR] " + e)
        return 1

    nodes = build_nodes(doc)
    nodes = infer_roles(doc, nodes)
    links = build_links(doc, nodes)
    ids = recipe_ids(doc, nodes, links)

    # Build state: reuse a completed project build when one exists; never invent a
    # project key.  --project selects a model, --skip-build marks the scene as
    # generated-but-not-compilable.
    build_state = {}
    try:
        with open(os.path.join(os.path.dirname(SCRIPT_DIR), "references", "project.json"),
                  "r", encoding="utf-8") as bf:
            build_state = json.load(bf).get("build_state") or {}
    except (OSError, ValueError):
        build_state = {}
    detected_project = str(build_state.get("project") or "")
    chosen = build_project or detected_project
    cand = None
    for c in build_state.get("candidates") or []:
        if c.get("project") == chosen:
            cand = c
            break
    project_built = bool(cand and cand.get("complete"))
    build_info = {
        "project": chosen,
        "platform": build_state.get("platform") or "",
        "project_built": project_built,
        "skipped": bool(skip_build),
        "msp_libs_ready": bool(build_state.get("msp_libs_ready")),
        "detected": build_state,
    }
    build_warnings = []
    if build_info["skipped"]:
        build_warnings.append(
            "build skipped by user: the generated PPL has NOT been compiled and "
            "cannot be built until the SDK project build is completed")
    elif not chosen:
        build_warnings.append(
            "no build model selected: pass --project <make plist key> or "
            "--skip-build")
    elif not project_built:
        build_warnings.append(
            "local project build not detected for %s: the PPL compile may fail "
            "until `make p=%s` completes a project build" % (chosen, chosen))

    plan = {
        "schema": 1,
        "generated_at": datetime.now().astimezone().isoformat(timespec="seconds"),
        "scene": doc.get("scene"),
        "platform": doc.get("platform"),
        "ppl_type": doc.get("ppl_type", "video"),
        "card": os.path.abspath(card),
        "outputs": doc.get("outputs") or ([doc["output"]] if doc.get("output") else []),
        "peripherals": {
            "audio": doc.get("audio"),
            "imu": doc.get("imu"),
            "nt": doc.get("nt"),
        },
        "facts": {
            "project_root": vi.find_proj_root(),
            "limits": vi.LIM,
        },
        "nodes": [
            {k: v for k, v in n.items() if k != "data"} for n in
            sorted((dict(n, id=nid) for nid, n in nodes.items()), key=lambda x: str(x.get("id")))
        ],
        "links": links,
        "features": doc.get("features") or [],
        "resources": build_resources(doc, nodes, links),
        "ini_plan": build_ini_plan(doc, nodes, links),
        "recipes": ids,
        "code_delta": build_code_delta(ids, doc, nodes, links),
        "runtime_checks": build_runtime_checks(doc, nodes),
        "risks": build_risks(doc, nodes, links),
        "build": build_info,
        "warnings": list(vi.warnings) + build_warnings,
    }

    if out_dir is None:
        out_dir = os.path.join(SKILL_TMP_ROOT, str(doc.get("scene")))
    os.makedirs(out_dir, exist_ok=True)
    json_path = os.path.join(out_dir, "plan.json")
    with open(json_path, "w", encoding="utf-8") as f:
        json.dump(plan, f, ensure_ascii=False, indent=2)
        f.write("\n")

    if not json_only:
        md = []
        md.append("# PPL plan: %s (%s)\n" % (plan["scene"], plan["platform"]))
        md.append("- Generated at: %s" % plan["generated_at"])
        md.append("- Project: `%s`" % plan["facts"]["project_root"])
        md.append("- Recipes: %s" % (", ".join(ids) if ids else "(none)"))
        md.append("- Risks: %s" % ", ".join(plan["risks"]))
        bi = plan["build"]
        md.append("- Build: project=`%s` built=%s skipped=%s\n"
                  % (bi.get("project") or "-", bi.get("project_built"),
                     bi.get("skipped")))

        md.append("## 1. Nodes\n")
        md.append("| id | kind | grp/chn | size | fps | role |")
        md.append("|---|---|---|---|---|---|")
        for n in plan["nodes"]:
            grp = n.get("grp", n.get("group", ""))
            chn = n.get("chn", "")
            size = n.get("size") or n.get("src_size") or ""
            if not size and n.get("crop"):
                size = "%sx%s" % (n["crop"].get("w"), n["crop"].get("h"))
            md.append("| `%s` | %s | %s/%s | %s | %s | %s |"
                      % (n.get("id"), n.get("kind"), grp, chn, size,
                         n.get("fps", ""), n.get("role", "")))
        md.append("")

        md.append("## 2. Links\n")
        md.append("| from | to | mode | preconditions |")
        md.append("|---|---|---|---|")
        for l in links:
            md.append("| `%s` | `%s` | %s | %s |"
                      % (l["from"], l["to"], l["mode"], "; ".join(l["preconditions"])))
        md.append("")

        md.append("## 3. Resources\n")
        md.append("- IVPS groups: %s" % plan["resources"]["ivps_groups"])
        md.append("- IVPS channels: %s" % plan["resources"]["ivps_channels"])
        md.append("- VENC channels: %s" % plan["resources"]["venc_channels"])
        md.append("- Link count: %d / %d" % (plan["resources"]["link_count"],
                                             plan["resources"]["link_limit"]))
        md.append("- Threads: %s" % ", ".join(t["name"] for t in plan["resources"]["threads"]))
        md.append("")

        md.append("## 4. INI plan\n")
        md.append("- Template: `%s`" % plan["ini_plan"]["template"])
        md.append("- New file: `%s`" % plan["ini_plan"]["new_file"])
        md.append("\n| section | key | new | reason |")
        md.append("|---|---|---|---|")
        for c in plan["ini_plan"]["changed_keys"]:
            md.append("| %s | %s | %s | %s |"
                      % (c.get("section"), c.get("key"), c.get("new"), c.get("reason", "")))
        md.append("")

        md.append("## 5. Code delta\n")
        md.append("| recipe | file | function | anchor | change |")
        md.append("|---|---|---|---|---|")
        for s in plan["code_delta"]:
            md.append("| %s | `%s` | `%s` | %s | %s |"
                      % (s.get("recipe"), s.get("file"), s.get("fn", ""),
                         s.get("anchor", ""), s.get("change", "")))
        md.append("")

        md.append("## 6. Runtime checks\n")
        md.append("| signal | expect | command |")
        md.append("|---|---|---|")
        for c in plan["runtime_checks"]:
            md.append("| %s | %s | `%s` |" % (c["signal"], c["expect"], c["command"]))
        md.append("")

        if plan["warnings"]:
            md.append("## 7. Warnings\n")
            for w in plan["warnings"]:
                md.append("- %s" % w)
            md.append("")

        with open(os.path.join(out_dir, "plan.md"), "w", encoding="utf-8") as f:
            f.write("\n".join(md) + "\n")

    print("generated: %s" % json_path)
    if not json_only:
        print("generated: %s" % os.path.join(out_dir, "plan.md"))
    if plan["warnings"]:
        print("warnings: %d (see plan.json)" % len(plan["warnings"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
