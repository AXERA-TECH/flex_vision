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
 * @file    main.c
 * @brief   L1 main application layer: program entry, argument parsing, signal handling and overall lifecycle control.
 *
 * Design flow:
 *   Step 1 : Print the version banner
 *   Step 2 : Parse the -p / -r / -c / -h arguments (-p is required, the rest are optional)
 *   Step 3 : Register SIGINT / SIGTERM / SIGQUIT
 *   Step 4 : Set the process name
 *   Step 5 : Load the entry ini and finish configuration parsing
 *   Step 6 : Initialize the media configuration (media_cfg_init)
 *   Step 7 : Call media_flow_setup to start the media service
 *   Step 8 : Wait for g_bLoopExit in the main loop
 *   Step 9 : Call media_flow_teardown to stop the media service
 *   Step 10: Release the media configuration memory (media_cfg_deinit)
 *
 * @note L1 only calls L2/common configuration interfaces and never calls AX SDK interfaces directly;
 *       the only exception is com_cmd_dump_proc, which is a common debugging capability.
 */

/*==============================================================================
 * Header files
 *============================================================================*/
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/stat.h>
#include "com_define.h"
#include "platform.h"
#include "com_cfg_parse.h"
#include "com_cmd.h"
#include "com_cmd_client.h"
#include "com_imu_inf.h"
#include "media_cfg.h"
#include "media_flow.h"
#include "media_thread_base.h"
/*==============================================================================
 * Macro definitions
 *============================================================================*/
#define MAIN_DEFAULT_LOAD_RAW_MODE  0               /* Default LoadRaw mode: 0 Sensor / 1 Raw */

/*
 * The run mode is determined by [ppl_des] ppl_type in the ini:
 *   0 = video pipeline (whether IMU also captures is decided by [IMU] enable)
 * No compile-time switch and no extra command-line argument are needed.
 */

/*==============================================================================
 * Static variables
 *============================================================================*/

/** Global exit flag. The signal handler only updates this flag; the actual resource release is done by the main thread exit path. */
static volatile APP_BOOL  g_bLoopExit  = APP_FALSE;



/*==============================================================================
 * Function declarations
 *============================================================================*/
static APP_VOID main_signal_handler(APP_S32 nSig);
static APP_VOID main_print_usage(const APP_CHAR *pProgName);
static APP_S32  main_parse_args(APP_S32 argc, APP_CHAR *argv[], APP_CHAR *pIniPath, APP_U32 *pLoadRawMode,
                                 APP_CHAR *pCmdLine, APP_BOOL *pCmdMode);
static APP_S32  main_register_signal(APP_VOID);

/*==============================================================================
 * Function implementation
 *============================================================================*/

/**
 * @brief  Signal handler: sets the exit flag g_bLoopExit.
 *
 * @param[in] nSig Signal number (unused, only present to match the callback signature).
 *
 * ======================================
 * Design flow:
 * ======================================
 *   1. Receive SIGINT / SIGTERM / SIGQUIT;
 *   2. Only set the exit flag; never call complex SDK or blocking interfaces from the signal context;
 *   3. The main loop detects the flag and enters the graceful exit flow.
 *
 * @note volatile guarantees that the main loop reads the latest value;
 *       signals may re-enter, so check before assigning to avoid duplicate printing.
 */
static APP_VOID main_signal_handler(APP_S32 nSig)
{
    (APP_VOID)nSig;

    if (!g_bLoopExit) {
        g_bLoopExit = APP_TRUE;
        APP_LOG("Received signal, will exit gracefully...");
    }
}

/**
 * @brief  Print the command-line usage.
 *
 * @param[in] pProgName Program name (argv[0]).
 *
 * ======================================
 * Design flow:
 * ======================================
 *   1. Print the required -p entry configuration file path;
 *   2. Print the optional -r LoadRaw mode;
 *   3. Print the -c single command and the -h help;
 *   4. Show typical run examples and the signal description.
 *
 * @note The argument text in the help message stays in English so that script/document string matching keeps working.
 */
static APP_VOID main_print_usage(const APP_CHAR *pProgName)
{
    printf("\n========================================\n");
    printf("  %s - AXIS AX615 SDK Sample\n", APP_NAME);
    printf("========================================\n");
    printf("\nUsage: %s -p <entry.ini> [options]\n\n", pProgName);
    printf("Options:\n");
    printf("  -p <path>  Entry config file path (required)\n");
    printf("  -r <mode>  LoadRaw mode (0: Sensor / 1: Raw, optional)\n");
    printf("             Default: %u\n", MAIN_DEFAULT_LOAD_RAW_MODE);
    printf("  -c <cmd>   Send one CMD command to 127.0.0.1:%d and exit\n", APP_CMD_PORT);
    printf("  -h         Show this help message\n");
    printf("\nExamples:\n");
    printf("  %s -p /opt/etc/sc438hai_single_sdr_4lane_entry.ini\n", pProgName);
    printf("  %s -p /opt/etc/dummy_single_sdr_online_entry.ini -r 1\n", pProgName);
    printf("  %s -c status\n", pProgName);
    printf("  %s -c \"switch_rot 90\"\n", pProgName);
    printf("\nSignal Handling:\n");
    printf("  SIGINT  (Ctrl+C)  - Graceful shutdown\n");
    printf("  SIGTERM (kill)    - Graceful shutdown\n");
    printf("  SIGQUIT (Ctrl+\\) - Graceful shutdown\n");
    printf("\n");
}

/**
 * @brief  Parse the command-line arguments.
 *
 * @param[in]  argc          Argument count.
 * @param[in]  argv          Argument array.
 * @param[out] pIniPath      Entry ini file path; empty string when not specified.
 * @param[out] pLoadRawMode  LoadRaw mode, 0 means Sensor, 1 means Raw.
 * @param[out] pCmdLine      Single command specified by -c; empty string when not specified.
 * @param[out] pCmdMode      Whether single-command mode is active; the media pipeline is not started in that mode.
 *
 * @return APP_SUCCESS           Parsing succeeded.
 * @return 1                     Exit after printing the help only.
 * @return APP_ERR_INVALID_PARAM Missing or invalid argument.
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1 : Set default values for the optional arguments
 *   Step 2 : Parse the -p entry configuration path (required)
 *   Step 3 : Parse the -r LoadRaw mode (optional)
 *   Step 4 : Parse the -c single command and the -h help
 *   Step 5 : Validate the argument combination
 *
 * @note -p is not required in -c mode: the command is sent to an already running process through the local CMD port.
 *       String copies are always truncated to APP_PATH_LEN-1 and null-terminated to prevent overflow.
 */
static APP_S32 main_parse_args(APP_S32 argc, APP_CHAR *argv[], APP_CHAR *pIniPath, APP_U32 *pLoadRawMode,
                                APP_CHAR *pCmdLine, APP_BOOL *pCmdMode)
{
    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    APP_S32   nOpt        = 0;
    APP_BOOL  bHelp       = APP_FALSE;
    APP_BOOL  bIniPathSet = APP_FALSE;

    /*============================================================================
     * Step 1: Set default values
     *============================================================================*/
    pIniPath[0]  = '\0';
    pCmdLine[0]  = '\0';
    *pLoadRawMode = MAIN_DEFAULT_LOAD_RAW_MODE;
    *pCmdMode = APP_FALSE;

    /*============================================================================
     * Step 2: Parse the command-line arguments
     *============================================================================*/
    while ((nOpt = getopt(argc, argv, "p:r:c:h")) != -1) {
        switch (nOpt) {
            case 'p':
                if (optarg) {
                    strncpy(pIniPath, optarg, APP_PATH_LEN - 1);
                    pIniPath[APP_PATH_LEN - 1] = '\0';
                    bIniPathSet = APP_TRUE;
                }
                break;

            case 'r':
                if (optarg) {
                    *pLoadRawMode = (APP_U32)atoi(optarg);
                    /* Only 0/1 are accepted; invalid values fall back to the default instead of failing, so a mistake cannot keep the program from starting */
                    if (*pLoadRawMode > 1) {
                        APP_LOG_ERR("Invalid LoadRaw mode: %u, use 0 or 1", *pLoadRawMode);
                        *pLoadRawMode = MAIN_DEFAULT_LOAD_RAW_MODE;
                    }
                }
                break;

            case 'c':
                *pCmdMode = APP_TRUE;
                if (optarg) {
                    strncpy(pCmdLine, optarg, APP_PATH_LEN - 1);
                    pCmdLine[APP_PATH_LEN - 1] = '\0';
                }
                break;

            case 'h':
                bHelp = APP_TRUE;
                break;

            default:
                APP_LOG_ERR("Unknown option: %c", nOpt);
                return APP_ERR_INVALID_PARAM;
        }
    }

    /*============================================================================
     * Step 3: Handle the help message
     *============================================================================*/
    if (bHelp) {
        main_print_usage(argv[0]);
        return 1;
    }

    /* -p is required outside command mode and may be omitted in command mode */
    if (!*pCmdMode && (!bIniPathSet || pIniPath[0] == '\0')) {
        APP_LOG_ERR("missing required option: -p <entry.ini>");
        main_print_usage(argv[0]);
        return APP_ERR_INVALID_PARAM;
    }

    return APP_SUCCESS;
}

/**
 * @brief  Register the signal handlers.
 *
 * @return APP_SUCCESS          Registration succeeded.
 * @return APP_ERR_INIT_FAILED  Any sigaction registration failed.
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1 : Initialize the sigaction structure
 *   Step 2 : Register SIGINT (Ctrl+C)
 *   Step 3 : Register SIGTERM (kill <pid>)
 *   Step 4 : Register SIGQUIT (Ctrl+\)
 *   Step 5 : Ignore SIGPIPE so that the process is not killed when the peer closes the socket
 *
 * @note The three exit signals share one handler and any of them triggers the graceful exit;
 *       SIGPIPE must be ignored, otherwise the process dies as soon as an RTSP/CMD connection drops.
 */
static APP_S32 main_register_signal(APP_VOID)
{
    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    struct sigaction  stSigAct  = {0};

    /*============================================================================
     * Step 1: Initialize the sigaction structure
     *============================================================================*/
    stSigAct.sa_handler = main_signal_handler;
    stSigAct.sa_flags   = 0;
    sigemptyset(&stSigAct.sa_mask);

    /*============================================================================
     * Step 2: Register SIGINT (Ctrl+C)
     *============================================================================*/
    if (sigaction(SIGINT, &stSigAct, NULL) != 0) {
        APP_LOG_ERR("sigaction SIGINT failed");
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 3: Register SIGTERM (kill <pid>)
     *============================================================================*/
    if (sigaction(SIGTERM, &stSigAct, NULL) != 0) {
        APP_LOG_ERR("sigaction SIGTERM failed");
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 4: Register SIGQUIT (Ctrl+\)
     *============================================================================*/
    if (sigaction(SIGQUIT, &stSigAct, NULL) != 0) {
        APP_LOG_ERR("sigaction SIGQUIT failed");
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 5: Ignore SIGPIPE to prevent a process crash when the socket disconnects
     *============================================================================*/
    signal(SIGPIPE, SIG_IGN);

    APP_LOG("Signal handlers registered (SIGINT/SIGTERM/SIGQUIT)\n");

    return APP_SUCCESS;
}

/**
 * @brief  Program entry.
 *
 * @param[in] argc Argument count.
 * @param[in] argv Argument array.
 * @return Process exit code: APP_SUCCESS or the error code of the first failing step.
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1 : Parse the command-line arguments
 *   Step 2 : Print the startup banner
 *   Step 3 : Register the signal handlers
 *   Step 4 : Set the process name
 *   Step 5 : Load the entry ini and finish configuration parsing
 *   Step 6 : Initialize the media configuration (media_cfg_init)
 *   Step 7 : Call media_flow_setup to start the media service
 *   Step 8 : Wait for g_bLoopExit in the main loop
 *   Step 9 : Print a proc status snapshot and stop the media service
 *   Step 10: Release the media configuration memory (media_cfg_deinit)
 *
 * ======================================
 * Constraints:
 * ======================================
 *   L1 only calls L2/common configuration interfaces and never calls AX SDK interfaces directly.
 *
 * @note The two flags bMediaCfgInited / bMediaFlowSetup record whether resources have been initialized,
 *       so the EXIT path can always run without releasing anything twice;
 *       the exit code keeps the first failing step and is not overwritten by later failures.
 */
int main(APP_S32 argc, APP_CHAR *argv[])
{
    /* Force line buffering on stdout so logs are flushed in real time even when redirected to a file/pipe,
     * avoiding startup logs being stuck in a fully buffered queue and lost when a problem occurs */
    setvbuf(stdout, NULL, _IOLBF, 0);

    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    APP_S32               s32Ret          = APP_SUCCESS;
    APP_S32               s32ExitRet      = APP_SUCCESS;
    APP_BOOL              bMediaCfgInited = APP_FALSE;
    APP_BOOL              bMediaFlowSetup = APP_FALSE;
    APP_CHAR              szIniPath[APP_PATH_LEN]  = {0};
    APP_CHAR              szCmdLine[APP_PATH_LEN]  = {0};
    APP_U32               u32LoadRawMode  = MAIN_DEFAULT_LOAD_RAW_MODE;
    APP_BOOL              bCmdMode        = APP_FALSE;
    COM_CFG_INI_S        stComCfgIni     = {0};  /* Parsed INI configuration */
    COM_CFG_LIMITS_S     stCfgLimits     = {0};  /* Platform limits supplied to the parser */
    MEDIA_CFG_S          stMediaCfg      = {0};
    MEDIA_FLOW_S         stMediaFlow     = {0};  /* media flow orchestration input */

    /*============================================================================
     * Step 1: Parse the command-line arguments
     *============================================================================*/
    s32Ret = main_parse_args(argc, argv, szIniPath, &u32LoadRawMode, szCmdLine, &bCmdMode);
    if (s32Ret == 1) {
        /* Exit after printing the help only; this is a normal termination */
        goto EXIT;
    }
    if (s32Ret != APP_SUCCESS) {
        APP_LOG_ERR("main_parse_args failed, ret=0x%x", s32Ret);
        s32ExitRet = s32Ret;
        goto EXIT;
    }

    /* Single-command mode: send the command to the already running process and exit at once; this process initializes no media resource */
    if (bCmdMode) {
        return com_cmd_client_run(szCmdLine);
    }

    /*============================================================================
     * Step 2: Print the startup banner
     *============================================================================*/
    printf("\n========================================\n");
    printf("  %s - Starting...\n", APP_NAME);
    printf("========================================\n");

    APP_LOG("Config file: %s", szIniPath);
    APP_LOG("LoadRaw mode: %s", u32LoadRawMode ? "Raw" : "Sensor");

    /*============================================================================
     * Step 3: Register the signal handlers
     *============================================================================*/
    s32Ret = main_register_signal();
    if (s32Ret != APP_SUCCESS) {
        APP_LOG_ERR("main_register_signal failed, ret=0x%x", s32Ret);
        s32ExitRet = s32Ret;
        goto EXIT;
    }

    /*============================================================================
     * Step 4: Set the process name so it is easy to identify in ps/top
     *============================================================================*/
    prctl(PR_SET_NAME, APP_NAME, 0, 0, 0);

    /*============================================================================
     * Step 5: Load xxx_entry.ini and finish configuration parsing
     *============================================================================*/
    APP_LOG("Loading entry config: %s", szIniPath);

    memset(&stComCfgIni, 0, sizeof(COM_CFG_INI_S));
    memset(&stCfgLimits, 0, sizeof(stCfgLimits));
    stCfgLimits.u32IvpsMaxGrpNum    = PLAT_IVPS_MAX_GRP_NUM;
    stCfgLimits.u32IvpsMaxChnPerGrp = PLAT_IVPS_MAX_CHN_PER_GRP;
    stCfgLimits.au32IvpsChnMaxW[0]  = PLAT_IVPS_CHN_MAX_W0;
    stCfgLimits.au32IvpsChnMaxW[1]  = PLAT_IVPS_CHN_MAX_W1;
    stCfgLimits.au32IvpsChnMaxW[2]  = PLAT_IVPS_CHN_MAX_W2;
    stCfgLimits.au32IvpsChnMaxW[3]  = PLAT_IVPS_CHN_MAX_W3;
    stCfgLimits.au32IvpsChnMaxW[4]  = PLAT_IVPS_CHN_MAX_W4;
    stCfgLimits.au32IvpsChnMaxW[5]  = PLAT_IVPS_CHN_MAX_W5;
    stCfgLimits.u32IvpsMaxGrpHeight = PLAT_IVPS_MAX_GRP_HEIGHT;
    stCfgLimits.u32IvpsPhaseChnMask = PLAT_IVPS_PHASE_CHN_MASK;
    stCfgLimits.u32MaxSkelPath      = PLAT_MAX_SKEL_PATH;
    stCfgLimits.u32MaxIvesPath      = PLAT_MAX_IVES_PATH;

    s32Ret = com_cfg_loadIni(&stComCfgIni, szIniPath, &stCfgLimits);
    if (s32Ret != APP_SUCCESS) {
        APP_LOG_ERR("com_cfg_loadIni failed, ret=0x%x", s32Ret);
        s32ExitRet = s32Ret;
        goto EXIT;
    }

    APP_LOG("Configuration loaded, camera count=%u", stComCfgIni.u8CamCnt);

    /*============================================================================
     * Step 6: Initialize the media configuration (expand the ini into per-module parameters)
     *============================================================================*/
    s32Ret = media_cfg_init(&stComCfgIni, &stMediaCfg);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_cfg_init failed, ret=0x%x", s32Ret);
        s32ExitRet = s32Ret;
        goto EXIT;
    }
    bMediaCfgInited = APP_TRUE;

    /*============================================================================
     * Step 7: Start the media service (VIN/IVPS/VENC/RTSP threads and so on)
     *============================================================================*/
    stMediaFlow.pstMediaCfg  = &stMediaCfg;
    stMediaFlow.pstComCfgIni = &stComCfgIni;
    APP_LOG("Starting media flow...");
    s32Ret = media_flow_setup(&stMediaFlow);
    if (s32Ret != APP_SUCCESS) {
        APP_LOG_ERR("media_flow_setup failed, ret=0x%x", s32Ret);
        s32ExitRet = s32Ret;
        goto EXIT;
    }
    bMediaFlowSetup = APP_TRUE;
    APP_LOG("Media flow started successfully");

    /*============================================================================
     * Step 8: Wait for the exit signal in the main loop
     *============================================================================*/
    APP_LOG("Main Loop Starting ............................");
    APP_LOG("Press Ctrl+C or send SIGTERM to exit...");

    while (!g_bLoopExit) {
        sleep(1);
    }

    APP_LOG("Main Loop Exiting .............................");

EXIT:
    /*============================================================================
     * Step 9: Stop the media service and release resources
     *============================================================================*/
    if (bMediaFlowSetup) {
        COM_CMD_DUMP_PROC_CFG_S stDumpCfg = {0};

        APP_LOG("Stopping media flow...");
        /* Grab an SDK proc status snapshot before teardown to preserve the exit-time scene:
         * a main-stream (chn0) loop count >10 is treated as normal and only venc is dumped;
         * otherwise stream fetching is abnormal and all modules are dumped for diagnosis.
         * This is safe here: the media pipeline is about to be destroyed, so no concurrent GetStream thread competes
         * (see media_thread_base.c for details). */
        if (stMediaFlow.pstMediaCtx && stMediaFlow.pstMediaCtx->stVencChnThreads[0].u64LoopCount > 10) {
            stDumpCfg.bVenc = APP_TRUE;
        } else {
            stDumpCfg.bAll = APP_TRUE;
        }
        com_cmd_dump_proc(&stDumpCfg);

        s32Ret = media_flow_teardown(&stMediaFlow);
        if (s32Ret != APP_SUCCESS) {
            APP_LOG_ERR("media_flow_teardown failed, ret=0x%x", s32Ret);
            /* Record the exit code only when nothing failed before, keeping the first error for diagnosis */
            if (APP_SUCCESS == s32ExitRet) {
                s32ExitRet = s32Ret;
            }
        }
        bMediaFlowSetup = APP_FALSE;
    }

    /*============================================================================
     * Step 10: Release the media configuration memory
     *============================================================================*/
    if (bMediaCfgInited) {
        s32Ret = media_cfg_deinit(&stMediaCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_cfg_deinit failed, ret=0x%x", s32Ret);
            if (APP_SUCCESS == s32ExitRet) {
                s32ExitRet = s32Ret;
            }
        }
        bMediaCfgInited = APP_FALSE;
    }

    printf("\n========================================\n");
    printf("  %s - Exited\n", APP_NAME);
    printf("========================================\n");

    return s32ExitRet;
}
