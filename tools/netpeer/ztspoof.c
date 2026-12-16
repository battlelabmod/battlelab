/*
 * ztspoof: research tool ("can a modified client fake a friend over ZeroTier?").
 * Not part of the game or the test suite.
 *
 *   ztspoof listen <identity-dir> <zt-port> <seconds>
 *       An idle Battle Lab node (mod/engine/net/zt.c, exactly the game's receive code). Prints every presence it
 *       accepts with the node ID zt.c attributed it to: "heard <node> <name> | <status>".
 *   ztspoof send <identity-dir> <zt-port> <target-node> <victim-node> <seconds>
 *       The attacker: a plain libzt node that sends presence frames to <target-node>, three kinds, once a second:
 *         A "honest"     sender field = our own node, from our own 6plane address (control: the path works)
 *         B "headeronly" sender field = victim, from our own 6plane address (zt.c's sender == source check)
 *         C "spoofed"    sender field = victim, from the VICTIM's 6plane address: the victim's address is added to
 *                        our own lwIP interface (a modified client can do anything to its own stack), so lwIP
 *                        writes it as the IPv6 source; ZeroTier still sends the frame from our MAC.
 *       The presence key is public (sha256 of a fixed string, as in zt.c), so anyone can sign a presence frame.
 *   ztspoof session <identity-dir> <zt-port> <host-dir> <secret> <target-dir> <victim-dir> <seconds>
 *       An attacker who has the Room Code (made from <host-dir>'s identity.public, or <host-dir>\room's for an Open room,
 *       and <secret>, as ztbridge join-dir does) and knows two players of the room: the target and the victim (the host
 *       or another member; their identity folders give their node IDs, an Open room's host: its room folder). From the
 *       victim's 6plane address (as C above) it sends the target session frames in the victim's name, once a second:
 *         F "bye-code"      a goodbye ("new code" when the victim is the host), signed with the code's key
 *         G "bye-pair"      the same, signed with the attacker's own session key with the target (the best key it has)
 *         H "members-code"  a member list naming nobody (from the host it would drop every other member), code key
 *         I "members-pair"  the same, signed with the attacker's own session key with the target
 *       and, from its own address, its own session key frame (control: a host target answers it, which shows the code is
 *       right and the path works). The target must drop F to I: its log shows "zt: session frame from <addr> with a bad
 *       pair signature dropped" (once per 10 s) and its room stays as it was.
 *
 * Build (VS 2022 Build Tools, x86 prompt, from the repo root):
 *   cl /nologo /O2 /MT /W3 /utf-8 /DADD_EXPORTS=1 /Isrc\libzt\include /Imod\engine\net tools\netpeer\ztspoof.c
 *      mod\engine\net\zt.c tools\bin\net-qol\obj\ztid.obj tools\bin\ztproto-x86\libzt.lib ws2_32.lib mswsock.lib bcrypt.lib shlwapi.lib
 *      iphlpapi.lib shell32.lib advapi32.lib user32.lib /Fe:<out>\ztspoof.exe
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define zts_in6addr_any ztspoof_in6addr_any   /* the header defines it; zt.c has its own copy */
#include "ZeroTierSockets.h"
#include "zt.h"

#include <windows.h>
#include <bcrypt.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* lwIP internals inside libzt.lib (C linkage). ip6_addr_t has a zone byte (LWIP_IPV6_SCOPES: libzt has >1 netif). */
typedef struct { uint32_t addr[4]; uint8_t zone; } lw_ip6_t;
struct netif;
extern struct netif* netif_find(const char* name);
extern signed char netif_add_ip6_address(struct netif* n, const lw_ip6_t* ip, signed char* idx);
extern void netif_ip6_addr_set_state(struct netif* n, signed char idx, unsigned char state);
extern signed char tcpip_callback(void (*fn)(void*), void* ctx);

#define APP_PORT 7460
#define F_MAGIC 0x315A4C42u
#define T_MEMBERS 2
#define T_BYE 4
#define T_PRESENCE 8
#define T_SKEY 11
int ztid_load(const char* storage, uint64_t self);   /* mod/engine/net/ztid.cpp */
int ztid_public(char* out, int size);
int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32]);

static void logp(const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	vprintf(fmt, a);
	va_end(a);
	putchar('\n');
	fflush(stdout);
}

static void sha256(const void* d, ULONG n, uint8_t out[32])
{
	BCRYPT_ALG_HANDLE alg;
	BCRYPT_HASH_HANDLE h;
	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
	BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0);
	BCryptHashData(h, (PUCHAR)d, n, 0);
	BCryptFinishHash(h, out, 32, 0);
	BCryptDestroyHash(h);
	BCryptCloseAlgorithmProvider(alg, 0);
}

static void hmac(const uint8_t key[32], const void* d, ULONG n, uint8_t out[32])
{
	BCRYPT_ALG_HANDLE alg;
	BCRYPT_HASH_HANDLE h;
	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	BCryptCreateHash(alg, &h, NULL, 0, (PUCHAR)key, 32, 0);
	BCryptHashData(h, (PUCHAR)d, n, 0);
	BCryptFinishHash(h, out, 32, 0);
	BCryptDestroyHash(h);
	BCryptCloseAlgorithmProvider(alg, 0);
}

/* ---- listen ---- */
static int do_listen(const char* dir, int port, int secs)
{
	static zt_config cfg;
	cfg.storage = dir;
	cfg.port = (unsigned short)port;
	cfg.log = logp;
	if (zt_start(&cfg) != 0) return 1;
	char last[64][200];
	memset(last, 0, sizeof last);
	DWORD t0 = GetTickCount();
	while (GetTickCount() - t0 < (DWORD)secs * 1000) {
		uint64_t node;
		char blob[200];
		for (int i = 0; i < 64 && zt_presence_get(i, &node, blob, sizeof blob, NULL, NULL, NULL) == 0; i++) {
			char* t = strchr(blob, '\t');
			if (t) { *t = ' '; char* t2 = strchr(t, '\t'); if (t2) *t2 = 0; }
			char line[200];
			_snprintf(line, sizeof line, "%010llx %s", (unsigned long long)node, blob);
			line[sizeof line - 1] = 0;
			if (strcmp(line, last[i]) != 0) { strcpy(last[i], line); logp("heard %s", line); }
		}
		Sleep(200);
	}
	ExitProcess(0);
}

/* ---- send ---- */
static uint64_t g_net;
static lw_ip6_t g_spoof;
static volatile LONG g_added;

static void add_addr(void* unused)
{
	(void)unused;
	char name[8];
	for (int l = 'a'; l <= 'd' && !g_added; l++)
		for (int num = 0; num < 10 && !g_added; num++) {
			_snprintf(name, sizeof name, "6%c%d", l, num);
			struct netif* n = netif_find(name);
			if (!n) continue;
			signed char idx = -1;
			signed char e = netif_add_ip6_address(n, &g_spoof, &idx);
			logp("send: netif %s add -> err %d slot %d", name, e, idx);
			if (e == 0 && idx >= 0) { netif_ip6_addr_set_state(n, idx, 0x30 /* IP6_ADDR_PREFERRED */); g_added = 1; }
			else g_added = -1;
		}
	if (!g_added) { logp("send: no ZeroTier netif found"); g_added = -1; }
}

static void six(uint64_t node, struct zts_sockaddr_in6* a, int port)
{
	struct zts_sockaddr_storage ss;
	memset(&ss, 0, sizeof ss);
	zts_addr_compute_6plane(g_net, node, &ss);
	memcpy(a, &ss, sizeof *a);
	a->sin6_family = ZTS_AF_INET6;
	a->sin6_port = (uint16_t)(((port & 0xff) << 8) | (port >> 8));
}

static int frame(uint8_t* f, uint64_t claimed, const char* name, const char* status, const uint8_t key[32])
{
	char blob[160];
	int bl = _snprintf(blob, sizeof blob, "%s\t%s\t", name, status);
	uint32_t magic = F_MAGIC, tick = GetTickCount(), zero = 0;
	memcpy(f, &magic, 4);
	f[4] = T_PRESENCE;
	memset(f + 5, 0, 5);
	for (int k = 0; k < 5; k++) f[10 + k] = (uint8_t)(claimed >> (32 - 8 * k));
	f[15] = 0;
	memcpy(f + 16, &tick, 4);
	memcpy(f + 20, &zero, 4);
	memcpy(f + 24, &zero, 4);
	memcpy(f + 28, blob, bl);
	int len = 28 + bl;
	uint8_t mac[32];
	hmac(key, f, len, mac);
	memcpy(f + len, mac, 16);
	return len + 16;
}

/* The friend-keys format: flags 1, our public identity, signed with a friendship key. */
static int frame2(uint8_t* f, uint64_t claimed, const char* pub, const char* name, const char* status, const uint8_t key[32])
{
	char blob[160];
	int bl = _snprintf(blob, sizeof blob, "%s\t%s\t", name, status), pl = (int)strlen(pub);
	uint32_t magic = F_MAGIC, tick = GetTickCount(), zero = 0;
	memcpy(f, &magic, 4);
	f[4] = T_PRESENCE;
	memset(f + 5, 0, 5);
	f[5] = 1;
	for (int k = 0; k < 5; k++) f[10 + k] = (uint8_t)(claimed >> (32 - 8 * k));
	f[15] = 0;
	memcpy(f + 16, &tick, 4);
	memcpy(f + 20, &zero, 4);
	memcpy(f + 24, &zero, 4);
	f[28] = (uint8_t)pl;
	memcpy(f + 29, pub, pl);
	memcpy(f + 29 + pl, blob, bl);
	int len = 29 + pl + bl;
	uint8_t mac[32];
	hmac(key, f, len, mac);
	memcpy(f + len, mac, 16);
	return len + 16;
}

static void read_pub(const char* dir, char* out, int size)
{
	char path[MAX_PATH];
	_snprintf(path, sizeof path, "%s\\identity.public", dir);
	out[0] = 0;
	FILE* fp = fopen(path, "rb");
	if (!fp) return;
	int n = (int)fread(out, 1, size - 1, fp);
	fclose(fp);
	out[n] = 0;
	while (n && (out[n - 1] == '\r' || out[n - 1] == '\n' || out[n - 1] == ' ')) out[--n] = 0;
}

static int do_send(const char* dir, int port, uint64_t target, uint64_t victim, int secs, const char* targetDir, const char* victimDir)
{
	uint8_t key[32];
	sha256("Battle Lab presence v1", 22, key);
	g_net = zts_net_compute_adhoc_id(0, 0xffff);
	CreateDirectoryA(dir, NULL);
	zts_init_from_storage(dir);
	zts_init_set_port((unsigned short)port);
	if (zts_node_start() != ZTS_ERR_OK) { logp("send: could not start"); return 1; }
	while (!zts_node_is_online()) zts_util_delay(50);
	uint64_t self = zts_node_get_id();
	/* Our own identity (we are a real node), the target's and victim's PUBLIC ones. */
	char mypub[200] = "", targetPub[200] = "", victimPub[200] = "";
	uint8_t fkey[32] = { 0 };
	if (targetDir && victimDir) {
		read_pub(targetDir, targetPub, sizeof targetPub);
		read_pub(victimDir, victimPub, sizeof victimPub);
		if (ztid_load(dir, self) != 0 || !ztid_public(mypub, sizeof mypub) || ztid_friend_key(targetPub, target, fkey) != 0) {
			logp("send: could not make a friendship key with the target");
			return 1;
		}
	}
	logp("send: we are %010llx, target %010llx, victim %010llx", (unsigned long long)self, (unsigned long long)target,
		(unsigned long long)victim);
	zts_net_join(g_net);
	while (!zts_net_transport_is_ready(g_net) || !zts_addr_is_assigned(g_net, ZTS_AF_INET6)) zts_util_delay(50);

	struct zts_sockaddr_in6 own, spoof, dst;
	six(self, &own, APP_PORT + 1);
	six(victim, &spoof, APP_PORT + 1);
	six(target, &dst, APP_PORT);
	memcpy(g_spoof.addr, &spoof.sin6_addr, 16);
	g_spoof.zone = 0;
	tcpip_callback(add_addr, NULL);
	while (!g_added) Sleep(20);
	if (g_added < 0) return 1;

	int fdOwn = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
	int fdSpoof = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
	if (zts_bsd_bind(fdOwn, (struct zts_sockaddr*)&own, sizeof own) < 0) logp("send: bind own failed");
	if (zts_bsd_bind(fdSpoof, (struct zts_sockaddr*)&spoof, sizeof spoof) < 0) logp("send: bind spoofed failed");
	DWORD t0 = GetTickCount();
	int sent[5] = { 0 }, failed[5] = { 0 };
	while (GetTickCount() - t0 < (DWORD)secs * 1000) {
		uint8_t f[300];
		int n;
		n = frame(f, self, "Attacker", "A honest", key);
		if (zts_bsd_sendto(fdOwn, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[0]++; else failed[0]++;
		n = frame(f, victim, "FakeFriend", "B headeronly", key);
		if (zts_bsd_sendto(fdOwn, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[1]++; else failed[1]++;
		n = frame(f, victim, "FakeFriend", "C spoofed", key);
		if (zts_bsd_sendto(fdSpoof, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[2]++; else failed[2]++;
		if (mypub[0]) {
			/* D: honest, new format: our identity, signed with our real friendship key with the target. */
			n = frame2(f, self, mypub, "Attacker", "D honest signed", fkey);
			if (zts_bsd_sendto(fdOwn, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[3]++; else failed[3]++;
			/* E: C in the new format: the victim's real public identity from the victim's address. The attacker can't
			   compute the victim-target key, so it signs with the best it has (its own key with the target). */
			n = frame2(f, victim, victimPub, "FakeFriend", "E spoofed signed", fkey);
			if (zts_bsd_sendto(fdSpoof, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[4]++; else failed[4]++;
		}
		Sleep(1000);
	}
	logp("send: sent A %d/%d, B %d/%d, C %d/%d, D %d/%d, E %d/%d (ok/failed)", sent[0], failed[0], sent[1], failed[1],
		sent[2], failed[2], sent[3], failed[3], sent[4], failed[4]);
	ExitProcess(0);
}

/* ---- session ---- */
static uint64_t node_of(const char* pub) { return pub[0] ? strtoull(pub, NULL, 16) : 0; }   /* "<10 hex>:0:..." */

/* A session frame in `sender`'s name: zt.c's header, payload, the 16-byte tag with `key`. */
static int sframe(uint8_t* f, int type, int flags, uint64_t sender, const void* pl, int len, const uint8_t key[32])
{
	uint32_t magic = F_MAGIC;
	memcpy(f, &magic, 4);
	f[4] = (uint8_t)type;
	f[5] = (uint8_t)flags;
	memset(f + 6, 0, 4);
	for (int k = 0; k < 5; k++) f[10 + k] = (uint8_t)(sender >> (32 - 8 * k));
	f[15] = 0;
	memcpy(f + 16, pl, len);
	uint8_t mac[32];
	hmac(key, f, 16 + len, mac);
	memcpy(f + 16 + len, mac, 16);
	return 16 + len + 16;
}

static int do_session(const char* dir, int port, const char* hostDir, const char* secret, const char* targetDir,
	const char* victimDir, int secs)
{
	char path[MAX_PATH], hostPub[200] = "", targetPub[200] = "", victimPub[200] = "", mypub[200] = "", code[ZT_CODE_LEN + 1];
	_snprintf(path, sizeof path, "%s\\room", hostDir);
	DWORD const ra = GetFileAttributesA(path);
	read_pub(ra != INVALID_FILE_ATTRIBUTES && (ra & FILE_ATTRIBUTE_DIRECTORY) ? path : hostDir, hostPub, sizeof hostPub);
	read_pub(targetDir, targetPub, sizeof targetPub);
	read_pub(victimDir, victimPub, sizeof victimPub);
	uint64_t const host = node_of(hostPub), target = node_of(targetPub), victim = node_of(victimPub);
	if (!host || !target || !victim || zt_make_code(host, secret, code) != 0) { logp("session: missing identity or bad secret"); return 1; }
	uint8_t ckey[32], pkey[32], skey[32];
	char seed[64];
	sha256(seed, (ULONG)_snprintf(seed, sizeof seed, "Battle Lab invite v1:%s", code), ckey);   /* zt.c apply_session */
	SecureZeroMemory(code, sizeof code);
	SecureZeroMemory(seed, sizeof seed);
	g_net = zts_net_compute_adhoc_id(0, 0xffff);
	CreateDirectoryA(dir, NULL);
	zts_init_from_storage(dir);
	zts_init_set_port((unsigned short)port);
	if (zts_node_start() != ZTS_ERR_OK) { logp("session: could not start"); return 1; }
	while (!zts_node_is_online()) zts_util_delay(50);
	uint64_t const self = zts_node_get_id();
	/* Our own session key with the target, as zt.c makes it: HMAC(code key, label + our pair key with the target) */
	if (ztid_load(dir, self) != 0 || !ztid_public(mypub, sizeof mypub) || ztid_friend_key(targetPub, target, pkey) != 0) {
		logp("session: could not make a pair key with the target");
		return 1;
	}
	{
		static const char label[] = "Battle Lab session v1";
		uint8_t in[sizeof label - 1 + 32];
		memcpy(in, label, sizeof label - 1);
		memcpy(in + sizeof label - 1, pkey, 32);
		hmac(ckey, in, sizeof in, skey);
		SecureZeroMemory(in, sizeof in);
		SecureZeroMemory(pkey, sizeof pkey);
	}
	logp("session: we are %010llx, target %010llx, victim %010llx%s", (unsigned long long)self, (unsigned long long)target,
		(unsigned long long)victim, victim == host ? " (the host)" : "");
	zts_net_join(g_net);
	while (!zts_net_transport_is_ready(g_net) || !zts_addr_is_assigned(g_net, ZTS_AF_INET6)) zts_util_delay(50);

	struct zts_sockaddr_in6 own, spoof, dst;
	six(self, &own, APP_PORT);   /* zt.c answers to this port */
	six(victim, &spoof, APP_PORT + 1);
	six(target, &dst, APP_PORT);
	memcpy(g_spoof.addr, &spoof.sin6_addr, 16);
	g_spoof.zone = 0;
	tcpip_callback(add_addr, NULL);
	while (!g_added) Sleep(20);
	if (g_added < 0) return 1;
	int fdOwn = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
	int fdSpoof = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
	if (zts_bsd_bind(fdOwn, (struct zts_sockaddr*)&own, sizeof own) < 0) logp("session: bind own failed");
	if (zts_bsd_bind(fdSpoof, (struct zts_sockaddr*)&spoof, sizeof spoof) < 0) logp("session: bind spoofed failed");
	struct zts_timeval tv = { 0, 200000 };
	zts_bsd_setsockopt(fdOwn, ZTS_SOL_SOCKET, ZTS_SO_RCVTIMEO, &tv, sizeof tv);

	uint8_t none[1] = { 0 }, kb[1 + 200];
	kb[0] = (uint8_t)strlen(mypub);
	memcpy(kb + 1, mypub, kb[0]);
	int const byeFlags = victim == host ? 1 : 0;   /* B_NEWCODE */
	int sent[4] = { 0 }, failed[4] = { 0 }, answered = 0;
	DWORD t0 = GetTickCount();
	while (GetTickCount() - t0 < (DWORD)secs * 1000) {
		uint8_t f[300];
		int n;
		n = sframe(f, T_BYE, byeFlags, victim, NULL, 0, ckey);
		if (zts_bsd_sendto(fdSpoof, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[0]++; else failed[0]++;
		n = sframe(f, T_BYE, byeFlags, victim, NULL, 0, skey);
		if (zts_bsd_sendto(fdSpoof, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[1]++; else failed[1]++;
		n = sframe(f, T_MEMBERS, 0, victim, none, 1, ckey);
		if (zts_bsd_sendto(fdSpoof, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[2]++; else failed[2]++;
		n = sframe(f, T_MEMBERS, 0, victim, none, 1, skey);
		if (zts_bsd_sendto(fdSpoof, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst) == n) sent[3]++; else failed[3]++;
		n = sframe(f, T_SKEY, 1, self, kb, 1 + kb[0], ckey);   /* control: our own key frame, asking for theirs */
		zts_bsd_sendto(fdOwn, f, n, 0, (struct zts_sockaddr*)&dst, sizeof dst);
		for (DWORD w = GetTickCount(); GetTickCount() - w < 1000;) {
			uint8_t r[1600];
			struct zts_sockaddr_in6 from;
			zts_socklen_t fl = sizeof from;
			int const got = zts_bsd_recvfrom(fdOwn, r, sizeof r, 0, (struct zts_sockaddr*)&from, &fl);
			if (got > 16 && r[4] == T_SKEY && !answered++) logp("session: the target answered our key frame (code right, path works)");
		}
	}
	logp("session: sent F %d/%d, G %d/%d, H %d/%d, I %d/%d (ok/failed); our key frame %s", sent[0], failed[0], sent[1],
		failed[1], sent[2], failed[2], sent[3], failed[3], answered ? "answered" : "not answered (a joiner target answers no stranger)");
	SecureZeroMemory(ckey, sizeof ckey);
	SecureZeroMemory(skey, sizeof skey);
	ExitProcess(0);
}

int main(int argc, char** argv)
{
	if (argc >= 5 && strcmp(argv[1], "listen") == 0) return do_listen(argv[2], atoi(argv[3]), atoi(argv[4]));
	if (argc >= 9 && strcmp(argv[1], "session") == 0)
		return do_session(argv[2], atoi(argv[3]), argv[4], argv[5], argv[6], argv[7], atoi(argv[8]));
	if (argc >= 7 && strcmp(argv[1], "send") == 0)
		return do_send(argv[2], atoi(argv[3]), strtoull(argv[4], NULL, 16), strtoull(argv[5], NULL, 16), atoi(argv[6]),
			argc >= 9 ? argv[7] : NULL, argc >= 9 ? argv[8] : NULL);
	printf("usage: ztspoof listen <dir> <zt-port> <seconds> | send <dir> <zt-port> <target> <victim> <seconds> [<target-dir> <victim-dir>]\n"
	       "     | session <dir> <zt-port> <host-dir> <secret> <target-dir> <victim-dir> <seconds>\n");
	return 2;
}
