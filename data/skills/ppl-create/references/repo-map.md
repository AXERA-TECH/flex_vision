# repo-map (auto-generated; do not edit by hand)

- Generated at: 2026-12-14T14:15:25+08:00
- Project root: `msp/sample/flex_vision` (relative to the code repository root)
- Code repository root: `.`
- Git revision: `b7cd32561cf2dd5657cf65ed596be59d26664b21` (master)
- Platform: `ax637`
- SDK version: `V2.22.0`
- Build state: `ready=1 project=ax637_demo_only_emmc platform=ax637`
- Regenerate: `bash data/skills/ppl-create/scripts/scan_repo.sh` (run from the project root)

> This file is a fact snapshot. When documents and code conflict, code wins; re-check with `rg` before citing.

## 1. Project and technology stack

- Top-level files: data Makefile Makefile.dynamic make.sh README.md src 
- Platform keys (`build/projects/*.mak`): 

## 2. Source layout

```text
src
src/common
src/common/com_rtsp_lib
src/media_back_ppl
src/media_front_ppl
src/sdk_hal
src/sdk_hal/common_sdk_hal
src/sdk_hal/platform
```

## 3. L2 integration seams (media_front_ppl)

### 3.1 media_cfg.c sub-functions (in file order)

```text
```

### 3.2 media_flow lifecycle entry points

```text
```

### 3.3 Thread start/stop interfaces

```text
```

### 3.4 CMD commands

```text
capjpeg
dumpjpeg
help
quit
status
switch_hdr
switch_res
switch_rot
```

### 3.5 MEDIA_CFG_S fields (configuration seam)

```text
MEIDA_CFG_IVPS_CHN_CFG_S        *pIvpsChnCfg
MEDIA_CFG_JPEG_MANUAL_S         *pstJpegManual
MEDIA_CFG_STEREO_S              *pstStereo
MEDIA_CFG_SERDES_S              *pstSerdes
SDK_HAL_BASE_INIT_ARGS_S        *pstBaseArgs
SDK_HAL_VENC_SETUP_ARGS_S       *pstVencArgs
SDK_HAL_SENSOR_INIT_ARGS_S      *pstSensorArgs
SDK_HAL_SKEL_SETUP_ARGS_S       *pstSkelArgs
SDK_HAL_IVES_MD_SETUP_ARGS_S    *pstIvesMdArgs
SDK_HAL_IVPS_SETUP_ARGS_S       *pstIvpsArgs
SDK_HAL_AUDIO_AI_SETUP_ARGS_S   *pstAudioAiArgs
SDK_HAL_AUDIO_AO_SETUP_ARGS_S   *pstAudioAoArgs
SDK_HAL_RGN_SETUP_ARGS_S        *pstRgnArgs
SDK_HAL_MULTIGRIDEDISP_CFG_S        *pstGridDispCfg
SDK_HAL_LINK_TABLE_S            *pstLinkTable
SDK_HAL_VB_POOL_ARGS_S          *pstPrivatePoolArgs
SDK_HAL_VB_POOL_ARGS_S          *pstPublicPoolArgs
SDK_HAL_NT_CFG_S                *pstNtCfg
COM_RTSP_TABLE_S                 *pstRtspTable
COM_UVC_TABLE_S                   stUvcTable
COM_UVCG_CFG_S                   stUvcGadgetCfg
MEDIA_CFG_OUTPUT_S              stOutput
```

### 3.6 MEDIA_CONTEXT_S fields (runtime seam)

```text
```

### 3.7 Existing INI sections (read-only; no new keys allowed)

```text
[Encode] [EncodeChn0] [EncodeChn1] [EncodeChn2] [EncodeChn3] [IMU] [Ives] [multiGrideDisplay] [path] [path0] [path1] [path2] [path3] [path4] [path5] [ppl_des] [sensor0] [sensor1] [sensor2] [sensor3] [sensor4] [sensor5] [sensor6] [sensor7] [sensor_top] [serdes] [Skel] [StereoDepth] 
```

### 3.8 INI file list (templates a new scene can copy)

```text
ax615/cfg_mis20s1_mis20s1_dual_2lan.ini
ax615/cfg_mis20s1_mis20s1_dual_path.ini
ax615/cfg_mis20s1_single_2lan.ini
ax615/cfg_sc438hai_1cam_5path.ini
ax615/cfg_sc438hai_mis20s1_dual_2lan.ini
ax615/cfg_sc438hai_sc438hai_dual_2lan.ini
ax615/cfg_sc438hai_sc438hai_dual_sync_2lan.ini
ax615/cfg_sc438hai_single_4lan.ini
ax615/cfg_sc850sl_mis20s1_dual_2lane.ini
ax615/cfg_sc850sl_sc438hai_dual_2lane.ini
ax615/cfg_sc850sl_single_4lan.ini
ax637/cfg_imx273_8lan_path.ini
ax637/cfg_imx273_8lan_slave.ini
ax650/case1_4cam_stitch.ini
ax650/case2_4cam_nostitch.ini
ax650/case3_6cam_4stitch_2single.ini
ax650/case4_6cam_nostitch.ini
ax650/case5_8cam_nostitch.ini
ax650/case_powtest_8cam_60fps_nostitch.ini
ax650/cfg_imx678_quad_4lan.ini
ax650/cfg_imx678_quad_path.ini
ax650/cfg_og02c10_3cam_2lan_icm45686.ini
ax650/cfg_og02c10_8cam_2lan_bmi088_fifo.ini
ax650/cfg_og02c10_8cam_2lan_bmi088_irq.ini
ax650/cfg_og02c10_8cam_2lan.ini
ax650/cfg_og02c10_serdes_4cam.ini
ax650/cfg_og05b10_5cam_2lan.ini
ax650/cfg_os08a20_os08a20_dual_4lan.ini
ax650/cfg_os08a20_os08a20_dual_path.ini
ax650/cfg_os08a20_single_4lan.ini
ax650/cfg_sc132gs_og02c10_8cam_2lan_imu.ini
ax650/cfg_sc450ai_single_2lan.ini
```

## 4. Build facts

### 4.1 PPL selection in Makefile.dynamic

```makefile
86:# PPL_SCENARIO knob is kept so a future scenario can be added side by side.
89:# Build with: make p=AX650_emmc PPL_SCENARIO=front_ppl clean all install -j128
90:PPL_SCENARIO		?= front_ppl
91:SRCS			+= $(SRC_PATH)/media_$(PPL_SCENARIO)/media_cfg.c
92:SRCS			+= $(SRC_PATH)/media_$(PPL_SCENARIO)/media_flow.c
93:SRCS			+= $(SRC_PATH)/media_$(PPL_SCENARIO)/media_thread_base.c
94:SRCS			+= $(SRC_PATH)/media_$(PPL_SCENARIO)/media_imu.c
95:SRCS			+= $(SRC_PATH)/media_$(PPL_SCENARIO)/media_cmd.c
98:SRCS			+= $(SRC_PATH)/media_$(PPL_SCENARIO)/media_stereo.c
133:CINCLUDE		+= -I$(SRC_PATH) \
138:			   -I$(SRC_PATH)/media_$(PPL_SCENARIO) \
146:			   $(PLATFORM_CINCLUDE)
178:CLIB			+= -L$(LIB_PATH)
179:CLIB			+= $(PLATFORM_CLIB)
180:CLIB			+= $(PLATFORM_THIRD_PARTY_CLIB)
181:CLIB			+= -lm -lpthread -lrt -ldl
```

> Build surface (from project.json: build_surface): platform=ax637, scene_extra_sources=false, data_driven_paths=true, links_ax_engine=true.
> The 6 fixed file names (media_cfg/flow/thread_base/imu/cmd/stereo) are selected automatically by `PPL_SCENARIO`.
> **No `sdk_hal_add_*.c` wildcard in this checkout**: put scene-local L3 code in the 6 fixed files; do not edit the build files.
> Any other additional source file or new library would need an explicit SRCS/CLIB edit (forbidden without a controlled backport).
> \`OBJS := \$(notdir ...)\` means a scenario switch requires \`make clean\`.

## 5. L3 wrapper list (sdk_hal)

```text
sdk_hal_audio.h              exports=10
sdk_hal_base.h               exports=15
sdk_hal_internal.h           exports=3
sdk_hal_ives.h               exports=6
sdk_hal_ivps.h               exports=13
sdk_hal_multigridedisp.h     exports=7
sdk_hal_nt.h                 exports=2
sdk_hal_rgn.h                exports=7
sdk_hal_sensor.h             exports=10
sdk_hal_serdes.h             exports=6
sdk_hal_skel.h               exports=6
sdk_hal_stereo.h             exports=4
sdk_hal_venc.h               exports=14
```

### 5.1 Exported functions (for G1 fact verification)

```text
sdk_hal_venc.h:287:APP_S32 sdk_hal_venc_setup(const SDK_HAL_VENC_SETUP_ARGS_S *pArgs, VENC_HANDLE *venc_handle);
sdk_hal_venc.h:300:APP_S32 sdk_hal_venc_teardown(VENC_HANDLE venc_handle);
sdk_hal_venc.h:313:APP_S32 sdk_hal_venc_getchnattr(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_CHN_ATTR_S *pAttr);
sdk_hal_venc.h:329:APP_S32 sdk_hal_venc_update_fps(VENC_HANDLE venc_handle, APP_S32 s32VeChn, APP_F32 fSrcFps, APP_F32 fDstFps);
sdk_hal_venc.h:341:APP_S32 sdk_hal_venc_setallfunc(VENC_HANDLE venc_handle, APP_S32 s32VeChn);
sdk_hal_venc.h:353:APP_S32 sdk_hal_venc_start(VENC_HANDLE venc_handle, APP_S32 s32VeChn);
sdk_hal_venc.h:365:APP_S32 sdk_hal_venc_stop(VENC_HANDLE venc_handle, APP_S32 s32VeChn);
sdk_hal_venc.h:377:APP_S32 sdk_hal_venc_stop_destroy(VENC_HANDLE venc_handle, APP_S32 s32VeChn);
sdk_hal_venc.h:391:APP_S32 sdk_hal_venc_creat_start(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
sdk_hal_venc.h:408:APP_S32 sdk_hal_venc_sendFrame(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
sdk_hal_venc.h:425:APP_S32 sdk_hal_venc_getStream(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_STREAM_S *pStream,
sdk_hal_venc.h:439:APP_S32 sdk_hal_venc_releaseStream(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_STREAM_S *pStream);
sdk_hal_venc.h:452:APP_S32 sdk_hal_venc_requestIdr(APP_S32 s32VeChn, APP_BOOL bInstant);
sdk_hal_venc.h:470:APP_S32 sdk_hal_venc_jpegEncodeOneFrame(VENC_HANDLE venc_handle, const SDK_HAL_VIDEO_FRAME_S *pstSrc,
sdk_hal_stereo.h:84:APP_S32 sdk_hal_stereo_setup(const SDK_HAL_STEREO_SETUP_ARGS_S *pArgs, STEREO_HANDLE *phStereo);
sdk_hal_stereo.h:97:APP_S32 sdk_hal_stereo_teardown(STEREO_HANDLE hStereo);
sdk_hal_stereo.h:113:APP_S32 sdk_hal_stereo_run(STEREO_HANDLE hStereo,
sdk_hal_stereo.h:129:APP_S32 sdk_hal_stereo_release(STEREO_HANDLE hStereo, SDK_HAL_STEREO_RESULT_S *pResult);
sdk_hal_skel.h:129:APP_S32 sdk_hal_skel_setup(const SDK_HAL_SKEL_SETUP_ARGS_S *pArgs, SKEL_HANDLE *skel_handle);
sdk_hal_skel.h:140:APP_S32 sdk_hal_skel_teardown(SKEL_HANDLE skel_handle);
sdk_hal_skel.h:150:APP_BOOL sdk_hal_skel_isPplSupported(SDK_HAL_SKEL_PPL_E ePpl);
sdk_hal_skel.h:164:APP_S32 sdk_hal_skel_sendFrame(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn, const SDK_HAL_VIDEO_FRAME_S *pFrame);
sdk_hal_skel.h:176:APP_S32 sdk_hal_skel_destroy(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn);
sdk_hal_skel.h:190:APP_S32 sdk_hal_skel_creat(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn,
sdk_hal_serdes.h:72:APP_S32 sdk_hal_serdes_open(APP_U32 u32BoardId, SDK_HAL_SERDES_HANDLE *pHandle);
sdk_hal_serdes.h:73:APP_S32 sdk_hal_serdes_get_info(SDK_HAL_SERDES_HANDLE hHandle, SDK_HAL_SERDES_INFO_S *pInfo);
sdk_hal_serdes.h:74:APP_S32 sdk_hal_serdes_get_link_info(SDK_HAL_SERDES_HANDLE hHandle, APP_U32 u32Index,
sdk_hal_serdes.h:76:APP_S32 sdk_hal_serdes_start(SDK_HAL_SERDES_HANDLE hHandle);
sdk_hal_serdes.h:77:APP_S32 sdk_hal_serdes_stop(SDK_HAL_SERDES_HANDLE hHandle);
sdk_hal_serdes.h:78:APP_S32 sdk_hal_serdes_close(SDK_HAL_SERDES_HANDLE *pHandle);
sdk_hal_sensor.h:358:APP_S32 sdk_hal_sensor_init(const SDK_HAL_SENSOR_INIT_ARGS_S *pstInitArgs,
sdk_hal_sensor.h:373:APP_S32 sdk_hal_sensor_deinit(SENSOR_HANDLE sensor_handle);
sdk_hal_sensor.h:395:APP_S32 sdk_hal_sensor_setattr(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, const SDK_HAL_SENSOR_ATTR_S *pstSensorAttr);
sdk_hal_sensor.h:413:APP_S32 sdk_hal_sensor_get_camera_cfg(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, SDK_HAL_SENSOR_CFG_S *pDstCamera);
sdk_hal_sensor.h:429:APP_S32 sdk_hal_sensor_vin_rotation(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, SDK_HAL_VIN_ROTATION_E eRotation);
sdk_hal_sensor.h:443:APP_S32 sdk_hal_sensor_mirror_flip(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx,
sdk_hal_sensor.h:471:APP_S32 sdk_hal_sensor_get_yuv_frame(SENSOR_HANDLE sensor_handle, APP_U8 u8PipeId,
sdk_hal_sensor.h:485:APP_S32 sdk_hal_sensor_release_yuv_frame(SENSOR_HANDLE sensor_handle, APP_U8 u8PipeId,
sdk_hal_sensor.h:508:APP_S32 sdk_hal_sensor_sync_init(APP_S32 s32SyncMode, APP_U32 u32Fps);
sdk_hal_sensor.h:520:APP_S32 sdk_hal_sensor_sync_deinit(APP_S32 s32SyncMode);
sdk_hal_nt.h:106:APP_S32 sdk_hal_nt_init(const SDK_HAL_NT_CFG_S *pstNtCfg, SDK_HAL_NT_HANDLE *nt_handle);
sdk_hal_nt.h:118:APP_S32 sdk_hal_nt_deInit(SDK_HAL_NT_HANDLE nt_handle);
sdk_hal_multigridedisp.h:115:APP_S32 sdk_hal_multigridedisp_setup(const SDK_HAL_MULTIGRIDEDISP_CFG_S *pCfg, MULTIGRIDEDISP_HANDLE *pHandle);
sdk_hal_multigridedisp.h:135:APP_S32 sdk_hal_multigridedisp_compose(MULTIGRIDEDISP_HANDLE handle, const SDK_HAL_VIDEO_FRAME_S *pstSrc[],
sdk_hal_multigridedisp.h:153:APP_S32 sdk_hal_multigridedisp_osd_add(MULTIGRIDEDISP_HANDLE handle,
sdk_hal_multigridedisp.h:170:APP_S32 sdk_hal_multigridedisp_osd_set_text(MULTIGRIDEDISP_HANDLE handle, APP_U32 u32OsdId,
sdk_hal_multigridedisp.h:183:APP_S32 sdk_hal_multigridedisp_osd_draw(MULTIGRIDEDISP_HANDLE handle,
sdk_hal_multigridedisp.h:198:APP_S32 sdk_hal_multigridedisp_osd_del(MULTIGRIDEDISP_HANDLE handle, APP_U32 u32OsdId);
sdk_hal_multigridedisp.h:211:APP_S32 sdk_hal_multigridedisp_teardown(MULTIGRIDEDISP_HANDLE handle);
sdk_hal_ivps.h:231:APP_S32 sdk_hal_ivps_setup(const SDK_HAL_IVPS_SETUP_ARGS_S *pArgs, IVPS_HANDLE *ivps_handle);
sdk_hal_ivps.h:244:APP_S32 sdk_hal_ivps_teardown(IVPS_HANDLE ivps_handle);
sdk_hal_ivps.h:261:APP_S32 sdk_hal_ivps_set_chnattr(APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
sdk_hal_ivps.h:277:APP_S32 sdk_hal_ivps_update_fps(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp,
sdk_hal_ivps.h:295:APP_S32 sdk_hal_ivps_swap_grp_filter_size(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp);
sdk_hal_ivps.h:311:APP_S32 sdk_hal_ivps_setchnparams(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);
sdk_hal_ivps.h:341:APP_S32 sdk_hal_ivps_start(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp);
sdk_hal_ivps.h:356:APP_S32 sdk_hal_ivps_stop(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp);
sdk_hal_ivps.h:372:APP_S32 sdk_hal_ivps_chn_start(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);
sdk_hal_ivps.h:388:APP_S32 sdk_hal_ivps_chn_stop(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);
sdk_hal_ivps.h:405:APP_S32 sdk_hal_ivps_cropResize(const SDK_HAL_VIDEO_FRAME_S *pstSrc, SDK_HAL_VIDEO_FRAME_S *pstDst,
sdk_hal_ivps.h:426:APP_S32 sdk_hal_ivps_getFrame(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
sdk_hal_ivps.h:444:APP_S32 sdk_hal_ivps_releaseFrame(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
sdk_hal_rgn.h:223:APP_S32 sdk_hal_rgn_setup(SDK_HAL_RGN_SETUP_ARGS_S *pArgs, RGN_HANDLE *rgn_handle);
sdk_hal_rgn.h:237:APP_S32 sdk_hal_rgn_teardown(RGN_HANDLE rgn_handle);
sdk_hal_rgn.h:253:APP_S32 sdk_hal_rgn_get_canvasinfo(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, SDK_HAL_OSD_BITMAP_S *pCanvasInfo);
sdk_hal_rgn.h:268:APP_S32 sdk_hal_rgn_set_dispattr(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, SDK_HAL_RGN_DISP_ATTR_S *pstRgnDispAttr);
sdk_hal_rgn.h:286:APP_S32 sdk_hal_rgn_update(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, APP_VOID *pUpdateData);
sdk_hal_rgn.h:305:APP_S32 sdk_hal_rgn_fill_text_canvas(RGN_HANDLE rgn_handle, APP_U32 u32HandleId,
sdk_hal_rgn.h:317:APP_S32 sdk_hal_rgn_get_filter(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, APP_S32 *pFilter);
sdk_hal_ives.h:136:APP_S32 sdk_hal_ives_md_setup(const SDK_HAL_IVES_MD_SETUP_ARGS_S *pArgs, IVES_HANDLE *ives_handle);
sdk_hal_ives.h:147:APP_S32 sdk_hal_ives_md_teardown(IVES_HANDLE ives_handle);
sdk_hal_ives.h:162:APP_S32 sdk_hal_ives_process(IVES_HANDLE ives_handle, APP_S32 nMdChn,
sdk_hal_ives.h:177:APP_S32 sdk_hal_ives_md_countMotionMb(IVES_HANDLE ives_handle, const SDK_HAL_IVES_MB_THR_S *pResult,
sdk_hal_ives.h:190:APP_S32 sdk_hal_ives_md_destroy(IVES_HANDLE ives_handle, APP_S32 nMdChn);
sdk_hal_ives.h:203:APP_S32 sdk_hal_ives_md_creat(IVES_HANDLE ives_handle, APP_S32 nMdChn,
sdk_hal_internal.h:72:APP_VOID sdk_hal_frame_toAx(const SDK_HAL_VIDEO_FRAME_S *pstHal, AX_VIDEO_FRAME_T *pstAx);
sdk_hal_internal.h:80:APP_VOID sdk_hal_frame_fromAx(const AX_VIDEO_FRAME_T *pstAx, SDK_HAL_VIDEO_FRAME_S *pstHal);
sdk_hal_internal.h:107:APP_U32 sdk_hal_format_bit_depth(SDK_HAL_PIXEL_FORMAT_E eFormat);
sdk_hal_base.h:351:APP_S32 sdk_hal_base_query(SDK_HAL_QUERY_E eItem, APP_U32 u32NeutralValue, APP_U32 *pu32RealValue);
sdk_hal_base.h:361:APP_U32 sdk_hal_compress_level_resolve(SDK_HAL_COMPRESS_MODE_E eMode, APP_U32 u32Level);
sdk_hal_base.h:384:APP_S32 sdk_hal_base_init(BASE_HANDLE *base_handle, const SDK_HAL_BASE_INIT_ARGS_S *pstArgs);
sdk_hal_base.h:398:APP_S32 sdk_hal_base_deinit(BASE_HANDLE base_handle);
sdk_hal_base.h:413:APP_S32 sdk_hal_base_create_comvb(BASE_HANDLE base_handle, SDK_HAL_VB_POOL_ARGS_S *pstPoolArgs);
sdk_hal_base.h:426:APP_S32 sdk_hal_base_destroy_comvb(BASE_HANDLE base_handle);
sdk_hal_base.h:442:APP_S32 sdk_hal_base_queryHwPools(SDK_HAL_POOL_HW_INFO_S *pstInfo, APP_U32 u32MaxNum, APP_U32 *pu32Num);
sdk_hal_base.h:456:APP_S32 sdk_hal_base_linkInitEarly(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable);
sdk_hal_base.h:471:APP_S32 sdk_hal_base_linkInit(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable);
sdk_hal_base.h:483:APP_S32 sdk_hal_base_linkDeInit(BASE_HANDLE base_handle);
sdk_hal_base.h:498:APP_S32 sdk_hal_base_getCurPts(APP_U64 *pu64Pts);
sdk_hal_base.h:516:APP_S32 sdk_hal_base_memAlloc(APP_U64 *pu64PhyAddr, APP_VOID **ppVirAddr, APP_U32 u32Size,
sdk_hal_base.h:529:APP_S32 sdk_hal_base_memFree(APP_U64 u64PhyAddr, APP_VOID *pVirAddr);
sdk_hal_base.h:538:APP_VOID sdk_hal_base_flushCache(APP_U64 u64PhyAddr, APP_VOID *pVirAddr, APP_U32 u32Size);
sdk_hal_base.h:549:APP_VOID sdk_hal_base_invalidateCache(APP_U64 u64PhyAddr, APP_VOID *pVirAddr, APP_U32 u32Size);
sdk_hal_audio.h:240:APP_S32 sdk_hal_audio_ai_setup(const SDK_HAL_AUDIO_AI_SETUP_ARGS_S *pArgs, AUDIO_AI_HANDLE *audio_ai_handle);
sdk_hal_audio.h:249:APP_S32 sdk_hal_audio_ai_teardown(AUDIO_AI_HANDLE audio_ai_handle);
sdk_hal_audio.h:260:APP_S32 sdk_hal_audio_getstream(AUDIO_AI_HANDLE audio_ai_handle, SDK_HAL_AUDIO_STREAM_S *pStream, APP_S32 nMilliSec);
sdk_hal_audio.h:269:APP_S32 sdk_hal_audio_release_stream(AUDIO_AI_HANDLE audio_ai_handle, SDK_HAL_AUDIO_STREAM_S *pStream);
sdk_hal_audio.h:278:APP_S32 sdk_hal_audio_ao_setup(const SDK_HAL_AUDIO_AO_SETUP_ARGS_S *pArgs, AUDIO_AO_HANDLE *audio_ao_handle);
sdk_hal_audio.h:286:APP_S32 sdk_hal_audio_ao_teardown(AUDIO_AO_HANDLE audio_ao_handle);
sdk_hal_audio.h:301:APP_S32 sdk_hal_audio_pushstream(AUDIO_AO_HANDLE audio_ao_handle, const SDK_HAL_AUDIO_STREAM_S *pStream, APP_S32 nMilliSec);
sdk_hal_audio.h:310:APP_S32 sdk_hal_audio_wait_ao_idle(AUDIO_AO_HANDLE audio_ao_handle, APP_S32 nTimeoutMs);
sdk_hal_audio.h:326:APP_S32 sdk_hal_audio_wav_play_open(AUDIO_AO_HANDLE audio_ao_handle, const APP_CHAR *pWavFilePath,
sdk_hal_audio.h:336:APP_VOID sdk_hal_audio_wav_play_close(AUDIO_AO_HANDLE audio_ao_handle);
```

## 6. Architecture and debug notes

```text
data/ppl/media_front_ppl.md
data/ppl/media_n8_ppl.md
```

## 7. Read-only layer list (for the change gate)

```text
src/sdk_hal/  src/common/  data/ini/
```
