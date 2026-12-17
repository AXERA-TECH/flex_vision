#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""flex_vision-specific DFX checks (status / git diff / sensor-vs-driver consistency).

Usage:
    fv_doctor.py status --host <ip> [--dev <device.py>] [--bin /opt/bin/flex_vision]
    fv_doctor.py diff   [--repo <sdk_root>] [--proj <flex_vision>] [--rev HEAD] [--readonly]
    fv_doctor.py sensor [--repo <sdk_root>] [--ini <cfg.ini>[,<cfg2.ini>]] [--host <ip>]

`status` needs a board; `diff` and `sensor` run locally. Exit code: 0 all OK/WARN,
1 any FAIL, 2 usage/environment error. This script never modifies the tree.
"""

import argparse
import glob
import json
import os
import re
import subprocess
import sys

DEFAULT_DEV = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "device.py")
READONLY_DIRS = ("src/sdk_hal/", "src/common/", "data/ini/")
SENSOR_KEYS = ("enable", "nSensorLibName", "nSensorObjName", "sdrSettingIndex",
               "hdrSettingIndex", "eLaneNum", "nWidth", "nHeight",
               "sdrSensorTuningBinName", "hdrSensorTuningBinName")


def ok(msg):   print("  [ OK ] %s" % msg)
def warn(msg): print("  [WARN] %s" % msg)
def fail(msg): print("  [FAIL] %s" % msg)
def info(msg): print("  %s" % msg)


class Result:
    def __init__(self):
        self.fail = 0
        self.warn = 0


def find_sdk_root(start):
    """SDK root: contains build/projects or msp/component/isp_proton."""
    d = os.path.abspath(start)
    while d and d != "/":
        if (os.path.isdir(os.path.join(d, "build", "projects"))
                or os.path.isdir(os.path.join(d, "msp", "component", "isp_proton"))):
            return d
        d = os.path.dirname(d)
    return None


def git_root_of(proj):
    rc, out, _ = run(["git", "-C", proj, "rev-parse", "--show-toplevel"])
    return out.strip() if rc == 0 and out.strip() else None


def _is_project(path):
    return (os.path.isdir(os.path.join(path, "src", "media_front_ppl"))
            and os.path.isfile(os.path.join(path, "Makefile.dynamic")))


def find_project_root(start):
    d = os.path.abspath(start)
    # 1) start itself, or walk up
    probe = d
    while probe and probe != "/":
        if _is_project(probe):
            return probe
        probe = os.path.dirname(probe)
    # 2) well-known locations inside the SDK repo
    for cand in ("msp/sample/flex_vision", "sample/flex_vision"):
        p = os.path.join(d, cand)
        if _is_project(p):
            return p
    # 3) bounded search (repo root in practice has exactly one)
    for hit in glob.glob(os.path.join(d, "**", "src", "media_front_ppl"), recursive=True)[:5]:
        proj = os.path.dirname(os.path.dirname(hit))
        if _is_project(proj):
            return proj
    return None


def sha256_file(path):
    import hashlib
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def md5_file(path):
    import hashlib
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, timeout=60):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except Exception as exc:  # noqa: BLE001
        return 1, "", str(exc)


# --------------------------------------------------------------------------- status
def cmd_status(args, res):
    dev = os.path.abspath(args.dev)
    if not os.path.isfile(dev):
        fail("device.py not found: %s" % dev)
        res.fail += 1
        return
    info("board %s: %s -c status" % (args.host, args.bin))
    rc, out, err = run([sys.executable, dev, "--host", args.host, "run",
                        "%s -c status" % args.bin], timeout=args.timeout)
    text = (out or "") + (err or "")
    if rc != 0 or "Status" not in text:
        fail("no status output (rc=%d). Check: is flex_vision running? "
             "wrong binary path? CMD port 9090 occupied?" % rc)
        if text.strip():
            info("--- raw output (tail) ---")
            for line in text.strip().splitlines()[-12:]:
                print("   " + line)
        res.fail += 1
        return

    ok("status received")
    sections = {}
    cur = None
    for line in text.splitlines():
        m = re.match(r"^--- (.+) ---$", line.strip())
        if m:
            cur = m.group(1).strip()
            sections[cur] = []
        elif cur is not None:
            sections[cur].append(line)
    info("sections: %s" % ", ".join(sections) if sections else "(none parsed)")

    # High-signal checks; they are heuristics, not hard failures of the board.
    # STREAM Channels lists one physical chain per line, e.g.
    #   cam0-dev0-pipe0-chn0-ivpsgrp0-ivpschn0-VENC0 | vin 1600x1200 -> ivps 800x600@30fps (link)
    stream_key = next((k for k in sections if "STREAM Channels" in k), None)
    if stream_key:
        chains = [l.strip() for l in sections[stream_key] if "->" in l and "|" in l]
        if chains:
            ok("%d stream chain(s)" % len(chains))
            for l in chains[:4]:
                info("   " + l)
            slow = [l for l in chains if re.search(r"@(\d+)fps", l) and
                    int(re.search(r"@(\d+)fps", l).group(1)) < args.min_fps]
            if slow:
                warn("%d chain(s) below %d fps" % (len(slow), args.min_fps))
                res.warn += 1
        else:
            warn("STREAM Channels section is empty")
            res.warn += 1
    else:
        warn("status has no 'STREAM Channels' section (older PPL?)")
        res.warn += 1

    pts_key = next((k for k in sections if "PTS Sync" in k), None)
    if pts_key:
        body = "\n".join(sections[pts_key])
        if "OUT_OF_SYNC" in body:
            warn("VENC PTS sync reports OUT_OF_SYNC")
            res.warn += 1
        elif "SYNCED" in body:
            ok("VENC PTS sync SYNCED")

    for sec in ("Sensor", "VIN", "Public VB Pools"):
        if sec not in sections:
            warn("status has no '%s' section" % sec)
            res.warn += 1
    if args.show:
        print()
        print(text.strip())


# ----------------------------------------------------------------------------- diff
def cmd_diff(args, res):
    proj = os.path.abspath(args.proj) if args.proj else find_project_root(".")
    if not proj:
        fail("cannot find flex_vision (src/media_front_ppl + Makefile.dynamic)")
        res.fail += 1
        return
    git_root = os.path.abspath(args.repo) if args.repo else git_root_of(proj)
    if not git_root:
        fail("%s is not inside a git repository" % proj)
        res.fail += 1
        return
    rel_proj = os.path.relpath(proj, git_root).replace(os.sep, "/")
    info("git root=%s  project=%s" % (git_root, rel_proj))

    rc, out, _ = run(["git", "-C", git_root, "rev-parse", "--short", "HEAD"])
    head = out.strip() if rc == 0 else "unknown"
    rev = args.rev
    info("HEAD=%s  compare-with=%s" % (head, rev))

    rc, out, err = run(["git", "-C", git_root, "diff", "--stat", rev, "--", rel_proj])
    if rc != 0:
        fail("git diff failed: %s" % err.strip())
        res.fail += 1
        return
    lines = [l for l in out.strip().splitlines() if l.strip()]
    if not lines:
        ok("no diff against %s" % rev)
    else:
        warn("%d file(s) differ from %s" % (len(lines), rev))
        res.warn += 1
        print("\n".join("   " + l for l in lines[-15:]))

    rc, out, _ = run(["git", "-C", git_root, "status", "--porcelain", "--", rel_proj])
    dirty = [l for l in out.strip().splitlines() if l.strip()]
    if dirty:
        warn("%d working-tree entr(y/ies) not committed" % len(dirty))
        res.warn += 1
        print("\n".join("   " + l for l in dirty[:20]))
    else:
        ok("working tree clean under %s" % rel_proj)

    if args.readonly:
        print()
        info("read-only layer vs %s:" % rev)
        for sub in READONLY_DIRS:
            target = "%s/%s" % (rel_proj, sub.rstrip("/")) if rel_proj != "." else sub.rstrip("/")
            rc, out, _ = run(["git", "-C", git_root, "diff", "--name-only", rev, "--", target])
            changed = [l for l in out.strip().splitlines() if l.strip()]
            if changed:
                fail("%s changed (%d): %s" % (sub, len(changed), ", ".join(changed[:5])))
                res.fail += 1
            else:
                ok("%s unchanged" % sub)


# --------------------------------------------------------------------------- sensor
def parse_ini(path):
    sections, cur = {}, None
    for line in open(path, encoding="utf-8", errors="ignore"):
        s = line.strip()
        if not s or s.startswith(";"):
            continue
        m = re.match(r"^\[([^\]]+)\]$", s)
        if m:
            cur = m.group(1)
            sections[cur] = {}
            continue
        m = re.match(r"^([A-Za-z_][\w\.]*)\s*=\s*(.*?)\s*$", s)
        if m and cur:
            # ini allows trailing "; comment" after the value
            sections[cur][m.group(1)] = m.group(2).split(";", 1)[0].strip()
    return sections


def verified_data_rate(proj, model, fps):
    """(sdrDataRate, sdrSettingIndex, ini_name) from <proj>/data/ini for this sensor/fps."""
    if not proj:
        return None
    for path in sorted(glob.glob(os.path.join(proj, "data", "ini", "**", "*.ini"),
                                 recursive=True)):
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        if model and model.lower() not in text.lower():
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


def parse_enum_indexes(settings_h):
    """Return (set_of_defined_indexes, [(w, h), ...]) for the e_<MODEL>_... enum.

    The enum may contain explicit values (e.g. `..._special_idx = 0x20`) followed by
    implicit entries, so the index of each name is tracked instead of assuming 0..N-1.
    """
    text = open(settings_h, encoding="utf-8", errors="ignore").read()
    body = ""
    m = re.search(r"typedef\s+enum[^{]*\{([^}]*)\}", text, re.S)
    if m:
        body = m.group(1)
    indexes, cur = set(), -1
    for raw in body.split(","):
        item = raw.split("/*")[0].strip()
        if not item:
            continue
        name, _, val = item.partition("=")
        if val.strip():
            try:
                cur = int(val.strip(), 0)
            except ValueError:
                continue
        else:
            cur += 1
        if name.strip().startswith("e_"):
            indexes.add(cur)
    sizes = re.findall(r"(\d{3,5})[xX](\d{3,5})", text)
    sizes = [(w, h) for w, h in sizes]
    return indexes, sizes


def cmd_sensor(args, res):
    repo = os.path.abspath(args.repo) if args.repo else find_sdk_root(".")
    if not repo:
        fail("cannot find the SDK root (needs msp/component/isp_proton or build/projects)")
        res.fail += 1
        return
    proj = find_project_root(repo) or repo
    sensor_root = os.path.join(repo, "msp", "component", "isp_proton", "sensor")
    if not os.path.isdir(sensor_root):
        sensor_root = os.path.join(repo, "component", "isp_proton", "sensor")
    if not os.path.isdir(sensor_root):
        fail("sensor driver tree not found under %s" % repo)
        res.fail += 1
        return

    inis = []
    if args.ini:
        inis = [os.path.abspath(p.strip()) for p in args.ini.split(",") if p.strip()]
    else:
        inis = sorted(glob.glob(os.path.join(proj, "data", "ini", "**", "cfg_*.ini"),
                                recursive=True))
    if not inis:
        fail("no ini given and none found under data/ini/*/cfg_*.ini")
        res.fail += 1
        return
    info("sensor drivers: %s" % os.path.relpath(sensor_root, repo))

    for ini in inis:
        print()
        info("ini: %s" % os.path.relpath(ini, repo))
        secs = parse_ini(ini)
        top = secs.get("sensor_top", {})
        cam_cnt = top.get("sensor_num", "?")
        sync = top.get("sync_mode", "?")
        info("  sensor_num=%s sync_mode=%s" % (cam_cnt, sync))
        n = int(cam_cnt) if str(cam_cnt).isdigit() else 0
        enabled = 0
        for i in range(n):
            sec = secs.get("sensor%d" % i)
            if not sec:
                warn("sensor%d section missing" % i)
                res.warn += 1
                continue
            if sec.get("enable", "1") in ("0", "false"):
                continue
            enabled += 1
            lib = sec.get("nSensorLibName", "")
            model = re.sub(r"^libsns_|\.so$", "", lib) if lib else ""
            idx = sec.get("sdrSettingIndex", "0")
            w, h = sec.get("nWidth", "?"), sec.get("nHeight", "?")
            lanes = sec.get("eLaneNum", "?")
            binname = sec.get("sdrSensorTuningBinName", "")
            label = "sensor%d %s" % (i, model or "(no lib)")

            if not model:
                fail("%s: nSensorLibName missing" % label)
                res.fail += 1
                continue

            drv = None
            for d in os.listdir(sensor_root):
                if model.lower() in d.lower() and os.path.isdir(os.path.join(sensor_root, d)):
                    drv = os.path.join(sensor_root, d)
                    break
            if not drv:
                fail("%s: no driver dir matching '%s' under %s" %
                     (label, model, os.path.relpath(sensor_root, repo)))
                res.fail += 1
                continue

            settings = glob.glob(os.path.join(drv, "*_settings.h"))
            if settings:
                indexes, sizes = parse_enum_indexes(settings[0])
                try:
                    idx_i = int(idx)
                except ValueError:
                    idx_i = -1
                if idx_i < 0:
                    warn("%s: sdrSettingIndex='%s' is not numeric" % (label, idx))
                    res.warn += 1
                elif idx_i == 0:
                    info("%s: sdrSettingIndex=0 (driver auto-match)" % label)
                elif idx_i not in indexes:
                    fail("%s: sdrSettingIndex=%d not defined in %s (defined: %s)"
                         % (label, idx_i, os.path.basename(settings[0]),
                            ", ".join(str(i) for i in sorted(indexes)[:12])))
                    res.fail += 1
                if sizes and (w, h) not in sizes:
                    warn("%s: %sx%s not seen in %s (entries include %s)"
                         % (label, w, h, os.path.basename(settings[0]),
                            ", ".join("%sx%s" % s for s in sizes[:4])))
                    res.warn += 1
                else:
                    ok("%s: driver + settings.h index/geometry consistent" % label)
            else:
                warn("%s: no *_settings.h in %s (index check skipped)"
                     % (label, os.path.relpath(drv, repo)))
                res.warn += 1

            so = os.path.join(repo, "msp", "out", "lib", lib)
            if not os.path.isfile(so):
                so = os.path.join(repo, "out", "lib", lib)
            if os.path.isfile(so):
                ok("%s: built driver %s present" % (label, lib))
            else:
                warn("%s: %s not built (make -f Makefile.dynamic in %s)"
                     % (label, lib, os.path.relpath(drv, repo)))
                res.warn += 1

            if binname in ("", "null.bin"):
                info("%s: tuning bin = %s (driver default ISP)" % (label, binname or "(empty)"))
            else:
                found = glob.glob(os.path.join(repo, "msp", "out", "etc", binname)) + \
                        glob.glob(os.path.join(repo, "out", "etc", binname)) + \
                        glob.glob(os.path.join(drv, "**", binname), recursive=True)
                if found:
                    ok("%s: tuning bin %s found" % (label, binname))
                else:
                    warn("%s: tuning bin %s not found in out/etc or driver tree"
                         % (label, binname))
                    res.warn += 1
            # 60fps: the frame rate must exist in settings.h and the MIPI rate
            # must match a verified ini for the same sensor (PC-127).
            fps_want = top.get("sync_fps", "")
            if str(fps_want).isdigit() and int(fps_want) >= 60:
                fps_i = int(fps_want)
                if settings:
                    stext = open(settings[0], encoding="utf-8", errors="ignore").read()
                    if not re.search(r"\b%d\s*fps\b" % fps_i, stext, re.I):
                        fail("%s: %dfps is requested but settings.h has no such entry"
                             % (label, fps_i))
                        res.fail += 1
                rate = sec.get("sdrDataRate", "")
                ver = verified_data_rate(proj, model, fps_i)
                if ver:
                    want_rate, want_idx, ini = ver
                    if str(rate).isdigit() and int(rate) != want_rate:
                        warn("%s: %dfps sdrDataRate=%s but the verified value is %d "
                             "(%s) — mismatched MIPI rate gives 0-1 VIN frames"
                             % (label, fps_i, rate, want_rate, ini))
                        res.warn += 1
                    else:
                        ok("%s: %dfps rate matches the verified %d (%s)"
                           % (label, fps_i, want_rate, ini))
                else:
                    warn("%s: no verified %dfps ini for this sensor under data/ini; "
                         "run fps_matrix.py before trusting the rate" % (label, fps_i))
                    res.warn += 1
            info("%s: lanes=%s %sx%s index=%s" % (label, lanes, w, h, idx))

        if enabled:
            ok("%d enabled sensor(s) checked" % enabled)
        else:
            info("no enabled sensor in this ini (template/disabled)")

    if args.host:
        print()
        info("board %s deployment:" % args.host)
        dev = os.path.abspath(args.dev)
        rc, out, _ = run([sys.executable, dev, "--host", args.host, "run",
                          "ls -l /opt/bin/flex_vision 2>&1; ls /opt/etc/*.bin 2>&1 | head -5; "
                          "ls /opt/lib/libsns_*.so /soc/lib/libsns_*.so 2>&1 | head -8"],
                         timeout=60)
        print("\n".join("   " + l for l in (out or "").strip().splitlines()[:14]))

        # Board ini vs the local one: running a stale ini is a very common trap.
        for ini in inis:
            base = os.path.basename(ini)
            local = sha256_file(ini)
            rc, out, _ = run([sys.executable, dev, "--host", args.host, "run",
                              "sha256sum /opt/etc/%s 2>/dev/null || md5sum /opt/etc/%s 2>/dev/null"
                              % (base, base)], timeout=45)
            remote = (out or "").strip().split()
            if not remote:
                warn("board has no /opt/etc/%s" % base)
                res.warn += 1
                continue
            digest = remote[0]
            same = (digest == local) or (digest == md5_file(ini))
            if same:
                ok("/opt/etc/%s matches the local file" % base)
            else:
                warn("/opt/etc/%s differs from %s (board=.%s local=.%s)"
                     % (base, os.path.relpath(ini, repo), digest[:10], local[:10]))
                res.warn += 1


# -------------------------------------------------------------------------- novideo
I2C_BUS_RE = re.compile(r"^([0-9a-f]{2}):((?:\s+(?:[0-9a-f]{2}|UU|--))+)", re.I)


def parse_i2cdetect(text):
    """{bus: {addr: 'dev'|'busy'}} from `i2cdetect -y -r <bus>` blocks."""
    buses, cur = {}, None
    for line in text.splitlines():
        m = re.match(r"^== i2c-(\d+)$", line.strip())
        if m:
            cur = int(m.group(1))
            buses.setdefault(cur, {})
            continue
        if cur is None:
            continue
        m = I2C_BUS_RE.match(line)
        if not m:
            continue
        base = int(m.group(1), 16)
        cells = m.group(2).split()
        for i, cell in enumerate(cells):
            addr = base + i
            if cell == "UU":
                buses[cur][addr] = "busy"
            elif re.match(r"^[0-9a-f]{2}$", cell, re.I):
                buses[cur][addr] = "dev"
    return buses


def parse_mipi(text):
    """[(dev, mode, phy, lanes, rate), ...] and [{dev, err0, err1, phy, clk, lanes}, ...]."""
    attrs, stats = [], []
    for line in text.splitlines():
        m = re.match(r"^(\d+)\s+(\w+)\s+(\w+)\s+(\d+)\s+(\d+)\s+\[([^\]]*)\]\s+\[([^\]]*)\]", line.strip())
        if m:
            attrs.append({"dev": int(m.group(1)), "mode": m.group(2), "phy": m.group(3),
                          "lanes": int(m.group(4)), "rate": int(m.group(5)),
                          "map": m.group(6), "clk": m.group(7)})
    cur = None
    for line in text.splitlines():
        s = line.strip()
        m = re.match(r"^\[MIPIDEV (\d+)\]", s)
        if m:
            cur = {"dev": int(m.group(1)), "err0": None, "err1": None,
                   "phy_status": None, "clk_status": None, "lane_status": None}
            stats.append(cur)
            continue
        if cur is None:
            continue
        parts = s.split()
        if len(parts) == 3 and parts[0] == "CtrlId" or (len(parts) == 3 and parts[0].isdigit()):
            if len(parts) == 3:
                cur["err0"], cur["err1"] = parts[1], parts[2]
        elif len(parts) == 4 and parts[0] in ("0", "1", "2", "3", "4"):
            cur["phy_status"], cur["clk_status"], cur["lane_status"] = parts[1], parts[2], parts[3]
    return attrs, stats


def parse_vin_counters(text):
    """First data row of VIN DEV and CHN tables."""
    dev, chn = None, []
    mode = None
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("Dev OutFrmCnt"):
            mode = "dev"
            continue
        if s.startswith("Pipe ChnId OutFrmCnt"):
            mode = "chn"
            continue
        if not s or s.startswith("-") or mode is None:
            continue
        parts = s.split()
        if not parts or not parts[0].isdigit():
            continue
        if mode == "dev" and dev is None:
            try:
                dev = {"dev": int(parts[0]), "out": int(parts[1]), "drop": int(parts[2]),
                       "fps": float(parts[4]) if len(parts) > 4 else 0.0}
            except (ValueError, IndexError):
                pass
        elif mode == "chn":
            try:
                chn.append({"pipe": int(parts[0]), "chn": int(parts[1]),
                            "out": int(parts[2]), "drop": int(parts[3]),
                            "fps": float(parts[5]) if len(parts) > 5 else 0.0})
            except (ValueError, IndexError):
                pass
    return dev, chn


def cmd_novideo(args, res):
    dev = os.path.abspath(args.dev)
    if not os.path.isfile(dev):
        fail("device.py not found: %s" % dev)
        res.fail += 1
        return
    board = args.host

    # ---- desired config from the ini (optional) ----------------------------
    want = {}
    if args.ini:
        for path in [p.strip() for p in args.ini.split(",") if p.strip()]:
            secs = parse_ini(os.path.abspath(path))
            n = secs.get("sensor_top", {}).get("sensor_num", "0")
            for i in range(int(n) if str(n).isdigit() else 0):
                sec = secs.get("sensor%d" % i)
                if not sec or sec.get("enable", "1") in ("0", "false"):
                    continue
                try:
                    bus = int(sec.get("nDevNode", "-1"))
                except ValueError:
                    bus = -1
                try:
                    addr = int(sec.get("nI2cAddr", "-1"), 0)
                except ValueError:
                    addr = -1
                want[i] = {"bus": bus, "addr": addr,
                           "lanes": sec.get("eLaneNum", "?"),
                           "w": sec.get("nWidth", "?"), "h": sec.get("nHeight", "?"),
                           "rate": sec.get("u32SdrDataRate", sec.get("nDataRate", "?"))}

    # ---- board collection ---------------------------------------------------
    info("board %s: I2C + MIPI + VIN snapshot" % board)
    rc, out, err = run([sys.executable, dev, "--host", board, "run",
                        "for b in 0 1 2 3; do echo \"== i2c-$b\"; "
                        "i2cdetect -y -r $b 2>&1 | sed -n '2,9p'; done"], timeout=120)
    i2c_text = out or ""
    if rc != 0:
        warn("i2cdetect failed (rc=%d): %s" % (rc, (err or "").strip()[:120]))
    else:
        buses = parse_i2cdetect(i2c_text)
        for b in sorted(buses):
            addrs = sorted(buses[b])
            if not addrs:
                warn("i2c-%d: no device responded" % b)
                res.warn += 1
            else:
                info("i2c-%d: %s" % (b, ", ".join(
                    "0x%02x%s" % (a, "(*)" if buses[b][a] == "busy" else "") for a in addrs)))
        unmapped = [i for i, w in sorted(want.items()) if w["bus"] < 0]
        if unmapped:
            info("sensor%s: nDevNode=-1 (driver default bus); map the scan above to the "
                 "wiring by hand (common sensor addrs: 0x36/0x10/0x21)"
                 % ",".join(str(i) for i in unmapped))
        for idx, w in sorted(want.items()):
            bus = w["bus"]
            if bus < 0:
                continue
            if bus not in buses:
                warn("sensor%d: bus i2c-%d not scanned (not 0..3?)" % (idx, bus))
                res.warn += 1
                continue
            if w["addr"] > 0:
                if w["addr"] in buses[bus]:
                    ok("sensor%d: i2c-%d has 0x%02x" % (idx, bus, w["addr"]))
                else:
                    fail("sensor%d: i2c-%d has no 0x%02x (probe/wiring/power/address)"
                         % (idx, bus, w["addr"]))
                    res.fail += 1
            else:
                if buses[bus]:
                    ok("sensor%d: i2c-%d responds (%d device(s))"
                       % (idx, bus, len(buses[bus])))
                else:
                    fail("sensor%d: i2c-%d is empty (sensor not probed: power/reset/i2c addr)"
                         % (idx, bus))
                    res.fail += 1

    rc, out, err = run([sys.executable, dev, "--host", board, "run",
                        "cat /proc/ax_proc/mipi_rx/attr 2>&1; echo '---STATUS---'; "
                        "cat /proc/ax_proc/mipi_rx/status 2>&1; echo '---VIN---'; "
                        "cat /proc/ax_proc/vin/statistics 2>&1; echo '---MOD---'; "
                        "lsmod | grep -Ei 'sns|mipi|vin|proton' | head -10"], timeout=120)
    if rc != 0:
        fail("failed to read /proc/ax_proc (rc=%d)" % rc)
        res.fail += 1
        return
    text = out or ""
    attr_text, _, rest = text.partition("---STATUS---")
    status_text, _, rest2 = rest.partition("---VIN---")
    vin_text, _, mod_text = rest2.partition("---MOD---")

    attrs, stats = parse_mipi(attr_text + "\n" + status_text)
    if attrs:
        print()
        for a in attrs:
            info("mipi dev%d: %s %s lanes=%d rate=%d Mbps map=%s clk=%s"
                 % (a["dev"], a["mode"], a["phy"], a["lanes"], a["rate"], a["map"], a["clk"]))
            w = want.get(a["dev"])
            if w and str(a["lanes"]) != str(w["lanes"]):
                warn("mipi dev%d: lanes=%d but sensor%d ini wants %s"
                     % (a["dev"], a["lanes"], a["dev"], w["lanes"]))
                res.warn += 1
    vdev, vchn = parse_vin_counters(vin_text)
    dev_streaming = bool(vdev and vdev["out"] > 0 and vdev["fps"] > 0)
    for st in stats:
        lanes_ok = st["lane_status"] and all(x == "1" for x in st["lane_status"].split(","))
        if st["phy_status"] == "1" and lanes_ok:
            ok("mipi dev%d: phy locked, data lanes %s" % (st["dev"], st["lane_status"]))
        elif dev_streaming:
            # The lane status register is sampled; it reads 0 while a dev is streaming
            # in some SDK builds.  A streaming VIN dev is the stronger evidence.
            info("mipi dev%d: lane status '%s' is a sampled value; VIN dev has frames, "
                 "so lane health is judged by attr + frame counters, not this register"
                 % (st["dev"], st["lane_status"]))
        else:
            warn("mipi dev%d: phy=%s clk=%s lanes=%s (err %s/%s)"
                 % (st["dev"], st["phy_status"], st["clk_status"], st["lane_status"],
                    st["err0"], st["err1"]))
            res.warn += 1

    print()
    if vdev:
        if vdev["out"] > 0 and vdev["fps"] > 0:
            ok("VIN dev%d: %d frames @%.1ffps" % (vdev["dev"], vdev["out"], vdev["fps"]))
        else:
            fail("VIN dev%d: OutFrmCnt=%d — sensor/MIPI delivers no frame"
                 % (vdev["dev"], vdev["out"]))
            res.fail += 1
    if vchn:
        live = [c for c in vchn if c["out"] > 0]
        if live:
            ok("VIN chn: %d channel(s) streaming (first pipe%d/chn%d @%.1ffps)"
               % (len(live), live[0]["pipe"], live[0]["chn"], live[0]["fps"]))
        else:
            fail("VIN chn: all channels 0 — channel config (size/compress/pool) or link")
            res.fail += 1

    if mod_text.strip():
        info("modules: %s" % " ".join(mod_text.split()[:12]))

    # ---- decision tree ------------------------------------------------------
    print()
    info("next step (top-down):")
    info("  1) i2c bus empty        -> power/reset/i2c address/wiring; lsmod | grep sns")
    info("  2) mipi lanes not 1,1   -> eLaneNum / nDataLaneMap / nClkLane / data rate")
    info("  3) VIN dev frames 0     -> sensor settingIndex / MCLK / reset timing")
    info("  4) dev ok, VIN chn 0    -> chn size+compress must match the VB pool (PC-122)")
    info("  5) chn ok, venc 0       -> IVPS/link/VENC, run `status`")


def main():
    ap = argparse.ArgumentParser(description="flex_vision DFX doctor")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("status", help="read ./flex_vision -c status from the board")
    p.add_argument("--host", required=True)
    p.add_argument("--dev", default=DEFAULT_DEV)
    p.add_argument("--bin", default="/opt/bin/flex_vision")
    p.add_argument("--timeout", type=int, default=60)
    p.add_argument("--show", action="store_true", help="print the raw status text")
    p.add_argument("--min-fps", type=int, default=25, help="warn when a chain is slower")

    p = sub.add_parser("diff", help="compare the project tree with a git revision")
    p.add_argument("--repo")
    p.add_argument("--proj")
    p.add_argument("--rev", default="HEAD")
    p.add_argument("--readonly", action="store_true", help="also check the read-only layer")

    p = sub.add_parser("novideo", help="layered diagnosis when a sensor produces no stream "
                                       "(I2C -> MIPI -> VIN dev/chn)")
    p.add_argument("--host", required=True)
    p.add_argument("--dev", default=DEFAULT_DEV)
    p.add_argument("--ini", help="comma separated ini files (maps buses/addresses to sensors)")

    p = sub.add_parser("sensor", help="check ini sensor config against the driver tree")
    p.add_argument("--repo")
    p.add_argument("--ini", help="comma separated ini files (default data/ini/*/cfg_*.ini)")
    p.add_argument("--host")
    p.add_argument("--dev", default=DEFAULT_DEV)

    args = ap.parse_args()
    res = Result()
    {"status": cmd_status, "diff": cmd_diff, "sensor": cmd_sensor,
     "novideo": cmd_novideo}[args.cmd](args, res)

    print()
    if res.fail:
        print("[DONE] FAIL=%d WARN=%d" % (res.fail, res.warn))
        return 1
    print("[DONE] FAIL=0 WARN=%d" % res.warn)
    return 0


if __name__ == "__main__":
    sys.exit(main())
