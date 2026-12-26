/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Linux radio_link (AF_UNIX) + /dev/net/tun (IFF_TAP | IFF_NO_PI) I/O layer for OWL awdld. */
#define _GNU_SOURCE
#include "io.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "frame_fixup.h"
#include "log.h"
#include "netutils.h"
#include "radio_link.h"
#include "win_internal.h"

#ifndef NEKODROP_RADIO_SOCK_PATH
#define NEKODROP_RADIO_SOCK_PATH "/run/freedrop/radio.sock"
#endif

struct pcap {
  int fd;
  uint8_t rxbuf[65536];
  size_t filled;
  size_t taken;
};

static struct pcap g_wlan = { .fd = -1 };
static int g_host_fd = -1;
static char g_sock_path[256] = NEKODROP_RADIO_SOCK_PATH;
static int g_mtu = 1450;
static int g_bh_rotation = 0;
static struct ether_addr g_fixed_mac;
static int g_fixed_mac_set = 0;
static unsigned long long g_unicast_rx = 0;
static unsigned long long g_host_drops = 0;
static unsigned long long g_radio_rx_frames = 0;
static unsigned long long g_radio_tx_frames = 0;
static unsigned long long g_host_tx_frames = 0;
static unsigned long long g_host_rx_frames = 0;
static int g_radio_width_mhz = 20;
static int g_radio_channel = 6;
static struct ether_addr g_self_mac;

void awdl_linux_set_socket_path(const char *path) {
  if (path && *path) {
    strncpy(g_sock_path, path, sizeof(g_sock_path) - 1);
    g_sock_path[sizeof(g_sock_path) - 1] = '\0';
  }
}

void awdl_linux_set_mtu(int mtu) {
  if (mtu >= 1280 && mtu <= 1500) g_mtu = mtu;
}

int awdl_linux_radio_fd(void) { return g_wlan.fd; }
int awdl_linux_radio_channel(void) { return g_radio_channel; }
int awdl_linux_radio_width(void) { return g_radio_width_mhz; }

int winawdl_set_fixed_mac(const char *text) {
  unsigned v[ETHER_ADDR_LEN];
  if (sscanf(text, "%x:%x:%x:%x:%x:%x",
             &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != ETHER_ADDR_LEN)
    return -EINVAL;
  for (int i = 0; i < ETHER_ADDR_LEN; i++) {
    if (v[i] > 0xff) return -EINVAL;
    g_fixed_mac.ether_addr_octet[i] = (uint8_t)v[i];
  }
  if (!(g_fixed_mac.ether_addr_octet[0] & 0x02) ||
      (g_fixed_mac.ether_addr_octet[0] & 0x01))
    return -EINVAL;
  g_fixed_mac_set = 1;
  return 0;
}

struct radio_client *winawdl_radio(void) { return NULL; }
void winawdl_join_segments(int wait_us) { (void)wait_us; }
unsigned long long winawdl_segments_joined(void) { return 0; }
unsigned long long winawdl_unicast_rx(void) { return g_unicast_rx; }
unsigned long long winawdl_host_drops(void) { return g_host_drops; }
void winawdl_set_bh_rotation(int enable) { g_bh_rotation = enable ? 1 : 0; }
int winawdl_bh_rotation_enabled(void) { return g_bh_rotation; }

int winawdl_rotate_host_and_radio(struct io_state *io, struct ether_addr *new_mac) {
  (void)io;
  (void)new_mac;
  return -ENOTSUP;
}

static int send_all(int fd, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  while (len > 0) {
    ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        if (poll(&pfd, 1, 50) <= 0) return -errno;
        continue;
      }
      return -errno;
    }
    if (n == 0) return -EPIPE;
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

static int recv_exact_blocking(int fd, void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  while (len > 0) {
    ssize_t n = recv(fd, p, len, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -errno;
    }
    if (n == 0) return -EPIPE;
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

static int radio_send_msg(uint16_t type, const void *payload, uint32_t len) {
  if (g_wlan.fd < 0) return -ENOTCONN;
  uint8_t stack[4096];
  struct radio_link_header hdr = { type, 0, len };
  size_t total = sizeof(hdr) + len;
  uint8_t *buf = (total <= sizeof(stack)) ? stack : (uint8_t *)malloc(total);
  if (!buf) return -ENOMEM;
  memcpy(buf, &hdr, sizeof(hdr));
  if (len > 0 && payload) memcpy(buf + sizeof(hdr), payload, len);
  int rc = send_all(g_wlan.fd, buf, total);
  if (buf != stack) free(buf);
  return rc;
}

int awdl_linux_send_set_channel(int channel) {
  uint8_t ch = (uint8_t)channel;
  int rc = radio_send_msg(RADIO_LINK_SET_CHANNEL, &ch, 1);
  if (rc == 0) g_radio_channel = channel;
  return rc;
}

int awdl_linux_send_set_bssid(const struct ether_addr *bssid) {
  return radio_send_msg(RADIO_LINK_SET_BSSID_FILTER, bssid->ether_addr_octet, 6);
}

int awdl_linux_send_set_addr(const struct ether_addr *addr) {
  return radio_send_msg(RADIO_LINK_SET_ADDRESS, addr->ether_addr_octet, 6);
}

static int connect_radio(const char *path) {
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -errno;

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    int err = -errno;
    close(fd);
    return err;
  }

  int buf_sz = 1 << 20;
  setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
  setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));

  struct radio_link_header hdr;
  int rc = recv_exact_blocking(fd, &hdr, sizeof(hdr));
  if (rc < 0 || hdr.type != RADIO_LINK_HELLO || hdr.length != sizeof(struct radio_link_hello)) {
    log_error("radio_link: expected HELLO, got type=%u len=%u rc=%d", hdr.type, hdr.length, rc);
    close(fd);
    return rc < 0 ? rc : -EPROTO;
  }
  struct radio_link_hello hello;
  rc = recv_exact_blocking(fd, &hello, sizeof(hello));
  if (rc < 0) {
    close(fd);
    return rc;
  }
  if (hello.version != RADIO_LINK_VERSION) {
    log_error("radio_link: version mismatch (got %u, expected %u)", hello.version, RADIO_LINK_VERSION);
    close(fd);
    return -EPROTO;
  }

  g_radio_channel = hello.channel;
  g_radio_width_mhz = hello.width_mhz ? hello.width_mhz : 20;
  log_info("radio_link: connected to %s (ch=%d width=%d MHz)",
           path, g_radio_channel, g_radio_width_mhz);

  /* Switch to non-blocking for libev loop */
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  return fd;
}

static void generate_random_mac(struct ether_addr *mac) {
  int ufd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (ufd >= 0) {
    ssize_t r = read(ufd, mac->ether_addr_octet, 6);
    (void)r;
    close(ufd);
  }
  mac->ether_addr_octet[0] = (uint8_t)((mac->ether_addr_octet[0] & 0xfe) | 0x02);
}

static void write_sysctl_file(const char *path, const char *val) {
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return;
  ssize_t r = write(fd, val, strlen(val));
  (void)r;
  close(fd);
}

static int open_awdl_tap(const char *ifname, const struct ether_addr *mac, int *ifindex_out) {
  int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    log_error("open /dev/net/tun failed: %s", strerror(errno));
    return -errno;
  }
  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
  strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
  if (ioctl(fd, TUNSETIFF, &ifr) < 0) {
    int err = -errno;
    log_error("TUNSETIFF(%s) failed: %s", ifname, strerror(errno));
    close(fd);
    return err;
  }

  /* Ensure EUI-64 link-local IPv6 address (addr_gen_mode=0) so peers match RFC 4291 */
  char sysctl[128];
  snprintf(sysctl, sizeof(sysctl), "/proc/sys/net/ipv6/conf/%s/addr_gen_mode", ifr.ifr_name);
  write_sysctl_file(sysctl, "0\n");

  int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (s >= 0) {
    struct ifreq req;
    memset(&req, 0, sizeof(req));
    strncpy(req.ifr_name, ifr.ifr_name, IFNAMSIZ - 1);

    /* Set MAC address */
    req.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(req.ifr_hwaddr.sa_data, mac->ether_addr_octet, 6);
    if (ioctl(s, SIOCSIFHWADDR, &req) < 0) {
      log_warn("SIOCSIFHWADDR(%s) failed: %s", ifr.ifr_name, strerror(errno));
    }

    /* Set MTU */
    memset(&req, 0, sizeof(req));
    strncpy(req.ifr_name, ifr.ifr_name, IFNAMSIZ - 1);
    req.ifr_mtu = g_mtu;
    if (ioctl(s, SIOCSIFMTU, &req) < 0) {
      log_warn("SIOCSIFMTU(%s, %d) failed: %s", ifr.ifr_name, g_mtu, strerror(errno));
    }

    /* Bring interface UP */
    memset(&req, 0, sizeof(req));
    strncpy(req.ifr_name, ifr.ifr_name, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFFLAGS, &req) == 0) {
      req.ifr_flags |= IFF_UP | IFF_RUNNING;
      if (ioctl(s, SIOCSIFFLAGS, &req) < 0) {
        log_warn("SIOCSIFFLAGS(%s) UP failed: %s", ifr.ifr_name, strerror(errno));
      }
    }

    /* Get ifindex */
    memset(&req, 0, sizeof(req));
    strncpy(req.ifr_name, ifr.ifr_name, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFINDEX, &req) == 0) {
      *ifindex_out = req.ifr_ifindex;
    }
    close(s);
  }
  return fd;
}

int io_state_init(struct io_state *state, const char *wlan, const char *host,
                  const struct ether_addr *bssid_filter) {
  memset(state, 0, sizeof(*state));
  state->wlan_fd = -1;
  state->host_fd = -1;

  const char *sock = (wlan && *wlan && wlan[0] == '/') ? wlan : g_sock_path;
  int rfd = connect_radio(sock);
  if (rfd < 0) {
    log_error("Failed to connect to radio socket %s: %s", sock, strerror(-rfd));
    return rfd;
  }
  g_wlan.fd = rfd;
  g_wlan.filled = 0;
  g_wlan.taken = 0;

  if (g_fixed_mac_set) {
    state->if_ether_addr = g_fixed_mac;
  } else {
    generate_random_mac(&state->if_ether_addr);
  }
  g_self_mac = state->if_ether_addr;

  const char *hname = (host && *host) ? host : "awdl0";
  strncpy(state->host_ifname, hname, IFNAMSIZ - 1);
  strncpy(state->wlan_ifname, sock, PATH_MAX - 1);

  int ifindex = 0;
  int hfd = open_awdl_tap(hname, &state->if_ether_addr, &ifindex);
  if (hfd < 0) {
    close(g_wlan.fd);
    g_wlan.fd = -1;
    return hfd;
  }
  g_host_fd = hfd;

  state->wlan_handle = &g_wlan;
  state->wlan_fd = rfd;
  state->host_fd = hfd;
  state->host_ifindex = ifindex;
  state->wlan_ifindex = 0;

  /* Announce our RX capabilities matching the radio daemon's width */
  frame_fixup_announce(1, 1, g_radio_width_mhz);

  /* Tell the radio daemon our AWDL MAC and BSSID filter */
  awdl_linux_send_set_addr(&state->if_ether_addr);
  if (bssid_filter) {
    awdl_linux_send_set_bssid(bssid_filter);
  }

  log_info("awdl0 ready: ifindex=%d mac=%s mtu=%d",
           ifindex, ether_ntoa(&state->if_ether_addr), g_mtu);
  return 0;
}

void io_state_free(struct io_state *state) {
  if (g_wlan.fd >= 0) {
    close(g_wlan.fd);
    g_wlan.fd = -1;
  }
  if (g_host_fd >= 0) {
    close(g_host_fd);
    g_host_fd = -1;
  }
  state->wlan_fd = -1;
  state->host_fd = -1;
  state->wlan_handle = NULL;
  log_info("io stats: radio_rx=%llu radio_tx=%llu host_in=%llu host_out=%llu unicast_rx=%llu host_drops=%llu",
           g_radio_rx_frames, g_radio_tx_frames, g_host_tx_frames, g_host_rx_frames, g_unicast_rx, g_host_drops);
}

int pcap_dispatch(pcap_t *p, int cnt, pcap_handler cb, uint8_t *user) {
  (void)cnt;
  if (!p || p->fd < 0 || !cb) return -1;

  if (p->taken > 0) {
    size_t rem = p->filled - p->taken;
    if (rem > 0) memmove(p->rxbuf, p->rxbuf + p->taken, rem);
    p->filled = rem;
    p->taken = 0;
  }

  if (p->filled < sizeof(p->rxbuf)) {
    ssize_t n = recv(p->fd, p->rxbuf + p->filled, sizeof(p->rxbuf) - p->filled, 0);
    if (n > 0) {
      p->filled += (size_t)n;
    } else if (n == 0) {
      log_error("radio_link: radio daemon closed connection");
      return -1;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      log_error("radio_link: recv failed: %s", strerror(errno));
      return -1;
    }
  }

  int dispatched = 0;
  /* Drain every complete frame already buffered from recv() so libev EV_READ
   * never stalls with unread frames sitting inside p->rxbuf. */
  while ((p->filled - p->taken) >= sizeof(struct radio_link_header)) {
    struct radio_link_header hdr;
    memcpy(&hdr, p->rxbuf + p->taken, sizeof(hdr));
    if (hdr.length > RADIO_LINK_MAX_PAYLOAD) {
      log_error("radio_link: invalid payload len %u", hdr.length);
      return -1;
    }
    if ((p->filled - p->taken) < sizeof(hdr) + hdr.length) break;

    uint8_t *payload = p->rxbuf + p->taken + sizeof(hdr);
    p->taken += sizeof(hdr) + hdr.length;

    if (hdr.type == RADIO_LINK_RX && hdr.length > 0) {
      int fixed_len = frame_fixup_received(payload, (int)hdr.length);
      struct pcap_pkthdr ph;
      gettimeofday(&ph.ts, NULL);
      ph.caplen = (uint32_t)fixed_len;
      ph.len = (uint32_t)fixed_len;
      g_radio_rx_frames++;
      cb(user, &ph, payload);
      dispatched++;
    }
  }
  return dispatched;
}

pcap_t *pcap_open_dead(int linktype, int snaplen) {
  (void)linktype; (void)snaplen;
  return NULL;
}
pcap_dumper_t *pcap_dump_open_append(pcap_t *p, const char *fname) {
  (void)p; (void)fname;
  return NULL;
}
void pcap_dump(u_char *user, const struct pcap_pkthdr *h, const u_char *sp) {
  (void)user; (void)h; (void)sp;
}
void pcap_dump_close(pcap_dumper_t *p) { (void)p; }
void pcap_close(pcap_t *p) { (void)p; }

int wlan_send(const struct io_state *state, const uint8_t *buf, int len) {
  (void)state;
  if (g_wlan.fd < 0 || !buf || len <= 0) return -EINVAL;
  uint8_t tmp[RADIO_LINK_MAX_PAYLOAD];
  if ((size_t)len > sizeof(tmp) - 64) return -EMSGSIZE;
  memcpy(tmp, buf, (size_t)len);
  int out_len = frame_fixup_sent(tmp, len, (int)sizeof(tmp));
  int rc = radio_send_msg(RADIO_LINK_TX, tmp, (uint32_t)out_len);
  if (rc == 0) g_radio_tx_frames++;
  return rc;
}

int host_send(const struct io_state *state, const uint8_t *buf, int len) {
  (void)state;
  if (g_host_fd < 0 || !buf || len <= 0) return -EINVAL;
  if (len >= 6 && memcmp(buf, g_self_mac.ether_addr_octet, 6) == 0) {
    g_unicast_rx++;
  }
  ssize_t n = write(g_host_fd, buf, (size_t)len);
  if (n < 0) {
    g_host_drops++;
    return -errno;
  }
  g_host_rx_frames++;
  return 0;
}

int host_recv(const struct io_state *state, uint8_t *buf, int *len) {
  (void)state;
  if (g_host_fd < 0 || !buf || !len || *len <= 0) return -EINVAL;
  ssize_t n = read(g_host_fd, buf, (size_t)*len);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      *len = 0;
      return 0;
    }
    return -errno;
  }
  if (n > 0) g_host_tx_frames++;
  *len = (int)n;
  return 0;
}
