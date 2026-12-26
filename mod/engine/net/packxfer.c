/*
 * Battle Lab: a terrain pack travels from a room's host to a joiner that lacks it (notes
 * in docs/MULTIPLAYER-ONLINE.md "Terrain pack download in the room").
 *
 * Like the map and the mode pack (mapxfer.c) it runs before Start, only when the player asks for it, on the room's own
 * path. A pack is 70-80 MB where a map has 3 at most, so everything else is its own:
 *   - the joiner pulls: it asks for the chunks it lacks, so a cut-off download goes on where it stopped;
 *   - it asks for no more than the way takes (see "the pace"): the room's own packets must not wait behind the pack;
 *   - the bytes go to disk as they come, on our worker thread, never on the game's;
 *   - the pack is known by its id (packstore.h), which the host's room text names (Phobos TerrainPack.cpp, BLT1). The
 *     host's list of files is taken only when that id comes out of it, and each file only with the SHA-256 in that list.
 *
 * Datagrams: mapxfer.c's frame, kind 2 (type byte 0x20 | type). Little-endian.
 *   REQ    joiner -> host   id, the pack's id (32), 1 for Terrain Expansion 2.02a else 0. Repeated until OFFER or REFUSE.
 *   OFFER  host -> joiner   id, chunk size (u16), files (u8), then per file: size (u32), SHA-256, name's length (u8), name
 *                           (UTF-8); in the order the game reads them. Chunks are numbered through all files, each file
 *                           beginning with a chunk of its own.
 *   WAIT   host -> joiner   id: "I have it, and am still reading it".
 *   GET    joiner -> host   id, first chunk, a map of 256 bits: the chunks wanted from there on. An empty map: "still here".
 *   DATA   host -> joiner   id, chunk, its bytes.
 *   DONE   joiner -> host   id. CANCEL joiner -> host id. REFUSE host -> joiner id, reason.
 *
 * What a datagram can make us do:
 *   - The host serves only the pack our own Phobos named (YRQoL_Net_PackAdvertise), from the path it gave, and only when the
 *     files there still give that id; the files stay open against writing while they are served. Only players in the room we
 *     host get an answer (at the port they asked from: see px_send_cb in yrqolnet.c), PX_RATE bytes a second at most for all of
 *     them together.
 *   - The joiner takes these datagrams only from its room's host, address and port, and only while its player has asked.
 *     Names of files must keep to pack_name_ok; sizes together to PX_MAX_BYTES. The files are written in a folder of our own
 *     (Custom Maps\Terrain Packs\<id>.part, a name no list of packs takes). Complete, each file's SHA-256 is checked, then
 *     the pack read whole by packread.h (the launcher's Import and the game's start use it too), then the folder gets
 *     its name; 2.02a, known by its SHA-256, goes to Custom Maps\expandmd06.mix. Nothing is ever replaced. A pack whose bytes
 *     are wrong is deleted; one that was cut off or stopped stays for the next try (one at a time).
 *
 * The pace: a window of chunks asked for and not here yet. A chunk that took longer than the quickest did lately waited in a
 * queue: the window grows by up to PX_GROW chunks a round while that wait is under PX_QUEUE_MS and gives them back above it
 * (as LEDBAT, RFC 6817, does it). A share of the window must not depend on the wait: a busy Wi-Fi makes every chunk late
 * whatever we send, and a window that shrinks for it ends at nothing (two real PCs: 173 s for a pack, not 28).
 *   - Several players: the host says with each chunk how much that player got lately, against the average. Who got more gives
 *     some of it up while chunks wait, who got less takes some more, so all end with the same share, whoever began first.
 *   - "The quickest" must be the way without a queue, or the wait it hides comes on top. So the host sends nothing for
 *     PX_PAUSE_MS when a player's download begins and every PX_PAUSE_EVERY_MS after that: the queue runs dry, and the next chunks
 *     show everybody the way itself. mapxfer.c keeps the same pauses (px_pause).
 *   - A chunk says how long the host held it back (a pause, other players' turns): that is no queue on the way.
 *
 * Threads: datagrams come in on the game's thread (LAN, host), a reader's of our own (LAN, joiner) or the online layer's; they only touch what g_px guards. The files are
 * the worker's alone.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "packxfer.h"
#include "../../launcher/packstore.h"
#include "../../launcher/packread.h"
#include "../../launcher/terrainpack.h"

#define PX_CHUNK 1024u
#define PX_MAX_BYTES (200u * 1024 * 1024)   /* a whole pack; the biggest known has 79 MB */
#define PX_MAX_CHUNKS (PX_MAX_BYTES / PX_CHUNK + PACKSTORE_FILES)
#define PX_NAME 64                 /* a file name's UTF-8 bytes and the NUL: eight of them fit one datagram */
#define PX_TX 8                    /* players served at once */
#define PX_QUEUE 1024              /* chunks one player can have asked for and not been sent yet */
#define PX_RATE (8u * 1024 * 1024) /* bytes a second, all players together */
#define PX_PASS 256                /* chunks sent in one pass of the worker at most */
#define PX_GET 256                 /* chunks one GET can ask for */
#define PX_AHEAD 4096u             /* how far past the lowest missing chunk we ask */
#define PX_WIN_MIN 2.0
#define PX_WIN_MAX 512.0
#define PX_QUEUE_MS 100.0
#define PX_GROW 8.0                /* chunks a round the window grows (a small one fewer: PX_GROW_MIN and an eighth of itself), less
                                    * the longer chunks wait: none at PX_QUEUE_MS, fewer past it */
#define PX_GROW_MIN 1.0
#define PX_LEVEL 0.25              /* the part of the distance to the average share that a player makes up in a round */
#define PX_SHARE_MS 1000.0         /* who got how much: over about that long */
#define PX_PAUSE_MS 250
#define PX_PAUSE_EVERY_MS 20000
#define PX_BASE_MS 25000           /* the quickest of this time and the one before: each has a pause in it */
#define PX_NOW_MS 150               /* the wait now = the quickest of this time and the one before: a game that reads its socket
                                    * only now and then makes some chunks late, a queue all of them */
#define PX_DATA_HDR 11             /* DATA: the id, the chunk's number, how long the host held it (ms), the player's share (64 = the average) */
#define PX_ASK_MS 500
#define PX_ASK_GIVE_UP_MS 8000     /* no answer to a REQ, WAITs not counted */
#define PX_QUIET_MS 12000
#define PX_STILL_MS 1000
#define PX_SAVE_MS 5000            /* how often we note what is on disk */
#define PX_NEW_ID_MS 1000

enum { P_REQ = 1, P_OFFER, P_DATA, P_DONE, P_REFUSE, P_CANCEL, P_WAIT, P_GET };
#define PTY(t) (MX_PACK_KIND << 4 | (t))
enum { PXR_CHANGED = 1, PXR_CANT = 2, PXR_TOO_BIG = 3, PXR_BUSY = 4 };                          /* as mapxfer.c's MXR_* */
enum { PX_IDLE = 0, PX_ASKING, PX_RECEIVING, PX_CHECKING, PX_SAVED, PX_FAILED };                /* as MX_* */
enum { PXF_NONE = 0, PXF_NO_ANSWER = 1, PXF_REFUSED = 2, PXF_TOO_BIG = 3, PXF_SIZE = 4, PXF_HASH = 5, PXF_CHECK = 6,
	PXF_NAME = 8, PXF_TAKEN = 9, PXF_WRITE = 10, PXF_NO_ROOM = 11, PXF_CANT = 13, PXF_DISK_FULL = 17 };   /* as MXF_*; 17 is ours */

#ifndef PX_NOW   /* a test has its own clock */
static double px_now(void)   /* milliseconds, finer than GetTickCount's 16 */
{
	static LARGE_INTEGER f;
	LARGE_INTEGER t;
	if (!f.QuadPart) QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&t);
	return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
#define PX_NOW px_now
#endif

typedef struct {
	int files;
	wchar_t name[PACKSTORE_FILES][PX_NAME];
	char name8[PACKSTORE_FILES][PX_NAME];
	uint32_t size[PACKSTORE_FILES], first[PACKSTORE_FILES];   /* first: its first chunk's number */
	uint8_t sha[PACKSTORE_FILES][32];
	uint32_t chunks;
	uint64_t bytes;
} px_list;

static mx_host g_net;
static CRITICAL_SECTION g_px;
static int g_pxReady;
static uint32_t g_hostAddr;
static uint16_t g_hostPort;
static uint32_t g_players[PX_TX];
static int g_nplayers;

/* Host: what our Phobos named; what the worker made of it; the players it goes to. */
static struct { int set, classic, asked; unsigned gen; uint8_t id[32]; wchar_t path[MAX_PATH]; } g_named;
static struct { unsigned gen; int ready, refuse; px_list list; uint8_t offer[1024]; int offerLen; } g_serve;
static HANDLE g_serveFile[PACKSTORE_FILES];   /* the worker's */
typedef struct {
	int used;
	uint32_t addr, id;
	uint16_t port;
	double heard;
	uint32_t want[PX_QUEUE];
	double when[PX_QUEUE];     /* asked for then */
	unsigned head, tail;
	double lately;             /* chunks sent, the older the less they count (PX_SHARE_MS) */
} px_tx;
static px_tx g_to[PX_TX];
static double g_pauseTill, g_pauseNext, g_pauseRate;   /* g_pauseRate: chunks a ms that went out before it */
static struct { uint32_t addr; double at; } g_began[PX_TX * 2];
static struct { uint32_t addr; int kind; } g_ev[16];
static int g_nev;

/* Joiner: the one pack we fetch. */
typedef struct { uint32_t index; double at; uint8_t used, tries; } px_slot;
typedef struct { uint32_t index, len; uint8_t d[PX_CHUNK]; } px_part;
static struct {
	int state, reason, classic;
	unsigned gen;                        /* another fetch (or none): what the worker holds for the last one is over */
	uint32_t host, id;
	uint16_t port;
	uint8_t want[32];
	char detail[96];
	px_list list;
	int opened;                          /* the worker has the files ready, and what was there already is in have */
	uint8_t* have;                       /* a bit per chunk */
	uint32_t got, low;                   /* how many; the lowest one missing */
	uint64_t gotBytes;
	px_slot slot[PX_AHEAD];              /* chunk n in slot n % PX_AHEAD */
	uint32_t next;                       /* the next one never asked for */
	int flying;
	px_part* in;                         /* arrived, not on disk yet */
	int nin;
	double window, rtt, rttVar, queued, base[2], baseAt, near_[2], nearAt, cutAt;
	int climbing;                        /* no loss and no queue yet: the window doubles */
	double askAt, askFrom, heard, saidAt;
} g_get;
#define PX_IN 1024                       /* twice the window: what flies always has room */

/* The worker's: the files of the fetch gen. */
static struct {
	int open, classic;
	unsigned gen;
	px_list list;
	HANDLE file[PACKSTORE_FILES];
	wchar_t dir[MAX_PATH];
	uint8_t id[32];
	uint8_t* done;                       /* a bit per chunk: on disk */
	double savedAt;
	int dirty, bad;
} g_disk;

#define BIT(m, i) ((m)[(i) >> 3] >> ((i) & 7) & 1)
#define SETBIT(m, i) ((m)[(i) >> 3] |= (uint8_t)(1 << ((i) & 7)))

static void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void px_send(uint32_t addr, uint16_t port, int type, const void* body, int len)
{
	uint8_t f[PX_CHUNK + 64];
	g_net.send(addr, port, f, mx_frame(f, PTY(type), body, len));
}

int px_from_joiner(int type) { return type == P_REQ || type == P_GET || type == P_DONE || type == P_CANCEL; }

static void px_send_id(uint32_t addr, uint16_t port, int type, uint32_t id)
{
	uint8_t b[4];
	put32(b, id);
	px_send(addr, port, type, b, 4);
}

/* ---- the list of files ---- */
/* A file name from the wire that we make a file of: one folder's name for a file, ending in .mix. */
static int pack_name_ok(const wchar_t* n)
{
	static const wchar_t* const dev[] = { L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$" };
	size_t const len = wcslen(n), stem = wcscspn(n, L".");
	if (len < 5 || len >= PX_NAME || _wcsicmp(n + len - 4, L".mix") || n[0] == L' ' || n[0] == L'.' || wcsstr(n, L"..")) return 0;
	for (size_t i = 0; i < len; i++) if (n[i] < 32 || n[i] == 127 || wcschr(L"\\/:*?\"<>|", n[i])) return 0;
	size_t s = stem;   /* Windows drops spaces before the dot when it looks for a device */
	while (s && n[s - 1] == L' ') s--;
	for (int i = 0; i < 6; i++) if (s == wcslen(dev[i]) && !_wcsnicmp(n, dev[i], s)) return 0;
	if (s == 4 && (!_wcsnicmp(n, L"COM", 3) || !_wcsnicmp(n, L"LPT", 3))
		&& ((n[3] >= L'0' && n[3] <= L'9') || n[3] == 0xB9 || n[3] == 0xB2 || n[3] == 0xB3)) return 0;
	return 1;
}

static void list_count(px_list* l)
{
	l->chunks = 0;
	l->bytes = 0;
	for (int i = 0; i < l->files; i++) {
		l->first[i] = l->chunks;
		l->chunks += (l->size[i] + PX_CHUNK - 1) / PX_CHUNK;
		l->bytes += l->size[i];
	}
}

/* Is this the pack of that id? */
static int list_is(const px_list* l, const uint8_t id[32], int classic)
{
	const wchar_t* names[PACKSTORE_FILES];
	wchar_t got[PACKSTORE_ID], want[PACKSTORE_ID];
	if (classic) return l->files == 1 && l->size[0] == TERRAINPACK_SIZE && !_wcsicmp(l->name[0], TERRAINPACK_FILE) && !memcmp(l->sha[0], id, 32);
	for (int i = 0; i < l->files; i++) names[i] = l->name[i];
	if (!packstore_id_of(names, l->sha, l->files, got)) return 0;
	for (int i = 0; i < 32; i++) swprintf_s(want + 2 * i, PACKSTORE_ID - 2 * i, L"%02x", id[i]);
	return !wcscmp(got, want);
}

/* Which file a chunk is of, where in it, how long. */
static int list_chunk(const px_list* l, uint32_t index, uint32_t* offset, uint32_t* len)
{
	int f = l->files - 1;
	while (f > 0 && index < l->first[f]) f--;
	*offset = (index - l->first[f]) * PX_CHUNK;
	*len = l->size[f] - *offset < PX_CHUNK ? l->size[f] - *offset : PX_CHUNK;
	return f;
}

/* ---- host ---- */
static int player(uint32_t addr)   /* under g_px, as the next ones */
{
	for (int i = 0; i < g_nplayers; i++) if (g_players[i] == addr) return 1;
	return 0;
}

static void px_event(uint32_t addr, int kind)
{
	if (g_nev == 16) return;
	g_ev[g_nev].addr = addr;
	g_ev[g_nev++].kind = kind;
}

static px_tx* tx_of(uint32_t addr)
{
	for (int i = 0; i < PX_TX; i++) if (g_to[i].used && g_to[i].addr == addr) return &g_to[i];
	return NULL;
}

/* Under g_px. */
static void pause_now(double now)
{
	if (now >= g_pauseTill + PX_PAUSE_MS) {
		g_pauseRate = 0;
		for (int i = 0; i < PX_TX; i++) if (g_to[i].used) g_pauseRate += g_to[i].lately / PX_SHARE_MS;
	}
	g_pauseTill = now + PX_PAUSE_MS;
	g_pauseNext = now + PX_PAUSE_EVERY_MS;
}

/* The host's pauses, for mapxfer.c: is one on? begin: a map or a mode starts to go to a player (a pause only when a pack
 * goes out beside it: alone it has the way to itself); then the answer is whether one does. */
static int px_pause(int begin)
{
	EnterCriticalSection(&g_px);
	int some = 0;
	for (int i = 0; i < PX_TX; i++) some |= g_to[i].used;
	if (begin && some) pause_now(PX_NOW());
	int const yes = some && (begin || PX_NOW() < g_pauseTill);
	LeaveCriticalSection(&g_px);
	return yes;
}

/* One new transfer a second per player: a modified game can't flood the room's chat with them. */
static int too_soon(uint32_t addr)
{
	double const now = PX_NOW();
	int slot = 0;
	for (int i = 0; i < PX_TX * 2; i++) {
		if (g_began[i].addr == addr) { slot = i; if (g_began[i].at && now - g_began[i].at < PX_NEW_ID_MS) return 1; break; }
		if (g_began[i].at < g_began[slot].at) slot = i;
	}
	g_began[slot].addr = addr;
	g_began[slot].at = now;
	return 0;
}

static void serve_drop(void)
{
	for (int i = 0; i < PX_TX; i++) if (g_to[i].used) { g_to[i].used = 0; px_event(g_to[i].addr, 3); }
}

static void on_req(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 4 + 32 + 1) return;
	uint32_t const id = get32(b);
	int refuse = 0, wait = 0, len = 0;
	uint8_t offer[1024];
	EnterCriticalSection(&g_px);
	/* The answers go to the port the request came from: online the room's own, on a LAN the joiner's socket for this. */
	if (!player(from)) refuse = -1;
	else if (!g_named.set || memcmp(b + 4, g_named.id, 32) || (b[36] != 0) != g_named.classic) refuse = PXR_CHANGED;
	else if (g_serve.gen != g_named.gen) { g_named.asked = 1; wait = 1; }
	else if (!g_serve.ready) refuse = g_serve.refuse;
	else {
		px_tx* t = tx_of(from);
		if (!t || t->id != id) {
			if (too_soon(from)) refuse = -1;   /* no answer: it asks again */
			else {
				if (t) { t->used = 0; px_event(from, 3); }
				for (int i = 0; i < PX_TX && !(t && !t->used); i++) t = g_to[i].used ? NULL : &g_to[i];
				if (!t || t->used) refuse = PXR_BUSY;
				else {
					memset(t, 0, sizeof *t);
					t->used = 1;
					t->addr = from;
					t->port = port;
					t->id = id;
					pause_now(PX_NOW());
					px_event(from, 1);
					g_net.log("pack: sending our terrain pack (%u KB) to a player of our room", (unsigned)(g_serve.list.bytes / 1024));
				}
			}
		}
		if (!refuse) {
			t->heard = PX_NOW();
			memcpy(offer, g_serve.offer, g_serve.offerLen);
			put32(offer, id);
			len = g_serve.offerLen;
		}
	}
	LeaveCriticalSection(&g_px);
	if (len) px_send(from, port, P_OFFER, offer, len);
	else if (wait) px_send_id(from, port, P_WAIT, id);
	else if (refuse > 0) {
		uint8_t r[5];
		put32(r, id);
		r[4] = (uint8_t)refuse;
		px_send(from, port, P_REFUSE, r, 5);
	}
}

static void on_get(uint32_t from, const uint8_t* b, int n)
{
	if (n != 8 + PX_GET / 8) return;
	uint32_t const start = get32(b + 4);
	EnterCriticalSection(&g_px);
	px_tx* const t = tx_of(from);
	if (t && t->id == get32(b)) {
		t->heard = PX_NOW();
		for (uint32_t i = 0; i < PX_GET; i++)
			if (BIT(b + 8, i) && start < g_serve.list.chunks && i < g_serve.list.chunks - start && t->head - t->tail < PX_QUEUE) {
				t->when[t->head % PX_QUEUE] = t->heard;
				t->want[t->head++ % PX_QUEUE] = start + i;
			}
	}
	LeaveCriticalSection(&g_px);
}

static void on_end(uint32_t from, const uint8_t* b, int n, int kind)
{
	if (n != 4) return;
	EnterCriticalSection(&g_px);
	px_tx* const t = tx_of(from);
	if (t && t->id == get32(b)) {
		t->used = 0;
		px_event(from, kind);
		g_net.log(kind == 2 ? "pack: the player has all of it" : "pack: the player stopped the download");
	}
	LeaveCriticalSection(&g_px);
}

/* The worker: the pack our Phobos named, read and checked, its files kept open. */
static void serve_close(void)
{
	for (int i = 0; i < PACKSTORE_FILES; i++) if (g_serveFile[i]) { CloseHandle(g_serveFile[i]); g_serveFile[i] = NULL; }
}

static int serve_read(const wchar_t* path, const uint8_t id[32], int classic, px_list* l)
{
	wchar_t full[PACKSTORE_FILES][MAX_PATH], pattern[MAX_PATH];
	const wchar_t* order[PACKSTORE_FILES];
	WIN32_FIND_DATAW fd;
	int count = 0;
	memset(l, 0, sizeof *l);
	if (classic) {
		if (wcscpy_s(full[count++], MAX_PATH, path)) return PXR_CANT;
	} else {
		size_t const n = wcslen(path);
		const wchar_t* const sep = n && path[n - 1] == L'\\' ? L"" : L"\\";
		if (_snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%s%s*.mix", path, sep) <= 0) return PXR_CANT;
		HANDLE const h = FindFirstFileW(pattern, &fd);
		if (h == INVALID_HANDLE_VALUE) return PXR_CANT;
		int ok = 1;
		do {
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			ok = count < PACKSTORE_FILES && _snwprintf_s(full[count], MAX_PATH, _TRUNCATE, L"%s%s%s", path, sep, fd.cFileName) > 0;
			count++;
		} while (ok && FindNextFileW(h, &fd));
		FindClose(h);
		if (!ok || !count) return PXR_CANT;
	}
	for (int i = 0; i < count; i++) order[i] = full[i];
	qsort((void*)order, (size_t)count, sizeof *order, packstore_cmp);
	l->files = count;
	for (int i = 0; i < count; i++) {
		LARGE_INTEGER size;
		const wchar_t* const name = classic ? TERRAINPACK_FILE : packstore_base(order[i]);
		HANDLE const h = CreateFileW(order[i], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h == INVALID_HANDLE_VALUE) return PXR_CANT;
		g_serveFile[i] = h;
		if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0) return PXR_CANT;
		if (size.QuadPart > PX_MAX_BYTES) return PXR_TOO_BIG;
		l->size[i] = (uint32_t)size.QuadPart;
		if (!pack_name_ok(name) || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, l->name8[i], PX_NAME, NULL, NULL)
			|| wcscpy_s(l->name[i], PX_NAME, name) || !packstore_file_sha(order[i], l->sha[i])) return PXR_CANT;
	}
	list_count(l);
	if (l->bytes > PX_MAX_BYTES) return PXR_TOO_BIG;
	return list_is(l, id, classic) ? 0 : PXR_CANT;
}

static void serve_prepare(void)
{
	static px_list l;
	wchar_t path[MAX_PATH];
	uint8_t id[32];
	EnterCriticalSection(&g_px);
	int const work = g_named.set && g_named.asked && g_serve.gen != g_named.gen, classic = g_named.classic;
	int const drop = !work && g_serve.gen != g_named.gen;
	unsigned const gen = g_named.gen;
	memcpy(path, g_named.path, sizeof path);
	memcpy(id, g_named.id, 32);
	LeaveCriticalSection(&g_px);
	if (drop) serve_close();   /* another pack, or none: the files are free again */
	if (!work) return;
	serve_close();
	int const refuse = serve_read(path, id, classic, &l);
	if (refuse) {
		serve_close();
		g_net.log("pack: our terrain pack can't be sent (reason %d)", refuse);
	}
	EnterCriticalSection(&g_px);
	g_serve.gen = gen;   /* when it isn't the named one any more, the next pass sees that */
	g_serve.ready = !refuse;
	g_serve.refuse = refuse;
	g_serve.list = l;
	uint8_t* o = g_serve.offer;
	o[4] = PX_CHUNK & 0xFF;
	o[5] = PX_CHUNK >> 8;
	o[6] = (uint8_t)l.files;
	o += 7;
	for (int i = 0; !refuse && i < l.files; i++) {
		size_t const n = strlen(l.name8[i]);
		put32(o, l.size[i]);
		memcpy(o + 4, l.sha[i], 32);
		o[36] = (uint8_t)n;
		memcpy(o + 37, l.name8[i], n);
		o += 37 + n;
	}
	g_serve.offerLen = (int)(o - g_serve.offer);
	LeaveCriticalSection(&g_px);
}

/* The worker: what was asked for goes out, a chunk to each player in turn, within PX_RATE. */
static void serve_pass(void)
{
	static double credit, last;
	static struct { uint32_t addr, id, index; uint16_t port, held; uint8_t share; } out[PX_PASS];
	int n = 0;
	double const now = PX_NOW();
	serve_prepare();
	double const since = last ? now - last : 0, fade = since < PX_SHARE_MS ? 1 - since / PX_SHARE_MS : 0;
	credit += since * PX_RATE / 1000.0;
	last = now;
	if (credit > PX_PASS * (double)PX_CHUNK) credit = PX_PASS * (double)PX_CHUNK;
	EnterCriticalSection(&g_px);
	if (g_serve.gen == g_named.gen && g_serve.ready) {
		for (int i = 0; i < PX_TX; i++) {
			if (g_to[i].used && (PX_NOW() - g_to[i].heard > PX_QUIET_MS || !player(g_to[i].addr))) {
				g_to[i].used = 0;
				px_event(g_to[i].addr, 3);
				g_net.log("pack: a transfer to a player stopped (no answer, or left the room)");
			}
		}
		int some = 0;
		double all = 0;
		for (int i = 0; i < PX_TX; i++) if (g_to[i].used) { some++; all += g_to[i].lately *= fade; }
		if (some && now >= g_pauseNext) pause_now(now);
		int got[PX_TX] = { 0 }, most = PX_PASS;
		/* what was asked for in a pause goes out about as fast as before it, not all at once: that would be a queue again */
		static double after;
		if (now >= g_pauseTill && now < g_pauseTill + 2 * PX_PAUSE_MS && g_pauseRate > 0) {
			after += since * g_pauseRate * 1.5;
			most = after < PX_PASS ? (int)after : PX_PASS;
			after -= most;
		} else after = 0;
		for (int any = now >= g_pauseTill; any && n < most && credit >= PX_CHUNK;) {
			any = 0;
			static int turn;   /* a pass that sends only one chunk or two: the next one goes on with the next player */
			for (int k = 0; k < PX_TX && n < most && credit >= PX_CHUNK; k++) {
				int const i = turn;
				turn = (turn + 1) % PX_TX;
				px_tx* const t = &g_to[i];
				if (!t->used || t->head == t->tail) continue;
				out[n].addr = t->addr;
				out[n].port = t->port;
				out[n].id = t->id;
				double const held = now - t->when[t->tail % PX_QUEUE];
				out[n].held = (uint16_t)(held < 0 ? 0 : held > 65535 ? 65535 : held);
				out[n++].index = t->want[t->tail++ % PX_QUEUE];
				double const share = all > 0 ? t->lately * some / all * 64 : 64;
				out[n - 1].share = (uint8_t)(share > 255 ? 255 : share);
				credit -= PX_CHUNK;
				got[i]++;
				any = 1;
			}
		}
		for (int i = 0; i < PX_TX; i++) if (g_to[i].used) g_to[i].lately += got[i];
	}
	LeaveCriticalSection(&g_px);
	for (int i = 0; i < n; i++) {   /* g_serve.list and the files are only ever changed by this thread */
		uint8_t b[PX_DATA_HDR + PX_CHUNK];
		uint32_t off, len;
		DWORD got = 0;
		OVERLAPPED at;
		int const f = list_chunk(&g_serve.list, out[i].index, &off, &len);
		memset(&at, 0, sizeof at);
		at.Offset = off;
		if (!ReadFile(g_serveFile[f], b + PX_DATA_HDR, len, &got, &at) || got != len) continue;   /* it asks again */
		put32(b, out[i].id);
		put32(b + 4, out[i].index);
		memcpy(b + 8, &out[i].held, 2);
		b[10] = out[i].share;
		px_send(out[i].addr, out[i].port, P_DATA, b, PX_DATA_HDR + (int)len);
	}
}

/* ---- joiner ---- */
static int from_host(uint32_t from, uint16_t port, uint32_t id)   /* under g_px, as the next ones */
{
	return g_get.host == from && g_hostAddr == from && g_hostPort && port == g_hostPort && g_get.id == id;
}

static void get_free(void)
{
	free(g_get.have);
	free(g_get.in);
	g_get.have = NULL;
	g_get.in = NULL;
	g_get.nin = 0;
}

static void get_fail(int reason, const char* detail)
{
	get_free();
	g_get.state = PX_FAILED;
	g_get.reason = reason;
	g_get.gen++;   /* the worker closes the files; what is on disk stays for the next try */
	_snprintf_s(g_get.detail, sizeof g_get.detail, _TRUNCATE, "%s", detail);
	g_net.log("pack: %s", g_get.detail);
}

/* The host's list; 0 = fine, else PXF_*. */
static int offer_read(const uint8_t* b, int n, px_list* l)
{
	const uint8_t* p = b + 7;
	const uint8_t* const end = b + n;
	memset(l, 0, sizeof *l);
	if (n < 7 || (b[4] | b[5] << 8) != PX_CHUNK || b[6] < 1 || b[6] > PACKSTORE_FILES) return PXF_SIZE;
	l->files = b[6];
	for (int i = 0; i < l->files; i++) {
		if (end - p < 37 || p[36] >= PX_NAME || end - p < 37 + p[36]) return PXF_SIZE;
		l->size[i] = get32(p);
		if (!l->size[i]) return PXF_SIZE;
		if (l->size[i] > PX_MAX_BYTES) return PXF_TOO_BIG;
		memcpy(l->sha[i], p + 4, 32);
		memcpy(l->name8[i], p + 37, p[36]);
		if (strlen(l->name8[i]) != p[36] || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, l->name8[i], -1, l->name[i], PX_NAME)
			|| !pack_name_ok(l->name[i])) return PXF_NAME;
		BOOL lossy = FALSE;   /* the game opens files by names in this PC's code page: a pack it couldn't use isn't fetched */
		if (!WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, l->name[i], -1, NULL, 0, NULL, &lossy) || lossy) return PXF_NAME;
		p += 37 + p[36];
	}
	if (p != end) return PXF_SIZE;
	list_count(l);
	return l->bytes > PX_MAX_BYTES ? PXF_TOO_BIG : 0;
}

static void on_offer(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	static px_list l;
	if (n < 7) return;
	EnterCriticalSection(&g_px);
	if (g_get.state == PX_ASKING && from_host(from, port, get32(b))) {
		int const bad = offer_read(b, n, &l);
		if (bad) get_fail(bad, bad == PXF_TOO_BIG ? "refused the host's offer: the pack is too big" : "refused the host's offer: its list of files isn't one we take");
		else if (!list_is(&l, g_get.want, g_get.classic)) get_fail(PXF_HASH, "refused the host's offer: it isn't the pack its room names");
		else {
			g_get.list = l;
			g_get.have = (uint8_t*)calloc(l.chunks / 8 + 1, 1);
			g_get.in = (px_part*)malloc(PX_IN * sizeof(px_part));
			if (!g_get.have || !g_get.in) get_fail(PXF_WRITE, "no memory for the download");
			else {
				g_get.state = PX_RECEIVING;
				g_get.heard = PX_NOW();
				g_net.log("pack: the host offers %d file(s), %u KB", l.files, (unsigned)(l.bytes / 1024));
			}
		}
	}
	LeaveCriticalSection(&g_px);
}

/* The pace: one chunk took ms on its way (from our asking to its coming, without what the host held it back). */
static void pace_sample(double ms, double now, double share)
{
	double const old = g_get.rtt;
	g_get.rtt = old ? old + (ms - old) / 8 : ms;
	g_get.rttVar = old ? g_get.rttVar + ((ms > old ? ms - old : old - ms) - g_get.rttVar) / 4 : ms / 2;
	if (!g_get.baseAt || now - g_get.baseAt > PX_BASE_MS) {
		g_get.base[1] = g_get.baseAt ? g_get.base[0] : ms;
		g_get.base[0] = ms;
		g_get.baseAt = now;
	}
	if (ms < g_get.base[0]) g_get.base[0] = ms;
	double const base = g_get.base[0] < g_get.base[1] ? g_get.base[0] : g_get.base[1];
	if (!g_get.nearAt || now - g_get.nearAt > PX_NOW_MS) {
		g_get.near_[1] = g_get.nearAt && now - g_get.nearAt < 2 * PX_NOW_MS ? g_get.near_[0] : ms;
		g_get.near_[0] = ms;
		g_get.nearAt = now;
	}
	if (ms < g_get.near_[0]) g_get.near_[0] = ms;
	double wait = ((g_get.near_[0] < g_get.near_[1] ? g_get.near_[0] : g_get.near_[1]) - base) / PX_QUEUE_MS;
	g_get.queued = g_get.queued * 0.9 + (ms - base) * 0.1;
	if (wait > 2) wait = 2;
	if (wait > 0.5) g_get.climbing = 0;
	if (g_get.climbing) g_get.window += 1;
	else {
		double const grow = PX_GROW_MIN + g_get.window / 8;
		g_get.window += (grow < PX_GROW ? grow : PX_GROW) * (1 - wait) / g_get.window;   /* a window of chunks comes in a round */
		if (wait > 0.5) g_get.window += PX_LEVEL * (1 - (share < 2 ? share : 2));
	}
	if (g_get.window < PX_WIN_MIN) g_get.window = PX_WIN_MIN;
	if (g_get.window > PX_WIN_MAX) g_get.window = PX_WIN_MAX;
}

static void on_data(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n <= PX_DATA_HDR) return;
	uint32_t const id = get32(b), index = get32(b + 4);
	uint16_t held;
	int done = 0;
	memcpy(&held, b + 8, 2);
	EnterCriticalSection(&g_px);
	if (from_host(from, port, id)) {
		if (g_get.state == PX_RECEIVING && g_get.opened && index < g_get.list.chunks) {
			px_slot* const s = &g_get.slot[index % PX_AHEAD];
			uint32_t off, len;
			list_chunk(&g_get.list, index, &off, &len);
			/* only a chunk we asked for: nothing else gets memory or disk */
			if ((uint32_t)n - PX_DATA_HDR == len && s->used && s->index == index && g_get.nin < PX_IN) {
				double const now = PX_NOW();
				g_get.heard = now;
				if (!s->tries) pace_sample(now - s->at > held ? now - s->at - held : 0, now, b[10] / 64.0);
				s->used = 0;
				g_get.flying--;
				px_part* const p = &g_get.in[g_get.nin++];
				p->index = index;
				p->len = len;
				memcpy(p->d, b + PX_DATA_HDR, len);
				SETBIT(g_get.have, index);
				g_get.got++;
				g_get.gotBytes += len;
				while (g_get.low < g_get.list.chunks && BIT(g_get.have, g_get.low)) g_get.low++;
				done = g_get.got == g_get.list.chunks;
			}
		} else if (g_get.state == PX_CHECKING || g_get.state == PX_SAVED) done = 1;   /* our DONE was lost */
	}
	LeaveCriticalSection(&g_px);
	if (done) px_send_id(from, port, P_DONE, id);
}

static void on_wait(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 4) return;
	EnterCriticalSection(&g_px);
	/* a minute at most: reading 200 MB takes far less */
	if (g_get.state == PX_ASKING && from_host(from, port, get32(b)) && PX_NOW() - g_get.askFrom < 60000) g_get.heard = PX_NOW();
	LeaveCriticalSection(&g_px);
}

static void on_refuse(uint32_t from, uint16_t port, const uint8_t* b, int n)
{
	if (n != 5) return;
	EnterCriticalSection(&g_px);
	if ((g_get.state == PX_ASKING || g_get.state == PX_RECEIVING) && from_host(from, port, get32(b)))
		get_fail(b[4] == PXR_TOO_BIG ? PXF_TOO_BIG : b[4] == PXR_CANT ? PXF_CANT : PXF_REFUSED, "the host refused to send it");
	LeaveCriticalSection(&g_px);
}

/* Under g_px: asks for what is lost, and for more while the window has room. The datagrams are left in out. */
#define PX_ASKS 24
typedef struct { uint32_t start; uint8_t map[PX_GET / 8]; } px_ask;
static int ask_chunks(double now, px_ask* out)
{
	int n = 0, lost = 0;
	double rto = g_get.rtt ? g_get.rtt + 4 * g_get.rttVar + 50 + PX_PAUSE_MS : 1000;   /* a pause of the host is no loss */
	if (rto > 3000) rto = 3000;
	uint32_t const all = g_get.list.chunks, end = all - g_get.low < PX_AHEAD ? all : g_get.low + PX_AHEAD;
	if (g_get.next < g_get.low) g_get.next = g_get.low;
	for (uint32_t i = g_get.low; i < end; i++) {
		px_slot* const s = &g_get.slot[i % PX_AHEAD];
		int const flies = s->used && s->index == i;
		if (i >= g_get.next && g_get.flying >= (int)g_get.window) break;
		if (BIT(g_get.have, i)) { if (i == g_get.next) g_get.next++; continue; }
		if (flies && now - s->at < rto) continue;
		if (!flies && i < g_get.next) { s->used = 0; }   /* never happens; asked for again all the same */
		if (!n || i - out[n - 1].start >= PX_GET) {
			if (n == PX_ASKS) break;
			memset(&out[n], 0, sizeof out[n]);
			out[n++].start = i;
		}
		SETBIT(out[n - 1].map, i - out[n - 1].start);
		if (flies) { lost = 1; if (s->tries < 255) s->tries++; }
		else { s->used = 1; s->index = i; s->tries = 0; g_get.flying++; }
		s->at = now;
		if (i == g_get.next) g_get.next++;
	}
	if (lost && now - g_get.cutAt > g_get.rtt) {   /* one cut for all that one full queue dropped */
		/* nothing queues: more likely a bad Wi-Fi than a full link */
		g_get.window *= g_get.queued < PX_QUEUE_MS / 4 ? 0.92 : 0.5;
		if (g_get.window < PX_WIN_MIN) g_get.window = PX_WIN_MIN;
		g_get.climbing = 0;
		g_get.cutAt = now;
	}
	return n;
}

/* ---- the worker: the files of a download ---- */
static int hex_path(const uint8_t id[32], const wchar_t* tail, wchar_t out[MAX_PATH])
{
	wchar_t game[MAX_PATH], dir[MAX_PATH], hex[PACKSTORE_ID];
	DWORD const n = GetModuleFileNameW(NULL, game, MAX_PATH);
	wchar_t* const slash = n && n < MAX_PATH ? wcsrchr(game, L'\\') : NULL;
	if (!slash) return 0;
	slash[1] = 0;
	{   /* a test's own store (Phobos TerrainPack.cpp StoreRoot) */
		wchar_t test[64];
		DWORD const t = GetEnvironmentVariableW(L"YRQOL_TEST_PACKSTORE", test, 64);
		if (t && t < 64 && !wcspbrk(test, L"\\/:.")) {
			if (wcscat_s(game, MAX_PATH, test) || wcscat_s(game, MAX_PATH, L"\\")) return 0;
			CreateDirectoryW(game, NULL);
		}
	}
	for (int i = 0; i < 32; i++) swprintf_s(hex + 2 * i, PACKSTORE_ID - 2 * i, L"%02x", id[i]);
	return packstore_dir(game, dir) && _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s%s%s", dir, hex, tail) > 0;
}

static int in_dir(const wchar_t* dir, const wchar_t* name, wchar_t out[MAX_PATH])
{
	return _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, name) > 0;
}

/* Deletes a folder of a download: only the kinds of files we put in. */
static void part_delete(const wchar_t* dir)
{
	wchar_t path[MAX_PATH];
	WIN32_FIND_DATAW fd;
	if (!in_dir(dir, L"*", path)) return;
	HANDLE const h = FindFirstFileW(path, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		size_t const n = wcslen(fd.cFileName);
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && ((n > 4 && !_wcsicmp(fd.cFileName + n - 4, L".mix"))
			|| !wcscmp(fd.cFileName, L"resume.bin") || !wcscmp(fd.cFileName, L"resume.new")) && in_dir(dir, fd.cFileName, path)) DeleteFileW(path);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	RemoveDirectoryW(dir);
}

/* One cut-off download is kept: the others' folders go. */
static void parts_others_delete(const wchar_t* keep)
{
	wchar_t pattern[MAX_PATH], path[MAX_PATH];
	WIN32_FIND_DATAW fd;
	wchar_t* const slash = wcscpy_s(pattern, MAX_PATH, keep) ? NULL : wcsrchr(pattern, L'\\');
	if (!slash || slash - pattern + 8 >= MAX_PATH) return;
	wcscpy(slash + 1, L"*.part");
	HANDLE const h = FindFirstFileW(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	slash[1] = 0;
	do {
		wchar_t id[PACKSTORE_ID];
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || wcslen(fd.cFileName) != 69) continue;
		wcsncpy_s(id, PACKSTORE_ID, fd.cFileName, 64);
		if (packstore_is_id(id) && _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s%s", pattern, fd.cFileName) > 0 && _wcsicmp(path, keep)) part_delete(path);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
}

#define PX_MAGIC 0x31505859u   /* resume.bin: this, the pack's id, how many chunks, a bit per chunk on disk */
static void resume_save(void)
{
	wchar_t path[MAX_PATH], temp[MAX_PATH];
	uint8_t head[40];
	DWORD put, put2 = 0;
	DWORD const size = g_disk.list.chunks / 8 + 1;
	if (!g_disk.dirty || g_disk.bad || !in_dir(g_disk.dir, L"resume.bin", path) || !in_dir(g_disk.dir, L"resume.new", temp)) return;
	for (int i = 0; i < g_disk.list.files; i++) if (!FlushFileBuffers(g_disk.file[i])) return;   /* never says more than is there */
	put32(head, PX_MAGIC);
	memcpy(head + 4, g_disk.id, 32);
	put32(head + 36, g_disk.list.chunks);
	HANDLE const h = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return;
	int const ok = WriteFile(h, head, sizeof head, &put, NULL) && put == sizeof head && WriteFile(h, g_disk.done, size, &put2, NULL) && put2 == size;
	CloseHandle(h);
	if (ok && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING)) g_disk.dirty = 0;
	else DeleteFileW(temp);
}

static int resume_load(void)
{
	wchar_t path[MAX_PATH];
	uint8_t head[40];
	DWORD got = 0, got2 = 0;
	DWORD const size = g_disk.list.chunks / 8 + 1;
	if (!in_dir(g_disk.dir, L"resume.bin", path)) return 0;
	HANDLE const h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return 0;
	int const ok = ReadFile(h, head, sizeof head, &got, NULL) && got == sizeof head && get32(head) == PX_MAGIC && !memcmp(head + 4, g_disk.id, 32)
		&& get32(head + 36) == g_disk.list.chunks && ReadFile(h, g_disk.done, size, &got2, NULL) && got2 == size;
	CloseHandle(h);
	if (!ok) memset(g_disk.done, 0, size);
	return ok;
}

static void disk_close(void)
{
	if (!g_disk.open) return;
	resume_save();
	for (int i = 0; i < PACKSTORE_FILES; i++) if (g_disk.file[i]) CloseHandle(g_disk.file[i]);
	free(g_disk.done);
	memset(&g_disk, 0, sizeof g_disk);
}

/* Makes (or finds) the files at their full size. 0 = fine, else PXF_*. */
static int disk_open(void)
{
	wchar_t up[MAX_PATH], path[MAX_PATH];
	ULARGE_INTEGER room;
	uint64_t there = 0;
	g_disk.open = 1;
	if (!hex_path(g_disk.id, L".part", g_disk.dir) || !(g_disk.done = (uint8_t*)calloc(g_disk.list.chunks / 8 + 1, 1))) return PXF_WRITE;
	wcscpy_s(up, MAX_PATH, g_disk.dir);
	wchar_t* const slash = wcsrchr(up, L'\\');
	*slash = 0;
	if (g_disk.classic ? !in_dir(up, L"..\\" TERRAINPACK_FILE, path) : !hex_path(g_disk.id, L"", path)) return PXF_WRITE;
	if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return PXF_TAKEN;   /* said now, not after 70 MB */
	wchar_t* const slash2 = wcsrchr(up, L'\\');
	*slash2 = 0;
	CreateDirectoryW(up, NULL);   /* Custom Maps */
	*slash2 = L'\\';
	CreateDirectoryW(up, NULL);   /* Custom Maps\Terrain Packs */
	parts_others_delete(g_disk.dir);
	if (!CreateDirectoryW(g_disk.dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return PXF_WRITE;
	int whole = resume_load();
	for (int i = 0; i < g_disk.list.files; i++) {
		WIN32_FILE_ATTRIBUTE_DATA a;
		if (!in_dir(g_disk.dir, g_disk.list.name[i], path)) return PXF_WRITE;
		if (GetFileAttributesExW(path, GetFileExInfoStandard, &a) && a.nFileSizeLow == g_disk.list.size[i] && !a.nFileSizeHigh) there += g_disk.list.size[i];
		else whole = 0;
	}
	if (!whole) memset(g_disk.done, 0, g_disk.list.chunks / 8 + 1);
	if (GetDiskFreeSpaceExW(up, &room, NULL, NULL) && room.QuadPart + there < g_disk.list.bytes + 64u * 1024 * 1024) return PXF_DISK_FULL;
	for (int i = 0; i < g_disk.list.files; i++) {
		LARGE_INTEGER end;
		in_dir(g_disk.dir, g_disk.list.name[i], path);
		HANDLE const h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h == INVALID_HANDLE_VALUE) return PXF_WRITE;
		g_disk.file[i] = h;
		end.QuadPart = g_disk.list.size[i];
		if (!SetFilePointerEx(h, end, NULL, FILE_BEGIN) || !SetEndOfFile(h)) return GetLastError() == ERROR_DISK_FULL ? PXF_DISK_FULL : PXF_WRITE;
	}
	g_disk.savedAt = PX_NOW();
	return 0;
}

static int disk_write(const px_part* p, int n)
{
	for (int i = 0; i < n; i++) {
		uint32_t off, len;
		DWORD put = 0;
		OVERLAPPED at;
		int const f = list_chunk(&g_disk.list, p[i].index, &off, &len);
		memset(&at, 0, sizeof at);
		at.Offset = off;
		if (!WriteFile(g_disk.file[f], p[i].d, len, &put, &at) || put != len) return GetLastError() == ERROR_DISK_FULL ? PXF_DISK_FULL : PXF_WRITE;
		SETBIT(g_disk.done, p[i].index);
		g_disk.dirty = 1;
	}
	return 0;
}

/* All of it is on disk: is it the pack? 0 = yes, else PXF_*. */
static int disk_check(int classic, char* detail, size_t dsize)
{
	wchar_t path[MAX_PATH];
	packread_file files[PACKSTORE_FILES];
	HANDLE map[PACKSTORE_FILES] = { 0 };
	int bad = 0;
	for (int i = 0; i < g_disk.list.files; i++) {
		uint8_t sha[32];
		FlushFileBuffers(g_disk.file[i]);
		CloseHandle(g_disk.file[i]);
		g_disk.file[i] = NULL;
		if (!in_dir(g_disk.dir, g_disk.list.name[i], path) || !packstore_file_sha(path, sha)) bad = PXF_WRITE;
		else if (memcmp(sha, g_disk.list.sha[i], 32)) bad = PXF_HASH;
		if (bad) {
			_snprintf_s(detail, dsize, _TRUNCATE, bad == PXF_HASH ? "file %d isn't the host's, byte for byte" : "file %d couldn't be read again", i + 1);
			return bad;
		}
	}
	if (classic) return 0;   /* known by its SHA-256 */
	for (int i = 0; i < g_disk.list.files && !bad; i++) {
		HANDLE const h = in_dir(g_disk.dir, g_disk.list.name[i], path) ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
		map[i] = h != INVALID_HANDLE_VALUE ? CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
		if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
		files[i].data = map[i] ? (const unsigned char*)MapViewOfFile(map[i], FILE_MAP_READ, 0, 0, 0) : NULL;
		files[i].size = g_disk.list.size[i];
		if (!files[i].data) {
			bad = PXF_WRITE;
			_snprintf_s(detail, dsize, _TRUNCATE, "not enough memory to check it");
			if (map[i]) { CloseHandle(map[i]); map[i] = NULL; }
		}
	}
	if (!bad) {
		packread_info info;
		memset(&info, 0, sizeof info);
		packread_result const r = packread_run(files, g_disk.list.files, &info);
		if (r == PR_OK) packread_free(&info);
		else {
			bad = r == PR_NOMEM ? PXF_WRITE : PXF_CHECK;
			_snprintf_s(detail, dsize, _TRUNCATE, "the terrain pack check failed (%s)", packread_id(r));
		}
	}
	for (int i = 0; i < g_disk.list.files; i++) if (map[i]) { UnmapViewOfFile(files[i].data); CloseHandle(map[i]); }
	return bad;
}

#define PX_AGAIN (-1)   /* a virus scanner has a file of it open: try again in a moment */
/* Checked: the pack gets its place and name. Under g_px, after the look whether the player still wants it: renames only. */
static int disk_keep(int classic, char* detail, size_t dsize)
{
	wchar_t from[MAX_PATH], to[MAX_PATH];
	int ok;
	if (classic) {
		wchar_t* slash;
		ok = in_dir(g_disk.dir, g_disk.list.name[0], from) && !wcscpy_s(to, MAX_PATH, g_disk.dir) && (slash = wcsrchr(to, L'\\')) != NULL;
		if (ok) { *slash = 0; slash = wcsrchr(to, L'\\'); wcscpy(slash + 1, TERRAINPACK_FILE); }   /* shorter than what was there */
		ok = ok && MoveFileExW(from, to, MOVEFILE_WRITE_THROUGH);
		if (ok) part_delete(g_disk.dir);
	} else {
		ok = hex_path(g_disk.id, L"", to) && MoveFileExW(g_disk.dir, to, MOVEFILE_WRITE_THROUGH);
		if (ok && in_dir(to, L"resume.bin", from)) DeleteFileW(from);
	}
	if (ok) return 0;
	DWORD const e = GetLastError();
	if (GetFileAttributesW(to) == INVALID_FILE_ATTRIBUTES && (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION)) return PX_AGAIN;
	int const there = GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES;
	_snprintf_s(detail, dsize, _TRUNCATE, there ? "something of that name is already there" : "it couldn't be given its name");
	return there ? PXF_TAKEN : PXF_WRITE;
}

/* The joiner's part of a pass. */
static void get_pass(void)
{
	static px_part* spare;
	static px_ask asks[PX_ASKS];
	px_part* in = NULL;
	int nin = 0, nasks = 0, still = 0, ask = 0, open = 0, check = 0;
	uint32_t host = 0, id = 0;
	uint16_t port = 0;
	uint8_t want[32];
	double const now = PX_NOW();

	EnterCriticalSection(&g_px);
	unsigned const gen = g_get.gen;
	int const classic = g_get.classic;
	memcpy(want, g_get.want, 32);
	if (g_get.state == PX_ASKING || g_get.state == PX_RECEIVING) {
		if (!g_hostAddr || g_hostAddr != g_get.host) get_fail(PXF_NO_ROOM, "we left the room");
		else if (now - g_get.heard > (g_get.state == PX_ASKING ? PX_ASK_GIVE_UP_MS : PX_QUIET_MS))
			get_fail(PXF_NO_ANSWER, g_get.state == PX_ASKING ? "the host didn't answer our request" : "the host stopped sending");
	}
	host = g_get.host;
	port = g_hostPort;
	id = g_get.id;
	if (g_get.state == PX_ASKING && (!g_get.askAt || now - g_get.askAt >= PX_ASK_MS)) { ask = 1; g_get.askAt = now; }
	if (g_get.state == PX_RECEIVING && !g_get.opened) {
		open = 1;
	} else if (g_get.state == PX_RECEIVING) {
		if (g_get.nin && (spare || (spare = (px_part*)malloc(PX_IN * sizeof(px_part))) != NULL)) {
			in = g_get.in;
			nin = g_get.nin;
			g_get.in = spare;
			g_get.nin = 0;
			spare = NULL;
		}
		if (g_get.got == g_get.list.chunks && !g_get.nin) {
			g_get.state = PX_CHECKING;
			check = 1;
		} else {
			nasks = ask_chunks(now, asks);
			if (nasks) g_get.saidAt = now;
			else if (now - g_get.saidAt > PX_STILL_MS) { still = 1; g_get.saidAt = now; }
		}
	}
	LeaveCriticalSection(&g_px);

	if (ask) {
		uint8_t b[37];
		put32(b, id);
		memcpy(b + 4, want, 32);
		b[36] = (uint8_t)classic;
		px_send(host, port, P_REQ, b, sizeof b);
	}
	for (int i = 0; i < nasks + still; i++) {
		uint8_t b[8 + PX_GET / 8] = { 0 };
		put32(b, id);
		if (i < nasks) { put32(b + 4, asks[i].start); memcpy(b + 8, asks[i].map, PX_GET / 8); }
		px_send(host, port, P_GET, b, sizeof b);
	}

	if (g_disk.open && g_disk.gen != gen) disk_close();   /* that download is over; what came goes on next time */
	int bad = 0;
	char detail[96] = "it couldn't be written";
	if (open) {
		EnterCriticalSection(&g_px);
		int const same = g_get.gen == gen;
		g_disk.list = g_get.list;
		LeaveCriticalSection(&g_px);
		if (!same) return;
		g_disk.gen = gen;
		g_disk.classic = classic;
		memcpy(g_disk.id, want, 32);
		bad = disk_open();
		if (!bad) {
			EnterCriticalSection(&g_px);
			if (g_get.gen == gen) {
				px_list const* const l = &g_get.list;
				memcpy(g_get.have, g_disk.done, l->chunks / 8 + 1);
				for (uint32_t i = 0; i < l->chunks; i++) if (BIT(g_get.have, i)) {
					uint32_t off, len;
					list_chunk(l, i, &off, &len);
					g_get.got++;
					g_get.gotBytes += len;
				}
				while (g_get.low < l->chunks && BIT(g_get.have, g_get.low)) g_get.low++;
				g_get.opened = 1;
				g_get.heard = PX_NOW();
				if (g_get.got) g_net.log("pack: going on with a download that stopped: %u of %u KB are here", (unsigned)(g_get.gotBytes / 1024), (unsigned)(l->bytes / 1024));
			}
			LeaveCriticalSection(&g_px);
		}
	}
	if (nin) bad = disk_write(in, nin);
	if (in) spare = in;
	if (!bad && g_disk.open && !check && PX_NOW() - g_disk.savedAt > PX_SAVE_MS) { resume_save(); g_disk.savedAt = PX_NOW(); }
	if (check) {
		for (int i = 0; i < 3; i++) px_send_id(host, port, P_DONE, id);   /* one may get lost */
		if (!bad) resume_save();              /* the check can be cut off too */
		if (!bad) bad = disk_check(classic, detail, sizeof detail);
	}
	if (!bad && !check) return;

	EnterCriticalSection(&g_px);
	int wanted = g_get.gen == gen;
	if (wanted && check && !bad) bad = disk_keep(classic, detail, sizeof detail);
	for (int i = 0; bad == PX_AGAIN; i++) {
		LeaveCriticalSection(&g_px);
		Sleep(250);
		EnterCriticalSection(&g_px);
		wanted = g_get.gen == gen;
		bad = !wanted ? 0 : i < 40 ? disk_keep(classic, detail, sizeof detail) : PXF_WRITE;
	}
	if (wanted && bad) get_fail(bad, bad == PXF_DISK_FULL ? "not enough room on the disk" : bad == PXF_TAKEN ? "something is already where the pack goes" : detail);
	else if (wanted) {
		get_free();
		g_get.state = PX_SAVED;
		g_get.gen++;
		g_net.log("pack: checked and saved");
	}
	LeaveCriticalSection(&g_px);
	if (bad == PXF_HASH || bad == PXF_CHECK) {   /* these bytes are no use to anyone */
		wchar_t dir[MAX_PATH];
		wcscpy_s(dir, MAX_PATH, g_disk.dir);
		g_disk.bad = 1;
		disk_close();
		part_delete(dir);
	} else if (wanted && !bad) {
		g_disk.bad = 1;   /* the folder has its name now: nothing to note in it */
		disk_close();
	}
}

static void px_pass(void)
{
	serve_pass();
	get_pass();
}

#ifndef PX_TEST
static DWORD WINAPI px_worker(LPVOID unused)
{
	(void)unused;
	for (;;) {
		Sleep(5);
		px_pass();
	}
}
#endif

static void px_start(void)   /* on first use, not from DllMain */
{
#ifndef PX_TEST
	static volatile LONG started;
	if (InterlockedCompareExchange(&started, 1, 0) == 0) {
		HANDLE const t = CreateThread(NULL, 0, px_worker, NULL, 0, NULL);
		if (t) CloseHandle(t);
		else started = 0;
	}
#endif
}

/* ---- for mapxfer.c ---- */
static void px_packet(uint32_t from, uint16_t port, int type, const uint8_t* b, int n)
{
	switch (type) {
	case P_REQ: on_req(from, port, b, n); break;
	case P_GET: on_get(from, b, n); break;
	case P_DONE: on_end(from, b, n, 2); break;
	case P_CANCEL: on_end(from, b, n, 3); break;
	case P_OFFER: on_offer(from, port, b, n); break;
	case P_WAIT: on_wait(from, port, b, n); break;
	case P_DATA: on_data(from, port, b, n); break;
	case P_REFUSE: on_refuse(from, port, b, n); break;
	default: break;
	}
}

static void px_room(uint32_t host, uint16_t hostPort, const uint32_t* joiners, const uint16_t* ports, int n)
{
	if (n > PX_TX) n = PX_TX;
	(void)ports;
	EnterCriticalSection(&g_px);
	g_hostAddr = host;
	g_hostPort = hostPort;
	g_nplayers = n;
	for (int i = 0; i < n; i++) g_players[i] = joiners[i];
	if (!n && g_named.set) {   /* nobody there, or we host no room now: the files are free again until someone asks */
		serve_drop();
		g_named.asked = 0;
		g_named.gen++;
	}
	LeaveCriticalSection(&g_px);
}

void px_init(const mx_host* host)
{
	g_net = *host;
	InitializeCriticalSection(&g_px);
	mx_pack.packet = px_packet;
	mx_pack.room = px_room;
	mx_pack.pause = px_pause;
	g_pxReady = 1;
}

/* ---- for our Phobos ---- */
/* Host: the pack our room text names: its id (32 bytes; for 2.02a its file's SHA-256, classic = 1) and where it is (the pack's folder,
   or 2.02a's file). id NULL = the room names none. */
__declspec(dllexport) void __cdecl YRQoL_Net_PackAdvertise(const unsigned char* id, int classic, const wchar_t* path)
{
	if (!g_pxReady) return;
	int const on = id && path && path[0] && wcslen(path) < MAX_PATH;
	EnterCriticalSection(&g_px);
	int const same = on ? g_named.set && !memcmp(g_named.id, id, 32) && !wcscmp(g_named.path, path) : !g_named.set;
	if (!same) {
		serve_drop();
		g_named.set = on;
		g_named.asked = 0;
		g_named.gen++;
		if (on) {
			g_named.classic = classic != 0;
			memcpy(g_named.id, id, 32);
			wcscpy_s(g_named.path, MAX_PATH, path);
		}
	}
	LeaveCriticalSection(&g_px);
	if (on) px_start();
}

/* The joiner's player asked for the pack the host's room text names. 0 = asking, -1 = not in a room. */
__declspec(dllexport) int __cdecl YRQoL_Net_PackFetch(const unsigned char* id, int classic)
{
	int r = 0;
	if (!g_pxReady || !id) return -1;
	EnterCriticalSection(&g_px);
	unsigned const gen = g_get.gen + 1;
	get_free();
	memset(&g_get, 0, sizeof g_get);
	g_get.gen = gen;
	memcpy(g_get.want, id, 32);
	g_get.classic = classic != 0;
	g_get.window = 16;
	g_get.climbing = 1;
	g_get.host = g_hostAddr;
	if (!g_hostAddr) { r = -1; get_fail(PXF_NO_ROOM, "not in a room"); }
	else {
		static uint32_t made;
		g_get.id = (GetTickCount() * 2654435761u) ^ (uint32_t)GetCurrentProcessId() ^ (0x5458u + (++made << 16));
		g_get.heard = g_get.askFrom = PX_NOW();
		g_get.state = PX_ASKING;
		g_net.log("pack: asking the host for its terrain pack");
	}
	LeaveCriticalSection(&g_px);
	px_start();
	return r;
}

/* The joiner's download: PX_IDLE .. PX_FAILED; bytes here and in all (0 until the offer); PXF_*. */
__declspec(dllexport) int __cdecl YRQoL_Net_PackState(unsigned* got, unsigned* total, int* reason)
{
	if (!g_pxReady) return PX_IDLE;
	EnterCriticalSection(&g_px);
	int const s = g_get.state;
	if (got) *got = (unsigned)g_get.gotBytes;
	if (total) *total = (unsigned)g_get.list.bytes;
	if (reason) *reason = g_get.reason;
	LeaveCriticalSection(&g_px);
	return s;
}

/* The player stopped it, left the room, or the host picked another map. What came stays for the next try. */
__declspec(dllexport) void __cdecl YRQoL_Net_PackCancel(void)
{
	if (!g_pxReady) return;
	EnterCriticalSection(&g_px);
	int const say = g_get.state == PX_ASKING || g_get.state == PX_RECEIVING;
	uint32_t const host = g_get.host, id = g_get.id;
	uint16_t const port = g_hostPort;
	unsigned const gen = g_get.gen + 1;
	get_free();
	memset(&g_get, 0, sizeof g_get);
	g_get.gen = gen;
	LeaveCriticalSection(&g_px);
	if (say) px_send_id(host, port, P_CANCEL, id);
}

/* Host: the next thing that happened: 1 a player's download started, 2 it has all, 3 it stopped; 0 = nothing. */
__declspec(dllexport) int __cdecl YRQoL_Net_PackServeEvent(unsigned* addr)
{
	int kind = 0;
	if (!g_pxReady) return 0;
	EnterCriticalSection(&g_px);
	if (g_nev) {
		kind = g_ev[0].kind;
		if (addr) *addr = g_ev[0].addr;
		memmove(&g_ev[0], &g_ev[1], sizeof g_ev[0] * (size_t)--g_nev);
	}
	LeaveCriticalSection(&g_px);
	return kind;
}
