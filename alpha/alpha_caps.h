/* alpha_caps.h: Host OS, architecture, and compiler capability detection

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

#ifndef ALPHA_CAPS_H_
#define ALPHA_CAPS_H_ 0

/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Centralize host
   OS, CPU architecture, endianness, compiler intrinsics, and JIT capability
   guards so every fast path compiles cleanly under -Werror on all targets. */

#if defined(__APPLE__)
#define ALPHA_OS_APPLE 1
#else
#define ALPHA_OS_APPLE 0
#endif

#if defined(__linux__)
#define ALPHA_OS_LINUX 1
#else
#define ALPHA_OS_LINUX 0
#endif

#if !defined(_WIN32)
#define ALPHA_HAS_PTHREAD 1
#else
#define ALPHA_HAS_PTHREAD 0
#endif

#ifndef ALPHA_HOST_ARM64
#if defined(__aarch64__) || defined(_M_ARM64)
#define ALPHA_HOST_ARM64 1
#else
#define ALPHA_HOST_ARM64 0
#endif
#endif

#ifndef ALPHA_HOST_X86_64
#if defined(__x86_64__) || defined(_M_X64)
#define ALPHA_HOST_X86_64 1
#else
#define ALPHA_HOST_X86_64 0
#endif
#endif

#ifndef ALPHA_HOST_LITTLE_ENDIAN
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
     (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)) || \
    ALPHA_HOST_ARM64 || ALPHA_HOST_X86_64 || defined(_WIN32)
#define ALPHA_HOST_LITTLE_ENDIAN 1
#else
#define ALPHA_HOST_LITTLE_ENDIAN 0
#endif
#endif

#ifndef ALPHA_HAS_INT128
#if defined(__SIZEOF_INT128__)
#define ALPHA_HAS_INT128 1
#else
#define ALPHA_HAS_INT128 0
#endif
#endif

#ifndef ALPHA_HAS_BIT_BUILTINS
#if defined(__GNUC__) || defined(__clang__)
#define ALPHA_HAS_BIT_BUILTINS 1
#else
#define ALPHA_HAS_BIT_BUILTINS 0
#endif
#endif

#ifndef ALPHA_HAS_NEON
#if ALPHA_HOST_ARM64 && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#define ALPHA_HAS_NEON 1
#else
#define ALPHA_HAS_NEON 0
#endif
#endif

#ifndef ALPHA_JIT_ENABLE
#if ALPHA_HOST_ARM64 && (ALPHA_OS_APPLE || ALPHA_OS_LINUX) && !defined(_WIN32)
#define ALPHA_JIT_ENABLE 1
#else
#define ALPHA_JIT_ENABLE 0
#endif
#endif

#if ALPHA_JIT_ENABLE && ALPHA_HOST_ARM64 && (ALPHA_OS_APPLE || ALPHA_OS_LINUX) && !defined(_WIN32)
#define ALPHA_HAS_ARM64_JIT 1
#else
#define ALPHA_HAS_ARM64_JIT 0
#endif

#endif /* ALPHA_CAPS_H_ */
