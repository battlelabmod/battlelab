/* "X couldn't join" lines in the host's chat: a stranger with the Room Code, rotating sender IDs, must not be able to
 * put their own words there (name, version) nor keep a line coming every 5 s .
 * The real zt.c as a host, its clock and ZeroTier's sends faked; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include "ZeroTierSockets.h"

static DWORD tick = 100000000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
static uint64_t toNode;
static uint64_t gotPub[256];
static int ngotPub;
static int t_6plane(uint64_t net, uint64_t node, struct zts_sockaddr_storage* a) { (void)net; memset(a, 0, sizeof *a); toNode = node; return 0; }
static ssize_t t_sendto(int fd, const void* f, size_t n, int fl, const struct zts_sockaddr* a, zts_socklen_t al)
{
	(void)fd; (void)fl; (void)a; (void)al;
	if (((const uint8_t*)f)[4] == 11 && ngotPub < 256) gotPub[ngotPub++] = toNode;   /* 11: T_SKEY */
	return (ssize_t)n;
}
#define GetTickCount t_GetTickCount
#define zts_addr_compute_6plane t_6plane
#define zts_bsd_sendto t_sendto
#include "zt.c"

enum { HOST = 0x1111, RIGHT = 12345 };
static int failed;
static int nlines;
static char lastLine[256];
static void on_notice(int kind, const char* text)
{
	if (kind != ZT_NOTICE_TURNED_AWAY) return;
	nlines++;
	snprintf(lastLine, sizeof lastLine, "%s", text);
}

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

/* As zt-guess.c: the node's session key frame under the right code, then its hello with that identity. */
static void hello(uint64_t node, const char* ident)
{
	uint8_t f[F_MAX], mine[32], code_key[32], pk[32], k[32], in[sizeof SKEY_LABEL - 1 + 32], b[40];
	char code[ZT_CODE_LEN + 1] = { 0 }, seed[64];
	struct zts_sockaddr_in6 from;
	uint8_t* ip = (uint8_t*)&from.sin6_addr;
	memset(&from, 0, sizeof from);
	for (int i = 0; i < 5; i++) ip[5 + i] = (uint8_t)(node >> (32 - 8 * i));
	make_code(HOST, RIGHT, code);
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
	g_valCount = 0;
	on_frame(f, n + F_TAG, &from);
	if (!got_pub(node)) return;
	fake_pair(node, HOST, pk);
	memcpy(in, SKEY_LABEL, sizeof SKEY_LABEL - 1);
	memcpy(in + sizeof SKEY_LABEL - 1, pk, 32);
	hmac_k(code_key, in, sizeof in, k);
	g_self = node;
	n = frame_head(f, T_HELLO, 0, 0, 0, ident, (int)strlen(ident));
	hmac_k(k, f, n, pk);
	memcpy(f + n, pk, F_TAG);
	g_self = HOST;
	on_frame(f, n + F_TAG, &from);
}

static const char ID[] = "v=1.0\nname=Tester\n";
static const char SPAM[] = "v=go.away.now\nname=Rude words\n";
static const char FILES[] = "v=1.0\nname=Rude words\nrules=other\n";

int main(void)
{
	char dir[MAX_PATH];
	GetTempPathA(sizeof dir - 24, dir);
	strcat(dir, "zt-refused-notice");
	CreateDirectoryA(dir, NULL);
	g_cfg.storage = dir;
	g_cfg.notice = on_notice;
	InitializeCriticalSection(&g_mlock);
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	strcpy(g_ident, ID);
	g_mypubLen = sprintf(g_mypub, "%010llx:fake", (unsigned long long)HOST);
	g_self = g_real = HOST;
	g_fd = 1;
	g_state = 3;
	tick += 3600000;
	g_cfg.approval = 0;
	zt_session(1, "", 1);
	g_secret = RIGHT;
	apply_session();
	g_nmembers = g_nfriends = 0;
	g_active = 1;

	/* Ten minutes of strangers with another version, a new sender ID every 5 s */
	int start = nlines, sawWords = 0;
	for (int i = 0; i < 120; i++) {
		hello(0x5000 + i, SPAM);
		if (nlines > start && (strstr(lastLine, "Rude") || strstr(lastLine, "go.away"))) sawWords = 1;
		tick += 5000;
	}
	int const strangerLines = nlines - start;
	printf("     %d line(s) in 10 minutes; the last: %s\n", strangerLines, lastLine);
	check("strangers rotating IDs every 5 s: at most one line a minute (10 in 10 minutes)", strangerLines >= 1 && strangerLines <= 10);
	check("... none with the stranger's name or version", !sawWords);
	check("... the line is the generic version one", strcmp(lastLine, "A player couldn't join: they have a different Battle Lab version.") == 0);

	tick += 120000;
	start = nlines;
	hello(0x6000, FILES);
	check("a stranger with other gameplay files: one line", nlines - start == 1);
	check("... naming the files but not the stranger", strstr(lastLine, "A player couldn't join: their rules") == lastLine && !strstr(lastLine, "Rude"));

	/* A friend on another version: their name and version stay in the line, and the 5 s gap is theirs */
	tick += 120000;
	g_friends[0] = 0x7000; g_nfriends = 1;
	start = nlines;
	hello(0x7000, "v=0.9\nname=Pal\n");
	check("a friend on another version: their name and version are shown", nlines - start == 1 && strcmp(lastLine, "Pal couldn't join: they have Battle Lab 0.9.") == 0);
	tick += 6000;
	hello(0x5000, SPAM);
	check("... and a stranger 6 s later still gets a (generic) line", nlines - start == 2 && strstr(lastLine, "A player") == lastLine);

	tree_delete(dir);
	printf(failed ? "FAIL zt-refused-notice (%d)\n" : "PASS zt-refused-notice\n", failed);
	return failed != 0;
}
