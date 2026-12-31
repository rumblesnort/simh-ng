/* mips_caps.h: Centralized MIPS simulator capability & feature guards

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.
*/

#ifndef MIPS_CAPS_H
#define MIPS_CAPS_H

/* Host OS detection */
#if defined(__APPLE__)
#define MIPS_JIT_OS_APPLE 1
#else
#define MIPS_JIT_OS_APPLE 0
#endif

#if defined(__linux__)
#define MIPS_JIT_OS_LINUX 1
#else
#define MIPS_JIT_OS_LINUX 0
#endif

/* Host architecture detection */
#ifndef MIPS_HOST_ARM64
#if defined(__aarch64__) || defined(_M_ARM64)
#define MIPS_HOST_ARM64 1
#else
#define MIPS_HOST_ARM64 0
#endif
#endif

#ifndef MIPS_HOST_X86_64
#if defined(__x86_64__) || defined(_M_X64)
#define MIPS_HOST_X86_64 1
#else
#define MIPS_HOST_X86_64 0
#endif
#endif

/* POSIX pthread availability */
#if defined(__unix__) || defined(__APPLE__) || defined(__linux__) || defined(SIM_ASYNCH_IO)
#define MIPS_HAS_PTHREAD 1
#else
#define MIPS_HAS_PTHREAD 0
#endif

/* Feature flags with safe defaults */
#ifndef MIPS_FAST_TLB
#define MIPS_FAST_TLB 1
#endif

#ifndef MIPS_BATCH_INTERVAL
#define MIPS_BATCH_INTERVAL 1
#endif

#ifndef MIPS_ASYNC_DISK_IO
#if MIPS_HAS_PTHREAD
#define MIPS_ASYNC_DISK_IO 1
#else
#define MIPS_ASYNC_DISK_IO 0
#endif
#endif

/* ARM64 basic-block JIT: default 1 on ARM64 macOS/Linux (non-Win32), forced 0 otherwise */
#if MIPS_HOST_ARM64 && (MIPS_JIT_OS_APPLE || MIPS_JIT_OS_LINUX) && !defined(_WIN32)
#ifndef MIPS_JIT_ENABLE
#define MIPS_JIT_ENABLE 1
#endif
#else
#ifdef MIPS_JIT_ENABLE
#undef MIPS_JIT_ENABLE
#endif
#define MIPS_JIT_ENABLE 0
#endif

#if MIPS_JIT_ENABLE && MIPS_HOST_ARM64 && (MIPS_JIT_OS_APPLE || MIPS_JIT_OS_LINUX) && !defined(_WIN32)
#define MIPS_HAS_ARM64_JIT 1
#else
#define MIPS_HAS_ARM64_JIT 0
#endif

/* Dual RW/RX memfd W^X alias mapping on Linux ARM64 (eliminates per-block mprotect) */
#ifndef MIPS_JIT_USE_MEMFD
#if MIPS_HAS_ARM64_JIT && MIPS_JIT_OS_LINUX
#define MIPS_JIT_USE_MEMFD 1
#else
#define MIPS_JIT_USE_MEMFD 0
#endif
#endif

#endif /* MIPS_CAPS_H */
