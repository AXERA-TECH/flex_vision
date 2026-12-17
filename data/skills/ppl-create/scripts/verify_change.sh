#!/usr/bin/env bash
# Static gate: verify that a new scene satisfies the ppl-create hard constraints.
# Usage: bash scripts/verify_change.sh <scene_name>
# Exit codes: 0=all passed; 1=there are issues that must be fixed; 2=usage/environment error.
set -uo pipefail

SKILL_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"
PROJ=$(resolve_proj_root) || { die_no_proj; exit 2; }
MANIFEST="$SKILL_DIR/references/readonly.sha256"
BASE="media_front_ppl"

SCENE="${1:-}"
[ -n "$SCENE" ] || { echo "usage: verify_change.sh <scene_name>" >&2; exit 2; }
DIR="$PROJ/src/media_$SCENE"
[ -d "$DIR" ] || { echo "ERROR: $DIR not found" >&2; exit 2; }

# Refuse to compare a manifest generated in another tree: this used to produce
# dozens of false FAILs and hide the one real violation.
PROJECT_JSON="$SKILL_DIR/references/project.json"
if [ -f "$PROJECT_JSON" ]; then
    PJ_ROOT=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1])).get("project_root",""))' "$PROJECT_JSON" 2>/dev/null || true)
    # project.json stores portable relative paths; resolve them against the skill directory.
    case "$PJ_ROOT" in
        /*) ;;
        ?*) PJ_ROOT="$SKILL_DIR/$PJ_ROOT" ;;
    esac
    if [ -n "$PJ_ROOT" ] && [ "$(cd "$PJ_ROOT" 2>/dev/null && pwd)" != "$(cd "$PROJ" && pwd)" ]; then
        echo "[FAIL] fact fingerprint project root mismatch:" >&2
        echo "       facts: $PJ_ROOT" >&2
        echo "       now  : $PROJ" >&2
        echo "       run scripts/factgen.sh in this tree first" >&2
        exit 1
    fi
fi

FAIL=0
WARN=0

# Platform profile (data/skills/platforms/<chip>/profile.json). Several guards below
# encode a single platform's constraint; resolve once and gate them by chip.
PLATFORM=""
RESOLVE="$PROJ/data/skills/platforms/resolve.py"
if [ -f "$RESOLVE" ]; then
    PLATFORM=$(python3 "$RESOLVE" --platform "${FV_PLATFORM:-ax650}" 2>/dev/null \
               | awk '/^PLATFORM[[:space:]]/{print $2; exit}')
fi
[ -n "$PLATFORM" ] || PLATFORM=$(echo "${FV_PLATFORM:-ax650}" | tr 'A-Z' 'a-z' | cut -d_ -f1)
ok()   { printf '  [ OK ] %s\n' "$*"; }
bad()  { printf '  [FAIL] %s\n' "$*"; FAIL=$((FAIL+1)); }
warn() { printf '  [WARN] %s\n' "$*"; WARN=$((WARN+1)); }

echo "== 1. Scene skeleton =="
for f in media_cfg media_flow media_thread_base media_imu media_cmd media_tsync media_stereo; do
    [ -f "$DIR/$f.c" ] && ok "$f.c" || bad "missing $f.c (the Makefile selects this file name by PPL_SCENARIO)"
    [ -f "$DIR/$f.h" ] && ok "$f.h" || bad "missing $f.h"
done

echo "== 2. Build files (read-only) =="
MK="$PROJ/Makefile.dynamic"
if grep -q 'media_$(PPL_SCENARIO)/media_cfg.c' "$MK"; then
    ok "the 7 fixed files are selected automatically by PPL_SCENARIO"
else
    bad "Makefile.dynamic no longer selects the fixed files by PPL_SCENARIO; the build files must stay read-only"
fi
# Build files stay read-only for scenes (I-23).  The one sanctioned exception is
# sdk_hal_add_*.c, which Makefile.dynamic collects with a wildcard.
if grep -q 'media_$(PPL_SCENARIO)/sdk_hal_add_\*\.c' "$MK"; then
    ok "scene-local HAL supplements collected by the sdk_hal_add_*.c wildcard"
else
    warn "Makefile.dynamic has no sdk_hal_add_*.c wildcard; scene-local HAL supplements will not be compiled"
fi
extra=0
for c in "$DIR"/*.c; do
    [ -e "$c" ] || continue
    b=$(basename "$c")
    case "$b" in
        media_cfg.c|media_flow.c|media_thread_base.c|media_imu.c|media_cmd.c|media_tsync.c|media_stereo.c) continue ;;
        sdk_hal_add_*.c) ok "scene-local HAL supplement: $b"; continue ;;
    esac
    bad "extra source in the scene dir: $b (only sdk_hal_add_*.c may be added; put other code into the 7 fixed files)"
    extra=$((extra + 1))
done
[ "$extra" -eq 0 ] && ok "no unsanctioned scene sources"
# OBJS is flattened by notdir: a scene basename must not collide with sdk_hal/common.
for c in "$DIR"/*.c; do
    [ -e "$c" ] || continue
    b=$(basename "$c")
    dup=0
    [ -e "$PROJ/src/sdk_hal/$b" ] && dup=1
    [ -e "$PROJ/src/common/$b" ] && dup=1
    if [ -d "$PROJ/src/sdk_hal/common_sdk_hal" ]; then
        for ro in "$PROJ/src/sdk_hal/common_sdk_hal/$b" "$PROJ/src/sdk_hal/common_sdk_hal"/*/"$b"; do
            [ -e "$ro" ] && dup=1
        done
    fi
    if [ "$dup" -eq 1 ]; then
        bad "scene source $b reuses a read-only layer basename (OBJS is flattened by notdir)"
    fi
done
# A new scene ini must be installed by the tmp script, never through INSTALL_ETC.
# Scene inis live under the skill tmp tree; fall back to data/ini for older scenes.
TMPROOT="${PPL_TMP_ROOT:-$SKILL_DIR/../tmp/ppl-create}"
SCENE_INI=$(ls "$TMPROOT"/"$SCENE"/cfg_*"$SCENE"*.ini 2>/dev/null | head -1 || true)
[ -n "$SCENE_INI" ] || SCENE_INI=$(ls "$PROJ"/data/ini/*/cfg_*"$SCENE"*.ini 2>/dev/null | head -1 || true)
if [ -n "$SCENE_INI" ]; then
    if grep -q "$(basename "$SCENE_INI")" "$MK"; then
        bad "$(basename "$SCENE_INI") is listed in Makefile.dynamic INSTALL_ETC (build files are read-only; use the tmp script)"
    else
        ok "scene ini not registered in the Makefile"
    fi
    if [ -f "$TMPROOT/$SCENE/install_scene_ini.sh" ]; then
        ok "scene ini installed by tmp script: $TMPROOT/$SCENE/install_scene_ini.sh"
    else
        warn "no tmp install script: copy templates/install_scene_ini.sh.tmpl to $TMPROOT/$SCENE/ (do not edit INSTALL_ETC)"
    fi
fi

echo "== 3. Read-only layer unmodified =="
ALLOW="$SKILL_DIR/references/readonly-allowlist.txt"
ALLOW_PATHS=""
if [ -f "$ALLOW" ]; then
    ALLOW_PATHS=$(awk '{ sub(/#.*/, ""); gsub(/^[ \t]+|[ \t]+$/, ""); if ($0 != "") print }' "$ALLOW")
fi
if [ -f "$MANIFEST" ]; then
    if ( cd "$PROJ" && sha256sum -c "$MANIFEST" --quiet ) 2>/dev/null; then
        ok "sdk_hal / common / existing data/ini unchanged"
        echo "         (scene inis live under skills/tmp/ppl-create/<scene>/, outside this baseline)"
    else
        # Only unregistered changes are violations.  Registered backports are
        # still surfaced as WARN so they end up in the delivery report.
        CHANGED=$( ( cd "$PROJ" && sha256sum -c "$MANIFEST" --quiet ) 2>&1 \
                   | sed -n 's/^\(.*\): FAILED.*$/\1/p' | sort -u )
        REAL=0
        for f in $CHANGED; do
            if [ -n "$ALLOW_PATHS" ] && printf '%s\n' "$ALLOW_PATHS" | grep -Fxq "$f"; then
                warn "registered backport changed: $f (must be listed in the report)"
            else
                bad "read-only layer modified: $f (policy violation)"
                REAL=$((REAL + 1))
            fi
        done
        [ "$REAL" -eq 0 ] && ok "only registered backports changed"
        ( cd "$PROJ" && sha256sum -c "$MANIFEST" --quiet ) 2>&1 | grep -v ': OK$' | sed 's/^/         /'
    fi
else
    warn "missing references/readonly.sha256; run scripts/scan_repo.sh first"
fi

echo "== 4. Cross-scene references =="
# Only real includes/paths count.  A comment that mentions the baseline is not
# a dependency; flagging it made a freshly copied scene fail before pruning.
if grep -rnE '^[[:space:]]*#include[[:space:]]*[<"].*media_front_ppl' "$DIR" --include='*.c' --include='*.h' >/dev/null 2>&1; then
    bad "the scene includes the baseline directory $BASE (cross-scene include is forbidden)"
else
    ok "no cross-scene includes"
fi
for other in "$PROJ"/src/media_*/; do
    o=$(basename "$other")
    [ "$o" = "media_$SCENE" ] && continue
    [ "$o" = "$BASE" ] && continue
    if grep -rnE "^[[:space:]]*#include[[:space:]]*[<\"].*${o}" "$DIR" --include='*.c' --include='*.h' >/dev/null 2>&1; then
        bad "the scene includes another scene directory $o"
    fi
done

echo "== 5. Scene-local HAL constraints =="
shopt -s nullglob
had=0
for h in "$DIR"/sdk_hal_add_*.c "$DIR"/hal_add_*.c; do
    had=1
    b=$(basename "$h")
    # must not call sdk_hal_*_setup again (it would duplicate the existing initialization and occupy the hardware twice).
    # The scene's own sdk_hal_add_*_setup entry point is not a call into the read-only HAL, so it is excluded.
    if grep -nE 'sdk_hal_[a-z0-9_]+_setup[[:space:]]*\(' "$h" | grep -v 'sdk_hal_add_' >/dev/null 2>&1; then
        bad "$b calls sdk_hal_*_setup (duplicate initialization is forbidden; declare it in the contract and reuse the handle)"
    else
        ok "$b does not call sdk_hal_*_setup again"
    fi
    # Common library dependency hints
    for pair in AVS:lax_avs VO:lax_vo VDEC:lax_vdec IVE:lax_ive DSP:lax_dsp DMADIM:lax_dmadim DIS:lax_dis; do
        m=${pair%%:*}; lib=${pair##*:}
        if grep -q "AX_${m}_" "$h" 2>/dev/null && ! grep -q -- "$lib" "$MK"; then
            warn "$b uses AX_${m}_ but the read-only CLIB does not link $lib; request a controlled backport instead of editing the Makefile"
        fi
    done
done
[ "$had" -eq 1 ] || echo "  (no sdk_hal_add_*.c; scene-local HAL code may also live in the 7 fixed files)"

echo "== 5.1 Platform constraint guards (PC-108 / PC-111) =="
if [ "$PLATFORM" = "ax650" ]; then
    if grep -qE 'enModId[[:space:]]*=[[:space:]]*AX_ID_JENC' "$DIR"/*.c 2>/dev/null; then
        bad "PC-108: AX_ID_JENC link is NOT_SUPPORT on AX650 (0x800b0314); use software SendFrame + GetStream"
    else
        ok "PC-108: no AX_ID_JENC link"
    fi
else
    warn "PC-108 is AX650-specific; skipped for platform $PLATFORM (see platforms/$PLATFORM/rules.md)"
fi
if grep -qE 'enLinkMode[[:space:]]*=[[:space:]]*AX_UNLINK_MODE' "$DIR"/*.c 2>/dev/null; then
    bad "PC-111: AX_UNLINK_MODE is the opposite enum; write AX_LINK_MODE for a VENC UNLINK channel"
else
    ok "PC-111: enLinkMode does not use AX_UNLINK_MODE"
fi

if [ "$PLATFORM" = "ax637" ]; then
    if grep -qE 'SDK_HAL_VENC_PAYLOAD_H265' "$DIR"/*.c 2>/dev/null; then
        bad "AX637: VENC does not accept H.265 (SDK_HAL_VENC_PAYLOAD_H265); use H.264/JPEG"
    else
        ok "AX637: no H.265 encoder reference"
    fi
    if grep -qE 'sdk_hal_(skel|ives)_|media_(skel|ives)_' "$DIR"/*.c 2>/dev/null; then
        warn "AX637: scene references SKEL/IVES; the platform has neither (remove or guard)"
    else
        ok "AX637: no SKEL/IVES reference"
    fi
fi

echo "== 6. Lifecycle symmetry =="
defs=$(grep -rhoE '^(AX_S32|APP_S32)[[:blank:]]+media_[a-z0-9_]+\(' "$DIR"/*.c 2>/dev/null \
    | sed -E 's/^(AX_S32|APP_S32)[[:blank:]]+//;s/\($//' | sort -u)
for fn in $defs; do
    case "$fn" in
        *_start) stem=${fn%_start}; echo "$defs" | grep -qx "${stem}_stop" || bad "missing ${stem}_stop()" ;;
        *_setup) stem=${fn%_setup}; echo "$defs" | grep -qx "${stem}_teardown" || warn "missing ${stem}_teardown() (ignore if not defined by this scene)" ;;
    esac
done
[ "$FAIL" -eq 0 ] && ok "start/stop and setup/teardown checks completed"

echo "== 6.1 Startup order audit =="
# Threads start in media_flow_setup() before the sensor is created.  Any handle a
# thread reads must be created earlier, or captured as a pointer and re-read every
# round.  This prints the order; check_plan.py section 8 fails the build when a
# by-value thread handle is created after the first start.
FLOW="$DIR/media_flow.c"
if [ -f "$FLOW" ]; then
    grep -nE 'media_[a-z0-9_]+_start\(|sdk_hal_[a-z0-9_]+_setup\(' "$FLOW" \
        | sed 's/^/    /' | head -40
    echo "    (see check_plan.py section 8 for the hard check)"
else
    warn "media_flow.c not found; cannot audit the startup order"
fi

echo "== 7. Redundancy (dead functions) =="
# A new PPL must keep only code reachable from its data flow. Two cheap, deterministic probes:
#   7.1 static functions that are defined but never referenced anywhere in the scene;
#   7.2 exported functions that are never called from another scene .c file or src/main.c.
dead=0
static_defs=$(grep -rhoE '^static [A-Za-z_][A-Za-z0-9_ ]*[ *]([A-Za-z_][A-Za-z0-9_]*)\(' "$DIR"/*.c 2>/dev/null \
    | sed -E 's/.*[ *]([A-Za-z_][A-Za-z0-9_]*)\($/\1/' | sort -u)
for fn in $static_defs; do
    cnt=$(grep -rho "\b${fn}\b" "$DIR" --include='*.c' --include='*.h' 2>/dev/null | wc -l)
    if [ "$cnt" -le 1 ]; then
        bad "dead static function: ${fn} (defined but never referenced; delete it)"
        dead=1
    fi
done
exported_defs=$(grep -rhoE '^(AX_S32|AX_VOID|AX_U32|AX_BOOL|APP_S32|APP_VOID|APP_U32|APP_BOOL|void|int) +\*?([A-Za-z_][A-Za-z0-9_]*)\(' "$DIR"/*.c 2>/dev/null \
    | sed -E 's/^[A-Za-z_0-9]+ +\*?//; s/\($//' | sort -u)
for fn in $exported_defs; do
    cnt=$(grep -rho "\b${fn}\b" "$DIR"/*.c "$PROJ"/src/main.c 2>/dev/null | wc -l)
    if [ "$cnt" -le 1 ]; then
        bad "dead exported function: ${fn} (never called inside the scene or main.c; delete it)"
        dead=1
    fi
done
[ "$dead" -eq 0 ] && ok "no dead static/exported functions"

echo "== 8. Contract and report =="
if [ -f "$DIR/ppl_design.md" ]; then
    ok "ppl_design.md"
    grep -q 'ini_plan:' "$DIR/ppl_design.md" && ok "contract contains ini_plan" \
        || warn "contract is missing ini_plan (a new scene should generate a dedicated ini)"
    grep -q 'unsupported_params:' "$DIR/ppl_design.md" && ok "contract contains unsupported_params" \
        || warn "contract is missing unsupported_params"
    grep -q 'pruning:' "$DIR/ppl_design.md" && ok "contract contains pruning" \
        || warn "contract is missing pruning (baseline pruning is mandatory)"
else
    warn "missing ppl_design.md (design contract)"
fi
[ -f "$DIR/ppl_agent_adapt.md" ] && ok "ppl_agent_adapt.md" || warn "missing ppl_agent_adapt.md (delivery report)"

echo "== 7.2 Build state =="
BUILD_LINE=$(python3 - "$PROJ" <<'PY'
import json, os, sys
proj = sys.argv[1]
try:
    d = json.load(open(os.path.join(proj, "data", "skills", "ppl-create",
                                    "references", "project.json"), encoding="utf-8"))
except (OSError, ValueError):
    print("UNKNOWN"); raise SystemExit
b = d.get("build_state") or {}
if not b:
    print("UNKNOWN")
elif b.get("ready"):
    print("READY %s %s" % (b.get("project") or "-", b.get("msp_libs_ready")))
else:
    print("NOTREADY")
PY
)
case "$BUILD_LINE" in
    READY*)  ok "completed project build: ${BUILD_LINE#READY }" ;;
    UNKNOWN) warn "project.json has no build_state; rerun factgen (scan_repo.sh)" ;;
    *)       warn "no completed build/out project found; the PPL compile may fail until the SDK project build is completed" ;;
esac

echo "== 9. Plan conformance =="
PLAN=""
for p in "$DIR/ppl_plan.json" "${PPL_TMP_ROOT:-$SKILL_DIR/../tmp/ppl-create}/$SCENE/plan.json"; do
    [ -f "$p" ] && PLAN="$p" && break
done
if [ -n "$PLAN" ]; then
    if python3 "$SCRIPT_DIR/check_plan.py" --plan "$PLAN"; then
        ok "plan matches code/ini/Makefile (see check_plan.py output above)"
    else
        bad "plan conformance failed (see check_plan.py output above)"
    fi
else
    warn "no plan.json (run compile_plan.py, then copy plan.json into the scene)"
fi

echo "== 9.1 Link/pool fallback (no plan.json required) =="
RES=$(python3 - "$DIR" "$PROJ" "$PLATFORM" <<'PY'
import sys, re, glob, json, os
scene_dir, proj, plat = sys.argv[1:4]
text = ""
for f in glob.glob(os.path.join(scene_dir, "*.[ch]")):
    try:
        text += open(f, encoding="utf-8", errors="replace").read()
    except OSError:
        pass
# Strip C/C++ comments before inspecting link definitions.
clean = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
clean = re.sub(r"//[^\n]*", "", clean)
# A direct VIN->VENC link assigns stSrcMod.enModId = VIN and then, before any
# other stDstMod assignment, stDstMod.enModId = VENC. A normal VIN->IVPS->VENC
# pipeline has IVPS as the destination of every VIN link and must not match.
has_direct_vin_venc = bool(re.search(
    r"\.stSrcMod\.enModId\s*=\s*SDK_HAL_MOD_ID_VIN\b"
    r"(?:(?!\.stDstMod\.enModId\s*=)[\s\S])*?"
    r"\.stDstMod\.enModId\s*=\s*SDK_HAL_MOD_ID_VENC\b",
    clean,
))
if not has_direct_vin_venc:
    print("SKIP"); raise SystemExit
prof = {}
try:
    prof = json.load(open(os.path.join(proj, "data", "skills", "platforms", plat, "profile.json"),
                          encoding="utf-8"))
except OSError:
    pass
c = (prof.get("constraints") or {}).get("vin_to_venc_link") or {}
sup = str(c.get("supported", "unknown")).lower()
if sup == "unsupported":
    print("UNSUPPORTED"); raise SystemExit
if sup != "verified":
    print("UNVERIFIED"); raise SystemExit
levels = set()
for m in re.finditer(r"u32CompressLevel\s*=\s*([^;]+);", clean):
    levels.update(int(x) for x in re.findall(r"\b(\d+)u?\b", m.group(1)))
ok = ("SDK_HAL_COMPRESS_MODE_LOSSY" in clean and c.get("level") in levels)
print("OK" if ok else "FAIL")
PY
)
case "$RES" in
    OK)          ok "VIN->VENC link uses explicit LOSSY level per platform profile" ;;
    FAIL)        bad "P-31: VIN->VENC link is missing the platform's explicit LOSSY level (check profile.constraints)" ;;
    UNSUPPORTED) bad "P-31: VIN->VENC link is measured unsupported on $PLATFORM" ;;
    UNVERIFIED)  warn "P-31: VIN->VENC precondition is unverified on $PLATFORM; first-round experiment + fallback" ;;
    *)           ok "no VIN->VENC link" ;;
esac

echo
echo "Result: FAIL=$FAIL WARN=$WARN"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
