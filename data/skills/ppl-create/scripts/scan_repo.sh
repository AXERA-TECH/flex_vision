#!/usr/bin/env bash
# Generate references/repo-map.md and references/readonly.sha256.
# Read-only: does not modify project sources or INI files.
set -uo pipefail

SKILL_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"
PROJ=$(resolve_proj_root) || { die_no_proj; exit 2; }
ROOT=$(resolve_repo_root "$PROJ")
OUT="$SKILL_DIR/references/repo-map.md"
MANIFEST="$SKILL_DIR/references/readonly.sha256"

# Everything written into the generated facts is relative, so the files stay portable across
# checkouts and machines: no absolute home directory and no machine-specific tree name.
PROJ_REL_FROM_SKILL=$(python3 -c 'import os,sys;print(os.path.relpath(sys.argv[1],sys.argv[2]))' "$PROJ" "$SKILL_DIR")
PROJ_REL=${PROJ#"$ROOT"/}
SKILL_REL=${SKILL_DIR#"$PROJ"/}

# ---------------------------------------------------------------------------
# Build-surface probe.
# The skill must not assume a wildcard or an SDK capability that this checkout
# does not have.  These facts drive how a scene may add sources / taps.
# ---------------------------------------------------------------------------
PLATFORM_KIND="${FV_PLATFORM:-}"
# Only auto-detect AX637 when the caller did not name a platform: the ax650/ax615
# trees share this source via symlinks, so a blind config.mk probe would wrongly
# stamp every snapshot as ax637.
if [ -z "$PLATFORM_KIND" ] && [ -f "$ROOT/build/scripts/config.mk" ]; then
    PLATFORM_KIND=ax637
fi
: "${PLATFORM_KIND:=unknown}"

SCENE_EXTRA=false
grep -qF 'sdk_hal_add_*.c' "$PROJ/Makefile.dynamic" 2>/dev/null && SCENE_EXTRA=true

DATA_DRIVEN=false
grep -Rqs '^\[path0\]' "$PROJ/data/ini" 2>/dev/null && DATA_DRIVEN=true

AX_ENGINE=false
if [ "$PLATFORM_KIND" != "unknown" ] && [ -f "$PROJ/src/sdk_hal/platform/$PLATFORM_KIND/platform.mk" ]; then
    grep -qs -- '-lax_engine' "$PROJ/src/sdk_hal/platform/$PLATFORM_KIND/platform.mk" && AX_ENGINE=true
else
    grep -Rqs -- '-lax_engine' "$PROJ/src/sdk_hal/platform" 2>/dev/null && AX_ENGINE=true
fi

mkdir -p "$SKILL_DIR/references"
command -v rg >/dev/null 2>&1 || { echo "ERROR: rg not found" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Version fingerprint.
# The old manifest had no project/version binding: a manifest generated in one
# tree produced dozens of false FAILs in another.  project.json is the guard
# verify_change.sh reads before running sha256sum -c.
# ---------------------------------------------------------------------------
PROJECT_JSON="$SKILL_DIR/references/project.json"
GIT_REV=$(git -C "$PROJ" rev-parse HEAD 2>/dev/null || echo "unknown")
GIT_BRANCH=$(git -C "$PROJ" rev-parse --abbrev-ref HEAD 2>/dev/null || echo "unknown")
NOW=$(date -Iseconds)
# The SDK tree that will actually be built may differ from the repository root when
# several trunks share one flex_vision source (ax650/ax615/ax637 symlinks).  FV_SDK_ROOT
# lets the caller name it; otherwise probe the known version-file layouts.
SDK_ROOT="${FV_SDK_ROOT:-$ROOT}"
SDK_VERSION=$(sed -n 's/^SDK_VERSION=//p' "$SDK_ROOT/build/version.mak" 2>/dev/null | head -1)
[ -n "$SDK_VERSION" ] || SDK_VERSION=$(sed -n 's/^SDK_VERSION=//p' "$ROOT/build/version.mak" 2>/dev/null | head -1)
if [ -z "$SDK_VERSION" ]; then
    for f in "$SDK_ROOT"/build/version/*.mk "$ROOT"/build/version/*.mk; do
        [ -f "$f" ] || continue
        SDK_VERSION=$(sed -n 's/^SDK_VERSION=//p' "$f" 2>/dev/null | head -1)
        [ -n "$SDK_VERSION" ] && break
    done
fi
: "${SDK_VERSION:=unknown}"

# Build state: lets ppl-create reuse a completed project build instead of asking
# for a model.  detect_build.py is read-only and always exits 0.
BUILD_STATE_JSON=$(python3 "$SCRIPT_DIR/detect_build.py" --root "$PROJ" --platform "$PLATFORM_KIND" --json 2>/dev/null || echo "{}")
BUILD_SUMMARY=$(printf '%s' "$BUILD_STATE_JSON" | python3 -c 'import sys,json; d=json.load(sys.stdin); print("ready=%d project=%s platform=%s" % (1 if d.get("ready") else 0, d.get("project") or "-", d.get("platform") or "-"))' 2>/dev/null || echo "unknown")

lim() {  # lim <file> <regex> <fallback>
    local v=""
    [ -f "$1" ] && v=$(rg -o -r '$1' "$2" "$1" 2>/dev/null | head -1)
    printf '%s' "${v:-$3}"
}
LIM_CAM=$(lim "$PROJ/src/common/com_define.h" 'define APP_MAX_CAMERA_NUM +([0-9]+)' 8)
# MEDIA_VENC_CHN_NUM and SDK_HAL_MAX_LINK_NUM are expressions of APP_MAX_CAMERA_NUM /
# APP_MAX_PATH_NUM, not literals; evaluate them here instead of letting a regex capture
# the first digit.
LIM_VENC=$((3 * LIM_CAM + 3))
LIM_IVPS_OUT=$(lim "$ROOT/header/external/ax_ivps_type.h" 'define AX_IVPS_MAX_OUTCHN_NUM +([0-9]+)' 5)
LIM_RTSP=$(lim "$PROJ/src/common/com_rtsp_lib/rtsp/rtsp_server.h" 'define RTSP_MAX_CHN_NUM +\(([0-9]+)' 16)
LIM_PATH=$(lim "$PROJ/src/common/com_define.h" 'define APP_MAX_PATH_NUM +([0-9]+)' 16)
LIM_LINK=$((2 * LIM_CAM + LIM_PATH))
LIM_IVPS_GRP=$(lim "$ROOT/header/external/ax_ivps_type.h" 'define AX_IVPS_MAX_GRP_NUM +([0-9]+)' 256)

cat > "$PROJECT_JSON" <<EOF
{
  "schema": 1,
  "project_root": "$PROJ",
  "project_root_rel": "$PROJ_REL_FROM_SKILL",
  "repo_root": "$ROOT",
  "skill_dir": "$SKILL_DIR",
  "git_rev": "$GIT_REV",
  "git_branch": "$GIT_BRANCH",
  "generated_at": "$NOW",
  "sdk_version": "$SDK_VERSION",
  "build_state": $BUILD_STATE_JSON,
  "build_surface": {
    "platform": "$PLATFORM_KIND",
    "scene_extra_sources": $SCENE_EXTRA,
    "data_driven_paths": $DATA_DRIVEN,
    "links_ax_engine": $AX_ENGINE
  },
  "limits": {
    "app_max_camera_num": $LIM_CAM,
    "media_venc_chn_num": $LIM_VENC,
    "ax_ivps_max_outchn_num": $LIM_IVPS_OUT,
    "ax_rtsp_max_chn_num": $LIM_RTSP,
    "sdk_hal_max_link_num": $LIM_LINK,
    "ax_ivps_max_grp_num": $LIM_IVPS_GRP
  },
  "read_only": ["src/sdk_hal/", "src/common/", "data/ini/"]
}
EOF
echo "generated: $PROJECT_JSON (rev $GIT_REV)"

{
cat <<EOF
# repo-map (auto-generated; do not edit by hand)

- Generated at: $NOW
- Project root: \`$PROJ_REL\` (relative to the code repository root)
- Code repository root: \`.\`
- Git revision: \`$GIT_REV\` ($GIT_BRANCH)
- Platform: \`$PLATFORM_KIND\`
- SDK version: \`$SDK_VERSION\`
- Build state: \`$BUILD_SUMMARY\`
- Regenerate: \`bash $SKILL_REL/scripts/scan_repo.sh\` (run from the project root)

> This file is a fact snapshot. When documents and code conflict, code wins; re-check with \`rg\` before citing.

## 1. Project and technology stack

EOF
printf -- "- Top-level files: "; ls -1 "$PROJ" | tr '\n' ' '; echo
printf -- "- Platform keys (\`build/projects/*.mak\`): "; (cd "$ROOT" && ls -1 build/projects/*.mak 2>/dev/null | xargs -n1 basename | sed 's/\.mak$//' | tr '\n' ' '); echo
echo

echo "## 2. Source layout"
echo
echo '```text'
(cd "$PROJ" && find src -maxdepth 2 -type d | sort)
echo '```'
echo

echo "## 3. L2 integration seams (media_front_ppl)"
echo
echo '### 3.1 media_cfg.c sub-functions (in file order)'
echo
echo '```text'
(cd "$PROJ" && rg -n '^static AX_S32 media_cfg_[a-z_]+\(' src/media_front_ppl/media_cfg.c | sed 's/:static AX_S32 /: /')
echo '```'
echo
echo '### 3.2 media_flow lifecycle entry points'
echo
echo '```text'
(cd "$PROJ" && rg -n '^AX_S32 media_flow_(setup|teardown)\(' src/media_front_ppl/media_flow.c)
echo '```'
echo
echo '### 3.3 Thread start/stop interfaces'
echo
echo '```text'
(cd "$PROJ" && rg -n '^AX_S32 media_[a-z0-9_]*(start|stop)\(' src/media_front_ppl/*.c)
echo '```'
echo
echo '### 3.4 CMD commands'
echo
echo '```text'
(cd "$PROJ" && rg -o 'strcmp\([^,]+,\s*"([a-z_]+)"' -r '$1' src/media_front_ppl/media_cmd.c | sort -u)
echo '```'
echo
echo '### 3.5 MEDIA_CFG_S fields (configuration seam)'
echo
echo '```text'
(cd "$PROJ" && awk '
  /^typedef struct \{$/ { buf=""; inb=1 }
  inb { buf = buf $0 "\n" }
  /}      MEDIA_CFG_S/ { printf "%s", buf; inb=0; exit }
' src/media_front_ppl/media_cfg.h \
  | rg '^\s+(volatile\s+)?(AX_|SDK_HAL_|COM_|MEIDA_|MEDIA_|SENSOR_|BASE_|IVPS_|VENC_|RTSP_|SKEL_|IVES_|AUDIO_|RGN_|NT_)' \
  | sed 's#/\*.*##;s/;.*//;s/^\s*//;s/[ \t]*$//')
echo '```'
echo
echo '### 3.6 MEDIA_CONTEXT_S fields (runtime seam)'
echo
echo '```text'
(cd "$PROJ" && awk '
  /^typedef struct \{$/ { buf=""; inb=1 }
  inb { buf = buf $0 "\n" }
  /} MEDIA_CONTEXT_S;/ { printf "%s", buf; inb=0; exit }
' src/media_front_ppl/media_flow.h \
  | rg '^\s+(volatile\s+)?(AX_|SDK_HAL_|COM_|MEIDA_|MEDIA_|SENSOR_|BASE_|IVPS_|VENC_|RTSP_|SKEL_|IVES_|AUDIO_|RGN_|NT_)' \
  | sed 's#/\*.*##;s/;.*//;s/^\s*//;s/[ \t]*$//')
echo '```'
echo
echo "### 3.7 Existing INI sections (read-only; no new keys allowed)"
echo
echo '```text'
(cd "$PROJ" && find data/ini -name '*.ini' -exec grep -h '^\[' {} + 2>/dev/null | sort -u | tr '\n' ' '); echo
echo '```'
echo
echo '### 3.8 INI file list (templates a new scene can copy)'
echo
echo '```text'
(cd "$PROJ" && find data/ini -name '*.ini' 2>/dev/null | sort | sed 's#data/ini/##')
echo '```'
echo

echo "## 4. Build facts"
echo
echo '### 4.1 PPL selection in Makefile.dynamic'
echo
echo '```makefile'
(cd "$PROJ" && rg -n 'PPL_SCENARIO|media_\$\(PPL_SCENARIO\)|CINCLUDE|^\s*CLIB' Makefile.dynamic | head -60)
echo '```'
echo
echo "> Build surface (from project.json: build_surface): platform=$PLATFORM_KIND, scene_extra_sources=$SCENE_EXTRA, data_driven_paths=$DATA_DRIVEN, links_ax_engine=$AX_ENGINE."
echo '> The 6 fixed file names (media_cfg/flow/thread_base/imu/cmd/stereo) are selected automatically by `PPL_SCENARIO`.'
if [ "$SCENE_EXTRA" = "true" ]; then
    echo '> `sdk_hal_add_*.c` is collected by a wildcard: a scene may add such files without editing SRCS.'
else
    echo '> **No `sdk_hal_add_*.c` wildcard in this checkout**: put scene-local L3 code in the 6 fixed files; do not edit the build files.'
fi
echo '> Any other additional source file or new library would need an explicit SRCS/CLIB edit (forbidden without a controlled backport).'
echo '> \`OBJS := \$(notdir ...)\` means a scenario switch requires \`make clean\`.'
echo

echo "## 5. L3 wrapper list (sdk_hal)"
echo
echo '```text'
for f in "$PROJ"/src/sdk_hal/sdk_hal_*.h; do
    [ -e "$f" ] || continue
    name=$(basename "$f")
    n=$(rg -c '^(AX_S32|AX_VOID|AX_BOOL|AX_U32|AX_U64|AX_VOID \*|APP_S32|APP_VOID|APP_BOOL|APP_U32|APP_U64|APP_VOID \*)\s+sdk_hal_' "$f" 2>/dev/null || echo 0)
    printf '%-28s exports=%s\n' "$name" "$n"
done
echo '```'
echo
echo '### 5.1 Exported functions (for G1 fact verification)'
echo
echo '```text'
(cd "$PROJ" && rg -n --no-heading '^(AX_S32|AX_VOID|AX_BOOL|AX_U32|AX_U64|AX_VOID \*|APP_S32|APP_VOID|APP_BOOL|APP_U32|APP_U64|APP_VOID \*)\s+sdk_hal_[a-zA-Z0-9_]+\(' src/sdk_hal/*.h | sed 's/^src\/sdk_hal\///;s/[ \t]*$//')
echo '```'
echo

echo "## 6. Architecture and debug notes"
echo
echo '```text'
(cd "$PROJ" && ls -1 data/ppl/*.md doc/*.md 2>/dev/null)
echo '```'
echo
echo "## 7. Read-only layer list (for the change gate)"
echo
echo '```text'
echo "src/sdk_hal/  src/common/  data/ini/"
echo '```'
} > "$OUT"
echo "generated: $OUT ($(wc -l < "$OUT") lines)"

# Read-only layer baseline hashes (used by G3; git-independent because many files in this workspace are untracked)
# The build files (Makefile / Makefile.dynamic) are part of the read-only layer: a scene must never edit them (I-23).
# By default they are generated only when absent, so re-running the script does not launder "changes that already happened" into a new baseline.
# Pass --refresh-readonly explicitly only when you really intend to update the read-only layer.
if [ ! -f "$MANIFEST" ] || [ "${1:-}" = "--refresh-readonly" ]; then
  (
    cd "$PROJ" || exit 1
    {
      find src/sdk_hal src/common data/ini -type f \( -name '*.c' -o -name '*.h' -o -name '*.ini' \) -print0
      printf '%s\0' Makefile Makefile.dynamic
    } | sort -z | xargs -0 sha256sum
  ) > "$MANIFEST"
  echo "generated: $MANIFEST ($(wc -l < "$MANIFEST") files)"
else
  echo "kept existing: $MANIFEST (use --refresh-readonly to reset)"
fi
