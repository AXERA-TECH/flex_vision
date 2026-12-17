/**************************************************************************************************
 *
 * Copyright (c) 2019-2024 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

#ifndef _COMMON_CONFIG_H__
#define _COMMON_CONFIG_H__

#include "ax_global_type.h"
#include "ax_vin_api.h"
#include "ax_mipi_rx_api.h"

//advance
#define MAX9295A_ATTR             \
    {                             \
        .sSerLibName = "libser_max9295a.so",  \
        .nI2cDefaultAddr = 0x40,     \
        .nI2cAliasAddr = 0x40,       \
        .eI2cSpeed = 400,         \
        .nSettingIndex = 0,      \
        .eSerdesGmslLink = 0,     \
        .nFsyncSerMfp = 7,       \
    }

// dummy sensor
#define DUMMY_W 640
#define DUMMY_H 480

#define CSITX_DUMMY_W 1920
#define CSITX_DUMMY_H 1080

AX_MIPI_RX_ATTR_T gDummyMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  400,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gDummySnsAttr = {
    .nWidth = DUMMY_W,
    .nHeight = DUMMY_H,
    .fFrameRate = 1,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,                //12->16
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
};

AX_SNS_CLK_ATTR_T gDummySnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_NOT_CFG,
};

AX_VIN_DEV_ATTR_T gDummyDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_TPG,
    .nRealWidth = DUMMY_W,
    .nRealHeight = DUMMY_H,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .tDevImgRgn[0] = {0, 0, DUMMY_W, DUMMY_H},
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gDummyPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, DUMMY_W, DUMMY_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt =  AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gDummyChn0Attr = {
    .nWidth = DUMMY_W,
    .nHeight = DUMMY_H,
    .nWidthStride = DUMMY_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 4},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_MIPI_RX_ATTR_T gCsitxDummyMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  2500,//1000
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gCsitxDummySnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

//yuyv422->raw16
AX_SNS_ATTR_T gCsitxDummySnsAttr = {
    .nWidth = CSITX_DUMMY_W,
    .nHeight = CSITX_DUMMY_H,
    .fFrameRate = 30.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_YUV422,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
};

AX_VIN_DEV_ATTR_T gCsitxDummyDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {0, 0, CSITX_DUMMY_W, CSITX_DUMMY_H},
    .tDevImgRgn[1] = {0, 0, CSITX_DUMMY_W, CSITX_DUMMY_H},
    .nRealWidth = CSITX_DUMMY_W,
    .nRealHeight = CSITX_DUMMY_H,

    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,

    .tMipiIntfAttr.szImgVc[1] = 0x1f,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0xf,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gCsitxDummyPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, CSITX_DUMMY_W, CSITX_DUMMY_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt =  AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gCsitxDummyChn0Attr = {
    .nWidth = CSITX_DUMMY_W,
    .nHeight = CSITX_DUMMY_H,
    .nWidthStride = CSITX_DUMMY_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_DEV_ATTR_ADV_T gCsitxDummyDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = CSITX_DUMMY_W,
    .nRealHeight = CSITX_DUMMY_H,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e, //yuv422
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, CSITX_DUMMY_W, CSITX_DUMMY_H},
    .tStream[0].nWidthStride = CSITX_DUMMY_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 0,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = 0,
    .tStream[0].tEmbInfo.u32BottomHeight = 0,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, // raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

AX_MIPI_RX_ATTR_T gSc450aiMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  80,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gSc450aiSnsAttr = {
    .nWidth = 2688,
    .nHeight = 1520,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gSc450aiSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gSc450aiDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,
    .nRealWidth = 2688,
    .nRealHeight = 1520,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tDevImgRgn[0] = {0, 0, 2688, 1520},
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc450aiPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 2688, 1520},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc450aiChn0Attr = {
    .nWidth = 2688,
    .nHeight = 1520,
    .nWidthStride = 2688,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 4},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};


AX_MIPI_RX_ATTR_T gs5kjn1sq03MipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  80,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gs5kjn1sq03SnsAttr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .fFrameRate = 60,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 1,
};

AX_SNS_CLK_ATTR_T gs5kjn1sq03SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gs5kjn1sq03DevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 1280,
    .nRealHeight = 1080,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tDevImgRgn[0] = {0, 0, 1280, 1080},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    .tMipiIntfAttr.szInfoVc[0] = 1,
    .tMipiIntfAttr.szInfoDt[0] = 0x30,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gs5kjn1sq03PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 1280, 1080},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gs5kjn1sq03Chn0Attr = {
    .nWidth = 1280,
    .nHeight = 1080,
    .nWidthStride = 1280,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 4},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//08b40
#define X8B_W 640
#define X8B_H 480
AX_MIPI_RX_ATTR_T gOx08b40RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  100,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOx08b40RawSnsAttr = {
    .nWidth = X8B_W,
    .nHeight = X8B_H,
    .fFrameRate = 1.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW14,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
};

AX_SNS_CLK_ATTR_T gOx08b40RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOx08b40RawDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X8B_W,
    .nRealHeight = X8B_H,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP,
    .tDevImgRgn[0] = {0, 0, X8B_W, X8B_H},
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gOx08b40RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, X8B_W, X8B_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gOx08b40RawChn0Attr = {
    .nWidth = X8B_W,
    .nHeight = X8B_H,
    .nWidthStride = X8B_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_SNS_ATTR_T gOx08b40RawEmbSnsAttr = {
    .nWidth = X8B_W,
    .nHeight = X8B_H,
    .fFrameRate = 1.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW14,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 5,
};

AX_VIN_DEV_ATTR_T gOx08b40RawEmbDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X8B_W,
    .nRealHeight = X8B_H + 4,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP,
    .tDevImgRgn[0] = {0, 2, X8B_W, X8B_H},
    .tEmbAttr = {
        .bFilterByDt = AX_FALSE,
        .bTopEnable = AX_TRUE,
        .u32TopStartY = 0,
        .u32TopHeight = 2,
        .bBottomEnable = AX_TRUE,
        .u32BottomStartY = X8B_H + 2,
        .u32BottomHeight = 2,
        .uDt = 0x2d,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_DEV_ATTR_T gOx08b40UndecDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_RGBIR,
    .nRealWidth = X8B_W,
    .nRealHeight = X8B_H,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP,
    .tDevImgRgn[0] = {0, 0, X8B_W, X8B_H},
    .tMipiIntfAttr.szImgVc[0] = 0x1f,
    .tMipiIntfAttr.szImgDt[0] = 0x3f,
    .tMipiIntfAttr.szInfoVc[0] = 0,
    .tMipiIntfAttr.szInfoDt[0] = 0x2d,
    .tMipiIntfAttr.szImgVc[1] = 0x1f,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

#define S4A_W 640
#define S4A_H 480
AX_MIPI_RX_ATTR_T gOs04a10MipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  80,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOs04a10SnsAttr = {
    .nWidth = S4A_W,
    .nHeight = S4A_H,
    .fFrameRate = 5,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gOs04a10SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOs04a10DevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = S4A_W,
    .nRealHeight = S4A_H,
    .eSnsMode = 2,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tDevImgRgn[0] = {0, 0, S4A_W, S4A_H},
    .tDevImgRgn[1] = {0, 0, S4A_W, S4A_H},
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gOs04a10PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, S4A_W, S4A_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gOs04a10Chn0Attr = {
    .nWidth = S4A_W,
    .nHeight = S4A_H,
    .nWidthStride = S4A_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

// ox05b1s
#define X5B_W   2560
#define X5B_H   1920
AX_MIPI_RX_ATTR_T gOx05b1sRawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  960,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOx05b1sRawSnsAttr = {
    .nWidth = X5B_W,
    .nHeight = X5B_H,
    .fFrameRate = 60,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGBIR4x4,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gOx05b1sRawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_CHN_ATTR_T gOx05b1sRawChn0Attr = {
    .nWidth = X5B_W,
    .nHeight = X5B_H,
    .nWidthStride = X5B_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gOx05b1sRawPipeAdvAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE2,
    .tPipeImgRgn = {0, 0, X5B_W, X5B_H},
    .nWidthStride = X5B_W,
    .eBayerPattern = AX_BP_BGGR,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_DEV_ATTR_ADV_T gOx05b1sRawDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X5B_W,
    .nRealHeight = X5B_H,
    .fFrameRate = 60.0,
    .eSnsOutputMode = AX_SNS_DOL_HDR,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x37,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x42,
        .nI2cAliasAddr = 0x42,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 2,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tStream[0].eBayerPattern = AX_BP_RGBIR4x4,
    .tStream[0].tDevImgRgn = {0, 0, X5B_W, X5B_H},
    .tStream[0].nWidthStride = X5B_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 0,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X5B_H,
    .tStream[0].tEmbInfo.u32BottomHeight = 0,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2b, // raw10
    .tStream[0].tEmbInfo.nBitWidth = 8,

    .tStream[1].nSifId = 1,
    .tStream[1].nVbusId = 1,
    .tStream[1].nSubChnId = 0,
    .tStream[1].eStreamType = AX_SNS_STREAM_TYPE_SF,
    .tStream[1].ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tStream[1].eBayerPattern = AX_BP_RGBIR4x4,
    .tStream[1].tDevImgRgn = {0, 0, X5B_W, X5B_H},
    .tStream[1].nWidthStride = X5B_W,
    .tStream[1].tEmbInfo.nSifId = 1,
    .tStream[1].tEmbInfo.nVbusId = 2,
    .tStream[1].tEmbInfo.nSubChnId = 1,
    .tStream[1].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[1].tEmbInfo.u32TopStartY = 0,
    .tStream[1].tEmbInfo.u32TopHeight = 0,
    .tStream[1].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[1].tEmbInfo.u32BottomStartY = X5B_H,
    .tStream[1].tEmbInfo.u32BottomHeight = 0,
    .tStream[1].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[1].tEmbInfo.uDt = 0x2b, // raw10
    .tStream[1].tEmbInfo.nBitWidth = 8,
};
// SC132GS SmartSens Sensor Configuration
// Resolution: 1088x1280, 10-bit RAW, MIPI 2-lane, 60fps SDR Master
// Ref: msp/component/isp_proton/sensor/smartsens_sc132gs/
#define SC132GS_W  1088
#define SC132GS_H  1280

AX_MIPI_RX_ATTR_T gSc132gsMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_2,
    .nDataRate =  600,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 0xFF,
    .nDataLaneMap[3] = 0xFF,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gSc132gsSnsAttr = {
    .nWidth = SC132GS_W,
    .nHeight = SC132GS_H,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW12,
    .eBayerPattern = AX_BP_BGGR,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 3,  // default: e_SC132GS_MIPI_24M_600MBPS_2LANE_1088x1280_12BIT_SDR_30FPS_MASTER
};

AX_SNS_CLK_ATTR_T gSc132gsSnsClkAttr = {
    .nSnsClkIdx = 1,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gSc132gsDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = SC132GS_W,
    .nRealHeight = SC132GS_H,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .tDevImgRgn[0] = {0, 0, SC132GS_W, SC132GS_H},
    .tDevImgRgn[1] = {0, 0, SC132GS_W, SC132GS_H},
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2c,  // RAW12
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2c,  // RAW12
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc132gsPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, SC132GS_W, SC132GS_H},
    .nWidthStride = 1088,
    .eBayerPattern = AX_BP_BGGR,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc132gsChn0Attr = {
    .nWidth = SC132GS_W,
    .nHeight = SC132GS_H,
    .nWidthStride = 1088,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//ov_ox08b40_raw_adv
AX_VIN_DEV_ATTR_ADV_T gOx08b40RawDevAdvAttr = {
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X8B_W,
    .nRealHeight = X8B_H,
    .fFrameRate = 1.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 2,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tSerAttr = {
        .sSerLibName = "libser_max9295a.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, X8B_W, X8B_H},
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 2,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X8B_H + 2,
    .tStream[0].tEmbInfo.u32BottomHeight = 2,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, // raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

AX_SNS_DSER_ATTR_T gMax96712DserAttr6G = {
    .sDserLibName = "libdser_max96712.so",
    .nI2cDefaultAddr = 0x29,
    .nI2cAliasAddr = 0x29,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 0,
    .eGmslRate = AX_GMSL_RX_RATE_6G,
    .nSettingIndex = 0,
};

AX_SNS_DSER_ATTR_T gMax96712DserAttr3G = {
    .sDserLibName = "libdser_max96712.so",
    .nI2cDefaultAddr = 0x29,
    .nI2cAliasAddr = 0x29,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 0,
    .eGmslRate = AX_GMSL_RX_RATE_3G,
    .nSettingIndex = 0,
};

AX_SNS_DSER_ATTR_T gMax96716aDserAttr6G = {
    .sDserLibName = "libdser_max96716a.so",
    .nI2cDefaultAddr = 0x2a,
    .nI2cAliasAddr = 0x2a,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 1,
    .eGmslRate = AX_GMSL_RX_RATE_6G,
    .nSettingIndex = 0,
};

AX_SNS_DSER_ATTR_T gMax96714DserAttr6G = {
    .sDserLibName = "libdser_max96714.so",
    .nI2cDefaultAddr = 0x28,
    .nI2cAliasAddr = 0x28,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 0,
    .eGmslRate = AX_GMSL_RX_RATE_6G,
    .nSettingIndex = 0,
};

AX_SNS_DSER_ATTR_T gMax96714DserAttr3G = {
    .sDserLibName = "libdser_max96714.so",
    .nI2cDefaultAddr = 0x28,
    .nI2cAliasAddr = 0x28,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 1,
    .eGmslRate = AX_GMSL_RX_RATE_3G,
    .nSettingIndex = 1,
};

AX_SNS_DSER_ATTR_T gMax96724DserAttr6G = {
    .sDserLibName = "libdser_max96724.so",
    .nI2cDefaultAddr = 0x2e,
    .nI2cAliasAddr = 0x2e,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 1,
    .eGmslRate = AX_GMSL_RX_RATE_6G,
    .nSettingIndex = 1,
};

AX_SNS_DSER_ATTR_T gMax96724DserAttr3G = {
    .sDserLibName = "libdser_max96724.so",
    .nI2cDefaultAddr = 0x2e,
    .nI2cAliasAddr = 0x2e,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 1,
    .eGmslRate = AX_GMSL_RX_RATE_3G,
    .nSettingIndex = 1,
};

AX_SNS_DSER_ATTR_T gDummyDesAttr = {
    .sDserLibName = "libdes_dummy.so",
    .nI2cDefaultAddr = 0x28,
    .nI2cAliasAddr = 0x28,
    .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
    .nI2cBusNum = 0,
    .eGmslRate = AX_GMSL_RX_RATE_6G,
    .nSettingIndex = 0,
};

//ov_ox08b40_yuv_adv
AX_VIN_DEV_ATTR_ADV_T gOx08b40YuvDevAdvAttr = {
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_YUV,
    .nRealWidth = 960,
    .nRealHeight = 1080 + 4,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr= 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = -1,
    .bIsSerialCfg = 1,
    .tSerAttr = MAX9295A_ATTR,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x1e,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 5,
    .tStream[0].nVbusId = 10,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_UYVY,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 2, 960, 1080},
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 0,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bFilterByDt = AX_TRUE,
    .tStream[0].tEmbInfo.bTopEnable = AX_TRUE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 2,
    .tStream[0].tEmbInfo.bBottomEnable = AX_TRUE,
    .tStream[0].tEmbInfo.u32BottomStartY = 1080 + 2,
    .tStream[0].tEmbInfo.u32BottomHeight = 2,
    .tStream[0].tEmbInfo.uDt = 0x1e,
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

//02d10
#define X2D_W 1920
#define X2D_H 1080
AX_MIPI_RX_ATTR_T gOx02d10RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_2,
    .nDataRate =  80,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOx02d10RawSnsAttr = {
    .nWidth = X2D_W,
    .nHeight = X2D_H,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_HDR_2X_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .eSnsOutputMode = AX_SNS_DCG_HDR,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gOx02d10RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOx02d10RawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X2D_W + 8,
    .nRealHeight = X2D_H + 8,
    .eSnsMode = 2,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tDevImgRgn[0] = {1, 1, X2D_W, X2D_H},
    .tDevImgRgn[1] = {1, 1, X2D_W, X2D_H},
    .nWidthStride[0] = X2D_W,
    .nWidthStride[1] = X2D_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gOx02d10RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1, //AX_VIN_PIPE_NORMAL_MODE1:ipc pipe, AX_VIN_PIPE_SUB_IFE_MODE:ife pipe
    .tPipeImgRgn = {0, 0, X2D_W, X2D_H},
    .nWidthStride = X2D_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_HDR_2X_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOx02d10RawChn0Attr = {
    .nWidth = X2D_W,
    .nHeight = X2D_H,
    .nWidthStride = X2D_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};
//02d10 adv
AX_VIN_DEV_ATTR_ADV_T gOx02d10RawDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X2D_W + 8,
    .nRealHeight = X2D_H + 8,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_DCG_HDR,
    .nMipiRxId = 1,
    .nI2cDefaultAddr = 0x3c,
    .nI2cAliasAddr = 0x3c,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .nStreamNum = 2,
    .tStream[0] = {
        .nSifId = 0,
        .nVbusId = 0,
        .nSubChnId = 0,
        .eStreamType = AX_SNS_STREAM_TYPE_LF,
        .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
        .eBayerPattern = AX_BP_RGGB,
        .tDevImgRgn = {1, 1, X2D_W, X2D_H},
        .nWidthStride = X2D_W,
        .tEmbInfo = {
            .bTopEnable = AX_FALSE,
            .bBottomEnable = AX_FALSE,
        },
    },
    .tStream[1] = {
        .nSifId = 1,
        .nVbusId = 1,
        .nSubChnId = 0,
        .eStreamType = AX_SNS_STREAM_TYPE_SF,
        .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
        .eBayerPattern = AX_BP_RGGB,
        .tDevImgRgn = {1, 1, X2D_W, X2D_H},
        .nWidthStride = X2D_W,
        .tEmbInfo = {
            .bTopEnable = AX_FALSE,
            .bBottomEnable = AX_FALSE,
        },
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .bTestPatternEnable = AX_FALSE,
    .tSerAttr.sSerLibName = {0},
};

// ox02f10
#define X2F_W   1920
#define X2F_H   1080
AX_MIPI_RX_ATTR_T gOx02f10RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  1200,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOx02f10RawSnsAttr = {
    .nWidth = X2F_W,
    .nHeight = X2F_H,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW14,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gOx02f10RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOx02f10RawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = X2F_W + 8,
    .nRealHeight = X2F_H + 8,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {4, 5, X2F_W, X2F_H},
    .tDevImgRgn[1] = {4, 5, X2F_W, X2F_H},
    .nWidthStride[0] = X2F_W,
    .nWidthStride[1] = X2F_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gOx02f10RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, X2F_W, X2F_H},
    .nWidthStride = X2F_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOx02f10RawChn0Attr = {
    .nWidth = X2F_W,
    .nHeight = X2F_H,
    .nWidthStride = X2F_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gOx02f10RawPipeAdvAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, X2F_W, X2F_H},
    .nWidthStride = X2F_W,
    .eBayerPattern = AX_BP_BGGR,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_DEV_ATTR_ADV_T gOx02f10RawDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X2F_W,
    .nRealHeight = X2F_H,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP_PACKED,
    .tStream[0].eBayerPattern = AX_BP_BGGR,
    .tStream[0].tDevImgRgn = {0, 0, X2F_W, X2F_H},
    .tStream[0].nWidthStride = X2F_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 0,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X2F_H,
    .tStream[0].tEmbInfo.u32BottomHeight = 0,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, // raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

// og02c1b
#define OG02C1B_W 1600
#define OG02C1B_H 1200
AX_MIPI_RX_ATTR_T gOg02c1bRawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  1500,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOg02c1bRawSnsAttr = {
    .nWidth = OG02C1B_W,
    .nHeight = OG02C1B_H,
    .fFrameRate = 60,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gOg02c1bRawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOg02c1bRawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = OG02C1B_W,
    .nRealHeight = OG02C1B_H,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {0, 0, OG02C1B_W, OG02C1B_H},
    .tDevImgRgn[1] = {0, 0, OG02C1B_W, OG02C1B_H},
    .nWidthStride[0] = OG02C1B_W,
    .nWidthStride[1] = OG02C1B_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gOg02c1bRawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, OG02C1B_W, OG02C1B_H},
    .nWidthStride = OG02C1B_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOg02c1bRawChn0Attr = {
    .nWidth = OG02C1B_W,
    .nHeight = OG02C1B_H,
    .nWidthStride = OG02C1B_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 3,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

// gmax3405
#define GMAX3405_W 2448
#define GMAX3405_H 2048
AX_MIPI_RX_ATTR_T gGmax3405RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  1200,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gGmax3405RawSnsAttr = {
    .nWidth = GMAX3405_W,
    .nHeight = GMAX3405_H,
    .fFrameRate = 50,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW12,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_SLAVE,
};

AX_SNS_CLK_ATTR_T gGmax3405RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gGmax3405RawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = GMAX3405_W,
    .nRealHeight = GMAX3405_H,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {0, 0, GMAX3405_W, GMAX3405_H},
    .tDevImgRgn[1] = {0, 0, GMAX3405_W, GMAX3405_H},
    .nWidthStride[0] = GMAX3405_W,
    .nWidthStride[1] = GMAX3405_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2c,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2c,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gGmax3405RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, GMAX3405_W, GMAX3405_H},
    .nWidthStride = GMAX3405_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gGmax3405RawChn0Attr = {
    .nWidth = GMAX3405_W,
    .nHeight = GMAX3405_H,
    .nWidthStride = GMAX3405_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 3,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//ov2311
#define OV2311_W 1600
#define OV2311_H 1300
AX_MIPI_RX_ATTR_T gOv2311RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_2,
    .nDataRate =  800,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gOv2311RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_PIPE_ATTR_T gOv2311RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE1,
    .tPipeImgRgn = {0, 0, OV2311_W, OV2311_H},
    .nWidthStride = OV2311_W,
    .eBayerPattern = AX_BP_MONO,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_8BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOv2311RawChn0Attr = {
    .nWidth = OV2311_W,
    .nHeight = OV2311_H,
    .nWidthStride = OV2311_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//ov_ov2311_raw_adv
AX_VIN_DEV_ATTR_ADV_T gOv2311RawDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = OV2311_W ,
    .nRealHeight = OV2311_H ,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x60,
    .nI2cAliasAddr = 0x60,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 8,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2a,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2a,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 1,
    .tStream[0].nVbusId = 1,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_IR,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_8BPP,
    .tStream[0].eBayerPattern = AX_BP_MONO,
    .tStream[0].tDevImgRgn = {0, 0, OV2311_W, OV2311_H},
    .tStream[0].nWidthStride = OV2311_W,
    .tStream[0].tEmbInfo = {
            .bTopEnable = AX_FALSE,
            .bBottomEnable = AX_FALSE,
        },
};

//08d10
#define X8D_W 3840
#define X8D_H 2160
AX_MIPI_RX_ATTR_T gOx08d10RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  1200,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOx08d10RawSnsAttr = {
    .nWidth = X8D_W,
    .nHeight = X8D_H,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW14,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gOx08d10RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOx08d10RawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = X8D_W + 8, //real=3840 + 8dummy
    .nRealHeight = X8D_H + 16, //real=2160 + 8dummy + 8emb
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {3, 5, X8D_W, X8D_H},
    .tDevImgRgn[1] = {3, 5, X8D_W, X8D_H},
    .nWidthStride[0] = X8D_W,
    .nWidthStride[1] = X8D_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0xf,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 0xf,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0xf,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gOx08d10RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, X8D_W, X8D_H},
    .nWidthStride = X8D_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOx08d10RawChn0Attr = {
    .nWidth = X8D_W,
    .nHeight = X8D_H,
    .nWidthStride = X8D_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//ov_ox08d10_raw_adv
AX_VIN_DEV_ATTR_ADV_T gOx08d10RawDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X8D_W + 8, //real=3840 + 8dummy
    .nRealHeight = X8D_H + 16, //real=2160 + 8dummy + 8emb
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2d,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP_PACKED,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {3, 5, X8D_W, X8D_H},
    .tStream[0].nWidthStride = X8D_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 2,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X8D_H + 2,
    .tStream[0].tEmbInfo.u32BottomHeight = 2,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, // raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};
//08d10 emb
AX_VIN_DEV_ATTR_T gOx08d10RawEmbDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = X8D_W + 8, //real=3840 + 8dummy
    .nRealHeight = X8D_H + 16, //real=2160 + 8dummy + 8emb
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {3, 5, X8D_W, X8D_H}, //start=real_offset-top
    .tDevImgRgn[1] = {3, 5, X8D_W, X8D_H},
    .nWidthStride[0] = X8D_W,
    .nWidthStride[1] = X8D_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d,
    .tMipiIntfAttr.szInfoVc[0] = 0xf,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 0xf,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0xf,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bFilterByDt = AX_FALSE,
        .bTopEnable = AX_TRUE,
        .u32TopStartY = 0,
        .u32TopHeight = 2,
        .bBottomEnable = AX_TRUE,
        .u32BottomStartY = 2 + X8D_H + 8 + 2, //2top+2168img+2static
        .u32BottomHeight = 2,
        .uDt = 0x2d,
    },
};
//ov_ox08d10_raw_adv_mipi
#define X8D_W_MIPI 3840
#define X8D_H_MIPI 2160

AX_VIN_DEV_ATTR_ADV_T gOx08d10RawDevAdvMipiAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 3840,
    .nRealHeight = 2160 + 2, //2 column rows
    .fFrameRate = 10.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 1,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 0,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2c,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 2,
    .tStream[0] = {
        .nSifId = 0,
        .nVbusId = 0,
        .nSubChnId = 0,
        .eStreamType = AX_SNS_STREAM_TYPE_LF,
        .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
        .eBayerPattern = AX_BP_RGGB,
        .tDevImgRgn = {0, 0, X8D_W_MIPI, X8D_H_MIPI},
        .nWidthStride = X8D_W_MIPI,
        .tEmbInfo = {
            .bTopEnable = AX_FALSE,
            .bBottomEnable = AX_FALSE,
        },
    },
    .tStream[1] = {
        .nSifId = 1,
        .nVbusId = 1,
        .nSubChnId = 0,
        .eStreamType = AX_SNS_STREAM_TYPE_SF,
        .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
        .eBayerPattern = AX_BP_RGGB,
        .tDevImgRgn = {0, 0, X8D_W_MIPI, X8D_H_MIPI},
        .nWidthStride = X8D_W_MIPI,
        .tEmbInfo = {
            .bTopEnable = AX_FALSE,
            .bBottomEnable = AX_FALSE,
        },
    },
    .tSerAttr.sSerLibName = {0},
};

AX_VIN_PIPE_ATTR_T gOx08d10RawPipeMipiAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, X8D_W_MIPI, X8D_H_MIPI},
    .nWidthStride = X8D_W_MIPI,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_HDR_2X_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOx08d10RawChn0MipiAttr = {
    .nWidth = X8D_W_MIPI,
    .nHeight = X8D_H_MIPI,
    .nWidthStride = X8D_W_MIPI,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//smartsens_sc220at yuv
#define SC220AT_YUV_W 1920
#define SC220AT_YUV_H 1080
AX_MIPI_RX_ATTR_T gSc220atYuvMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = 1000,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gSc220atYuvSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_PIPE_ATTR_T gSc220atYuvPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, SC220AT_YUV_W, SC220AT_YUV_H},
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_UYVY data received as raw16 data.
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tMotionAttr.bMotionEst = 1,
};

AX_VIN_CHN_ATTR_T gSc220atYuvChn0Attr = {
    .nWidth = SC220AT_YUV_W,
    .nHeight = SC220AT_YUV_H,
    .nWidthStride = SC220AT_YUV_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//smartsens_sc220at yuv devAdv
AX_VIN_DEV_ATTR_ADV_T gSc220atYuvDevAdvAttr = {
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = SC220AT_YUV_W,
    .nRealHeight = SC220AT_YUV_H,
    .fFrameRate = 25.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x30,
    .nI2cAliasAddr = 0x30,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_UYVY data received as raw16 data.
    .tStream[0].tDevImgRgn = {0, 0, SC220AT_YUV_W, SC220AT_YUV_H},
};

//01g10_yuv
#define X1G_W 1280
#define X1G_H 960
AX_MIPI_RX_ATTR_T gOx01g10YuvMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = 500,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOx01g10YuvSnsAttr = {
    .nWidth = X1G_W,
    .nHeight = X1G_H,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_YUV422,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 0,
};

AX_SNS_CLK_ATTR_T gOx01g10YuvSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOx01g10YuvDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nRealWidth = X1G_W,
    .nRealHeight = X1G_H,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_YUV,
    .tDevImgRgn[0] = {0, 0, X1G_W, X1G_H},
    .tDevImgRgn[1] = {0, 0, X1G_W, X1G_H},
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,   // yuv422 0x1e, raw16 0x2e
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 0x1f,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0xf,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_YUYV,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gOx01g10YuvPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, X1G_W, X1G_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_YUYV,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gOx01g10YuvChnAttr = {
    .nWidth = X1G_W,
    .nHeight = X1G_H,
    .nWidthStride = X1G_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//ov_ox01g10_yuv_adv
AX_VIN_DEV_ATTR_ADV_T gOx01g10YuvDevAdvAttr = {
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_YUV,
    .nRealWidth = X1G_W,
    .nRealHeight = X1G_H,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 0,
    .nI2cBusNum = 0,
    .tSerAttr = {
        .sSerLibName = "libser_max96701.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,   // yuv422 0x1e, raw16 0x2e
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x1e,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 5,     //5,
    .tStream[0].nVbusId = 10,    //10,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_YUYV,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, X1G_W, X1G_H},
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 2,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X1G_H + 2,
    .tStream[0].tEmbInfo.u32BottomHeight = 2,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, // raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

//smartsens_sc220at raw
#define SC220AT_RAW_W 1920
#define SC220AT_RAW_H 1080
AX_MIPI_RX_ATTR_T gSc220atRawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = 1000,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gSc220atRawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_PIPE_ATTR_T gSc220atRawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, SC220AT_RAW_W, SC220AT_RAW_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc220atRawChn0Attr = {
    .nWidth = SC220AT_RAW_W,
    .nHeight = SC220AT_RAW_H,
    .nWidthStride = SC220AT_RAW_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//smartsens_sc220at raw devAdv
AX_VIN_DEV_ATTR_ADV_T gSc220atRawDevAdvAttr = {
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = SC220AT_RAW_W,
    .nRealHeight = SC220AT_RAW_H,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x30,
    .nI2cAliasAddr = 0x30,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 1,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2c, //raw12
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, SC220AT_RAW_W, SC220AT_RAW_H},
};

//smartsens_sc360at raw
#define SC360AT_RAW_W 1920
#define SC360AT_RAW_H 1080
AX_MIPI_RX_ATTR_T gSc360atRawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = 1000,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gSc360atRawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_PIPE_ATTR_T gSc360atRawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, SC360AT_RAW_W, SC360AT_RAW_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc360atRawChn0Attr = {
    .nWidth = SC360AT_RAW_W,
    .nHeight = SC360AT_RAW_H,
    .nWidthStride = SC360AT_RAW_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//smartsens_sc360at raw devAdv
AX_VIN_DEV_ATTR_ADV_T gSc360atRawDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = SC360AT_RAW_W,
    .nRealHeight = SC360AT_RAW_H + 2,  // 1080 + 2
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 1,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x30,
    .nI2cAliasAddr = 0x30,
    .nSettingIndex = 0,
    .bIsSerialCfg = 0,
    .nI2cBusNum = 0,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2d, //raw14
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,
    .tStream[0].nVbusId = 0,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_14BPP_PACKED,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, SC360AT_RAW_W, SC360AT_RAW_H},
    .tStream[0].nWidthStride = SC360AT_RAW_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_TRUE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 2,
    .tStream[0].tEmbInfo.bBottomEnable = AX_TRUE,
    .tStream[0].tEmbInfo.u32BottomStartY = SC360AT_RAW_H + 2,
    .tStream[0].tEmbInfo.u32BottomHeight = 0,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, //raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

#define LVDS_W 1920
#define LVDS_H 1080

AX_LVDS_ATTR_T gLvdsAttr = {
    .eLaneNum = AX_SLVDS_DATA_LANE_8,
    .nDataRate = 900,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4, //TODOSK remap
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gLvdsSnsAttr = {
    .nWidth = LVDS_W,
    .nHeight = LVDS_H,
    .fFrameRate = 11.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW16,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
};

AX_SNS_CLK_ATTR_T gLvdsSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gLvdsDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_SUB_LVDS,
    .nRealWidth = LVDS_W,
    .nRealHeight = LVDS_H,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .tDevImgRgn[0] = {0, 0, LVDS_W, LVDS_H},
    .tLvdsIntfAttr.eSyncMode = AX_VIN_LVDS_SYNC_MODE_SAV_EAV_NORMAL,
    .tLvdsIntfAttr.nLineNum = 8,
    .tLvdsIntfAttr.nContSyncCodeMatchEn = 1,
    .tLvdsIntfAttr.eSensorEndian = AX_VIN_LVDS_ENDIAN_BIG,
    .tLvdsIntfAttr.szSyncCode = {
        {
            {0xab00,0xab,0x8000,0x80}
        }
    },
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gLvdsPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, LVDS_W, LVDS_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gLvdsChn0Attr = {
    .nWidth = LVDS_W,
    .nHeight = LVDS_H,
    .nWidthStride = LVDS_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

// os04a lvds
#define S4A_LVDS_W 2688
#define S4A_LVDS_H 1520
AX_LVDS_ATTR_T gOs04a10LvdsMipiAttr = {

};

AX_SNS_ATTR_T gOs04a10LvdsSnsAttr = {
    .nWidth = S4A_LVDS_W,
    .nHeight = S4A_LVDS_H,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 41,
};

AX_SNS_CLK_ATTR_T gOs04a10LvdsSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOs04a10LvdsDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_SUB_LVDS,
    .nRealWidth = S4A_LVDS_W,
    .nRealHeight = S4A_LVDS_H,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tDevImgRgn[0] = {0, 0, S4A_LVDS_W, S4A_LVDS_H},
    .tLvdsIntfAttr.eSyncMode = AX_VIN_LVDS_SYNC_MODE_SOF_EOF_NORMAL,
    .tLvdsIntfAttr.nLineNum = 4,
    .tLvdsIntfAttr.nContSyncCodeMatchEn = 1,
    .tLvdsIntfAttr.eSensorEndian = AX_VIN_LVDS_ENDIAN_BIG,
    .tLvdsIntfAttr.szSyncCode = {{{0xab00, 0xab, 0x8000, 0x80}}},
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gOs04a10LvdsPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, S4A_LVDS_W, S4A_LVDS_H},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gOs04a10LvdsChn0Attr = {
    .nWidth = S4A_LVDS_W,
    .nHeight = S4A_LVDS_H,
    .nWidthStride = S4A_LVDS_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

// IMX273 lvds
#define IMX273_LVDS_W 1440
#define IMX273_LVDS_H 1080
AX_LVDS_ATTR_T gImx273LvdsMipiAttr = {
//set by sample_vin.c
};

AX_SNS_ATTR_T gImx273LvdsSnsAttr = {
    .nWidth = IMX273_LVDS_W,
    .nHeight = IMX273_LVDS_H,
    .fFrameRate = 60,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gImx273LvdsSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_37_125M,
};

AX_VIN_DEV_ATTR_T gImx273LvdsDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_SUB_LVDS,
    .nRealWidth = IMX273_LVDS_W,
    .nRealHeight = IMX273_LVDS_H + 11,//冗余信息top=11行
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .tDevImgRgn[0] = {0, 11, IMX273_LVDS_W, IMX273_LVDS_H},
    .nWidthStride[0] = IMX273_LVDS_W,
    .nWidthStride[1] = IMX273_LVDS_W,
    .tLvdsIntfAttr.eSyncMode = AX_VIN_LVDS_SYNC_MODE_SAV_EAV_NORMAL,
    .tLvdsIntfAttr.nLineNum = 2,
    .tLvdsIntfAttr.nContSyncCodeMatchEn = 1,
    .tLvdsIntfAttr.eSensorEndian = AX_VIN_LVDS_ENDIAN_BIG,
    .tLvdsIntfAttr.szSyncCode = {{{0xab00, 0xab, 0x8000, 0x80}}},
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gImx273LvdsPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    //.ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, IMX273_LVDS_W, IMX273_LVDS_H},
    .nWidthStride = IMX273_LVDS_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gImx273LvdsChn0Attr = {
    .nWidth = IMX273_LVDS_W,
    .nHeight = IMX273_LVDS_H,
    .nWidthStride = IMX273_LVDS_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//os12d40
#define OS12D40_W 4512
#define OS12D40_H 2512
AX_MIPI_RX_ATTR_T gOs12d40RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  800,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gOs12d40RawSnsAttr = {
    .nWidth = OS12D40_W,
    .nHeight = OS12D40_H,
    .fFrameRate = 15,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gOs12d40RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gOs12d40RawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = OS12D40_W,
    .nRealHeight = OS12D40_H,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {0, 0, OS12D40_W, OS12D40_H},
    .tDevImgRgn[1] = {0, 0, OS12D40_W, OS12D40_H},
    .nWidthStride[0] = OS12D40_W,
    .nWidthStride[1] = OS12D40_W,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0xf,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 0xf,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0xf,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gOs12d40RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE2,
    .tPipeImgRgn = {0, 0, OS12D40_W, OS12D40_H},
    .nWidthStride = OS12D40_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOs12d40RawChn0Attr = {
    .nWidth = OS12D40_W,
    .nHeight = OS12D40_H,
    .nWidthStride = OS12D40_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//xs9922b
#define XS9922B_W           1920
#define XS9922B_H           1080
#define XS9922B_FPS         30
#define XS9922B_DATARATE    1200
#define XS9922B_MIPI_RX_ID  1
AX_MIPI_RX_ATTR_T gXs9922bMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = XS9922B_DATARATE,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gXs9922bSnsAttr = {
    .nWidth = XS9922B_W,
    .nHeight = XS9922B_H,
    .fFrameRate = XS9922B_FPS,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_YUV422,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 0,
};

AX_SNS_CLK_ATTR_T gXs9922bSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_PIPE_ATTR_T gXs9922bPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, XS9922B_W, XS9922B_H},
    .nWidthStride = XS9922B_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_YUYV data received as raw16 data.
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gXs9922bChn0Attr = {
    .nWidth = XS9922B_W,
    .nHeight = XS9922B_H,
    .nWidthStride = XS9922B_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//xs9922b adv
AX_VIN_DEV_ATTR_ADV_T gXs9922bDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = XS9922B_W,
    .nRealHeight = XS9922B_H,
    .fFrameRate = XS9922B_FPS,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = XS9922B_MIPI_RX_ID,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x33,
    .nI2cAliasAddr = 0x33,
    .nSettingIndex = 1,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 5,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,   // yuv422 0x1e, raw16 0x2e
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x1e,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,     //5,
    .tStream[0].nVbusId = 0,    //10,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_YUYV data received as raw16 data.
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, XS9922B_W, XS9922B_H},
    .tStream[0].nWidthStride = XS9922B_W,
};

//xs9915
#define XS9915_W           1920
#define XS9915_H           1080
#define XS9915_FPS         25
#define XS9915_DATARATE    1200
#define XS9915_MIPI_RX_ID  1
AX_MIPI_RX_ATTR_T gXs9915MipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = XS9915_DATARATE,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gXs9915SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_PIPE_ATTR_T gXs9915PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, XS9915_W, XS9915_H},
    .nWidthStride = XS9915_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_YUYV data received as raw16 data.
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gXs9915Chn0Attr = {
    .nWidth = XS9915_W,
    .nHeight = XS9915_H,
    .nWidthStride = XS9915_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//xs9915 adv
AX_VIN_DEV_ATTR_ADV_T gXs9915DevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = XS9915_W,
    .nRealHeight = XS9915_H,
    .fFrameRate = XS9915_FPS,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = XS9915_MIPI_RX_ID,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x30,
    .nI2cAliasAddr = 0x30,
    .nSettingIndex = 1,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 5, // i2c_1: M57 J12 sensor1, for m57 demo bord and xs9915. i2c_5: for v02 custorm board.
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,   // yuv422 0x1e, raw16 0x2e
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x1e,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,     //5,
    .tStream[0].nVbusId = 0,    //10,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_YUYV data received as raw16 data.
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, XS9915_W, XS9915_H},
    .tStream[0].nWidthStride = XS9915_W,
};

// dummy adv
#define DUMMY_ADV_W             1920
#define DUMMY_ADV_H             1080
#define DUMMY_ADV_FPS           30
#define DUMMY_ADV_DATARATE      1200
#define DUMMY_ADV_MIPI_RX_ID    1
AX_MIPI_RX_ATTR_T gDummyAdvMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = DUMMY_ADV_DATARATE,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gDummyAdvSnsAttr = {
    .nWidth = DUMMY_ADV_W,
    .nHeight = DUMMY_ADV_H,
    .fFrameRate = DUMMY_ADV_FPS,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_YUV422,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 0,
};

AX_SNS_CLK_ATTR_T gDummyAdvSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_PIPE_ATTR_T gDummyAdvPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, DUMMY_ADV_W, DUMMY_ADV_H},
    .nWidthStride = DUMMY_ADV_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_YUYV data received as raw16 data.
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gDummyAdvChn0Attr = {
    .nWidth = DUMMY_ADV_W,
    .nHeight = DUMMY_ADV_H,
    .nWidthStride = DUMMY_ADV_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//dummy adv
AX_VIN_DEV_ATTR_ADV_T gDummyDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = DUMMY_ADV_W,
    .nRealHeight = DUMMY_ADV_H,
    .fFrameRate = DUMMY_ADV_FPS,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = DUMMY_ADV_MIPI_RX_ID,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x33,
    .nI2cAliasAddr = 0x33,
    .nSettingIndex = 1,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 5,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,   // yuv422 0x1e, raw16 0x2e
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x1e,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 0,     //5,
    .tStream[0].nVbusId = 0,    //10,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP, //AX_FORMAT_YUV422_INTERLEAVED_YUYV data received as raw16 data.
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, DUMMY_ADV_W, DUMMY_ADV_H},
    .tStream[0].nWidthStride = DUMMY_ADV_W,
};

// ox01n1b
#define X1N1B_W   1440
#define X1N1B_H   1080
AX_MIPI_RX_ATTR_T gOx01n1bYuvMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  1200,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gOx01n1bYuvSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_ADV_T gOx01n1bYuvDevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X1N1B_W,
    .nRealHeight = X1N1B_H,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,
    .nI2cBusNum = 0,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 0,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 1,
    .tStream[0].nVbusId = 1,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, X1N1B_W, X1N1B_H},
    .tStream[0].nWidthStride = X1N1B_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 0,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X1N1B_H,
    .tStream[0].tEmbInfo.u32BottomHeight = 0,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x1e,
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

AX_VIN_PIPE_ATTR_T gOx01n1bYuvPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, X1N1B_W, X1N1B_H},
    .nWidthStride = X1N1B_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOx01n1bYuvChn0Attr = {
    .nWidth = X1N1B_W,
    .nHeight = X1N1B_H,
    .nWidthStride = X1N1B_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//ox01n1b raw8
AX_MIPI_RX_ATTR_T gOx01n1bRaw8MipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  1200,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gOx01n1bRaw8SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_ADV_T gOx01n1bRaw8DevAdvAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = X1N1B_W,
    .nRealHeight = X1N1B_H,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 1,//e_OX01N1B_4lane_1440x1080_RAW8_30fps
    .nI2cBusNum = 0,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 3,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2a,
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x3f,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 1,
    .tStream[0].nVbusId = 1,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_BAYER_RAW_8BPP,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, X1N1B_W, X1N1B_H},
    .tStream[0].nWidthStride = X1N1B_W,
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 0,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X1N1B_H,
    .tStream[0].tEmbInfo.u32BottomHeight = 0,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2a,
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

AX_VIN_PIPE_ATTR_T gOx01n1bRaw8PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, X1N1B_W, X1N1B_H},
    .nWidthStride = X1N1B_W,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_8BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .bAiIspEnable = AX_FALSE,
};

AX_VIN_CHN_ATTR_T gOx01n1bRaw8Chn0Attr = {
    .nWidth = X1N1B_W,
    .nHeight = X1N1B_H,
    .nWidthStride = X1N1B_W,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//03j10_yuv
#ifdef CUSTOM_XPILOT_J03
    #define X3J_W_IN 1280
    #define X3J_H_IN 1024
#else
    #define X3J_W_IN 1920
    #define X3J_H_IN 1536
#endif
#define X3J_W_OUT 1280
#define X3J_H_OUT 960
AX_MIPI_RX_ATTR_T gOx03j10YuvMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate = 500,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_CLK_ATTR_T gOx03j10YuvSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_ADV_T gOx03j10YuvDevAdvAttr = {
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_YUV,
    .nRealWidth = X3J_W_IN,
    .nRealHeight = X3J_H_IN,
    .fFrameRate = 30.0,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .nMipiRxId = 0,
    .bTestPatternEnable = AX_FALSE,
    .nI2cDefaultAddr = 0x36,
    .nI2cAliasAddr = 0x36,
    .nSettingIndex = 0,
    .bIsSerialCfg = 0,
    .nI2cBusNum = 0,
    .tSerAttr = {
        .sSerLibName = "libser_max96717.so",
        .nI2cDefaultAddr = 0x40,
        .nI2cAliasAddr = 0x40,
        .eI2cSpeed = AX_SNS_I2C_SPEED_400K,
        .nSettingIndex = 4,
        .eSerdesGmslLink = AX_GMSL_LINK_A,
        .nFsyncSerMfp = 7,
    },
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x1e,   // yuv422 0x1e, raw16 0x2e
    .tMipiIntfAttr.szInfoVc[0] = 0x1f,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x1e,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,
    .nStreamNum = 1,
    .tStream[0].nSifId = 5,     //5,
    .tStream[0].nVbusId = 10,    //10,
    .tStream[0].nSubChnId = 0,
    .tStream[0].eStreamType = AX_SNS_STREAM_TYPE_LF,
    .tStream[0].ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_UYVY,
    .tStream[0].eBayerPattern = AX_BP_RGGB,
    .tStream[0].tDevImgRgn = {0, 0, X3J_W_IN, X3J_H_IN},
    .tStream[0].tEmbInfo.nSifId = 0,
    .tStream[0].tEmbInfo.nVbusId = 2,
    .tStream[0].tEmbInfo.nSubChnId = 1,
    .tStream[0].tEmbInfo.bTopEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32TopStartY = 0,
    .tStream[0].tEmbInfo.u32TopHeight = 2,
    .tStream[0].tEmbInfo.bBottomEnable = AX_FALSE,
    .tStream[0].tEmbInfo.u32BottomStartY = X3J_H_IN + 2,
    .tStream[0].tEmbInfo.u32BottomHeight = 2,
    .tStream[0].tEmbInfo.bFilterByDt = AX_FALSE,
    .tStream[0].tEmbInfo.uDt = 0x2d, // raw14
    .tStream[0].tEmbInfo.nBitWidth = 8,
};

AX_VIN_PIPE_ATTR_T gOx03j10YuvPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_SUB_IFE_MODE,
    .tPipeImgRgn = {0, 0, X3J_W_IN, X3J_H_IN},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_UYVY,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gOx03j10YuvChnAttr = {
    .nWidth = X3J_W_OUT,
    .nHeight = X3J_H_OUT,
    .nWidthStride = X3J_W_OUT,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 2,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

//mis20s1
AX_MIPI_RX_ATTR_T gMis20s1RawMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_2,
    .nDataRate =  400,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gMis20s1RawSnsAttr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 0,
    .eMasterSlaveSel = AX_SNS_MASTER,
};

AX_SNS_CLK_ATTR_T gMis20s1RawSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gMis20s1RawDevAttr = {
    .eDevWorkMode = AX_VIN_DEV_WORK_MODE_1MULTIPLEX,
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .nNonImgDataSize = 0,
    .nRealWidth = 1920,
    .nRealHeight = 1080,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .tDevImgRgn[0] = {0, 0, 1920, 1080},
    .tDevImgRgn[1] = {0, 0, 1920, 1080},
    .nWidthStride[0] = 1920,
    .tMipiIntfAttr.szImgVc[0] = 0,
    .tMipiIntfAttr.szImgDt[0] = 0x2b,
    .tMipiIntfAttr.szInfoVc[0] = 0xf,
    .tMipiIntfAttr.szInfoDt[0] = 0x3f,
    .tMipiIntfAttr.szImgVc[1] = 1,
    .tMipiIntfAttr.szImgDt[1] = 0x2b,
    .tMipiIntfAttr.szInfoVc[1] = 0x1f,
    .tMipiIntfAttr.szInfoDt[1] = 0x3f,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
    .tEmbAttr = {
        .bTopEnable = AX_FALSE,
        .bBottomEnable = AX_FALSE,
    },
};

AX_VIN_PIPE_ATTR_T gMis20s1RawPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 1920, 1080},
    .nWidthStride = 1920,
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_NONE, 0}}, {0, {AX_COMPRESS_MODE_NONE, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gMis20s1RawChn0Attr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .nWidthStride = 1920,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

#endif //_COMMON_CONFIG_H__
