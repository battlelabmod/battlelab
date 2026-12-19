/*
 * ztbridge: carries tools/netpeer over ZeroTier for one-PC online tests.
 * It is a second ZeroTier identity running the same transport as our wsock32 (mod/engine/net/zt.c), so the game
 * and the netpeer meet on the ad-hoc network exactly as two friends' PCs would.
 *
 *   ztbridge <identity-dir> <zt-port> <bridge-port> <app-port> host <secret>         [ttl-seconds]
 *   ztbridge <identity-dir> <zt-port> <bridge-port> <app-port> join <code>           [ttl-seconds]
 *   ztbridge <identity-dir> <zt-port> <bridge-port> <app-port> join-dir <host-identity-dir> <secret> [ttl-seconds]
 *
 * join-dir builds the code from a host's identity folder (identity.public: node ID) + its secret, so a test can
 * join the game's session without the game ever writing its code anywhere.
 *
 * Local UDP on 127.0.0.1 between the netpeer and us:
 *   netpeer -> bridge-port:  [u32 destination virtual address, big-endian; FFFFFFFF = every member][u16 socket BE][packet]
 *   bridge -> app-port:      [u32 sender's virtual address BE][u16 its socket BE][packet]
 * Status lines on stdout ("zt: online ...", "zt: connected ...") go to the netpeer's log. The bridge says goodbye
 * and exits when its stdin closes (the netpeer ended or was killed) or after ttl-seconds.
 *
 * Version gate: the bridge's identity comes from the environment (netpeer sets it):
 *   ZTB_GAMEDIR  game folder whose gameplay files are hashed (the game's own, so the identities match)
 *   ZTB_VERSION  Battle Lab version (netpeer: mod/VERSION, or --fake-version)
 *   ZTB_NAME     player name;  ZTB_TAMPER  a group (rules / art / ai / engine / hooks) to report as changed
 *   ZTB_PONG_DELAY  ms to wait before answering a ping (a slow link for ping tests)
 *   ZTB_STATUS      ms between "zt: tick" status lines (data frames in / out, failed sends; netpeer --play sets 5000)
 *   ZTB_PRESENCE    friends: our status text ("Online", "Hosting: peer's Game (1/8)");
 *                   a status starting with "Hosting" carries our invite code. ZTB_FRIEND_DIR = the friend's identity
 *                   folder (its node ID). Presence heard from any node prints as "zt: presence <name> | <status>"
 *                   (never the code) whenever it changes. A friend request carries the friend's token:
 *                  ZTB_FRIEND_TOKEN, else ZTB_FRIEND_DIR\friend.token; "-" = none.
 *   ZTB_INJECT      an identity folder: once the host refused us, send that node a data frame of the room 15 times
 *                   (a refused player talking straight to a joiner);
 *                   a bridge that gets such a frame prints "zt: test: injected data delivered"
 *   ZTB_RELAY       port of a TCP relay on this PC: the node uses that instead of UDP (scripts/test-room-swap.py --relay)
 *   ZTB_REJOIN      1 (host): a host started again after a crash, whose first rejoin try fails (rejoin_retry below)
 *   ZTB_OPEN        1 (host): an Open room, under its own short-lived ID, opened once our friend has been heard
 *   ZTB_SECOND_PORT keep / random: open ZeroTier's second UDP port (zt.c node_up; scripts/test-host-restart.py)
 * Mode "idle -": no session, presence only.
 * ztbridge swap <identity-dir> <zt-port> <rooms> [quiet-s]: the offline check for Open rooms (swap_check below).
 * Notices print as "zt: notice <kind> <text>".
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zt.h"

static SOCKET g_sock;
static struct sockaddr_in g_app;

static volatile LONG g_quit;

static DWORD WINAPI watch_stdin(LPVOID unused)
{
	(void)unused;
	while (getchar() != EOF) {}
	InterlockedExchange(&g_quit, 1);
	return 0;
}

static void logp(const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	_lock_file(stdout);   /* two threads log: keep the lines whole */
	vprintf(fmt, a);
	va_end(a);
	putchar('\n');
	fflush(stdout);
	_unlock_file(stdout);
}

static void notice(int kind, const char* text)
{
	logp("zt: notice %d %s", kind, text);
}

/* ZTB_INJECT's payload (below): a bridge that gets it says so, whoever sent it */
static const char INJECT_MARK[] = "BLTEST-INJECT";

static void deliver(uint32_t src, uint16_t srcSock, uint16_t dstSock, const char* data, int len)
{
	(void)dstSock;
	char f[1700];
	if (len < 0 || len > 1600) return;
	if (len >= (int)sizeof INJECT_MARK - 1 && memcmp(data, INJECT_MARK, sizeof INJECT_MARK - 1) == 0) {
		static int told;
		if (!told++) logp("zt: test: injected data delivered");
	}
	uint32_t v = htonl(src);
	uint16_t s = htons(srcSock);
	memcpy(f, &v, 4);
	memcpy(f + 4, &s, 2);
	memcpy(f + 6, data, len);
	sendto(g_sock, f, len + 6, 0, (struct sockaddr*)&g_app, sizeof g_app);
}

/* This process's connection to a TCP relay: ZeroTier's own (port 443) or ZTB_RELAY's. 1 = open, else 0. */
static int relay_open(void)
{
	static char buf[256 * 1024];
	MIB_TCPTABLE_OWNER_PID* const t = (MIB_TCPTABLE_OWNER_PID*)buf;
	DWORD size = sizeof buf;
	char port[8] = { 0 };
	if (GetEnvironmentVariableA("ZTB_RELAY", port, sizeof port) == 0) strcpy(port, "443");
	if (GetExtendedTcpTable(t, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) != NO_ERROR) return 0;
	for (DWORD i = 0; i < t->dwNumEntries; i++)
		if (t->table[i].dwOwningPid == GetCurrentProcessId() && t->table[i].dwState == MIB_TCP_STATE_ESTAB
			&& t->table[i].dwRemotePort == htons((unsigned short)atoi(port))) return 1;
	return 0;
}

/* ztbridge swap <identity-dir> <zt-port> <rooms> [quiet-s]: open that many Open
   rooms one after the other, each restarting the node under a new throwaway ID as Host Game does, and check that every room can
   send. A room that can't (no route, for as long as it is open) is one nobody can join. Exit code 0 = all could.
   Needs the internet, not the game; ~25 s per room. scripts/test-room-swap.py runs it.
   Each stop's line says whether the node's TCP relay connection was open. */
static int swap_check(const char* dir, const char* port, int rooms, int quiet)
{
	SetErrorMode(SEM_NOGPFAULTERRORBOX);   /* a crash is an exit code, not a window */
	WSADATA wd;
	WSAStartup(MAKEWORD(2, 2), &wd);   /* held as the game holds it: zts_node_stop's WSACleanup must not end our sockets */
	static zt_config cfg;
	cfg.storage = dir;
	cfg.port = (unsigned short)atoi(port);
	cfg.deliver = deliver;
	cfg.log = logp;
	cfg.notice = notice;
	cfg.roomId = 1;
	zt_test_swap_pause(100);
	if (zt_start(&cfg) != 0) return 1;
	int bad = 0, relayed = 0;
	for (int i = 0; i <= rooms; i++) {   /* 0 = the first start, on our own ID */
		if (i) {
			int const relay = relay_open();
			relayed += relay;
			logp("swap: stop %d: relay connection %s", i, relay ? "open" : "not open");
		}
		if (i && zt_session(1, "", 2) != 0) { logp("swap: room %d: no session", i); return 1; }
		DWORD const t0 = GetTickCount();
		while (zt_state() != (i ? 3 : 2) && !zt_failed() && GetTickCount() - t0 < 120000) Sleep(50);
		if (zt_state() != (i ? 3 : 2)) { logp("swap: room %d: not on the network after 120 s", i); return 1; }
		DWORD const up = GetTickCount() - t0;
		int ok = 0;   /* the last answer counts: a new address takes a few seconds to become usable (a healthy room's
		                 first sends may fail), and a broken room can send until its interface goes */
		for (int k = 0; k < 16; k++) { Sleep(500); ok = zt_test_can_send(); }
		int const same = up < 2000;   /* a new node takes 10 s and more: this is the old one, still running */
		if (i) logp("swap: room %d: up after %lu ms, %s", i, up, same ? "STILL THE OLD NODE" : ok ? "can send" : "CAN'T SEND");
		if (i && (same || !ok)) bad++;
		Sleep(quiet * 1000 + GetTickCount() % 5000);   /* stop at any point of ZeroTier's 5 s timer */
	}
	logp("swap: %d of %d stops with the relay connection open", relayed, rooms);
	logp("swap: %d of %d rooms broken", bad, rooms);
	ExitProcess(bad ? 3 : 0);
}

/* ztbridge rejoin <dir> <zt-port> <again>: a host that crashed in an Open room comes back under the same throwaway ID.
  Again 0: host an Open room, keep its code in <dir>, end without a goodbye.
   again 1: start idle, as the main menu does, take the room back and compare. No code is printed.
   scripts/test-room-swap.py --rejoin runs both. */
static int wait_state(int want)
{
	DWORD const t0 = GetTickCount();
	while (zt_state() != want && !zt_failed() && GetTickCount() - t0 < 120000) Sleep(50);
	return zt_state() == want;
}

static int rejoin_check(const char* dir, const char* port, int again)
{
	SetErrorMode(SEM_NOGPFAULTERRORBOX);
	WSADATA wd;
	WSAStartup(MAKEWORD(2, 2), &wd);
	static zt_config cfg;
	cfg.storage = dir;
	cfg.port = (unsigned short)atoi(port);
	cfg.deliver = deliver;
	cfg.log = logp;
	cfg.notice = notice;
	cfg.roomId = 1;
	if (zt_start(&cfg) != 0 || !wait_state(2)) { logp("rejoin: not online"); ExitProcess(1); }
	char own[ZT_CODE_LEN + 8] = { 0 }, room[ZT_CODE_LEN + 8] = { 0 }, was[ZT_CODE_LEN + 8] = { 0 }, path[MAX_PATH];
	zt_real_code(own);
	if (zt_session(1, "", again ? 0 : 2) != 0 || !wait_state(3) || zt_my_code(room) != 0) { logp("rejoin: no room"); ExitProcess(1); }
	if (strcmp(own, room) == 0) { logp("rejoin: THE ROOM IS ON OUR OWN ID"); ExitProcess(3); }
	snprintf(path, sizeof path, "%s\\room-code.txt", dir);
	FILE* fp = fopen(path, again ? "rb" : "wb");
	if (!fp) { logp("rejoin: no code file"); ExitProcess(1); }
	if (again) fread(was, 1, sizeof was - 1, fp); else fwrite(room, 1, strlen(room), fp);
	fclose(fp);
	if (!again) logp("rejoin: room hosted");
	else logp("rejoin: %s", strcmp(was, room) == 0 ? "the same room code" : "A DIFFERENT ROOM CODE");
	int const bad = again && strcmp(was, room) != 0;
	TerminateProcess(GetCurrentProcess(), bad ? 3 : 0);   /* as a crash: no goodbye, no clean-up */
	return 1;
}

/* ztbridge leave <dir> <zt-port>: host an Open room and leave again before the node has switched to the room's ID. We
   must be back on our own ID (it stayed on "starting" for good). scripts/test-room-swap.py --leave */
static int leave_check(const char* dir, const char* port)
{
	SetErrorMode(SEM_NOGPFAULTERRORBOX);
	WSADATA wd;
	WSAStartup(MAKEWORD(2, 2), &wd);
	static zt_config cfg;
	cfg.storage = dir;
	cfg.port = (unsigned short)atoi(port);
	cfg.deliver = deliver;
	cfg.log = logp;
	cfg.notice = notice;
	cfg.roomId = 1;
	if (zt_start(&cfg) != 0 || !wait_state(2)) { logp("leave: not online"); ExitProcess(1); }
	char own[ZT_CODE_LEN + 8] = { 0 }, now[ZT_CODE_LEN + 8] = { 0 };
	zt_session(1, "", 2);
	zt_session(0, NULL, 0);
	DWORD const t0 = GetTickCount();
	int ok = 0;
	while (!ok && GetTickCount() - t0 < 60000) {
		ok = zt_state() == 2 && zt_my_code(now) == 0 && zt_real_code(own) == 0 && strcmp(own, now) == 0;
		Sleep(50);
	}
	logp("leave: %s", ok ? "back on our own ID" : "STILL STARTING after 60 s");
	ExitProcess(ok ? 0 : 3);
}

/* ZTB_REJOIN: as the game of a host that crashed in a match: it starts idle,
   takes its room back, a player of the match calls, the try fails (the game closes its socket: goodbye) and the host
   tries once more. Do the players still call? scripts/test-host-restart.py --rejoin */
static void rejoin_retry(void)
{
	static int step;   /* 0 and 3 take the room back, 1 and 4 wait for a player, 2 the first try fails */
	static DWORD at;
	if ((step == 0 && zt_state() == 2) || (step == 3 && GetTickCount() - at > 3000)) {
		if (zt_session(1, "", 0) != 0) return;
		zt_rejoin_allow(NULL, 0);
		step++;
	} else if ((step == 1 || step == 4) && zt_member_count()) {
		logp("zt: test: rejoin try %d reached a player", step == 1 ? 1 : 2);
		at = GetTickCount();
		step++;
	} else if (step == 2 && GetTickCount() - at > 3000) {
		zt_set_active(0);
		logp("zt: test: rejoin try 1 failed");
		at = GetTickCount();
		step++;
	}
}

int main(int argc, char** argv)
{
	/* ztbridge ident <game-dir> [version [hook-dlls]]: print the version gate's identity text for that folder and exit
	   (scripts/test-versiongate.py). */
	if (argc >= 3 && strcmp(argv[1], "ident") == 0) {
		char id[ZT_IDENT_MAX];
		zt_ident_build(argv[2], argc >= 4 ? argv[3] : "check", "check", argc >= 5 ? argv[4] : NULL, NULL, id, sizeof id);
		fputs(id, stdout);
		return 0;
	}
	/* ztbridge identcmp <game-dir> <joiner-hook-dlls> <host-hook-dlls>: the gate's answer for two games on the same
	   files started with those hook DLL lists ("-" = the standard list): "match", or "refused" and both texts. */
	if (argc >= 5 && strcmp(argv[1], "identcmp") == 0) {
		char j[ZT_IDENT_MAX], h[ZT_IDENT_MAX], jt[256] = { 0 }, ht[256] = { 0 };
		zt_ident_build(argv[2], "check", "check", strcmp(argv[3], "-") ? argv[3] : NULL, NULL, j, sizeof j);
		zt_ident_build(argv[2], "check", "check", strcmp(argv[4], "-") ? argv[4] : NULL, NULL, h, sizeof h);
		if (zt_ident_compare(j, h, jt, sizeof jt, ht, sizeof ht) == 0) puts("match");
		else printf("refused\njoiner: %s\nhost: %s\n", jt, ht);
		return 0;
	}
	if (argc >= 5 && strcmp(argv[1], "swap") == 0) return swap_check(argv[2], argv[3], atoi(argv[4]), argc > 5 ? atoi(argv[5]) : 0);
	if (argc >= 5 && strcmp(argv[1], "rejoin") == 0) return rejoin_check(argv[2], argv[3], atoi(argv[4]));
	if (argc >= 4 && strcmp(argv[1], "leave") == 0) return leave_check(argv[2], argv[3]);
	if (argc < 7) {
		printf("usage: ztbridge <dir> <zt-port> <bridge-port> <app-port> host <secret> | join <code> | "
		       "join-dir <host-dir> <secret> [ttl]\n");
		return 2;
	}
	WSADATA wd;
	WSAStartup(MAKEWORD(2, 2), &wd);
	static zt_config cfg;
	cfg.storage = argv[1];
	cfg.port = (unsigned short)atoi(argv[2]);
	cfg.deliver = deliver;
	cfg.log = logp;
	cfg.notice = notice;
	{
		char d[16] = { 0 };
		if (GetEnvironmentVariableA("ZTB_PONG_DELAY", d, sizeof d) > 0) cfg.pongDelayMs = atoi(d);
		if (GetEnvironmentVariableA("ZTB_STATUS", d, sizeof d) > 0) cfg.statusMs = atoi(d);   /* "zt: tick" lines */
	}
	/* ZTB_DOOR=allow:SECS / deny:SECS (host): strangers wait at the door, each answered SECS later */
	char door[32] = { 0 };
	int doorAllow = 0;
	DWORD doorMs = 0;
	if (GetEnvironmentVariableA("ZTB_DOOR", door, sizeof door) > 0) {
		cfg.approval = 1;
		doorAllow = strncmp(door, "allow", 5) == 0;
		const char* c = strchr(door, ':');
		doorMs = c ? (DWORD)(atof(c + 1) * 1000) : 0;
	}
	int ttlArg = 7;
	if (strcmp(argv[5], "host") == 0) {
		cfg.host = 1;
		strncpy(cfg.secret, argv[6], sizeof cfg.secret - 1);
	} else if (strcmp(argv[5], "join") == 0) {
		strncpy(cfg.code, argv[6], ZT_CODE_LEN);
	} else if (strcmp(argv[5], "idle") == 0) {
		/* no session: presence only */
	} else if (strcmp(argv[5], "join-dir") == 0 && argc >= 8) {
		char path[MAX_PATH], line[32] = { 0 };
		/* A host on an Open room runs under <dir>\room's identity (zt.c makes the
		   empty folder before its Host Game returns, the identity follows once its node restarts: wait up to 40 s). */
		snprintf(path, sizeof path, "%s\\room", argv[6]);
		DWORD const ra = GetFileAttributesA(path);
		if (ra != INVALID_FILE_ATTRIBUTES && (ra & FILE_ATTRIBUTE_DIRECTORY)) {
			snprintf(path, sizeof path, "%s\\room\\identity.public", argv[6]);
			for (int i = 0; i < 400 && GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES; i++) Sleep(100);
			logp("zt: the host runs an Open room: joining its room identity");
		} else
			snprintf(path, sizeof path, "%s\\identity.public", argv[6]);
		FILE* fp = fopen(path, "r");
		if (!fp || !fgets(line, sizeof line, fp)) { logp("zt: no host identity in %s", argv[6]); return 1; }
		fclose(fp);
		line[10] = 0;
		if (zt_make_code(strtoull(line, NULL, 16), argv[7], cfg.code) != 0) { logp("zt: bad secret"); return 1; }
		ttlArg = 8;
	} else {
		printf("unknown mode %s\n", argv[5]);
		return 2;
	}
	DWORD ttl = argc > ttlArg ? (DWORD)atoi(argv[ttlArg]) * 1000 : 0;

	g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	struct sockaddr_in me = { 0 };
	me.sin_family = AF_INET;
	me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	me.sin_port = htons((unsigned short)atoi(argv[3]));
	for (int tries = 0; bind(g_sock, (struct sockaddr*)&me, sizeof me); tries++) {   /* the last bridge may be exiting */
		if (tries == 40) { logp("zt: bridge port busy"); return 1; }
		Sleep(250);
	}
	g_app.sin_family = AF_INET;
	g_app.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	g_app.sin_port = htons((unsigned short)atoi(argv[4]));
	DWORD tv = 250;
	setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);

	char rj[4] = { 0 };
	int const rejoin = cfg.host && GetEnvironmentVariableA("ZTB_REJOIN", rj, sizeof rj) > 0 && rj[0] == '1';
	char op[4] = { 0 };
	int open = cfg.host && GetEnvironmentVariableA("ZTB_OPEN", op, sizeof op) > 0 && op[0] == '1';
	if (open) cfg.roomId = 1;
	if (rejoin || open) cfg.host = 0;   /* idle, until rejoin_retry hosts / the friend is heard */
	if (zt_start(&cfg) != 0) return 1;
	/* ZTB_FRIENDSONLY=1 (host): only friends get in */
	{ char pv[4] = { 0 }; if (GetEnvironmentVariableA("ZTB_FRIENDSONLY", pv, sizeof pv) > 0 && pv[0] == '1') zt_set_friends_only(1); }
	{
		char dir[MAX_PATH] = { 0 }, ver[32] = { 0 }, name[32] = { 0 }, tamper[16] = { 0 }, hooks[128] = { 0 }, id[ZT_IDENT_MAX];
		GetEnvironmentVariableA("ZTB_GAMEDIR", dir, sizeof dir);
		GetEnvironmentVariableA("ZTB_VERSION", ver, sizeof ver);
		GetEnvironmentVariableA("ZTB_NAME", name, sizeof name);
		GetEnvironmentVariableA("ZTB_TAMPER", tamper, sizeof tamper);
		/* The hook DLLs the game under test loads (YRQOL_HOOK_DLLS, as for yrbot's fingerprint); unset = the game's
		   standard list, phobos.dll (ModVersion.cpp StandardHookDlls). */
		GetEnvironmentVariableA("YRQOL_HOOK_DLLS", hooks, sizeof hooks);
		for (char* p = hooks; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
		zt_ident_build(dir, ver, name, hooks[0] ? hooks : NULL, tamper[0] ? tamper : NULL, id, sizeof id);
		zt_set_ident(id);
		logp("zt: identity Battle Lab %s%s%s%s%s", ver[0] ? ver : "?", tamper[0] ? ", changed group " : "", tamper,
			hooks[0] ? ", hook DLLs " : "", hooks);
	}
	char presence[96] = { 0 }, friendDir[MAX_PATH] = { 0 }, myName[32] = { 0 }, lastHeard[256] = { 0 };
	uint64_t friendNode = 0;
	GetEnvironmentVariableA("ZTB_PRESENCE", presence, sizeof presence);
	GetEnvironmentVariableA("ZTB_NAME", myName, sizeof myName);
	if (GetEnvironmentVariableA("ZTB_FRIEND_DIR", friendDir, sizeof friendDir) > 0) {
		char path[MAX_PATH], line[32] = { 0 };
		snprintf(path, sizeof path, "%s\\identity.public", friendDir);
		FILE* fp = fopen(path, "r");
		if (fp) { fgets(line, sizeof line, fp); fclose(fp); }
		line[10] = 0;
		friendNode = strtoull(line, NULL, 16);
	}
	uint64_t hostReal = 0;   /* friend dir = a game's room folder: its parent's identity is the host's real one (part 5 log) */
	{
		size_t fl = strlen(friendDir);
		if (fl > 5 && _stricmp(friendDir + fl - 4, "room") == 0 && (friendDir[fl - 5] == '\\' || friendDir[fl - 5] == '/')) {
			char path[MAX_PATH], line[32] = { 0 };
			snprintf(path, sizeof path, "%.*s\\identity.public", (int)(fl - 5), friendDir);
			FILE* fp = fopen(path, "r");
			if (fp) { fgets(line, sizeof line, fp); fclose(fp); }
			line[10] = 0;
			hostReal = strtoull(line, NULL, 16);
		}
	}
	/* The friend's token for our friend request: ZTB_FRIEND_TOKEN, else the friend
	   folder's friend.token; ZTB_FRIEND_TOKEN=- sends none (netpeer --no-token: the drop case). */
	char friendTok[ZT_FTOK_LEN + 1] = { 0 };
	{
		char t[16] = { 0 };
		if (GetEnvironmentVariableA("ZTB_FRIEND_TOKEN", t, sizeof t) == 0 && friendDir[0]) {
			char path[MAX_PATH];
			snprintf(path, sizeof path, "%s\\friend.token", friendDir);
			FILE* fp = fopen(path, "r");
			if (fp) { fgets(t, sizeof t, fp); fclose(fp); }
		}
		t[strcspn(t, "\r\n")] = 0;
		if (strlen(t) == ZT_FTOK_LEN) memcpy(friendTok, t, ZT_FTOK_LEN);
		if (friendNode && strcmp(presence, "Friend request") == 0) logp(friendTok[0] ? "zt: friend request carries their token" : "zt: friend request without a token");
	}
	/* ZTB_MATCH=1: everything we send counts as a match packet, as the game's in-match frames do (zt_match_activity;
	   A joiner whose match runs on when the host leaves) */
	char mt[4] = { 0 };
	int const inMatch = GetEnvironmentVariableA("ZTB_MATCH", mt, sizeof mt) > 0 && mt[0] == '1';
	if (inMatch) logp("zt: bridge in match mode");
	/* ZTB_INJECT=<identity dir>: once the host has turned us away, send
	   that node a data frame of the room once a second, 15 times, straight to it (zt_test_send_node: signed with the
	   code's key, as the joiner gives us no session key): what a player who has the Room Code but was refused could do
	   to a joiner whose node ID it knows. */
	uint64_t injectNode = 0;
	int injected = 0;
	DWORD injectAt = 0;
	{
		char dir[MAX_PATH] = { 0 }, path[MAX_PATH], line[32] = { 0 };
		if (GetEnvironmentVariableA("ZTB_INJECT", dir, sizeof dir) > 0) {
			snprintf(path, sizeof path, "%s\\identity.public", dir);
			FILE* fp = fopen(path, "r");
			if (fp) { fgets(line, sizeof line, fp); fclose(fp); }
			line[10] = 0;
			injectNode = strtoull(line, NULL, 16);
			logp(injectNode ? "zt: test: will send data to a room member once refused" : "zt: test: no identity to send data to");
		}
	}
	DWORD lastPresence = 0;
	DWORD t0 = GetTickCount();
	uint64_t doorNode = 0;
	DWORD doorAt = 0;
	CloseHandle(CreateThread(NULL, 0, watch_stdin, NULL, 0, NULL));
	while ((!ttl || GetTickCount() - t0 < ttl) && !g_quit) {
		if (rejoin) rejoin_retry();
		{   /* Our request to an Open room's node was accepted; as the hub
			   does, the friend is its real node from now on, and we tell it our status instead of a request */
			uint64_t asked, real;
			while (zt_accepted(&asked, &real)) {
				if (asked != friendNode) continue;
				friendNode = real;
				friendTok[0] = 0;
				if (strcmp(presence, "Friend request") == 0) strcpy(presence, "Online");
				lastPresence = 0;
				logp("zt: request accepted by the room's host: now its own ID%s", real == hostReal ? " (the host's Friend Code)" : "");
			}
		}
		if (presence[0] && friendNode && GetTickCount() - lastPresence > 1000) {
			lastPresence = GetTickCount();
			char blob[200], code[ZT_CODE_LEN + 1] = { 0 }, pretty[16] = { 0 };
			if (strncmp(presence, "Hosting", 7) == 0 && zt_my_code(code) == 0)
				snprintf(pretty, sizeof pretty, "%.4s-%.4s-%.4s", code, code + 4, code + 8);
			snprintf(blob, sizeof blob, "%s\t%s\t%s", myName[0] ? myName : "peer", presence, pretty);
			zt_presence_set(&friendNode, 1, strcmp(presence, "Friend request") == 0, blob, friendTok);
		}
		{
			uint64_t node;
			char blob[200];
			for (int i = 0; zt_presence_get(i, &node, blob, sizeof blob, NULL, NULL, NULL) == 0; i++) {
				char* code = strrchr(blob, '\t');
				char* first = strchr(blob, '\t');
				if (code && code != first) *code = 0;   /* never print a code */
				if (first) { *first = 0; first++; }
				if (open && zt_session(1, "", 2) == 0) open = 0;
				char heard[256];
				snprintf(heard, sizeof heard, "%s | %s", blob, first ? first : "");
				if (strcmp(heard, lastHeard) != 0) { strcpy(lastHeard, heard); logp("zt: presence %s", heard); }
			}
		}
		if (injectNode && injected < 15 && zt_state() == 4 && GetTickCount() - injectAt >= 1000) {
			injectAt = GetTickCount();
			char pkt[40] = { 0 };
			memcpy(pkt, INJECT_MARK, sizeof INJECT_MARK - 1);
			if (zt_test_send_node(injectNode, 5000, 5000, pkt, sizeof pkt) == 0 && !injected++)
				logp("zt: test: injected data sent to a room member");
		}
		if (cfg.approval) {
			char who[32];
			if (!doorNode && zt_door_pending(&doorNode, who, sizeof who)) { doorAt = GetTickCount(); logp("zt: door: %s asks to join", who); }
			if (doorNode && GetTickCount() - doorAt >= doorMs) { zt_door_decide(doorNode, doorAllow); doorNode = 0; }
		}
		char buf[1700];
		int n = recv(g_sock, buf, sizeof buf, 0);
		if (n >= 6) {
			uint32_t dst;
			uint16_t sock;
			memcpy(&dst, buf, 4);
			memcpy(&sock, buf + 4, 2);
			if (inMatch) zt_match_activity();
			zt_send(ntohl(dst), 5000, ntohs(sock), buf + 6, n - 6);
		}
	}
	zt_presence_bye();   /* friends see us offline at once, as the game does on exit */
	/* a status that is due right after the goodbye (a changed one goes out at once) must stay unsent: 19-friends-hub */
	if (presence[0] && friendNode) zt_presence_set(&friendNode, 1, 0, "peer\tStill here\t", friendTok);
	zt_set_active(0);   /* goodbye to every member */
	Sleep(200);
	ExitProcess(0);
}
