// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/* Monotonic microseconds. */
uint64_t now_us();
/* Waits at least `us` microseconds (sleeps from 2 ms up). */
void delay_us(unsigned us);
/* A full memory barrier before the card is told about new descriptors. */
void plat_fence();
/* Reads a whole file (firmware). */
bool plat_read_file(const std::string &path, std::vector<uint8_t> &out, std::string &error);
/* snprintf, everywhere the shared sources format text. */
int plat_snprintf(char *buf, size_t size, const char *fmt, ...);
