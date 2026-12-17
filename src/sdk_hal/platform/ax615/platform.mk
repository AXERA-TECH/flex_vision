# AX615 platform build settings, included by Makefile.dynamic.
# Only chip-specific sources, include paths and libraries belong here.

PLATFORM_DEFINES	:= -DPLATFORM_AX615
PLATFORM_DEFINES	+= -DAPP_PLATFORM_NAME=\"ax615\"
# Array sizes of the SDK-neutral L4 headers (must match PLAT_MAX_CAMERA_NUM /
# PLAT_MAX_VIN_CHN_NUM in platform_caps.h). APP_MAX_VENC_CHN_NUM is the VENC hardware
# ceiling of the chip (AX_MAX_VENC_CHN_NUM / MAX_VENC_CHN_NUM in the SDK's ax_venc_comm.h).
PLATFORM_DEFINES	+= -DAPP_MAX_CAMERA_NUM=4 -DAPP_MAX_VIN_CHN_NUM=16 -DAPP_MAX_VENC_CHN_NUM=16
PLATFORM_COMMON_DIR	:= $(SRC_PATH)/sdk_hal/common_sdk_hal/ax615

PLATFORM_CINCLUDE	:= -I$(HOME_PATH)/header/external

PLATFORM_SRCS		:=
PLATFORM_CINCLUDE	+= -I$(HOME_PATH)/header/internal


PLATFORM_CLIB		:= -lax_mipi
PLATFORM_CLIB		+= -lax_tcm
PLATFORM_CLIB		+= -lax_nt_ctrl
PLATFORM_CLIB		+= -lax_nt_stream
PLATFORM_CLIB		+= -lax_proton
PLATFORM_CLIB		+= -lax_gzipd
PLATFORM_CLIB		+= -lax_engine
PLATFORM_CLIB		+= -lax_ae
PLATFORM_CLIB		+= -lax_awb
PLATFORM_CLIB		+= -lax_af
PLATFORM_CLIB		+= -lax_venc
PLATFORM_CLIB		+= -lax_audio
PLATFORM_CLIB		+= -lax_audio_3a
PLATFORM_CLIB		+= -lax_ivps
PLATFORM_CLIB		+= -lax_ives
PLATFORM_CLIB		+= -lax_skel
PLATFORM_CLIB		+= -lax_sys
PLATFORM_CLIB		+= -lax_autokit

PLATFORM_THIRD_PARTY_CLIB := -L$(HOME_PATH)/third-party/tinyalsa/lib/$(ARCH)/$(LIBC) -ltinyalsa
PLATFORM_THIRD_PARTY_CLIB += -L$(HOME_PATH)/third-party/libsamplerate/lib/$(ARCH)/$(LIBC) -lsamplerate
# libax_skel.so is C++ and needs the C++ runtime.
PLATFORM_THIRD_PARTY_CLIB += -lstdc++
# Runtime ini files installed to /opt/etc
PLATFORM_INSTALL_ETC	:= $(CUR_PATH)/data/ini/ax615/cfg_mis20s1_mis20s1_dual_2lan.ini \
			   $(CUR_PATH)/data/ini/ax615/cfg_sc850sl_single_4lan.ini \
			   $(CUR_PATH)/data/ini/ax615/cfg_sc438hai_single_4lan.ini \
			   $(CUR_PATH)/data/ini/ax615/cfg_sc438hai_1cam_5path.ini \
			   $(CUR_PATH)/data/ini/ax615/cfg_sc438hai_sc438hai_dual_2lan.ini

# TSF cross-board sync is currently active on AX637 only (filtered in sdk_hal on other platforms).
PLATFORM_TSF		:= 0
PLATFORM_INSTALL_KO	:=
