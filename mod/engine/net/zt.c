/*
 * Battle Lab online transport over ZeroTier (libzt). Design in
 * docs/MULTIPLAYER-ONLINE.md ("Transport frames"). See zt.h for the interface.
 *
 * Network: the no-account ad-hoc network ff0000ffff000000 (no controller, no broadcast). The host is the anchor:
 * a joiner knows the host's node ID from the code, computes its 6plane address and says hello; the host answers
 * every member with the member list (and repeats it every 3 s as a heartbeat); members then send to each other
 * directly. A "broadcast" is one unicast per member.
 *
 * Every frame is signed (HMAC-SHA256, first 16 bytes). ZeroTier does not check the IPv6 source address inside a frame
 * (a modified client can send from another node's address), so the source address proves nothing by itself: every
 * session frame is signed with a key per pair of nodes made from both ZeroTier identities and the code ("session
 * keys" below); only the session key frame (11), which carries the sender's public identity, is signed with the
 * code's own key (and the version refusal kept for older versions, "old-format frames" below). The sender field must
 * also match the address the frame came from; anything else is dropped.
 *
 * Frame (all little-endian except node IDs, which are 5 bytes big-endian):
 *   0  u32 magic "BLZ1"   4 u8 type   5 u8 flags   6 u16 IPX source socket   8 u16 IPX destination socket
 *   10 sender node (5)    15 u8 0     16 payload    end: 16-byte tag over everything before it
 * Types: 1 hello (joiner -> host: the joiner's identity text), 2 members (host -> all: u8 count + count node IDs),
 *        3 data (a game packet), 4 bye (leaving), 5 refused (host -> joiner: the host's identity text; versions or
 *        gameplay files differ), 6 ping (u32 sender's tick) / 7 pong (the ping's payload
 *        back), every member to every member every 2 s, 8 presence (friends, outside any session), 9 wait / 10 denied
 *        (host -> joiner at the door), 11 session key (u8 length + the sender's public identity; flags 1 = send me yours).
 *
 * What's in this file, in order (each part starts with a "---- name ----" comment):
 *   code                 reading and writing Room Codes (zt_parse_code)
 *   crypto               the frame tag (HMAC-SHA256) and key derivation, through Windows CNG
 *   version gate         the identity text a joiner sends in hello and the host sends back in refused
 *   members              the member list the host keeps and repeats to everyone
 *   frames               building, signing and sending frames
 *   friends' presence    telling each friend what we are doing
 *   friend token         MULTIPLAYER-ONLINE.md "Friend token"
 *   friend keys          per-friend keys (with ztid.cpp)
 *   friends' public identities on disk   friends.public, so an Open room's host can tell a friend it hosts
 *   friend requests      friend requests through the throwaway room node (streamer mode)
 *   host approval        the "door": joiners waiting for the host's yes or no, Room Code guess counting
 *   session keys         the key per pair of nodes every session frame is signed with (T_SKEY)
 *   version gate: refusals   the host's "couldn't join" line, the joiner's "you can't join" message
 *   old-format frames    the one exchange kept with Battle Lab 0.2.x (frames tagged with the code's key alone): its
 *                        version refusal, so an older player is told to update
 *   receiving            on_frame(): checks every incoming frame and handles each type
 *   timers               ping_all() and timers(): heartbeat, pings, timeouts
 *   ZeroTier events      libzt's own thread (peer and network events)
 *   the second UDP port  kept across a restart, so a friend's path to it still works
 *   throwaway room identity, then net_up(): join the ad-hoc network and open our socket
 *   sessions             host, join a code or idle, switched at runtime; the public zt_* calls
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include "ZeroTierSockets.h"
#include "zt.h"

#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define F_MAGIC 0x315A4C42u
#define F_HDR 16
#define F_TAG 16
#define F_MAX 1600
#define T_HELLO 1
#define T_MEMBERS 2
#define T_DATA 3
#define T_BYE 4
#define T_REFUSED 5
#define T_PING 6
#define T_PONG 7
#define T_PRESENCE 8            /* friends' status: outside any session */
#define T_WAIT 9                /* host -> joiner: you're at the door, the host is asked */
#define T_DENIED 10             /* host -> joiner: the host didn't let you in */
#define T_SKEY 11               /* our public identity, signed with the code's key ("session keys") */
#define S_WANT 1                /* T_SKEY flags: send me yours */
#define D_FINAL 2               /* T_DENIED flags: turned away twice, no more asking in this room */
#define D_FRIENDS 1             /* T_DENIED flags: the room is for the host's friends only */
#define B_NEWCODE 1             /* T_BYE flags: the host made a new room code */
#define B_REJOIN 2              /* T_BYE flags: a rejoin try of the host failed */
#define M_PARTIAL 1             /* T_MEMBERS flags: a host taking its room back after a restart may not know every member
                                   yet, so nobody it leaves out is dropped */
#define PING_MS 2000
#define REFUSED_NOTICE_MS 60000  /* host: tell the player about the same turned-away joiner at most once a minute */
#define REFUSED_NOTICE_GAP_MS 5000  /* host: and about any turned-away joiner at most once in 5 s */
/* A stranger (not a friend, never in this room) with the Room Code could rotate sender IDs and keep a "couldn't join"
   line in the host's chat every 5 s. Their lines carry none of their own text (no name, no version: "A player
   couldn't join: they have a different Battle Lab version.") and come at most once a minute from all strangers
   together. */
#define REFUSED_NOTICE_STRANGER_GAP_MS 60000
#define APP_PORT 7460            /* our UDP port inside the ZeroTier network */
#define MAX_MEMBERS 16
#define HELLO_MS 1000            /* joiner, until the host answers */
#define KEEPALIVE_MS 3000        /* joiner hello / host member list once connected */
#define SILENT_MS 15000          /* a member (or the host) not heard from this long is gone */
#define MATCH_SILENT_MS (3u * 3600 * 1000)   /* ... during a match (the game's reconnect
                                    dialog decides when a player is dropped, so the session keeps them) */
#define MATCH_RECENT_MS 60000    /* a match packet within this long = we are in a match */

typedef struct {
	uint64_t node;
	uint32_t vaddr;
	DWORD lastSeen;
	int path;                    /* 0 unknown, 1 relayed, 2 direct */
	int rtt;                     /* round trip, ms: the middle of the last readings (0 = not measured yet) */
	int pings[5], npings;        /* those readings, the newest replacing the oldest */
	uint32_t pingNonce[3];       /* our last pings' random values: a pong counts only if it echoes one (a member */
	DWORD pingAt[3];             /* could otherwise set its reading anywhere from 1 ms to 10 s); when each went */
} member_t;

static zt_config g_cfg;
static volatile DWORD g_matchSeen;    /* zt_match_activity: when the game last sent a match packet */
static volatile LONG g_inMatch;       /* a match packet went out and no lobby packet since (zt_lobby_activity) */
static volatile LONG g_nodeOffline;   /* ZeroTier says our node is offline (no internet, roots unreachable) */
static CRITICAL_SECTION g_mlock;
static member_t g_members[MAX_MEMBERS];
static int g_nmembers;
/* Counts the sessions closed. run()'s thread handles a frame while another thread may close this session and open the
   next (New code, Host Game again): a frame that began under the old one must add nobody, and answer nothing, in the
   new one, where its sender hasn't passed the door and may not know the code. Both under g_mlock. */
static volatile LONG g_sessGen;
static LONG g_frameGen;   /* g_sessGen when the frame in hand came in (run()'s thread) */
static int stale_frame(void);
static volatile LONG g_state;
static volatile LONG g_failed;   /* zt_failed() */
static volatile LONG g_scrubbed;   /* the game has crashed and zt_scrub ran */
static volatile LONG g_active = 1;
static uint64_t g_net, g_self, g_anchor;
static uint8_t g_key[32];
/* 1 while g_key holds a session's key. Idle = 0: an HMAC under the all-zero key is one anyone can compute, so
   on_frame takes no session frame then. */
static volatile LONG g_keyed = 0;
static int g_fd = -1;
static uint32_t g_selfVaddr;
/* Throwaway room identity (node_swap below run()). */
static uint64_t g_real;               /* our real node (the Friend Code); g_self is the node running now (0 = none) */
static volatile LONG g_roomWant;      /* the identity the session needs: 1 the room's, 0 our own */
static volatile LONG g_roomFresh;     /* 1 = the room identity must be a new one (Host Game while already on one) */
static volatile LONG g_onRoom;        /* run()'s node runs the room identity */
static volatile LONG g_roomBack;      /* the room was taken back after a crash, not newly hosted (room_offered) */
static DWORD g_lastHello, g_lastList, g_anchorSeen, g_lastPing;
static BCRYPT_ALG_HANDLE g_hmacAlg;
static char g_ident[ZT_IDENT_MAX];   /* our identity (version gate); "" = not known yet */
static char g_remoteVer[32];         /* the other side's Battle Lab version from the last version check (Copy details) */
static struct { uint64_t node, why; DWORD at; } g_refused[8];
static DWORD g_refusedNoticeAt = (DWORD)-REFUSED_NOTICE_GAP_MS;   /* host: the last "couldn't join" line, from anyone */
static DWORD g_refusedStrangerAt = (DWORD)-REFUSED_NOTICE_STRANGER_GAP_MS;   /* host: the last such line about a stranger */
/* A hello of a session that just said goodbye (sent before its T_BYE, arriving
   after it) put the player straight back in the member list, and the next session from that PC was then "known" and
   skipped the version gate. The host ignores hellos from a node for BYE_QUIET_MS after its goodbye (a player coming
   back calls again every second, so it only waits a moment). Caller holds g_mlock. */
#define BYE_QUIET_MS 2000
static struct { uint64_t node; DWORD at; } g_byeQuiet[8];
static volatile LONG g_doorWaitAt;   /* joiner: the last T_WAIT from the host */
/* A host that turned us away at its door is not asked again for DENY_HOLD_MS (the
   joiner pressing Join over and over would pester it). One minute,
   and after it the joiner may ask once more: the host is asked again, and a second Deny stands for as long as the
   room is open (T_DENIED with D_FINAL; before, the first Deny did, so the retry the wait promised never got through).
   Both sides keep the minute: ours here, the host's in its door record. Tests: YRQOL_TEST_DENYHOLD=<seconds>. */
#define DENY_HOLD_MS 60000
static DWORD deny_hold_ms(void)
{
	static DWORD ms;
	if (!ms) {
		char v[16];
		ms = DENY_HOLD_MS;
		if (GetEnvironmentVariableA("YRQOL_TEST_DENYHOLD", v, sizeof v) > 0 && atoi(v) > 0) ms = (DWORD)atoi(v) * 1000;
	}
	return ms;
}
static uint64_t g_deniedHost;
static DWORD g_deniedAt;
static DWORD g_deniedShownAt;   /* joiner: when the last T_DENIED notice was shown, and its flags (state 4 repeats, below) */
static int g_deniedShownFlags;
static void door_reset(int all);
static DWORD g_doorStallUntil;   /* test: see zt_door_decide */
/* A host whose game was started again after a crash takes its room back with the same code;
   the players of its match (their virtual addresses, which follow from node and code) come back in past friends only
   and the door, as they were in before. The version gate still applies. Cleared by every zt_session. */
static uint32_t g_rejoinVaddr[8];
static int g_nrejoin;
/* Such a host is not back in its match yet. If the try fails, its game closes
   its socket and says goodbye, and the players' games stopped calling it (T_BYE in a match), so a second try got no
   answer: only they can call, it doesn't know their nodes. That goodbye says B_REJOIN now and they go on calling. */
static volatile LONG g_rejoinTry;
/* Such a host's first list names only the player who called first, and the
   others used to drop each other for 1 to 2 s, until they had called too. Its lists say M_PARTIAL until it is back in the
   match: a player adds who they name and drops nobody (a player who really leaves says goodbye itself). */
static int members_flags(void) { return g_rejoinTry ? M_PARTIAL : 0; }
static struct { uint64_t node; int path; } g_paths[32];   /* ZeroTier's last path event per peer (members or not yet) */
/* PCs ZeroTier has listed on this node: each proved its identity to ZeroTier, which the address in our frames doesn't.
   The newest 256; its root servers are left out (they never call, but anyone can name them). Under g_mlock. */
#define PEERS 256
static uint64_t g_peers[PEERS];
static unsigned g_npeers;
static int is_peer(uint64_t node)
{
	for (int i = 0; i < PEERS; i++) if (node && g_peers[i] == node) return 1;
	return 0;
}
static void peer_add(uint64_t node) { if (node && !is_peer(node)) g_peers[g_npeers++ % PEERS] = node; }

static const char B32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

#define LOG(...) do { if (g_cfg.log) g_cfg.log(__VA_ARGS__); } while (0)

/* Log lines another player's packets can cause as often as they like: per-sender limits alone don't hold, as the
   sender's address can be made up. One allowance for lines anyone can cause (who 0) and one for lines that take a place
   in our room (1), so a flood from outside never hides what happens in the room: a few in a row, then one every so
   often. What was left out is counted on the next line that goes out. Used by yrqolnet.c too. Any thread. */
#define LOG_N 2
static struct { volatile LONG busy; DWORD at; int used, skipped; } g_logCap[LOG_N];
static const struct { int burst; DWORD everyMs; } LOG_CAP[LOG_N] = { { 30, 10000 }, { 100, 2000 } };
int zt_log_ok(int who)
{
	DWORD const now = GetTickCount();
	int const i = who ? 1 : 0;
	int skipped = 0, ok;
	while (InterlockedCompareExchange(&g_logCap[i].busy, 1, 0)) Sleep(0);
	DWORD const back = (now - g_logCap[i].at) / LOG_CAP[i].everyMs;
	if (!g_logCap[i].used || back >= (DWORD)g_logCap[i].used) { g_logCap[i].used = 0; g_logCap[i].at = now; }
	else if (back) { g_logCap[i].used -= (int)back; g_logCap[i].at += back * LOG_CAP[i].everyMs; }
	ok = g_logCap[i].used < LOG_CAP[i].burst;
	if (ok) { g_logCap[i].used++; skipped = g_logCap[i].skipped; g_logCap[i].skipped = 0; }
	else g_logCap[i].skipped++;
	InterlockedExchange(&g_logCap[i].busy, 0);
	if (skipped) LOG("zt: (%d more lines caused by %s left out)", skipped, i ? "players in the room" : "packets from outside");
	return ok;
}
#define LOGN(...) do { if (g_cfg.log && zt_log_ok(0)) g_cfg.log(__VA_ARGS__); } while (0)   /* anyone can cause it */
#define LOGM(...) do { if (g_cfg.log && zt_log_ok(1)) g_cfg.log(__VA_ARGS__); } while (0)   /* our host or a member can */

/* ---- code ---- */
int zt_parse_code(const char* in, char* out)
{
	int n = 0;
	for (const char* p = in; p && *p; p++) {
		char c = *p;
		if (c == ' ' || c == '-' || c == '\t' || c == '\r' || c == '\n') continue;
		if (c >= 'a' && c <= 'z') c -= 32;
		if (c == 'I' || c == 'L') c = '1';
		if (c == 'O') c = '0';
		if (!strchr(B32, c) || c == 0) return -2;
		if (n >= ZT_CODE_LEN) return -1;
		out[n++] = c;
	}
	out[n] = 0;
	return n == ZT_CODE_LEN ? 0 : -1;
}

/* The Room Code is scrambled, so it no longer starts with the host's Friend Code and all
   12 characters change when the secret does. A 4-round Feistel permutation over the 60 bits (two 30-bit halves) with
   fixed round keys: anyone with the game can undo it (it hides, it doesn't encrypt). scripts/yrbot.py
   invite_code() does the same; keep the two in step. */
static const uint32_t SCRAMBLE_KEYS[4] = { 0x1B873593u, 0x2C1B3C6Du, 0x297A2D39u, 0x0B5297A4u };

static uint32_t scramble_round(uint32_t x, uint32_t k)
{
	uint32_t v = (x ^ k) * 0x2545F491u;
	v ^= v >> 15;
	v *= 0x846CA68Bu;
	v ^= v >> 16;
	return v & 0x3FFFFFFFu;
}

static uint64_t scramble(uint64_t v)
{
	uint32_t l = (uint32_t)(v >> 30) & 0x3FFFFFFFu, r = (uint32_t)v & 0x3FFFFFFFu;
	for (int i = 0; i < 4; i++) { uint32_t t = r; r = l ^ scramble_round(r, SCRAMBLE_KEYS[i]); l = t; }
	return ((uint64_t)l << 30) | r;
}

static uint64_t unscramble(uint64_t v)
{
	uint32_t l = (uint32_t)(v >> 30) & 0x3FFFFFFFu, r = (uint32_t)v & 0x3FFFFFFFu;
	for (int i = 3; i >= 0; i--) { uint32_t t = l; l = r ^ scramble_round(l, SCRAMBLE_KEYS[i]); r = t; }
	return ((uint64_t)l << 30) | r;
}

static uint64_t code_bits(const char* code)
{
	uint64_t v = 0;
	for (int i = 0; i < ZT_CODE_LEN; i++) v = (v << 5) | (uint64_t)(strchr(B32, code[i]) - B32);
	return unscramble(v);   /* 60 bits: node ID (40) << 20 | secret (20) */
}

static void make_code(uint64_t node, uint32_t secret20, char* out)
{
	uint64_t v = scramble(((node & 0xFFFFFFFFFFull) << 20) | (secret20 & 0xFFFFF));
	for (int i = 0; i < ZT_CODE_LEN; i++) out[i] = B32[(v >> (55 - 5 * i)) & 31];
	out[ZT_CODE_LEN] = 0;
}

static int secret_bits(const char* s, uint32_t* out)
{
	uint32_t v = 0;
	int n = 0;
	for (; *s; s++) {
		char c = *s;
		if (c >= 'a' && c <= 'z') c -= 32;
		const char* p = strchr(B32, c);
		if (!p || !c) return -1;
		v = (v << 5) | (uint32_t)(p - B32);
		n++;
	}
	if (n != 4) return -1;
	*out = v;
	return 0;
}

int zt_make_code(uint64_t node, const char* secret, char* out)
{
	uint32_t v;
	if (secret_bits(secret, &v) != 0) return -1;
	make_code(node, v, out);
	return 0;
}

/* ---- crypto (Windows CNG; nothing new to download) ---- */
static void sha256(const void* data, ULONG len, uint8_t out[32])
{
	BCRYPT_ALG_HANDLE alg;
	BCRYPT_HASH_HANDLE h;
	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
	BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0);
	BCryptHashData(h, (PUCHAR)data, len, 0);
	BCryptFinishHash(h, out, 32, 0);
	BCryptDestroyHash(h);
	BCryptCloseAlgorithmProvider(alg, 0);
}

static void hmac_k(const uint8_t* key, const void* data, ULONG len, uint8_t out[32])
{
	BCRYPT_HASH_HANDLE h;
	BCryptCreateHash(g_hmacAlg, &h, NULL, 0, (PUCHAR)key, 32, 0);
	BCryptHashData(h, (PUCHAR)data, len, 0);
	BCryptFinishHash(h, out, 32, 0);
	BCryptDestroyHash(h);
}

static void hmac(const void* data, ULONG len, uint8_t out[32])
{
	BCRYPT_HASH_HANDLE h;
	BCryptCreateHash(g_hmacAlg, &h, NULL, 0, g_key, sizeof g_key, 0);
	BCryptHashData(h, (PUCHAR)data, len, 0);
	BCryptFinishHash(h, out, 32, 0);
	BCryptDestroyHash(h);
}

/* A member's virtual address (what the game sees as its IPX node): keyed on the code, so it is the same on every
   member's PC and tells nothing about the node ID (logs show it). Never 0, 127.x or the broadcast address. */
static uint32_t vaddr_of(uint64_t node)
{
	uint8_t in[7] = { 'v', 'a' }, mac[32];
	for (int i = 0; i < 5; i++) in[2 + i] = (uint8_t)(node >> (32 - 8 * i));
	hmac(in, sizeof in, mac);
	uint32_t v = ((uint32_t)mac[0] << 24) | ((uint32_t)mac[1] << 16) | ((uint32_t)mac[2] << 8) | mac[3];
	uint8_t top = (uint8_t)(v >> 24);
	if (top == 0 || top == 127 || top == 255) v ^= 0x01000000u;
	return v;
}

static const char* vstr(uint32_t v, char* buf)
{
	sprintf(buf, "%u.%u.%u.%u", v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255);
	return buf;
}

/* ---- version gate: identity text ---- */
/* The gameplay files by group (the same files ModVersion.cpp's fingerprint covers), named in the player's messages.
   CnCNet-Spawner.dll is left out. Setup installs ship without it (games started
   from the menus never load it) while the dev copy and the Linux package have it, so counting it refused every
   Setup <-> Linux and Setup <-> dev-copy join. */
static const struct { const char* key; const char* files[3]; const char* one; const char* many; } k_groups[] = {
	{ "rules",  { "rulesmd.ini" },            "rules file is", "rules" },
	{ "art",    { "artmd.ini" },              "art file is", "art" },
	{ "ai",     { "aimd.ini" },               "AI file is", "AI" },
	{ "engine", { "Phobos.dll" },             "engine file (Phobos) is", "engine" },
};
#define N_GROUPS (int)(sizeof k_groups / sizeof k_groups[0])

static void fnv(uint64_t* h, const void* data, size_t n)
{
	const uint8_t* p = (const uint8_t*)data;
	for (size_t i = 0; i < n; i++) { *h ^= p[i]; *h *= 1099511628211ull; }
}

/* The hook DLLs a game normally loads (Phobos's YRQoL_GetHookDlls: load order, lower case, without the spawner). */
#define ZT_STANDARD_HOOKS "phobos.dll"

int zt_ident_build(const char* gameDir, const char* version, const char* name, const char* hooks, const char* tamper, char* out, int size)
{
	static uint8_t buf[64 * 1024];
	int o = snprintf(out, size, "v=%s\n", version && *version ? version : "?");
	for (int g = 0; g < N_GROUPS && o < size; g++) {
		uint64_t h = 14695981039346656037ull;
		for (int i = 0; i < 3 && k_groups[g].files[i]; i++) {
			const char* f = k_groups[g].files[i];
			char path[MAX_PATH];
			snprintf(path, sizeof path, "%s%s%s", gameDir && *gameDir ? gameDir : "", gameDir && *gameDir ? "\\" : "", f);
			fnv(&h, f, strlen(f) + 1);
			FILE* fp = fopen(path, "rb");
			if (!fp) { fnv(&h, "missing", 8); continue; }
			size_t n;
			while ((n = fread(buf, 1, sizeof buf, fp)) > 0) fnv(&h, buf, n);
			fclose(fp);
		}
		uint32_t v = (uint32_t)(h ^ (h >> 32));
		if (tamper && strcmp(tamper, k_groups[g].key) == 0) v ^= 1;
		o += snprintf(out + o, size - o, "%s=%08X\n", k_groups[g].key, v);
	}
	/* The hook DLLs this game actually loaded, in order: the same files started another way (another DLL loaded
	   too, a changed DLL list) run different code, so the gate compares the list too. */
	if (o < size) {
		const char* list = hooks && *hooks ? hooks : ZT_STANDARD_HOOKS;
		uint64_t h = 14695981039346656037ull;
		fnv(&h, list, strlen(list) + 1);
		uint32_t v = (uint32_t)(h ^ (h >> 32));
		if (tamper && strcmp(tamper, "hooks") == 0) v ^= 1;
		o += snprintf(out + o, size - o, "hooks=%08X\n", v);
	}
	char clean[16] = { 0 };   /* the player name: printable ASCII, the game's 15-character limit, no line breaks */
	int c = 0;
	for (const char* p = name ? name : ""; *p && c < 15; p++)
		if (*p >= 32 && *p < 127) clean[c++] = *p;
	if (o < size) o += snprintf(out + o, size - o, "name=%s\n", c ? clean : "A player");
	return o < size ? o : size - 1;
}

/* The other PC's version and name end up in our own lines ("X couldn't join:
   they have Battle Lab V.", the door box, "X was let in."), so only plain text gets through: a name keeps printable
   ASCII, a version only letters, digits and . + -, both at most 15 characters (the game's name limit). */
static void ident_clean(const char* key, char* s)
{
	int const ver = strcmp(key, "v") == 0;
	if (!ver && strcmp(key, "name") != 0) return;
	int o = 0;
	for (const unsigned char* p = (const unsigned char*)s; *p && o < 15; p++) {
		int const c = *p;
		int const ok = ver ? (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '.' || c == '+' || c == '-' : c >= 32 && c < 127;
		if (ok) s[o++] = (char)c;
	}
	s[o] = 0;
}

/* The value of key in an identity text ("" when absent); the version and name cleaned (ident_clean). */
static void ident_get(const char* ident, const char* key, char* out, int size)
{
	size_t kl = strlen(key);
	out[0] = 0;
	for (const char* p = ident; p && *p;) {
		const char* e = strchr(p, '\n');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		if (len > kl && p[kl] == '=' && strncmp(p, key, kl) == 0) {
			size_t n = len - kl - 1;
			if (n >= (size_t)size) n = size - 1;
			memcpy(out, p + kl + 1, n);
			out[n] = 0;
			ident_clean(key, out);
			return;
		}
		p = e ? e + 1 : p + len;
	}
}

/* Removes key's line from an identity text in place (zt_ident_compare then names the player "A player"). */
static void ident_drop_key(char* ident, const char* key)
{
	size_t kl = strlen(key);
	for (char* p = ident; p && *p;) {
		char* e = strchr(p, '\n');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		if (len > kl && p[kl] == '=' && strncmp(p, key, kl) == 0) {
			memmove(p, e ? e + 1 : p + len, strlen(e ? e + 1 : p + len) + 1);
			continue;
		}
		p = e ? e + 1 : p + len;
	}
}

int zt_ident_compare(const char* joiner, const char* host, char* jt, int js, char* ht, int hs)
{
	char vj[32], vh[32], name[32], a[16], b[16];
	ident_get(joiner, "v", vj, sizeof vj);
	ident_get(host, "v", vh, sizeof vh);
	ident_get(joiner, "name", name, sizeof name);
	if (!name[0]) strcpy(name, "A player");
	if (!vj[0] || !vh[0]) {   /* a build from before the version gate: nothing to compare, so never let it in */
		if (jt) snprintf(jt, js, "You can't join: the host's Battle Lab is a different version. You both need the same version.");
		if (ht) snprintf(ht, hs, "%s couldn't join: they have a different Battle Lab version.", name);
		return 1;
	}
	if (strcmp(vj, vh) != 0) {
		if (jt) snprintf(jt, js, "You can't join: the host has Battle Lab %s, you have %s. You both need the same version.", vh, vj);
		if (ht) snprintf(ht, hs, "%s couldn't join: they have Battle Lab %s.", name, vj);
		return 1;
	}
	int diff[N_GROUPS], n = 0;
	for (int g = 0; g < N_GROUPS; g++) {
		ident_get(joiner, k_groups[g].key, a, sizeof a);
		ident_get(host, k_groups[g].key, b, sizeof b);
		if (strcmp(a, b) != 0) diff[n++] = g;
	}
	if (!n) {
		/* Same files, but started with a different set of engine DLLs loaded (a changed start line). */
		ident_get(joiner, "hooks", a, sizeof a);
		ident_get(host, "hooks", b, sizeof b);
		if (strcmp(a, b) == 0) return 0;
		if (jt) snprintf(jt, js, "You can't join: your game was started with different engine files loaded than the host's. Start it with Battle Lab's Play button.");
		if (ht) snprintf(ht, hs, "%s couldn't join: their game was started with different engine files loaded.", name);
		return 1;
	}
	char what[96];   /* "rules file is" / "rules and art files are" / "rules, art and AI files are" */
	if (n == 1) snprintf(what, sizeof what, "%s", k_groups[diff[0]].one);
	else {
		int o = 0;
		for (int i = 0; i < n; i++)
			o += snprintf(what + o, sizeof what - o, "%s%s", i == 0 ? "" : i == n - 1 ? " and " : ", ", k_groups[diff[i]].many);
		snprintf(what + o, sizeof what - o, " files are");
	}
	if (jt) snprintf(jt, js, "You can't join: your %s different from the host's. Run setup again or reinstall Battle Lab.", what);
	if (ht) snprintf(ht, hs, "%s couldn't join: their %s different from yours.", name, what);
	return 1;
}

void zt_set_ident(const char* ident)
{
	if (!g_state) { snprintf(g_ident, sizeof g_ident, "%s", ident ? ident : ""); return; }
	EnterCriticalSection(&g_mlock);
	snprintf(g_ident, sizeof g_ident, "%s", ident ? ident : "");
	LeaveCriticalSection(&g_mlock);
}

/* ---- members ---- */
static member_t* find_node(uint64_t node)
{
	for (int i = 0; i < g_nmembers; i++)
		if (g_members[i].node == node) return &g_members[i];
	return NULL;
}

static void drop_at(int i, int reason);

/* With every place taken, a newcomer used to be ignored without a
   word (no member list: "Can't reach lobby."). It now takes the place of the member heard from longest ago, when that
   one has missed three keepalives and no match is on (in a match the game's reconnect dialog decides who goes);
   otherwise the refusal is logged, once per newcomer. Caller holds g_mlock. */
#define EVICT_SILENT_MS (3 * KEEPALIVE_MS)
static int make_room(uint64_t node)
{
	DWORD const now = GetTickCount();
	int oldest = -1;
	for (int i = 0; i < g_nmembers; i++)
		if (oldest < 0 || now - g_members[i].lastSeen > now - g_members[oldest].lastSeen) oldest = i;
	int const inMatch = g_matchSeen && now - g_matchSeen < MATCH_RECENT_MS;
	char b[20];
	if (oldest >= 0 && !inMatch && now - g_members[oldest].lastSeen > EVICT_SILENT_MS) {
		LOGN("zt: member list full: %s makes room for a newcomer", vstr(g_members[oldest].vaddr, b));
		drop_at(oldest, ZT_LEFT_SILENT);
		return 1;
	}
	static uint64_t refused;
	if (refused != node) {
		refused = node;
		LOGN("zt: member list full (%d): %s not added%s", g_nmembers, vstr(vaddr_of(node), b), inMatch ? " (a match is on)" : "");
	}
	return 0;
}

/* A member's round trip: the middle one of its last 5 readings. One late answer must not count: a match starts with an
   order delay sized from this (a single reading of 1.5 s doubled a 300 ms link). */
static void add_ping(member_t* m, int ms)
{
	int v[5], n, i, j;
	m->pings[m->npings++ % 5] = ms;
	n = m->npings < 5 ? m->npings : 5;
	for (i = 0; i < n; i++) {
		for (j = i; j > 0 && v[j - 1] > m->pings[i]; j--) v[j] = v[j - 1];
		v[j] = m->pings[i];
	}
	m->rtt = v[(n - 1) / 2];
}

static int stale_frame(void) { return !g_active || g_frameGen != g_sessGen; }   /* caller holds g_mlock */

static member_t* touch(uint64_t node)   /* caller holds g_mlock */
{
	member_t* m = find_node(node);
	if (!m && node != g_self && !stale_frame() && (g_nmembers < MAX_MEMBERS || make_room(node))) {
		m = &g_members[g_nmembers++];
		memset(m, 0, sizeof *m);
		m->node = node;
		m->vaddr = vaddr_of(node);
		for (int i = 0; i < 32; i++) if (g_paths[i].node == node) m->path = g_paths[i].path;   /* path known already */
		char b[20];
		LOGM("zt: member %s joined (%d now%s)", vstr(m->vaddr, b), g_nmembers, m->path == 2 ? ", direct" : m->path == 1 ? ", relayed" : "");
	}
	if (m) m->lastSeen = GetTickCount();
	return m;
}

static void drop_at(int i, int reason)   /* caller holds g_mlock */
{
	char b[20];
	uint32_t v = g_members[i].vaddr;
	LOGM("zt: member %s left (%d now%s)", vstr(v, b), g_nmembers - 1, reason == ZT_LEFT_SILENT ? ", went silent" : "");
	g_members[i] = g_members[--g_nmembers];
	if (g_cfg.left) g_cfg.left(v, reason);
}

int zt_member_count(void)
{
	EnterCriticalSection(&g_mlock);
	int n = g_nmembers;
	LeaveCriticalSection(&g_mlock);
	return n;
}

int zt_state(void) { return (int)g_state; }
int zt_failed(void) { return (int)g_failed; }

int zt_member_ping(uint32_t vaddr, int* rttMs, int* path)
{
	int found = -1;
	if (!g_state) return -1;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < g_nmembers; i++)
		if (g_members[i].vaddr == vaddr) {
			if (rttMs) *rttMs = g_members[i].rtt;
			if (path) *path = g_members[i].path;
			found = 0;
			break;
		}
	LeaveCriticalSection(&g_mlock);
	return found;
}

/* Milliseconds since this member's last frame of any kind (pings every 2 s, keepalives every 3 s), -1 = not a member.
   A member whose PC we still hear but whose game sends nothing has a stalled
   game, not a lost connection. */
long zt_member_heard_ms(uint32_t vaddr)
{
	long ms = -1;
	if (!g_state) return -1;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < g_nmembers; i++)
		if (g_members[i].vaddr == vaddr) { ms = (long)(GetTickCount() - g_members[i].lastSeen); break; }
	LeaveCriticalSection(&g_mlock);
	return ms;
}

uint64_t zt_member_node(uint32_t vaddr)
{
	uint64_t node = 0;
	if (!g_state) return 0;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < g_nmembers; i++)
		if (g_members[i].vaddr == vaddr) { node = g_members[i].node; break; }
	LeaveCriticalSection(&g_mlock);
	return node;
}

/* ---- frames ---- */
static void addr_of(uint64_t node, struct zts_sockaddr_in6* a)
{
	struct zts_sockaddr_storage ss;
	memset(&ss, 0, sizeof ss);
	zts_addr_compute_6plane(g_net, node, &ss);
	memcpy(a, &ss, sizeof *a);
	a->sin6_family = ZTS_AF_INET6;
	a->sin6_port = (uint16_t)(((APP_PORT & 0xff) << 8) | (APP_PORT >> 8));
}

/* A frame's header and payload, without its tag: seal_send adds the tag of the pair's session key per recipient (so a
   frame for several members is built once), skey_send the code key's. f needs room for F_TAG more bytes. Returns the
   length without the tag, -1 = too long. */
static int frame_head(uint8_t* f, int type, int flags, uint16_t srcSock, uint16_t dstSock, const void* data, int len)
{
	if (len < 0 || F_HDR + len + F_TAG > F_MAX) return -1;
	uint32_t magic = F_MAGIC;
	memcpy(f, &magic, 4);
	f[4] = (uint8_t)type;
	f[5] = (uint8_t)flags;
	memcpy(f + 6, &srcSock, 2);
	memcpy(f + 8, &dstSock, 2);
	for (int i = 0; i < 5; i++) f[10 + i] = (uint8_t)(g_self >> (32 - 8 * i));
	f[15] = 0;
	if (len) memcpy(f + F_HDR, data, len);
	return F_HDR + len;
}

/* "session keys" (below on_frame's helpers) */
static int skey_tag(uint64_t node, uint8_t* f, int n);
static int seal_send(uint64_t node, uint8_t* f, int n);
static void skey_send(uint64_t node, int want, int reply);
static int skey_have(uint64_t node);
static void skey_clear(void);

static volatile LONG g_txData, g_rxData, g_txFail, g_txFailErr;   /* zt: tick counters (statusMs) */

static void send_frame(uint64_t node, const uint8_t* f, int n)
{
	struct zts_sockaddr_in6 a;
	int const fd = g_fd;
	if (fd < 0) return;   /* the node is restarting under another identity (node_swap) */
	addr_of(node, &a);
	if (zts_bsd_sendto(fd, f, n, 0, (struct zts_sockaddr*)&a, sizeof a) < 0) {
		InterlockedIncrement(&g_txFail);
		InterlockedExchange(&g_txFailErr, zts_errno);
	}
}

static volatile LONG g_friendsOnly;   /* host: only friends may join (zt_set_friends_only) */

static int held(uint64_t node);   /* caller holds g_mlock */

/* Host: T_MEMBERS' payload: count, each member's node ID (5 bytes), then each member's player name (16 bytes, ""
   when not heard yet). Older joiners read only the node IDs. Call without g_mlock
   held (the name lookup takes yrqolnet.c's lock). Returns the length; to[] gets the nodes listed, all[] (when given)
   every member, *nall their count: a player removed from the room and not let in again (held) still gets the list
   but isn't on it, so the other members drop it and its data. */
#define MEMBERS_PL (1 + 21 * MAX_MEMBERS)
static int members_payload_all(uint8_t* pl, uint64_t* to, uint64_t* all, int* nall)
{
	EnterCriticalSection(&g_mlock);
	int n = 0;
	for (int i = 0; i < g_nmembers; i++) {
		if (all) all[i] = g_members[i].node;
		if (held(g_members[i].node)) continue;
		to[n] = g_members[i].node;
		for (int k = 0; k < 5; k++) pl[1 + 5 * n + k] = (uint8_t)(to[n] >> (32 - 8 * k));
		n++;
	}
	if (nall) *nall = g_nmembers;
	pl[0] = (uint8_t)n;
	LeaveCriticalSection(&g_mlock);
	uint8_t* names = pl + 1 + 5 * n;
	memset(names, 0, 16 * n);
	for (int i = 0; i < n; i++)
		if (!g_cfg.name_of || !g_cfg.name_of(vaddr_of(to[i]), (char*)names + 16 * i)) names[16 * i] = 0;
		else names[16 * i + 15] = 0;
	return 1 + 21 * n;
}

static int members_payload(uint8_t* pl, uint64_t* to) { return members_payload_all(pl, to, NULL, NULL); }

static void send_members(void)   /* host: the member list to every member */
{
	uint8_t pl[MEMBERS_PL], f[F_MAX];
	uint64_t to[MAX_MEMBERS], all[MAX_MEMBERS];
	int nall = 0;
	int n = members_payload_all(pl, to, all, &nall);
	int len = frame_head(f, T_MEMBERS, members_flags(), 0, 0, pl, n);
	for (int i = 0; i < nall; i++) seal_send(all[i], f, len);
	g_lastList = GetTickCount();
}

static void send_simple(uint64_t node, int type)
{
	uint8_t f[F_MAX];
	seal_send(node, f, frame_head(f, type, 0, 0, 0, NULL, 0));
}

/* A frame whose payload is our identity (hello, refused). */
static void send_ident(uint64_t node, int type)
{
	uint8_t f[F_MAX];
	char id[ZT_IDENT_MAX];
	EnterCriticalSection(&g_mlock);
	memcpy(id, g_ident, sizeof id);
	LeaveCriticalSection(&g_mlock);
	seal_send(node, f, frame_head(f, type, 0, 0, 0, id, (int)strlen(id)));
}

int zt_send(uint32_t dstVaddr, uint16_t srcSock, uint16_t dstSock, const char* data, int len)
{
	/* State 2 in a match: the host quit and the match runs on for the rest of us (T_BYE), who are still members. */
	if (!g_active || (g_state < 3 && !(g_state == 2 && g_inMatch))) return -1;
	uint8_t f[F_MAX];
	int n = frame_head(f, T_DATA, dstVaddr == ZT_BROADCAST ? 1 : 0, srcSock, dstSock, data, len);
	if (n < 0) return -1;
	uint64_t to[MAX_MEMBERS];
	int k = 0;
	/* Host: a room packet (lobby format, not the lobby screen's 0-4) broadcast by our game doesn't go to a player
	   removed from the room and not let in again: they no longer read the room's chat. */
	int const roomPkt = g_cfg.host && dstVaddr == ZT_BROADCAST && len == 475 && *(const unsigned short*)(data + 4) == 0x1236
		&& *(const unsigned*)(data + 20) > 4;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < g_nmembers; i++)
		if ((dstVaddr == ZT_BROADCAST || g_members[i].vaddr == dstVaddr) && !(roomPkt && held(g_members[i].node)))
			to[k++] = g_members[i].node;
	LeaveCriticalSection(&g_mlock);
	for (int i = 0; i < k; i++) seal_send(to[i], f, n);   /* (a member we have no key for yet is asked for it instead) */
	InterlockedExchangeAdd(&g_txData, k);
	return k ? 0 : -1;
}

#ifdef ZT_BRIDGE
/* As a player with the Room Code who isn't in the room could: signed with our session key with that node if we have
   one, else with the code's key. */
int zt_test_send_node(uint64_t node, uint16_t srcSock, uint16_t dstSock, const char* data, int len)
{
	if (!g_keyed || g_fd < 0) return -1;
	uint8_t f[F_MAX], mac[32];
	int n = frame_head(f, T_DATA, 0, srcSock, dstSock, data, len);
	if (n < 0) return -1;
	if (!skey_tag(node, f, n)) {
		hmac(f, n, mac);
		memcpy(f + n, mac, F_TAG);
	}
	send_frame(node, f, n + F_TAG);
	return 0;
}

int zt_test_can_send(void)
{
	struct zts_sockaddr_in6 a;
	int const fd = g_fd;
	if (fd < 0) return 0;
	addr_of(g_real, &a);
	return zts_bsd_sendto(fd, "", 1, 0, (struct zts_sockaddr*)&a, sizeof a) >= 0;
}
#endif

static int g_byeFlags;   /* T_BYE flags for the next session close (zt_session sets B_NEWCODE for the room's New code) */

void zt_set_active(int active)
{
	int const byeFlags = g_byeFlags | (g_rejoinTry ? B_REJOIN : 0);
	g_byeFlags = 0;
	if (active == (int)g_active) return;
	uint64_t to[MAX_MEMBERS];
	int n = 0;
	int const up = g_state >= 2;
	if (!active) {   /* off before anything else: a frame taken in between would put its sender back in (g_sessGen) */
		EnterCriticalSection(&g_mlock);
		InterlockedExchange(&g_active, 0);
		InterlockedIncrement(&g_sessGen);
		n = g_nmembers;
		for (int i = 0; i < n; i++) to[i] = g_members[i].node;
		g_nmembers = 0;
		if (up) door_reset(0);   /* the room is closed: who was let in or turned away is forgotten (a rematch keeps the let-in) */
		LeaveCriticalSection(&g_mlock);
	}
	if (!active && up) {
		InterlockedExchange(&g_doorWaitAt, 0);
		uint8_t bf[F_MAX];
		int const bl = frame_head(bf, T_BYE, byeFlags, 0, 0, NULL, 0);
		for (int i = 0; i < n; i++)   /* each with its own key (one we have none for notices our silence) */
			if (skey_tag(to[i], bf, bl)) send_frame(to[i], bf, bl + F_TAG);
		EnterCriticalSection(&g_mlock);
		skey_clear();   /* the session is closed: its pair keys are made again when it opens */
		LeaveCriticalSection(&g_mlock);
		if (!g_cfg.host && g_state >= 3) InterlockedExchange(&g_state, 2);
		LOG("zt: session closed (said goodbye to %d)", n);
	}
	if (!g_cfg.host && g_state == 4) InterlockedExchange(&g_state, 2);   /* a new visit to the screens tries again */
	g_lastHello = 0;
	InterlockedExchange(&g_active, active);
}

/* ---- friends' presence ----
   While the game runs, it tells each friend (by node ID) every PRESENCE_MS what it is doing: a text blob from our
   Phobos ("name\tstatus\tcode", the code only while hosting). Outside any session, so it works at the hub and in
   every lobby. The sender's address can be forged (ZeroTier doesn't check the IPv6 source), so each status is signed
   with the pair's friend key ("friend keys" below). A
   friend who hasn't added us still gets ours: that's how a friend request reaches them. Each frame echoes the last
   tick heard from that friend, which gives the round trip without synced clocks. */
#define PRESENCE_MS 4000
#define PRESENCE_TTL_MS 15000
#define MAX_FRIENDS 64
#define P_BLOB 240
static uint8_t g_pkey[32];
static uint64_t g_friends[MAX_FRIENDS];
static int g_nfriends;
static int g_nrequests;   /* the last g_nrequests of g_friends: friend requests (no code, status "Friend request") */
static char g_pblob[P_BLOB];
static DWORD g_lastPresence;
static volatile LONG g_saidBye;   /* the game is closing and said so: no status after that (zt_presence_bye) */
static volatile LONG g_online;
typedef struct { uint64_t node; char blob[P_BLOB]; DWORD seen; uint32_t theirTick; DWORD theirAt; int rtt;
	uint64_t alias; DWORD aliasAt; } pres_t;   /* alias: the throwaway node a friend hosts an Open room on (P_ALIAS) */
static pres_t g_pres[MAX_FRIENDS];

/* Strangers (nodes not in our friends / asked list: friend requests, declined players)
   get at most a quarter of the status slots and are pushed out first, so a flood of requests can't push real
   friends out and make them look offline. */
#define MAX_STRANGERS (MAX_FRIENDS / 4)
static int is_known(uint64_t node)   /* caller holds g_mlock */
{
	for (int i = 0; i < g_nfriends; i++) if (g_friends[i] == node) return 1;
	return 0;
}

/* ---- friend token (MULTIPLAYER-ONLINE.md "Friend token") ----
   The private part of our Friend Code: 5 base32 characters, made once per identity and kept in friend.token next to
   battlelab.secret. A stranger (not in our friends list, not in our current session) gets our key and its friend
   request is kept only when the frame carries this token, so a posted Room Code (our node ID alone) can't be used to
   send us friend requests. A wrong token makes us ignore that node for 10 minutes; the token is compared before the
   identity check, so guessing costs us nothing. Never logged. */
#define FTOK_LEN 5
#define BADTOK_SLOTS 16
#define BADTOK_HOLD_MS 600000     /* a wrong token: that node is ignored for 10 minutes */
/* That hold is per node, and names can be made up, or push each other out of its table: at most this many wrong tokens
   are compared per minute, whoever they come from. A request past that isn't compared at all (a real one is sent again
   every few seconds). Guessing one of the 32^5 tokens would take more than a year at that pace. */
#define BADTOK_ALL_MAX 30
#define BADTOK_ALL_MS 60000
static DWORD g_badtokSince;
static int g_badtokAll;
#define NOTOK_LOG_MS 60000        /* "without our token" logged at most once a minute per node */
static char g_ftoken[FTOK_LEN + 1];
static char g_rtok[MAX_FRIENDS][FTOK_LEN + 1];   /* per g_friends row: the token we send with a friend request */
typedef struct { uint64_t node; DWORD heldAt; DWORD loggedAt; } badtok_t;
static badtok_t g_badtok[BADTOK_SLOTS];

static int ftok_valid(const char* t)
{
	for (int i = 0; i < FTOK_LEN; i++) if (!t[i] || !strchr(B32, t[i])) return 0;
	return 1;
}

static void ftok_path(char* path, int size) { snprintf(path, size, "%s\\friend.token", g_cfg.storage); }

/* ours from friend.token, else a new one (stored) */
static void ftok_load(void)
{
	char path[MAX_PATH], buf[16] = { 0 };
	ftok_path(path, sizeof path);
	FILE* fp = fopen(path, "r");
	if (fp) { fgets(buf, sizeof buf, fp); fclose(fp); buf[strcspn(buf, "\r\n")] = 0; }
	for (char* c = buf; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
	if (strlen(buf) != FTOK_LEN || !ftok_valid(buf)) {
		uint8_t r[FTOK_LEN];
		BCryptGenRandom(NULL, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		for (int i = 0; i < FTOK_LEN; i++) buf[i] = B32[r[i] & 31];
		buf[FTOK_LEN] = 0;
		SecureZeroMemory(r, sizeof r);
		fp = fopen(path, "w");
		if (fp) { fputs(buf, fp); fclose(fp); }
		else LOG("zt: friend.token could not be written");
	}
	EnterCriticalSection(&g_mlock);
	memcpy(g_ftoken, buf, FTOK_LEN + 1);
	LeaveCriticalSection(&g_mlock);
	SecureZeroMemory(buf, sizeof buf);
}

int zt_friend_token(char* out, int size)
{
	if (size < FTOK_LEN + 1) return -1;
	EnterCriticalSection(&g_mlock);
	int ok = g_ftoken[0] != 0;
	memcpy(out, g_ftoken, FTOK_LEN + 1);
	LeaveCriticalSection(&g_mlock);
	return ok ? 0 : -1;
}

static int is_member(uint64_t node)   /* caller holds g_mlock */
{
	for (int i = 0; i < g_nmembers; i++) if (g_members[i].node == node) return 1;
	return 0;
}

/* A frame from `node` that needs our token (tok = its FTOK_LEN bytes, NULL = none sent). 1 = let it through.
   Friends and members of our current session pass without one. what: "friend request" / "key request" (log). */
static int token_gate(uint64_t node, const uint8_t* tok, const char* what)
{
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_mlock);
	if (is_known(node) || is_member(node)) { LeaveCriticalSection(&g_mlock); return 1; }
	badtok_t* b = NULL;
	int slot = 0;
	for (int i = 0; i < BADTOK_SLOTS; i++) {
		if (g_badtok[i].node == node) { b = &g_badtok[i]; break; }
		if (g_badtok[i].heldAt < g_badtok[slot].heldAt || (!g_badtok[i].node && g_badtok[slot].node)) slot = i;
	}
	if (b && b->heldAt && now - b->heldAt < BADTOK_HOLD_MS) { LeaveCriticalSection(&g_mlock); return 0; }   /* quietly */
	if (now - g_badtokSince >= BADTOK_ALL_MS) { g_badtokSince = now; g_badtokAll = 0; }
	if (tok && g_badtokAll >= BADTOK_ALL_MAX) { LeaveCriticalSection(&g_mlock); return 0; }
	uint8_t d = g_ftoken[0] ? 0 : 1;
	if (tok) for (int i = 0; i < FTOK_LEN; i++) d |= (uint8_t)(tok[i] ^ (uint8_t)g_ftoken[i]);
	if (tok && !d) { if (b) b->heldAt = 0; LeaveCriticalSection(&g_mlock); return 1; }
	if (!b) { b = &g_badtok[slot]; memset(b, 0, sizeof *b); b->node = node; }
	int log = !b->loggedAt || now - b->loggedAt >= NOTOK_LOG_MS || tok;
	if (log) b->loggedAt = now ? now : 1;
	if (tok) { b->heldAt = now ? now : 1; g_badtokAll++; }
	LeaveCriticalSection(&g_mlock);
	char vb[20];
	if (log && tok) LOGN("zt: %s from %s with a wrong friend token: ignored for 10 minutes", what, vstr(vaddr_of(node), vb));
	else if (log) LOGN("zt: %s from %s without our token dropped", what, vstr(vaddr_of(node), vb));
	return 0;
}

static pres_t* pres_find(uint64_t node, int make)   /* caller holds g_mlock */
{
	int slot = -1;
	for (int i = 0; i < MAX_FRIENDS; i++) {
		if (g_pres[i].node == node) return &g_pres[i];
		if (slot < 0 && !g_pres[i].node) slot = i;
	}
	if (!make) return NULL;
	int stranger = !is_known(node), strangers = 0, oldestStranger = -1;
	for (int i = 0; i < MAX_FRIENDS; i++)
		if (g_pres[i].node && !is_known(g_pres[i].node)) {
			strangers++;
			if (oldestStranger < 0 || g_pres[i].seen < g_pres[oldestStranger].seen) oldestStranger = i;
		}
	if (stranger && strangers >= MAX_STRANGERS) slot = oldestStranger;   /* a stranger replaces a stranger */
	else if (slot < 0 && oldestStranger >= 0) slot = oldestStranger;     /* full: strangers go first */
	if (slot < 0) {   /* full of friends: the one heard from longest ago */
		slot = 0;
		for (int i = 1; i < MAX_FRIENDS; i++) if (g_pres[i].seen < g_pres[slot].seen) slot = i;
	}
	memset(&g_pres[slot], 0, sizeof g_pres[slot]);
	g_pres[slot].node = node;
	return &g_pres[slot];
}

void zt_presence_set(const uint64_t* friends, int n, int nreq, const char* blob, const char* tokens)
{
	if (n > MAX_FRIENDS) n = MAX_FRIENDS;
	if (n < 0) n = 0;
	if (nreq > n) nreq = n;
	if (nreq < 0) nreq = 0;
	char rtok[MAX_FRIENDS][FTOK_LEN + 1];
	memset(rtok, 0, sizeof rtok);
	for (int j = 0; tokens && j < nreq; j++) {   /* request rows' tokens; a missing or malformed one = none */
		const char* t = tokens + j * (FTOK_LEN + 1);
		if (ftok_valid(t)) memcpy(rtok[n - nreq + j], t, FTOK_LEN);
	}
	EnterCriticalSection(&g_mlock);
	int changed = n != g_nfriends || nreq != g_nrequests || memcmp(g_friends, friends, n * sizeof *friends) != 0 || strncmp(g_pblob, blob, P_BLOB - 1) != 0
		|| memcmp(g_rtok, rtok, n * sizeof *rtok) != 0;
	g_nfriends = n;
	g_nrequests = nreq;
	memcpy(g_friends, friends, n * sizeof *friends);
	memcpy(g_rtok, rtok, sizeof rtok);
	SecureZeroMemory(rtok, sizeof rtok);
	strncpy(g_pblob, blob, P_BLOB - 1);
	g_pblob[P_BLOB - 1] = 0;
	if (changed) g_lastPresence = 0;   /* tell them now */
	LeaveCriticalSection(&g_mlock);
}

int zt_presence_get(int i, uint64_t* node, char* blob, int size, int* ageMs, int* rttMs, int* path)
{
	DWORD now = GetTickCount();
	int found = -1, k = 0;
	EnterCriticalSection(&g_mlock);
	for (int j = 0; j < MAX_FRIENDS; j++) {
		pres_t* p = &g_pres[j];
		if (!p->node || now - p->seen > PRESENCE_TTL_MS) continue;
		if (k++ != i) continue;
		*node = p->node;
		if (blob && size > 0) { strncpy(blob, p->blob, size - 1); blob[size - 1] = 0; }
		if (ageMs) *ageMs = (int)(now - p->seen);
		if (rttMs) *rttMs = p->rtt;
		if (path) {
			*path = 0;
			for (int q = 0; q < 32; q++) if (g_paths[q].node == p->node) *path = g_paths[q].path;
		}
		found = 0;
		break;
	}
	LeaveCriticalSection(&g_mlock);
	return found;
}

uint64_t zt_code_node(const char* code)
{
	char canon[ZT_CODE_LEN + 1];
	if (zt_parse_code(code, canon) != 0) return 0;
	uint64_t node = code_bits(canon) >> 20;
	SecureZeroMemory(canon, sizeof canon);
	return node;
}

uint64_t zt_self_node(void) { return g_real; }   /* the real node (Friend Code), also while a room runs on another */
void zt_remote_version(char* out, int size) { if (size > 0) { snprintf(out, size, "%s", g_remoteVer); } }

static void send_frame(uint64_t node, const uint8_t* f, int n);

/* ---- friend keys (ztid.cpp) ----
   Every status frame between two players is signed with their friendship key (from both ZeroTier identities), so
   a modified client sending from a friend's address can't show their status, plant a code
   or say goodbye for them. A frame carries the sender's public identity; the receiver checks it against the sender's
   node ID once and keeps the key. A player whose identity we don't know yet gets a "key" frame (P_KEY: our public
   identity, nothing else, asking for theirs), so even a first friend request is signed. */
#define P_SIGNED 1               /* T_PRESENCE flags: status signed with the friendship key */
#define P_KEY 2                  /* our public identity only (asks for theirs when the payload's first byte is 1) */
/* While we host an Open room our node runs a throwaway identity, so our
   status goes to each friend from that node as P_SIGNED | P_ALIAS: it carries our REAL public identity and is signed
   with the real pair's friendship key. A receiver takes it only from a node whose real identity is already its friend
   (not a request) and whose signature checks; it then shows the real friend's status (the code in it is the Open
   room's) and sends its own status to the alias node until the alias is quiet for PRESENCE_TTL_MS or the real node
   is heard again. Only friends ever learn the throwaway node. No key frames and no friend requests go out from it. */
#define P_ALIAS 4
#define PUB_MAX 192
#define FKEYS 96
#define FKEY_RETRY_MS 60000      /* an identity that failed the check is not checked again for a minute */
#define FKEY_REPLY_MS 2000       /* at most one key frame back to the same node every 2 s */
#define VALIDATE_WINDOW_MS 2000  /* the identity check costs a few ms and 2 MB: at most VALIDATE_MAX per window */
#define VALIDATE_MAX 6
/* Six fake identities a window used to take every check, so a flood (a room member, or anyone naming a friend of ours in
   an alias frame) left friends not cached yet looking offline. Now: a friend speaking from their own node, and our own
   stored identities, have their own VALIDATE_MAX; every other sender at most VALIDATE_PER_SOURCE of the shared six;
   and an identity that doesn't even name the claimed node is turned down before any check. */
#define VALIDATE_PER_SOURCE 2
#define VALIDATE_SOURCES (VALIDATE_MAX + VALIDATE_PEER_MAX)
/* The shared six went to whoever asked first, and the sender's address can be made up, so someone with the Room Code
   could use them all up under new names and no stranger got in. ZeroTier itself only lists PCs that have proved who they
   are to it (g_peers): those have VALIDATE_PEER_MAX checks of their own, so it takes that many real PCs, not names, to
   keep a joiner out. A joiner ZeroTier hasn't listed yet goes with the shared six until it has. */
#define VALIDATE_PEER_MAX 12
int ztid_load(const char* storage, uint64_t self);
int ztid_public(char* out, int size);
int ztid_friend_key(const char* pub, uint64_t node, uint8_t key[32]);
void ztid_scrub(void);
int ztid_scrub_copies(void);
int ztid_load_room(const char* storage, uint64_t self);
int ztid_room_public(char* out, int size);
int ztid_room_key(const char* pub, uint64_t node, uint8_t key[32]);
int ztid_node_gone(void);
/* stored: made from friends.public (below), nothing heard from them yet in this game */
typedef struct { uint64_t node; char pub[PUB_MAX]; uint8_t key[32]; int ok; DWORD at; DWORD lastReply; int badLogged; int stored; } fkey_t;
static fkey_t g_fkeys[FKEYS];
static char g_mypub[PUB_MAX];
static int g_mypubLen;
static DWORD g_valWindow;
static int g_valCount;      /* shared checks in this window */
static int g_valTrusted;    /* friends' own and stored identities' checks in this window */
static int g_valPeers;      /* checks for PCs ZeroTier has listed, in this window */
static struct { uint64_t node; int n; } g_valSrc[VALIDATE_SOURCES];   /* shared checks per source in this window */

/* May one identity check run now? from = the node the frame came from (0 = our own stored identity), trusted = a
   friend's own node or a stored identity. Runs on run()'s thread, as the checks do. */
static int val_take(uint64_t from, int trusted)
{
	DWORD const now = GetTickCount();
	if (now - g_valWindow > VALIDATE_WINDOW_MS) {
		g_valWindow = now;
		g_valCount = g_valTrusted = g_valPeers = 0;
		memset(g_valSrc, 0, sizeof g_valSrc);
	}
	if (trusted) {
		if (g_valTrusted >= VALIDATE_MAX) return 0;
		g_valTrusted++;
		return 1;
	}
	EnterCriticalSection(&g_mlock);
	int const peer = is_peer(from);
	LeaveCriticalSection(&g_mlock);
	int* const used = peer ? &g_valPeers : &g_valCount;
	if (*used >= (peer ? VALIDATE_PEER_MAX : VALIDATE_MAX)) return 0;
	int slot = -1;   /* (one is always free while the two budgets hold fewer senders than VALIDATE_SOURCES) */
	for (int i = 0; i < VALIDATE_SOURCES; i++) {
		if (g_valSrc[i].node == from) { slot = i; break; }
		if (slot < 0 && !g_valSrc[i].node) slot = i;
	}
	if (slot >= 0) {
		if (g_valSrc[slot].node == from && g_valSrc[slot].n >= VALIDATE_PER_SOURCE) return 0;
		g_valSrc[slot].node = from;
		g_valSrc[slot].n++;
	}
	++*used;
	return 1;
}

/* A public identity names its node first ("<10 hex digits>:..."): one that names another node can't be that node's,
   so it costs no check. */
static int pub_names(const char* pub, uint64_t node)
{
	char a[12];
	snprintf(a, sizeof a, "%010llx:", (unsigned long long)node);
	return _strnicmp(pub, a, 11) == 0;
}

static fkey_t* fkey_find(uint64_t node, int make)   /* caller holds g_mlock */
{
	int slot = 0;
	for (int i = 0; i < FKEYS; i++) {
		if (g_fkeys[i].node == node) return &g_fkeys[i];
		if (!g_fkeys[i].node) { if (g_fkeys[slot].node) slot = i; }
		else if (g_fkeys[slot].node && !is_known(g_fkeys[i].node) && (is_known(g_fkeys[slot].node) || g_fkeys[i].at < g_fkeys[slot].at)) slot = i;
	}
	if (!make) return NULL;
	SecureZeroMemory(&g_fkeys[slot], sizeof g_fkeys[slot]);
	g_fkeys[slot].node = node;
	return &g_fkeys[slot];
}

/* The friendship key with `node`, from the public identity it sent: 0 = key[32] filled, -1 = not that node's.
   from = the node the frame came from (0 = friends.public, below): see val_take. */
static int fkey_learn(uint64_t from, uint64_t node, const char* pub, uint8_t key[32])
{
	DWORD now = GetTickCount();
	if (!pub_names(pub, node)) return -1;
	EnterCriticalSection(&g_mlock);
	int const trusted = from == 0 || (from == node && is_known(node));
	fkey_t* k = fkey_find(node, 0);
	if (k && strcmp(k->pub, pub) == 0) {
		int r = k->ok ? 0 : now - k->at < FKEY_RETRY_MS ? -1 : 1;
		if (r == 0) { memcpy(key, k->key, 32); k->stored = 0; }
		LeaveCriticalSection(&g_mlock);
		if (r <= 0) return r;
	} else if (k && k->ok && !k->stored) {   /* we already hold this node's real identity: another one can't be theirs */
		LeaveCriticalSection(&g_mlock);
		return -1;
	} else {
		LeaveCriticalSection(&g_mlock);
	}
	if (!val_take(from, trusted)) return -1;   /* busy: the sender tries again with its next frame */
	uint8_t nk[32];
	int ok = ztid_friend_key(pub, node, nk) == 0;
	EnterCriticalSection(&g_mlock);
	k = fkey_find(node, 1);
	int had = k->ok;
	if (ok || !had) {   /* (a key from friends.public stays when another identity fails the check) */
		snprintf(k->pub, sizeof k->pub, "%s", pub);
		k->ok = ok;
		k->at = now;
		k->stored = 0;
	}
	if (ok) { memcpy(k->key, nk, 32); memcpy(key, nk, 32); }
	if (ok && !had && is_known(node)) g_lastPresence = 0;   /* a friend's key just arrived: send them our status now */
	LeaveCriticalSection(&g_mlock);
	SecureZeroMemory(nk, sizeof nk);
	char vb[20];
	LOGN(ok ? "zt: friend key for %s" : "zt: identity from %s failed the check", vstr(vaddr_of(node), vb));
	return ok ? 0 : -1;
}

/* ---- friends' public identities on disk ----
   An Open room's host tells its friends "I'm hosting" with frames signed with each friend's key, and never asks for a
   key from the room node (key_send). So a friend not heard since the game started could not be told. friends.public in
   the real identity folder keeps the friends' public identities (nothing secret, no keys), one per line as in
   identity.public ("<10 hex>:0:<128 hex>"). A line counts only after the same check as an identity heard live
   (fkey_learn), so a wrong line can't pass for a friend. Everything here runs on run()'s thread. */
#define FPUB_LEN 141
typedef struct { uint64_t node; char pub[FPUB_LEN + 1]; } fpub_t;
static fpub_t g_fpubs[MAX_FRIENDS];
static int g_nfpubs;

/* The node ID an identity text claims; 0 = not exactly the form above. */
static uint64_t fpub_node(const char* s)
{
	if (strlen(s) != FPUB_LEN || s[10] != ':' || s[11] != '0' || s[12] != ':') return 0;
	if (strspn(s, "0123456789abcdef") != 10 || strspn(s + 13, "0123456789abcdef") != FPUB_LEN - 13) return 0;
	return _strtoui64(s, NULL, 16);   /* stops at the ':' */
}

static const fpub_t* fpub_find(uint64_t node)
{
	for (int i = 0; i < g_nfpubs; i++) if (g_fpubs[i].node == node) return &g_fpubs[i];
	return NULL;
}

/* At start-up: friends.public into g_fpubs (lines that don't parse, and repeats, are skipped). */
static void fpubs_load(void)
{
	char path[MAX_PATH], line[PUB_MAX];
	snprintf(path, sizeof path, "%s\\friends.public", g_cfg.storage);
	FILE* fp = fopen(path, "r");
	if (!fp) return;
	for (int i = 0; i < 4 * MAX_FRIENDS && g_nfpubs < MAX_FRIENDS && fgets(line, sizeof line, fp); i++) {
		line[strcspn(line, "\r\n")] = 0;
		uint64_t const node = fpub_node(line);
		if (!node || fpub_find(node)) continue;
		g_fpubs[g_nfpubs].node = node;
		memcpy(g_fpubs[g_nfpubs++].pub, line, FPUB_LEN + 1);
	}
	fclose(fp);
}

/* After each status pass: written only when a friend's identity is new or changed, or a friend was removed. Not during
   a match (this thread carries its packets), and never from an empty list (the hub may not have sent it yet). */
static void fpubs_save(void)
{
	static fpub_t next[MAX_FRIENDS];
	int n = 0, changed = 0;
	if (g_inMatch) return;
	EnterCriticalSection(&g_mlock);
	int const nf = g_nfriends - g_nrequests;   /* accepted friends only, not the requests we sent */
	for (int i = 0; i < nf; i++) {
		const fkey_t* k = fkey_find(g_friends[i], 0);
		const fpub_t* old = fpub_find(g_friends[i]);
		const char* pub = k && k->ok && fpub_node(k->pub) == g_friends[i] ? k->pub : old ? old->pub : NULL;
		if (!pub) continue;
		changed |= !old || strcmp(old->pub, pub) != 0;
		next[n].node = g_friends[i];
		memcpy(next[n++].pub, pub, FPUB_LEN + 1);
	}
	LeaveCriticalSection(&g_mlock);
	if (!nf || (!changed && n == g_nfpubs)) return;
	memcpy(g_fpubs, next, sizeof g_fpubs);
	g_nfpubs = n;
	char path[MAX_PATH], tmp[MAX_PATH];
	snprintf(path, sizeof path, "%s\\friends.public", g_cfg.storage);
	snprintf(tmp, sizeof tmp, "%s\\friends.public.tmp", g_cfg.storage);
	FILE* fp = fopen(tmp, "w");
	int ok = fp != NULL;
	for (int i = 0; ok && i < n; i++) ok = fprintf(fp, "%s\n", g_fpubs[i].pub) > 0;
	if (fp && fclose(fp) != 0) ok = 0;
	if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) LOG("zt: friends.public could not be written");
}

/* The friendship key with a friend not heard yet in this game, from its stored identity: 0 = key[32] filled. */
static int fpub_key(uint64_t node, uint8_t key[32])
{
	const fpub_t* s = fpub_find(node);
	if (!s || fkey_learn(0, node, s->pub, key) != 0) return -1;
	EnterCriticalSection(&g_mlock);
	fkey_t* k = fkey_find(node, 0);
	if (k) k->stored = 1;
	LeaveCriticalSection(&g_mlock);
	return 0;
}

/* ---- friend requests through the throwaway room node ----
   While we host an Open room, a joiner's + on our row reaches the room node. It asks for that node's identity: we
   answer with the ROOM's public identity (key_send_room), never the real one, so its request is signed with a key
   made from the room identity (g_rkeys, checked when the real key doesn't match). Only on Accept does our real
   identity reach it, in an alias frame (presence_send), so it learns our Friend Code then and only then. Our own +
   on a joiner's row works the other way round: we ask for its identity from the room node, and our request goes out
   as an alias frame (real identity), which already shares our Friend Code, by choice.
   On the joiner's side, an alias frame from a node we asked (our request row) that carries a real status is the
   host's Accept: zt_accepted hands the hub "the node you asked is really this one". */
#define RKEYS 32                 /* an Open room's session keys are made from these too: every member, and requests */
typedef struct { uint64_t node; char pub[PUB_MAX]; uint8_t key[32]; int ok; DWORD at; } rkey_t;
static rkey_t g_rkeys[RKEYS];
static char g_roompub[PUB_MAX];
static int g_roompubLen;
#define ACCEPTED_MAX 8
static uint64_t g_accAsked[ACCEPTED_MAX], g_accReal[ACCEPTED_MAX];
static int g_nacc;

/* The key with `node` made with the room identity (0 = key filled). Same costs and limits as fkey_learn. */
static int rkey_learn(uint64_t node, const char* pub, uint8_t key[32])
{
	DWORD now = GetTickCount();
	int slot = 0;
	if (!pub_names(pub, node)) return -1;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < RKEYS; i++) {
		if (g_rkeys[i].node == node && strcmp(g_rkeys[i].pub, pub) == 0) {
			int r = g_rkeys[i].ok ? 0 : now - g_rkeys[i].at < FKEY_RETRY_MS ? -1 : 1;
			if (r == 0) memcpy(key, g_rkeys[i].key, 32);
			if (r <= 0) { LeaveCriticalSection(&g_mlock); return r; }
			slot = i;
			break;
		}
		if (g_rkeys[i].at < g_rkeys[slot].at) slot = i;
	}
	LeaveCriticalSection(&g_mlock);
	EnterCriticalSection(&g_mlock);
	int const trusted = is_known(node);   /* (the room identity's frames come from the node itself) */
	LeaveCriticalSection(&g_mlock);
	if (!val_take(node, trusted)) return -1;
	uint8_t nk[32];
	int ok = ztid_room_key(pub, node, nk) == 0;
	EnterCriticalSection(&g_mlock);
	rkey_t* k = &g_rkeys[slot];
	SecureZeroMemory(k, sizeof *k);
	k->node = node;
	snprintf(k->pub, sizeof k->pub, "%s", pub);
	k->ok = ok;
	k->at = now ? now : 1;
	if (ok) { memcpy(k->key, nk, 32); memcpy(key, nk, 32); }
	LeaveCriticalSection(&g_mlock);
	SecureZeroMemory(nk, sizeof nk);
	return ok ? 0 : -1;
}

/* After node_swap: the room identity next to the real one (room 1), or forgotten (room 0). Caller: run()'s thread. */
static void room_identity(int room, const char* dir, uint64_t id)
{
	EnterCriticalSection(&g_mlock);
	SecureZeroMemory(g_rkeys, sizeof g_rkeys);
	g_roompubLen = 0;
	LeaveCriticalSection(&g_mlock);
	int r = ztid_load_room(room ? dir : NULL, id);
	if (room) {
		int n = r == 0 ? ztid_room_public(g_roompub, sizeof g_roompub) : 0;
		g_roompubLen = n;
		if (!n) LOG("zt: the room identity could not be read (%d): friend requests to this room are off", r);
	}
}

int zt_accepted(uint64_t* asked, uint64_t* real)
{
	EnterCriticalSection(&g_mlock);
	int ok = g_nacc > 0;
	if (ok) {
		*asked = g_accAsked[0];
		*real = g_accReal[0];
		g_nacc--;
		memmove(g_accAsked, g_accAsked + 1, g_nacc * sizeof *g_accAsked);
		memmove(g_accReal, g_accReal + 1, g_nacc * sizeof *g_accReal);
	}
	LeaveCriticalSection(&g_mlock);
	return ok;
}

/* The friend behind an Open room's throwaway node, or the node itself. */
uint64_t zt_real_node(uint64_t node)
{
	EnterCriticalSection(&g_mlock);
	for (int i = 0; node && i < MAX_FRIENDS; i++)
		if (g_pres[i].node && g_pres[i].alias == node) { node = g_pres[i].node; break; }
	LeaveCriticalSection(&g_mlock);
	return node;
}

static int is_request_row(uint64_t node)   /* caller holds g_mlock: a node we sent a friend request to */
{
	for (int i = g_nfriends - g_nrequests; i < g_nfriends; i++) if (g_friends[i] == node) return 1;
	return 0;
}

static void presence_head(uint8_t* f, int flags)
{
	uint32_t magic = F_MAGIC;
	memcpy(f, &magic, 4);
	f[4] = T_PRESENCE;
	f[5] = (uint8_t)flags;
	memset(f + 6, 0, 4);
	for (int k = 0; k < 5; k++) f[10 + k] = (uint8_t)(g_self >> (32 - 8 * k));
	f[15] = 0;
}

/* A key frame: our public identity (wantReply 1 = "send me yours"). Signed with the public presence key only: it
   proves nothing by itself; the receiver checks the identity against our node ID. */
static void key_send_pub(uint64_t node, int wantReply, const char* tok, const char* pub, int pubLen)
{
	uint8_t f[F_MAX], mac[32];
	presence_head(f, P_KEY);
	f[F_HDR] = (uint8_t)wantReply;
	f[F_HDR + 1] = (uint8_t)pubLen;
	memcpy(f + F_HDR + 2, pub, pubLen);
	int len = F_HDR + 2 + pubLen;
	if (tok && tok[0]) {   /* their friend token (a request we sent): older builds read only up to the identity */
		memcpy(f + len, tok, FTOK_LEN);
		len += FTOK_LEN;
	}
	hmac_k(g_pkey, f, len, mac);
	memcpy(f + len, mac, F_TAG);
	send_frame(node, f, len + F_TAG);
}

static void key_send(uint64_t node, int wantReply, const char* tok)
{
	if (!g_mypubLen || g_onRoom || !g_self) return;   /* never tie the throwaway room ID to our real one (part 4) */
	key_send_pub(node, wantReply, tok, g_mypub, g_mypubLen);
}

/* From the room node: the ROOM's public identity (part 5), so a joiner can sign a friend request to it. */
static void key_send_room(uint64_t node, int wantReply, const char* tok)
{
	if (!g_roompubLen || !g_onRoom || !g_self) return;
	key_send_pub(node, wantReply, tok, g_roompub, g_roompubLen);
}

/* bye: an empty status to every friend when the game closes, so they see us go offline at once
   instead of after PRESENCE_TTL_MS. */
static void presence_send(int bye)
{
	uint64_t to[MAX_FRIENDS];
	uint32_t echo[MAX_FRIENDS], age[MAX_FRIENDS];
	char blob[P_BLOB], rtok[MAX_FRIENDS][FTOK_LEN + 1];
	DWORD now = GetTickCount();
	if (!g_self || (!bye && g_saidBye)) return;   /* restarting: no node yet; or closing */
	int const alias = g_onRoom != 0;   /* hosting an Open room: our status goes out from the throwaway node (P_ALIAS) */
	uint64_t dst[MAX_FRIENDS];
	EnterCriticalSection(&g_mlock);
	int n = g_nfriends, firstReq = g_nfriends - g_nrequests;
	memcpy(to, g_friends, n * sizeof *to);
	memcpy(blob, g_pblob, sizeof blob);
	memcpy(rtok, g_rtok, sizeof rtok);
	for (int i = 0; i < n; i++) {
		pres_t* p = pres_find(to[i], 0);
		int heard = p && p->theirAt && now - p->theirAt < PRESENCE_TTL_MS;
		echo[i] = heard ? p->theirTick : 0;
		age[i] = heard ? now - p->theirAt : 0;
		dst[i] = p && p->alias && now - p->aliasAt < PRESENCE_TTL_MS ? p->alias : to[i];   /* they host an Open room */
	}
	LeaveCriticalSection(&g_mlock);
	/* A friend request: our name only, never our status or code (they haven't accepted us). */
	char req[P_BLOB];
	size_t nameLen = strcspn(blob, "	");
	_snprintf(req, sizeof req, "%.*s	Friend request	", (int)nameLen, blob);
	req[sizeof req - 1] = 0;
	for (int i = 0; i < n; i++) {
		if (alias && bye && i >= firstReq) continue;   /* nothing to take back: they never had our status */
		uint8_t key[32];
		EnterCriticalSection(&g_mlock);
		fkey_t* fk = fkey_find(to[i], 0);
		int haveKey = fk && fk->ok;
		if (haveKey) memcpy(key, fk->key, 32);
		LeaveCriticalSection(&g_mlock);
		/* the room node can't ask a friend for its identity: the stored one (friends.public) */
		if (!haveKey && alias && !bye && i < firstReq) haveKey = fpub_key(to[i], key) == 0;
		if (!haveKey) {   /* we don't know their identity yet: ask for it (no status until it's signed) */
			/* key_send stays quiet on the room node; there a request (our + on a joiner) asks with the room's identity
			   (part 5): its answer brings their real one, and the request then goes out as an alias frame */
			if (!bye && !alias) key_send(dst[i], 1, i >= firstReq ? rtok[i] : NULL);
			else if (!bye && i >= firstReq) key_send_room(to[i], 1, rtok[i]);
			continue;
		}
		char reqTok[P_BLOB];   /* a request carries their friend token in the third field (zt.c there strips it) */
		if (i >= firstReq && rtok[i][0]) { _snprintf(reqTok, sizeof reqTok, "%s%s", req, rtok[i]); reqTok[sizeof reqTok - 1] = 0; }
		const char* b = bye ? "" : i >= firstReq ? (rtok[i][0] ? reqTok : req) : blob;
		int bl = (int)strlen(b);
		uint8_t f[F_MAX];
		int len = F_HDR + 13 + g_mypubLen + bl;
		presence_head(f, alias ? P_SIGNED | P_ALIAS : P_SIGNED);
		memcpy(f + F_HDR, &now, 4);
		memcpy(f + F_HDR + 4, &echo[i], 4);
		memcpy(f + F_HDR + 8, &age[i], 4);
		f[F_HDR + 12] = (uint8_t)g_mypubLen;
		memcpy(f + F_HDR + 13, g_mypub, g_mypubLen);
		memcpy(f + F_HDR + 13 + g_mypubLen, b, bl);
		uint8_t mac[32];
		hmac_k(key, f, len, mac);
		memcpy(f + len, mac, F_TAG);
		send_frame(dst[i], f, len + F_TAG);
		SecureZeroMemory(key, sizeof key);
		SecureZeroMemory(reqTok, sizeof reqTok);
	}
	SecureZeroMemory(rtok, sizeof rtok);
}

/* pl: tick, echo, age (12 bytes); blob: the status text (bl bytes, 0 = their game is closing). */
static void presence_recv(uint64_t sender, const uint8_t* pl, const uint8_t* blobIn, int bl)
{
	uint32_t tick, echo, age;
	memcpy(&tick, pl, 4);
	memcpy(&echo, pl + 4, 4);
	memcpy(&age, pl + 8, 4);
	if (bl > P_BLOB - 1) bl = P_BLOB - 1;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_mlock);
	if (bl == 0) {   /* their game is closing: offline now */
		pres_t* gone = pres_find(sender, 0);
		int was = gone && gone->seen && now - gone->seen <= PRESENCE_TTL_MS;
		if (gone) { gone->seen = 0; gone->theirAt = 0; gone->rtt = 0; gone->alias = 0; }
		LeaveCriticalSection(&g_mlock);
		if (was) { char vb[20]; LOGN("zt: presence bye from %s", vstr(vaddr_of(sender), vb)); }
		return;
	}
	pres_t* p = pres_find(sender, 1);
	int fresh = !p->seen || now - p->seen > PRESENCE_TTL_MS;
	memcpy(p->blob, blobIn, bl);
	p->blob[bl] = 0;
	for (int i = 0; i < bl; i++) if ((unsigned char)p->blob[i] < 32 && p->blob[i] != '\t') p->blob[i] = ' ';
	p->seen = now;
	p->theirTick = tick;
	p->theirAt = now;
	if (echo) {
		int rtt = (int)(now - echo - age);
		if (rtt >= 0 && rtt < 10000) {
			if (rtt < 1) rtt = 1;   /* measured (0 = "not yet"): on one PC or a LAN the clock can't see less than 1 ms */
			p->rtt = p->rtt ? (p->rtt * 3 + rtt) / 4 : rtt;
			if (p->rtt < 1) p->rtt = 1;
		}
	}
	LeaveCriticalSection(&g_mlock);
	if (fresh) { char vb[20]; LOGN("zt: presence from %s", vstr(vaddr_of(sender), vb)); }
}

/* ---- host approval ----
   With approval on (our game hosting: zt_config.approval), a joiner who isn't the host's friend and wasn't let in
   during this room waits at the door: its hellos are answered with T_WAIT and the host's game asks "NAME wants to
   join: Allow / Deny" (zt_door_pending / zt_door_decide). Friends walk in. Allowed and denied players are kept until
   the room closes; a denied one gets T_DENIED at once.
   Guessing the code's 20-bit secret, whether approval is on or not: a sender whose
   hellos fail the code's signature with many different tags is ignored for a while. A sender's address can be forged and
   IDs are cheap, so wrong codes are also counted over all senders. Past GUESS_ALL_LIMIT a right code from a stranger gets
   no answer, which would tell a guesser that it is right: the host is asked as at the door (also with approval off) and
   only Allow lets them in. So guessing can't lock the room: friends and whoever was in it come in as always, anyone else
   through the host. */
#define DOOR_MAX 8
#define DOOR_GONE_MS 5000         /* a waiting joiner that stopped calling has gone */
#define GUESS_WINDOW_MS 600000    /* bad-code hellos are counted per sender over 10 minutes */
#define GUESS_LIMIT 30            /* distinct bad tags in that window: ignored until it ends */
#define GUESS_ALL_LIMIT 300       /* ... from all senders together: 2^20 codes would take 24 days */
typedef struct { uint64_t node; char name[24]; DWORD lastHello; int decision; int asked; int denies; DWORD deniedAt; int removed, told; } door_t;   /* decision 0 waiting, 1 allow, 2 deny; denies: times turned away (2 = for good); removed: a let-in player the host removed from the room, still a member: asked again at its next join request (zt_door_join); told: it knows that its code is right */
static door_t g_door[DOOR_MAX];
static int door_max(void)   /* test (YRQOL_TEST_DOORMAX=N, 1-8): a shorter list, so a few netpeers fill it */
{
	static int n;
	if (!n) {
		char v[8];
		int t = GetEnvironmentVariableA("YRQOL_TEST_DOORMAX", v, sizeof v) > 0 ? atoi(v) : 0;
		n = t >= 1 && t <= DOOR_MAX ? t : DOOR_MAX;
	}
	return n;
}
typedef struct { uint64_t node; DWORD since; int count; uint8_t tags[4][F_TAG]; int nt; } guess_t;
static guess_t g_guess[64];
#define GUESS_N ((int)(sizeof g_guess / sizeof *g_guess))
static DWORD g_guessAllSince;
static int g_guessAll;
static uint64_t g_wasIn[32];      /* who got in with the code we have now: they know it */
static int g_nwasIn;

/* caller holds g_mlock: a new room. all = 0 keeps the players the host let in when a match was played from the last
   room a short while ago: the game closes the room at the match start and makes it again after the score screen
   (rematch), and the players coming back by themselves are not asked about again (two-PC test 2026-11-23).
   A new code, or no recent match, forgets everyone. */
#define REMATCH_DOOR_MS 900000   /* 15 minutes after the last match packet */
static void door_reset(int all)
{
	DWORD now = GetTickCount();
	int keep = !all && g_matchSeen && now - g_matchSeen < REMATCH_DOOR_MS, kept = 0, barred = 0;
	for (int i = 0; i < door_max(); i++) {
		/* The turned-away stay turned away in the rematch room too */
		if (keep && g_door[i].node && g_door[i].decision) { g_door[i].decision == 1 ? kept++ : barred++; continue; }
		memset(&g_door[i], 0, sizeof g_door[i]);
	}
	if (kept) LOG("zt: door: %d player(s) let in before the match may come back unasked", kept);
	if (barred) LOG("zt: door: %d player(s) turned away before the match stay turned away", barred);
}

static door_t* door_find(uint64_t node, int make)   /* caller holds g_mlock */
{
	int slot = -1;
	for (int i = 0; i < door_max(); i++) {
		if (g_door[i].node == node) return &g_door[i];
		if (slot < 0 && !g_door[i].node) slot = i;
	}
	if (!make) return NULL;
	if (slot < 0) {   /* full: drop the waiting one heard from longest ago (decided ones are kept). Never a removed player
	                     who is still a member: its record is what makes
	                     zt_door_join ask again; without it the next join request would pass unasked. */
		for (int i = 0; i < door_max(); i++)
			if (!g_door[i].decision && !(g_door[i].removed && find_node(g_door[i].node))
			    && (slot < 0 || g_door[i].lastHello < g_door[slot].lastHello)) slot = i;
	}
	if (slot < 0) {   /* All decided; a let-in player who has left the room makes way
	                     (it is asked again if it comes back). The turned-away are kept, so they can't ask again by
	                     crowding the door. None to drop: NULL, and the caller turns the newcomer away. */
		for (int i = 0; i < door_max(); i++)
			if (g_door[i].decision == 1 && !find_node(g_door[i].node) && (slot < 0 || g_door[i].lastHello < g_door[slot].lastHello)) slot = i;
		if (slot < 0) return NULL;
		char vb[20];
		LOGN("zt: door: list full, %s (let in, has left) makes way", vstr(vaddr_of(g_door[slot].node), vb));
	}
	memset(&g_door[slot], 0, sizeof g_door[slot]);
	g_door[slot].node = node;
	return &g_door[slot];
}

static int is_friend(uint64_t node)   /* caller holds g_mlock: a friend (not a request we sent) */
{
	for (int i = 0; i < g_nfriends - g_nrequests; i++) if (g_friends[i] == node) return 1;
	return 0;
}

/* A hello signed with the wrong code: count it (only new tags: a joiner with a stale code repeats the same hello).
   Caller holds g_mlock. */
static void guess_count(uint64_t node, const uint8_t* tag)
{
	DWORD now = GetTickCount();
	int found = -1, oldest = 0;
	for (int i = 0; i < GUESS_N; i++) {
		if (g_guess[i].node == node) { found = i; break; }
		if (g_guess[i].since < g_guess[oldest].since) oldest = i;
	}
	if (found < 0) {
		found = oldest;
		memset(&g_guess[found], 0, sizeof g_guess[found]);
		g_guess[found].node = node;
		g_guess[found].since = now;
	}
	guess_t* g = &g_guess[found];
	if (now - g->since > GUESS_WINDOW_MS) { g->since = now; g->count = 0; g->nt = 0; }
	if (g->count >= GUESS_LIMIT) return;
	for (int i = 0; i < g->nt && i < 4; i++) if (memcmp(g->tags[i], tag, F_TAG) == 0) return;
	memcpy(g->tags[g->nt % 4], tag, F_TAG);
	g->nt++;
	if (++g->count == GUESS_LIMIT) {
		char vb[20];
		LOGN("zt: %s keeps trying wrong codes: ignored for 10 minutes", vstr(vaddr_of(node), vb));
	}
	if (now - g_guessAllSince > GUESS_WINDOW_MS) { g_guessAllSince = now; g_guessAll = 0; }
	if (++g_guessAll == GUESS_ALL_LIMIT) LOG("zt: many wrong codes: strangers get no answer until the host lets them in");
}

static int guess_blocked(uint64_t node)   /* caller holds g_mlock */
{
	DWORD now = GetTickCount();
	for (int i = 0; i < GUESS_N; i++)
		if (g_guess[i].node == node) return g_guess[i].count >= GUESS_LIMIT && now - g_guess[i].since <= GUESS_WINDOW_MS;
	return 0;
}

static int guess_many(void)   /* caller holds g_mlock */
{
	return g_guessAll >= GUESS_ALL_LIMIT && GetTickCount() - g_guessAllSince <= GUESS_WINDOW_MS;
}

static int was_in(uint64_t node)   /* caller holds g_mlock */
{
	for (int i = 0; i < 32; i++) if (g_wasIn[i] == node) return 1;
	return 0;
}

static void guess_new_code(void)   /* caller holds g_mlock: what was guessed, and who knew the code, is void */
{
	g_guessAll = 0;
	memset(g_wasIn, 0, sizeof g_wasIn);
}

/* A player the host removed from the room (zt_door_forget) and hasn't let in again, or turned away since: still a
   member, so its join requests reach the door (zt_door_join), but nothing else of the room's. */
static int held(uint64_t node)   /* caller holds g_mlock */
{
	if (!g_cfg.host) return 0;
	door_t* d = door_find(node, 0);
	return d && d->removed && d->decision != 1;
}

int zt_door_held(uint32_t vaddr)
{
	uint64_t const node = zt_member_node(vaddr);
	if (!node) return 0;
	EnterCriticalSection(&g_mlock);
	int const h = held(node);
	LeaveCriticalSection(&g_mlock);
	return h;
}

int zt_door_pending(uint64_t* node, char* name, int size)
{
	DWORD now = GetTickCount();
	int got = 0;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < door_max() && !got; i++) {
		door_t* d = &g_door[i];
		if (!d->node || d->decision || d->asked || now - d->lastHello > DOOR_GONE_MS) continue;
		d->asked = 1;
		*node = d->node;
		if (name && size > 0) snprintf(name, size, "%s", d->name[0] ? d->name : "A player");
		got = 1;
	}
	LeaveCriticalSection(&g_mlock);
	return got;
}

int zt_door_denies(uint64_t node)
{
	EnterCriticalSection(&g_mlock);
	door_t* d = door_find(node, 0);
	int const n = d ? d->denies : 0;
	LeaveCriticalSection(&g_mlock);
	return n;
}

int zt_door_still_there(uint64_t node)
{
	DWORD now = GetTickCount();
	int there = 0;
	EnterCriticalSection(&g_mlock);
	door_t* d = door_find(node, 0);
	if (d && !d->decision && now - d->lastHello <= DOOR_GONE_MS) there = 1;
	LeaveCriticalSection(&g_mlock);
	return there;
}

void zt_door_decide(uint64_t node, int allow)
{
	char vb[20];
	if (allow < 0) {   /* "not now" (Esc on the question): no answer, the player keeps waiting and is asked again */
		EnterCriticalSection(&g_mlock);
		door_t* w = door_find(node, 0);
		if (w && !w->decision) w->asked = 0;
		LeaveCriticalSection(&g_mlock);
		LOG("zt: host left %s at the door unanswered", vstr(vaddr_of(node), vb));
		return;
	}
	EnterCriticalSection(&g_mlock);
	door_t* d = door_find(node, 1);
	int final = 0, told = 0;
	if (d) {
		told = d->told |= allow;
		d->decision = allow ? 1 : 2;
		d->asked = 1;
		if (!allow) { d->denies++; d->deniedAt = GetTickCount(); final = d->denies >= 2; }
	}
	int const back = d && d->removed && allow;
	LeaveCriticalSection(&g_mlock);
	LOG("zt: host %s %s%s", allow ? "let in" : "turned away", vstr(vaddr_of(node), vb), final ? " for good" : "");
	if (back) send_members();   /* a removed player let in again: back on the member list */
	if (allow) {   /* test (netpeer --door-stall SECS): a slow link, the let-in player's hellos go unanswered a while */
		char v[16];
		if (GetEnvironmentVariableA("ZTB_DOORSTALL", v, sizeof v) > 0 && atoi(v) > 0) {
			g_doorStallUntil = (GetTickCount() + (DWORD)atoi(v) * 1000) | 1;
			LOG("zt: door: test stall, no answers for %d s", atoi(v));
		}
	}
	if (!allow && told) {   /* its next hello gets it again, should this one be lost */
		uint8_t fr[F_MAX];
		seal_send(node, fr, frame_head(fr, T_DENIED, final ? D_FINAL : 0, 0, 0, NULL, 0));
	}
}

void zt_door_forget(uint32_t vaddr)
{
	char vb[20];
	uint64_t const node = zt_member_node(vaddr);
	if (!node) return;
	int forgot = 0;
	EnterCriticalSection(&g_mlock);
	door_t* d = door_find(node, 0);
	if (d && d->decision == 1) {   /* It stays a member, so the hello door never sees it again */
		d->decision = 0;
		d->asked = 0;
		d->lastHello = 0;
		d->removed = 1;
		forgot = 1;
	}
	LeaveCriticalSection(&g_mlock);
	if (forgot) {
		LOG("zt: door: %s was removed, the let-in is forgotten (asks again); off the member list until then", vstr(vaddr, vb));
		send_members();   /* the other members drop it now, not at the next list */
	}
}

int zt_door_join(uint32_t vaddr)
{
	if (!g_cfg.host || !g_cfg.approval) return 1;
	uint64_t const node = zt_member_node(vaddr);
	if (!node) return 1;
	int pass = 1, deny = 0, final = 0, fresh = 0, wait = 0;
	EnterCriticalSection(&g_mlock);
	door_t* d = door_find(node, 0);
	if (d && d->removed) {
		if (is_friend(node)) memset(d, 0, sizeof *d);   /* became a friend since: friends walk in */
		else if (d->decision == 2) {
			if (d->denies < 2 && GetTickCount() - d->deniedAt >= deny_hold_ms()) {   /* may ask once more after the hold */
				d->decision = 0;
				d->asked = 0;
				d->lastHello = 0;
			} else { pass = 0; deny = 1; final = d->denies >= 2; }
		}
		if (d->node && d->decision == 0) {
			pass = 0;
			wait = 1;   /* Tell it so ("Waiting for the host to let you in...") */
			fresh = !d->lastHello;
			d->lastHello = GetTickCount() | 1;
		}
	}
	LeaveCriticalSection(&g_mlock);
	char vb[20];
	if (fresh) LOGM("zt: %s asks to join the room again after being removed: waits at the door", vstr(vaddr, vb));
	if (deny) {
		uint8_t fr[F_MAX];
		seal_send(node, fr, frame_head(fr, T_DENIED, final ? D_FINAL : 0, 0, 0, NULL, 0));
	}
	if (wait) send_simple(node, T_WAIT);
	return pass;
}

int zt_door_waiting(void)
{
	DWORD at = (DWORD)g_doorWaitAt;
	return at && (g_state == 2 || g_state == 3) && GetTickCount() - at < 3000;   /* 3: a removed player asking again */
}

/* ---- session keys ----
   Everyone with the Room Code holds the code's key, and a modified client can send from another node's address
   (a test showed it: ZeroTier never checks the IPv6 source), so a frame signed with the code's key from a member's
   address may come from anyone with the code: a goodbye in a member's name cut them out of a match, a member
   list or a goodbye in the host's name rewrote or ended a joiner's room. So every session frame but T_SKEY is signed
   with a key per pair of nodes:
     K = HMAC-SHA256(code key, "Battle Lab session v1" + the pair's key from both ZeroTier identities)
   (the friend keys' pair key, ztid.cpp, made with the identity this node runs now: the room's on an Open room's own
   node). Making it takes the code and one of the two identities' private keys. T_SKEY carries the sender's public
   identity (u8 length + text) and is signed with the code's key; the receiver checks it against the sender's node
   (fkey_learn / rkey_learn: cached, and limited per window by val_take) and keeps K in
   g_skeys until the session changes or closes. A forged T_SKEY gets nowhere: another identity fails the check, and the
   real one gives a key only its owner can use.
   A frame for a node we have no key for goes out as T_SKEY asking for theirs (S_WANT) instead: every protocol here
   repeats (hello every 1 s, member list every 3 s, pings every 2 s, the game resends its packets). A joiner's hello
   always goes with its T_SKEY, so a host that lost its key (restart, room closed and opened) learns it again.
   Our T_SKEY carries a tag made with the code's key, and one such frame would let the code's 20-bit secret be searched
   offline. So it goes only to a node that has shown it holds the code (its own T_SKEY checked), to our host, and to the
   members of our session (a reply reaches the node that owns the address, whoever forged the frame that asked). */
#define SKEYS 40
#define SKEY_ASK_MS 1000         /* our own "send me yours" to the same node at most once a second */
#define SKEY_REPLY_MS 2000       /* an answer to the same node at most once every 2 s */
static const char SKEY_LABEL[] = "Battle Lab session v1";
typedef struct { uint64_t node; uint8_t key[32]; int ok; DWORD at, askAt, replyAt; } skey_t;
static skey_t g_skeys[SKEYS];

/* caller holds g_mlock. make: a free row, else the one used longest ago that is neither our host nor a member. */
static skey_t* skey_find(uint64_t node, int make)
{
	int slot = -1;
	if (!node) return NULL;   /* (a free row's node is 0) */
	for (int i = 0; i < SKEYS; i++) {
		if (g_skeys[i].node == node) return &g_skeys[i];
		if (slot < 0 && !g_skeys[i].node) slot = i;
	}
	if (!make) return NULL;
	DWORD const now = GetTickCount();
	for (int pass = 0; slot < 0 && pass < 2; pass++)
		for (int i = 0; i < SKEYS; i++) {
			uint64_t const n = g_skeys[i].node;
			if (!pass && (n == g_anchor || find_node(n))) continue;
			if (slot < 0 || now - g_skeys[i].at > now - g_skeys[slot].at) slot = i;
		}
	SecureZeroMemory(&g_skeys[slot], sizeof g_skeys[slot]);
	g_skeys[slot].node = node;
	g_skeys[slot].at = now;
	return &g_skeys[slot];
}

static void skey_clear(void) { SecureZeroMemory(g_skeys, sizeof g_skeys); }   /* caller holds g_mlock */

static int skey_have(uint64_t node)
{
	EnterCriticalSection(&g_mlock);
	skey_t const* e = skey_find(node, 0);
	int const ok = e && e->ok;
	LeaveCriticalSection(&g_mlock);
	return ok;
}

/* Tags the frame (n bytes, room for F_TAG more) with our key with `node`. 1 = done, 0 = no key yet. */
static int skey_tag(uint64_t node, uint8_t* f, int n)
{
	uint8_t key[32], mac[32];
	EnterCriticalSection(&g_mlock);
	skey_t const* e = skey_find(node, 0);
	int const ok = e && e->ok;
	if (ok) memcpy(key, e->key, 32);
	LeaveCriticalSection(&g_mlock);
	if (!ok) return 0;
	hmac_k(key, f, n, mac);
	memcpy(f + n, mac, F_TAG);
	SecureZeroMemory(key, sizeof key);
	return 1;
}

/* Our T_SKEY to `node`: the public identity this node runs (want: ask for theirs). reply: an answer (SKEY_REPLY_MS),
   else our own ask (SKEY_ASK_MS). Callers send only to the nodes the comment above names. */
static void skey_send(uint64_t node, int want, int reply)
{
	int const room = g_onRoom != 0;
	int const pl = room ? g_roompubLen : g_mypubLen;
	if (!g_keyed || !node || node == g_self) return;
	if (pl <= 0 || pl >= PUB_MAX) {
		static int told;
		if (!told++) LOG("zt: our identity could not be read: no session keys, nobody can join or be joined");
		return;
	}
	DWORD const now = GetTickCount();
	uint8_t f[F_MAX], b[1 + PUB_MAX], mac[32];
	EnterCriticalSection(&g_mlock);
	if (reply && stale_frame()) {   /* it showed it holds the old session's code, not this one's */
		LeaveCriticalSection(&g_mlock);
		return;
	}
	skey_t* e = skey_find(node, 1);
	DWORD* const last = reply ? &e->replyAt : &e->askAt;
	int const go = !*last || now - *last >= (DWORD)(reply ? SKEY_REPLY_MS : SKEY_ASK_MS);
	if (go) *last = now ? now : 1;
	b[0] = (uint8_t)pl;
	memcpy(b + 1, room ? g_roompub : g_mypub, pl);
	int const n = frame_head(f, T_SKEY, want ? S_WANT : 0, 0, 0, b, 1 + pl);
	hmac(f, n, mac);   /* under the lock: with the code the check above was about */
	LeaveCriticalSection(&g_mlock);
	if (!go) return;
	memcpy(f + n, mac, F_TAG);
	send_frame(node, f, n + F_TAG);
}

/* A session frame (n bytes before its tag) to `node`, signed with our key with it; without one, our T_SKEY asks for
   theirs instead (the frame is lost: the protocols repeat). 0 = sent. */
static int seal_send(uint64_t node, uint8_t* f, int n)
{
	if (n < 0) return -1;
	if (!skey_tag(node, f, n)) { skey_send(node, 1, 0); return -1; }
	send_frame(node, f, n + F_TAG);
	return 0;
}

/* K with `node` from the public identity it sent. 0 = kept, -1 = not that node's identity, or the check is busy (it
   asks again). Runs on run()'s thread (the identity check is costly). */
static int skey_learn(uint64_t node, const char* pub)
{
	uint8_t pk[32], in[sizeof SKEY_LABEL - 1 + 32], k[32];
	if ((g_onRoom ? rkey_learn(node, pub, pk) : fkey_learn(node, node, pub, pk)) != 0) return -1;
	memcpy(in, SKEY_LABEL, sizeof SKEY_LABEL - 1);
	memcpy(in + sizeof SKEY_LABEL - 1, pk, 32);
	EnterCriticalSection(&g_mlock);   /* g_key with it: zt_session changes it under this lock */
	int const keyed = g_keyed != 0 && !stale_frame();   /* (the check above takes a while: our room may be another now) */
	skey_t* e = keyed ? skey_find(node, 1) : NULL;
	if (e) {
		hmac(in, sizeof in, k);
		memcpy(e->key, k, 32);
		e->ok = 1;
		e->at = GetTickCount();
	}
	LeaveCriticalSection(&g_mlock);
	SecureZeroMemory(pk, sizeof pk);
	SecureZeroMemory(in, sizeof in);
	SecureZeroMemory(k, sizeof k);
	if (!e) return -1;
	char vb[20];
	LOGN("zt: session key with %s", vstr(vaddr_of(node), vb));
	return 0;
}

/* Codes are being guessed (guess_many): a stranger's T_SKEY with the right code gets no answer, which would tell a
   guesser it is right. It knocks at the door as its hello did before, so the host is asked ("host approval", name
   unknown: "A player"); once let in, it is answered. Caller: run()'s thread. */
static void skey_knock(uint64_t node)
{
	char vb[20];
	DWORD const now = GetTickCount();
	EnterCriticalSection(&g_mlock);
	if (stale_frame()) { LeaveCriticalSection(&g_mlock); return; }
	door_t* d = door_find(node, 1);
	if (d && d->decision == 2 && d->denies < 2 && now - d->deniedAt >= deny_hold_ms()) {
		d->decision = 0;   /* turned away once: may ask once more after the hold */
		d->asked = 0;
		d->lastHello = 0;
	}
	int const fresh = d && !d->decision && !d->lastHello;
	if (d && !d->decision) d->lastHello = now | 1;
	LeaveCriticalSection(&g_mlock);
	if (fresh) LOGN("zt: %s waits at the door", vstr(vaddr_of(node), vb));
}

static int rejoin_back(uint64_t node)   /* caller holds g_mlock: a player of the match a restarted host takes back */
{
	int back = 0;
	if (g_nrejoin) {
		uint32_t const v = vaddr_of(node);
		for (int i = 0; i < g_nrejoin; i++) back |= g_rejoinVaddr[i] == v;
	}
	return back;
}

/* A T_SKEY from `sender` (its address checked). */
static void skey_recv(uint64_t sender, const uint8_t* f, int n)
{
	const uint8_t* pl = f + F_HDR;
	int const plen = n - F_HDR - F_TAG;
	uint8_t mac[32], d = 0;
	hmac(f, n - F_TAG, mac);
	for (int i = 0; i < F_TAG; i++) d |= mac[i] ^ f[n - F_TAG + i];
	if (d) {   /* not signed with this code: dropped, and counted when it's a joiner calling our room */
		if (g_cfg.host) {
			EnterCriticalSection(&g_mlock);
			guess_count(sender, f + n - F_TAG);
			LeaveCriticalSection(&g_mlock);
		}
		return;
	}
	if (plen < 2 || pl[0] == 0 || pl[0] >= PUB_MAX || 1 + pl[0] > plen) return;
	char pub[PUB_MAX];
	memcpy(pub, pl + 1, pl[0]);
	pub[pl[0]] = 0;
	EnterCriticalSection(&g_mlock);
	int const member = find_node(sender) != NULL;
	if (!g_cfg.host && sender != g_anchor && !member) {   /* a joiner keys with its host and the members it lists */
		LeaveCriticalSection(&g_mlock);
		return;
	}
	int const stranger = g_cfg.host && !member && !rejoin_back(sender) && !is_friend(sender) && !was_in(sender);
	if (stranger && guess_blocked(sender)) {   /* as its hellos were */
		LeaveCriticalSection(&g_mlock);
		return;
	}
	door_t const* const door = stranger ? door_find(sender, 0) : NULL;
	int const quiet = stranger && guess_many() && !(door && door->told);
	skey_t const* const e = skey_find(sender, 0);
	int const had = e && e->ok;
	LeaveCriticalSection(&g_mlock);
	if (!had && skey_learn(sender, pub) != 0) return;
	if (quiet) { skey_knock(sender); return; }
	if (!had && !g_cfg.host && sender == g_anchor && g_state == 2) g_lastHello = 0;   /* our hello can go now */
	if (f[5] & S_WANT) skey_send(sender, 0, 1);
}

/* "dropped data from X: not a member of our room", once per sender in 10 s (a stranger can send many) */
static void log_not_member(uint64_t sender)
{
	static uint64_t toldNode;
	static DWORD toldAt;
	DWORD const now = GetTickCount();
	if (toldNode == sender && now - toldAt < 10000) return;
	toldNode = sender;
	toldAt = now;
	char vb[20];
	LOGN("zt: dropped data from %s: not a member of our room", vstr(vaddr_of(sender), vb));
}

/* Any other session frame from `sender` (its address checked): 1 = signed with our key with it. */
static int skey_check(uint64_t sender, const uint8_t* f, int n)
{
	uint8_t key[32], mac[32], d = 0;
	EnterCriticalSection(&g_mlock);
	skey_t const* e = skey_find(sender, 0);
	int const have = e && e->ok;
	if (have) memcpy(key, e->key, 32);
	int const ours = find_node(sender) || (!g_cfg.host && sender == g_anchor) || (g_cfg.host && rejoin_back(sender));
	LeaveCriticalSection(&g_mlock);
	if (!have) {
		/* We have no key for it (we restarted, or closed and opened the session, or it is new). Our host, a member or a
		   player of a match we take back is asked for its identity; the answer goes to that node's own address. Anyone
		   else gets nothing: a joiner calls with T_SKEY first. */
		if (ours) skey_send(sender, 1, 0);
		else if (f[4] == T_DATA) log_not_member(sender);
		return 0;
	}
	hmac_k(key, f, n - F_TAG, mac);
	SecureZeroMemory(key, sizeof key);
	for (int i = 0; i < F_TAG; i++) d |= mac[i] ^ f[n - F_TAG + i];
	if (d) {   /* someone else's frame under that node's address (or signed with the code's key): the log shows the
	              virtual address only, never a node ID */
		static uint64_t toldNode;
		static DWORD toldAt;
		DWORD const now = GetTickCount();
		if (toldNode != sender || now - toldAt >= 10000) {
			toldNode = sender;
			toldAt = now;
			char vb[20];
			LOGN("zt: session frame from %s with a bad pair signature dropped", vstr(vaddr_of(sender), vb));
		}
		return 0;
	}
	return 1;
}

/* ---- version gate: refusals ---- */
/* Host: the "X couldn't join" line and log line for a joiner the version gate turned away (theirs: its identity text,
   mine: ours, line: zt_ident_compare's text for the host, ls its size). Once a minute per joiner and kind of
   difference (version, or files), not per text (a new version on every hello used to give a new line each time), and
   one such line in 5 s at most from anyone. Caller: run()'s thread. */
static void refused_notice(uint64_t sender, int stranger, char* theirs, const char* mine, char* line, int ls)
{
	DWORD now = GetTickCount();
	char vj[32], vh[32], vb[20];
	ident_get(theirs, "v", vj, sizeof vj);
	ident_get(mine, "v", vh, sizeof vh);
	uint64_t const why = !vj[0] || strcmp(vj, vh) != 0 ? 2 : 3;
	int seen = now - g_refusedNoticeAt < REFUSED_NOTICE_GAP_MS, slot = 0;
	if (stranger && now - g_refusedStrangerAt < REFUSED_NOTICE_STRANGER_GAP_MS) seen = 1;
	for (int i = 0; i < 8; i++) {
		if (g_refused[i].node == sender && g_refused[i].why == why && now - g_refused[i].at < REFUSED_NOTICE_MS) seen = 1;
		if (g_refused[i].at < g_refused[slot].at) slot = i;
	}
	if (seen) return;
	g_refused[slot].node = sender;
	g_refused[slot].why = why;
	g_refused[slot].at = now;
	g_refusedNoticeAt = now;
	if (stranger) {   /* none of the stranger's own words in our chat (REFUSED_NOTICE_STRANGER_GAP_MS) */
		g_refusedStrangerAt = now;
		if (why == 2) snprintf(line, ls, "A player couldn't join: they have a different Battle Lab version.");
		else {
			ident_drop_key(theirs, "name");
			zt_ident_compare(theirs, mine, NULL, 0, line, ls);
		}
	}
	memcpy(g_remoteVer, vj, sizeof g_remoteVer);
	LOGN("zt: refused a joiner %s (Battle Lab %s; versions or gameplay files differ)", vstr(vaddr_of(sender), vb), vj[0] ? vj : "?");
	if (g_cfg.notice) g_cfg.notice(ZT_NOTICE_TURNED_AWAY, line);
}

/* Joiner: our host refused us (pl: its identity text): the version gate's message for the player, and no more calling. */
static void host_refused(const uint8_t* pl, int plen)
{
	char mine[ZT_IDENT_MAX], theirs[ZT_IDENT_MAX], text[240];
	int tl = plen < ZT_IDENT_MAX ? plen : ZT_IDENT_MAX - 1;
	memcpy(theirs, pl, tl);
	theirs[tl] = 0;
	EnterCriticalSection(&g_mlock);
	memcpy(mine, g_ident, sizeof mine);
	LeaveCriticalSection(&g_mlock);
	if (zt_ident_compare(mine, theirs, text, sizeof text, NULL, 0) == 0)
		snprintf(text, sizeof text, "You can't join: the host turned you away. You both need the same Battle Lab version.");
	InterlockedExchange(&g_state, 4);
	char vt[32] = { 0 };
	ident_get(theirs, "v", vt, sizeof vt);
	memcpy(g_remoteVer, vt, sizeof g_remoteVer);
	LOG("zt: the host refused us (host has Battle Lab %s; versions or gameplay files differ)", vt[0] ? vt : "?");
	if (g_cfg.notice) g_cfg.notice(ZT_NOTICE_REFUSED, text);
}

/* ---- old-format frames ----
   Battle Lab 0.2.x tagged every session frame with the code's key alone (the frame layout above, without session
   keys or T_SKEY). Neither side can read the other's session frames, so a 0.2.x player calling a newer host heard
   nothing and saw "Couldn't find your friend's game" instead of the version message. One old-format exchange stays,
   for that message only:
   - host: an old-format hello (tagged with the code's key) whose version differs from ours is answered with an
     old-format refused carrying our identity text, as 0.2.x hosts did; the old game shows its own "different version"
     message, and our chat gets the usual "couldn't join" line (refused_notice).
   - joiner: a host that hasn't sent its session key after OLD_HELLO_AFTER_MS may be an older one, so our hello goes to
     it in the old format too (to our host only, which holds the code), and an old-format refused from it while we
     still have no session key with it shows the version message.
   Nothing else is taken in the old format: no join, no data, no other frame type; an old-format hello of our own
   version gets nothing.
   The refusal is tagged with the code's key, and one such frame would let the code's 20-bit secret be searched offline
   ("session keys" above). So only a hello whose own code-key tag checks is answered: its sender holds the code
   already, and the answer goes to the node that owns the address, whoever forged the frame. A hello whose tag fails
   is a wrong code: from a stranger it is counted with the other wrong codes (guess_count) and gets nothing. A stranger
   ignored for its wrong codes (guess_blocked) gets nothing either, and while codes are being guessed from many senders
   (guess_many) no stranger is answered, as on the current path. One answer per sender in OLD_REPLY_MS at most (an old
   game stops calling at the first one it hears). */
#define OLD_REPLY_MS 2000        /* host: an old-format refusal to the same node at most once every 2 s */
#define OLD_HELLO_AFTER_MS 3000  /* joiner: no session key from our host this long: call in the old format too */
static struct { uint64_t node; DWORD at; } g_oldReply[8];
static DWORD g_keylessSince;     /* joiner: since when we call our host without its session key (0 = not now) */
static DWORD g_oldHelloAt;       /* joiner: our last old-format hello in that time (0 = none) */
/* Joiner: anyone with the code can send an old-format refusal in the host's name, and the first one used to end the try
   with a false "the host has version X". It is kept, and shown only when the host's key still hasn't come after this
   long: a host of our version answers well before. Less than the join screen's 20 s, so the message still comes first. */
#define OLD_REFUSED_WAIT_MS 12000
static char g_oldRefusal[ZT_IDENT_MAX];
static int g_oldRefusalLen;      /* 0 = none */
static void host_refused(const uint8_t* pl, int plen);

static int code_tag_ok(const uint8_t* f, int n)   /* the frame's tag is the code key's */
{
	uint8_t mac[32], d = 0;
	hmac(f, n - F_TAG, mac);
	for (int i = 0; i < F_TAG; i++) d |= mac[i] ^ f[n - F_TAG + i];
	return !d;
}

static int other_version(const char* theirs, const char* mine)   /* that identity's version isn't ours, or it has none */
{
	char vt[32], vm[32];
	ident_get(theirs, "v", vt, sizeof vt);
	ident_get(mine, "v", vm, sizeof vm);
	return !vt[0] || strcmp(vt, vm) != 0;
}

/* Host: a T_HELLO from a node we have no session key with. 1 = an old-format one (answered or not), 0 = not tagged with
   the code's key: skey_check deals with it as before (a current joiner's hello whose key we lost, or a wrong code). */
static int old_hello(uint64_t sender, const uint8_t* f, int n)
{
	char mine[ZT_IDENT_MAX], theirs[ZT_IDENT_MAX], line[200];
	EnterCriticalSection(&g_mlock);
	if (stale_frame()) { LeaveCriticalSection(&g_mlock); return 1; }
	/* Nothing proves who sent it (the code's key is everyone's who has the code), so the line in our chat is a
	   stranger's whatever node it names: none of its words under a friend's name. The guessing rules still go by the
	   name: a member's or a returning player's hello after we lost its key is no guess, and the answer goes to the node
	   named, never to whoever borrowed the name. */
	int const known = find_node(sender) || rejoin_back(sender) || is_friend(sender) || was_in(sender);
	int const blocked = !known && guess_blocked(sender);
	int const quiet = !known && guess_many();
	memcpy(mine, g_ident, sizeof mine);
	if (!blocked && !code_tag_ok(f, n)) {
		if (!known) guess_count(sender, f + n - F_TAG);
		LeaveCriticalSection(&g_mlock);
		return 0;
	}
	LeaveCriticalSection(&g_mlock);
	if (blocked || !mine[0]) return 1;   /* (our identity not known yet: the old game calls again in a second) */
	int const plen = n - F_HDR - F_TAG;
	int const tl = plen < ZT_IDENT_MAX ? plen : ZT_IDENT_MAX - 1;
	memcpy(theirs, f + F_HDR, tl);
	theirs[tl] = 0;
	if (!other_version(theirs, mine)) return 1;   /* our version in the old format: a current joiner's extra hello */
	zt_ident_compare(theirs, mine, NULL, 0, line, sizeof line);
	if (!quiet) {
		DWORD const now = GetTickCount();
		int slot = -1, go = 1;
		for (int i = 0; i < 8; i++) if (g_oldReply[i].node == sender) { slot = i; break; }
		if (slot >= 0) go = now - g_oldReply[slot].at >= OLD_REPLY_MS;
		else {
			slot = 0;
			for (int i = 1; i < 8; i++) if (now - g_oldReply[i].at > now - g_oldReply[slot].at) slot = i;
		}
		if (go) {
			uint8_t fr[F_MAX], mac[32];
			g_oldReply[slot].node = sender;
			g_oldReply[slot].at = now;
			int const len = frame_head(fr, T_REFUSED, 0, 0, 0, mine, (int)strlen(mine));
			if (len > 0) {
				hmac(fr, len, mac);
				memcpy(fr + len, mac, F_TAG);
				send_frame(sender, fr, len + F_TAG);
			}
		}
	}
	refused_notice(sender, 1, theirs, mine, line, sizeof line);
	return 1;
}

/* Joiner: a T_REFUSED from a node we have no session key with. 1 = our host's old-format refusal (shown when its
   version differs), 0 = anything else (skey_check as before). */
static int old_refused(uint64_t sender, const uint8_t* f, int n)
{
	if (sender != g_anchor || g_state != 2 || !g_keylessSince || !g_oldHelloAt || !code_tag_ok(f, n)) return 0;
	char mine[ZT_IDENT_MAX], theirs[ZT_IDENT_MAX];
	int const plen = n - F_HDR - F_TAG;
	int const tl = plen < ZT_IDENT_MAX ? plen : ZT_IDENT_MAX - 1;
	memcpy(theirs, f + F_HDR, tl);
	theirs[tl] = 0;
	EnterCriticalSection(&g_mlock);
	memcpy(mine, g_ident, sizeof mine);
	LeaveCriticalSection(&g_mlock);
	if (!other_version(theirs, mine)) return 1;   /* a host of our version refuses in the current format */
	if (!g_oldRefusalLen) LOGM("zt: an answer in the old frame format in the host's name: an older Battle Lab, unless its key still comes");
	memcpy(g_oldRefusal, theirs, sizeof g_oldRefusal);
	g_oldRefusalLen = tl;
	return 1;
}

/* A session frame from a node we have no session key with: 1 = an old-format frame dealt with here. */
static int old_frame(uint64_t sender, const uint8_t* f, int n)
{
	if (g_cfg.host) return f[4] == T_HELLO && old_hello(sender, f, n);
	return f[4] == T_REFUSED && old_refused(sender, f, n);
}

/* Joiner, at each hello: keyless = we have no session key with our host. Calling (state 2) that long without one, the
   hello goes in the old format too. */
static void old_hello_send(int keyless, DWORD now)
{
	if (!keyless || g_state != 2) { g_keylessSince = 0; g_oldHelloAt = 0; g_oldRefusalLen = 0; return; }
	if (g_oldRefusalLen && g_keylessSince && now - g_keylessSince >= OLD_REFUSED_WAIT_MS) {
		int const len = g_oldRefusalLen;
		g_oldRefusalLen = 0;
		host_refused((const uint8_t*)g_oldRefusal, len);
		return;
	}
	if (!g_keylessSince) { g_keylessSince = now ? now : 1; return; }
	if (now - g_keylessSince < OLD_HELLO_AFTER_MS || !g_keyed || !g_anchor) return;
	uint8_t f[F_MAX], mac[32];
	char id[ZT_IDENT_MAX];
	EnterCriticalSection(&g_mlock);
	memcpy(id, g_ident, sizeof id);
	LeaveCriticalSection(&g_mlock);
	int const n = frame_head(f, T_HELLO, 0, 0, 0, id, (int)strlen(id));
	if (n < 0) return;
	hmac(f, n, mac);
	memcpy(f + n, mac, F_TAG);
	send_frame(g_anchor, f, n + F_TAG);
	if (!g_oldHelloAt) LOG("zt: no session key from the host yet: calling in the old frame format too (an older host)");
	g_oldHelloAt = now | 1;
}

/* ---- receiving ---- */
/* Tests only (zt_config.pongDelayMs): a ping answered late, off the receive thread. Waiting on it made pings from two
   members queue, and the second one read twice the delay. */
typedef struct { uint64_t node; int len; uint8_t f[F_MAX]; } late_t;
static DWORD WINAPI pong_late_run(void* p)
{
	late_t* l = (late_t*)p;
	Sleep(g_cfg.pongDelayMs);
	send_frame(l->node, l->f, l->len);
	free(l);
	return 0;
}
static void pong_late(uint64_t node, const uint8_t* f, int len)
{
	late_t* l = (late_t*)malloc(sizeof *l);
	if (!l) return;
	l->node = node;
	l->len = len;
	memcpy(l->f, f, len);
	HANDLE t = CreateThread(NULL, 0, pong_late_run, l, 0, NULL);
	if (t) CloseHandle(t); else free(l);
}

static void on_frame(const uint8_t* f, int n, const struct zts_sockaddr_in6* from)
{
	if (n < F_HDR + F_TAG) return;
	uint32_t magic;
	memcpy(&magic, f, 4);
	if (magic != F_MAGIC) return;
	if (f[4] == T_PRESENCE) {   /* the sender must be the node it came from, and prove it (friend keys) */
		uint64_t ps = 0, pa = 0;
		for (int i = 0; i < 5; i++) ps = (ps << 8) | f[10 + i];
		const uint8_t* pb = (const uint8_t*)&from->sin6_addr;
		for (int i = 5; i < 10; i++) pa = (pa << 8) | pb[i];
		if (ps != pa || ps == g_self || !g_mypubLen) return;
		const uint8_t* pl = f + F_HDR;
		const int plen = n - F_HDR - F_TAG;
		char pub[PUB_MAX];
		uint8_t key[32], pm[32], pd = 0;
		if (f[5] == P_KEY) {   /* their public identity: check it, keep the key, answer with ours if asked */
			hmac_k(g_pkey, f, n - F_TAG, pm);
			for (int i = 0; i < F_TAG; i++) pd |= pm[i] ^ f[n - F_TAG + i];
			if (pd || plen < 2 || pl[1] == 0 || pl[1] >= PUB_MAX || 2 + pl[1] > plen) return;
			/* a stranger's key frame must carry our friend token (after the identity); checked before the costly
			   identity check, so a guess costs us nothing */
			if (!token_gate(ps, plen - 2 - pl[1] >= FTOK_LEN ? pl + 2 + pl[1] : NULL, "key request")) return;
			memcpy(pub, pl + 2, pl[1]);
			pub[pl[1]] = 0;
			if (fkey_learn(ps, ps, pub, key) != 0) return;
			SecureZeroMemory(key, sizeof key);
			if (pl[0] == 1) {
				DWORD now = GetTickCount();
				EnterCriticalSection(&g_mlock);
				fkey_t* k = fkey_find(ps, 0);
				int reply = k && now - k->lastReply >= FKEY_REPLY_MS;
				if (reply) k->lastReply = now;
				int const member = is_member(ps);
				LeaveCriticalSection(&g_mlock);
				/* on the room node only a player in the room gets an answer: the room's identity (part 5) */
				if (reply && g_onRoom) { if (member) key_send_room(ps, 0, NULL); }
				else if (reply) key_send(ps, 0, NULL);
			}
			return;
		}
		if (f[5] == (P_SIGNED | P_ALIAS)) {   /* a friend's status from the throwaway node of the Open room it hosts */
			if (plen < 13 || pl[12] <= 10 || pl[12] >= PUB_MAX || 13 + pl[12] > plen) return;
			memcpy(pub, pl + 13, pl[12]);
			pub[pl[12]] = 0;
			uint64_t real = 0;   /* the identity starts with its node ID: 10 hex digits, then ':' */
			for (int i = 0; i < 10; i++) {
				char c = pub[i];
				int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
				if (v < 0) return;
				real = (real << 4) | (uint64_t)v;
			}
			if (pub[10] != ':' || real == ps || real == g_real || real == g_self) return;
			EnterCriticalSection(&g_mlock);
			int const fr = is_friend(real);   /* a friend may speak from another node */
			int const knownReal = is_known(real);   /* or someone we asked: this is their Accept */
			int const askedPs = is_request_row(ps);   /* we asked the room node: the host's Accept (part 5) */
			int const memberPs = is_member(ps);   /* a player in our room: its + on our row (part 5) */
			LeaveCriticalSection(&g_mlock);
			const uint8_t* ab = pl + 13 + pl[12];
			int abl = plen - 13 - pl[12];
			int isReq = 0;
			if (!fr) {   /* part 5: a request or an Accept from someone who isn't our friend yet */
				if (abl == 0) return;
				int tabs = 0, second = -1, third = -1;
				for (int i = 0; i < abl; i++) if (ab[i] == '\t') { if (++tabs == 1) second = i + 1; else if (tabs == 2) { third = i + 1; break; } }
				static const char rq[] = "Friend request";
				isReq = second >= 0 && third - 1 - second == (int)sizeof rq - 1 && memcmp(ab + second, rq, sizeof rq - 1) == 0;
				int const has = third >= 0 && abl - third == FTOK_LEN;
				if (!knownReal && !askedPs && !memberPs && !token_gate(ps, has ? ab + third : NULL, "friend request")) return;
				if (has) abl = third;   /* our token: stripped before the hub sees the status */
				if (!knownReal && !isReq && !askedPs) return;   /* a status from a stranger: not for us */
			}
			if (fkey_learn(ps, real, pub, key) != 0) return;
			hmac_k(key, f, n - F_TAG, pm);
			SecureZeroMemory(key, sizeof key);
			for (int i = 0; i < F_TAG; i++) pd |= pm[i] ^ f[n - F_TAG + i];
			if (pd) {   /* a spoofed alias: the friend's identity, but not signed with our friendship key */
				EnterCriticalSection(&g_mlock);
				fkey_t* k = fkey_find(real, 0);
				int first = k && !k->badLogged;
				if (k) k->badLogged = 1;
				LeaveCriticalSection(&g_mlock);
				if (first) LOGN("zt: alias status with a bad friend signature dropped");   /* never names either node */
				return;
			}
			if (fr && askedPs) {   /* a request to the room node of someone who is our friend already: the hub drops its row */
				EnterCriticalSection(&g_mlock);
				int dup = 0;
				for (int i = 0; i < g_nacc; i++) dup |= g_accAsked[i] == ps && g_accReal[i] == real;
				if (!dup && g_nacc < ACCEPTED_MAX) { g_accAsked[g_nacc] = ps; g_accReal[g_nacc] = real; g_nacc++; }
				LeaveCriticalSection(&g_mlock);
			}
			if (!fr && !knownReal && !isReq) {   /* the room's host accepted our request: it is really `real` */
				EnterCriticalSection(&g_mlock);
				int dup = 0;
				for (int i = 0; i < g_nacc; i++) dup |= g_accAsked[i] == ps && g_accReal[i] == real;
				if (!dup && g_nacc < ACCEPTED_MAX) { g_accAsked[g_nacc] = ps; g_accReal[g_nacc] = real; g_nacc++; }
				LeaveCriticalSection(&g_mlock);
				if (!dup) LOG("zt: the room's host accepted our friend request: now known by its own ID");   /* names neither node */
			} else if (!fr && !knownReal) {
				static uint64_t logged;   /* once per sender, not every few seconds */
				if (logged != real) { logged = real; LOGN("zt: friend request through a room node"); }
			}
			presence_recv(real, pl, ab, abl);
			if (abl > 0) {
				DWORD now = GetTickCount();
				EnterCriticalSection(&g_mlock);
				pres_t* p = pres_find(real, 0);
				int const fresh = p && p->alias != ps;
				if (p) { p->alias = ps; p->aliasAt = now; }
				LeaveCriticalSection(&g_mlock);
				if (fresh) LOG("zt: a friend hosts an Open room: status through its room node");
			}
			return;
		}
		if (f[5] != P_SIGNED) return;   /* unsigned status (the old format, or someone else's) is ignored */
		if (plen < 13 || pl[12] == 0 || pl[12] >= PUB_MAX || 13 + pl[12] > plen) return;
		/* From a stranger this is a friend request ("name\tFriend request\t" + our token): kept only with our token,
		   which is stripped before the blob goes on (the hub never sees it). A stranger's goodbye (empty) is dropped
		   quietly: their request just times out. */
		const uint8_t* sb = pl + 13 + pl[12];
		int sbl = plen - 13 - pl[12];
		EnterCriticalSection(&g_mlock);
		int friendly = is_known(ps) || is_member(ps);
		LeaveCriticalSection(&g_mlock);
		if (!friendly) {
			if (sbl == 0) return;
			int tabs = 0, third = -1;
			for (int i = 0; i < sbl; i++) if (sb[i] == '\t' && ++tabs == 2) { third = i + 1; break; }
			int has = third >= 0 && sbl - third == FTOK_LEN;
			if (!token_gate(ps, has ? sb + third : NULL, "friend request")) return;
			if (has) sbl = third;   /* strip it (checked against the whole frame's signature below) */
		}
		memcpy(pub, pl + 13, pl[12]);
		pub[pl[12]] = 0;
		if (fkey_learn(ps, ps, pub, key) != 0) return;
		hmac_k(key, f, n - F_TAG, pm);
		SecureZeroMemory(key, sizeof key);
		for (int i = 0; i < F_TAG; i++) pd |= pm[i] ^ f[n - F_TAG + i];
		if (pd && g_onRoom && g_roompubLen) {   /* a player in our Open room signs with the room identity's key (part 5) */
			EnterCriticalSection(&g_mlock);
			int const member = is_member(ps);
			LeaveCriticalSection(&g_mlock);
			if (member && rkey_learn(ps, pub, key) == 0) {
				hmac_k(key, f, n - F_TAG, pm);
				SecureZeroMemory(key, sizeof key);
				pd = 0;
				for (int i = 0; i < F_TAG; i++) pd |= pm[i] ^ f[n - F_TAG + i];
			}
		}
		if (pd) {   /* signed, but not with our friendship key: not from them */
			EnterCriticalSection(&g_mlock);
			fkey_t* k = fkey_find(ps, 0);
			int first = k && !k->badLogged;
			if (k) k->badLogged = 1;
			LeaveCriticalSection(&g_mlock);
			if (first) { char vb[20]; LOGN("zt: status from %s with a bad friend signature dropped", vstr(vaddr_of(ps), vb)); }
			return;
		}
		presence_recv(ps, pl, sb, sbl);
		EnterCriticalSection(&g_mlock);
		pres_t* rp = pres_find(ps, 0);
		if (rp) rp->alias = 0;   /* heard on their real node again: their Open room has closed */
		LeaveCriticalSection(&g_mlock);
		return;
	}
	if (!g_keyed) return;   /* no session: only presence frames (above) are for us; the zero key verifies nothing */
	uint64_t sender = 0, src = 0;
	for (int i = 0; i < 5; i++) sender = (sender << 8) | f[10 + i];
	const uint8_t* b = (const uint8_t*)&from->sin6_addr;
	for (int i = 5; i < 10; i++) src = (src << 8) | b[i];
	/* The address alone proves nothing (anyone can send from another's), but must still match: a second check */
	if (sender != src || sender == g_self || !sender) return;
	g_frameGen = g_sessGen;   /* before g_active: a close in between leaves one of the two wrong (stale_frame) */
	if (!g_active) return;
	if (f[4] == T_SKEY) { skey_recv(sender, f, n); return; }   /* signed with the code's key (wrong codes counted) */
	if (!skey_have(sender) && old_frame(sender, f, n)) return;   /* a 0.2.x player's hello, or its host's refusal */
	if (!skey_check(sender, f, n)) return;   /* everything else: with our session key with the sender */

	const int type = f[4];
	const uint8_t* pl = f + F_HDR;
	const int plen = n - F_HDR - F_TAG;
	char vb[20];
	if (type == T_HELLO) {
		if (!g_cfg.host) return;
		if (g_doorStallUntil) {
			if ((int)(g_doorStallUntil - GetTickCount()) > 0) return;
			g_doorStallUntil = 0;
		}
		EnterCriticalSection(&g_mlock);
		if (stale_frame()) { LeaveCriticalSection(&g_mlock); return; }
		DWORD const hnow = GetTickCount();
		for (int i = 0; i < 8; i++)
			if (g_byeQuiet[i].node == sender && hnow - g_byeQuiet[i].at < BYE_QUIET_MS) {
				LeaveCriticalSection(&g_mlock);
				return;   /* a late hello of the session that just left */
			}
		int known = find_node(sender) != NULL;
		int back = 0;   /* a player of the match this restarted host takes back (zt_rejoin_allow) */
		if (!known && g_nrejoin) {
			uint32_t const sv = vaddr_of(sender);
			for (int i = 0; i < g_nrejoin; i++) back |= g_rejoinVaddr[i] == sv;
		}
		/* Codes are being guessed: no answer may tell a stranger that this one is right (above, "host approval") */
		int const stranger = !known && !back && !is_friend(sender) && !was_in(sender);
		int const quiet = stranger && guess_many();
		if (stranger && guess_blocked(sender)) {
			LeaveCriticalSection(&g_mlock);
			return;
		}
		door_t const* const asked = stranger ? door_find(sender, 0) : NULL;
		int const door = g_cfg.approval || quiet || (asked && asked->denies);   /* turned away: not past the host */
		char mine[ZT_IDENT_MAX], theirs[ZT_IDENT_MAX], line[200];
		memcpy(mine, g_ident, sizeof mine);
		LeaveCriticalSection(&g_mlock);
		if (!known) {   /* version gate: a newcomer must run our version with our gameplay files */
			if (!mine[0]) return;   /* our own identity isn't known yet: the joiner calls again in a second */
			int tl = plen < ZT_IDENT_MAX ? plen : ZT_IDENT_MAX - 1;
			memcpy(theirs, pl, tl);
			theirs[tl] = 0;
			if (zt_ident_compare(theirs, mine, NULL, 0, line, sizeof line) != 0) {
				if (!quiet) send_ident(sender, T_REFUSED);
				refused_notice(sender, stranger, theirs, mine, line, sizeof line);
				return;
			}
		}
		if (!known && !back && g_friendsOnly) {   /* Friends only, whatever the door question says */
			EnterCriticalSection(&g_mlock);
			int const friend_ = is_friend(sender);
			LeaveCriticalSection(&g_mlock);
			if (!friend_) {
				uint8_t fr[F_MAX];
				if (!quiet) seal_send(sender, fr, frame_head(fr, T_DENIED, D_FRIENDS, 0, 0, NULL, 0));
				DWORD now = GetTickCount();
				int seen = 0, slot = 0;
				for (int i = 0; i < 8; i++) {   /* log the same stranger at most once a minute (it says hello every second) */
					if (g_refused[i].node == sender && g_refused[i].why == 1 && now - g_refused[i].at < REFUSED_NOTICE_MS) seen = 1;
					if (g_refused[i].at < g_refused[slot].at) slot = i;
				}
				if (!seen) {
					g_refused[slot].node = sender;
					g_refused[slot].why = 1;
					g_refused[slot].at = now;
					LOGN("zt: turned away %s (friends only)", vstr(vaddr_of(sender), vb));
				}
				return;
			}
		}
		if (!known && !back && door) {   /* Strangers wait at the door */
			int wait = 0, deny = 0, final = 0, hush = quiet;
			EnterCriticalSection(&g_mlock);
			if (stale_frame()) { LeaveCriticalSection(&g_mlock); return; }
			if (!is_friend(sender)) {
				door_t* d = door_find(sender, 1);
				if (d && d->told) hush = 0;
				/* Turned away once = may ask once more after the hold; twice = for good */
				if (d && d->decision == 2 && d->denies < 2 && GetTickCount() - d->deniedAt >= deny_hold_ms()) {
					d->decision = 0;
					d->asked = 0;
					d->lastHello = 0;
					LOGN("zt: %s was turned away once and asks again", vstr(vaddr_of(sender), vb));
				}
				if (!d) {   /* No room at the door (door_find); it used to wait forever */
					deny = 1;
					LOGN("zt: door: list full, nobody can make way: %s turned away", vstr(vaddr_of(sender), vb));
				}
				else if (d->decision == 2) { deny = 1; final = d->denies >= 2; }
				else if (d->decision != 1) {
					wait = 1;
					if (!hush) d->told = 1;
					{
						if (!d->lastHello) LOGN("zt: %s waits at the door", vstr(vaddr_of(sender), vb));
						d->lastHello = GetTickCount() | 1;
						int tl = plen < ZT_IDENT_MAX ? plen : ZT_IDENT_MAX - 1;
						char theirs[ZT_IDENT_MAX];
						memcpy(theirs, pl, tl);
						theirs[tl] = 0;
						ident_get(theirs, "name", d->name, sizeof d->name);
					}
				}
			}
			LeaveCriticalSection(&g_mlock);
			if (hush && (deny || wait)) return;
			if (deny) {
				uint8_t fr[F_MAX];
				seal_send(sender, fr, frame_head(fr, T_DENIED, final ? D_FINAL : 0, 0, 0, NULL, 0));
				return;
			}
			if (wait) { send_simple(sender, T_WAIT); return; }
		}
		EnterCriticalSection(&g_mlock);
		if (stale_frame()) { LeaveCriticalSection(&g_mlock); return; }   /* the room it called was closed meanwhile */
		touch(sender);
		if (!known && !was_in(sender)) g_wasIn[g_nwasIn++ % 32] = sender;
		if (known) {   /* a removed player waiting at the door (zt_door_join) is still there while it keeps calling */
			door_t* d = door_find(sender, 0);
			if (d && d->removed && !d->decision && d->lastHello) d->lastHello = GetTickCount() | 1;
		}
		LeaveCriticalSection(&g_mlock);
		if (!known) send_members();
		else {   /* a keepalive: answer just that member so it knows we're still here */
			uint8_t fr[F_MAX], one[MEMBERS_PL];
			uint64_t to[MAX_MEMBERS];
			int n = members_payload(one, to);
			seal_send(sender, fr, frame_head(fr, T_MEMBERS, members_flags(), 0, 0, one, n));
		}
	} else if (type == T_MEMBERS) {
		if (g_cfg.host || sender != g_anchor || plen < 1 || plen < 1 + 5 * pl[0]) return;
		int cnt = pl[0] > MAX_MEMBERS ? MAX_MEMBERS : pl[0];
		uint64_t list[MAX_MEMBERS + 1];
		list[0] = g_anchor;
		for (int i = 0; i < cnt; i++) {
			uint64_t id = 0;
			for (int k = 0; k < 5; k++) id = (id << 8) | pl[1 + 5 * i + k];
			list[1 + i] = id;
		}
		EnterCriticalSection(&g_mlock);
		if (stale_frame()) { LeaveCriticalSection(&g_mlock); return; }
		for (int i = (f[5] & M_PARTIAL) ? -1 : g_nmembers - 1; i >= 0; i--) {   /* members the host no longer lists are gone */
			int keep = 0;
			for (int j = 0; j <= cnt; j++) if (list[j] == g_members[i].node) keep = 1;
			if (!keep) drop_at(i, ZT_LEFT_BYE);
		}
		for (int j = 0; j <= cnt; j++) if (list[j] != g_self) { member_t* m = touch(list[j]); (void)m; }
		LeaveCriticalSection(&g_mlock);
		for (int j = 1; j <= cnt; j++)   /* members we have no key for yet: ask them now, not at our next frame to them */
			if (list[j] != g_self && !skey_have(list[j])) skey_send(list[j], 1, 0);
		if (plen >= 1 + 21 * pl[0]) {   /* the members' player names */
			static char told[MAX_MEMBERS][16];   /* what was logged last, per list position */
			const uint8_t* names = pl + 1 + 5 * pl[0];
			for (int i = 0; i < cnt; i++) {
				char nm[16];
				memcpy(nm, names + 16 * i, 15);
				nm[15] = 0;
				if (!nm[0] || list[1 + i] == g_self) continue;
				uint32_t v = vaddr_of(list[1 + i]);
				if (g_cfg.name_learn) g_cfg.name_learn(v, nm);
				if (strcmp(told[i], nm) != 0) {
					memcpy(told[i], nm, 16);
					LOGM("zt: the host names member %s '%s'", vstr(v, vb), nm);
				}
			}
		}
		EnterCriticalSection(&g_mlock);   /* (zt_session sets the state under it too) */
		int const stale = stale_frame(), in = !stale && g_state == 2;
		if (in) InterlockedExchange(&g_state, 3);
		LeaveCriticalSection(&g_mlock);
		if (stale) return;
		g_anchorSeen = GetTickCount();
		if (in) {
			InterlockedExchange(&g_doorWaitAt, 0);   /* let in: a later stay at the door (removed, asks again) starts afresh */
			LOGM("zt: connected to the host %s (%d members)", vstr(vaddr_of(g_anchor), vb), cnt + 1);
		}
	} else if (type == T_PING) {
		EnterCriticalSection(&g_mlock);
		int known = find_node(sender) != NULL;
		if (known) touch(sender);
		LeaveCriticalSection(&g_mlock);
		if (known && plen == 4) {
			uint8_t fr[F_MAX];
			int const len = frame_head(fr, T_PONG, 0, 0, 0, pl, 4);
			if (!skey_tag(sender, fr, len)) return;
			if (g_cfg.pongDelayMs > 0) pong_late(sender, fr, len + F_TAG);   /* tests: a slow link */
			else send_frame(sender, fr, len + F_TAG);
		}
	} else if (type == T_PONG) {
		if (plen != 4) return;
		uint32_t echo;
		memcpy(&echo, pl, 4);
		DWORD const now = GetTickCount();
		int rtt = -1;
		EnterCriticalSection(&g_mlock);
		member_t* m = find_node(sender);
		for (int k = 0; m && echo && k < 3; k++)   /* only an answer to a ping we sent it, once */
			if (m->pingNonce[k] == echo) { rtt = (int)(now - m->pingAt[k]); m->pingNonce[k] = 0; break; }
		if (rtt == 0) rtt = 1;
		if (m && rtt > 0 && rtt <= 10000) {
			char vb2[20];
			if (!m->rtt) LOG("zt: member %s ping %d ms", vstr(m->vaddr, vb2), rtt);
			m->lastSeen = GetTickCount();
			add_ping(m, rtt);
		}
		LeaveCriticalSection(&g_mlock);
	} else if (type == T_DATA) {
		uint32_t v;
		EnterCriticalSection(&g_mlock);
		/* The host only takes data from members it let in (version gate, friends only, door). A joiner only from the
		   host and the members of the host's list: anyone with the Room
		   Code can sign a frame, and a joiner used to add any sender to its members, so a player the host turned away
		   reached the joiners' games and got their broadcasts. The host itself counts before its first list. */
		if (!find_node(sender) && (g_cfg.host || sender != g_anchor)) {
			LeaveCriticalSection(&g_mlock);
			log_not_member(sender);
			return;
		}
		member_t* m = touch(sender);
		v = m ? m->vaddr : vaddr_of(sender);
		LeaveCriticalSection(&g_mlock);
		if (sender == g_anchor) g_anchorSeen = GetTickCount();
		InterlockedIncrement(&g_rxData);
		uint16_t ss, ds;
		memcpy(&ss, f + 6, 2);
		memcpy(&ds, f + 8, 2);
		if (g_cfg.deliver) g_cfg.deliver(v, ss, ds, (const char*)pl, plen);
	} else if (type == T_REFUSED) {
		if (g_cfg.host || sender != g_anchor || g_state != 2) return;
		host_refused(pl, plen);
	} else if (type == T_WAIT) {   /* state 3: removed from the room, asking to join it again (zt_door_join) */
		if (g_cfg.host || sender != g_anchor || g_state < 2) return;
		if (g_state == 4) {   /* turned away once, asking again after the wait: still in the host's room, so in contact */
			g_anchorSeen = GetTickCount();
			InterlockedExchange(&g_state, 3);
		}
		if (!g_doorWaitAt) LOGM("zt: waiting for the host to let us in");
		InterlockedExchange(&g_doorWaitAt, (LONG)(GetTickCount() | 1));
	} else if (type == T_DENIED) {   /* state 3: we were removed from the room and asked to join it again (zt_door_join) */
		/* State 4 too: a removed player turned away once still reaches the host's
		   room through the game's own join request a minute later, and that second answer must be shown. The host
		   answers every held request, so a repeat of the same answer within 10 s is not shown again. */
		if (g_cfg.host || sender != g_anchor || g_state < 2) return;
		DWORD const dnow = GetTickCount();
		if (g_state == 4 && g_deniedShownAt && f[5] == g_deniedShownFlags && dnow - g_deniedShownAt < 10000) return;
		g_deniedShownAt = dnow | 1;
		g_deniedShownFlags = f[5];
		InterlockedExchange(&g_state, 4);
		InterlockedExchange(&g_doorWaitAt, 0);
		if (f[5] & D_FRIENDS) {
			LOGM("zt: the host's game is for friends only");
			if (g_cfg.notice) g_cfg.notice(ZT_NOTICE_REFUSED, "This game is for the host's friends only.");
		} else if (f[5] & D_FINAL) {   /* the second no: nothing to wait for, every later try gets this answer at once */
			LOGM("zt: the host didn't let us in again: no more asking while its room is open");
			g_deniedHost = 0;
			if (g_cfg.notice) g_cfg.notice(ZT_NOTICE_REFUSED, "The host didn't let you in again. You can't ask to join this game anymore.");
		} else {
			LOGM("zt: the host didn't let us in");
			g_deniedHost = sender;
			g_deniedAt = GetTickCount();
			if (g_cfg.notice) g_cfg.notice(ZT_NOTICE_REFUSED, "The host didn't let you in. You can ask once more in a minute.");
		}
	} else if (type == T_BYE) {
		if (!g_cfg.host && sender == g_anchor && (f[5] & B_REJOIN) && g_inMatch) {   /* as silent as after its crash */
			LOGM("zt: the host's rejoin failed; it may try again");
			return;
		}
		int const why = !g_cfg.host && sender == g_anchor && (f[5] & B_NEWCODE) ? ZT_LEFT_NEWCODE : ZT_LEFT_BYE;
		int dropped = 0;
		EnterCriticalSection(&g_mlock);
		if (stale_frame()) { LeaveCriticalSection(&g_mlock); return; }
		for (int i = 0; i < g_nmembers; i++) if (g_members[i].node == sender) { drop_at(i, why); dropped = 1; break; }
		if (g_cfg.host) {   /* late hellos of this session are ignored for a moment (g_byeQuiet) */
			int slot = 0;
			for (int i = 0; i < 8; i++) {
				if (g_byeQuiet[i].node == sender) { slot = i; break; }
				if (g_byeQuiet[i].at < g_byeQuiet[slot].at) slot = i;
			}
			g_byeQuiet[slot].node = sender;
			g_byeQuiet[slot].at = GetTickCount();
		}
		LeaveCriticalSection(&g_mlock);
		if (g_cfg.host) {   /* only a member's changes the list: anyone with the code could have it sent to the whole room */
			if (dropped) send_members();
		} else if (sender == g_anchor && g_state == 3) {
			InterlockedExchange(&g_state, 2);
			if (g_inMatch) {
				/* The host quit a match that runs on for the rest of us. Its game
				   says goodbye when it closes its socket, but the other players are still in our match: dropping them
				   too stopped every frame between us (we only send to members), and with three or more players the
				   joiners lost each other (reconnect dialog). They stay until our game is back in the lobby. */
				EnterCriticalSection(&g_mlock);
				int left = g_nmembers;
				LeaveCriticalSection(&g_mlock);
				LOGM("zt: the host closed the session; our match runs on with %d other player(s)", left);
			} else {
				LOGM(why == ZT_LEFT_NEWCODE ? "zt: the host made a new room code" : "zt: the host closed the session");
				EnterCriticalSection(&g_mlock);   /* the session is gone with it: every member */
				for (int i = g_nmembers - 1; i >= 0; i--) drop_at(i, ZT_LEFT_BYE);
				LeaveCriticalSection(&g_mlock);
			}
		}
	}
}

/* ---- timers ---- */
/* Every 2 s: ping every member. (Direct / relayed comes from ZeroTier's peer events, see on_event: libzt's
   zts_core_query_path_count is an unimplemented stub in this version.) */
static void ping_all(void)
{
	uint64_t to[MAX_MEMBERS];
	uint32_t nonce[MAX_MEMBERS];
	int n;
	BCryptGenRandom(NULL, (PUCHAR)nonce, sizeof nonce, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
	DWORD const now = GetTickCount();
	EnterCriticalSection(&g_mlock);
	n = g_nmembers;
	for (int i = 0; i < n; i++) {
		member_t* m = &g_members[i];
		to[i] = m->node;
		int slot = 0;   /* the oldest outstanding ping makes way */
		for (int k = 1; k < 3; k++) if (now - m->pingAt[k] > now - m->pingAt[slot]) slot = k;
		m->pingNonce[slot] = nonce[i] ? nonce[i] : 1;
		m->pingAt[slot] = now;
		nonce[i] = m->pingNonce[slot];
	}
	LeaveCriticalSection(&g_mlock);
	if (!n) return;
	uint8_t f[F_MAX];
	for (int i = 0; i < n; i++) {   /* (one we have no key for is asked for it) */
		int len = frame_head(f, T_PING, 0, 0, 0, &nonce[i], 4);
		seal_send(to[i], f, len);
	}
}

DWORD zt_heard_ms(void);

static void timers(void)
{
	DWORD now = GetTickCount();
	static DWORD lastStatus;
	if (g_cfg.statusMs > 0 && now - lastStatus >= (DWORD)g_cfg.statusMs) {   /* diagnostics: is traffic flowing? */
		lastStatus = now;
		DWORD heard = zt_heard_ms();
		LOG("zt: tick members %d heard %ld ms data in %ld out %ld failed sends %ld (err %ld) node %s", zt_member_count(),
			heard == 0x7FFFFFFF ? -1L : (long)heard, InterlockedExchange(&g_rxData, 0), InterlockedExchange(&g_txData, 0),
			InterlockedExchange(&g_txFail, 0), (long)g_txFailErr, g_nodeOffline ? "offline" : "online");
	}
	if (g_online && now - g_lastPresence >= PRESENCE_MS) {   /* friends, whatever the session does */
		g_lastPresence = now;
		presence_send(0);
		fpubs_save();
	}
	if (!g_active) return;
	char vb[20];
	if (now - g_lastPing >= PING_MS) {
		g_lastPing = now;
		ping_all();
	}
	DWORD const silentMs = (g_matchSeen && now - g_matchSeen < MATCH_RECENT_MS) ? MATCH_SILENT_MS : SILENT_MS;
	if (g_cfg.host) {
		int dropped = 0;
		EnterCriticalSection(&g_mlock);
		for (int i = g_nmembers - 1; i >= 0; i--)
			if (now - g_members[i].lastSeen > silentMs) { drop_at(i, ZT_LEFT_SILENT); dropped = 1; }
		LeaveCriticalSection(&g_mlock);
		if (dropped || now - g_lastList >= KEEPALIVE_MS) send_members();
		return;
	}
	if (g_state == 3 && now - g_anchorSeen > silentMs) {
		InterlockedExchange(&g_state, 2);
		LOG("zt: lost contact with the host %s", vstr(vaddr_of(g_anchor), vb));
		EnterCriticalSection(&g_mlock);   /* the host is gone, and with it the session: every member */
		for (int i = g_nmembers - 1; i >= 0; i--) drop_at(i, ZT_LEFT_SILENT);
		LeaveCriticalSection(&g_mlock);
	}
	if (g_state == 2 && g_anchor && g_anchor == g_deniedHost && now - g_deniedAt < deny_hold_ms()) {
		/* That host turned us away a moment ago; don't knock again yet */
		InterlockedExchange(&g_state, 4);
		InterlockedExchange(&g_doorWaitAt, 0);
		int const secs = (int)((deny_hold_ms() - (now - g_deniedAt) + 4999) / 5000) * 5;   /* up to the next 5 */
		char text[128];
		snprintf(text, sizeof text, "The host didn't let you in. You can ask once more in %d seconds.", secs);
		LOG("zt: not asking the host again yet (it turned us away %u s ago)", (unsigned)((now - g_deniedAt) / 1000));
		if (g_cfg.notice) g_cfg.notice(ZT_NOTICE_REFUSED, text);
		return;
	}
	if (g_state == 4 || !g_ident[0] || !g_anchor) return;   /* refused, identity not known yet, or idle */
	if (g_state == 2 && g_inMatch) {
		/* The host left while our match runs on. Its game re-makes the room at once, and a
		   hello from us now got in unasked (the rematch door remembers us), so its room listed us although we were
		   still playing. Knock again once our game is back in the lobby (it sends lobby packets only there). */
		if (g_inMatch == 1) {
			InterlockedExchange(&g_inMatch, 2);   /* still in the match; logged */
			LOG("zt: not calling the host %s while our match runs", vstr(vaddr_of(g_anchor), vb));
		}
		return;
	}
	if (!g_lastHello || now - g_lastHello >= (DWORD)(g_state == 3 ? KEEPALIVE_MS : HELLO_MS)) {
		/* Every hello goes with our session key frame: the host may have none for us (it restarted, or closed and opened
		   its room). Without its key the hello can't be signed, and the key frame asks for it. */
		int const keyless = !skey_have(g_anchor);
		skey_send(g_anchor, keyless, 0);
		old_hello_send(keyless, now);   /* still no key after a few seconds: the host may be an older version */
		send_ident(g_anchor, T_HELLO);
		g_lastHello = now;
	}
}

/* ---- ZeroTier events (libzt's thread) ---- */
static void on_event(void* msg)
{
	zts_event_msg_t* m = (zts_event_msg_t*)msg;
	if (g_scrubbed) return;
	switch (m->event_code) {
	case ZTS_EVENT_NODE_ONLINE: InterlockedExchange(&g_nodeOffline, 0); LOG("zt: online"); break;
	case ZTS_EVENT_NODE_OFFLINE: InterlockedExchange(&g_nodeOffline, 1);
		/* This flag blips for ~5 s at a time on healthy links (seen on both
		   PCs of a two-PC match while frames kept flowing). Its only reader is YRQoL_Net_Offline (yrqolnet.c), which
		   also wants 5 s of silence from every player and Windows seeing no internet, so a blip changes nothing. */
		LOG("zt: ZeroTier reports its node offline (its root servers; players may still be in reach, nothing acts on this alone)"); break;
	case ZTS_EVENT_NODE_FATAL_ERROR: LOG("zt: fatal error (identity collision?)"); break;
#ifdef ZT_BRIDGE
	case ZTS_EVENT_PEER_PATH_DISCOVERED:
#endif
	case ZTS_EVENT_PEER_DIRECT:
	case ZTS_EVENT_PEER_RELAY:
#ifdef ZT_BRIDGE
		if (m->peer && m->peer->peer_id == g_anchor && m->event_code != ZTS_EVENT_PEER_RELAY) {
			int port[4] = { 0 };   /* libzt's path_count isn't usable here (its struct differs from ZeroTier's) */
			for (int i = 0; i < 4; i++) {
				const struct zts_sockaddr_in* a = (const struct zts_sockaddr_in*)&m->peer->paths[i].address;
				if (a->sin_family == ZTS_AF_INET || a->sin_family == ZTS_AF_INET6) port[i] = ntohs(a->sin_port);
			}
			LOG("zt: test: direct paths to the host's ports %d %d %d %d", port[0], port[1], port[2], port[3]);
		}
		if (m->event_code == ZTS_EVENT_PEER_PATH_DISCOVERED) break;
#endif
		if (m->peer) {
			int path = m->event_code == ZTS_EVENT_PEER_DIRECT ? 2 : 1;
			char vb[20];
			EnterCriticalSection(&g_mlock);
			if (m->peer->role == ZTS_PEER_ROLE_LEAF) peer_add(m->peer->peer_id);
			int slot = -1;
			for (int i = 0; i < 32; i++) {
				if (g_paths[i].node == m->peer->peer_id) { slot = i; break; }
				if (slot < 0 && !g_paths[i].node) slot = i;
			}
			if (slot >= 0) { g_paths[slot].node = m->peer->peer_id; g_paths[slot].path = path; }
			member_t* mm = find_node(m->peer->peer_id);
			if (mm && mm->path != path) {
				mm->path = path;
				LOG("zt: member %s path %s", vstr(mm->vaddr, vb), path == 2 ? "direct" : "relayed");
			}
			LeaveCriticalSection(&g_mlock);
		}
		break;
	default: break;
	}
}

static void apply_session(void);

/* ---- throwaway room identity (design: MULTIPLAYER-ONLINE.md
   "Throwaway room ID") ----
   An Open room (Host Game with Friends only off) is hosted under a fresh ZeroTier identity in <storage>\room, so a
   posted Room Code leads to an identity that is gone when the room closes, never to the player's Friend Code. The
   node restarts in place (libzt runs one node per process): stop, wait until libzt's old node is gone, 1 s
   pause (the old service thread turns libzt's events off a moment after it ends; a start before that gets none),
   start from the other folder, join the network again. Never zts_net_leave: it ends the process in this build.
   Friends only rooms, joiners and the idle hub stay on the real identity. Friends don't see us while we host an
   Open room (no presence or key frames go out from the throwaway node) until part 4 (alias presence). */
static void room_path(char* p, int size) { snprintf(p, size, "%s\\room", g_cfg.storage); }

static int room_exists(void)
{
	char p[MAX_PATH];
	room_path(p, sizeof p);
	DWORD const a = GetFileAttributesA(p);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static void tree_delete(const char* dir)
{
	char pat[MAX_PATH];
	WIN32_FIND_DATAA fd;
	snprintf(pat, sizeof pat, "%s\\*", dir);
	HANDLE h = FindFirstFileA(pat, &fd);
	if (h != INVALID_HANDLE_VALUE) {
		do {
			if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
			char p[MAX_PATH];
			snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) tree_delete(p);
			else { SetFileAttributesA(p, FILE_ATTRIBUTE_NORMAL); DeleteFileA(p); }
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	RemoveDirectoryA(dir);
}

/* A host that took its room back and pressed Cancel is offered the rejoin again
   at the next start, as long as the match file is there (NetRejoin.cpp). Without the room's identity that offer leads to
   a room nobody finds, so the folder stays as long as the file. */
static int room_offered(void)
{
	return g_roomBack && GetFileAttributesA("BLMATCH.NET") != INVALID_FILE_ATTRIBUTES;
}

/* A new, empty room folder (ZeroTier makes a new identity in it on the node's next start). Never while the node
   runs from it. Made before the switch returns, so a test's peer that sees the room folder waits for its identity
   (tools/netpeer/ztbridge.c join-dir, scripts/yrbot.py invite_code). */
static void room_reset(void)
{
	char p[MAX_PATH];
	room_path(p, sizeof p);
	tree_delete(p);
	CreateDirectoryA(p, NULL);
}

/* ---- the second UDP port (run()'s thread only) ----
   libzt opens a second port next to the fixed one, a new random one on every start (some routers block a port after a
   while). A friend whose direct path led to it called the dead port for ~40 s after the host's game was started again
   on the same identity, longer than a join waits. So the port is kept in the identity's folder, and a start soon after
   uses it again. A port that stopped working isn't handed on: the file goes at every start, comes back once the node is
   online, and goes again after a minute offline with nothing heard (by then nobody has a path to the port to lose). */
#define PORT2_REUSE_MS (10 * 60000)   /* since the file was last written */
#define PORT2_DEAD_MS 60000
#define PORT2_SAVE_MS 30000
static int g_port2;                   /* 0 = libzt's own choice */
static char g_port2File[MAX_PATH];
static DWORD g_port2Heard, g_port2Saved;

/* Can libzt open this port? (UDP and TCP; exclusive, or a port another program has on one address would pass) */
static int port_free(int port)
{
	int ok = 1;
	for (int i = 0; i < 2 && ok; i++) {
		struct sockaddr_in a = { 0 };
		BOOL const on = TRUE;
		a.sin_family = AF_INET;
		a.sin_port = htons((u_short)port);
		SOCKET const s = socket(AF_INET, i ? SOCK_STREAM : SOCK_DGRAM, 0);
		if (s == INVALID_SOCKET) return 0;
		setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&on, sizeof on);
		ok = bind(s, (struct sockaddr*)&a, sizeof a) == 0;
		closesocket(s);
	}
	return ok;
}

/* Writes the second port to the identity's folder (port2_pick reads it at the next start). */
static void port2_save(void)
{
	FILE* fp = fopen(g_port2File, "w");
	if (fp) { fprintf(fp, "%d", g_port2); fclose(fp); }
	g_port2Saved = GetTickCount();
}

/* Before a start: the port this identity had a moment ago, else a new one. */
static void port2_pick(const char* dir)
{
	WIN32_FILE_ATTRIBUTE_DATA ad;
	int port = 0;
	snprintf(g_port2File, sizeof g_port2File, "%s\\second.port", dir);
	if (GetFileAttributesExA(g_port2File, GetFileExInfoStandard, &ad)) {
		FILETIME now;
		GetSystemTimeAsFileTime(&now);
		ULONGLONG const age = (((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime)
			- (((ULONGLONG)ad.ftLastWriteTime.dwHighDateTime << 32) | ad.ftLastWriteTime.dwLowDateTime);
		FILE* fp = age < PORT2_REUSE_MS * 10000ULL ? fopen(g_port2File, "r") : NULL;
		if (fp) { if (fscanf(fp, "%d", &port) != 1) port = 0; fclose(fp); }
		DeleteFileA(g_port2File);
	}
	int const kept = port >= 1024 && port <= 65535 && port_free(port);
	for (int i = 0; !kept && i < 100; i++) {
		uint32_t r = 0;
		BCryptGenRandom(NULL, (PUCHAR)&r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		port = 20000 + r % 25500;   /* libzt's own range */
		if (port_free(port)) break;
		port = 0;
	}
	g_port2 = port;
	if (kept) LOG("zt: same second port as before the restart");
}

/* While the node runs (a crash writes nothing on exit). heard = something came in. */
static void port2_tick(int heard)
{
	DWORD const now = GetTickCount();
	if (!g_port2) return;
	if (heard || !g_nodeOffline) g_port2Heard = now;
	if (now - g_port2Saved < PORT2_SAVE_MS) return;
	if (now - g_port2Heard < PORT2_DEAD_MS) port2_save();
	else { DeleteFileA(g_port2File); g_port2Saved = now; }
}

/* libzt-qol.patch: a ZeroTier root server left a lookup (where is this player?) unanswered for `ms`, and the next one
   is asked. Normal while the player we look for isn't online; logged a few times only. */
extern void (*zts_bl_root_quiet)(int ms);
extern int zts_bl_test_quiet_root;
static void root_quiet(int ms)
{
	static volatile LONG told;
	if (g_state != 2) return;   /* only while we call a host */
	if (InterlockedIncrement(&told) <= 6)
		LOG("zt: a ZeroTier root server didn't answer a lookup for %d ms, asking the next one", ms);
}

/* Start the node from `path` and wait until it is online. 0 = up. */
static int node_up(const char* path)
{
	char qr[4];
	zts_bl_root_quiet = &root_quiet;
	/* tests (the game and the bridge): the first root asked for a player never answers; 2 = and it is asked on and on,
	   as before libzt-qol.patch */
	if (GetEnvironmentVariableA("YRQOL_TEST_ZT_QUIETROOT", qr, sizeof qr) > 0 && (qr[0] == '1' || qr[0] == '2')) zts_bl_test_quiet_root = qr[0] - '0';
	zts_init_from_storage(path);
	zts_init_set_port(g_cfg.port ? g_cfg.port : 9994);
	zts_init_set_event_handler(&on_event);
#ifdef ZT_BRIDGE
	/* The stand-in has no second port, so tests can start it again on the same identity at any time.
	   ZTB_SECOND_PORT=keep: as the game; =random: libzt's own, new on every start (as the game did before).
	   scripts/test-host-restart.py uses both. */
	char sp[8] = { 0 };
	GetEnvironmentVariableA("ZTB_SECOND_PORT", sp, sizeof sp);
	g_port2 = 0;
	if (strcmp(sp, "keep") == 0) port2_pick(path);
	else if (strcmp(sp, "random") != 0) zts_init_allow_secondary_port(0);
	zts_init_allow_port_mapping(0);   /* the third port, for UPnP: tests don't ask the router for one */
	/* ZTB_RELAY=<port>: no UDP, everything through a TCP relay on this PC (scripts/test-room-swap.py --relay) */
	if (GetEnvironmentVariableA("ZTB_RELAY", sp, sizeof sp) > 0) {
		zts_init_set_tcp_relay("127.0.0.1", (unsigned short)atoi(sp));
		zts_init_force_tcp_relay(1);
	}
#else
	port2_pick(path);
	/* YRQOL_TEST_ZT_NOUDP=1 (tests): as on a network that blocks UDP. Only a TCP relay is left, and none answers. */
	char nu[4];
	if (GetEnvironmentVariableA("YRQOL_TEST_ZT_NOUDP", nu, sizeof nu) > 0 && nu[0] == '1') {
		zts_init_set_tcp_relay("127.0.0.1", 9);
		zts_init_force_tcp_relay(1);
	}
#endif
	if (g_port2) zts_init_set_secondary_port((unsigned short)g_port2);
	if (zts_node_start() != ZTS_ERR_OK) return -1;
	while (!zts_node_is_online()) zts_util_delay(50);
	if (g_port2) { g_port2Heard = GetTickCount(); port2_save(); }
	return 0;
}

/* Join the ad-hoc network and open our socket. 0 = up. */
static int net_up(void)
{
	char tv_[4];
	if (GetEnvironmentVariableA("YRQOL_TEST_ZT_NETFAIL", tv_, sizeof tv_) > 0 && tv_[0] == '1') {   /* tests */
		LOG("zt: could not join the network (test switch)");
		return -1;
	}
	if (zts_net_join(g_net) != ZTS_ERR_OK) { LOG("zt: could not join the network"); return -1; }
	while (!zts_net_transport_is_ready(g_net) || !zts_addr_is_assigned(g_net, ZTS_AF_INET6)) zts_util_delay(50);
	int fd = zts_bsd_socket(ZTS_AF_INET6, ZTS_SOCK_DGRAM, 0);
	struct zts_sockaddr_in6 a;
	memset(&a, 0, sizeof a);
	a.sin6_family = ZTS_AF_INET6;
	a.sin6_port = (uint16_t)(((APP_PORT & 0xff) << 8) | (APP_PORT >> 8));
	a.sin6_addr = zts_in6addr_any;
	if (fd < 0 || zts_bsd_bind(fd, (struct zts_sockaddr*)&a, sizeof a) < 0) {
		LOG("zt: socket failed");
		if (fd >= 0) zts_bsd_close(fd);
		return -1;
	}
	struct zts_timeval tv = { 0, 250000 };
	zts_bsd_setsockopt(fd, ZTS_SOL_SOCKET, ZTS_SO_RCVTIMEO, &tv, sizeof tv);
	g_fd = fd;
	return 0;
}

/* run()'s thread, when the node or the network didn't come up: online play is off until the game restarts. Stops the
   node, reports "off" (zt_state 0, never "starting" for good) and makes
   zt_start refuse, so YRQoL_Net_Warm / SetMode report the failure instead of a session that never connects. */
static void start_failed(void)
{
	int const fd = g_fd;
	g_fd = -1;
	InterlockedExchange(&g_online, 0);
	if (fd >= 0) zts_bsd_close(fd);
	zts_node_stop();
	InterlockedExchange(&g_failed, 1);
	InterlockedExchange(&g_state, 0);
	LOG("zt: online play is off until the game restarts");
}

static int g_swapPause = 1000;   /* ms between the old node's end and the new one's start */
#ifdef ZT_BRIDGE
void zt_test_swap_pause(int ms) { g_swapPause = ms; }
#endif

/* run()'s thread: bring the node to the identity zt_session asked for. 0 = up (or asked to switch again), -1 = the
   node didn't come back (online play is off until the game restarts, as when the first start fails). */
static int node_swap(void)
{
	int const room = g_roomWant ? 1 : 0;
	int const fresh = InterlockedExchange(&g_roomFresh, 0) != 0;
	DWORD const t0 = GetTickCount();
	char path[MAX_PATH], roomDir[MAX_PATH];
	InterlockedExchange(&g_state, 1);
	EnterCriticalSection(&g_mlock);
	memset(g_paths, 0, sizeof g_paths);   /* the old node's paths */
	memset(g_peers, 0, sizeof g_peers);
	LeaveCriticalSection(&g_mlock);
	room_path(roomDir, sizeof roomDir);
	int const fd = g_fd;
	g_fd = -1;
	InterlockedExchange(&g_online, 0);
	if (fd >= 0) zts_bsd_close(fd);
	zts_node_stop();
	snprintf(path, sizeof path, "%s", room ? roomDir : g_cfg.storage);
	/* Zts_node_stop only asks. libzt's stop signal can't wake the node's thread
	   (Phy::whack's socket is in no select set), so it runs on until a packet comes in or its next timer, up to 5 s.
	   A node started before that runs inside the old one: two threads, and a network interface that is gone for good
	   (every send fails with 110, nothing comes in, though the network reads as joined). So wait for the old one to end. */
	DWORD const stopAt = GetTickCount();
	while (!ztid_node_gone() && GetTickCount() - stopAt < 30000) Sleep(20);
	if (!ztid_node_gone()) { LOG("zt: the old node did not stop"); start_failed(); return -1; }
	if (GetTickCount() - stopAt >= 1000) LOG("zt: the old node took %lu ms to stop", GetTickCount() - stopAt);
	Sleep(g_swapPause);
	if (fresh || (!room && !room_offered())) tree_delete(roomDir);   /* the old room identity is never used again */
	if (room) CreateDirectoryA(roomDir, NULL);
	InterlockedExchange(&g_onRoom, room);
	if (node_up(path) != 0) { LOG("zt: could not start again"); start_failed(); return -1; }
	uint64_t const id = zts_node_get_id();
	EnterCriticalSection(&g_mlock);
	int const stale = (g_roomWant ? 1 : 0) != room || g_roomFresh;   /* the player switched again meanwhile */
	if (!stale) {
		g_self = id;
		g_selfVaddr = vaddr_of(id);
		apply_session();
	}
	LeaveCriticalSection(&g_mlock);
	if (stale) return 0;
	room_identity(room, roomDir, id);   /* part 5: joiners' friend requests to the room node are signed with its key */
	if (net_up() != 0) { start_failed(); return -1; }
	InterlockedExchange(&g_state, g_cfg.host ? 3 : 2);
	InterlockedExchange(&g_online, 1);
	LOG("zt: %s after %lu ms%s", room ? "on the network under this room's own ID" : "back on our own ID",
		GetTickCount() - t0, g_cfg.host ? ", waiting for joiners" : "");
	return 0;
}

/* Does the node run the identity the session asked for? */
static int settled(void) { return (g_roomWant ? 1 : 0) == g_onRoom && !g_roomFresh; }

/* run()'s thread: the player hosted an Open room and left it again before node_swap began. The node is right, only
   zt_session had cleared its ID (it stayed "starting" for good). */
static void node_keep(void)
{
	char p[MAX_PATH];
	EnterCriticalSection(&g_mlock);
	if (settled() && !g_self) {
		g_self = zts_node_get_id();
		g_selfVaddr = vaddr_of(g_self);
		apply_session();
		InterlockedExchange(&g_state, g_cfg.host ? 3 : 2);
		InterlockedExchange(&g_online, 1);
		room_path(p, sizeof p);
		if (!g_onRoom) RemoveDirectoryA(p);   /* the new room's folder, still empty (one with an identity stays) */
		LOG("zt: no switch needed after all");
	}
	LeaveCriticalSection(&g_mlock);
}

static DWORD WINAPI run(LPVOID unused)
{
	(void)unused;
	DWORD t0 = GetTickCount();
	BCryptOpenAlgorithmProvider(&g_hmacAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
	sha256("Battle Lab presence v1", 22, g_pkey);
	g_net = zts_net_compute_adhoc_id(0, 0xffff);
	CreateDirectoryA(g_cfg.storage, NULL);
	{   /* a room folder left by a crash: kept a day for the host's rejoin (YRQoL_Net_RejoinRoom), then deleted */
		char p[MAX_PATH];
		WIN32_FILE_ATTRIBUTE_DATA ad;
		room_path(p, sizeof p);
		if (GetFileAttributesExA(p, GetFileExInfoStandard, &ad)) {
			FILETIME now;
			GetSystemTimeAsFileTime(&now);
			ULONGLONG const age = (((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime)
				- (((ULONGLONG)ad.ftLastWriteTime.dwHighDateTime << 32) | ad.ftLastWriteTime.dwLowDateTime);
			if (age > 24ULL * 3600 * 10000000) tree_delete(p);
		}
		SecureZeroMemory(p, sizeof p);   /* this function never returns, and a crash dump holds its stack */
	}
	if (node_up(g_cfg.storage) != 0) { LOG("zt: could not start"); start_failed(); return 1; }
	g_real = zts_node_get_id();
	int idr = ztid_load(g_cfg.storage, g_real);   /* always the real identity: friends' keys are made with it */
	if (idr == 0) g_mypubLen = ztid_public(g_mypub, sizeof g_mypub);
	if (!g_mypubLen) LOG("zt: our identity could not be read (%d): friends' status is off", idr);
	ftok_load();   /* our Friend Code's private part */
	fpubs_load();

	EnterCriticalSection(&g_mlock);
	int const swapFirst = g_roomWant != 0;   /* the player hosted an Open room before the node was up */
	if (!swapFirst) {
		g_self = g_real;
		g_selfVaddr = vaddr_of(g_self);
		apply_session();
	}
	LeaveCriticalSection(&g_mlock);
	char vb[20];
	LOG("zt: online after %lu ms, we are %s (%s)", GetTickCount() - t0, vstr(vaddr_of(g_real), vb),
		g_cfg.host ? "host" : g_cfg.code[0] ? "joiner" : "idle");

	if (net_up() != 0) { start_failed(); return 1; }   /* (left "starting" for good before) */
	if (!swapFirst) {
		InterlockedExchange(&g_state, g_cfg.host ? 3 : 2);
		g_online = 1;
		LOG("zt: on the network after %lu ms%s", GetTickCount() - t0,
			g_cfg.host ? ", waiting for joiners" : g_cfg.code[0] ? ", calling the host" : " (no session yet)");
	}

	for (;;) {
		if (g_scrubbed) { Sleep(100); continue; }
		if (!settled() || (!g_self && g_fd < 0)) {
			if (node_swap() != 0) return 1;
			continue;
		}
		if (!g_self) node_keep();
		uint8_t f[F_MAX];
		struct zts_sockaddr_in6 from;
		zts_socklen_t fl = sizeof from;
		int n = zts_bsd_recvfrom(g_fd, f, sizeof f, 0, (struct zts_sockaddr*)&from, &fl);
		if (n > 0) on_frame(f, n, &from);
		port2_tick(n > 0);
		timers();
	}
}

/* ---- sessions: host, join a code, or idle; switched at runtime ----
   Every session lives on the same ad-hoc network: a session is only its key (from the code) and its anchor (the
   host's node), so switching needs no rejoin. */
/* g_online (above run()): the network socket is up. */
static uint32_t g_secret = 0xFFFFFFFFu;   /* host: the 20-bit secret in use (0xFFFFFFFF = not loaded yet) */

static void secret_path(char* path, int size) { snprintf(path, size, "%s\\battlelab.secret", g_cfg.storage); }

/* Host: the secret from the config, else the stored one, else a new one (stored). fresh = always a new one. */
static uint32_t load_secret(int fresh)
{
	uint32_t secret = 0;
	char path[MAX_PATH], buf[16] = { 0 };
	secret_path(path, sizeof path);
	if (!fresh && secret_bits(g_cfg.secret, &secret) == 0) return secret;
	if (!fresh) {
		FILE* fp = fopen(path, "r");
		if (fp) { fgets(buf, sizeof buf, fp); fclose(fp); buf[strcspn(buf, "\r\n")] = 0; }
		if (secret_bits(buf, &secret) == 0) return secret;
	}
	BCryptGenRandom(NULL, (PUCHAR)&secret, sizeof secret, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
	secret &= 0xFFFFF;
	for (int i = 0; i < 4; i++) buf[i] = B32[(secret >> (15 - 5 * i)) & 31];
	buf[4] = 0;
	FILE* fp = fopen(path, "w");
	if (fp) { fputs(buf, fp); fclose(fp); }
	SecureZeroMemory(buf, sizeof buf);
	return secret;
}

/* Key and anchor for the session in g_cfg (needs g_self). Idle = a zero key and no anchor: nothing verifies. */
static void apply_session(void)
{
	char code[ZT_CODE_LEN + 1] = { 0 };
	skey_clear();   /* session keys are made with the code and our identity: new ones for this session */
	if (g_cfg.host) {
		if (g_secret == 0xFFFFFFFFu) g_secret = load_secret(0);
		make_code(g_self, g_secret, code);
		g_anchor = g_self;
	} else if (g_cfg.code[0]) {
		memcpy(code, g_cfg.code, sizeof code);
		g_anchor = code_bits(code) >> 20;
	} else {
		g_anchor = 0;
		InterlockedExchange(&g_keyed, 0);
		memset(g_key, 0, sizeof g_key);
		return;
	}
	char seed[64];
	int sl = snprintf(seed, sizeof seed, "Battle Lab invite v1:%s", code);
	sha256(seed, (ULONG)sl, g_key);
	InterlockedExchange(&g_keyed, 1);
	SecureZeroMemory(seed, sizeof seed);
	SecureZeroMemory(code, sizeof code);
}

int zt_session(int host, const char* code, int newSecret)
{
	char canon[ZT_CODE_LEN + 1] = { 0 };
	if (!host && code && code[0] && zt_parse_code(code, canon) != 0) return -1;
	if (!g_state) return -2;
	if (host && g_cfg.host && newSecret == 1) g_byeFlags = B_NEWCODE;   /* our room's New code: say so in the goodbye */
	zt_set_active(0);   /* goodbye to the old session's members */
	/* The identity this session runs on. Host Game (newSecret 2) of an Open room:
	   a new throwaway one; the room's New code (1): the one it has; a host taking its room back after a crash (0,
	   YRQoL_Net_RejoinRoom): the room folder's, if the crashed room was Open (the folder is kept for that); idle,
	   joining, Friends only: our own. */
	int const wantRoom = !host || !g_cfg.roomId ? 0 : newSecret == 2 ? !g_friendsOnly : newSecret == 1 ? (g_roomWant ? 1 : 0)
		: room_exists();
	int const freshRoom = host && newSecret == 2 && wantRoom;
	if (host) InterlockedExchange(&g_roomBack, wantRoom && !newSecret);
	int const swap = wantRoom != (g_roomWant ? 1 : 0) || freshRoom || wantRoom != g_onRoom;
	if (swap && !g_onRoom && g_online) presence_send(1);   /* friends see us go offline now, not after the TTL */
	EnterCriticalSection(&g_mlock);
	/* Hosting on our own ID (Friends only): a room folder left by a crash is stale now (a rejoin would have taken it
	   up above), and a peer must not read the host's code from it. */
	if (host && !wantRoom && !g_onRoom && room_exists()) { char p[MAX_PATH]; room_path(p, sizeof p); tree_delete(p); }
	if (swap) {
		if (freshRoom && !g_onRoom) room_reset();   /* the node doesn't run from it: a new, empty folder now */
		else if (freshRoom) InterlockedExchange(&g_roomFresh, 1);   /* node_swap empties it once the node is down */
		InterlockedExchange(&g_roomWant, wantRoom);
		g_self = 0;   /* no code, key or anchor until run() has the node on the right identity (node_swap) */
		g_selfVaddr = 0;
		if (g_online) InterlockedExchange(&g_state, 1);
		InterlockedExchange(&g_online, 0);
	}
	g_cfg.host = host;
	memcpy(g_cfg.code, host ? "" : canon, sizeof g_cfg.code);
	/* newSecret 2 (every Host Game makes a new code) keeps a secret the config pins
	   (YRQOL_ZT_SECRET: tests that join with a known code); 1 (the room's New code) always replaces it. */
	int const fresh = host && newSecret && !(newSecret == 2 && g_cfg.secret[0]);
	if (fresh) { g_cfg.secret[0] = 0; g_secret = load_secret(1); }
	memset(g_refused, 0, sizeof g_refused);
	InterlockedExchange(&g_inMatch, 0);   /* a new session starts from the screens, never in a match */
	door_reset(!host || fresh);
	if (!host || fresh) guess_new_code();
	g_nrejoin = 0;
	InterlockedExchange(&g_rejoinTry, 0);
	InterlockedExchange(&g_doorWaitAt, 0);
	g_nmembers = 0;   /* nobody of the old session is in the new one */
	skey_clear();   /* (apply_session does it too, but during a switch of identity it runs later) */
	g_keylessSince = g_oldHelloAt = 0; g_oldRefusalLen = 0;   /* "old-format frames": a new host is given its few seconds again */
	if (g_self) apply_session();   /* else run() does it once the node is up (node_swap after a switch of identity) */
	if (g_online) InterlockedExchange(&g_state, host ? 3 : 2);   /* (not during a switch: g_online is 0 then) */
	g_anchorSeen = GetTickCount();
	LeaveCriticalSection(&g_mlock);
	SecureZeroMemory(canon, sizeof canon);
	LOG("zt: session now %s%s (code not logged)%s", host ? "host" : canon[0] || (code && code[0]) ? "join" : "idle",
		fresh ? ", new code" : "", !swap ? "" : freshRoom ? ", switching to a new ID for this room" : wantRoom ? ", switching to this room's ID"
		: ", switching back to our own ID");
	zt_set_active(1);
	return 0;
}

int zt_friends_only(void) { return g_friendsOnly != 0; }

void zt_set_friends_only(int on)
{
	if (InterlockedExchange(&g_friendsOnly, on ? 1 : 0) != (on ? 1 : 0))
		LOG("zt: room is now %s", on ? "friends only" : "open");
}

int zt_my_code(char* out)
{
	out[0] = 0;
	if (!g_self) return -1;
	EnterCriticalSection(&g_mlock);
	if (g_secret == 0xFFFFFFFFu) g_secret = load_secret(0);
	make_code(g_self, g_secret, out);
	LeaveCriticalSection(&g_mlock);
	return 0;
}

/* The code our real identity would have (its node part is the Friend Code), also while an Open room runs on a
   throwaway one. */
int zt_real_code(char* out)
{
	out[0] = 0;
	if (!g_real) return -1;
	EnterCriticalSection(&g_mlock);
	if (g_secret == 0xFFFFFFFFu) g_secret = load_secret(0);
	make_code(g_real, g_secret, out);
	LeaveCriticalSection(&g_mlock);
	return 0;
}

int zt_session_kind(void) { return g_cfg.host ? 1 : g_cfg.code[0] ? 2 : 0; }

int zt_session_code(char* out)
{
	out[0] = 0;
	int const kind = zt_session_kind();
	if (kind == 1) return zt_my_code(out) == 0 && out[0] ? 1 : -1;
	if (kind != 2) return -1;
	EnterCriticalSection(&g_mlock);
	memcpy(out, g_cfg.code, ZT_CODE_LEN + 1);
	LeaveCriticalSection(&g_mlock);
	return out[0] ? 2 : -1;
}

void zt_rejoin_allow(const uint32_t* vaddrs, int n)
{
	EnterCriticalSection(&g_mlock);
	g_nrejoin = 0;
	for (int i = 0; i < n && g_nrejoin < 8; i++)
		if (vaddrs[i] && vaddrs[i] != g_selfVaddr) g_rejoinVaddr[g_nrejoin++] = vaddrs[i];
	int const k = g_nrejoin;
	InterlockedExchange(&g_rejoinTry, 1);
	LeaveCriticalSection(&g_mlock);
	LOG("zt: taking our room back after a restart: %d player(s) of the match may come back in", k);
}

/* A new secret while no session runs (the hub's New code): the next room we host uses it. */
int zt_new_secret(void)
{
	EnterCriticalSection(&g_mlock);
	int r = -1;
	if (!g_cfg.host && !g_cfg.code[0]) { g_cfg.secret[0] = 0; g_secret = load_secret(1); r = 0; }
	LeaveCriticalSection(&g_mlock);
	if (r == 0) LOG("zt: new code (idle; code not logged)");
	return r;
}

int zt_start(const zt_config* cfg)
{
	if (g_state) return 0;
	if (g_failed) return -1;   /* the first start failed: not again in this game (start_failed) */
	g_cfg = *cfg;
	if (!g_cfg.host && cfg->code[0] && zt_parse_code(cfg->code, g_cfg.code) != 0) { LOG("zt: the join code is not valid"); return -1; }
	/* A game that starts as host (YRQOL_ZT_HOST / ZtHost) runs on its own ID, so
	   a room folder kept from an earlier Open room is stale here, and a peer must not read the host's code from it
	   (a crash rejoin takes its room back through zt_session, never through this). */
	if (g_cfg.host && room_exists()) { char p[MAX_PATH]; room_path(p, sizeof p); tree_delete(p); }
	InitializeCriticalSection(&g_mlock);
	InterlockedExchange(&g_state, 1);   /* safe from DllMain: the thread does the rest once the loader lock is free */
	HANDLE t = CreateThread(NULL, 0, run, NULL, 0, NULL);
	if (!t) { InterlockedExchange(&g_state, 0); return -1; }
	CloseHandle(t);
	return 0;
}

/* The game sent a match packet. While matches run, a silent member or host
   stays in the session (the game's reconnect dialog decides when someone is dropped). */
void zt_match_activity(void)
{
	g_matchSeen = GetTickCount() | 1;
	InterlockedCompareExchange(&g_inMatch, 1, 0);
	InterlockedExchange(&g_rejoinTry, 0);   /* back in the match: the next goodbye is a real one */
}

/* The game sent a lobby packet, so it is out of any match (none go out during one). */
void zt_lobby_activity(void)
{
	if (InterlockedExchange(&g_inMatch, 0)) LOG("zt: our game is back in the lobby");
}

/* The game is closing (it ends right after). The 4 s timer could still send our status before the process was gone, and
   friends then saw us online for another PRESENCE_TTL_MS. */
void zt_presence_bye(void)
{
	InterlockedExchange(&g_saidBye, 1);
	if (g_online) presence_send(1);
}

/* 1 = ZeroTier reports our own node offline (our side lost the internet), 0 = online or not started. */
int zt_offline(void) { return g_online && g_nodeOffline ? 1 : 0; }
/* Milliseconds since any member was last heard from (0x7FFFFFFF with none). */
DWORD zt_heard_ms(void)
{
	DWORD now = GetTickCount(), best = 0x7FFFFFFF;
	EnterCriticalSection(&g_mlock);
	for (int i = 0; i < g_nmembers; i++) if (now - g_members[i].lastSeen < best) best = now - g_members[i].lastSeen;
	LeaveCriticalSection(&g_mlock);
	return best;
}

/* A path for the crash scrub: every character becomes '<', which no Windows path may hold. Never empty one: the network
   thread still runs, and room_path on an empty storage folder is "\room" on the root of the drive, which tree_delete
   deletes. This way every open, create and delete fails, also with a path that is only half overwritten. */
void zt_scrub_path(char* path, int size)
{
	for (volatile char* p = path; size > 1; p++, size--) if (*p) *p = '<';
}

/* ---- crash scrub: node IDs ----
   A room's node ID and one member's (ID, virtual address) pair are enough to work its code out offline (20 bits are
   missing), and a friend's ID is their Friend Code. They sit in our tables, in ZeroTier's heap and on the threads'
   stacks, as numbers in either byte order and as text. So every ID we know is replaced, wherever it is in writable
   memory, by a random one: the same one everywhere, so ZeroTier's own structures still fit together when its threads
   run on behind the crash window, and a dump still tells two players apart. The public identities go too: a node ID
   is a hash of one. The other threads stand still meanwhile (Phobos's crash handler); no heap, no locks. */
#define SW_IDS 2048
#define SW_PUBS 136
#define SW_PATS (SW_IDS * 8 + SW_PUBS * 2)
#define SW_BUCKETS 8192
typedef struct { uint8_t was[20], now[20]; uint16_t next; uint8_t len; } swpat_t;
typedef struct {
	uint64_t ids[SW_IDS], rnd[SW_IDS];
	uint8_t pub[SW_PUBS][64], pubnow[SW_PUBS][64];
	int nids, npubs, npats;
	int firstPub;   /* from here on two patterns per public key: its first 16 bytes, its first 16 hex digits */
	uint16_t head[SW_BUCKETS];   /* pattern number + 1, by the pattern's first four bytes */
	swpat_t pat[SW_PATS + 1];
} sweep_t;
static sweep_t* g_sweep;

static void sw_id(uint64_t node)
{
	sweep_t* const w = g_sweep;
	if (node < 0x1000000 || node >> 40 || w->nids >= SW_IDS) return;   /* (no real ID is that small: never replace zeros) */
	for (int i = 0; i < w->nids; i++) if (w->ids[i] == node) return;
	uint64_t r = 0;
	BCryptGenRandom(NULL, (PUCHAR)&r, 5, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
	if (r >> 32 == 0xFF) r ^= 0x8000000000ULL;   /* ZeroTier keeps those for itself */
	w->ids[w->nids] = node;
	w->rnd[w->nids++] = r | 0x1000000;
}

/* A public identity, "address:0:<128 hex digits>". */
static void sw_pub(const char* text)
{
	sweep_t* const w = g_sweep;
	const char* p = text[0] ? strchr(text, ':') : NULL;
	p = p ? strchr(p + 1, ':') : NULL;
	if (!p) return;
	sw_id(_strtoui64(text, NULL, 16));
	if (w->npubs >= SW_PUBS) return;
	uint8_t k[64];
	for (int i = 0; i < 128; i++) {
		int const c = p[1 + i], v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (v < 0) return;
		k[i / 2] = (uint8_t)(i & 1 ? k[i / 2] | v : v << 4);
	}
	for (int i = 0; i < w->npubs; i++) if (!memcmp(w->pub[i], k, 64)) return;
	memcpy(w->pub[w->npubs], k, 64);
	BCryptGenRandom(NULL, w->pubnow[w->npubs++], 64, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

static unsigned sw_hash(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return (v * 0x9E3779B1u) >> 19; }

static void sw_pat(const void* was, const void* now, int len)
{
	sweep_t* const w = g_sweep;
	swpat_t* const t = &w->pat[++w->npats];
	memcpy(t->was, was, len);
	memcpy(t->now, now, len);
	t->len = (uint8_t)len;
	unsigned const h = sw_hash(t->was);
	t->next = w->head[h];
	w->head[h] = (uint16_t)w->npats;
}

/* One way to write an ID: 0 / 1 the number (either byte order), 2 / 3 hex, 4 the Friend Code, 5 the same with its
   dash, 6 / 7 those two in UTF-16. Returns the length. */
static int sw_form(int form, uint64_t id, uint8_t* out)
{
	char t[16];
	int n;
	if (form < 2) {
		for (int i = 0; i < 5; i++) out[form ? 4 - i : i] = (uint8_t)(id >> (8 * i));
		return 5;
	}
	if (form < 4) {   /* (no snprintf: it would leave a copy on the stack) */
		for (int i = 0; i < 10; i++) out[i] = (uint8_t)(form == 2 ? "0123456789abcdef" : "0123456789ABCDEF")[(id >> (36 - 4 * i)) & 15];
		return 10;
	}
	for (int i = n = 0; i < 8; i++) {
		if (i == 4 && (form & 1)) t[n++] = '-';
		t[n++] = B32[(id >> (35 - 5 * i)) & 31];
	}
	for (int i = 0; i < n; i++) {
		if (form < 6) out[i] = t[i];
		else { out[2 * i] = t[i]; out[2 * i + 1] = 0; }
	}
	return form < 6 ? n : 2 * n;
}

static int sw_region(uint8_t* p, size_t n)
{
	static const char hx[] = "0123456789abcdef";
	sweep_t* const w = g_sweep;
	int hits = 0;
	__try {
		for (size_t i = 0; i + 5 <= n; i++) {
			for (int k = w->head[sw_hash(p + i)]; k; k = w->pat[k].next) {
				swpat_t const* const t = &w->pat[k];
				if (i + t->len > n || memcmp(p + i, t->was, t->len)) continue;
				memcpy(p + i, t->now, t->len);
				if (k >= w->firstPub) {   /* ... and the rest of the key, as far as it is there: never what merely follows */
					const uint8_t* const old = w->pub[(k - w->firstPub) / 2];
					const uint8_t* const now = w->pubnow[(k - w->firstPub) / 2];
					int const text = (k - w->firstPub) & 1, all = text ? 128 : 64;
					for (int c = 16; c < all && i + c < n; c++) {
						int const sh = c & 1 ? 0 : 4;
						if (p[i + c] != (text ? hx[(old[c / 2] >> sh) & 15] : old[c])) break;
						p[i + c] = text ? hx[(now[c / 2] >> sh) & 15] : now[c];
					}
				}
				hits++;
				break;
			}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {   /* (the rest of this region stays as it is) */
	}
	return hits;
}

static void sw_collect(void)
{
	sw_id(g_self); sw_id(g_real); sw_id(g_anchor); sw_id(g_deniedHost);
	sw_pub(g_mypub); sw_pub(g_roompub);
	for (int i = 0; i < MAX_MEMBERS; i++) sw_id(g_members[i].node);
	for (int i = 0; i < MAX_FRIENDS; i++) {
		sw_id(g_friends[i]); sw_id(g_pres[i].node); sw_id(g_pres[i].alias);
		sw_pub(g_fpubs[i].pub);
	}
	for (int i = 0; i < (int)(sizeof g_fkeys / sizeof g_fkeys[0]); i++) { sw_id(g_fkeys[i].node); sw_pub(g_fkeys[i].pub); }
	for (int i = 0; i < RKEYS; i++) { sw_id(g_rkeys[i].node); sw_pub(g_rkeys[i].pub); }
	for (int i = 0; i < SKEYS; i++) sw_id(g_skeys[i].node);
	for (int i = 0; i < DOOR_MAX; i++) sw_id(g_door[i].node);
	for (int i = 0; i < 32; i++) { sw_id(g_wasIn[i]); sw_id(g_paths[i].node); }
	for (int i = 0; i < ACCEPTED_MAX; i++) { sw_id(g_accAsked[i]); sw_id(g_accReal[i]); }
	for (int i = 0; i < 8; i++) { sw_id(g_refused[i].node); sw_id(g_byeQuiet[i].node); sw_id(g_oldReply[i].node); }
	for (int i = 0; i < PEERS; i++) sw_id(g_peers[i]);
}

/* extra: more IDs our game knows (ten hex digits each, one after another; "" = none). Returns the places replaced. */
static int sweep_ids(const char* extra)
{
	static const char hx[] = "0123456789abcdef";
	int hits = 0;
	g_sweep = (sweep_t*)VirtualAlloc(NULL, sizeof *g_sweep, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!g_sweep) return 0;
	sweep_t* const w = g_sweep;
	sw_collect();
	for (; extra && strlen(extra) >= 10; extra += 10) {
		char one[11];
		memcpy(one, extra, 10);
		one[10] = 0;
		sw_id(_strtoui64(one, NULL, 16));
	}
	for (int i = 0; i < w->nids; i++) for (int f = 0; f < 8; f++) {
		uint8_t a[20], b[20];
		int const n = sw_form(f, w->ids[i], a);
		sw_form(f, w->rnd[i], b);
		sw_pat(a, b, n);
	}
	w->firstPub = w->npats + 1;
	for (int i = 0; i < w->npubs; i++) {
		uint8_t a[16], b[16];
		for (int c = 0; c < 16; c++) {
			a[c] = hx[(w->pub[i][c / 2] >> (c & 1 ? 0 : 4)) & 15];
			b[c] = hx[(w->pubnow[i][c / 2] >> (c & 1 ? 0 : 4)) & 15];
		}
		sw_pat(w->pub[i], w->pubnow[i], 16);
		sw_pat(a, b, 16);
	}
	MEMORY_BASIC_INFORMATION mi;
	for (uint8_t* at = 0; w->npats && VirtualQuery(at, &mi, sizeof mi) == sizeof mi; ) {
		uint8_t* const next = (uint8_t*)mi.BaseAddress + mi.RegionSize;
		DWORD const writable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		/* not mapped files (a write would change the file), not video memory (reading it takes forever), not our list */
		if (mi.State == MEM_COMMIT && mi.Type != MEM_MAPPED && (mi.Protect & writable)
			&& !(mi.Protect & (PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE)) && mi.AllocationBase != (void*)w)
			hits += sw_region((uint8_t*)mi.BaseAddress, mi.RegionSize);
		if (next <= at) break;
		at = next;
	}
	SecureZeroMemory(w, sizeof *w);
	g_sweep = NULL;
	VirtualFree(w, 0, MEM_RELEASE);
	return hits;
}

/* The game is crashing and a dump of its global memory is about to be written (Phobos's
   crash handler). Wipe everything that gives away an invite code: the secret, the session and presence keys, the
   code we joined with, our status blob (holds our code while hosting) and friends' blobs (their codes); and the
   throwaway room identity with its folder (g_cfg.storage is yrqolnet.c's string, wiped there); then every node ID
   (sweep_ids). Nothing works online afterwards; the process ends once the crash window is closed. extra: sweep_ids.
   Returns the IDs' places replaced. */
int zt_scrub(const char* extra)
{
	int const again = InterlockedExchange(&g_scrubbed, 1);   /* our thread stops talking (run, on_event) */
	int const hits = again ? 0 : sweep_ids(extra);   /* first: it needs the tables wiped below */
	zt_scrub_path(g_port2File, sizeof g_port2File);
	g_roompubLen = 0;
	SecureZeroMemory(g_roompub, sizeof g_roompub);
	InterlockedExchange(&g_keyed, 0);
	SecureZeroMemory(g_key, sizeof g_key);
	SecureZeroMemory(g_pkey, sizeof g_pkey);
	SecureZeroMemory(g_fkeys, sizeof g_fkeys);
	SecureZeroMemory(g_rkeys, sizeof g_rkeys);
	SecureZeroMemory(g_skeys, sizeof g_skeys);
	SecureZeroMemory(g_ftoken, sizeof g_ftoken);
	SecureZeroMemory(g_rtok, sizeof g_rtok);
	g_secret = 0;
	SecureZeroMemory(g_cfg.secret, sizeof g_cfg.secret);
	SecureZeroMemory(g_cfg.code, sizeof g_cfg.code);
	SecureZeroMemory(g_pblob, sizeof g_pblob);
	for (int i = 0; i < MAX_FRIENDS; i++) SecureZeroMemory(g_pres[i].blob, sizeof g_pres[i].blob);
	ztid_scrub();   /* overwrites the private keys in place: nothing here may free memory or take a lock */
	return hits;
}

int zt_scrub_copies(void) { return ztid_scrub_copies(); }   /* a full-memory dump: also ZeroTier's own copies */
