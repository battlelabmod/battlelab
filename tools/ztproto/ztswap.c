/* Spike for board mp-streamer-mode-throwaway-id, part 2: can one process stop its
 * ZeroTier node and start it again under another identity (another storage folder),
 * and how long does each switch take?
 *
 * Usage: ztswap.exe <dirA> <dirB> [port]
 * Runs A -> B -> A on the no-account ad-hoc network the game uses. For each start it
 * prints the time to online, to on-network (IPv6 assigned), how many of 10 datagrams a
 * `ztping <dir> <port> listen` peer echoed (env ZTSWAP_PEER = its node ID in hex), and
 * how many events arrived. Node IDs are printed only as "same as start 1" / "new".
 * Env ZTSWAP_GAP = ms to wait between stop and start (1000 needed, see the design);
 * ZTSWAP_LEAVE = call zts_net_leave before the stop (ends the process in this build).
 * Build (x86, like the game), from a VS x86 prompt in the repo root:
 *   cl /O2 /MT /DADD_EXPORTS=1 /I src\libzt\include /Fe tools\bin\ztproto-x86\ztswap.exe
 *      tools\ztproto\ztswap.c tools\bin\ztproto-x86\libzt.lib ws2_32.lib shlwapi.lib
 *      iphlpapi.lib shell32.lib advapi32.lib user32.lib
 * Result and the rules it found: docs/MULTIPLAYER-ONLINE.md "Throwaway room ID". */
#include "ZeroTierSockets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static volatile LONG g_events;
static void on_event(void* msg) { (void)msg; InterlockedIncrement(&g_events); }

static int wait_offline(DWORD maxMs)
{
	DWORD t0 = GetTickCount();
	while (GetTickCount() - t0 < maxMs) {
		if (zts_init_from_storage("") == ZTS_ERR_OK) return (int)(GetTickCount() - t0);
		Sleep(20);
	}
	return -1;
}

/* Echoes from a `ztping <dir> <port> listen` peer (UDP 7460): count of 10 tries answered, or < 0. */
static int peer_echo(uint64_t net, uint64_t peer)
{
	char peerstr[ZTS_IP_MAX_STR_LEN] = { 0 };
	zts_addr_compute_6plane_str(net, peer, peerstr, sizeof peerstr);
	int fd = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
	if (fd < 0) return -11;
	struct zts_sockaddr_in6 to = { 0 };
	to.sin6_family = ZTS_AF_INET6;
	to.sin6_port = (uint16_t)(((7460 & 0xff) << 8) | (7460 >> 8));
	zts_inet_pton(ZTS_AF_INET6, peerstr, &to.sin6_addr);
	zts_set_recv_timeout(fd, 1, 0);
	int got = 0;
	for (int i = 0; i < 10; i++) {
		char msg[32], buf[64];
		snprintf(msg, sizeof msg, "ztswap %d", i);
		zts_bsd_sendto(fd, msg, (int)strlen(msg) + 1, 0, (struct zts_sockaddr*)&to, sizeof to);
		int n = zts_bsd_recvfrom(fd, buf, sizeof buf - 1, 0, NULL, NULL);
		if (n > 0) { buf[n] = 0; if (!strcmp(buf, msg)) got++; }
	}
	zts_bsd_close(fd);
	return got;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc < 3) { printf("usage: ztswap <dirA> <dirB> [port]\n"); return 2; }
	unsigned short port = (unsigned short)(argc > 3 ? atoi(argv[3]) : 9996);
	const char* dirs[3] = { argv[1], argv[2], argv[1] };
	uint64_t ids[3] = { 0 };
	uint64_t net = zts_net_compute_adhoc_id(0, 0xffff);
	int ok = 1;
	for (int i = 0; i < 3; i++) {
		CreateDirectoryA(dirs[i], NULL);
		LONG ev0 = g_events;
		int r1 = zts_init_from_storage(dirs[i]);
		int r2 = zts_init_set_port(port);
		int r3 = zts_init_set_event_handler(&on_event);
		DWORD t0 = GetTickCount();
		int r4 = zts_node_start();
		if (r1 || r2 || r3 || r4) { printf("start %d: init %d %d %d start %d\n", i + 1, r1, r2, r3, r4); ok = 0; break; }
		while (!zts_node_is_online() && GetTickCount() - t0 < 60000) Sleep(50);
		DWORD tOnline = GetTickCount() - t0;
		if (!zts_node_is_online()) { printf("start %d: not online after 60 s\n", i + 1); ok = 0; break; }
		ids[i] = zts_node_get_id();
		int rj = zts_net_join(net);
		while ((!zts_net_transport_is_ready(net) || !zts_addr_is_assigned(net, ZTS_AF_INET6)) && GetTickCount() - t0 < 90000) Sleep(50);
		DWORD tNet = GetTickCount() - t0;
		int onNet = zts_addr_is_assigned(net, ZTS_AF_INET6);
		/* a datagram to the node's own address is not looped back by the tap, so reachability needs a peer */
		uint64_t peer = getenv("ZTSWAP_PEER") ? strtoull(getenv("ZTSWAP_PEER"), NULL, 16) : 0;
		int echo = (onNet && peer) ? peer_echo(net, peer) : -1;
		const char* who = i == 0 ? "first" : ids[i] == ids[0] ? "same as start 1" : "new (not start 1)";
		printf("start %d (%s): online %lu ms, join %d, on network %s %lu ms, peer echoes %d/10, events %ld, node %s\n",
			i + 1, i == 1 ? "dirB" : "dirA", tOnline, rj, onNet ? "yes" : "NO", tNet, echo, g_events - ev0, who);
		if (!onNet || (peer && echo < 5)) ok = 0;
		if (i < 2) {
			if (getenv("ZTSWAP_LEAVE")) { printf("  leave...\n"); zts_net_leave(net); Sleep(1000); }
			DWORD ts = GetTickCount();
			printf("  stop...\n");
			int rs = zts_node_stop();
			printf("  stop returned %d, waiting...\n", rs);
			int off = wait_offline(30000);
			printf("stop %d: %d, offline after %d ms (stop call %lu ms)\n", i + 1, rs, off, GetTickCount() - ts);
			if (rs || off < 0) { ok = 0; break; }
			/* the old service thread disables events ZTS_CALLBACK_PROCESSING_INTERVAL * 2 after it ends:
			   a start before that loses every event of the new node */
			if (getenv("ZTSWAP_GAP")) Sleep((DWORD)atoi(getenv("ZTSWAP_GAP")));
		}
	}
	if (ok) ok = ids[1] != ids[0] && ids[2] == ids[0];
	printf("RESULT %s\n", ok ? "PASS: restart under another identity works in one process" : "FAIL");
	return ok ? 0 : 1;
}
