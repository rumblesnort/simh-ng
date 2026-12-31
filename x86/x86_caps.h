/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_caps.h: Host OS, architecture, endianness, and ARM64 JIT capability
 * detection for the clean-room Dual Pentium Pro 200 (x86) simulator.
 */

#ifndef X86_CAPS_H_
#define X86_CAPS_H_ 0

/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Centralize host
 * OS, CPU architecture, endianness, and JIT capability guards so every fast
 * path compiles cleanly under -Werror on all supported host targets. */

#if defined(__APPLE__)
#define X86_OS_APPLE 1
#else
#define X86_OS_APPLE 0
#endif

#if defined(__linux__)
#define X86_OS_LINUX 1
#else
#define X86_OS_LINUX 0
#endif

#ifndef X86_HOST_ARM64
#if defined(__aarch64__) || defined(_M_ARM64)
#define X86_HOST_ARM64 1
#else
#define X86_HOST_ARM64 0
#endif
#endif

#ifndef X86_HOST_X86_64
#if defined(__x86_64__) || defined(_M_X64)
#define X86_HOST_X86_64 1
#else
#define X86_HOST_X86_64 0
#endif
#endif

#ifndef X86_HOST_LITTLE_ENDIAN
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
     (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)) || \
    X86_HOST_ARM64 || X86_HOST_X86_64 || defined(_WIN32)
#define X86_HOST_LITTLE_ENDIAN 1
#else
#define X86_HOST_LITTLE_ENDIAN 0
#endif
#endif

#ifndef X86_JIT_ENABLE
#define X86_JIT_ENABLE 1
#endif

#if X86_JIT_ENABLE && X86_HOST_ARM64 && (X86_OS_APPLE || X86_OS_LINUX) && !defined(_WIN32)
#define X86_HAS_ARM64_JIT 1
#else
#define X86_HAS_ARM64_JIT 0
#endif

#endif /* X86_CAPS_H_ */
