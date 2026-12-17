#!/usr/bin/env bash
# Compare a new scene with the media_front_ppl baseline and output a Markdown diff/back-port list.
# Usage: bash scripts/sync_baseline.sh <scene_name>
# Read-only operation.
set -uo pipefail

SKILL_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"
PROJ=$(resolve_proj_root) || { die_no_proj; exit 2; }
BASE_DIR="$PROJ/src/media_front_ppl"
SCENE="${1:-}"
[ -n "$SCENE" ] || { echo "usage: sync_baseline.sh <scene_name>" >&2; exit 2; }
DIR="$PROJ/src/media_$SCENE"
[ -d "$DIR" ] || { echo "ERROR: $DIR not found" >&2; exit 2; }

echo "# Baseline diff: media_$SCENE vs media_front_ppl"
echo
echo "- Generated at: $(date -Iseconds)"
echo "- Baseline: \`src/media_front_ppl\`"
echo "- Scene: \`src/media_$SCENE\`"
echo
echo "## 1. File-level diff"
echo
echo "| File | Status | Diff lines |"
echo "|---|---|---|"
for f in "$BASE_DIR"/*.c "$BASE_DIR"/*.h; do
    [ -e "$f" ] || continue
    b=$(basename "$f")
    if [ ! -e "$DIR/$b" ]; then
        echo "| $b | missing in scene | — |"
    elif cmp -s "$f" "$DIR/$b"; then
        echo "| $b | identical | 0 |"
    else
        n=$(diff -u "$f" "$DIR/$b" | wc -l)
        echo "| $b | **modified** | $n |"
    fi
done
echo
echo "## 2. Scene-only files"
echo
found=0
for f in "$DIR"/*; do
    [ -e "$f" ] || continue
    b=$(basename "$f")
    [ -e "$BASE_DIR/$b" ] && continue
    echo "- \`$b\`"
    found=1
done
[ "$found" -eq 1 ] || echo "- (none)"
echo
echo "## 3. Back-port notes"
echo
same=$(for f in "$BASE_DIR"/*.c "$BASE_DIR"/*.h; do b=$(basename "$f"); [ -e "$DIR/$b" ] && cmp -s "$f" "$DIR/$b" && echo "$b"; done)
if [ -n "$same" ]; then
    echo "The following files are identical to the baseline; baseline fixes must be synced to this scene:"
    echo
    echo '```text'
    echo "$same"
    echo '```'
else
    echo "There are no files identical to the baseline."
fi
echo
echo "> Modified files need manual judgement: differences from this feature should be kept, while other baseline fixes should be back-ported."
