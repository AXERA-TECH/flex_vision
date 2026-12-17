#!/usr/bin/env bash
# Corpus regression: validate + compile the regression cards.
#
# Usage:
#   bash scripts/run_corpus.sh                      # input/example/t*.yaml
#   bash scripts/run_corpus.sh <dir>                # same glob under <dir>
#   CARD_GLOB='*.yaml' bash scripts/run_corpus.sh   # every example card
#
# The default is the t*.yaml regression subset; other example cards include
# real customer cases that are not guaranteed to pass validation.
#
# For each card:
#   1. validate_input.py   (hardware-aware validation)
#   2. compile_plan.py     (deterministic plan)
#   3. check_plan.py       only when src/media_<scene> already exists
#
# This makes "coverage" measurable instead of a claim.  Add a card for every
# new recipe; a regression in the validator/compiler shows up here.
set -uo pipefail

SKILL_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"
PROJ=$(resolve_proj_root) || { die_no_proj; exit 2; }

DIR="${1:-$SKILL_DIR/input/example}"
CARD_GLOB="${CARD_GLOB:-t*.yaml}"
[ -d "$DIR" ] || { echo "ERROR: corpus dir not found: $DIR" >&2; exit 2; }

PASS=0
FAILED=0
TOTAL=0
printf '%-24s %-10s %-10s %-10s\n' "card" "validate" "compile" "check_plan"
printf '%-24s %-10s %-10s %-10s\n' "------------------------" "----------" "----------" "----------"

# shellcheck disable=SC2086  # CARD_GLOB is intentionally unquoted for glob expansion
for f in "$DIR"/$CARD_GLOB; do
    [ -e "$f" ] || continue
    TOTAL=$((TOTAL + 1))
    name=$(basename "$f" .yaml)
    scene=$(python3 -c 'import sys,yaml;print((yaml.safe_load(open(sys.argv[1])) or {}).get("scene",""))' "$f" 2>/dev/null)

    v="PASS"; c="PASS"; k="-"
    if ! python3 "$SCRIPT_DIR/validate_input.py" "$f" --quiet >/tmp/corpus_v_$name.log 2>&1; then
        v="FAIL"
    fi

    # Intent cards are valid but must be expanded by the Agent before
    # compile_plan.py; report that as EXPAND, not FAIL.
    kind=$(python3 -c '
import sys, yaml
d = yaml.safe_load(open(sys.argv[1])) or {}
intent = bool(d.get("features")) and not (d.get("vin") or d.get("links") or d.get("scenarios"))
print("intent" if intent else "full")
' "$f" 2>/dev/null)
    if [ "$kind" = "intent" ]; then
        c="EXPAND"
    else
        out="${PPL_TMP_ROOT:-$SKILL_DIR/../tmp/ppl-create}/$name"
        if ! python3 "$SCRIPT_DIR/compile_plan.py" "$f" --out "$out" --no-confirm >/tmp/corpus_c_$name.log 2>&1; then
            c="FAIL"
        fi
    fi
    if [ -n "$scene" ] && [ -d "$PROJ/src/media_$scene" ] && [ "$kind" != "intent" ]; then
        if python3 "$SCRIPT_DIR/check_plan.py" --plan "$out/plan.json" --strict \
                >/tmp/corpus_k_$name.log 2>&1; then
            k="PASS"
        else
            k="FAIL"
        fi
    fi

    if [ "$v" = "PASS" ] && { [ "$c" = "PASS" ] || [ "$c" = "EXPAND" ]; } && [ "$k" != "FAIL" ]; then
        PASS=$((PASS + 1))
    else
        FAILED=$((FAILED + 1))
    fi
    printf '%-24s %-10s %-10s %-10s\n' "$name" "$v" "$c" "$k"
done

echo
echo "corpus: $PASS/$TOTAL passed, $FAILED failed"
[ "$FAILED" -eq 0 ]
