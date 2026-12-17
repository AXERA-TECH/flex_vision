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
 * @file    platform.h
 * @brief   Platform selection entry point.
 *
 * The build selects exactly one chip with -DPLATFORM_AX615, -DPLATFORM_AX637 or
 * -DPLATFORM_AX650 (see platform.mk). Everything else in the tree is shared; chip
 * differences are expressed as PLAT_* capability macros (including the SDK-call
 * aliases), so the shared layers need no per-platform source files beyond the
 * stereo/TCM helpers.
 */
#ifndef _PLATFORM_H_
#define _PLATFORM_H_

#if defined(PLATFORM_AX615)
#include "ax615/platform_caps.h"
#elif defined(PLATFORM_AX637)
#include "ax637/platform_caps.h"
#elif defined(PLATFORM_AX650)
#include "ax650/platform_caps.h"
#else
#error "Select a platform: -DPLATFORM_AX615, -DPLATFORM_AX637 or -DPLATFORM_AX650"
#endif

#endif /* _PLATFORM_H_ */
