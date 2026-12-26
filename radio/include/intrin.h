// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <x86intrin.h>

static inline unsigned char _BitScanForward(unsigned long *index, unsigned long mask) {
  if (!mask) return 0;
  *index = static_cast<unsigned long>(__builtin_ctzl(mask));
  return 1;
}
static inline unsigned char _BitScanReverse(unsigned long *index, unsigned long mask) {
  if (!mask) return 0;
  *index = static_cast<unsigned long>(63 - __builtin_clzl(mask));
  return 1;
}
static inline unsigned short _byteswap_ushort(unsigned short v) { return __builtin_bswap16(v); }
static inline unsigned long _byteswap_ulong(unsigned long v) { return __builtin_bswap32(v); }
static inline unsigned long long _byteswap_uint64(unsigned long long v) { return __builtin_bswap64(v); }
