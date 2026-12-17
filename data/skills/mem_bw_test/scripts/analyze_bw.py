#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Analyze /proc/ax_proc/bw/bw output from ax_perf_monitor.

Usage:
    analyze_bw.py <bw_file> [--freq 4266] [--width 32] [--json] [--mb-per-kb 1024]

The module is expected to be loaded with bw_period=1000 (1 second per sample),
so each row is the KB accumulated in that second.  MB/s = KB/s / 1024.

Columns are 5 DDR channels x read/write:
    cpu_com_deb_rd/wr, isp_vdec_rd/wr, npu_rd/wr, venc_flash_rd/wr,
    dsp_mm_pipe_rd/wr
Total bandwidth is the sum of all 10 columns.
"""
import argparse
import json
import sys

NAMES = [
    'cpu_com_deb_rd', 'cpu_com_deb_wr',
    'isp_vdec_rd', 'isp_vdec_wr',
    'npu_rd', 'npu_wr',
    'venc_flash_rd', 'venc_flash_wr',
    'dsp_mm_pipe_rd', 'dsp_mm_pipe_wr',
]


def parse(path):
    rows = []
    with open(path, 'r', encoding='utf-8', errors='ignore') as f:
        for line in f:
            parts = line.split()
            if len(parts) < 11:
                continue
            try:
                vals = [int(x) for x in parts[1:11]]
            except ValueError:
                continue  # header / malformed line
            rows.append(vals)
    return rows


def stats(values):
    n = len(values)
    avg = sum(values) / n
    lo, hi = min(values), max(values)
    # (max-min)/avg, guarded against a zero mean
    spread = (hi - lo) / avg * 100 if avg else 0.0
    return {'avg': avg, 'min': lo, 'max': hi, 'spread_pct': spread}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('bw_file', help='file containing cat /proc/ax_proc/bw/bw output')
    ap.add_argument('--freq', type=float, default=4266,
                    help='DDR frequency in MT/s (read from /sys/class/devfreq/soc:ddr_dfs/cur_freq)')
    ap.add_argument('--width', type=int, default=32,
                    help='bus width per DDR die in bits (ax_perf_monitor accepts 32 or 64)')
    ap.add_argument('--ddr-count', type=int, default=1, choices=(1, 2),
                    help='DDR die count from 0x450F084 (AX650A/N); peak scales linearly')
    ap.add_argument('--mb-per-kb', type=float, default=1024.0,
                    help='KB -> MB divisor; 1024 is strict, 1000 matches the KB/ms convention')
    ap.add_argument('--json', action='store_true', help='emit JSON instead of a markdown table')
    args = ap.parse_args()

    rows = parse(args.bw_file)
    if not rows:
        print('ERROR: no data rows parsed. Check the file or re-run the sampling.',
              file=sys.stderr)
        return 2

    cols = list(zip(*rows))
    col_stats = [stats(list(c)) for c in cols]
    total = [sum(r) for r in rows]
    tot = stats(total)

    # Total bus width = per-die width x die count (two dies = 64 bit on AX650A/N).
    peak_kbps = args.width * args.ddr_count * args.freq * 1000.0 / 8.0  # KB/s
    peak_mbs = peak_kbps / args.mb_per_kb
    ratio = tot['avg'] / peak_kbps * 100 if peak_kbps else 0

    if args.json:
        out = {
            'samples': len(rows),
            'freq': args.freq,
            'width': args.width,
            'ddr_count': args.ddr_count,
            'total_width': args.width * args.ddr_count,
            'peak_mb_s': peak_kbps / 1000.0,        # decimal MB/s (MT/s x bit / 8)
            'peak_gbps': peak_kbps / 1e6,           # decimal GB/s
            'peak_gibps': peak_kbps / 1e6 / 1.024,  # GiB/s
            'usable_mb_s': peak_kbps / 1000.0 * 0.55,
            'usable_gbps': peak_kbps / 1e6 * 0.55,  # 55% engineering budget
            'channels': {},
            'total': {
                'avg_kb_s': tot['avg'],
                'avg_mb_s': tot['avg'] / args.mb_per_kb,
                'min_kb_s': tot['min'],
                'max_kb_s': tot['max'],
                'spread_pct': tot['spread_pct'],
                'peak_pct': ratio,
            },
        }
        for name, st in zip(NAMES, col_stats):
            out['channels'][name] = {
                'avg_kb_s': st['avg'],
                'avg_mb_s': st['avg'] / args.mb_per_kb,
                'min_kb_s': st['min'],
                'max_kb_s': st['max'],
                'spread_pct': st['spread_pct'],
            }
        print(json.dumps(out, ensure_ascii=False, indent=2))
        return 0

    print('## DDR 带宽（%d 个采样点，bw_period=1000 → 每点 1 秒）\n' % len(rows))
    print('| 通道 | 平均 (KB/s) | 平均 (MB/s) | 最小 | 最大 | 波动 |')
    print('|---|---:|---:|---:|---:|---:|')
    for name, st in zip(NAMES, col_stats):
        print('| `%s` | %.0f | %.0f | %d | %d | %.3f%% |' % (
            name, st['avg'], st['avg'] / args.mb_per_kb, st['min'], st['max'],
            st['spread_pct']))
    print('| **总带宽** | **%.0f** | **%.0f** | **%d** | **%d** | **%.3f%%** |' % (
        tot['avg'], tot['avg'] / args.mb_per_kb, tot['min'], tot['max'],
        tot['spread_pct']))
    print()
    peak_mb = peak_kbps / 1000.0
    print('总带宽平均：**%.0f MB/s**，波动 **%.3f%%**，占峰值（%.2f GB/s，%dbit × %d 颗 @%.0f MT/s）**%.1f%%**' % (
        tot['avg'] / args.mb_per_kb, tot['spread_pct'], peak_mb / 1000.0,
        args.width, args.ddr_count, args.freq, ratio))
    print('理论峰值：%.0f MB/s（%.2f GB/s，%.2f GiB/s）；按 0.55 折算的可用带宽：%.0f MB/s（%.2f GB/s）'
          % (peak_mb, peak_mb / 1000.0, peak_mb / 1024.0,
             peak_mb * 0.55, peak_mb * 0.55 / 1000.0))
    return 0


if __name__ == '__main__':
    sys.exit(main())
