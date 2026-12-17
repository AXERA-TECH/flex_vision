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
 * @file    com_timer.h
 * @brief   Generic monotonic clock interface (L4 common layer).
 *
 * Provides in-process timing capability independent of SDK/business modules, for statistics windows, timeout backoff, and similar scenarios.
 * Depends only on libc clock_gettime(CLOCK_MONOTONIC) and is unaffected by system time adjustments.
 */

#ifndef __COM_TIMER_H__
#define __COM_TIMER_H__

#include "com_define.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * Interface declarations
 *============================================================================*/

/**
 * @brief  Get the current monotonic clock in milliseconds.
 *
 * @return Monotonic clock in milliseconds (accumulated since system boot).
 *
 * @note   The monotonic clock is unaffected by system time (RTC/NTP) adjustments and is suitable for measuring intervals;
 *         return values from different processes/threads can be compared directly.
 */
APP_U64 com_timer_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* __COM_TIMER_H__ */
