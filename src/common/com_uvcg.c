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
 * @file    com_uvcg.c
 * @brief   In-process USB UVC gadget builder (configfs), modeled on
 *          msp/sample/multi_cam_uvc/multi-cam-uvc-gadget.sh (board-verified).
 *
 * Layout:
 *   /etc/configfs/usb_gadget/flex_vision_uvc
 *     functions/uvc.0  encoded color, ONE format + ONE frame (grid canvas)
 *     configs/c.1      links uvc.0
 *   bound to UDC 30c00000.dwc3
 *
 * Design notes:
 * - The gadget name is private, so a running sample_multi_cam_uvc gadget is never disturbed.
 * - Only one format/frame per function is exposed: the VENC geometry is fixed, and letting the host
 *   pick another combination produced an undecodable stream.
 * - The color path uses bulk transfer, matching the reference sample's host-side behavior.
 * - Depth is composed into the grid canvas, so no standalone depth function is exposed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <sys/types.h>
#include "com_uvcg.h"
#include "com_imu_display.h"

#define UVCG_CONFIGFS_DIR   "/etc/configfs"
#define UVCG_GADGET_DIR     UVCG_CONFIGFS_DIR "/usb_gadget/flex_vision_uvc"
#define UVCG_GADGET_NAME    "flex_vision_uvc"
#define UVCG_COLOR_FN       UVCG_GADGET_DIR "/functions/uvc.0"
#define UVCG_UDC_NAME       "30c00000.dwc3"
#define UVCG_PATH_LEN       256

static APP_BOOL s_bStarted = APP_FALSE;

/*==============================================================================
 * Small filesystem helpers
 *============================================================================*/
static APP_S32 uvcg_write_raw(const APP_CHAR *path, const APP_VOID *buf, APP_U32 len)
{
    APP_S32 fd;
    APP_S32 ret;

    fd = open(path, O_WRONLY);
    if (fd < 0) {
        APP_LOG_ERR("uvcg: open %s failed (%s)", path, strerror(errno));
        return -1;
    }
    ret = (APP_S32)write(fd, buf, len);
    close(fd);
    if (ret != (APP_S32)len) {
        APP_LOG_ERR("uvcg: write %s failed (%s)", path, strerror(errno));
        return -1;
    }
    return 0;
}

static APP_S32 uvcg_write_str(const APP_CHAR *path, const APP_CHAR *value)
{
    APP_CHAR buf[128];

    snprintf(buf, sizeof(buf), "%s\n", value);
    return uvcg_write_raw(path, buf, (APP_U32)strlen(buf));
}

static APP_S32 uvcg_write_u32(const APP_CHAR *path, APP_U32 value)
{
    APP_CHAR buf[32];

    snprintf(buf, sizeof(buf), "%u\n", value);
    return uvcg_write_raw(path, buf, (APP_U32)strlen(buf));
}

static APP_S32 uvcg_mkdir(const APP_CHAR *path)
{
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        APP_LOG_ERR("uvcg: mkdir %s failed (%s)", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* mkdir -p for configfs: the script counterpart uses "mkdir -p", and configfs requires each
 * intermediate group (streaming/framebased, streaming/header, ...) to be created explicitly. */
static APP_S32 uvcg_mkdir_p(const APP_CHAR *path)
{
    APP_CHAR buf[512];
    APP_CHAR *p;

    snprintf(buf, sizeof(buf), "%s", path);
    for (p = buf + 1; *p; p++) {
        if ('/' == *p) {
            *p = '\0';
            if (mkdir(buf, 0777) != 0 && errno != EEXIST) {
                APP_LOG_ERR("uvcg: mkdir %s failed (%s)", buf, strerror(errno));
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(buf, 0777) != 0 && errno != EEXIST) {
        APP_LOG_ERR("uvcg: mkdir %s failed (%s)", buf, strerror(errno));
        return -1;
    }
    return 0;
}

static APP_S32 uvcg_symlink(const APP_CHAR *target, const APP_CHAR *linkPath)
{
    if (symlink(target, linkPath) != 0 && errno != EEXIST) {
        APP_LOG_ERR("uvcg: symlink %s -> %s failed (%s)", linkPath, target, strerror(errno));
        return -1;
    }
    return 0;
}

/* Recursively remove a configfs subtree.
 *
 * Two passes are mandatory: first unlink every non-directory entry (symlinks such as
 * streaming/header/h/fb1 must disappear before their target directory can be rmdir'ed,
 * otherwise configfs reports EBUSY), then remove directories bottom-up.
 * Default groups/attributes owned by the kernel cannot be removed individually (EPERM)
 * and disappear together with their parent item, so EPERM is ignored silently. */
static APP_VOID uvcg_unlink_pass(const APP_CHAR *path)
{
    struct stat st;

    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *pDir = opendir(path);
        if (pDir) {
            struct dirent *pEnt;
            while ((pEnt = readdir(pDir)) != NULL) {
                APP_CHAR child[512];
                if (0 == strcmp(pEnt->d_name, ".") || 0 == strcmp(pEnt->d_name, "..")) {
                    continue;
                }
                snprintf(child, sizeof(child), "%s/%s", path, pEnt->d_name);
                uvcg_unlink_pass(child);
            }
            closedir(pDir);
        }
    } else {
        (void)unlink(path);
    }
}

static APP_VOID uvcg_rmdir_pass(const APP_CHAR *path)
{
    struct stat st;

    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *pDir = opendir(path);
        if (pDir) {
            struct dirent *pEnt;
            while ((pEnt = readdir(pDir)) != NULL) {
                APP_CHAR child[512];
                if (0 == strcmp(pEnt->d_name, ".") || 0 == strcmp(pEnt->d_name, "..")) {
                    continue;
                }
                snprintf(child, sizeof(child), "%s/%s", path, pEnt->d_name);
                uvcg_rmdir_pass(child);
            }
            closedir(pDir);
        }
        if (rmdir(path) != 0 && errno != ENOENT && errno != EPERM) {
            APP_LOG_WAR("uvcg: rmdir %s: %s", path, strerror(errno));
        }
    }
}

static APP_VOID uvcg_rm_rf(const APP_CHAR *path)
{
    uvcg_unlink_pass(path);
    uvcg_rmdir_pass(path);
}

static APP_BOOL uvcg_file_has_content(const APP_CHAR *path)
{
    APP_CHAR buf[64] = {0};
    APP_S32 fd;
    APP_S32 n;

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return APP_FALSE;
    }
    n = (APP_S32)read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return APP_FALSE;
    }
    buf[n] = '\0';
    return (buf[0] != '\0' && buf[0] != '\n') ? APP_TRUE : APP_FALSE;
}

/*==============================================================================
 * Gadget teardown / pre-checks
 *============================================================================*/
static APP_VOID uvcg_stop_internal(APP_VOID)
{
    APP_CHAR udcPath[UVCG_PATH_LEN];

    snprintf(udcPath, sizeof(udcPath), "%s/UDC", UVCG_GADGET_DIR);
    if (uvcg_file_has_content(udcPath)) {
        APP_LOG("uvcg: unbinding stale gadget from UDC");
        (void)uvcg_write_str(udcPath, "");
    }
    uvcg_rm_rf(UVCG_GADGET_DIR);
}

/**
 * @brief Refuse to steal the UDC from another gadget.
 *
 * @return APP_TRUE when the UDC is free or already belongs to our own stale gadget.
 */
static APP_BOOL uvcg_udc_available(APP_VOID)
{
    APP_CHAR base[UVCG_PATH_LEN];
    DIR *pDir;
    struct dirent *pEnt;

    snprintf(base, sizeof(base), "%s/usb_gadget", UVCG_CONFIGFS_DIR);
    pDir = opendir(base);
    if (!pDir) {
        return APP_TRUE;
    }
    while ((pEnt = readdir(pDir)) != NULL) {
        /* base (<=255) + '/' + entry name (<=255) + "/UDC" must fit without truncation. */
        APP_CHAR udcPath[UVCG_PATH_LEN + 256 + 8];
        APP_CHAR buf[64] = {0};
        APP_S32 fd;
        APP_S32 n;

        if (0 == strcmp(pEnt->d_name, ".") || 0 == strcmp(pEnt->d_name, "..") ||
            0 == strcmp(pEnt->d_name, UVCG_GADGET_NAME)) {
            continue;
        }
        {
            const APP_S32 s32PathLen = snprintf(udcPath, sizeof(udcPath), "%s/%s/UDC",
                                               base, pEnt->d_name);

            if (s32PathLen <= 0 || (APP_U32)s32PathLen >= (APP_U32)sizeof(udcPath)) {
                continue;
            }
        }
        fd = open(udcPath, O_RDONLY);
        if (fd < 0) {
            continue;
        }
        n = (APP_S32)read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';
        if (strstr(buf, UVCG_UDC_NAME)) {
            APP_LOG_ERR("uvcg: UDC %s is already used by gadget '%s'; stop it first",
                        UVCG_UDC_NAME, pEnt->d_name);
            closedir(pDir);
            return APP_FALSE;
        }
    }
    closedir(pDir);
    return APP_TRUE;
}

/*==============================================================================
 * Function builders
 *============================================================================*/
static APP_S32 uvcg_frame_attrs(const APP_CHAR *frameDir, APP_U32 w, APP_U32 h,
                               APP_U32 minBitrate, APP_U32 maxBitrate,
                               APP_U32 maxFrameBuf, APP_U32 fps)
{
    /* frameDir is caller-supplied; leave room for the longest configfs attribute suffix. */
    APP_CHAR path[UVCG_PATH_LEN * 2];
    APP_U32 interval = (fps > 0) ? (10000000u / fps) : 333333u;

    snprintf(path, sizeof(path), "%s/wWidth", frameDir);
    if (uvcg_write_u32(path, w) != 0) return -1;
    snprintf(path, sizeof(path), "%s/wHeight", frameDir);
    if (uvcg_write_u32(path, h) != 0) return -1;
    snprintf(path, sizeof(path), "%s/dwMinBitRate", frameDir);
    if (uvcg_write_u32(path, minBitrate) != 0) return -1;
    snprintf(path, sizeof(path), "%s/dwMaxBitRate", frameDir);
    if (uvcg_write_u32(path, maxBitrate) != 0) return -1;
    if (maxFrameBuf > 0) {
        snprintf(path, sizeof(path), "%s/dwMaxVideoFrameBufferSize", frameDir);
        if (uvcg_write_u32(path, maxFrameBuf) != 0) return -1;
    }
    snprintf(path, sizeof(path), "%s/dwDefaultFrameInterval", frameDir);
    if (uvcg_write_u32(path, interval) != 0) return -1;
    snprintf(path, sizeof(path), "%s/dwFrameInterval", frameDir);
    if (uvcg_write_u32(path, interval) != 0) return -1;
    return 0;
}

/* Common header/class/control symlink tree for one UVC function.
 *
 * Absolute targets are mandatory: configfs resolves the symlink target relative to the *caller's
 * working directory* (kern_path), not relative to the link location. The reference shell script
 * works because it cd's into each link directory first; a C process must pass absolute paths. */
static APP_S32 uvcg_function_links(const APP_CHAR *fnDir, const APP_CHAR *formatRel)
{
    APP_CHAR path[512];
    APP_CHAR target[512];
    const APP_CHAR *base = strrchr(formatRel, '/');

    base = base ? (base + 1) : formatRel;

    /* streaming/header/h/<format> -> streaming/<format> */
    snprintf(path, sizeof(path), "%s/streaming/header/h", fnDir);
    if (uvcg_mkdir_p(path) != 0) return -1;
    snprintf(target, sizeof(target), "%s/streaming/%s", fnDir, formatRel);
    snprintf(path, sizeof(path), "%s/streaming/header/h/%s", fnDir, base);
    if (uvcg_symlink(target, path) != 0) return -1;

    /* streaming/class/{fs,hs,ss}/h -> streaming/header/h */
    snprintf(target, sizeof(target), "%s/streaming/header/h", fnDir);
    snprintf(path, sizeof(path), "%s/streaming/class/fs/h", fnDir);
    if (uvcg_symlink(target, path) != 0) return -1;
    snprintf(path, sizeof(path), "%s/streaming/class/hs/h", fnDir);
    if (uvcg_symlink(target, path) != 0) return -1;
    snprintf(path, sizeof(path), "%s/streaming/class/ss/h", fnDir);
    if (uvcg_symlink(target, path) != 0) return -1;

    /* control/header/h and control/class/{fs,hs,ss}/h -> control/header/h */
    snprintf(path, sizeof(path), "%s/control/header/h", fnDir);
    if (uvcg_mkdir_p(path) != 0) return -1;
    snprintf(target, sizeof(target), "%s/control/header/h", fnDir);
    snprintf(path, sizeof(path), "%s/control/class/fs/h", fnDir);
    if (uvcg_symlink(target, path) != 0) return -1;
    snprintf(path, sizeof(path), "%s/control/class/ss/h", fnDir);
    if (uvcg_symlink(target, path) != 0) return -1;
    /* control/class/hs may not exist on this kernel; link it only when present (same as the reference script). */
    snprintf(path, sizeof(path), "%s/control/class/hs", fnDir);
    if (access(path, F_OK) == 0) {
        snprintf(path, sizeof(path), "%s/control/class/hs/h", fnDir);
        if (uvcg_symlink(target, path) != 0) return -1;
    }
    return 0;
}

static APP_S32 uvcg_build_color(const COM_UVCG_CFG_S *pCfg)
{
    APP_CHAR frameDir[UVCG_PATH_LEN];
    APP_CHAR path[UVCG_PATH_LEN];
    APP_U32 minBitrate = 4000000u;
    APP_U32 maxBitrate = 125829120u;
    APP_U32 maxFrameBuf = 0;

    if (uvcg_mkdir_p(UVCG_COLOR_FN) != 0) {
        return -1;
    }

    if (COM_UVCG_CODEC_MJPEG == pCfg->s32Codec) {
        snprintf(frameDir, sizeof(frameDir), "%s/streaming/mjpeg/m/f0", UVCG_COLOR_FN);
        if (uvcg_mkdir_p(frameDir) != 0) return -1;
        maxFrameBuf = pCfg->u32MaxFrameSize;
    } else {
        APP_U8 guid[16];
        const APP_U8 h264Guid[16] = {'H','2','6','4',0,0,0x10,0,0x80,0,0,0xAA,0,0x38,0x9B,0x71};
        const APP_U8 h265Guid[16] = {'H','2','6','5',0,0,0x10,0,0x80,0,0,0xAA,0,0x38,0x9B,0x71};

        snprintf(frameDir, sizeof(frameDir), "%s/streaming/framebased/fb1/f0", UVCG_COLOR_FN);
        if (uvcg_mkdir_p(frameDir) != 0) return -1;
        memcpy(guid, (COM_UVCG_CODEC_H265 == pCfg->s32Codec) ? h265Guid : h264Guid, sizeof(guid));
        snprintf(path, sizeof(path), "%s/streaming/framebased/fb1/guidFormat", UVCG_COLOR_FN);
        if (uvcg_write_raw(path, guid, sizeof(guid)) != 0) return -1;
    }

    /* Frame attributes must be written BEFORE the format is linked into the streaming header:
     * once linked, configfs returns EBUSY for wWidth/wHeight/... (same order as the reference script,
     * which calls create_frame() before creating links). */
    if (uvcg_frame_attrs(frameDir, pCfg->u32Width, pCfg->u32Height,
                         minBitrate, maxBitrate, maxFrameBuf, pCfg->u32Fps) != 0) {
        return -1;
    }
    if (uvcg_function_links(UVCG_COLOR_FN,
                            (COM_UVCG_CODEC_MJPEG == pCfg->s32Codec)
                                ? "mjpeg/m" : "framebased/fb1") != 0) {
        return -1;
    }

    snprintf(path, sizeof(path), "%s/streaming_interval", UVCG_COLOR_FN);
    if (uvcg_write_u32(path, 1) != 0) return -1;
    snprintf(path, sizeof(path), "%s/streaming_maxpacket", UVCG_COLOR_FN);
    if (uvcg_write_u32(path, 1024) != 0) return -1;
    snprintf(path, sizeof(path), "%s/streaming_maxburst", UVCG_COLOR_FN);
    if (uvcg_write_u32(path, 15) != 0) return -1;
    snprintf(path, sizeof(path), "%s/streaming_mult", UVCG_COLOR_FN);
    if (uvcg_write_u32(path, 2) != 0) return -1;
    snprintf(path, sizeof(path), "%s/streaming_bulk", UVCG_COLOR_FN);
    if (uvcg_write_u32(path, 1) != 0) return -1;
    snprintf(path, sizeof(path), "%s/uvc_num_request", UVCG_COLOR_FN);
    /* 16 instead of the reference sample's 64: when the host stops reading, every request sits in
     * the endpoint, and the vendor uvcg_video_pump reschedules itself from dequeue completions. A
     * smaller pool limits that storm (and the memory held in USB requests). 16 x 16KB is still
     * enough to keep USB3 bulk throughput up. */
    if (uvcg_write_u32(path, 16) != 0) return -1;

    return uvcg_symlink(UVCG_GADGET_DIR "/functions/uvc.0",
                        UVCG_GADGET_DIR "/configs/c.1/uvc.0");
}

/*==============================================================================
 * Public interfaces
 *============================================================================*/
APP_S32 com_uvcg_start(const COM_UVCG_CFG_S *pCfg)
{
    APP_CHAR path[UVCG_PATH_LEN];

    if (!pCfg) {
        return APP_ERR_POINTER_INVALID;
    }
    if (!pCfg->bColorEnable) {
        APP_LOG_WAR("uvcg: no color UVC output is requested, skip gadget");
        return APP_ERR_INVALID_PARAM;
    }

    /* 1. configfs must be mounted and the UDC must exist. */
    (void)uvcg_mkdir(UVCG_CONFIGFS_DIR);
    if (access(UVCG_CONFIGFS_DIR "/usb_gadget", F_OK) != 0) {
        if (mount("none", UVCG_CONFIGFS_DIR, "configfs", 0, NULL) != 0 && errno != EBUSY) {
            APP_LOG_ERR("uvcg: mount configfs failed (%s)", strerror(errno));
            return APP_ERR_INIT_FAILED;
        }
    }
    snprintf(path, sizeof(path), "/sys/class/udc/%s", UVCG_UDC_NAME);
    if (access(path, F_OK) != 0) {
        APP_LOG_ERR("uvcg: UDC %s is unavailable", UVCG_UDC_NAME);
        return APP_ERR_INIT_FAILED;
    }
    if (!uvcg_udc_available()) {
        return APP_ERR_INIT_FAILED;
    }

    /* 2. Remove our own stale gadget, then build a fresh one. */
    uvcg_stop_internal();

    if (uvcg_mkdir_p(UVCG_GADGET_DIR) != 0) {
        return APP_ERR_INIT_FAILED;
    }
    snprintf(path, sizeof(path), "%s/strings", UVCG_GADGET_DIR);
    if (uvcg_mkdir_p(path) != 0) goto FAIL;
    snprintf(path, sizeof(path), "%s/strings/0x409", UVCG_GADGET_DIR);
    if (uvcg_mkdir_p(path) != 0) goto FAIL;
    /* configfs does not create intermediate directories: create configs/c.1 before its strings dir. */
    snprintf(path, sizeof(path), "%s/configs/c.1", UVCG_GADGET_DIR);
    if (uvcg_mkdir_p(path) != 0) goto FAIL;
    snprintf(path, sizeof(path), "%s/configs/c.1/strings/0x409", UVCG_GADGET_DIR);
    if (uvcg_mkdir_p(path) != 0) goto FAIL;

    if (uvcg_write_str(UVCG_GADGET_DIR "/idVendor", "0x32c9") != 0) goto FAIL;
    if (uvcg_write_str(UVCG_GADGET_DIR "/idProduct", "0x2001") != 0) goto FAIL;
    if (uvcg_write_str(UVCG_GADGET_DIR "/bcdUSB", "0x0300") != 0) goto FAIL;
    if (uvcg_write_str(UVCG_GADGET_DIR "/strings/0x409/serialnumber",
                       "ax650-flexvision") != 0) goto FAIL;
    if (uvcg_write_str(UVCG_GADGET_DIR "/strings/0x409/manufacturer", "Axera") != 0) goto FAIL;
    if (uvcg_write_str(UVCG_GADGET_DIR "/strings/0x409/product", "AX650 FlexVision UVC") != 0) goto FAIL;
    if (uvcg_write_str(UVCG_GADGET_DIR "/configs/c.1/strings/0x409/configuration", "UVC") != 0) goto FAIL;
    if (uvcg_write_u32(UVCG_GADGET_DIR "/configs/c.1/MaxPower", 120) != 0) goto FAIL;

    if (pCfg->bColorEnable && uvcg_build_color(pCfg) != 0) {
        goto FAIL;
    }
    /* Add the IMU CDC ACM function before binding the UDC. */
    if (APP_SUCCESS != com_imu_display_gadget_attach(UVCG_GADGET_DIR)) {
        APP_LOG_WAR("uvcg: acm.usb0 attach failed, IMU CDC unavailable");
    }

    /* 3. Bind the UDC; the video/tty nodes appear right after this write. */
    if (uvcg_write_str(UVCG_GADGET_DIR "/UDC", UVCG_UDC_NAME) != 0) {
        goto FAIL;
    }

    s_bStarted = APP_TRUE;
    APP_LOG("uvcg: gadget ready on %s (color=%d %ux%u codec=%d)",
            UVCG_UDC_NAME, (APP_S32)pCfg->bColorEnable, pCfg->u32Width, pCfg->u32Height,
            pCfg->s32Codec);

    /* Give the kernel a moment to register /dev/videoN before com_uvc_init opens them. */
    usleep(300 * 1000);
    return APP_SUCCESS;

FAIL:
    APP_LOG_ERR("uvcg: gadget build failed, rolling back");
    uvcg_stop_internal();
    return APP_ERR_INIT_FAILED;
}

APP_S32 com_uvcg_stop(APP_VOID)
{
    if (s_bStarted) {
        APP_LOG("uvcg: removing gadget");
        uvcg_stop_internal();
        s_bStarted = APP_FALSE;
    }
    return APP_SUCCESS;
}
