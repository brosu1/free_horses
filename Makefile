# free_horses — out-of-tree Linux kernel module
#
# Portable kbuild makefile: no assumptions about the distribution or about nix.
# Supports Linux 5.0 .. 6.18 on any tree it is pointed at.
#
#   make                      build against the running kernel
#   make KDIR=~/src/linux-5.4 build against any other kernel build tree
#   make clean
#
# The module uses a kretprobe on a function whose name and register-level
# signature are unchanged across the range, so there is no version-conditional
# code and nothing to probe for — see README.md.

MODNAME := free_horses

ifeq ($(KERNELRELEASE),)
# ---------------------------------------------------------------- outer pass

KVER ?= $(shell uname -r)

# Common locations for a kernel build tree, in order. The last entry repeats
# the canonical path so KDIR is always set for the error message in `kdir`.
KDIR ?= $(firstword \
	$(wildcard /lib/modules/$(KVER)/build) \
	$(wildcard /usr/src/linux-headers-$(KVER)) \
	$(wildcard /usr/src/kernels/$(KVER)) \
	/lib/modules/$(KVER)/build)

PWD := $(CURDIR)

.PHONY: all clean kdir

all: kdir
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean: kdir
	$(MAKE) -C $(KDIR) M=$(PWD) clean

kdir:
	@test -e "$(KDIR)/Makefile" || { \
		echo "error: no kernel build tree at KDIR=$(KDIR)" >&2; \
		echo "  install this kernel's headers, or set KDIR explicitly:" >&2; \
		echo "    make KDIR=/path/to/kernel/build" >&2; \
		exit 1; }

else
# --------------------------------------------------------------- kbuild pass

obj-m := $(MODNAME).o

# The kretprobe hook on tty_ldisc_receive_buf needs no version-conditional
# code across 5.0..6.18, so there is nothing to probe for — only the config
# options the mechanism depends on. These come from the target kernel's own
# .config, so the check works on any tree.
#
# Guarded on CONFIG_MODULES because kbuild does not load the kernel .config for
# the clean path; without the guard every CONFIG_* is empty there and these
# assertions break `make clean`.

ifdef CONFIG_MODULES

ifneq ($(CONFIG_KPROBES),y)
$(error free_horses requires CONFIG_KPROBES=y in the target kernel ($(srctree)))
endif

# Separate symbol from CONFIG_KPROBES: def_bool y if KPROBES && HAVE_KRETPROBES.
ifneq ($(CONFIG_KRETPROBES),y)
$(error free_horses requires CONFIG_KRETPROBES=y in the target kernel ($(srctree)))
endif

ifneq ($(CONFIG_KALLSYMS),y)
$(error free_horses requires CONFIG_KALLSYMS=y for kprobe symbol_name resolution)
endif

endif

endif
