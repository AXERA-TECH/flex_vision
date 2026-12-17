#!/usr/bin/env python3
"""Header layout check: macros -> enums -> structs -> function declarations.

Usage: python3 data/tools/lint/check_header_layout.py [src_dir]

Exit: 0 = every header keeps the required declaration order, 1 = violations found.
The check is heuristic: it looks at the first declaration line of each top-level block and
ignores includes, comments, blank lines and preprocessor conditionals.
"""
import re
import sys
from pathlib import Path

RANK = {"macro": 0, "enum": 1, "struct": 2, "func": 3}
NAME = {0: "macro", 1: "enum", 2: "struct", 3: "function"}


def decl_kind(line: str):
    s = line.strip()
    if s.startswith("#define"):
        return "macro"
    if re.match(r"typedef\s+enum\b|enum\s+\w*\s*\{", s):
        return "enum"
    if re.match(r"typedef\s+struct\b|struct\s+\w+\s*\{", s):
        return "struct"
    if re.match(r"^[A-Za-z_]\w*(\s+\w+)*\s+\**\w+\s*\(", s) and not s.startswith("return "):
        return "func"
    return None


def check(path: Path):
    worst = -1
    worst_line = 0
    bad = []
    for no, line in enumerate(path.read_text(encoding="utf-8", errors="ignore").splitlines(), 1):
        kind = decl_kind(line)
        if kind is None:
            continue
        rank = RANK[kind]
        if rank < worst:
            bad.append((no, kind, worst, worst_line))
        else:
            worst, worst_line = rank, no
    return bad


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "src")
    files = sorted(root.rglob("*.h"))
    total = 0
    for f in files:
        for no, kind, worst, wline in check(f):
            total += 1
            print(f"FAIL {f}:{no}: {NAME[RANK[kind]]} after {NAME[worst]} (line {wline})")
    if total:
        print(f"\nRESULT: FAIL ({total} header-order violation(s) in {len(files)} header(s))")
        return 1
    print(f"RESULT: PASS ({len(files)} header(s) keep macro -> enum -> struct -> function order)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
