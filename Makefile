# SPDX-License-Identifier: GPL-2.0-or-later
obj-m := gspca_zr364xx.o

ifeq ($(KERNELRELEASE),)
# kbuild cannot build in a path that contains spaces
ifneq ($(words $(CURDIR)),1)
$(error "$(CURDIR)" contains a space. Copy this directory to a path without spaces)
endif

KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build

# The compiler must match the kernel. CachyOS builds many kernels with clang.
ifneq ($(shell grep -s '^CONFIG_CC_IS_CLANG=y' $(KDIR)/include/config/auto.conf),)
LLVM ?= 1
export LLVM
endif

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
load: all
	modprobe gspca_main
	-rmmod gspca_zr364xx 2>/dev/null
	insmod gspca_zr364xx.ko
unload:
	rmmod gspca_zr364xx
.PHONY: all clean load unload
endif
