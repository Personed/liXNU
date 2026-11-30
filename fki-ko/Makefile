# SPDX-License-Identifier: GPL-2.0-only
obj-m += fki.o
fki-y := fki_common.o fki_hostcall.o
ifeq ($(CONFIG_L4H),y)
fki-y += fki_l4h.o
else
fki-$(CONFIG_ARM64) += fki_arm64.o
fki-$(CONFIG_X86_64) += fki_x86_64.o fki_x86_64_stack.o
alloc_contig_exported := $(shell awk '$$2 ~ /^alloc_contig_pages(_noprof)?$$/ { alloc=1 } $$2 == "free_contig_range" { free=1 } END { if (alloc && free) print 1 }' "$(objtree)/Module.symvers")
lixnu_lease_exported := $(shell awk '$$2 == "lixnu_boot_reserve_acquire" { acquire=1 } $$2 == "lixnu_boot_reserve_run" { run=1 } $$2 == "lixnu_boot_reserve_finish" { finish=1 } $$2 == "lixnu_boot_reserve_release" { release=1 } END { if (acquire && run && finish && release) print 1 }' "$(objtree)/Module.symvers")
ifneq ($(alloc_contig_exported),)
CFLAGS_fki_x86_64.o += -DFKI_HAVE_ALLOC_CONTIG_PAGES
else ifneq ($(lixnu_lease_exported),)
CFLAGS_fki_x86_64.o += -DFKI_HAVE_LIXNU_BOOT_RESERVE
fki-$(CONFIG_X86_64) += x86_64_boot_args.o x86_64_boot_layout.o x86_64_bootkc_layout.o x86_64_boot_memory_map.o
endif
endif
