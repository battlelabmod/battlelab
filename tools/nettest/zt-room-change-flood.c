/* What a player with a modified game can do to a room's host from outside it: get a frame of the old room counted in the
 * next one, use up the identity checks joiners need, fill the log, have the member list sent around, guess the friend
 * token under many names. The real zt.c as a host; its clock, ZeroTier's sends and the identities faked, no sockets, no
 * game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include "ZeroTierSockets.h"

static DWORD tick = 100000000;
static void (*midFrame)(void);   /* run once, at the midAt-th clock reading from now: another thread's work in the middle of a frame */
static int midAt;
static DWORD WINAPI t_GetTickCount(void)
{
	if (midFrame && --midAt <= 0) { void (*const f)(void) = midFrame; midFrame = NULL; f(); }
	return tick;
}
static uint64_t toNode;
typedef struct { uint64_t to; int type, flags, len; uint8_t f[1600]; } sent_t;
static sent_t sent[64];
static int nsent;
static int t_6plane(uint64_t net, uint64_t node, struct zts_sockaddr_storage* a) { (void)net; memset(a, 0, sizeof *a); toNode = node; return 0; }
static ssize_t t_sendto(int fd, const void* f, size_t n, int fl, const struct zts_sockaddr* a, zts_socklen_t al)
{
	(void)fd; (void)fl; (void)a; (void)al;
	if (nsent < 64 && n <= 1600) {
		sent_t* s = &sent[nsent++];
		s->to = toNode;
		s->type = ((const uint8_t*)f)[4];
		s->flags = ((const uint8_t*)f)[5];
		s->len = (int)n;
		memcpy(s->f, f, n);
	}
	return (ssize_t)n;
}
#define GetTickCount t_GetTickCount
#define zts_addr_compute_6plane t_6plane
#define zts_bsd_sendto t_sendto
#include "zt.c"

enum { HOST = 0x1111, JOINER = 0x2222, MEMBER = 0x3333, ATTACKER = 0x4444, RIGHT = 12345 };
static int failed, delivered;
static char lastLog[256];
static int nlog;

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static void logf_(const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	_vsnprintf(lastLog, sizeof lastLog - 1, fmt, a);
	va_end(a);
	nlog++;
}

static void deliver(uint32_t src, uint16_t ss, uint16_t ds, const char* data, int len)
{
	(void)src; (void)ss; (void)ds; (void)data; (void)len;
	delivered++;
}

/* No ZeroTier identities here: a public identity is "<node in hex>:fake", and the pair's key a hash of both nodes. */
static void fake_pair(uint64_t a, uint64_t b, uint8_t key[32])
{
	uint64_t const lo = a < b ? a : b, hi = a < b ? b : a, in[2] = { lo, hi };
	sha256(in, sizeof in, key);
}
static int checks;
static void (*midCheck)(void);   /* run once, inside the identity check */
int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32])
{
	checks++;
	if (midCheck) { void (*const f)(void) = midCheck; midCheck = NULL; f(); }
	if (_strtoui64(pub, NULL, 16) != node || !strstr(pub, ":fake")) return -1;
	fake_pair(node, g_self, key);
	return 0;
}

/* The session key of two nodes as both of them make it (under the code's key in g_key). */
static void pair_key(uint64_t a, uint64_t b, uint8_t k[32])
{
	uint8_t pk[32], in[sizeof SKEY_LABEL - 1 + 32];
	fake_pair(a, b, pk);
	memcpy(in, SKEY_LABEL, sizeof SKEY_LABEL - 1);
	memcpy(in + sizeof SKEY_LABEL - 1, pk, 32);
	hmac_k(g_key, in, sizeof in, k);
}

/* A frame from `node` (also its address), signed with `key` (NULL = the code's key). */
static void from(uint64_t node, int type, int flags, const void* data, int len, const uint8_t* key)
{
	uint8_t f[F_MAX], mac[32];
	struct zts_sockaddr_in6 a;
	uint8_t* ip = (uint8_t*)&a.sin6_addr;
	memset(&a, 0, sizeof a);
	for (int i = 0; i < 5; i++) ip[5 + i] = (uint8_t)(node >> (32 - 8 * i));
	uint64_t const self = g_self;
	g_self = node;
	int const n = frame_head(f, type, flags, 5000, 5000, data, len);
	g_self = self;
	if (key) hmac_k(key, f, n, mac); else hmac(f, n, mac);
	memcpy(f + n, mac, F_TAG);
	on_frame(f, n + F_TAG, &a);
}

/* That node's T_SKEY carrying `pubOf`'s identity (its own, or another one), signed with the code's key. */
static void skey_from(uint64_t node, uint64_t pubOf, int want)
{
	uint8_t b[40];
	b[0] = (uint8_t)snprintf((char*)b + 1, sizeof b - 1, "%010llx:fake", (unsigned long long)pubOf);
	from(node, T_SKEY, want ? S_WANT : 0, b, 1 + b[0], NULL);
}

static int sent_to(uint64_t node, int type)   /* how many frames of that type went to that node since the last clear */
{
	int k = 0;
	for (int i = 0; i < nsent; i++) k += sent[i].to == node && sent[i].type == type;
	return k;
}

static int sent_any(uint64_t node)
{
	int k = 0;
	for (int i = 0; i < nsent; i++) k += sent[i].to == node;
	return k;
}

/* The last frame of that type to that node is signed with the key of that pair. */
static int signed_for(uint64_t node, int type, uint64_t self)
{
	uint8_t k[32], mac[32];
	pair_key(node, self, k);
	for (int i = nsent - 1; i >= 0; i--)
		if (sent[i].to == node && sent[i].type == type) {
			hmac_k(k, sent[i].f, sent[i].len - F_TAG, mac);
			return memcmp(mac, sent[i].f + sent[i].len - F_TAG, F_TAG) == 0;
		}
	return 0;
}


static void open_room(void)
{
	zt_session(1, "", 1);   /* a room with a new code */
	nsent = 0;
}

static int has_member(uint64_t node) { return find_node(node) != NULL; }

/* 1: a frame that began in the old room must not add its sender to the next one */
static void session_change(void)
{
	printf("the room's code changes while a frame is being handled:\n");
	open_room();
	uint8_t k[32];
	skey_from(JOINER, JOINER, 1);
	pair_key(JOINER, HOST, k);
	from(JOINER, T_HELLO, 0, g_ident, (int)strlen(g_ident), k);
	check("a joiner with the code is in the room", has_member(JOINER));
	int into = 0;
	for (int at = 1; at <= 12; at++) {   /* at each clock reading of the hello's way through */
		open_room();
		tick += 5000;
		skey_from(JOINER, JOINER, 1);
		pair_key(JOINER, HOST, k);
		midAt = at;
		midFrame = open_room;
		from(JOINER, T_HELLO, 0, g_ident, (int)strlen(g_ident), k);
		if (!midFrame) into += has_member(JOINER);   /* (the hello took that many readings) */
		midFrame = NULL;
	}
	check("New code in the middle of its hello: it is in no case in the new room", !into);
	open_room();
	tick += 5000;
	memset(g_fkeys, 0, sizeof g_fkeys);
	midCheck = open_room;
	skey_from(JOINER, JOINER, 1);
	check("New code while its key is checked: no key for the new room", !skey_have(JOINER));
	check("... and no frame signed with the new code goes to it", !sent_to(JOINER, T_SKEY));
	open_room();
	g_members[g_nmembers++].node = ATTACKER;   /* whatever put it there */
	g_active = 0;
	zt_session(1, "", 1);
	check("a new session starts with nobody in it", !has_member(ATTACKER) && g_nmembers == 0);
}

static void peer_listed(uint64_t node, int role)
{
	zts_peer_info_t p;
	zts_event_msg_t m;
	memset(&p, 0, sizeof p);
	memset(&m, 0, sizeof m);
	p.peer_id = node;
	p.role = role;
	m.event_code = ZTS_EVENT_PEER_RELAY;
	m.peer = &p;
	on_event(&m);
}

/* 2: someone with the code uses up the identity checks under made-up names */
static void key_flood(int names, int base)
{
	for (int i = 0; i < names; i++) skey_from(base + i, base + i, 1);
}

static void identity_budget(void)
{
	printf("identity checks used up under made-up names:\n");
	open_room();
	memset(g_fkeys, 0, sizeof g_fkeys);
	tick += 10000;
	peer_listed(JOINER, ZTS_PEER_ROLE_LEAF);
	checks = 0;
	key_flood(40, 0x700000);
	check("forty made-up senders in a window: only the shared checks are spent", checks == VALIDATE_MAX);
	skey_from(JOINER, JOINER, 1);
	check("... and a joiner ZeroTier has listed gets its key in the same window", skey_have(JOINER));
	tick += 3000;
	for (int i = 0; i < 4; i++) peer_listed(0x800000 + i, ZTS_PEER_ROLE_PLANET);
	checks = 0;
	key_flood(40, 0x710000);
	key_flood(4, 0x800000);
	check("ZeroTier's root servers' names get no checks of their own", checks == VALIDATE_MAX);
	tick += 3000;
	for (int i = 0; i < 40; i++) peer_listed(0x900000 + i, ZTS_PEER_ROLE_LEAF);
	checks = 0;
	key_flood(40, 0x900000);
	key_flood(40, 0x720000);
	check("the work stays limited whoever asks", checks <= 18);
}

/* 3: log lines without end */
static void log_flood(void)
{
	printf("log lines other players' packets cause:\n");
	open_room();
	tick += 3600000;
	nlog = 0;
	for (int i = 0; i < 2000; i++) { tick += 10; from(0xA00000 + i, T_DATA, 0, "x", 1, NULL); }
	printf("     (2000 strangers in 20 s: %d lines)\n", nlog);
	check("2000 senders in 20 s: a few dozen lines", nlog > 0 && nlog <= 40);
	uint8_t k[32];
	nlog = 0;
	skey_from(JOINER, JOINER, 1);
	pair_key(JOINER, HOST, k);
	from(JOINER, T_HELLO, 0, g_ident, (int)strlen(g_ident), k);
	check("... and a joiner coming in during it is still logged", has_member(JOINER) && strstr(lastLog, "joined"));
	tick += 3600000;
	nlog = 0;
	from(0xB00000, T_DATA, 0, "x", 1, NULL);
	check("the next line afterwards says how many were left out", nlog == 2);
}

/* 5: a goodbye from someone who isn't in the room */
static void stranger_bye(void)
{
	printf("a goodbye from outside the room:\n");
	open_room();
	tick += 10000;
	uint8_t jk[32], ak[32];
	skey_from(JOINER, JOINER, 1);
	pair_key(JOINER, HOST, jk);
	from(JOINER, T_HELLO, 0, g_ident, (int)strlen(g_ident), jk);
	skey_from(ATTACKER, ATTACKER, 1);
	pair_key(ATTACKER, HOST, ak);
	nsent = 0;
	for (int i = 0; i < 20; i++) from(ATTACKER, T_BYE, 0, NULL, 0, ak);
	check("twenty of them: the room gets no member list", skey_have(ATTACKER) && !sent_to(JOINER, T_MEMBERS));
	tick += 3000;
	skey_from(MEMBER, MEMBER, 1);
	uint8_t mk[32];
	pair_key(MEMBER, HOST, mk);
	from(MEMBER, T_HELLO, 0, g_ident, (int)strlen(g_ident), mk);
	nsent = 0;
	from(MEMBER, T_BYE, 0, NULL, 0, mk);
	check("a member's goodbye still tells the others", !has_member(MEMBER) && sent_to(JOINER, T_MEMBERS) == 1);
}

/* 6: guessing the friend token under many names */
static void token_guesses(void)
{
	printf("friend token guesses:\n");
	tick += 3600000;
	memcpy(g_ftoken, "ABCDE", 6);
	for (int i = 0; i < 20; i++) token_gate(0xC00000 + i, (const uint8_t*)"00000", "friend request");
	check("a right token from a new node passes after a few wrong ones", token_gate(0xC10000, (const uint8_t*)"ABCDE", "friend request"));
	for (int i = 0; i < 200; i++) token_gate(0xC20000 + i, (const uint8_t*)"00000", "friend request");
	check("two hundred wrong ones under new names: even the right one isn't compared now", !token_gate(0xC30000, (const uint8_t*)"ABCDE", "friend request"));
	tick += 61000;
	check("... a minute later a real friend request passes", token_gate(0xC30000, (const uint8_t*)"ABCDE", "friend request"));
}

int main(void)
{
	char dir[MAX_PATH];
	GetTempPathA(sizeof dir - 16, dir);
	strcat(dir, "zt-flood");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	g_cfg.log = logf_;
	g_cfg.deliver = deliver;
	g_cfg.host = 1;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, "v=1.0\nname=Tester\n");
	g_fd = 1;
	g_self = g_real = HOST;
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)HOST);
	g_online = 1;
	g_state = 3;
	session_change();
	identity_budget();
	log_flood();
	stranger_bye();
	token_guesses();
	tree_delete(dir);
	printf(failed ? "FAIL zt-room-change-flood (%d)\n" : "PASS zt-room-change-flood\n", failed);
	return failed != 0;
}
