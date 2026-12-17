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
 * @file    sdk_hal_serdes.h
 * @brief   L3 SDK adaptation layer - SerDes lifecycle wrapper.
 *
 * The SerDes component owns probing, register tables and link configuration. This layer only
 * translates error codes and keeps the handle lifecycle together with the other SDK HAL modules,
 * so the L2 media layer never sees I2C addresses, board ids or register-level details.
 *
 * Layering:
 * - this public header is SDK-free: APP_* / SDK_HAL_* only, no ax_serdes.h and no caps;
 * - the AX types and PLAT_HAS_SERDES live in sdk_hal_serdes.c, which also provides no-op
 *   stubs on platforms without the component.
 */
#ifndef _SDK_HAL_SERDES_H_
#define _SDK_HAL_SERDES_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "sdk_hal_base.h"

#define SDK_HAL_SERDES_MAX_LINKS    4

/* Link state, mirroring the SDK enum values. */
#define SDK_HAL_SERDES_LINK_STATE_NONE      0
#define SDK_HAL_SERDES_LINK_STATE_PARTIAL   1
#define SDK_HAL_SERDES_LINK_STATE_ALL       2

typedef APP_VOID *SDK_HAL_SERDES_HANDLE;

/**
 * @brief One camera path behind the deserializer.
 */
typedef struct {
    APP_U32 u32LinkId;      /* Physical GMSL link id (not the dense camera index). */
    APP_U8  u8I2cBus;       /* SoC I2C bus on which the deserializer was found. */
    APP_U8  u8SensorAddr;   /* 7-bit sensor alias visible through the serializer. */
    APP_U8  u8Vc;           /* CSI virtual channel. */
    APP_U8  u8DataType;     /* CSI data type, e.g. 0x2b RAW10. */
} SDK_HAL_SERDES_LINK_INFO_S;

/**
 * @brief Board/link snapshot returned by sdk_hal_serdes_get_info().
 */
typedef struct {
    APP_U32 u32ApiVersion;
    APP_U8  u8Count;            /* Number of locked/configured camera paths. */
    APP_U8  u8I2cBus;
    APP_U8  u8RxDev;            /* Shared MIPI RX device. */
    APP_U8  u8OutputLanes;
    APP_U32 u32OutputMbps;
    APP_S8  as8DataLaneMap[8];
    APP_S8  as8ClockLaneMap[2];
    APP_U8  u8DataType;
    APP_U8  u8LockedMask;
    APP_U8  u8ConfiguredMask;
    APP_S32 eLinkState;         /* SDK_HAL_SERDES_LINK_STATE_* */
    APP_U8  au8Reserved[8];
} SDK_HAL_SERDES_INFO_S;

APP_S32 sdk_hal_serdes_open(APP_U32 u32BoardId, SDK_HAL_SERDES_HANDLE *pHandle);
APP_S32 sdk_hal_serdes_get_info(SDK_HAL_SERDES_HANDLE hHandle, SDK_HAL_SERDES_INFO_S *pInfo);
APP_S32 sdk_hal_serdes_get_link_info(SDK_HAL_SERDES_HANDLE hHandle, APP_U32 u32Index,
                                    SDK_HAL_SERDES_LINK_INFO_S *pInfo);
APP_S32 sdk_hal_serdes_start(SDK_HAL_SERDES_HANDLE hHandle);
APP_S32 sdk_hal_serdes_stop(SDK_HAL_SERDES_HANDLE hHandle);
APP_S32 sdk_hal_serdes_close(SDK_HAL_SERDES_HANDLE *pHandle);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_SERDES_H_ */
