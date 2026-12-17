/**************************************************************************************************
 *
 * Copyright (c) 2019-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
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
    .nWidth = 2688,
    .nHeight = 1520,
    .fFrameRate = 30.0,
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
    .nRealWidth = 2688,
    .nRealHeight = 1520,
    .tDevImgRgn[0] = {0, 0, 2688, 1520},
    .tDevImgRgn[1] = {0, 0, 2688, 1520},
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl = {1.0, 1.0},
    .tTpgIntfAttr.eColorBarMode = ISP_TPG_BAR_H_INC,
    .tTpgIntfAttr.nFrmTriggerNum = 0, // 0 means continue
    .tTpgIntfAttr.nFrmRate = 30,
};

AX_VIN_PIPE_ATTR_T gDummyPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 2688, 1520},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt =  AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gDummyChn0Attr = {
    .nWidth = 2688,
    .nHeight = 1520,
    .nWidthStride = 2688,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 10},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_SNS_ATTR_T gDVPSnsAttr = {
    .nWidth = 2560,
    .nHeight = 1440,
    .fFrameRate = 15.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
};

AX_SNS_CLK_ATTR_T gDVPSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gDVPDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_DVP,
    .nRealWidth = 2560,
    .nRealHeight = 1440,
    .tDevImgRgn[0] = {0, 0, 2560, 1440},
    .tDevImgRgn[1] = {0, 0, 2560, 1440},
    .tDevImgRgn[2] = {0, 0, 2560, 1440},
    .tDevImgRgn[3] = {0, 0, 2560, 1440},
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    /* dvp param cfg */
    .tDvpIntfAttr.eLaneMapMode = AX_VIN_DVP_DATA_PIN_START_4,
    .tDvpIntfAttr.tSyncCfg.eHsyncInv = AX_VIN_SYNC_POLARITY_HIGH,
    .tDvpIntfAttr.tSyncCfg.eVsyncInv = AX_VIN_SYNC_POLARITY_LOW,
    .tDvpIntfAttr.tSyncCfg.eHsyncSignalMode = AX_VIN_SYNC_SIGNAL_MODE_RISING_EDGE,
    .tDvpIntfAttr.nDvpHsyncMux = 0x08,
    .tDvpIntfAttr.nDvpVsyncMux = 0x09,
    .tDvpIntfAttr.nDvpDataMux = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                                 0x07, 0x10, 0x11, 0x12, 0x13, 0x0e, 0x0f},
};

AX_VIN_PIPE_ATTR_T gDVPPipeAttr = {
    .ePipeWorkMode = 0x1,
    .tPipeImgRgn = {0, 0, 2560, 1440},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
};

AX_VIN_CHN_ATTR_T gDVPChn0Attr = {
    .nWidth = 2560,
    .nHeight = 1440,
    .nWidthStride = 2560,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
};

AX_SNS_ATTR_T gBT656SnsAttr = {
    .nWidth = 720,
    .nHeight = 480,
    .fFrameRate = 30.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_YUV422,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
};

AX_SNS_CLK_ATTR_T gBT656SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gBT656DevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_BT656,
    .nRealWidth = 720,
    .nRealHeight = 480,
    .tDevImgRgn[0] = {0, 0, 720, 480},
    .tDevImgRgn[1] = {0, 0, 720, 480},
    .tDevImgRgn[2] = {0, 0, 720, 480},
    .tDevImgRgn[3] = {0, 0, 720, 480},
    .ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_UYVY,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .nConvYuv422To420En = 1,
    .nConvFactor = 2,

    /* bt param cfg */
    .tBtIntfAttr.eDataChnSel = AX_VIN_INTF_DATA_MODE_SINGLE_CHN,
    .tBtIntfAttr.eSyncCtrlMode = AX_VIN_BT_CTRL_SYNC_CODE, //internal sync
    .tBtIntfAttr.tSyncCfg.eHsyncInv = AX_VIN_SYNC_POLARITY_HIGH,
    .tBtIntfAttr.tSyncCfg.eVsyncInv = AX_VIN_SYNC_POLARITY_HIGH,
    .tBtIntfAttr.nDataActiveMode = 0,
    .tBtIntfAttr.eSyncHeaderType = AX_VIN_BT_SYNC_HEADER_8_BYTE,
    .tBtIntfAttr.nYcOrder = 1,

    /* bt delay cfg [only external sync need cfg]*/
    // .tBtIntfAttr.tTimingBlank.nHsyncHfb =  0,
    // .tBtIntfAttr.tTimingBlank.nHsyncHact =  0,
    // .tBtIntfAttr.tTimingBlank.nHsyncHbb =  0xF4,
    // .tBtIntfAttr.tTimingBlank.nVsyncVfb =  0x04,
    // .tBtIntfAttr.tTimingBlank.nVsyncVact =  0,
    // .tBtIntfAttr.tTimingBlank.nVsyncVbb =  0x10,

    /* bt sync code cfg [only internal sync need cfg]*/
    .tBtIntfAttr.tBtSyncCode[0].nInvSavMask = 0xFF,
    .tBtIntfAttr.tBtSyncCode[0].nVldSavMask = 0xFF,
    .tBtIntfAttr.tBtSyncCode[0].nInvSav = 0xAB,
    .tBtIntfAttr.tBtSyncCode[0].nVldSav = 0X80,

    /* bt sync code [others bt chn]cfg [bt tdm mode need cfg]*/
    // .tBtIntfAttr.tBtSyncCode[1].nInvSavMask = 0xFF,
    // .tBtIntfAttr.tBtSyncCode[1].nVldSavMask = 0xFF,
    // .tBtIntfAttr.tBtSyncCode[1].nInvSav = 0xAB,
    // .tBtIntfAttr.tBtSyncCode[1].nVldSav = 0X80,
    // .tBtIntfAttr.tBtSyncCode[2].nInvSavMask = 0xFF,
    // .tBtIntfAttr.tBtSyncCode[2].nVldSavMask = 0xFF,
    // .tBtIntfAttr.tBtSyncCode[2].nInvSav = 0xAB,
    // .tBtIntfAttr.tBtSyncCode[2].nVldSav = 0X80,
    // .tBtIntfAttr.tBtSyncCode[3].nInvSavMask = 0xFF,
    // .tBtIntfAttr.tBtSyncCode[3].nVldSavMask = 0xFF,
    // .tBtIntfAttr.tBtSyncCode[3].nInvSav = 0xAB,
    // .tBtIntfAttr.tBtSyncCode[3].nVldSav = 0X80,

     /* bt sync mux cfg  [only external sync need cfg]*/
    .tBtIntfAttr.nBtHsyncMux = 0x01,
    .tBtIntfAttr.nBtVsyncMux = 0x00,
    .tBtIntfAttr.tTimingBlank.nVsyncVfb = 0x4,
    .tBtIntfAttr.tTimingBlank.nVsyncVbb = 0x10,
    .tBtIntfAttr.tTimingBlank.nHsyncHbb = 0xF4,

    //only support 8bit data y0~y7/c0~c7
    .tBtIntfAttr.nBtDataMux = {0x02, 0x03, 0x04, 0x05, 0x06,
                                 0x07, 0x08, 0x09},
    /* bt tdm mode chn cfg*/
    .tBtIntfAttr.eBtTdmMode = AX_VIN_BT_NORMAL_MODE,
};

AX_VIN_PIPE_ATTR_T gBT656PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 720, 480},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_YUV422_SEMIPLANAR,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
};

AX_VIN_CHN_ATTR_T gBT656Chn0Attr = {
    .nWidth = 720,
    .nHeight = 480,
    .nWidthStride = 720,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 3,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
};

AX_SNS_ATTR_T gBT1120SnsAttr = {
    .nWidth = 720,
    .nHeight = 480,
    .fFrameRate = 30.0,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_YUV422,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
};

AX_SNS_CLK_ATTR_T gBT1120SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gBT1120DevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_BT1120,
    .nRealWidth = 720,
    .nRealHeight = 480,
    .tDevImgRgn[0] = {0, 0, 720, 480},
    .tDevImgRgn[1] = {0, 0, 720, 480},
    .tDevImgRgn[2] = {0, 0, 720, 480},
    .tDevImgRgn[3] = {0, 0, 720, 480},
    .ePixelFmt = AX_FORMAT_YUV422_INTERLEAVED_UYVY,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .nConvYuv422To420En = 1,
    .nConvFactor = 2,

    /* bt param cfg */
    .tBtIntfAttr.eDataChnSel = AX_VIN_INTF_DATA_MODE_DUAL_CHN,
    .tBtIntfAttr.eSyncCtrlMode = AX_VIN_BT_CTRL_SYNC_CODE, //internal sync
    .tBtIntfAttr.tSyncCfg.eHsyncInv = AX_VIN_SYNC_POLARITY_HIGH,
    .tBtIntfAttr.tSyncCfg.eVsyncInv = AX_VIN_SYNC_POLARITY_HIGH,
    .tBtIntfAttr.nDataActiveMode = 0,
    .tBtIntfAttr.eSyncHeaderType = AX_VIN_BT_SYNC_HEADER_4_BYTE,
    .tBtIntfAttr.nYcOrder = 1,

    /* bt sync code cfg [only internal sync need cfg]*/
    .tBtIntfAttr.tBtSyncCode[0].nInvSavMask = 0xFF,
    .tBtIntfAttr.tBtSyncCode[0].nVldSavMask = 0xFF,
    .tBtIntfAttr.tBtSyncCode[0].nInvSav = 0xAB,
    .tBtIntfAttr.tBtSyncCode[0].nVldSav = 0X80,

    .tBtIntfAttr.nBtHsyncMux = 0x01,
    .tBtIntfAttr.nBtVsyncMux = 0x00,
    .tBtIntfAttr.tTimingBlank.nVsyncVfb = 0x4,
    .tBtIntfAttr.tTimingBlank.nVsyncVbb = 0x10,
    .tBtIntfAttr.tTimingBlank.nHsyncHbb = 0xF4,

    //only support 8bit data y0~y7,c0~c7
    .tBtIntfAttr.nBtDataMux = {0x08, 0x09, 0x02, 0x03, 0x04, 0x05, 0x06,0x07, //y
                                0x12, 0x13, 0x0c, 0xd, 0x0e, 0x0f, 0x10, 0x11}, //c
    /* bt tdm mode chn cfg*/
    .tBtIntfAttr.eBtTdmMode = AX_VIN_BT_NORMAL_MODE,
};

AX_VIN_PIPE_ATTR_T gBT1120PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_ISP_BYPASS_MODE,
    .tPipeImgRgn = {0, 0, 720, 480},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_YUV422_SEMIPLANAR,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
};

AX_VIN_CHN_ATTR_T gBT1120Chn0Attr = {
    .nWidth = 720,
    .nHeight = 480,
    .nWidthStride = 720,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 3,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
};

AX_MIPI_RX_ATTR_T gSc438haiMipiAttr = {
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

AX_SNS_ATTR_T gSc438haiSnsAttr = {
    .nWidth = 2688,
    .nHeight = 1520,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gSc438haiSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gSc438haiDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 2688,
    .nRealHeight = 1520,
    .tDevImgRgn[0] = {0, 0, 2688, 1520},
    .tDevImgRgn[1] = {0, 0, 2688, 1520},
    .tDevImgRgn[2] = {0, 0, 2688, 1520},
    .tDevImgRgn[3] = {0, 0, 2688, 1520},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc438haiPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 2688, 1520},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc438haiChn0Attr = {
    .nWidth = 2688,
    .nHeight = 1520,
    .nWidthStride = 2688,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 10},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_MIPI_RX_ATTR_T gSc223apMipiAttr = {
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

AX_SNS_ATTR_T gSc223apSnsAttr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gSc223apSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gSc223apDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 1920,
    .nRealHeight = 1080,
    .tDevImgRgn[0] = {0, 0, 1920, 1080},
    .tDevImgRgn[1] = {0, 0, 1920, 1080},
    .tDevImgRgn[2] = {0, 0, 1920, 1080},
    .tDevImgRgn[3] = {0, 0, 1920, 1080},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc223apPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 1920, 1080},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc223apChn0Attr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .nWidthStride = 1920,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 10},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_MIPI_RX_ATTR_T gSc835haiMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_2,
    .nDataRate =  1350,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gSc835haiSnsAttr = {
    .nWidth = 3840,
    .nHeight = 2160,
    .fFrameRate = 20,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gSc835haiSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gSc835haiDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 3840,
    .nRealHeight = 2160,
    .tDevImgRgn[0] = {0, 0, 3840, 2160},
    .tDevImgRgn[1] = {0, 0, 3840, 2160},
    .tDevImgRgn[2] = {0, 0, 3840, 2160},
    .tDevImgRgn[3] = {0, 0, 3840, 2160},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc835haiPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 3840, 2160},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc835haiChn0Attr = {
    .nWidth = 3840,
    .nHeight = 2160,
    .nWidthStride = 3840,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 4}, //4K compress level=10, have problem;
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_MIPI_RX_ATTR_T gSc5338MipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_2,
    .nDataRate =  792,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gSc5338SnsAttr = {
    .nWidth = 2880,
    .nHeight = 1620,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gSc5338SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gSc5338DevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 2880,
    .nRealHeight = 1620,
    .tDevImgRgn[0] = {0, 0, 2880, 1620},
    .tDevImgRgn[1] = {0, 0, 2880, 1620},
    .tDevImgRgn[2] = {0, 0, 2880, 1620},
    .tDevImgRgn[3] = {0, 0, 2880, 1620},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc5338PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 2880, 1620},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc5338Chn0Attr = {
    .nWidth = 2880,
    .nHeight = 1620,
    .nWidthStride = 2944,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 4},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_MIPI_RX_ATTR_T gMis20s1MipiAttr = {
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

AX_SNS_ATTR_T gMis20s1SnsAttr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .fFrameRate = 60,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW12,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    .nSettingIndex = 7,
    .eMasterSlaveSel = AX_SNS_SYNC_SLAVE,
};

AX_SNS_CLK_ATTR_T gMis20s1SnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_27M,
};

AX_VIN_DEV_ATTR_T gMis20s1DevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 1920,
    .nRealHeight = 1080,
    .tDevImgRgn[0] = {0, 0, 1920, 1080},
    .tDevImgRgn[1] = {0, 0, 1920, 1080},
    .tDevImgRgn[2] = {0, 0, 1920, 1080},
    .tDevImgRgn[3] = {0, 0, 1920, 1080},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gMis20s1PipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 1920, 1080},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_12BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gMis20s1Chn0Attr = {
    .nWidth = 1920,
    .nHeight = 1080,
    .nWidthStride = 1920,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 10},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_MIPI_RX_ATTR_T gSc533haiMipiAttr = {
    .ePhyMode = AX_MIPI_PHY_TYPE_DPHY,
    .eLaneNum = AX_MIPI_DATA_LANE_4,
    .nDataRate =  486,
    .nDataLaneMap[0] = 0,
    .nDataLaneMap[1] = 1,
    .nDataLaneMap[2] = 3,
    .nDataLaneMap[3] = 4,
    .nClkLane[0]     = 2,
    .nClkLane[1]     = 5,
};

AX_SNS_ATTR_T gSc533haiSnsAttr = {
    .nWidth = 2880,
    .nHeight = 1620,
    .fFrameRate = 30,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eRawType = AX_RT_RAW10,
    .eBayerPattern = AX_BP_RGGB,
    .bTestPatternEnable = AX_FALSE,
    // .nSettingIndex = 12,
};

AX_SNS_CLK_ATTR_T gSc533haiSnsClkAttr = {
    .nSnsClkIdx = 0,
    .eSnsClkRate = AX_SNS_CLK_24M,
};

AX_VIN_DEV_ATTR_T gSc533haiDevAttr = {
    .bImgDataEnable = AX_TRUE,
    .bNonImgDataEnable = AX_FALSE,
    .eDevMode = AX_VIN_DEV_ONLINE,
    .eSnsIntfType = AX_SNS_INTF_TYPE_MIPI_RAW,
    .nRealWidth = 2880,
    .nRealHeight = 1620,
    .tDevImgRgn[0] = {0, 0, 2880, 1620},
    .tDevImgRgn[1] = {0, 0, 2880, 1620},
    .tDevImgRgn[2] = {0, 0, 2880, 1620},
    .tDevImgRgn[3] = {0, 0, 2880, 1620},

    /* When users transfer special data, they need to configure VC&DT for szImgVc/szImgDt/szInfoVc/szInfoDt */
    //.tMipiIntfAttr.szImgVc[0] = 0,
    //.tMipiIntfAttr.szImgDt[0] = MIPI_CSI_DT_RAW10,
    //.tMipiIntfAttr.szImgVc[1] = 1,
    //.tMipiIntfAttr.szImgDt[1] = MIPI_CSI_DT_RAW10,

    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eBayerPattern = AX_BP_RGGB,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .eSnsOutputMode = AX_SNS_NORMAL,
    .tCompressInfo = {AX_COMPRESS_MODE_NONE, 0},
    .tFrameRateCtrl= {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_PIPE_ATTR_T gSc533haiPipeAttr = {
    .ePipeWorkMode = AX_VIN_PIPE_NORMAL_MODE1,
    .tPipeImgRgn = {0, 0, 2880, 1620},
    .eBayerPattern = AX_BP_RGGB,
    .ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED,
    .eSnsMode = AX_SNS_LINEAR_MODE,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 0},
    .tNrAttr = {{0, {AX_COMPRESS_MODE_LOSSLESS, 0}}, {0, {AX_COMPRESS_MODE_LOSSY, 0}}},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};

AX_VIN_CHN_ATTR_T gSc533haiChn0Attr = {
    .nWidth = 2880,
    .nHeight = 1620,
    .nWidthStride = 2944,
    .eImgFormat = AX_FORMAT_YUV420_SEMIPLANAR,
    .nDepth = 1,
    .tCompressInfo = {AX_COMPRESS_MODE_LOSSY, 4},
    .tFrameRateCtrl = {AX_INVALID_FRMRATE, AX_INVALID_FRMRATE},
};
#endif //_COMMON_CONFIG_H__
