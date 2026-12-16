/* A player on an older Battle Lab (0.2.x: every session frame tagged with the code's key alone, no session keys) must be
 * told to update, not left with "Couldn't find your friend's game". The real zt.c as a host, then as a joiner; its
 * clock and ZeroTier's sends faked, no identities (a fake pair key stands in for ztid.cpp's), no sockets, no game.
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

enum { HOST = 0x1111, JOINER = 0x2222, OLDIE = 0x3333, ATTACKER = 0x4444, FRIEND = 0x5555, GUESSER = 0x6666, RIGHT = 12345 };
static const char ID[] = "v=1.0\nname=Tester\n", OLD[] = "v=0.2.1\nname=Oldie\n";
static int failed, delivered, nturned, nrefused;
static char lastLog[256], lastTurned[256], lastRefused[256];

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

static void on_notice(int kind, const char* text)
{
	if (kind == ZT_NOTICE_TURNED_AWAY) { nturned++; snprintf(lastTurned, sizeof lastTurned, "%s", text); }
	if (kind == ZT_NOTICE_REFUSED) { nrefused++; snprintf(lastRefused, sizeof lastRefused, "%s", text); }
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

static void pair_key(uint64_t a, uint64_t b, uint8_t k[32])
{
	uint8_t pk[32], in[sizeof SKEY_LABEL - 1 + 32];
	fake_pair(a, b, pk);
	memcpy(in, SKEY_LABEL, sizeof SKEY_LABEL - 1);
	memcpy(in + sizeof SKEY_LABEL - 1, pk, 32);
	hmac_k(g_key, in, sizeof in, k);
}

/* The code key of host HOST with that secret (a wrong code's, for a guesser). */
static void code_key(uint32_t secret, uint8_t k[32])
{
	char code[ZT_CODE_LEN + 1] = { 0 }, seed[64];
	make_code(HOST, secret, code);
	sha256(seed, snprintf(seed, sizeof seed, "Battle Lab invite v1:%s", code), k);
}

/* A frame from `node` (also its address), signed with `key` (NULL = the code's key: the 0.2.x format). */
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

static void hello_02(uint64_t node, const char* ident, const uint8_t* key) { from(node, T_HELLO, 0, ident, (int)strlen(ident), key); }

static void skey_from(uint64_t node, int want)
{
	uint8_t b[40];
	b[0] = (uint8_t)snprintf((char*)b + 1, sizeof b - 1, "%010llx:fake", (unsigned long long)node);
	from(node, T_SKEY, want ? S_WANT : 0, b, 1 + b[0], NULL);
}

static int sent_to(uint64_t node, int type)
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

/* The last frame of that type to that node reads as a 0.2.x game reads it: tagged with the code's key, our node as the
   sender, and `payload` as its payload. */
static int old_format(uint64_t node, int type, const char* payload)
{
	uint8_t mac[32];
	for (int i = nsent - 1; i >= 0; i--)
		if (sent[i].to == node && sent[i].type == type) {
			const sent_t* s = &sent[i];
			uint64_t snd = 0;
			for (int k = 0; k < 5; k++) snd = (snd << 8) | s->f[10 + k];
			hmac(s->f, s->len - F_TAG, mac);
			int const pl = s->len - F_HDR - F_TAG;
			return memcmp(mac, s->f + s->len - F_TAG, F_TAG) == 0 && snd == g_self && pl == (int)strlen(payload)
				&& memcmp(s->f + F_HDR, payload, pl) == 0;
		}
	return 0;
}

static int guesses_of(uint64_t node)
{
	for (int i = 0; i < GUESS_N; i++) if (g_guess[i].node == node) return g_guess[i].count;
	return 0;
}

static void as_host(void)
{
	printf("a host:\n");
	g_cfg.host = 1;
	g_self = g_real = HOST;
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)HOST);
	g_secret = RIGHT;
	EnterCriticalSection(&g_mlock);
	apply_session();
	LeaveCriticalSection(&g_mlock);
	g_state = 3;
	g_active = 1;
	uint8_t joinerKey[32], wrong[32];
	pair_key(JOINER, HOST, joinerKey);
	code_key(RIGHT + 1, wrong);

	nsent = 0;
	hello_02(OLDIE, OLD, NULL);
	check("a 0.2.x hello (the code's key) is answered with a refusal a 0.2.x game reads, carrying our identity",
		sent_to(OLDIE, T_REFUSED) == 1 && sent_any(OLDIE) == 1 && old_format(OLDIE, T_REFUSED, ID));
	check("... it is not let in", zt_member_count() == 0);
	check("... and the host's chat gets the generic version line", nturned == 1
		&& strcmp(lastTurned, "A player couldn't join: they have a different Battle Lab version.") == 0);
	hello_02(OLDIE, OLD, NULL);
	check("its next hello at once gets no second answer", sent_to(OLDIE, T_REFUSED) == 1);
	tick += OLD_REPLY_MS;
	hello_02(OLDIE, OLD, NULL);
	check("... one after 2 s does (a lost answer is made good)", sent_to(OLDIE, T_REFUSED) == 2 && nturned == 1);

	nsent = 0;
	hello_02(ATTACKER, OLD, wrong);
	check("a 0.2.x hello with a wrong code gets nothing", !sent_any(ATTACKER));
	check("... and counts as a wrong code", guesses_of(ATTACKER) == 1);
	hello_02(JOINER, ID, NULL);
	check("an old-format hello of our own version gets nothing", !sent_any(JOINER) && zt_member_count() == 0);
	delivered = 0;
	from(OLDIE, T_DATA, 0, "x", 1, NULL);
	from(OLDIE, T_PING, 0, "abcd", 4, NULL);
	from(OLDIE, T_BYE, 0, NULL, 0, NULL);
	check("other old-format frames are taken for nothing (no data, no answer)", !delivered && !sent_any(OLDIE));

	nsent = 0;
	skey_from(JOINER, 1);
	from(JOINER, T_HELLO, 0, ID, (int)strlen(ID), joinerKey);
	check("the current join is unchanged: key frame answered, signed hello lets it in", sent_to(JOINER, T_SKEY) == 1
		&& sent_to(JOINER, T_MEMBERS) == 1 && zt_member_count() == 1);

	nsent = 0;
	for (int i = 0; i < GUESS_LIMIT; i++) {
		uint8_t k[32];
		code_key(RIGHT + 100 + i, k);
		hello_02(GUESSER, OLD, k);
	}
	tick += OLD_REPLY_MS;
	hello_02(GUESSER, OLD, NULL);
	check("a stranger ignored for its wrong codes gets no refusal for the right one", !sent_any(GUESSER));

	for (int i = 0; i < GUESS_ALL_LIMIT; i++) {   /* wrong codes from many senders */
		uint8_t k[32];
		code_key(RIGHT + 1000 + i, k);
		hello_02(0x9000 + i % 100, OLD, k);
	}
	nsent = 0;
	tick += OLD_REPLY_MS;
	hello_02(OLDIE, OLD, NULL);
	check("codes guessed from many senders: a stranger's right old-format hello gets no answer", !sent_any(OLDIE));
	g_friends[0] = FRIEND;
	g_nfriends = 1;
	hello_02(FRIEND, OLD, NULL);
	check("... a friend's still does", sent_to(FRIEND, T_REFUSED) == 1 && old_format(FRIEND, T_REFUSED, ID));
	tick += 120000;   /* (past the pause between a stranger's chat lines) */
	nturned = 0;
	hello_02(FRIEND, "v=0.2.1\nname=Come to my site\n", NULL);
	check("a hello naming a friend's node puts none of its words in the chat", nturned == 1
		&& strcmp(lastTurned, "A player couldn't join: they have a different Battle Lab version.") == 0);
	g_nfriends = 0;
}

static void as_joiner(void)
{
	uint8_t wrongKey[32];
	printf("a joiner:\n");
	memset(g_fkeys, 0, sizeof g_fkeys);   /* the fake identities above were made for the host */
	memset(g_cfg.code, 0, sizeof g_cfg.code);
	g_cfg.host = 0;
	zt_make_code(HOST, "TEST", g_cfg.code);
	g_self = g_real = JOINER;
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)JOINER);
	g_nmembers = 0;
	EnterCriticalSection(&g_mlock);
	apply_session();
	LeaveCriticalSection(&g_mlock);
	g_state = 2;
	g_active = 1;
	g_anchorSeen = tick;
	g_lastHello = 0;
	code_key(RIGHT + 1, wrongKey);   /* (some other code: not this session's) */

	nsent = 0;
	timers();
	check("calling: the key frame asks for the host's, no hello in either format yet", sent_to(HOST, T_SKEY) == 1
		&& !sent_to(HOST, T_HELLO));
	nrefused = 0;
	from(HOST, T_REFUSED, 0, OLD, (int)strlen(OLD), NULL);
	check("an old-format refusal before we called in the old format is ignored", g_state == 2 && !nrefused);

	nsent = 0;
	tick += OLD_HELLO_AFTER_MS;
	timers();
	check("no key from the host after 3 s: our hello goes in the old format too, to the host only",
		sent_to(HOST, T_HELLO) == 1 && old_format(HOST, T_HELLO, ID) && nsent == sent_to(HOST, T_HELLO) + sent_to(HOST, T_SKEY));
	from(ATTACKER, T_REFUSED, 0, OLD, (int)strlen(OLD), NULL);
	from(HOST, T_REFUSED, 0, OLD, (int)strlen(OLD), wrongKey);
	from(HOST, T_REFUSED, 0, ID, (int)strlen(ID), NULL);
	check("an old-format refusal from another node, with another code, or of our own version is ignored",
		g_state == 2 && !nrefused);
	from(HOST, T_REFUSED, 0, OLD, (int)strlen(OLD), NULL);
	check("the older host's refusal isn't believed at once (anyone with the code can send one in its name)", g_state == 2 && !nrefused);
	for (int i = 0; i < 12 && g_state == 2; i++) { tick += 1000; timers(); }
	check("... still no key from the host after the wait: it shows the version message", g_state == 4 && nrefused == 1
		&& strcmp(lastRefused, "You can't join: the host has Battle Lab 0.2.1, you have 1.0. You both need the same version.") == 0);

	/* Calling again, and this time the host answers in the current format, after someone's refusal in its name */
	g_state = 2;
	nrefused = 0;
	g_lastHello = 0;
	g_keylessSince = g_oldHelloAt = 0;
	timers();
	tick += OLD_HELLO_AFTER_MS;
	timers();
	from(HOST, T_REFUSED, 0, OLD, (int)strlen(OLD), NULL);
	check("a refusal in the host's name while its key is still on the way: no message, still calling", g_state == 2 && !nrefused);
	skey_from(HOST, 0);
	nsent = 0;
	timers();
	check("the host's key frame: the hello goes signed, and no more old-format hello", skey_have(HOST)
		&& sent_to(HOST, T_HELLO) == 1 && !old_format(HOST, T_HELLO, ID));
	from(HOST, T_REFUSED, 0, OLD, (int)strlen(OLD), NULL);
	check("... and an old-format refusal in the host's name is ignored then", g_state == 2 && !nrefused);
	for (int i = 0; i < 15; i++) { tick += 1000; timers(); }
	check("... nor does the one sent before the key come up later", g_state == 2 && !nrefused);
}

int main(void)
{
	char dir[MAX_PATH];
	GetTempPathA(sizeof dir - 16, dir);
	strcat(dir, "zt-oldver");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	g_cfg.log = logf_;
	g_cfg.deliver = deliver;
	g_cfg.notice = on_notice;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, ID);
	g_fd = 1;
	as_host();
	as_joiner();
	tree_delete(dir);
	printf(failed ? "FAIL zt-old-version (%d)\n" : "PASS zt-old-version\n", failed);
	return failed != 0;
}
