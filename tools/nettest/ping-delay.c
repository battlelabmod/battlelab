/* The test stand-in's late ping answers (netpeer --ping-delay) must not queue behind each other:
 * two members that ping at the same moment each get their answer one delay later. The real zt.c; no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "ZeroTierSockets.h"

static volatile LONG answers;
static volatile DWORD lastAnswer;
static int t_6plane(uint64_t net, uint64_t node, struct zts_sockaddr_storage* a) { (void)net; (void)node; memset(a, 0, sizeof *a); return 0; }
static ssize_t t_sendto(int fd, const void* f, size_t n, int fl, const struct zts_sockaddr* a, zts_socklen_t al)
{
	(void)fd; (void)fl; (void)a; (void)al;
	if (((const uint8_t*)f)[4] == 7) { lastAnswer = GetTickCount(); InterlockedIncrement(&answers); }   /* 7: a ping's answer */
	return (ssize_t)n;
}
#define zts_addr_compute_6plane t_6plane
#define zts_bsd_sendto t_sendto
#include "zt.c"

enum { HOST = 0x1111, A = 0x2222, B = 0x3333 };

static void ping(uint64_t node)
{
	uint8_t f[F_MAX];
	struct zts_sockaddr_in6 from;
	uint8_t* ip = (uint8_t*)&from.sin6_addr;
	DWORD sent = GetTickCount();
	memset(&from, 0, sizeof from);
	for (int i = 0; i < 5; i++) ip[5 + i] = (uint8_t)(node >> (32 - 8 * i));
	g_self = node;
	int const n = frame_head(f, T_PING, 0, 0, 0, &sent, 4);
	skey_tag(node, f, n);   /* the pair's session key (key_for): the same on both sides */
	g_self = HOST;
	on_frame(f, n + F_TAG, &from);
}

/* A session key with this node, as the T_SKEY exchange would have made it (no identities here). */
static void key_for(uint64_t node)
{
	EnterCriticalSection(&g_mlock);
	skey_t* e = skey_find(node, 1);
	memset(e->key, (int)(node & 0xFF), sizeof e->key);
	e->ok = 1;
	LeaveCriticalSection(&g_mlock);
}

int main(void)
{
	char dir[MAX_PATH];
	GetTempPathA(sizeof dir - 16, dir);
	strcat(dir, "ping-delay");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	g_cfg.pongDelayMs = 300;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, "v=1.0\nname=Tester\n");
	g_self = g_real = HOST;
	g_fd = 1;
	g_state = 3;
	zt_session(1, "", 1);
	apply_session();
	g_active = 1;
	g_frameGen = g_sessGen;   /* as on_frame does: zt_session closed a session */
	touch(A);
	touch(B);
	key_for(A);
	key_for(B);

	DWORD const start = GetTickCount();
	ping(A);
	ping(B);
	for (int i = 0; i < 100 && answers < 2; i++) Sleep(20);
	int const ms = answers == 2 ? (int)(lastAnswer - start) : -1;
	int const ok = ms >= 280 && ms < 500;
	printf("%s two pings at once, answers 300 ms late: the second came after %d ms\n", ok ? "ok  " : "FAIL", ms);
	return !ok;
}
