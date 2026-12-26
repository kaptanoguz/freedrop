/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <ev.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "channel.h"
#include "core.h"
#include "frame_fixup.h"
#include "log.h"
#include "win_internal.h"

void awdl_linux_set_socket_path(const char *path);
void awdl_linux_set_mtu(int mtu);
int awdl_linux_radio_channel(void);

static struct daemon_state g_state;
static struct ev_loop *g_loop = NULL;

static void on_sig(struct ev_loop *loop, ev_signal *w, int revents) {
  (void)w; (void)revents;
  log_info("signal received, shutting down awdld...");
  ev_break(loop, EVBREAK_ALL);
}

static struct awdl_chan make_awdl_chan(int ch) {
  if (ch == 44) return CHAN_OPCLASS_44;
  if (ch == 149) return CHAN_OPCLASS_149;
  if (ch == 6) return CHAN_OPCLASS_6;
  struct awdl_chan c = { .opclass = { .chan_num = (uint8_t)ch, .opclass = (ch <= 14) ? 0x51 : 0x80 } };
  return c;
}

static void on_stats(struct ev_loop *loop, ev_timer *w, int revents) {
  (void)loop; (void)w; (void)revents;
  int npeers = 0;
  awdl_peers_it_t it = awdl_peers_it_new(g_state.awdl_state.peers.peers);
  struct awdl_peer *p = NULL;
  while (awdl_peers_it_next(it, &p) == PEERS_OK) npeers++;
  awdl_peers_it_free(it);
  log_info("awdld stats: peers=%d rx_unicast=%llu host_drops=%llu",
           npeers, winawdl_unicast_rx(), winawdl_host_drops());
}

int main(int argc, char **argv) {
  const char *sock_path = "/run/freedrop/radio.sock";
  const char *host_if = "awdl0";
  const char *fixed_mac = NULL;
  int channel = 6;
  int mtu = 1450;
  int verbose = 0;
  int he = 0;
  int no_ldpc = 0;
  int no_rot = 1; /* Linux Phase 2 keeps MAC rotation off by default */

  static struct option long_opts[] = {
    {"socket", required_argument, 0, 's'},
    {"host", required_argument, 0, 'i'},
    {"channel", required_argument, 0, 'c'},
    {"addr", required_argument, 0, 'a'},
    {"mtu", required_argument, 0, 'M'},
    {"verbose", no_argument, 0, 'v'},
    {0, 0, 0, 0}
  };

  int opt;
  while ((opt = getopt_long(argc, argv, "s:i:c:a:M:vHLR", long_opts, NULL)) != -1) {
    switch (opt) {
    case 's': sock_path = optarg; break;
    case 'i': host_if = optarg; break;
    case 'c': channel = atoi(optarg); break;
    case 'a': fixed_mac = optarg; break;
    case 'M': mtu = atoi(optarg); break;
    case 'v': verbose++; break;
    case 'H': he = 1; break;
    case 'L': no_ldpc = 1; break;
    case 'R': no_rot = 1; break;
    default:
      fprintf(stderr, "Usage: %s [-s sock] [-i awdl0] [-c ch] [-a mac] [-M mtu] [-H] [-L] [-v]\n", argv[0]);
      return 1;
    }
  }

  log_set_level(verbose >= 2 ? LOG_TRACE : verbose == 1 ? LOG_DEBUG : LOG_INFO);
  awdl_linux_set_socket_path(sock_path);
  awdl_linux_set_mtu(mtu);
  if (fixed_mac && winawdl_set_fixed_mac(fixed_mac) < 0) {
    fprintf(stderr, "Invalid fixed MAC (must be locally-administered unicast): %s\n", fixed_mac);
    return 1;
  }
  frame_fixup_set_he(he);
  frame_fixup_set_rx_ldpc(no_ldpc ? 0 : 1);
  winawdl_set_bh_rotation(no_rot ? 0 : 1);

  struct awdl_chan chan = make_awdl_chan(channel);
  if (awdl_init(&g_state, sock_path, host_if, chan, NULL) < 0) {
    fprintf(stderr, "awdl_init failed\n");
    return 2;
  }

  /* Match actual channel negotiated by radio_link HELLO if different */
  int rch = awdl_linux_radio_channel();
  if (rch > 0 && rch != channel) {
    log_info("Radio negotiated channel %d (overriding CLI %d)", rch, channel);
    g_state.awdl_state.channel.current = make_awdl_chan(rch);
  }

  g_loop = EV_DEFAULT;
  ev_signal sig_int, sig_term;
  ev_signal_init(&sig_int, on_sig, SIGINT);
  ev_signal_init(&sig_term, on_sig, SIGTERM);
  ev_signal_start(g_loop, &sig_int);
  ev_signal_start(g_loop, &sig_term);

  ev_timer stat_timer;
  ev_timer_init(&stat_timer, on_stats, 3.0, 3.0);
  ev_timer_start(g_loop, &stat_timer);

  awdl_schedule(g_loop, &g_state);
  log_info("awdld running on %s (socket=%s ch=%d)", host_if, sock_path, rch > 0 ? rch : channel);
  ev_run(g_loop, 0);

  ev_timer_stop(g_loop, &stat_timer);
  awdl_free(&g_state);
  log_info("awdld stopped cleanly");
  return 0;
}
