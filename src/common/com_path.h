/**************************************************************************************************
 *
 * Copyright (c) 2024-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

/**
 * @file    com_path.h
 * @brief   Central definitions of data/resource paths shared by L2/L3/L4.
 *
 * Every absolute path used by the runtime (audio prompts, sync device nodes, model/mesh data and
 * kernel modules) lives here instead of being scattered across module headers. Modules include
 * this file through com_define.h, so no extra include is needed.
 */
#ifndef _COM_PATCH_H_
#define _COM_PATCH_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * Audio prompt files
 *============================================================================*/
/** WAV test tone resource installed with the application (AO bring-up check). */
#define AO_PROMPT_WAV_PATH                   "/opt/bin/FlexVision/res/audio_1k_0.9.wav"
/** G.711A prompt resource installed with the application. */
#define AO_PROMPT_G711A_PATH                 "/opt/bin/FlexVision/res/welcome.g711a"

/*==============================================================================
 * Sensor synchronization device nodes
 *============================================================================*/
/** PWM sync control node (ax_vsync_ctrl.ko). */
#define SDK_HAL_SENSOR_SYNC_DEV_NODE         "/dev/ax_vsync_ctrl"
/** GPIO/TCM sync control node (ax_ftc.ko). */
#define SDK_HAL_SENSOR_SYNC_GPIO_NODE        "/dev/ax_ftc"

/*==============================================================================
 * Stereo depth default resources
 *============================================================================*/
/** Default stereo depth model when the ini leaves model_path empty. */
#define SDK_HAL_STEREO_DEFAULT_MODEL         "/opt/bin/sample_multi_cam_uvc/models/axstereo_pro.axmodel"
/** Default left-eye calibration mesh. */
#define SDK_HAL_STEREO_DEFAULT_MESH_L        "/opt/data/npu_disp/mesh_left.txt"
/** Default right-eye calibration mesh. */
#define SDK_HAL_STEREO_DEFAULT_MESH_R        "/opt/data/npu_disp/mesh_right.txt"

/*==============================================================================
 * Analysis model resources
 *============================================================================*/
/** Root directory of the SKEL model set; the model is resolved as <root>/<W>x<H>/full. */
#define APP_SKEL_MODEL_PATH                  "/opt/etc/skelModels"

/*==============================================================================
 * Kernel modules loaded by the sync/IMU bootstrap
 *============================================================================*/
/** PWM sync module (ax_vsync_ctrl). */
#define COM_SYNC_VSYNC_KO                    "/soc/ko/ax_vsync_ctrl.ko"
/** GPIO/TCM sync module (ax_ftc). */
#define COM_SYNC_FTC_KO                      "/soc/ko/ax_ftc.ko"
/** SCS3302 IMU module. */
#define COM_HW_ADAPT_IMU_SCS3302_KO              "/soc/ko/ax_scs3302.ko"
/** BMI088 IMU module. */
#define COM_HW_ADAPT_IMU_BMI088_KO               "/soc/ko/ax_bmi088_spi.ko"
/** ICM45686 IMU module. */
#define COM_HW_ADAPT_IMU_ICM45686_KO             "/soc/ko/ax_icm45686.ko"

#ifdef __cplusplus
}
#endif

#endif /* _COM_PATCH_H_ */
