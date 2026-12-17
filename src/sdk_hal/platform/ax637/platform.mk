# AX637 platform build settings, included by Makefile.dynamic.
# Only chip-specific sources, include paths and libraries belong here.

PLATFORM_DEFINES	:= -DPLATFORM_AX637
PLATFORM_DEFINES	+= -DAPP_PLATFORM_NAME=\"ax637\"
# Array sizes of the SDK-neutral L4 headers (must match PLAT_MAX_CAMERA_NUM /
# PLAT_MAX_VIN_CHN_NUM in platform_caps.h). APP_MAX_VENC_CHN_NUM is the VENC hardware
# ceiling of the chip (AX_MAX_VENC_CHN_NUM / MAX_VENC_CHN_NUM in the SDK's ax_venc_comm.h).
PLATFORM_DEFINES	+= -DAPP_MAX_CAMERA_NUM=4 -DAPP_MAX_VIN_CHN_NUM=6 -DAPP_MAX_VENC_CHN_NUM=8
PLATFORM_COMMON_DIR	:= $(SRC_PATH)/sdk_hal/common_sdk_hal/ax637

PLATFORM_CINCLUDE	:= -I$(HOME_PATH)/header/external

PLATFORM_SRCS		:=

PLATFORM_CLIB		:= -lax_sys
PLATFORM_CLIB		+= -lax_mipi
PLATFORM_CLIB		+= -lax_proton
PLATFORM_CLIB		+= -lax_engine
PLATFORM_CLIB		+= -lax_ae
PLATFORM_CLIB		+= -lax_awb
PLATFORM_CLIB		+= -lax_af
PLATFORM_CLIB		+= -lax_ivps
PLATFORM_CLIB		+= -lax_venc
PLATFORM_CLIB		+= -lax_nt_ctrl
PLATFORM_CLIB		+= -lax_nt_stream
PLATFORM_CLIB		+= -lax_audio
PLATFORM_CLIB		+= -lax_audio_3a
PLATFORM_CLIB		+= -lax_lpwm

PLATFORM_THIRD_PARTY_CLIB := -L$(HOME_PATH)/third-party/tinyalsa/lib/$(ARCH)/$(LIBC) -ltinyalsa
PLATFORM_THIRD_PARTY_CLIB += -L$(HOME_PATH)/third-party/libsamplerate/lib/$(ARCH)/$(LIBC) -lsamplerate

# Runtime ini files installed to /opt/etc
PLATFORM_INSTALL_ETC	:= $(CUR_PATH)/data/ini/ax637/cfg_imx273_8lan_path.ini \
			   $(CUR_PATH)/data/ini/ax637/cfg_imx273_8lan_slave.ini \
			   $(CUR_PATH)/data/ini/ax637/cfg_og05b10_2lan_sync_slave_wireless_sync.ini \
			   $(CUR_PATH)/data/ini/ax637/cfg_og05b10_2lan_sync_slave_local.ini \
			   $(CUR_PATH)/data/ini/ax637/cfg_og05b10_2lan_master.ini

# Prebuilt frame-pulse kernel module for [wireless_sync] enable=1 (installed to /opt/ko).
# 1 = link libax_tsf_sync for the TSF cross-board sync session (currently AX637 only).
PLATFORM_TSF		:= 1
PLATFORM_INSTALL_KO	:= $(CUR_PATH)/data/patch/ax637/ko/ax_frame_pulse.ko
