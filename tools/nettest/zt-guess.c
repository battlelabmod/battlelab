/* Guessing a Room Code's 20-bit secret: no answer may tell a guesser that a code is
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
static uint64_t gotPub[64];              /* nodes the host sent its session key frame (its public identity) to */
static int ngotPub;
static int t_6plane(uint64_t net, uint64_t node, struct zts_sockaddr_storage* a) { (void)net; memset(a, 0, sizeof *a); toNode = node; return 0; }
static ssize_t t_sendto(int fd, const void* f, size_t n, int fl, const struct zts_sockaddr* a, zts_socklen_t al)
{
	(void)fd; (void)fl; (void)a; (void)al;
	if (toNode == watch) answered = ((const uint8_t*)f)[4];
	if (((const uint8_t*)f)[4] == 11 && ngotPub < 64) gotPub[ngotPub++] = toNode;   /* 11: T_SKEY */
	return (ssize_t)n;
}
#define GetTickCount t_GetTickCount
#define zts_addr_compute_6plane t_6plane
#define zts_bsd_sendto t_sendto
#include "zt.c"

enum { HOST = 0x1111, RIGHT = 12345 };
static int failed;

/* No ZeroTier identities here: a public identity is "<node in hex>:fake", and the pair's key a hash of both nodes, the
   same from either side (ztid.cpp is not linked; zt.c's identity check calls this). */
static void fake_pair(uint64_t a, uint64_t b, uint8_t key[32])
{
	uint64_t const lo = a < b ? a : b, hi = a < b ? b : a, in[2] = { lo, hi };
	sha256(in, sizeof in, key);
}
int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32])
{
	if (_strtoui64(pub, NULL, 16) != node || !strstr(pub, ":fake")) return -1;
	fake_pair(node, HOST, key);
	return 0;
}

static int got_pub(uint64_t node)
{
	for (int i = 0; i < ngotPub; i++) if (gotPub[i] == node) return 1;
	return 0;
}

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

/* This node calls with that secret as a joiner does: its session key frame (signed with that code's key), then, once
   it has ever had the host's public identity, its hello signed with the session key it makes from that code. Returns
   the type of the host's answer to the hello, else to the key frame, 0 = none. */
static int hello(uint64_t node, uint32_t secret, const char* ident)
{
	uint8_t f[F_MAX], mine[32], code_key[32], pk[32], k[32], in[sizeof SKEY_LABEL - 1 + 32], b[40];
	char code[ZT_CODE_LEN + 1] = { 0 }, seed[64];
	struct zts_sockaddr_in6 from;
	uint8_t* ip = (uint8_t*)&from.sin6_addr;
	memset(&from, 0, sizeof from);
	for (int i = 0; i < 5; i++) ip[5 + i] = (uint8_t)(node >> (32 - 8 * i));
	make_code(HOST, secret, code);
	sha256(seed, snprintf(seed, sizeof seed, "Battle Lab invite v1:%s", code), code_key);
	b[0] = (uint8_t)snprintf((char*)b + 1, sizeof b - 1, "%010llx:fake", (unsigned long long)node);
	memcpy(mine, g_key, 32);
	memcpy(g_key, code_key, 32);
	g_self = node;
	int n = frame_head(f, T_SKEY, S_WANT, 0, 0, b, 1 + b[0]);
	hmac(f, n, k);
	memcpy(f + n, k, F_TAG);
	g_self = HOST;
	memcpy(g_key, mine, 32);
	watch = node;
	answered = 0;
	g_valCount = 0;   /* (the clock stands still here: the identity checks' rate limit would hold the next callers) */
	on_frame(f, n + F_TAG, &from);
	int const keyAnswer = answered;
	if (!got_pub(node)) return keyAnswer;   /* it can't make the session key */
	fake_pair(node, HOST, pk);
	memcpy(in, SKEY_LABEL, sizeof SKEY_LABEL - 1);
	memcpy(in + sizeof SKEY_LABEL - 1, pk, 32);
	hmac_k(code_key, in, sizeof in, k);
	g_self = node;
	n = frame_head(f, T_HELLO, 0, 0, 0, ident, (int)strlen(ident));
	hmac_k(k, f, n, pk);
	memcpy(f + n, pk, F_TAG);
	g_self = HOST;
	answered = 0;
	on_frame(f, n + F_TAG, &from);
	return answered ? answered : keyAnswer;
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
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)HOST);
	g_self = g_real = HOST;
	g_fd = 1;
	g_state = 3;

	room(0);
	for (int i = 0; i < 5; i++) hello(1, i, ID);
	check("approval off: no key frame back for five wrong codes", !got_pub(1));
	check("... then the right one: let in", hello(1, RIGHT, ID) == T_MEMBERS);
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
