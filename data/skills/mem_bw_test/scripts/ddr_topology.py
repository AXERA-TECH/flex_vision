#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Read the AX650A/N DDR topology and compute the theoretical / usable peak bandwidth.

Usage:
    ddr_topology.py --host <IP> [--dev <device.py>] [--freq 4266] [--ddr-count 1|2]
                    [--width 32] [--json]

How the DDR count is obtained (AX650A / AX650N only):
    register 0x450F084, bits [1:0]
        0 -> one DDR die (32-bit bus)
        3 -> two DDR dies (64-bit bus, bandwidth x2)
    Read it on the board with `devmem 0x450F084`, or in U-Boot with `md 0x450f084`:
        0450f084: 00030103 ...   -> bits[1:0]=3 -> two dies

Formulas (decimal MB/GB, plus the 1024-based GiB):
    single die peak  = freq(MT/s) * width(32) / 8           MB/s
    total peak       = single die peak * ddr_count
    usable (0.55)    = total peak * 0.55
"""

import argparse
import json
import os
import re
import subprocess
import sys

def resolve_dev(explicit):
    """device.py location: explicit > $TELNET_DEV > global install > in-project copy."""
    here = os.path.dirname(os.path.abspath(__file__))
    candidates = []
    if explicit:
        candidates.append(os.path.abspath(explicit))
    if os.environ.get("TELNET_DEV"):
        candidates.append(os.path.expanduser(os.environ["TELNET_DEV"]))
    candidates.append(os.path.expanduser("~/.claude/skills/telnet-device-debug/device.py"))
    # <flex_vision>/data/skills/<skill>/scripts -> data/skills/board_ai_test/device.py
    candidates.append(os.path.join(here, "..", "..", "board_ai_test", "device.py"))
    for c in candidates:
        if c and os.path.isfile(c):
            return c
    return None


DEFAULT_DEV = resolve_dev(None)
DDR_COUNT_REG = "0x450F084"
DEFAULT_FREQ = 4266.0
DEFAULT_WIDTH = 32
USABLE_RATIO = 0.55


def run(cmd, timeout=60):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except Exception as exc:  # noqa: BLE001
        return 1, "", str(exc)


def board_cmd(dev, host, cmd, timeout=60):
    rc, out, err = run([sys.executable, dev, "--host", host, "run", cmd], timeout=timeout)
    return rc, out or "", err or ""


def parse_devmem(text):
    m = re.search(r"0x[0-9a-fA-F]{8}", text or "")
    if not m:
        return None
    return int(m.group(0), 16)


def fmt_row(label, value, unit):
    return "| %s | %s | %s |" % (label, value, unit)


def main():
    ap = argparse.ArgumentParser(description="AX650A/N DDR topology and peak bandwidth")
    ap.add_argument("--host")
    ap.add_argument("--dev", help="device.py path (default: auto-detect)")
    ap.add_argument("--freq", type=float, help="DDR MT/s (default: read from sysfs, else 4266)")
    ap.add_argument("--ddr-count", type=int, choices=(1, 2), help="override the detected die count")
    ap.add_argument("--width", type=int, default=DEFAULT_WIDTH, help="bits per DDR die")
    ap.add_argument("--platform", default=os.environ.get("FV_PLATFORM"),
                    help="target platform; the 0x450F084 topology is AX650A/N only")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    platform = (args.platform or "").strip().lower()
    if platform and platform != "ax650":
        sys.stderr.write(
            "ERROR: DDR topology (0x450F084) is defined for AX650A/N only; platform=%s.\n"
            "       Skip this step and use the generic bandwidth/memory collection instead.\n"
            % platform
        )
        return 2

    chip = ""
    freq = args.freq
    raw_reg = None
    count = args.ddr_count
    notes = []

    if args.host:
        dev = resolve_dev(args.dev)
        if not dev:
            sys.stderr.write("ERROR: device.py not found; pass --dev or set TELNET_DEV\n")
            return 2
        rc, out, err = board_cmd(dev, args.host,
                                 "cat /proc/ax_proc/chip_type 2>/dev/null; "
                                 "cat /sys/class/devfreq/soc:ddr_dfs/cur_freq 2>/dev/null; "
                                 "devmem %s 2>/dev/null || devmem %s 32 2>/dev/null"
                                 % (DDR_COUNT_REG, DDR_COUNT_REG))
        if rc != 0:
            sys.stderr.write("ERROR: board collection failed: %s\n" % err.strip()[:200])
            return 2
        lines = [l.strip() for l in out.splitlines() if l.strip()]
        chip = lines[0] if lines else ""
        for line in lines[1:]:
            if re.fullmatch(r"\d+", line) and freq is None and len(line) <= 6:
                freq = float(line)
        raw_reg = parse_devmem(out)
        if raw_reg is None and count is None:
            notes.append("devmem unavailable or read failed; fall back to "
                         "`md 0x450f084` in U-Boot")
    else:
        notes.append("no --host: topology not read from a board")

    if count is None:
        if raw_reg is not None:
            bits = raw_reg & 0x3
            if bits == 3:
                count = 2
            elif bits == 0:
                count = 1
            else:
                notes.append("register bits[1:0]=%d is unexpected (0=1 die, 3=2 dies); "
                             "using 1 — pass --ddr-count to override" % bits)
                count = 1
        else:
            count = 1

    if freq is None:
        freq = DEFAULT_FREQ
        notes.append("DDR frequency not read; assuming %.0f MT/s" % freq)

    single_peak = freq * args.width / 8.0                    # MB/s
    total_peak = single_peak * count
    usable = total_peak * USABLE_RATIO
    is_ax650an = "AX650A" in chip.upper() or "AX650N" in chip.upper()

    if chip and not is_ax650an:
        notes.append("chip '%s' is not AX650A/N; the 0x450F084 field is only documented "
                     "for AX650A/N" % chip)

    if args.json:
        print(json.dumps({
            "chip": chip,
            "ddr_count_reg": DDR_COUNT_REG,
            "ddr_count_reg_value": ("0x%08x" % raw_reg) if raw_reg is not None else None,
            "ddr_count": count,
            "width_per_die": args.width,
            "freq_mts": freq,
            "single_peak_mb_s": single_peak,
            "total_peak_mb_s": total_peak,
            "total_peak_gb_s": total_peak / 1000.0,
            "total_peak_gib_s": total_peak / 1024.0,
            "usable_ratio": USABLE_RATIO,
            "usable_mb_s": usable,
            "usable_gb_s": usable / 1000.0,
            "notes": notes,
        }, ensure_ascii=False, indent=2))
        return 0

    print("## DDR 拓扑与峰值带宽\n")
    print("| 项目 | 数值 | 单位 |")
    print("|---|---:|---|")
    print(fmt_row("芯片", chip or "(unknown)", ""))
    print(fmt_row("检测寄存器", DDR_COUNT_REG, ""))
    print(fmt_row("寄存器值", ("0x%08x" % raw_reg) if raw_reg is not None else "(未读取)", ""))
    print(fmt_row("DDR 颗数", count, "颗"))
    print(fmt_row("单颗位宽", args.width, "bit"))
    print(fmt_row("DDR 频率", "%.0f" % freq, "MT/s"))
    print(fmt_row("单颗峰值", "%.0f MB/s（%.2f GB/s，%.2f GiB/s）"
                  % (single_peak, single_peak / 1000, single_peak / 1024), ""))
    print(fmt_row("**总峰值**", "**%.0f MB/s（%.2f GB/s，%.2f GiB/s）**"
                  % (total_peak, total_peak / 1000, total_peak / 1024), ""))
    print(fmt_row("可用带宽（×%g）" % USABLE_RATIO,
                  "%.0f MB/s（%.2f GB/s）" % (usable, usable / 1000), ""))
    print()
    print("公式：`freq × width × 颗数 ÷ 8`（MT/s × bit ÷ 8 = MB/s）；"
          "可用带宽按峰值的 %g 折算。" % USABLE_RATIO)
    if raw_reg is not None:
        print("寄存器判读：`bits[1:0]=%d` → %s。"
              % (raw_reg & 0x3, "两颗 DDR" if (raw_reg & 0x3) == 3 else
                 ("单颗 DDR" if (raw_reg & 0x3) == 0 else "未定义取值")))
    for n in notes:
        print("- 注意：%s" % n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
