#!/usr/bin/env bash
# 把 data/skills 下的 skill 安装到 ~/.claude/skills/<frontmatter name>。
#
# 目录名与 skill 的 name 不一定相同(如 board_ai_test/ -> telnet-device-debug)，
# 这里统一以 SKILL.md 里的 name 作为安装目录，避免两处名字不一致。
#
# 用法:
#   bash install.sh                 # 默认安装 board_ai_test(其他 skill 的公共底座)
#   bash install.sh board_ai_test ppl-create
#   bash install.sh --copy board_ai_test    # 复制而不是软链
#   bash install.sh --force board_ai_test   # 覆盖已有安装(先备份为 .bak.<时间>)
set -eu

SRC_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
DEST_ROOT="$HOME/.claude/skills"
MODE=symlink
FORCE=0
SKILLS=()

for a in "$@"; do
    case "$a" in
        --copy)  MODE=copy ;;
        --force) FORCE=1 ;;
        -h|--help) sed -n '2,11p' "$0"; exit 0 ;;
        *) SKILLS+=("$a") ;;
    esac
done
[ ${#SKILLS[@]} -gt 0 ] || SKILLS=(board_ai_test)

fail=0
for s in "${SKILLS[@]}"; do
    src="$SRC_ROOT/$s"
    if [ ! -f "$src/SKILL.md" ]; then
        echo "ERROR: $src/SKILL.md 不存在" >&2
        fail=1; continue
    fi
    name=$(sed -n 's/^name:[[:space:]]*//p' "$src/SKILL.md" | head -1 | tr -d '\r')
    if [ -z "$name" ]; then
        echo "ERROR: $src/SKILL.md 缺少 name: 字段" >&2
        fail=1; continue
    fi
    dest="$DEST_ROOT/$name"
    if [ -L "$dest" ] && [ "$(readlink -f "$dest")" = "$(readlink -f "$src")" ]; then
        echo "skip  $name (已指向 $src)"
        continue
    fi
    if [ -e "$dest" ] || [ -L "$dest" ]; then
        if [ "$FORCE" -ne 1 ]; then
            echo "WARN  $dest 已存在，跳过(如需覆盖加 --force)" >&2
            fail=1; continue
        fi
        backup="$dest.bak.$(date +%Y%m%d_%H%M%S)"
        mv "$dest" "$backup"
        echo "backup $dest -> $backup"
    fi
    mkdir -p "$DEST_ROOT"
    if [ "$MODE" = copy ]; then
        cp -a "$src" "$dest"
        echo "copy  $s -> $dest"
    else
        ln -s "$src" "$dest"
        echo "link  $s -> $dest"
    fi
done

exit "$fail"
