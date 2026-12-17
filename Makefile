CUR_PATH		:= $(shell pwd)
# SDK root. In-tree builds keep the historical layout (flex_vision under
# msp/sample/); CI and out-of-tree builds pass it explicitly:
#   make SDK_ROOT=/path/to/<sdk_root> p=<project> all
SDK_ROOT		?= $(abspath $(CUR_PATH)/../../..)
HOME_PATH		:= $(abspath $(SDK_ROOT))

ifeq ($(wildcard $(HOME_PATH)/build),)
$(error SDK_ROOT=$(HOME_PATH) is not a valid AX SDK root; pass SDK_ROOT=<sdk_root>)
endif

# The SDKs keep the build config in different places: AX650/AX615 ship
# build/config.mak, AX637 (M57) keeps it under build/scripts.
ifneq ($(wildcard $(HOME_PATH)/build/config.mak),)
include $(HOME_PATH)/build/color.mk
include $(HOME_PATH)/build/config.mak
else
include $(HOME_PATH)/build/scripts/color.mk
include $(HOME_PATH)/build/scripts/config.mk
endif

OUT_PATH		:= $(MSP_OUT_PATH)
SRC_PATH		:= $(CUR_PATH)
ROOTFS_TARGET_PATH	:= $(HOME_PATH)/msp/out
# AX650's config.mak does not define MSP_OUT_PATH at this level; AX615 overrides it
# with the uclibc subdirectory. Fall back to the common output root when empty.
ifeq ($(strip $(MSP_OUT_PATH)),)
MSP_OUT_PATH		:= $(HOME_PATH)/msp/out
endif
ARTIFACT		:= $(abspath $(MSP_OUT_PATH)/bin/flex_vision)

# link mode: dynamic (default) / static
LINK_MODE		?= dynamic

################################################################################
# build
################################################################################

.PHONY : all clean install lib rebuild print-artifact
.NOTPARALLEL: clean install

all: lib
	@echo -e $(GREEN)"\nBuild $@ success!!\n"  $(DONE)
	@echo -e $(GREEN)"ARTIFACT  $(ARTIFACT)" $(DONE)

rebuild: clean lib
	@echo -e $(GREEN)"\nRebuild $@ success!!\n"  $(DONE)
	@echo -e $(GREEN)"ARTIFACT  $(ARTIFACT)" $(DONE)

clean:
	$(VERB) $(MAKE) -f Makefile.dynamic clean
	@echo -e $(GREEN)"\nClean $@ success!!\n"  $(DONE)

install:
	@echo -e $(GREEN)"Install $@ ..."  $(DONE)
	$(VERB) $(MAKE) -f Makefile.dynamic install
	@echo -e $(GREEN)"ARTIFACT  $(ARTIFACT)" $(DONE)

lib:
	@echo -e $(GREEN)"Build dynamic $@ ..."  $(DONE)
	$(VERB) $(MAKE) -f Makefile.dynamic

# Print only the artifact path; used by build scripts and CI.
print-artifact:
	@echo $(ARTIFACT)

export SDK_ROOT
export ROOTFS_TARGET_PATH
