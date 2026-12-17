#!/usr/bin/env bash
# Probe the flex_vision project root and report it in machine-readable form.
#
# Why: the skill may be installed in-project (<root>/data/skills/<skill>/) or globally
# (~/.claude/skills/<skill>/). In the global case the project root cannot be derived from
# the skill location, so the caller must ask the user. This script makes that decision
# deterministic instead of guessing.
#
# Usage:
#   bash scripts/probe_proj.sh                  # auto-detect
#   bash scripts/probe_proj.sh <candidate>      # try a user-supplied path first
#
# Output (stdout):
#   ROOT=<path>
#   SOURCE=<arg | arg-walkup | env | env-walkup | skill | cwd>
# or:
#   NOT_FOUND
#   SEARCHED=<pwd>
#
# Exit: 0 found / 3 not found (caller should ask the user for the project root)
set -uo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"


# Build-state probe: reuse an already-built SDK project instead of asking the
# user for a model at every PPL run.  Read-only; failure never blocks the probe.
_fv_emit_build() {
    local root=$1 py="$SCRIPT_DIR/detect_build.py"
    [ -f "$py" ] || return 0
    python3 "$py" --root "$root" --platform "${FV_PLATFORM:-}" 2>/dev/null || true
}

# $1 = candidate path (project root or any path inside it), $2 = source label suffix
_try_cand() {
    local cand=${1:-} src=${2:-} p
    [ -n "$cand" ] || return 1
    cand=$(cd "$cand" 2>/dev/null && pwd) || return 1
    if _fv_is_proj "$cand"; then
        printf 'ROOT=%s\nSOURCE=%s\n' "$cand" "$src"
        _fv_emit_build "$cand"
        return 0
    fi
    if p=$(_fv_walk_up "$cand"); then
        printf 'ROOT=%s\nSOURCE=%s-walkup\n' "$p" "$src"
        _fv_emit_build "$p"
        return 0
    fi
    return 1
}

_try_cand "${1:-}" arg && exit 0
_try_cand "${FLEX_VISION_ROOT:-}" env && exit 0

if p=$(resolve_proj_root); then
    skill_root=$(cd "$SCRIPT_DIR/../../../.." 2>/dev/null && pwd)
    printf 'ROOT=%s\n' "$p"
    if [ -n "$skill_root" ] && [ "$p" = "$skill_root" ]; then
        printf 'SOURCE=skill\n'
    else
        printf 'SOURCE=cwd\n'
    fi
    _fv_emit_build "$p"
    exit 0
fi

printf 'NOT_FOUND\n'
printf 'SEARCHED=%s\n' "$(pwd)"
printf 'NEXT=ask the user for the flex_vision project root (needs src/media_front_ppl/ and Makefile.dynamic)\n' >&2
exit 3
