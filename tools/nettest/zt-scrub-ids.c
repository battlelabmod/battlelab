/* The crash clean-up: no node ID we know, and no public identity (an ID is a hash of one), is left in writable memory,
 * in any of the ways it is written; the same ID becomes the same random one everywhere. The real zt.c with made-up
 * tables, a "ZeroTier" heap block and this thread's stack; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "ZeroTierSockets.h"
#include "zt.c"

void ztid_scrub(void) {}
int ztid_scrub_copies(void) { return 0; }

static int failed;
static void check(const char* what, int ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); failed += !ok; }

/* The IDs are kept mixed, so the list itself isn't found. */
enum { N = 22, MIX = 0x5A5A5A5A };
static uint32_t lo[N], hi[N];
static const char* const names[N] = { "our own", "our real one", "the host", "a member", "a friend", "a friend heard from",
	"a friend's room", "a friend's stored identity", "a friend key's", "a room key's", "a session key's", "at the door",
	"was in the room", "a path's", "accepted", "accepted (real)", "refused", "said goodbye", "old version", "a peer",
	"turned us away", "the hub's list" };
static uint64_t id_of(int i) { return ((uint64_t)(hi[i] ^ MIX) << 32) | (lo[i] ^ MIX); }

/* How often an ID stands in this program's writable memory, in any form (its own copies here on the stack left out). */
static __declspec(noinline) int count(int which, uint8_t (*form)[20], int* len)
{
	int hits = 0;
	for (int f = 0; f < 8; f++) len[f] = sw_form(f, id_of(which), form[f]);
	MEMORY_BASIC_INFORMATION mi;
	for (uint8_t* at = 0; VirtualQuery(at, &mi, sizeof mi) == sizeof mi; at = (uint8_t*)mi.BaseAddress + mi.RegionSize) {
		if (mi.State != MEM_COMMIT || mi.Type == MEM_MAPPED || !(mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) || (mi.Protect & PAGE_GUARD)) continue;
		uint8_t* p = mi.BaseAddress;
		for (size_t i = 0; i + 20 < mi.RegionSize; i++)
			for (int f = 0; f < 8; f++)
				if (p[i] == form[f][0] && !memcmp(p + i, form[f], len[f]) && !(p + i >= form[0] && p + i < form[8])) hits++;
	}
	memset(form, 0, 8 * 20);
	return hits;
}

static void pub_text(char* out, uint64_t id, int seed)
{
	int n = sprintf(out, "%010llx:0:", (unsigned long long)id);
	for (int i = 0; i < 128; i++) out[n + i] = "0123456789abcdef"[(seed * 7 + i * 5 + i / 3 * seed) & 15];
	out[n + 128] = 0;
}

int main(void)
{
	static uint8_t form[9][20];
	int len[8];
	setvbuf(stdout, NULL, _IONBF, 0);
	InitializeCriticalSection(&g_mlock);
	for (int i = 0; i < N; i++) { lo[i] = (0x31C7A5B3u * (i + 3)) ^ MIX; hi[i] = (0x21 + 9 * i) ^ MIX; }
	int k = 0;
	g_self = id_of(k++); g_real = id_of(k++); g_anchor = id_of(k++);
	g_members[0].node = id_of(k++); g_nmembers = 1;
	g_friends[0] = id_of(k++); g_nfriends = 1;
	g_pres[0].node = id_of(k++); g_pres[0].alias = id_of(k++);
	g_fpubs[0].node = id_of(k); pub_text(g_fpubs[0].pub, id_of(k++), 1);
	g_fkeys[0].node = id_of(k); pub_text(g_fkeys[0].pub, id_of(k++), 2);
	g_rkeys[0].node = id_of(k); pub_text(g_rkeys[0].pub, id_of(k++), 3);
	g_skeys[0].node = id_of(k++); g_door[0].node = id_of(k++); g_wasIn[0] = id_of(k++); g_paths[0].node = id_of(k++);
	g_accAsked[0] = id_of(k++); g_accReal[0] = id_of(k++); g_refused[0].node = id_of(k++); g_byeQuiet[0].node = id_of(k++);
	g_oldReply[0].node = id_of(k++); g_peers[0] = id_of(k++); g_deniedHost = id_of(k++);
	char hub[2 * 10 + 1];
	sprintf(hub, "%010llx", (unsigned long long)id_of(k++));
	pub_text(g_mypub, id_of(1), 4);

	/* what ZeroTier and the hub hold: every form of every ID, and the keys as numbers */
	uint8_t* const heap = malloc(N * 8 * 24 + 256);
	memset(heap, 0xEE, N * 8 * 24 + 256);
	for (int i = 0; i < N; i++) for (int f = 0; f < 8; f++) sw_form(f, id_of(i), heap + (i * 8 + f) * 24);
	uint8_t* const key = heap + N * 8 * 24;
	char hex[3] = { 0 };
	for (int i = 0; i < 64; i++) { memcpy(hex, g_fpubs[0].pub + 13 + 2 * i, 2); key[i] = (uint8_t)strtoul(hex, NULL, 16); }
	uint8_t keyMixed[64];
	for (int i = 0; i < 64; i++) keyMixed[i] = key[i] ^ 0x5A;
	uint64_t zeros[8] = { 0 };

	int before = 0;
	for (int i = 0; i < N; i++) before += count(i, form, len) >= 8;
	check("before: every ID is found (the search works)", before == N);

	int const hits = zt_scrub(hub);
	printf("     (%d places replaced)\n", hits);
	for (int i = 0; i < N; i++) {
		int const left = count(i, form, len);
		char what[96];
		sprintf(what, "after: nothing left of %s ID", names[i]);
		check(what, left == 0);
	}
	int same = 1;
	for (int i = 0; i < N; i++) {
		uint64_t now = 0;
		for (int b = 0; b < 5; b++) now |= (uint64_t)heap[i * 8 * 24 + b] << (8 * b);
		for (int f = 0; f < 8; f++) {
			uint8_t want[20];
			int const n = sw_form(f, now, want);
			same &= !memcmp(want, heap + (i * 8 + f) * 24, n) && heap[(i * 8 + f) * 24 + n] == 0xEE;
		}
	}
	check("one ID became one other ID in all its forms, nothing next to it touched", same);
	int kept = 0;
	for (int i = 0; i + 4 <= 64; i++) { int eq = 1; for (int j = 0; j < 4; j++) eq &= key[i + j] == (keyMixed[i + j] ^ 0x5A); kept += eq; }
	check("no four bytes in a row of a public key are left", kept == 0);
	int z = 1;
	for (int i = 0; i < 8; i++) z &= zeros[i] == 0;
	check("zeros stay zeros (empty table rows are no IDs)", z);
	check("a second call replaces nothing", zt_scrub(hub) == 0);
	printf("%s zt-scrub-ids\n", failed ? "FAIL" : "PASS");
	return failed != 0;
}
