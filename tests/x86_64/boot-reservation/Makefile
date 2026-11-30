# SPDX-License-Identifier: GPL-2.0-only
obj-m += lixnu_boot_reserve_test.o
obj-m += lixnu_boot_stage_test.o
lixnu_boot_stage_test-y := lixnu_boot_stage_test_main.o bootkc_stage.o bootkc_manifest.o x86_64_boot_args.o x86_64_boot_layout.o x86_64_boot_memory_map.o x86_64_bootkc_layout.o
CFLAGS_x86_64_boot_args.o += -Dget_random_bytes=lixnu_test_get_random_bytes
