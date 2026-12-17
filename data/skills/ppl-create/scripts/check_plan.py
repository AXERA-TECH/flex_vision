#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Conformance gate: plan vs scene code vs ini vs Makefile.

This is the replacement for the old "grep for a few symbols" gate.  It cannot
parse C fully; it distinguishes:
  [FAIL] a definite conflict (missing ini, unknown ini key, wrong value,
         read-only fingerprint mismatch, missing fixed file)
  [WARN] something that needs a human/Agent look (dynamic code the regex
         cannot resolve, a not-yet-created hal_add file, an unpruned module)

Usage:
    python3 check_plan.py --plan out/<scene>/plan.json
    python3 check_plan.py --plan out/<scene>/plan.json --strict
    python3 check_plan.py --scene <scene>          # look for out/<scene>/plan.json

Exit codes: 0 = no FAIL; 1 = FAIL; 2 = usage/environment.
"""

import os
import re
import sys
import json
import glob
import fnmatch

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
_SKILLS_DIR = os.path.dirname(os.path.dirname(SCRIPT_DIR))
SKILL_TMP_ROOT = os.environ.get("PPL_TMP_ROOT") or os.path.join(_SKILLS_DIR, "tmp", "ppl-create")
sys.path.insert(0, SCRIPT_DIR)
import validate_input as vi  # noqa: E402
import apply_params as ap     # noqa: E402

FAIL = 0
WARN = 0


def ok(msg):
    print("  [ OK ] " + msg)


def bad(msg):
    global FAIL
    print("  [FAIL] " + msg)
    FAIL += 1


def warn(msg):
    global WARN
    print("  [WARN] " + msg)
    WARN += 1


def read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def scene_text(scene_dir):
    parts = []
    for pat in ("*.c", "*.h"):
        for p in glob.glob(os.path.join(scene_dir, pat)):
            parts.append(read(p))
    return "\n".join(parts)


def ini_keys(path):
    lines, sections = ap.read_ini(path)
    table = {}
    for sec, items in sections.items():
        for _, key, m in items:
            table[(sec, key)] = m.group(4).strip()
    return table, lines, sections


def check_skeleton(scene_dir):
    print("== 1. Scene skeleton ==")
    for f in ("media_cfg", "media_flow", "media_thread_base", "media_imu",
              "media_cmd", "media_tsync", "media_stereo"):
        for ext in (".c", ".h"):
            p = os.path.join(scene_dir, f + ext)
            if os.path.isfile(p):
                ok("%s%s" % (f, ext))
            else:
                bad("missing %s%s (PPL_SCENARIO selects this fixed name)" % (f, ext))


def check_makefile(proj, scene_dir):
    print("== 2. Build files (read-only) ==")
    mk = os.path.join(proj, "Makefile.dynamic")
    text = read(mk)
    if "media_$(PPL_SCENARIO)/media_cfg.c" not in text:
        bad("Makefile.dynamic does not select the 7 fixed files by PPL_SCENARIO")
    else:
        ok("7 fixed files selected by PPL_SCENARIO")

    # The build files stay read-only for scenes (I-23).  The one sanctioned
    # exception is sdk_hal_add_*.c: Makefile.dynamic collects it with a wildcard,
    # so a scene-local HAL wrapper is compiled without editing the build files.
    if "media_$(PPL_SCENARIO)/sdk_hal_add_*.c" not in text:
        warn("Makefile.dynamic has no sdk_hal_add_*.c wildcard; scene-local HAL "
             "supplements will not be compiled")
    else:
        ok("scene-local HAL supplements collected by the sdk_hal_add_*.c wildcard")

    fixed = ("media_cfg.c", "media_flow.c", "media_thread_base.c",
             "media_imu.c", "media_cmd.c", "media_tsync.c", "media_stereo.c")
    scene_c = sorted(os.path.basename(p) for p in glob.glob(os.path.join(scene_dir, "*.c")))
    extra = [b for b in scene_c if b not in fixed]
    for b in extra:
        if fnmatch.fnmatch(b, "sdk_hal_add_*.c"):
            ok("scene-local HAL supplement: %s" % b)
        else:
            bad("extra source in the scene dir: %s (only sdk_hal_add_*.c may be added; "
                "put other code into the 7 fixed files)" % b)
    if not extra:
        ok("no extra scene sources")

    # OBJS is flattened by notdir, so a scene file must not reuse an sdk_hal/common
    # basename: the object file would silently overwrite the other one.
    ro_basenames = set()
    for p in (glob.glob(os.path.join(proj, "src/sdk_hal", "*.c")) +
              glob.glob(os.path.join(proj, "src/sdk_hal", "common_sdk_hal", "*.c")) +
              glob.glob(os.path.join(proj, "src/sdk_hal", "common_sdk_hal", "*", "*.c")) +
              glob.glob(os.path.join(proj, "src/common", "*.c"))):
        ro_basenames.add(os.path.basename(p))
    for b in scene_c:
        if b in ro_basenames:
            bad("scene source %s reuses a read-only layer basename; OBJS is flattened "
                "by notdir and the object would be overwritten" % b)


def check_fingerprint(proj):
    print("== 3. Fact fingerprint ==")
    pj = os.path.join(os.path.dirname(SCRIPT_DIR), "references", "project.json")
    if not os.path.isfile(pj):
        warn("missing references/project.json; run scripts/factgen.sh")
        return
    try:
        with open(pj, "r", encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        warn("references/project.json is unreadable")
        return
    root = data.get("project_root")
    # Newer factgen writes absolute paths; older snapshots store a path relative to the
    # skill directory. Resolve relative values against the skill dir, not the CWD.
    skill_dir = os.path.dirname(os.path.dirname(pj))
    root_abs = root
    if root and not os.path.isabs(root):
        root_abs = os.path.normpath(os.path.join(skill_dir, root))
    if root and os.path.abspath(root_abs) != os.path.abspath(proj):
        bad("fact fingerprint is for %s, but the current project is %s; "
            "regenerate with scripts/factgen.sh" % (root, proj))
    else:
        ok("project root matches")
    rev = data.get("git_rev", "")
    cur = ""
    try:
        import subprocess
        cur = subprocess.check_output(["git", "-C", proj, "rev-parse", "HEAD"],
                                      stderr=subprocess.DEVNULL, text=True).strip()
    except Exception:
        pass
    if rev and cur and rev != cur:
        warn("facts were generated at %s, current HEAD is %s; re-read facts if the "
             "baseline moved" % (rev[:12], cur[:12]))


def check_ini(proj, plan):
    print("== 4. INI conformance ==")
    ini_plan = plan.get("ini_plan") or {}
    rel = ini_plan.get("new_file")
    if not rel:
        bad("plan has no ini_plan.new_file")
        return
    path = os.path.join(proj, rel)
    if not os.path.isfile(path):
        bad("planned ini does not exist: %s" % rel)
        return
    ok("ini exists: %s" % rel)

    # 4.1 The new file must not be one of the existing (read-only) inis.
    # AX615/AX637 keep baselines under data/ini/<platform>/, so discover them recursively.
    existing = set()
    for p in glob.glob(os.path.join(proj, "data", "ini", "**", "*.ini"), recursive=True):
        if os.path.abspath(p) != os.path.abspath(path):
            existing.add(os.path.abspath(p))
    if os.path.abspath(path) in existing:
        bad("new ini overwrites an existing baseline ini; create a new file instead")

    # 4.2 Planned changed keys must carry the planned value.
    table, _, _ = ini_keys(path)
    for c in ini_plan.get("changed_keys") or []:
        sec, key, want = c.get("section"), c.get("key"), str(c.get("new"))
        got = table.get((sec, key))
        if got is None:
            bad("ini is missing planned key [%s] %s" % (sec, key))
        elif got != want:
            bad("ini [%s] %s=%r, plan wants %r" % (sec, key, got, want))
        else:
            ok("ini [%s] %s=%s" % (sec, key, got))

    # 4.3 No key that the parser does not already know.  The union of the
    # baseline inis is the authoritative key set for this tree.
    known = set()
    for p in existing:
        t, _, _ = ini_keys(p)
        known.update(t)
    for sec, key in table:
        if (sec, key) not in known:
            bad("ini key [%s] %s is not present in any baseline ini; the parser "
                "will silently ignore it" % (sec, key))


def check_code(proj, scene, scene_dir, plan, strict):
    print("== 5. Code conformance ==")
    text = scene_text(scene_dir)
    if not text:
        bad("scene directory has no .c/.h files")
        return

    # 5.1 VENC count.  Only trust a literal assigned to the VENC args pointer;
    # `u32ChnCnt` also exists on SKEL/IVES/audio args, so a global regex is a
    # false-positive trap.  Dynamic expressions are reported as WARN.
    want_venc = len((plan.get("resources") or {}).get("venc_channels") or [])
    counts = []
    # Scope the search to media_cfg_venc_init: `pArgs->u32ChnCnt = 0` also exists in
    # the disabled SKEL path, and a global regex would read it as the VENC count.
    vm = re.search(r'media_cfg_venc_init\s*\([^)]*\)\s*\{(.*?)\n\}', text, re.S)
    vtext = vm.group(1) if vm else text
    for pat in (r"pArgs->u32ChnCnt\s*=\s*(\d+)\s*;",
                r"pVencArgs->u32ChnCnt\s*=\s*(\d+)\s*;",
                r"pstVencArgs->u32ChnCnt\s*=\s*(\d+)\s*;"):
        counts.extend(int(x) for x in re.findall(pat, vtext))
    if counts:
        got = max(counts)
        if got != want_venc:
            bad("VENC args u32ChnCnt literal=%d in the scene, plan has %d channels"
                % (got, want_venc))
        else:
            ok("VENC count matches (%d)" % got)
    elif want_venc:
        warn("VENC count is computed dynamically; cannot statically confirm %d "
             "(check `status` after boot)" % want_venc)

    # 5.2 IVPS roles.
    roles = set()
    for n in plan.get("nodes") or []:
        if n.get("kind") == "ivps_chn" and n.get("role"):
            roles.add(str(n["role"]).upper())
    for role in sorted(roles):
        if role == "UNKNOWN":
            continue
        if ("MEIDA_IVPS_CHN_FUNC_%s" % role) in text:
            ok("IVPS role %s present" % role)
        else:
            warn("plan uses IVPS role %s but the scene has no MEIDA_IVPS_CHN_FUNC_%s "
                 "(dynamic mapping?)" % (role, role))

    # 5.3 Binding APIs.
    for l in plan.get("links") or []:
        mode = l.get("mode")
        if mode == "link":
            s = ("AX_ID_VIN" in text or "AX_ID_IVPS" in text)
            d = ("AX_ID_IVPS" in text or "AX_ID_VENC" in text or "AX_ID_VO" in text)
            if not (s and d):
                warn("link %s->%s: AX_ID_* link entries not found in the scene"
                     % (l.get("from"), l.get("to")))
        elif mode == "frame":
            if "sdk_hal_ivps_getFrame" not in text and "sdk_hal_sensor_get_yuv_frame" not in text:
                warn("frame tap %s->%s: no GetFrame call found" % (l.get("from"), l.get("to")))
        elif mode == "sendframe":
            if "sdk_hal_venc_sendFrame" not in text:
                bad("sendframe link %s->%s but the scene never calls sdk_hal_venc_sendFrame"
                    % (l.get("from"), l.get("to")))

    # 5.4 hal_add files.
    for step in plan.get("code_delta") or []:
        f = step.get("file") or ""
        if f.startswith("hal_add_"):
            if os.path.isfile(os.path.join(scene_dir, f)):
                ok("hal_add file exists: %s" % f)
            elif strict:
                bad("planned hal_add file missing: %s" % f)
            else:
                warn("planned hal_add file not created yet: %s" % f)

    # 5.5 Unused baseline modules (the pruning rule cannot be enforced by
    # dead-function counting because baseline functions call each other).
    want = " ".join(n.get("kind", "") for n in plan.get("nodes") or [])
    for mod, inc in (("skel", "sdk_hal_skel.h"), ("ives", "sdk_hal_ives.h"),
                     ("stereo", "sdk_hal_stereo.h")):
        if mod not in want and inc in text:
            warn("plan has no %s path, but the scene still includes %s; prune the "
                 "baseline feature to reduce customer learning cost" % (mod, inc))
    stereo_c = os.path.join(scene_dir, "media_stereo.c")
    if "stereo" not in want and os.path.isfile(stereo_c):
        if sum(1 for _ in open(stereo_c, encoding="utf-8", errors="replace")) > 100:
            warn("media_stereo.c is still a full implementation; reduce it to a stub "
                 "if the scene has no stereo path")


def code_lines(path):
    """Yield (line_number, text) for code lines, skipping C comments."""
    out = []
    in_block = False
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for ln, line in enumerate(f, 1):
                s = line.strip()
                if in_block:
                    if "*/" in s:
                        in_block = False
                    continue
                if s.startswith("/*"):
                    if "*/" not in s:
                        in_block = True
                    continue
                if s.startswith("//") or s.startswith("*"):
                    continue
                out.append((ln, line))
    except OSError:
        pass
    return out


# Symbols that may only appear while that module is part of the plan.  A scene
# that deletes a module from its data flow must also delete every residual
# dependency on the module's configuration fields (invariant I-22).
MODULE_SYMBOLS = {
    "ivps":   [r"pIvpsChnCfg", r"u32IvpsChnCnt", r"sdk_hal_ivps_"],
    "ives":   [r"pstIvesMdArgs", r"u32IvesMdChnCnt", r"sdk_hal_ives_", r"media_ives_"],
    "grid":   [r"pstGridDispCfg", r"sdk_hal_multigridedisp_", r"media_griddisp_"],
    "jpeg":   [r"pstJpegManual", r"media_jpeg_"],
    "skel":   [r"pstSkelArgs", r"u32SkelChnCnt", r"sdk_hal_skel_", r"media_skel_"],
    "audio":  [r"pstAudioAiArgs", r"pstAudioAoArgs", r"sdk_hal_audio_", r"media_audio_"],
    "rgn":    [r"pstRgnArgs", r"u32RgnHandleCnt", r"sdk_hal_rgn_", r"media_rgn_"],
    "nt":     [r"pstNtCfg", r"com_nt_"],
    "uvc":    [r"pstUvcChnCfg", r"u32UvcChnCnt", r"com_uvc_", r"com_uvcg_"],
    "stereo": [r"media_stereo_", r"sdk_hal_stereo_", r"pstStereoCfg"],
}

# Pointer fields owned by each pruned module. A `PTR->` dereference with no NULL guard on
# the same/previous lines is a real crash (this is what produced the grid_native SIGSEGV);
# a bare symbol occurrence is only cleanup debt.
MODULE_POINTERS = {
    "skel":   ["pstSkelArgs"],
    "ives":   ["pstIvesMdArgs"],
    "jpeg":   ["pstJpegManual"],
    "audio":  ["pstAudioAiArgs", "pstAudioAoArgs"],
    "rgn":    ["pstRgnArgs"],
    "nt":     ["pstNtCfg"],
    "uvc":    ["pstUvcChnCfg"],
    "stereo": ["pstStereoCfg"],
}


def _deref_is_guarded(raw_lines, idx, ptr):
    """Heuristic: is the `ptr->` on raw_lines[idx] protected by a NULL check?

    The scan runs backwards to the start of the enclosing function (a `}` in column 0),
    which covers the common baseline patterns:
      - `if (!ptr) {...}` right after malloc, then used for the rest of the function
      - `if (ptr && ptr->x)` inline
      - `if (ptr) { ... ptr->x ... }`
    A dereference with no such check anywhere in the function is reported as unguarded.
    """
    line = raw_lines[idx]
    if line.count(ptr) >= 2 and ("&&" in line or "||" in line or "?" in line):
        return True

    # Multi-line condition: walk up joining lines until the enclosing `if (` is found.
    buf = []
    for k in range(idx - 1, max(-1, idx - 11), -1):
        s = raw_lines[k].strip()
        buf.append(s)
        joined = " ".join(reversed(buf))
        if re.search(r"\bif\s*\(", joined):
            if ptr in joined and "!" not in joined.split(ptr)[0]:
                return True
            break
        if s.endswith(";"):
            break

    j = idx
    limit = max(0, idx - 400)
    while j >= limit:
        pl = raw_lines[j]
        if j < idx and pl[:1] == "}":
            break                      # left the enclosing function
        if ptr in pl:
            if re.search(r"!\s*\(?\s*[\w>\-\.]*" + re.escape(ptr), pl):
                return True
            if re.search(re.escape(ptr) + r"\s*(==|!=)\s*NULL", pl):
                return True
            if re.search(r"\bif\s*\(\s*[^!]*" + re.escape(ptr), pl):
                return True
        j -= 1
    return False



def check_platform_constraints(proj, scene_dir, plan):
    print("== Platform constraints (references/platform-constraints.<chip>.md) ==")
    feat = {str(f.get("recipe", "")) for f in (plan.get("features") or []) if isinstance(f, dict)}
    cfg = os.path.join(scene_dir, "media_cfg.c")
    text = read(cfg) if os.path.isfile(cfg) else ""

    # PC-32: AX_VENC_JpegEncodeOneFrame needs the HAL bitstream buffer pre-allocated.
    # A scene may keep the copied capture helper without configuring a tap; only a
    # real tap (feature or a non-NULL pstJpegManual assignment) needs the buffer.
    has_jpeg_tap = ("jpeg_manual" in feat) or bool(re.search(r"pstJpegManual\s*=\s*pTap", text))
    if has_jpeg_tap:
        if re.search(r"bJpegOneShotEnable\s*=\s*AX_FALSE", text):
            bad("PC-32: JPEG one-shot path is disabled (bJpegOneShotEnable=AX_FALSE) while a "
                "JPEG tap exists; sdk_hal_venc_jpegEncodeOneFrame fails with "
                "'snapshot path not enabled'")
        elif re.search(r"bJpegOneShotEnable\s*=\s*AX_TRUE", text):
            ok("PC-32: JPEG one-shot buffer enabled")
        else:
            warn("PC-32: cannot confirm bJpegOneShotEnable; check sdk_hal_venc_setup args")
    else:
        ok("PC-32: no on-demand JPEG tap")

    # PC-21 / PC-22 need the concrete IVPS layout; they are checked in the plan layout
    # section once compile_plan emits it (see references/platform-constraints.<chip>.md section K).
    ok("PC-21/PC-22: not yet static-checked (see platform-constraints section K)")

def check_platform_caps(plan):
    """Plan vs the resolved platform profile (AX637 ceilings / missing modules)."""
    print("== Platform caps (data/skills/platforms) ==")
    vi.LIM = vi.load_limits(plan.get("platform"))
    caps = vi.LIM.get("_caps") or {}
    if not caps:
        ok("no platform profile; skipped")
        return
    plat = vi.LIM.get("_platform") or plan.get("platform")
    nodes = plan.get("nodes") or []

    vencs = [n for n in nodes if n.get("kind") == "venc"]
    max_v = vi.LIM.get("media_venc_chn_num")
    if max_v and len(vencs) > max_v:
        bad("%s: %d VENC channels exceed the platform limit %d"
            % (plat, len(vencs), max_v))
    else:
        ok("%s: %d VENC channels within limit %s" % (plat, len(vencs), max_v or "?"))

    vins = [n for n in nodes if n.get("kind") == "vin_chn"]
    max_vin = vi.LIM.get("media_vin_chn_num")
    if max_vin and len(vins) > max_vin:
        bad("%s: %d VIN channels exceed the platform limit %d"
            % (plat, len(vins), max_vin))

    kinds = {n.get("kind") for n in nodes}
    for kind, cap in (("skel", "skel"), ("ives", "ives"), ("stereo", "stereo")):
        if kind in kinds and not caps.get(cap, True):
            bad("%s: node kind '%s' is not supported by this platform" % (plat, kind))

    if not caps.get("venc_h265", True):
        h265 = [n.get("id") for n in vencs
                if vi._is_h265(n.get("codec", ""))]
        if h265:
            bad("%s: H.265 VENC is not supported (nodes: %s)"
                % (plat, ", ".join(str(x) for x in h265)))
        else:
            ok("%s: no H.265 VENC nodes" % plat)


def _keep_all_decision(scene_dir):
    """Read ppl_design.md: a user decision to keep every baseline module means §7's
    node-derived "pruned module" rules do not apply (they are static inference, not the
    actual pruning decision)."""
    text = read(os.path.join(scene_dir, "ppl_design.md"))
    if not text:
        return False
    return bool(re.search(r"keep[_ -]?all|全部模块\s*keep|全部\s*keep|不裁剪", text, re.I))


def check_removed_modules(proj, scene_dir, plan):
    print("== 7. Removed-module references ==")
    if _keep_all_decision(scene_dir):
        ok("ppl_design.md records keep-all; removed-module rules are not enforced")
        return
    res = plan.get("resources") or {}
    kinds = {str(n.get("kind")) for n in plan.get("nodes") or []}
    ini = plan.get("ini_plan") or {}
    table = {}
    ini_path = os.path.join(proj, ini.get("new_file") or "")
    if os.path.isfile(ini_path):
        table, _, _ = ini_keys(ini_path)

    feat_recipes = {str(f.get("recipe", "")) for f in (plan.get("features") or [])
                    if isinstance(f, dict)}
    rules = []
    if not (res.get("ivps_channels") or []):
        rules.append("ivps")
    if "ives" not in kinds:
        rules.append("ives")
    if "skel" not in kinds:
        rules.append("skel")
    if "sw" not in kinds and str(table.get(("multiGrideDisplay", "enable"), "1")).strip() == "0":
        rules.append("grid")
    # An on-demand JPEG tap has no VENC node; honor features[].recipe = jpeg_manual.
    if not any(str(n.get("codec", "")).upper() in ("JPEG", "MJPEG")
               for n in plan.get("nodes") or []) and "jpeg_manual" not in feat_recipes:
        rules.append("jpeg")
    # RGN is a real module when the card declares rgn nodes (OSD on IVPS filters).
    if "rgn" not in kinds:
        rules.append("rgn")
    # Modules the plan node model never expresses: if the code still owns them, they are
    # pruning candidates by definition.
    rules.extend(["audio", "nt", "uvc", "stereo"])

    if not rules:
        ok("no module is removed by the plan")
        return

    for mod in rules:
        pats = MODULE_SYMBOLS.get(mod, [])
        hits, unguarded = [], []
        ptrs = MODULE_POINTERS.get(mod, [])
        for p in sorted(glob.glob(os.path.join(scene_dir, "*.c"))):
            cl = list(code_lines(p))
            try:
                with open(p, "r", encoding="utf-8", errors="replace") as f:
                    raw = f.read().splitlines()
            except OSError:
                raw = [t for _, t in cl]
            for ln, line in cl:
                if any(re.search(pat, line) for pat in pats):
                    hits.append("%s:%d" % (os.path.basename(p), ln))
            for ln, line in cl:
                for ptr in ptrs:
                    if not re.search(re.escape(ptr) + r"\s*->", line):
                        continue
                    if not _deref_is_guarded(raw, ln - 1, ptr):
                        unguarded.append("%s:%d(%s)" % (os.path.basename(p), ln, ptr))

        if unguarded:
            shown = ", ".join(unguarded[:6]) + (" ..." if len(unguarded) > 6 else "")
            bad("%s module is pruned but the scene dereferences its pointer without a NULL "
                "guard at %s; this crashes at boot (I-22). Add `if (ptr && ...)` or drop the block."
                % (mod, shown))
        elif hits:
            shown = ", ".join(hits[:6]) + (" ..." if len(hits) > 6 else "")
            warn("%s module is pruned but the scene still references it at %s; cleanup debt only "
                 "(every dereference is guarded)" % (mod, shown))
        else:
            ok("no residual %s reference" % mod)


def check_late_handles(scene_dir):
    print("== 8. Thread handle lifetime ==")
    hdr = read(os.path.join(scene_dir, "media_flow.h"))
    src = read(os.path.join(scene_dir, "media_flow.c"))
    if not hdr or not src:
        warn("cannot read media_flow.h/.c")
        return

    fields = []
    for m in re.finditer(r"typedef\s+struct\s*\{(.*?)\}\s*(MEDIA_\w*THREAD\w*_S)\s*;",
                         hdr, re.S):
        body, sname = m.group(1), m.group(2)
        for fm in re.finditer(r"\b([A-Z][A-Z0-9_]*_HANDLE)\s+(h\w+)\s*;", body):
            fields.append((sname, fm.group(2)))
    if not fields:
        ok("no by-value handle captured in thread contexts")
        return

    src_lines = src.splitlines()
    starts = [i for i, l in enumerate(src_lines, 1)
              if re.search(r"media_\w+_start\s*\(", l)]
    first_start = min(starts) if starts else 0

    for sname, hname in fields:
        # A handle is created either by assignment or through an out-parameter
        # (`sdk_hal_*_setup(..., &ctx->hXxx)`).  Later `= NULL` resets are not
        # creation points.
        creates = [i for i, l in enumerate(src_lines, 1)
                   if re.search(r"(->|\.)%s\s*=\s*(?!NULL)" % re.escape(hname), l)
                   or re.search(r"&\w+(?:->|\.)%s\b" % re.escape(hname), l)]
        if not creates:
            continue
        if first_start and min(creates) > first_start:
            bad("%s.%s holds a by-value handle created at media_flow.c:%d, after "
                "the first thread start at line %d; store a pointer and re-read it "
                "on every loop iteration (I-21)" % (sname, hname, min(creates), first_start))
        else:
            ok("%s.%s captured before threads start" % (sname, hname))


def check_table_bounds(scene_dir):
    """A scene that shrinks a table must also shrink every loop over it.

    The baseline sizes its tables with the capacity macros (MEDIA_IVPS_CHN_NUM,
    MEDIA_VENC_CHN_NUM).  After a scene copies the code and allocates a smaller
    table of its own, a leftover `for (... < MEDIA_IVPS_CHN_NUM ...)` walks past
    the end of the array: the fit fails with APP_ERR_INVALID_PARAM before the
    pipeline is even created, which costs a board round-trip to find.
    """
    print("== 9. Table-bound consistency ==")
    hdr = read(os.path.join(scene_dir, "media_cfg.h"))
    src_path = os.path.join(scene_dir, "media_cfg.c")
    if not os.path.isfile(src_path):
        warn("media_cfg.c missing; table bounds not checked")
        return

    for kind, loop_macro in (("IVPS", "MEDIA_IVPS_CHN_NUM"), ("VENC", "MEDIA_VENC_CHN_NUM")):
        # Only meaningful when the scene owns a smaller capacity macro of its own.
        own_pat = r"#define\s+MEDIA_\w+_%s_CHN_NUM\s+" % kind
        if not re.search(own_pat, hdr):
            continue
        pat = r"<\s*%s\b" % loop_macro
        hits = []
        for ln, line in code_lines(src_path):
            if not re.search(pat, line):
                continue
            # A condition that also compares against a *ChnCnt first is short-circuit safe.
            m = re.search(r"for\s*\(([^;]*;[^;]*;[^)]*)\)", line)
            cond = m.group(1) if m else line
            if re.search(r"ChnCnt", cond):
                continue
            hits.append(ln)
        for ln in hits:
            bad("media_cfg.c:%d still iterates the baseline capacity macro %s while the "
                "scene allocates a smaller table; use stOutput.u32%sChnCnt or the scene "
                "macro (out-of-bounds read makes setup fail with 0x80000001)"
                % (ln, loop_macro, "Ivps" if kind == "IVPS" else "Venc"))
        if not hits:
            ok("%s table loops use the scene count" % kind)


def _ivps_macro_values(hdr):
    vals = {}
    for m in re.finditer(r"#define\s+(MEDIA_\w+)\s+(\d+)\b", hdr):
        vals[m.group(1)] = int(m.group(2))
    return vals


def check_overlay_tap(scene_dir, plan):
    """A frame-mode IVPS tap must not use an in-place overlay stage.

    The overlay filter rewrites the output block in place.  When the same tap is
    consumed by user-space GetFrame (SKEL / snapshot / SendFrame), what the
    consumer reads is whatever the blend left behind: measured on x.x.x.x as
    a shredded OSD in the JPEG snapshot.  Link channels are the only case where
    in-place is the proven baseline setting.
    """
    print("== 10. Frame-tap overlay stage ==")
    frame_chns = set()
    for l in plan.get("links") or []:
        if l.get("mode") != "frame":
            continue
        src = str(l.get("from", ""))
        if not src.startswith("ivps"):
            continue
        try:
            frame_chns.add(int(src.split(".")[-1]))
        except ValueError:
            pass
    if not frame_chns:
        ok("no frame-mode IVPS tap; overlay stage not constrained")
        return

    src_path = os.path.join(scene_dir, "media_cfg.c")
    hdr = read(os.path.join(scene_dir, "media_cfg.h"))
    if not os.path.isfile(src_path):
        warn("media_cfg.c missing; overlay stage not checked")
        return
    macro = _ivps_macro_values(hdr)

    def resolve(expr):
        expr = expr.strip()
        if expr.isdigit():
            return int(expr)
        return macro.get(expr)

    lines = code_lines(src_path)
    idxs = [i for i, (_, l) in enumerate(lines) if "stIvpsFilter[1]" in l]
    if not idxs:
        warn("no filter1 (overlay) stage found; confirm RGN/OSD is not expected")
        return

    unresolved = 0
    checked = 0
    for k, i in enumerate(idxs):
        end = idxs[k + 1] if k + 1 < len(idxs) else len(lines)
        text = "\n".join(l for _, l in lines[i:end])

        # Generic copy loops (pFilter1->bInplace = pSclCfg->bInplace) are not a
        # scene-configured channel block; the value comes from the L2 table.
        if re.search(r"bInplace\s*=\s*\w+->bInplace", text):
            continue

        m_chn = re.search(r"s32IvpsChn\s*=\s*([A-Za-z0-9_]+)\s*;", text)
        if not m_chn:
            unresolved += 1
            continue
        chn = resolve(m_chn.group(1))
        if chn is None:
            unresolved += 1
            continue
        checked += 1
        inplace = re.search(r"bInplace\s*=\s*AX_TRUE", text)
        if chn in frame_chns and inplace:
            bad("IVPS chn%d is consumed by user-space GetFrame (mode=frame) but its filter1 "
                "stage is in-place; set bInplace=AX_FALSE or the overlay arrives torn"
                % chn)
    if unresolved:
        warn("%d filter1 block(s) could not be mapped to a channel; confirm the "
             "frame-mode taps are out-of-place by hand" % unresolved)
    if checked and not unresolved:
        ok("frame-mode taps use out-of-place overlays (%d filter1 block(s) checked)" % checked)


def check_disabled_start_conditions(scene_dir):
    """A thread must not be gated on a channel type the scene deliberately disabled."""
    print("== 11. Start conditions vs disabled channels ==")
    flow_path = os.path.join(scene_dir, "media_flow.c")
    cfg_path = os.path.join(scene_dir, "media_cfg.c")
    if not os.path.isfile(flow_path) or not os.path.isfile(cfg_path):
        warn("media_flow.c/media_cfg.c missing; start conditions not checked")
        return
    flow = read(flow_path)

    # Is a JPEG VENC channel configured and then explicitly disabled?
    disabled_jpeg = False
    cfg_lines = code_lines(cfg_path)
    for i, (_, line) in enumerate(cfg_lines):
        if re.search(r"eType\s*=\s*PT_JPEG", line):
            window = "\n".join(x for _, x in cfg_lines[i:i + 25])
            if re.search(r"bChnEnable\s*=\s*AX_FALSE", window):
                disabled_jpeg = True
                break

    if disabled_jpeg and re.search(r"\beType\s*==\s*PT_JPEG", flow):
        bad("media_flow.c still starts a thread only when an enabled PT_JPEG channel exists, "
            "but media_cfg.c disables the JPEG channel; the thread will never start "
            "(gate on the IVPS tap instead)")
    else:
        ok("thread gating matches the enabled channel set")


def check_observability(scene_dir, plan):
    """New IVPS roles must be visible in `status` for board debugging."""
    print("== 12. Observability ==")
    cmd = read(os.path.join(scene_dir, "media_cmd.c"))
    if not cmd:
        warn("media_cmd.c missing; status mapping not checked")
        return
    manual_roles = {"SKEL", "IVES", "JPEG", "JPEG_MANUAL", "AVS"}
    roles = set()
    for n in plan.get("nodes") or []:
        if n.get("kind") == "ivps_chn" and n.get("role"):
            roles.add(str(n["role"]).upper())
    for role in sorted(roles & manual_roles):
        # \b matters: MEIDA_IVPS_CHN_FUNC_JPEG is a prefix of ..._JPEG_MANUAL.
        if re.search(r"MEIDA_IVPS_CHN_FUNC_%s\b" % role, cmd):
            ok("status names IVPS role %s" % role)
        else:
            warn("status has no name for IVPS role %s; add a case in "
                 "media_cmd_printStreamChnMap" % role)


def check_contract(scene_dir):
    print("== 6. Contract and report ==")
    design = os.path.join(scene_dir, "ppl_design.md")
    if os.path.isfile(design):
        txt = read(design)
        ok("ppl_design.md")
        for key in ("ini_plan:", "unsupported_params:", "pruning:"):
            if key in txt:
                ok("contract contains %s" % key)
            else:
                warn("contract is missing %s" % key)
    else:
        warn("missing ppl_design.md")
    if os.path.isfile(os.path.join(scene_dir, "ppl_agent_adapt.md")):
        ok("ppl_agent_adapt.md")
    else:
        warn("missing ppl_agent_adapt.md")


def _platform_constraints():
    prof = vi.LIM.get("_profile") or {}
    return prof.get("constraints") or {}


def _plat_name(plan):
    return vi.LIM.get("_platform") or plan.get("platform") or "unknown"


def check_platform_fingerprint(proj, plan, strict):
    """Refuse to reason about AX650 with facts snapshotted from another chip."""
    print("== 3.1 Platform fingerprint ==")
    pj = os.path.join(os.path.dirname(SCRIPT_DIR), "references", "project.json")
    try:
        with open(pj, "r", encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        warn("missing/unreadable references/project.json; cannot check platform")
        return
    snap = str((data.get("build_surface") or {}).get("platform") or "").lower()
    want = str(_plat_name(plan)).lower()
    sdk = str(data.get("sdk_version") or "")
    vw = str((_platform_constraints().get("vin_to_venc_link") or {}).get("verified_with") or "")
    if sdk and vw and sdk != vw:
        warn("facts snapshot is SDK %s, but this platform's verified constraints are "
             "from %s; re-verify on the current SDK" % (sdk, vw))
    if not snap or snap == "unknown":
        warn("facts snapshot has no platform; regenerate with FV_PLATFORM=<chip>")
    elif want and want != "unknown" and not want.startswith(snap):
        msg = ("facts were generated for platform '%s' but the plan targets '%s'; "
               "regenerate facts in the target SDK tree (scan_repo.sh with FV_PLATFORM)"
               % (snap, want))
        if strict:
            bad(msg)
        else:
            warn(msg)
    else:
        ok("platform fingerprint matches (%s)" % snap)


def check_link_compress(scene_dir, plan):
    """P-31 / PC-05: a link VIN chn must satisfy the platform's FBC policy."""
    print("== 13. Link preconditions (compress/level) ==")
    links = plan.get("links") or []
    vv = [l for l in links
          if l.get("src_kind") == "vin_chn" and l.get("dst_kind") == "venc"
          and l.get("mode") == "link"]
    if not vv:
        ok("no VIN->VENC link")
        return
    c = (_platform_constraints().get("vin_to_venc_link") or {})
    sup = str(c.get("supported", "unknown")).lower()
    plat = _plat_name(plan)
    if sup == "unsupported":
        bad("%s: VIN->VENC direct link is measured UNSUPPORTED" % plat)
        return
    if sup != "verified":
        warn("%s: VIN->VENC precondition is UNVERIFIED (profile.constraints missing "
             "or unknown); treat as first-round experiment with a sendframe fallback" % plat)
        return
    text = scene_text(scene_dir)
    want = c.get("level")
    levels = set()
    for m in re.finditer(r'u32CompressLevel\s*=\s*([^;]+);', text):
        levels.update(int(x) for x in re.findall(r'\b(\d+)u?\b', m.group(1)))
    lossy = "SDK_HAL_COMPRESS_MODE_LOSSY" in text
    if not lossy or (want is not None and want not in levels):
        bad("P-31: %s requires an explicit LOSSY level %s on the link VIN chn "
            "(found lossy=%s, levels=%s); AUTO/0 fails with AX_ERR_VIN_NOT_SUPPORT"
            % (plat, want, lossy, sorted(levels)))
    else:
        ok("%s: explicit LOSSY level %s present on the VIN path" % (plat, want))
        lo, hi = c.get("level_range_8bit") or [1, 8]
        badlv = sorted(x for x in levels if x and (x < lo or x > hi))
        if badlv:
            warn("compress levels %s are outside the 8-bit range %s..%s (NV12)" % (badlv, lo, hi))


def check_pool_budget(scene_dir, plan):
    """P-48: public VB blocks must cover depth + downstream queue per VIN channel."""
    print("== 14. VB pool budget ==")
    nodes = plan.get("nodes") or []
    vins = [n for n in nodes if n.get("kind") == "vin_chn"]
    if not vins:
        ok("no VIN channels")
        return
    c = (_platform_constraints().get("vb_pool") or {})
    fifo = c.get("venc_in_fifo_depth")
    skelq = c.get("skel_queue_depth")
    safety = c.get("safety_per_camera")
    if fifo is None or skelq is None or safety is None:
        warn("pool model is UNKNOWN on %s; the contract must justify the block count "
             "from real queue depths (P-48)" % _plat_name(plan))
        return
    links = plan.get("links") or []
    pipe_cam = {n.get("id"): n.get("cam") for n in nodes if n.get("kind") == "vin_pipe"}
    total = 0
    cams = set()
    for n in vins:
        outs = [l for l in links if l.get("from") == n.get("id")]
        if any(l.get("dst_kind") == "venc" and l.get("mode") == "link" for l in outs):
            down = fifo
        elif any(l.get("dst_kind") == "skel" for l in outs):
            down = skelq
        else:
            down = 1
        depth = n.get("depth")
        if depth is None:
            depth = 2 if any(l.get("mode") == "frame" for l in outs) else 1
        total += int(depth) + int(down)
        cams.add(pipe_cam.get(n.get("pipe"), n.get("pipe")))
    minimum = total + int(safety) * len(cams)
    text = scene_text(scene_dir)
    got = None
    for m in re.finditer(r'u32BlkCnt\s*=\s*([^;]+);', text):
        rhs = m.group(1)
        mul = re.search(r'\*\s*(\d+)u?\b', rhs)
        if mul:
            got = max(got or 0, int(mul.group(1)) * len(cams))
        else:
            lit = re.fullmatch(r'\s*(\d+)u?\s*', rhs)
            if lit:
                got = max(got or 0, int(lit.group(1)))
    if got is None:
        warn("cannot statically resolve the public pool block count; expected >= %d" % minimum)
    elif got < minimum:
        bad("P-48: public pool %d block(s) < required %d (per-camera depth + downstream "
            "queue: FIFO=%s, SKEL=%s, safety/cam=%s)"
            % (got, minimum, fifo, skelq, safety))
    else:
        ok("public pool %d block(s) >= required %d" % (got, minimum))


def check_service_registration(scene_dir, plan, strict):
    """P-49: if the NT service is started, VENC channels must be mapped to pipes."""
    print("== 15. Service registration ==")
    text = scene_text(scene_dir)
    if "sdk_hal_nt_init" not in text:
        ok("NT service not used")
        return
    has_venc = any(n.get("kind") == "venc" for n in plan.get("nodes") or [])
    if not has_venc:
        ok("NT without VENC channels")
        return
    if "stVencChnCfg" in text and "u32PipeId" in text:
        ok("NT VENC->pipe registration present")
    else:
        msg = ("P-49: NT is started but the VENC->pipe registration loop is missing; "
               "NT stream mapping degrades")
        if strict:
            bad(msg)
        else:
            warn(msg)


def check_build_state(plan):
    """Report whether the plan can actually be compiled."""
    print("== 16. Build state ==")
    b = plan.get("build") or {}
    if not b:
        warn("plan has no build state; regenerate with compile_plan.py")
        return
    if b.get("skipped"):
        warn("build skipped by user: the scene is generated but NOT compiled; it "
             "cannot be built until the SDK project build is completed")
    elif b.get("project_built"):
        ok("project %s has a completed build; PPL compile can reuse it"
           % b.get("project"))
    elif b.get("project"):
        warn("project %s has no completed build/out; `make p=%s` may fail until the "
             "SDK project build is completed"
             % (b.get("project"), b.get("project")))
    else:
        warn("no build model selected; pass --project <key> or --skip-build to "
             "compile_plan.py")


def main():
    args = sys.argv[1:]
    plan_path = None
    scene = None
    strict = False
    i = 0
    while i < len(args):
        if args[i] == "--plan" and i + 1 < len(args):
            plan_path = args[i + 1]; i += 2
        elif args[i] == "--scene" and i + 1 < len(args):
            scene = args[i + 1]; i += 2
        elif args[i] == "--strict":
            strict = True; i += 1
        else:
            i += 1

    proj = vi.find_proj_root()
    if not proj:
        sys.stderr.write("ERROR: cannot find flex_vision project root\n")
        return 2
    if plan_path is None:
        if not scene:
            sys.stderr.write("Usage: check_plan.py --plan <plan.json> | --scene <name>\n")
            return 2
        plan_path = os.path.join(SKILL_TMP_ROOT, scene, "plan.json")
    if not os.path.isfile(plan_path):
        sys.stderr.write("ERROR: plan not found: %s\n" % plan_path)
        return 2
    with open(plan_path, "r", encoding="utf-8") as f:
        plan = json.load(f)
    # Resolve the platform from the plan itself, not from the caller's environment:
    # every platform-scoped check below must see this plan's constraints.
    vi.LIM = vi.load_limits(plan.get("platform"))
    scene = scene or plan.get("scene")
    scene_dir = os.path.join(proj, "src", "media_%s" % scene)
    print("== plan: %s (scene media_%s) ==" % (plan_path, scene))
    if not os.path.isdir(scene_dir):
        sys.stderr.write("ERROR: scene directory not found: %s\n" % scene_dir)
        return 2

    check_skeleton(scene_dir)
    check_makefile(proj, scene_dir)
    check_fingerprint(proj)
    check_ini(proj, plan)
    check_code(proj, scene, scene_dir, plan, strict)
    check_removed_modules(proj, scene_dir, plan)
    check_platform_constraints(proj, scene_dir, plan)
    check_platform_caps(plan)
    check_late_handles(scene_dir)
    check_table_bounds(scene_dir)
    check_overlay_tap(scene_dir, plan)
    check_disabled_start_conditions(scene_dir)
    check_observability(scene_dir, plan)
    check_contract(scene_dir)
    check_platform_fingerprint(proj, plan, strict)
    check_link_compress(scene_dir, plan)
    check_pool_budget(scene_dir, plan)
    check_service_registration(scene_dir, plan, strict)
    check_build_state(plan)

    print("\nResult: FAIL=%d WARN=%d" % (FAIL, WARN))
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
