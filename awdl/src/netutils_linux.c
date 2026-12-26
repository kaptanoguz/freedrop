/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure-libc Linux netutils (NETLINK_ROUTE neighbor management + radio_link channel control). */
#define _GNU_SOURCE
#include "netutils.h"

#include <errno.h>
#include <linux/if.h>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "log.h"

int awdl_linux_send_set_channel(int channel);

static int g_nl_fd = -1;
static uint32_t g_nl_seq = 1;

int netutils_init(void) {
  if (g_nl_fd >= 0) return 0;
  g_nl_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
  if (g_nl_fd < 0) {
    log_error("netutils: socket(AF_NETLINK) failed: %s", strerror(errno));
    return -errno;
  }
  struct sockaddr_nl sa;
  memset(&sa, 0, sizeof(sa));
  sa.nl_family = AF_NETLINK;
  if (bind(g_nl_fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
    int err = -errno;
    close(g_nl_fd);
    g_nl_fd = -1;
    return err;
  }
  return 0;
}

void netutils_cleanup(void) {
  if (g_nl_fd >= 0) {
    close(g_nl_fd);
    g_nl_fd = -1;
  }
}

int set_monitor_mode(int ifindex) { (void)ifindex; return 0; }

int is_channel_available(int ifindex, int channel, bool *is_available) {
  (void)ifindex; (void)channel;
  if (is_available) *is_available = true;
  return 0;
}

int set_channel(int ifindex, int channel) {
  (void)ifindex;
  return awdl_linux_send_set_channel(channel);
}

int link_up(int ifindex) { (void)ifindex; return 0; }
int link_down(int ifindex) { (void)ifindex; return 0; }

int link_ether_addr_get(const char *ifname, struct ether_addr *addr) {
  int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (s < 0) return -errno;
  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
  int rc = ioctl(s, SIOCGIFHWADDR, &ifr);
  int err = errno;
  close(s);
  if (rc < 0) return -err;
  memcpy(addr->ether_addr_octet, ifr.ifr_hwaddr.sa_data, 6);
  return 0;
}

int get_hostname(char *name, size_t len) {
  if (!name || len == 0) return -EINVAL;
  if (gethostname(name, len - 1) < 0) return -errno;
  name[len - 1] = '\0';
  return 0;
}

void rfc4291_addr(const struct ether_addr *eth, struct in6_addr *in6) {
  memset(in6, 0, sizeof(*in6));
  in6->s6_addr[0] = 0xfe;
  in6->s6_addr[1] = 0x80;
  in6->s6_addr[8] = eth->ether_addr_octet[0] ^ 0x02;
  in6->s6_addr[9] = eth->ether_addr_octet[1];
  in6->s6_addr[10] = eth->ether_addr_octet[2];
  in6->s6_addr[11] = 0xff;
  in6->s6_addr[12] = 0xfe;
  in6->s6_addr[13] = eth->ether_addr_octet[3];
  in6->s6_addr[14] = eth->ether_addr_octet[4];
  in6->s6_addr[15] = eth->ether_addr_octet[5];
}

static int nl_add_attr(struct nlmsghdr *nlh, size_t max_len, int type,
                       const void *data, size_t len) {
  size_t attr_len = RTA_LENGTH(len);
  if (NLMSG_ALIGN(nlh->nlmsg_len) + RTA_ALIGN(attr_len) > max_len) return -EMSGSIZE;
  struct rtattr *rta = (struct rtattr *)((uint8_t *)nlh + NLMSG_ALIGN(nlh->nlmsg_len));
  rta->rta_type = (unsigned short)type;
  rta->rta_len = (unsigned short)attr_len;
  memcpy(RTA_DATA(rta), data, len);
  nlh->nlmsg_len = (uint32_t)(NLMSG_ALIGN(nlh->nlmsg_len) + RTA_ALIGN(attr_len));
  return 0;
}

static int neigh_op(int cmd, int flags, int ifindex,
                    const struct ether_addr *lladdr, const struct in6_addr *in6) {
  if (g_nl_fd < 0) return -ENOTCONN;
  uint8_t buf[256];
  memset(buf, 0, sizeof(buf));
  struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
  struct ndmsg *ndm = (struct ndmsg *)NLMSG_DATA(nlh);
  nlh->nlmsg_len = NLMSG_LENGTH(sizeof(*ndm));
  nlh->nlmsg_type = (uint16_t)cmd;
  nlh->nlmsg_flags = (uint16_t)(NLM_F_REQUEST | flags);
  nlh->nlmsg_seq = g_nl_seq++;
  ndm->ndm_family = AF_INET6;
  ndm->ndm_ifindex = ifindex;
  ndm->ndm_state = (cmd == RTM_NEWNEIGH) ? NUD_PERMANENT : 0;
  ndm->ndm_type = RTN_UNICAST;

  nl_add_attr(nlh, sizeof(buf), NDA_DST, in6->s6_addr, 16);
  if (lladdr) {
    nl_add_attr(nlh, sizeof(buf), NDA_LLADDR, lladdr->ether_addr_octet, 6);
  }
  return (send(g_nl_fd, buf, nlh->nlmsg_len, 0) < 0) ? -errno : 0;
}

int neighbor_add(int ifindex, const struct ether_addr *eth, const struct in6_addr *in6) {
  return neigh_op(RTM_NEWNEIGH, NLM_F_CREATE | NLM_F_REPLACE, ifindex, eth, in6);
}

int neighbor_remove(int ifindex, const struct in6_addr *in6) {
  return neigh_op(RTM_DELNEIGH, 0, ifindex, NULL, in6);
}

int neighbor_add_rfc4291(int ifindex, const struct ether_addr *eth) {
  struct in6_addr in6;
  rfc4291_addr(eth, &in6);
  return neighbor_add(ifindex, eth, &in6);
}

int neighbor_remove_rfc4291(int ifindex, const struct ether_addr *eth) {
  struct in6_addr in6;
  rfc4291_addr(eth, &in6);
  return neighbor_remove(ifindex, &in6);
}
