// SPDX-License-Identifier: GPL-2.0-only
// Phase 1 bring-up harness: opens AX201 via vfio-pci, loads firmware,
// runs an optional UMAC scan, and/or runs concurrent AWDL channel-6 monitor
// alongside WifiStation bridged to a Linux TAP adapter (nekodrop0).
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "iwx.h"
#include "plat.h"
#include "sta_device.h"
#include "wifi_sta.h"

static volatile std::sig_atomic_t g_stop = 0;
static void on_sig(int) { g_stop = 1; }

static void log_fn(const std::string &line) {
  std::fprintf(stderr, "[iwx] %s\n", line.c_str());
  std::fflush(stderr);
}

static bool is_awdl_action_frame(const uint8_t *d, size_t len) {
  if (len < 28) return false;
  // Action frame: type=0 (mgmt), subtype=13 (0xd0)
  if ((d[0] & 0xfc) != 0xd0) return false;
  // Category 127 (Vendor Specific) + Apple OUI 00:17:f2
  return d[24] == 127 && d[25] == 0x00 && d[26] == 0x17 && d[27] == 0xf2;
}

static void print_beacon_summary(const RxFrame &f, bool print_ssids) {
  if (!print_ssids || f.len < 36) {
    std::fprintf(stderr, "  RX ch=%u dbm=%d len=%zu\n", f.channel, static_cast<int>(f.dbm), f.len);
    return;
  }
  const uint8_t *bssid = f.data + 16;
  std::string ssid;
  size_t off = 36; // 24-byte header + 12-byte fixed params
  while (off + 2 <= f.len) {
    uint8_t id = f.data[off];
    uint8_t elen = f.data[off + 1];
    if (off + 2 + elen > f.len) break;
    if (id == 0) {
      ssid.assign(reinterpret_cast<const char *>(f.data + off + 2), elen);
      break;
    }
    off += 2 + elen;
  }
  std::fprintf(stderr, "  RX ch=%3u dbm=%4d bssid=%02x:%02x:%02x:%02x:%02x:%02x ssid=\"%s\"\n",
               f.channel, static_cast<int>(f.dbm),
               bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
               ssid.c_str());
}

int main(int argc, char **argv) {
  std::signal(SIGINT, on_sig);
  std::signal(SIGTERM, on_sig);

  std::string fw_dir = "/tmp/nekodrop-fw";
  std::string country = "ZZ";
  std::string sta_conf_path;
  bool verbose = false;
  bool do_scan = false;
  bool print_ssids = false;
  unsigned duration_s = 30;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--fw-dir" && i + 1 < argc) fw_dir = argv[++i];
    else if (a == "--country" && i + 1 < argc) country = argv[++i];
    else if (a == "--sta-conf" && i + 1 < argc) sta_conf_path = argv[++i];
    else if (a == "--duration" && i + 1 < argc) duration_s = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
    else if (a == "--verbose") verbose = true;
    else if (a == "--scan") do_scan = true;
    else if (a == "--print-ssids") print_ssids = true;
    else {
      std::fprintf(stderr,
                   "Usage: %s --fw-dir <dir> [--country XX] [--verbose] [--scan [--print-ssids]] "
                   "[--sta-conf <path>] [--duration <sec>]\n",
                   argv[0]);
      return 1;
    }
  }

  IwxDevice::Options opt;
  opt.firmware_dir = fw_dir;
  opt.country = country;
  opt.verbose = verbose;
  opt.mac_type = RadioMacType::Listener;

  IwxDevice radio(log_fn);
  StaConfig cfg;
  std::string err;

  if (!sta_conf_path.empty()) {
    if (!cfg.load(sta_conf_path, err)) {
      std::fprintf(stderr, "StaConfig::load(%s) FAILED: %s\n", sta_conf_path.c_str(), err.c_str());
      return 1;
    }
    std::fprintf(stderr, "Loaded sta.conf: ssid=\"%s\" ch=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x tap=%s\n",
                 cfg.ssid.c_str(), cfg.channel,
                 cfg.bssid[0], cfg.bssid[1], cfg.bssid[2],
                 cfg.bssid[3], cfg.bssid[4], cfg.bssid[5],
                 cfg.tap.empty() ? "nekodrop0" : cfg.tap.c_str());
    radio.set_station_beside(true);
  }

  std::fprintf(stderr, "Opening AX201 via vfio-pci (fw_dir=%s)...\n", fw_dir.c_str());
  if (!radio.open(opt, err)) {
    std::fprintf(stderr, "open() FAILED: %s\n", err.c_str());
    return 2;
  }
  std::fprintf(stderr, "open() OK! Firmware is RUNNING on AX201 via vfio-pci!\n");

  const uint8_t listen_mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

  if (!sta_conf_path.empty()) {
    if (!radio.start_monitor(6, 20, listen_mac)) {
      std::fprintf(stderr, "start_monitor(6, 20) FAILED\n");
      radio.stop();
      return 3;
    }
    std::fprintf(stderr, "Monitor started on ch 6 alongside station!\n");

    StaDeviceOf<IwxDevice> sta_dev(radio);
    WifiStation sta(sta_dev, log_fn);
    if (!sta.start(cfg, err)) {
      std::fprintf(stderr, "sta.start() FAILED: %s\n", err.c_str());
      radio.stop();
      return 4;
    }
    std::fprintf(stderr, "TAP interface ready: %s (mac=%02x:%02x:%02x:%02x:%02x:%02x)\n",
                 sta.tap().name().c_str(),
                 sta.tap().mac()[0], sta.tap().mac()[1], sta.tap().mac()[2],
                 sta.tap().mac()[3], sta.tap().mac()[4], sta.tap().mac()[5]);

    uint64_t rx_sta = 0;
    uint64_t rx_awdl = 0;
    int rx_data_logged = 0;
    radio.set_rx_handler([&](const RxFrame &f) {
      if (sta.owns(f)) {
        rx_sta++;
        if (f.len >= 24 && (f.data[0] & 0x0c) == 0x08 && rx_data_logged < 20) {
          rx_data_logged++;
          std::fprintf(stderr, "  [AP DATA] fc=%02x%02x len=%zu ch=%u status=0x%04x\n",
                       f.data[0], f.data[1], f.len, f.channel, f.status);
          std::fflush(stderr);
        }
        sta.on_frame(f);
      } else if (is_awdl_action_frame(f.data, f.len)) {
        rx_awdl++;
      }
    });

    std::mutex q_mtx;
    std::deque<std::vector<uint8_t>> tx_q;
    std::atomic<bool> tap_stop{false};
    std::thread tap_reader([&] {
      std::vector<uint8_t> frame;
      while (!tap_stop.load(std::memory_order_relaxed) && !g_stop) {
        if (!sta.tap().read(frame, 10)) continue;
        if (frame.empty()) continue;
        std::lock_guard<std::mutex> lock(q_mtx);
        if (tx_q.size() < 512) tx_q.push_back(std::move(frame));
      }
    });

    const uint64_t end_us = now_us() + static_cast<uint64_t>(duration_s) * 1000000ULL;
    const uint64_t start_us = now_us();
    uint64_t last_stat_us = start_us;
    std::string last_state = sta.state_name();
    std::fprintf(stderr, "STA state: %s\n", last_state.c_str());

    std::vector<std::vector<uint8_t>> batch;
    batch.reserve(64);
    uint64_t tx_tap = 0;

    while (!g_stop && now_us() < end_us) {
      batch.clear();
      {
        std::lock_guard<std::mutex> lock(q_mtx);
        while (!tx_q.empty() && batch.size() < 64) {
          batch.push_back(std::move(tx_q.front()));
          tx_q.pop_front();
        }
      }
      if (!batch.empty()) {
        sta.begin_tx_batch();
        for (const auto &p : batch) {
          if (tx_tap < 12 && p.size() >= 14) {
            std::fprintf(stderr, "  [TAP TX] len=%zu et=%02x%02x dst=%02x:%02x:%02x:%02x:%02x:%02x src=%02x:%02x:%02x:%02x:%02x:%02x\n",
                         p.size(), p[12], p[13],
                         p[0], p[1], p[2], p[3], p[4], p[5],
                         p[6], p[7], p[8], p[9], p[10], p[11]);
            std::fflush(stderr);
          }
          sta.on_ethernet(p.data(), p.size());
          tx_tap++;
        }
        sta.flush_tx();
      }

      const int got = radio.poll();
      const uint64_t t = now_us();
      sta.tick(t);

      const std::string cur_state = sta.state_name();
      if (cur_state != last_state) {
        std::fprintf(stderr, "STA state: %s -> %s (t=%.2fs)%s\n",
                     last_state.c_str(), cur_state.c_str(),
                     static_cast<double>(t - start_us) / 1e6,
                     sta.unsupported().empty() ? "" : (" [unsupported: " + sta.unsupported() + "]").c_str());
        std::fflush(stderr);
        last_state = cur_state;
      }

      if (t - last_stat_us >= 3000000ULL) {
        last_stat_us = t;
        const auto &rs = sta.rx_stats();
        const auto tw = sta.tap().write_stats();
        std::fprintf(stderr,
                     "[stats t=%.1fs] state=%s rx_sta=%llu rx_awdl=%llu tx_tap=%llu "
                     "sta_tx(sub=%u ack=%u fail=%u pkt=%llu) "
                     "sta_rx(pkt=%llu data=%llu uni=%llu undec=%llu notllc=%llu tapfail=%llu) "
                     "tap_w(%llu fail=%llu)\n",
                     static_cast<double>(t - start_us) / 1e6, cur_state.c_str(),
                     static_cast<unsigned long long>(rx_sta),
                     static_cast<unsigned long long>(rx_awdl),
                     static_cast<unsigned long long>(tx_tap),
                     radio.sta_tx_submitted(), radio.sta_tx_acked(), radio.sta_tx_failed(),
                     static_cast<unsigned long long>(sta.tx_packets()),
                     static_cast<unsigned long long>(sta.rx_packets()),
                     static_cast<unsigned long long>(rs.data),
                     static_cast<unsigned long long>(rs.unicast),
                     static_cast<unsigned long long>(rs.undecrypted),
                     static_cast<unsigned long long>(rs.not_llc),
                     static_cast<unsigned long long>(rs.tap_failed),
                     static_cast<unsigned long long>(tw.writes),
                     static_cast<unsigned long long>(tw.failed));
        std::fflush(stderr);
      }

      if (got == 0 && batch.empty()) {
        delay_us(500);
      }
    }

    tap_stop.store(true, std::memory_order_relaxed);
    if (tap_reader.joinable()) tap_reader.join();
    std::fprintf(stderr, "Final stats: state=%s rx_sta=%llu rx_awdl=%llu tx_tap=%llu\n",
                 sta.state_name(),
                 static_cast<unsigned long long>(rx_sta),
                 static_cast<unsigned long long>(rx_awdl),
                 static_cast<unsigned long long>(tx_tap));
    sta.stop();
  } else if (do_scan) {
    int beacons = 0;
    radio.set_rx_handler([&](const RxFrame &f) {
      if (f.len >= 24 && (f.data[0] == 0x80 || f.data[0] == 0x50)) {
        beacons++;
        if (beacons <= 30) print_beacon_summary(f, print_ssids);
      }
    });
    uint8_t chans[] = {1, 6, 11, 36, 44, 149};
    if (radio.start_monitor(6, 20, listen_mac)) {
      std::fprintf(stderr, "Monitor started on ch 6! Running UMAC scan...\n");
      radio.umac_scan(chans, sizeof(chans), nullptr, 0, listen_mac);
      uint64_t end = now_us() + 4000000ULL;
      while (!g_stop && now_us() < end) {
        radio.poll();
        delay_us(1000);
      }
      std::fprintf(stderr, "Total beacons/probe responses heard: %d\n", beacons);
    }
  }

  std::fprintf(stderr, "Shutting down cleanly...\n");
  radio.stop();
  return 0;
}
