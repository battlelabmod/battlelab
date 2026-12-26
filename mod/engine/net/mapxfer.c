/*
 * Battle Lab: a custom map, or a custom game mode pack, travels from a room's host to a joiner that lacks it (custom
 * maps step 3, custom modes G2 step 2; notes in docs/MULTIPLAYER-ONLINE.md "Custom map download in the room" and
 * "Custom game mode download in the room").
 *
 * The game's own map download (at Start, from whatever the host sends) stays blocked for good (Phobos NetMapBlock.cpp).
 * This one runs before Start, only when the player asks for it, and the game only ever sees a file that passed every
 * check below. It rides on the room's own path (LAN: datagrams between the games' lobby sockets; online: ZeroTier
 * frames between room members), so it needs no port, no firewall rule and no address of its own. yrqolnet.c takes our
 * datagrams out of the game's traffic (mx_is_ours) before the game sees them.
 *
 * Datagram: "YQMP", type, version, body length (u16), body, FNV-1a 32 of everything before. Little-endian. The type's
 * low half is what the datagram is, its high half what it carries: 0x0_ a map, 0x1_ a mode pack (K_MAP, K_MODE). The
 * A terrain pack is 0x2_ (packxfer.c, with datagrams of its own). The version stays 1: a network layer from before mode packs reads a 0x1_ datagram as ours (never the game's) and its
 * mx_packet drops a type it doesn't know, so an older joiner or host simply never answers.
 *   REQ    joiner -> host   map:  id, length, file name (64), digest (34): "send me the map your options name".
 *                           mode: id, SHA-256 (32): "send me the pack your room text names" (CustomModes.cpp BLM1).
 *                           Repeated every MX_ASK_MS until OFFER or REFUSE, for MX_ASK_GIVE_UP_MS.
 *   OFFER  host -> joiner   id, size, chunk size, SHA-256 of the file. Repeated until the joiner's first ACK.
 *   DATA   host -> joiner   id, chunk index, the chunk (MX_CHUNK bytes, the last one shorter).
 *   ACK    joiner -> host   id, lowest chunk still missing, state (0 receiving, 1 all there, 2 stop).
 *   REFUSE host -> joiner   id, reason (MXR_*).
 *   CANCEL joiner -> host   id.
 *   LACKS  joiner -> host   nothing: "I don't have the terrain your map needs" (the host's chat names the player).
 * A map and a mode pack each have their own host transfers, cached file, events and joiner fetch: one never ends or
 * overwrites the other.
 *
 * What a datagram can make us do:
 *   - The host serves only the map its own game advertises in its room options right now (the text its game sent,
 *     mx_options_sent), read from its own game folder under that name, and only when the REQ names that same file,
 *     length and digest. Nothing from the wire is used as a path: the REQ only has to match. Only players in the room
 *     we host get an answer (mx_room's list, from the game's own room packets), one transfer per player at a time,
 *     MX_MAX_TX at once, MC_MAX_SIZE at most. Its answers go to the port the room has for that player, never to the
 *     datagram's port, and a new transfer per player and kind starts at most once a second (MX_NEW_ID_MS).
 *   - Likewise the host serves only the mode pack our own Phobos advertises (YRQoL_Net_ModeAdvertise: the SHA-256 its
 *     room text names and the file it loaded that pack from), only to a REQ naming that SHA-256, and only if the file's
 *     bytes still hash to it; MD_MAX_SIZE at most. The path is our Phobos's, never the wire's.
 *   - A joiner takes these datagrams only from the host of the room it is in, its address and its port (mx_room: the
 *     port is the one the host accepted us from), and only while its player
 *     has asked for the download (YRQoL_Net_MapFetch / YRQoL_Net_ModeFetch). A map offer whose size is not the length
 *     the host's options gave, or is over MC_MAX_SIZE, is refused before a byte is stored; a mode offer that is empty
 *     or over MD_MAX_SIZE, and an offer of either kind whose SHA-256 is not the one the host's room text named (BLF1 a
 *     map, BLM1 a mode: the offer itself says nothing about whose file it is), likewise. The file is kept in memory. When it
 *     is complete:
 *       1. its SHA-256 must be the offer's (damage on the way; the hash says "the host's file", not "a safe file");
 *       2. a map: mapcheck_run (mod/launcher/mapcheck.h, the launcher Import's check) must pass;
 *          a mode pack: modecheck_run (mod/launcher/modecheck.h, the same check the launcher's Import and the game's
 *          start-up use) must pass;
 *       3. a map: the game's own digest of it must be the one in the host's options: the game compares [Digest] 1= of
 *          the map file with the options' digest (and the file's size with their length) when it looks for a map
 *          locally, so the value is read here the same way, from the bytes we hold;
 *       4. a map: the name must keep to the rules below (the host's file name, which the game needs unchanged).
 *          A mode pack is saved under a name we make: Custom Modes\BLDL-<first 16 hex digits of its SHA-256>.blmode
 *          (the folder made if missing).
 *     Then it is written to a temp file (MX_FILE_TMP, MX_MODE_TMP) and moved to its name; an existing file is never
 *     replaced (one with the very same bytes counts as saved). Any failure: the bytes are dropped and nothing is
 *     written.
 *   - The map name: the host's map file name as its options give it, printable ASCII without \ / : * ? " < > |,
 *     ending in ".yrm" (the only map files the game lists), at most 40 letters before it, no space or
 *     dot at either end, no "..", and not a name Windows keeps for a device (CON, PRN, AUX, NUL, COM0-9, LPT0-9).
 *
 * What's in this file, in order (each part starts with a "---- name ----" comment):
 *   state              what the host (serving) and the joiner (fetching) keep, per kind
 *   datagrams          building, checking and sending our datagrams
 *   checks             the name rules, the game's digest, reading and saving our own files
 *   receiving          mx_packet() and its handlers
 *   the worker         offers, chunks, asks and the joiner's checks and save, on their own thread
 *   for yrqolnet.c     the room, the options our game sent
 *   for our Phobos     fetch, state, cancel, the host's transfers; the mode pack's advertise
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <bcrypt.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mapxfer.h"
#include "../../launcher/mapcheck.h"    /* the one copy of the map check, shared with the launcher's Import */
#include "../../launcher/mapname.h"     /* mapname_ok: the file names a room can send, shared with the launcher's Import */
#include "../../launcher/modecheck.h"   /* the one copy of the mode pack check, shared with the launcher and our Phobos */

#define MX_VERSION 1
#define MX_HDR 8
#define MX_TAIL 4
#define MX_CHUNK 1024u
#define MX_MAX_TX 8
#define MX_WINDOW 64u          /* chunks in flight per player at most; the room waits behind them on a slow upload, so ... */
#define MX_WIN_START 4.0       /* ... it begins with fewer (eight times this when nothing else goes out), and tx_pace lets it grow while no queue builds up */
#define MX_WIN_MIN 4.0
#define MX_QUEUE_MS 80.0       /* as packxfer.c PX_QUEUE_MS and PX_GROW, a little shorter: a map and a mode can go beside a pack */
#define MX_GROW 8.0
#define MX_GROW_MIN 1.0
#define MX_BURST 16            /* chunks per player per worker pass */
#define MX_RTO_MS 400          /* no progress this long (or two and a half ways, where that is longer): send again from the lowest missing chunk */
#define MX_OFFER_MS 500        /* an offer not answered: sent again */
#define MX_OFFER_TRIES 20
#define MX_ASK_MS 500          /* a REQ not answered: sent again */
#define MX_ASK_GIVE_UP_MS 8000
#define MX_QUIET_MS 12000      /* a transfer that hears nothing this long: the other side is gone */
#define MX_GIVE_UP_MS 180000   /* the whole transfer */
#define MX_ACK_MS 100          /* the joiner's ACK again while it receives */
#define MX_NAME MAPNAME_MAX
#define MX_DIGEST 34
#define MX_MAP_DIR L"Custom Maps"                  /* Phobos' CustomMaps.cpp and launcher.c MAPS_DIR read it too */
#define MX_FILE_TMP L"Custom Maps\\BLMAPDL.TMP"     /* not *.yrm: the game's start-up never lists it */
#define MX_DOWNLOADED_LIST L"DownloadedMaps.txt"   /* the launcher reads it (launcher.c DOWNLOADED_LIST) */
#define MX_MODE_DIR L"Custom Modes"
#define MX_MODE_TMP L"Custom Modes\\BLMODEDL.TMP"   /* not *.blmode: the game's start-up never reads it */

enum { T_REQ = 1, T_OFFER, T_DATA, T_ACK, T_REFUSE, T_CANCEL, T_LACKS };
/* What a transfer carries: the type's high half. */
enum { K_MAP = 0, K_MODE = 1, K_N = 2 };
#define TY(k, t) ((k) == K_MODE ? 0x10 | (t) : (t))
static const char* const kname[K_N] = { "map", "mode" };
/* Why the host refuses (REFUSE's reason). */
enum { MXR_CHANGED = 1, MXR_CANT = 2, MXR_TOO_BIG = 3, MXR_BUSY = 4 };
/* The joiner's state and its failure reasons, as YRQoL_Net_MapState / ModeState give them to our Phobos. */
enum { MX_IDLE = 0, MX_ASKING, MX_RECEIVING, MX_CHECKING, MX_SAVED, MX_FAILED };
enum { MXF_NONE = 0, MXF_NO_ANSWER, MXF_REFUSED, MXF_TOO_BIG, MXF_SIZE, MXF_HASH, MXF_CHECK, MXF_DIGEST, MXF_NAME,
	MXF_TAKEN, MXF_WRITE, MXF_NO_ROOM, MXF_STOPPED, MXF_CANT, MXF_TERRAIN, MXF_MISSION, MXF_TERRAIN_PACK };   /* MXF_CANT: the host can't send it (MXR_CANT); MXF_TERRAIN: it needs terrain this game doesn't have; MXF_MISSION: a single-player mission; MXF_TERRAIN_PACK: the terrain it lacks is the Terrain Expansion's */

/* ---- state ---- */
static mx_host g_host;
static CRITICAL_SECTION g_mx;
static int g_ready;

/* The room, as the game thread last saw it (mx_room). */
static uint32_t g_roomHost;
static uint16_t g_roomHostPort;
static struct { uint32_t addr; uint16_t port; } g_roomJoiners[MX_MAX_TX];
static int g_nRoomJoiners;

/* Host: the map our game advertises; the mode pack our Phobos advertises (its SHA-256 and the file it read it from). */
static struct { char name[MX_NAME]; char digest[MX_DIGEST]; unsigned length; int set; } g_adv;
static struct { uint8_t sha[32]; wchar_t path[MAX_PATH]; int set; } g_madv;
/* Host: the file behind what we advertise, once read (per kind; a mode pack's has no name or digest). */
typedef struct { char name[MX_NAME]; char digest[MX_DIGEST]; unsigned length; uint8_t* data; uint8_t sha[32]; } mx_file;
static mx_file g_file[K_N];

/* Host: a transfer to one player. */
typedef struct {
	int used;              /* 1 offering, 2 sending */
	uint32_t addr, id;
	uint16_t port;
	unsigned next, sent, chunks;
	int offers;
	DWORD offerAt, progressAt, heardAt, startedAt;
	double window, base, rtt;    /* chunks in flight; the quickest way there and back (ms), and the last */
	double now[2]; DWORD nowAt;  /* the quickest just now, as packxfer.c PX_NOW_MS */
	int climbing;                /* no queue yet: the window doubles */
	unsigned again;              /* chunks below this one went twice: they say nothing about the way */
	DWORD at[MX_WINDOW];         /* chunk n went at at[n % MX_WINDOW] */
} mx_tx;
static mx_tx g_tx[K_N][MX_MAX_TX];
/* Host: what happened, for our Phobos's room chat (YRQoL_Net_MapServeEvent / ModeServeEvent): 1 started, 2 done,
   3 stopped; maps only: 4 refused, the map's file name is not one a joiner can save (mapname_ok), 5 refused, our own
   map file can't be read or isn't what our options say, 6 the player hasn't the terrain our map needs (LACKS). */
static struct { uint32_t addr; int kind; } g_events[K_N][16];
static int g_nevents[K_N];

/* Joiner: the one map and the one mode pack we fetch. */
typedef struct {
	int state, reason;
	uint32_t host, id;
	uint16_t port;
	char name[MX_NAME], digest[MX_DIGEST];   /* map: the file the host's options name; mode: the name we save it under */
	unsigned length, size, chunks, got, next;
	uint8_t sha[32];
	uint8_t want[32];                        /* the file asked for: the SHA-256 of the host's room text (BLF1, BLM1) */
	int wantSet;                             /* 0: the host's room text never came; every offer is refused */
	uint8_t* data;
	uint8_t* have;
	DWORD askAt, askedAt, heardAt, ackAt, startedAt;
	int ackDue;
	char detail[96];
} mx_rx;
static mx_rx g_rx[K_N];

/* ---- datagrams ---- */
static uint32_t fnv32(const uint8_t* p, int n)
{
	uint32_t h = 2166136261u;
	for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
	return h;
}

static int sha256(const void* data, ULONG len, uint8_t out[32])
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	int ok = 0;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0) {
		if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
			ok = BCryptHashData(h, (PUCHAR)data, len, 0) >= 0 && BCryptFinishHash(h, out, 32, 0) >= 0;
			BCryptDestroyHash(h);
		}
		BCryptCloseAlgorithmProvider(alg, 0);
	}
	return ok;
}

#define MX_FRAME_MAX (MX_HDR + 8 + MX_CHUNK + MX_TAIL)

static int build(uint8_t* f, int type, const void* body, int len)
{
	memcpy(f, "YQMP", 4);
	f[4] = (uint8_t)type;
	f[5] = MX_VERSION;
	f[6] = (uint8_t)(len & 0xFF);
	f[7] = (uint8_t)(len >> 8);
	if (len) memcpy(f + MX_HDR, body, len);
	uint32_t const c = fnv32(f, MX_HDR + len);
	memcpy(f + MX_HDR + len, &c, 4);
	return MX_HDR + len + MX_TAIL;
}

mx_pack_hooks mx_pack;
int mx_frame(uint8_t* f, int type, const void* body, int len) { return build(f, type, body, len); }

int mx_is_ours(const void* data, int len)
{
	const uint8_t* p = (const uint8_t*)data;
	if (!p || len < MX_HDR + MX_TAIL || memcmp(p, "YQMP", 4) != 0 || p[5] != MX_VERSION) return 0;
	int const n = p[6] | (p[7] << 8);
	if (n != len - MX_HDR - MX_TAIL) return 0;
	uint32_t c;
	memcpy(&c, p + MX_HDR + n, 4);
	return c == fnv32(p, MX_HDR + n);
}

/* Sent outside g_mx (the send takes yrqolnet's and zt.c's locks). */
typedef struct { uint32_t addr; uint16_t port; int len; uint8_t f[MX_FRAME_MAX]; } mx_out;

static void send_now(uint32_t addr, uint16_t port, int type, const void* body, int len)
{
	uint8_t f[MX_FRAME_MAX];
	if (len > (int)(MX_FRAME_MAX - MX_HDR - MX_TAIL) || !g_host.send) return;
	g_host.send(addr, port, f, build(f, type, body, len));
}

static void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ---- checks ---- */
/* The name a downloaded mode pack is saved under, made from its SHA-256 alone: "BLDL-<16 hex>.blmode". */
static void mode_file_name(const uint8_t sha[32], char out[MX_NAME])
{
	static const char digits[] = "0123456789abcdef";
	char* p = out + sprintf(out, "BLDL-");
	for (int i = 0; i < 8; i++) { *p++ = digits[sha[i] >> 4]; *p++ = digits[sha[i] & 15]; }
	strcpy(p, ".blmode");
}

/* The digest the game finds in a map file: the value of key "1" in section [Digest], read as the game's INI reader
   reads it (spaces around the name and the value dropped, a ';' starts a comment). 1 = found once, in one [Digest]
   section, and copied (at most MX_DIGEST - 1 letters; the game keeps 31). A second [Digest] section or a second key
   "1" in it counts as not found: two readers must not be able to disagree. *sectionsOut (when given) = how many
   [Digest] headers the file has, in any case; with a lone CR the count stops there. */
static int ini_digest_ex(const uint8_t* d, size_t n, char* out, size_t outSize, int* sectionsOut)
{
	int sections = 0, keys = 0, inDigest = 0;
	if (sectionsOut) *sectionsOut = -1;   /* not known: a lone CR stops the read before the end */
	size_t i = 0;
	out[0] = 0;
	while (i < n) {
		size_t e = i;
		while (e < n && d[e] != '\n') e++;
		size_t a = i, z = e;
		if (z > a && d[z - 1] == '\r') z--;
		if (memchr(d + a, '\r', z - a)) return 0;   /* the game drops a lone CR and reads on: the map check refuses it too */
		while (a < z && (d[a] == ' ' || d[a] == '\t')) a++;
		/* a ';' starts a comment, on any line */
		for (size_t k = a; k < z; k++) if (d[k] == ';') { z = k; break; }
		while (z > a && (d[z - 1] == ' ' || d[z - 1] == '\t')) z--;
		if (z > a && d[a] == '[') {
			size_t c = a + 1;
			while (c < z && d[c] != ']') c++;
			size_t s = a + 1, t = c;
			while (s < t && d[s] == ' ') s++;
			while (t > s && d[t - 1] == ' ') t--;
			inDigest = (t - s == 6 && _strnicmp((const char*)d + s, "Digest", 6) == 0);
			if (inDigest) sections++;
		} else if (inDigest && z > a) {
			size_t eq = a;
			while (eq < z && d[eq] != '=') eq++;
			if (eq < z) {
				size_t ks = a, ke = eq;
				while (ke > ks && (d[ke - 1] == ' ' || d[ke - 1] == '\t')) ke--;
				if (ke - ks == 1 && d[ks] == '1') {
					keys++;
					size_t vs = eq + 1, ve = z;
					while (vs < ve && (d[vs] == ' ' || d[vs] == '\t')) vs++;
					if (ve - vs >= outSize) return 0;
					memcpy(out, d + vs, ve - vs);
					out[ve - vs] = 0;
				}
			}
		}
		i = e + 1;
	}
	if (sectionsOut) *sectionsOut = sections;
	return sections == 1 && keys == 1 && out[0];
}

static int ini_digest(const uint8_t* d, size_t n, char* out, size_t outSize)
{
	return ini_digest_ex(d, n, out, outSize, NULL);
}

/* The digest the game gives a map file with no [Digest] section at all (its own default, gamemd's "No Digest"): the
   host's options name a map like that with it, and the joiner's game lists the saved file with it too. */
#define MX_NO_DIGEST "No Digest"

/* Is a downloaded map's digest the one the host's options give? Either its [Digest] 1= value, or, for a map with no
   [Digest] section at all (13 of 730 community maps), the game's default: such a file is proved by its SHA-256 alone. */
static int digest_matches(const uint8_t* d, size_t n, const char* digest)
{
	char found[MX_DIGEST];
	int sections = -1;
	if (ini_digest_ex(d, n, found, sizeof found, &sections)) return strcmp(found, digest) == 0;
	return sections == 0 && strcmp(digest, MX_NO_DIGEST) == 0;
}

/* The game's folder (where gamemd.exe is): every map file of ours and Custom Modes live there. In wide letters: the
   folder can have letters Windows' own code page lacks. */
static int game_path_w(const wchar_t* name, wchar_t* out, size_t size)
{
	wchar_t dir[MAX_PATH];
	DWORD const n = GetModuleFileNameW(NULL, dir, MAX_PATH);
	if (!n || n >= MAX_PATH) return 0;
	wchar_t* slash = wcsrchr(dir, L'\\');
	if (!slash) return 0;
	slash[1] = 0;
	if (wcslen(dir) + wcslen(name) >= size) return 0;
	return _snwprintf(out, size, L"%s%s", dir, name) > 0;
}

/* A map's file name in wide letters, in the game's code page (the options carry it as the game has it). */
static void wide_name(const char* name, wchar_t out[MX_NAME])
{
	if (!MultiByteToWideChar(CP_ACP, 0, name, -1, out, MX_NAME)) out[0] = 0;
}

static uint8_t* read_handle(HANDLE f, unsigned* size, unsigned max)
{
	LARGE_INTEGER sz;
	uint8_t* data = NULL;
	if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart <= max) {
		data = (uint8_t*)malloc((size_t)sz.QuadPart);
		DWORD got = 0;
		if (data && (!ReadFile(f, data, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart)) {
			free(data);
			data = NULL;
		}
		*size = (unsigned)sz.QuadPart;
	}
	CloseHandle(f);
	return data;
}

/* Where our map file of that name is: the game folder's when there is one, else the one in Custom Maps (the same rule as
   the game's, CustomMaps.cpp). Neither: 0, and path is where a download goes, Custom Maps. -1 = the path is too long. */
static int map_find(const char* name, wchar_t path[MAX_PATH])
{
	wchar_t wname[MX_NAME], sub[MX_NAME + 16];
	wide_name(name, wname);
	if (!wname[0] || !game_path_w(wname, path, MAX_PATH)) return -1;
	if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return 1;
	_snwprintf(sub, MX_NAME + 16, L"%s\\%s", MX_MAP_DIR, wname);
	sub[MX_NAME + 15] = 0;
	if (!game_path_w(sub, path, MAX_PATH)) return -1;
	return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

/* Read a whole file of at most max bytes (wide path). NULL = missing, too big or unreadable. */
static uint8_t* read_file_w(const wchar_t* path, unsigned* size, unsigned max)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	return f == INVALID_HANDLE_VALUE ? NULL : read_handle(f, size, max);
}

/* The first half of a save: the bytes into tmp, unless a file is already at path (one with the very same bytes counts
   as saved: *existed = 1, no tmp). 0 = fine, else MXF_TAKEN / MXF_WRITE and why in detail. save_move() is the second. */
static int save_tmp(const wchar_t* path, const wchar_t* tmp, const uint8_t* data, unsigned size, int* existed,
	char* detail, size_t dsize)
{
	*existed = 0;
	if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
		unsigned osize = 0;
		uint8_t* old = read_file_w(path, &osize, size);
		int const same = old && osize == size && !memcmp(old, data, size);
		free(old);
		if (same) { *existed = 1; return 0; }
		_snprintf(detail, dsize, "a different file of that name is already there");
		detail[dsize - 1] = 0;
		return MXF_TAKEN;
	}
	DeleteFileW(tmp);
	HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	DWORD put = 0;
	int const ok = f != INVALID_HANDLE_VALUE && WriteFile(f, data, size, &put, NULL) && put == size && FlushFileBuffers(f);
	if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
	if (!ok) {
		DeleteFileW(tmp);
		_snprintf(detail, dsize, "the file could not be written");
		detail[dsize - 1] = 0;
		return MXF_WRITE;
	}
	return 0;
}

/* The second half: tmp becomes path, never over a file. Under g_mx, after the check that the player still wants it, so
   a cancel comes either before it (nothing is kept) or after it (it was saved). The bytes are flushed already: a rename. */
static int save_move(const wchar_t* path, const wchar_t* tmp, char* detail, size_t dsize)
{
	if (MoveFileExW(tmp, path, MOVEFILE_WRITE_THROUGH)) return 0;   /* no MOVEFILE_REPLACE_EXISTING */
	int const r = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES ? MXF_TAKEN : MXF_WRITE;
	_snprintf(detail, dsize, "%s", r == MXF_TAKEN ? "a file of that name came up meanwhile" : "the file could not be written");
	detail[dsize - 1] = 0;
	return r;
}

/* Under g_mx: the map we just saved goes on the launcher's list (Settings > Maps, "Downloaded"): a line
   "<file name>|<SHA-256 in hex>", so a map the player puts there later under that name is never taken for it. A map
   that was already there is the player's own and stays off the list. */
static void list_downloaded(const char* name, const uint8_t sha[32])
{
	wchar_t list[MAX_PATH];
	char line[MX_NAME + 68], hex[65];
	DWORD put = 0;
	if (!game_path_w(MX_DOWNLOADED_LIST, list, MAX_PATH)) return;
	HANDLE l = CreateFileW(list, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (l == INVALID_HANDLE_VALUE) return;
	for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", sha[i]);
	int const n = _snprintf(line, sizeof line, "%s|%s\r\n", name, hex);
	if (n > 0 && n < (int)sizeof line) WriteFile(l, line, (DWORD)n, &put, NULL);
	CloseHandle(l);
}

/* ---- receiving ---- */
/* Under g_mx: 1 when addr is a player of the room we host, with *port the port our room has for that player (the one
   the game itself sends to). Never the datagram's own port: on LAN a source address can be made up, and the port with
   it would aim our sends anywhere. */
static int joiner_of_room(uint32_t addr, uint16_t* port)
{
	for (int i = 0; i < g_nRoomJoiners; i++)
		if (g_roomJoiners[i].addr == addr) {
			if (port) *port = g_roomJoiners[i].port;
			return 1;
		}
	return 0;
}

/* Host, under g_mx: when each player last started a transfer of each kind. A new request id from the same player
   ends the old transfer and starts a new one, with two lines in the room chat; at most one such start per player and
   kind every MX_NEW_ID_MS, so a modified game can't flood the chat with new ids. The real joiner asks again every
   MX_ASK_MS, so a request dropped here is taken a moment later. */
#define MX_NEW_ID_MS 1000
#define MX_TX_DROP (-2)
static struct { uint32_t addr; DWORD at; } g_starts[K_N][MX_MAX_TX * 2];
static int start_too_soon(int k, uint32_t addr)
{
	DWORD const now = GetTickCount() ? GetTickCount() : 1;   /* at == 0 marks a free entry */
	for (int i = 0; i < MX_MAX_TX * 2; i++)
		if (g_starts[k][i].at && g_starts[k][i].addr == addr) {
			if (now - g_starts[k][i].at < MX_NEW_ID_MS) return 1;
			g_starts[k][i].at = now;
			return 0;
		}
	/* not seen yet: a free entry, else the oldest */
	int oldest = 0;
	for (int i = 0; i < MX_MAX_TX * 2; i++) {
		if (!g_starts[k][i].at) { oldest = i; break; }
		if ((int)(g_starts[k][i].at - g_starts[k][oldest].at) < 0) oldest = i;
	}
	g_starts[k][oldest].addr = addr;
	g_starts[k][oldest].at = now;
	return 0;
}

static void event(int k, uint32_t addr, int kind)   /* under g_mx */
{
	if (kind >= 4) {   /* a refusal: once per player and reason in 10 s, so a joiner asking again doesn't flood the chat */
		static struct { uint32_t addr; int kind; DWORD at; } last[K_N];
		DWORD const now = GetTickCount();
		if (last[k].at && last[k].addr == addr && last[k].kind == kind && now - last[k].at < 10000) return;
		last[k].addr = addr;
		last[k].kind = kind;
		last[k].at = now ? now : 1;
	}
	if (g_nevents[k] < (int)(sizeof g_events[k] / sizeof g_events[k][0])) {
		g_events[k][g_nevents[k]].addr = addr;
		g_events[k][g_nevents[k]].kind = kind;
		g_nevents[k]++;
	}
}

static void rx_fail(int k, int reason, const char* detail)   /* under g_mx */
{
	mx_rx* const x = &g_rx[k];
	free(x->data);
	free(x->have);
	x->data = x->have = NULL;
	x->state = MX_FAILED;
	x->reason = reason;
	_snprintf(x->detail, sizeof x->detail, "%s", detail ? detail : "");
	x->detail[sizeof x->detail - 1] = 0;
}

/* Host, under g_mx: a transfer of g_file[k] to this player: a new one (any older one of that player is over), or the
   same request again (our offer was lost). 0 = fine, MXR_BUSY = MX_MAX_TX transfers already run, MX_TX_DROP = a new
   id from that player less than MX_NEW_ID_MS after its last start: no answer, whatever ran goes on. */
static int tx_take(int k, uint32_t from, uint16_t port, uint32_t id)
{
	mx_tx* const tx = g_tx[k];
	int slot = -1;
	for (int i = 0; i < MX_MAX_TX; i++) if (tx[i].used && tx[i].addr == from) { slot = i; break; }
	if (!(slot >= 0 && tx[slot].id == id) && start_too_soon(k, from)) return MX_TX_DROP;
	if (slot >= 0 && tx[slot].id != id) {   /* a new request from that player: the old one is over */
		tx[slot].used = 0;
		event(k, from, 3);
		slot = -1;
	}
	if (slot >= 0) {
		tx[slot].offerAt = 0;   /* the same request again: our offer was lost */
		tx[slot].heardAt = GetTickCount();
		return 0;
	}
	for (int i = 0; i < MX_MAX_TX; i++) if (!tx[i].used) { slot = i; break; }
	if (slot < 0) return MXR_BUSY;
	mx_tx* t = &tx[slot];
	memset(t, 0, sizeof *t);
	t->used = 1;
	t->addr = from;
	t->port = port;
	t->id = id;
	t->chunks = (g_file[k].length + MX_CHUNK - 1) / MX_CHUNK;
	t->offerAt = 0;   /* the worker offers at once */
	t->heardAt = t->startedAt = GetTickCount();
	int beside = mx_pack.pause && mx_pack.pause(1);   /* a pack goes out: it stops for a moment, so this player sees the way without a queue */
	for (int j = 0; j < K_N; j++) for (int i = 0; i < MX_MAX_TX; i++) beside |= g_tx[j][i].used && &g_tx[j][i] != t;
	t->window = beside ? MX_WIN_START : 8 * MX_WIN_START;
	t->climbing = 1;
	event(k, from, 1);
	if (k == K_MAP) g_host.log("map: sending %s (%u bytes) to a player of our room", g_file[k].name, g_file[k].length);
	else g_host.log("mode: sending our mode pack (%u bytes) to a player of our room", g_file[k].length);
	return 0;
}

static void not_in_room(int k)
{
	static DWORD said[K_N];
	if (GetTickCount() - said[k] > 5000) {
		said[k] = GetTickCount();
		g_host.log("%s: a %s request from an address that is not a player of our room, ignored", kname[k], kname[k]);
	}
}

static void refuse_now(int k, uint32_t to, uint16_t port, uint32_t id, int why)
{
	uint8_t r[5];
	put32(r, id);
	r[4] = (uint8_t)why;
	static DWORD said[K_N];   /* a flood of requests writes one log line a second, not one each */
	if (GetTickCount() - said[k] > 1000) {
		said[k] = GetTickCount();
		g_host.log("%s: refused a %s request (reason %d)", kname[k], kname[k], why);
	}
	send_now(to, port, TY(k, T_REFUSE), r, 5);
}

/* Host: a player of our room asks for the map. */
static void on_req(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 8 + MX_NAME + MX_DIGEST) return;
	uint32_t const id = get32(b), length = get32(b + 4);
	char name[MX_NAME], digest[MX_DIGEST];
	memcpy(name, b + 8, MX_NAME);
	name[MX_NAME - 1] = 0;
	memcpy(digest, b + 8 + MX_NAME, MX_DIGEST);
	digest[MX_DIGEST - 1] = 0;
	mx_file* const file = &g_file[K_MAP];

	EnterCriticalSection(&g_mx);
	int const inRoom = joiner_of_room(from, &port);   /* from here on: the room's port for that player */
	int refuse = 0;
	char adv[MX_NAME] = { 0 };
	if (!inRoom) refuse = -1;
	else if (!g_adv.set || _stricmp(name, g_adv.name) || strcmp(digest, g_adv.digest) || length != g_adv.length) refuse = MXR_CHANGED;
	else if (!mapname_ok(g_adv.name)) refuse = MXR_CANT;
	else if (g_adv.length > MC_MAX_SIZE) refuse = MXR_TOO_BIG;
	int const cantName = refuse == MXR_CANT;
	memcpy(adv, g_adv.name, sizeof adv);
	int const have = file->data && !strcmp(file->name, g_adv.name) && !strcmp(file->digest, g_adv.digest) && file->length == g_adv.length;
	unsigned const advLength = g_adv.length;
	char advDigest[MX_DIGEST];
	memcpy(advDigest, g_adv.digest, sizeof advDigest);
	LeaveCriticalSection(&g_mx);

	if (refuse < 0) {
		not_in_room(K_MAP);
		return;
	}

	/* Our own map file, read from our own folder under the name our own game advertises (never a name from the wire;
	   the request only has to match it). Read outside the lock. */
	uint8_t* data = NULL;
	unsigned size = 0;
	uint8_t sha[32];
	if (!refuse && !have) {
		wchar_t path[MAX_PATH];
		if (map_find(adv, path) <= 0 || !(data = read_file_w(path, &size, MC_MAX_SIZE)) || size != advLength || !sha256(data, size, sha)) {
			g_host.log("map: our map file %s can't be read (or its size isn't what our options say): not sending it", adv);
			free(data);
			data = NULL;
			refuse = MXR_CANT;
		}
	}

	EnterCriticalSection(&g_mx);
	if (!refuse && data) {
		if (!strcmp(g_adv.name, adv) && !strcmp(g_adv.digest, advDigest) && g_adv.length == advLength) {
			free(file->data);
			file->data = data;
			memcpy(file->sha, sha, 32);
			memcpy(file->name, adv, MX_NAME);
			memcpy(file->digest, advDigest, MX_DIGEST);
			file->length = size;
			data = NULL;
		} else {
			refuse = MXR_CHANGED;   /* the host picked another map meanwhile */
		}
	}
	free(data);
	if (!refuse) refuse = tx_take(K_MAP, from, port, id);
	if (refuse == MXR_CANT) event(K_MAP, from, cantName ? 4 : 5);   /* the host's chat says which and why */
	LeaveCriticalSection(&g_mx);
	if (refuse > 0) refuse_now(K_MAP, from, port, id, refuse);
}

/* Host: a player of our room asks for the mode pack: id, SHA-256. */
static void on_req_mode(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 4 + 32) return;
	uint32_t const id = get32(b);
	mx_file* const file = &g_file[K_MODE];

	EnterCriticalSection(&g_mx);
	int refuse = 0;
	if (!joiner_of_room(from, &port)) refuse = -1;   /* from here on: the room's port for that player */
	else if (!g_madv.set || memcmp(b + 4, g_madv.sha, 32)) refuse = MXR_CHANGED;
	int const have = file->data && !memcmp(file->sha, g_madv.sha, 32);
	uint8_t want[32];
	wchar_t path[MAX_PATH];
	memcpy(want, g_madv.sha, 32);
	memcpy(path, g_madv.path, sizeof path);
	LeaveCriticalSection(&g_mx);

	if (refuse < 0) {
		not_in_room(K_MODE);
		return;
	}

	/* The file our own Phobos loaded this pack from (never a path from the wire), served only while its bytes are
	   still the pack our room names. Read outside the lock. */
	uint8_t* data = NULL;
	unsigned size = 0;
	uint8_t sha[32];
	if (!refuse && !have) {
		if (!(data = read_file_w(path, &size, MD_MAX_SIZE)) || !sha256(data, size, sha) || memcmp(sha, want, 32)) {
			g_host.log("mode: our mode pack can't be read (or its bytes aren't the pack our room names): not sending it");
			free(data);
			data = NULL;
			refuse = MXR_CANT;
		}
	}

	EnterCriticalSection(&g_mx);
	if (!refuse && data) {
		if (g_madv.set && !memcmp(g_madv.sha, want, 32)) {
			free(file->data);
			memset(file, 0, sizeof *file);
			file->data = data;
			memcpy(file->sha, sha, 32);
			file->length = size;
			data = NULL;
		} else {
			refuse = MXR_CHANGED;   /* the host picked another mode meanwhile */
		}
	}
	free(data);
	if (!refuse) refuse = tx_take(K_MODE, from, port, id);
	LeaveCriticalSection(&g_mx);
	if (refuse > 0) refuse_now(K_MODE, from, port, id, refuse);
}

/* Host: a player's acknowledgement or cancel. */
/* Under g_mx: the player has all chunks before next now, n more than before. The window as packxfer.c "The pace". */
static void tx_pace(mx_tx* t, unsigned next, unsigned n)
{
	if (next <= t->again || next > t->sent) return;
	double const last = t->rtt;
	t->rtt = (double)(GetTickCount() - t->at[(next - 1) % MX_WINDOW]);
	if (!t->base || t->rtt < t->base) t->base = t->rtt > 1 ? t->rtt : 1;
	DWORD const at = GetTickCount();
	if (!t->nowAt || at - t->nowAt > 150) {
		t->now[1] = t->nowAt && at - t->nowAt < 300 ? t->now[0] : t->rtt;
		t->now[0] = t->rtt;
		t->nowAt = at ? at : 1;
	}
	if (t->rtt < t->now[0]) t->now[0] = t->rtt;
	double const quick = (t->now[0] < t->now[1] ? t->now[0] : t->now[1]) - t->base;
	double const wait = quick > 2 * MX_QUEUE_MS ? 2 : quick / MX_QUEUE_MS;
	if (wait > 0.5 || (t->rtt - t->base > MX_QUEUE_MS / 2 && last - t->base > MX_QUEUE_MS / 2)) t->climbing = 0;   /* two late in a row: a queue, not chance */
	double const grow = MX_GROW_MIN + t->window / 8 < MX_GROW ? MX_GROW_MIN + t->window / 8 : MX_GROW;
	t->window += t->climbing ? n : n * grow * (1 - wait) / t->window;
	if (t->window < MX_WIN_MIN) t->window = MX_WIN_MIN;
	if (t->window > MX_WINDOW) t->window = MX_WINDOW;
}

static void on_ack(int k, uint32_t from, const uint8_t* b, int n, int cancel)
{
	if (n < 4) return;
	uint32_t const id = get32(b);
	EnterCriticalSection(&g_mx);
	for (int i = 0; i < MX_MAX_TX; i++) {
		mx_tx* t = &g_tx[k][i];
		if (!t->used || t->addr != from || t->id != id) continue;
		t->heardAt = GetTickCount();
		if (cancel || (n == 9 && b[8] == 2)) {
			t->used = 0;
			event(k, from, 3);
			g_host.log("%s: the player stopped the download", kname[k]);
		} else if (n == 9) {
			unsigned const next = get32(b + 4);
			if (t->used == 1) { t->used = 2; t->next = t->sent = 0; t->progressAt = GetTickCount(); }
			if (next > t->next && next <= t->chunks) { tx_pace(t, next, next - t->next); t->next = next; t->progressAt = GetTickCount(); }
			if (t->sent < t->next) t->sent = t->next;
			if (b[8] == 1 || t->next >= t->chunks) {
				t->used = 0;
				event(k, from, 2);
				g_host.log("%s: the player has all of it", kname[k]);
			}
		}
		break;
	}
	LeaveCriticalSection(&g_mx);
}

/* Host: a player hasn't the terrain our map needs. Only from a player in our room, from their own port, and one line of
   chat per player in five seconds. */
static void on_lacks(uint32_t from, uint16_t port)
{
	static struct { uint32_t addr; DWORD at; } said[MX_MAX_TX];
	DWORD const now = GetTickCount();
	EnterCriticalSection(&g_mx);
	for (int i = 0; i < g_nRoomJoiners && g_adv.set; i++) {
		if (g_roomJoiners[i].addr != from || g_roomJoiners[i].port != port) continue;
		int slot = 0;
		for (int s = 0; s < MX_MAX_TX; s++) {
			if (said[s].addr == from) { slot = s; break; }
			if (said[s].at < said[slot].at) slot = s;
		}
		if (said[slot].addr == from && now - said[slot].at < 5000) break;
		said[slot].addr = from;
		said[slot].at = now;
		event(K_MAP, from, 6);
		g_host.log("map: a player hasn't the terrain our map needs");
		break;
	}
	LeaveCriticalSection(&g_mx);
}

/* Joiner: a datagram from the host we asked? Its address alone is not enough (on a LAN another PC can write the host's
   address on a datagram): the port must be the host's too. Under g_mx. */
static int from_host(const mx_rx* x, uint32_t from, uint16_t port)
{
	return x->host == from && g_roomHostPort && port == g_roomHostPort;
}

/* Joiner: the host's offer. */
static void on_offer(int k, uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 10 + 32) return;
	uint32_t const id = get32(b), size = get32(b + 4);
	unsigned const chunk = b[8] | (b[9] << 8);
	int answer = 0;
	uint8_t ack[9];
	mx_rx* const x = &g_rx[k];
	EnterCriticalSection(&g_mx);
	if (x->state == MX_ASKING && from_host(x, from, port) && x->id == id) {
		if (size > (k == K_MODE ? MD_MAX_SIZE : MC_MAX_SIZE)) {
			rx_fail(k, MXF_TOO_BIG, k == K_MODE ? "the offer is over 256 KB" : "the offer is over 3 MB");
			answer = 2;
		} else if ((k == K_MAP ? size != x->length : size == 0) || chunk != MX_CHUNK) {
			rx_fail(k, MXF_SIZE, k == K_MODE ? "the offer is empty or not in our chunks" : "the offer's size is not the one the host's options give");
			answer = 2;
		} else if (!x->wantSet || memcmp(b + 10, x->want, 32) != 0) {
			rx_fail(k, MXF_HASH, "the offer's SHA-256 is not the one the host's room names");
			answer = 2;
		} else {
			if (k == K_MODE) x->length = size;
			x->size = size;
			x->chunks = (size + MX_CHUNK - 1) / MX_CHUNK;
			x->data = (uint8_t*)malloc(size);
			x->have = (uint8_t*)calloc(x->chunks, 1);
			if (!x->data || !x->have) {
				rx_fail(k, MXF_WRITE, "no memory for the file");
				answer = 2;
			} else {
				memcpy(x->sha, b + 10, 32);
				x->port = port;
				x->state = MX_RECEIVING;
				x->got = x->next = 0;
				x->heardAt = GetTickCount();
				answer = 1;
			}
		}
	} else if (x->state == MX_RECEIVING && from_host(x, from, port) && x->id == id) {
		answer = 1;   /* our first ACK was lost */
	}
	if (answer) {
		put32(ack, id);
		put32(ack + 4, x->state == MX_RECEIVING ? x->next : 0);
		ack[8] = answer == 2 ? 2 : 0;
	}
	if (answer == 2) g_host.log("%s: refused the host's offer: %s", kname[k], x->detail);
	else if (answer == 1) g_host.log("%s: the host offers %u bytes", kname[k], size);
	LeaveCriticalSection(&g_mx);
	if (answer) send_now(from, port, TY(k, T_ACK), ack, 9);
}

/* Joiner: a chunk. */
static void on_data(int k, uint32_t from, uint16_t fromPort, const uint8_t* b, int n)
{
	if (n < 9) return;
	uint32_t const id = get32(b), index = get32(b + 4);
	int ackNow = 0;
	uint8_t ack[9];
	uint16_t port = 0;
	mx_rx* const x = &g_rx[k];
	EnterCriticalSection(&g_mx);
	if (x->state == MX_RECEIVING && from_host(x, from, fromPort) && x->id == id && index < x->chunks) {
		unsigned const want = index + 1 < x->chunks ? MX_CHUNK : x->size - index * MX_CHUNK;
		if ((unsigned)(n - 8) == want) {
			x->heardAt = GetTickCount();
			if (!x->have[index]) {
				memcpy(x->data + (size_t)index * MX_CHUNK, b + 8, want);
				x->have[index] = 1;
				x->got++;
				int const inOrder = index == x->next;
				while (x->next < x->chunks && x->have[x->next]) x->next++;
				if (!inOrder || x->got % 8 == 0 || x->next >= x->chunks) ackNow = 1;
			} else {
				ackNow = 1;   /* a repeat: the host didn't hear our ACK */
			}
			if (x->next >= x->chunks) x->state = MX_CHECKING;   /* the worker checks and saves it */
			if (ackNow) {
				put32(ack, id);
				put32(ack + 4, x->next);
				ack[8] = x->next >= x->chunks ? 1 : 0;
				port = x->port;
				x->ackAt = GetTickCount();
			}
		}
	} else if ((x->state == MX_CHECKING || x->state == MX_SAVED) && from_host(x, from, fromPort) && x->id == id && index < x->chunks) {
		/* We have all of it, yet the host sends on: our last ACK was lost. Say it again, or the host's chat says the
		   sending stopped. */
		put32(ack, id);
		put32(ack + 4, x->chunks);
		ack[8] = 1;
		port = x->port;
		ackNow = 1;
	}
	LeaveCriticalSection(&g_mx);
	if (ackNow) send_now(from, port, TY(k, T_ACK), ack, 9);
}

/* Joiner: the host won't send it. */
static void on_refuse(int k, uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 5) return;
	mx_rx* const x = &g_rx[k];
	EnterCriticalSection(&g_mx);
	if ((x->state == MX_ASKING || x->state == MX_RECEIVING) && from_host(x, from, port) && x->id == get32(b)) {
		char why[64];
		_snprintf(why, sizeof why, "the host refused (reason %d)", b[4]);
		why[sizeof why - 1] = 0;
		rx_fail(k, b[4] == MXR_TOO_BIG ? MXF_TOO_BIG : b[4] == MXR_CANT ? MXF_CANT : MXF_REFUSED, why);
		g_host.log("%s: %s", kname[k], why);
	}
	LeaveCriticalSection(&g_mx);
}

void mx_packet(uint32_t from, uint16_t port, const void* data, int len)
{
	if (!g_ready || !mx_is_ours(data, len)) return;
	const uint8_t* p = (const uint8_t*)data;
	int const kind = p[4] >> 4, type = p[4] & 0x0F, n = len - MX_HDR - MX_TAIL;
	if (kind == MX_PACK_KIND && mx_pack.packet) { mx_pack.packet(from, port, type, p + MX_HDR, n); return; }
	if (kind >= K_N) return;   /* a kind a newer network layer may send: not ours to read */
	const uint8_t* b = p + MX_HDR;
	switch (type) {
	case T_REQ: if (kind == K_MAP) on_req(from, port, b, n); else on_req_mode(from, port, b, n); break;
	case T_ACK: on_ack(kind, from, b, n, 0); break;
	case T_CANCEL: on_ack(kind, from, b, n, 1); break;
	case T_OFFER: on_offer(kind, from, port, b, n); break;
	case T_DATA: on_data(kind, from, port, b, n); break;
	case T_REFUSE: on_refuse(kind, from, port, b, n); break;
	case T_LACKS: if (kind == K_MAP && n == 0) on_lacks(from, port); break;
	default: break;
	}
}

/* ---- the worker ---- */
/* The joiner's checks and save of a map, on the bytes we hold (outside the lock: they are ours alone in MX_CHECKING). */
static void rx_check_and_save_map(void)
{
	mx_rx* const x = &g_rx[K_MAP];
	EnterCriticalSection(&g_mx);
	if (x->state != MX_CHECKING || !x->data) { LeaveCriticalSection(&g_mx); return; }
	uint8_t* data = x->data;   /* ours now: a cancel meanwhile frees nothing we read */
	x->data = NULL;
	free(x->have);
	x->have = NULL;
	unsigned const size = x->size;
	uint8_t want[32];
	char name[MX_NAME], digest[MX_DIGEST];
	memcpy(want, x->sha, 32);
	memcpy(name, x->name, MX_NAME);
	memcpy(digest, x->digest, MX_DIGEST);
	uint32_t const id = x->id;
	LeaveCriticalSection(&g_mx);

	int reason = 0;
	char detail[96] = "";
	uint8_t sha[32];
	mapcheck_info info;
	memset(&info, 0, sizeof info);
	if (!sha256(data, size, sha) || memcmp(sha, want, 32) != 0) {
		reason = MXF_HASH;
		strcpy(detail, "its SHA-256 is not the one the host offered");
	} else {
		mapcheck_result const r = mapcheck_run(data, size, &info);
		if (r != MC_OK) {
			reason = r == MC_NO_TERRAIN ? (info.expansion ? MXF_TERRAIN_PACK : MXF_TERRAIN) : r == MC_MISSION ? MXF_MISSION : MXF_CHECK;
			_snprintf(detail, sizeof detail, "the map check failed: %s (%s)", mapcheck_reason(r), mapcheck_id(r));
		} else if (!digest_matches(data, size, digest)) {
			reason = MXF_DIGEST;
			strcpy(detail, "its [Digest] is not the one the host's options give");
		} else if (!mapname_ok(name)) {
			reason = MXF_NAME;
			strcpy(detail, "the file name isn't one we save");
		}
	}
	detail[sizeof detail - 1] = 0;

	wchar_t dir[MAX_PATH], path[MAX_PATH], tmp[MAX_PATH];
	if (!reason && (map_find(name, path) < 0 || !game_path_w(MX_MAP_DIR, dir, MAX_PATH) || !game_path_w(MX_FILE_TMP, tmp, MAX_PATH))) {
		reason = MXF_WRITE;
		strcpy(detail, "the game folder's path is too long");
	}
	if (!reason && !CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
		reason = MXF_WRITE;
		strcpy(detail, "the Custom Maps folder could not be made");
	}
	int existed = 0;
	if (!reason) reason = save_tmp(path, tmp, data, size, &existed, detail, sizeof detail);
	int const held = !reason && !existed;   /* tmp holds the bytes */
	free(data);
	EnterCriticalSection(&g_mx);
	int const wanted = x->state == MX_CHECKING && x->id == id;   /* not cancelled meanwhile */
	if (wanted) {
		if (!reason && g_roomHost != x->host) {
			reason = MXF_NO_ROOM;
			strcpy(detail, "we left the room");
		}
		if (held && !reason) reason = save_move(path, tmp, detail, sizeof detail);
		if (held && !reason) list_downloaded(name, sha);
		if (reason) {
			rx_fail(K_MAP, reason, detail);
			g_host.log("map: not saved: %s", detail);
		} else {
			x->state = MX_SAVED;
			x->reason = MXF_NONE;
			_snprintf(x->detail, sizeof x->detail, "%s", existed ? "it was already there" : "saved");
			g_host.log("map: checked and %s: %s%s", existed ? "found already there" : "saved", name,
				info.rules_changed ? " (it changes game rules)" : "");
		}
	}
	LeaveCriticalSection(&g_mx);
	if (held && (!wanted || reason)) DeleteFileW(tmp);
	if (!wanted) g_host.log("map: not saved: the download was cancelled while it was checked");
}

/* The joiner's checks and save of a mode pack: the SHA-256 asked for, modecheck_run, then Custom Modes\<our name>. */
static void rx_check_and_save_mode(void)
{
	mx_rx* const x = &g_rx[K_MODE];
	EnterCriticalSection(&g_mx);
	if (x->state != MX_CHECKING || !x->data) { LeaveCriticalSection(&g_mx); return; }
	uint8_t* data = x->data;   /* ours now: a cancel meanwhile frees nothing we read */
	x->data = NULL;
	free(x->have);
	x->have = NULL;
	unsigned const size = x->size;
	uint8_t want[32];
	char name[MX_NAME];
	memcpy(want, x->want, 32);
	memcpy(name, x->name, MX_NAME);
	uint32_t const id = x->id;
	LeaveCriticalSection(&g_mx);

	int reason = 0;
	char detail[96] = "";
	uint8_t sha[32];
	if (!sha256(data, size, sha) || memcmp(sha, want, 32) != 0) {
		reason = MXF_HASH;
		strcpy(detail, "its SHA-256 is not the one the host's room names");
	} else {
		modecheck_info info;
		memset(&info, 0, sizeof info);
		modecheck_result const r = modecheck_run(data, size, &info);
		if (r != MD_OK) {
			reason = MXF_CHECK;
			_snprintf(detail, sizeof detail, "the mode pack check failed: %s (%s)", modecheck_reason(r), modecheck_id(r));
		}
	}
	detail[sizeof detail - 1] = 0;

	wchar_t dir[MAX_PATH], path[MAX_PATH], tmp[MAX_PATH], wname[MX_NAME + 16];
	_snwprintf(wname, MX_NAME + 16, L"%s\\%S", MX_MODE_DIR, name);   /* our own ASCII name */
	wname[MX_NAME + 15] = 0;
	if (!reason && (!game_path_w(MX_MODE_DIR, dir, MAX_PATH) || !game_path_w(wname, path, MAX_PATH)
		|| !game_path_w(MX_MODE_TMP, tmp, MAX_PATH))) {
		reason = MXF_WRITE;
		strcpy(detail, "the game folder's path is too long");
	}
	if (!reason && !CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
		reason = MXF_WRITE;
		strcpy(detail, "the Custom Modes folder could not be made");
	}
	int existed = 0;
	if (!reason) reason = save_tmp(path, tmp, data, size, &existed, detail, sizeof detail);
	int const held = !reason && !existed;   /* tmp holds the bytes */

	free(data);
	EnterCriticalSection(&g_mx);
	int const wanted = x->state == MX_CHECKING && x->id == id;   /* not cancelled meanwhile */
	if (wanted) {
		if (!reason && g_roomHost != x->host) {
			reason = MXF_NO_ROOM;
			strcpy(detail, "we left the room");
		}
		if (held && !reason) reason = save_move(path, tmp, detail, sizeof detail);
		if (reason) {
			rx_fail(K_MODE, reason, detail);
			g_host.log("mode: not saved: %s", detail);
		} else {
			x->state = MX_SAVED;
			x->reason = MXF_NONE;
			_snprintf(x->detail, sizeof x->detail, "%s", existed ? "it was already there" : "saved");
			g_host.log("mode: checked and %s: %s", existed ? "found already there" : "saved", name);
		}
	}
	LeaveCriticalSection(&g_mx);
	if (held && (!wanted || reason)) DeleteFileW(tmp);
	if (!wanted) g_host.log("mode: not saved: the download was cancelled while it was checked");
}

static mx_out g_out[K_N * MX_MAX_TX * MX_BURST + 8];   /* the worker's alone */

/* One pass of the worker: what is due now is sent, a finished download is checked and saved. */
static void worker_pass(void)
{
	int n = 0;
	int check[K_N] = { 0 };
	int const paused = mx_pack.pause && mx_pack.pause(0);
	EnterCriticalSection(&g_mx);
	/* Read under the lock: a packet handled while we waited for it sets heardAt, and a time from before that would make
	   now - heardAt wrap to 49 days, so the transfer would stop as "no answer". */
	DWORD const now = GetTickCount();
	for (int k = 0; k < K_N; k++) {
		mx_file const* const file = &g_file[k];
		/* host: offers and chunks */
		for (int i = 0; i < MX_MAX_TX; i++) {
			mx_tx* t = &g_tx[k][i];
			if (!t->used) continue;
			if (!file->data || now - t->heardAt > MX_QUIET_MS || now - t->startedAt > MX_GIVE_UP_MS
				|| !joiner_of_room(t->addr, NULL) || (t->used == 1 && t->offers >= MX_OFFER_TRIES)) {
				t->used = 0;
				event(k, t->addr, 3);
				g_host.log("%s: a transfer to a player stopped (no answer, left the room, or our %s changed)", kname[k], kname[k]);
				continue;
			}
			if (t->used == 1) {
				if (!t->offerAt || now - t->offerAt >= MX_OFFER_MS) {
					uint8_t b[10 + 32];
					put32(b, t->id);
					put32(b + 4, file->length);
					b[8] = MX_CHUNK & 0xFF;
					b[9] = MX_CHUNK >> 8;
					memcpy(b + 10, file->sha, 32);
					g_out[n].addr = t->addr; g_out[n].port = t->port;
					g_out[n].len = build(g_out[n].f, TY(k, T_OFFER), b, sizeof b);
					n++;
					t->offerAt = now ? now : 1;
					t->offers++;
				}
				continue;
			}
			if (paused) { t->progressAt = now; continue; }
			if (now - t->progressAt > (t->rtt * 2.5 > MX_RTO_MS ? t->rtt * 2.5 : MX_RTO_MS)) {   /* lost: from the gap again */
				if (t->sent > t->again) t->again = t->sent;
				if (t->sent > t->next) { t->window = t->window / 2 < MX_WIN_MIN ? MX_WIN_MIN : t->window / 2; t->climbing = 0; }
				t->sent = t->next;
				t->progressAt = now;
			}
			for (int c = 0; c < MX_BURST && t->sent < t->chunks && t->sent < t->next + (unsigned)t->window; c++, t->sent++) {
				t->at[t->sent % MX_WINDOW] = now;
				unsigned const off = t->sent * MX_CHUNK;
				unsigned const len = t->sent + 1 < t->chunks ? MX_CHUNK : file->length - off;
				uint8_t b[8 + MX_CHUNK];
				put32(b, t->id);
				put32(b + 4, t->sent);
				memcpy(b + 8, file->data + off, len);
				g_out[n].addr = t->addr; g_out[n].port = t->port;
				g_out[n].len = build(g_out[n].f, TY(k, T_DATA), b, 8 + (int)len);
				n++;
			}
		}
		/* joiner: asks, acks, time-outs */
		mx_rx* const x = &g_rx[k];
		if (x->state == MX_ASKING) {
			if (now - x->startedAt > MX_ASK_GIVE_UP_MS) {
				rx_fail(k, MXF_NO_ANSWER, "the host didn't answer");
				g_host.log("%s: the host didn't answer our %s request", kname[k], kname[k]);
			} else if (!g_roomHost || g_roomHost != x->host) {
				rx_fail(k, MXF_NO_ROOM, "we left the room");
			} else if (!x->askAt || now - x->askAt >= MX_ASK_MS) {
				uint8_t b[8 + MX_NAME + MX_DIGEST];
				int len;
				put32(b, x->id);
				if (k == K_MAP) {
					put32(b + 4, x->length);
					memcpy(b + 8, x->name, MX_NAME);
					memcpy(b + 8 + MX_NAME, x->digest, MX_DIGEST);
					len = (int)sizeof b;
				} else {
					memcpy(b + 4, x->want, 32);
					len = 4 + 32;
				}
				g_out[n].addr = x->host; g_out[n].port = g_roomHostPort;
				g_out[n].len = build(g_out[n].f, TY(k, T_REQ), b, len);
				n++;
				x->askAt = now ? now : 1;
			}
		} else if (x->state == MX_RECEIVING) {
			if (now - x->heardAt > MX_QUIET_MS || now - x->startedAt > MX_GIVE_UP_MS) {
				rx_fail(k, MXF_NO_ANSWER, "the host stopped sending");
				g_host.log("%s: the host stopped sending the %s", kname[k], kname[k]);
			} else if (!g_roomHost || g_roomHost != x->host) {
				rx_fail(k, MXF_NO_ROOM, "we left the room");
			} else if (now - x->ackAt >= MX_ACK_MS) {
				uint8_t b[9];
				put32(b, x->id);
				put32(b + 4, x->next);
				b[8] = 0;
				g_out[n].addr = x->host; g_out[n].port = x->port;
				g_out[n].len = build(g_out[n].f, TY(k, T_ACK), b, sizeof b);
				n++;
				x->ackAt = now;
			}
		} else if (x->state == MX_CHECKING) {
			check[k] = 1;
		}
	}
	LeaveCriticalSection(&g_mx);
	for (int i = 0; i < n; i++) g_host.send(g_out[i].addr, g_out[i].port, g_out[i].f, g_out[i].len);
	if (check[K_MAP]) rx_check_and_save_map();
	if (check[K_MODE]) rx_check_and_save_mode();
}

static DWORD WINAPI worker(LPVOID unused)
{
	(void)unused;
	for (;;) {
		Sleep(5);
		worker_pass();
	}
}

void mx_init(const mx_host* host)
{
	g_host = *host;
	InitializeCriticalSection(&g_mx);
	g_ready = 1;
	/* The thread starts on first use (not from DllMain): a fetch, or our game advertising a room. */
}

static void start_worker(void)
{
	static volatile LONG started;
	if (InterlockedCompareExchange(&started, 1, 0) == 0) {
		HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
		if (t) CloseHandle(t);
		else started = 0;
	}
}

/* Host, under g_mx: what we serve of this kind is over (another file, or none). */
static void serve_stop(int k)
{
	free(g_file[k].data);
	memset(&g_file[k], 0, sizeof g_file[k]);
	for (int i = 0; i < MX_MAX_TX; i++)
		if (g_tx[k][i].used) { g_tx[k][i].used = 0; event(k, g_tx[k][i].addr, 3); }
}

/* ---- for yrqolnet.c ---- */
void mx_room(uint32_t host, uint16_t hostPort, const uint32_t* joiners, const uint16_t* ports, int n)
{
	if (!g_ready) return;
	if (mx_pack.room) mx_pack.room(host, hostPort, joiners, ports, n);
	if (n > MX_MAX_TX) n = MX_MAX_TX;
	EnterCriticalSection(&g_mx);
	g_roomHost = host;
	g_roomHostPort = hostPort;
	g_nRoomJoiners = n;
	for (int i = 0; i < n; i++) { g_roomJoiners[i].addr = joiners[i]; g_roomJoiners[i].port = ports[i]; }
	if (!n && (g_adv.set || g_madv.set)) {   /* we host no room now: nothing to serve */
		g_adv.set = 0;
		free(g_file[K_MAP].data);
		memset(&g_file[K_MAP], 0, sizeof g_file[K_MAP]);
		g_madv.set = 0;
		free(g_file[K_MODE].data);
		memset(&g_file[K_MODE], 0, sizeof g_file[K_MODE]);
	}
	LeaveCriticalSection(&g_mx);
}

/* Options of 400 bytes or more (7-8 players, long names or a long map description) leave our game as pieces,
 * "BLO1,<id>,<piece>,<pieces>,<up to 360 bytes>" (Phobos RoomOptions.cpp), each sent to every player. They are put
 * back together here from what our own game sends, so the map such a room offers is known as for options in one
 * packet. Only the newest id is kept; a piece repeated (one per player) just
 * replaces itself. Called with g_mx not held. */
#define MX_OPT_PIECES 6     /* RoomOptions.cpp MaxPieces */
#define MX_OPT_PIECE 400    /* the packet's text field */
static struct { int id, count; int have; char piece[MX_OPT_PIECES][MX_OPT_PIECE]; int plen[MX_OPT_PIECES]; } g_opt = { -1 };
static void options_parse(const char* text, int len);

static int opt_field(const char** at, const char* end, int max, int* out)
{
	int v = 0, digits = 0;
	while (*at < end && **at >= '0' && **at <= '9' && digits < 4) { v = v * 10 + (**at - '0'); (*at)++; digits++; }
	if (!digits || *at >= end || **at != ',' || v > max) return 0;
	(*at)++;
	*out = v;
	return 1;
}

static void options_piece(const char* text, int n)
{
	const char* at = text + 5;
	const char* const end = text + n;
	int id, piece, count;
	if (!opt_field(&at, end, 999, &id) || !opt_field(&at, end, MX_OPT_PIECES - 1, &piece)
		|| !opt_field(&at, end, MX_OPT_PIECES, &count) || count < 1 || piece >= count || at >= end) return;
	int const pl = (int)(end - at);
	if (pl >= MX_OPT_PIECE) return;
	static char whole[MX_OPT_PIECES * MX_OPT_PIECE];
	int wl = 0;
	EnterCriticalSection(&g_mx);
	if (g_opt.id != id || g_opt.count != count) { g_opt.id = id; g_opt.count = count; g_opt.have = 0; }
	memcpy(g_opt.piece[piece], at, pl);
	g_opt.plen[piece] = pl;
	g_opt.have |= 1 << piece;
	if (g_opt.have == (1 << count) - 1)
		for (int i = 0; i < count; i++) { memcpy(whole + wl, g_opt.piece[i], g_opt.plen[i]); wl += g_opt.plen[i]; }
	LeaveCriticalSection(&g_mx);
	if (wl) options_parse(whole, wl);   /* every repeat of the last piece parses again: same map, nothing changes */
}

void mx_options_sent(const char* text, int len)
{
	if (!g_ready || len <= 0) return;
	const char* end = (const char*)memchr(text, 0, len);
	int const n = end ? (int)(end - text) : len;
	if (n > 5 && !memcmp(text, "BLO1,", 5)) { options_piece(text, n); return; }
	options_parse(text, n);
}

static void options_parse(const char* text, int n)
{
	if (n <= 0 || text[0] < '0' || text[0] > '9') return;   /* K0, A1, P... are not the options */
	const char* colon = (const char*)memchr(text, ':', n);
	if (!colon) return;
	/* the last four fields before the first ':': official, length, file, digest */
	const char* f[4];
	const char* p = colon;
	int k = 4;
	const char* fieldEnd[4];
	const char* e = colon;
	while (k > 0 && p > text) {
		p--;
		if (*p == ',') { k--; f[k] = p + 1; fieldEnd[k] = e; e = p; }
	}
	if (k) return;
	char name[MX_NAME], digest[MX_DIGEST];
	int const nl = (int)(fieldEnd[2] - f[2]), dl = (int)(fieldEnd[3] - f[3]);
	if (nl <= 0 || nl >= MX_NAME || dl <= 0 || dl >= MX_DIGEST) return;
	memcpy(name, f[2], nl);
	name[nl] = 0;
	memcpy(digest, f[3], dl);
	digest[dl] = 0;
	unsigned const length = (unsigned)strtoul(f[1], NULL, 10);
	EnterCriticalSection(&g_mx);
	if (!g_adv.set || strcmp(g_adv.name, name) || strcmp(g_adv.digest, digest) || g_adv.length != length) {
		memcpy(g_adv.name, name, MX_NAME);
		memcpy(g_adv.digest, digest, MX_DIGEST);
		g_adv.length = length;
		g_adv.set = 1;
		for (int i = 0; i < MX_MAX_TX; i++)   /* another map: what was on its way is over */
			if (g_tx[K_MAP][i].used) { g_tx[K_MAP][i].used = 0; event(K_MAP, g_tx[K_MAP][i].addr, 3); }
		/* a custom map no joiner can download (its file name is not one a joiner saves): the host is told when it
		   picks it, before anyone asks (address 0); a joiner of ours never asks for such a name */
		if (nl > 4 && !_stricmp(name + nl - 4, ".yrm") && !mapname_ok(name)) event(K_MAP, 0, 4);
	}
	LeaveCriticalSection(&g_mx);
	start_worker();
}

/* ---- for our Phobos ---- */
/* A file of that name is already in the game folder or in Custom Maps. The game asks for a map only when it found none of that name and
   digest, so such a file is another map: the download could never be saved (never over a file), so it isn't asked for. */
static int taken(const char* name)
{
	wchar_t path[MAX_PATH];
	return map_find(name, path) > 0;
}

/* The joiner's player asked for the host's map: the file name, digest and length the host's options give, and the
   SHA-256 (32 bytes) its room text names for that file (BLF1; NULL = none came: no offer is then taken). 0 = asking,
   -1 = no room host, -2 = the name is not one we save, -3 = over MC_MAX_SIZE, -4 = a file of that name is already
   in the game folder or in Custom Maps. */
__declspec(dllexport) int __cdecl YRQoL_Net_MapFetch(const char* name, const char* digest, unsigned length, const unsigned char* sha)
{
	if (!g_ready || !name || !digest) return -1;
	int r = 0;
	mx_rx* const x = &g_rx[K_MAP];
	EnterCriticalSection(&g_mx);
	free(x->data);
	free(x->have);
	memset(x, 0, sizeof *x);
	strncpy(x->name, name, MX_NAME - 1);
	strncpy(x->digest, digest, MX_DIGEST - 1);
	x->length = length;
	if (sha) { memcpy(x->want, sha, 32); x->wantSet = 1; }
	if (!g_roomHost) { r = -1; rx_fail(K_MAP, MXF_NO_ROOM, "not in a room"); }
	else if (!mapname_ok(x->name)) { r = -2; rx_fail(K_MAP, MXF_NAME, "the file name isn't one we save"); }
	else if (length > MC_MAX_SIZE) { r = -3; rx_fail(K_MAP, MXF_TOO_BIG, "the map is over 3 MB"); }
	else if (taken(x->name)) { r = -4; rx_fail(K_MAP, MXF_TAKEN, "a file of that name is already in the game folder"); }
	else {
		x->state = MX_ASKING;
		x->host = g_roomHost;
		x->port = g_roomHostPort;
		x->id = (GetTickCount() * 2654435761u) ^ (uint32_t)GetCurrentProcessId() ^ 0x4D50u;
		x->startedAt = GetTickCount();
		g_host.log("map: asking the host for %s (%u bytes)", x->name, length);
	}
	LeaveCriticalSection(&g_mx);
	start_worker();
	return r;
}

/* The joiner's player asked for the host's mode pack: its SHA-256 (32 bytes, from the host's room text). 0 = asking,
   -1 = no room host. */
__declspec(dllexport) int __cdecl YRQoL_Net_ModeFetch(const unsigned char* sha)
{
	if (!g_ready || !sha) return -1;
	int r = 0;
	mx_rx* const x = &g_rx[K_MODE];
	EnterCriticalSection(&g_mx);
	free(x->data);
	free(x->have);
	memset(x, 0, sizeof *x);
	memcpy(x->want, sha, 32);
	x->wantSet = 1;
	mode_file_name(sha, x->name);
	if (!g_roomHost) { r = -1; rx_fail(K_MODE, MXF_NO_ROOM, "not in a room"); }
	else {
		x->state = MX_ASKING;
		x->host = g_roomHost;
		x->port = g_roomHostPort;
		x->id = (GetTickCount() * 2654435761u) ^ (uint32_t)GetCurrentProcessId() ^ 0x4D44u;
		x->startedAt = GetTickCount();
		g_host.log("mode: asking the host for its mode pack (%s)", x->name);
	}
	LeaveCriticalSection(&g_mx);
	start_worker();
	return r;
}

static int fetch_state(int k, unsigned* got, unsigned* total, int* reason, char* saved, int size)
{
	if (!g_ready) return MX_IDLE;
	mx_rx* const x = &g_rx[k];
	EnterCriticalSection(&g_mx);
	int const s = x->state;
	if (got) *got = x->state == MX_RECEIVING ? x->got * MX_CHUNK : x->state >= MX_CHECKING ? x->size : 0;
	if (got && total && *got > x->length) *got = x->length;
	if (total) *total = x->length;
	if (reason) *reason = x->reason;
	if (saved && size > 0) {
		saved[0] = 0;
		if (s == MX_SAVED) strncpy(saved, x->name, size - 1), saved[size - 1] = 0;
	}
	LeaveCriticalSection(&g_mx);
	return s;
}

static void fetch_cancel(int k)
{
	if (!g_ready) return;
	uint32_t host = 0, id = 0;
	uint16_t port = 0;
	mx_rx* const x = &g_rx[k];
	EnterCriticalSection(&g_mx);
	if (x->state == MX_ASKING || x->state == MX_RECEIVING) { host = x->host; id = x->id; port = x->port; }
	free(x->data);
	free(x->have);
	memset(x, 0, sizeof *x);
	LeaveCriticalSection(&g_mx);
	if (host) {
		uint8_t b[4];
		put32(b, id);
		send_now(host, port, TY(k, T_CANCEL), b, 4);
	}
}

static int serve_event(int k, unsigned* addr)
{
	int kind = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_mx);
	if (g_nevents[k]) {
		kind = g_events[k][0].kind;
		if (addr) *addr = g_events[k][0].addr;
		memmove(&g_events[k][0], &g_events[k][1], sizeof g_events[k][0] * (size_t)(--g_nevents[k]));
	}
	LeaveCriticalSection(&g_mx);
	return kind;
}

/* The joiner's download: MX_IDLE .. MX_FAILED; *got / *total = bytes; reason = MXF_*; saved = the file's name once
   MX_SAVED. */
__declspec(dllexport) int __cdecl YRQoL_Net_MapState(unsigned* got, unsigned* total, int* reason, char* saved, int size)
{
	return fetch_state(K_MAP, got, total, reason, saved, size);
}

/* The same for the mode pack; *total is 0 until the host's offer; saved = the file name in Custom Modes. */
__declspec(dllexport) int __cdecl YRQoL_Net_ModeState(unsigned* got, unsigned* total, int* reason, char* saved, int size)
{
	return fetch_state(K_MODE, got, total, reason, saved, size);
}

/* This PC has the Terrain Expansion (mod/launcher/terrainpack.h): the check of a downloaded map takes its tiles too. */
static int g_expansion;
__declspec(dllexport) void __cdecl YRQoL_Net_TerrainPack(int have)
{
	mc_terrain_pack = g_expansion = have != 0;
}

/* Before a download: the tiles of the terrain pack the room plays the map with (six, mapcheck.h's order), for the check of
   that map. NULL = the Terrain Expansion's when it is here, else the game's own. */
__declspec(dllexport) void __cdecl YRQoL_Net_TerrainPackTiles(const long* tiles)
{
	EnterCriticalSection(&g_mx);
	for (int k = 0; k < 6; k++) mc_pack_tiles[k] = tiles ? tiles[k] : 0;
	mc_pack_read = tiles != NULL;
	mc_terrain_pack = tiles || g_expansion;
	LeaveCriticalSection(&g_mx);
}

/* The joiner hasn't the terrain the host's map needs: tell the host, whose chat names the player. */
__declspec(dllexport) void __cdecl YRQoL_Net_MapLacksTerrain(void)
{
	if (!g_ready) return;
	EnterCriticalSection(&g_mx);
	uint32_t const host = g_roomHost;
	uint16_t const port = g_roomHostPort;
	LeaveCriticalSection(&g_mx);
	if (host && port) send_now(host, port, TY(K_MAP, T_LACKS), NULL, 0);
}

/* The joiner left the room, the host picked another map, or the player stopped it. */
__declspec(dllexport) void __cdecl YRQoL_Net_MapCancel(void)
{
	fetch_cancel(K_MAP);
}

/* The same for the mode pack. */
__declspec(dllexport) void __cdecl YRQoL_Net_ModeCancel(void)
{
	fetch_cancel(K_MODE);
}

/* Host: the next thing that happened to a transfer (1 started, 2 the player has it all, 3 stopped) and to whom
   (the address as the game knows it). 0 = nothing new. */
__declspec(dllexport) int __cdecl YRQoL_Net_MapServeEvent(unsigned* addr)
{
	return serve_event(K_MAP, addr);
}

/* The same for the mode pack. */
__declspec(dllexport) int __cdecl YRQoL_Net_ModeServeEvent(unsigned* addr)
{
	return serve_event(K_MODE, addr);
}

/* Host: our room's options name a custom mode pack (CustomModes.cpp, as it sends the room text naming it): its SHA-256
   (32 bytes) and the full path of the file our game loaded it from. sha NULL = the options name no pack. Only this
   pack is served, read from that path, and only while its bytes hash to that SHA-256. Another pack (or none) ends the
   mode transfers on their way. */
__declspec(dllexport) void __cdecl YRQoL_Net_ModeAdvertise(const unsigned char* sha, const wchar_t* path)
{
	if (!g_ready) return;
	int const on = sha && path && path[0] && wcslen(path) < MAX_PATH;
	EnterCriticalSection(&g_mx);
	int const same = on ? g_madv.set && !memcmp(g_madv.sha, sha, 32) && !wcscmp(g_madv.path, path) : !g_madv.set;
	if (!same) {
		memset(&g_madv, 0, sizeof g_madv);
		if (on) {
			memcpy(g_madv.sha, sha, 32);
			wcscpy(g_madv.path, path);
			g_madv.set = 1;
		}
		serve_stop(K_MODE);
		g_host.log(on ? "mode: our room names a mode pack of ours: we may serve it" : "mode: our room names no mode pack");
	}
	LeaveCriticalSection(&g_mx);
	if (on) start_worker();
}
