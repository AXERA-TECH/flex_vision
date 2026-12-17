#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ppl-create requirement card validator (hardware-aware).

Usage:
    python3 validate_input.py input/<scene>.yaml [--quiet]
    python3 validate_input.py input/<scene>.yaml --emit-plan out.json

What it checks now (in addition to the old syntax/geometry checks):
  1. top-level keys and per-node keys (typos are caught early)
  2. IVPS channel numbering: per group 0..N-1, contiguous, N <= AX_IVPS_MAX_OUTCHN_NUM
  3. VENC channel numbering: group = chn/2, H26x and JPEG must not share a group,
     total <= MEDIA_VENC_CHN_NUM, RTSP streams <= AX_RTSP_MAX_CHN_NUM
  4. VIN crop: 16-aligned width, no crop larger than the sensor output
  5. FBC / stride hints: link FBC outputs need 16/256 alignment; sendframe canvases
     must equal the destination VENC size
  6. link legality with conditional facts (VIN->VENC is verified only for
     chn0 + FBC + stride 256; otherwise the card is warned)
  7. dataflow closure: every source has a consumer and every consumer a source
  8. sensor resolved table consistency, platform key existence
  9. simplified scenario cards: required fields + camera/fps bounds

Exit codes: 0 = passed (possibly with warnings); 1 = errors; 2 = usage/env error.
"""

import sys
import os
import re
import json
import glob

try:
    import yaml
except ImportError:
    sys.stderr.write("ERROR: PyYAML is required (pip install pyyaml)\n")
    sys.exit(2)

TOP_KEYS = {
    "scene", "platform", "ppl_type", "baseline", "sensors", "vin", "ivps",
    "venc", "ai", "rgn", "output", "audio", "imu", "nt", "links", "accept",
    "notes", "sw",
    # simplified requirement card (scenario table + natural-language rules)
    "sensor", "goal", "scenarios",
    # intent card (features + outputs + constraints)
    "features", "outputs", "constraints",
}

KNOWN_RECIPES = {
    "crop_vin_dev", "scale_ivps", "fanout_ivps", "vin_venc_direct",
    "sw_sendframe", "grid_compose", "jpeg_manual", "pip_alpha",
    "ezoom", "flash_snap", "avs_stitch", "skel_infer", "npu_infer",
}

NODE_KEYS = {
    "vin_pipe": {"id", "cam", "dev", "pipe", "func"},
    "vin_chn": {"id", "pipe", "chn", "fps", "size", "crop", "rotate", "func",
                "fbc", "compress", "depth"},
    "ivps_grp": {"id", "grp", "func", "src_size", "src_fps", "ldc"},
    "ivps_chn": {"id", "group", "chn", "filter", "size", "fps", "func",
                 "role", "fbc", "compress", "inplace", "cascade"},
    "venc": {"id", "chn", "func", "role", "codec", "size", "fps", "rc",
             "bitrate", "gop", "crop", "fbc"},
    "skel": {"id", "chn", "model", "size", "fps", "func"},
    "ives": {"id", "chn", "size", "fps", "func"},
    "rgn": {"id", "handle", "func", "type", "target", "size", "pos"},
}

# source kind -> destination kind -> legal binding modes
ALLOWED_LINKS = {
    ("vin_chn", "ivps_grp"): {"link"},
    ("vin_chn", "venc"):     {"link"},
    ("vin_chn", "vo"):       {"link"},
    ("ivps_chn", "ivps_grp"): {"link"},
    ("ivps_chn", "venc"):    {"link"},
    ("ivps_chn", "vo"):      {"link"},
    ("ivps_chn", "skel"):    {"frame"},
    ("ivps_chn", "ives"):    {"frame"},
    ("vin_chn", "skel"):     {"frame"},
    ("vin_chn", "ives"):     {"frame"},
    ("vin_chn", "sw"):       {"frame"},
    ("ivps_chn", "sw"):      {"frame"},
    ("sw", "venc"):          {"sendframe"},
}

DEFAULT_LIMITS = {
    "app_max_camera_num": 8,
    "media_venc_chn_num": 27,
    "ax_ivps_max_outchn_num": 5,
    "ax_rtsp_max_chn_num": 16,
    "sdk_hal_max_link_num": 32,
}

errors = []
warnings = []


def err(msg):
    errors.append(msg)


def warn(msg):
    warnings.append(msg)


def find_proj_root():
    env = os.environ.get("FLEX_VISION_ROOT", "")
    if env and os.path.isdir(os.path.join(env, "src", "media_front_ppl")):
        return os.path.abspath(env)
    here = os.path.dirname(os.path.abspath(__file__))
    cand = os.path.abspath(os.path.join(here, "..", "..", "..", ".."))
    if os.path.isdir(os.path.join(cand, "src", "media_front_ppl")):
        return cand
    d = os.getcwd()
    while d and d != "/":
        if os.path.isdir(os.path.join(d, "src", "media_front_ppl")):
            return d
        d = os.path.dirname(d)
    return None


def find_repo_root(proj):
    d = proj
    while d and d != "/":
        if (os.path.isdir(os.path.join(d, "build", "projects"))
                or os.path.isdir(os.path.join(d, "build", "platforms"))):
            return d
        d = os.path.dirname(d)
    return None


def find_platform_profile(proj, platform_key):
    """Resolve a profile.json from the card's build key (AX650_emmc / ax637_demo_only_emmc)."""
    if not proj or not platform_key:
        return None
    base = os.path.join(proj, "data", "skills", "platforms")
    want = str(platform_key).strip().lower()
    for path in sorted(glob.glob(os.path.join(base, "*", "profile.json"))):
        try:
            with open(path, "r", encoding="utf-8") as f:
                prof = json.load(f)
        except (OSError, ValueError):
            continue
        tokens = [prof.get("platform", ""), prof.get("display_name", "")]
        tokens += prof.get("aliases", []) + (prof.get("build") or {}).get("project_keys", [])
        if want in [str(t).strip().lower() for t in tokens]:
            prof["_path"] = path
            return prof
    return None


def platform_key_exists(repo, key):
    """AX650/AX615 keep keys under build/projects; AX637 (M57) under build/platforms."""
    if os.path.isfile(os.path.join(repo, "build", "projects", key + ".mak")):
        return True
    return bool(glob.glob(os.path.join(repo, "build", "platforms", "*", key, "config.mk")))


def load_limits(platform_key=None):
    """project.json limits, overridden by the resolved platform profile.

    The profile's capabilities are the authority for per-chip ceilings (AX637 has
    4 cameras / 6 VIN / 8 VENC and no H.265).  The overrides are stored under
    LIM["_platform"] / LIM["_caps"] so callers can also gate features.
    """
    proj = find_proj_root()
    lim = dict(DEFAULT_LIMITS)
    if not proj:
        return lim
    p = os.path.join(proj, "data", "skills", "ppl-create",
                     "references", "project.json")
    try:
        with open(p, "r", encoding="utf-8") as f:
            data = json.load(f)
        lim.update(data.get("limits") or {})
    except (OSError, ValueError):
        pass

    prof = find_platform_profile(proj, platform_key or os.environ.get("FV_PLATFORM"))
    if prof:
        caps = prof.get("capabilities") or {}
        # The project.json values are the app-level planning ceilings (AX650: 8 cams /
        # 27 VENC). The hardware profile can only lower them, never raise them.
        if caps.get("max_camera"):
            lim["app_max_camera_num"] = min(int(lim["app_max_camera_num"]),
                                            int(caps["max_camera"]))
        if caps.get("max_venc_chn"):
            lim["media_venc_chn_num"] = min(int(lim["media_venc_chn_num"]),
                                            int(caps["max_venc_chn"]))
        if caps.get("max_vin_chn"):
            lim["media_vin_chn_num"] = min(int(lim.get("media_vin_chn_num")
                                                 or caps["max_vin_chn"]),
                                            int(caps["max_vin_chn"]))
        lim["_platform"] = prof.get("platform")
        lim["_caps"] = caps
        # Full profile: platform-scoped constraints (compress/stride/pool) are read
        # from here so the checks never hard-code one chip's measured values.
        lim["_profile"] = prof
    return lim


LIM = load_limits()


def parse_size(text):
    """'1920x1080' -> (1920, 1080); None if unparsable."""
    if not text:
        return None
    if isinstance(text, dict):
        w, h = text.get("w"), text.get("h")
        if isinstance(w, int) and isinstance(h, int):
            return (w, h)
        return None
    if not isinstance(text, str):
        return None
    low = text.lower().replace("*", "x")
    if "x" not in low:
        return None
    a, _, b = low.partition("x")
    try:
        return (int(a), int(b))
    except ValueError:
        return None


def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def align_ok(w, n):
    return isinstance(w, int) and w > 0 and w % n == 0


def collect_nodes(doc):
    nodes = {}
    dup = set()

    def add(nid, kind, data):
        if not nid:
            err("node without id: %s" % kind)
            return
        if nid in nodes:
            dup.add(nid)
        nodes[nid] = {"kind": kind, "data": data or {}}

    vin = doc.get("vin") or {}
    for p in vin.get("pipes") or []:
        add(p.get("id"), "vin_pipe", p)
    for c in vin.get("channels") or []:
        add(c.get("id"), "vin_chn", c)

    ivps = doc.get("ivps") or {}
    for g in ivps.get("groups") or []:
        add(g.get("id"), "ivps_grp", g)
    for c in ivps.get("channels") or []:
        add(c.get("id"), "ivps_chn", c)

    for v in (doc.get("venc") or {}).get("channels") or []:
        add(v.get("id"), "venc", v)

    ai = doc.get("ai") or {}
    for s in ai.get("skel") or []:
        add(s.get("id"), "skel", s)
    for s in ai.get("ives") or []:
        add(s.get("id"), "ives", s)

    for r in doc.get("rgn") or []:
        add(r.get("id"), "rgn", r)

    for nid in sorted(dup):
        err("duplicate node id: %s" % nid)

    check_node_fields(nodes)
    check_numbering(nodes)
    check_ivps_layout(nodes)
    check_venc_layout(doc, nodes)
    check_sizes(doc, nodes)
    check_rgn_targets(nodes)
    return nodes


def check_node_fields(nodes):
    for nid, node in nodes.items():
        allowed = NODE_KEYS.get(node["kind"])
        if not allowed:
            continue
        unknown = set(node["data"]) - allowed
        for k in sorted(unknown):
            warn("node %s (%s) has unknown field '%s'; allowed: %s"
                 % (nid, node["kind"], k, ", ".join(sorted(allowed))))


def check_numbering(nodes):
    seen_grp, seen_ivps_chn, seen_venc, seen_pipe, seen_pipe_chn = {}, {}, {}, {}, {}

    for nid, node in nodes.items():
        d = node["data"]
        k = node["kind"]
        if k == "ivps_grp":
            g = d.get("grp")
            if g is not None:
                if g in seen_grp:
                    err("IVPS grp=%s is used by both %s and %s" % (g, seen_grp[g], nid))
                seen_grp[g] = nid
        elif k == "ivps_chn":
            key = (d.get("group"), d.get("chn"))
            if all(x is not None for x in key):
                if key in seen_ivps_chn:
                    err("IVPS (%s,chn%s) is used by both %s and %s"
                        % (key[0], key[1], seen_ivps_chn[key], nid))
                seen_ivps_chn[key] = nid
        elif k == "venc":
            c = d.get("chn")
            if c is not None:
                if c in seen_venc:
                    err("VENC chn=%s is used by both %s and %s" % (c, seen_venc[c], nid))
                seen_venc[c] = nid
        elif k == "vin_pipe":
            p = d.get("pipe")
            if p is not None:
                if p in seen_pipe:
                    err("VIN pipe=%s is used by both %s and %s" % (p, seen_pipe[p], nid))
                seen_pipe[p] = nid
        elif k == "vin_chn":
            key = (d.get("pipe"), d.get("chn"))
            if all(x is not None for x in key):
                if key in seen_pipe_chn:
                    err("VIN (%s,chn%s) is used by both %s and %s"
                        % (key[0], key[1], seen_pipe_chn[key], nid))
                seen_pipe_chn[key] = nid


def check_ivps_layout(nodes):
    """media_cfg.c:599 requires row index == chn, so chn must be 0..N-1."""
    groups = {}
    grp_ids = {nid for nid, n in nodes.items() if n["kind"] == "ivps_grp"}

    # AX637 has one IVPS group per camera (PLAT_IVPS_MAX_GRP_NUM == PLAT_MAX_CAMERA_NUM).
    max_grp = LIM["ax_ivps_max_grp_num"]
    if LIM.get("_platform") == "ax637":
        max_grp = LIM["app_max_camera_num"]
    for nid, node in nodes.items():
        if node["kind"] != "ivps_grp":
            continue
        grp = node["data"].get("grp")
        if is_int(grp) and (grp < 0 or grp >= max_grp):
            err("IVPS group %s grp=%d out of range [0,%d)" % (nid, grp, max_grp))

    for nid, node in nodes.items():
        if node["kind"] != "ivps_chn":
            continue
        d = node["data"]
        gid, chn = d.get("group"), d.get("chn")
        if gid is not None and gid not in grp_ids:
            err("IVPS channel %s references nonexistent group %s" % (nid, gid))
        if not is_int(chn):
            warn("IVPS channel %s has no integer 'chn'; compile_plan.py will assign 0..N-1" % nid)
            continue
        if chn < 0 or chn >= LIM["ax_ivps_max_outchn_num"]:
            err("IVPS channel %s chn=%d out of range [0,%d) (AX_IVPS_MAX_OUTCHN_NUM)"
                % (nid, chn, LIM["ax_ivps_max_outchn_num"]))
        groups.setdefault(gid, []).append((chn, nid))

    for gid, lst in groups.items():
        chns = sorted(c for c, _ in lst)
        if chns != list(range(len(chns))):
            err("IVPS group %s channels must be contiguous 0..N-1, got %s; "
                "media_cfg.c:599 enforces filter row index == chn" % (gid, chns))
        if len(chns) > LIM["ax_ivps_max_outchn_num"]:
            err("IVPS group %s has %d channels; max is %d"
                % (gid, len(chns), LIM["ax_ivps_max_outchn_num"]))
        for chn, nid in lst:
            d = nodes[nid]["data"]
            f = d.get("filter") or []
            if isinstance(f, list) and len(f) > 2:
                err("IVPS channel %s filter chain %s has more than 2 stages" % (nid, f))

    for nid, node in nodes.items():
        if node["kind"] == "ivps_grp" and nid not in groups:
            warn("IVPS group %s has no channels" % nid)


def check_venc_layout(doc, nodes):
    vencs = [(nid, n["data"]) for nid, n in nodes.items() if n["kind"] == "venc"]
    if len(vencs) > LIM["media_venc_chn_num"]:
        err("%d VENC channels exceed MEDIA_VENC_CHN_NUM=%d"
            % (len(vencs), LIM["media_venc_chn_num"]))

    group_kinds = {}
    jpeg_chns = []
    n_cam = sensor_count(doc) or len((doc.get("vin") or {}).get("pipes") or [])

    for nid, d in vencs:
        chn = d.get("chn")
        if not is_int(chn):
            warn("VENC %s has no integer 'chn'; compile_plan.py will assign" % nid)
            continue
        if chn < 0 or chn >= LIM["media_venc_chn_num"]:
            err("VENC %s chn=%d out of range [0,%d)"
                % (nid, chn, LIM["media_venc_chn_num"]))
        codec = str(d.get("codec", "")).upper()
        kind = "jpeg" if codec in ("JPEG", "MJPEG") else "h26x"
        group_kinds.setdefault(chn // 2, set()).add(kind)
        if kind == "jpeg":
            jpeg_chns.append((nid, chn))

    for g, kinds in sorted(group_kinds.items()):
        if {"jpeg", "h26x"} <= kinds:
            err("VENC group %d mixes H26x and JPEG channels; one group cannot hold both "
                "(group = chn/2)" % g)

    if jpeg_chns and n_cam:
        base = 2 * n_cam + 3
        for nid, chn in jpeg_chns:
            if chn < base:
                warn("JPEG channel %s uses chn=%d; baseline convention is JENC>=%d "
                     "(2*cameras+3) so it does not share a group with H26x"
                     % (nid, chn, base))

    streams = ((doc.get("output") or {}).get("rtsp") or {}).get("streams") or []
    if len(streams) > LIM["ax_rtsp_max_chn_num"]:
        err("RTSP has %d streams; RTSP_MAX_CHN_NUM=%d"
            % (len(streams), LIM["ax_rtsp_max_chn_num"]))


def sensor_count(doc):
    sensors = doc.get("sensors") or {}
    total = 0
    for c in sensors.get("cameras") or []:
        try:
            total += int(c.get("count", 0))
        except (TypeError, ValueError):
            pass
    return total


def resolved_cameras(doc):
    return ((doc.get("sensors") or {}).get("resolved") or {}).get("cameras") or []


def find_camera(cameras, cam):
    for c in cameras:
        if c.get("cam") == cam:
            return c
    return None


def vin_effective_size(nid, nodes, cameras):
    node = nodes.get(nid)
    if not node:
        return None
    d = node["data"]
    # Explicit size wins: a VIN SUB channel is produced by a downscaler and does not
    # have to match the sensor size (e.g. 1600x1200 MAIN + 800x600 SUB2).
    size = parse_size(d.get("size"))
    if size:
        return size
    crop = d.get("crop")
    if crop:
        w, h = crop.get("w"), crop.get("h")
        if isinstance(w, int) and isinstance(h, int):
            return (w, h)
        return None
    pipe = nodes.get(d.get("pipe"), {}).get("data", {})
    cam = find_camera(cameras, pipe.get("cam"))
    if cam:
        w, h = cam.get("w"), cam.get("h")
        if isinstance(w, int) and isinstance(h, int):
            return (w, h)
    return None


def check_sizes(doc, nodes):
    cameras = resolved_cameras(doc)

    for nid, node in nodes.items():
        d = node["data"]
        k = node["kind"]
        if k == "vin_chn":
            pipe = nodes.get(d.get("pipe"), {}).get("data", {})
            cam = find_camera(cameras, pipe.get("cam"))
            # Explicit VIN channel size: a SUB channel comes from a downscaler, so it may be
            # smaller than the sensor.  It must still be positive/even and not upscale.
            size = parse_size(d.get("size"))
            if size:
                sw, sh = size
                if sw <= 0 or sh <= 0 or sw % 2 or sh % 2:
                    err("VIN %s size %dx%d must be positive and even" % (nid, sw, sh))
                if (cam and is_int(cam.get("w")) and is_int(cam.get("h"))
                        and (sw > cam["w"] or sh > cam["h"])):
                    err("VIN %s size %dx%d exceeds sensor output %dx%d"
                        % (nid, sw, sh, cam["w"], cam["h"]))
            crop = d.get("crop")
            if not crop:
                continue
            w, h = crop.get("w"), crop.get("h")
            if not (is_int(w) and is_int(h) and w > 0 and h > 0):
                err("VIN %s crop needs positive integer w/h" % nid)
                continue
            if w % 16 != 0:
                err("VIN %s crop width %d is not 16-aligned; AX650 ISP corrupts the "
                    "output (measured: 1944-wide crop)" % (nid, w))
            anchor = crop.get("anchor", "center")
            if anchor not in ("center", "topleft", "top-left", "custom"):
                warn("VIN %s crop anchor '%s' is not recognized (center|topleft|custom)" % (nid, anchor))
            if cam and is_int(cam.get("w")) and is_int(cam.get("h")):
                if w > cam["w"] or h > cam["h"]:
                    err("VIN %s crop %dx%d exceeds sensor output %dx%d"
                        % (nid, w, h, cam["w"], cam["h"]))
        elif k == "ivps_chn":
            size = parse_size(d.get("size"))
            if not size:
                err("IVPS %s needs a size like 1920x1080" % nid)
            elif size[0] % 16 != 0:
                warn("IVPS %s width %d is not 16-aligned; non-FBC stride needs 16, "
                     "FBC stride needs 256" % (nid, size[0]))
            if str(d.get("fbc", d.get("compress", ""))).lower() in ("1", "true", "yes", "lossy"):
                if size and size[0] % 16 != 0:
                    err("IVPS %s uses FBC but width %d is not 16-aligned" % (nid, size[0]))
        elif k == "venc":
            size = parse_size(d.get("size"))
            if not size:
                err("VENC %s needs a size like 1920x1080" % nid)
            elif size[0] % 16 != 0:
                warn("VENC %s width %d is not 16-aligned" % (nid, size[0]))
            crop = d.get("crop")
            if crop:
                w, h = crop.get("w"), crop.get("h")
                if is_int(w) and w % 16 != 0:
                    err("VENC %s crop width %d is not 16-aligned" % (nid, w))


def check_rgn_targets(nodes):
    for nid, node in nodes.items():
        if node["kind"] != "rgn":
            continue
        target = node["data"].get("target")
        tnode = nodes.get(target)
        if not tnode or tnode["kind"] not in ("ivps_chn", "ivps_grp"):
            err("rgn %s target %s is not IVPS (RGN can only attach to an IVPS filter)"
                % (nid, target))
            continue
        if tnode["kind"] == "ivps_chn":
            f = tnode["data"].get("filter")
            if not isinstance(f, list) or "VGP" not in [str(x).upper() for x in f]:
                warn("rgn %s targets %s but its filter is %s; OSD requires the "
                     "overlay stage (VGP, filter1) - see P-34"
                     % (nid, target, f if f is not None else "[SCL] default"))


def platform_constraint(name):
    """Return one platform-scoped constraint dict, or {} when the profile has none."""
    prof = LIM.get("_profile") or {}
    return (prof.get("constraints") or {}).get(name) or {}


def validate_links(doc, nodes, cameras):
    links = doc.get("links") or []
    if not links:
        err("links must not be empty: connections are the single source of truth")
        return

    incoming = {}
    outgoing = {}
    sw_names = set()
    for i, lk in enumerate(links):
        src, dst, mode = lk.get("from"), lk.get("to"), lk.get("mode")
        tag = "links[%d] %s->%s(%s)" % (i, src, dst, mode)

        if not src or not dst:
            err("%s is missing from/to" % tag)
            continue
        if mode not in ("link", "frame", "sendframe"):
            err("%s has an illegal mode; only link|frame|sendframe are allowed" % tag)
            continue

        if str(src).startswith("sw:"):
            sw_names.add(str(src))
        if str(dst).startswith("sw:"):
            sw_names.add(str(dst))

        src_kind = "sw" if str(src).startswith("sw:") else nodes.get(src, {}).get("kind")
        dst_kind = "sw" if str(dst).startswith("sw:") else nodes.get(dst, {}).get("kind")

        if src_kind is None:
            err("%s source node %s does not exist" % (tag, src))
            continue
        if dst_kind is None:
            err("%s destination node %s does not exist" % (tag, dst))
            continue

        allowed = ALLOWED_LINKS.get((src_kind, dst_kind))
        if allowed is None:
            err("%s unsupported connection: %s -> %s" % (tag, src_kind, dst_kind))
            continue
        if mode not in allowed:
            err("%s mode should be %s (%s -> %s)"
                % (tag, "/".join(sorted(allowed)), src_kind, dst_kind))
            continue

        incoming.setdefault(dst, []).append((src, mode))
        outgoing.setdefault(src, []).append((dst, mode))

        if mode == "link":
            check_link_geometry(src_kind, dst_kind, src, dst, nodes, cameras, tag)

    for dst, srcs in incoming.items():
        modes = {m for _, m in srcs}
        if "link" in modes and len(srcs) > 1:
            err("destination node %s has multiple link sources: %s "
                "(AX_SYS_Link allows only one upstream)"
                % (dst, ", ".join(s for s, _ in srcs)))
        if len(modes) > 1:
            err("destination node %s is driven in mixed mode (%s); a VENC cannot use "
                "both link and sendframe" % (dst, ", ".join(sorted(modes))))

    # VIN -> VENC direct: the precondition is platform-scoped (profile.constraints).
    # The rule below is generic; the compress mode / level / stride come from the
    # resolved platform profile, never from AX650 constants baked into this script.
    vv = platform_constraint("vin_to_venc_link")
    vv_supported = str(vv.get("supported", "unknown")).lower()
    vv_level = vv.get("level")
    vv_stride = vv.get("stride_align")
    for src, dsts in outgoing.items():
        snode = nodes.get(src)
        if not snode or snode["kind"] != "vin_chn":
            continue
        for dst, mode in dsts:
            if mode != "link" or nodes.get(dst, {}).get("kind") != "venc":
                continue
            chn = snode["data"].get("chn")
            fbc = str(snode["data"].get("fbc", snode["data"].get("compress", ""))).lower()
            if vv_supported == "unsupported":
                err("%s -> %s: VIN->VENC link is measured unsupported on %s"
                    % (src, dst, LIM.get("_platform") or doc.get("platform")))
                continue
            if vv_supported != "verified":
                warn("%s -> %s is a VIN->VENC link, but this platform's precondition is "
                     "UNVERIFIED; run it as a first-round experiment and keep a "
                     "frame+sendframe fallback (see references/link-matrix.md)"
                     % (src, dst))
                continue
            if chn != 0 or fbc not in ("1", "true", "yes", "lossy"):
                warn("%s -> %s is a VIN->VENC link, but only chn0 + FBC %s%s + "
                     "stride %s has been verified; otherwise use frame+sendframe "
                     "(see references/link-matrix.md)"
                     % (src, dst, vv.get("compress", "LOSSY"),
                        str(vv_level) if vv_level is not None else "",
                        str(vv_stride) if vv_stride is not None else "256"))

    check_sw(doc, nodes, incoming, outgoing, sw_names)
    check_closure(nodes, incoming, outgoing)


def check_link_geometry(src_kind, dst_kind, src, dst, nodes, cameras, tag):
    src_size = dst_size = None
    if src_kind == "vin_chn":
        src_size = vin_effective_size(src, nodes, cameras)
    elif src_kind == "ivps_chn":
        src_size = parse_size(nodes[src]["data"].get("size"))

    if dst_kind == "venc":
        dst_size = parse_size(nodes[dst]["data"].get("size"))
    elif dst_kind == "ivps_grp":
        dst_size = parse_size(nodes[dst]["data"].get("src_size"))

    if src_size and dst_size and src_size != dst_size:
        err("%s size mismatch: source %dx%d, destination %dx%d "
            "(link mode does not allow scaling)" % (tag, src_size[0], src_size[1],
                                                    dst_size[0], dst_size[1]))

    src_fps = nodes[src]["data"].get("fps")
    dst_fps = nodes[dst]["data"].get("fps")
    if is_int(src_fps) and is_int(dst_fps):
        if dst_fps > src_fps:
            err("%s destination frame rate %d is higher than source %d "
                "(link mode cannot increase the frame rate)" % (tag, dst_fps, src_fps))
        elif dst_fps != src_fps:
            warn("%s source/destination frame rates differ (%d/%d)"
                 % (tag, src_fps, dst_fps))


def sw_canvas(doc, sw_name, incoming, nodes, cameras):
    """Infer the canvas size for a software node.

    The card may name the node either `sw: pip` or `sw: {pip: ...}`; accept both.
    """
    sw_cfg = (doc.get("sw") or {}).get(sw_name)
    if sw_cfg is None and sw_name.startswith("sw:"):
        sw_cfg = (doc.get("sw") or {}).get(sw_name[3:])
    if isinstance(sw_cfg, dict):
        size = parse_size(sw_cfg.get("canvas") or sw_cfg.get("size"))
        if size:
            return size, "sw config"
    sizes = []
    for src, _ in incoming.get(sw_name, []):
        node = nodes.get(src)
        if not node:
            continue
        if node["kind"] == "vin_chn":
            sizes.append(vin_effective_size(src, nodes, cameras))
        elif node["kind"] == "ivps_chn":
            sizes.append(parse_size(node["data"].get("size")))
    sizes = [s for s in sizes if s]
    if sizes and all(s == sizes[0] for s in sizes):
        return sizes[0], "inferred from inputs"
    return None, None


def check_sw(doc, nodes, incoming, outgoing, sw_names):
    for sw in sorted(sw_names):
        ins = incoming.get(sw, [])
        outs = outgoing.get(sw, [])
        if not ins:
            err("%s has no input frame; a software node must consume at least one tap" % sw)
        if not outs:
            warn("%s has no downstream consumer; it is dead code" % sw)
        if not any(m == "frame" for _, m in ins):
            err("%s inputs must use mode=frame (user-space GetFrame)" % sw)

        canvas, how = sw_canvas(doc, sw, incoming, nodes, resolved_cameras(doc))
        for dst, mode in outs:
            if mode != "sendframe":
                continue
            if nodes.get(dst, {}).get("kind") != "venc":
                err("%s -> %s: sendframe is only valid into a VENC" % (sw, dst))
                continue
            venc_size = parse_size(nodes[dst]["data"].get("size"))
            if canvas and venc_size and canvas != venc_size:
                err("%s canvas %dx%d (%s) does not match VENC %s size %dx%d"
                    % (sw, canvas[0], canvas[1], how, dst, venc_size[0], venc_size[1]))
            if not canvas and len(ins) > 1:
                short = sw[3:] if sw.startswith("sw:") else sw
                warn("%s has %d inputs with different sizes and no sw.%s.canvas; "
                     "the composer must define the canvas explicitly"
                     % (sw, len(ins), short))


def check_closure(nodes, incoming, outgoing):
    for nid, node in nodes.items():
        k = node["kind"]
        if k in ("vin_chn", "ivps_chn"):
            if nid not in outgoing:
                warn("%s %s has no downstream consumer" % (k, nid))
        elif k in ("ivps_grp", "skel", "ives"):
            if nid not in incoming:
                warn("%s %s has no upstream source" % (k, nid))
        elif k == "venc":
            if nid not in incoming:
                warn("VENC %s has no upstream link/sendframe; confirm whether it should "
                     "be disabled" % nid)


def validate_scenarios(doc):
    scenarios = doc.get("scenarios")
    if not isinstance(scenarios, list) or not scenarios:
        err("scenarios must be a non-empty list for the simplified requirement card")
        return
    if not doc.get("goal"):
        err("simplified card needs a non-empty goal (the link rules in words)")

    for i, s in enumerate(scenarios):
        tag = "scenarios[%d]" % i
        if not isinstance(s, dict):
            err("%s must be a mapping" % tag)
            continue
        cams = s.get("cameras")
        if not is_int(cams) or cams <= 0:
            err("%s cameras must be a positive integer" % tag)
        elif cams > LIM["app_max_camera_num"]:
            err("%s cameras=%d exceeds APP_MAX_CAMERA_NUM=%d"
                % (tag, cams, LIM["app_max_camera_num"]))
        fps = s.get("fps")
        if not is_int(fps) or fps <= 0:
            err("%s fps must be a positive integer" % tag)
        if "stitch" not in s:
            warn("%s has no stitch description" % tag)
        outs = s.get("outputs")
        if not outs:
            warn("%s has no outputs description" % tag)
        elif isinstance(outs, list) and len(outs) > LIM["ax_rtsp_max_chn_num"]:
            err("%s has %d outputs; RTSP_MAX_CHN_NUM=%d"
                % (tag, len(outs), LIM["ax_rtsp_max_chn_num"]))


def known_sensor_models():
    """Models that have a driver .so or a cfg_<sensor>_*.ini in this tree."""
    proj = find_proj_root()
    if not proj:
        return set()
    models = set()
    repo = find_repo_root(proj)
    if repo:
        for p in glob.glob(os.path.join(repo, "msp", "out", "lib", "libsns_*.so")):
            models.add(os.path.basename(p)[len("libsns_"):-len(".so")])
    for p in glob.glob(os.path.join(proj, "data", "ini", "cfg_*.ini")):
        b = os.path.basename(p)[len("cfg_"):]
        models.add(b.split("_")[0])
    models.discard("dummy")
    models.discard("dummy_bittrue")
    return models


def has_placeholder(value):
    """A template placeholder such as <sensor_model> or <scene>."""
    return isinstance(value, str) and ("<" in value or ">" in value)


def validate_intent(doc):
    """Validate the intent card (features/outputs/constraints).

    This card is intentionally not a topology: the Agent expands it into
    vin/ivps/venc/links before compile_plan.py.  Here we only check that the
    intent is unambiguous and that recipe ids exist.
    """
    if not doc.get("goal"):
        err("intent card needs a non-empty goal")
    scene = doc.get("scene")
    if has_placeholder(scene):
        err("scene %r still contains <...>; replace it with a real name "
            "(for example pow_test)" % scene)

    features = doc.get("features") or []
    if not isinstance(features, list):
        err("features must be a list")
        features = []
    seen_ids = set()
    for i, f in enumerate(features):
        tag = "features[%d]" % i
        if not isinstance(f, dict):
            err("%s must be a mapping" % tag)
            continue
        fid = f.get("id")
        if not fid:
            err("%s needs an id" % tag)
        elif fid in seen_ids:
            err("%s duplicate feature id %r" % (tag, fid))
        else:
            seen_ids.add(fid)
        recipe = f.get("recipe")
        if not recipe:
            err("%s needs a recipe (see recipes/index.md)" % tag)
        elif recipe not in KNOWN_RECIPES:
            err("%s recipe %r is unknown (known: %s)"
                % (tag, recipe, ", ".join(sorted(KNOWN_RECIPES))))
        if "params" in f and not isinstance(f.get("params"), dict):
            warn("%s params should be a mapping" % tag)

    outputs = doc.get("outputs") or []
    if not outputs:
        warn("intent card has no outputs")
    if not isinstance(outputs, list):
        err("outputs must be a list")
        outputs = []
    for i, o in enumerate(outputs):
        tag = "outputs[%d]" % i
        if not isinstance(o, dict):
            err("%s must be a mapping" % tag)
            continue
        kind = o.get("kind")
        if kind not in ("rtsp", "uvc", "file", "vo"):
            err("%s kind %r must be rtsp|uvc|file|vo" % (tag, kind))
        if not o.get("source"):
            warn("%s has no source; name a feature id or an expanded VENC node" % tag)

    cons = doc.get("constraints") or {}
    if not isinstance(cons, dict):
        err("constraints must be a mapping")
    else:
        fps = cons.get("fps")
        if fps is not None and (not is_int(fps) or fps <= 0):
            err("constraints.fps must be a positive integer")
        if "board_verify" in cons and not isinstance(cons["board_verify"], bool):
            warn("constraints.board_verify should be true/false")

    cameras = (doc.get("sensors") or {}).get("cameras") or []
    if not cameras:
        err("intent card needs sensors.cameras")
    known_models = known_sensor_models()
    for i, c in enumerate(cameras):
        if not isinstance(c, dict):
            err("sensors.cameras[%d] must be a mapping" % i)
            continue
        model = c.get("model")
        if has_placeholder(model):
            err("sensors.cameras[%d].model is still a placeholder; use a real "
                "model such as og02c10/os08a20/imx678" % i)
        elif known_models and model not in known_models:
            warn("sensors.cameras[%d].model %r is not in the current driver/ini list; "
                 "sensor-adapt may fail (known: %s)"
                 % (i, model, ", ".join(sorted(known_models))))
        if not is_int(c.get("count")) or c.get("count") <= 0:
            err("sensors.cameras[%d].count must be a positive integer" % i)



# Known board assets (references/platform-constraints.<chip>.md PC-40 / PC-90).
# Keep this list in sync with the board rootfs; an unknown model size is only a WARN
# because a new asset may simply not be listed yet.
KNOWN_SKEL_MODEL_SIZES = {"1024x576", "512x288"}


def validate_platform_constraints(doc):
    """Constraints from references/platform-constraints.<chip>.md that can be checked statically.

    Each check points at a PC id so the card author can read the evidence on the spot.
    """
    # PC-01: one dev cannot duplicate its full image into several pipes (AX650 multi-pipe
    # is an ROI multiplex; measured errors 0x8011010a / 0x80110114).
    pipes = (doc.get("vin") or {}).get("pipes") or []
    per_cam = {}
    multi_pipe_cams = set()
    for p in pipes:
        cam = p.get("cam")
        if cam is None:
            continue
        if cam in per_cam:
            multi_pipe_cams.add(cam)
        per_cam[cam] = p.get("id") or p.get("pipe")
    for cam in sorted(multi_pipe_cams, key=str):
        err("PC-01: cam %s defines more than one VIN pipe; AX650 dev multi-pipe is an ROI "
            "multiplex, not a full-frame copy (0x8011010a / 0x80110114). Use one pipe with "
            "MAIN/SUB1/SUB2 and put the frame-rate difference on IVPS channels "
            "(see references/platform-constraints.<chip>.md PC-01/PC-06)" % cam)

    # PC-50: IVES motion-detection window must be 32-aligned (640x360 -> 0x8013010a).
    for s in ((doc.get("ai") or {}).get("ives") or []):
        size = parse_size(s.get("size"))
        if not size:
            err("PC-50: ives %s needs a size like 640x352" % s.get("id"))
            continue
        if size[0] % 32 != 0 or size[1] % 32 != 0:
            err("PC-50: ives %s size %dx%d is not 32-aligned; AX_IVES_MD_CreateChn returns "
                "0x8013010a (use e.g. 640x352)"
                % (s.get("id"), size[0], size[1]))

    # PC-40: the SKEL model directory must exist on the board; the common rootfs ships
    # 1024x576 and 512x288 only (640x360 -> AX_SKEL_Init 0x8014010a).
    for s in ((doc.get("ai") or {}).get("skel") or []):
        model = str(s.get("model") or "")
        m = re.search(r"skelModels/(\d+)x(\d+)", model)
        if model and not m:
            warn("PC-40: skel %s model path %r has no <W>x<H> segment; confirm it exists on "
                 "the board" % (s.get("id"), model))
        elif m:
            tag = "%sx%s" % (m.group(1), m.group(2))
            if tag not in KNOWN_SKEL_MODEL_SIZES:
                warn("PC-40: skel %s model size %s is not in the known board asset list %s; "
                     "AX_SKEL_Init returns 0x8014010a when the directory is missing"
                     % (s.get("id"), tag, sorted(KNOWN_SKEL_MODEL_SIZES)))


def _iter_codecs(obj, path=""):
    """Yield (codec value, yaml path) for keys that name an encoder format."""
    if isinstance(obj, dict):
        for k, v in obj.items():
            p = "%s.%s" % (path, k) if path else str(k)
            if str(k).lower() in ("codec", "encoder", "encoder_type", "nencodertype"):
                yield str(v), p
            else:
                yield from _iter_codecs(v, p)
    elif isinstance(obj, list):
        for i, x in enumerate(obj):
            yield from _iter_codecs(x, "%s[%d]" % (path, i))


def _is_h265(value):
    t = str(value).strip().lower().replace(".", "").replace("-", "").replace("_", "")
    return t in ("h265", "hevc", "265")


def validate_platform_capabilities(doc):
    """Reject card features the resolved platform cannot provide.

    Only runs when a profile was resolved; AX615/AX650 keep their historical
    behavior, AX637 loses SKEL/IVES/Stereo/SerDes and H.265.
    """
    caps = LIM.get("_caps") or {}
    if not caps:
        return
    plat = LIM.get("_platform") or doc.get("platform")
    ai = doc.get("ai") or {}
    if ai.get("skel") and not caps.get("skel", True):
        err("%s: ai.skel is not supported (no SKEL library; see "
            "references/platform-constraints.ax637.md)" % plat)
    if ai.get("ives") and not caps.get("ives", True):
        err("%s: ai.ives is not supported (no IVES library; see "
            "references/platform-constraints.ax637.md)" % plat)

    recipes = [str((f or {}).get("recipe", ""))
               for f in (doc.get("features") or []) if isinstance(f, dict)]
    if "skel_infer" in recipes and not caps.get("skel", True):
        err("%s: recipe skel_infer is not supported (no SKEL library)" % plat)
    if "avs_stitch" in recipes and not caps.get("stereo", True):
        err("%s: recipe avs_stitch is not supported (no stereo/AVS)" % plat)

    if not caps.get("venc_h265", True):
        for value, where in _iter_codecs(doc):
            if _is_h265(value):
                err("%s: VENC does not accept H.265; use h264/jpeg (at %s)"
                    % (plat, where))


def validate_vin_count(doc):
    max_vin = LIM.get("media_vin_chn_num")
    if not max_vin:
        return
    n = len((doc.get("vin") or {}).get("channels") or [])
    if n > max_vin:
        err("%d VIN channels exceed the platform limit %d" % (n, max_vin))


def _find_project_root():
    d = os.getcwd()
    while d and d != "/":
        if (os.path.isdir(os.path.join(d, "data", "ini"))
                and os.path.isdir(os.path.join(d, "src", "media_front_ppl"))):
            return d
        d = os.path.dirname(d)
    return None


def _verified_rate_for(root, sensor_hint, fps):
    """First verified (sdrDataRate, sdrSettingIndex, ini) with the same sensor/fps."""
    if not root:
        return None
    for path in sorted(glob.glob(os.path.join(root, "data", "ini", "*.ini"))):
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        if sensor_hint and sensor_hint not in text:
            continue
        m = re.search(r"(?m)^\s*sync_fps\s*=\s*(\d+)", text)
        if not m or int(m.group(1)) != fps:
            continue
        r = re.search(r"(?m)^\s*sdrDataRate\s*=\s*(\d+)", text)
        i = re.search(r"(?m)^\s*sdrSettingIndex\s*=\s*(\d+)", text)
        if r:
            return (int(r.group(1)), int(i.group(1)) if i else None,
                    os.path.basename(path))
    return None


def validate_frame_rate_matrix(doc):
    """PC-127: fps, sdrSettingIndex and sdrDataRate form one indivisible triple.

    Measured on OG02C10 (2026-11-22): sync_fps=60 with the 30fps data rate (1499
    instead of 799) opens the sensor but VIN produces 0-1 frames and stops; the
    same card with index=10/rate=799 streams 60fps immediately.
    """
    sensors = doc.get("sensors") or {}
    ov = sensors.get("overrides") or {}
    fps = ov.get("sync_fps")
    if not (is_int(fps) and fps > 0):
        fps = 0
        for chn in (doc.get("vin") or {}).get("channels") or []:
            if is_int(chn.get("fps")) and chn["fps"] > 0:
                fps = chn["fps"]
                break
    if fps < 60:
        return

    cams = ((sensors.get("resolved") or {}).get("cameras") or [])
    lib = ""
    for c in cams:
        if c.get("lib"):
            lib = c["lib"]
            break
    if not lib:
        # Fall back to the sensor model so the verified reference is the matching
        # sensor (AX637: imx273 60fps -> cfg_imx273_8lan_path.ini, not another board).
        for cam in (sensors.get("cameras") or []):
            if cam.get("model"):
                lib = str(cam["model"])
                break
    root = _find_project_root()
    verified = _verified_rate_for(root, lib, fps)

    missing = []
    for i, c in enumerate(cams):
        if not is_int(c.get("sdr_data_rate")):
            missing.append("cam%s sdr_data_rate" % c.get("cam", i))
        if not is_int(c.get("setting_index")):
            missing.append("cam%s setting_index" % c.get("cam", i))
    if missing:
        hint = ""
        if verified:
            hint = (" (verified: sdrDataRate=%d settingIndex=%s in %s)"
                    % (verified[0], verified[1], verified[2]))
        err("PC-127: %d fps needs an explicit sdr_data_rate AND setting_index per "
            "camera — the frame rate alone does not select the register set; "
            "missing: %s%s" % (fps, ", ".join(missing[:6]), hint))

    if verified:
        want_rate, want_idx, ini = verified
        for c in cams:
            rate = c.get("sdr_data_rate")
            if is_int(rate) and rate != want_rate:
                warn("PC-127: cam%s sdr_data_rate=%d differs from the verified "
                     "%d fps value %d (%s); a mismatched MIPI rate gives 0-1 frames"
                     % (c.get("cam", "?"), rate, fps, want_rate, ini))
            idx = c.get("setting_index")
            if is_int(idx) and want_idx is not None and idx != want_idx:
                warn("PC-127: cam%s setting_index=%d differs from the verified %d fps "
                     "value %d (%s)"
                     % (c.get("cam", "?"), idx, fps, want_idx, ini))


def validate_misc(doc, nodes):
    ppl_type = doc.get("ppl_type", "video")
    if ppl_type not in ("video", "imu_only"):
        err("illegal ppl_type: %s (video | imu_only)" % ppl_type)

    platform = doc.get("platform")
    proj = find_proj_root()
    if proj and platform:
        repo = find_repo_root(proj)
        if repo and not platform_key_exists(repo, platform):
            prof = find_platform_profile(proj, platform)
            if prof:
                warn("platform '%s' belongs to the %s profile but is not a build key "
                     "in this SDK tree; build/validate it in the %s SDK root"
                     % (platform, prof.get("platform"),
                        prof.get("display_name") or prof.get("platform")))
            else:
                err("platform '%s' not found in build/projects/*.mak or "
                    "build/platforms/*/%s/config.mk" % (platform, platform))

    if ppl_type == "imu_only":
        if any(n["kind"] in ("venc", "ivps_chn") for n in nodes.values()):
            warn("ppl_type=imu_only but video nodes are defined")

    if doc.get("rgn") and not (doc.get("ivps") or {}).get("channels"):
        warn("rgn is defined but there is no IVPS channel: RGN can only attach to IVPS")

    for s in ((doc.get("output") or {}).get("rtsp") or {}).get("streams") or []:
        if nodes.get(s.get("venc"), {}).get("kind") != "venc":
            err("rtsp %s references a nonexistent VENC %s" % (s.get("id"), s.get("venc")))

    sensors = doc.get("sensors") or {}
    total_cam = sensor_count(doc)
    n_pipe = len((doc.get("vin") or {}).get("pipes") or [])
    if n_pipe and total_cam and n_pipe != total_cam:
        warn("sensors total %d paths, but vin.pipes defines %d pipes" % (total_cam, n_pipe))
    if total_cam > LIM["app_max_camera_num"]:
        err("sensor count %d exceeds APP_MAX_CAMERA_NUM=%d"
            % (total_cam, LIM["app_max_camera_num"]))

    resolved = sensors.get("resolved") or {}
    rcams = resolved.get("cameras") or []
    if not rcams:
        warn("sensors.resolved is empty: run sensor-adapt first")
    else:
        if total_cam and len(rcams) != total_cam:
            warn("sensors.resolved has %d cameras, but sensors.cameras totals %d"
                 % (len(rcams), total_cam))
        seen_dev, seen_pipe = {}, {}
        for c in rcams:
            cam = c.get("cam")
            for key, table in (("dev", seen_dev), ("pipe", seen_pipe)):
                v = c.get(key)
                if v is not None:
                    if v in table:
                        err("sensors.resolved %s=%s is used by cam %s and cam %s"
                            % (key, v, table[v], cam))
                    table[v] = cam
            for key in ("cam", "dev", "pipe", "w", "h", "fps"):
                if c.get(key) is None:
                    warn("sensors.resolved cam %s is missing '%s'" % (cam, key))

    validate_platform_capabilities(doc)
    validate_vin_count(doc)


def main():
    if len(sys.argv) < 2:
        sys.stderr.write("Usage: validate_input.py <yaml> [--quiet]\n")
        return 2
    path = sys.argv[1]
    quiet = "--quiet" in sys.argv[2:]

    if not os.path.isfile(path):
        sys.stderr.write("ERROR: file does not exist: %s\n" % path)
        return 2

    with open(path, "r", encoding="utf-8") as f:
        doc = yaml.safe_load(f) or {}

    if not isinstance(doc, dict):
        sys.stderr.write("ERROR: the top level must be a mapping\n")
        return 1

    if "sensor" in doc and "sensors" not in doc:
        doc["sensors"] = doc.pop("sensor")

    # Per-card platform limits: AX637 (4 cams / 6 VIN / 8 VENC, no H.265) must not
    # inherit the AX650 project.json ceilings.
    global LIM
    LIM = load_limits(doc.get("platform"))

    for k in doc:
        if k not in TOP_KEYS:
            err("unknown top-level key: %s (allowed: %s)"
                % (k, ", ".join(sorted(TOP_KEYS))))

    if not doc.get("scene"):
        err("missing scene")
    if not doc.get("platform"):
        err("missing platform")

    cameras = resolved_cameras(doc)

    simplified = bool(doc.get("scenarios")) and not (doc.get("vin") or doc.get("links"))
    intent = (bool(doc.get("features"))
              and not (doc.get("vin") or doc.get("links") or doc.get("scenarios")))
    if intent:
        nodes = {}
        validate_intent(doc)
        validate_misc(doc, nodes)
    elif simplified:
        nodes = {}
        validate_scenarios(doc)
        validate_misc(doc, nodes)
        validate_platform_constraints(doc)
    else:
        if doc.get("scenarios") and (doc.get("vin") or doc.get("links")):
            warn("both scenarios and explicit vin/links are present; the explicit "
                 "topology wins and scenarios are only checked for consistency")
        nodes = collect_nodes(doc)
        validate_links(doc, nodes, cameras)
        validate_misc(doc, nodes)
        validate_platform_constraints(doc)
        validate_frame_rate_matrix(doc)

    if not quiet:
        print("== Scene: %s (%s) ==" % (doc.get("scene", "?"), doc.get("platform", "?")))
        if intent:
            print("   intent card: %d features, %d outputs "
                  "(expand to vin/links before compile_plan.py)"
                  % (len(doc.get("features") or []), len(doc.get("outputs") or [])))
        elif simplified:
            print("   simplified card: %d scenarios (run compile_plan.py after the "
                  "Agent expands the topology)" % len(doc.get("scenarios") or []))
        else:
            print("   %d nodes, %d links" % (len(nodes), len(doc.get("links") or [])))
    cons = doc.get("constraints") or {}
    if not quiet and isinstance(cons, dict) and cons.get("board_verify") is True:
        print("[NOTE]  constraints.board_verify=true: 上板属于需求，"
              "请确认已在需求阶段拿到用户提供的可用板子 IP")

    for w in warnings:
        print("[WARN]  " + w)
    for e in errors:
        print("[ERROR] " + e)
    if not errors:
        print("[OK] validation passed%s" % (" (with warnings)" if warnings else ""))
        return 0
    print("[FAIL] %d errors" % len(errors))
    return 1


if __name__ == "__main__":
    sys.exit(main())
