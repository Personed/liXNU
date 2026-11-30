# SPDX-License-Identifier: GPL-2.0-only
obj-m += carveout_probe.o
carveout_probe-y := carveout_probe_main.o bootkc_stage.o bootkc_manifest.o x86_64_boot_args.o x86_64_boot_layout.o x86_64_boot_memory_map.o x86_64_bootkc_layout.o

# Some kernels export only the exact-PFN allocator. Detect the page-search wrapper.
ifneq ($(shell awk '$$2 ~ /^alloc_contig_pages(_noprof)?$$/ { print $$2 }' "$(objtree)/Module.symvers"),)
ccflags-y += -DHAVE_CONTIG_PAGES
endif
