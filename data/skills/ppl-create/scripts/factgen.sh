#!/usr/bin/env bash
# One-shot fact generation for ppl-create.
#
# Usage:
#   bash scripts/factgen.sh                 # generate facts, keep an existing read-only baseline
#   bash scripts/factgen.sh --refresh-readonly
#
# Outputs:
#   references/project.json          project root / git rev / numeric limits
#   references/repo-map.md           integration seams
#   references/capability-matrix.md  SDK module x wrapper x sample
#   references/feature-inventory.md  media-layer and SDK feature facts
#   references/readonly.sha256       read-only layer baseline (only when absent or refreshed)
set -uo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=_common.sh
. "$SCRIPT_DIR/_common.sh"
PROJ=$(resolve_proj_root) || { die_no_proj; exit 2; }
cd "$PROJ" || exit 2

bash "$SCRIPT_DIR/scan_repo.sh" "$@"
rc1=$?
bash "$SCRIPT_DIR/scan_capabilities.sh"
rc2=$?
python3 "$SCRIPT_DIR/scan_features.py"
rc3=$?

echo
echo "factgen summary: scan_repo=$rc1 scan_capabilities=$rc2 scan_features=$rc3"
[ $rc1 -eq 0 ] && [ $rc2 -eq 0 ] && [ $rc3 -eq 0 ]
exit $?
