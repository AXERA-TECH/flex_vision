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
 * @file    com_timer.c
 * @brief   Generic monotonic clock implementation (L4 common layer).
 */

#include "com_timer.h"

#include <time.h>

/**
 * @brief  Get the current monotonic clock in milliseconds.
 *
 * @return Monotonic clock in milliseconds.
 *
 * @note   CLOCK_MONOTONIC is unaffected by system time adjustments; time_t and tv_nsec are first converted to
 *         APP_U64 before calculation to avoid time_t truncation on 32-bit platforms.
 */
APP_U64 com_timer_now_ms(void)
{
    struct timespec stTs;

    if (clock_gettime(CLOCK_MONOTONIC, &stTs) != 0) {
        return 0;
    }
    return (APP_U64)stTs.tv_sec * 1000ULL + (APP_U64)stTs.tv_nsec / 1000000ULL;
}
