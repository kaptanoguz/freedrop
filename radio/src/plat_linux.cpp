// SPDX-License-Identifier: GPL-2.0-only
#include "plat.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <ctime>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
static inline void cpu_relax() { _mm_pause(); }
#else
static inline void cpu_relax() { __asm__ __volatile__("" ::: "memory"); }
#endif

uint64_t now_us() {
  struct timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000ull +
         static_cast<uint64_t>(ts.tv_nsec) / 1000ull;
}

void delay_us(unsigned us) {
  if (us >= 2000) {
    struct timespec req{};
    req.tv_sec = us / 1000000u;
    req.tv_nsec = static_cast<long>(us % 1000000u) * 1000L;
    nanosleep(&req, nullptr);
    return;
  }
  const uint64_t end = now_us() + us;
  while (now_us() < end) cpu_relax();
}

void plat_fence() { std::atomic_thread_fence(std::memory_order_seq_cst); }

bool plat_read_file(const std::string &path, std::vector<uint8_t> &out, std::string &error) {
  std::string norm = path;
  std::replace(norm.begin(), norm.end(), '\\', '/');
  FILE *f = std::fopen(norm.c_str(), "rb");
  if (!f) {
    error = "cannot open " + norm;
    return false;
  }
  std::fseek(f, 0, SEEK_END);
  const long size = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  out.resize(size > 0 ? static_cast<size_t>(size) : 0);
  const size_t got = out.empty() ? 0 : std::fread(out.data(), 1, out.size(), f);
  std::fclose(f);
  if (got != out.size()) {
    error = "short read from " + norm;
    return false;
  }
  return true;
}

int plat_snprintf(char *buf, size_t size, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int n = std::vsnprintf(buf, size, fmt, ap);
  va_end(ap);
  return n;
}
