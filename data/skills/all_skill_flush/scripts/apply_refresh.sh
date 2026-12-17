#!/usr/bin/env bash
# Mechanical refresh of the application skills after a baseline change.
#
# Only regenerates what is safe to regenerate:
#   * ppl-create/references/repo-map.md, readonly.sha256, project.json
#   * ppl-create/references/capability-matrix.md (+ related scan outputs)
# It never overwrites a skill's own input/*.ini template and never touches project sources.
#
# Usage: apply_refresh.sh <flex_vision_root> [--no-readonly-refresh]
# Exit: 0 all steps OK/SKIP; 1 at least one step FAILED (later steps still run).
set -uo pipefail

ROOT=${1:-}
if [ -z "$ROOT" ] || [ ! -d "$ROOT/src/media_front_ppl" ] || [ ! -f "$ROOT/Makefile.dynamic" ]; then
    echo "usage: $0 <flex_vision_root> [--no-readonly-refresh]" >&2
    exit 2
fi
ROOT=$(cd "$ROOT" && pwd)
SKILLS="$ROOT/data/skills"
FLUSH="$SKILLS/all_skill_flush"
STATE="$FLUSH/state"
REFRESH_RO=1
[ "${2:-}" = "--no-readonly-refresh" ] && REFRESH_RO=0

FAIL=0
run() {  # run <label> <cmd...>
    local label=$1; shift
    if "$@" >/tmp/flush_step.$$ 2>&1; then
        echo "[RUN ] $label"
        sed 's/^/       /' /tmp/flush_step.$$ | tail -3
        rm -f /tmp/flush_step.$$
    else
        echo "[FAIL] $label"
        sed 's/^/       /' /tmp/flush_step.$$ | tail -8
        rm -f /tmp/flush_step.$$
        FAIL=$((FAIL + 1))
    fi
}
skip() { echo "[SKIP] $*"; }

mkdir -p "$STATE/backup"
GI="$FLUSH/.gitignore"
if [ ! -f "$GI" ]; then
    printf 'state/\n' > "$GI"
    echo "[RUN ] wrote $GI (state/ ignored)"
fi

# 1. ppl-create: repository map + read-only fingerprint
SCAN_REPO="$SKILLS/ppl-create/scripts/scan_repo.sh"
if [ -f "$SCAN_REPO" ]; then
    if [ "$REFRESH_RO" -eq 1 ]; then
        run "ppl-create scan_repo.sh --refresh-readonly" \
            env FLEX_VISION_ROOT="$ROOT" bash "$SCAN_REPO" --refresh-readonly
    else
        skip "scan_repo.sh --refresh-readonly (disabled)"
    fi
else
    skip "ppl-create/scripts/scan_repo.sh (missing)"
fi

# 2. ppl-create: capability matrix / feature inventory
SCAN_CAP="$SKILLS/ppl-create/scripts/scan_capabilities.sh"
if [ -f "$SCAN_CAP" ]; then
    run "ppl-create scan_capabilities.sh" \
        env FLEX_VISION_ROOT="$ROOT" bash "$SCAN_CAP"
else
    skip "ppl-create/scripts/scan_capabilities.sh (missing)"
fi

# 3. Template INI drift (report only; the skill templates may be intentionally trimmed)
for f in "$SKILLS/modify-ini/input/cfg_template.ini" \
         "$SKILLS/sensor-adapt/input/cfg_template.ini"; do
    [ -f "$f" ] || { skip "$(basename "$(dirname "$(dirname "$f")")") template (missing)"; continue; }
    base=$(ls "$ROOT"/data/ini/*/"$(basename "$f")" 2>/dev/null | head -1 || true)
    if [ -n "$base" ] && [ -f "$base" ]; then
        if cmp -s "$f" "$base"; then
            echo "[OK  ] template $(basename "$(dirname "$(dirname "$f")")")/input/$(basename "$f") matches data/ini"
        else
            echo "[WARN] template $(basename "$(dirname "$(dirname "$f")")")/input/$(basename "$f") differs from data/ini/$(basename "$f") (not overwritten)"
        fi
    else
        echo "[OK  ] template $(basename "$(dirname "$(dirname "$f")")")/input/$(basename "$f") has no data/ini counterpart"
    fi
done

# 4. Skills that are absent: report, do not recreate
for s in modify-ini ppl-create sensor-adapt; do
    [ -d "$SKILLS/$s" ] || echo "[WARN] skill '$s' not found under data/skills/"
done

echo
if [ "$FAIL" -eq 0 ]; then
    echo "[DONE] mechanical refresh OK"
    exit 0
fi
echo "[DONE] $FAIL step(s) failed; fix them before trusting the refreshed references"
exit 1
