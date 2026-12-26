/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal pcap shim for Linux awdld (frames arrive over AF_UNIX radio_link). */
#pragma once

#include <stdint.h>
#include <sys/time.h>

#ifndef DLT_IEEE802_11_RADIO
#define DLT_IEEE802_11_RADIO 127
#endif

typedef struct pcap pcap_t;
typedef struct pcap_dumper pcap_dumper_t;
typedef unsigned char u_char;

struct pcap_pkthdr {
  struct timeval ts;
  uint32_t caplen;
  uint32_t len;
};

typedef void (*pcap_handler)(uint8_t *user, const struct pcap_pkthdr *h, const uint8_t *bytes);

int pcap_dispatch(pcap_t *p, int cnt, pcap_handler cb, uint8_t *user);
pcap_t *pcap_open_dead(int linktype, int snaplen);
pcap_dumper_t *pcap_dump_open_append(pcap_t *p, const char *fname);
void pcap_dump(u_char *user, const struct pcap_pkthdr *h, const u_char *sp);
void pcap_dump_close(pcap_dumper_t *p);
void pcap_close(pcap_t *p);
