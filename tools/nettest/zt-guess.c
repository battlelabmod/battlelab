/* Guessing a Room Code's 20-bit secret (board bug-roomcode-guess-limit-gaps): no answer may tell a guesser that a code is
 * right, and guessing must not lock anybody out. The real zt.c as a host, its clock and ZeroTier's sends faked; no sockets,
 * no game. scripts/test-net-layer.ps1 */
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

enum { HOST = 0x1111, RIGHT = 12345 };
static int failed;

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

/* This node says hello with that secret; returns the type of the host's answer, 0 = none. */
static int hello(uint64_t node, uint32_t secret, const char* ident)
{
	uint8_t f[F_MAX], mine[32];
	char code[ZT_CODE_LEN + 1] = { 0 }, seed[64];
	struct zts_sockaddr_in6 from;
	uint8_t* ip = (uint8_t*)&from.sin6_addr;
	memset(&from, 0, sizeof from);
	for (int i = 0; i < 5; i++) ip[5 + i] = (uint8_t)(node >> (32 - 8 * i));
	memcpy(mine, g_key, 32);
	make_code(HOST, secret, code);
	sha256(seed, snprintf(seed, sizeof seed, "Battle Lab invite v1:%s", code), g_key);
	g_self = node;
	int const n = build(f, T_HELLO, 0, 0, 0, ident, (int)strlen(ident));
	g_self = HOST;
	memcpy(g_key, mine, 32);
	watch = node;
	answered = 0;
	on_frame(f, n, &from);
	return answered;
}
static const char ID[] = "v=1.0\nname=Tester\n", OLD[] = "v=0.9\nname=Tester\n";

static void room(int approval)
{
	tick += 3600000;
	g_cfg.approval = approval;
	zt_session(1, "", 1);   /* New code; then the one this check knows */
	g_secret = RIGHT;
	apply_session();
	g_nmembers = g_nfriends = 0;
	g_active = 1;
}

/* Wrong codes from 100 senders in turn, so that none of them is ignored for its own ones. */
static void attack(void) { for (int i = 0; i < 1000; i++) hello(0x9000 + i % 100, 100000 + i, ID); }

int main(void)
{
	char dir[MAX_PATH], who[32];
	uint64_t node = 0;
	GetTempPathA(sizeof dir - 16, dir);
	strcat(dir, "zt-guess");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, ID);
	g_self = g_real = HOST;
	g_fd = 1;
	g_state = 3;

	room(0);
	for (int i = 0; i < 5; i++) hello(1, i, ID);
	check("approval off: five wrong codes, then the right one: let in", hello(1, RIGHT, ID) == T_MEMBERS);
	for (int i = 0; i < 40; i++) hello(2, i, ID);
	check("approval off: 40 wrong codes, then the right one: no answer", hello(2, RIGHT, ID) == 0);
	check("... nor to another version", hello(2, RIGHT, OLD) == 0);

	for (int approval = 0; approval < 2; approval++) {
		printf("approval %s:\n", approval ? "on" : "off");
		room(approval);
		int const open = approval ? T_WAIT : T_MEMBERS;
		for (int s = 0; s < 20; s++) { tick += 1000; for (int i = 0; i < 50; i++) hello(0x8000 + i, 777, ID); }
		check("50 players calling with the old code are no attack", hello(3, RIGHT, ID) == open);
		if (approval) { zt_door_decide(3, 1); hello(3, RIGHT, ID); }
		attack();
		check("codes guessed from many senders: a stranger's right code gets no answer", hello(4, RIGHT, ID) == 0);
		check("... nor does one with another version", hello(5, RIGHT, OLD) == 0);
		tick += 100;
		check("... but the host is asked", zt_door_pending(&node, who, sizeof who) && node == 4);
		zt_door_decide(4, 1);
		check("... and Allow lets them in", hello(4, RIGHT, ID) == T_MEMBERS);
		hello(6, RIGHT, ID);
		watch = 6; answered = 0;
		zt_door_decide(6, 0);
		check("... Deny says nothing", !answered && hello(6, RIGHT, ID) == 0);
		hello(10, RIGHT, ID);
		check("a member is answered", hello(3, RIGHT, ID) == T_MEMBERS);
		g_nmembers = 0;
		check("... and gets back in", hello(3, RIGHT, ID) == T_MEMBERS);
		g_friends[0] = 7; g_nfriends = 1;
		check("a friend gets in", hello(7, RIGHT, ID) == T_MEMBERS);
		g_rejoinVaddr[0] = vaddr_of(8); g_nrejoin = 1;
		check("a player of a restarted host's match gets in", hello(8, RIGHT, ID) == T_MEMBERS);
		g_nrejoin = 0;
		tick += GUESS_WINDOW_MS + 1000;
		check("ten minutes later everything is as before", hello(9, RIGHT, ID) == open);
		check("... also for one who got no answer", hello(10, RIGHT, ID) == open);
		hello(6, RIGHT, ID);
		check("... and whoever was denied has to ask again", hello(6, RIGHT, ID) == T_WAIT);
	}

	tree_delete(dir);
	printf(failed ? "FAIL zt-guess (%d)\n" : "PASS zt-guess\n", failed);
	return failed != 0;
}
