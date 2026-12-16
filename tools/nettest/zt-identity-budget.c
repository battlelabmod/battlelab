/* The identity check's budget: fake identities flooded from other nodes (a room member, or alias frames naming a friend
 * of ours) must not use up the checks a friend coming online needs, and one sender gets only its share. The real zt.c,
 * its clock faked and the identity check itself replaced by a counter; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "ZeroTierSockets.h"

static DWORD tick = 100000000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "zt.c"

static int checks;   /* identity checks run */
/* A real identity here is "<node in hex>:fake"; anything else naming the node fails the check (and costs one). */
int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32])
{
	checks++;
	if (_strtoui64(pub, NULL, 16) != node || !strstr(pub, ":fake")) return -1;
	memset(key, (int)(node & 0xff), 32);
	return 0;
}
int ztid_room_key(const char* pub, uint64_t node, uint8_t key[32]) { return ztid_friend_key(pub, node, key); }

static int failed;
static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}
static void pubof(char* out, uint64_t node, int garbage) { sprintf(out, garbage ? "%010llx:0:junk%d" : "%010llx:fake", (unsigned long long)node, garbage); }

enum { FRIEND = 0x2222, FRIEND2 = 0x3333, FRIEND3 = 0x4444 };

int main(void)
{
	char pub[PUB_MAX];
	uint8_t key[32];
	int g = 1;
	InitializeCriticalSection(&g_mlock);
	g_friends[0] = FRIEND; g_friends[1] = FRIEND2; g_friends[2] = FRIEND3; g_nfriends = 3;

	/* Six senders each send fake identities claiming our friends (alias frames), at the start of a window */
	tick += 10000;
	for (int s = 0; s < 6; s++) for (int r = 0; r < 3; r++) { pubof(pub, FRIEND2, g++); fkey_learn(0x9000 + s, FRIEND2, pub, key); }
	int const floodChecks = checks;
	pubof(pub, FRIEND, 0);
	check("flood of fake identities from six senders: a friend coming online in the same window gets its key", fkey_learn(FRIEND, FRIEND, pub, key) == 0);
	check("... the flood used at most the shared six checks", floodChecks <= VALIDATE_MAX);

	tick += 3000;
	checks = 0;
	for (int r = 0; r < 10; r++) { pubof(pub, FRIEND3, g++); fkey_learn(0x9100, FRIEND3, pub, key); }
	check("one sender sending ten fake identities in a window: only its share is checked", checks == VALIDATE_PER_SOURCE);
	pubof(pub, FRIEND3, 0);
	check("... and the friend it named still gets its key from their own node", fkey_learn(FRIEND3, FRIEND3, pub, key) == 0);

	tick += 3000;
	checks = 0;
	sprintf(pub, "%010llx:fake", 0x5555ULL);
	check("an identity naming another node than the one it claims: refused", fkey_learn(0x9200, FRIEND2, pub, key) != 0);
	check("... without a check", checks == 0);

	tick += 3000;
	for (int s = 0; s < 8; s++) for (int r = 0; r < 2; r++) { pubof(pub, FRIEND2, g++); fkey_learn(0x9300 + s, FRIEND2, pub, key); }
	pubof(pub, FRIEND2, 0);
	check("a friend's identity from our stored list (friends.public) is checked during a flood", fkey_learn(0, FRIEND2, pub, key) == 0);

	tick += 3000;
	checks = 0;
	pubof(pub, FRIEND, 0);
	check("a friend's cached key costs no check", fkey_learn(FRIEND, FRIEND, pub, key) == 0 && checks == 0);

	tick += 3000;
	checks = 0;
	pubof(pub, 0x7777, 0);
	check("a stranger's own real identity is still checked", fkey_learn(0x7777, 0x7777, pub, key) == 0 && checks == 1);

	printf(failed ? "FAIL zt-identity-budget (%d)\n" : "PASS zt-identity-budget\n", failed);
	return failed != 0;
}
