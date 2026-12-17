#!/bin/bash
###################################################################################################
# check_platform_consistency.sh
#
# Enforce the platform-layer rule:
#   every platform under src/sdk_hal/platform/<chip>/ must expose EXACTLY the same set of
#   capability macros (platform_caps.h) and build variables (platform.mk).
#   Values may differ (or be intentionally invalid/zero); names and structure may not.
#
# Checks:
#   1. each platform directory has both platform_caps.h and platform.mk
#   2. the #define name set of platform_caps.h is identical across platforms
#   3. the PLATFORM_* variable name set of platform.mk is identical across platforms
#   4. no duplicate #define in a caps file
#   5. caps files stay SDK-neutral (no AX_* token, no ax_*.h include)
#   6. platform.h dispatches every platform directory
#
# Usage: data/sh/check_platform_consistency.sh [src/sdk_hal/platform]
# Exit:  0 = consistent, 1 = violation(s) found
###################################################################################################

set -u

ROOT_DIR=$(cd "$(dirname "$0")/../.." && pwd)
PLAT_DIR=${1:-"$ROOT_DIR/src/sdk_hal/platform"}
REF_PLATFORM=${PLATFORM_REF:-ax650}

if [ ! -d "$PLAT_DIR" ]; then
    echo "ERROR: platform directory not found: $PLAT_DIR"
    exit 1
fi

mapfile -t PLATFORMS < <(find "$PLAT_DIR" -mindepth 2 -maxdepth 2 -name platform_caps.h \
                         -printf '%h\n' | xargs -n1 basename | sort)
if [ ${#PLATFORMS[@]} -eq 0 ]; then
    echo "ERROR: no platform_caps.h found under $PLAT_DIR"
    exit 1
fi

ERRORS=0
err() { echo "  [FAIL] $*"; ERRORS=$((ERRORS + 1)); }
ok()  { echo "  [ OK ] $*"; }

caps_macros() {
    # #define NAME [value] -> NAME ; ignores #define with arguments/empty
    grep -E '^[[:space:]]*#[[:space:]]*define[[:space:]]+[A-Za-z_][A-Za-z0-9_]*' "$1" \
        | awk '{print $2}' | sort -u
}

mk_vars() {
    # PLATFORM_XXX := / += -> PLATFORM_XXX
    grep -oE '^[[:space:]]*PLATFORM_[A-Z0-9_]+' "$1" | tr -d ' ' | sort -u
}

strip_comments() {
    # Remove // and /* */ comments while preserving line numbers, so the
    # SDK-neutral check does not flag explanatory text.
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
        print out
    }' "$1"
}

echo "Platform consistency check"
echo "  directory : $PLAT_DIR"
echo "  platforms : ${PLATFORMS[*]}"
echo "  reference : $REF_PLATFORM"
echo

# ---- 1. required files -------------------------------------------------------
echo "[1] required files"
for p in "${PLATFORMS[@]}"; do
    for f in platform_caps.h platform.mk; do
        if [ -f "$PLAT_DIR/$p/$f" ]; then
            ok "$p/$f"
        else
            err "$p/$f missing"
        fi
    done
done

# ---- 4. duplicate #define ----------------------------------------------------
echo
echo "[2] duplicate #define in platform_caps.h"
for p in "${PLATFORMS[@]}"; do
    f="$PLAT_DIR/$p/platform_caps.h"
    [ -f "$f" ] || continue
    dup=$(caps_macros "$f" | uniq -d)
    if [ -n "$dup" ]; then
        err "$p/platform_caps.h duplicate: $(echo "$dup" | tr '\n' ' ')"
    else
        ok "$p/platform_caps.h"
    fi
done

# ---- 2. caps macro name set -------------------------------------------------
echo
echo "[3] platform_caps.h macro-name set"
REF_CAPS="$PLAT_DIR/$REF_PLATFORM/platform_caps.h"
if [ ! -f "$REF_CAPS" ]; then
    err "reference caps not found: $REF_CAPS"
else
    caps_macros "$REF_CAPS" > /tmp/plat_ref_caps.txt
    for p in "${PLATFORMS[@]}"; do
        [ "$p" = "$REF_PLATFORM" ] && continue
        caps_macros "$PLAT_DIR/$p/platform_caps.h" > /tmp/plat_cur_caps.txt
        missing=$(comm -23 /tmp/plat_ref_caps.txt /tmp/plat_cur_caps.txt)
        extra=$(comm -13 /tmp/plat_ref_caps.txt /tmp/plat_cur_caps.txt)
        if [ -n "$missing" ] || [ -n "$extra" ]; then
            [ -n "$missing" ] && err "$p/platform_caps.h missing: $(echo "$missing" | tr '\n' ' ')"
            [ -n "$extra" ]   && err "$p/platform_caps.h extra: $(echo "$extra" | tr '\n' ' ')"
        else
            ok "$p/platform_caps.h matches $REF_PLATFORM"
        fi
    done
fi

# ---- 3. platform.mk variable name set ---------------------------------------
echo
echo "[4] platform.mk PLATFORM_* variable-name set"
REF_MK="$PLAT_DIR/$REF_PLATFORM/platform.mk"
if [ ! -f "$REF_MK" ]; then
    err "reference platform.mk not found: $REF_MK"
else
    mk_vars "$REF_MK" > /tmp/plat_ref_mk.txt
    for p in "${PLATFORMS[@]}"; do
        [ "$p" = "$REF_PLATFORM" ] && continue
        mk_vars "$PLAT_DIR/$p/platform.mk" > /tmp/plat_cur_mk.txt
        missing=$(comm -23 /tmp/plat_ref_mk.txt /tmp/plat_cur_mk.txt)
        extra=$(comm -13 /tmp/plat_ref_mk.txt /tmp/plat_cur_mk.txt)
        if [ -n "$missing" ] || [ -n "$extra" ]; then
            [ -n "$missing" ] && err "$p/platform.mk missing: $(echo "$missing" | tr '\n' ' ')"
            [ -n "$extra" ]   && err "$p/platform.mk extra: $(echo "$extra" | tr '\n' ' ')"
        else
            ok "$p/platform.mk matches $REF_PLATFORM"
        fi
    done
fi

# ---- 5. caps SDK-neutral ----------------------------------------------------
echo
echo "[5] platform_caps.h SDK-neutral"
for p in "${PLATFORMS[@]}"; do
    f="$PLAT_DIR/$p/platform_caps.h"
    [ -f "$f" ] || continue
    hit=$(strip_comments "$f" | grep -nE '\bAX_[A-Z]|#[[:space:]]*include[[:space:]]*"ax_')
    if [ -n "$hit" ]; then
        err "$p/platform_caps.h contains SDK symbol/include:"
        echo "$hit" | sed 's/^/         /'
    else
        ok "$p/platform_caps.h"
    fi
done

# ---- 6. platform.h dispatch -------------------------------------------------
echo
echo "[6] platform.h dispatch"
for p in "${PLATFORMS[@]}"; do
    macro="PLATFORM_$(echo "$p" | tr '[:lower:]' '[:upper:]')"
    if grep -qE "defined\($macro\)" "$PLAT_DIR/platform.h"; then
        ok "$macro"
    else
        err "platform.h has no branch for $macro"
    fi
done

echo
if [ "$ERRORS" -eq 0 ]; then
    echo "RESULT: PASS (all platforms expose the same caps/build surface)"
    exit 0
fi
echo "RESULT: FAIL ($ERRORS violation(s))"
exit 1
