# capability-matrix (auto-generated; do not edit by hand)

- Generated at: 2026-12-14T14:15:25+08:00
- SDK header directory: `msp/out/include` (relative to the code repository root)
- Reference sample directory: `msp/sample` (relative to the code repository root)
- Regenerate: `bash data/skills/ppl-create/scripts/scan_capabilities.sh` (run from the project root)

> Interpretation rules:
> - **Wrapper not empty** → prefer reusing the existing sdk_hal interface (T0/T1).
> - **Wrapper empty** → call the SDK directly from the media layer inside one of the scene's 6 fixed files (T2; no new `.c`, no Makefile edits).
> - The Sample column only means "a reference implementation exists"; it does not mean it can be copied directly. Always check it against the current header prototypes first.
> - This table is **module-level**. For feature-level facts (declared-only symbols, PIP, flash/trigger/shutter APIs, runtime commands), read `references/feature-inventory.md`.

| SDK module | Header | Existing wrapper | Reference sample |
|---|---|---|---|
| adec | `ax_adec_api.h` | sdk_hal_audio | audio flex_vision_650 flex_vision.bak-20261202_115624  |
| aenc | `ax_aenc_api.h` | sdk_hal_audio | audio flex_vision_650 flex_vision.bak-20261202_115624  |
| ai | `ax_ai_api.h` | sdk_hal_audio | audio flex_vision_650 flex_vision.bak-20261202_115624  |
| ao | `ax_ao_api.h` | sdk_hal_audio | audio flex_vision_650 flex_vision.bak-20261202_115624  |
| axdma | `ax_axdma_api.h` | **not wrapped** | axdma  |
| cipher | `ax_cipher_api.h` | **not wrapped** | cipher  |
| cve | `ax_cve_api.h` | **not wrapped** | cve_fusa  |
| efuse | `ax_efuse_api.h` | **not wrapped** | efuse efuse_bist_enable efuse_key  |
| engine | `ax_engine_api.h` | sdk_hal_skel | common flex_vision_650 flex_vision.bak-20261202_115624  |
| hsm | `ax_hsm_api.h` | **not wrapped** | ecryptfs efuse_key hsm  |
| isp_3a | `ax_isp_3a_api.h` | sdk_hal_sensor / common_sdk_hal | — |
| isp | `ax_isp_api.h` | sdk_hal_sensor / common_sdk_hal | common flex_vision_650 flex_vision.bak-20261202_115624  |
| isp_iq | `ax_isp_iq_api.h` | sdk_hal_sensor / common_sdk_hal | common flex_vision_650 flex_vision.bak-20261202_115624  |
| isp_load_bin | `ax_isp_load_bin_api.h` | **not wrapped** | — |
| ive | `ax_ive_api.h` | **not wrapped** | ive ive_fusa  |
| ivps_adv | `ax_ivps_adv_api.h` | **not wrapped** | avm event_media_record ivps_adv  |
| ivps | `ax_ivps_api.h` | sdk_hal_ivps (+ multigridedisp) | avm event_media_record flex_vision_650  |
| lpwm | `ax_lpwm_api.h` | **not wrapped** | common flex_vision_650 flex_vision.bak-20261202_115624  |
| mipi_rx | `ax_mipi_rx_api.h` | sdk_hal_sensor / common_sdk_hal | common flex_vision_650 flex_vision.bak-20261202_115624  |
| mipi_tx | `ax_mipi_tx_api.h` | **not wrapped** | mipi_tx mipi_tx_rx vin_csitx  |
| nt_ctrl | `ax_nt_ctrl_api.h` | sdk_hal_nt | — |
| nt_stream | `ax_nt_stream_api.h` | sdk_hal_nt | — |
| os_mem | `ax_os_mem_api.h` | **not wrapped** | ivps  |
| stereo | `ax_stereo_api.h` | sdk_hal_stereo | stereo  |
| sys | `ax_sys_api.h` | sdk_hal_base | audio avm axdma  |
| timesync | `ax_timesync_api.h` | **not wrapped** | — |
| venc | `ax_venc_api.h` | sdk_hal_venc | common event_media_record flex_vision_650  |
| vin | `ax_vin_api.h` | sdk_hal_sensor / common_sdk_hal | common event_media_record flex_vision_650  |

## Usage notes

1. A `**not wrapped**` module does not mean "cannot be done"; it means "there is no ready-made safe wrapper": read the reference sample first, then
   implement it inside one of the scene's 6 fixed files (`media_thread_base.c` / `media_cfg.c`) following the house style, and preserve the original SDK error codes. Do not add a new `.c` and do not edit the Makefiles.
2. For an already-wrapped module, if the configuration/flow does not satisfy the requirement, **do not change sdk_hal**; compose its public interfaces inside `hal_add`,
   or raise a promotion proposal in the report.
3. Headers are the only evidence that an API exists; samples are only for understanding the call order.
