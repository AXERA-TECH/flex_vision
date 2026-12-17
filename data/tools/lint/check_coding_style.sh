#!/bin/sh
# flex_vision coding-standard gate.
#
# Implements the mechanically checkable rules of the coding standard
# (coding style guide chapter 10) and the layering rules R1-R5.
#
# Enabled now (failure):
#   C1  L1-L4 own code uses APP_* base types, never AX_* base types
#   C2  function return types use APP_S32 (checked through C1)
#   C3  no tab indentation in .c/.h
#   C4  every header has an include guard
#
# Still migrating (warning, failure with --strict):
#   A1  sdk_hal public headers must not include SDK headers
#   A2  media (L2) must not include SDK headers or reference PLATFORM_*
#   A3  common (L4) must not reference PLATFORM_* / SDK_HAL_*
#
# Third-party com_rtsp_lib and the vendored common_sdk_hal trees are excluded
# from C1-C4 by design (chapter 10 preamble and 7.2).
#
# Usage: data/tools/lint/check_coding_style.sh [--strict]
set -u

ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
SRC="$ROOT/src"
STRICT=0
[ "${1:-}" = "--strict" ] && STRICT=1

OWN_DIRS="$SRC"
EXCLUDES='-g '!**/com_rtsp_lib/**' -g '!**/common_sdk_hal/**''
# Private L3 header: holds SDK types behind the neutral public headers by design.
L3_PRIV_EXCLUDE='-g !sdk_hal_internal.h'

ERRORS=0
WARNINGS=0

err()  { ERRORS=$((ERRORS + 1));  printf 'ERROR: %s\n' "$1"; }
warn() { WARNINGS=$((WARNINGS + 1)); printf 'WARN : %s\n' "$1"; }

if ! command -v rg >/dev/null 2>&1; then
    err "ripgrep (rg) not found; C1/C3/A1/A2/A3 cannot run"
    printf '\nsummary: %d error(s), %d warning(s)\n' "$ERRORS" "$WARNINGS"
    exit 1
fi

# C1: base AX types in own code
AX_BASE='\bAX_(U8|U16|U32|U64|S8|S16|S32|S64|F32|F64|BOOL|VOID|CHAR|SIZE_T|LONG|ULONG|ADDR|TRUE|FALSE|SUCCESS|FAILURE|NULL)\b'
HITS=$(rg -n "$AX_BASE" $OWN_DIRS -g '*.c' -g '*.h' $EXCLUDES $L3_PRIV_EXCLUDE 2>&1)
RG_RC=$?
if [ "$RG_RC" -gt 1 ]; then
    err "C1 rg failed (rc=$RG_RC), check not executed: $(printf '%s\n' "$HITS" | head -1)"
elif [ -n "$HITS" ]; then
    err "AX_* base types in own code (use APP_*); $(printf '%s\n' "$HITS" | wc -l) hit(s)"
    printf '%s\n' "$HITS" | head -20 | sed 's/^/       /'
else
    printf 'PASS : C1 APP_* base types in own code\n'
fi

# C3: tabs
HITS=$(rg -n '\t' $OWN_DIRS -g '*.c' -g '*.h' $EXCLUDES 2>&1)
RG_RC=$?
if [ "$RG_RC" -gt 1 ]; then
    err "C3 rg failed (rc=$RG_RC), check not executed: $(printf '%s\n' "$HITS" | head -1)"
elif [ -n "$HITS" ]; then
    err "tab indentation in C sources; $(printf '%s\n' "$HITS" | wc -l) hit(s)"
    printf '%s\n' "$HITS" | head -10 | sed 's/^/       /'
else
    printf 'PASS : C3 no tab indentation\n'
fi

# C4: include guards
GUARD_FAIL=0
for f in "$SRC"/sdk_hal/*.h "$SRC"/media_front_ppl/*.h "$SRC"/common/*.h; do
    if ! grep -q '^#ifndef _[A-Z0-9_]*_H_' "$f"; then
        err "missing include guard: ${f#$ROOT/}"
        GUARD_FAIL=$((GUARD_FAIL + 1))
    fi
done
[ "$GUARD_FAIL" -eq 0 ] && printf 'PASS : C4 include guards\n'

# A1: SDK includes in L3 public headers
# Private L3 headers (included only by sdk_hal/*.c) are exempt: they exist to hold
# SDK types and conversions behind the neutral public headers.
A1_EXCLUDE=$L3_PRIV_EXCLUDE
HITS=$(rg -n --max-depth 1 '#include [<"](ax_|common_)' "$SRC"/sdk_hal/ -g '*.h' $A1_EXCLUDE 2>&1)
RG_RC=$?
if [ "$RG_RC" -gt 1 ]; then
    err "A1 rg failed (rc=$RG_RC), check not executed: $(printf '%s\n' "$HITS" | head -1)"
elif [ -n "$HITS" ]; then
    warn "A1 sdk_hal public headers include SDK headers; $(printf '%s\n' "$HITS" | wc -l) hit(s) (mirror types pending)"
else
    printf 'PASS : A1 sdk_hal public headers are SDK-free\n'
fi

# A2: SDK/platform leakage in L2
HITS=$(rg -n -e '#include [<"]ax_' -e '\bPLATFORM_AX[0-9]+\b' -e '\bPLAT_[A-Z0-9_]+\b' \
        "$SRC"/media_front_ppl/ -g '*.c' -g '*.h' 2>&1)
RG_RC=$?
if [ "$RG_RC" -gt 1 ]; then
    err "A2 rg failed (rc=$RG_RC), check not executed: $(printf '%s\n' "$HITS" | head -1)"
elif [ -n "$HITS" ]; then
    warn "A2 media (L2) references SDK/platform internals; $(printf '%s\n' "$HITS" | wc -l) hit(s) (caps neutralization pending)"
else
    printf 'PASS : A2 media (L2) is platform-neutral\n'
fi

# A3: platform references in L4
HITS=$(rg -n -e '\bPLATFORM_AX[0-9]+\b' -e '\bSDK_HAL_' "$SRC"/common -g '*.c' -g '*.h' \
        -g '!*/com_rtsp_lib/*' -g '!**/com_path.h' 2>&1)
RG_RC=$?
if [ "$RG_RC" -gt 1 ]; then
    err "A3 rg failed (rc=$RG_RC), check not executed: $(printf '%s\n' "$HITS" | head -1)"
elif [ -n "$HITS" ]; then
    warn "A3 common (L4) references platform macros; $(printf '%s\n' "$HITS" | wc -l) hit(s) (NT migration pending)"
else
    printf 'PASS : A3 common (L4) is platform-neutral\n'
fi

printf '\nsummary: %d error(s), %d warning(s)\n' "$ERRORS" "$WARNINGS"
if [ "$ERRORS" -gt 0 ]; then
    exit 1
fi
if [ "$STRICT" -eq 1 ] && [ "$WARNINGS" -gt 0 ]; then
    exit 1
fi
exit 0
