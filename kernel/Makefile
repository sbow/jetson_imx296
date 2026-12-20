# SPDX-License-Identifier: GPL-2.0-only
#
# Out-of-tree build of nv_imx296.ko against the installed L4T kernel headers
# and NVIDIA's OOT module symbols (nvidia-l4t-kernel-headers and
# nvidia-l4t-kernel-oot-headers, installed by JetPack).
#
#   make            build for the running kernel
#   make KVER=...   build for another installed kernel (DKMS does this)

KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build
NV_OOT ?= /usr/src/nvidia/nvidia-public

obj-m := nv_imx296.o

# include/nvidia/conftest.h is our stand-in for NVIDIA's generated header.
ccflags-y += -I$(src)/include -I$(src) -I$(NV_OOT)/include

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) \
		KBUILD_EXTRA_SYMBOLS=$(NV_OOT)/Module.symvers modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean

.PHONY: all clean
