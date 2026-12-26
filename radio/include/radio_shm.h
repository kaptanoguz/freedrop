// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "radio_link.h"

#define RADIO_SHM_MAGIC 0x4E4B5348u
#define RADIO_SHM_VERSION 1u
#define RADIO_SHM_RING_SIZE (4u * 1024u * 1024u)
#define RADIO_SHM_RING_MASK (RADIO_SHM_RING_SIZE - 1u)

#define RADIO_LINK_CAP_SHM_GLOBAL 1u
#define RADIO_LINK_CAP_SHM_LOCAL 2u

class RadioShmServer {
public:
  RadioShmServer() = default;
  ~RadioShmServer() = default;
  bool active() const { return false; }
  bool client_ready() const { return false; }
  uint8_t cap_flag() const { return 0; }
  int tx_event() const { return -1; }
  void reset() {}
  bool arm_tx_wait() { return true; }
  void disarm_tx_wait() {}
  bool pop_tx(std::vector<uint8_t> &) { return false; }
  bool push_rx(const uint8_t *, uint32_t, bool) { return false; }
  bool push_rx_parts(const uint8_t *, uint32_t, const uint8_t *, uint32_t, bool) { return false; }
  void wake_rx() {}
};
