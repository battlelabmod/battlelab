/*
 * ztping: prototype for board ticket mp-zerotier-proto.
 *
 * Joins the ZeroTier ad-hoc network ff0000ffff000000 (no controller, no account) through libzt
 * and measures UDP round trips to a peer found from its node ID alone.
 *
 *   ztping <storage-dir> <zt-udp-port> listen
 *   ztping <storage-dir> <zt-udp-port> ping <peer-node-id-hex> [count]
 *
 * Two instances on one PC need different storage dirs (identities) and ports.
 * The peer address is computed, not exchanged: 6plane(netId, nodeId).
 */
#include "ZeroTierSockets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define APP_PORT 7460

static double now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* Last known path per peer: 0 unknown, 1 relayed through ZeroTier's servers, 2 direct.
   Events also arrive for ZeroTier's own servers (their role isn't reliable), so we keep
   every peer and look up the one we test with. */
#define MAX_PEERS 64
static volatile uint64_t g_ids[MAX_PEERS];
static volatile int g_states[MAX_PEERS];
static volatile uint64_t g_peer;   /* the peer we test with (0 = not known yet) */

static void on_event(void* msg)
{
    zts_event_msg_t* m = (zts_event_msg_t*)msg;
    if (!m->peer) return;
    if (m->event_code != ZTS_EVENT_PEER_DIRECT && m->event_code != ZTS_EVENT_PEER_RELAY) return;
    int st = m->event_code == ZTS_EVENT_PEER_DIRECT ? 2 : 1;
    uint64_t id = m->peer->peer_id;
    for (int i = 0; i < MAX_PEERS; i++) {
        if (g_ids[i] == id || g_ids[i] == 0) { g_ids[i] = id; g_states[i] = st; break; }
    }
    if (id == g_peer) {
        printf("[path] %010llx now %s\n", (unsigned long long)id, st == 2 ? "DIRECT" : "RELAYED");
        fflush(stdout);
    }
}

static int path_of(uint64_t id)
{
    for (int i = 0; i < MAX_PEERS && g_ids[i]; i++)
        if (g_ids[i] == id) return g_states[i];
    return 0;
}

/* 6plane address: fc, 4 bytes (net id halves xored), 5 bytes node id, ... */
static uint64_t node_of_6plane(const struct zts_sockaddr_in6* a)
{
    const unsigned char* b = (const unsigned char*)&a->sin6_addr;
    uint64_t id = 0;
    for (int i = 5; i < 10; i++) id = (id << 8) | b[i];
    return id;
}

static int cmp_double(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char** argv)
{
    if (argc < 4) {
        printf("usage: ztping <dir> <port> listen | ping <peer-node-id> [count]\n");
        return 2;
    }
    const char* dir = argv[1];
    unsigned short port = (unsigned short)atoi(argv[2]);
    int pinging = strcmp(argv[3], "ping") == 0;
    uint64_t peer = pinging && argc > 4 ? strtoull(argv[4], NULL, 16) : 0;
    int count = pinging && argc > 5 ? atoi(argv[5]) : 50;

    uint64_t net = zts_net_compute_adhoc_id(0, 0xffff);
    g_peer = peer;
    zts_init_from_storage(dir);
    zts_init_set_port(port);
    zts_init_set_event_handler(&on_event);

    double t0 = now_ms();
    zts_node_start();
    while (!zts_node_is_online()) zts_util_delay(50);
    uint64_t me = zts_node_get_id();
    printf("node %010llx online after %.0f ms (connecting to ZeroTier...)\n", (unsigned long long)me, now_ms() - t0);

    if (zts_net_join(net) != ZTS_ERR_OK) { printf("join failed\n"); return 1; }
    while (!zts_net_transport_is_ready(net)) zts_util_delay(50);
    char mine[ZTS_IP_MAX_STR_LEN] = { 0 };
    zts_addr_compute_6plane_str(net, me, mine, sizeof mine);
    while (!zts_addr_is_assigned(net, ZTS_AF_INET6)) zts_util_delay(50);
    char got6[ZTS_IP_MAX_STR_LEN] = { 0 };
    zts_addr_get_str(net, ZTS_AF_INET6, got6, sizeof got6);
    printf("joined %016llx after %.0f ms, address %s\n", (unsigned long long)net, now_ms() - t0, got6);
    if (strcmp(got6, mine) != 0) printf("WARNING: computed 6plane address %s differs\n", mine);
    fflush(stdout);

    int fd = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
    if (fd < 0) { printf("socket failed %d\n", fd); return 1; }

    if (!pinging) {
        struct zts_sockaddr_in6 a = { 0 };
        a.sin6_family = ZTS_AF_INET6;
        a.sin6_port = (unsigned short)(((APP_PORT & 0xff) << 8) | (APP_PORT >> 8));
        a.sin6_addr = zts_in6addr_any;
        if (zts_bsd_bind(fd, (struct zts_sockaddr*)&a, sizeof a) < 0) { printf("bind failed\n"); return 1; }
        printf("\n=====================================================\n");
        printf("  READY. Send your friend this test ID:  %010llx\n", (unsigned long long)me);
        printf("  Leave this window open until they are done.\n");
        printf("=====================================================\n\n");
        fflush(stdout);
        int answered = 0;
        for (;;) {
            char buf[1500];
            struct zts_sockaddr_in6 from;
            zts_socklen_t fl = sizeof from;
            int n = zts_bsd_recvfrom(fd, buf, sizeof buf, 0, (struct zts_sockaddr*)&from, &fl);
            if (n > 0) {
                zts_bsd_sendto(fd, buf, n, 0, (struct zts_sockaddr*)&from, fl);
                uint64_t who = node_of_6plane(&from);
                if (who != g_peer) { g_peer = who; printf("friend %010llx connected\n", (unsigned long long)who); }
                if (++answered == 1 || answered % 25 == 0) {
                    int p = path_of(who);
                    printf("answered %d pings (path %s)\n", answered, p == 2 ? "DIRECT" : p == 1 ? "RELAYED" : "?");
                    fflush(stdout);
                }
            }
        }
    }
    if (!peer) { printf("ERROR: no valid test ID given\n"); return 2; }

    char peerstr[ZTS_IP_MAX_STR_LEN] = { 0 };
    zts_addr_compute_6plane_str(net, peer, peerstr, sizeof peerstr);
    printf("peer %010llx -> %s\n", (unsigned long long)peer, peerstr);
    struct zts_sockaddr_in6 to = { 0 };
    to.sin6_family = ZTS_AF_INET6;
    to.sin6_port = (unsigned short)(((APP_PORT & 0xff) << 8) | (APP_PORT >> 8));
    zts_inet_pton(ZTS_AF_INET6, peerstr, &to.sin6_addr);

    struct zts_timeval tv = { 1, 0 };
    zts_bsd_setsockopt(fd, ZTS_SOL_SOCKET, ZTS_SO_RCVTIMEO, &tv, sizeof tv);

    /* rtts[path][k]: path 0 = unknown, 1 = relayed, 2 = direct (state when the reply arrived) */
    double* rtts[3];
    int nr[3] = { 0, 0, 0 };
    for (int p = 0; p < 3; p++) rtts[p] = (double*)malloc(sizeof(double) * (count + 1));
    double first = -1, tstart = now_ms();
    int got = 0;
    for (int i = 0; i < count; i++) {
        char msg[64], buf[1500];
        snprintf(msg, sizeof msg, "ping %d", i);
        double s = now_ms();
        zts_bsd_sendto(fd, msg, (int)strlen(msg) + 1, 0, (struct zts_sockaddr*)&to, sizeof to);
        int ok = 0;
        while (now_ms() - s < 1000) {   /* skip late replies to earlier pings */
            int n = zts_bsd_recvfrom(fd, buf, sizeof buf, 0, NULL, NULL);
            if (n <= 0) break;
            buf[n < (int)sizeof buf ? n : (int)sizeof buf - 1] = 0;
            if (strcmp(buf, msg) == 0) { ok = 1; break; }
        }
        double rtt = now_ms() - s;
        if (ok) {
            if (first < 0) { first = now_ms() - tstart; printf("first reply after %.0f ms\n", first); }
            got++;
            int p = path_of(peer);
            rtts[p][nr[p]++] = rtt;
            printf("reply %3d: %7.2f ms  %s\n", i, rtt, p == 2 ? "direct" : p == 1 ? "relayed" : "");
        } else {
            printf("timeout %d\n", i);
        }
        fflush(stdout);
        zts_util_delay(200);
    }
    printf("\nRESULT: %d/%d replies (%d lost)\n", got, count, count - got);
    const char* names[3] = { "unknown path", "RELAYED", "DIRECT" };
    for (int p = 2; p >= 0; p--) {
        if (!nr[p]) continue;
        qsort(rtts[p], nr[p], sizeof(double), cmp_double);
        double sum = 0;
        for (int k = 0; k < nr[p]; k++) sum += rtts[p][k];
        printf("RESULT %-12s %3d replies: min %.1f  median %.1f  avg %.1f  p95 %.1f  max %.1f ms\n", names[p], nr[p],
               rtts[p][0], rtts[p][nr[p] / 2], sum / nr[p], rtts[p][(nr[p] * 95) / 100 < nr[p] ? (nr[p] * 95) / 100 : nr[p] - 1],
               rtts[p][nr[p] - 1]);
    }
    printf("RESULT final path: %s\n", names[path_of(peer)]);
    fflush(stdout);
    zts_node_stop();
    return got ? 0 : 1;
}
