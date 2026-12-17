# ppl_agent_adapt.md — 交付报告模板

> 输出到 `src/media_<name>/ppl_agent_adapt.md`。每个结论都必须有证据；未经验证的内容写“未验证”。

```markdown
# Feature integration report: <feature>

- Scene directory: `src/media_<name>/`
- Baseline: `media_front_ppl` @ <commit/hash>
- Tier: T0/T1/T2/T3
- Origin: new / ported-from-sample:<path> / wrap-sdk:<header> / compose-hal
- Plan: `out/<scene>/plan.json` (tree hash: <...>)
- Recipes: <plan.recipes>
- Conformance: `check_plan.py` FAIL=<n> WARN=<n>; `verify_change.sh` FAIL=<n> WARN=<n>
- Build: project=`<key>` project_built=<true|false> skipped=<true|false> (skipped = not compiled; cannot be built until the SDK project build completes)
- Date: YYYY-MM-DD

## 1. Requirement and acceptance goals

| Goal | How it is judged |
|---|---|
| <...> | <log regex / proc field / stream pull / frame capture> |

## 2. Data flow

```text
<source> → <processing> → <downstream>
```

Binding mode: link / frame / sendframe; PTS source: <...>.

## 3. Change list

| File | Layer | Action | Reason |
|---|---|---|---|
| ... | L2 | add/modify | ... |

## 4. INI plan and hard-coded parameters

### 4.1 Scene-specific ini (existing ini unmodified)

| Item | Value |
|---|---|
| New file | `data/skills/tmp/ppl-create/<scene>/cfg_<scene>_<sensor>_<topology>.ini` |
| Source template | `data/ini/<...>.ini` |
| Changed existing keys | section/key/old value/new value/reason |
| Keys inherited unchanged | ... |

### 4.2 Parameters the ini cannot express, hard-coded in code

| Macro | Value | Basis | Whether it should be exposed as an ini key later |
|---|---|---|---|

## 5. Low-level capability (if any)

| Module | Why it lives in hal_add | Exclusive resources | Parts that reuse sdk_hal | Error codes passed through unchanged |
|---|---|---|---|---|

## 6. Build and verification

### 6.1 Build

```bash
make p=<PROJECT> PPL_SCENARIO=<name> clean all -j$(nproc)
```

Result: <pass/fail, with key output>.

### 6.2 Board (write "not verified" without a board)

Board probe (via `board_ai_test`):

```bash
bash <skill>/scripts/board_probe.sh <ip> --scene <scene> --tag after_start
```

| Signal | Expected | Measured | Evidence |
|---|---|---|---|
| `/proc/ax_proc/vin/statistics` | dev/pipe/chn counts increase, OutFrmDrop=0 | ... | board_<tag>.log |
| `/proc/ax_proc/ivps` | grp/chn output counts increase | ... | ... |
| `/proc/ax_proc/venc` | chn0..N ~fps, DropCnt=0, size correct | ... | ... |
| `/proc/ax_proc/jenc` (if present) | JPEG counters normal | ... | ... |
| SKEL | callback/object counters increase | ... | ... |
| RTSP/frame capture | streamable, correct size/fps | ... | ... |
| Startup log | no persistent ERROR | ... | run.log |

If a check fails, follow `references/board-test.md`: inspect `run.log`/`dmesg`, fix, rebuild, redeploy, re-probe until pass or explicitly blocked.

## 7. Differences from the baseline and back-port

- Files that are completely identical: <list>
- Modified files: <list>
- Content that must be back-ported from baseline fixes: <list or "none">

### 7.1 Backport requests (L3/L4)

| File | Function | Minimal change | Reason | Impact | Verification | Status |
|---|---|---|---|---|---|---|
| ... | ... | ... | ... | ... | ... | requested/applied |

> Only items registered in `references/readonly-allowlist.txt` may change the
> read-only layer; everything else is a policy violation (see layer-rules.md).

## 8. Baseline pruning (user-decided, two stages)

### 8.1 Pre-generation decisions (`prune_report.py --stage pre`)

| Feature | Decision | Reason |
|---|---|---|
| e.g. stereo | prune / keep | user decision |

### 8.2 Post-generation decisions (`prune_report.py --stage post`)

| Feature | Decision | Reason |
|---|---|---|
| e.g. IVES | prune / keep | user decision |

### 8.3 Removed / kept / stubbed

| Category | Symbols / files | Evidence |
|---|---|---|
| Removed functions and threads | ... | `rg <symbol> src/media_<name>/` → no match |
| Removed CMD commands/branches | ... | ... |
| Fixed files reduced to stubs | e.g. `media_stereo.c/.h` | compiles, no stereo logic |
| Baseline code kept | ... | required by the data flow or user chose keep |

## 9. Modularization improvement proposals (required)

| Capability | Current location | Recommended target layer | Proposed API | Reason | Affected scenes | Priority |
|---|---|---|---|---|---|---|
| ... | `media_<name>/sdk_hal_add_x` | `sdk_hal` | `sdk_hal_x_setup/run/teardown` | ... | ... | P1 |

## 10. Unverified items and risks

- Unverified: <list>
- Risks: <reference pitfalls IDs>
- Known blockers: <e.g. AVS 0x80160229>

## 11. Reproduction steps

```bash
# build
# deploy
# start
# collect
```
```
