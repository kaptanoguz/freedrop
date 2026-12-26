// SPDX-License-Identifier: GPL-2.0-only
/* Linux AF_UNIX SOCK_STREAM server end of the radio link (radio_link.h).
 * Drop-in replacement for Windows Named Pipe PipeServer. */
#pragma once
#include "airtime.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "radio_link.h"
#include "radio_shm.h"

#ifndef NEKODROP_RADIO_SOCK_PATH
#define NEKODROP_RADIO_SOCK_PATH "/run/freedrop/radio.sock"
#endif

class PipeServer {
public:
  template <typename B>
    requires std::same_as<B, bool>
  PipeServer(const std::string &name, std::function<bool()> stopping,
             B enable_shm, uint32_t buffer_bytes = kBufferBytes)
      : _stopping(std::move(stopping)) {
    (void)enable_shm;
    init_socket(normalize_path(name), buffer_bytes);
  }

  PipeServer(const std::string &name, std::function<bool()> stopping)
      : PipeServer(name, std::move(stopping), false, kBufferBytes) {}

  PipeServer(const std::string &name, std::function<bool()> stopping, uint32_t buffer_bytes)
      : PipeServer(name, std::move(stopping), false, buffer_bytes) {}

  ~PipeServer() {
    drop_client();
    if (_listen_fd >= 0) ::close(_listen_fd);
    if (!_sock_path.empty()) ::unlink(_sock_path.c_str());
  }
  PipeServer(const PipeServer &) = delete;
  PipeServer &operator=(const PipeServer &) = delete;

  bool valid() const { return _listen_fd >= 0; }
  bool connected() const { return _connected.load(std::memory_order_acquire); }
  bool shm_active() const { return false; }
  uint8_t shm_cap_flag() const { return 0; }
  int shm_tx_event() const { return -1; }
  bool arm_shm_tx_wait() { return true; }
  void disarm_shm_tx_wait() {}
  bool pop_shm_tx(std::vector<uint8_t> &) { return false; }
  const std::string &path() const { return _sock_path; }

  bool wait_for_client() {
    if (_listen_fd < 0) return false;
    while (!_stopping()) {
      struct pollfd pfd{};
      pfd.fd = _listen_fd;
      pfd.events = POLLIN;
      int r = ::poll(&pfd, 1, kStopPollMs);
      if (r < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      if (r == 0) continue;
      if (!(pfd.revents & POLLIN)) return false;

      int cfd = ::accept4(_listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
      if (cfd < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return false;
      }
      int buf_sz = static_cast<int>(kSockBufBytes);
      (void)::setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
      (void)::setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));

      std::lock_guard<std::mutex> lock(_write_mutex);
      if (_client_fd >= 0) ::close(_client_fd);
      _client_fd = cfd;
      _connected.store(false, std::memory_order_release);
      _pending_hello = true;
      _rx_batch.clear();
      _taken = _filled = 0;
      return true;
    }
    return false;
  }

  void drop_client() {
    _connected.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(_write_mutex);
    _pending_hello = false;
    _rx_batch.clear();
    _taken = _filled = 0;
    if (_client_fd >= 0) {
      ::close(_client_fd);
      _client_fd = -1;
    }
  }

  bool buffered(uint32_t length) const { return _filled - _taken >= length; }

  bool read_exact(void *data, uint32_t length) {
    auto *bytes = static_cast<uint8_t *>(data);
    while (length > 0) {
      if (_taken == _filled && !refill()) return false;
      const uint32_t step = (std::min)(length, _filled - _taken);
      std::memcpy(bytes, _in.data() + _taken, step);
      _taken += step;
      bytes += step;
      length -= step;
    }
    return true;
  }

  bool send_hello(const radio_link_hello &hello) {
    return send(RADIO_LINK_HELLO,
                std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(&hello), sizeof(hello)));
  }

  bool send(radio_link_type type, std::span<const uint8_t> payload) {
    std::lock_guard<std::mutex> lock(_write_mutex);
    const bool is_hello = type == RADIO_LINK_HELLO && _pending_hello;
    if (!_connected.load(std::memory_order_relaxed) && !is_hello) return false;
    if (is_hello) {
      _rx_batch.clear();
    } else if (!_rx_batch.empty()) {
      const bool ok = write_all(_rx_batch.data(), _rx_batch.size());
      _rx_batch.clear();
      if (!ok) return false;
    }
    const radio_link_header header{static_cast<uint16_t>(type), 0,
                                   static_cast<uint32_t>(payload.size())};
    _out.resize(sizeof(header) + payload.size());
    std::memcpy(_out.data(), &header, sizeof(header));
    if (!payload.empty())
      std::memcpy(_out.data() + sizeof(header), payload.data(), payload.size());
    const bool ok = write_all(_out.data(), _out.size());
    if (is_hello) {
      _pending_hello = false;
      _connected.store(ok, std::memory_order_release);
    }
    return ok;
  }

  bool queue_rx(std::span<const uint8_t> hdr, std::span<const uint8_t> body) {
    if (!_connected.load(std::memory_order_relaxed)) return false;
    const size_t total_len = hdr.size() + body.size();
    if (total_len > RADIO_LINK_MAX_PAYLOAD) return false;
    std::lock_guard<std::mutex> lock(_write_mutex);
    if (!_connected.load(std::memory_order_relaxed)) return false;
    const radio_link_header header{static_cast<uint16_t>(RADIO_LINK_RX), 0,
                                   static_cast<uint32_t>(total_len)};
    const size_t at = _rx_batch.size();
    _rx_batch.resize(at + sizeof(header) + total_len);
    std::memcpy(_rx_batch.data() + at, &header, sizeof(header));
    if (!hdr.empty()) std::memcpy(_rx_batch.data() + at + sizeof(header), hdr.data(), hdr.size());
    if (!body.empty())
      std::memcpy(_rx_batch.data() + at + sizeof(header) + hdr.size(), body.data(), body.size());
    if (nd_batch_ready(static_cast<uint32_t>(_rx_batch.size()),
                       static_cast<uint32_t>(total_len), kBatchFlushBytes)) {
      const bool ok = write_all(_rx_batch.data(), _rx_batch.size());
      _rx_batch.clear();
      return ok;
    }
    return true;
  }

  bool queue_send(radio_link_type type, std::span<const uint8_t> payload) {
    if (type == RADIO_LINK_RX) return queue_rx({}, payload);
    if (!_connected.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lock(_write_mutex);
    if (!_connected.load(std::memory_order_relaxed)) return false;
    const radio_link_header header{static_cast<uint16_t>(type), 0,
                                   static_cast<uint32_t>(payload.size())};
    const size_t at = _rx_batch.size();
    _rx_batch.resize(at + sizeof(header) + payload.size());
    std::memcpy(_rx_batch.data() + at, &header, sizeof(header));
    if (!payload.empty())
      std::memcpy(_rx_batch.data() + at + sizeof(header), payload.data(), payload.size());
    if (nd_batch_ready(static_cast<uint32_t>(_rx_batch.size()),
                       static_cast<uint32_t>(payload.size()), kBatchFlushBytes)) {
      const bool ok = write_all(_rx_batch.data(), _rx_batch.size());
      _rx_batch.clear();
      return ok;
    }
    return true;
  }

  bool flush_send() {
    if (!_connected.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lock(_write_mutex);
    if (_rx_batch.empty()) return true;
    const bool ok = write_all(_rx_batch.data(), _rx_batch.size());
    _rx_batch.clear();
    return ok;
  }

  bool send_raw(std::span<const uint8_t> bytes) {
    if (!_connected.load(std::memory_order_relaxed)) return false;
    if (bytes.empty()) return true;
    std::lock_guard<std::mutex> lock(_write_mutex);
    if (!_rx_batch.empty()) {
      const bool ok = write_all(_rx_batch.data(), _rx_batch.size());
      _rx_batch.clear();
      if (!ok) return false;
    }
    return write_all(bytes.data(), bytes.size());
  }

private:
  static constexpr uint32_t kBufferBytes = 1u << 18; /* 256 KiB */
  static constexpr uint32_t kSockBufBytes = 1u << 20; /* 1 MiB */
  static constexpr size_t kBatchFlushBytes = 32768;
  static constexpr int kStopPollMs = 100;

  static std::string normalize_path(const std::string &name) {
    if (name.empty() || name.rfind("\\\\.\\pipe\\", 0) == 0) {
      return NEKODROP_RADIO_SOCK_PATH;
    }
    return name;
  }

  void init_socket(const std::string &path, uint32_t /*buffer_bytes*/) {
    if (path.size() >= sizeof(sockaddr_un::sun_path)) return;
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;

    ::unlink(path.c_str());
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
      ::close(fd);
      return;
    }
    ::chmod(path.c_str(), 0660);
    if (::listen(fd, 1) < 0) {
      ::close(fd);
      ::unlink(path.c_str());
      return;
    }
    _listen_fd = fd;
    _sock_path = path;
  }

  bool disconnect() {
    _connected.store(false, std::memory_order_release);
    return false;
  }

  bool refill() {
    while (!_stopping()) {
      int fd = _client_fd;
      if (fd < 0) return disconnect();
      struct pollfd pfd{};
      pfd.fd = fd;
      pfd.events = POLLIN;
      int r = ::poll(&pfd, 1, kStopPollMs);
      if (r < 0) {
        if (errno == EINTR) continue;
        return disconnect();
      }
      if (r == 0) continue;
      ssize_t got = ::recv(fd, _in.data(), _in.size(), 0);
      if (got < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return disconnect();
      }
      if (got == 0) return disconnect();
      _taken = 0;
      _filled = static_cast<uint32_t>(got);
      return true;
    }
    return disconnect();
  }

  bool write_all(const void *data, size_t length) {
    auto *bytes = static_cast<const uint8_t *>(data);
    while (length > 0) {
      if (_client_fd < 0) return disconnect();
      ssize_t put = ::send(_client_fd, bytes, length, MSG_NOSIGNAL);
      if (put < 0) {
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          struct pollfd pfd{};
          pfd.fd = _client_fd;
          pfd.events = POLLOUT;
          if (::poll(&pfd, 1, 50) < 0 && errno != EINTR) return disconnect();
          continue;
        }
        return disconnect();
      }
      if (put == 0) return disconnect();
      bytes += put;
      length -= static_cast<size_t>(put);
    }
    return true;
  }

  std::function<bool()> _stopping;
  std::string _sock_path;
  int _listen_fd = -1;
  int _client_fd = -1;
  std::atomic<bool> _connected{false};
  bool _pending_hello = false;
  std::mutex _write_mutex;
  std::vector<uint8_t> _out;
  std::vector<uint8_t> _rx_batch;
  std::vector<uint8_t> _in = std::vector<uint8_t>(kBufferBytes);
  uint32_t _taken = 0, _filled = 0;
};
