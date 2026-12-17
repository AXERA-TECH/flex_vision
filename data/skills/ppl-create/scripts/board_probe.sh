#!/usr/bin/env bash
# Probe the board through the sibling board_ai_test skill.
#
# Usage:
#   bash scripts/board_probe.sh <board_ip> [--scene <scene>] [--tag <label>]
#
# It does NOT deploy anything; it only runs the standard /proc checks:
#   /proc/ax_proc/vin/statistics   dev / pipe / chn counters
#   /proc/ax_proc/ivps             IVPS grp / chn counters
#   /proc/ax_proc/venc             VENC (and JENC) counters
#   /proc/ax_proc/jenc             optional JPEG encoder counters
#
# Password: export TELNET_PASS=<板端口令> (or pass --pass to device.py).
# Do not put the password in any file that may be committed.
set -uo pipefail

SKILL_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
DEV="$SKILL_DIR/../board_ai_test/device.py"

IP="${1:-}"
[ -n "$IP" ] || { echo "usage: board_probe.sh <board_ip> [--scene <scene>] [--tag <label>]" >&2; exit 2; }
shift || true

SCENE=""
TAG="probe"
while [ $# -gt 0 ]; do
    case "$1" in
        --scene) SCENE="${2:-}"; shift 2 ;;
        --tag)   TAG="${2:-}"; shift 2 ;;
        *) shift ;;
    esac
done

[ -f "$DEV" ] || { echo "ERROR: board_ai_test/device.py not found: $DEV" >&2; exit 2; }

CMD='echo "=== uname ==="; uname -a; \
echo "=== vin ==="; cat /proc/ax_proc/vin/statistics 2>/dev/null; \
echo "=== ivps ==="; cat /proc/ax_proc/ivps 2>/dev/null; \
echo "=== venc ==="; cat /proc/ax_proc/venc 2>/dev/null; \
echo "=== jenc ==="; cat /proc/ax_proc/jenc 2>/dev/null; \
echo "=== flex_vision ps ==="; ps | grep flex_vision | grep -v grep; true'

if [ -n "$SCENE" ]; then
    OUT_DIR="${PPL_TMP_ROOT:-$SKILL_DIR/../tmp/ppl-create}/$SCENE"
    mkdir -p "$OUT_DIR"
    OUT="$OUT_DIR/board_${TAG}.log"
    echo "board probe: $IP -> $OUT"
    python3 "$DEV" --host "$IP" run "$CMD" | tee "$OUT"
    rc=${PIPESTATUS[0]}
    echo
    echo "saved: $OUT"
    exit "$rc"
else
    python3 "$DEV" --host "$IP" run "$CMD"
fi
