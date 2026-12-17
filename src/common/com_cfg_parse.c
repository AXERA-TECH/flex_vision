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
 * @file    com_cfg_parse.c
 * @brief   L4 common support layer - INI parsing and business configuration loading implementation.
 *
 * This file implements two parts:
 *   1) Generic INI parser: reads the ini line by line and flattens section and key=value records into the in-memory table;
 *      during parsing it uniformly collapses whitespace, strips trailing ';' comments, and strips paired quotes around keys/values.
 *   2) Configuration loading: com_cfg_loadIni() maps ini sections to COM_CFG_INI_S in a fixed order,
 *      gives defaults inline, validates required sections and key fields, and checks the existence of dependent files (.so, tuning bin).
 *
 * Key design: parsing and validation are separated - the generic INI layer makes no business decisions, and business constraints are centralized in each Step;
 * every error branch calls com_cfg_ini_close() before returning APP_ERR_* to ensure the handle is not leaked.
 */

#include "com_cfg_parse.h"
#include "com_imu_inf.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*==============================================================================
 * Internal helper functions
 *============================================================================*/

/**
 * @brief Remove leading and trailing whitespace from a string and collapse consecutive whitespace in the middle into a single space.
 *
 * @param[in,out] pStr String to process; modified in place; returns directly when NULL or an empty string.
 *
 * @note Uses in-place two-pointer compaction (pSrc reads, pDst writes) with no extra allocation, so pStr must be writable.
 */
static APP_VOID com_cfg_trim_string(APP_CHAR *pStr)
{
    APP_CHAR *pSrc = pStr;
    APP_CHAR *pDst = pStr;
    APP_BOOL bInSpace = APP_FALSE;

    if (!pStr || !*pStr) {
        return;
    }

    /* Skip leading whitespace */
    while (*pSrc && isspace((unsigned char)*pSrc)) {
        pSrc++;
    }

    /* Process the body character by character: keep only one of consecutive whitespace characters and avoid writing a space at the start */
    while (*pSrc) {
        if (isspace((unsigned char)*pSrc)) {
            if (!bInSpace && pDst > pStr) {
                *pDst++ = ' ';
                bInSpace = APP_TRUE;
            }
        } else {
            *pDst++ = *pSrc;
            bInSpace = APP_FALSE;
        }
        pSrc++;
    }

    /* Back off and remove trailing whitespace (the earlier collapse may leave a space at the end) */
    while (pDst > pStr && isspace((unsigned char)*(pDst - 1))) {
        pDst--;
    }

    *pDst = '\0';
}

/**
 * @brief Remove paired quotes (single or double) at the beginning and end of a string.
 *
 * @param[in,out] pStr String to process; modified in place; returns directly when NULL.
 *
 * @note Strips only when the leading and trailing quotes pair up; keeps the string unchanged when shorter than 2 or the quotes do not pair (such as "abc').
 *       Uses memmove to overwrite the stripped leading character, avoiding a temporary buffer.
 */
static APP_VOID com_cfg_trim_quote(APP_CHAR *pStr)
{
    size_t nLen;

    if (!pStr) {
        return;
    }

    nLen = strlen(pStr);
    if (nLen >= 2 && ((pStr[0] == '"' && pStr[nLen - 1] == '"') ||
                      (pStr[0] == '\'' && pStr[nLen - 1] == '\''))) {
        pStr[nLen - 1] = '\0';
        memmove(pStr, pStr + 1, nLen - 1);
    }
}

/**
 * @brief Safely copy the source string into the target buffer.
 *
 * @param[out] pDst    Target buffer.
 * @param[in]  nDstLen Target buffer length (bytes).
 * @param[in]  pSrc    Source string; writes an empty string when NULL.
 *
 * @note Implemented with snprintf, ensuring the target is always '\0'-terminated and safely truncatable; pDst and pSrc must not overlap.
 */
APP_VOID com_cfg_strncpy(APP_CHAR *pDst, APP_S32 nDstLen, const APP_CHAR *pSrc)
{
    if (!pDst || nDstLen <= 0) {
        return;
    }

    if (!pSrc) {
        pDst[0] = '\0';
        return;
    }

    snprintf(pDst, (size_t)nDstLen, "%s", pSrc);
}

/**
 * @brief Compare two ASCII characters for equality, folding only A-Z to uppercase.
 *
 * @param[in] cLeft  Left operand.
 * @param[in] cRight Right operand.
 *
 * @return APP_TRUE if equal ignoring ASCII case, otherwise APP_FALSE.
 *
 * @note Handles only ASCII letters; non-ASCII bytes are compared as-is, avoiding locale-dependent tolower().
 */
static APP_BOOL com_cfg_char_equal_ignore_case(APP_CHAR cLeft, APP_CHAR cRight)
{
    if (cLeft >= 'A' && cLeft <= 'Z') {
        cLeft = (APP_CHAR)(cLeft - 'A' + 'a');
    }
    if (cRight >= 'A' && cRight <= 'Z') {
        cRight = (APP_CHAR)(cRight - 'A' + 'a');
    }

    return (cLeft == cRight) ? APP_TRUE : APP_FALSE;
}

/**
 * @brief Determine whether a string contains the specified substring, ignoring ASCII case only.
 *
 * @param[in] pStr Source string.
 * @param[in] pSub Substring to match.
 *
 * @return APP_TRUE if contained; APP_FALSE if not contained, either input is NULL, or the substring is empty.
 *
 * @note Naive double-loop matching with O(n*m) complexity; used for fuzzy matching of configuration item names, where strings are short and KMP is unnecessary.
 */
APP_BOOL com_cfg_str_contains_ignore_case(const APP_CHAR *pStr, const APP_CHAR *pSub)
{
    APP_U32 i = 0;
    APP_U32 j = 0;
    APP_U32 nStrLen = 0;
    APP_U32 nSubLen = 0;

    if (!pStr || !pSub) {
        return APP_FALSE;
    }

    nStrLen = (APP_U32)strlen(pStr);
    nSubLen = (APP_U32)strlen(pSub);
    if (0 == nSubLen || nStrLen < nSubLen) {
        return APP_FALSE;
    }

    for (i = 0; i <= nStrLen - nSubLen; i++) {
        for (j = 0; j < nSubLen; j++) {
            if (!com_cfg_char_equal_ignore_case(pStr[i + j], pSub[j])) {
                break;
            }
        }
        if (j == nSubLen) {
            return APP_TRUE;
        }
    }

    return APP_FALSE;
}

/**
 * @brief Build a full path from a directory and a file name.
 *
 * @param[out] pOut    Output path buffer.
 * @param[in]  nOutLen Output buffer length.
 * @param[in]  pDir    Directory path, may be NULL or an empty string.
 * @param[in]  pName   File name, may be NULL or an empty string.
 *
 * @note Uses pName directly when it is an absolute path or pDir is empty; joins correctly whether or not pDir ends with '/'.
 */
static APP_VOID com_cfg_build_path(APP_CHAR *pOut, APP_S32 nOutLen, const APP_CHAR *pDir, const APP_CHAR *pName)
{
    size_t nDirLen;

    if (!pOut || nOutLen <= 0) {
        return;
    }

    if (!pName || !pName[0]) {
        pOut[0] = '\0';
        return;
    }

    /* For an absolute path or when no directory is provided, the file name itself is the full path */
    if (pName[0] == '/' || !pDir || !pDir[0]) {
        snprintf(pOut, (size_t)nOutLen, "%s", pName);
        return;
    }

    nDirLen = strlen(pDir);
    if (pDir[nDirLen - 1] == '/') {
        snprintf(pOut, (size_t)nOutLen, "%s%s", pDir, pName);
    } else {
        snprintf(pOut, (size_t)nOutLen, "%s/%s", pDir, pName);
    }
}

/**
 * @brief Parse one line of the INI file, distinguishing section lines from key=value lines.
 *
 * @param[in]  pLine    Input line (may contain a newline; the function copies it to a local buffer before processing).
 * @param[out] pSection Parsed section name, valid only when 1 is returned.
 * @param[out] pKey     Parsed key name, valid only when 0 is returned.
 * @param[out] pValue   Parsed key value, valid only when 0 is returned.
 *
 * @return 1 for a section line; APP_SUCCESS for a key=value line;
 *         APP_ERR_INVALID_PARAM for an empty line, a ';'/'#' comment line, or an invalid format.
 *
 * @note Operates on a local copy without modifying the caller buffer; strips the trailing ';' comment first, then classifies by the first character.
 */
static APP_S32 com_cfg_ini_parse_line(const APP_CHAR *pLine, APP_CHAR *pSection, APP_CHAR *pKey, APP_CHAR *pValue)
{
    APP_CHAR szLine[COM_INI_MAX_LINE_LEN];
    APP_CHAR *pComment;
    APP_CHAR *pEnd;
    APP_CHAR *pEq;

    if (!pLine || !pLine[0]) {
            return APP_ERR_INVALID_PARAM;
    }

    snprintf(szLine, sizeof(szLine), "%s", pLine);
    com_cfg_trim_string(szLine);
    if (!szLine[0] || szLine[0] == ';' || szLine[0] == '#') {
            return APP_ERR_INVALID_PARAM;
    }

    /* Strip the trailing ';' comment; '#' is supported only as a whole-line comment and is not handled here */
    pComment = strchr(szLine, ';');
    if (pComment) {
        *pComment = '\0';
    }
    com_cfg_trim_string(szLine);

    /* A line starting with '[' is a section line, taken up to ']'; a missing ']' makes the line invalid */
    if (szLine[0] == '[') {
        pEnd = strchr(szLine, ']');
        if (!pEnd) {
                return APP_ERR_INVALID_PARAM;
        }

        *pEnd = '\0';
        com_cfg_strncpy(pSection, COM_INI_SECTION_LEN, szLine + 1);
        com_cfg_trim_string(pSection);
        return 1;
    }

    /* Everything else is parsed as key=value; a missing '=' makes the line invalid */
    pEq = strchr(szLine, '=');
    if (!pEq) {
            return APP_ERR_INVALID_PARAM;
    }

    *pEq = '\0';
    com_cfg_strncpy(pKey, COM_INI_KEY_LEN, szLine);
    com_cfg_strncpy(pValue, COM_INI_VALUE_LEN, pEq + 1);
    com_cfg_trim_string(pKey);
    com_cfg_trim_string(pValue);
    com_cfg_trim_quote(pValue);

    return APP_SUCCESS;
}
/*==============================================================================
 * Camera default configuration - deprecated; the new COM_CFG_SENSOR_SINGLE_S is fully driven by the ini
 *============================================================================*/

/*==============================================================================
 * INI file operation implementation
 *============================================================================*/

/**
 * @brief Open and parse the whole INI file in one go.
 *
 * @param[in] pFileName INI file path.
 *
 * @return A heap-allocated handle on success; NULL when the argument is NULL, malloc fails, or fopen fails.
 *
 * @note The return value must be released by com_cfg_ini_close(). Invalid lines (empty/comment/malformed) are skipped directly
 *       and are not treated as errors; when the entry count exceeds the items[] capacity, a log is recorded and parsing stops, while already parsed parts remain valid.
 */
COM_INI_HANDLE_S *com_cfg_ini_open(const APP_CHAR *pFileName)
{
    COM_INI_HANDLE_S *pHandle = NULL;
    APP_CHAR szLine[COM_INI_MAX_LINE_LEN];
    APP_CHAR szCurSection[COM_INI_SECTION_LEN] = {0};

    if (!pFileName) {
        return NULL;
    }

    pHandle = (COM_INI_HANDLE_S *)malloc(sizeof(COM_INI_HANDLE_S));
    if (!pHandle) {
        APP_LOG_ERR("malloc COM_INI_HANDLE_S failed");
        return NULL;
    }

    memset(pHandle, 0, sizeof(*pHandle));
    com_cfg_strncpy(pHandle->filename, sizeof(pHandle->filename), pFileName);

    pHandle->fp = fopen(pFileName, "r");
    if (!pHandle->fp) {
        APP_LOG_ERR("open ini file[%s] failed", pFileName);
        free(pHandle);
        return NULL;
    }

    /* Parse line by line: a section line updates the current section, and key-value lines are written into the flat table together with the current section */
    while (fgets(szLine, sizeof(szLine), pHandle->fp)) {
        APP_CHAR szSection[COM_INI_SECTION_LEN] = {0};
        APP_CHAR szKey[COM_INI_KEY_LEN] = {0};
        APP_CHAR szValue[COM_INI_VALUE_LEN] = {0};
        APP_S32 ret = com_cfg_ini_parse_line(szLine, szSection, szKey, szValue);

        if (ret == 1) {
            /* Section line: update the current section context; later key-value lines belong to this section */
            com_cfg_strncpy(szCurSection, sizeof(szCurSection), szSection);
        } else if (ret == 0) {
            /* Key-value line: append after the capacity check; itemCount also serves as the write index */
            COM_INI_ITEM_S *pItem = NULL;

            if (pHandle->itemCount >= COM_INI_MAX_SECTION_NUM * COM_INI_MAX_KEY_NUM) {
                APP_LOG_ERR("ini item count exceeds max %u", COM_INI_MAX_SECTION_NUM * COM_INI_MAX_KEY_NUM);
                break;
            }

            pItem = &pHandle->items[pHandle->itemCount++];
            com_cfg_strncpy(pItem->section, sizeof(pItem->section), szCurSection);
            com_cfg_strncpy(pItem->key, sizeof(pItem->key), szKey);
            com_cfg_strncpy(pItem->value, sizeof(pItem->value), szValue);
        }
    }

    return pHandle;
}

/**
 * @brief Close the INI file and release the handle.
 *
 * @param[in] pHandle INI file handle, may be NULL (returns directly in that case).
 *
 * @note Performs fclose then free; the handle must not be used after the call.
 */
APP_VOID com_cfg_ini_close(COM_INI_HANDLE_S *pHandle)
{
    if (!pHandle) {
        return;
    }

    if (pHandle->fp) {
        fclose(pHandle->fp);
        pHandle->fp = NULL;
    }

    free(pHandle);
}

/**
 * @brief Get a string value from the INI.
 *
 * @param[in]  pHandle     INI file handle.
 * @param[in]  pSection    Section name, may be NULL (meaning keys before any section).
 * @param[in]  pKey        Key name.
 * @param[in]  pDefaultVal Default value written when not found, may be NULL (treated as an empty string).
 * @param[out] pOut        Output buffer, always '\0'-terminated.
 * @param[in]  nOutLen     Output buffer length.
 *
 * @return APP_SUCCESS when found; APP_ERR_INVALID_PARAM when not found, but pOut has been filled with the default value;
 *         invalid arguments are returned directly as APP_ERR_POINTER_INVALID by SAMPLE_CHECK.
 *
 * @note A miss is not treated as a fatal error; the caller must distinguish 'returned non-zero' from 'got the default value'.
 */
APP_S32 com_cfg_ini_getStr(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey,
                          const APP_CHAR *pDefaultVal, APP_CHAR *pOut, APP_S32 nOutLen)
{
    const APP_CHAR *pSectionName = pSection ? pSection : "";
    APP_S32 i;

    SAMPLE_CHECK((!pHandle || !pKey || !pOut || nOutLen <= 0), APP_ERR_POINTER_INVALID);

    /* Linearly traverse the flat table and match both section and key (section names are case-sensitive) */
    for (i = 0; i < pHandle->itemCount; i++) {
        COM_INI_ITEM_S *pItem = &pHandle->items[i];

        if (strcmp(pItem->section, pSectionName) == 0 && strcmp(pItem->key, pKey) == 0) {
            com_cfg_strncpy(pOut, nOutLen, pItem->value);
            return APP_SUCCESS;
        }
    }

    /* Even on a miss, ensure pOut has deterministic content to reduce null pointer risk for callers */
    com_cfg_strncpy(pOut, nOutLen, pDefaultVal ? pDefaultVal : "");
    return APP_ERR_INVALID_PARAM;
}

/**
 * @brief Get an integer from the INI (supports the 0x hexadecimal prefix).
 *
 * @param[in] pHandle     INI file handle.
 * @param[in] pSection    Section name, may be NULL.
 * @param[in] pKey        Key name.
 * @param[in] nDefaultVal Default value when not found.
 *
 * @return The parsed integer; returns nDefaultVal when the key does not exist.
 *
 * @note Implemented on top of getStr: strtol is called only on a hit (returns APP_SUCCESS), so the default value never participates in parsing.
 *       When the value itself is not a number, strtol returns 0; no error is reported here, and the caller judges by the value range.
 */
APP_S32 com_cfg_ini_getInt(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey, APP_S32 nDefaultVal)
{
    APP_CHAR szValue[COM_INI_VALUE_LEN] = {0};

    if (com_cfg_ini_getStr(pHandle, pSection, pKey, NULL, szValue, sizeof(szValue)) == 0) {
        return (APP_S32)strtol(szValue, NULL, 0);
    }

    return nDefaultVal;
}

/**
 * @brief Get a floating-point value from the INI.
 *
 * @param[in] pHandle     INI file handle.
 * @param[in] pSection    Section name, may be NULL.
 * @param[in] pKey        Key name.
 * @param[in] dDefaultVal Default value when not found.
 *
 * @return The parsed double; returns dDefaultVal when the key does not exist.
 *
 * @note Implemented on top of getStr and parsed with atof, without strict format validation.
 */
double com_cfg_ini_getDouble(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey, double dDefaultVal)
{
    APP_CHAR szValue[COM_INI_VALUE_LEN] = {0};

    if (com_cfg_ini_getStr(pHandle, pSection, pKey, NULL, szValue, sizeof(szValue)) == 0) {
        return atof(szValue);
    }

    return dDefaultVal;
}

/**
 * @brief Determine whether the specified section exists in the INI.
 *
 * @param[in] pHandle  INI file handle.
 * @param[in] pSection Section name.
 *
 * @return APP_TRUE if it exists, otherwise APP_FALSE (including NULL inputs).
 *
 * @note The section is considered present as soon as any key-value entry is parsed under it; an empty section (only a [section] line) is not recorded.
 */
APP_BOOL com_cfg_ini_hasSection(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection)
{
    APP_S32 i;

    if (!pHandle || !pSection) {
        return APP_FALSE;
    }

    for (i = 0; i < pHandle->itemCount; i++) {
        if (strcmp(pHandle->items[i].section, pSection) == 0) {
            return APP_TRUE;
        }
    }

    return APP_FALSE;
}

/**
 * @brief Determine whether a key exists under the specified section in the INI.
 *
 * @param[in] pHandle  INI file handle.
 * @param[in] pSection Section name, may be NULL (meaning keys before any section).
 * @param[in] pKey     Key name.
 *
 * @return APP_TRUE if it exists, otherwise APP_FALSE (including NULL inputs).
 *
 * @note Both section and key are compared as-is and are case-sensitive; for duplicate keys the first occurrence wins (getStr returns only the first).
 */
APP_BOOL com_cfg_ini_hasKey(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey)
{
    const APP_CHAR *pSectionName = pSection ? pSection : "";
    APP_S32 i;

    if (!pHandle || !pKey) {
        return APP_FALSE;
    }

    for (i = 0; i < pHandle->itemCount; i++) {
        COM_INI_ITEM_S *pItem = &pHandle->items[i];

        if (strcmp(pItem->section, pSectionName) == 0 && strcmp(pItem->key, pKey) == 0) {
            return APP_TRUE;
        }
    }

    return APP_FALSE;
}

/*==============================================================================
 * Configuration loading implementation
 *============================================================================*/

/**
 * @brief Parse the [IMU] section of the ini.
 *
 * @param[in]  pIni         ini handle
 * @param[out] pstComCfgIni configuration structure
 *
 * @return APP_SUCCESS / APP_ERR_INVALID_PARAM
 *
 * @note  The [IMU] section is optional: when missing, enable=0 and IMU is not captured.
 */
static APP_S32 com_cfg_parse_imu_section(COM_INI_HANDLE_S *pIni, COM_CFG_INI_S *pstComCfgIni)
{
    APP_CHAR szMode[COM_INI_SECTION_LEN] = {0};

    /* Clear first to ensure default fields have deterministic values */
    memset(&pstComCfgIni->stImu, 0, sizeof(pstComCfgIni->stImu));

    if (!com_cfg_ini_hasSection(pIni, "IMU")) {
        pstComCfgIni->stImu.bEnable = APP_FALSE;
        APP_LOG("[IMU] section not found, IMU acquisition disabled");
        return APP_SUCCESS;
    }

    pstComCfgIni->stImu.bEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, "IMU", "enable", 0);
    pstComCfgIni->stImu.s32Type = com_cfg_ini_getInt(pIni, "IMU", "chip_type", 0);
    /* mode: 0=chip default, 1=interrupt mode, 2=FIFO mode; compatible with the old string form */
    com_cfg_ini_getStr(pIni, "IMU", "mode", "0", szMode, sizeof(szMode));
    if (0 == strcmp(szMode, "1") || 0 == strcmp(szMode, "bmi-irq") || 0 == strcmp(szMode, "irq")) {
        pstComCfgIni->stImu.s32Mode = (APP_S32)COM_IMU_MODE_IRQ;
    } else if (0 == strcmp(szMode, "2") || 0 == strcmp(szMode, "bmi-fifo") || 0 == strcmp(szMode, "fifo")) {
        pstComCfgIni->stImu.s32Mode = (APP_S32)COM_IMU_MODE_FIFO;
    } else if (0 == strcmp(szMode, "0") || 0 == strcmp(szMode, "default") || 0 == strcmp(szMode, "normal")) {
        pstComCfgIni->stImu.s32Mode = (APP_S32)COM_IMU_MODE_DEFAULT;
    } else {
        APP_LOG_ERR("[IMU] invalid mode=%s, expect 0(default)|1(irq)|2(fifo)", szMode);
        return APP_ERR_INVALID_PARAM;
    }
    com_cfg_ini_getStr(pIni, "IMU", "dev_path", "",
                       pstComCfgIni->stImu.szDevPath, sizeof(pstComCfgIni->stImu.szDevPath));
    pstComCfgIni->stImu.s32AccOdr = com_cfg_ini_getInt(pIni, "IMU", "acc_odr", -1);
    pstComCfgIni->stImu.s32GyrOdr = com_cfg_ini_getInt(pIni, "IMU", "gyr_odr", -1);
    pstComCfgIni->stImu.u32TsTickHz =
        (APP_U32)com_cfg_ini_getInt(pIni, "IMU", "ts_tick_hz", COM_IMU_DEFAULT_TICK_HZ);

    /* Chip type: 1=SCS3302, 2=BMI088, 3=ICM45686;
     * when enable=0 no validation is done (an unused [IMU] section may keep 0). */
    if (pstComCfgIni->stImu.bEnable &&
        (pstComCfgIni->stImu.s32Type <= COM_IMU_TYPE_NONE ||
         pstComCfgIni->stImu.s32Type >= COM_IMU_TYPE_BUTT)) {
        APP_LOG_ERR("[IMU] invalid chip_type=%d, expect 1=SCS3302 2=BMI088 3=ICM45686",
                    pstComCfgIni->stImu.s32Type);
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("[IMU] enable=%d chip=%s mode=%d dev=%s odr_acc=%d odr_gyr=%d tick_hz=%u",
            pstComCfgIni->stImu.bEnable,
            com_imu_inf_type_str((COM_IMU_TYPE_E)pstComCfgIni->stImu.s32Type),
            pstComCfgIni->stImu.s32Mode,
            pstComCfgIni->stImu.szDevPath[0] ? pstComCfgIni->stImu.szDevPath : "(default)",
            pstComCfgIni->stImu.s32AccOdr, pstComCfgIni->stImu.s32GyrOdr,
            pstComCfgIni->stImu.u32TsTickHz);

    return APP_SUCCESS;
}

/**
 * @brief Parse the optional [StereoDepth] section.
 *
 * @param[in]  pIni         INI handle.
 * @param[out] pstComCfgIni Configuration context.
 *
 * @return APP_SUCCESS; returns APP_ERR_INVALID_PARAM when enable=1 but a key field is invalid.
 *
 * @note This section is optional: when missing, bEnable stays 0 (stereo depth disabled). The model/mesh paths default to
 *       the multi_cam_uvc deployment directory, so existing board resources can be used without changing the ini.
 */
/**
 * @brief Parse the optional [wireless_sync] section (cross-board TSF session).
 *
 * The value meanings follow the AX TSF SDK. When the section is missing the session stays
 * disabled, so old ini files keep their previous behaviour (no TSF thread, local LPWM path).
 */
static APP_S32 com_cfg_parse_wireless_sync_section(COM_INI_HANDLE_S *pIni, COM_CFG_INI_S *pstComCfgIni)
{
    COM_CFG_WIRELESS_SYNC_S *p = &pstComCfgIni->stWirelessSync;

    memset(p, 0, sizeof(*p));
    p->bEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, "wireless_sync", "enable", 0);
    (void)com_cfg_ini_getStr(pIni, "wireless_sync", "ref", "ptp", p->szRef, sizeof(p->szRef));
    (void)com_cfg_ini_getStr(pIni, "wireless_sync", "role", "standalone", p->szRole, sizeof(p->szRole));
    (void)com_cfg_ini_getStr(pIni, "wireless_sync", "phc", "/dev/ptp0", p->szPhc, sizeof(p->szPhc));
    (void)com_cfg_ini_getStr(pIni, "wireless_sync", "uart", "/dev/ttyS3", p->szUart, sizeof(p->szUart));
    p->u32Baud = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "baud", 921600);
    p->u32LockChn = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "lock_chn", 0);
    (void)com_cfg_ini_getStr(pIni, "wireless_sync", "peer", "", p->szPeer, sizeof(p->szPeer));
    p->u32ListenPort = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "listen_port", 47654);
    p->u32PpsPeriodUs = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "pps_period_us", 0);
    p->u32Fps = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "fps", 30);
    p->u32WidthUs = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "width_us", 1000);
    p->u32Cpu = (APP_U32)com_cfg_ini_getInt(pIni, "wireless_sync", "cpu", 2);
    p->s32RtPrio = com_cfg_ini_getInt(pIni, "wireless_sync", "rt_priority", 90);
    p->bAutoStart = (APP_BOOL)com_cfg_ini_getInt(pIni, "wireless_sync", "auto_start", 1);
    (void)com_cfg_ini_getStr(pIni, "wireless_sync", "pulse_dev", "/dev/ax_frame_pulse",
                             p->szPulseDev, sizeof(p->szPulseDev));

    if (p->bEnable) {
        APP_LOG("[wireless_sync]: enable=1 ref=%s role=%s fps=%u width_us=%u pulse=%s",
                p->szRef, p->szRole, p->u32Fps, p->u32WidthUs, p->szPulseDev);
    } else {
        APP_LOG("[wireless_sync]: disabled (no TSF session; local trigger profiles keep working)");
    }
    return APP_SUCCESS;
}

static APP_S32 com_cfg_parse_stereo_section(COM_INI_HANDLE_S *pIni, COM_CFG_INI_S *pstComCfgIni)
{
    COM_CFG_STEREO_S *pStereo = &pstComCfgIni->stStereo;

    memset(pStereo, 0, sizeof(*pStereo));

    if (!com_cfg_ini_hasSection(pIni, "StereoDepth")) {
        pStereo->bEnable = APP_FALSE;
        APP_LOG("[StereoDepth] section not found, stereo depth disabled");
        return APP_SUCCESS;
    }

    pStereo->bEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, "StereoDepth", "enable", 0);
    pStereo->s32LeftSensor  = com_cfg_ini_getInt(pIni, "StereoDepth", "stereo_left", -1);
    pStereo->s32RightSensor = com_cfg_ini_getInt(pIni, "StereoDepth", "stereo_right", -1);
    com_cfg_ini_getStr(pIni, "StereoDepth", "model_path",
                       "/opt/bin/sample_multi_cam_uvc/models/axstereo_pro.axmodel",
                       pStereo->szModelPath, sizeof(pStereo->szModelPath));
    com_cfg_ini_getStr(pIni, "StereoDepth", "left_mesh", "/opt/data/npu_disp/mesh_left.txt",
                       pStereo->szLeftMesh, sizeof(pStereo->szLeftMesh));
    com_cfg_ini_getStr(pIni, "StereoDepth", "right_mesh", "/opt/data/npu_disp/mesh_right.txt",
                       pStereo->szRightMesh, sizeof(pStereo->szRightMesh));
    pStereo->u32CalibWidth  = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "calib_width", 1280);
    pStereo->u32CalibHeight = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "calib_height", 720);
    pStereo->u32OutWidth    = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "out_width", 640);
    pStereo->u32OutHeight   = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "out_height", 384);
    pStereo->u32Fps         = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "fps", 10);
    pStereo->u32PtsTolMs    = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "pts_tol_ms", 5);
    pStereo->bEnableGdc     = (APP_BOOL)com_cfg_ini_getInt(pIni, "StereoDepth", "enable_gdc", 1);
    pStereo->bDisplay       = (APP_BOOL)com_cfg_ini_getInt(pIni, "StereoDepth", "display", 0);
    pStereo->u32PtsSyncEnable = (APP_U32)com_cfg_ini_getInt(pIni, "StereoDepth", "pts_sync_enable", 1);
    /* Depth output backend: 1 = UVC YUY2 RVL carrier (historical behavior), 0 = pseudo-color
     * visualization encoded on its own VENC channel and published over RTSP. */
    pStereo->eStreamOutMode = com_cfg_ini_getInt(pIni, "StereoDepth", "stream_out_mode",
                                                 COM_CFG_STREAM_OUT_UVC);
    if (COM_CFG_STREAM_OUT_RTSP != pStereo->eStreamOutMode &&
        COM_CFG_STREAM_OUT_UVC  != pStereo->eStreamOutMode) {
        APP_LOG_ERR("[StereoDepth] invalid stream_out_mode=%d, expect 0(rtsp) or 1(uvc)",
                    pStereo->eStreamOutMode);
        return APP_ERR_INVALID_PARAM;
    }

    /* Perform completeness validation only when enabled; fields may be left empty when disabled */
    if (pStereo->bEnable) {
        /* The model path, output size, and frame rate are required for inference; missing any of them prevents the depth thread from starting */
        if (!pStereo->szModelPath[0] || !pStereo->u32OutWidth || !pStereo->u32OutHeight ||
            !pStereo->u32Fps) {
            APP_LOG_ERR("[StereoDepth] invalid config: model=%s out=%ux%u fps=%u",
                        pStereo->szModelPath, pStereo->u32OutWidth, pStereo->u32OutHeight,
                        pStereo->u32Fps);
            return APP_ERR_INVALID_PARAM;
        }
        /* The left and right eyes must be two different valid sensor indices, otherwise disparity pairing is impossible */
        if (pStereo->s32LeftSensor < 0 || pStereo->s32RightSensor < 0 ||
            pStereo->s32LeftSensor == pStereo->s32RightSensor) {
            APP_LOG_ERR("[StereoDepth] stereo_left/stereo_right must be two distinct sensor indexes (got %d/%d)",
                        pStereo->s32LeftSensor, pStereo->s32RightSensor);
            return APP_ERR_INVALID_PARAM;
        }
        APP_LOG("[StereoDepth] enable=1 L=sensor%d R=sensor%d model=%s gdc=%d display=%d calib=%ux%u out=%ux%u fps=%u tol=%ums",
                pStereo->s32LeftSensor, pStereo->s32RightSensor, pStereo->szModelPath,
                pStereo->bEnableGdc, pStereo->bDisplay, pStereo->u32CalibWidth,
                pStereo->u32CalibHeight, pStereo->u32OutWidth, pStereo->u32OutHeight,
                pStereo->u32Fps, pStereo->u32PtsTolMs);
        APP_LOG("[StereoDepth] pts_sync_enable=%u (%s)",
                pStereo->u32PtsSyncEnable,
                pStereo->u32PtsSyncEnable ? "each tap matched by PTS to the stereo tile"
                                          : "newest tap frames, no PTS match");
    }

    return APP_SUCCESS;
}

/**
 * @brief Determine whether a camera is designated as a stereo camera by [StereoDepth].
 *
 * @param[in] pstComCfgIni INI configuration context.
 * @param[in] u32CamIdx    Camera index (sensor number).
 *
 * @return APP_TRUE if the camera is one of the stereo eyes; APP_FALSE otherwise.
 *
 * @note Pure parse-result check that touches no media resources; always returns APP_FALSE when stereo is disabled.
 */
APP_BOOL com_cfg_is_stereo_cam(const COM_CFG_INI_S *pstComCfgIni, APP_U32 u32CamIdx)
{
    const COM_CFG_STEREO_S *pStereo = NULL;

    if (!pstComCfgIni) {
        return APP_FALSE;
    }
    pStereo = &pstComCfgIni->stStereo;
    if (!pStereo->bEnable) {
        return APP_FALSE;
    }
    return ((APP_S32)u32CamIdx == pStereo->s32LeftSensor ||
            (APP_S32)u32CamIdx == pStereo->s32RightSensor) ? APP_TRUE : APP_FALSE;
}

APP_U32 com_cfg_query_gride_src(const COM_CFG_INI_S *pstComCfgIni)
{
    APP_S32 n;

    if (!pstComCfgIni) {
        return 0;
    }
    n = pstComCfgIni->stGrid.s32GridSource;
    if (n < 0) {
        return pstComCfgIni->u8CamCnt;
    }
    if (0 == n) {
        return 0;
    }
    return ((APP_U32)n > pstComCfgIni->u8CamCnt) ? pstComCfgIni->u8CamCnt : (APP_U32)n;
}

APP_VOID com_cfg_query_gride_src_size(const COM_CFG_INI_S *pstComCfgIni,
                                     APP_U32 *pU32W, APP_U32 *pU32H)
{
    APP_U32 c;

    if (!pstComCfgIni || !pU32W || !pU32H) {
        if (pU32W) {
            *pU32W = 0;
        }
        if (pU32H) {
            *pU32H = 0;
        }
        return;
    }

    for (c = 0; c < pstComCfgIni->u8CamCnt; c++) {
        if (!com_cfg_is_stereo_cam(pstComCfgIni, c)) {
            *pU32W = pstComCfgIni->stCamera[c].u32Width;
            *pU32H = pstComCfgIni->stCamera[c].u32Height;
            return;
        }
    }

    *pU32W = pstComCfgIni->stStereo.u32CalibWidth
                 ? pstComCfgIni->stStereo.u32CalibWidth
                 : pstComCfgIni->stCamera[0].u32Width;
    *pU32H = pstComCfgIni->stStereo.u32CalibHeight
                 ? pstComCfgIni->stStereo.u32CalibHeight
                 : pstComCfgIni->stCamera[0].u32Height;
}
/*==============================================================================
 * Data-driven [pathN]/[uvcN]/[stitchN] parsing
 *============================================================================*/

static APP_S32 com_cfg_str_to_func(const APP_CHAR *pStr, COM_CFG_PATH_FUNC_E *pFunc)
{
    if (!pStr || !pFunc) {
        return APP_ERR_POINTER_INVALID;
    }
    if (0 == strcmp(pStr, "venc") || 0 == strcmp(pStr, "jpeg")) {
        *pFunc = COM_CFG_PATH_FUNC_VENC;
    } else if (0 == strcmp(pStr, "skel")) {
        *pFunc = COM_CFG_PATH_FUNC_SKEL;
    } else if (0 == strcmp(pStr, "ives")) {
        *pFunc = COM_CFG_PATH_FUNC_IVES;
    } else if (0 == strcmp(pStr, "user")) {
        *pFunc = COM_CFG_PATH_FUNC_USER;
    } else if (0 == strcmp(pStr, "stitch")) {
        *pFunc = COM_CFG_PATH_FUNC_STITCH_SRC;
    } else {
        return APP_ERR_INVALID_PARAM;
    }
    return APP_SUCCESS;
}

static APP_S32 com_cfg_str_to_scltype(const APP_CHAR *pStr, APP_S32 *pSclType)
{
    if (!pStr || !pSclType) {
        return APP_ERR_POINTER_INVALID;
    }
    if (0 == strcmp(pStr, "bilinear")) {
        *pSclType = 1;
    } else if (0 == strcmp(pStr, "phase") || 0 == strcmp(pStr, "polyphase")) {
        *pSclType = 2;
    } else {
        return APP_ERR_INVALID_PARAM;
    }
    return APP_SUCCESS;
}

static APP_S32 com_cfg_str_to_codec(const APP_CHAR *pStr, APP_S32 *pCodec)
{
    if (!pStr || !pCodec) {
        return APP_ERR_POINTER_INVALID;
    }
    if (0 == strcmp(pStr, "h264")) {
        *pCodec = 0;
    } else if (0 == strcmp(pStr, "h265")) {
        *pCodec = 1;
    } else if (0 == strcmp(pStr, "jpeg") || 0 == strcmp(pStr, "mjpeg")) {
        *pCodec = 2;
    } else {
        return APP_ERR_INVALID_PARAM;
    }
    return APP_SUCCESS;
}

/* Parse a comma separated u32 list, e.g. "1920,1080,30". */
static APP_S32 com_cfg_parse_u32_list(const APP_CHAR *pStr, APP_U32 *pOut, APP_U32 u32Max, APP_U32 *pCnt)
{
    APP_CHAR *pCur = NULL;
    APP_CHAR *pEnd = NULL;
    APP_U32 u32Cnt = 0;

    if (!pStr || !pOut || !pCnt) {
        return APP_ERR_POINTER_INVALID;
    }

    pCur = (APP_CHAR *)pStr;
    while (*pCur && u32Cnt < u32Max) {
        pOut[u32Cnt++] = (APP_U32)strtoul(pCur, &pEnd, 0);
        if (pEnd == pCur) {
            break;
        }
        pCur = pEnd;
        while (*pCur == ' ' || *pCur == '\t') {
            pCur++;
        }
        if (*pCur != ',') {
            break;
        }
        pCur++;
    }
    *pCnt = u32Cnt;
    return (u32Cnt > 0) ? APP_SUCCESS : APP_ERR_INVALID_PARAM;
}

/**
 * @brief Parse the data-driven pipeline descriptors ([pathN] / [uvcN] / [stitchN]).
 *
 * When no [pathN] section exists, u32PathCnt stays 0 and the upper media_front_ppl layer keeps
 * the legacy role-driven pipeline; the data-driven path only takes effect when at least one
 * [pathN] is present. [uvcN]/[stitchN] consumers are parsed regardless and validated by
 * com_cfg_paths_finalize() against the declared VENC paths.
 */
static APP_S32 com_cfg_paths_parse(COM_INI_HANDLE_S *pIni, COM_CFG_INI_S *pstComCfgIni)
{
    APP_BOOL bAny = APP_FALSE;
    APP_U32 u32Idx;
    /* Occupancy class of every VENC channel: 0 = free, 1 = H.26x, 2 = JPEG.
     * The encoder groups channels in pairs (pair = chn/2) and one pair cannot mix
     * JPEG with H.26x, so the auto assignment has to look one channel ahead. */
    APP_U8  au8VencClass[APP_VENC_CHN_NUM] = {0};

    for (u32Idx = 0; u32Idx < APP_MAX_PATH_NUM; u32Idx++) {
        APP_CHAR szSection[16] = {0};
        COM_CFG_PATH_S *p = &pstComCfgIni->stPath[u32Idx];
        APP_CHAR szFunc[32] = {0};
        APP_CHAR szCodec[16] = {0};
        APP_S32 s32Sensor = 0;

        snprintf(szSection, sizeof(szSection), "path%u", u32Idx);
        if (!com_cfg_ini_hasSection(pIni, szSection)) {
            continue;
        }
        bAny = APP_TRUE;

        memset(p, 0, sizeof(*p));
        p->bEnable = com_cfg_ini_getInt(pIni, szSection, "enable", 1);
        if (!p->bEnable) {
            continue;
        }

        s32Sensor = com_cfg_ini_getInt(pIni, szSection, "sensor", 0);
        p->s32Sensor = s32Sensor;
        p->s32IvpsGrp = com_cfg_ini_getInt(pIni, szSection, "ivpsGrp", s32Sensor);
        p->s32IvpsChn = com_cfg_ini_getInt(pIni, szSection, "ivpsChn", (APP_S32)u32Idx);

        com_cfg_ini_getStr(pIni, szSection, "func", "venc", szFunc, sizeof(szFunc));
        if (APP_SUCCESS != com_cfg_str_to_func(szFunc, &p->eFunc)) {
            APP_LOG_ERR("[%s] invalid func=%s", szSection, szFunc);
            return APP_ERR_INVALID_PARAM;
        }

        com_cfg_ini_getStr(pIni, szSection, "codec", (0 == p->s32IvpsChn) ? "h265" : "h264",
                           szCodec, sizeof(szCodec));
        if (APP_SUCCESS != com_cfg_str_to_codec(szCodec, &p->nCodec)) {
            APP_LOG_ERR("[%s] invalid codec=%s", szSection, szCodec);
            return APP_ERR_INVALID_PARAM;
        }
        if (0 == strcmp(szFunc, "jpeg")) {
            p->nCodec = 2;
        }

        {
            const APP_U32 u32SensorW = (s32Sensor >= 0 && s32Sensor < APP_MAX_CAMERA_NUM)
                                      ? pstComCfgIni->stCamera[s32Sensor].u32Width : 0;
            const APP_U32 u32SensorH = (s32Sensor >= 0 && s32Sensor < APP_MAX_CAMERA_NUM)
                                      ? pstComCfgIni->stCamera[s32Sensor].u32Height : 0;
            /* The frame rate comes from the ini only: the per-path fps key, else the
             * [sensor_top] sync_fps trigger rate. No synthetic rate is assumed, because a
             * silently different rate produces the wrong encoder cadence and GOP. */
            const APP_U32 u32DefFps = pstComCfgIni->u32SyncFps;
            APP_U32 u32DefW = 1280, u32DefH = 720;

            if (COM_CFG_PATH_FUNC_VENC == p->eFunc) {
                u32DefW = u32SensorW; u32DefH = u32SensorH;
            } else if (COM_CFG_PATH_FUNC_IVES == p->eFunc) {
                u32DefW = 256; u32DefH = 128;
            }

            p->u32Width  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "width", (APP_S32)u32DefW);
            p->u32Height = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "height", (APP_S32)u32DefH);
            p->u32Fps    = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "fps", (APP_S32)u32DefFps);
            /* JPEG snapshot channels keep their documented 1 fps default when the section
             * does not state a rate; an explicit fps=0 is still rejected below. */
            if (2 == p->nCodec && !com_cfg_ini_hasKey(pIni, szSection, "fps")) {
                p->u32Fps = 1;
            }
            if (0 == p->u32Fps) {
                APP_LOG_ERR("[%s] no frame rate: set fps= in this section or sync_fps in [sensor_top]",
                            szSection);
                return APP_ERR_INVALID_PARAM;
            }
        }

        p->bLink     = com_cfg_ini_getInt(pIni, szSection, "link",
                                          (COM_CFG_PATH_FUNC_VENC == p->eFunc) ? 1 : 0);
        {
            APP_CHAR szMode[16] = {0};

            com_cfg_ini_getStr(pIni, szSection, "linkMode", "lowmem", szMode, sizeof(szMode));
            p->eLinkMode = (0 == strcmp(szMode, "offline")) ? COM_CFG_LINK_MODE_OFFLINE
                                                            : COM_CFG_LINK_MODE_LOWMEM;
        }
        /* Stitch tiles are read by the VPP composer, which accepts FBC frames; keeping them
         * uncompressed needs a full-frame VB block the common pool does not provide. */
        p->bFbc      = com_cfg_ini_getInt(pIni, szSection, "fbc",
                                          (COM_CFG_PATH_FUNC_VENC == p->eFunc ||
                                           COM_CFG_PATH_FUNC_STITCH_SRC == p->eFunc) ? 1 : 0);
        p->bVgp      = com_cfg_ini_getInt(pIni, szSection, "vgp", 0);
        p->bInplace  = com_cfg_ini_getInt(pIni, szSection, "inplace", 0);
        p->bCascade  = com_cfg_ini_getInt(pIni, szSection, "cascade", 0);
        {
            APP_CHAR szSclType[16] = {0};

            com_cfg_ini_getStr(pIni, szSection, "sclType", "bilinear", szSclType, sizeof(szSclType));
            if (APP_SUCCESS != com_cfg_str_to_scltype(szSclType, &p->nSclType)) {
                APP_LOG_ERR("[%s] invalid sclType=%s", szSection, szSclType);
                return APP_ERR_INVALID_PARAM;
            }
        }
        /* Only chn0 draws OSD on the VPP; chn1..4 need the VGP overlay engine, which cannot
         * feed an H.26x low-memory link, so OSD stays off there unless the ini asks for it. */
        p->bOsd      = com_cfg_ini_getInt(pIni, szSection, "osd",
                                          (COM_CFG_PATH_FUNC_VENC == p->eFunc &&
                                           0 == p->s32IvpsChn) ? 1 : 0);
        p->bRecord   = com_cfg_ini_getInt(pIni, szSection, "record", 0);

        p->s32VencChn = com_cfg_ini_getInt(pIni, szSection, "vencChn", -1);
        if (COM_CFG_PATH_FUNC_VENC == p->eFunc) {
            const APP_U8 u8Class = (2 == p->nCodec) ? 2 : 1;

            if (p->s32VencChn < 0) {
                /* Auto assignment: take the lowest channel whose pair is empty or already
                 * carries the same class, so a mixed H.26x/JPEG topology never lands in a
                 * pair the encoder rejects at AX_VENC_CreateChn. */
                for (p->s32VencChn = 0; p->s32VencChn < APP_VENC_CHN_NUM; p->s32VencChn++) {
                    const APP_S32 s32PairBase = (p->s32VencChn / 2) * 2;
                    const APP_U8  u8A = au8VencClass[s32PairBase];
                    const APP_U8  u8B = (s32PairBase + 1 < APP_VENC_CHN_NUM)
                                        ? au8VencClass[s32PairBase + 1] : 0;

                    if (0 == au8VencClass[p->s32VencChn] &&
                        (0 == u8A || u8Class == u8A) &&
                        (0 == u8B || u8Class == u8B)) {
                        break;
                    }
                }
            }
            if (p->s32VencChn >= 0 && p->s32VencChn < APP_VENC_CHN_NUM) {
                au8VencClass[p->s32VencChn] = u8Class;
            }
        }
        p->nRcMode   = com_cfg_ini_getInt(pIni, szSection, "rc", 1);
        p->u32Bitrate = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "bitrate", 4096);
        p->u32Gop    = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "gop", (APP_S32)p->u32Fps);
        p->u32Qfactor = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "qfactor", 70);
        p->bRtsp     = com_cfg_ini_getInt(pIni, szSection, "rtsp", (2 == p->nCodec) ? 0 : 1);

        if (com_cfg_ini_hasKey(pIni, szSection, "crop")) {
            APP_CHAR szCrop[64] = {0};
            APP_U32 a[4] = {0}, n = 0;
            com_cfg_ini_getStr(pIni, szSection, "crop", "", szCrop, sizeof(szCrop));
            if (APP_SUCCESS == com_cfg_parse_u32_list(szCrop, a, 4, &n) && 4 == n) {
                p->bCrop = 1; p->u32CropX = a[0]; p->u32CropY = a[1];
                p->u32CropW = a[2]; p->u32CropH = a[3];
            }
        }
        if (com_cfg_ini_hasKey(pIni, szSection, "cropX")) {
            p->bCrop = 1;
            p->u32CropX = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "cropX", 0);
            p->u32CropY = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "cropY", 0);
            p->u32CropW = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "cropW", 0);
            p->u32CropH = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "cropH", 0);
        }

        APP_LOG("[%s] sensor=%d grp=%d chn=%d func=%s %ux%u@%u codec=%d venc=%d link=%d",
                szSection, p->s32Sensor, p->s32IvpsGrp, p->s32IvpsChn, szFunc,
                p->u32Width, p->u32Height, p->u32Fps, p->nCodec, p->s32VencChn, p->bLink);
    }

    if (!bAny) {
        pstComCfgIni->u32PathCnt = 0;
        APP_LOG("no [pathN] section, keep the legacy role-driven pipeline");
    } else {
        /* Count enabled entries and compact them. */
        APP_U32 u32Cnt = 0;
        for (u32Idx = 0; u32Idx < APP_MAX_PATH_NUM; u32Idx++) {
            if (pstComCfgIni->stPath[u32Idx].bEnable) {
                if (u32Cnt != u32Idx) {
                    pstComCfgIni->stPath[u32Cnt] = pstComCfgIni->stPath[u32Idx];
                }
                u32Cnt++;
            }
        }
        pstComCfgIni->u32PathCnt = u32Cnt;
    }

    /* [uvcN] */
    for (u32Idx = 0; u32Idx < APP_MAX_UVC_NUM; u32Idx++) {
        APP_CHAR szSection[16] = {0};
        COM_CFG_UVC_S *p = &pstComCfgIni->stUvc[u32Idx];
        APP_CHAR szFmt[16] = {0};

        snprintf(szSection, sizeof(szSection), "uvc%u", u32Idx);
        if (!com_cfg_ini_hasSection(pIni, szSection)) {
            continue;
        }
        memset(p, 0, sizeof(*p));
        p->bEnable = com_cfg_ini_getInt(pIni, szSection, "enable", 1);
        if (!p->bEnable) {
            continue;
        }
        p->s32VencChn = com_cfg_ini_getInt(pIni, szSection, "vencChn", 0);
        {
            APP_CHAR szDefDev[APP_NAME_LEN] = {0};
            snprintf(szDefDev, sizeof(szDefDev), "/dev/video%u", u32Idx);
            com_cfg_ini_getStr(pIni, szSection, "dev", szDefDev, p->szDevName, sizeof(p->szDevName));
        }
        com_cfg_ini_getStr(pIni, szSection, "format", "h264", szFmt, sizeof(szFmt));
        p->eFormat = (0 == strcmp(szFmt, "h265")) ? 2 : (0 == strcmp(szFmt, "mjpeg") ||
                     0 == strcmp(szFmt, "jpeg")) ? 0 : 1;
        p->u32Width  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "width", 0);
        p->u32Height = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "height", 0);
        p->u32Fps    = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "fps", 0);
        p->u32BufCnt = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "bufCnt", 4);
        p->bBulk     = com_cfg_ini_getInt(pIni, szSection, "bulk", 1);
        pstComCfgIni->u32UvcCnt++;
    }

    /* [stitchN] */
    for (u32Idx = 0; u32Idx < APP_MAX_STITCH_NUM; u32Idx++) {
        APP_CHAR szSection[16] = {0};
        COM_CFG_STITCH_S *p = &pstComCfgIni->stStitch[u32Idx];
        APP_CHAR szSrc[128] = {0};

        snprintf(szSection, sizeof(szSection), "stitch%u", u32Idx);
        if (!com_cfg_ini_hasSection(pIni, szSection)) {
            continue;
        }
        memset(p, 0, sizeof(*p));
        p->bEnable = com_cfg_ini_getInt(pIni, szSection, "enable", 1);
        if (!p->bEnable) {
            continue;
        }
        p->s32VencChn = com_cfg_ini_getInt(pIni, szSection, "vencChn", 3);
        p->u32OutWidth = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "outWidth", 0);
        p->u32OutHeight = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "outHeight", 0);
        /* Canvas rate is an ini value too: the section's fps, else the sensor trigger rate. */
        p->u32Fps = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "fps",
                                                (APP_S32)pstComCfgIni->u32SyncFps);
        if (0 == p->u32Fps) {
            APP_LOG_ERR("[%s] no frame rate: set fps= in this section or sync_fps in [sensor_top]",
                        szSection);
            return APP_ERR_INVALID_PARAM;
        }
        p->s32Layout = com_cfg_ini_getInt(pIni, szSection, "layout", 0);
        {
            APP_CHAR szCodec[16] = {0};
            com_cfg_ini_getStr(pIni, szSection, "codec", "h265", szCodec, sizeof(szCodec));
            if (APP_SUCCESS != com_cfg_str_to_codec(szCodec, &p->nCodec)) {
                APP_LOG_ERR("[%s] invalid codec=%s", szSection, szCodec);
                return APP_ERR_INVALID_PARAM;
            }
        }
        p->nRcMode    = com_cfg_ini_getInt(pIni, szSection, "rc", 1);
        p->u32Bitrate = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "bitrate", 4096);
        p->u32Gop     = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "gop", (APP_S32)p->u32Fps);
        p->bRtsp      = com_cfg_ini_getInt(pIni, szSection, "rtsp", 1);
        p->bRecord    = com_cfg_ini_getInt(pIni, szSection, "record", 0);
        p->bOsd       = com_cfg_ini_getInt(pIni, szSection, "osd", 0);
        com_cfg_ini_getStr(pIni, szSection, "sources", "", szSrc, sizeof(szSrc));
        {
            APP_CHAR *pCur = szSrc;
            while (*pCur && p->s32SrcCnt < APP_STITCH_MAX_SRC_NUM) {
                APP_S32 g = 0, c = 0;
                if (2 != sscanf(pCur, "%d:%d", &g, &c)) {
                    break;
                }
                p->as32SrcGrp[p->s32SrcCnt] = g;
                p->as32SrcChn[p->s32SrcCnt] = c;
                p->s32SrcCnt++;
                pCur = strchr(pCur, ',');
                if (!pCur) break;
                pCur++;
            }
        }
        pstComCfgIni->u32StitchCnt++;
    }

    return APP_SUCCESS;
}

/**
 * @brief Validate the data-driven topology against the per-platform IVPS hardware limits.
 *
 * Reads the per-chip caps from sdk_hal/platform/<chip>/platform_caps.h (PLAT_IVPS_MAX_GRP_NUM /
 * PLAT_IVPS_MAX_CHN_PER_GRP / per-channel max width / SKEL/IVES path limits), so the same INI
 * is validated against the limits of the chip it runs on.
 */
static APP_S32 com_cfg_paths_finalize(COM_CFG_INI_S *pstComCfgIni, const COM_CFG_LIMITS_S *pstLimits)
{
    APP_U8 au8GrpChnMask[COM_CFG_MAX_GRP_NUM] = {0};
    APP_S32 as32GrpSrcW[COM_CFG_MAX_GRP_NUM] = {0};
    APP_S32 as32GrpSrcH[COM_CFG_MAX_GRP_NUM] = {0};
    APP_U8 au8VencUsed[APP_VENC_CHN_NUM] = {0};
    APP_U32 u32Skel = 0, u32Ives = 0, i, j;
    /* Per-channel max output width; index 5 is only valid on platforms with 6 channels/group. */
    const APP_U32 *au32MaxW = NULL;

    SAMPLE_CHECK((!pstLimits), APP_ERR_POINTER_INVALID);
    au32MaxW = pstLimits->au32IvpsChnMaxW;
    if (pstLimits->u32IvpsMaxGrpNum > COM_CFG_MAX_GRP_NUM ||
        pstLimits->u32IvpsMaxChnPerGrp > COM_CFG_MAX_CHN_PER_GRP) {
        APP_LOG_ERR("invalid platform limits: grp=%u chn=%u",
                    pstLimits->u32IvpsMaxGrpNum, pstLimits->u32IvpsMaxChnPerGrp);
        return APP_ERR_INVALID_PARAM;
    }

    if (pstComCfgIni->u32PathCnt == 0 || pstComCfgIni->u32PathCnt > APP_MAX_PATH_NUM) {
        APP_LOG_ERR("invalid path count %u", pstComCfgIni->u32PathCnt);
        return APP_ERR_INVALID_PARAM;
    }

    memset(as32GrpSrcW, 0, sizeof(as32GrpSrcW));
    memset(as32GrpSrcH, 0, sizeof(as32GrpSrcH));

    for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        COM_CFG_PATH_S *p = &pstComCfgIni->stPath[i];

        if (p->eFunc >= COM_CFG_PATH_FUNC_BUTT ||
            p->s32IvpsGrp < 0 || p->s32IvpsGrp >= (APP_S32)pstLimits->u32IvpsMaxGrpNum ||
            p->s32IvpsChn < 0 || p->s32IvpsChn >= (APP_S32)pstLimits->u32IvpsMaxChnPerGrp ||
            p->s32Sensor < 0 || p->s32Sensor >= pstComCfgIni->u8CamCnt) {
            APP_LOG_ERR("path%u: invalid func/grp/chn/sensor (%d/%d/%d/%d)",
                        i, p->eFunc, p->s32IvpsGrp, p->s32IvpsChn, p->s32Sensor);
            return APP_ERR_INVALID_PARAM;
        }
        if (0 == p->u32Width || 0 == p->u32Height || 0 == p->u32Fps) {
            APP_LOG_ERR("path%u: invalid geometry %ux%u@%u", i, p->u32Width, p->u32Height, p->u32Fps);
            return APP_ERR_INVALID_PARAM;
        }
        if (2 == p->nCodec && (p->u32Qfactor < 1 || p->u32Qfactor > 99)) {
            APP_LOG_ERR("path%u: qfactor %u out of range 1..99", i, p->u32Qfactor);
            return APP_ERR_INVALID_PARAM;
        }
        if (au8GrpChnMask[p->s32IvpsGrp] & (1u << p->s32IvpsChn)) {
            APP_LOG_ERR("path%u: duplicate IVPS grp%d chn%d", i, p->s32IvpsGrp, p->s32IvpsChn);
            return APP_ERR_INVALID_PARAM;
        }
        au8GrpChnMask[p->s32IvpsGrp] |= (APP_U8)(1u << p->s32IvpsChn);

        if (0 == as32GrpSrcW[p->s32IvpsGrp]) {
            as32GrpSrcW[p->s32IvpsGrp] = (APP_S32)pstComCfgIni->stCamera[p->s32Sensor].u32Width;
            as32GrpSrcH[p->s32IvpsGrp] = (APP_S32)pstComCfgIni->stCamera[p->s32Sensor].u32Height;
        }

        if (p->u32Width > au32MaxW[p->s32IvpsChn]) {
            APP_LOG_ERR("path%u: grp%d chn%d width %u exceeds scaler limit %u",
                        i, p->s32IvpsGrp, p->s32IvpsChn, p->u32Width, au32MaxW[p->s32IvpsChn]);
            return APP_ERR_INVALID_PARAM;
        }
        if (p->u32Height > pstLimits->u32IvpsMaxGrpHeight) {
            APP_LOG_ERR("path%u: height %u exceeds %u", i, p->u32Height, pstLimits->u32IvpsMaxGrpHeight);
            return APP_ERR_INVALID_PARAM;
        }
        /* Crop is a Scaler0 (CH0) only feature, and X/Y/W/H must be 2-pixel aligned. */
        if (p->bCrop) {
            if (p->s32IvpsChn != 0) {
                APP_LOG_ERR("path%u: crop is only supported on chn0", i);
                return APP_ERR_INVALID_PARAM;
            }
            if (((p->u32CropX | p->u32CropY | p->u32CropW | p->u32CropH) & 1u) ||
                0 == p->u32CropW || 0 == p->u32CropH ||
                p->u32CropX + p->u32CropW > (APP_U32)as32GrpSrcW[p->s32IvpsGrp] ||
                p->u32CropY + p->u32CropH > (APP_U32)as32GrpSrcH[p->s32IvpsGrp]) {
                APP_LOG_ERR("path%u: invalid crop %u,%u,%u,%u (2-pixel aligned, inside %dx%d)",
                            i, p->u32CropX, p->u32CropY, p->u32CropW, p->u32CropH,
                            as32GrpSrcW[p->s32IvpsGrp], as32GrpSrcH[p->s32IvpsGrp]);
                return APP_ERR_INVALID_PARAM;
            }
        }

        /* PHASE_FILTER needs a multi-phase scaler, which is present only on specific channels per
         * platform (see PLAT_IVPS_PHASE_CHN_MASK); bilinear is available on every channel. */
        if (2 == p->nSclType && 0 == (pstLimits->u32IvpsPhaseChnMask & (1u << p->s32IvpsChn))) {
            APP_LOG_ERR("path%u: chn%d has no multi-phase scaler (PHASE_FILTER unsupported)", i, p->s32IvpsChn);
            return APP_ERR_INVALID_PARAM;
        }

        if (COM_CFG_PATH_FUNC_VENC == p->eFunc) {
            if (p->s32VencChn < 0 || p->s32VencChn >= APP_VENC_CHN_NUM) {
                APP_LOG_ERR("path%u: vencChn %d out of range", i, p->s32VencChn);
                return APP_ERR_INVALID_PARAM;
            }
            if (au8VencUsed[p->s32VencChn]) {
                APP_LOG_ERR("path%u: duplicate vencChn %d", i, p->s32VencChn);
                return APP_ERR_INVALID_PARAM;
            }
            au8VencUsed[p->s32VencChn] = 1;
            if (p->nCodec < 0 || p->nCodec > 2) {
                APP_LOG_ERR("path%u: invalid codec %d", i, p->nCodec);
                return APP_ERR_INVALID_PARAM;
            }
            if (p->nCodec != 2 && p->u32Bitrate == 0) {
                APP_LOG_ERR("path%u: bitrate must be non-zero for H26x", i);
                return APP_ERR_INVALID_PARAM;
            }
        } else if (COM_CFG_PATH_FUNC_SKEL == p->eFunc) {
            u32Skel++;
        } else if (COM_CFG_PATH_FUNC_IVES == p->eFunc) {
            u32Ives++;
        }
    }

    if (u32Skel > (APP_U32)pstLimits->u32MaxSkelPath || u32Ives > (APP_U32)pstLimits->u32MaxIvesPath) {
        APP_LOG_ERR("platform supports at most %d SKEL and %d IVES path (got %u/%u)",
                    pstLimits->u32MaxSkelPath, pstLimits->u32MaxIvesPath, u32Skel, u32Ives);
        return APP_ERR_INVALID_PARAM;
    }

    /* Per group, channels must be contiguous starting at 0 (SDK pipeline requirement). */
    for (i = 0; i < pstLimits->u32IvpsMaxGrpNum; i++) {
        APP_S32 s32MaxChn = -1;
        if (0 == au8GrpChnMask[i]) {
            continue;
        }
        for (j = 0; j < pstLimits->u32IvpsMaxChnPerGrp; j++) {
            if (au8GrpChnMask[i] & (1u << j)) {
                s32MaxChn = (APP_S32)j;
            }
        }
        for (j = 0; j <= (APP_U32)s32MaxChn; j++) {
            if (0 == (au8GrpChnMask[i] & (1u << j))) {
                APP_LOG_ERR("grp%u: IVPS channels must be contiguous from 0, chn%u is missing", i, j);
                return APP_ERR_INVALID_PARAM;
            }
        }
    }

    /*
     * Scale-chain check. Every output channel scales from the group input (the sensor frame) by
     * default; cascade=1 chains it on the previous channel's output instead. Only CH0 (Scaler0)
     * may upscale, so CH1..CH4 must fit inside their source.
     */
    for (i = 0; i < pstLimits->u32IvpsMaxGrpNum; i++) {
        APP_S32 as32W[6] = {0};
        APP_S32 as32H[6] = {0};

        for (j = 0; j < pstComCfgIni->u32PathCnt; j++) {
            const COM_CFG_PATH_S *p = &pstComCfgIni->stPath[j];
            if (p->s32IvpsGrp == (APP_S32)i) {
                as32W[p->s32IvpsChn] = (APP_S32)p->u32Width;
                as32H[p->s32IvpsChn] = (APP_S32)p->u32Height;
            }
        }

        for (j = 1; j < pstLimits->u32IvpsMaxChnPerGrp; j++) {
            const COM_CFG_PATH_S *pChn = NULL;
            APP_S32 s32SrcW = 0, s32SrcH = 0;

            if (0 == as32W[j]) {
                continue;
            }
            for (APP_U32 k = 0; k < pstComCfgIni->u32PathCnt; k++) {
                if (pstComCfgIni->stPath[k].s32IvpsGrp == (APP_S32)i &&
                    pstComCfgIni->stPath[k].s32IvpsChn == (APP_S32)j) {
                    pChn = &pstComCfgIni->stPath[k];
                    break;
                }
            }
            if (!pChn) {
                continue;
            }
            /* cascade chains the channel on the previous output, otherwise on the group input. */
            if (pChn->bCascade) {
                if (0 == as32W[j - 1]) {
                    APP_LOG_ERR("grp%d chn%u: cascade requires chn%u to be enabled", i, j, j - 1);
                    return APP_ERR_INVALID_PARAM;
                }
                s32SrcW = as32W[j - 1];
                s32SrcH = as32H[j - 1];
            } else {
                s32SrcW = as32GrpSrcW[i];
                s32SrcH = as32GrpSrcH[i];
            }
            if (pChn->u32Width > (APP_U32)s32SrcW || pChn->u32Height > (APP_U32)s32SrcH) {
                APP_LOG_ERR("path grp%d chn%u: %ux%u upscales from %dx%d; only chn0 may upscale",
                            i, j, pChn->u32Width, pChn->u32Height, s32SrcW, s32SrcH);
                return APP_ERR_INVALID_PARAM;
            }
        }
    }

    /* UVC consumers. */
    for (i = 0; i < APP_MAX_UVC_NUM; i++) {
        COM_CFG_UVC_S *pUvc = &pstComCfgIni->stUvc[i];
        APP_BOOL bFound = APP_FALSE;
        if (!pUvc->bEnable) {
            continue;
        }
        for (j = 0; j < pstComCfgIni->u32PathCnt; j++) {
            COM_CFG_PATH_S *p = &pstComCfgIni->stPath[j];
            if (COM_CFG_PATH_FUNC_VENC == p->eFunc && p->s32VencChn == pUvc->s32VencChn) {
                if (p->nCodec == 2) {
                    APP_LOG_ERR("uvc%u: vencChn %d is JPEG, UVC needs H264/H265", i, pUvc->s32VencChn);
                    return APP_ERR_INVALID_PARAM;
                }
                if (0 == pUvc->u32Width)  pUvc->u32Width  = p->u32Width;
                if (0 == pUvc->u32Height) pUvc->u32Height = p->u32Height;
                if (0 == pUvc->u32Fps)    pUvc->u32Fps    = p->u32Fps;
                bFound = APP_TRUE;
                break;
            }
        }
        if (!bFound) {
            APP_LOG_ERR("uvc%u: no VENC path uses vencChn %d", i, pUvc->s32VencChn);
            return APP_ERR_INVALID_PARAM;
        }
        if (!pUvc->szDevName[0]) {
            APP_LOG_ERR("uvc%u: empty device node", i);
            return APP_ERR_INVALID_PARAM;
        }
    }

    /* Software stitch canvases. */
    {
        APP_U32 u32StitchEnable = 0;

        for (i = 0; i < APP_MAX_STITCH_NUM; i++) {
            if (pstComCfgIni->stStitch[i].bEnable) {
                u32StitchEnable++;
            }
        }
        /* One merge context per IVPS handle, so only one canvas can be composed at a time. */
        if (u32StitchEnable > 1) {
            APP_LOG_ERR("only one enabled [stitchN] is supported, got %u", u32StitchEnable);
            return APP_ERR_INVALID_PARAM;
        }
    }
    for (i = 0; i < APP_MAX_STITCH_NUM; i++) {
        COM_CFG_STITCH_S *pSt = &pstComCfgIni->stStitch[i];
        if (!pSt->bEnable) {
            continue;
        }
        if (0 == pSt->u32OutWidth || 0 == pSt->u32OutHeight || 0 == pSt->u32Fps ||
            pSt->u32OutWidth > au32MaxW[0] || pSt->u32OutHeight > pstLimits->u32IvpsMaxGrpHeight) {
            APP_LOG_ERR("stitch%u: invalid canvas %ux%u@%u", i,
                        pSt->u32OutWidth, pSt->u32OutHeight, pSt->u32Fps);
            return APP_ERR_INVALID_PARAM;
        }
        if (pSt->s32SrcCnt <= 0 || pSt->s32SrcCnt > APP_STITCH_MAX_SRC_NUM) {
            APP_LOG_ERR("stitch%u: invalid source count %d", i, pSt->s32SrcCnt);
            return APP_ERR_INVALID_PARAM;
        }
        for (j = 0; j < (APP_U32)pSt->s32SrcCnt; j++) {
            APP_BOOL bSrcFound = APP_FALSE;
            for (APP_U32 k = 0; k < pstComCfgIni->u32PathCnt; k++) {
                COM_CFG_PATH_S *p = &pstComCfgIni->stPath[k];
                if (p->s32IvpsGrp == pSt->as32SrcGrp[j] && p->s32IvpsChn == pSt->as32SrcChn[j]) {
                    bSrcFound = APP_TRUE;
                    break;
                }
            }
            if (!bSrcFound) {
                APP_LOG_ERR("stitch%u: source %d:%d does not match any path", i,
                            pSt->as32SrcGrp[j], pSt->as32SrcChn[j]);
                return APP_ERR_INVALID_PARAM;
            }
        }
        if (pSt->s32VencChn < 0 || pSt->s32VencChn >= APP_VENC_CHN_NUM) {
            APP_LOG_ERR("stitch%u: vencChn %d out of range", i, pSt->s32VencChn);
            return APP_ERR_INVALID_PARAM;
        }
        if (au8VencUsed[pSt->s32VencChn]) {
            APP_LOG_ERR("stitch%u: vencChn %d already used by a path", i, pSt->s32VencChn);
            return APP_ERR_INVALID_PARAM;
        }
        au8VencUsed[pSt->s32VencChn] = 1;
    }

    /* The encoder groups VENC channels in pairs (pair = chn/2) and one pair cannot hold both
     * JPEG and H.26x. Reject an explicit vencChn layout that violates it instead of letting
     * AX_VENC_CreateChn fail later at runtime. */
    {
        APP_U8 au8Class[APP_VENC_CHN_NUM] = {0};

        for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
            const COM_CFG_PATH_S *p = &pstComCfgIni->stPath[i];

            if (COM_CFG_PATH_FUNC_VENC == p->eFunc && p->s32VencChn >= 0 &&
                p->s32VencChn < APP_VENC_CHN_NUM) {
                au8Class[p->s32VencChn] = (2 == p->nCodec) ? 2 : 1;
            }
        }
        for (i = 0; i < APP_MAX_STITCH_NUM; i++) {
            const COM_CFG_STITCH_S *pSt = &pstComCfgIni->stStitch[i];

            if (pSt->bEnable && pSt->s32VencChn >= 0 && pSt->s32VencChn < APP_VENC_CHN_NUM) {
                au8Class[pSt->s32VencChn] = (2 == pSt->nCodec) ? 2 : 1;
            }
        }
        for (i = 0; i + 1 < APP_VENC_CHN_NUM; i += 2) {
            if (au8Class[i] && au8Class[i + 1] && au8Class[i] != au8Class[i + 1]) {
                APP_LOG_ERR("vencChn %u (JPEG) and %u (H26x) share encoder pair %u; "
                            "assign JPEG and H26x channels to different pairs", i, i + 1, i / 2);
                return APP_ERR_INVALID_PARAM;
            }
        }
    }

    APP_LOG("flexible topology validated: %u paths, %u uvc, %u stitch",
            pstComCfgIni->u32PathCnt, pstComCfgIni->u32UvcCnt, pstComCfgIni->u32StitchCnt);
    return APP_SUCCESS;
}

/**
 * @brief Load the entire flex_vision.ini configuration into COM_CFG_INI_S.
 *
 * The only loading entry: maps sections such as [path], [ppl_des], [sensor_top], [sensorN], [Encode], [IMU],
 * and [StereoDepth] in order into the flat COM_CFG_INI_S. Unlike the old implementation, runtime validation is performed here
 * (required sections, value ranges, dependent file existence) rather than plain text copying.
 *
 * @param[out] pstComCfgIni  Configuration structure pointer; should be zeroed before the call (the function only writes and never reads old values).
 * @param[in]  pEntryIniPath ini file path.
 *
 * @return APP_SUCCESS on success; APP_ERR_POINTER_INVALID for invalid arguments; APP_ERR_INIT_FAILED when the ini cannot be opened;
 *         APP_ERR_INVALID_PARAM for invalid section/key values; APP_ERR_FATAL when a dependent file (.so / tuning bin) does not exist.
 *
 * @note All error branches close the ini handle before returning, and it is also closed on success; the handle is not passed to the caller.
 *       This function is not thread-safe and should be called once before any business thread starts.
 */
APP_S32 com_cfg_loadIni(COM_CFG_INI_S *pstComCfgIni, const APP_CHAR *pEntryIniPath,
                        const COM_CFG_LIMITS_S *pstLimits)
{
    COM_INI_HANDLE_S *pIni            = NULL;
    APP_CHAR           szTuningBinPath[APP_PATH_LEN] = {0}; /* [path] tuning_bin_path */
    APP_CHAR           szSnsDrvPath[APP_PATH_LEN]    = {0}; /* [path] sns_drv_path    */
    APP_U32            u32SensorNum    = 0;
    APP_U32            i;
    APP_S32            s32Ret                = APP_SUCCESS;

    SAMPLE_CHECK((!pstComCfgIni || !pEntryIniPath), APP_ERR_POINTER_INVALID);

    /*------------------------------------------------------------------
     * Step 1 : open the ini file
     *------------------------------------------------------------------*/
    pIni = com_cfg_ini_open(pEntryIniPath);
    if (!pIni) {
        APP_LOG_ERR("open ini file[%s] failed", pEntryIniPath);
        return APP_ERR_INIT_FAILED;
    }

    /*------------------------------------------------------------------
     * Step 1.1 : parse [platform] - optional platform tag
     *
     * PLAT_FORM is written by the packaging script (ax615 / ax650 / ax637). The parser only
     * records it; the start-up code rejects a mismatch with the running binary. A missing key
     * or an empty value keeps the legacy behaviour: no check.
     *------------------------------------------------------------------*/
    pstComCfgIni->szPlatForm[0] = '\0';
    if (com_cfg_ini_hasSection(pIni, "platform")) {
        com_cfg_ini_getStr(pIni, "platform", "PLAT_FORM", "", pstComCfgIni->szPlatForm,
                           sizeof(pstComCfgIni->szPlatForm));
    }

    /*------------------------------------------------------------------
     * Step 2 : parse [path] - obtain tuning_bin_path / sns_drv_path,
     *          used later to join the tuning bin and sensor driver library paths and to check file existence
     *------------------------------------------------------------------*/
    com_cfg_ini_getStr(pIni, "path", "tuning_bin_path", "/opt/etc/",
                       szTuningBinPath, sizeof(szTuningBinPath));
    com_cfg_ini_getStr(pIni, "path", "sns_drv_path", "/opt/lib/",
                       szSnsDrvPath, sizeof(szSnsDrvPath));

    /*------------------------------------------------------------------
     * Step 2.1 : parse [ppl_des] - business pipeline type
     *
     * ppl_type determines the run mode:
     *   0 = video pipeline (VIN -> IVPS -> VENC/JENC); IMU can be optionally enabled via [IMU] enable;
     *   1 = backend (decode -> display / record), reserved.
     *------------------------------------------------------------------*/
    pstComCfgIni->ePplType = com_cfg_ini_getInt(pIni, "ppl_des", "ppl_type", COM_CFG_PPL_TYPE_FRONTEND);
    if (COM_CFG_PPL_TYPE_FRONTEND != pstComCfgIni->ePplType &&
        COM_CFG_PPL_TYPE_BACKEND  != pstComCfgIni->ePplType) {
        APP_LOG_ERR("invalid ppl_type=%d ([ppl_des] ppl_type), expect 0(video) or 1(back-end)",
                    pstComCfgIni->ePplType);
        com_cfg_ini_close(pIni);
        return APP_ERR_INVALID_PARAM;
    }
    APP_LOG("[ppl_des] ppl_type=%d (%s)", pstComCfgIni->ePplType,
            (COM_CFG_PPL_TYPE_FRONTEND == pstComCfgIni->ePplType) ? "video pipeline" : "back-end (reserved)");

    /*------------------------------------------------------------------
     * Step 3 : parse [sensor_top] to get the sensor count -> u8CamCnt
     *------------------------------------------------------------------*/
    if (!com_cfg_ini_hasSection(pIni, "sensor_top")) {
        APP_LOG_ERR("missing [sensor_top] section in ini[%s]", pEntryIniPath);
        com_cfg_ini_close(pIni);
        return APP_ERR_INVALID_PARAM;
    }
    u32SensorNum = (APP_U32)com_cfg_ini_getInt(pIni, "sensor_top", "sensor_num", 0);
    /* 0 is meaningless; exceeding APP_MAX_CAMERA_NUM would overflow stCamera[] later, so it must be rejected here */
    if (0 == u32SensorNum || u32SensorNum > APP_MAX_CAMERA_NUM) {
        APP_LOG_ERR("invalid sensor_num=%u (max=%u)", u32SensorNum, APP_MAX_CAMERA_NUM);
        com_cfg_ini_close(pIni);
        return APP_ERR_INVALID_PARAM;
    }
    pstComCfgIni->u8CamCnt = (APP_U8)u32SensorNum;

    /*------------------------------------------------------------------
     * Step 3.1 : parse the multi-camera sync mode from [sensor_top]
     *
     *   sync_mode = 0 : no sync, each sensor runs freely
     *   sync_mode = 2 : real PWM, ax_vsync_ctrl.ko outputs PWM35
     *   sync_mode = 3 : GPIO/TCM, ax_ftc.ko has the CPU simulate the sync pulse
     *
     * The old keys slave_sync / slave_sync_fps are still read for compatibility but print a deprecation warning.
     * When sync_mode is non-zero, each sensor's eMasterSlaveSel must be AX_SNS_SYNC_SLAVE(3);
     * this check is performed in Step 4.1 (after all [sensorN] entries are parsed).
     *------------------------------------------------------------------*/
    {
        APP_S32 s32SyncMode       = COM_CFG_SYNC_MODE_NONE;
        APP_S32 s32SlaveSyncSwitch = com_cfg_ini_getInt(pIni, "sensor_top", "slave_sync_switch", 0);

        if (s32SlaveSyncSwitch) {
            APP_LOG_ERR("slave_sync_switch is no longer supported, use sync_mode=2(PWM)/3(GPIO)");
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        if (com_cfg_ini_hasKey(pIni, "sensor_top", "sync_mode")) {
            s32SyncMode = com_cfg_ini_getInt(pIni, "sensor_top", "sync_mode", COM_CFG_SYNC_MODE_NONE);
        } else if (com_cfg_ini_hasKey(pIni, "sensor_top", "slave_sync")) {
            s32SyncMode = com_cfg_ini_getInt(pIni, "sensor_top", "slave_sync", COM_CFG_SYNC_MODE_NONE);
            APP_LOG_WAR("[sensor_top] slave_sync is deprecated, please rename it to sync_mode");
        }

        if (COM_CFG_SYNC_MODE_NONE != s32SyncMode &&
            COM_CFG_SYNC_MODE_PWM  != s32SyncMode &&
            COM_CFG_SYNC_MODE_GPIO != s32SyncMode) {
            APP_LOG_ERR("invalid sync_mode=%d (0=off, 2=PWM, 3=GPIO; 1 is reserved and unsupported)",
                        s32SyncMode);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }
        pstComCfgIni->s32SyncMode = s32SyncMode;

        if (com_cfg_ini_hasKey(pIni, "sensor_top", "sync_fps")) {
            pstComCfgIni->u32SyncFps = (APP_U32)com_cfg_ini_getInt(pIni, "sensor_top", "sync_fps", 0);
        } else if (com_cfg_ini_hasKey(pIni, "sensor_top", "slave_sync_fps")) {
            pstComCfgIni->u32SyncFps = (APP_U32)com_cfg_ini_getInt(pIni, "sensor_top", "slave_sync_fps", 0);
            APP_LOG_WAR("[sensor_top] slave_sync_fps is deprecated, please rename it to sync_fps");
        } else {
            pstComCfgIni->u32SyncFps = 0;
        }
    }

    /*------------------------------------------------------------------
     * Step 3.2 : parse [serdes] before the sensor table is compacted
     *
     * SerDes mode indexes stCamera[] by physical link id (nLinkId), so an enable=0 slot must keep
     * its position instead of being compacted forward in Step 4.0.  Parsing the section here makes
     * that decision available before the compaction runs.
     *------------------------------------------------------------------*/
    pstComCfgIni->bSerdesEnable    = (APP_BOOL)com_cfg_ini_getInt(pIni, "serdes", "enable", 0);
    pstComCfgIni->u32SerdesBoardId = (APP_U32)com_cfg_ini_getInt(pIni, "serdes", "board_id", 0);
    if (pstComCfgIni->bSerdesEnable) {
        APP_LOG("[serdes] enable=1 board_id=%u", pstComCfgIni->u32SerdesBoardId);
    }

    /*------------------------------------------------------------------
     * Step 4 : parse [sensorN] one by one -> COM_CFG_SENSOR_SINGLE_S
     *
     * Fields correspond one-to-one with ini keys and no longer depend on separate sensor.ini / mipi / Dev sections.
     *------------------------------------------------------------------*/
    for (i = 0; i < u32SensorNum; i++) {
        APP_CHAR szSection[16]                               = {0};
        COM_CFG_SENSOR_SINGLE_S *pSensor                    = &pstComCfgIni->stCamera[i];

        snprintf(szSection, sizeof(szSection), "sensor%u", i);
        if (!com_cfg_ini_hasSection(pIni, szSection)) {
            APP_LOG_ERR("missing [%s] section, sensor_num=%u but only %u found",
                        szSection, u32SensorNum, i);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* -- Whether this sensor is enabled (0=skip, used for cross testing) -- */
        pSensor->bEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, szSection, "enable", 1);

        /* -- Sensor identity and driver library -- */
        com_cfg_ini_getStr(pIni, szSection, "nSensorObjName", "",
                           pSensor->strSensorObj, sizeof(pSensor->strSensorObj));
        com_cfg_ini_getStr(pIni, szSection, "nSensorLibName", "",
                           pSensor->strSensorLib, sizeof(pSensor->strSensorLib));
        pSensor->u32SdrSettingIndex = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "sdrSettingIndex", 0);
        pSensor->u32HdrSettingIndex = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "hdrSettingIndex", 0);
        pSensor->eMasterSlaveSel = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "eMasterSlaveSel", 0);

        pSensor->eMirrorFlip = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "mirror_flip", 0);
        if (pSensor->eMirrorFlip < 0 || pSensor->eMirrorFlip > 3) {
            APP_LOG_ERR("[%s] mirror_flip=%d invalid (0=normal, 1=mirror, 2=flip, 3=mirror+flip)",
                        szSection, pSensor->eMirrorFlip);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* Check that the .so corresponding to nSensorLibName exists; the path is joined from [path] sns_drv_path */
        if (pSensor->strSensorLib[0]) {
            APP_CHAR szLibPath[APP_PATH_LEN + APP_NAME_LEN];
            com_cfg_build_path(szLibPath, sizeof(szLibPath),
                               szSnsDrvPath, pSensor->strSensorLib);
            if (access(szLibPath, F_OK) != 0) {
                APP_LOG_ERR("[%s] sensor so not found: %s", szSection, szLibPath);
                com_cfg_ini_close(pIni);
                return APP_ERR_FATAL;
            }
        }

        /* -- I2C bus wiring / board hardware override -- */
        pSensor->u32BusType = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nBusType", 0);
        /* nDevNode and nResetGpio describe the customer board wiring. Remember whether nDevNode was
         * actually written: only then does it override the compiled adapter-board table in common_hw.c,
         * so inis that never had the key keep their previous default behaviour. */
        pSensor->bDevNodeSet = com_cfg_ini_hasKey(pIni, szSection, "nDevNode");
        pSensor->u32DevNode = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDevNode", (i == 0) ? 1 : 0);
        pSensor->s32ResetGpio = com_cfg_ini_getInt(pIni, szSection, "nResetGpio", COM_CFG_HW_AUTO);

        /* -- MCLK clock -- */
        pSensor->u32SnsClkIdx  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nSnsClkIdx", 0);
        pSensor->u32SnsClkRate = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "eSnsClkRate", 27000000);

        /* -- VIN device mapping -- */
        pSensor->u32RxDev  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nRxDev", (APP_S32)i);
        pSensor->u32DevId  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDevId", (APP_S32)i);
        pSensor->u32PipeId = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nPipeId", (APP_S32)i);
        pSensor->u32DependPipeId = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDependPipeId", 0);
        pSensor->eDependMode = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "eDependMode", 0);
        /* The VIN working path (Dev/Pipe mode and frame source) is a software policy decided uniformly by media_cfg.c
         * according to the profile (multi-camera sync -> OFFLINE+MODE0+USER; normal profile ->
         * ONLINE+MODE1+DEV) and is no longer read from the ini. */
        pSensor->u32I2cAddr = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nI2cAddr", 0);
        pSensor->u32ImgVc   = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nImgVc", 0);

        /* -- MIPI physical layer -- */
        pSensor->eInputMode      = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "eInputMode", 0);
        pSensor->ePhyMode        = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "ePhyMode", 0);
        pSensor->eLaneNum        = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "eLaneNum", 4);
        pSensor->u32DataRate     = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataRate", 720);
        /* Configure the MIPI lane rate per mode; nDataRate is kept as the fallback value for the old ini. */
        pSensor->u32SdrDataRate  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "sdrDataRate",
                                                              (APP_S32)pSensor->u32DataRate);
        pSensor->u32HdrDataRate  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "hdrDataRate",
                                                              (APP_S32)pSensor->u32DataRate);
        pSensor->nDataLaneMap[0] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap0", 0);
        pSensor->nDataLaneMap[1] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap1", 1);
        pSensor->nDataLaneMap[2] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap2", 3);
        pSensor->nDataLaneMap[3] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap3", 4);
        /* Lanes 4-7 only exist on 8-lane sub-LVDS parts; -1 means unused. */
        pSensor->nDataLaneMap[4] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap4", -1);
        pSensor->nDataLaneMap[5] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap5", -1);
        pSensor->nDataLaneMap[6] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap6", -1);
        pSensor->nDataLaneMap[7] = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nDataLaneMap7", -1);
        pSensor->nClkLane[0]     = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nClkLane0", 2);
        pSensor->nClkLane[1]     = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nClkLane1", 5);
        pSensor->u32LineNum      = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nLineNum", 0);

        /*==================================================================
         * MIPI / Sensor key parameter validity check
         *
         * These checks run right after ini parsing to prevent invalid parameters from flowing into SDK initialization
         * and becoming hard-to-locate low-level errors.
         *==================================================================*/

        /* eLaneNum must not be 0 */
        if (0 == pSensor->eLaneNum) {
            APP_LOG_ERR("[%s] eLaneNum is 0, must be 2 or 4", szSection);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* eSnsClkRate must not be 0 */
        if (0 == pSensor->u32SnsClkRate) {
            APP_LOG_ERR("[%s] eSnsClkRate is 0", szSection);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* MIPI lane validity check.
         * AX650 allows unused data lanes to be configured as -1 and also allows a data lane and a clock lane to reuse the same physical index
         * (the official sc450ai 2-lane configuration uses data={0,1}, clk={1,0}),
         * so only the actually used lanes are checked for duplicates here. */
        {
            APP_U32 k, m;
            APP_BOOL bAllZero = APP_TRUE;

            /* Check whether all 6 lanes are 0 (all zero means the configuration was not filled in) */
            for (k = 0; k < 4; k++) {
                if (pSensor->nDataLaneMap[k] != 0) {
                    bAllZero = APP_FALSE;
                    break;
                }
            }
            for (k = 0; k < 2; k++) {
                if (0 != bAllZero && pSensor->nClkLane[k] != 0) {
                    bAllZero = APP_FALSE;
                    break;
                }
            }
            if (bAllZero) {
                APP_LOG_ERR("[%s] all 6 MIPI lane values are zero (DataLaneMap[0..3]=[%u,%u,%u,%u] ClkLane[0..1]=[%u,%u])",
                            szSection,
                            pSensor->nDataLaneMap[0], pSensor->nDataLaneMap[1],
                            pSensor->nDataLaneMap[2], pSensor->nDataLaneMap[3],
                            pSensor->nClkLane[0], pSensor->nClkLane[1]);
                com_cfg_ini_close(pIni);
                return APP_ERR_INVALID_PARAM;
            }

            /* Actually used data lanes (not -1) must not duplicate each other.
             * Only MIPI is checked: a sub-LVDS 8-lane map is repeated per 4-lane group
             * (IMX273 uses {0,1,3,4,0,1,3,4}), so equal indices are legal there. */
            if (0 == pSensor->eInputMode) {
                for (k = 0; k < 4; k++) {
                    if ((APP_S32)pSensor->nDataLaneMap[k] < 0) {
                        continue;
                    }
                    for (m = k + 1; m < 4; m++) {
                        if ((APP_S32)pSensor->nDataLaneMap[m] < 0) {
                            continue;
                        }
                        if (pSensor->nDataLaneMap[k] == pSensor->nDataLaneMap[m]) {
                            APP_LOG_ERR("[%s] MIPI data lane conflict: lane[%u]=%u == lane[%u]=%u, "
                                        "the data lanes in use must be unique (DataLaneMap[0..3]=[%u,%u,%u,%u] ClkLane[0..1]=[%u,%u])",
                                        szSection,
                                        k, pSensor->nDataLaneMap[k], m, pSensor->nDataLaneMap[m],
                                        pSensor->nDataLaneMap[0], pSensor->nDataLaneMap[1],
                                        pSensor->nDataLaneMap[2], pSensor->nDataLaneMap[3],
                                        pSensor->nClkLane[0], pSensor->nClkLane[1]);
                            com_cfg_ini_close(pIni);
                            return APP_ERR_INVALID_PARAM;
                        }
                    }
                }
            }
        }

        /* nClkLane0 and nClkLane1 must not be the same */
        if (pSensor->nClkLane[0] == pSensor->nClkLane[1]) {
            APP_LOG_ERR("[%s] nClkLane0 == nClkLane1 == %u, must differ",
                        szSection, pSensor->nClkLane[0]);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* -- Sensor output resolution and working mode -- */
        pSensor->u32Width  = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nWidth", 2688);
        pSensor->u32Height = (APP_U32)com_cfg_ini_getInt(pIni, szSection, "nHeight", 1520);
        pSensor->eSnsMode = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "eSnsMode", 1);
        pSensor->eRawType = (APP_S32)com_cfg_ini_getInt(pIni, szSection, "eRawType", 10);

        /* -- AI-ISP (AINR) master switch -- */
        pSensor->bAiIspEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, szSection, "bAiIspEnable", 0);

        /* -- IVPS GDC lens distortion correction: applies to every group of this camera -- */
        pSensor->bLdcEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, szSection, "bLdcEnable", 0);

        /* nWidth / nHeight must not be 0 */
        if (0 == pSensor->u32Width || 0 == pSensor->u32Height) {
            APP_LOG_ERR("[%s] invalid resolution: %ux%u",
                        szSection, pSensor->u32Width, pSensor->u32Height);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* -- Tuning bin path concatenation: tuning_bin_path + sdrSensorTuningBinName / hdrSensorTuningBinName -- */
        /* SDR tuning bin: no existence check when empty or "null.bin" (meaning not used) */
        {
            APP_CHAR szSdrBinName[APP_NAME_LEN] = {0};
            com_cfg_ini_getStr(pIni, szSection, "sdrSensorTuningBinName", "",
                               szSdrBinName, sizeof(szSdrBinName));
            if (szSdrBinName[0] && strcmp(szSdrBinName, "null.bin") != 0) {
                com_cfg_build_path(pSensor->strSdrTuningBin, sizeof(pSensor->strSdrTuningBin),
                                   szTuningBinPath, szSdrBinName);
                if (access(pSensor->strSdrTuningBin, F_OK) != 0) {
                    APP_LOG_ERR("[%s] SDR tuning bin not found: %s", szSection, pSensor->strSdrTuningBin);
                    com_cfg_ini_close(pIni);
                    return APP_ERR_FATAL;
                }
            } else {
                com_cfg_strncpy(pSensor->strSdrTuningBin, sizeof(pSensor->strSdrTuningBin),
                                szSdrBinName);
            }
        }

        /* HDR tuning bin: same rules as SDR */
        {
            APP_CHAR szHdrBinName[APP_NAME_LEN] = {0};
            com_cfg_ini_getStr(pIni, szSection, "hdrSensorTuningBinName", "",
                               szHdrBinName, sizeof(szHdrBinName));
            if (szHdrBinName[0] && strcmp(szHdrBinName, "null.bin") != 0) {
                com_cfg_build_path(pSensor->strHdrTuningBin, sizeof(pSensor->strHdrTuningBin),
                                   szTuningBinPath, szHdrBinName);
                if (access(pSensor->strHdrTuningBin, F_OK) != 0) {
                    APP_LOG_ERR("[%s] HDR tuning bin not found: %s", szSection, pSensor->strHdrTuningBin);
                    com_cfg_ini_close(pIni);
                    return APP_ERR_FATAL;
                }
            } else {
                com_cfg_strncpy(pSensor->strHdrTuningBin, sizeof(pSensor->strHdrTuningBin),
                                szHdrBinName);
            }
        }

        APP_LOG("Sensor%u: enable=%d %ux%u pipe=%u dev=%u rx=%u bus=%u devNode=%d clk=%uHz "
                "obj=%s lib=%s",
                i, pSensor->bEnable, pSensor->u32Width, pSensor->u32Height,
                pSensor->u32PipeId, pSensor->u32DevId, pSensor->u32RxDev,
                pSensor->u32BusType, pSensor->u32DevNode, pSensor->u32SnsClkRate,
                pSensor->strSensorObj, pSensor->strSensorLib);
        APP_LOG("  SdrBin=%s HdrBin=%s AiIsp=%d SdrRate=%u HdrRate=%u",
                pSensor->strSdrTuningBin[0] ? pSensor->strSdrTuningBin : "null.bin",
                pSensor->strHdrTuningBin[0] ? pSensor->strHdrTuningBin : "null.bin",
                pSensor->bAiIspEnable, pSensor->u32SdrDataRate, pSensor->u32HdrDataRate);
    }

    /*------------------------------------------------------------------
     * Step 4.0 : compact sensors with enable=0
     *
     * The ini keeps the [sensor0..N-1] numbering unchanged; entries with enable=0 are only placeholders;
     * here enabled entries are compacted forward, and downstream works uniformly with valid indices 0..active-1
     * (VIN configuration, IVPS group numbers, VENC channels, and grid tiles are all compacted accordingly).
     * SerDes is the exception: stCamera[] is indexed by physical link id there, so the slots stay in place
     * and the effective table is compacted later by media_cfg_serdes_init() from the locked link list.
     *------------------------------------------------------------------*/
    {
        APP_U32 u32Active = 0;

        for (i = 0; i < u32SensorNum; i++) {
            if (!pstComCfgIni->stCamera[i].bEnable) {
                APP_LOG("Sensor%u disabled by ini (enable=0), skipped", i);
                continue;
            }
            /* SerDes keeps the physical index: a shifted slot would make link N read sensor N+1's config. */
            if (!pstComCfgIni->bSerdesEnable && u32Active != i) {
                pstComCfgIni->stCamera[u32Active] = pstComCfgIni->stCamera[i];
            }
            u32Active++;
        }
        if (0 == u32Active) {
            APP_LOG_ERR("all sensors are disabled by ini (enable=0)");
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        if (!pstComCfgIni->bSerdesEnable) {
            if (u32Active != u32SensorNum) {
                APP_LOG("sensor enable mask: %u/%u active, indices compacted",
                        u32Active, u32SensorNum);
            }
            u32SensorNum = u32Active;
            pstComCfgIni->u8CamCnt = (APP_U8)u32Active;
        } else if (u32Active != u32SensorNum) {
            /* u8CamCnt stays the physical sensor count so nLinkId remains a valid stCamera[] index. */
            APP_LOG("sensor enable mask: %u/%u active, physical indices kept",
                    u32Active, u32SensorNum);
        }
    }

    /*------------------------------------------------------------------
     * Step 4.1 : sync mode wiring validation
     *
     * When sync_mode=2(PWM)/3(GPIO), the external sync pulse is the only exposure trigger source,
     * so all sensors must be configured as AX_SNS_SYNC_SLAVE(3); configuring master causes
     * a conflict with the external pulse (or no frames at all), so it is rejected during parsing.
     *------------------------------------------------------------------*/
    if (COM_CFG_SYNC_MODE_NONE != pstComCfgIni->s32SyncMode) {
        for (i = 0; i < u32SensorNum; i++) {
            /* Disabled slots are placeholders (kept for SerDes physical indexing) and take no part in the wiring. */
            if (!pstComCfgIni->stCamera[i].bEnable) {
                continue;
            }
            if (COM_CFG_SNS_SYNC_SLAVE != pstComCfgIni->stCamera[i].eMasterSlaveSel) {
                APP_LOG_ERR("[sensor%u] eMasterSlaveSel=%d, but sync_mode=%d requires "
                            "AX_SNS_SYNC_SLAVE(%d)",
                            i, pstComCfgIni->stCamera[i].eMasterSlaveSel,
                            pstComCfgIni->s32SyncMode, COM_CFG_SNS_SYNC_SLAVE);
                com_cfg_ini_close(pIni);
                return APP_ERR_INVALID_PARAM;
            }
        }
        APP_LOG("multi-cam sync: mode=%s fps=%u, all %u sensor(s) use AX_SNS_SYNC_SLAVE",
                (COM_CFG_SYNC_MODE_PWM == pstComCfgIni->s32SyncMode) ? "PWM" : "GPIO",
                pstComCfgIni->u32SyncFps, u32SensorNum);
    }

    /*------------------------------------------------------------------
     * Step 5 : parse the [Encode] encoding configuration
     *
     * The number of VENC channels is derived from the sensor topology, not from the ini; the ini carries only one encoding profile,
     * and all channels share the same parameters without per-channel distinction.
     * Compatible with old configurations: when [Encode] is absent, fall back to reading [Encode] (prints a deprecation warning).
     *------------------------------------------------------------------*/
    {
        COM_CFG_VENC_CHN_S stProfile;
        const APP_CHAR     *pszEncSection = "Encode";

        memset(&stProfile, 0, sizeof(stProfile));

        if (!com_cfg_ini_hasSection(pIni, pszEncSection)) {
            if (com_cfg_ini_hasSection(pIni, "EncodeChn0")) {
                /* Legacy per-channel [EncodeChn0..N] layout (AX615): keep one profile per
                 * channel so the role-driven media_cfg can rebuild the original VENC layout
                 * (chn0 main, chn1 JPEG, chn2 sub, chn3 cam1 main) that the AX615 UT expects. */
                pstComCfgIni->bLegacyEncodeChn = APP_TRUE;
                for (i = 0; i < APP_VENC_CHN_NUM; i++) {
                    APP_CHAR szSec[24] = {0};

                    snprintf(szSec, sizeof(szSec), "EncodeChn%u", i);
                    if (!com_cfg_ini_hasSection(pIni, szSec)) {
                        continue;
                    }
                    pstComCfgIni->stVencChn[i].s32EncoderType =
                        com_cfg_ini_getInt(pIni, szSec, "nEncoderType", 0);
                    pstComCfgIni->stVencChn[i].enRcMode =
                        com_cfg_ini_getInt(pIni, szSec, "enRcMode", 1);
                    pstComCfgIni->stVencChn[i].u32Bitrate =
                        (APP_U32)com_cfg_ini_getInt(pIni, szSec, "u32Bitrate", 4096);
                    pstComCfgIni->stVencChn[i].eStreamOutMode = COM_CFG_STREAM_OUT_RTSP;
                    APP_LOG("EncodeChn%u: encoderType=%d rcMode=%d bitrate=%u", i,
                            pstComCfgIni->stVencChn[i].s32EncoderType,
                            pstComCfgIni->stVencChn[i].enRcMode,
                            pstComCfgIni->stVencChn[i].u32Bitrate);
                }
                pszEncSection = NULL;
            } else if (com_cfg_ini_hasSection(pIni, "path0")) {
                /* Data-driven [pathN] mode: the shared [Encode] profile is unused; every func=venc
                 * path carries its own codec/rc/bitrate/gop. Leave stVencChn[] zeroed and continue. */
                pszEncSection = NULL;
            } else {
                APP_LOG_ERR("ini[%s]: no [Encode] section", pEntryIniPath);
                com_cfg_ini_close(pIni);
                return APP_ERR_INVALID_PARAM;
            }
        }

        if (NULL != pszEncSection) {
            stProfile.s32EncoderType = com_cfg_ini_getInt(pIni, pszEncSection, "nEncoderType", 0);
            stProfile.enRcMode     = com_cfg_ini_getInt(pIni, pszEncSection, "enRcMode", 1);
            stProfile.u32Bitrate   = (APP_U32)com_cfg_ini_getInt(pIni, pszEncSection, "u32Bitrate", 4096);
            /* Single-camera channels are always published over RTSP now; the output backend of the grid
             * canvas and the depth stream is configured per section. Keep accepting the old key so old
             * ini files still load, but ignore it and tell the user where it moved. */
            stProfile.eStreamOutMode = COM_CFG_STREAM_OUT_RTSP;
            if (com_cfg_ini_hasKey(pIni, pszEncSection, "stream_out_mode")) {
                APP_LOG_WAR("[%s] stream_out_mode is deprecated and ignored: single-camera streams always "
                            "use RTSP. Configure [multiGrideDisplay]/[StereoDepth] stream_out_mode instead.",
                            pszEncSection);
            }

            /* All VENC slots share the same profile */
            for (i = 0; i < APP_VENC_CHN_NUM; i++) {
                pstComCfgIni->stVencChn[i] = stProfile;
            }

            APP_LOG("[%s]: encoderType=%d rcMode=%d bitrate=%u (single cameras -> RTSP), shared by %u VENC slot(s)",
                    pszEncSection, stProfile.s32EncoderType, stProfile.enRcMode, stProfile.u32Bitrate,
                    (APP_U32)APP_VENC_CHN_NUM);
        }
    }

    /*------------------------------------------------------------------
     * Step 6 : parse [IMU] - optional section
     *
     * Default enable=0: IMU is not captured; when enable=1, media_flow starts an independent IMU thread
     * that only captures and prints and does not participate in video fusion or dumping.
     *------------------------------------------------------------------*/
    s32Ret = com_cfg_parse_imu_section(pIni, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) {
        com_cfg_ini_close(pIni);
        return s32Ret;
    }

    /* Optional [wireless_sync]: cross-board time-sync session. Missing section = disabled. */
    s32Ret = com_cfg_parse_wireless_sync_section(pIni, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) {
        com_cfg_ini_close(pIni);
        return s32Ret;
    }

    /* Parse the optional [StereoDepth] section; keeps it disabled when missing, which is not an error. */
    /*------------------------------------------------------------------
     * Step n : parse [multiGrideDisplay] - multi-grid canvas switch
     *
     * enable=1: each video camera additionally generates one grid tap; after composer stitching it is sent to VENC[N];
     * enable=0: no tap, canvas, or grid encode channel is created, and VENC keeps only each camera's main stream.
     * Defaults to 1 to preserve the behavior of old ini files.
     *------------------------------------------------------------------*/
    {
        COM_CFG_GRID_S *pGrid = &pstComCfgIni->stGrid;

        memset(pGrid, 0, sizeof(*pGrid));
        pGrid->bEnable        = (APP_BOOL)com_cfg_ini_getInt(pIni, "multiGrideDisplay", "enable", 0);
        pGrid->eStreamOutMode = com_cfg_ini_getInt(pIni, "multiGrideDisplay", "stream_out_mode",
                                                   COM_CFG_STREAM_OUT_RTSP);
        pGrid->s32EncoderType   = com_cfg_ini_getInt(pIni, "multiGrideDisplay", "nEncoderType", 0);
        pGrid->enRcMode       = com_cfg_ini_getInt(pIni, "multiGrideDisplay", "enRcMode", 1);
        pGrid->u32Bitrate     = (APP_U32)com_cfg_ini_getInt(pIni, "multiGrideDisplay", "u32Bitrate", 4096);
        pGrid->u32GridLine    = (APP_U32)com_cfg_ini_getInt(pIni, "multiGrideDisplay", "grideLine", 0);
        pGrid->u32GridRow     = (APP_U32)com_cfg_ini_getInt(pIni, "multiGrideDisplay", "grideRow", 0);
        pGrid->s32GridSource  = com_cfg_ini_getInt(pIni, "multiGrideDisplay", "grideSource", -1);
        pGrid->s32FixedQp     = com_cfg_ini_getInt(pIni, "multiGrideDisplay", "s32FixedQp", 24);

        /* grideSource: -1 = stitch all enabled sensors, N>0 = first N sensors, 0 = invalid. */
        if (pGrid->bEnable && 0 == pGrid->s32GridSource) {
            APP_LOG_ERR("[multiGrideDisplay] grideSource=0 is invalid: use -1 (all sensors) or N>0 (first N)");
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        if (COM_CFG_STREAM_OUT_RTSP != pGrid->eStreamOutMode &&
            COM_CFG_STREAM_OUT_UVC  != pGrid->eStreamOutMode) {
            APP_LOG_ERR("[multiGrideDisplay] invalid stream_out_mode=%d, expect 0(rtsp) or 1(uvc)",
                        pGrid->eStreamOutMode);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }
        if (pGrid->s32EncoderType < 0 || pGrid->s32EncoderType > 2) {
            APP_LOG_ERR("[multiGrideDisplay] invalid nEncoderType=%d, expect 0(h264)/1(h265)/2(mjpeg)",
                        pGrid->s32EncoderType);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }
        if (COM_CFG_STREAM_OUT_RTSP == pGrid->eStreamOutMode && 2 == pGrid->s32EncoderType) {
            APP_LOG_ERR("[multiGrideDisplay] MJPEG requires stream_out_mode=1 (UVC); RTSP supports "
                        "H.264/H.265 only");
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }
        if (pGrid->enRcMode != 1 && pGrid->enRcMode != 2) {
            APP_LOG_ERR("[multiGrideDisplay] invalid enRcMode=%d, expect 1(CBR) or 2(VBR)",
                        pGrid->enRcMode);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }
        if (pGrid->s32FixedQp < 1 || pGrid->s32FixedQp > 51) {
            APP_LOG_ERR("[multiGrideDisplay] invalid s32FixedQp=%d, expect 1..51 (lower = better)",
                        pGrid->s32FixedQp);
            com_cfg_ini_close(pIni);
            return APP_ERR_INVALID_PARAM;
        }

        /* Legacy boolean kept in sync for the existing orchestration code. */
        pstComCfgIni->bMultiGrideDisplay = pGrid->bEnable;
    }
    APP_LOG("[multiGrideDisplay] enable=%d (%s), stream_out=%s, codec=%d, rc=%d, bitrate=%u, fixedQp=%d",
            pstComCfgIni->stGrid.bEnable,
            pstComCfgIni->stGrid.bEnable ? "grid canvas on" : "grid canvas off",
            (COM_CFG_STREAM_OUT_UVC == pstComCfgIni->stGrid.eStreamOutMode) ? "uvc" : "rtsp",
            pstComCfgIni->stGrid.s32EncoderType, pstComCfgIni->stGrid.enRcMode,
            pstComCfgIni->stGrid.u32Bitrate, pstComCfgIni->stGrid.s32FixedQp);

    /*------------------------------------------------------------------
     * Step n+1 : parse [Skel] / [Ives] - analysis tap switches
     *
     * enable=0: the camera keeps only the main stream (and grid tap); no SKEL/IVES
     * IVPS channel, public pool, NPU/MD channel or consumer thread is created.
     * Defaults to 1 to preserve the behavior of old ini files.
     *------------------------------------------------------------------*/
    pstComCfgIni->bSkelEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, "Skel", "enable", 1);
    pstComCfgIni->bIvesEnable = (APP_BOOL)com_cfg_ini_getInt(pIni, "Ives", "enable", 1);
    APP_LOG("[Skel] enable=%d (%s), [Ives] enable=%d (%s)",
            pstComCfgIni->bSkelEnable, pstComCfgIni->bSkelEnable ? "SKEL tap on" : "SKEL tap off",
            pstComCfgIni->bIvesEnable, pstComCfgIni->bIvesEnable ? "IVES tap on" : "IVES tap off");

    /*------------------------------------------------------------------
     * Step n+2 : parse the data-driven [pathN] / [uvcN] / [stitchN] descriptors
     *
     * When at least one [pathN] is present, u32PathCnt > 0 and the upper media_front_ppl layer
     * assembles the pipeline from stPath[]; otherwise u32PathCnt stays 0 and the legacy
     * role-driven pipeline (main/grid/SKEL/IVES taps above) remains in effect. The descriptors
     * are validated against the per-platform IVPS caps in platform_caps.h.
     *------------------------------------------------------------------*/
    s32Ret = com_cfg_paths_parse(pIni, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) {
        com_cfg_ini_close(pIni);
        return s32Ret;
    }
    if (pstComCfgIni->u32PathCnt > 0) {
        s32Ret = com_cfg_paths_finalize(pstComCfgIni, pstLimits);
        if (APP_SUCCESS != s32Ret) {
            com_cfg_ini_close(pIni);
            return s32Ret;
        }
    }

    s32Ret = com_cfg_parse_stereo_section(pIni, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) {
        com_cfg_ini_close(pIni);
        return s32Ret;
    }

    APP_LOG("ini[%s] loaded: camCnt=%u", pEntryIniPath, pstComCfgIni->u8CamCnt);

    com_cfg_ini_close(pIni);
    return APP_SUCCESS;
}
