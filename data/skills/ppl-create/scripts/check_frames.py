#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Check captured VENC frames for "normal image" heuristics.

Use after pulling RTSP frames:

    ffmpeg -rtsp_transport tcp -i rtsp://<ip>:8554/axstream0 -frames:v 1 ax0.jpg
    ...
    python3 scripts/check_frames.py out/<scene>/frames/

A frame is flagged as suspicious when it is:
  - black   : mean luma < 5
  - white   : mean luma > 250
  - flat    : max RGB std < 3 (no texture)
  - green   : G > 1.3*R and G > 1.3*B with low G std (green screen)

Exit codes: 0 = all frames look normal; 1 = at least one suspicious; 2 = usage/PIL.
"""

import os
import sys
import glob

try:
    from PIL import Image, ImageStat
except ImportError:
    sys.stderr.write("ERROR: Pillow is required (pip install pillow)\n")
    sys.exit(2)


def collect(args):
    paths = []
    for a in args:
        if os.path.isdir(a):
            for ext in ("*.jpg", "*.jpeg", "*.png", "*.bmp"):
                paths.extend(glob.glob(os.path.join(a, ext)))
        elif os.path.isfile(a):
            paths.append(a)
        else:
            for p in glob.glob(a):
                if os.path.isfile(p):
                    paths.append(p)
    return sorted(set(paths))


def check(path):
    im = Image.open(path).convert("RGB")
    st = ImageStat.Stat(im)
    mean = st.mean
    std = st.stddev
    r, g, b = mean
    luma = 0.299 * r + 0.587 * g + 0.114 * b
    reasons = []
    if luma < 5:
        reasons.append("black")
    if luma > 250:
        reasons.append("white")
    if max(std) < 3:
        reasons.append("flat")
    if g > 1.3 * r and g > 1.3 * b and std[1] < 10:
        reasons.append("green")
    return im.size, mean, std, reasons


def main():
    paths = collect(sys.argv[1:])
    if not paths:
        sys.stderr.write("usage: check_frames.py <frame.jpg|dir|glob> ...\n")
        return 2

    bad = 0
    print("%-28s %-11s %-24s %-24s %s" % ("frame", "size", "mean(R,G,B)", "std(R,G,B)", "verdict"))
    for p in paths:
        try:
            size, mean, std, reasons = check(p)
        except Exception as e:  # noqa: BLE001 - report any decoder error as a failed frame
            print("%-28s %-11s %s" % (os.path.basename(p), "-", "ERROR: %s" % e))
            bad += 1
            continue
        verdict = "OK" if not reasons else "SUSPECT:" + ",".join(reasons)
        print("%-28s %-11s (%6.1f,%6.1f,%6.1f)  (%5.1f,%5.1f,%5.1f)  %s" % (
            os.path.basename(p), "%dx%d" % size,
            mean[0], mean[1], mean[2], std[0], std[1], std[2], verdict))
        if reasons:
            bad += 1

    print("\n%d frame(s), %d suspicious" % (len(paths), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
