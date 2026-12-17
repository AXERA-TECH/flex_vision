# ppl_design.md — 设计契约模板

> 放在 `src/media_<name>/ppl_design.md`。这是代码生成与交付报告的**唯一事实来源**。
> 对于 T2/T3，必须在写代码前由用户确认本契约。未填写的字段写 `UNKNOWN`；不要猜测。

```yaml
feature: <feature name>
scene_dir: src/media_<name>
baseline: media_front_ppl          # copy source
baseline_version: <git commit / file hash>

origin: new | ported-from-sample:<path> | wrap-sdk:<header> | compose-hal
tier: T0 | T1 | T2 | T3
mode: A | B | C

# 0. Plan and facts (single source of truth for numbering/resources)
plan: out/<scene>/plan.json
facts:
  project_root: <from references/project.json>
  git_rev: <from references/project.json>
  build_state: <from references/project.json build_state>

# 0.1 Build model (0.1b gate). Reuse a completed project build; never re-ask.
build:
  project: <BUILD_PROJECT or make plist key>
  platform: <BUILD_PLATFORM>
  project_built: true | false      # false = no completed build/out for this key
  skipped: false                   # true = user chose --skip-build (not compilable yet)
  source: references/project.json.build_state
recipes: []                       # recipe ids emitted by compile_plan.py
backport_requests: []             # L3/L4 changes requested via layer-rules.md

# 1. User requirement (key points from the original text)
requirement:
  - <observable goal 1>
  - <observable goal 2>

# 2. Data flow (directed graph; each edge is labelled with its binding mode)
dataflow:
  - src: <VIN dev/pipe/chn | IVPS grp/chn | hal_add module>
    dst: <downstream module/channel>
    bind: link | frame | sendframe
    note: <PTS/format/frame rate>

# 2.1 Evidence level of every path (see references/verified-paths.md)
#     verified   = this project produced the target result on a board
#     unverified = header/sample only; needs a first-round experiment + verified fallback
#     unsupported= measured failure; must not be used on the main link
path_evidence:
  - {path: "<src -> dst>", level: verified | unverified | unsupported, evidence: "<scene/board/observation>", fallback: "<verified alternative or ->"}

# 3. Resource budget
resources:
  ivps_chn: []
  venc_chn: []
  vb_pool:
    - {w: 0, h: 0, fmt: YUV420_SP, blk: 0, reason: ""}
  # P-48: derive the public pool from real queue depths, never hand-pick a minimum.
  #   per_camera = Σ_chn(depth + downstream_inflight)
  #   total      = Σ_per_camera(per_camera + safety_per_camera)
  # Values come from platforms/<chip>/profile.json -> constraints.vb_pool.
  pool_budget:
    per_camera: 0
    total: 0
    source: "profile.constraints.vb_pool + plan.links"
  threads:
    - {name: "", fps: 0, source: "", throttle: "usleep(1e6/fps)"}
  owned_ids: []                   # numbering range owned exclusively by hal_add

# 3.1 Link preconditions (mandatory for every mode=link entry)
#     Copy the values from platforms/<chip>/profile.json -> constraints, not from
#     another chip's README. AUTO is never acceptable for a VIN->VENC link.
link_preconditions:
  - {link: "vin0.0->venc0", platform: "<chip>", compress: LOSSY, level: 4,
     stride_align: 256, source: "profile.constraints.vin_to_venc_link"}

# 4. Configuration (INI plan)
ini_plan:
  template: data/ini/<closest existing ini>
  # Runtime product: the scene ini lives in the skill tmp tree, never in data/ini.
  new_file: data/skills/tmp/ppl-create/<scene>/cfg_<scene>_<sensor>_<topology>.ini
  changed_keys:                   # only existing keys may be changed
    - {section: "<section>", key: "<key>", old: "<old value>", new: "<new value>", reason: "<requirement>"}
  reused_keys: []                 # keys inherited unchanged but meaningful for this scene
unsupported_params:               # no matching ini key -> hard-coded as media_cfg.h macros
  - {name: MEDIA_X_W, value: 1280, unit: px, source: user requirement, open_to_ini: false}

# 5. New low-level capability (T2/T3 only; write [] if none)
hal_add:
  - module: <avs|vo|vdec|ive|...>
    reasons: <why sdk_hal does not satisfy the requirement>
    owned_resources: []
    reused_via_sdk_hal: []
    error_codes: <SDK codes that must be passed through unchanged>
    rollback: <failure rollback order>

# 6. Interfaces
interfaces:
  new_api:
    - {name: "", proto: "", evidence_header: "", owner: ""}

# 7. Change list (G3 checks it item by item)
changed_files:
  - {path: "", layer: L2|L3|L4|build, action: add|modify, reason: ""}

# 8. Baseline pruning (mandatory; reduces customer learning cost)
pruning:
  pre_decisions: []               # before copying: {feature, decision: keep|prune, reason}
  post_decisions: []              # after coding: {feature, decision: keep|prune, reason}
  removed_functions: []           # baseline functions/threads deleted from this scene
  removed_cmd: []                 # CMD commands and dispatch branches deleted
  stubbed_files: []               # fixed 6 files reduced to a minimal stub (e.g. media_stereo.c/.h)
  kept_baseline: []               # baseline code kept, with the data-flow reason
  stale_reference_check: "rg <symbol> src/media_<name>/ returns nothing"

# 9. Relationship with the baseline
shared_with_baseline: []          # files/logic still identical to the baseline
modularization_debt: []           # capabilities proposed for promotion to sdk_hal/common

# 10. Verification
verification:
  build: "make p=<PROJECT> PPL_SCENARIO=<name> clean all -j$(nproc)"
  # Round 1 on the board: verify ONLY the highest-risk unverified assumption, before
  # enabling the rest of the pipeline. State the exact signal that proves or kills it.
  first_experiment:
    assumption: "<the single riskiest unverified path>"
    minimal_setup: "<which channel/module to enable alone>"
    signal: "<log line / proc field / file count that decides it>"
    fallback_if_failed: "<verified path to switch to>"
  runtime:
    - {signal: "<log/regex or proc field>", expect: "<expected>", cmd: "<collection command>"}
  regression:
    - "the baseline media_front_ppl still clean-builds and starts"

# 11. Risks (reference IDs from references/pitfalls.md)
risks: [P-01, P-13]
```

## 填写要求

1. `dataflow` 必须闭环：每个数据源都有消费者，每个消费者都有数据源。
2. `resources` 必须说明 VB 池块数的依据（为什么是这个数量）。
3. `ini_plan` 必须写明模板和新文件名；`changed_keys` 只能使用 `COM_CFG_INI_S` 中已存在的键。
4. `unsupported_params` 必须与 `media_cfg.h` 中的宏一一对应。
5. `changed_files` 必须覆盖所有将被修改的文件；G3 以此作为核对基准。
6. `hal_add` 非空时，`owned_resources` 不得与现有基线编号重叠。
7. `modularization_debt` 非空时，交付报告必须给出匹配的建议 API。
8. `pruning.pre_decisions` / `post_decisions` 必须记录用户对每个候选的 keep/prune 决策；
   `removed_functions` / `removed_cmd` / `stubbed_files` 只能覆盖用户确认 prune 的项；
   保留项在 `kept_baseline` 写清原因，且 `src/media_<name>/` 下不得残留已 prune 的符号。
9. `plan` 必须由 `compile_plan.py` 生成；`dataflow` 必须与 `plan.links` 一致。
   不一致时以 plan 为准，并说明原因。
10. `recipes` 必须与 `plan.recipes` 一致；`unverified` 的 recipe 必须在报告里写“未验证”。
11. `backport_requests` 每项必须写清：文件、函数、最小改动、原因、影响面、验证方法；
    交付报告第 7 节必须重复该清单。
12. `path_evidence` 必须覆盖 `dataflow` 的每一条边；`unsupported` 不得出现在主链路，
    `unverified` 必须同时填写 `fallback` 和 `verification.first_experiment`。
13. `first_experiment` 是上板第一轮的唯一目标：先验证最高风险的假设，通过后再铺开其余链路。
