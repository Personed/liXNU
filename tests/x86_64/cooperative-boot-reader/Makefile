# SPDX-License-Identifier: GPL-2.0-only
obj-m := lixnu_reader_probe.o
lixnu_reader_probe-y := probe.o x86_64_cooperative_boot_reader.o
ccflags-y += -I$(src)/include
CFLAGS_REMOVE_x86_64_cooperative_boot_reader.o += $(CC_FLAGS_FTRACE)
