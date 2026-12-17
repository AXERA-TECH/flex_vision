# AX650 platform build settings, included by Makefile.dynamic.
# Only chip-specific sources, include paths and libraries belong here.

PLATFORM_DEFINES	:= -DPLATFORM_AX650
PLATFORM_DEFINES	+= -DAPP_PLATFORM_NAME=\"ax650\"
# Array sizes of the SDK-neutral L4 headers (must match PLAT_MAX_CAMERA_NUM /
# PLAT_MAX_VIN_CHN_NUM in platform_caps.h). APP_MAX_VENC_CHN_NUM is the VENC hardware
# ceiling of the chip (AX_MAX_VENC_CHN_NUM / MAX_VENC_CHN_NUM in the SDK's ax_venc_comm.h).
PLATFORM_DEFINES	+= -DAPP_MAX_CAMERA_NUM=8 -DAPP_MAX_VIN_CHN_NUM=16 -DAPP_MAX_VENC_CHN_NUM=64
PLATFORM_COMMON_DIR	:= $(SRC_PATH)/sdk_hal/common_sdk_hal/ax650

PLATFORM_CINCLUDE	:= -I$(SRC_TCM_PATH) -I$(SRC_VSYNC_PATH)

# GDC Work stereo depth (libax_stereo) and the SerDes board profiles (libax_serdes).
# TCM sync source (ax_ftc.ko) and 1-PWM-to-N sync (ax_vsync_ctrl.ko)
PLATFORM_SRCS		+= $(SRC_TCM_PATH)/common_tcm.c
PLATFORM_SRCS		+= $(SRC_VSYNC_PATH)/vsync_ctrl.c

PLATFORM_CLIB		:= -lax_sys
PLATFORM_CLIB		+= -lax_mipi
PLATFORM_CLIB		+= -lax_proton
PLATFORM_CLIB		+= -lax_serdes
PLATFORM_CLIB		+= -lax_engine
PLATFORM_CLIB		+= -lax_3a
PLATFORM_CLIB		+= -lax_ivps
PLATFORM_CLIB		+= -lax_venc
PLATFORM_CLIB		+= -lax_stereo
PLATFORM_CLIB		+= -lax_dsp
PLATFORM_CLIB		+= -lax_dsp_cv
PLATFORM_CLIB		+= -lax_skel
PLATFORM_CLIB		+= -lax_ives
PLATFORM_CLIB		+= -lax_avs
PLATFORM_CLIB		+= -lax_avscali
PLATFORM_CLIB		+= -lax_nt_ctrl
PLATFORM_CLIB		+= -lax_nt_stream
PLATFORM_CLIB		+= -lax_audio
PLATFORM_CLIB		+= -lax_audio_3a

PLATFORM_THIRD_PARTY_CLIB := -L$(HOME_PATH)/third-party/fdk-aac/lib -lfdk-aac
PLATFORM_THIRD_PARTY_CLIB += -L$(HOME_PATH)/third-party/opus/lib -lopus
PLATFORM_THIRD_PARTY_CLIB += -L$(HOME_PATH)/third-party/tinyalsa/lib -ltinyalsa
PLATFORM_THIRD_PARTY_CLIB += -L$(HOME_PATH)/third-party/libsamplerate/lib -lsamplerate
PLATFORM_THIRD_PARTY_CLIB += -L$(HOME_PATH)/third-party/libexif/lib -lexif
# libax_avscali.so depends on the OpenSSL MD5 interface, so keep ssl/crypto here
PLATFORM_THIRD_PARTY_CLIB += -L$(SSL_PATH)/lib -lssl -lcrypto
# Runtime ini files installed to /opt/etc
PLATFORM_INSTALL_ETC	:= $(CUR_PATH)/data/ini/ax650/cfg_og02c10_8cam_2lan.ini \
			   $(CUR_PATH)/data/ini/ax650/cfg_og02c10_serdes_4cam.ini \
			   $(CUR_PATH)/data/ini/ax650/cfg_os08a20_single_4lan.ini \
			   $(CUR_PATH)/data/ini/ax650/cfg_sc132gs_og02c10_8cam_2lan_imu.ini

# TSF cross-board sync is currently active on AX637 only (filtered in sdk_hal on other platforms).
PLATFORM_TSF		:= 0
PLATFORM_INSTALL_KO	:=
