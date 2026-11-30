/* SPDX-License-Identifier: APSL-2.0 */
#ifndef X86_64_LINUX_CPUID_H
#define X86_64_LINUX_CPUID_H

/* Older kernels expose CPUID via processor.h; newer kernels split the API. */
#include <asm/processor.h>
#ifdef __has_include
#if __has_include(<asm/cpuid/api.h>)
#include <asm/cpuid/api.h>
#endif
#endif

#endif
