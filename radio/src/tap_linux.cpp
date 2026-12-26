// SPDX-License-Identifier: GPL-2.0-only
#include "tap.h"
#include "plat.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>

TapAdapter::~TapAdapter() { close(); }

void TapAdapter::close() {
  stop_writer();
  if (_fd >= 0) {
    ::close(_fd);
    _fd = -1;
  }
  if (_ctrl_fd >= 0) {
    ::close(_ctrl_fd);
    _ctrl_fd = -1;
  }
  _name.clear();
}

bool TapAdapter::open(const std::string &wanted, std::string &error) {
  close();
  _fd = ::open("/dev/net/tun", O_RDWR | O_CLOEXEC);
  if (_fd < 0) {
    error = "open /dev/net/tun failed: " + std::string(std::strerror(errno));
    return false;
  }
  struct ifreq ifr{};
  ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
  const std::string devname = wanted.empty() ? "nekodrop0" : wanted;
  std::strncpy(ifr.ifr_name, devname.c_str(), IFNAMSIZ - 1);
  if (::ioctl(_fd, TUNSETIFF, &ifr) < 0) {
    error = "TUNSETIFF(" + devname + ") failed: " + std::string(std::strerror(errno));
    ::close(_fd);
    _fd = -1;
    return false;
  }
  _name = ifr.ifr_name;

  _ctrl_fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (_ctrl_fd < 0) {
    error = "control socket failed: " + std::string(std::strerror(errno));
    close();
    return false;
  }

  struct ifreq macreq{};
  std::strncpy(macreq.ifr_name, _name.c_str(), IFNAMSIZ - 1);
  if (::ioctl(_ctrl_fd, SIOCGIFHWADDR, &macreq) == 0) {
    std::memcpy(_mac.data(), macreq.ifr_hwaddr.sa_data, 6);
  }
  return true;
}

bool TapAdapter::set_connected(bool up) {
  if (_ctrl_fd < 0 || _name.empty()) return false;
  struct ifreq ifr{};
  std::strncpy(ifr.ifr_name, _name.c_str(), IFNAMSIZ - 1);
  if (::ioctl(_ctrl_fd, SIOCGIFFLAGS, &ifr) < 0) return false;
  if (up) ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
  else ifr.ifr_flags &= ~(IFF_UP | IFF_RUNNING);
  return ::ioctl(_ctrl_fd, SIOCSIFFLAGS, &ifr) == 0;
}

bool TapAdapter::read(std::vector<uint8_t> &frame, unsigned timeout_ms) {
  frame.clear();
  if (_fd < 0) return false;
  struct pollfd pfd{};
  pfd.fd = _fd;
  pfd.events = POLLIN;
  int r = ::poll(&pfd, 1, static_cast<int>(timeout_ms));
  if (r <= 0 || !(pfd.revents & POLLIN)) return false;
  frame.resize(2048);
  ssize_t n = ::read(_fd, frame.data(), frame.size());
  if (n <= 0) {
    frame.clear();
    return false;
  }
  frame.resize(static_cast<size_t>(n));
  return true;
}

bool TapAdapter::write_now(const uint8_t *frame, size_t len) {
  if (_fd < 0 || len == 0) return false;
  const uint64_t t0 = now_us();
  ssize_t n = ::write(_fd, frame, len);
  const uint64_t dt = now_us() - t0;
  _stat_writes.fetch_add(1, std::memory_order_relaxed);
  _stat_total_us.fetch_add(dt, std::memory_order_relaxed);
  uint64_t prev = _stat_max_us.load(std::memory_order_relaxed);
  while (dt > prev && !_stat_max_us.compare_exchange_weak(prev, dt, std::memory_order_relaxed)) {}
  if (n != static_cast<ssize_t>(len)) {
    _stat_failed.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  return true;
}

void TapAdapter::ensure_writer() {
  if (_writer_started || _write_threads == 0) return;
  _writer_stop = false;
  _writer_started = true;
  _writer = std::thread([this] { writer_loop(); });
}

void TapAdapter::stop_writer() {
  if (!_writer_started) return;
  {
    std::lock_guard<std::mutex> lock(_write_mutex);
    _writer_stop = true;
  }
  _write_cv.notify_all();
  if (_writer.joinable()) _writer.join();
  _writer_started = false;
  _write_q.clear();
}

void TapAdapter::writer_loop() {
  for (;;) {
    std::vector<uint8_t> pkt;
    {
      std::unique_lock<std::mutex> lock(_write_mutex);
      _write_cv.wait(lock, [this] { return _writer_stop || !_write_q.empty(); });
      if (_writer_stop && _write_q.empty()) return;
      pkt = std::move(_write_q.front());
      _write_q.pop_front();
    }
    write_now(pkt.data(), pkt.size());
  }
}

bool TapAdapter::write(const uint8_t *frame, size_t len) {
  if (_write_threads == 0) return write_now(frame, len);
  ensure_writer();
  {
    std::lock_guard<std::mutex> lock(_write_mutex);
    if (_write_q.size() >= kMaxQueuedFrames) {
      _stat_drops.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    _write_q.emplace_back(frame, frame + len);
    uint64_t q = _write_q.size();
    uint64_t prev = _stat_queued_max.load(std::memory_order_relaxed);
    while (q > prev && !_stat_queued_max.compare_exchange_weak(prev, q, std::memory_order_relaxed)) {}
  }
  _write_cv.notify_one();
  return true;
}

bool TapAdapter::write_eth(const uint8_t *da, const uint8_t *sa, uint16_t ethertype,
                           const uint8_t *payload, size_t len) {
  std::vector<uint8_t> frame(14 + len);
  std::memcpy(frame.data(), da, 6);
  std::memcpy(frame.data() + 6, sa, 6);
  frame[12] = static_cast<uint8_t>(ethertype >> 8);
  frame[13] = static_cast<uint8_t>(ethertype & 0xff);
  if (len) std::memcpy(frame.data() + 14, payload, len);
  return write(frame.data(), frame.size());
}
