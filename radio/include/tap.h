// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class TapAdapter {
public:
  ~TapAdapter();
  /* Opens a Linux TAP interface (/dev/net/tun, IFF_TAP | IFF_NO_PI). */
  bool open(const std::string &wanted, std::string &error);
  void set_write_threads(unsigned threads) {
    _write_threads = threads > kWriterThreads ? kWriterThreads : threads;
  }
  bool is_open() const { return _fd >= 0; }
  const std::array<uint8_t, 6> &mac() const { return _mac; }
  const std::string &name() const { return _name; }
  /* Brings the TAP interface UP/DOWN (or toggles carrier via IFF_UP). */
  bool set_connected(bool up);
  /* Blocks up to `timeout_ms` for one Ethernet frame. Empty on timeout. */
  bool read(std::vector<uint8_t> &frame, unsigned timeout_ms);
  bool write(const uint8_t *frame, size_t len);
  bool write_eth(const uint8_t *da, const uint8_t *sa, uint16_t ethertype,
                 const uint8_t *payload, size_t len);
  struct WriteStats {
    uint64_t writes = 0, total_us = 0, max_us = 0, queued_max = 0, drops = 0, failed = 0;
  };
  WriteStats write_stats() const {
    return {
        _stat_writes.load(std::memory_order_relaxed),
        _stat_total_us.load(std::memory_order_relaxed),
        _stat_max_us.load(std::memory_order_relaxed),
        _stat_queued_max.load(std::memory_order_relaxed),
        _stat_drops.load(std::memory_order_relaxed),
        _stat_failed.load(std::memory_order_relaxed),
    };
  }
  void close();

private:
  void ensure_writer();
  void stop_writer();
  void writer_loop();
  bool write_now(const uint8_t *frame, size_t len);

  static constexpr unsigned kWriterThreads = 1;
  static constexpr size_t kMaxQueuedFrames = 1024;

  int _fd = -1;
  int _ctrl_fd = -1;
  std::string _name;
  std::array<uint8_t, 6> _mac{};
  unsigned _write_threads = 0;

  std::mutex _write_mutex;
  std::condition_variable _write_cv;
  std::deque<std::vector<uint8_t>> _write_q;
  std::thread _writer;
  bool _writer_stop = false;
  bool _writer_started = false;

  std::atomic<uint64_t> _stat_writes{0};
  std::atomic<uint64_t> _stat_total_us{0};
  std::atomic<uint64_t> _stat_max_us{0};
  std::atomic<uint64_t> _stat_queued_max{0};
  std::atomic<uint64_t> _stat_drops{0};
  std::atomic<uint64_t> _stat_failed{0};
};
