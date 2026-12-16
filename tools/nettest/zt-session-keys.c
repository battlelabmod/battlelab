/* Session frames are signed with a key per pair of nodes, so someone with the Room Code can't speak for another node
 * (a modified client can send from any node's address). The real zt.c as a joiner, then as a host; its clock and
 * ZeroTier's sends faked, no identities (a fake pair key stands in for ztid.cpp's), no sockets, no game.
 * scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include "ZeroTierSockets.h"

static DWORD tick = 100000000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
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
int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32])
{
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

static void member_list(const uint64_t* nodes, int n, const uint8_t* key)
{
	uint8_t pl[1 + 5 * MAX_MEMBERS];
	pl[0] = (uint8_t)n;
	for (int i = 0; i < n; i++)
		for (int k = 0; k < 5; k++) pl[1 + 5 * i + k] = (uint8_t)(nodes[i] >> (32 - 8 * k));
	from(HOST, T_MEMBERS, 0, pl, 1 + 5 * n, key);
}

static void as_joiner(void)
{
	uint8_t hostKey[32], attackerKey[32];
	printf("a joiner:\n");
	g_cfg.host = 0;
	zt_make_code(HOST, "TEST", g_cfg.code);
	g_self = g_real = JOINER;
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)JOINER);
	EnterCriticalSection(&g_mlock);
	apply_session();
	LeaveCriticalSection(&g_mlock);
	g_state = 2;
	g_active = 1;
	g_anchorSeen = tick;
	pair_key(HOST, JOINER, hostKey);
	pair_key(ATTACKER, JOINER, attackerKey);

	nsent = 0;
	timers();
	check("without the host's key it asks for it, and sends no hello", sent_to(HOST, T_SKEY) == 1 && sent[0].flags == S_WANT
		&& !sent_to(HOST, T_HELLO));
	skey_from(HOST, ATTACKER, 0);
	check("a key frame in the host's name with another identity makes no key", !skey_have(HOST));
	nsent = 0;
	skey_from(HOST, HOST, 0);
	check("the host's own key frame makes the key", skey_have(HOST));
	timers();
	check("... and the hello goes out at once, signed with it", sent_to(HOST, T_HELLO) == 1 && signed_for(HOST, T_HELLO, JOINER));

	uint64_t const list[1] = { MEMBER };
	nsent = 0;
	member_list(list, 1, NULL);
	check("a member list signed with the code's key is dropped", g_state == 2 && !zt_member_count()
		&& strstr(lastLog, "bad pair signature"));
	member_list(list, 1, hostKey);
	check("the host's member list is taken", g_state == 3 && zt_member_count() == 2);
	check("... and the member it names is asked for its key", sent_to(MEMBER, T_SKEY) == 1 && sent[nsent - 1].flags == S_WANT);

	lastLog[0] = 0;
	tick += 10000;   /* the drop line comes once per sender in 10 s */
	from(HOST, T_BYE, B_NEWCODE, NULL, 0, NULL);
	check("a goodbye in the host's name signed with the code's key is dropped", g_state == 3 && zt_member_count() == 2
		&& strstr(lastLog, "bad pair signature"));
	from(HOST, T_BYE, B_NEWCODE, NULL, 0, attackerKey);
	check("... and one signed with the sender's own pair key", g_state == 3 && zt_member_count() == 2);
	member_list(NULL, 0, attackerKey);
	check("a member list in the host's name with the sender's own pair key is dropped", zt_member_count() == 2);
	delivered = 0;
	from(HOST, T_DATA, 0, "x", 1, NULL);
	from(HOST, T_DATA, 0, "x", 1, attackerKey);
	check("data in the host's name not signed with the host's key never reaches the game", delivered == 0);
	from(HOST, T_DATA, 0, "x", 1, hostKey);
	check("the host's own data does", delivered == 1);

	nsent = 0;
	skey_from(ATTACKER, ATTACKER, 1);
	from(ATTACKER, T_PING, 0, "abcd", 4, NULL);
	from(ATTACKER, T_DATA, 0, "x", 1, NULL);
	check("a node outside the room gets nothing back (no frame signed with the code's key)", !sent_any(ATTACKER)
		&& !skey_have(ATTACKER));

	nsent = 0;
	DWORD const t = (DWORD)tick;
	from(MEMBER, T_PING, 0, &t, 4, NULL);
	check("a member's frame before its key: dropped, and the member is asked", !sent_to(MEMBER, T_PONG));
	skey_from(MEMBER, MEMBER, 0);
	uint8_t memberKey[32];
	pair_key(MEMBER, JOINER, memberKey);
	from(MEMBER, T_PING, 0, &t, 4, memberKey);
	check("... once it is known, its ping is answered, signed for it", sent_to(MEMBER, T_PONG) == 1 && signed_for(MEMBER, T_PONG, JOINER));

	from(HOST, T_BYE, 0, NULL, 0, hostKey);
	check("the host's real goodbye ends the session", g_state == 2 && zt_member_count() == 0);
}

static void as_host(void)
{
	printf("a host:\n");
	memset(g_fkeys, 0, sizeof g_fkeys);   /* the fake identities above were made for the joiner */
	memset(g_cfg.code, 0, sizeof g_cfg.code);
	g_cfg.host = 1;
	g_self = g_real = HOST;
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)HOST);
	g_secret = RIGHT;
	EnterCriticalSection(&g_mlock);
	apply_session();
	LeaveCriticalSection(&g_mlock);
	g_state = 3;
	g_active = 1;
	uint8_t joinerKey[32], attackerKey[32];
	pair_key(JOINER, HOST, joinerKey);
	pair_key(ATTACKER, HOST, attackerKey);
	tick += 60000;

	nsent = 0;
	from(JOINER, T_HELLO, 0, g_ident, (int)strlen(g_ident), NULL);
	check("an old-format hello (the code's key) gets no answer at all", !sent_any(JOINER));
	skey_from(JOINER, JOINER, 1);
	check("a joiner's key frame is answered with ours", sent_to(JOINER, T_SKEY) == 1 && sent[0].flags == 0);
	from(JOINER, T_HELLO, 0, g_ident, (int)strlen(g_ident), joinerKey);
	check("... its signed hello lets it in, and the member list is signed for it", zt_member_count() == 1
		&& signed_for(JOINER, T_MEMBERS, HOST));

	lastLog[0] = 0;
	from(JOINER, T_BYE, 0, NULL, 0, NULL);
	from(JOINER, T_BYE, 0, NULL, 0, attackerKey);
	check("a goodbye in the joiner's name not signed with its key leaves it in the room", zt_member_count() == 1
		&& strstr(lastLog, "bad pair signature"));

	nsent = 0;
	tick += 5000;
	uint8_t b[40], wrong[32];
	char code[ZT_CODE_LEN + 1], seed[64];
	b[0] = (uint8_t)snprintf((char*)b + 1, sizeof b - 1, "%010llx:fake", (unsigned long long)ATTACKER);
	make_code(HOST, RIGHT + 1, code);   /* a wrong code: the key frame is signed with its key */
	sha256(seed, snprintf(seed, sizeof seed, "Battle Lab invite v1:%s", code), wrong);
	from(ATTACKER, T_SKEY, S_WANT, b, 1 + b[0], wrong);
	check("a key frame with a wrong code gets no answer", !sent_any(ATTACKER));
	from(ATTACKER, T_PING, 0, "abcd", 4, NULL);
	check("nor does a stranger's frame before any key", !sent_any(ATTACKER));

	nsent = 0;
	zt_set_active(0);
	check("closing the room says goodbye signed for each member", sent_to(JOINER, T_BYE) == 1 && signed_for(JOINER, T_BYE, HOST));
	check("... and forgets the session keys", !skey_have(JOINER));
	zt_set_active(1);

	nsent = 0;
	g_rejoinVaddr[0] = vaddr_of(JOINER);
	g_nrejoin = 1;
	tick += 5000;
	DWORD const t = (DWORD)tick;
	from(JOINER, T_PING, 0, &t, 4, joinerKey);
	check("taking a match back: a player of it calling with its old key is asked for its identity", sent_to(JOINER, T_SKEY) == 1
		&& sent[0].flags == S_WANT);
	g_nrejoin = 0;
}

int main(void)
{
	char dir[MAX_PATH];
	GetTempPathA(sizeof dir - 16, dir);
	strcat(dir, "zt-skeys");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	g_cfg.log = logf_;
	g_cfg.deliver = deliver;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, "v=1.0\nname=Tester\n");
	g_fd = 1;
	as_joiner();
	as_host();
	tree_delete(dir);
	printf(failed ? "FAIL zt-session-keys (%d)\n" : "PASS zt-session-keys\n", failed);
	return failed != 0;
}
