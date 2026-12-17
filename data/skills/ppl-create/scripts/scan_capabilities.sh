#!/usr/bin/env bash
# Generate references/capability-matrix.md:
#   SDK modules (msp/out/include/ax_*_api.h)
#   × whether an sdk_hal wrapper already exists
#   × reference samples (AX_<MODULE>_ calls in msp/sample)
# Read-only operation.
set -uo pipefail

SKILL_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"
PROJ=$(resolve_proj_root) || { die_no_proj; exit 2; }
ROOT=$(resolve_repo_root "$PROJ")
INC="$ROOT/msp/out/include"
SAMPLES="$ROOT/msp/sample"
OUT="$SKILL_DIR/references/capability-matrix.md"

# Emit portable relative paths only (no home directory, no machine-specific tree name).
INC_REL=${INC#"$ROOT"/}
SAMPLES_REL=${SAMPLES#"$ROOT"/}
SKILL_REL=${SKILL_DIR#"$PROJ"/}

mkdir -p "$SKILL_DIR/references"
[ -d "$INC" ] || { echo "ERROR: $INC not found" >&2; exit 1; }

# SDK module -> existing wrapper (empty means not wrapped)
wrapper_of() {
    case "$1" in
        sys|base)                 echo "sdk_hal_base" ;;
        vin|isp|isp_3a|isp_iq|mipi_rx) echo "sdk_hal_sensor / common_sdk_hal" ;;
        ivps)                     echo "sdk_hal_ivps (+ multigridedisp)" ;;
        venc)                     echo "sdk_hal_venc" ;;
        skel|engine)              echo "sdk_hal_skel" ;;
        ives)                     echo "sdk_hal_ives" ;;
        rgn)                      echo "sdk_hal_rgn" ;;
        stereo)                   echo "sdk_hal_stereo" ;;
        ai|ao|aenc|adec)          echo "sdk_hal_audio" ;;
        nt_ctrl|nt_stream)        echo "sdk_hal_nt" ;;
        *)                        echo "" ;;
    esac
}

sample_refs() {
    local mod="$1" upper
    upper=$(echo "$mod" | tr '[:lower:]' '[:upper:]')
    grep -rl "AX_${upper}_" "$SAMPLES" --include='*.c' --include='*.cpp' 2>/dev/null \
        | grep -v "/flex_vision/" \
        | sed "s#^$SAMPLES/##" | awk -F/ '{print $1}' | sort -u | head -3 | tr '\n' ' '
}

{
printf '# capability-matrix (auto-generated; do not edit by hand)\n\n'
printf -- '- Generated at: %s\n' "$(date -Iseconds)"
printf -- '- SDK header directory: `%s` (relative to the code repository root)\n' "$INC_REL"
printf -- '- Reference sample directory: `%s` (relative to the code repository root)\n' "$SAMPLES_REL"
printf -- '- Regenerate: `bash %s/scripts/scan_capabilities.sh` (run from the project root)\n\n' "$SKILL_REL"
cat <<'EOF'
> Interpretation rules:
> - **Wrapper not empty** → prefer reusing the existing sdk_hal interface (T0/T1).
> - **Wrapper empty** → call the SDK directly from the media layer inside one of the scene's 6 fixed files (T2; no new `.c`, no Makefile edits).
> - The Sample column only means "a reference implementation exists"; it does not mean it can be copied directly. Always check it against the current header prototypes first.
> - This table is **module-level**. For feature-level facts (declared-only symbols, PIP, flash/trigger/shutter APIs, runtime commands), read `references/feature-inventory.md`.

| SDK module | Header | Existing wrapper | Reference sample |
|---|---|---|---|
EOF

for h in "$INC"/ax_*_api.h; do
    [ -e "$h" ] || continue
    mod=$(basename "$h" | sed 's/^ax_//;s/_api\.h$//')
    w=$(wrapper_of "$mod")
    [ -n "$w" ] || w="**not wrapped**"
    s=$(sample_refs "$mod")
    [ -n "$s" ] || s="—"
    printf '| %s | `%s` | %s | %s |\n' "$mod" "$(basename "$h")" "$w" "$s"
done

cat <<'EOF'

## Usage notes

1. A `**not wrapped**` module does not mean "cannot be done"; it means "there is no ready-made safe wrapper": read the reference sample first, then
   implement it inside one of the scene's 6 fixed files (`media_thread_base.c` / `media_cfg.c`) following the house style, and preserve the original SDK error codes. Do not add a new `.c` and do not edit the Makefiles.
2. For an already-wrapped module, if the configuration/flow does not satisfy the requirement, **do not change sdk_hal**; compose its public interfaces inside `hal_add`,
   or raise a promotion proposal in the report.
3. Headers are the only evidence that an API exists; samples are only for understanding the call order.
EOF
} > "$OUT"

echo "generated: $OUT ($(grep -c '^| ' "$OUT") rows)"
