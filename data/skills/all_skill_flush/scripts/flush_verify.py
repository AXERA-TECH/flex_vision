#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Verify that paths / functions / structs / INI keys cited by the application skills exist.

Usage:
    flush_verify.py --root <flex_vision> [--skills modify-ini,ppl-create,sensor-adapt]
                    [--max 200] [--quiet] [--verbose]

Exit codes: 0 = all references resolved; 1 = broken references found; 2 = usage error.

Noise control (important — the skills quote templates and historical examples):
  * only backticked spans and fenced code blocks are inspected;
  * placeholders containing <>, $(, *, ? , xxx/XXX are skipped;
  * paths without a file extension are treated as examples unless they end with "/";
  * INI keys are only checked inside a block that also contains a [section] line;
  * ppl-create/references/readonly-allowlist.txt entries are honoured as regexes.
"""

import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import snapshot as snapmod  # noqa: E402

DEFAULT_SKILLS = ("modify-ini", "ppl-create", "sensor-adapt")

ALLOWLIST = [
    re.compile(r"^src/media_<"),           # placeholder scene names
    re.compile(r"^data/skills/tmp/"),      # per-run scratch
    re.compile(r"^component/isp_proton/sensor/<"),
    re.compile(r"^data/skills/all_skill_flush/state/"),
    re.compile(r"^data/skills/[^/]+/out/"),          # runtime output directory
    re.compile(r"demo\.yaml$"),                     # example file names in USAGE.md
    re.compile(r"cfg_demo_"),                        # example ini name in USAGE.md
]

PLACEHOLDER_RE = re.compile(r"(?:<[^>]*>|\$\(|\*|\?|x{3}|\.\.\.|\{[^}]*\})", re.I)
PATH_RE = re.compile(r"(?<![\w/])((?:src|data|component)/[A-Za-z0-9_.\-/]+)")
FUNC_RE = re.compile(r"\b(media_[a-z0-9_]+|com_cfg_[a-z0-9_]+|sdk_hal_[a-z0-9_]+)\s*\(")
STRUCT_RE = re.compile(r"\b(SDK_HAL_[A-Z0-9_]+_S|COM_CFG_[A-Z0-9_]+_S)\b")
INI_SEC_RE = re.compile(r"^\s*\[([A-Za-z0-9_]+)\]\s*$")
INI_KEY_RE = re.compile(r"^\s*([A-Za-z_][\w\.\-]*)\s*=\s*\S+")

# Documented placeholders such as [pathN]/[sensorN] and project.json build_surface
# flags that are cited next to INI snippets but are not literal INI facts.
INI_SECTION_PLACEHOLDERS = {"EncodeChnN", "pathN", "sensorN", "uvcN", "stitchN"}
NON_INI_KEYS = {"scene_extra_sources", "data_driven_paths", "links_ax_engine"}

TEXT_EXT = (".md", ".sh", ".py", ".txt", ".ini", ".yaml", ".yml")
FILE_EXT = (".c", ".h", ".ini", ".md", ".sh", ".py", ".yaml", ".yml", ".json", ".txt", ".so", ".bin")


def iter_blocks(path):
    """Yield (first_line_no, [(line_no, text)]) for backticks and fenced blocks."""
    try:
        lines = open(path, encoding="utf-8", errors="ignore").read().splitlines()
    except OSError:
        return
    in_fence, fence_start, fence = False, 0, []
    for no, line in enumerate(lines, 1):
        if line.strip().startswith("```"):
            if in_fence:
                yield fence_start, fence
                fence, in_fence = [], False
            else:
                in_fence, fence_start, fence = True, no, []
            continue
        if in_fence:
            fence.append((no, line))
            continue
        spans = [(no, m.group(1)) for m in re.finditer(r"`([^`]+)`", line)]
        if spans:
            yield no, spans
    if fence:
        yield fence_start, fence


def iter_text_files(skill_dir):
    for path in glob.glob(os.path.join(skill_dir, "**", "*"), recursive=True):
        if os.path.isfile(path) and path.endswith(TEXT_EXT):
            yield path


def is_placeholder(ref):
    return bool(PLACEHOLDER_RE.search(ref))


def allowed(ref, extra):
    return any(p.search(ref) for p in ALLOWLIST) or any(p.search(ref) for p in extra)


def collect_facts(root):
    snap = snapmod.build(root)
    ini_sec, ini_key = set(), set()
    for _, sections in snap["ini"].items():
        for sec, keys in sections.items():
            ini_sec.add(sec)
            ini_key.update(keys)
    return (set(snap["symbols"]["functions"]), set(snap["symbols"]["structs"]),
            ini_sec, ini_key)


def load_extra_allowlist(root):
    extra = []
    path = os.path.join(root, "data", "skills", "ppl-create",
                        "references", "readonly-allowlist.txt")
    if os.path.isfile(path):
        for line in open(path, encoding="utf-8", errors="ignore"):
            line = line.split("#", 1)[0].strip()
            if line:
                try:
                    extra.append(re.compile(line))
                except re.error:
                    pass
    return extra


def check_skill(root, skill, facts, extra, verbose):
    funcs, structs, ini_sec, ini_key = facts
    skill_dir = os.path.join(root, "data", "skills", skill)
    if not os.path.isdir(skill_dir):
        return [("%s" % skill, 0, "skill directory missing")]

    problems, skipped = [], 0
    for path in iter_text_files(skill_dir):
        relp = os.path.relpath(path, root).replace(os.sep, "/")
        if "/state/" in relp:
            continue
        is_evidence = "/references/evidence/" in relp
        for _, chunk in iter_blocks(path):
            block_text = "\n".join(t for _, t in chunk)
            block_is_ini = ("[" in block_text and
                            any(INI_KEY_RE.match(t) for _, t in chunk) and
                            any(INI_SEC_RE.match(t) for _, t in chunk))

            for no, text in chunk:
                for m in PATH_RE.finditer(text):
                    ref = m.group(1).rstrip(".,;:)")
                    if is_evidence:
                        continue   # evidence notes record historical scene paths on purpose
                    if is_placeholder(ref) or allowed(ref, extra):
                        skipped += 1
                        continue
                    has_ext = ref.endswith(FILE_EXT)
                    is_dir = ref.endswith("/")
                    if not has_ext and not is_dir:
                        # bare scene/dir mention used as prose example
                        skipped += 1
                        continue
                    full = os.path.join(root, ref.rstrip("/"))
                    if not os.path.exists(full):
                        problems.append((relp, no, "path: %s" % ref))
                    elif has_ext and os.path.isdir(full):
                        problems.append((relp, no, "path is a directory: %s" % ref))

                for m in FUNC_RE.finditer(text):
                    name = m.group(1)
                    if is_placeholder(name) or name in funcs:
                        continue
                    problems.append((relp, no, "function: %s" % name))

                for m in STRUCT_RE.finditer(text):
                    name = m.group(1)
                    if is_placeholder(name) or name in structs:
                        continue
                    problems.append((relp, no, "struct: %s" % name))

                if not block_is_ini:
                    continue
                sm = INI_SEC_RE.match(text)
                if (sm and sm.group(1) not in ini_sec
                        and not is_placeholder(sm.group(1))
                        and sm.group(1) not in INI_SECTION_PLACEHOLDERS):
                    problems.append((relp, no, "ini section: [%s]" % sm.group(1)))
                km = INI_KEY_RE.match(text)
                if (km and km.group(1) not in ini_key
                        and not is_placeholder(km.group(1))
                        and km.group(1) not in NON_INI_KEYS):
                    problems.append((relp, no, "ini key: %s" % km.group(1)))

    if verbose:
        print("  (%s: %d placeholder/allowlisted references skipped)" % (skill, skipped))
    return problems


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--skills", default=",".join(DEFAULT_SKILLS))
    ap.add_argument("--max", type=int, default=200)
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    root = os.path.abspath(args.root)
    if not os.path.isdir(os.path.join(root, "src", "media_front_ppl")):
        sys.stderr.write("ERROR: %s is not a flex_vision project root\n" % root)
        return 2

    facts = collect_facts(root)
    extra = load_extra_allowlist(root)
    all_problems = []
    for skill in [s.strip() for s in args.skills.split(",") if s.strip()]:
        problems = check_skill(root, skill, facts, extra, args.verbose)
        all_problems.extend(problems)
        if not args.quiet:
            print("%-14s %s" % (skill, "OK" if not problems else "%d broken" % len(problems)))

    if not all_problems:
        if not args.quiet:
            print("[OK] all references resolved")
        return 0

    seen = set()
    for rel, no, what in all_problems:
        key = (rel, no, what)
        if key in seen:
            continue
        seen.add(key)
        if len(seen) > args.max:
            print("  ... (%d more)" % (len(all_problems) - args.max))
            break
        print("  %s:%d -> %s" % (rel, no, what))
    total = len({(r, n, w) for r, n, w in all_problems})
    print("[FAIL] %d broken reference(s)" % total)
    return 1


if __name__ == "__main__":
    sys.exit(main())
