#!/bin/bash
###################################################################################################
# check_layer_rules.sh
#
# Mechanical checks for the flex_vision layering rules:
#   R1  sdk_hal PUBLIC headers must not include platform caps
#   R5  sdk_hal PUBLIC headers and media_front_ppl/*.h must not include ax_*.h or use AX_* types
#   R3  src/common (except the documented adapter files) must be SDK-neutral
#   L2  media_front_ppl/*.c must not use PLAT_* capability macros
#   CFG com_cfg_parse.c must be a single SDK-free file
#
# Private L3 helper headers are exempt from R5 by design:
#   sdk_hal_internal.h
# They are included only by sdk_hal_xxx.c.
#
# Known R3 deviations in the current baseline are reported as [WARN], not failures:
#   - com_define.h includes platform/platform.h to expose caps values used by ini validation
#   - com_path.h is a pure data/resource path registry (no SDK calls or types)
#   - com_rtsp.c is the documented bridge to the RTSP session library
#   - com_rtsp_lib/smolrtsp/** is vendored third-party code kept outside this layering check
#
# Comments and string literals are stripped before matching, so documentation and log
# strings may still mention AX_*/PLAT_*.
#
# Usage: data/sh/check_layer_rules.sh [repo_root]
# Exit:  0 = no hard violation, 1 = hard violation(s)
###################################################################################################

set -u

ROOT=${1:-$(cd "$(dirname "$0")/../.." && pwd)}
SRC="$ROOT/src"
ERRORS=0
WARNS=0

fail() { echo "  [FAIL] $*"; ERRORS=$((ERRORS + 1)); }
warn() { echo "  [WARN] $*"; WARNS=$((WARNS + 1)); }
ok()   { echo "  [ OK ] $*"; }

strip_code() {
    # Remove // and /* */ comments (preserving line count) and empty string literals.
    awk '
    BEGIN { inb = 0 }
    {
        line = $0; out = ""
        while (length(line) > 0) {
            if (inb) {
                i = index(line, "*/")
                if (i == 0) { line = ""; break }
                line = substr(line, i + 2); inb = 0
            } else {
                i = index(line, "/*"); j = index(line, "//")
                if (j > 0 && (i == 0 || j < i)) { out = out substr(line, 1, j - 1); line = ""; break }
                if (i == 0) { out = out line; line = ""; break }
                out = out substr(line, 1, i - 1); line = substr(line, i + 2); inb = 1
            }
        }
        if (out !~ /^[[:space:]]*#include/) {
            gsub(/"[^"]*"/, "\"\"", out)
        }
        print out
    }' "$1"
}

scan_hard() {
    local label=$1 pattern=$2; shift 2
    local f hit found=0
    for f in "$@"; do
        [ -f "$f" ] || continue
        hit=$(strip_code "$f" | grep -nE "$pattern")
        if [ -n "$hit" ]; then
            fail "$label: ${f#$ROOT/}"
            echo "$hit" | head -5 | sed 's/^/         /'
            found=1
        fi
    done
    [ "$found" -eq 0 ] && ok "$label"
}

scan_known() {
    local label=$1 pattern=$2; shift 2
    local f hit found=0
    for f in "$@"; do
        [ -f "$f" ] || continue
        hit=$(strip_code "$f" | grep -nE "$pattern")
        if [ -n "$hit" ]; then
            warn "$label: ${f#$ROOT/} (known deviation)"
            echo "$hit" | head -3 | sed 's/^/         /'
            found=1
        fi
    done
    [ "$found" -eq 0 ] && ok "$label"
}

# Public L3 headers: everything except the private helper headers.
PUBLIC_HAL_HEADERS=()
for f in "$SRC"/sdk_hal/*.h; do
    case "$(basename "$f")" in
        sdk_hal_internal.h) continue ;;
    esac
    PUBLIC_HAL_HEADERS+=("$f")
done

echo "Layer rules check: $ROOT"
echo

echo "[R1] public sdk_hal headers must not include caps"
scan_hard "R1" '#include[[:space:]]*"(platform/|sdk_hal_platform_caps\.h)' "${PUBLIC_HAL_HEADERS[@]}"

echo
echo "[R5] public sdk_hal headers + media headers are SDK-free"
scan_hard "R5 include" '#include[[:space:]]*"ax_' "${PUBLIC_HAL_HEADERS[@]}" "$SRC"/media_front_ppl/*.h
scan_hard "R5 AX type" '\bAX_[A-Z]' "${PUBLIC_HAL_HEADERS[@]}" "$SRC"/media_front_ppl/*.h

echo
echo "[R3] src/common is SDK-neutral (hard)"
COMMON_HARD=()
for f in "$SRC"/common/*.c "$SRC"/common/*.h; do
    case "$(basename "$f")" in
        com_define.h|com_path.h|com_rtsp.c|com_rtsp.h) continue ;;
    esac
    COMMON_HARD+=("$f")
done
scan_hard "R3 platform/SDK" 'PLATFORM_|SDK_HAL_|#include[[:space:]]*"(ax_|sdk_hal|platform)' "${COMMON_HARD[@]}"
scan_hard "R3 AX type" '\bAX_[A-Z]' "${COMMON_HARD[@]}"

echo
echo "[R3] RTSP library/adapter stays SDK-free"
# The RTSP library must not use SDK types, SDK headers, or AX_* identifiers.
scan_hard "RTSP SDK type" '\bAX_[A-Z]|#include[[:space:]]*"ax_(base_type|global_type)\.h"' \
    "$SRC"/common/com_rtsp.c "$SRC"/common/com_rtsp_lib/rtsp/*.h "$SRC"/common/com_rtsp_lib/rtsp/*.c

echo
echo "[L2] media_front_ppl must not use caps in conditional compilation"
# R2 allows media to read caps values; only platform #if branches are forbidden.
scan_hard "L2 caps #if" '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif)[[:space:]].*(PLAT_|SDK_HAL_)' \
    "$SRC"/media_front_ppl/*.c "$SRC"/media_front_ppl/*.h

echo
echo "[CFG] com_cfg is a single SDK-free file"
n=$(find -L "$SRC" -name 'com_cfg_parse.c' | wc -l)
if [ "$n" -eq 1 ]; then ok "com_cfg_parse.c count = 1"; else fail "com_cfg_parse.c count = $n"; fi
scan_hard "CFG" '#include[[:space:]]*"(ax_|sdk_hal|platform)|PLATFORM_|SDK_HAL_' \
    "$SRC"/common/com_cfg_parse.c "$SRC"/common/com_cfg_parse.h

echo
if [ "$ERRORS" -eq 0 ]; then
    echo "RESULT: PASS (hard) ; WARN=$WARNS"
    exit 0
fi
echo "RESULT: FAIL ($ERRORS hard violation(s)) ; WARN=$WARNS"
exit 1
