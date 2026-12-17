#!/usr/bin/env bash
# Common path resolution (sourced by scripts in the same directory; not executed on its own).
#
# Background: this skill has two installation locations:
#   1) <flex_vision>/data/skills/<skill>/            (in-project, canonical)
#   2) ~/.claude/skills/<skill>/                     (global, loaded by the Skill tool)
# The scripts used to hard-code `SKILL_DIR/../../..` to derive the project root, which resolves to $HOME at location 2,
# producing an empty repo-map / a read-only baseline with only 1 file. This has been unified into "multiple candidates + walk up".
#
# Resolution priority:
#   $FLEX_VISION_ROOT (explicit) > skill-relative location > walk up from the current working directory

_fv_is_proj() {
    [ -n "${1:-}" ] && [ -d "$1/src/media_front_ppl" ] && [ -f "$1/Makefile.dynamic" ]
}

_fv_walk_up() {
    local d="$1"
    while [ -n "$d" ] && [ "$d" != "/" ]; do
        if _fv_is_proj "$d"; then printf '%s\n' "$d"; return 0; fi
        d=$(dirname "$d")
    done
    return 1
}

# Print the flex_vision project root; return 1 if not found.
resolve_proj_root() {
    local cand

    if _fv_is_proj "${FLEX_VISION_ROOT:-}"; then
        (cd "$FLEX_VISION_ROOT" && pwd)
        return 0
    fi

    # Candidate 1: in-project installation (<proj>/data/skills/<skill>/scripts -> <proj>)
    cand=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." 2>/dev/null && pwd)
    if _fv_is_proj "$cand"; then printf '%s\n' "$cand"; return 0; fi

    # Candidate 2: walk up from the current working directory
    if cand=$(_fv_walk_up "$(pwd)"); then printf '%s\n' "$cand"; return 0; fi

    # Candidate 3: walk up from the skill directory
    if cand=$(_fv_walk_up "$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"); then
        printf '%s\n' "$cand"; return 0
    fi

    return 1
}

# Print the code repository root (containing build/projects and msp/). $1 = flex_vision project root.
resolve_repo_root() {
    local d="$1"
    while [ -n "$d" ] && [ "$d" != "/" ]; do
        if [ -d "$d/build/projects" ]; then printf '%s\n' "$d"; return 0; fi
        d=$(dirname "$d")
    done
    (cd "$1/../../.." && pwd)
}

# Unified failure message.
die_no_proj() {
    cat >&2 <<'EOF'
ERROR: cannot find the flex_vision project root (both src/media_front_ppl/ and Makefile.dynamic must exist).

Use one of the following methods:
  1) Run from the project root directory:
       cd <flex_vision> && bash <skill>/scripts/<script>.sh ...
  2) Specify the project root explicitly:
       FLEX_VISION_ROOT=<flex_vision> bash <skill>/scripts/<script>.sh ...
EOF
    return 2
}
