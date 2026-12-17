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
 * @file    com_imu_inf.h
 * @brief   IMU driver interface layer (L4 common support layer).
 *
 * This is the interface between the application and the IMU kernel drivers: it
 * opens the character device, drives the capture mode (single frame / IRQ /
 * FIFO) and converts raw samples into COM_IMU_FRAME_T. Upper layers
 * (media_imu) only see the com_imu_inf_* API below.
 *
 * Design goals:
 *   1. Generality: abstract 'start - capture - exit' into a unified interface, hiding differences in device nodes,
 *      data formats, timestamp units, and range conversion among chips such as SCS3302 / BMI088 / ICM45686;
 *   2. Multiple instances: all state lives on the handle (COM_IMU_HANDLE), with no global variables, so one process
 *      can create multiple IMUs (different chips or multiple units of the same chip) without interference;
 *   3. Decoupling: depends only on libc + Linux character device interfaces (open/poll/read/ioctl) and the basic
 *      types/log macros of com_define.h, without referencing business modules such as media/sdk_hal;
 *   4. Unified timestamps: microseconds / nanoseconds / Timer64 ticks from each driver are normalized to microseconds in this layer,
 *      and the BMI088 interrupt mode directly uses the global PTS from the driver (microseconds, same domain as video PTS);
 *      status bits mark the conversion source so upper layers can judge timestamp precision;
 *   5. Observability: each instance keeps read counts, frame counts, timeouts, and error counts for upper-layer health checks.
 *
 * Usage (typical three steps):
 *   COM_IMU_ATTR_T stAttr;
 *   COM_IMU_HANDLE hImu = NULL;
 *   com_imu_inf_attr_init(&stAttr, COM_IMU_TYPE_SCS3302);     // fill default node/range/timestamp unit
 *   if (APP_SUCCESS != com_imu_inf_create(&stAttr, &hImu)) {  // open the device
 *       return;
 *   }
 *   com_imu_inf_start(hImu);                                  // start capture
 *   while (...) {
 *       COM_IMU_FRAME_T astFrames[16];
 *       int n = com_imu_inf_read(hImu, astFrames, 16, 1000); // block for at most 1000ms
 *       ...
 *   }
 *   com_imu_inf_stop(hImu);
 *   com_imu_inf_destroy(hImu);                              // close the device
 *
 * Note: a single handle is not thread-safe; for multi-threaded reads, use a separate handle per thread.
 */

#ifndef __COM_IMU_H__
#define __COM_IMU_H__

#include "com_define.h"
#include <sys/ioctl.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * Macro definitions
 *============================================================================*/
#define COM_IMU_FRAME_MAX        128        /* Maximum frames returned by a single com_imu_inf_read; excess is dropped this round */
#define COM_IMU_PATH_MAX         64         /* Maximum device node path length (including the trailing '\0') */
#define COM_IMU_DEFAULT_TICK_HZ  24000000U  /* Platform Timer64 frequency: 24 MHz, used for raw tick -> microsecond conversion */

/*
 * Frame status bits: tell the upper layer how trustworthy the frame data is in time/synchronization terms.
 * The low 8 bits are reserved for driver passthrough (for example, SCS3302 uses bit0 to indicate the frame carries a DEN timestamp);
 * this layer starts at bit16 to avoid conflicting with chip driver status definitions.
 */
#define COM_IMU_STATUS_BATCH_TS  (1U << 16) /* Timestamp is the 'whole batch read time'; multiple frames in the same batch share one timestamp */
#define COM_IMU_STATUS_TS_NS     (1U << 17) /* The driver's raw timestamp is nanoseconds and has been converted to microseconds by this layer */
#define COM_IMU_STATUS_TS_TICK   (1U << 18) /* The driver's raw timestamp is Timer64 ticks and has been converted to microseconds by this layer */
#define COM_IMU_STATUS_DEN       (1U << 19) /* This layer detected the DEN (FSIN/frame sync) flag reported by the driver */
#define COM_IMU_STATUS_TS_IRQ    (1U << 20) /* Timestamp is the capture time in the DRDY interrupt top half (same domain as video PTS, in microseconds) */
#define COM_IMU_STATUS_TS_FIFO   (1U << 21) /* Timestamp comes from FIFO samples; ACC/GYR have been paired by timestamp */
#define COM_IMU_STATUS_RAW_ACC   (1U << 22) /* Diagnostic mode (READ_DATA_OUT_IMD): this frame contains only ACC samples, unpaired */
#define COM_IMU_STATUS_RAW_GYR   (1U << 23) /* Diagnostic mode (READ_DATA_OUT_IMD): this frame contains only GYR samples, unpaired */

/*==============================================================================
 * Enumeration definitions
 *============================================================================*/

/**
 * @brief IMU chip type (one-to-one with ini [IMU] chip_type).
 *
 * Values:
 *   1 = SCS3302
 *   2 = BMI088
 *   3 = ICM45686
 *   0 = NONE, a reserved value that must not be used as a valid chip type.
 *
 * When adding a chip, append the enum value before BUTT and add one ops row in g_astImuOps[] of com_imu_inf.c.
 *
 * @note This value is also used as the ops table index, so the order must not be changed casually; the existing values 1/2/3 are
 *       referenced directly by ini [IMU] chip_type and must remain unchanged, otherwise all existing ini files break.
 */
typedef enum {
    COM_IMU_TYPE_NONE = 0,      /* Reserved: unspecified chip */
    COM_IMU_TYPE_SCS3302 = 1,   /* SCS3302TR, SPI, /dev/ax_scs3302 */
    COM_IMU_TYPE_BMI088 = 2,    /* BMI-088, SPI/I2C, /dev/ax_imu */
    COM_IMU_TYPE_ICM45686 = 3,  /* ICM-45686, SPI, /dev/ax_imu */
    COM_IMU_TYPE_BUTT           /* Invalid/end marker; must not be passed as a valid chip type */
} COM_IMU_TYPE_E;

/**
 * @brief Capture method (one-to-one with ini [IMU] mode).
 *
 * The default method (mode=0) is decided by the chip adapter (SCS3302 uses read, BMI088 uses legacy ioctl,
 * ICM45686 uses poll + read on the DRDY interrupt sample stream).
 * All models support IRQ and FIFO; the concrete implementation is interpreted by the chip adapter:
 *   mode=1 (IRQ) : each DRDY interrupt produces one single-channel sample (type=ACC/GYR), paired in arrival order;
 *   mode=2 (FIFO): read single-channel samples from the FIFO in batches, separate by type, and pair by timestamp.
 * BMI088 has independent implementations for both methods; other chips currently use their own read/FIFO batch implementations.
 */
typedef enum {
    COM_IMU_MODE_DEFAULT = 0,   /* Chip default capture method */
    COM_IMU_MODE_IRQ     = 1,   /* BMI088 DRDY interrupt: poll + single-sample read, paired in arrival order */
    COM_IMU_MODE_FIFO    = 2,   /* BMI088 FIFO: batch read single-channel samples, separate by type, pair by timestamp */
    COM_IMU_MODE_BUTT           /* Invalid/end marker */
} COM_IMU_MODE_E;

/*==============================================================================
 * Structure definitions
 *============================================================================*/

/**
 * @brief IMU creation attributes. Call com_imu_inf_attr_init() to fill defaults, then override as needed.
 *
 * A zero/empty field means 'use the chip default', making it easy to get started.
 *
 * @note szDevPath holds at most COM_IMU_PATH_MAX - 1 characters plus the trailing '\0'; longer values are truncated;
 *       the encoding of the two ODR fields is defined by each chip driver; this layer only passes them through and does no level mapping.
 */
typedef struct {
    COM_IMU_TYPE_E eType;                   /* Chip type, which determines the adapter used */
    COM_IMU_MODE_E eMode;                   /* Capture method; BMI088 supports IRQ/FIFO, other chips ignore it */
    char szDevPath[COM_IMU_PATH_MAX];       /* Device node path; an empty string means the chip default node */
    APP_S32 nAccOdrReg;                     /* Accelerometer ODR register value; <0 means leave unchanged (keep the driver default) */
    APP_S32 nGyrOdrReg;                     /* Gyroscope ODR register value; <0 means leave unchanged (keep the driver default) */
    APP_F32 fAccScale;                        /* Conversion factor from raw acceleration to g; <=0 uses the chip default */
    APP_F32 fGyrScale;                        /* Conversion factor from raw gyroscope to dps; <=0 uses the chip default */
    APP_U32 u32TsTickHz;                   /* Timestamp unit: 0=driver already reports microseconds; >0=raw ticks converted at this frequency */
} COM_IMU_ATTR_T;

/**
 * @brief A unified IMU frame.
 *
 * Provides both 'raw values' and 'physical quantities': raw values make it easy to compare with the datasheet and perform calibration;
 * physical quantities are directly usable by upper-layer algorithms. Units are unified as g / dps / degrees Celsius.
 *
 * @note The low 8 bits of u32Status are passed through from the driver; bit16 and above are this layer's status bits (see COM_IMU_STATUS_*);
 *       u64PtsUs has been normalized to microseconds, but frames in the same batch read share a timestamp; precision is determined by the status bits.
 */
typedef struct {
    APP_U64 u64PtsUs;                      /* Unified timestamp in microseconds, same reference as video PTS (Timer64 domain) */
    APP_U64 u64AccPtsUs;                   /* ACC DRDY timestamp (IRQ/FIFO: the raw per-axis instant; chips/two-interface paths
                                           * without per-axis stamps: same value as u64PtsUs) */
    APP_U64 u64GyrPtsUs;                   /* GYR DRDY timestamp, same convention as u64AccPtsUs */
    APP_U32 u32Seq;                        /* Frame sequence number maintained by this layer, monotonically increasing from 1 */
    APP_U32 u32Status;                     /* Status bits, see COM_IMU_STATUS_* */
    APP_S16  s16AccX;                       /* Raw accelerometer X ADC value */
    APP_S16  s16AccY;                       /* Raw accelerometer Y ADC value */
    APP_S16  s16AccZ;                       /* Raw accelerometer Z ADC value */
    APP_S16  s16GyrX;                       /* Raw gyroscope X ADC value */
    APP_S16  s16GyrY;                       /* Raw gyroscope Y ADC value */
    APP_S16  s16GyrZ;                       /* Raw gyroscope Z ADC value */
    APP_S16  s16TempCenti;                  /* Temperature in units of 0.01 degrees Celsius */
    APP_F32    fAccX;                         /* Acceleration X in g */
    APP_F32    fAccY;                         /* Acceleration Y in g */
    APP_F32    fAccZ;                         /* Acceleration Z in g */
    APP_F32    fGyrX;                         /* Angular velocity X in dps (degrees/second) */
    APP_F32    fGyrY;                         /* Angular velocity Y in dps */
    APP_F32    fGyrZ;                         /* Angular velocity Z in dps */
    APP_F32    fTempC;                        /* Temperature in degrees Celsius */
} COM_IMU_FRAME_T;

/**
 * @brief Raw per-axis PTS period statistics (IRQ mode).
 *
 * Measured on the samples the driver delivers, BEFORE pairing: a surplus ACC sample that
 * pairing drops still contributes its period here. Reporting output-frame periods instead
 * would show one 2x gap each time a surplus sample is dropped, which looks like a sampling
 * glitch although the sensor timing is fine.
 */
typedef struct {
    APP_U32 u32MinUs;                      /* Current window minimum period */
    APP_U32 u32MaxUs;                      /* Current window maximum period */
    APP_U32 u32LastUs;                     /* Latest period (current value) */
    APP_U32 u32Samples;                    /* Period samples in the current window */
    APP_U32 u32LastMinUs;                  /* Last completed window minimum */
    APP_U32 u32LastMaxUs;                  /* Last completed window maximum */
    APP_U32 u32LastCount;                  /* Samples in the last completed window */
} COM_IMU_PTS_PERIOD_T;

/* Per-axis PTS window size: 4000 samples (~10 s at 400 Hz), then the counters reset. */
#define COM_IMU_PTS_PERIOD_WINDOW   4000U

/**
 * @brief Statistics of this layer (independent of the specific driver, for upper-layer health checks).
 *
 * @note Cleared by com_imu_inf_start and accumulated by com_imu_inf_read.
 */
typedef struct {
    APP_U64 u64Frames;                     /* Cumulative number of valid frames output */
    APP_U64 u64ReadCalls;                  /* Cumulative number of com_imu_inf_read calls */
    APP_U64 u64Timeouts;                   /* Cumulative timeout count (poll timeout or driver returned EAGAIN) */
    APP_U64 u64Errors;                     /* Cumulative read/parse error count */
    /* Distribution of frames returned by a single com_imu_inf_read (nRet): distinguishes 'per-frame' from 'batch' returns */
    APP_U32 u32LastBatch;                  /* Number of frames returned by the last successful read */
    APP_U32 u32MaxBatch;                   /* Maximum frames returned by a single read at runtime */
    APP_U64 u64Batch1;                     /* Count of nRet == 1 */
    APP_U64 u64Batch2To4;                  /* Count of nRet in [2, 4] */
    APP_U64 u64Batch5To8;                  /* Count of nRet in [5, 8] */
    APP_U64 u64BatchGt8;                   /* Count of nRet > 8 */
    APP_U32 u32AccOdrHz;                   /* BMI088 driver ACC ODR from GET_STATS; 0 = unknown/not queried */
    APP_U32 u32GyrOdrHz;                   /* BMI088 driver GYRO ODR from GET_STATS; 0 = unknown/not queried */
    APP_U64 u64IrqPairDrops;               /* IRQ mode: samples dropped by the ACC/GYR pairing window */
    APP_U32 u32IrqPairDeltaMaxUs;          /* IRQ mode: largest |ACC PTS - GYR PTS| among the output pairs */
    APP_U32 u32IrqPairDeltaLastUs;         /* IRQ mode: |ACC PTS - GYR PTS| of the latest output pair */
    COM_IMU_PTS_PERIOD_T stAccPeriod;     /* IRQ mode: raw ACC PTS period (before pairing) */
    COM_IMU_PTS_PERIOD_T stGyrPeriod;     /* IRQ mode: raw GYR PTS period (before pairing) */
    APP_U64 u64ZeroAccFrames;              /* IRQ mode: frames filtered because ACC was all zero */
    APP_U64 u64ZeroGyrFrames;              /* IRQ mode: paired samples with GYR all zero (observed) */
    APP_U64 u64ZeroFilteredFrames;         /* IRQ mode: frames filtered because BOTH ACC and GYR were zero */
    APP_U64 u64OdrInvalidFrames;           /* Frames filtered because GET_STATS returned a zero ODR */
    APP_U32 u32IrqMatchTolUs;              /* IRQ pairing tolerance in microseconds (1.5 sample periods) */
    APP_U32 u32OdrQueried;                 /* 1 = GET_STATS query succeeded */
    APP_U32 u32OdrValid;                   /* 1 = queried and both ODRs are non-zero */
    /* BMI088 driver kfifo (kernel ring) health. The driver drops the OLDEST sample when the ring is
     * full, i.e. the reader fell behind; these are driver-side losses, distinct from pairing drops. */
    APP_U64 u64FifoDrops;                  /* BMI088 driver kfifo samples dropped (ring full) */
    APP_U32 u32FifoLen;                    /* Current driver kfifo occupancy */
    APP_U32 u32FifoCapacity;               /* Driver kfifo capacity in samples */
    APP_BOOL bFifoStatsValid;              /* 1 = driver kfifo fields above came from a successful query */
} COM_IMU_STATS_T;

/**
 * @brief IMU handle: opaque pointer.
 *
 * One IMU chip occupies one handle; the handle internally holds that instance's fd, range, timestamp configuration, and statistics.
 * When multiple IMUs exist in the system, the media layer creates multiple handles and manages them separately; handles share nothing;
 * a single handle is not thread-safe, and multi-threaded reads require separate handles.
 */
typedef void *COM_IMU_HANDLE;

/*==============================================================================
 * Internal types and macros (centrally defined for use by com_imu_inf.c)
 *
 * These are driver ABI / adapter internal structures that normal callers do not need to use directly; they are placed in the header
 * for easier maintenance of structures and macro definitions. Structure layouts must match the kernel driver byte for byte.
 *============================================================================*/

/* SCS3302: /dev/ax_scs3302, read() returns one frame at a time;
 * in the latest ext_drv version timestamp is in microseconds, while older in-kernel versions use raw Timer64 ticks. */
struct com_imu_scs3302_frame {
    APP_U64 u64Timestamp;                  /* Driver timestamp: microseconds or raw ticks, determined by the attribute u32TsTickHz */
    APP_U32 u32Seq;                        /* Driver-side frame sequence number */
    APP_U32 u32Status;                     /* Driver status bits, bit0 = the frame carries a DEN timestamp */
    APP_S16 s16GyroX;                      /* Raw gyroscope X value */
    APP_S16 s16GyroY;                      /* Raw gyroscope Y value */
    APP_S16 s16GyroZ;                      /* Raw gyroscope Z value */
    APP_S16 s16AccX;                       /* Raw accelerometer X value */
    APP_S16 s16AccY;                       /* Raw accelerometer Y value */
    APP_S16 s16AccZ;                       /* Raw accelerometer Z value */
    APP_S16 s16TempCenti;                  /* Temperature, 0.01 degrees Celsius */
    APP_S16 s16Reserved0;                  /* Reserved */
    APP_S16 s16Reserved1;                  /* Reserved */
};

/* ODR configuration structure shared by SCS3302 / BMI088: two 32-bit raw register values */
struct com_imu_odr_cfg {
    APP_U32 u32AccOdr;                     /* Accelerometer ODR register value */
    APP_U32 u32GyrOdr;                     /* Gyroscope ODR / bandwidth register value */
};

/* SCS3302 ioctl numbers: only SET_ODR is used; frame data goes through read() to avoid ioctl structure size drift */
#define COM_IMU_IOC_MAGIC       'B'
#define COM_IMU_IOC_SET_ODR     _IOW(COM_IMU_IOC_MAGIC, 0x05, struct com_imu_odr_cfg)

/* BMI088: /dev/ax_imu.
 * The driver provides two user-space interfaces:
 *   1. legacy: ioctl GET_FRAME synchronously reads a pair of ACC+GYR, with the timestamp at the midpoint of the transaction (microseconds, global PTS domain);
 *   2. IRQ   : the top half of each DRDY interrupt timestamps, the bottom half reads over SPI and pushes to the FIFO;
 *              user space poll + read fetches one single-channel sample each time (32 bytes, timestamp also in the microsecond PTS domain).
 * The timestamp units of both interfaces are the same: the global PTS returned by ax_sys_get_current_us(). */
struct com_imu_bmi088_frame {
    APP_U64 u64TimestampUs;                /* Global PTS timestamp in microseconds */
    APP_U32 u32Seq;                        /* Frame sequence number */
    APP_U32 u32Status;                     /* Status bits */
    APP_S16 s16GyroX;                      /* Raw gyroscope X value */
    APP_S16 s16GyroY;                      /* Raw gyroscope Y value */
    APP_S16 s16GyroZ;                      /* Raw gyroscope Z value */
    APP_S16 s16AccX;                       /* Raw accelerometer X value */
    APP_S16 s16AccY;                       /* Raw accelerometer Y value */
    APP_S16 s16AccZ;                       /* Raw accelerometer Z value */
    APP_S16 s16TempCenti;                  /* Temperature, 0.01 degrees Celsius */
    APP_S16 s16Reserved0;                  /* Reserved */
    APP_S16 s16Reserved1;                  /* Reserved */
};
#define COM_IMU_BMI088_IOC_GET_FRAME _IOR(COM_IMU_IOC_MAGIC, 0x01, struct com_imu_bmi088_frame)

/* BMI088 driver runtime statistics (BMI088_IOC_GET_STATS). The effective ODR register fields are
 * the reliable sample-rate source for the IRQ path; the layout must match axera_bmi088_spi.c. */
struct com_imu_bmi088_stats {
    APP_U64 u64AccIrqCount;                /* Accelerometer DRDY interrupt count */
    APP_U64 u64GyrIrqCount;                /* Gyroscope DRDY interrupt count */
    APP_U64 u64AccThreadTotalTicks;        /* Accelerometer thread accumulated ticks */
    APP_U64 u64AccThreadMaxTicks;          /* Accelerometer thread worst-case ticks */
    APP_U64 u64GyrThreadTotalTicks;        /* Gyroscope thread accumulated ticks */
    APP_U64 u64GyrThreadMaxTicks;          /* Gyroscope thread worst-case ticks */
    APP_U64 u64ReadErrors;                 /* SPI read failures in thread context */
    APP_U64 u64FifoDrops;                  /* Samples dropped because the ring was full */
    APP_U32 u32FifoLen;                    /* Current ring occupancy */
    APP_U32 u32FifoCapacity;               /* Ring capacity in samples */
    APP_U32 u32AccOdrReg;                  /* Current ACC_CONF ODR field */
    APP_U32 u32GyrBwReg;                   /* Current GYRO_BANDWIDTH value */
};
#define COM_IMU_BMI088_IOC_GET_STATS _IOR(COM_IMU_IOC_MAGIC, 0x03, struct com_imu_bmi088_stats)

/* BMI088 real output data rates in micro-Hz (BMI088_IOC_GET_RATES). Reports the true rate for both
 * IRQ and FIFO modes (the driver derives it from the programmed acc_odr / gyr_bw); layout must match
 * struct bmi088_rate_cfg in axera_bmi088_spi.c. The older GET_STATS register-code path is a LEGACY
 * fallback kept only for AXPs whose driver predates this ioctl (see com_imu_inf_bmi088_open). */
struct com_imu_bmi088_rate_cfg {
    APP_U64 u64AccOdrUhz;                  /* Real ACC ODR in micro-Hz (e.g. 400 Hz = 400000000) */
    APP_U64 u64GyrOdrUhz;                  /* Real GYR ODR in micro-Hz */
};
#define COM_IMU_BMI088_IOC_GET_RATES _IOR(COM_IMU_IOC_MAGIC, 0x0a, struct com_imu_bmi088_rate_cfg)

/* BMI088 interrupt/FIFO mode: single-channel sample (v2); acc / gyr each carry their own DRDY timestamp */
struct com_imu_bmi088_sample_v2 {
    APP_U64 u64TimestampUs;                /* Global PTS timestamp in microseconds */
    APP_U32 u32Seq;                        /* Monotonically increasing sample sequence number */
    APP_U32 u32Type;                       /* 0=accelerometer 1=gyroscope */
    APP_S16 s16X;                          /* Raw X axis value */
    APP_S16 s16Y;                          /* Raw Y axis value */
    APP_S16 s16Z;                          /* Raw Z axis value */
    APP_S16 s16TempCenti;                  /* Temperature, 0.01 degrees Celsius (valid only for accelerometer samples) */
    APP_S16 s16Reserved[3];                /* Reserved */
};
#define COM_IMU_BMI088_SAMPLE_TYPE_ACCEL    0U
#define COM_IMU_BMI088_SAMPLE_TYPE_GYRO     1U

/* BMI088 FIFO mode: maximum samples per batch read, unpaired samples cached across batches,
 * and the ACC/GYR timestamp pairing tolerance (microseconds). At 200Hz the sample interval is 5ms, and the
 * phase difference between the two DRDY signals is usually within one sampling period; a 3ms tolerance covers normal jitter without cross-period mismatches. */
#define COM_IMU_FIFO_BATCH_MAX        64
/* Fixed per-axis unpaired-sample cache for FIFO mode, unified with the IRQ queue depth. A fixed
 * 128 (0.32 s at 400 Hz) covers one frame of single-axis samples many times over and removes the
 * runtime ODR/fps-dependent sizing; ACC and GYR batches landing in separate read() calls are kept
 * without loss. */
#define COM_IMU_FIFO_PENDING_MAX      128

/* Sample buffer for a single FIFO-mode read(): holds one full batch of single-channel v2 samples */
#define COM_IMU_BMI088_FIFO_BUF_SIZE \
    (sizeof(struct com_imu_bmi088_sample_v2) * COM_IMU_FIFO_BATCH_MAX)

/* Raw samples stored per channel in FIFO mode (one each for ACC and GYR, paired by timestamp) */
typedef struct {
    APP_U64 u64TsUs;
    APP_S16 s16X;
    APP_S16 s16Y;
    APP_S16 s16Z;
    APP_S16 s16TempCenti;              /* Valid for ACC only */
} com_imu_fifo_item_t;

/* Pending per-axis samples in IRQ mode (paired by nearest timestamp).
 * Unified with the FIFO pending depth (128). IRQ reads one sample at a time; this queue only has
 * to hold samples whose partner axis has not arrived yet, so 128 (0.32 s at 400 Hz) is ample and
 * keeps a single, simple depth across both capture modes. */
#define COM_IMU_IRQ_PENDING_MAX       128
typedef struct {
    APP_U64 u64TsUs;
    APP_S16 s16X;
    APP_S16 s16Y;
    APP_S16 s16Z;
    APP_S16 s16TempCenti;              /* Valid for ACC only */
} com_imu_irq_item_t;

/* ICM45686: /dev/ax_imu (misc name ax_imu, shared with BMI088; only one chip is loaded at a time).
 * The driver produces a pair of type-tagged samples per DRDY interrupt (accelerometer first, then gyroscope, with the same timestamp),
 * cached in a kfifo; read() takes count/32 samples at a time, with a layout byte-identical to BMI088 v2 samples. */
struct com_imu_icm45686_sample {
    APP_U64 u64TimestampUs;                /* Global PTS timestamp in microseconds (captured in the DRDY interrupt top half) */
    APP_U32 u32Seq;                        /* Driver-side sample sequence number */
    APP_U32 u32Type;                       /* 0=accelerometer 1=gyroscope */
    APP_S16 s16X;                          /* Raw X axis value */
    APP_S16 s16Y;                          /* Raw Y axis value */
    APP_S16 s16Z;                          /* Raw Z axis value */
    APP_S16 s16TempCenti;                  /* Temperature, 0.01 degrees Celsius (valid only for accelerometer samples) */
    APP_S16 s16Reserved[3];                /* Reserved */
};
#define COM_IMU_ICM45686_SAMPLE_TYPE_ACCEL 0U
#define COM_IMU_ICM45686_SAMPLE_TYPE_GYRO  1U

/* ICM45686 runtime configuration: range codes acc_fs(0..4) / gyr_fs(0..8), used to convert raw values to physical quantities.
 * SET_ODR reuses the same ioctl number and struct com_imu_odr_cfg (two u32) as SCS3302/BMI088. */
struct com_imu_icm45686_conf {
    APP_U32 u32AccOdr;                     /* ODR code for ACCEL_CONFIG0 */
    APP_U32 u32GyrOdr;                     /* ODR code for GYRO_CONFIG0 */
    APP_U32 u32AccFs;                      /* ACCEL_UI_FS_SEL: 0=+-32g 1=+-16g 2=+-8g 3=+-4g 4=+-2g */
    APP_U32 u32GyrFs;                      /* GYRO_UI_FS_SEL: 0=+-4000dps ... 4=+-250 ... 8=+-15.625 */
    APP_U32 u32PwrMgmt0;                   /* Current PWR_MGMT0 value (0x0f low noise / 0x0a low power) */
};
#define COM_IMU_ICM45686_IOC_GET_CONF _IOR(COM_IMU_IOC_MAGIC, 0x09, struct com_imu_icm45686_conf)

/* Sample buffer for a single read(): holds at most COM_IMU_FRAME_MAX pairs (acc+gyr) of samples */
#define COM_IMU_ICM45686_BUF_SIZE \
    (sizeof(struct com_imu_icm45686_sample) * COM_IMU_FRAME_MAX * 2)

/* Forward declaration: the ops table references the internal context type */
typedef struct com_imu_ctx_s com_imu_ctx_t;

/**
 * @brief Adapter function set for a single chip. Adding a chip only requires implementing these three functions and adding one table row.
 */
typedef struct {
    const char *pszName;                    /* Chip name, used in logs */
    const char *pszDefPath;                 /* Default device node */
    APP_F32 fDefAccScale;                    /* Default acceleration conversion factor: raw -> g */
    APP_F32 fDefGyrScale;                    /* Default gyroscope conversion factor: raw -> dps */
    APP_U32 u32DefTickHz;                    /* Default timestamp unit: 0=microseconds, >0=convert at this tick frequency */
    APP_S32 (*pfnOpen)(com_imu_ctx_t *pstCtx);                          /* Chip-specific initialization after opening */
    APP_S32 (*pfnRead)(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                      APP_S32 nMax, APP_S32 nTimeoutMs);                 /* Read a batch/frame */
    APP_S32 (*pfnSetOdr)(com_imu_ctx_t *pstCtx, APP_S32 nAcc, APP_S32 nGyr); /* Change ODR at runtime */
} COM_IMU_OPS_T;

/**
 * @brief Complete context of one IMU instance (one handle corresponds to one instance).
 */
struct com_imu_ctx_s {
    COM_IMU_ATTR_T    stAttr;               /* Copy of the attributes supplied at creation */
    const COM_IMU_OPS_T *pstOps;            /* Adapter for this chip */
    APP_S32            nFd;                  /* Device file descriptor */
    APP_S32            bStarted;             /* Whether capture has started */
    APP_F32            fAccScale;            /* Acceleration conversion factor actually used */
    APP_F32            fGyrScale;            /* Gyroscope conversion factor actually used */
    APP_U32            u32Seq;               /* Frame sequence number maintained by this layer */
    APP_U32            u32AccOdrHz;          /* Driver ACC ODR reported by BMI088 GET_STATS (0 = unknown) */
    APP_U32            u32GyrOdrHz;          /* Driver GYRO ODR reported by BMI088 GET_STATS (0 = unknown) */
    APP_U32            u32IrqMatchTolUs;     /* IRQ pairing tolerance (1.5 x the shorter ODR period) */
    APP_BOOL           bOdrQueried;          /* GET_STATS succeeded */
    APP_BOOL           bOdrValid;            /* Queried and both ODRs are non-zero */
    APP_U64            u64IrqPairDrops;      /* Samples dropped by the pairing window */
    APP_U32            u32IrqPairDeltaMaxUs; /* Largest |ACC PTS - GYR PTS| among the output pairs */
    APP_U32            u32IrqPairDeltaLastUs;/* |ACC PTS - GYR PTS| of the latest output pair */
    APP_U64            u64ZeroAccFrames;     /* Frames filtered because ACC was all zero */
    APP_U64            u64ZeroGyrFrames;     /* Paired samples with GYR all zero (observed) */
    APP_U64            u64ZeroFilteredFrames;/* Frames filtered because BOTH ACC and GYR were zero */
    APP_U64            u64OdrInvalidFrames;  /* Frames filtered because the queried ODR was zero */
    APP_U8            *pu8ReadBuf;           /* Batch read buffer (used only by ICM45686) */
    APP_U32            u32ReadBufSize;       /* Buffer length */
    COM_IMU_STATS_T   stStats;              /* Statistics of this layer */

    /* Per-axis raw PTS period accounting, updated when a sample is queued/read (BEFORE pairing
     * drops it). Used by BOTH IRQ and FIFO for the imu_write_pts status. */
    COM_IMU_PTS_PERIOD_T stAccPeriod;
    COM_IMU_PTS_PERIOD_T stGyrPeriod;
    APP_U64            u64AccPrevPtsUs;      /* Previous raw ACC PTS (0 = none) */
    APP_U64            u64GyrPrevPtsUs;      /* Previous raw GYR PTS (0 = none) */

    /* Chip / capture-mode private sample buffers. One IMU instance runs exactly one chip in one
     * capture mode at a time, so these never coexist; share storage through a union to keep the
     * context compact and the per-chip state clearly grouped. Access as u.irq / u.fifo / u.icm. */
    union {
        struct {                                                   /* BMI088 IRQ: per-axis queues */
            com_imu_irq_item_t astAcc[COM_IMU_IRQ_PENDING_MAX];
            com_imu_irq_item_t astGyr[COM_IMU_IRQ_PENDING_MAX];
            APP_U32 u32AccCnt;                                      /* Pending ACC samples in the queue */
            APP_U32 u32GyrCnt;                                      /* Pending GYR samples in the queue */
        } irq;
        struct {                                                   /* BMI088 FIFO: cross-batch unpaired cache */
            com_imu_fifo_item_t astAcc[COM_IMU_FIFO_PENDING_MAX];
            com_imu_fifo_item_t astGyr[COM_IMU_FIFO_PENDING_MAX];
            APP_U32 u32AccCnt;                                      /* Cached unpaired ACC samples */
            APP_U32 u32GyrCnt;                                      /* Cached unpaired GYR samples */
        } fifo;
        struct {                                                   /* ICM45686: half-pair cache */
            APP_U8  u8AccValid;        /* An unpaired accelerometer sample is cached */
            APP_S16 as16Acc[3];        /* Cached raw accelerometer values */
            APP_S16 s16AccTemp;        /* Cached accelerometer temperature */
            APP_U64 u64AccTsUs;        /* DRDY timestamp of the cached ACC sample (microseconds) */
            APP_U64 u64GyrTsUs;        /* DRDY timestamp of the current GYR sample (microseconds) */
            APP_S16 as16Gyr[3];        /* Raw values of the current gyroscope sample */
        } icm;
    } u;
};

/* Log prefix: chip name, to distinguish multiple instances */
#define COM_IMU_NAME(pstCtx) \
    (((pstCtx) != NULL && (pstCtx)->pstOps != NULL) ? (pstCtx)->pstOps->pszName : "imu")

/*==============================================================================
 * Interface declarations
 *============================================================================*/

/**
 * @brief  Fill the attribute structure with the default parameters of the specified chip.
 *
 * @param  pstAttr  [out] Attributes to fill
 * @param  eType    [in]  Chip type
 *
 * @return 0 on success; -1 for invalid parameters
 *
 * @note   Defaults include the device node, range conversion factors, and timestamp unit; they can be overridden after the call.
 */
APP_S32 com_imu_inf_attr_init(COM_IMU_ATTR_T *pstAttr, COM_IMU_TYPE_E eType);

/**
 * @brief  Create one IMU instance (open the device node).
 *
 * @param  pstAttr [in]  Attributes, must be non-NULL; call com_imu_inf_attr_init() for defaults, then override.
 * @param  phImu   [out] Handle output; a valid handle is written on success and NULL on failure.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (NULL pointer, invalid chip type, insufficient memory,
 *         device open failure, or chip initialization failure)
 *
 * @note   Multiple instances can be created by repeated calls in the same process; each holds an independent fd and state and shares nothing.
 */
APP_S32 com_imu_inf_create(const COM_IMU_ATTR_T *pstAttr, COM_IMU_HANDLE *phImu);

/**
 * @brief  Start capture (the ODR supplied in the attributes takes effect, and this layer's statistics are cleared).
 *
 * @param  hImu  [in] Handle
 *
 * @return 0 on success; <0 on failure (negative errno)
 *
 * @note   For chips without a runtime ODR interface, only the state is switched and no failure is returned.
 */
APP_S32 com_imu_inf_start(COM_IMU_HANDLE hImu);

/**
 * @brief  Read IMU data (unified entry).
 *
 * @param  hImu        [in]  Handle
 * @param  pstFrames   [out] Frame array, length at least nMaxFrames
 * @param  nMaxFrames  [in]  Maximum frames to fetch this time (no more than COM_IMU_FRAME_MAX)
 * @param  nTimeoutMs  [in]  Wait timeout in milliseconds; <0 means block indefinitely
 *
 * @return >0 actual frame count; 0 timeout with no data; <0 failure (negative errno)
 *
 * @note   Batch chips (ICM45686) may return multiple frames in one read; in that case each frame in the batch has its own
 *         u64PtsUs (one pair per DRDY interrupt).
 */
APP_S32 com_imu_inf_read(COM_IMU_HANDLE hImu, COM_IMU_FRAME_T *pstFrames, APP_S32 nMaxFrames,
                     APP_S32 nTimeoutMs);

/**
 * @brief  Change the ODR at runtime.
 *
 * @param  hImu      [in] Handle
 * @param  nAccOdr   [in] Raw accelerometer ODR register value
 * @param  nGyrOdr   [in] Raw gyroscope ODR register value
 *
 * @return 0 on success; <0 on failure (-ENOTSUP means the chip/driver does not support runtime changes)
 *
 * @note   Passing a negative value for either parameter leaves that item unchanged; register values are passed directly to the driver,
 *         and this layer performs no range checking; invalid levels are rejected by the driver itself.
 */
APP_S32 com_imu_inf_set_odr(COM_IMU_HANDLE hImu, APP_S32 nAccOdr, APP_S32 nGyrOdr);

/**
 * @brief  Get this layer's statistics.
 *
 * @param  hImu      [in]  Handle
 * @param  pstStats  [out] Statistics result
 *
 * @return 0 on success; <0 on failure
 *
 * @note   The whole structure is assigned at once without locking, so the result is an approximate snapshot at one moment;
 *         the caller must serialize when strict consistency with reads in other threads is required.
 */
APP_S32 com_imu_inf_get_stats(COM_IMU_HANDLE hImu, COM_IMU_STATS_T *pstStats);

/**
 * @brief  Clear this layer's statistics.
 *
 * @param  hImu  [in] Handle
 *
 * @return 0 on success; <0 on failure
 *
 * @note   Clears only the statistics counters; does not roll back the frame sequence number or change the running state.
 */
APP_S32 com_imu_inf_clr_stats(COM_IMU_HANDLE hImu);

/**
 * @brief  Stop capture (only switches state, does not close the device).
 *
 * @param  hImu  [in] Handle
 *
 * @return 0 on success; <0 on failure
 *
 * @note   Only switches the running flag; does not drain the driver FIFO or close the fd, and capture can be resumed by calling com_imu_inf_start again.
 */
APP_S32 com_imu_inf_stop(COM_IMU_HANDLE hImu);

/**
 * @brief  Destroy the instance and close the device node.
 *
 * @param  hImu  [in] Handle; returns success directly when NULL
 *
 * @return 0 on success; <0 on failure
 *
 * @note   Internally calls com_imu_inf_stop first, then closes / releases resources; returns success directly when hImu is NULL,
 *         so cleanup code need not check for NULL. Note that the same non-NULL handle can be destroyed only once and becomes invalid afterwards.
 */
APP_S32 com_imu_inf_destroy(COM_IMU_HANDLE hImu);

/**
 * @brief  Convert the chip type to a readable string for logging.
 *
 * @param  eType  [in] Chip type
 *
 * @return A constant string; invalid types return "unknown"
 */
const char *com_imu_inf_type_str(COM_IMU_TYPE_E eType);

#ifdef __cplusplus
}
#endif

#endif /* __COM_IMU_H__ */
