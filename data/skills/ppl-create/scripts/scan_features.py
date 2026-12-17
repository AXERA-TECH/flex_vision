#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 references/feature-inventory.md。

回答三个问题：
  1. media_front_ppl 里声明的 media_* 函数，哪些真的有实现、真的有调用点？
     （防止把“头文件里声明了”误当成“能力已存在”）
  2. 哪些 MEDIA_* 配置结构体只出现在头文件里？
  3. SDK 头文件里与客户常见需求（crop/blend/trigger/flash/zoom/...）相关的
     API/枚举，sdk_hal 是否已经封装？

只读脚本：不修改工程源码。
"""

import os
import re
import sys
import glob
from datetime import datetime

KEYWORDS = [
    "trigger", "flash", "strobe", "shutter", "snapshot", "capture",
    "zoom", "crop", "blend", "stitch", "record", "osd", "ldc", "rotate",
    "pip",
]

DECL_RE = re.compile(
    r"^\s*(?:static\s+)?(?:AX_S32|AX_VOID|AX_U32|AX_U64|AX_BOOL|void|int)"
    r"\s+\**\s*(media_[A-Za-z0-9_]+)\s*\(",
    re.M,
)
STRUCT_RE = re.compile(r"}\s*(MEDIA_[A-Z0-9_]+_S)\s*;")
TOKEN_RE = re.compile(r"\b(AX_[A-Z0-9_]{3,}|ax_[a-z0-9_]{3,})\b")
CMD_RE = re.compile(r'strcmp\s*\(\s*\w+\s*,\s*"([a-z_]+)"\s*\)')


def is_proj(path):
    return (os.path.isdir(os.path.join(path, "src", "media_front_ppl"))
            and os.path.isfile(os.path.join(path, "Makefile.dynamic")))


def walk_up(path):
    path = os.path.abspath(path)
    while path and path != "/":
        if is_proj(path):
            return path
        path = os.path.dirname(path)
    return None


def resolve_proj():
    env = os.environ.get("FLEX_VISION_ROOT", "")
    if is_proj(env):
        return os.path.abspath(env)
    here = os.path.dirname(os.path.abspath(__file__))
    cand = os.path.abspath(os.path.join(here, "..", "..", "..", ".."))
    if is_proj(cand):
        return cand
    return walk_up(os.getcwd())


def read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def count_token(text, token):
    return len(re.findall(r"\b%s\b" % re.escape(token), text))


def find_headers(proj):
    out = sorted(glob.glob(os.path.join(proj, "src", "media_front_ppl", "*.h")))
    return out


def find_sources(proj):
    out = sorted(glob.glob(os.path.join(proj, "src", "media_front_ppl", "*.c")))
    return out


def find_sdk_headers(repo_root):
    dirs = [
        os.path.join(repo_root, "msp", "out", "include"),
        os.path.join(repo_root, "header", "external"),
    ]
    out = []
    for d in dirs:
        out.extend(sorted(glob.glob(os.path.join(d, "ax_*_api.h"))))
        out.extend(sorted(glob.glob(os.path.join(d, "ax_*_type.h"))))
    # 去重，保持顺序
    seen = set()
    uniq = []
    for p in out:
        if p not in seen:
            seen.add(p)
            uniq.append(p)
    return uniq


def hal_text(proj):
    parts = []
    for pat in ("src/sdk_hal/*.[ch]", "src/common/*.[ch]",
                "src/sdk_hal/common_sdk_hal/*.[ch]"):
        for p in glob.glob(os.path.join(proj, pat)):
            parts.append(read(p))
    return "\n".join(parts)


def main():
    proj = resolve_proj()
    if not proj:
        sys.stderr.write("ERROR: cannot find flex_vision project root\n")
        return 2
    repo_root = proj
    while repo_root and repo_root != "/":
        if os.path.isdir(os.path.join(repo_root, "build", "projects")):
            break
        repo_root = os.path.dirname(repo_root)
    if not repo_root:
        repo_root = proj

    headers = find_headers(proj)
    sources = find_sources(proj)
    main_c = read(os.path.join(proj, "src", "main.c"))
    all_src = "\n".join(read(p) for p in sources) + "\n" + main_c

    decls = {}
    structs = {}
    for p in headers:
        text = read(p)
        for m in DECL_RE.finditer(text):
            decls.setdefault(m.group(1), []).append(os.path.basename(p))
        for m in STRUCT_RE.finditer(text):
            structs.setdefault(m.group(1), []).append(os.path.basename(p))

    defs = set()
    def_src = {}
    for p in sources:
        text = read(p)
        for m in DECL_RE.finditer(text):
            # 定义行通常顶格，且函数体紧随其后；声明在头文件。
            line = text[m.start():text.find("\n", m.start())]
            if not line.startswith((" ", "\t")):
                defs.add(m.group(1))
                def_src[m.group(1)] = os.path.basename(p)

    implemented, declared_only, unused = [], [], []
    for name in sorted(decls):
        n = count_token(all_src, name)
        if name not in defs:
            declared_only.append((name, n, decls[name]))
        elif n <= 1:
            unused.append((name, def_src.get(name, ""), n))
        else:
            implemented.append((name, def_src.get(name, ""), n))

    # 结构体：只在头文件里出现、任何 .c 都没有引用，说明流程尚未落地。
    # 注意不能只看“头文件内是否出现”，typedef 自身和别的预留结构体都会互相引用。
    struct_only = []
    for name in sorted(structs):
        if count_token(all_src, name) == 0:
            struct_only.append((name, structs[name]))

    cmds = []
    cmd_c = os.path.join(proj, "src", "media_front_ppl", "media_cmd.c")
    if os.path.isfile(cmd_c):
        cmds = sorted(set(CMD_RE.findall(read(cmd_c))))

    sdk_headers = find_sdk_headers(repo_root)
    hal = hal_text(proj)
    generic_types = {
        "AX_U8", "AX_U16", "AX_U32", "AX_U64", "AX_S8", "AX_S16",
        "AX_S32", "AX_S64", "AX_BOOL", "AX_VOID", "AX_CHAR", "AX_F32",
        "AX_F64", "AX_PTR",
    }

    def kw_match(line, kw):
        """短词按整词匹配，避免 pip 命中 PIPE。"""
        if kw == "pip":
            return re.search(r"\bPIP\b", line) is not None
        return kw in line.lower()

    def pick_tokens(line, kw):
        toks = [t for t in TOKEN_RE.findall(line) if t not in generic_types]
        kwt = [t for t in toks if kw.lower() in t.lower()]
        return (kwt or toks)[:2]

    feature_rows = []
    for kw in KEYWORDS:
        hits = []
        for p in sdk_headers:
            text = read(p)
            for i, line in enumerate(text.splitlines(), 1):
                if kw_match(line, kw):
                    toks = pick_tokens(line, kw)
                    if toks:
                        hits.append((os.path.basename(p), i, toks, line.strip()))
        wrapped = 0
        for _, _, toks, _ in hits:
            if any(count_token(hal, t) > 0 for t in toks):
                wrapped += 1
        feature_rows.append((kw, len(hits), wrapped, hits[:3]))

    out = []
    out.append("# feature-inventory（自动生成，请勿手工编辑）\n")
    out.append("- Generated at: %s" % datetime.now().astimezone().isoformat(timespec="seconds"))
    out.append("- Project root: `%s` (relative to the code repository root)"
               % os.path.relpath(proj, repo_root))
    out.append("- Regenerate: `bash scripts/factgen.sh`\n")
    out.append("> 判读规则：")
    out.append("> - **implemented**：有定义且在场景/ main.c 里有调用点，可以复用。")
    out.append("> - **implemented-unused**：有定义但当前没有调用点，复用前先确认入口。")
    out.append("> - **declared-only**：只有头文件声明、没有实现，**不能当作现有能力**。")
    out.append("> - **struct-only**：只有结构体定义、没有 .c 使用，通常是预留设计。\n")

    out.append("## 1. media_front_ppl 声明的函数\n")
    out.append("| 状态 | 数量 |")
    out.append("|---|---:|")
    out.append("| implemented | %d |" % len(implemented))
    out.append("| implemented-unused | %d |" % len(unused))
    out.append("| declared-only | %d |\n" % len(declared_only))

    out.append("### 1.1 declared-only（头文件有、实现没有）\n")
    if declared_only:
        out.append("| 符号 | 引用次数 | 头文件 |")
        out.append("|---|---:|---|")
        for name, n, hs in declared_only:
            out.append("| `%s` | %d | %s |" % (name, n, ", ".join(hs)))
    else:
        out.append("（无）")
    out.append("")

    out.append("### 1.2 implemented-unused（有实现、无调用点）\n")
    if unused:
        out.append("| 符号 | 实现文件 |")
        out.append("|---|---|")
        for name, f, _ in unused:
            out.append("| `%s` | `%s` |" % (name, f))
    else:
        out.append("（无）")
    out.append("")

    out.append("### 1.3 implemented（可复用）\n")
    out.append("| 符号 | 实现文件 | 引用次数 |")
    out.append("|---|---|---:|")
    for name, f, n in implemented[:80]:
        out.append("| `%s` | `%s` | %d |" % (name, f, n))
    if len(implemented) > 80:
        out.append("\n> 其余 %d 个省略；用 `rg -n '^AX_S32 media_' src/media_front_ppl/*.c` 查看。"
                   % (len(implemented) - 80))
    out.append("")

    out.append("## 2. 只出现在头文件里的配置结构体\n")
    if struct_only:
        out.append("| 结构体 | 头文件 |")
        out.append("|---|---|")
        for name, hs in struct_only:
            out.append("| `%s` | %s |" % (name, ", ".join(hs)))
    else:
        out.append("（无）")
    out.append("")

    out.append("## 3. 运行时命令\n")
    out.append("```text")
    out.append(" ".join(cmds) if cmds else "(none)")
    out.append("```\n")

    out.append("## 4. SDK 特性 API 索引（按客户意图关键词）\n")
    out.append("> `HAL 已封装` 只表示 sdk_hal/common 里出现过同名标识符；")
    out.append("> 是否满足当前场景的配置/流程，仍需读头文件和 sample 确认。\n")
    out.append("| 关键词 | 命中行数 | HAL 已封装行数 | 示例（header:line:identifier） |")
    out.append("|---|---:|---:|---|")
    for kw, total, wrapped, examples in feature_rows:
        ex = "<br>".join(
            "%s:%d:%s" % (h, i, ", ".join(toks[:2]))
            for h, i, toks, _ in examples
        ) if examples else "—"
        out.append("| `%s` | %d | %d | %s |" % (kw, total, wrapped, ex))
    out.append("")

    out.append("## 5. 使用建议\n")
    out.append("1. 需求涉及某个关键词时，先在本文件第 4 节找到头文件和标识符，再到 `msp/sample/` 找调用样例。")
    out.append("2. 第 1.1 节的符号一律不能当作“现有能力”；需要实现时按 `hal_add` 或 L3 扩展处理。")
    out.append("3. 第 2 节的结构体只能说明“设计里考虑过”，不代表流程已打通。")
    out.append("")

    # Write to the skill directory that owns this script.  Never create a
    # hard-coded path under the project: the skill may be installed globally
    # (~/.claude/skills/...), and that must not pollute the project tree.
    skill_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    dst = os.path.join(skill_dir, "references", "feature-inventory.md")
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(dst, "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")
    print("generated: %s" % dst)
    print("  media functions: implemented=%d unused=%d declared-only=%d"
          % (len(implemented), len(unused), len(declared_only)))
    print("  struct-only=%d, sdk feature keywords=%d"
          % (len(struct_only), len(feature_rows)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
