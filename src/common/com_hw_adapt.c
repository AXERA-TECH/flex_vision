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
 * @file    com_hw_adapt.c
 * @brief   Board hardware adaptation: pinmux registers + kernel module loading, driven by the ini.
 *
 * All board-specific constants (register addresses/values, module names/paths, module parameters)
 * live in this file so porting to a new board is a local edit; see com_hw_adapt.h for the exact
 * command sequence each sync mode and IMU chip expands to.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "com_hw_adapt.h"
#include "com_cfg_parse.h"
#include "com_imu_inf.h"

#define COM_HW_ADAPT_VSYNC_MODULE   "ax_vsync_ctrl"
#define COM_HW_ADAPT_FTC_MODULE     "ax_ftc"
#define COM_HW_ADAPT_PULSE_MODULE   "ax_frame_pulse"

#define COM_HW_ADAPT_IMU_SCS3302_MODULE   "ax_scs3302"
#define COM_HW_ADAPT_IMU_BMI088_MODULE    "ax_bmi088_spi"
#define COM_HW_ADAPT_IMU_ICM45686_MODULE  "ax_icm45686"

/* Default/clamp for the FPS used by sync timing helpers. */
#define COM_HW_ADAPT_FPS_DEFAULT          30
#define COM_HW_ADAPT_FPS_MAX              60

static APP_BOOL s_bVsyncLoadedByUs = APP_FALSE;
static APP_BOOL s_bFtcLoadedByUs   = APP_FALSE;
/* IMU driver loaded by this process, released on exit (and after a stale kill -9 run). */
static APP_BOOL s_bImuLoadedByUs   = APP_FALSE;
static APP_CHAR s_szImuModule[32]  = {0};
/* ax_frame_pulse.ko loaded by this process (wireless_sync.enable=1). */
static APP_BOOL s_bPulseLoadedByUs = APP_FALSE;

/**
 * @brief Check whether a kernel module is currently loaded (scan /proc/modules).
 */
static APP_BOOL com_hw_adapt_module_loaded(const APP_CHAR *pName)
{
    FILE *fp;
    APP_CHAR line[256];
    size_t nameLen;
    APP_BOOL bFound = APP_FALSE;

    fp = fopen("/proc/modules", "r");
    if (!fp) {
        return APP_FALSE;
    }
    nameLen = strlen(pName);
    while (fgets(line, sizeof(line), fp)) {
        if (0 == strncmp(line, pName, nameLen) && line[nameLen] == ' ') {
            bFound = APP_TRUE;
            break;
        }
    }
    fclose(fp);
    return bFound;
}

static APP_VOID com_hw_adapt_reg(const APP_CHAR *pAddr, const APP_CHAR *pValue)
{
    APP_CHAR cmd[128];
    APP_S32 ret;

    snprintf(cmd, sizeof(cmd), "ax_lookat %s -s %s", pAddr, pValue);
    ret = system(cmd);
    if (0 != ret) {
        APP_LOG_WAR("sync: '%s' failed (ret=%d), check ax_lookat availability", cmd, ret);
    } else {
        APP_LOG("sync: %s = %s", pAddr, pValue);
    }
}

static APP_S32 com_hw_adapt_insmod(const APP_CHAR *pKo, const APP_CHAR *pArgs)
{
    APP_CHAR cmd[192];
    APP_S32 ret;

    if (pArgs && pArgs[0]) {
        snprintf(cmd, sizeof(cmd), "insmod %s %s", pKo, pArgs);
    } else {
        snprintf(cmd, sizeof(cmd), "insmod %s", pKo);
    }
    ret = system(cmd);
    if (0 != ret) {
        APP_LOG_ERR("sync: '%s' failed (ret=%d)", cmd, ret);
        return APP_ERR_INIT_FAILED;
    }
    APP_LOG("sync: '%s' loaded", cmd);
    return APP_SUCCESS;
}

/**
 * @brief Compare a string module parameter (read back from sysfs) with the expected value.
 *
 * @return APP_TRUE when the parameter file exists and holds the expected value.
 */
static APP_BOOL com_hw_adapt_param_is(const APP_CHAR *pModule, const APP_CHAR *pParam, const APP_CHAR *pExpected)
{
    APP_CHAR path[160];
    APP_CHAR value[64];
    FILE *fp;
    size_t len;

    snprintf(path, sizeof(path), "/sys/module/%s/parameters/%s", pModule, pParam);
    fp = fopen(path, "r");
    if (!fp) {
        return APP_FALSE;
    }
    if (!fgets(value, sizeof(value), fp)) {
        fclose(fp);
        return APP_FALSE;
    }
    fclose(fp);

    len = strlen(value);
    while (len > 0 && (value[len - 1] == '\n' || value[len - 1] == '\r')) {
        value[--len] = '\0';
    }
    return (0 == strcmp(value, pExpected)) ? APP_TRUE : APP_FALSE;
}

/**
 * @brief Load (or reload) one IMU module with the given parameters.
 *
 * @note  Module parameters are read-only at runtime, so a module loaded with different values has to
 *        be unloaded first. An unload failure is reported but the load is still attempted: if the
 *        module stays loaded the sysfs check below decides whether the configuration is acceptable.
 */
static APP_S32 com_hw_adapt_imu_load(const APP_CHAR *pModule, const APP_CHAR *pKo,
                                   const APP_CHAR *pArgs, APP_BOOL bParamMatches)
{
    APP_S32 s32Ret;

    if (com_hw_adapt_module_loaded(pModule) && bParamMatches) {
        APP_LOG("sync: %s already loaded with the expected parameters", pModule);
        return APP_SUCCESS;
    }

    if (com_hw_adapt_module_loaded(pModule)) {
        APP_CHAR cmd[96];

        APP_LOG("sync: reloading %s (loaded parameters differ from the ini)", pModule);
        snprintf(cmd, sizeof(cmd), "rmmod %s", pModule);
        if (0 != system(cmd)) {
            APP_LOG_ERR("sync: 'rmmod %s' failed, check that no process holds the device", pModule);
        }
    }

    s32Ret = com_hw_adapt_insmod(pKo, pArgs);
    if (APP_SUCCESS == s32Ret) {
        s_bImuLoadedByUs = APP_TRUE;
        snprintf(s_szImuModule, sizeof(s_szImuModule), "%s", pModule);
    }
    return s32Ret;
}

/**
 * @brief Load ax_frame_pulse.ko for the [wireless_sync] session.
 *
 * The ko path and parameters come from the platform layer. A module already loaded (a kill -9
 * run skips teardown) is reloaded so the parameters always match this start.
 */
APP_S32 com_hw_adapt_pulse_prepare(const APP_CHAR *pKo, const APP_CHAR *pArgs)
{
    APP_S32 s32Ret = APP_SUCCESS;

    if (NULL == pKo || '\0' == pKo[0]) {
        APP_LOG_ERR("sync: ax_frame_pulse.ko path is empty");
        return APP_ERR_INIT_FAILED;
    }

    if (com_hw_adapt_module_loaded(COM_HW_ADAPT_PULSE_MODULE)) {
        APP_LOG("sync: reloading %s with the ini-selected parameters", COM_HW_ADAPT_PULSE_MODULE);
        if (0 != system("rmmod " COM_HW_ADAPT_PULSE_MODULE)) {
            APP_LOG_ERR("sync: 'rmmod " COM_HW_ADAPT_PULSE_MODULE
                        "' failed, check that no process holds /dev/ax_frame_pulse");
            return APP_ERR_INIT_FAILED;
        }
    }

    s32Ret = com_hw_adapt_insmod(pKo, pArgs);
    if (APP_SUCCESS == s32Ret) {
        s_bPulseLoadedByUs = APP_TRUE;
    }
    return s32Ret;
}

/**
 * @brief Unload ax_frame_pulse.ko only when this process loaded it.
 */
APP_VOID com_hw_adapt_pulse_release(APP_VOID)
{
    if (APP_TRUE != s_bPulseLoadedByUs) {
        return;
    }
    if (com_hw_adapt_module_loaded(COM_HW_ADAPT_PULSE_MODULE)) {
        if (0 != system("rmmod " COM_HW_ADAPT_PULSE_MODULE)) {
            APP_LOG_WAR("sync: 'rmmod %s' failed (device still in use)", COM_HW_ADAPT_PULSE_MODULE);
        }
    }
    s_bPulseLoadedByUs = APP_FALSE;
}

APP_S32 com_hw_adapt_prepare(APP_S32 s32SyncMode, APP_BOOL bImuEnable,
                           APP_S32 s32ImuType, APP_S32 s32ImuMode)
{
    if (COM_CFG_SYNC_MODE_NONE == s32SyncMode) {
        return APP_SUCCESS;
    }

    /* Common pinmux: PWM35/TCM output pin function. */
    com_hw_adapt_reg("0x425023c", "0x10003");
    com_hw_adapt_reg("0x4250248", "0x10003");

    if (COM_CFG_SYNC_MODE_PWM == s32SyncMode) {
        /* Some boards need this extra mux before PWM35 can reach the sensors. */
        com_hw_adapt_reg("0x425083c", "0x20003");

        /* ax_vsync_ctrl.ko defaults to a 10% duty cycle, which suits both IRQ and FIFO; do not
         * pass duty_percent (expert guidance). Only make sure the module is loaded. */
        if (!com_hw_adapt_module_loaded(COM_HW_ADAPT_VSYNC_MODULE)) {
            if (APP_SUCCESS != com_hw_adapt_insmod(COM_SYNC_VSYNC_KO, NULL)) {
                return APP_ERR_INIT_FAILED;
            }
            s_bVsyncLoadedByUs = APP_TRUE;
        } else {
            APP_LOG("sync: %s already loaded", COM_HW_ADAPT_VSYNC_MODULE);
        }
        return APP_SUCCESS;
    }

    if (COM_CFG_SYNC_MODE_GPIO == s32SyncMode) {
        com_hw_adapt_reg("0x425083c", "0x60003");
        /* The FTC driver only sends STOP/DEINIT when the module is unloaded, so reload it every start. */
        if (com_hw_adapt_module_loaded(COM_HW_ADAPT_FTC_MODULE)) {
            APP_LOG("sync: reloading %s to reset the pulse generator", COM_HW_ADAPT_FTC_MODULE);
            (void)system("rmmod " COM_HW_ADAPT_FTC_MODULE);
        }
        if (APP_SUCCESS != com_hw_adapt_insmod(COM_SYNC_FTC_KO, NULL)) {
            return APP_ERR_INIT_FAILED;
        }
        s_bFtcLoadedByUs = APP_TRUE;
        return APP_SUCCESS;
    }

    APP_LOG_ERR("sync: invalid sync_mode=%d (0=off, 2=PWM, 3=GPIO)", s32SyncMode);
    return APP_ERR_INVALID_PARAM;
}

APP_VOID com_hw_adapt_release(APP_S32 s32SyncMode)
{
    if (COM_CFG_SYNC_MODE_PWM == s32SyncMode && s_bVsyncLoadedByUs) {
        (void)system("rmmod " COM_HW_ADAPT_VSYNC_MODULE);
        APP_LOG("sync: %s unloaded", COM_HW_ADAPT_VSYNC_MODULE);
        s_bVsyncLoadedByUs = APP_FALSE;
    } else if (COM_CFG_SYNC_MODE_GPIO == s32SyncMode) {
        /* Always unload: it is reloaded on the next start so the pulse generator is reset. */
        if (com_hw_adapt_module_loaded(COM_HW_ADAPT_FTC_MODULE)) {
            (void)system("rmmod " COM_HW_ADAPT_FTC_MODULE);
            APP_LOG("sync: %s unloaded", COM_HW_ADAPT_FTC_MODULE);
        }
        s_bFtcLoadedByUs = APP_FALSE;
    }
}

/**
 * @brief Unload the IMU driver loaded by this process.
 *
 * @note  Only the module recorded at load time is removed, so a driver owned by another
 *        process is not touched; a refcount failure is logged and ignored.
 */
APP_VOID com_hw_adapt_imu_release(APP_VOID)
{
    APP_CHAR cmd[96];

    if (!s_bImuLoadedByUs || '\0' == s_szImuModule[0]) {
        return;
    }
    snprintf(cmd, sizeof(cmd), "rmmod %s", s_szImuModule);
    if (0 == system(cmd)) {
        APP_LOG("sync: %s unloaded", s_szImuModule);
    } else {
        APP_LOG_WAR("sync: 'rmmod %s' failed (still in use by another process)", s_szImuModule);
    }
    s_bImuLoadedByUs = APP_FALSE;
    s_szImuModule[0] = '\0';
}

/**
 * @brief Best-effort unload of the known IMU drivers left by a previous run.
 *
 *        kill -9 skips the normal teardown, so the next run (especially an IMU-disabled
 *        profile) can inherit a stale BMI088/ICM45686/SCS3302 driver that conflicts with
 *        the PWM/SPI path. Only a module with refcount 0 can be removed; failures are logged
 *        and ignored.
 */
APP_VOID com_hw_adapt_imu_release_all(APP_VOID)
{
    static const APP_CHAR *apModules[] = {
        COM_HW_ADAPT_IMU_BMI088_MODULE,
        COM_HW_ADAPT_IMU_ICM45686_MODULE,
        COM_HW_ADAPT_IMU_SCS3302_MODULE,
    };
    APP_U32 i;

    for (i = 0; i < (APP_U32)(sizeof(apModules) / sizeof(apModules[0])); i++) {
        APP_CHAR cmd[96];

        if (!com_hw_adapt_module_loaded(apModules[i])) {
            continue;
        }
        snprintf(cmd, sizeof(cmd), "rmmod %s", apModules[i]);
        if (0 == system(cmd)) {
            APP_LOG("sync: stale %s unloaded", apModules[i]);
        } else {
            APP_LOG_WAR("sync: stale %s is in use, left loaded", apModules[i]);
        }
    }
    s_bImuLoadedByUs = APP_FALSE;
    s_szImuModule[0] = '\0';
}

APP_S32 com_hw_adapt_imu_prepare(const COM_CFG_IMU_S *pstImu, APP_U32 u32Fps)
{
    APP_CHAR args[128];

    if (!pstImu || !pstImu->bEnable) {
        return APP_SUCCESS;
    }

    switch (pstImu->s32Type) {
    case COM_IMU_TYPE_SCS3302:
        return com_hw_adapt_imu_load(COM_HW_ADAPT_IMU_SCS3302_MODULE, COM_HW_ADAPT_IMU_SCS3302_KO,
                                    NULL, APP_TRUE);

    case COM_IMU_TYPE_ICM45686:
        return com_hw_adapt_imu_load(COM_HW_ADAPT_IMU_ICM45686_MODULE, COM_HW_ADAPT_IMU_ICM45686_KO,
                                    NULL, APP_TRUE);

    case COM_IMU_TYPE_BMI088:
        if (COM_IMU_MODE_FIFO == pstImu->s32Mode) {
            /* FIFO mode only needs fifo_mode=1: fifo_frame_us / fsin_sof_us use the driver
             * defaults, and ax_vsync_ctrl keeps its 10% default duty cycle (expert guidance). */
            snprintf(args, sizeof(args), "fifo_mode=1");
            APP_LOG("sync: BMI088 FIFO driver (fifo_mode=1, driver defaults)");
            return com_hw_adapt_imu_load(COM_HW_ADAPT_IMU_BMI088_MODULE, COM_HW_ADAPT_IMU_BMI088_KO, args,
                                        com_hw_adapt_param_is(COM_HW_ADAPT_IMU_BMI088_MODULE, "fifo_mode", "Y"));
        }

        /* IRQ / chip default: no FIFO module parameters. */
        return com_hw_adapt_imu_load(COM_HW_ADAPT_IMU_BMI088_MODULE, COM_HW_ADAPT_IMU_BMI088_KO, NULL,
                                    com_hw_adapt_param_is(COM_HW_ADAPT_IMU_BMI088_MODULE, "fifo_mode", "N"));

    default:
        APP_LOG_WAR("sync: IMU chip_type=%d has no known driver, load it manually", pstImu->s32Type);
        return APP_SUCCESS;
    }
}
