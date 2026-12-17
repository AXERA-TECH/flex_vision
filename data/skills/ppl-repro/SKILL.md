---
name: ppl-repro
description: Derive an equivalent AX615 flex_vision scenario from a customer board's ax_log_collection dump. Use for dump-to-PPL analysis, sensor/INI derivation and expressibility checks. Produces a ppl_des, an INI draft and an evidence report. Normalize archives locally before parsing; application model names are optional and never block analysis. This is the inverse of ppl-create, not a code generator.
---
# PPL Scenario Reproduction (AX615 / flex_vision)

Reproduce a customer PPL scenario locally by rebuilding an **equivalent** flex_vision scenario from a
customer board log dump.

## Scope and Premises

**The customer does NOT run flex_vision.** The goal is not to reproduce the customer's own
application — it is to build a flex_vision scenario whose media topology is **equivalent** to what the
customer's board was running, so the problem can be reproduced locally.

Two consequences that shape this whole skill:

1. **There is no `entry.ini` on the customer board.** The INI format is flex_vision-specific.
   Every INI field must be derived from the dump, including the tuning bin of the mode the board
   was actually running (§2.5(a2), `isp/status` `Loadbin Status`); the mode it was not running is
   not part of the reproduced scene, so its bin field is `null.bin` (Step 5 rule).
2. **The dump is a runtime snapshot, not a configuration.** It shows what was running at dump time —
   not design intent, not channels that failed to start, not the values before a runtime switch.

Target SDK: **trunk** only. Do not attempt cross-version proc format handling.

## Two Outputs, Not One

| Output                                  | Content                                                             | Downstream skill                  |
| --------------------------------------- | ------------------------------------------------------------------- | --------------------------------- |
| `ppl_des_<customer>.md`               | §3 business topology (IVPS Channel table), §4 additional features | `ppl-create`                    |
| `cfg_<sensor>_<customer>.ini` (draft) | sensor topology, I2C/MCLK/MIPI lane, tuning bin, EncodeChn          | deployment after readiness (`ppl-deploy` when installed); `modify-ini` / `sensor-adapt` when adaptation is needed |

The INI carries only `[path]` / `[sensor_top]` / `[sensor0..1]` / `[EncodeChn0..3]`.
The business topology is hardcoded in `media_cfg.c`, **not** in the INI.
There is **no audio section in the INI** — audio belongs to `ppl_des` §4.
Unknown INI fields mentioned below are report/comment metadata, not literal parsed `<TBD>` values.
Step 5 governs numeric/path drafts and blocks deployment for unresolved active-mode values.

(A third file, `ppl_repro_<customer>_report.md`, is written alongside them. It is the evidence and
readiness record consumed by the reviewer, orchestrator and deployment stage. All three land in
`data/skills/ppl-repro/out/` — see "Output Location and Re-runs".)

## Workflow Overview

```
User: reproduce this customer PPL, dump path: /path/to/dump
  │
  ├─ Step 0: confirm dump path (flex_vision root: probed; app models: optional;
  │          tuning bin: not asked, derived)
  ├─ Step 1: inventory the dump, check required collection items are present
  ├─ Step 2: parse proc data into an intermediate topology model
  │          (§2.5 derives the sensor model name and nSettingIndex from the dump)
  ├─ Step 3: ★ expressibility/runtime gates (block code/deploy if unresolved; descriptive outputs may continue)
  ├─ Step 4: emit ppl_des_<customer>.md
  ├─ Step 5: emit the INI draft
  └─ Step 6: emit ppl_repro_<customer>_report.md (evidence -> field mapping + confidence)
             (all three products land in data/skills/ppl-repro/out/)
```

## Step 0: Confirm Inputs Interactively

**Item 1 is required; ask only if it was not supplied.** Item 2 is probed and asked only when the probe fails; item 3 is
optional and the reproduction proceeds without it. **The tuning bin is NOT asked** — the bin of the
mode the board was running is derived from `proc_isp.log` `isp/status` `Loadbin Status` (§2.5(a2)),
and the mode it was not running is not being reproduced, so its INI field is `null.bin` (Step 5
rule). Ask for a tuning bin only if the user explicitly wants the reproduction to cover the mode
the customer was NOT running.

```text
1. Dump directory (extracted ax_log output) — REQUIRED, for example:
     <dump>/
2. flex_vision project root — PROBED, ask only if the probe fails, for example:
     <sdk>/msp/sample/flex_vision
3. Application model files — OPTIONAL, "skip" / "don't know" is a valid answer
   (only relevant when NPU is in use — check `proc_ppl_topo.log` npu `top_detail`
    and `mem_cmm_info` first; if no NPU activity, enter "none"):
     model file name(s) behind the SKEL / business channels, for example:
     skel_sc438hai.axmodel, yolov5s.axmodel
   (AI-ISP models do NOT go here — they come from the sensor-adapt output,
    `<sensor>_*_AX615.axmodel`; ask only for business/application models)

   Optional, only if the user asks to reproduce the unexercised mode too:
   the tuning bin filename of that mode, for example:
     HDR: sc438hai_hdr_t_aiisp_fix_ratio.bin
```

Record `<dump>`, `<flex_vision>`, `<app_models>`, and (when supplied) `<tuning_bin_other_mode>`.
If item 1 points to a single archive file rather than a normalized directory, do not ask for a board
connection or re-collection. Route that file through `ppl-collect` Step 5 for local safe extraction
and normalization, then record the resulting directory as `<dump>`. If `ppl-collect` is not installed,
ask the user to provide an extracted normalized directory; this skill does not parse archives itself.

### Probing item 2 (do this before asking)

The skill file itself ships inside the project it needs, so the root is normally derivable.
Try these in order and **stop at the first hit**; the test is always
`<candidate>/src/media_ctrl/media_cfg.c` exists:

| Order | Candidate | Rationale |
| --- | --- | --- |
| 1 | three levels up from this `SKILL.md` | the skill is installed under `<flex_vision>/data/skills/ppl-repro/`, so this hits whenever it is run in place |
| 2 | the working directory, then each parent up to the filesystem root | covers being invoked from anywhere inside the SDK tree |
| 3 | `<cwd>/msp/sample/flex_vision` — and the same under the SDK root found by walking up to a directory containing `msp/sample/` | the conventional in-SDK location; covers being invoked from the SDK root |

**Report the probed path in one line and let the user correct it** (`flex_vision root: <path>
(probed)`) — do not ask for it as an open question. Ask only when all three fail, which means the
skill was copied out of the project (e.g. into `~/.claude/skills/`) and there is nothing to
derive from.

⚠ **Probe, do not assume.** A candidate without `src/media_ctrl/media_cfg.c` is not the root —
Step 2 reads `data/ppl/media_n8_ppl.md` and `src/media_ctrl/media_cfg.h` from it, and a wrong root
fails there with a confusing error instead of here with a clear one.

### When item 3 is not provided

**Not knowing the application model file names does not block the reproduction — continue.**
The reproduced scenario runs the SDK's own SKEL model, not the customer's `.axmodel` (§2.6,
"What the reproduction actually needs"), so the file name affects neither the INI nor the topology.
What it affects is only the deployment checklist handed to whoever runs the result.

When the user answers "skip" / "don't know" / gives nothing:

- Continue through Steps 1-6 unchanged. **Never stop the run over this.**
- Keep all the runtime evidence that *is* derivable: how many application models were loaded
  (`mem_cmm_info` `npu_[xmwn]_*` blocks minus `#ax_isp_model#`), which ran (`top_detail`), their
  footprint, and which channel they hang off. That evidence is unaffected by the missing name.
- Write the file name as `<TBD — not provided>` in the report, and list it in
  "4. Fields Requiring Human Confirmation" with the reason "runtime name is a Pulsar2 subgraph
  name, not recoverable from any dump source (§2.6)".
- If the `axmodel files` disk list contains exactly one plausible candidate, **offer it as a
  candidate, labelled as such** — never promote it to a derived value. The scan misses
  app-private directories, renamed files and models streamed at runtime, so "one candidate found"
  is not proof.
- The `ppl_des_<customer>.md` model section says the application model must be supplied before the
  scenario can perform the customer's inference, not before an SDK-model topology test can run.
  Keep the topology rows exactly as derived. Record the SDK model substitution, affected consumers
  and unverified algorithm/result/load/fault equivalence in the report. A customer's inference
  reproduction additionally needs compatible models, pre/postprocessing and result validation;
  supplying a filename alone does not prove it.

**The sensor model name and setting index are NOT asked here** — they are derived in §2.5 from the
sensor library evidence, the TCM proc node and a match against the sensor driver's setting enum.
Ask the user only when §2.5 reports a derivation failure or an unresolved ambiguity, and then ask
for the specific missing item, not for everything.

**Why 3 is asked at all rather than derived**: the tuning bin of the mode the board
was running IS in the dump — `isp/status` prints its full path under `Loadbin Status` (§2.5(a2)),
and a mode the customer never ran is not part of the scene being reproduced.
An earlier revision of this
skill claimed the bin "appears nowhere in kernel proc data" — true of the kernel tree, but
`isp/status` is printed by the **user-space** isp_proton firmware: the same two-proc-trees trap as
§2.5(a), where the skill once wrongly concluded `nSettingIndex` was unprinted. An accurate premise
with an over-broad negative conclusion is still a wrong conclusion. The customer is not running
flex_vision, so there is no `entry.ini` on the board either. The dump
does contain partial model evidence (npu `top_detail` prints `model_name` per task, and the
`axmodel files` section lists files found on the board), but the filesystem scan only covers
`/opt /home /root /mnt /userdata /tmp` — application models loaded from elsewhere (app-private
directories, renamed files, models streamed at runtime) are invisible to it. Use the dump evidence
to **pre-fill and cross-check**, then let the user confirm or correct; do not silently trust either
side alone. Guessing the file name would silently produce a deployment list that binds the wrong
model — so when it is unknown, mark it unknown and carry on, never invent one.

If the user supplies several inputs at once, parse them without re-asking.

## Step 1: Inventory the Dump

The input to this step is a **normalized dump directory**: plain collector section files with the
names in the table below. If the user provided a `.tar`, `.tar.gz`, or `ax_log` archive instead of a
directory, first route it through `ppl-collect` Step 5 for safe local extraction and normalization;
do not proceed on the compressed archive itself. If that normalization skill is unavailable, stop
and request an extracted, normalized directory.

⚠ **Do not assume the dump is loose files or compressed.** BusyBox applets and archive formats vary
by image: the collector may leave `.log` files, create per-section `.tar`/`.tar.gz` files, and/or
create a final archive. Check the actual contents and use only the normalized plain section files
here. Archive suffix alone does not prove compression or completeness.

Check the following inputs and record which are missing. **With one exception, missing inputs are
not fatal** — they downgrade specific fields to `<TBD>`, and that must be stated in the report.
The exception is `proc_ivps.log`: it carries the topology itself, so without it there is nothing
to reconstruct and the run stops.

Use the installed `scripts/inventory_dump.py` first for this filesystem inventory.
Create only the user-authorized host output directory, then run the helper with the
normalized dump and a new report filename, for example:

```sh
mkdir -p out
python3 "$REPRO_SKILL/scripts/inventory_dump.py" --dump "$DUMP" --report out/dump_inventory.md
```

Resolve `REPRO_SKILL` to this installed skill directory and `DUMP` from supplied input;
do not guess either. Missing/empty/non-regular required files produce an exit-0
inventory with `readiness=blocked`: the tool completed, but derivation remains blocked.
Never call a file-reading tool on a missing file, recurse into a directory in place of
a proc file, or read symbolic links. Use the helper's entries and hashes for the report.
A nonempty IVPS yields `content_review_required`, not acceptance; continue the content
and snapshot checks below only then. Complete the requested evidence report with the
input classification, confirmed SDK root and minimum missing evidence, retaining the
inventory. A fatal IVPS state stops here without architecture/sensor reads or placeholder
description/INI output. Existing normalized inputs do not count as new collection.

| Input file                     | Supplies                                                                           | If missing                                      |
| ------------------------------ | ---------------------------------------------------------------------------------- | ----------------------------------------------- |
| `proc_ivps.log`              | Filter chain, Grp/Chn, resolution, FBC, cascade, FPS; also carries the appended `rgn` section and the `/proc/interrupts` tail (§2.7) | **fatal** — §3 cannot be built          |
| `proc_ppl_topo.log`          | `link_table` (§3 `Link` column), `tcm` (sensorName + slave judgement), `sensor lib` (sensor model evidence), `ive` op counters, `vin/ai_isp` (AI-ISP model name), npu `top_detail`/`top_sum` (NPU usage + `model_name`), `lsmod` (VO/VDEC/TX ko evidence), `axmodel files` list, node list | `Link` → `<TBD>`; sensor model must be asked; SKEL/IVES/NPU rows uncertain |
| `proc_venc.log`              | downstream VENC,`nEncoderType`/`enRcMode`/`u32Bitrate`                       | encode params →`<TBD>`                       |
| `proc_jenc.log`              | JPEG channel                                                                       | JPEG rows uncertain                             |
| `proc_isp.log` (isp/info + isp/status)    | **`Sensor Attr` (isp/info): `nSettingIndex`, `eMasterSlaveSel`, configured `fFrameRate`, W/H, `eSnsMode`, `eRawType`, `eBayerPattern` (§2.5a — read this first)**; `Sensor Info`: `snsChipId` (sensor model **candidate set** — the IDs collide, §2.5b), busType/busId; MCLK; **`Loadbin Status` (isp/status): full path of the loaded tuning bin (§2.5a2)** | §2.5 falls back to the expensive enum reverse-lookup; INI sensor section →`<TBD>` |
| `proc_vin.log` (vin/attr)    | `SnsIntfType`/`PixelFmt`/`BayerPattern`/`SnsMode`; **`AiIspEn` + `Pipe AIISP AiWorkMode` (the decisive AI-ISP test, §2.6)** | INI fields →`<TBD>`; AI-ISP usage becomes undecidable |
| `proc_pool.log`              | VB Pool reference; `mem_cmm_info` CMM block names (loaded-model evidence, §2.6)   | pool derivation falls back to the §7.3 rules; loaded-model list degrades to `top_detail` only |
| RGN/OSD presence             | **inside `proc_ivps.log`** — the collector appends `/proc/ax_proc/rgn` to it (`ax615_log_collection.sh:157`). There is **no** separate `proc_ivps_gdc_rgn*.log` | §4 RGN →`<TBD>`                             |
| Audio AI / AO         | ⛔ **not collected by design.** `ax_audio_proc()` exists in the collector but is not called from `ax_log_collecttion()` — and the same is true of the ax525, m57 and generic/650 collectors, so this is an upstream-wide choice, not an AX615 omission. Use the **`link_table` audio rows** in `proc_ppl_topo.log` — `AI`/`AO`/`AENC`/`ADEC` appear there as link endpoints, then cross-check the `i2s_mst` IRQ count (§2.7), where a zero is a strong negative | §4 audio →`<TBD>`                           |

**The dump must have been taken while the customer application was running.** A runtime snapshot
with no media pipeline captured is unusable. Check `proc_ivps.log`: if it contains only the
section headers with **no data rows**, the required topology was not captured. An idle/exited
application, missing driver or failed/truncated collection are possible causes, not established
facts. Stop and ask for a usable capture with the intended pipeline active; do not reconstruct
topology from an empty dump or infer that the application never ran.

For this fatal missing/empty-topology branch, deliver an inventory/blocker report and
the minimum required recollection evidence only. Do not write a placeholder `ppl_des`
or INI: there is no reconstructed topology to hand to generation. Stop at Step 1;
do not load architecture/sensor references for a derivation that cannot proceed.
State the observed file condition and the evidence limit directly: topology was not captured,
runtime state is unverified, and application execution history is unknown. Keep unsupported
historical conclusions out of the report, including lists that repeat them as quoted examples.

**General rule — a file that is present but empty counts as missing.** Apply that row's
"If missing" column, with one wording difference: report it as **"present but empty"**, never as
"not collected". The two have different causes (the module was idle or its driver was not loaded,
versus the collector never ran that step), and only the first tells the reviewer something about
the customer's system. `proc_ivps.log` remains the one case where this stops the run, per the
paragraph above.

**A dump may contain several snapshots of the same node** (the collector was run more than once
into the same directory, or the section was appended). When a node appears more than once,
**use the last complete occurrence** and say so in the report's §5 Snapshot Caveats. The last one
is the closest to the state the rest of the dump describes. ⛔ Never merge fields across
occurrences — a merged view can show a combination that never existed at any instant.

⚠ **Use the real section names.** They are abbreviated in the driver output
(`kernel/osdrv/private_drv/ivps/main/ax_ivps_proc.c:92` onwards):
`GRP INFO`, `CHN INFO`, `FILTER INFO`, `SCALE RANGE INFO`, `VPP INFO`, `VGP INFO`, `GDC INFO`.
There is no `GROUP INFO`, no `CHANNEL INFO` and no `CASCADE INFO` — grepping for those matches
nothing, which would make this emptiness check report every dump as empty.

**Distinguish `[ABSENT]` from missing.** `proc_ppl_topo.log` writes an explicit
`[ABSENT] /proc/ax_proc/<node>` marker when a node does not exist. It proves that path was absent
at capture time, not that the feature can never exist or inference was never used. A missing
*file* has unknown collection provenance; it may have been omitted, lost or truncated. Never
conflate these with a present-but-empty section or promote any one to a feature-state verdict.

**Content check for `proc_ppl_topo.log`**: inventory `lsmod`, `axmodel files`, `tcm`, `sensor lib`,
`vin/ai_isp` and link sections individually. Missing sections may indicate an older collector,
partial/lost output or unsupported nodes; only supplied collector provenance can establish the
version. Preserve available evidence and mark affected fields unknown. A missing disk-model list
does not invalidate captured kernel Links or independently proven sensor fields. Request targeted
evidence only when it is required for the requested conclusion/gate; do not demand a new board
connection/full capture merely because optional metadata is missing. Descriptive output may
continue with explicit gaps, while unresolved required generation/deployment gates stay blocked.

⛔ **The npu section is checked differently — `npu enable (original):` is NOT a version marker.**
The current script prints that line **only when `/proc/ax_proc/npu` is a directory**
(`ax615_log_collection.sh:568-572`); when the NPU driver is not loaded it takes the `else` branch
and writes `[ABSENT] /proc/ax_proc/npu` (`:589`) — no `npu enable` line at all. Treating its
absence as "old script" would reject every NPU-less board's dump, and re-collecting would produce
the identical file, so the run could never proceed. The npu section is current-format when it
contains **either**:

| npu section contains | What it says about the collector | Version verdict |
| --- | --- | --- |
| `npu enable (original):` | the node was a directory at collection time | current format |
| `[ABSENT] /proc/ax_proc/npu` | the node did not exist at collection time | current format |
| neither | the node was a plain file (`:586-587` branch), or the section was truncated | flag as incomplete, then ask |

Only the third row justifies asking for a re-dump on npu grounds.

⛔ **This table decides the collector version and nothing else.** It does **not** settle whether the
NPU is in use — that verdict belongs to §2.3 and §2.6 and requires their own evidence chain, where
`mem_cmm_info` is the load-time authority. An `[ABSENT]` npu section is not a substitute for it.
Nor does this table pre-empt Step 0 item 3: `none` is earned by finding **zero non-`#ax_isp_model#`
`npu_*` blocks**, never by reading `[ABSENT]` here. Writing "NPU not in use" off this table alone
would contradict §2.3, which permits that conclusion only when *no such channel* **and** *empty
`top_detail`* **and** *no non-`#ax_isp_model#` NPU blocks in `mem_cmm_info`* all hold.

⚠ **Cross-check `[ABSENT]` against the rest of the dump before believing it.** The same
`proc_ppl_topo.log` also carries `lsmod` and an `ls /proc/ax_proc` listing, and `proc_pool.log`
carries `mem_cmm_info`. Weigh them like this:

| Contradicting evidence | Strength | Why |
| --- | --- | --- |
| `ax_npu` listed as `Live` in `lsmod` | **decisive** | the driver that creates the node is loaded |
| an `npu` entry in the `ls /proc/ax_proc` listing | **decisive** | the node was there when the listing was taken, seconds apart |
| `npu_*` blocks in `mem_cmm_info` | supporting | CMM allocation implies a working NPU path, but the proc node could in principle be trimmed while the driver runs |

If either decisive row fires, the dump **contradicts itself**: it was edited, spliced from two
collections, or taken across a driver load. **Report the contradiction and do not silently pick a
side.** A dump that disagrees with itself invalidates every NPU conclusion drawn from it, and the
reproduction must not proceed on the NPU rows until the user resolves which reading is real.
If only the supporting row fires, report it as an anomaly and continue — state in the report that
the proc node was absent while CMM blocks were present.

## Step 2: Parse into an Intermediate Model

Read `<flex_vision>/data/ppl/media_n8_ppl.md` §7.2–§7.4 first for the target field semantics.

### 2.1 IVPS topology (the core)

From `/proc/ax_proc/ivps`, four sections matter:

| proc section     | Columns used                                                                                                  | Maps to                         |
| ---------------- | ------------------------------------------------------------------------------------------------------------- | ------------------------------- |
| `GRP INFO`     | `GrpId`, `Frc(src:dst)`, `InFps`, `OutFps`, `ChnNum`, `FilterNum`                                 | sensor→Group binding, FPS      |
| `CHN INFO`     | `GrpId`, `ChnId`, `Frc(src:dst)`                                                                        | `IVPS Grp/Chn` column         |
| `FILTER INFO`  | `GrpId`, `ChnId`, `FltId`, `Engine`, `DstW`, `DstH`, `Format`, `Fbc`, `Level`, `bInplace` | Filter chain, resolution, FBC   |
| `VPP INFO`     | `bCasc`, `CascNum`, `bMirror`, `bFlip` (`ax_ivps_proc.c:412-422`)                               | `cascade` in the Filter chain |

⚠ The section names are abbreviated — `GRP`/`CHN`, not `GROUP`/`CHANNEL` — and the
cascade columns live under **`VPP INFO`**; there is no section called `CASCADE INFO`.
The full set emitted is `GRP INFO`, `CHN INFO`, `FILTER INFO`, `SCALE RANGE INFO`,
`VPP INFO`, `VGP INFO`, `GDC INFO`.

**`Engine` column values** are printed from a fixed table
(`kernel/osdrv/private_drv/ivps/main/ax_ivps_proc.c:26`):
`{"GDC", "VPP0", "VPP1", "VGP", "SCL", "SCL", "NULL"}`.

Filter chain reconstruction:

| Observed                                            | Filter chain notation  |
| --------------------------------------------------- | ---------------------- |
| single filter,`Engine=SCL`/`VPP*`, `bCasc=0`  | `SCL→`              |
| `Engine=SCL` then `Engine=VGP` (`bInplace=1`) | `SCL→VGP→`         |
| `bCasc=1`, `Engine=SCL`                         | `SCL cascade→`      |
| `bCasc=1` plus a VGP filter                       | `SCL cascade→VGP→` |

`Engine=GDC` is the Group-level dewarp filter, **not** a business channel — do not emit a §3 row for it.

### 2.2 Link column

The collector captures **two** link tables. Read both — they do not agree, and the difference
matters.

```text
#  link_table          (user space)   (IVPS 0 1) -> (VENC 0 1)
#  link_table_kernel                  (VPP  0 1) -> (JENC 0 1)   Engine (2:VPPVGP --> 3:JENC)
                                      (VPP  0 1) -> (VGP  0 1)
                                      (VGP  0 1) -> (JENC 0 1)
```

Same channel, two stories. On the board this was measured on, IVPS chn1 is the **JPEG snapshot**
channel (`[EncodeChn1] nEncoderType = 2`), so the kernel table is the accurate one: the user-space
table reports JENC destinations as `VENC`, and it collapses the IVPS-internal VPP→VGP hop entirely.

| Question                                    | Which table                                                     |
| ------------------------------------------- | --------------------------------------------------------------- |
| is this channel linked at all?              | either — both list the same Src set                              |
| **which module does it feed (VENC vs JENC)?** | **`link_table_kernel`** — user space says `VENC` for both |
| which engine (VPP / VGP / GDC) is on the hop? | **`link_table_kernel`** only (`Engine(src->dst)` column)    |
| `Mode` / `Line` (→ `SwLowMem`)        | either                                                            |

**Rule: when the two disagree about a destination module, the kernel table wins.** Cross-check the
JENC rows against `proc_jenc.log` — a channel that appears there is JPEG regardless of what the
user-space table said.

Rows read `(ModId GrpId ChnId) -> (ModId GrpId ChnId)  Mode : <mode>  Line : <n>`.

- IVPS chn appears as a **Src** with a VENC/JENC/other Dst → `link`
- IVPS chn present in `ivps` but absent from both tables as a Src → `nolink` (Frame mode)

These two tables are the **only** source for this column. Without them, use the
`media_n8_ppl.md` §8.3 convention as a *fallback heuristic* and mark it as inferred:
VENC/JPEG → `link`, SKEL/IVES → `nolink`.

### 2.3 Downstream module and channel naming

- `/proc/ax_proc/venc` prints the codec format name and profile
  (`ax_venc_proc.c:1028`, `AxVencCalGetEncFmtName()`, covering H264/H265/JPEG/MJPEG) plus
  `u32PicWidthSrc`/`u32PicHeightSrc` and RcMode/TargetBit.
- Match IVPS chn → VENC chn through `link_table`, then read that VENC channel's attributes.
- ⚠ **When every channel is `nolink`, `link_table` has no IVPS→VENC rows at all.** The binding
  then lives in application code (an L2 pump thread calling `AX_VENC_SendFrame`) and the dump
  cannot show it. Fall back to matching each VENC channel's `u32PicWidthSrc`/`u32PicHeightSrc`
  against the IVPS channel output sizes. If that is unambiguous, mark the binding **`inferred`**;
  if two IVPS channels share an output size, mark it `<TBD>` and name the colliding candidates.
  Never report a size-matched binding as `derived`.

**Channel semantic names are not in the dump.** Apply these heuristics and mark every one as inferred:

| Observation                                                | Inferred name   |
| ---------------------------------------------------------- | --------------- |
| highest resolution, H264/H265, ~25-30fps                   | `main stream` |
| JPEG/MJPEG codec, low fps (≤5)                            | `snapshot`    |
| second H26x channel, lower resolution                      | `sub stream`  |
| third H26x channel, cascaded                               | `sub stream2` |
| `nolink` + mid resolution (e.g. 1280x720) at reduced fps | `NPU` (SKEL)  |
| `nolink` + **smallest output in the group**, any aspect ratio + IVE present | `IVES`        |

⚠ **Do not put an absolute size threshold on the `IVES` row.** The IVES output size follows the MD
model, not a fixed convention: the shipped models are `axmd_{32,64,128}_864.axmodel`, so **864×128**
is as ordinary as the 256×128 the N8 scenario happens to use. Rank by *smallest output within the
group* instead — an absolute "small resolution" cutoff calibrated on 256×128 silently misses the
864-wide variants.

**"NPU present" is judged from activity, not node existence.** The `/proc/ax_proc/npu` directory
exists whenever `ax_npu.ko` is loaded — that alone proves nothing. Judge from the npu section of
`proc_ppl_topo.log`: `top_detail` listing task records (each with `model_name`) means the NPU is
actually running inference; `nputop info is not enabled!` means the collection script's enable
write failed (treat as unknown, not as a negative); `[ABSENT] npu` means the driver was not loaded
at all.

⚠ **An empty `top_detail` does NOT rule out a SKEL channel — it is a known false negative.**
Measured on a board running n8: IVPS chn3 was a `nolink` 1280×720 channel with `Frc 30.0:10.0` and
a non-zero `OutCnt`, and the application log said `SKEL threads started: 1 chn`, yet `top_detail`
was **completely empty** (enable verified as written, read back `1`). Inference is demand-driven,
so a short sampling window can contain zero tasks.

**Therefore rank the evidence: IVPS topology first, CMM block names second, `top_detail` third.**
A `nolink` channel at a typical model input size (1280×720, 640×640, …) with a reduced frame rate is
itself strong evidence of a SKEL path. Report an empty `top_detail` as *"SKEL channel configured, no
inference task in the sampling window"* — never as *"NPU unused"*. Only the combination *no such
channel* **and** *empty `top_detail`* **and** *no **non-`#ax_isp_model#`** NPU blocks in
`mem_cmm_info`* justifies "NPU unused".

⚠ **That third condition must exclude `#ax_isp_model#`, or it can never be satisfied.** Any board
whose tuning bin enables AI-ISP carries `npu_[xmw]_#ax_isp_model#` blocks permanently (§2.6), so a
literal "no `npu_*` blocks at all" reading would forbid the "NPU unused" verdict on every AI-ISP
board — including ones with no application model whatsoever. The threshold here is the same one
Step 0 item 3 uses: **zero blocks after subtracting the `#ax_isp_model#` ones.**

⇒ **The `vnpu0-irq` count (§2.7) cannot strengthen this verdict either way.** A non-zero count
survives from earlier in the same boot — measured on a dump whose NPU was provably idle — so it
neither confirms nor refutes current NPU use. The three conditions above stay as they are.

⭐ **`mem_cmm_info` carries a direct SKEL fingerprint that does not depend on inference at all.**
SKEL allocates its own named CMM blocks, visible in `proc_pool.log`:

```text
|-Block: phys(0x46017000, 0x4602BFFF), ... name="SKEL_LITE_OUT"
|-Block: phys(0x47373000, 0x473C5FFF), ... name="SKEL_LITE_RS"
```

`SKEL_LITE_OUT` / `SKEL_LITE_RS` present ⇒ **SKEL is instantiated**, regardless of what
`top_detail` says. Check these before reasoning about the `top_detail` false negative — they settle
the question outright. (The model's own blocks are the `npu_<lable>_<name>` ones described in §2.6;
these two are SKEL's working buffers.)

⚠ **Writing the enable node needs exactly 2 bytes.** `echo 1` (value + newline) works — verified on
a real driver: `rc=0`, read back `1`. `printf "1"` (1 byte) **fails with `rc=8`** and silently
leaves the previous value. Never use `echo -n`.

#### `top_detail` output format

Derived from `npu_debug.c` (`ax_npu_top_detail_proc_read` + `npu_debug_top_detail_show`), which is
authoritative — the layout comes from these `snprintf` calls:

```text
npu core: <core_name>	curr_model_name: <model_name>/<handle>

task_id        start-time(us)        waiting-time(us)    runing-time(us)    model-name/handle
<task_id>      <start_time>          <wait_time>         <run_time>         <model_name>/<handle>
```

Data rows are `%-15d%-22lld%-20lld%-19lld%s/%d`. Three parsing traps:

1. **The header misspells "running" as `runing-time(us)`** — match it literally.
2. **`model-name/handle` is the last column, `/`-separated and NOT fixed-width.** Split the row on
   the first 4 fixed-width fields, then `rsplit('/', 1)` the remainder — a model name may contain
   almost anything else.
3. **Records with `run_time == 0` are skipped** (`if (0 == ...run_time) continue;`), so the table
   can be shorter than the task count.

With more than one vNPU the block repeats per core, headed by `npu core: <name>_<n>`.

**Three distinct empty states — do not conflate them:**

| Output                              | Meaning                                                        |
| ----------------------------------- | -------------------------------------------------------------- |
| `nputop info is not enabled!`     | `enable` is 0 — the collection script's write failed ⇒ **unknown** |
| **completely empty** (no header)    | this read holds no vNPU valid record. ⛔ **Not** "NPU never used since boot" — the same board produced it with SKEL threads running (see below) ⇒ **cannot rule NPU out on its own** |
| header present, no data rows        | vNPU initialised but no task in the last `NPU_PROC_TOP_RECORDS_NUM` records ⇒ likewise cannot rule SKEL out |

⛔ **Neither empty state decides anything on its own.** "NPU unused" is earned only by the
three-way conjunction stated above: *no SKEL-shaped nolink channel* **and** *empty `top_detail`*
**and** *no non-`#ax_isp_model#` `npu_*` blocks in `mem_cmm_info`*. Reading either empty state as
"NPU unused" drops a SKEL channel the customer actually runs.

**Verified on a board (n8, V3.14.1, 2026-09-21) — this is real output, not a reconstruction:**

```text
npu core: vnpu_1        curr_model_name: subgraph_npu_0_b1/0

task_id        start-time(us)        waiting-time(us)    runing-time(us)    model-name/handle
20             63977577764           51                  6203               subgraph_npu_0_b1/0
36             64011117454           57                  6127               subgraph_npu_0_b1/0
52             64046509226           56                  6253               subgraph_npu_0_b1/0
```

All three traps above are confirmed by it. Note the model name is a **Pulsar2 subgraph name**, not
a file name — see §2.6 before reporting it to anyone.

An earlier run on the same board produced the **completely empty** second state even with SKEL
threads running, so both states are real and the distinction matters.

`top_sum` uses a different layout (same source file): a banner
`|      1. Buffered Taskes in NPU    |` (note: "Taskes"), then per core
`[---- core ----:` (or `[---- core <n> ----:` when multiple vNPUs) followed by
`[model / task buffered :\t%4d \trunned :\t%8d]`. It is a counter summary, not a task list — use
`top_detail` for `model_name` evidence.

### 2.4 INI side

| INI field                                              | Source                                                                                           |
| ------------------------------------------------------ | ------------------------------------------------------------------------------------------------ |
| `nSensorLibName` / `nSensorObjName` / sensor model | **derived in §2.5** — no proc node prints the model name                                   |
| `sdr/hdrSensorTuningBinName`                         | **mode in use: derived in §2.5(a2) from `Loadbin Status`; other mode: `null.bin` (asked only if the user explicitly wants that mode reproduced)** |
| `sensor_num`                                         | `proc_isp.log` sensor/info MCLK table + `proc_vin.log` DEV/PIPE enumeration                  |
| `eSnsClkRate`                                        | `proc_isp.log` → `MCLK INFO` table `ClkRate[Hz]`                                          |
| `nDevNode` / I2C addr                                | `proc_isp.log` → `REG INFO` table `I2cDev` / `DevAddr`                                  |
| `eInputMode` / `eSnsMode` / pixel format           | `proc_vin.log` → `VIN DEV ATTR` (`SnsIntfType`/`PixelFmt`/`BayerPattern`/`SnsMode`) |
| `eLaneNum` / lane map / `nRxDev`                   | `proc_vin.log` → mipi_rx/attr                                                                 |
| `nDataRate`                                          | `proc_vin.log` → mipi_rx/attr `DataRate`, **cross-checked against the matched setting enum's Mbps token — §2.5(c)**. The dump echoes back whatever the customer's INI set, including a wrong value |
| `nEncoderType` / `enRcMode` / `u32Bitrate`       | `proc_venc.log` channel table                                                                  |
| `nSettingIndex`                                      | **derived in §2.5** — printed by `Sensor Attr`; a printed `0` means auto-select, see §2.5(a1) |

### 2.5 Sensor model and setting index

**(a) Read the `Sensor Attr` line in `proc_isp.log` FIRST — it hands you most of this section**

`/proc/ax_proc/isp/info` opens with a `Sensor Attr` table that prints `nSettingIndex` and
`eMasterSlaveSel` **directly**, plus the **configured** frame rate:

```text
----------- Sensor Attr ------------------------
pipeId nWidth nHeight fFrameRate eSnsMode eRawType eBayerPattern TPen  eMasterSlaveSel nSettingIndex eSnsOutputMode
0      2688   1520    30.00      Linear   RAW10    RGGB          0     MASTER          1             NORMAL
```

Source: `msp/component/isp_proton/firmware/sns/ax_sns_proc_text.c:141` (header) and `:156` (row).

⚠ **This is a different proc tree from `vin/*`.** `isp/info` is printed by the **user-space**
isp_proton firmware (`msp/component/isp_proton/`), while `vin/attr`, `vin/statistics` etc. come from
the **kernel** ISP driver (`kernel/osdrv/private_drv/isp/`). Searching only one of the two is how
this skill originally concluded — wrongly — that none of these fields were printed anywhere.
**When looking for a field, grep both trees.**

Take from this line, at full confidence (`derived`, not `inferred`):

| Field                                    | Use                                                       |
| ---------------------------------------- | --------------------------------------------------------- |
| `nSettingIndex`                        | INI `sdrSettingIndex` / `hdrSettingIndex` — **done, unless it is `0`: see (a1)** |
| `eMasterSlaveSel`                      | INI `eMasterSlaveSel` (`MASTER` → 0, `SLAVE` → 1) |
| `fFrameRate`                           | the **configured** frame rate — see the FPS note in (c)   |
| `nWidth` / `nHeight` / `eSnsMode`  | cross-check against `vin/attr`                            |
| `eRawType` / `eBayerPattern`         | cross-check against `vin/attr`                            |

Only when this line is missing (`proc_isp.log` not collected, or an SDK old enough not to print it)
do you need the enum reverse-lookup in (c). **Run (c) anyway as a cross-check when it is cheap** —
if the enum match and `nSettingIndex` disagree, say so in the report rather than silently
preferring one.

**(a1) `nSettingIndex = 0` is a sentinel meaning "auto-select" — it is NOT enum index 0**

A printed `0` does not mean the sensor is running setting number 0. The drivers gate the override
on `> 0`:

```c
/* optional, Not Recommended. if nSettingIndex > 0 will take effect */
if (sns_mode->nSettingIndex > 0) {
    sns_setting_index = sns_mode->nSettingIndex;
}
```

(`smartsens_sc438hai/sc438hai.c:326-328`; `sc835hai` and `sc235hai` carry the identical guard.)
Index 0 is a range sentinel with no register table behind it —
`e_SC438HAI_setting_sel_min = 0` in `sc438hai_settings.h:26`, with the real settings starting at 1.

⇒ When `Sensor Attr` prints `nSettingIndex 0`, the **effective** setting was chosen by the driver
from W/H/`eRawType`/`eSnsMode`, in the if-chain that follows that guard inside the driver's
`pfn_sensor_set_mode` callback
(`sc438hai.c:288-293` for the 2688x1520/RAW10/Linear case, which resolves to index 1). The SDK's
own INI blueprint documents the same behaviour —
`data/ini/ax615/cfg_sc438hai_single_4lan.ini:37-38` reads *"4-lane SDR: idx=1 …, idx=5 …; current
eLaneNum=4 eSnsMode=1(SDR) -> auto match idx=1"*.

**What to do:**

| Printed value | INI `sdr/hdrSettingIndex` | Report |
| --- | --- | --- |
| `> 0` | write it verbatim | `derived` |
| `0` | **write `0`** — it faithfully reproduces the customer's code path (auto-select), and writing the resolved index instead would pin a setting the customer never pinned | `derived`, **but state that 0 means auto-select and name the index it resolves to** |

⛔ **Never report a printed `0` as "setting index 0" or as a derived index.** Resolve the effective
index by reading the target driver's `pfn_sensor_set_mode` callback (§2.5c) — this is the one case where (c)'s
"fallback only" status does not apply: (c) plus the driver source is the **only** way to know which
setting the board actually ran. A report that says "nSettingIndex = 0 (derived)" and stops there is
wrong in substance even though the number is copied correctly.

**(a2) Tuning bin of the running mode — read `Loadbin Status` in `isp/status`**

`proc_isp.log` also carries the **user-space** `isp/status` node (the same firmware that prints
`Sensor Attr`), and it contains a `Loadbin Status` table with the **full path of the tuning bin
currently loaded**:

```text
----------- Loadbin Status ---------------------
loadbinTime[us]         binFileName
59731                   /opt/etc/sc438hai_sdr_t_aiisp_reduce_fps.bin
```

Take the basename into `sdrSensorTuningBinName` or `hdrSensorTuningBinName` — whichever mode
`Sensor Attr` / `vin/attr` says the board was running (`derived`, not `inferred`). This is the
same two-proc-trees rule as (a): the claim "the tuning bin appears nowhere in kernel proc data"
was true of the kernel tree and wrong as a conclusion, because it never accounted for this
user-space node.

| Situation                                                     | `sdr/hdrSensorTuningBinName`                         |
| ------------------------------------------------------------- | ---------------------------------------------------- |
| `Loadbin Status` present (the normal case)                    | printed basename, for the mode the board was running |
| the other mode (board ran SDR only, HDR not exercised)        | `null.bin` (Step 5 rule) — the unexercised mode is not part of the reproduced scene; ask the user only if they explicitly want it reproduced |
| `Loadbin Status` absent (`proc_isp.log` not collected)        | ask in Step 0; if unknown, `null.bin` + flag in the report |

**(b) Model name — five sources, in descending order of directness**

| Source                                  | Section                                       | Covers                                              |
| --------------------------------------- | --------------------------------------------- | --------------------------------------------------- |
| `snsChipId` in `Sensor Info`        | `proc_isp.log`, just below `Sensor Attr`  | a register read-back, immune to stale `.so` files and to static linking — **but see the collision warning below: it is not unique** |
| `tcm/attr` SENSOR ATTR `sensorName` | `proc_ppl_topo.log` `#tcm#`             | TCM scenarios only, but it is the driver's own string |
| library mapped by the running process   | `sensor lib` → `mapped by running process` | dlopen and link-time loading                        |
| rootfs library list                     | `sensor lib` → `on rootfs`                 | conclusive only when exactly one library is installed |
| `gSns<name>Obj` symbol in the binary  | `sensor lib` → `static link fallback`      | statically linked applications **only** — see below |

`snsChipId` is matched against the `*_SENSOR_ID` macro in the driver's `*_reg.h`. To search the
tree, grep the driver directory for the hex value — the macro name then gives you the model.

⛔ **`snsChipId` does NOT identify a model on its own — the IDs collide.** Measured in this very
tree (V3.14.1): `snsChipId = ce78` matches **two** drivers —

```text
smartsens_sc438hai/sc438hai_reg.h:29:#define SC438HAI_SENSOR_ID        (0xce78)
smartsens_sc535hai/sc535hai_reg.h:27:#define SC535HAI_SENSOR_ID        (0xce78)
```

Both are SmartSens parts that report the same chip ID over I2C, and `ce78` is the id of the sensor
this skill was calibrated on — so the very first worked example hits the collision. **Grep for
*every* match of the hex value and treat the result as a candidate set, not an answer.**

⇒ **Rule: `snsChipId` narrows the field; it decides only when the grep returns exactly one macro.**
When it returns several, the model must be settled by another source (mapped library, `tcm`
`sensorName`, tuning-bin name) and the report must state that the chip ID was ambiguous and which
source broke the tie. If `snsChipId` is the *only* surviving evidence and it is ambiguous, stop and
ask the user which model the board carries — **never pick either one**, and never let resolution or
frame rate "break the tie": two sensors sharing an ID routinely share modes as well.

⚠ **The `gSns<name>Obj` scan yields one name only for statically linked binaries.** An application
that `dlopen`s its sensor library compiles in a *static mapping table* of every sensor it supports
(flex_vision's `common_isp.c` is exactly this), so the scan returns the whole table. Measured on a
board running flex_vision: **8 symbols** (`gSnsdummyObj`, `gSnsmis20s1Obj`, `gSnssc223apObj`,
`gSnssc4210Obj`, `gSnssc438haiObj`, `gSnssc5338Obj`, `gSnssc533haiObj`, `gSnssc835haiObj`) while the
sensor actually in use was `sc438hai`.

**Rule: if the scan returns more than one symbol, it is a mapping table — treat it as a candidate
set, never as the answer.** Intersect it with the other three sources. Only a single-symbol result
is evidence of the sensor in use.

Cross-check all four. `libsns_sc438hai.so`, `gSnssc438haiObj` and `sensorName=sc438hai` all
normalise to `sc438hai`. If they disagree (multiple sensors on the board, stale libraries), report
every value found and ask which one the failing pipe uses. If all four are empty, stop and ask.

⚠ **Agreement between sources is what makes the call, not the rank of any single source.** The
ranking above says which source is *hardest to fake*, not which one wins alone — and the top-ranked
one is ambiguous by itself (collision warning above). A model name is `derived` only when at least
two **independent** sources normalise to it; with one source it is `inferred` and must be labelled
so in the report.

**"Independent" means different failure modes, and the five-row table is not the list of sources —
the tuning-bin name counts too.** Use these classes:

| Class | Members | Fails when |
| --- | --- | --- |
| register read-back | `snsChipId` | never stale, but **ambiguous** when the ID collides |
| driver's own string | `tcm` `sensorName` | TCM scenarios only |
| deployment naming | mapped `.so`, rootfs `.so` list, tuning-bin filename, `gSns<name>Obj` | all stale together if the board was flashed with the wrong package |

⇒ **Two sources from the same class are not two sources.** `libsns_sc438hai.so` plus
`sc438hai_sdr_*.bin` is one class (deployment naming) — that is `inferred`, not `derived`, however
convincing it looks. An ambiguous `snsChipId` whose candidate set *contains* the answer counts as
**corroboration, not agreement**: it fails to exclude the alternative, so it cannot be the second
source. Say which classes you had, in those words, in the report.

**(c) Setting index by enum reverse-lookup — FALLBACK ONLY**

⚠ **Do not start here.** (a) gives you `nSettingIndex` outright. This subsection exists for two
cases: `proc_isp.log` is missing from the dump, or you want a cross-check. Everything below is
verified and correct — it is simply the expensive path.

Read `<sdk>/msp/component/isp_proton/sensor/driver/*<model>*/` and collect the setting enum members
(defined in `*_settings.h` or `*_reg.h`).

⚠ **Find the if-chain through the `pfn_sensor_set_mode` callback, not by guessing a function
name.** Measured across the tree (V3.14.1, 75 drivers): **73** register a
`pfn_sensor_set_mode` in their `AX_SENSOR_REGISTER_FUNC_T` — that callback is the entry point, and
its name varies per driver (`sc438HAI_sensor_set_mode` for sc438hai, `sc438hai.c:266`/`:599`).
Only **65** additionally carry a `<model>_select_setting()` helper, and **sc438hai — the sensor
this skill was calibrated on — is not one of them**, so grepping for `select_setting` in that
driver returns nothing. **Start from `pfn_sensor_set_mode`; treat `*_select_setting()` as a helper
that may or may not exist.**

The member name encodes every dimension, but **field order and spelling differ between drivers** —
parse by pattern, never by position:

```
e_SC438HAI_2688X1520_SDR_10bit_RGGB_30FPS_2LANE_27M_900Mbps_SLAVE
e_MIS20S1_MIPI_2LANE_900M_1280X720_SDR_RAW12_60FPS_27M_MASTER
e_OS04A10_2lane_SyncSlave_2688x1520_10bit_Linear_30fps
```

| Dimension         | Pattern in the enum name                | Dump source                                        | Strength     |
| ----------------- | --------------------------------------- | -------------------------------------------------- | ------------ |
| resolution        | `<W>X<H>`                             | `proc_vin.log` VIN PIPE ATTR W/H                 | strong       |
| SDR/HDR           | `SDR` / `HDR` / `LINEAR`          | `proc_vin.log` VIN DEV ATTR `SnsMode`          | strong       |
| bit depth         | `<n>BIT` or `RAW<n>`                | VIN DEV ATTR `PixelFmt`                          | strong       |
| Bayer pattern     | `RGGB` / `BGGR` / `GRBG` / `GBRG` | VIN DEV ATTR `BayerPattern`                      | strong       |
| MIPI lanes        | `<n>LANE`                             | `mipi_rx/attr` `LaneNum`                       | strong       |
| data rate         | `<n>MBPS`, or bare `<n>M` ≥ 80     | `mipi_rx/attr` `DataRate` — **cross-check against the enum, see below** | strong **once cross-checked** |
| MCLK              | bare `<n>M` within 12–60             | `proc_isp.log` MCLK INFO `ClkRate[Hz]`         | strong       |
| AHD channel count | `<c>X<n>LANE` — `c` is channels   | VIN DEV count                                      | strong       |
| HDR sub-mode      | `STAGGER` / `DCG` / `VC` / `DOL` / `VS`  | VIN DEV ATTR `SnsMode` variant          | medium       |
| frame rate        | `<n>FPS`                              | `proc_isp.log` `Sensor Attr` `fFrameRate` (configured); `InFps`/`OutFps` only as fallback | strong / **weak** on fallback |
| master/slave      | `SLAVE` / `MASTER` / `SyncSlave`  | `proc_isp.log` `Sensor Attr` `eMasterSlaveSel`; TCM VSYNC STATUS block as fallback (below) | strong / **indirect** on fallback |

⚠ **`LINEAR` and `HDR` can both appear in the same name.** sc438hai idx=2 is
`e_SC438HAI_2688X1520_LINEAR_10bit_RGGB_30FPS_HDR_4LANE_27M_756Mbps` — `LINEAR` here describes the
readout, not the dynamic range. Taking the *first* match of `SDR|HDR|LINEAR` misclassifies it as
SDR. **Always let `HDR` win when both are present**; only map `LINEAR` to SDR when no `HDR` token
exists.

⛔ **`DataRate` is Mbps, and it must agree with the sensor setting — cross-check it, never copy it
blindly.** `mipi_rx/attr` prints `nDataRate` exactly as the application set it: INI `nDataRate` →
`stMipiAttr.u32DataRate` (`src/media_ctrl/media_cfg.c:289`) → `tMipiAttr.nDataRate`
(`src/sdk_hal/sdk_hal_sensor.c:181`), and the kernel proc handler prints the stored value with no
conversion (`isp_periph/mipi_rx/src/mipi_proc.c:127`). **It is a configured value echoed back, not
a measurement** — so a dump can echo back a wrong one.

The INI blueprints state where the right value comes from
(`data/ini/ax615/cfg_sc438hai_single_4lan.ini:63`):

```ini
nDataRate      = 900                    ; MIPI data rate (Mbps) -- source: idx=1 enum 900Mbps
```

⇒ **The setting enum is the authority; the dump value is a cross-check.**

| Dump `DataRate` vs the matched setting's rate | What it means | What to write in the INI |
| --- | --- | --- |
| equal (the normal case) | the customer configured it correctly | that value, `derived` |
| differs, but plausible for the mode | a deliberate customer override, or a near neighbour | the **dump** value, `derived`, and note the enum's value in the report |
| far below what the mode needs (see the sanity check) | **the customer's INI is misconfigured**, or the dump came from a system already carrying a bad value | the **enum's** value, marked `inferred`, and **report the customer's value as a configuration anomaly** |

**Sanity check** — the minimum the mode needs is
`W × H × bit_depth × fps ÷ lanes`, ignoring blanking. For 2688×1520 RAW10 @30fps on 4 lanes that is
**≈306 Mbps per lane**, which the 900 Mbps setting clears comfortably. A dump reporting
`DataRate 80` for that mode is therefore **impossible as a working configuration** and must not be
propagated into the generated INI.

⚠ **Measured, and it is this skill's own bug to avoid**: an earlier ppl-repro run copied
`DataRate 80` out of a dump straight into `cfg_demo2.ini` and labelled it `derived: … this is what
the board ran`. Re-collecting from a board running that INI reproduces the 80 — the value echoes
itself and *looks* like hard evidence on every subsequent pass. **A round trip through a generated
INI is not independent confirmation.** When the dump's value and the enum's disagree, suspect the
dump first; only the enum is anchored to the sensor's real register set.

**Use `DataRate` as a matching dimension only after it passes this check.** If it fails, drop it
from the enum match (the remaining strong dimensions still narrow the field), say so in the report,
and do not read "no setting matches this rate" as evidence of a wrong sensor model.

Dropping it costs discriminating power: for sc438hai at 2688x1520/SDR/4-lane/27M/30fps it leaves
**idx=1 (900Mbps) and idx=5 (720Mbps, "vblank +") indistinguishable** — every other strong
dimension is identical. That is a genuine ambiguity, and (d) below says what to do with it.

⚠ **Three different FPS values live in one dump. Know which is which.**

| Value                                    | Where                                  | Nature         | Use for the enum match |
| ---------------------------------------- | -------------------------------------- | -------------- | ---------------------- |
| `fFrameRate`                           | `proc_isp.log` `Sensor Attr` (a) | **configured** | ✅ **use this**        |
| `Frc(src:dst)`                         | `proc_ivps.log`                      | **configured** | reliable for the §3 table |
| `InFps` / `OutFps` / VENC `RecvFps` | `vin/statistics`, IVPS, VENC         | **measured**   | ❌ weak — upper bound only |

Measured on a board running n8 with a `30FPS` sensor setting: `Sensor Attr` printed
`fFrameRate 30.00` while IVPS `GRP INFO` reported `InFps 0.11 / OutFps 0.11` and VENC
`RecvFps 0.9` — AE slow-shutter had dropped the real frame rate by two orders of magnitude.
Matching the enum against `0.11` would miss **every** setting the sensor has; matching against
`fFrameRate` hits it directly. If `Sensor Attr` is unavailable, fall back to the **upper bound** of
the measured values and use FPS only as a tie-breaker — never let it override resolution, lanes,
MCLK or data rate.

⚠ **Master/slave: prefer `eMasterSlaveSel` from (a).** It is printed directly in `Sensor Attr`
(`MASTER` / `SLAVE`). The `tcm` evidence below is the **fallback** for dumps without
`proc_isp.log`, and a useful cross-check otherwise — it rests on the `tcm` **directory**
(`attr` + `status`, not a single file):

| `tcm` content                                            | Conclusion                       |
| ---------------------------------------------------------- | -------------------------------- |
| `AX TCM VSYNC STATUS` block present                      | **slave** — SoC drives the sync pulse |
| only `AX TCM SENSOR ATTR`, `workMode=low_power`        | AOV low-power, **not** slave     |
| only the `AX TCM VERSION` header in both nodes           | TCM unused ⇒ **master**         |
| `[ABSENT]`                                               | driver not loaded ⇒ **master**  |

The VSYNC block is gated by `vsync_init_flag`, which is why an unused TCM prints nothing but the
version banner (verified on a board running flex_vision n8 in master mode).

⚠ **Normalise `sync` per driver before comparing — the suffix convention differs.** Decide the
convention by scanning the driver's *whole* enum family first:

| Family contains            | Meaning of a name with no suffix | Drivers                                          |
| -------------------------- | -------------------------------- | ------------------------------------------------ |
| only `_SLAVE`            | **MASTER**                       | sc438hai, os04c10                                |
| explicit `MASTER` + `SLAVE` | literal                       | gc2083, mis20s1, os04a10, sc200ai, sc535hai      |
| only `MASTER`            | literal (no slave setting exists) | gc4653, gc4663                                   |
| neither                    | dimension does not apply — drop it from the match | the remaining ~62 drivers        |

Comparing a bare `SLAVE`/`MASTER` token without this normalisation silently yields **zero matches**
for drivers like sc438hai, whose master settings carry no suffix at all.
Only **7** drivers actually ship `_SLAVE` settings (gc2083, mis20s1, os04a10, os04c10, sc200ai,
sc438hai, sc535hai); gc4653/gc4663 have a `MASTER` suffix but no slave counterpart.

**(d) Ambiguity handling (fallback path only)**

Matching the strong dimensions normally leaves exactly one enum. Measured across the whole driver
tree (V3.14.1, 297 settings in 69 drivers): resolution + FPS + SDR/HDR + bit depth + lanes alone
leaves 43 ambiguous groups; adding MCLK, data rate and channel count cuts that to 19; adding
master/slave and the HDR sub-mode leaves 6; only **one** group survives a residual-token compare —
`e_OS04A10_4lane_2688x1520_10bit_DCG_VS_HDR_30fps` vs `..._DCG_HDR_30fps`, where `VS` marks a third
very-short exposure frame. Treat `VS` as part of the HDR sub-mode, not as a dynamic-range token.

When more than one candidate survives, list them all together with the part of the name that
differs — `VBLANK6MS`, `Type2` / `Type3`, `NONC`, `1CHSDR` / `2CHDDR`, `DCG` — and **ask the user to
choose**. Never pick the first match silently: those residual tokens encode real hardware
differences (blanking, MIPI clock continuity, channel muxing) whose semantics the dump cannot
resolve.

**When no user is reachable, or the user does not know: resolve it from the driver, do not stall.**
Asking is the preferred path, not the only one — a run that cannot ask must still finish.

1. **Read the driver's `pfn_sensor_set_mode` callback and take the branch the dump's W/H/`eRawType`/`eSnsMode`
   select.** The driver's if-chain is ordered, so it resolves the ambiguity the same way the board
   did — this is exactly how `nSettingIndex = 0` behaves at runtime (a1). For the sc438hai
   900 vs 720 Mbps case above, the chain hits idx=1 first (`sc438hai.c:288-293`), which is what the
   board ran.
2. Record the outcome as **`inferred`, never `derived`**, and name both the surviving candidates
   and the source line that broke the tie.
3. List it in the report's "Fields Requiring Human Confirmation" anyway, so the customer can
   correct it.

⚠ **This fallback is only valid when the driver source for that exact model is available in the
SDK tree you were given.** Without it, keep `<TBD>` in the report/comment, list every candidate, and say the
tie is unresolved — guessing among residual tokens is still forbidden.

**Recording the result.** The INI fields are named `sdrSettingIndex` and `hdrSettingIndex` — there
is no field literally called `nSettingIndex` in the INI, even though that is the proc column name
and the SDK struct member. Write the value straight into Step 5:

| Situation                                              | `sdrSettingIndex` / `hdrSettingIndex`                |
| ------------------------------------------------------ | ------------------------------------------------------ |
| `Sensor Attr` present, printed value `> 0`           | the printed `nSettingIndex`, for the mode the board was **actually running** |
| `Sensor Attr` present, printed value `0`             | **`0`** — the sentinel reproduces the customer's auto-select path (a1); additionally report which index it resolves to, and never call the 0 itself "the setting index" |
| the other mode (board ran SDR only, HDR not exercised) | unknown in the report/comment; a numeric draft placeholder is allowed **only after proving this mode cannot be exercised** at startup or by any enabled switch. Mark it not dump evidence and keep the switch disabled until confirmed (Step 5). Otherwise block deployment and emit no guessed numeric assignment. |
| `Sensor Attr` absent, enum match unique                | the matched index, marked `inferred`                   |
| `Sensor Attr` absent, enum match ambiguous             | resolve via the driver's `pfn_sensor_set_mode` callback per (d), marked `inferred`; if unavailable/unresolved, `<TBD>` belongs in the report/comment only and active-mode deployment is blocked |
| no enum matches at all (sensor not in the SDK tree, or a non-standard decoder chip) | `<TBD>` in the report/comment, request the exact missing index; no guessed active-mode numeric assignment, deployment blocked |

### 2.6 Model inventory — five sources, cross-checked

**AI-ISP models and application models leave completely different traces. Never use one
judgement for both.** Cross-check all five sources below; each answers a different question.
All of this was verified on a board running n8 (V3.14.1, 2026-09-21).

| Source | Answers | Section in the dump |
| ------ | ------- | ------------------- |
| `vin/attr` → `AiIspEn` and `Pipe AIISP AiWorkMode` | **whether AI-ISP is enabled at all** — the decisive test | `proc_vin.log` → `vin/attr` |
| `/proc/ax_proc/vin/ai_isp` | which AI-ISP model is loaded, **by name — only while it is actually running** | `proc_ppl_topo.log` → `vin/ai_isp` |
| `mem_cmm_info` CMM block names | **every model currently loaded in the NPU** (load-time state) | `proc_pool.log` → `mem_cmm_info` |
| npu `top_detail` / `top_sum` | which models actually ran **inside the sampling window** | `proc_ppl_topo.log` → `npu` |
| `axmodel files` list | what exists on disk | `proc_ppl_topo.log` → `axmodel files` |

#### AI-ISP: a two-level switch, so there are three states

AI-ISP has a pipe-level master switch (`bAiIspEnable`, only honoured at `AX_VIN_CreatePipe`) and
a per-frame switch (`nAiWorkMode`, set through `AX_ISP_IQ_SetSceneParamEx`). Both appear in
`vin/attr`. **Read them before concluding anything about AI-ISP:**

| `AiIspEn` / `AIISP` | `AiWorkMode` | `vin/ai_isp` | Meaning |
| --- | --- | --- | --- |
| 0 | — | empty | pipe was not created for AI-ISP ⇒ the scenario does not use it |
| 1 | `OFF` | **header only, no PIPE rows** | path built and **models loaded**, but the per-frame switch is off ⇒ AI-ISP **not running** |
| 1 | `ON` | PIPE rows with `CurModelName` | AI-ISP running; this is the only state that yields a model name |

⚠ **Measured on this board: `AiIspEn=1`, `AIISP=1 AiWorkMode=OFF`, and `mem_cmm_info` still had
two `#ax_isp_model#` model groups loaded.** So **"model loaded" does NOT mean "AI-ISP running"** —
the tuning bin (`*_t_aiisp_*.bin`) makes the SDK load the models regardless. Never infer AI-ISP
usage from the presence of the models.

**Measured output when `AiWorkMode=ON`** (2026-09-21, real board — this is no longer inferred
from source):

```text
---------------------- AI-ISP --------------------------
[PIPE-0]: AINR
index CurModelName-V0.0     RefCnt=3      ResetCnt=0    MaxPerfTime[us]=10032418
1     SC438_SDR_S4-BASE-NOF_1520x2688_12b_HCG_ISP1_A60X_I4-16X_00300_multi4_00001448916_260114_AX615.axmodel
CurTemporalBaseNrName
Mannul-MIS40H1-SDR-251103-S4-BASE-NOF-1029-model-Slice_3d_S4-BASE-NOF_SDR_iso100_3200_L100_1000_F1_C1_M1
CurSpatialBaseNrName
Mannul-MIS40H1-SDR-251103-S4-BASE-NOF-1029-model-Slice_2d_S4-BASE-NOF_SDR_iso100_3200_L100_1000_F1_C1
TimeType       CurTime        AveTime        MinTime        MaxTime [us]
Sw             542            554            542            566
Model          10032418       10032418       10032418       10032418
```

Three parsing traps in that block (`vin_proc_show.c:3100-3119`, gated at `:3099` by
`node_statis->enable && node_en`):

1. ⚠ **The "header" row is not a header — it carries values.** `RefCnt=3`, `ResetCnt=0` and
   `MaxPerfTime[us]=...` are data sitting on the same line as the column names `index` and
   `CurModelName`, and the `-V0.0` suffix is the statistics version spliced onto the column
   name (`"%-5s %-12s-V%-7s %-6s=%-6d ..."`). Do not treat this line as a pure column header.
2. **The model row is `<model_handle> <file name>`** — `1` here is the handle, not an index into
   anything. The name is a **file name, not a path**
   (`__extract_filename()`, `node_itp_ainr_comm.c:484-485`) and, unlike an application model,
   it is the **real `.axmodel` file name**.
3. ⚠ **`CurTemporalBaseNrName` / `CurSpatialBaseNrName` are label lines followed by a value line**
   (each printed with its own `"%-128s\n"`), and they hold the 3D/2D base-NR weight names, not
   model file names. They print `N/A` when empty. **Do not reverse the sensor model from them** —
   measured, they said `MIS40H1` on a board running **sc438hai**.

⚠ **An empty node is not an absent node.** With no application running, `vin/ai_isp` still prints
the `VIN VERSION` banner; with `AiWorkMode=OFF` it adds the `---- AI-ISP ----` header and nothing
else. Only `[ABSENT]` means the node does not exist.

⚠ **The NPU side is blind to AI-ISP — not just to its name, but to the fact that it is running.**
In the driver every AI-ISP model is called `#ax_isp_model#` (`npu_model.c:37`; `:573` uses it to
switch CMM partition). Measured with AI-ISP **actually running** (`AiWorkMode=ON`, `vin/ai_isp`
reporting `MaxPerfTime[us]=10032418`):

| NPU node          | Reading          | Verdict                                    |
| ----------------- | ---------------- | ------------------------------------------ |
| `top_detail`    | **empty**        | AI-ISP inference is not recorded as a task |
| `top_sum` used  | **`used : 0`** | not counted as a model handle either       |
| `mem_cmm_info`  | 9 `npu_*` blocks | **identical to the `AiWorkMode=OFF` run** |

⇒ **Never use any NPU node to decide whether AI-ISP is in use** — all three are silent about it,
whether it runs or not. `vin/attr` is the only test (§2.6 opening). And since `mem_cmm_info` reads
the same in both states, it confirms the CMM list is *load-time* evidence only.

Seeing `#ax_isp_model#` in `mem_cmm_info` means *"AI-ISP model loaded, name unknown here"*;
resolve the name from `vin/ai_isp`, and if that is empty, from the tuning bin's
`szModelListPath` (the bin name comes from `Loadbin Status` — §2.5(a2) — or from Step 0).

#### Application models: CMM block names prove *how many*, not *which file*

When the driver allocates model memory it builds the token `<partition>:npu_<lable>_<model_name>`
(`npu_model.c:530-538`), with `lable` in `x` (model complex), `m` (mcode), `w` (weight), `n`,
`swap`; `mem_cmm_info` prints every block as `name="..."` (`osal_mmz.h:116`). Grep the dump for
`npu_[xmwn]_` and `npu_swap_`. Measured example (n8, one SKEL model + two AI-ISP models = 9 blocks):

```text
name="npu_x_subgraph_npu_0_"      name="npu_m_subgraph_npu_0_"    name="npu_swap_1"
name="npu_x_#ax_isp_model#"       name="npu_m_#ax_isp_model#"     name="npu_w_#ax_isp_model#"   (x2)
```

**This is load-time state: the block exists for as long as the model is loaded, regardless of
whether any inference happened in the sampling window.** It therefore fixes the `top_detail` false
negative described in §2.3 — prefer it whenever you need "which models are loaded".

⚠ **`top_sum` section 3 (`Number of Handle for Model → used`) is NOT an equivalent count — do
not use it to validate the CMM list.** Two dumps from the same board, same n8 scenario:

| Dump                        | `mem_cmm_info`        | `top_sum` used |
| --------------------------- | ----------------------- | ---------------- |
| board had run 3 inferences  | 9 blocks ⇒ 3 models    | `used : 3`     |
| board had run ~0 inferences | 9 blocks ⇒ 3 models    | **`used : 0`** |

So `used` tracks something inference-dependent, not the number of loaded models. **When the two
disagree, `mem_cmm_info` wins** — it is the load-time evidence. Report the discrepancy rather than
silently reconciling it; a `used : 0` alongside a non-empty CMM list means "loaded, idle during the
window", never "no model loaded".

⚠ **You cannot recover an application model's file name from any runtime source.** The name is
resolved as follows (`npu_hal2_ops.c:1013-1071`): if the application passed
`AX_ENGINE_HANDLE_EXTRA_T.pName` it is used (a `"<cmm_partition>|<model>"` form is split on `|`);
**if it passed NULL the name falls back to the `model_name` embedded in the `.axmodel`, and
Pulsar2 writes the subgraph name there, not the file name.** SKEL passes
`extra.pName = nullptr` (`skel.cpp:309`), so on this board both `mem_cmm_info` and `top_detail`
report the SKEL model as **`subgraph_npu_0`** (`_b1` batch suffix in `top_detail`) — the deployed
file is `ax_ax615_pcd_algo_model_pro_V1.0.7.axmodel`, and nothing on the runtime side says so.

⇒ **Application model files can only come from the Step 0 user answer plus the `axmodel files` disk
list.** Use the runtime evidence for *how many models are loaded and which ones ran*, and say
explicitly in the report that the runtime name is a Pulsar2 subgraph name. Never present
`subgraph_npu_0` to the user as if it were the model file.
**When the user did not supply the names, this degrades one report field, not the run** — carry the
count/channel/footprint evidence through and mark the file name `<TBD — not provided>`
(Step 0, "When item 3 is not provided").

#### Disk scan can legitimately find nothing

With `aiispmodel_part=yes` (`build/projects/AX615_nand/project.mak:47-49`) the AI-ISP models are
packed into a dedicated 20M `aiispmodel` partition instead of `/opt/etc/models/aiisp/`, so the
`find`-based list cannot see them. **Treat the file list as corroboration only.**

#### What the reproduction actually needs (do not over-collect)

- **AI-ISP: whether it is enabled (`vin/attr`), and the name if it is running.** The name
  cross-checks the tuning bin from `Loadbin Status` (§2.5(a2)) or Step 0 — the bin's `szModelListPath` must
  contain the model reported by `vin/ai_isp` (`ax_isp_mod_ainr.c:294-310`).
- **Application models: the count, which channel they hang off, and their footprint — not the
  files.** The PPL model has exactly two AI slots (`SKEL`, `IVES`), and the reproduced scenario
  runs the SDK's own SKEL model, not the customer's `.axmodel`. **This is why an unanswered item 3
  never blocks the run** — the customer's file name is a deployment detail for whoever deploys the
  result, not an input to the reconstruction.

### 2.7 `/proc/interrupts` — the evidence source that can prove a negative

The collector appends `/proc/interrupts` to the **tail of `proc_ivps.log`** (under an
`#####interrupts#####` banner). It is independent of every `/proc/ax_proc` node, which makes it the
outside check on this skill's two weakest judgements: *"no `link_table` audio row ≠ no audio"* and
*"empty `top_detail` ≠ NPU idle"*.

⚠ **The counts are cumulative since boot, not a sampling window.** The two directions are therefore
not symmetric:

| Reading | What it establishes |
| --- | --- |
| **exactly 0** | that IRQ has **never** fired since boot — a **strong negative**, independent of the proc nodes |
| **non-zero** | it fired *at some point since boot*. It does **not** show the path was active when the dump was taken |

**Use it to rule things out, never to rule them in.**

| Line | Reads on |
| --- | --- |
| `<addr>.i2s_mst` | audio hardware. **0 ⇒ no audio path**, whatever `link_table` does or does not list |
| `csictrl0` / `csictrl1` | MIPI RX per controller. `csictrl1 = 0` ⇒ single sensor |
| `<addr>.i2c` | which I²C bus the sensor sits on — cross-checks `Sensor Info`'s `busId` |
| `H26xEnc` | H26x encoding has happened |
| `jpegIrq` | JENC has encoded |
| `ax_vin_irq0/1`, `vpp_isr`, `vgp_isr`, `gdc_isr` | VIN, and the three IVPS engines |

⛔ **Three lines that look useful and are not** — all three measured on one dump
(`flex_vision_demo` + `cfg_demo2.ini`, single sensor, one nolink H26x channel, one IVES channel,
no JPEG, no audio, no application model):

- **`vnpu0-irq` non-zero proves nothing about NPU use.** That dump read `vnpu0-irq = 12398` while
  `vin/attr` said `AiWorkMode=OFF` and all 12 `mem_cmm_info` NPU blocks were `#ax_isp_model#` —
  i.e. the NPU was demonstrably **not** running anything at collection time. The count was left
  over from an earlier AI-ISP session in the same boot. This is the concrete reason for the
  cumulative-counter caveat above. Only `vnpu0-irq = 0` carries information, and it then conflicts
  with any `AiWorkMode=ON` reading — report that as an evidence conflict rather than picking a side.
- **`jpegCustomIrq` is not a JPEG indicator.** It read **14792, identical to `H26xEncCustom`**,
  on a scenario with no JPEG channel at all, while `jpegIrq` was correctly 0. Use `jpegIrq`.
- **`ive = 0` does not rule out an IVES channel.** That dump had an IVES channel configured and
  `ive` still counted 0 — MD does not necessarily raise that IRQ. Keep using the §2.3 topology
  evidence for IVES; `ive` cannot even contribute a negative here.

## Step 3: Expressibility Check ★

**Run this before downstream code generation or deployment.** A blocked finding may still
produce descriptive `ppl_des`, INI draft and evidence report in Steps 4-6, clearly labelled
**deployment blocked**. Those outputs do not mean the gate passed.

`MEIDA_IVPS_CHN_FUNC_E` (`src/media_ctrl/media_cfg.h:69-75`) has exactly six values:
`VENC_MAIN` / `JPEG` / `VENC_SUB` / `VENC_SUB2` / `SKEL` / `IVES` — **five are wired up in the N8
baseline**; `VENC_SUB2` is declared only (see the encode-capacity note below).
`src/sdk_hal/` correspondingly provides only base/sensor/ivps/venc/ives/skel/audio/rgn.

If the dump shows the customer using any of the following, the topology **cannot be fully expressed**:

| Customer usage     | Evidence in dump                                         | Status                                   |
| ------------------ | -------------------------------------------------------- | ---------------------------------------- |
| VO display         | `link_table` Dst is VO; `lsmod` shows `ax_vo`; node list shows `vo` | **no PPL slot**                    |
| VDEC decode        | `lsmod` shows `ax_vdec`; node list shows `vdec` (vdec proc contents are **not collected** by the script) | **no PPL slot**                    |
| MIPI TX            | `lsmod` shows `ax_tx`; node list shows `tx`            | **no PPL slot**                    |
| IVE (not IVES/MD)  | `ive` op counters non-zero (general IVE ops, not IVES/MD) | **partially expressible**          |
| >4 unique enabled encode destination slots total | distinct VENC/JENC destination slots across all sensors and fan-out edges | exceeds the four explicit slots `0..3`; count both payload families together |
| AI-ISP runtime ON without a validated scenario activation route | `vin/attr` has `AiIspEn=1`, `AiWorkMode=ON`; cross-check `vin/ai_isp` | **activation/deployment blocker**; models and tuning bins alone do not pass this gate |
| >2 sensors         | `sensor_num` ≥ 3                                      | flex_vision INI supports`[sensor0..1]` |

`lsmod` and the node list are both in `proc_ppl_topo.log`. The `ive` node exists whenever the
driver is loaded — only the **operator invoke counters** (`IVE INVOKE INFO`, `TskNum`) distinguish
"actually used" from "loaded but idle".

**Generated-scenario capacity is ≤4 enabled unique destination slots total**, for either one or
two sensors. `ppl-create` writes the destination explicitly on each business edge
(`u32VencSlotIdx` from `VENC0..3` / `JENC0..3`); it does not select it from the IVPS row/channel
index. Count all sensors and fan-out edges together: `(0,0)→VENC0` plus `(0,0)→JENC1` consumes
two slots while creating one physical IVPS output. `VENC1` and `JENC1` alias the same service slot,
so assigning both as distinct destinations is a collision, not extra capacity. Reject duplicate
destinations, out-of-range slots and any requested slot that is unconfigured or disabled.

Payload mixes are allowed: `nEncoderType` supplies each configured slot's payload. H26x and JPEG
share the four-slot budget; there is no separate quota for either. The generated code must use the
matching payload/thread handling and enable slot3 when a single-sensor scene needs it. **IVPS
chn4 may feed an encoder in a generated scene** when the explicit destination is valid and the
physical IVPS configuration satisfies its own contiguity, geometry and consumer constraints.

**N8 baseline behavior only:** `src/media_ctrl/media_cfg.c:1441-1484` selects slots by row index,
`u32VencIdx = (u32Idx == 5) ? 3 : u32Idx` (`:1455`). N8 puts SKEL/IVES on chn3/4 and enables
slot3 only for two sensors (`:741`), yielding three encode destinations with one sensor and four
with two. These positions and this one-sensor ceiling are not restrictions on generated edge
tables. `media_cfg_parse()`'s enabled-slot validation remains necessary: an all-zero slot would
otherwise resolve to VENC chn0 and collide with the main stream.

⚠ **`VENC_SUB2` is declared but not wired up in the N8 baseline** (`src/media_ctrl/`): the `eFunc`
dispatch branches in `media_cfg.c` and `media_cmd.c` cover only `VENC_MAIN` / `VENC_SUB` / `JPEG`.
N8 itself does not use it. A customer third encoded stream is still **expressible** — `ppl-create`
generates a new `src/media_<name>/` and wires `VENC_SUB2` in there — so report it as
`sub stream2` and flag that the generated scenario must wire the enum and provide a VENC slot.
**Never emit `VENC_SUB2` into an INI or into anything that runs against the N8 baseline.**

**AI-ISP ON is a separate runtime expressibility gate.** Record the observed `AiIspEn`,
`AiWorkMode`, model name and tuning-bin evidence, then inspect the target scenario's activation
implementation. The N8 flex_vision blueprint does not call `AX_ISP_IQ_SetSceneParamEx`; setting
`bAiIspEnable`, loading AI-ISP models, changing the bin or running `qsdemo` does not supply a
validated activation route for a generated flex_vision scene. Until a validated implementation
is supplied, report **activation gate unresolved; code generation/deployment blocked** and the
required reference/runtime evidence. Steps 4-6 may describe the ON requirement and preserve its
evidence, but the orchestrator must not mark expressibility passed or advance to generation.
Do not invent an API implementation. The supplied route needs validation evidence for the same
platform/mode, activation timing, pipe selection and error/cleanup handling, plus a concrete
integration plan for the generated scenario. Once deployed, verify that scenario's own `vin/attr`
ON and `vin/ai_isp` evidence before claiming equivalence. Pre-generation validation concerns the
supplied implementation; the new scene's final runtime check follows generation/deployment.

**Unknown active-mode INI numeric fields are a deployment gate** (Step 5). A descriptive draft
may retain unknowns in comments/report, but neither a parser default nor an inferred guess clears
this gate; require the missing value to be confirmed/validated.

**Do not force unsupported paths into a usable enum.** Report them explicitly with a blocked gate.
An explicit decision to drop/approximate a path or extend flex_vision changes the reproduction
scope; record that decision before reassessing the gate. Descriptive output alone is not a pass.

## Output Location and Re-runs (applies to Steps 4-6)

**All three products go to one directory: `<flex_vision>/data/skills/ppl-repro/out/`.** Create it
if absent — it is deliberately not in git, since it holds customer data.

| Product | File name | Consumed by |
| --- | --- | --- |
| Scenario description | `ppl_des_<customer>.md` | `ppl-create` — pass it this absolute path; its Step 0 takes the path from the user, so nothing has to be copied into `data/skills/ppl-create/input/` (that directory holds the template and the shipped examples) |
| INI draft | `cfg_<sensor>_<customer>.ini` | `modify-ini` / `sensor-adapt`, or straight to the board's `/opt/etc/` |
| Evidence report | `ppl_repro_<customer>_report.md` | the human reviewing the reproduction |

`<customer>` is the same token in all three names — pick it once, at the start of Step 4, and reuse
it verbatim. Use a short filesystem-safe slug (`acme`, `cust_a`), not a free-form description.

**Re-runs: never delete anything in `out/`.** Different customers coexist by name; the only
collision is re-running the *same* customer. Before writing, list the existing
`out/*<customer>*` files and, if any exist, say so and ask which to do:

| Choice | When it applies |
| --- | --- |
| Overwrite | the previous run was wrong or incomplete — the normal case after a re-dump |
| New slug (`<customer>_2`, `<customer>_hdr`) | keeping both, e.g. comparing two dumps from the same customer |

**When no user is reachable, default to a New slug** (`<customer>_2`, `_3`, …) and say so
prominently in the report. Never overwrite unasked: a new file costs disk, an overwrite can destroy
`<TBD>` values someone filled in by hand. ⚠ If the caller pinned a slug, this default overrides it
— that is intended, and the report must state that the requested slug was already taken and which
one was used instead.

⛔ **Never overwrite silently, and never clear the directory.** A previous `cfg_*.ini` may carry
`<TBD>` values the user filled in by hand after the last run — that work is not recoverable from
the dump, and re-deriving it is exactly what this skill cannot do. Deleting also destroys the
ability to diff two dumps from the same customer, which is often how a regression is found.
The three files are always written as a set, so a partial overwrite cannot leave a mismatched
`ppl_des` / INI pair.

## Step 4: Emit `ppl_des_<customer>.md`

Write to `<flex_vision>/data/skills/ppl-repro/out/ppl_des_<customer>.md`, following the exact
structure of `ppl_des_template.md` so `ppl-create` can consume it unchanged.
Resolve the optional sibling template at `../ppl-create/input/ppl_des_template.md`. In a standalone
installation where it is absent, ask for the explicit template or installation of `ppl-create`;
retain the analysis but mark description generation blocked until a compatible template is supplied.
Do not invent a replacement schema or claim that a missing sibling was executed.

**Marking rules — this is the core integrity constraint of this skill:**

- Values derived from dump evidence: write the value directly.
- Values from a heuristic (channel names, fallback Link): write the value and append `<!-- inferred: reason -->`.
- Values not derivable at all: write `<TBD>` and list them in the report.

Fields that are **always** `<TBD>` (they do not exist in any runtime dump):

| Field                                               | Why                                                   |
| --------------------------------------------------- | ----------------------------------------------------- |
| §1 PPL scenario name                               | human intent                                          |
| §1 PPL scenario function                           | human intent                                          |
| §4`switch_res` / `switch_hdr` / `switch_rot` | compile-time capability, not runtime state            |
| §5 special features                                | human intent                                          |

⚠ **`SwLowMem` is NOT in this list — it is derivable.** The ivps driver does not print it, but
`link_table` in `proc_ppl_topo.log` does, per link:

```text
(IVPS	    0	    0) -> (VENC	    0	    0)   Mode :   SW_Low_Mem    Line :   128
```

Read the `Mode` / `Line` columns straight off the link rows. A link with a different `Mode` is not
in low-memory mode. (This also cross-checks the VB pool derivation: `Line : 128` matches the
`cam0W × 128` pool entry in §7.3.)

For §4 items that **are** observable, derive them:

| §4 item          | Evidence                                                                 |
| ----------------- | ------------------------------------------------------------------------ |
| Audio AI / AO     | ⛔ `proc_audio.log` is never collected (see Step 1 — an upstream-wide choice, not a bug). Use the **`link_table` audio rows** in `proc_ppl_topo.log` — `AI`/`AO`/`AENC`/`ADEC` appear there as link endpoints |
| RGN/OSD timestamp | **two tiers, not an `or`** — see the note below the table |
| RTSP              | not observable from proc →`<TBD>`                                     |
| NT debug          | not observable from proc →`<TBD>`                                     |

⚠ **The two RGN evidence sources are not interchangeable — they answer different questions, and
read as an `or` they return opposite verdicts on the same dump.** Rank them:

| Evidence | Verdict |
| --- | --- |
| `rgn` section (inside `proc_ivps.log`) lists region handles | OSD is **in use** — decisive |
| VGP filter present but the `rgn` section has no handles | overlay path is **wired but idle**; report it that way, **not** as "OSD present" |
| neither | no OSD |

The middle row is the common case to get wrong: N8 configures a VGP `bInplace` filter on chn1 and
chn2 unconditionally (`media_cfg.c:528-530`/`:547-548`), so a VGP filter proves only that the
application *can* draw, not that it does. Region handles are created at runtime by application
code, which is why the `rgn` section is the only one that settles it.

### Model requirements (derive when NPU is in use)

Build this from the five sources cross-checked in §2.6. **Do not gate it on `top_detail` having
task rows** — an empty `top_detail` only means no inference happened in the sampling window.

| Model kind         | Primary evidence                                                | Where it comes from                              |
| ------------------ | --------------------------------------------------------------- | ------------------------------------------------ |
| AI-ISP models      | `vin/attr` `AIISP`+`AiWorkMode` decide **whether it is used at all**; `vin/ai_isp` → `CurModelName` gives the name **only when `AiWorkMode=ON`**; otherwise fall back to the tuning bin's `szModelListPath` | sensor-adapt output (one SDR + one HDR per sensor) |
| Application models | count and footprint from `mem_cmm_info` blocks `npu_[xmwn]_<name>` / `npu_swap_*`, minus the `#ax_isp_model#` ones; **the file name is NOT recoverable — the runtime name is a Pulsar2 subgraph name** | Step 0 user input if given, else `<TBD — not provided>`; cross-check against the `axmodel files` list and `/opt/etc/skelModels/` |

Rules:

- **`mem_cmm_info` outranks `top_detail`** for "which models are loaded": it is load-time state,
  while `top_detail` only records tasks in the window. Use `top_detail`'s `model_name` to say
  which of them actually ran.
- **Never present a runtime model name as a file name.** `subgraph_npu_0` is what Pulsar2 wrote
  into the `.axmodel`; the deployed file has a different name entirely (§2.6). Report it as
  "1 application model loaded (runtime name `subgraph_npu_0`, file name from user input)", or
  "…, file name `<TBD — not provided>`" when Step 0 item 3 went unanswered.
- **Do not report AI-ISP as used just because `#ax_isp_model#` blocks exist** — measured case:
  models loaded, `AiWorkMode=OFF`, AI-ISP not running. `vin/attr` decides.
- A model present in the runtime evidence but absent from the `axmodel files` list is **not** an
  error: the scan only covers `/opt /home /root /mnt /userdata /tmp`, and with `aiispmodel_part=yes`
  the AI-ISP models are not in the filesystem at all (§2.6). Flag it in the report and rely on the
  Step 0 user answer; with no such answer, flag it and leave the name `<TBD — not provided>`.
- Conversely, `.axmodel` files on disk that appear in no runtime evidence were not used at dump
  time — list them as present-but-unused, do not add them to the scenario.
- If AI-ISP is running and the model reported by `vin/ai_isp` is not among the `szModelListPath`
  entries of the tuning bin (from `Loadbin Status` §2.5(a2), or Step 0), **say so explicitly** — that is a
  wrong-tuning-bin signal, not a detail to smooth over.
- If AI-ISP must run ON, record the target scenario activation route and gate status separately
  from the model inventory. Missing activation keeps generation/deployment blocked even when all
  model/bin names are known; preserve the requirement in the descriptive output.
- Write the conclusion into the report's Model Inventory section: which AI-ISP models the
  sensor-adapt step must produce, and which selected SDK application resources are needed for a
  topology run (typically `/opt/etc/skelModels/` for SKEL). Unknown customer model names do not
  block that run when the SDK consumer is usable. Record customer model count/footprint/channel as
  evidence, not an instruction to deploy an unidentified file. For customer inference reproduction,
  separately list the required compatible customer model and pre/postprocessing/result checks.
  Mark any SDK substitution as unverified for algorithm, output, workload and fault equivalence.

## Step 5: Emit the INI Draft

Write to `<flex_vision>/data/skills/ppl-repro/out/cfg_<sensor>_<customer>.ini`, using
`<flex_vision>/data/ini/ax615/cfg_sc438hai_single_4lan.ini` as the structural blueprint.

⛔ **Always emit all four `[EncodeChn0..3]` sections, even when the customer uses only one encode
channel.** A missing section does not disable the channel — it silently misconfigures it:
`com_cfg_parse.c:829-835` skips absent sections with `continue` and leaves the struct at its
`memset` zero, so `nEncoderType = 0` ⇒ **`PT_H264`** and `u32Bitrate = 0`. N8 creates VENC chn0/1/2
unconditionally (chn3 only with two sensors), so omitting `[EncodeChn1]` turns the JPEG snapshot
slot into a 1 fps H264 channel with zero bitrate, and the app starts anyway — nothing in the log
says the section was missing. (chn2 alone has a fallback: `media_cfg.c:713` substitutes 512 Kbps
for a zero bitrate. chn0 and chn3 have none.)

For slots the customer does not use, documented blueprint defaults may be explicit placeholders
only after the generated scenario proves those destinations unused/disabled; mark that evidence
in the comment/report. Do not omit the sections or invent active stream values. An unknown numeric
field in an active slot blocks deployment under the rule below.

**Do not invent the setting index — copy it when the dump prints it.** §2.5(a) reads
`nSettingIndex` from `proc_isp.log`'s `Sensor Attr`; write that value into the active mode's
`sdrSettingIndex` / `hdrSettingIndex`. Record a source-backed fallback from §2.5 as `inferred`.
If derivation remains unresolved, keep the unknown and candidates in comments/report, hand off
to `sensor-adapt`/the user, and mark **deployment blocked** until the active-mode value is
confirmed/validated. Do not emit a guessed numeric assignment or a literal `<TBD>` value.
The mode the board did not run also has no dump evidence: use an explicit draft placeholder only
if its non-exercised status is proven under the rule below, never as a derived index.

⚠ **A printed `0` is copied verbatim but is not "index 0"** (§2.5(a1)) — it reproduces the
customer's auto-select path. Write `0`, and put the index it actually resolves to in the comment
on that line and in the report, never in the value slot.

⛔ **Never write a literal `<TBD>` into a field the parser dereferences.** `<TBD>` is a non-empty
string, so a path field carrying it gets `access()`-ed verbatim and the app dies at startup:

```text
[APP][com_cfg_loadIni][748] ERROR: [sensor0] HDR tuning bin not found: /opt/etc/<TBD>
[APP][main][381] ERROR: com_cfg_loadIni failed, ret=0x80000005
```

Measured — this is exactly what an otherwise-correct draft did on its first round trip. The INI
format has its own "not applicable" convention; use it:

| Field kind                                          | "unknown / not applicable" value                       |
| --------------------------------------------------- | ------------------------------------------------------ |
| `sdrSensorTuningBinName` / `hdrSensorTuningBinName` | **`null.bin`** or empty — both skip the existence check (`com_cfg_parse.c:725` SDR, `:744` HDR) |
| numeric (`hdrSettingIndex`, `enRcMode`, …)      | ⛔ **never `<TBD>` in the value slot** — `com_cfg_ini_getInt` uses `strtol` (`:389-398`) and converts it to `0`. Use an evidence-backed number; unresolved active values get no assignment and block deployment. Only a proven safe/non-exercised mode or disabled slot may have an explicit draft placeholder, with proof in the comment/report. |
| free-text / comments                                | `<TBD>` is fine                                       |

Keep `<TBD>` **in the comment/report**, not in a parsed value. Parser acceptance is not proof
that a placeholder is safe. For an unresolved active number, emit only a commented-out assignment
and a prominent `DRAFT ONLY — deployment blocked` notice; a missing key can also default to `0`,
so this draft must not be loaded on a board. For example:

```ini
; DRAFT ONLY — deployment blocked: confirm the active SDR setting index.
; sdrSettingIndex = <TBD — no numeric assignment emitted>
```

`null.bin`/empty similarly skips a path check; it does not prove that a missing active-mode tuning
bin is adequate. Keep an unresolved required active bin in the deployment blockers.

⚠ **`sdr/hdrSettingIndex = 0` is not a neutral unknown**: it invokes driver auto-selection
(§2.5(a1)). Other numeric fields also have mode-specific semantics; do not assume that `0` is
safe for them. A non-exercised-mode placeholder is permitted only after source/configuration
evidence proves startup selects the known mode and all switches/paths into the unknown mode are
disabled. Record that proof and the restricted deployment scope in the report. If that proof is
missing, keep the assignment commented out and deployment blocked.

For a proven SDR-only scene, the following is a **draft placeholder**, never dump evidence or a
confirmed HDR setting. Keep `switch_hdr` disabled until the index and tuning bin are confirmed:

```ini
; Draft placeholder ONLY after verifying SDR startup and disabling every HDR entry path.
; HDR index unknown (<TBD>); 0 is auto-select, not "unset" or a derived index.
; Confirm the HDR index and bin before enabling switch_hdr or starting in HDR.
hdrSettingIndex = 0
hdrSensorTuningBinName = null.bin
```

Any unknown in the mode actually exercised remains a deployment blocker until confirmed/validated;
none of these draft conventions clears it.

## Step 6: Emit `ppl_repro_<customer>_report.md`

Write to `<flex_vision>/data/skills/ppl-repro/out/ppl_repro_<customer>_report.md`:

```markdown
# PPL Reproduction Report: <customer>

**Date**: YYYY-MM-DD
**Dump source**: <dump path>
**Chip / SDK**: AX615 / trunk

## 1. Dump Inventory
| Expected input | Present | Note |

## 2. Expressibility Check
| Customer path | Expressible | Handling |
(state whether all paths fit the generated edge model and ≤4 enabled unique destination slots;
 count all sensors, payloads and fan-out destinations together)
**Expressibility/activation gate**: <passed / blocked — required action and evidence>
**Deployment readiness**: <ready for the stated mode / blocked — active numeric/bin unknowns or runtime gaps>
(Descriptive products are allowed while blocked; never report an unresolved gate as passed.)

## 2a. Sensor Identification (§2.5)
| Evidence source | Value found |
| snsChipId | <hex> -> <every driver macro matching it; say "unique" or name the collision> |
| tcm sensorName | <value / absent> |
| mapped library | <libsns_*.so / absent> |
| rootfs libraries | <list> |
| gSns<name>Obj symbol | <value / absent> |

**Model**: `<sensor>` — <derived (>=2 independent sources agree) / inferred (one source)>
(agreement: all / partial — list disagreements; if snsChipId was ambiguous, name the source that broke the tie)
**Setting enum**: `<e_..._...>` → `nSettingIndex = <n>`
(if the dump printed 0: say "printed 0 = auto-select (a1); resolves to <e_...> = idx <n>")
| Dimension | Dump value | Enum value |
(list every dimension used in the match; mark FPS as weak, master/slave as indirect,
 and say explicitly if data rate was dropped as out-of-range per (c))
**Candidates rejected**: <list, or "unique match">
**Ambiguity**: <none / resolved by user / resolved from the driver's pfn_sensor_set_mode callback per (d), marked inferred>
(when resolved by user or by driver: say which token differed and what decided it)

## 2b. Model Inventory (§2.6)
**AI-ISP enabled?** vin/attr: AiIspEn=<0/1>, AIISP=<0/1>, AiWorkMode=<ON/OFF> → <in use / models loaded but per-frame switch OFF / not used>

| Source | Result |
| vin/ai_isp | <CurModelName / header only (AiWorkMode=OFF) / VERSION banner only / [ABSENT]> |
| mem_cmm_info npu_* blocks | <n blocks = m models; list names; mark #ax_isp_model# vs subgraph_*> |
| top_sum used handles | <n> — **inference-dependent, not a loaded-model count**; if it disagrees with mem_cmm_info say so and trust mem_cmm_info (§2.6) |
| top_detail | <models that ran / empty — state which of the three empty states> |
| axmodel files on disk | <list / none found> |

| Model kind | Count | Runtime name | File name | Source |
| AI-ISP     | <n> | `#ax_isp_model#` (placeholder) | <from vin/ai_isp, or szModelListPath of the Loadbin-Status/Step-0 bin> | sensor-adapt output |
| Application | <n> | <e.g. subgraph_npu_0 — Pulsar2 subgraph name, NOT a file> | <Step 0 user input + disk list, or `<TBD — not provided>`> | Step 0 user input (optional) |

**Scenario activation route**: <source path + applicable validation evidence + integration plan / unresolved>
**AI-ISP ON gate**: <n/a / passed with validated applicable implementation / blocked pending implementation>
**Generated-scenario ON verification**: <not run / verified with vin/attr and vin/ai_isp / failed>
(qsdemo and model loading validate neither the generated scene's activation nor this gate.)
**Application-model scope**: <SDK-model topology run / customer inference requested>
**Substitutions and unverified equivalence**: <affected consumer; algorithm/results/load/fault limitations>
**Customer inference gate**: <not requested / blocked with model, pre/postprocessing or validation action / passed with evidence>
**Tuning-bin cross-check**: <only meaningful when AiWorkMode=ON; otherwise state "AI-ISP not running, bin not cross-checkable">
(state "no model loaded in the NPU" only when **mem_cmm_info has no `npu_*` block at all** — that is
the load-time evidence. An empty `top_detail` or a `used : 0` on their own mean "idle during the
window", not "not loaded")

## 3. Evidence → Field Mapping
| Output field | Value | Evidence (file + section) | Confidence |
(Confidence: derived / inferred / TBD)

## 4. Fields Requiring Human Confirmation
| Field | Evidence/candidates and missing confirmation | Deployment impact / required action |

## 5. Snapshot Caveats
- channels that failed to start do not appear in the dump
- values reflect dump time, after any runtime switching
- <any anomaly observed, e.g. IVPS chn present but no link_table entry>

## 6. Next Steps
1. resolve required <TBD> decisions and confirm unknown active-mode INI values; optional application-model names may remain report metadata
2. run sensor-adapt for the sensor driver and AI-ISP tuning when needed
   (re-derive nSettingIndex only if §2.5 remained unresolved)
3. for AI-ISP ON, obtain and validate the target scenario activation implementation; keep the gate blocked until evidence is supplied
4. run ppl-create with <flex_vision>/data/skills/ppl-repro/out/ppl_des_<customer>.md only after expressibility/activation and required-description gates pass
5. follow ppl-create Step 8 for the confirmed target's clean build and binary provenance
   (the scenario name comes from ppl_des §1 and selects src/media_<name>/ — Makefile.dynamic:35-40)
6. if deployment is requested and ppl-deploy is installed, pass all three outputs and the original
  dump after the active-mode INI and runtime gates pass; preserve application-model substitutions/limitations
  (otherwise deliver the artifacts and report deployment not attempted; request the deployment skill
  or owner-supplied board-validation evidence, never treat missing capability as a passed gate)
```

## Key Constraints

### Never Fabricate

If a field is not in the evidence, it remains unknown in the description/report. In an INI,
`<TBD>` belongs only in comments, never in a parsed numeric/path value. Unknown active numbers
receive no guessed assignment and block deployment; only proven safe/non-exercised-mode or
unused-slot draft placeholders are permitted under Step 5. This applies especially to
`nSettingIndex`, resolutions and the `Link` column.

### Modification Scope

| Allowed to write                                       | Forbidden to modify                                              |
| ------------------------------------------------------ | ---------------------------------------------------------------- |
| `data/skills/ppl-repro/out/` — all three products (create it if absent — it is deliberately not in git, since it holds customer data) | anything under`src/`                                           |
| —                                                     | `tools/ax_log_collection/` (repo subproject, customer-facing)  |
| —                                                     | `data/ini/*/*.ini` (templates; write drafts to `out/` instead) |
| —                                                     | `data/skills/ppl-create/input/` (template + shipped examples; the generated `ppl_des` stays in `out/` and is handed to `ppl-create` by path) |

### Maintenance Calibration (not a user-task prerequisite)

For skill release/maintenance testing, validate a known scenario and a generated non-N8 topology
using an installed `ppl-deploy` or an owner-provided validation procedure, with explicit board/run/
collection authorization. This section is test guidance and historical evidence, not a step to
execute on every invocation. A supplied usable customer dump can be analyzed offline immediately;
do not require a board or run N8 before describing it.

⚠ **Do not judge by diffing the output against `media_n8_ppl.md` §7.2/§7.3.** Step 2 tells you to
read that file for field semantics, and Step 5 uses `cfg_sc438hai_single_4lan.ini` as the INI
blueprint — so on an n8 dump both answers are already on the table. A matching result proves the
skill can copy, not that it can derive.

Judge by **round-trip** instead: take the emitted `cfg_*.ini`, run it on the board, dump again, and
compare the *two dumps*' sensor / MIPI / VENC sections. That closes the loop on evidence the skill
had to derive, and it is the same judgement available at a customer site, where no answer file
exists.

A run of an existing N8 binary validates only that existing implementation and its INI. To test
generation beyond the blueprint, generate/build a different topology with `ppl-create` and compare
its live IVPS/kernel Links/consumers with the installed deployment skill or recorded board-validation
procedure. Configuration echoes alone are insufficient for physical sensor settings, valid output
or algorithm activation.

A dry run against an n8 dump (2026-09-21) reached 11 of 12 INI fields identical to the real INI;
the 12th was `hdrSettingIndex`, left `<TBD>` because the board only ran SDR. ⚠ That `<TBD>` was
later found to be wrong for a numeric slot — it parses to the auto-select sentinel `0`. Keep
unknowns in comments/report; an explicit placeholder is allowed only for a proven non-exercised
mode, while an unresolved active-mode number blocks deployment (Step 5). The SDR round trip below
does not validate an HDR placeholder or the AI-ISP ON activation gate.

The round trip was then completed on the same board. **Result: every configuration field matched.**

| Compared                                                                      | Result                        |
| ----------------------------------------------------------------------------- | ----------------------------- |
| `isp/info` `Sensor Attr` (`nSettingIndex`, `eMasterSlaveSel`, W/H, `fFrameRate`, `eSnsMode`, `eRawType`, `eBayerPattern`) | identical, byte for byte |
| `isp/info` `Sensor Info` (`snsChipId`, `busId`)                         | identical                     |
| `vin/attr` VIN PIPE ATTR and VIN DEV ATTR                                     | identical                     |
| `venc` CHN ATTR (H265 Main 2688×1520, H264 High 720×576)                    | identical except `Pid`      |
| `ivps` FILTER INFO — all 8 filters                                            | identical, byte for byte      |
| `link_table` and `link_table_kernel`                                      | identical                     |

Everything that differed was a runtime counter (frame counts, timestamps, PID, status registers).

**Two things the round trip caught that a document diff never would:**

1. the `<TBD>`-in-a-path-field crash documented in Step 5 — the first attempt failed at
   `com_cfg_loadIni` before the pipeline even started;
2. `hdrSensorTuningBinName` is **mandatory** even for an SDR-only board, so "no HDR evidence in
   the dump" must be emitted as `null.bin`, not as an omission.

### Getting `AiWorkMode=ON` to Exercise the AI-ISP Rules

flex_vision never calls `AX_ISP_IQ_SetSceneParamEx`, so an n8 run always reports
`AiWorkMode=OFF` and `vin/ai_isp` stays header-only. To validate the §2.6 AI-ISP rules against a
running AI-ISP, use **`qsdemo`, which ships in `/opt/bin` and already implements the switch**.
This validates the dump parsing rules only; it is not a generated flex_vision activation route
and does not clear Step 3's ON gate. This is an optional maintenance experiment, not an automatic
analysis action: first confirm the target image/CLI, explicit stop/run permission and storage
budget. Use a retained console or verified hangup-safe launcher with bounded logging; the historical
sample below does not establish session persistence or a safe log budget:

```sh
(/opt/bin/qsdemo -a 2 >/tmp/qs.log 2>&1 </dev/null &)   # -a 2 = MANUAL_SCENE_AIISP_MODE
grep -A3 'Pipe AIISP AiWorkMode' /proc/ax_proc/vin/attr  # -> 0  1  ON
cat /proc/ax_proc/vin/ai_isp                             # -> the block quoted in §2.6
```

`-a` maps to `nAiIspMode` (`qsdemo.c:4119`), and `2` = `E_SNS_AIISP_MANUAL_SCENE_AIISP_MODE_E`
(`qsdemo.h:231`), which drives `__cam_set_isp_scene()` → `nAutoMode=0` +
`nAiWorkMode=AX_AINR_ENABLE` (`qs_common_isp.c:1333`). Stop any flex_vision first — the VB
pool is exclusive (`AX_POOL_SetConfig fail, 0x800B0115`).

⛔ **Switching the tuning bin does NOT turn AI-ISP on**, even though the bin format carries a
`scene` section (`_makebin.c:73`). Measured: `flex_vision -c "switch_hdr 0 2"` succeeded and
`SnsMode` went `Linear` → `2Dol`, proving the HDR bin loaded — but `AiWorkMode` stayed `OFF`.
Both of this sensor's bins have `scene.nAiWorkMode = 0`.

## Reference Documents

- Architecture guide: `<flex_vision>/data/ppl/media_n8_ppl.md` (§7.2 channel table, §7.3 VB pool, §8.3 field semantics)
- Forward skill: `../ppl-create/SKILL.md` (relative to this skill directory)
- INI skills: `<flex_vision>/data/skills/{modify-ini,sensor-adapt}/SKILL.md`
- Scenario template: `../ppl-create/input/ppl_des_template.md` (shipped sibling; no SDK-local skill installation assumed)
- Log collector: `tools/ax_log_collection/ax615_log_collection.sh` (already includes the PPL topology items)
- N8 reference implementation: `<flex_vision>/src/media_ctrl/`
