/* One late ping must not change a member's round trip (board bug-net-start-ahead-one-ping): a match starts with an order delay
 * sized from it. The real zt.c with its clock faked; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "ZeroTierSockets.h"

static DWORD tick = 100000000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
static uint64_t toNode;                  /* who the last frame went to */
static int answered;                     /* the last answer to the node under test: its frame type */
static uint64_t watch;
static int t_6plane(uint64_t net, uint64_t node, struct zts_sockaddr_storage* a) { (void)net; memset(a, 0, sizeof *a); toNode = node; return 0; }
static ssize_t t_sendto(int fd, const void* f, size_t n, int fl, const struct zts_sockaddr* a, zts_socklen_t al)
{
	(void)fd; (void)fl; (void)a; (void)al;
	if (toNode == watch) answered = ((const uint8_t*)f)[4];
	return (ssize_t)n;
}
#define GetTickCount t_GetTickCount
#define zts_addr_compute_6plane t_6plane
#define zts_bsd_sendto t_sendto
#include "zt.c"

enum { HOST = 0x1111, FRIEND = 0x2222 };
static int failed;

static void pong(int ms)
{
	uint8_t f[F_MAX];
	struct zts_sockaddr_in6 from;
	uint8_t* ip = (uint8_t*)&from.sin6_addr;
	DWORD sent = tick;
	memset(&from, 0, sizeof from);
	for (int i = 0; i < 5; i++) ip[5 + i] = (uint8_t)((uint64_t)FRIEND >> (32 - 8 * i));
	tick += ms;
	g_self = FRIEND;
	int const n = build(f, T_PONG, 0, 0, 0, &sent, 4);
	g_self = HOST;
	on_frame(f, n, &from);
	tick += 2000;
}

static void expect(const char* what, int want)
{
	int rtt = -1;
	zt_member_ping(vaddr_of(FRIEND), &rtt, NULL);
	printf("%s %s: %d ms\n", rtt == want ? "ok  " : "FAIL", what, rtt);
	failed += rtt != want;
}

int main(void)
{
	char dir[MAX_PATH];
	GetTempPathA(sizeof dir - 16, dir);
	strcat(dir, "ping-median");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, "v=1.0\nname=Tester\n");
	g_self = g_real = HOST;
	g_fd = 1;
	g_state = 3;
	zt_session(1, "", 1);
	apply_session();
	g_active = 1;
	touch(FRIEND);

	pong(297); expect("the first reading counts at once", 297);
	pong(1500); expect("a late second reading changes nothing", 297);
	pong(300); pong(301); pong(298); expect("still the link's ping after more readings", 300);
	pong(1500); expect("a second late reading soon after changes next to nothing", 301);
	pong(600); pong(600); pong(600); expect("a link that really got slower shows within a few readings", 600);
	return failed != 0;
}
