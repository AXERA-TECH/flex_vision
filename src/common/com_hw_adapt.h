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
 * @file    com_hw_adapt.h
 * @brief   L4 common support layer - board hardware adaptation (pinmux + kernel modules) from ini.
 *
 * This is the single place where board-level hardware prerequisites are applied:
 * selected by the ini, it programs the pinmux registers and loads the kernel modules that the
 * media pipeline depends on. Adapting flex_vision to a new board should only require editing
 * this module (register addresses / module names / module parameters), not the media flow.
 *
 *   - multi-camera sync (sync_mode): PWM (2) or GPIO (3) trigger source;
 *   - IMU capture ([IMU] chip_type / mode): SCS3302 / BMI088 (IRQ or FIFO) / ICM45686.
 *
 * Previously these steps had to be typed on the board before starting flex_vision (see the header
 * comments of cfg_og02c10_8cam_2lan.ini). A forgotten or wrong line left every sensor without a
 * trigger pulse, so no camera produced frames. The program now applies them itself:
 *
 *   PWM  (sync_mode=2):
 *     ax_lookat 0x425023c -s 0x10003
 *     ax_lookat 0x4250248 -s 0x10003
 *     ax_lookat 0x425083c -s 0x20003      (mux PWM35; required on some boards)
 *     insmod /soc/ko/ax_vsync_ctrl.ko                     (IMU off, or BMI088 IRQ)
 *     insmod /soc/ko/ax_vsync_ctrl.ko duty_percent=30     (BMI088 FIFO only)
 *
 *   GPIO (sync_mode=3):
 *     ax_lookat 0x425023c -s 0x10003
 *     ax_lookat 0x4250248 -s 0x10003
 *     ax_lookat 0x425083c -s 0x60003
 *     rmmod ax_ftc; insmod /soc/ko/ax_ftc.ko   (FTC stops only when the module is unloaded)
 *
 *   IMU (com_hw_adapt_imu_prepare(), driven by [IMU] chip_type/mode):
 *     BMI088 FIFO : insmod /soc/ko/ax_bmi088_spi.ko fifo_mode=1 fifo_frame_us=<1e6/fps> fsin_sof_us=<1e6/fps>
 *                   (30fps: fifo_frame_us=33333 fsin_sof_us=33333)
 *     BMI088 IRQ  : insmod /soc/ko/ax_bmi088_spi.ko
 *     ICM45686    : insmod /soc/ko/ax_icm45686.ko
 *     SCS3302     : insmod /soc/ko/ax_scs3302.ko
 *
 *     The PWM duty cycle is the module default unless BMI088 FIFO needs a wider pulse.
 */
#ifndef _COM_HW_ADAPT_H_
#define _COM_HW_ADAPT_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "com_cfg_parse.h"

/**
 * @brief Load ax_frame_pulse.ko for the [wireless_sync] session (enable=1).
 *
 * Must run before media_tsync opens /dev/ax_frame_pulse. The kernel path and module parameters
 * are supplied by the platform layer (L3), so this common module stays platform-neutral.
 * A module already loaded (e.g. left by a kill -9 run) is reloaded to guarantee the parameters.
 *
 * @param[in] pKo   ax_frame_pulse.ko path.
 * @param[in] pArgs module parameters (backend/lpwm/gpio ...).
 *
 * @return APP_SUCCESS (loaded), APP_ERR_INIT_FAILED when the module cannot be unloaded or loaded.
 */
APP_S32 com_hw_adapt_pulse_prepare(const APP_CHAR *pKo, const APP_CHAR *pArgs);

/**
 * @brief Unload ax_frame_pulse.ko if this process loaded it (idempotent).
 */
APP_VOID com_hw_adapt_pulse_release(APP_VOID);

/**
 * @brief Program the pinmux registers and load the sync kernel module for the given mode.
 *
 * @param[in] s32SyncMode COM_CFG_SYNC_MODE_E: 0 = none, 2 = PWM, 3 = GPIO.
 * @param[in] bImuEnable  [IMU] enable; together with the two fields below it decides whether the
 *                        PWM module needs duty_percent.
 * @param[in] s32ImuType  [IMU] chip_type (COM_IMU_TYPE_E).
 * @param[in] s32ImuMode  [IMU] mode (COM_IMU_MODE_E).
 *
 * @return APP_SUCCESS (including mode 0); APP_ERR_INIT_FAILED when the module cannot be loaded.
 *
 * @note Register writes are advisory: a failed write is logged but does not abort, because some
 *       boards boot with the correct value already programmed.
 * @note duty_percent=30 is passed only for BMI088 FIFO mode. The IRQ path and profiles without an
 *       IMU keep the module default; passing the parameter there stops the PWM trigger on
 *       some boards and leaves VIN without frames.
 */
APP_S32 com_hw_adapt_prepare(APP_S32 s32SyncMode, APP_BOOL bImuEnable,
                           APP_S32 s32ImuType, APP_S32 s32ImuMode);

/**
 * @brief Undo com_hw_adapt_prepare(): unload the kernel module that this process loaded.
 *
 * @param[in] s32SyncMode Same value passed to com_hw_adapt_prepare().
 *
 * @note Idempotent and safe to call when nothing was loaded.
 */
APP_VOID com_hw_adapt_release(APP_S32 s32SyncMode);

/**
 * @brief Load the IMU kernel module selected by [IMU] chip_type / mode.
 *
 * @param[in] pstImu      [IMU] configuration; a disabled section returns APP_SUCCESS immediately.
 * @param[in] u32Fps      Video frame rate used by the BMI088 FIFO path to derive fifo_frame_us
 *                        (0 = default 30fps, capped at 60).
 *
 * @return APP_SUCCESS when the module is loaded with matching parameters, or already loaded by an
 *         external process and consistent; APP_ERR_INIT_FAILED when the reload/load fails.
 *
 * @note  BMI088 FIFO mode passes fifo_mode=1 fifo_frame_us=<1e6/u32Fps> fsin_sof_us=20. When the
 *        module is already loaded with different parameters it is reloaded, because the settings
 *        are module parameters and cannot be changed at runtime.
 * @note  The module is intentionally left loaded on exit: the IMU debug tools can keep using
 *        /dev/ax_imu after flex_vision stops, and a stale module with the right parameters is
 *        reused on the next start.
 */
APP_S32 com_hw_adapt_imu_prepare(const COM_CFG_IMU_S *pstImu, APP_U32 u32Fps);

/**
 * @brief Unload the IMU driver loaded by this process.
 *
 * @note Called from the normal teardown path. Only the module recorded at load time is removed;
 *       a refcount failure is logged and ignored.
 */
APP_VOID com_hw_adapt_imu_release(APP_VOID);

/**
 * @brief Best-effort unload of stale IMU drivers left by a previous run.
 *
 * kill -9 skips the normal teardown, so an IMU-disabled profile could inherit a stale
 * BMI088/ICM45686/SCS3302 driver and conflict with the PWM/SPI path. Modules still in use
 * (refcount > 0) are left loaded with a warning.
 */
APP_VOID com_hw_adapt_imu_release_all(APP_VOID);

#ifdef __cplusplus
}
#endif

#endif /* _COM_HW_ADAPT_H_ */
