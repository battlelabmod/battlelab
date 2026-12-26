/*
 * Battle Lab network layer: our wsock32.dll for gamemd.exe.
 * Design: docs/MULTIPLAYER-ONLINE.md.
 *
 * Step 1 = LAN parity with Steam's ipxemu, which is a plain address translation (read from its DLL, 2026-11-21):
 *   socket(AF_IPX, SOCK_DGRAM, NSPROTO_IPX)  -> a UDP socket
 *   bind(SOCKADDR_IPX)                       -> UDP 0.0.0.0:<sa_socket>
 *   sendto(SOCKADDR_IPX)                     -> UDP to <node bytes 0-3 as IPv4>:<sa_socket>, payload unchanged
 *   recvfrom                                 -> sender IPv4 in node bytes 0-3, its UDP port as sa_socket
 *   getsockname                              -> node 00:00:00:00:00:01, sa_socket = our port
 *   getsockopt(NSPROTO_IPX, IPX_ADDRESS / IPX_MAX_ADAPTER_NUM) -> one fixed adapter
 *   EnumProtocolsA                           -> reports IPX
 * Everything else is forwarded to the system's ws2_32 / mswsock (wsock32.def).
 *
 * Environment (tests and diagnostics):
 *   YRQOL_NETLOG=1          log every IPX socket call and packet (first 64 bytes) to debug\yrqol-net.txt; 2 = whole packets
 *   YRQOL_NET_PEERPORT=<n>  also send every broadcast to 127.0.0.1:<n>, where tools/netpeer listens: with the
 *                           game holding its lobby port, a stand-in player on the same PC can't hear broadcasts.
 *                           Packets the game sends to 127.x (its replies to the netpeer) go to that port too.
 *   YRQOL_TEST_REMATCH=<name> act as if the game had just played a match hosted by <name> (rematch, below)
 *
 * Online (ZeroTier, zt.c): with an invite code set, the IPX socket talks only to the members
 * of that code's session instead of the LAN. Sends become signed ZeroTier frames (zt_send; broadcast = every member);
 * frames from members come back through a loopback relay socket to the game's own socket, prefixed with the
 * sender's virtual address + socket (6 bytes), which recvfrom strips. The game's socket is bound to 127.0.0.1, so
 * plain LAN packets can't reach it in that mode. Settings (env first, then RA2MD.INI [QoL]; the UI is the Friends hub's code box):
 *   YRQOL_ZT_HOST=1 / ZtHost=yes      host (anchor); the code = this install's node ID + its secret
 *   YRQOL_ZT_SECRET=XXXX              host's secret (4 base32 characters; default: made once, zerotier\battlelab.secret)
 *   YRQOL_ZT_CODE=... / ZtJoinCode=   join that host
 *   YRQOL_ZT_PORT=n                   ZeroTier's UDP port on this PC (default 9994); YRQOL_ZT_DIR identity folder
 *                                     (default %LOCALAPPDATA%\BattleLab\zerotier; tests
 *                                     keep theirs in the game folder); YRQOL_ZT_HOME replaces %LOCALAPPDATA%\BattleLab
 *   YRQOL_ZT_CODE_DIR=<dir>           tests only: join the host whose identity is in <dir> (identity.public) with
 *                                     YRQOL_ZT_SECRET, so a test never writes a code anywhere
 * No code = plain LAN, exactly as before.
 *
 * Version gate (zt.h): when the game opens its first IPX socket we tell zt.c our identity
 * (Battle Lab version from Phobos's YRQoL_GetVersionInfo, gameplay file hashes, the player's name). A host turns away
 * a joiner whose identity differs; both players are told what differs:
 *   - the refused joiner: a pop-up, shown by our Phobos (it polls YRQoL_Net_TakeNotice from the menu loop);
 *   - the host: a chat line from "Battle Lab" in the lobby / room chat. Our Phobos takes that notice too (only from
 *     a menu loop, so never in a match) and hands the text back to YRQoL_Net_ChatLine, which puts it into the game's
 *     own socket like a lobby chat packet from a member. Such a notice expires after 10 s.
 *
 * Host leaves: the game's own joiner stays in a dead room when its host signs off (the host's
 * slot just turns Open) and never notices a host that vanished. We follow the room: the game asked V to join (cmd 6)
 * and V confirmed (cmd 7) = we're in V's room, until the game signs off itself (cmd 10) or closes its socket. If V
 * signs off (cmd 10), says goodbye or goes silent (zt.c, 15 s), a ZT_NOTICE_HOST_LEFT notice makes our Phobos show
 * "The host closed the game." / "Lost contact with the host." and press the room's Back button (to the lobby).
 * When the host vanished without signing off, we first hand the game the sign-off it never got (cmd 10 from the host,
 * name saved from its cmd 7): with the host still in its slots, the room's Back button does nothing.
 *
 * Ping: zt.c measures every member's round trip and path. We map the room's slots to members:
 * slot names from the room-slots packet (cmd 22, wide text "name,name,@Open@,..."; sent by the host game, received by
 * joiners), and each name's virtual address from the name field (offset 24) of lobby packets it sent. Our Phobos
 * reads YRQoL_Net_SlotPing(slot, &ms, &path) to show it in the room.
 *
 * Rematch: the room is remembered at the match start; after the score screen our Phobos
 * re-makes it (host) or joins it again (joiner). See rematch_packet.
 *
 * Never log an invite code, its secret or a node ID (streamer safety): zt.c logs members by virtual address only.
 *
 * What's in this file, in order (each part starts with a "---- name ----" comment):
 *   IPX socket table      the game's IPX sockets and the UDP sockets behind them
 *   settings and log      reading settings, the log file, small helpers
 *   removed by the host   following the lobby when the host removes us (x7nplk)
 *   joiners               the host's list of joiners, and noticing a silent joiner or host
 *   match peers           who is in the match, for rejoin and save transfer (savexfer.c)
 *   the IPX functions     socket, bind, sendto, recvfrom and the rest, as the game calls them
 *   online mode           the switch to ZeroTier (zt.c)
 *   version gate          our identity text and the notices for our Phobos
 *   errors                error notices shown in the game, test switches
 *   lobby chat packets    building chat lines the game will show (room id, sender checks)
 *   online packets in     zt_deliver(): a member's packet handed to the game's socket
 *   ZeroTier start-up     its folder, player names by address, zt_boot() and zt_configure()
 *   the Multiplayer hub   our Phobos picks LAN or online at runtime
 *   friends               friend list calls for the Friends hub
 */
#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <ctype.h>
#include <wctype.h>
#include <stdlib.h>
#include <string.h>
#include "zt.h"
#include "savexfer.h"
#include "mapxfer.h"
#include "packxfer.h"

#ifndef AF_IPX
#define AF_IPX 6
#endif
#define NSPROTO_IPX 1000
#define IPX_ADDRESS 0x4007
#define IPX_MAX_ADAPTER_NUM 0x400D

typedef struct {
	short sa_family;
	char sa_netnum[4];
	char sa_nodenum[6];
	unsigned short sa_socket;
} SOCKADDR_IPX_;

typedef struct {
	DWORD dwServiceFlags;
	INT iAddressFamily;
	INT iMaxSockAddr;
	INT iMinSockAddr;
	INT iSocketType;
	INT iProtocol;
	DWORD dwMessageSize;
	LPSTR lpProtocol;
} PROTOCOL_INFOA_;

/* ---- IPX socket table ---- */
#define MAX_IPX 64
static SOCKET g_ipx[MAX_IPX];
static CRITICAL_SECTION g_lock;

static int is_ipx(SOCKET s)
{
	int found = 0;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_IPX; i++)
		if (g_ipx[i] == s) { found = 1; break; }
	LeaveCriticalSection(&g_lock);
	return s != INVALID_SOCKET && found;
}

static void track(SOCKET s, int add)
{
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_IPX; i++) {
		if (add && g_ipx[i] == INVALID_SOCKET) { g_ipx[i] = s; break; }
		if (!add && g_ipx[i] == s) { g_ipx[i] = INVALID_SOCKET; break; }
	}
	LeaveCriticalSection(&g_lock);
}

/* 1 when one of the game's IPX sockets is bound to this UDP port (host order).
   zt_deliver relays a member's packet to 127.0.0.1:<the destination socket the sender chose>, and any other port on
   this PC may be another program's. */
static int ipx_port_bound(unsigned short port)
{
	int found = 0;
	if (!port) return 0;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_IPX && !found; i++) {
		struct sockaddr_in me;
		int ml = sizeof me;
		found = g_ipx[i] != INVALID_SOCKET && getsockname(g_ipx[i], (struct sockaddr*)&me, &ml) == 0 && ntohs(me.sin_port) == port;
	}
	LeaveCriticalSection(&g_lock);
	return found;
}

/* ---- settings and log ---- */
static int g_log;
static int g_zt;                    /* 1 = online mode (an invite code is set) */
static int g_ipxOpen;               /* IPX sockets open (online: the session is active while > 0) */
static volatile SOCKET g_relay = INVALID_SOCKET;   /* set once, under g_lock (zt_deliver) */
static volatile unsigned short g_relayPort;   /* network order */
static unsigned short g_peerPort;   /* host order; 0 = off */
static FILE* g_logFile;
static DWORD g_t0;
static volatile DWORD g_matchAt;              /* when the game last sent a packet that isn't a lobby one (a match) */
static volatile unsigned short g_lobbySock;   /* the game's lobby socket number (host order) */
static int g_identSet;
static volatile uint32_t g_joinAsked;         /* online: the member the game last asked to join (virtual address) */
static volatile uint32_t g_roomHost;          /* online: the host of the room the game is in (0 = none) */
static char g_roomHostName[16];               /* its player name (from its cmd 7) */
#define MAX_NAMES 16
static struct { char name[16]; uint32_t vaddr; DWORD seen; } g_names[MAX_NAMES];   /* player names seen per member */
#define FAKE_CHAT_SENDER 0x0A0B0C0Du          /* "Battle Lab" chat lines (put_lobby): no member has this address */
static volatile LONG g_weHost;                /* our game sent the room's slots last (cmd 22), so we host it */
static char g_slots[8][16];                   /* the room's slot names (cmd 22), "" = open / closed */

/* Lobby packets carry names as 8-bit text (raw bytes kept), the slot packet as wide text
   (letters past 127 become '?'), and our Phobos converts wide names with the ANSI code page. So two names match when
   every byte is equal, or both are past 127, or one is past 127 where the other has the slot list's '?'. */
static int name_is(const char* a, const char* b)
{
	for (int i = 0; i < 16; i++) {
		unsigned char const x = (unsigned char)a[i], y = (unsigned char)b[i];
		if (x == y) { if (!x) return 1; continue; }
		if ((x >= 128 && (y >= 128 || y == '?')) || (y >= 128 && x == '?')) continue;
		return 0;
	}
	return 1;
}
static void room_packet(uint32_t from, const char* data, int len);

/* The entry for member VADDR (call under g_lock): its own, else a free one, else the
   one heard from longest ago. The table is cleared only when every socket closes, so a room hosted for hours with
   people coming and going used to fill it, and later joiners got no ping mark or + button. */
static int name_entry(uint32_t vaddr)
{
	int slot = -1, oldest = 0;
	for (int i = 0; i < MAX_NAMES; i++) {
		if (g_names[i].vaddr == vaddr) return i;
		if (slot < 0 && !g_names[i].vaddr) slot = i;
		if (GetTickCount() - g_names[i].seen > GetTickCount() - g_names[oldest].seen) oldest = i;
	}
	return slot >= 0 ? slot : oldest;
}
static void rematch_packet(int sent, const struct sockaddr_in* peer, const char* data, int len);
static void host_left(const char* text);
static int test_relay(int slot);

static void logf_(const char* fmt, ...)
{
	if (!g_log && !g_zt) return;
	EnterCriticalSection(&g_lock);
	if (!g_logFile) {
		CreateDirectoryA("debug", NULL);
		g_logFile = fopen("debug\\yrqol-net.txt", "w");
	}
	if (g_logFile) {
		va_list a;
		va_start(a, fmt);
		fprintf(g_logFile, "%8lu ", GetTickCount() - g_t0);
		vfprintf(g_logFile, fmt, a);
		fputc('\n', g_logFile);
		fflush(g_logFile);
		va_end(a);
	}
	LeaveCriticalSection(&g_lock);
}

static void hex(char* out, size_t outSize, const char* buf, int len)
{
	int n = (g_log >= 2 || len < 64) ? len : 64;
	size_t o = 0;
	for (int i = 0; i < n && o + 3 < outSize; i++)
		o += sprintf(out + o, "%02x", (unsigned char)buf[i]);
	if (len > n && o + 4 < outSize) strcpy(out + o, "...");
	else out[o] = 0;
}

static void set_ident(void);

/* ---- removed by the host ---- */
/* Removed by the host, LAN and online: the game's host removes a joiner by setting its row to Open /
   Closed, which sends the joiner cmd 8 with reason 4 (lobby_removed below) while it's already in the room. The joiner's game
   then drops back to the lobby without a word. We follow the room from the packets: the game asked A to join (cmd 6),
   A accepted (cmd 7) = in A's room, until we sign off (cmd 10) or A does; a cmd 8 from A then = removed, and a notice
   makes our Phobos say so. Addresses as the game sees them (LAN address, or the member's virtual address online). */
static volatile uint32_t g_kickAsked, g_kickHost;
static char g_kickHostName[16];   /* its player name (from its cmd 7): the sign-off we hand our game for it */
static void zt_notice(int kind, const char* text);

static int lobby_cmd(const char* buf, int len)
{
	return len == 475 && *(const unsigned short*)(buf + 4) == 0x1236 ? (int)*(const unsigned*)(buf + 20) : -1;
}

/* Cmd 8 carries a reason (u32 at 67 = packet +0x2F). The join refusals send 0 (name
   in use) or 1 (full); the room's own removal, 0x5DB600 called from 0x5EC9F0 at 0x5ECDE8, always sends 4. That path
   serves both the host's Remove and a map / mode change that closes rows, so 4 = out of the room either way. A
   refusal (0 / 1) answers a join request (a resent one, or a second game from the same address) and never means a
   room member was removed. */
#define LOBBY_REASON_REMOVED 4
static int lobby_removed(const char* buf, int len)
{
	return lobby_cmd(buf, len) == 8 && *(const unsigned*)(buf + 67) == LOBBY_REASON_REMOVED;
}

static volatile LONG g_signOffs;   /* sign-offs our game has sent (a "host left" notice waits for one: YRQoL_Net_TakeNotice) */

static void kick_follow_send(uint32_t dst, const char* buf, int len)
{
	int const cmd = lobby_cmd(buf, len);
	if (cmd == 10) InterlockedIncrement(&g_signOffs);
	if (cmd == 6) g_kickAsked = dst;
	else if (cmd == 10) g_kickHost = g_kickAsked = 0;
}

static DWORD g_kickHostHeard;     /* When we last heard the room's host */
static uint16_t g_kickHostPort;   /* and the port it let us in from (network order): a later packet with the host's
                                     address but another port is not the host's and doesn't change it */

static void kick_follow_recv(uint32_t src, uint16_t port, const char* buf, int len)
{
	int const cmd = lobby_cmd(buf, len);
	if (src && src == g_kickHost) g_kickHostHeard = GetTickCount();
	if (cmd == 7 && src && src == g_kickAsked) {
		if (g_kickHost != src) g_kickHostPort = port;
		g_kickHost = src;
		g_kickHostHeard = GetTickCount();
		memset(g_kickHostName, 0, sizeof g_kickHostName);
		memcpy(g_kickHostName, buf + 24, 15);
	}
	else if (cmd == 10 && src && src == g_kickHost) {
		/* On LAN the game drops back to the lobby without a word when its host
		   closes the room. Online, host_left (below) already says it. */
		g_kickHost = 0;
		if (!g_zt) {
			logf_("lobby: the host closed its room");
			zt_notice(ZT_NOTICE_HOST_LEFT, "The host closed the game.");
		}
	}
	else if (cmd == 11 && src && src == g_kickHost) g_kickHost = 0;   /* the match starts: no room to follow */
	else if (cmd == 8 && src && src == g_kickHost && lobby_removed(buf, len)) {
		g_kickHost = g_kickAsked = 0;
		logf_("lobby: the host removed us from its room");
		zt_notice(ZT_NOTICE_KICKED, "The host removed you from the game.");
	}
}

/* ---- joiners ---- */
/* Silent joiners, LAN and online, our game hosting: a joiner whose game crashed or lost
   its connection stays in the host's room for good (the game never times a room member out), so Start Game can't go
   ahead. We follow our room from the packets: we accepted A (cmd 7 sent, A's name from its cmd 6), until A signs off
   (cmd 10), we turn A away (cmd 8), we sign off or the match starts (cmd 10 / 11 sent). A joiner acks the host's
   options every ~2 s; one not heard from for JOINER_SILENT_MS gets the sign-off it never sent, handed to the game as
   if A had sent it (LAN: returned by our recvfrom, woken by a datagram to the game's own socket; online: through the
   relay like the host-leave sign-off), and our Phobos says "Lost contact with A." (YRQoL_Net_TakeLostJoiner).
   If the game itself stopped calling the network for a while (a message box, a slow frame), nobody counts as silent
   from that gap.
   The dropped joiner's game may only have stalled (a modal box, a stopped Wine
   window); nothing told it, so it sat on in a room that no longer listed it. So we also send it JOINER_DROPPED_MSG (our
   own 6-byte datagram, not a game packet, so no game checks it). A Battle Lab joiner takes it as the host's sign-off
   with "Lost contact with the host." (lost_host_packet); a game without our net layer ignores a datagram that short.
   The joiner's game freezes while it builds the Join screen right
   after our accept (2-3 s on our PCs, over 6 s on a friend's): it acks cmd 7, then sends nothing, and was dropped.
   So a joiner that hasn't sent a room packet yet (a lobby packet; its acks don't count) is never dropped in the first
   JOINER_GRACE_MS after the accept. Once it sends one, or the grace is over, the JOINER_SILENT_MS rule applies: a
   joiner whose game hangs or dies while it loads is dropped after 30 s.
   A friend's game stalled for ~30 s after the accept, sent one room packet,
   and stalled again; dropped 6 s later although ZeroTier still heard its PC every few seconds. Online, a joiner whose
   PC zt.c heard within MEMBER_ALIVE_MS has a stalled game, not a lost connection: it is kept until its game has been
   quiet for JOINER_STALLED_MS. One whose ZeroTier frames stopped too still goes after JOINER_SILENT_MS. */
#define JOINER_DROPPED_MSG "YQDROP"
#define JOINER_GRACE_MS 30000
#define JOINER_SILENT_MS 6000
#define JOINER_STALLED_MS 30000
#define MEMBER_ALIVE_MS 5000
static void lobby_build(unsigned char* p, unsigned cmd, const char* name, const wchar_t* text);
static unsigned chat_room_id(void);
static void put_lobby(uint32_t from, unsigned cmd, const char* name, const wchar_t* text);
#define MAX_JOINERS 8
static struct { uint32_t addr; uint16_t port; char name[16]; DWORD heard; DWORD accepted; int inRoom; int stallSaid; } g_joiners[MAX_JOINERS];
static int g_njoiners;
static struct { uint32_t addr; char name[16]; } g_asking[MAX_JOINERS];   /* asked to join (cmd 6), not answered yet */
static int g_nasking;
static char g_lostNames[4][16];
static DWORD g_lostAt[4];
static DWORD g_lastNetCall;
static SOCKET g_lobbyRecvSock = INVALID_SOCKET;
static struct { unsigned char data[476]; uint32_t addr; uint16_t port; } g_inject[4];
static int g_ninject;

static int joiner_find(uint32_t addr)
{
	for (int i = 0; i < g_njoiners; i++) if (g_joiners[i].addr == addr) return i;
	return -1;
}

static void joiner_drop(int i)
{
	g_joiners[i] = g_joiners[--g_njoiners];
}

static void joiners_send(uint32_t dst, const char* buf, int len)
{
	int const cmd = lobby_cmd(buf, len);
	if (cmd == 7 && dst && joiner_find(dst) < 0 && g_njoiners < MAX_JOINERS) {
		int k = g_njoiners++;
		g_joiners[k].addr = dst;
		g_joiners[k].port = htons(5000);
		strcpy(g_joiners[k].name, "A player");
		for (int a = 0; a < g_nasking; a++)
			if (g_asking[a].addr == dst) { memcpy(g_joiners[k].name, g_asking[a].name, 16); break; }
		g_joiners[k].heard = g_joiners[k].accepted = GetTickCount();
		g_joiners[k].inRoom = 0;
		g_joiners[k].stallSaid = 0;
	}
	else if (cmd == 8 && lobby_removed(buf, len)) {
		int i = joiner_find(dst);
		if (i >= 0) {
			joiner_drop(i);
			if (g_zt) zt_door_forget(ntohl(dst));   /* Removed from the room = asks at the door again */
		}
	}
	else if (cmd == 10 || cmd == 11) g_njoiners = g_nasking = 0;
}

static void joiners_recv(SOCKET s, uint32_t src, uint16_t port, const char* buf, int len)
{
	int const cmd = lobby_cmd(buf, len);
	if (cmd >= 0 && g_lobbyRecvSock != s) {
		int room = 1024 * 1024;   /* a terrain pack going out (packxfer.c, a quarter MB at a time) must not make the game's own sends wait */
		setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char*)&room, sizeof room);
		g_lobbyRecvSock = s;
	}
	if (cmd == 6 && src) {
		int a = 0;
		while (a < g_nasking && g_asking[a].addr != src) a++;
		if (a == g_nasking) { if (g_nasking < MAX_JOINERS) g_nasking++; else a = 0; }
		g_asking[a].addr = src;
		memset(g_asking[a].name, 0, 16);
		for (int i = 0; i < 15; i++) {   /* letters past 127 are kept: the sign-off must carry the name the game knows */
			unsigned char const c = (unsigned char)buf[24 + i];
			if (c < 32 || c == 127) break;
			g_asking[a].name[i] = (char)c;
		}
		if (!g_asking[a].name[0]) strcpy(g_asking[a].name, "A player");
	}
	int const i = joiner_find(src);
	if (i < 0) return;
	if (cmd == 10) { joiner_drop(i); return; }
	/* Cmd 0 (looking for games) and cmd 4 (the lobby's chat announce) are what a
	   game on the lobby screen sends, never a room member. A joiner that left while we missed its sign-off sits there
	   and sends them, which kept it heard: a ghost row for good and no Start Game. The player queries and answers
	   (cmd 2 / 3) must go on counting: while a box of ours holds the host's menu up, the room's options and their acks
	   stop and those are all a live joiner is heard by (test 80 dropped its joiner behind the Remove box without). */
	if (cmd == 0 || cmd == 4) return;
	if (cmd >= 0 && cmd != 6 && !g_joiners[i].inRoom) {   /* a resent join request is not room traffic */
		g_joiners[i].inRoom = 1;
		DWORD const t = GetTickCount() - g_joiners[i].accepted;
		if (t > JOINER_SILENT_MS) logf_("lobby: a joiner's first room packet came %lu ms after the accept (kept by the grace)", (unsigned long)t);
	}
	if (g_joiners[i].stallSaid) {
		g_joiners[i].stallSaid = 0;
		logf_("lobby: the joiner's game is back after %lu ms without a packet", (unsigned long)(GetTickCount() - g_joiners[i].heard));
	}
	g_joiners[i].heard = GetTickCount();
	g_joiners[i].port = port;
}

/* LAN, our game joined a room: the game never times its host out, so a
   joiner that stops hearing the host (lost connection, a one-way block, the host's PC gone) sat on in a dead room.
   The host broadcasts its game every ~1 s and repeats its options every ~2 s, so a host not heard from for
   HOST_SILENT_MS is gone: we hand the game the host's sign-off it never got (as for JOINER_DROPPED_MSG; that takes it
   back to the lobby, and the game's own sign-off then tells a host that can still hear us) and our Phobos says "Lost
   contact with the host.". A gap in the game's own network calls restarts the count, as for silent joiners.
   Online too. zt.c's member timeout only catches a host whose whole process went
   quiet; a host whose game hangs while its network thread lives on keeps sending keepalives, and for 60 s after a
   match that timeout is 3 hours. The game's own packets stop either way, so online we leave the room the way zt_left
   does (host_left's notice, then the sign-off through the relay). */
#define HOST_SILENT_MS 8000
static void host_silent_online(uint32_t host)
{
	uint32_t const v = ntohl(host);
	if (!v || (uint32_t)InterlockedCompareExchange((volatile LONG*)&g_roomHost, 0, (LONG)v) != v) return;   /* zt_left may race us */
	char name[16];
	memcpy(name, g_roomHostName, sizeof name);
	logf_("zt: the host of our room went silent (its game stopped sending)");
	zt_notice(ZT_NOTICE_HOST_LEFT, "Lost contact with the host.");
	if (g_lobbySock) put_lobby(v, 10, name, NULL);   /* the sign-off the host never sent */
}

static void host_silent_check(DWORD now, DWORD gap)
{
	if (!g_kickHost) return;
	if (gap > 1500) { g_kickHostHeard = now; return; }
	char env[16];
	DWORD limit = HOST_SILENT_MS;
	if (GetEnvironmentVariableA("YRQOL_TEST_HOST_SILENT_MS", env, sizeof env) > 0) limit = (DWORD)atoi(env);
	if (now - g_kickHostHeard <= limit) return;
	uint32_t const host = g_kickHost;
	g_kickHost = g_kickAsked = 0;
	logf_("lobby: the host went silent: leaving its room");
	if (g_zt) { host_silent_online(host); return; }
	zt_notice(ZT_NOTICE_HOST_LEFT, "Lost contact with the host.");
	if (g_ninject < 4 && g_lobbyRecvSock != INVALID_SOCKET) {
		lobby_build(g_inject[g_ninject].data, 10, g_kickHostName, NULL);
		g_inject[g_ninject].addr = host;
		g_inject[g_ninject].port = g_kickHostPort ? g_kickHostPort : htons(5000);
		g_ninject++;
		struct sockaddr_in me;   /* wake the game's socket so it reads the sign-off */
		int ml = sizeof me;
		if (getsockname(g_lobbyRecvSock, (struct sockaddr*)&me, &ml) == 0) {
			me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			sendto(g_lobbyRecvSock, "YQWAKE", 6, 0, (struct sockaddr*)&me, sizeof me);
		}
	}
}

static void joiners_check(void)
{
	DWORD const now = GetTickCount();
	DWORD const prev = g_lastNetCall;
	DWORD const gap = now - prev;
	g_lastNetCall = now;
	/* Always logged (no YRQOL_NETLOG needed), while we host or are in a room,
	   so a player's log tells a stalled game from lost packets. */
	if (prev && gap > 3000 && (g_njoiners || g_kickHost || g_roomHost))
		logf_("net: our game didn't call the network for %lu ms", (unsigned long)gap);
	{   /* the room as the map transfer (mapxfer.c) may use it: our room's host, or the players of the room we host */
		uint32_t addrs[MAX_JOINERS];
		uint16_t ports[MAX_JOINERS];
		for (int i = 0; i < g_njoiners; i++) { addrs[i] = g_joiners[i].addr; ports[i] = g_joiners[i].port; }
		mx_room(g_kickHost, g_kickHostPort, addrs, ports, g_njoiners);
	}
	host_silent_check(now, gap);
	if (!g_njoiners) return;
	if (gap > 1500) {   /* the game wasn't listening: nobody's silence counts from that gap */
		for (int i = 0; i < g_njoiners; i++) g_joiners[i].heard = now;
		return;
	}
	char env[16];
	DWORD limit = JOINER_SILENT_MS;
	if (GetEnvironmentVariableA("YRQOL_TEST_JOINER_SILENT_MS", env, sizeof env) > 0) limit = (DWORD)atoi(env);
	DWORD stalled = JOINER_STALLED_MS;
	if (GetEnvironmentVariableA("YRQOL_TEST_JOINER_STALLED_MS", env, sizeof env) > 0) stalled = (DWORD)atoi(env);
	for (int i = g_njoiners - 1; i >= 0; i--) {
		DWORD const quiet = now - g_joiners[i].heard;
		if (quiet <= limit) continue;
		if (!g_joiners[i].inRoom && now - g_joiners[i].accepted <= JOINER_GRACE_MS) continue;   /* still building its Join screen */
		long const pcHeard = g_zt ? zt_member_heard_ms(ntohl(g_joiners[i].addr)) : -1;
		if (pcHeard >= 0 && pcHeard <= MEMBER_ALIVE_MS && quiet <= stalled) {   /* its PC is there: its game stalls */
			if (!g_joiners[i].stallSaid) {
				g_joiners[i].stallSaid = 1;
				logf_("lobby: a joiner's game has sent nothing for %lu ms, but ZeroTier still hears its PC: kept up to %lu ms",
					(unsigned long)quiet, (unsigned long)stalled);
			}
			continue;
		}
		uint32_t const addr = g_joiners[i].addr;
		uint16_t const port = g_joiners[i].port;
		char name[16];
		memcpy(name, g_joiners[i].name, 16);
		joiner_drop(i);
		logf_("lobby: a joiner went silent: dropped from our room (its game quiet %lu ms, its PC %s)", (unsigned long)quiet,
			pcHeard < 0 ? "not a ZeroTier member" : pcHeard <= MEMBER_ALIVE_MS ? "still heard" : "quiet too");
		int k = 0;
		for (int j = 1; j < 4; j++) if (g_lostAt[j] < g_lostAt[k]) k = j;
		memcpy(g_lostNames[k], name, 16);
		g_lostAt[k] = now ? now : 1;
		if (g_zt) {
			if (g_lobbySock) {
				put_lobby(ntohl(addr), 10, name, NULL);
				zt_send(ntohl(addr), g_lobbySock, ntohs(port), JOINER_DROPPED_MSG, 6);
			}
		} else {
			if (g_lobbyRecvSock != INVALID_SOCKET) {
				struct sockaddr_in to = { 0 };
				to.sin_family = AF_INET;
				to.sin_addr.s_addr = addr;
				to.sin_port = port;
				if (g_peerPort && (ntohl(addr) >> 24) == 127) to.sin_port = htons(g_peerPort);   /* the netpeer (see yq_sendto) */
				sendto(g_lobbyRecvSock, JOINER_DROPPED_MSG, 6, 0, (struct sockaddr*)&to, sizeof to);
			}
		}
		if (!g_zt && g_ninject < 4 && g_lobbyRecvSock != INVALID_SOCKET) {
			lobby_build(g_inject[g_ninject].data, 10, name, NULL);
			g_inject[g_ninject].addr = addr;
			g_inject[g_ninject].port = port;
			g_ninject++;
			struct sockaddr_in me;   /* wake the game's socket so it reads the sign-off */
			int ml = sizeof me;
			if (getsockname(g_lobbyRecvSock, (struct sockaddr*)&me, &ml) == 0) {
				me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
				sendto(g_lobbyRecvSock, "YQWAKE", 6, 0, (struct sockaddr*)&me, sizeof me);
			}
		}
	}
}

/* Joiner side of JOINER_DROPPED_MSG: from the host of the room we're in (src as the game sees it) = that host dropped
   us for silence. 1 = hand the game the host's sign-off, which takes it back to the lobby. */
static void host_left(const char* text);
static int lost_host_packet(uint32_t src)
{
	if (!src || src != g_kickHost) return 0;
	g_kickHost = g_kickAsked = 0;
	logf_("lobby: the host dropped us from its room (it stopped hearing us)");
	if (g_zt && g_roomHost == ntohl(src)) host_left("Lost contact with the host.");
	else zt_notice(ZT_NOTICE_HOST_LEFT, "Lost contact with the host.");
	return 1;
}

/* The name a player of the room we host joined with, by its address as the game knows it (the map transfer's room
   lines, NetMapDownload.cpp). 1 = found. The game's thread, as the list itself. */
__declspec(dllexport) int __cdecl YRQoL_Net_JoinerName(unsigned addr, char* out, int size)
{
	if (!out || size <= 0) return 0;
	out[0] = 0;
	for (int i = 0; i < g_njoiners; i++)
		if (g_joiners[i].addr == addr) {
			strncpy(out, g_joiners[i].name, (size_t)size - 1);
			out[size - 1] = 0;
			return 1;
		}
	return 0;
}

/* 1 when NAME was dropped from our room for silence in the last 30 s (taken once): our Phobos words its room line. */
__declspec(dllexport) int __cdecl YRQoL_Net_TakeLostJoiner(const char* name)
{
	if (!name) return 0;
	for (int k = 0; k < 4; k++)
		if (g_lostAt[k] && GetTickCount() - g_lostAt[k] < 30000 && name_is(g_lostNames[k], name)) {
			g_lostAt[k] = 0;
			return 1;
		}
	return 0;
}

/* ---- match peers (savexfer.c) ----
   The players of the running match, learned from the game's own traffic: every address the game sends a match packet
   to (its private connections: neither the lobby's magic 0x1236 nor 0xCDEF at offset 4, and longer than an ack).
   While a match runs or waits for a player the game sends to each of them at least once a second, so an entry older
   than MPEER_FRESH_MS is a player the game has given up (dropped, left) or a match that is over. A player the match
   still WAITS for stays in the table: the game keeps calling them. The save transfer talks only to these addresses,
   through the socket the game itself uses for them. */
#define MAX_MPEERS 8
#define MPEER_FRESH_MS 20000
static struct { uint32_t addr; uint16_t port, srcSock; SOCKET s; DWORD at, heardAt; } g_mpeers[MAX_MPEERS];   /* addr, port: network order */

/* 1 = this entry is current. `at` is GetTickCount() | 1 (0 = empty), so an entry noted in this very tick can lie one
   millisecond in the future: without the +1 it looked 49 days old for the rest of that tick, and the first datagram
   after it was noted (a save's offer from the PC a restarted game had just named) was dropped (test 71, 2026-11-27). */
static int mpeer_fresh(DWORD at, DWORD now)
{
	return at && (DWORD)(now - at + 1) <= MPEER_FRESH_MS + 1;
}

static int match_packet(const char* buf, int len)
{
	unsigned short magic;
	if (len <= 20) return 0;
	magic = *(const unsigned short*)(buf + 4);
	return magic != 0x1236 && magic != 0xCDEF;
}

static void mpeer_note(SOCKET s, uint32_t addr, uint16_t port, uint16_t srcSock)
{
	int slot = -1;
	DWORD now = GetTickCount() | 1;
	if (addr == INADDR_BROADCAST || addr == 0) return;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS; i++) {
		if (g_mpeers[i].at && g_mpeers[i].addr == addr) { slot = i; break; }
		if (slot < 0 && !mpeer_fresh(g_mpeers[i].at, now)) slot = i;
	}
	int fresh = 0;
	if (slot >= 0) {
		fresh = !(g_mpeers[slot].addr == addr && mpeer_fresh(g_mpeers[slot].at, now));
		if (fresh) g_mpeers[slot].heardAt = 0;
		g_mpeers[slot].addr = addr;
		g_mpeers[slot].port = port;
		g_mpeers[slot].srcSock = srcSock;
		g_mpeers[slot].s = s;
		g_mpeers[slot].at = now;
	}
	LeaveCriticalSection(&g_lock);
	if (fresh && g_log) {   /* test log only: who the save transfer may talk to, and since when */
		struct in_addr a;
		a.s_addr = addr;
		logf_("match: %s:%u is a player this game calls now", inet_ntoa(a), ntohs(port));
	}
}

static int sx_peers_cb(uint32_t* out, int max)
{
	int n = 0;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS && n < max; i++)
		if (mpeer_fresh(g_mpeers[i].at, now)) out[n++] = g_mpeers[i].addr;
	LeaveCriticalSection(&g_lock);
	return n;
}

static int sx_is_peer_cb(uint32_t addr)
{
	int found = 0;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS; i++)
		if (g_mpeers[i].addr == addr && mpeer_fresh(g_mpeers[i].at, now)) found = 1;
	LeaveCriticalSection(&g_lock);
	return found;
}

/* A player who answers about a save is still there: the PC that holds the match for a transfer sends that player no
   match packets meanwhile. Only an entry that is still current is kept so (a stale one stays stale), and only by what
   the player sends us, never by what we send: a player who is gone must grow stale (fresh-eyes review). */
static void sx_heard_cb(uint32_t addr)
{
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS; i++)
		if (g_mpeers[i].addr == addr && mpeer_fresh(g_mpeers[i].at, now)) g_mpeers[i].at = now | 1;
	LeaveCriticalSection(&g_lock);
}

/* A game that was started again has no match peers; the one PC it expects its save from (savexfer.c checks the
   address and the time window) becomes one here, reached the way its datagram came in. */
static void sx_learn_cb(uint32_t addr, const sx_via* via)
{
	mpeer_note((SOCKET)via->s, addr, via->port, via->srcSock);
}

/* A match packet came in from this address (a rejoin is asked for a house whose packets
   have stopped, not for "the house the dialog names"). */
static void mpeer_heard(uint32_t addr, const char* buf, int len)
{
	if (!match_packet(buf, len)) return;
	DWORD now = GetTickCount() | 1;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS; i++)
		if (g_mpeers[i].at && g_mpeers[i].addr == addr) g_mpeers[i].heardAt = now;
	LeaveCriticalSection(&g_lock);
}

/* How long since this player of the match last sent us a match packet, in ms; -1 = not a player this game calls;
   0x7FFFFFFF = never heard. */
__declspec(dllexport) int __cdecl YRQoL_Net_PeerSilentMs(unsigned addr)
{
	int r = -1;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS; i++)
		if (g_mpeers[i].addr == addr && mpeer_fresh(g_mpeers[i].at, now)) {
			DWORD h = g_mpeers[i].heardAt, d = now - h;
			if (!h) d = 0x7FFFFFFF;
			else if (d > 0x7FFFFFFF) d = 0;   /* noted in this very tick (heardAt is GetTickCount() | 1) */
			r = (int)d;
		}
	LeaveCriticalSection(&g_lock);
	return r;
}

/* The one answer savexfer gives to an address that is not a match peer (3b-1: "dropped" / "ended"), back the way the
   ask came in. */
static int sx_reply_cb(uint32_t addr, const sx_via* via, const void* data, int len)
{
	if (!via) return -1;
	if (g_zt) return zt_send(ntohl(addr), via->srcSock, ntohs(via->port), (const char*)data, len);
	if (!via->s || !is_ipx((SOCKET)via->s)) return -1;
	struct sockaddr_in in = { 0 };
	in.sin_family = AF_INET;
	in.sin_port = via->port;
	in.sin_addr.s_addr = addr;
	return sendto((SOCKET)via->s, (const char*)data, len, 0, (struct sockaddr*)&in, sizeof in) == len ? 0 : -1;
}

/* A restarted game's ask (3b-1) to a PC of its match file: through the game's own socket (the one bound to a port:
   every player uses the same, as the game assumes), to that port on the address. Online
   the same port goes through the room's network, which the restarted game took up again (YRQoL_Net_RejoinRoom). */
static int sx_send_any_cb(uint32_t addr, const void* data, int len)
{
	SOCKET s = INVALID_SOCKET;
	unsigned short port = 0;
	if (!addr || addr == INADDR_BROADCAST) return -1;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_IPX && s == INVALID_SOCKET; i++) {
		struct sockaddr_in me;
		int ml = sizeof me;
		if (g_ipx[i] != INVALID_SOCKET && getsockname(g_ipx[i], (struct sockaddr*)&me, &ml) == 0 && me.sin_port) {
			s = g_ipx[i];
			port = me.sin_port;
		}
	}
	LeaveCriticalSection(&g_lock);
	if (s == INVALID_SOCKET) return -1;
	if (g_zt) {
		/* -2 = not yet: the room's network is still coming up, or that player is not a member again yet (a joiner
		   hears the member list from the host a few seconds after taking up the room); the ask waits for it */
		if (zt_state() < 3 || !zt_member_node(ntohl(addr))) return -2;
		return zt_send(ntohl(addr), ntohs(port), ntohs(port), (const char*)data, len);
	}
	struct sockaddr_in in = { 0 };
	in.sin_family = AF_INET;
	in.sin_port = port;
	in.sin_addr.s_addr = addr;
	if (g_peerPort && (ntohl(addr) >> 24) == 127) in.sin_port = htons(g_peerPort);   /* the netpeer (see yq_sendto) */
	return sendto(s, (const char*)data, len, 0, (struct sockaddr*)&in, sizeof in) == len ? 0 : -1;
}

static int sx_send_cb(uint32_t addr, const void* data, int len)
{
	SOCKET s = INVALID_SOCKET;
	uint16_t port = 0, srcSock = 0;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_MPEERS; i++)
		if (g_mpeers[i].addr == addr && mpeer_fresh(g_mpeers[i].at, now)) {
			s = g_mpeers[i].s; port = g_mpeers[i].port; srcSock = g_mpeers[i].srcSock;
		}
	LeaveCriticalSection(&g_lock);
	if (s == INVALID_SOCKET) return -1;
	if (g_zt) return zt_send(ntohl(addr), srcSock, ntohs(port), (const char*)data, len);
	struct sockaddr_in in = { 0 };
	in.sin_family = AF_INET;
	in.sin_port = port;
	in.sin_addr.s_addr = addr;
	if (g_peerPort && (ntohl(addr) >> 24) == 127) in.sin_port = htons(g_peerPort);   /* the netpeer (see yq_sendto) */
	return sendto(s, (const char*)data, len, 0, (struct sockaddr*)&in, sizeof in) == len ? 0 : -1;
}

/* The map transfer (mapxfer.c): one datagram to a player of our room, through the room's own lobby socket (LAN: the
   socket the room's packets come in on; online: the game's lobby socket number through the room's network). */
static int mx_send_cb(uint32_t addr, uint16_t port, const void* data, int len)
{
	if (!addr || addr == INADDR_BROADCAST) return -1;
	if (g_zt) {
		unsigned short const me = g_lobbySock;
		if (!me) return -1;
		return zt_send(ntohl(addr), me, ntohs(port), (const char*)data, len);
	}
	SOCKET const s = g_lobbyRecvSock;
	if (s == INVALID_SOCKET || !is_ipx(s)) return -1;
	struct sockaddr_in in = { 0 };
	in.sin_family = AF_INET;
	in.sin_port = port;
	in.sin_addr.s_addr = addr;
	if (g_peerPort && (ntohl(addr) >> 24) == 127) in.sin_port = htons(g_peerPort);   /* the netpeer (see yq_sendto) */
	return sendto(s, (const char*)data, len, 0, (struct sockaddr*)&in, sizeof in) == len ? 0 : -1;
}

/* The terrain pack transfer (packxfer.c) on a LAN: the joiner has a socket and a thread of its own for it. Every datagram
   read from the game's socket makes Windows post the game's window another "there is more" message, and thousands a second
   leave the game no idle moment: it answered nothing in its room for 5 s and more, and was dropped (seen on two PCs). The
   joiner asks from this socket, so the host's answers come back to it (a firewall lets them in: they are answers); the host sends
   from the room's socket, whose port the joiner checks. Online the packets never pass the game's socket: as mx_send_cb. */
static SOCKET g_packSock = INVALID_SOCKET;
static DWORD WINAPI pack_reader(LPVOID unused)
{
	(void)unused;
	for (;;) {
		char f[2048];
		struct sockaddr_in in;
		int inlen = sizeof in;
		int const r = recvfrom(g_packSock, f, sizeof f, 0, (struct sockaddr*)&in, &inlen);
		if (r == SOCKET_ERROR) { Sleep(5); continue; }   /* e.g. the host's PC says nobody listens there */
		if (mx_is_ours(f, r) && ((unsigned char)f[4] >> 4) == MX_PACK_KIND) mx_packet(in.sin_addr.s_addr, in.sin_port, f, r);
	}
}

static int px_send_cb(uint32_t addr, uint16_t port, const void* data, int len)
{
	if (g_zt || !px_from_joiner(((const unsigned char*)data)[4] & 15)) return mx_send_cb(addr, port, data, len);
	if (!addr || addr == INADDR_BROADCAST) return -1;
	if (g_packSock == INVALID_SOCKET) {   /* the worker's thread or the game's (a stop): the first one makes it */
		static volatile LONG made;
		if (InterlockedCompareExchange(&made, 1, 0)) return -1;
		SOCKET const s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		struct sockaddr_in me = { 0 };
		int room = 2 * 1024 * 1024;
		me.sin_family = AF_INET;
		if (s == INVALID_SOCKET || bind(s, (struct sockaddr*)&me, sizeof me)) {
			if (s != INVALID_SOCKET) closesocket(s);
			logf_("pack: no socket for the download");
			made = 0;
			return -1;
		}
		setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&room, sizeof room);
		g_packSock = s;
		HANDLE const t = CreateThread(NULL, 0, pack_reader, NULL, 0, NULL);
		if (t) CloseHandle(t);
	}
	struct sockaddr_in in = { 0 };
	in.sin_family = AF_INET;
	in.sin_port = port;
	in.sin_addr.s_addr = addr;
	if (g_peerPort && (ntohl(addr) >> 24) == 127) in.sin_port = htons(g_peerPort);   /* the netpeer (see yq_sendto) */
	return sendto(g_packSock, (const char*)data, len, 0, (struct sockaddr*)&in, sizeof in) == len ? 0 : -1;
}

/* ---- the IPX functions ---- */
SOCKET WINAPI yq_socket(int af, int type, int protocol)
{
	if (af == AF_IPX && type == SOCK_DGRAM && protocol == NSPROTO_IPX) {
		SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
		if (s != INVALID_SOCKET) {
			track(s, 1);
			if (++g_ipxOpen == 1 && g_zt) {
				set_ident();
				zt_set_active(1);
			}
		}
		logf_("socket ipx -> %u", (unsigned)s);
		return s;
	}
	return socket(af, type, protocol);
}

int WINAPI yq_closesocket(SOCKET s)
{
	if (is_ipx(s)) {
		track(s, 0);
		logf_("close %u", (unsigned)s);
		EnterCriticalSection(&g_lock);   /* the players reached through this socket (savexfer.c must not use it again) */
		for (int i = 0; i < MAX_MPEERS; i++)
			if (g_mpeers[i].at && g_mpeers[i].s == s) memset(&g_mpeers[i], 0, sizeof g_mpeers[i]);
		LeaveCriticalSection(&g_lock);
		if (--g_ipxOpen == 0 && g_zt) {
			g_roomHost = g_joinAsked = 0;
			g_weHost = 0;
			EnterCriticalSection(&g_lock);
			memset(g_slots, 0, sizeof g_slots);
			memset(g_names, 0, sizeof g_names);
			LeaveCriticalSection(&g_lock);
			zt_set_active(0);
		}
	}
	return closesocket(s);
}

int WINAPI yq_bind(SOCKET s, const struct sockaddr* name, int namelen)
{
	if (is_ipx(s)) {
		const SOCKADDR_IPX_* ipx = (const SOCKADDR_IPX_*)name;
		if (namelen < 14 || ipx->sa_family != AF_IPX) { WSASetLastError(WSAEFAULT); return SOCKET_ERROR; }
		struct sockaddr_in in = { 0 };
		in.sin_family = AF_INET;
		in.sin_port = ipx->sa_socket;
		in.sin_addr.s_addr = htonl(g_zt ? INADDR_LOOPBACK : INADDR_ANY);   /* online: only our relay reaches it */
		int r = bind(s, (struct sockaddr*)&in, sizeof in);
		logf_("bind %u port %u -> %d (err %d)", (unsigned)s, ntohs(ipx->sa_socket), r, r ? WSAGetLastError() : 0);
		return r;
	}
	return bind(s, name, namelen);
}

int WINAPI yq_getsockname(SOCKET s, struct sockaddr* name, int* namelen)
{
	if (is_ipx(s)) {
		if (!namelen || *namelen < 14) { WSASetLastError(WSAEFAULT); return SOCKET_ERROR; }
		struct sockaddr_in in;
		int len = sizeof in;
		if (getsockname(s, (struct sockaddr*)&in, &len) == SOCKET_ERROR) return SOCKET_ERROR;
		SOCKADDR_IPX_* ipx = (SOCKADDR_IPX_*)name;
		memset(ipx, 0, 14);
		ipx->sa_family = AF_IPX;
		ipx->sa_nodenum[5] = 1;
		ipx->sa_socket = in.sin_port;
		*namelen = 14;
		return 0;
	}
	return getsockname(s, name, namelen);
}

int WINAPI yq_getsockopt(SOCKET s, int level, int optname, char* optval, int* optlen)
{
	if (level == NSPROTO_IPX) {
		if (optname == IPX_ADDRESS) {
			/* IPX_ADDRESS_DATA: adapternum, netnum[4], nodenum[6], wan, status, maxpkt, linkspeed */
			memset(optval, 0, 24);
			optval[13] = 1;                   /* nodenum 00:00:00:00:00:01 */
			optval[15] = 1;                   /* status: up */
			*(int*)(optval + 16) = 1470;      /* max packet */
			*(ULONG*)(optval + 20) = 1000000; /* link speed */
			return 0;
		}
		if (optname == IPX_MAX_ADAPTER_NUM) {
			*(int*)optval = 1;
			return 0;
		}
		return SOCKET_ERROR;
	}
	return getsockopt(s, level, optname, optval, optlen);
}

int WINAPI yq_setsockopt(SOCKET s, int level, int optname, const char* optval, int optlen)
{
	if (level == NSPROTO_IPX) {
		/* IPX packet type / filter options: accepted and ignored, as ipxemu does */
		if ((optname >= 0x4000 && optname <= 0x4009) || (optname >= 0x400B && optname <= 0x4010))
			return 0;
		return SOCKET_ERROR;
	}
	return setsockopt(s, level, optname, optval, optlen);
}

/* LAN: the game announces its rooms to 255.255.255.255, which Windows sends out on ONE connection (the best
   route). A PC with a second active connection (Wi-Fi beside the cable, a VPN, a virtual switch) can announce on
   the wrong one, and a friend on the other network never sees the room. So
   every broadcast also goes, as that network's own broadcast, to each other connected IPv4 network. The copies of
   those that loop back to us are dropped in yq_recvfrom: the game learns its own address from the one echo of the
   normal broadcast and must not meet itself under a second address. Asked of Windows at most every 5 s. */
#include <iphlpapi.h>
static struct { uint32_t addr, bcast; } g_extraNets[8];   /* network byte order */
static int g_extraCount;

static void extra_nets_refresh(void)
{
	static DWORD at;
	static int logged = -1;
	DWORD now = GetTickCount(), best = 0;
	if (at && now - at < 5000) return;
	at = now | 1;
	uint32_t mainNets[8], mainMasks[8];
	struct { uint32_t addr, bcast; } found[8];
	int mains = 0, n = 0;
	ULONG size = 16 * 1024, r = ERROR_BUFFER_OVERFLOW;
	IP_ADAPTER_ADDRESSES* list = NULL;
	if (GetBestInterface(INADDR_BROADCAST, &best) == NO_ERROR) {
		for (int tries = 0; tries < 3 && r == ERROR_BUFFER_OVERFLOW; tries++) {
			free(list);
			list = (IP_ADAPTER_ADDRESSES*)malloc(size);
			if (!list) break;
			r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, list, &size);
		}
	}
	if (list && r == NO_ERROR) {
		/* pass 0: the networks of the connection the normal broadcast uses; pass 1: every other connected network */
		for (int pass = 0; pass < 2; pass++)
			for (IP_ADAPTER_ADDRESSES* a = list; a; a = a->Next) {
				if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
				if ((a->IfIndex == best) != (pass == 0)) continue;
				for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u; u = u->Next) {
					if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
					if (u->OnLinkPrefixLength < 1 || u->OnLinkPrefixLength > 30) continue;
					uint32_t addr = ((struct sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr;
					uint32_t mask = htonl(0xFFFFFFFFu << (32 - u->OnLinkPrefixLength));
					if ((ntohl(addr) >> 24) == 127) continue;
					if (pass == 0) {
						if (mains < 8) { mainNets[mains] = addr & mask; mainMasks[mains++] = mask; }
						continue;
					}
					int known = 0;
					for (int i = 0; i < mains; i++) if ((addr & mainMasks[i]) == mainNets[i]) known = 1;
					for (int i = 0; i < n; i++) if (found[i].bcast == (addr | ~mask)) known = 1;
					if (!known && n < 8) { found[n].addr = addr; found[n++].bcast = addr | ~mask; }
				}
			}
	}
	free(list);
	EnterCriticalSection(&g_lock);
	memcpy(g_extraNets, found, sizeof g_extraNets);
	g_extraCount = n;
	LeaveCriticalSection(&g_lock);
	if (n != logged) {
		logged = n;
		logf_("lan: rooms are also announced on %d more network connection(s)", n);
		for (int i = 0; i < n; i++) {
			struct in_addr b; b.s_addr = found[i].bcast;
			logf_("lan:   %s", inet_ntoa(b));
		}
	}
}

/* 1 = a packet from one of our own extra addresses: the echo of an extra announcement. */
static int extra_nets_echo(uint32_t from)
{
	int mine = 0;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < g_extraCount; i++) if (g_extraNets[i].addr == from) mine = 1;
	LeaveCriticalSection(&g_lock);
	return mine;
}

int WINAPI yq_sendto(SOCKET s, const char* buf, int len, int flags, const struct sockaddr* to, int tolen)
{
	if (is_ipx(s)) {
		const SOCKADDR_IPX_* ipx = (const SOCKADDR_IPX_*)to;
		if (tolen < 14) { WSASetLastError(WSAEFAULT); return SOCKET_ERROR; }
		if (ipx->sa_family != AF_IPX) { WSASetLastError(WSAEAFNOSUPPORT); return SOCKET_ERROR; }
		struct sockaddr_in in = { 0 };
		in.sin_family = AF_INET;
		in.sin_port = ipx->sa_socket;
		memcpy(&in.sin_addr, ipx->sa_nodenum, 4);
		rematch_packet(1, NULL, buf, len);
		kick_follow_send(in.sin_addr.s_addr, buf, len);
		joiners_send(in.sin_addr.s_addr, buf, len);
		joiners_check();
		if (lobby_cmd(buf, len) == 23) mx_options_sent(buf + 67, len - 67);   /* the map our room offers (hosting) */
		if (g_zt) {
			struct sockaddr_in me;
			int ml = sizeof me;
			unsigned short srcSock = getsockname(s, (struct sockaddr*)&me, &ml) == 0 ? ntohs(me.sin_port) : 0;
			uint32_t dst = ntohl(in.sin_addr.s_addr);
			if (match_packet(buf, len)) mpeer_note(s, in.sin_addr.s_addr, ipx->sa_socket, srcSock);
			if (len == 475 && *(const unsigned short*)(buf + 4) == 0x1236) {   /* a lobby packet */
				g_lobbySock = srcSock;
				unsigned cmd = *(const unsigned*)(buf + 20);
				/* In-match chat (cmd 12) and the Drop vote use the lobby format
				   too, so a lobby packet sent while match packets are still going out doesn't mean the game is back in
				   the lobby. The screens send no match packets, so the first lobby packet 3 s after the match counts. */
				if (GetTickCount() - g_matchAt >= 3000) zt_lobby_activity();
				else if (cmd == 12) logf_("zt: chat line in a match (still in the match)");
				if (cmd == 6) { g_joinAsked = dst; g_weHost = 0; }             /* asks to join dst's room */
				else if (cmd == 22) { g_weHost = 1; room_packet(0, buf, len); }   /* our room's slots (we host) */
				else if (cmd == 10 && g_roomHost) { g_roomHost = 0; logf_("zt: we left the room"); }
			}
			else if (len > 20) {                                              /* not a lobby packet or an ack */
				g_matchAt = GetTickCount();
				zt_match_activity();
			}
			int r = zt_send(dst, srcSock, ntohs(ipx->sa_socket), buf, len);
			if (g_log) {
				static char h[2 * 1500 + 8];
				hex(h, sizeof h, buf, len);
				logf_("zt send %s:%u len %d%s -> %s  %s", inet_ntoa(in.sin_addr), ntohs(in.sin_port), len,
					dst == ZT_BROADCAST ? " (broadcast)" : "", r == 0 ? "ok" : "no member", h);
			}
			return len;   /* datagram semantics: a send to nobody is not an error */
		}
		/* The game sends every reply to the sender's node on its own socket number (5000): it assumes all players
		   use the same socket. In netpeer test mode the only player at 127.x is the netpeer, so loopback traffic
		   goes to its port. (The game addresses itself by its LAN address, never 127.x.) */
		if (match_packet(buf, len)) mpeer_note(s, in.sin_addr.s_addr, ipx->sa_socket, 0);
		if (g_peerPort && (ntohl(in.sin_addr.s_addr) >> 24) == 127)
			in.sin_port = htons(g_peerPort);
		int r = sendto(s, buf, len, flags, (struct sockaddr*)&in, sizeof in);
		const int broadcast = in.sin_addr.s_addr == INADDR_BROADCAST;
		if (g_log) {
			static char h[2 * 1500 + 8];
			hex(h, sizeof h, buf, len);
			logf_("send %s:%u len %d%s -> %d  %s", inet_ntoa(in.sin_addr), ntohs(in.sin_port), len,
				broadcast ? " (broadcast)" : "", r, h);
		}
		if (broadcast && g_peerPort) {
			struct sockaddr_in peer = { 0 };
			peer.sin_family = AF_INET;
			peer.sin_port = htons(g_peerPort);
			peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			sendto(s, buf, len, flags, (struct sockaddr*)&peer, sizeof peer);
		}
		if (broadcast) {
			struct sockaddr_in more[8];
			int n, i;
			extra_nets_refresh();
			EnterCriticalSection(&g_lock);
			n = g_extraCount;
			for (i = 0; i < n; i++) { more[i] = in; more[i].sin_addr.s_addr = g_extraNets[i].bcast; }
			LeaveCriticalSection(&g_lock);
			for (i = 0; i < n; i++) {
				int x = sendto(s, buf, len, flags, (struct sockaddr*)&more[i], sizeof more[i]);
				if (r == SOCKET_ERROR && x != SOCKET_ERROR) r = x;   /* it went out somewhere */
			}
		}
		return r;
	}
	return sendto(s, buf, len, flags, to, tolen);
}

/* A chat line (cmd 12) whose wide text at [68, 292) holds no zero. Our
   Phobos filters and shows that text in place on the game's buffer (RoomReady.cpp, MessageHistory.cpp), so with no
   end it would read, and the word filter write, past the field. The game itself only ever sends terminated text. */
static int chat_unterminated(const char* buf, int len)
{
	if (lobby_cmd(buf, len) != 12) return 0;
	for (int i = 68; i < 292; i += 2)
		if (buf[i] == 0 && buf[i + 1] == 0) return 0;
	return 1;
}

/* Our game hosting: the game takes a member's own row settings (cmd 24: side,
   colour, start, team), its room texts (cmd 23: has the map, ready) and its sign-off (cmd 10) for whichever player
   the NAME in the packet says (0x5E0D1C / 0x5E0CB4 look the name up, not the sender), so a modified client could
   change another player's row, mark them ready or sign them out. We know each joiner's name from its join request
   (cmd 6) and its address, so such a packet is dropped when it names a joiner at another address, or comes from a
   joiner's address under a name no joiner there uses (two games behind one address each keep their own name). */
static void lobby_name(char out[16], const char* buf)
{
	memset(out, 0, 16);
	for (int i = 0; i < 15; i++) {   /* as joiners_recv takes it from cmd 6 */
		unsigned char const c = (unsigned char)buf[24 + i];
		if (c < 32 || c == 127) break;
		out[i] = (char)c;
	}
}

/* Our game hosting online: a player we removed from the room stays a session member until it is let in again (its
   join request has to reach the door, zt_door_join), but a modified client could go on posting chat lines and room
   packets. Only what a game on the lobby screen sends gets through: looking for games (0), the player queries and
   answers (2 / 3), the lobby's chat announce (4), a join request (6), a sign-off (10), and acks (20 bytes or less). */
static int held_packet(uint32_t src, const char* buf, int len)
{
	int const cmd = lobby_cmd(buf, len);
	if (cmd == 0 || cmd == 2 || cmd == 3 || cmd == 4 || cmd == 6 || cmd == 10 || (cmd < 0 && len <= 20)) return 0;
	if (!src || !zt_door_held(ntohl(src))) return 0;
	static DWORD said;
	if (GetTickCount() - said > 5000) {
		said = GetTickCount();
		struct in_addr ia;
		ia.s_addr = src;
		logf_("lobby: %s %d from %s, removed from the room, ignored", cmd >= 0 ? "cmd" : "packet of length", cmd >= 0 ? cmd : len, inet_ntoa(ia));
	}
	return 1;
}

/* Our game joining: the same packets reach a joiner's game, which also goes by the NAME, so a member could sign the
   host (or another player) out on our screen. In a room only the host's address may name another player; anyone
   else only themselves: never the host's name, never a name the host's member list gives another address, and
   online never a name other than the one the list gives its own address. */
static int joiner_name_spoof(uint32_t src, const char* name)
{
	if (!g_kickHost || src == g_kickHost) return 0;
	if (name_is(g_kickHostName, name)) return 1;
	uint32_t const v = ntohl(src);
	int bad = 0;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_NAMES && !bad; i++) {
		if (!g_names[i].name[0]) continue;
		int const same = name_is(g_names[i].name, name);
		if (g_names[i].vaddr == v ? !same : same) bad = 1;
	}
	LeaveCriticalSection(&g_lock);
	return bad;
}

static int room_name_spoof(uint32_t src, const char* buf, int len)
{
	int const cmd = lobby_cmd(buf, len);
	if ((cmd != 23 && cmd != 24 && cmd != 10) || !src) return 0;
	if (!g_njoiners) {
		char nm[16];
		lobby_name(nm, buf);
		if (!joiner_name_spoof(src, nm)) return 0;
		static DWORD saidJ;
		if (GetTickCount() - saidJ > 5000) {
			saidJ = GetTickCount();
			struct in_addr ia;
			ia.s_addr = src;
			if (zt_log_ok(1)) logf_("lobby: cmd %d from %s names another player (%s), not our host, ignored", cmd, inet_ntoa(ia), nm);
		}
		return 1;
	}
	char name[16];
	lobby_name(name, buf);
	int named = 0, namedHere = 0, fromJoiner = 0, placeholder = 0;
	for (int i = 0; i < g_njoiners; i++) {
		int const same = strcmp(g_joiners[i].name, name) == 0;
		int const here = g_joiners[i].addr == src;
		named |= same;
		namedHere |= same && here;
		fromJoiner |= here;
		placeholder |= here && strcmp(g_joiners[i].name, "A player") == 0;   /* its join request was not seen */
	}
	if (namedHere) return 0;
	if (!named && (!fromJoiner || placeholder)) return 0;
	static DWORD said;
	if (GetTickCount() - said > 5000) {
		said = GetTickCount();
		struct in_addr ia;
		ia.s_addr = src;
		if (zt_log_ok(1)) logf_("lobby: cmd %d from %s names another player (%s), ignored", cmd, inet_ntoa(ia), name);
	}
	return 1;
}

/* Our game joining: a joiner's game leaves its room on any cmd 8 (0x5E09B2 does
   not check who sent it), so a modified client in the room could throw another joiner out. In a room (cmd 7 from the
   host we asked) only that host's cmd 8 gets through; before it, only the host we asked may turn us away (the join
   refusals, reason 0 / 1). LAN and online alike: g_kickHost / g_kickAsked hold the address as recvfrom gives it. */
static int room_removal_spoof(uint32_t src, const char* buf, int len)
{
	if (lobby_cmd(buf, len) != 8) return 0;
	uint32_t const host = g_kickHost ? g_kickHost : g_kickAsked;
	if (!host || src == host) return 0;
	static DWORD said;
	if (GetTickCount() - said > 5000) {
		said = GetTickCount();
		struct in_addr ia;
		ia.s_addr = src;
		if (zt_log_ok(1)) logf_("lobby: removal from %s, not our room's host, ignored", inet_ntoa(ia));
	}
	return 1;
}

/* Room texts (cmd 23) only the room's host sends. The game's decoder (0x5E3D10) takes them from any member and reads
   every text it has no tag for as the room's options, whatever the text starts with, so another member could change
   the mode, the map or the settings on a joiner's screen just before the start: a match that drifts apart. A joiner's
   own game sends only its answers K (has the map / mode) and A (ready), to every player; those pass here, and any
   other text (options, whole or in "BLO1," pieces, and every other tag) has to come from the host.
   The host's game-mode text (a cmd 23 room text "BLM1,<number>,<SHA-256>,<name>", our Phobos's
   CustomModes.cpp) tells a joiner which pack the options' mode number means: another member could name another pack the
   joiner has, and the joiner would map the host's number to it and play a different mode. The map's text ("BLF1,<SHA-256>,<length>,<file>", NetMapDownload.cpp)
   says which file a joiner may download, and "BLT1,<id>,<name>,<file>" (TerrainPack.cpp) which terrain pack the map is played with, so
   they are held to the same rule. Only the address of our
   room's host may send one; with no room followed (hosting, or not in a room) nobody may. The text is at wire +67
   (packet +0x2F). */
#define ROOM_MODE_TAG "BLM1,"
#define ROOM_MAP_TAG "BLF1,"
static int room_mode_text_spoof(uint32_t src, const char* buf, int len)
{
	if (lobby_cmd(buf, len) != 23) return 0;
	if (buf[67] == 'K' || buf[67] == 'A') return 0;
	int const map = !memcmp(buf + 67, ROOM_MAP_TAG, sizeof ROOM_MAP_TAG - 1);
	int const mode = !memcmp(buf + 67, ROOM_MODE_TAG, sizeof ROOM_MODE_TAG - 1);
	if (src && src == g_kickHost) return 0;
	static DWORD said;
	if (GetTickCount() - said > 5000) {
		said = GetTickCount();
		struct in_addr ia;
		ia.s_addr = src;
		if (zt_log_ok(1)) logf_("lobby: %s text from %s, not our room's host, ignored", map ? "map" : mode ? "game-mode" : "options", inet_ntoa(ia));
	}
	return 1;
}

/* At most CHAT_RATE_N chat lines (cmd 12) per CHAT_RATE_MS from one sender
   address; the rest are dropped, and logged once per burst. Every line shown is run through the word filter (twice:
   room and match each have two hooks), so a flood of crafted lines could stall a PC's menu or, in a match, its
   frames and with lockstep everyone's. A person typing never sends this fast; the host's countdown sends one line a
   second. Our own "Battle Lab" lines (FAKE_CHAT_SENDER) are never limited. */
#define CHAT_RATE_N 3
#define CHAT_RATE_MS 2000u
static int chat_flood(uint32_t addr, const char* buf, int len)
{
	static struct { uint32_t addr; DWORD t[CHAT_RATE_N]; int next, logged; DWORD used; } senders[16];
	if (lobby_cmd(buf, len) != 12 || ntohl(addr) == FAKE_CHAT_SENDER) return 0;
	DWORD const now = GetTickCount();
	int slot = -1, oldest = 0;   /* the sender's row, else a free row or the one heard from longest ago */
	for (int i = 0; i < 16; i++) {
		if (senders[i].used && senders[i].addr == addr) { slot = i; break; }
		if (senders[oldest].used && (!senders[i].used || now - senders[i].used > now - senders[oldest].used)) oldest = i;
	}
	if (slot < 0) {
		slot = oldest;
		memset(&senders[slot], 0, sizeof senders[slot]);
		senders[slot].addr = addr;
	}
	senders[slot].used = now ? now : 1;
	/* t[next] is the oldest of the last CHAT_RATE_N lines let through (0 = none yet) */
	DWORD const t0 = senders[slot].t[senders[slot].next];
	if (t0 && now - t0 < CHAT_RATE_MS) {
		if (!senders[slot].logged) {
			struct in_addr a;
			a.s_addr = addr;
			if (zt_log_ok(1)) logf_("chat lines from %s dropped: more than %d in %u s", inet_ntoa(a), CHAT_RATE_N, CHAT_RATE_MS / 1000);
			senders[slot].logged = 1;
		}
		return 1;
	}
	senders[slot].t[senders[slot].next] = now ? now : 1;
	senders[slot].next = (senders[slot].next + 1) % CHAT_RATE_N;
	senders[slot].logged = 0;
	return 0;
}

int WINAPI yq_recvfrom(SOCKET s, char* buf, int len, int flags, struct sockaddr* from, int* fromlen)
{
	if (is_ipx(s) && from && fromlen) {
		if (*fromlen < 14) { WSASetLastError(WSAEFAULT); return SOCKET_ERROR; }
		struct sockaddr_in in;
		int inlen = sizeof in;
		int r;
		joiners_check();
		if (s == g_lobbyRecvSock && g_ninject > 0) {   /* a sign-off a silent joiner never sent (LAN) */
			r = len < 475 ? len : 475;
			memcpy(buf, g_inject[0].data, r);
			SOCKADDR_IPX_* ipx = (SOCKADDR_IPX_*)from;
			memset(ipx, 0, 14);
			ipx->sa_family = AF_IPX;
			memcpy(ipx->sa_nodenum, &g_inject[0].addr, 4);
			ipx->sa_socket = g_inject[0].port;
			*fromlen = 14;
			memmove(&g_inject[0], &g_inject[1], sizeof g_inject[0] * (size_t)(--g_ninject));
			{   /* the game reads on async-select notices, which Windows re-arms only on a real receive: peek once */
				char peek[8];
				struct sockaddr_in pf;
				int pl = sizeof pf;
				recvfrom(s, peek, sizeof peek, MSG_PEEK, (struct sockaddr*)&pf, &pl);
			}
			logf_("lobby: handed the game a sign-off it never got");
			return r;
		}
		if (g_zt) {
			/* online: only frames from our relay count: [4 bytes sender's virtual address][2 bytes its socket][packet] */
			char tmp[2048];
			r = recvfrom(s, tmp, sizeof tmp, flags, (struct sockaddr*)&in, &inlen);
			if (r == SOCKET_ERROR) return r;
			if (r < 6 || in.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || in.sin_port != g_relayPort) {
				WSASetLastError(WSAEWOULDBLOCK);   /* not from a member: dropped */
				return SOCKET_ERROR;
			}
			memcpy(&in.sin_addr, tmp, 4);
			memcpy(&in.sin_port, tmp + 4, 2);
			r -= 6;
			if (r > len) r = len;
			memcpy(buf, tmp + 6, r);
		} else {
			/* Through our buffer: a save chunk (savexfer.c) can be longer than what the game reads into. The save
			   transfer's datagrams are not for the game: each is taken here and the next
			   one read at once, so a burst of chunks doesn't wait for the game to ask again (it asks once per
			   notice from Windows; one-PC run 20261127-090302: 190 KB/s without this). */
			char tmp[2048];
			for (int ours = 0;; ours++) {
				inlen = sizeof in;
				r = recvfrom(s, tmp, sizeof tmp, flags, (struct sockaddr*)&in, &inlen);
				if (r == SOCKET_ERROR) return r;
				int const save = sx_is_ours(tmp, r), map = !save && mx_is_ours(tmp, r);
				if (!save && !map) break;
				if (flags & MSG_PEEK) {   /* only looked at: take it off the socket */
					struct sockaddr_in pf;
					int pl = sizeof pf;
					recvfrom(s, tmp, sizeof tmp, flags & ~MSG_PEEK, (struct sockaddr*)&pf, &pl);
				}
				if (map) {   /* the map transfer (mapxfer.c): it checks who sent it */
					mx_packet(in.sin_addr.s_addr, in.sin_port, tmp, r);
				} else {
					sx_via via = { (uintptr_t)s, in.sin_port, 0 };
					sx_packet(in.sin_addr.s_addr, tmp, r, &via);
				}
				if (ours >= 255) {   /* the game gets its turn */
					WSASetLastError(WSAEWOULDBLOCK);
					return SOCKET_ERROR;
				}
			}
			if (r > len) {   /* as the socket itself answers a datagram longer than the buffer */
				memcpy(buf, tmp, len);
				WSASetLastError(WSAEMSGSIZE);
				return SOCKET_ERROR;
			}
			memcpy(buf, tmp, r);
			if (r == 6 && memcmp(buf, "YQWAKE", 6) == 0) {   /* our own wake-up (silent joiners): not for the game */
				WSASetLastError(WSAEWOULDBLOCK);
				return SOCKET_ERROR;
			}
			if (extra_nets_echo(in.sin_addr.s_addr)) {   /* our own announcement back from a second connection */
				WSASetLastError(WSAEWOULDBLOCK);
				return SOCKET_ERROR;
			}
		}
		if (r == 6 && memcmp(buf, JOINER_DROPPED_MSG, 6) == 0) {
			if (!lost_host_packet(in.sin_addr.s_addr) || len < 475) {
				WSASetLastError(WSAEWOULDBLOCK);
				return SOCKET_ERROR;
			}
			unsigned char pk[476];
			lobby_build(pk, 10, g_kickHostName, NULL);
			memcpy(buf, pk, 475);
			r = 475;
		}
		if (g_zt && lobby_cmd(buf, r) == 6 && !zt_door_join(ntohl(in.sin_addr.s_addr))) {
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
		if (g_zt && held_packet(in.sin_addr.s_addr, buf, r)) {
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
		if (chat_unterminated(buf, r)) {
			if (zt_log_ok(1)) logf_("chat line from %s dropped: its text has no end", inet_ntoa(in.sin_addr));
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
		if (!(flags & MSG_PEEK) && chat_flood(in.sin_addr.s_addr, buf, r)) {
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
		if (room_name_spoof(in.sin_addr.s_addr, buf, r)) {
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
		if (room_removal_spoof(in.sin_addr.s_addr, buf, r) || room_mode_text_spoof(in.sin_addr.s_addr, buf, r)) {
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
		mpeer_heard(in.sin_addr.s_addr, buf, r);
		rematch_packet(0, &in, buf, r);
		kick_follow_recv(in.sin_addr.s_addr, in.sin_port, buf, r);
		joiners_recv(s, in.sin_addr.s_addr, in.sin_port, buf, r);
		SOCKADDR_IPX_* ipx = (SOCKADDR_IPX_*)from;
		memset(ipx, 0, 14);
		ipx->sa_family = AF_IPX;
		memcpy(ipx->sa_nodenum, &in.sin_addr, 4);
		ipx->sa_socket = in.sin_port;
		*fromlen = 14;
		if (g_log) {
			static char h[2 * 1500 + 8];
			hex(h, sizeof h, buf, r);
			logf_("recv %s:%u len %d  %s", inet_ntoa(in.sin_addr), ntohs(in.sin_port), r, h);
		}
		return r;
	}
	return recvfrom(s, buf, len, flags, from, fromlen);
}

/* EnumProtocolsA: the game asks whether IPX exists. When IPX is in the list asked for (or the list is NULL),
   answer with one IPX entry, as ipxemu does; otherwise ask the real one. */
typedef INT (WINAPI* EnumProtocolsA_t)(LPINT, LPVOID, LPDWORD);

INT WINAPI yq_EnumProtocolsA(LPINT lpiProtocols, LPVOID lpProtocolBuffer, LPDWORD lpdwBufferLength)
{
	int wantIpx = lpiProtocols == NULL;
	for (LPINT p = lpiProtocols; p && *p; p++)
		if (*p == NSPROTO_IPX) wantIpx = 1;

	if (!wantIpx) {
		static EnumProtocolsA_t real;
		if (!real) {
			HMODULE m = LoadLibraryA("mswsock.dll");
			real = m ? (EnumProtocolsA_t)GetProcAddress(m, "EnumProtocolsA") : NULL;
		}
		if (!real) { SetLastError(ERROR_NOT_SUPPORTED); return SOCKET_ERROR; }
		return real(lpiProtocols, lpProtocolBuffer, lpdwBufferLength);
	}

	static const char name[] = "IPX";
	const DWORD need = sizeof(PROTOCOL_INFOA_) + sizeof name;
	if (!lpdwBufferLength) { SetLastError(ERROR_INVALID_PARAMETER); return SOCKET_ERROR; }
	if (!lpProtocolBuffer || *lpdwBufferLength < need) {
		*lpdwBufferLength = need;
		SetLastError(ERROR_INSUFFICIENT_BUFFER);
		return SOCKET_ERROR;
	}
	PROTOCOL_INFOA_* info = (PROTOCOL_INFOA_*)lpProtocolBuffer;
	char* str = (char*)(info + 1);
	memcpy(str, name, sizeof name);
	info->dwServiceFlags = 0x609;   /* connectionless, message oriented, broadcast, partial messages */
	info->iAddressFamily = AF_IPX;
	info->iMaxSockAddr = 16;
	info->iMinSockAddr = 14;
	info->iSocketType = SOCK_DGRAM;
	info->iProtocol = NSPROTO_IPX;
	info->dwMessageSize = 576;
	info->lpProtocol = str;
	logf_("EnumProtocolsA -> IPX");
	return 1;
}

/* ---- online mode ---- */
static void zt_deliver(uint32_t srcVaddr, uint16_t srcSock, uint16_t dstSock, const char* data, int len);

/* ---- version gate: identity and notices ---- */
typedef int (__cdecl* GetVersionInfo_t)(const char**, const char**);

/* Main thread, first IPX socket of each lobby visit: Phobos has computed the version by then (main menu). Built
   again each time, so a name changed on the Multiplayer screen reaches the identity. */
static void set_ident(void)
{
	const char* version = NULL;
	HMODULE phobos = GetModuleHandleA("Phobos.dll");
	GetVersionInfo_t get = phobos ? (GetVersionInfo_t)GetProcAddress(phobos, "YRQoL_GetVersionInfo") : NULL;
	if (get) get(&version, NULL);
	/* The hook DLLs the game loaded, in order (NULL from a Phobos without the export: the standard list). */
	typedef const char* (__cdecl* GetHookDlls_t)(void);
	GetHookDlls_t getHooks = phobos ? (GetHookDlls_t)GetProcAddress(phobos, "YRQoL_GetHookDlls") : NULL;
	const char* hooks = getHooks ? getHooks() : NULL;
	char raw[128] = { 0 }, name[32] = { 0 };
	GetPrivateProfileStringA("MultiPlayer", "Handle", "", raw, sizeof raw, ".\\RA2MD.INI");
	/* The game stores the name as hex bytes, "74,65,73,74," = "test"; plain text is kept as it is. */
	int n = 0, hexed = 1;
	for (const char* p = raw; *p && hexed; p++) if (!strchr("0123456789abcdefABCDEF,", *p)) hexed = 0;
	if (hexed && raw[0]) {
		for (char* p = raw; *p && n < 31;) {
			unsigned v = (unsigned)strtoul(p, &p, 16);
			if (v) name[n++] = (char)v;
			if (*p == ',') p++; else break;
		}
	} else
		strncpy(name, raw, 31);
	char id[ZT_IDENT_MAX];
	zt_ident_build("", version, name, hooks, NULL, id, sizeof id);
	zt_set_ident(id);
	if (!g_identSet)
		logf_("zt: version gate on (Battle Lab %s, hook DLLs %s)", version ? version : "?", hooks ? hooks : "?");
	g_identSet = 1;
}

/* Notices for the player, taken by our Phobos (YRQoL_Net_TakeNotice). */
#define MAX_NOTICES 4
static struct { int kind; DWORD at; LONG signOffs; wchar_t text[240]; } g_notices[MAX_NOTICES];
static int g_nnotices;

static void zt_notice(int kind, const char* text)
{
	EnterCriticalSection(&g_lock);
	if (g_nnotices < MAX_NOTICES) {
		g_notices[g_nnotices].kind = kind;
		g_notices[g_nnotices].at = GetTickCount();
		g_notices[g_nnotices].signOffs = g_signOffs;
		MultiByteToWideChar(CP_ACP, 0, text, -1, g_notices[g_nnotices].text, 240);
		g_nnotices++;
	}
	LeaveCriticalSection(&g_lock);
	logf_("zt: notice %d for the player", kind);
}

/* The host of our room left: tell our Phobos (message box, then the room's Back button). */
static void host_left(const char* text)
{
	if (!g_roomHost) return;
	g_roomHost = 0;
	logf_("zt: the host of our room left");
	zt_notice(ZT_NOTICE_HOST_LEFT, text);
}

static void put_lobby(uint32_t from, unsigned cmd, const char* name, const wchar_t* text);

/* zt.c: a member is gone (its member lock is held: no zt calls here). */
static void zt_left(uint32_t vaddr, int reason)
{
	if (!vaddr || vaddr != g_roomHost) return;
	char name[16];
	memcpy(name, g_roomHostName, sizeof name);
	host_left(reason == ZT_LEFT_SILENT ? "Lost contact with the host."
		: reason == ZT_LEFT_NEWCODE ? "The host made a new Room Code. Ask them for it to join again."
		: "The host closed the game.");
	if (g_lobbySock) put_lobby(vaddr, 10, name, NULL);   /* the sign-off the host never sent */
}

/* Lobby packet bookkeeping for the ping column: who uses which name (from = the sender, 0 = the game itself), and the
   room's slot names (cmd 22). */
static void room_packet(uint32_t from, const char* data, int len)
{
	if (len < 300) return;
	unsigned cmd = *(const unsigned*)(data + 20);
	char name[16] = { 0 };
	memcpy(name, data + 24, 15);
	EnterCriticalSection(&g_lock);
	/* Not from cmd 2 (query player): its name is the player being asked about, not the sender. A game in a room asks
	   about the others about once a second, so every member's name flipped between its own and another player's, and
	   the ping marks and + buttons hopped between the rows. */
	if (from && from != FAKE_CHAT_SENDER && name[0] && cmd != 2) {
		int const slot = name_entry(from);
		g_names[slot].vaddr = from;
		g_names[slot].seen = GetTickCount();
		memcpy(g_names[slot].name, name, 16);
	}
	/* The slot table is the host's to send. Any member's cmd 22 used to overwrite it, so a
	   modified client could move the ping marks to other rows and point the room's + at the wrong player. Taken now
	   only from our own game (we host), from the host of the room we are in, or, before its cmd 7 has told us we are
	   in, from the host we asked to join (never while we host ourselves). */
	uint32_t const host = g_roomHost;
	if (cmd == 22 && from && from != host && (host || g_weHost || from != g_joinAsked)) {
		static DWORD said;
		if (GetTickCount() - said > 5000) { said = GetTickCount(); logf_("zt: slot packet from a member that is not the room's host, ignored"); }
		cmd = 0;
	}
	if (cmd == 22) {   /* wide text at 67 or 68: take the alignment whose first character is printable */
		for (int start = 68; start >= 67; start--) {
			const unsigned char* p = (const unsigned char*)data + start;
			if (p[0] < 32 || p[0] == 127 || p[1] != 0) continue;   /* a host name may start with a letter past 127 */
			int s = 0, c = 0;
			memset(g_slots, 0, sizeof g_slots);
			for (int k = 0; start + 2 * k + 1 < len && s < 8; k++) {
				wchar_t ch = (wchar_t)(p[2 * k] | (p[2 * k + 1] << 8));
				if (!ch) break;
				if (ch == L',') { s++; c = 0; continue; }
				if (c < 15) g_slots[s][c++] = ch < 128 ? (char)ch : '?';
			}
			for (int k = 0; k < 8; k++) if (g_slots[k][0] == '@') g_slots[k][0] = 0;   /* @Open@ / @Closed@ */
			break;
		}
	}
	LeaveCriticalSection(&g_lock);
}

/* Rematch: the game tears its room down when a match starts, and after the score screen its
   Continue leads to the Multiplayer lobby. We remember the room when the match starts (Westwood NET_GO, cmd 11: the
   host sends it to every player): the game that sent it hosted, a game that received it was in the room of the
   sender. cmd 11 carries no name, so we keep the name each sender used last (offset 24 of its lobby packets; the
   host's room packets and cmd 15 carry it). The first time the lobby opens after that, our Phobos (NetRematch.cpp) takes it:
   the host's game presses New, a joiner's game joins that host's new room as soon as it is listed. Works on LAN and
   online alike (packets are inspected before and after the transport). Our own name comes from the lobby packets
   the game sends, so a broadcast of ours that loops back is not taken for someone else's. */
static void presence_match(void);
static int g_rematchRole;                 /* 0 none, 1 we hosted, 2 we joined */
static DWORD g_rematchAt;
static char g_rematchHost[16];
static char g_myName[16];
static struct { uint32_t addr; uint16_t port; char name[16]; } g_senders[16];
static int g_nextSender;

static void rematch_packet(int sent, const struct sockaddr_in* peer, const char* data, int len)
{
	if (len != 475 || *(const unsigned short*)(data + 4) != 0x1236) return;   /* lobby packets only */
	unsigned cmd = *(const unsigned*)(data + 20);
	char name[16] = { 0 };
	int matched = 0;
	memcpy(name, data + 24, 15);
	EnterCriticalSection(&g_lock);
	if (sent) {
		if (name[0]) memcpy(g_myName, name, 16);
		if (cmd == 11 && g_rematchRole != 1) {
			g_rematchRole = 1; g_rematchAt = GetTickCount(); g_rematchHost[0] = 0;
			logf_("rematch: we started a match as its host");
			matched = 1;
		}
	} else if (peer) {
		int i, found = -1;
		for (i = 0; i < 16; i++)
			if (g_senders[i].name[0] && g_senders[i].addr == peer->sin_addr.s_addr && g_senders[i].port == peer->sin_port) { found = i; break; }
		if (name[0] && strcmp(name, g_myName) != 0) {
			if (found < 0) { found = g_nextSender; g_nextSender = (g_nextSender + 1) % 16; }
			g_senders[found].addr = peer->sin_addr.s_addr; g_senders[found].port = peer->sin_port;
			memcpy(g_senders[found].name, name, 16);
		}
		/* Only the host of the room we are in starts our match. A go from any other
		   PC on the network would make our next lobby join that PC's room. g_kickHost is the room's host as the game
		   sees it (LAN and online alike; kick_follow_recv clears it on this same go, after us); g_roomHost is the
		   online relay's copy (host order), which its own thread may clear first. */
		int const fromHost = (g_kickHost && peer->sin_addr.s_addr == g_kickHost)
			|| (g_roomHost && ntohl(peer->sin_addr.s_addr) == g_roomHost);
		if (cmd == 11 && found >= 0 && !fromHost) {
			if (zt_log_ok(1)) logf_("rematch: a match start from a PC whose room we are not in, ignored");
		} else if (cmd == 11 && found >= 0 && g_rematchRole != 2) {
			g_rematchRole = 2; g_rematchAt = GetTickCount(); memcpy(g_rematchHost, g_senders[found].name, 16);
			if (zt_log_ok(1)) logf_("rematch: a match started by %s", g_rematchHost);   /* a player name, not an invite code */
			matched = 1;
		}
	}
	LeaveCriticalSection(&g_lock);
	if (matched) presence_match();   /* outside g_lock: zt.c calls us back with its own lock held */
}

/* The room to go back to after a match, once: 1 = we hosted it (press New), 2 = we joined it (host's name in `host`),
   0 = none. Our Phobos asks when the Multiplayer lobby opens. Forgotten after 3 hours (never a stale rematch). */
__declspec(dllexport) int __cdecl YRQoL_Net_TakeRematch(char* host, int size)
{
	int role;
	static int seeded;
	EnterCriticalSection(&g_lock);
	if (!seeded) {   /* tests only: act as if we had joined NAME's match (a joiner's match can't run on one PC) */
		const char* t = getenv("YRQOL_TEST_REMATCH");
		seeded = 1;
		if (t && *t) { g_rematchRole = 2; g_rematchAt = GetTickCount(); strncpy(g_rematchHost, t, 15); }
	}
	role = g_rematchRole;
	if (role && GetTickCount() - g_rematchAt > 3u * 3600 * 1000) role = 0;
	if (role && host && size > 0) { strncpy(host, g_rematchHost, size - 1); host[size - 1] = 0; }
	g_rematchRole = 0;
	LeaveCriticalSection(&g_lock);
	if (role) logf_("rematch: taken (%s)", role == 1 ? "host" : "joiner");
	return role;
}

/* The ping of the player in room slot `slot` (0 = the host's row): 1 with ms (0 = not measured yet) and path
   (0 unknown, 1 relayed, 2 direct); 0 for an empty slot, ourselves, or a player we can't place. */
__declspec(dllexport) int __cdecl YRQoL_Net_SlotPing(int slot, int* ms, int* path)
{
	if (!g_zt || slot < 0 || slot >= 8) return 0;
	uint32_t v = 0;
	int ambiguous = 0;
	EnterCriticalSection(&g_lock);
	if (g_slots[slot][0])
		for (int i = 0; i < MAX_NAMES; i++)
			if (g_names[i].vaddr && name_is(g_names[i].name, g_slots[slot])) {
				if (v && g_names[i].vaddr != v) ambiguous = 1;   /* two members use this name: can't tell whose ping it is */
				if (!v) v = g_names[i].vaddr;
			}
	LeaveCriticalSection(&g_lock);
	if (ambiguous) return 0;   /* A member that takes another's name gets no mark, like the + */
	if (!v || zt_member_ping(v, ms, path) != 0) return 0;
	if (test_relay(slot) && path) *path = 1;
	return 1;
}

/* The player name in room slot `slot` (from the room's own slot packet): 1, or 0 for an empty slot. */
__declspec(dllexport) int __cdecl YRQoL_Net_SlotName(int slot, char* out, int size)
{
	if (!out || size <= 0) return 0;
	out[0] = 0;
	if (!g_zt || slot < 0 || slot >= 8) return 0;
	EnterCriticalSection(&g_lock);
	_snprintf(out, size, "%s", g_slots[slot]);
	out[size - 1] = 0;
	LeaveCriticalSection(&g_lock);
	return out[0] != 0;
}

/* The node ID (10 hex digits) of the player in room slot `slot`, so our Phobos can send them a friend request from
   the room: 1, or 0 for an empty slot, ourselves, or a player we can't place. */
__declspec(dllexport) int __cdecl YRQoL_Net_SlotNode(int slot, char* node)
{
	if (node) node[0] = 0;
	if (!g_zt || slot < 0 || slot >= 8 || !node) return 0;
	uint32_t v = 0;
	int ambiguous = 0;
	EnterCriticalSection(&g_lock);
	if (g_slots[slot][0]) {
		for (int i = 0; i < MAX_NAMES; i++)
			if (g_names[i].vaddr && name_is(g_names[i].name, g_slots[slot])) {
				if (v && g_names[i].vaddr != v) ambiguous = 1;   /* two players used this name: can't tell which */
				if (!v) v = g_names[i].vaddr;
			}
		for (int k = 0; k < 8; k++)
			if (k != slot && strcmp(g_slots[k], g_slots[slot]) == 0) ambiguous = 1;
	}
	LeaveCriticalSection(&g_lock);
	if (ambiguous) return 0;   /* The room's + refuses such a slot */
	uint64_t n = v ? zt_real_node(zt_member_node(v)) : 0;   /* a friend hosting an Open room: their own ID */
	if (!n) return 0;
	_snprintf(node, 11, "%010llx", (unsigned long long)n);
	return 1;
}

/* "The host left" is queued in the same moment as the host's sign-off goes to the game (handed over by us, or the
   host's own). Taken before the game has read that sign-off, its message box held the game in the dead room: our own
   sign-off reached the host only once the player closed the box. So the notice waits until the game
   has left the room (it signs off about 0.3 s after reading the host's), HOST_LEFT_WAIT_MS at most. */
#define HOST_LEFT_WAIT_MS 2000
static int notice_waits(void)   /* under g_lock */
{
	return g_nnotices > 0 && g_notices[0].kind == ZT_NOTICE_HOST_LEFT && g_notices[0].signOffs == g_signOffs
		&& GetTickCount() - g_notices[0].at < HOST_LEFT_WAIT_MS;
}

/* 1 when a notice was taken: kind (ZT_NOTICE_*) and its text. Called by our Phobos from the game's menu loop. */
__declspec(dllexport) int __cdecl YRQoL_Net_TakeNotice(int* kind, wchar_t* text, int size)
{
	int got = 0;
	EnterCriticalSection(&g_lock);
	while (g_nnotices > 0 && g_notices[0].kind == ZT_NOTICE_TURNED_AWAY && GetTickCount() - g_notices[0].at > 10000) {
		memmove(&g_notices[0], &g_notices[1], sizeof g_notices[0] * (g_nnotices - 1));   /* a stale chat line */
		g_nnotices--;
	}
	if (g_nnotices > 0 && !notice_waits()) {
		if (kind) *kind = g_notices[0].kind;
		if (text && size > 0) { wcsncpy(text, g_notices[0].text, size - 1); text[size - 1] = 0; }
		memmove(&g_notices[0], &g_notices[1], sizeof g_notices[0] * (g_nnotices - 1));
		g_nnotices--;
		got = 1;
	}
	LeaveCriticalSection(&g_lock);
	return got;
}

/* A chat line from "Battle Lab" (the game's lobby chat packet, cmd 12, as tools/netpeer sends it) into the game's own
   lobby socket. Our Phobos calls it from a menu loop; as a second guard it does nothing while the game sends match
   packets (anything but 475-byte lobby packets and acks) or before the game has sent a lobby packet. */
__declspec(dllexport) void __cdecl YRQoL_Net_ChatLine(const wchar_t* text)
{
	if (!g_zt || !g_lobbySock || GetTickCount() - g_matchAt < 3000) { logf_("zt: chat line skipped (not on a lobby screen)"); return; }
	put_lobby(FAKE_CHAT_SENDER, 12, "Battle Lab", text);
	logf_("zt: chat line put into the lobby (room id %08X of \"%ls\", host %s)", chat_room_id(),
		GetModuleHandleA("gamemd.exe") ? (const wchar_t*)0xA8D610 : L"", (const char*)g_roomHostName);
}

/* ---- errors ---- */

/* Replaces anything that looks like an invite code (12 code characters, dashes or spaces allowed between groups)
   with "<code>", so a code a player pasted into a message never reaches a log or Copy details. */
static void scrub_codes(char* s)
{
	for (char* p = s; *p; p++) {
		int n = 0, digits = 0, dashes = 0;
		char* q = p;
		while (*q && n < ZT_CODE_LEN) {
			char c = *q;
			if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) { n++; q++; digits += c <= '9'; }
			else if (c == '-' && n > 0 && n % 4 == 0) { q++; dashes++; }
			else break;
		}
		int wordStart = p == s || !isalnum((unsigned char)p[-1]);
		/* a plain 12-letter word ("Successfully") isn't a code: a code has a digit or comes in dashed groups */
		if (n == ZT_CODE_LEN && wordStart && !isalnum((unsigned char)*q) && (digits || dashes == 2)) {
			size_t rest = strlen(q);
			memcpy(p, "<code>", 6);
			memmove(p + 6, q, rest + 1);
			p += 5;
		}
	}
}

/* Every error the player is shown also goes to debug\yrqol-net.txt (written even in LAN mode), codes scrubbed. */
__declspec(dllexport) void __cdecl YRQoL_Net_LogError(const wchar_t* text)
{
	char line[400];
	WideCharToMultiByte(CP_ACP, 0, text ? text : L"", -1, line, sizeof line, NULL, NULL);
	line[sizeof line - 1] = 0;
	scrub_codes(line);
	int was = g_log;
	g_log = 1;
	logf_("error shown: %s", line);
	g_log = was;
}

/* Test only: YRQOL_TEST_RELAY=N reports the player in room slot N (0 = the host's row) as
   relayed. */
static int test_relay(int slot)
{
	static int v = -2;
	if (v == -2) { char b[8]; v = GetEnvironmentVariableA("YRQOL_TEST_RELAY", b, sizeof b) > 0 ? atoi(b) : -1; }
	return v >= 0 && v == slot;
}

/* The network part of Copy details: mode, state, room and each room player's path and ping. Never a code, a secret
   or a node ID. Returns the length. */
__declspec(dllexport) int __cdecl YRQoL_Net_Details(char* out, int size)
{
	if (!out || size <= 0) return 0;
	static const char* const states[] = { "off", "starting", "on the network", "connected", "refused by the host" };
	int st = zt_state();
	int kind = g_zt ? zt_session_kind() : 0;
	int o = _snprintf(out, size, "Mode: %s\r\nNetwork: %s, %d member(s)\r\n",
		!g_zt ? "LAN" : kind == 1 ? "online, hosting" : kind == 2 ? "online, joining a friend" : "online, idle",
		st == 0 && zt_failed() ? "could not start (off until the game restarts)" : st >= 0 && st <= 4 ? states[st] : "?",
		st >= 2 ? zt_member_count() : 0);
	char ver[32];
	zt_remote_version(ver, sizeof ver);
	if (ver[0] && o > 0 && o < size) o += _snprintf(out + o, size - o, "Other side's Battle Lab: %s\r\n", ver);
	/* Look up each slot's address under g_lock and let it go before zt_member_ping, which takes zt.c's member lock:
	   the lock order is member lock, then g_lock. */
	int used[8] = { 0 };
	uint32_t va[8] = { 0 };
	EnterCriticalSection(&g_lock);
	for (int s = 0; s < 8; s++) {
		if (!g_slots[s][0]) continue;
		used[s] = 1;
		for (int i = 0; i < MAX_NAMES; i++)
			if (g_names[i].vaddr && name_is(g_names[i].name, g_slots[s])) { va[s] = g_names[i].vaddr; break; }
	}
	LeaveCriticalSection(&g_lock);
	for (int s = 0; s < 8 && o > 0 && o < size; s++) {
		if (!used[s]) continue;
		uint32_t v = va[s];
		int ms = 0, path = 0;
		if (v && zt_member_ping(v, &ms, &path) == 0) {
			if (test_relay(s)) path = 1;
			o += _snprintf(out + o, size - o, "Player %d: %s, %d ms\r\n", s + 1, path == 2 ? "direct" : path == 1 ? "relayed" : "path unknown", ms);
		} else
			o += _snprintf(out + o, size - o, "Player %d: %s\r\n", s + 1, v ? "not connected" : "you / not placed");
	}
	out[size - 1] = 0;
	scrub_codes(out);
	return (int)strlen(out);
}

/* ---- lobby chat packets ---- */
/* The room id a chat packet carries at offset 296. A joiner's game shows a chat
   packet only when that u32 is the id (0x5DAC00: h = rotl(h, 1) + c over the upper-cased wide string) of the game
   name it keeps at 0xA8D610 (check at 0x5E14D4, when 0xAC0264 == 2). We run inside gamemd, so we read that name; a
   host or the lobby doesn't check the field. Fallback: 0x04AE, the id of "test". */
static unsigned chat_room_id_of(const wchar_t* s)
{
	unsigned h = 0;
	for (int i = 0; i < 64 && s[i]; i++) h = ((h << 1) | (h >> 31)) + (unsigned)towupper(s[i]);
	return h;
}

static unsigned chat_room_id(void)
{
	static int inGame = -1;
	if (inGame < 0) inGame = GetModuleHandleA("gamemd.exe") != NULL;
	if (inGame) {
		const wchar_t* name = (const wchar_t*)0xA8D610;
		if (name[0]) return chat_room_id_of(name);
	}
	return chat_room_id_of(L"test");
}

/* A lobby packet (475 bytes, as tools/netpeer builds them) from `from` into the game's own lobby socket: cmd, sender
   name at 24, and for a chat message (text != NULL) the wide text at 68 with the chat trailer. No ack wanted. */
static void lobby_build(unsigned char* p, unsigned cmd, const char* name, const wchar_t* text)
{
	static unsigned pid = 0x7E000000;
	memset(p, 0, 476);   /* 475 + one zero byte of checksum padding */
	*(unsigned short*)(p + 4) = 0x1236;
	p[6] = 1;                                   /* data, no ack wanted */
	*(unsigned*)(p + 8) = ++pid;
	*(unsigned short*)(p + 18) = 0xAA04;
	*(unsigned*)(p + 20) = cmd;
	for (int i = 0; i < 15 && name && name[i]; i++) p[24 + i] = (unsigned char)name[i];
	if (text) {
		wchar_t w[112];
		int n = 0;
		while (text[n] && n < 108) { w[n] = text[n]; n++; }
		n++;                                    /* n counts a terminating zero, replaced by the line break */
		w[n - 1] = L'\r'; w[n] = L'\n'; w[n + 1] = 0;
		memcpy(p + 68, w, (n + 2) * 2);         /* at most 224 bytes: the text field ends at 292 */
		p[292] = 0xF0; p[293] = 0xF0;
		*(unsigned*)(p + 296) = chat_room_id();
	}
	unsigned sum = 0;
	for (int i = 4; i < 476; i += 4)            /* rotate-left-1-and-add over u32 words of bytes 4.. */
		sum = ((sum << 1) | (sum >> 31)) + *(unsigned*)(p + i);
	*(unsigned*)p = sum;
}

static void put_lobby(uint32_t from, unsigned cmd, const char* name, const wchar_t* text)
{
	unsigned char p[476];
	lobby_build(p, cmd, name, text);
	zt_deliver(from, 5000, g_lobbySock, (const char*)p, 475);
}

/* A chat line (cmd 12) that passes as Battle Lab's own, from a member who isn't the
   host of our room. Our Phobos shows a line starting with U+2060 (RoomReady.cpp GameLineMark: the host's countdown
   and its stops) without the sender's name, and the "Battle Lab" lines ("X was let in.") are put in by this DLL from
   FAKE_CHAT_SENDER. So anyone else could fake either: the marker in front of their text, or the name "Battle Lab".
   While we host, g_roomHost is 0: every member's such line is dropped. Online only (LAN players share a network). */
static int chat_spoof(uint32_t src, const char* data, int len)
{
	if (len != 475 || *(const unsigned short*)(data + 4) != 0x1236 || *(const unsigned*)(data + 20) != 12) return 0;
	if (src == FAKE_CHAT_SENDER || (g_roomHost && src == g_roomHost)) return 0;
	wchar_t first;
	memcpy(&first, data + 68, sizeof first);
	char name[16] = { 0 };
	memcpy(name, data + 24, 15);
	for (int n = (int)strlen(name); n > 0 && (name[n - 1] == ' ' || name[n - 1] == '\t'); ) name[--n] = 0;
	const char* nm = name;
	while (*nm == ' ' || *nm == '\t') nm++;
	return first == 0x2060 ? 1 : _stricmp(nm, "Battle Lab") == 0 ? 2 : 0;
}

/* ---- online packets in ---- */
/* A member's packet (zt.c's thread): hand it to the game's socket through the loopback relay. */
static void zt_deliver(uint32_t srcVaddr, uint16_t srcSock, uint16_t dstSock, const char* data, int len)
{
	int const spoof = chat_spoof(srcVaddr, data, len);
	if (spoof) {
		if (zt_log_ok(1)) logf_("zt: chat line from %u.%u.%u.%u dropped (%s): it passes as Battle Lab's own and doesn't come from the room's host",
			srcVaddr >> 24, (srcVaddr >> 16) & 255, (srcVaddr >> 8) & 255, srcVaddr & 255, spoof == 1 ? "marker" : "name");
		return;
	}
	/* Zt.c's thread and the main thread (put_lobby) both get here. Create the relay
	   once, under g_lock, so g_relay and g_relayPort always come from the same socket (the receive check drops
	   anything not from g_relayPort). */
	if (g_relay == INVALID_SOCKET) {
		EnterCriticalSection(&g_lock);
		if (g_relay == INVALID_SOCKET) {
			/* Our own Winsock reference, never given back. libzt's
			   zts_node_stop calls WSACleanup (its start calls WSAStartup), and between network sessions the game
			   holds none of its own, so the room ID's node restart took the count to 0 and Windows closed this
			   relay: the game got no packet from a member, and never answered a joiner. Not from DllMain
			   (WSAStartup must not run there): this runs on zt.c's thread or the game's. */
			static int wsaHeld;
			WSADATA wd;
			if (!wsaHeld && WSAStartup(MAKEWORD(2, 2), &wd) == 0) wsaHeld = 1;
			SOCKET r = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
			struct sockaddr_in a = { 0 };
			a.sin_family = AF_INET;
			a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			int al = sizeof a;
			if (r != INVALID_SOCKET && !bind(r, (struct sockaddr*)&a, sizeof a) && !getsockname(r, (struct sockaddr*)&a, &al)) {
				g_relayPort = a.sin_port;
				MemoryBarrier();   /* the port is visible before the socket that other threads test */
				g_relay = r;
			} else if (r != INVALID_SOCKET) {
				closesocket(r);
			}
		}
		LeaveCriticalSection(&g_lock);
		if (g_relay == INVALID_SOCKET) return;
	}
	if (len < 0 || len > 1600) return;
	if (sx_is_ours(data, len)) {   /* the save transfer (savexfer.c): not for the game */
		sx_via via = { 0, htons(srcSock), dstSock };
		sx_packet(htonl(srcVaddr), data, len, &via);
		return;
	}
	if (mx_is_ours(data, len)) {   /* the map transfer (mapxfer.c): not for the game; it checks who sent it */
		mx_packet(htonl(srcVaddr), htons(srcSock), data, len);
		return;
	}
	if (!ipx_port_bound(dstSock)) {   /* not a socket of the game: dropped, never sent to that port */
		static unsigned short toldPort;   /* once per port in 10 s: a member can send many */
		static DWORD toldAt;
		if (toldPort != dstSock || GetTickCount() - toldAt >= 10000) {
			toldPort = dstSock;
			toldAt = GetTickCount();
			if (zt_log_ok(1)) logf_("zt: a packet for local port %u dropped: no socket of the game there (from %u.%u.%u.%u)", dstSock,
				srcVaddr >> 24, (srcVaddr >> 16) & 255, (srcVaddr >> 8) & 255, srcVaddr & 255);
		}
		return;
	}
	char f[1606];
	uint32_t v = htonl(srcVaddr);
	uint16_t sp = htons(srcSock);
	memcpy(f, &v, 4);
	memcpy(f + 4, &sp, 2);
	memcpy(f + 6, data, len);
	struct sockaddr_in to = { 0 };
	to.sin_family = AF_INET;
	to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	to.sin_port = htons(dstSock);
	if (sendto(g_relay, f, len + 6, 0, (struct sockaddr*)&to, sizeof to) == SOCKET_ERROR) {
		/* A failed hand-over was silent, and the game just never answered.
		   Once in 10 s: a member sends many. */
		static DWORD failAt;
		int const e = WSAGetLastError();
		if (!failAt || GetTickCount() - failAt >= 10000) {
			failAt = GetTickCount() | 1;
			logf_("zt: relay to the game's socket failed (err %d)", e);
		}
	}
	if (len == 475 && *(const unsigned short*)(data + 4) == 0x1236) {   /* follow the room we're in (host leaves) */
		unsigned cmd = *(const unsigned*)(data + 20);
		room_packet(srcVaddr, data, len);
		if (cmd == 7 && srcVaddr == g_joinAsked && !g_roomHost) {
			memcpy(g_roomHostName, data + 24, 15);
			g_roomHostName[15] = 0;
			g_roomHost = srcVaddr;
			logf_("zt: in a room");
		}
		else if (cmd == 10 && srcVaddr == g_roomHost) host_left("The host closed the game.");
		/* Removed from the room (cmd 8 while in it), so its host is no longer ours: its
		   later exit must not say "The host closed the game." again or send the game a sign-off for a room it left. */
		else if (cmd == 8 && srcVaddr == g_roomHost && lobby_removed(data, len)) { g_roomHost = g_joinAsked = 0; logf_("zt: removed from our room"); }
		/* The host started the match, so the room is over (the match has its own reconnect handling).
		   Still following it, the host's socket closing after its score screen read as "The host closed the game." */
		else if (cmd == 11 && srcVaddr == g_roomHost) { g_roomHost = 0; logf_("zt: our room's match started"); }
	}
	if (g_log) {
		static char h[2 * 1500 + 8];
		hex(h, sizeof h, data, len);
		struct in_addr ia;
		ia.s_addr = v;
		logf_("zt recv %s:%u len %d  %s", inet_ntoa(ia), srcSock, len, h);
	}
}

/* ---- ZeroTier start-up ---- */
static int setting(const char* env, const char* key, char* out, int size)
{
	if (GetEnvironmentVariableA(env, out, size) > 0) return 1;
	return GetPrivateProfileStringA("QoL", key, "", out, size, ".\\RA2MD.INI") > 0;
}

static zt_config g_ztcfg;
static char g_ztdir[MAX_PATH] = "zerotier";
static int g_ztdirResolved;

/* The online identity (ZeroTier keys, invite code secret, friends list) lives outside the
   game folder, so a player who copies or zips their install for a friend doesn't hand it over:
   %LOCALAPPDATA%\BattleLab\zerotier. An install that still has zerotier\ in the game folder (before this change)
   moves it there once, friends and code included. "New identity" on the Multiplayer screen leaves a marker file;
   the next start empties the folder first, so ZeroTier makes a new identity. Paths are never logged (they hold the
   Windows user name). */
static int copy_tree(const char* from, const char* to)
{
	char pat[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
	WIN32_FIND_DATAA fd;
	snprintf(pat, sizeof pat, "%s\\*", from);
	HANDLE h = FindFirstFileA(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return -1;
	CreateDirectoryA(to, NULL);
	int bad = 0;
	do {
		if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
		snprintf(a, sizeof a, "%s\\%s", from, fd.cFileName);
		snprintf(b, sizeof b, "%s\\%s", to, fd.cFileName);
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) bad |= copy_tree(a, b) != 0;
		else bad |= !CopyFileA(a, b, FALSE);
	} while (FindNextFileA(h, &fd));
	FindClose(h);
	return bad ? -1 : 0;
}

static void delete_tree(const char* dir, int keepDir)
{
	char pat[MAX_PATH], a[MAX_PATH];
	WIN32_FIND_DATAA fd;
	snprintf(pat, sizeof pat, "%s\\*", dir);
	HANDLE h = FindFirstFileA(pat, &fd);
	if (h != INVALID_HANDLE_VALUE) {
		do {
			if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
			snprintf(a, sizeof a, "%s\\%s", dir, fd.cFileName);
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_tree(a, 0);
			else { SetFileAttributesA(a, FILE_ATTRIBUTE_NORMAL); DeleteFileA(a); }
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	if (!keepDir) RemoveDirectoryA(dir);
}

static int file_exists(const char* dir, const char* name)
{
	char path[MAX_PATH];
	snprintf(path, sizeof path, "%s\\%s", dir, name);
	return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

/* W as a path the char functions open (libzt, zt.c and Phobos all use those); 0 = it has letters Windows' own language
   doesn't hold. Compared there and back: a "best fit" letter would name another folder. */
static int ansi_path(const WCHAR* w, char* out, int size)
{
	WCHAR back[MAX_PATH];
	return WideCharToMultiByte(CP_ACP, 0, w, -1, out, size, NULL, NULL) > 0
		&& MultiByteToWideChar(CP_ACP, 0, out, -1, back, MAX_PATH) > 0 && !wcscmp(w, back);
}

/* The player's folder can have such letters (a Korean account name on an
   English Windows). Then its short name (ABCD~1) is used. A drive without short names: 0, the game folder keeps the
   identity, as it does when there is no LOCALAPPDATA. */
static int zt_home_dir(char* out, int size)
{
	WCHAR base[MAX_PATH], dir[MAX_PATH], brief[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"YRQOL_ZT_HOME", base, MAX_PATH);
	if (n == 0) {
		n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
		if (n == 0 || n + 32 > MAX_PATH) return 0;
		wcscat(base, L"\\BattleLab");
	} else if (n + 32 > MAX_PATH) return 0;
	CreateDirectoryW(base, NULL);
	_snwprintf(dir, MAX_PATH, L"%s\\zerotier", base);
	if (ansi_path(dir, out, size)) return 1;
	CreateDirectoryW(dir, NULL);   /* only a folder that exists has a short name */
	n = GetShortPathNameW(dir, brief, MAX_PATH);
	return n > 0 && n < MAX_PATH && ansi_path(brief, out, size);
}

static void zt_resolve_dir(void)
{
	if (g_ztdirResolved) return;
	g_ztdirResolved = 1;
	if (GetEnvironmentVariableA("YRQOL_ZT_DIR", g_ztdir, sizeof g_ztdir) == 0) {
		if (!zt_home_dir(g_ztdir, sizeof g_ztdir)) {
			strcpy(g_ztdir, "zerotier");
			CreateDirectoryA(g_ztdir, NULL);
			logf_("zt: the online identity stays in the game folder");
			return;
		}
		char old[MAX_PATH] = "zerotier";   /* the game folder's; YRQOL_ZT_OLD: tests only (23-identity-move) */
		GetEnvironmentVariableA("YRQOL_ZT_OLD", old, sizeof old);
		if (!file_exists(g_ztdir, "identity.secret") && file_exists(old, "identity.secret")) {
			if (copy_tree(old, g_ztdir) == 0) {
				delete_tree(old, 0);
				logf_("zt: online identity moved out of the game folder");
			} else
				logf_("zt: couldn't move the online identity out of the game folder (kept the old one)");
		}
	}
	CreateDirectoryA(g_ztdir, NULL);
}

/* The identity folder (our Phobos keeps friends.txt there). 0 = ok. */
__declspec(dllexport) int __cdecl YRQoL_Net_ZtDir(char* out, int size)
{
	zt_resolve_dir();
	if (size <= 0) return -1;
	snprintf(out, size, "%s", g_ztdir);
	out[size - 1] = 0;
	return 0;
}

/* The host sends each member's player name with the member list (zt.c), so a joiner
   can place the other joiners' rows (ping column, the green + friend button), whose game packets it never hears. */
static int zt_name_of(uint32_t vaddr, char out[16])
{
	int got = 0;
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < MAX_NAMES; i++)
		if (g_names[i].vaddr == vaddr && g_names[i].name[0]) { memcpy(out, g_names[i].name, 16); got = 1; break; }
	LeaveCriticalSection(&g_lock);
	return got;
}

static void zt_name_learn(uint32_t vaddr, const char* name)
{
	EnterCriticalSection(&g_lock);
	int const slot = name_entry(vaddr);
	g_names[slot].vaddr = vaddr;
	g_names[slot].seen = GetTickCount();
	memset(g_names[slot].name, 0, 16);
	memcpy(g_names[slot].name, name, strnlen(name, 15));
	LeaveCriticalSection(&g_lock);
}

/* Starts ZeroTier with g_ztcfg's session (host, a code, or neither = idle). */
static int zt_boot(void)
{
	char v[16] = { 0 };
	if (GetEnvironmentVariableA("YRQOL_ZT_PORT", v, sizeof v) > 0) g_ztcfg.port = (unsigned short)atoi(v);
	zt_resolve_dir();
	g_ztcfg.storage = g_ztdir;
	g_ztcfg.deliver = zt_deliver;
	g_ztcfg.log = logf_;
	g_ztcfg.notice = zt_notice;
	g_ztcfg.left = zt_left;
	g_ztcfg.name_of = zt_name_of;
	g_ztcfg.name_learn = zt_name_learn;
	g_ztcfg.statusMs = g_log ? 5000 : 0;   /* YRQOL_NETLOG: a "zt: tick" line every 5 s */
	/* Strangers wait at the door of our room (on unless HostApproval=no; run-tests turns
	   it off for the tests whose netpeer joiners aren't friends). */
	g_ztcfg.approval = 1;
	if (setting("YRQOL_HOST_APPROVAL", "HostApproval", v, sizeof v) && (v[0] == '0' || v[0] == 'n' || v[0] == 'N' || v[0] == 'f' || v[0] == 'F'))
		g_ztcfg.approval = 0;
	/* Open rooms run under a throwaway ID, for everyone
	   (no toggle). Not a player setting: YRQOL_ZT_ROOMID=0 or [QoL] ZtRoomId=no turns it off (development only). */
	g_ztcfg.roomId = 1;
	if (setting("YRQOL_ZT_ROOMID", "ZtRoomId", v, sizeof v) && (v[0] == '0' || v[0] == 'n' || v[0] == 'N' || v[0] == 'f' || v[0] == 'F'))
		g_ztcfg.roomId = 0;
	return zt_start(&g_ztcfg);
}

/* Host approval: the next stranger at our room's door (node = 10 hex digits, name from
   its identity), whether it still calls, the host's answer (allow: 1, 0 = deny, -1 = not now); joiner: 1 while the host has us waiting at the door. */
__declspec(dllexport) int __cdecl YRQoL_Net_DoorPending(char* node, char* name, int size)
{
	uint64_t n = 0;
	if (node) node[0] = 0;
	if (!g_zt || !zt_door_pending(&n, name, size)) return 0;
	if (node) _snprintf(node, 11, "%010llx", (unsigned long long)n);
	return 1;
}

__declspec(dllexport) int __cdecl YRQoL_Net_DoorStillThere(const char* node)
{
	return g_zt && node ? zt_door_still_there(_strtoui64(node, NULL, 16)) : 0;
}

__declspec(dllexport) int __cdecl YRQoL_Net_DoorDenies(const char* node)
{
	return g_zt && node ? zt_door_denies(_strtoui64(node, NULL, 16)) : 0;
}

__declspec(dllexport) void __cdecl YRQoL_Net_DoorDecide(const char* node, int allow)
{
	if (g_zt && node) zt_door_decide(_strtoui64(node, NULL, 16), allow);
}

__declspec(dllexport) int __cdecl YRQoL_Net_DoorWaiting(void)
{
	return g_zt ? zt_door_waiting() : 0;
}

static void zt_configure(void)
{
	zt_config cfg = { 0 };
	char v[64] = { 0 };
	static char dir[MAX_PATH] = "zerotier";
	if (setting("YRQOL_ZT_HOST", "ZtHost", v, sizeof v) && (v[0] == '1' || v[0] == 'y' || v[0] == 'Y' || v[0] == 't' || v[0] == 'T'))
		cfg.host = 1;
	else if (GetEnvironmentVariableA("YRQOL_ZT_CODE_DIR", dir, sizeof dir) > 0) {   /* tests: code from a folder */
		char path[MAX_PATH], line[32] = { 0 }, sec[8] = { 0 };
		snprintf(path, sizeof path, "%s\\room\\identity.public", dir);   /* a host on an Open room: its room identity */
		FILE* fp = fopen(path, "r");
		if (!fp) { snprintf(path, sizeof path, "%s\\identity.public", dir); fp = fopen(path, "r"); }
		if (fp) { fgets(line, sizeof line, fp); fclose(fp); }
		line[10] = 0;
		GetEnvironmentVariableA("YRQOL_ZT_SECRET", sec, sizeof sec);
		strcpy(dir, "zerotier");
		if (zt_make_code(_strtoui64(line, NULL, 16), sec, cfg.code) != 0) return;
	} else if (setting("YRQOL_ZT_CODE", "ZtJoinCode", v, sizeof v) && v[0]) {
		if (zt_parse_code(v, cfg.code) != 0) {
			g_zt = 1;
			logf_("zt: the join code is not valid: staying on LAN");
			g_zt = 0;
			SecureZeroMemory(v, sizeof v);
			return;
		}
	} else
		return;
	SecureZeroMemory(v, sizeof v);
	if (cfg.host && GetEnvironmentVariableA("YRQOL_ZT_SECRET", v, sizeof v) > 0) memcpy(cfg.secret, v, sizeof cfg.secret - 1);
	SecureZeroMemory(v, sizeof v);
	g_ztcfg = cfg;
	SecureZeroMemory(&cfg, sizeof cfg);
	g_zt = 1;
	logf_("zt: online mode (%s; code not logged)", g_ztcfg.host ? "host" : "join");
	if (g_peerPort) { logf_("zt: netpeer copy off in online mode"); g_peerPort = 0; }
	if (zt_boot() != 0) g_zt = 0;
}

/* ---- the Multiplayer hub: our Phobos picks LAN or online at runtime ----
   Called from the game's menus while no lobby is open (the game opens its IPX sockets when it enters the lobby, and
   the mode decides how they are bound). */

/* Starts ZeroTier (idle) if it isn't running, so the node is warm and our code is known by the time the player
   hosts or joins. 0 = running or starting, -1 = it failed to start in this game
   (it is not started again until the game restarts). */
__declspec(dllexport) int __cdecl YRQoL_Net_Warm(void)
{
	if (zt_state()) return 0;
	if (zt_failed()) return -1;
	memset(&g_ztcfg, 0, sizeof g_ztcfg);
	logf_("zt: starting (idle) for the Multiplayer screen");
	return zt_boot();
}

/* mode 0 = LAN (plain, as with ipxemu), 1 = host online (newCode = 1: a new code, the old one stops working; 2: the
   same unless YRQOL_ZT_SECRET pins the secret, which the hub's Host Game uses),
   2 = join `code` online. Returns 0, -1 for a code that isn't valid, -2 when ZeroTier can't start, -3 while the
   game is in a lobby (sockets open). */
__declspec(dllexport) int __cdecl YRQoL_Net_SetMode(int mode, const char* code, int newCode)
{
	if (g_ipxOpen > 0) return -3;
	if (mode == 0) {
		if (zt_state()) zt_session(0, NULL, 0);
		g_zt = 0;
		logf_("mode: LAN");
		return 0;
	}
	if (mode == 2) {
		char canon[ZT_CODE_LEN + 1];
		int bad = !code || zt_parse_code(code, canon) != 0;
		SecureZeroMemory(canon, sizeof canon);
		if (bad) return -1;
	}
	if (YRQoL_Net_Warm() != 0) return -2;
	int r = zt_session(mode == 1, mode == 2 ? code : NULL, mode == 1 ? newCode : 0);
	if (r != 0) return r;
	g_zt = 1;
	if (g_peerPort) { logf_("zt: netpeer copy off in online mode"); g_peerPort = 0; }
	logf_("mode: online %s", mode == 1 ? "host" : "join");
	return 0;
}

/* The join screen gave up ("Can't reach lobby." and the like). End the join
   session at once, even while the game's lobby socket is still open (SetMode refuses then): a host answering a moment
   later is no longer connected to, nor kept in the background. Online mode stays on (the open socket is the game's);
   the hub's SetMode(0) finishes the switch once the socket closes. 0 = done, -1 = no join session. */
__declspec(dllexport) int __cdecl YRQoL_Net_GiveUpJoin(void)
{
	if (!g_zt || !zt_state() || zt_session_kind() != 2) return -1;
	int r = zt_session(0, NULL, 0);
	if (r == 0) logf_("mode: join given up (idle)");
	return r;
}

/* Reconnect: 1 = we play online and our own side is offline (below), so the silence
   in a match is on our side (the reconnect dialog then says so and offers no Drop). */
/* ZeroTier's node-offline event alone is not proof.
   On some PCs it flips on and off all session (25 s online, minutes offline) while the players talk fine, and a
   friend's drop then read "You lost your connection." on the side whose internet was fine. Our side counts as
   offline only when all three agree: ZeroTier says offline, no player was heard from for 5 s, and Windows sees no
   internet (no adapter up with a default gateway, or the network list says no internet: Windows' own connectivity
   check, no traffic of ours). Windows is asked at most every 2 s (called once per dialog pass).
   YRQOL_TEST_NODEOFFLINE=1 fakes ZeroTier's flag (tests). */
#include <iphlpapi.h>
#include <netlistmgr.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

static int adapter_with_gateway(void)
{
	ULONG size = 16 * 1024;
	IP_ADAPTER_ADDRESSES* list = NULL;
	ULONG r = ERROR_BUFFER_OVERFLOW;
	int found = 1;   /* unknown = assume up: never blame the player on a failed query */
	for (int tries = 0; tries < 3 && r == ERROR_BUFFER_OVERFLOW; tries++) {
		free(list);
		list = (IP_ADAPTER_ADDRESSES*)malloc(size);
		if (!list) return 1;
		r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST
			| GAA_FLAG_SKIP_DNS_SERVER, NULL, list, &size);
	}
	if (r == NO_ERROR) {
		found = 0;
		for (IP_ADAPTER_ADDRESSES* a = list; a; a = a->Next)
			if (a->OperStatus == IfOperStatusUp && a->IfType != IF_TYPE_SOFTWARE_LOOPBACK && a->FirstGatewayAddress) found = 1;
	}
	free(list);
	return found;
}

static int windows_says_internet(void)   /* 1 internet / unknown, 0 Windows says none */
{
	int yes = 1;
	HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	INetworkListManager* m = NULL;
	if (SUCCEEDED(CoCreateInstance(&CLSID_NetworkListManager, NULL, CLSCTX_ALL, &IID_INetworkListManager, (void**)&m)) && m) {
		NLM_CONNECTIVITY c = NLM_CONNECTIVITY_DISCONNECTED;
		if (SUCCEEDED(m->lpVtbl->GetConnectivity(m, &c)))
			yes = (c & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET)) != 0;
		m->lpVtbl->Release(m);
	}
	if (SUCCEEDED(init)) CoUninitialize();
	return yes;
}

static int local_network_up(void)
{
	static DWORD at;
	static int up = 1;
	DWORD now = GetTickCount();
	if (at && now - at < 2000) return up;
	at = now | 1;
	int found = adapter_with_gateway() && windows_says_internet();
	if (found != up) logf_("zt: Windows says the internet is %s", found ? "up" : "down");
	up = found;
	return up;
}

__declspec(dllexport) int __cdecl YRQoL_Net_Offline(void)
{
	static int fake = -1;
	if (fake < 0) { const char* t = getenv("YRQOL_TEST_NODEOFFLINE"); fake = t && *t == '1'; }
	if (!g_zt || !(zt_offline() || fake)) return 0;
	if (zt_heard_ms() < 5000) return 0;   /* someone still talks to us: our link works */
	return local_network_up() ? 0 : 1;
}

/* 1 = our node is still not online although Windows says the internet is up. UDP is
   probably blocked on this network: ZeroTier's fallback, its public TCP relay, takes the connection and never answers.
   The caller decides how long "still" is (the hub: 45 s). */
__declspec(dllexport) int __cdecl YRQoL_Net_Blocked(void)
{
	return zt_state() == 1 && local_network_up();
}

/* Called by our Phobos's crash handler right before the dump is written: no invite code,
   secret, session key or node ID may stay in the memory a dump holds. ids: the node IDs our hub knows (ten hex digits
   each, one after another). Returns the places an ID was replaced in. */
static char g_ptok[64][ZT_FTOK_LEN + 1];   /* (below) */
__declspec(dllexport) int __cdecl YRQoL_Net_Scrub(const char* ids)
{
	zt_scrub_path(g_ztdir, sizeof g_ztdir);   /* the identity folder; the room's is inside it */
	SecureZeroMemory(&g_ztcfg, sizeof g_ztcfg);
	SecureZeroMemory(g_ptok, sizeof g_ptok);   /* friends' tokens */
	return zt_scrub(ids);
}

/* ... and before a full-memory dump, after YRQoL_Net_Scrub. Returns the copies wiped. */
__declspec(dllexport) int __cdecl YRQoL_Net_ScrubCopies(void) { return zt_scrub_copies(); }

/* 0 LAN, 1 online host, 2 online joiner. */
__declspec(dllexport) int __cdecl YRQoL_Net_GetMode(void)
{
	return g_zt ? (zt_session_kind() == 1 ? 1 : 2) : 0;
}

/* The match file of an online match keeps its room: the code (canonical, out of at least
   ZT_CODE_LEN + 1 chars) and whether we host it. Returns 1 host, 2 joiner, 0 not online, -1 not known. Never log it. */
__declspec(dllexport) int __cdecl YRQoL_Net_RoomOf(char* out, int size)
{
	if (!out || size < ZT_CODE_LEN + 1) return -1;
	out[0] = 0;
	if (!g_zt) return 0;
	char code[ZT_CODE_LEN + 1];
	int const kind = zt_session_code(code);
	if (kind > 0) memcpy(out, code, ZT_CODE_LEN + 1);
	SecureZeroMemory(code, sizeof code);
	return kind > 0 ? kind : -1;
}

/* A game started again after a crash takes up its online match's room before the LAN screen
   asks to get back in: joining the code again (host = 0), or hosting it again with the same code (host = 1; the
   match's players, addrs in network order, come back in past friends only and the door). 0 = done, else
   YRQoL_Net_SetMode's error. */
__declspec(dllexport) int __cdecl YRQoL_Net_RejoinRoom(const char* code, int host, const unsigned* addrs, int n)
{
	int r = host ? YRQoL_Net_SetMode(1, NULL, 0) : YRQoL_Net_SetMode(2, code, 0);
	if (r != 0) {
		logf_("rejoin: could not take up the online room again (%d)", r);
		return r;
	}
	if (host && addrs && n > 0) {
		uint32_t v[8];
		int k = 0;
		for (int i = 0; i < n && k < 8; i++) if (addrs[i]) v[k++] = ntohl(addrs[i]);
		zt_rejoin_allow(v, k);
	}
	logf_("rejoin: back in the online room as %s", host ? "host" : "joiner");
	return 0;
}

/* The online state for the status line: zt_state() (0 off .. 4 refused) and the member count. */
__declspec(dllexport) int __cdecl YRQoL_Net_State(int* members)
{
	if (members) *members = zt_state() >= 2 ? zt_member_count() : 0;
	return zt_state();
}

/* This install's invite code as the player sees it, "XXXX-XXXX-XXXX" (15 characters + zero); 0 = known. The code
   is never logged. */
__declspec(dllexport) int __cdecl YRQoL_Net_MyCode(char* out, int size)
{
	char c[ZT_CODE_LEN + 1];
	if (size < 15 || zt_my_code(c) != 0) { if (size > 0) out[0] = 0; return -1; }
	_snprintf(out, size, "%.4s-%.4s-%.4s", c, c + 4, c + 8);
	out[size - 1] = 0;
	SecureZeroMemory(c, sizeof c);
	return 0;
}

/* The same, made from our real identity, so the hub's Friend Code stays the
   player's own while an Open room runs under a throwaway one. 0 = known. Never logged. */
__declspec(dllexport) int __cdecl YRQoL_Net_MyRealCode(char* out, int size)
{
	char c[ZT_CODE_LEN + 1];
	if (size < 15 || zt_real_code(c) != 0) { if (size > 0) out[0] = 0; return -1; }
	_snprintf(out, size, "%.4s-%.4s-%.4s", c, c + 4, c + 8);
	out[size - 1] = 0;
	SecureZeroMemory(c, sizeof c);
	return 0;
}

/* Host only: a new code for the room we host, while the room is open (the game room's New code button). The old
   code stops working at once; players already in the room lose the connection (their key is the old one). 0 = done,
   -1 not hosting online. */
__declspec(dllexport) int __cdecl YRQoL_Net_NewCode(void)
{
	if (!zt_state()) return -1;
	if (zt_session_kind() == 0) {   /* the hub: no room yet, the next one uses the new code */
		int r0 = zt_new_secret();
		if (r0 == 0) logf_("mode: idle, new code");
		return r0;
	}
	if (!g_zt || zt_session_kind() != 1) return -1;
	int r = zt_session(1, NULL, 1);
	if (r == 0) {
		logf_("mode: online host, new code");
		/* The players in our room can't reach us any more (their key is the
		   old one) and were told why in the goodbye. Hand our game each one's sign-off now, so the room says
		   "X left the game." at once instead of "Lost contact with X." when they go silent. */
		for (int i = g_njoiners - 1; i >= 0; i--) {
			char name[16];
			memcpy(name, g_joiners[i].name, 16);
			uint32_t const addr = g_joiners[i].addr;
			joiner_drop(i);
			if (g_lobbySock) put_lobby(ntohl(addr), 10, name, NULL);
		}
	}
	return r;
}

/* Friends-only room: the hub's Host Game pop-up sets it before the room opens (it stays for
   the rematch room). 1 = only players on our friends list get in; 0 = open (anyone with the Room Code). */
__declspec(dllexport) void __cdecl YRQoL_Net_SetFriendsOnly(int on)
{
	zt_set_friends_only(on);
	logf_("mode: room %s", on ? "friends only" : "open");
}

/* The match file keeps it, for a host that takes its room back after a crash. */
__declspec(dllexport) int __cdecl YRQoL_Net_FriendsOnly(void)
{
	return zt_friends_only();
}

/* ---- friends ----
   Our Phobos keeps the friends list (node IDs) and our status, and passes both down every menu pass; zt.c tells
   every friend. When a match starts (cmd 11, above) the status becomes "In a match" by itself: no menu pass runs in
   a match, and for a few seconds the menus' last word ("Hosting...") is ignored. */
static uint64_t g_pfriends[64];
static int g_npfriends, g_npreq;   /* the last g_npreq: friend requests we sent */
static char g_ptok[64][ZT_FTOK_LEN + 1];   /* the requests' friend tokens, in order */
static char g_pname[32];
static DWORD g_pmatchAt;

static void presence_match(void)   /* not under g_lock (lock order: zt.c's member lock, then ours) */
{
	char blob[64], tok[64][ZT_FTOK_LEN + 1];
	uint64_t friends[64];
	EnterCriticalSection(&g_lock);
	g_pmatchAt = GetTickCount();
	int n = g_npfriends, nreq = g_npreq;
	memcpy(friends, g_pfriends, sizeof friends);
	memcpy(tok, g_ptok, sizeof tok);
	_snprintf(blob, sizeof blob, "%s\tIn a match\t", g_pname);
	blob[sizeof blob - 1] = 0;
	LeaveCriticalSection(&g_lock);
	if (zt_state()) zt_presence_set(friends, n, nreq, blob, tok[0]);
	SecureZeroMemory(tok, sizeof tok);
}

/* friends: node IDs as hex, comma-separated, friend requests we sent marked "?" ("0123456789,?abcdef0123"), a
   request optionally followed by ":" and the friend token from their Friend Code ("?abcdef0123:K7QX2"; board
   without it, a player on the new build drops the request);
   blob: "name\tstatus\tcode" (code only while hosting; requests get our name only). */
/* the game is closing (our Phobos, before it ends the process): friends see us offline at once */
__declspec(dllexport) void __cdecl YRQoL_Net_Goodbye(void)
{
	if (zt_state() >= 2) zt_presence_bye();
}

__declspec(dllexport) void __cdecl YRQoL_Net_SetPresence(const char* friends, const char* blob)
{
	if (!zt_state()) return;
	EnterCriticalSection(&g_lock);
	uint64_t req[64];
	int n = 0, nreq = 0;
	memset(g_ptok, 0, sizeof g_ptok);
	for (const char* p = friends; p && *p && n + nreq < 64; ) {
		int isReq = *p == '?';
		if (isReq) p++;
		char* end = NULL;
		uint64_t v = _strtoui64(p, &end, 16);
		if (end == p) break;
		const char* tok = NULL;
		if (*end == ':') {   /* the request's friend token */
			tok = end + 1;
			end = (char*)tok + strcspn(tok, ",");
		}
		if (v && isReq) {
			if (tok && end - tok == ZT_FTOK_LEN) memcpy(g_ptok[nreq], tok, ZT_FTOK_LEN);
			req[nreq++] = v;
		}
		else if (v) g_pfriends[n++] = v;
		p = *end == ',' ? end + 1 : end;
	}
	memcpy(g_pfriends + n, req, nreq * sizeof *req);
	g_npreq = nreq;
	n += nreq;
	g_npfriends = n;
	const char* tab = blob ? strchr(blob, '\t') : NULL;
	if (tab) { int l = (int)(tab - blob); if (l > 31) l = 31; memcpy(g_pname, blob, l); g_pname[l] = 0; }
	int inMatch = g_pmatchAt && GetTickCount() - g_pmatchAt < 8000;
	uint64_t copy[64];
	char tok[64][ZT_FTOK_LEN + 1];
	memcpy(copy, g_pfriends, sizeof copy);
	memcpy(tok, g_ptok, sizeof tok);
	LeaveCriticalSection(&g_lock);
	if (!inMatch) zt_presence_set(copy, n, nreq, blob ? blob : "", tok[0]);
	SecureZeroMemory(tok, sizeof tok);
}

/* Our friend token: the private 5 characters at the end of our Friend Code. out gets
   them (size >= 6); 0 = done, -1 = not online yet. Never logged. */
__declspec(dllexport) int __cdecl YRQoL_Net_FriendToken(char* out, int size)
{
	if (!out || size < ZT_FTOK_LEN + 1) return -1;
	out[0] = 0;
	if (!zt_state() || zt_friend_token(out, size) != 0) { out[0] = 0; return -1; }
	return 0;
}

/* The i-th node heard from lately: 1 with node (10 hex digits), blob, round trip (0 = not yet) and path. */
__declspec(dllexport) int __cdecl YRQoL_Net_Presence(int i, char* node, char* blob, int size, int* rtt, int* path)
{
	uint64_t v = 0;
	int age = 0;
	if (zt_presence_get(i, &v, blob, size, &age, rtt, path) != 0) return 0;
	if (node) _snprintf(node, 11, "%010llx", (unsigned long long)v);
	return 1;
}

/* The friend request we sent to an Open room's node was accepted, and the
   host is really `real` (both 10 hex digits + NUL, 11 bytes): the hub moves its "request sent" row there. 0 = none. */
__declspec(dllexport) int __cdecl YRQoL_Net_Accepted(char* asked, char* real)
{
	uint64_t a = 0, r = 0;
	if (!zt_accepted(&a, &r)) return 0;
	_snprintf(asked, 11, "%010llx", (unsigned long long)a);
	_snprintf(real, 11, "%010llx", (unsigned long long)r);
	return 1;
}

/* The node ID in an invite code (10 hex digits; "" = not a code), so a friend can be added from their code. */
__declspec(dllexport) int __cdecl YRQoL_Net_CodeNode(const char* code, char* node)
{
	uint64_t v = code ? zt_code_node(code) : 0;
	node[0] = 0;
	if (!v) return -1;
	_snprintf(node, 11, "%010llx", (unsigned long long)v);
	return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved)
{
	(void)h; (void)reserved;
	if (reason == DLL_PROCESS_ATTACH) {
		InitializeCriticalSection(&g_lock);
		for (int i = 0; i < MAX_IPX; i++) g_ipx[i] = INVALID_SOCKET;
		g_t0 = GetTickCount();
		char v[16];
		g_log = GetEnvironmentVariableA("YRQOL_NETLOG", v, sizeof v) > 0 ? atoi(v) : 0;   /* 2 = whole packets */
		if (GetEnvironmentVariableA("YRQOL_NET_PEERPORT", v, sizeof v) > 0)
			g_peerPort = (unsigned short)atoi(v);
		logf_("Battle Lab network layer loaded (LAN mode%s)", g_peerPort ? ", netpeer copy on" : "");
		{
			sx_host host = { sx_send_cb, sx_peers_cb, sx_is_peer_cb, sx_heard_cb, sx_learn_cb, logf_, sx_reply_cb, sx_send_any_cb };
			sx_init(&host);
		}
		{
			mx_host host = { mx_send_cb, logf_ };
			mx_init(&host);
			host.send = px_send_cb;
			px_init(&host);
		}
		zt_configure();
	}
	return TRUE;
}
