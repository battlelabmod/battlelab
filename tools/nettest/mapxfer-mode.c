/* The mode pack transfer of a room (mapxfer.c, custom modes G2 step 2): what a datagram can make the host and the
 * joiner do with a game mode pack. The real mapxfer.c with a faked clock and send, no thread, no sockets, no game. The
 * host side is not reached by the one-PC game test (12e: netpeer hosts), so it is checked here. Files go next to this
 * exe (its "Custom Modes" folder is made and removed). scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#define CreateThread(a, b, c, d, e, f) ((HANDLE)0)   /* the test drives worker_pass() itself */
#include "mapxfer.c"

enum { HOST = 0x0101A8C0, JOINER = 0x0201A8C0, STRANGER = 0x0901A8C0 };
enum { PORT = 0x8813 };   /* 5000, network order */
enum { M_REQ = 0x11, M_OFFER, M_DATA, M_ACK, M_REFUSE, M_CANCEL };

static int failed;
static struct { uint32_t to; int type; int len; uint8_t body[MX_CHUNK + 16]; } sent[4096];
static int nsent;

static int t_send(uint32_t addr, uint16_t port, const void* data, int len)
{
	(void)port;
	if (nsent < 4096 && mx_is_ours(data, len)) {
		sent[nsent].to = addr;
		sent[nsent].type = ((const uint8_t*)data)[4];
		sent[nsent].len = len - MX_HDR - MX_TAIL;
		memcpy(sent[nsent].body, (const uint8_t*)data + MX_HDR, sent[nsent].len);
		nsent++;
	}
	return 0;
}
static void t_log(const char* fmt, ...) { (void)fmt; }

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static int count(int type, uint32_t to)
{
	int n = 0;
	for (int i = 0; i < nsent; i++) n += sent[i].type == type && sent[i].to == to;
	return n;
}

static int last(int type)
{
	int k = -1;
	for (int i = 0; i < nsent; i++) if (sent[i].type == type) k = i;
	return k;
}

static void in(uint32_t from, int type, const void* body, int len)
{
	uint8_t f[MX_FRAME_MAX];
	mx_packet(from, PORT, f, build(f, type, body, len));
}

static void req(uint32_t from, uint32_t id, const uint8_t sha[32])
{
	uint8_t b[36];
	put32(b, id);
	memcpy(b + 4, sha, 32);
	in(from, M_REQ, b, sizeof b);
}

static void ack(int type, uint32_t from, uint32_t id, uint32_t next, int state)
{
	uint8_t b[9];
	put32(b, id);
	put32(b + 4, next);
	b[8] = (uint8_t)state;
	in(from, type, b, 9);
}

static void offer(uint32_t from, uint32_t id, uint32_t size, const uint8_t sha[32])
{
	uint8_t o[42] = { 0 };
	put32(o, id);
	put32(o + 4, size);
	o[8] = MX_CHUNK & 0xFF;
	o[9] = MX_CHUNK >> 8;
	memcpy(o + 10, sha, 32);
	in(from, M_OFFER, o, 42);
}

static void chunks(uint32_t from, uint32_t id, const uint8_t* data, unsigned size)
{
	uint8_t d[8 + MX_CHUNK];
	put32(d, id);
	for (uint32_t k = 0; k * MX_CHUNK < size; k++) {
		unsigned const n = size - k * MX_CHUNK < MX_CHUNK ? size - k * MX_CHUNK : MX_CHUNK;
		put32(d + 4, k);
		memcpy(d + 8, data + k * MX_CHUNK, n);
		in(from, M_DATA, d, 8 + n);
	}
}

static void room_with(int joiners)
{
	uint32_t a[2] = { JOINER, 0x0301A8C0 };
	uint16_t p[2] = { PORT, PORT };
	mx_room(0, 0, a, p, joiners);
}

static void path_of(const wchar_t* name, wchar_t* out) { game_path_w(name, out, MAX_PATH); }

static void write_file(const wchar_t* name, const void* data, size_t n)
{
	wchar_t path[MAX_PATH];
	path_of(name, path);
	FILE* f = _wfopen(path, L"wb");
	fwrite(data, 1, n, f);
	fclose(f);
}
static int file_there(const wchar_t* name)
{
	wchar_t path[MAX_PATH];
	path_of(name, path);
	return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}
static int file_is(const wchar_t* name, const uint8_t* data, unsigned size)
{
	wchar_t path[MAX_PATH];
	path_of(name, path);
	unsigned got = 0;
	uint8_t* d = read_file_w(path, &got, MD_MAX_SIZE);
	int const same = d && got == size && !memcmp(d, data, size);
	free(d);
	return same;
}
static void remove_file(const wchar_t* name)
{
	wchar_t path[MAX_PATH];
	path_of(name, path);
	DeleteFileW(path);
}

/* A pack that passes modecheck_run, padded with comment lines to a few chunks. */
static unsigned make_pack(uint8_t* out, unsigned cap, const char* name)
{
	int n = _snprintf((char*)out, cap, "[Mode]\r\nName=%s\r\nBase=Battle\r\n\r\n[GAPOWR]\r\nCost=1\r\n", name);
	while ((unsigned)n + 80 < cap && n < 3000)
		n += _snprintf((char*)out + n, cap - n, "; padding line, so the pack takes a few chunks of the transfer ....\r\n");
	return (unsigned)n;
}

/* The game folder as a narrow path: these tests run from a plain one. */
static void here(const char* name, char* out)
{
	GetModuleFileNameA(NULL, out, MAX_PATH);
	strcpy(strrchr(out, '\\') + 1, name);
}

int main(void)
{
	mx_host const host = { t_send, t_log };
	mx_init(&host);
	static uint8_t pack[4096], other[4096];
	unsigned const packSize = make_pack(pack, sizeof pack, "Net Test");
	unsigned const otherSize = make_pack(other, sizeof other, "Net Other");
	uint8_t sha[32], otherSha[32];
	sha256(pack, packSize, sha);
	sha256(other, otherSize, otherSha);
	{
		modecheck_info info;
		check("(the test packs pass the mode pack check)", modecheck_run(pack, packSize, &info) == MD_OK
			&& modecheck_run(other, otherSize, &info) == MD_OK && packSize > 2 * MX_CHUNK);
	}
	{
		wchar_t dir[MAX_PATH];
		path_of(L"Custom Modes", dir);
		CreateDirectoryW(dir, NULL);
	}
	write_file(L"Custom Modes\\Net Test.blmode", pack, packSize);
	wchar_t packPath[MAX_PATH];
	path_of(L"Custom Modes\\Net Test.blmode", packPath);

	/* ---- the wire ---- */
	{
		uint8_t f[MX_FRAME_MAX];
		uint8_t b[36] = { 0 };
		int const len = build(f, M_REQ, b, sizeof b);
		check("a mode pack datagram is ours (never handed to the game), also to a network layer from before mode packs",
			mx_is_ours(f, len) && f[5] == 1);
		build(f, 0x21, b, sizeof b);
		nsent = 0;
		room_with(1);
		mx_packet(JOINER, PORT, f, len);
		check("a kind this layer doesn't know is dropped", nsent == 0);
		room_with(0);
	}
	{
		char name[MX_NAME];
		mode_file_name(sha, name);
		char want[MX_NAME];
		_snprintf(want, sizeof want, "BLDL-%02x%02x%02x%02x%02x%02x%02x%02x.blmode", sha[0], sha[1], sha[2], sha[3], sha[4], sha[5], sha[6], sha[7]);
		check("a downloaded pack's name is ours: BLDL-<first 16 hex digits of its SHA-256>.blmode", !strcmp(name, want));
	}

	/* ---- the host ---- */
	room_with(1);
	nsent = 0;
	req(JOINER, 1, sha);
	check("nothing advertised: a request is refused", count(M_REFUSE, JOINER) == 1 && !g_tx[K_MODE][0].used);
	YRQoL_Net_ModeAdvertise(sha, packPath);
	check("our pack is advertised", g_madv.set && !memcmp(g_madv.sha, sha, 32));

	nsent = 0;
	req(STRANGER, 2, sha);
	worker_pass();
	check("a request from an address not in our room gets no answer at all", nsent == 0 && !g_tx[K_MODE][0].used);
	req(JOINER, 3, otherSha);
	check("a request for another pack is refused", count(M_REFUSE, JOINER) == 1 && sent[last(M_REFUSE)].body[4] == MXR_CHANGED
		&& !g_tx[K_MODE][0].used);

	nsent = 0;
	req(JOINER, 4, sha);
	worker_pass();
	check("the advertised pack is offered", count(M_OFFER, JOINER) == 1 && g_tx[K_MODE][0].used == 1 && count(T_OFFER, JOINER) == 0);
	{
		int const k = last(M_OFFER);
		check("... with its size and SHA-256", k >= 0 && get32(sent[k].body + 4) == packSize && !memcmp(sent[k].body + 10, sha, 32));
	}
	check("a transfer start is told to our Phobos as a mode pack's, not a map's",
		YRQoL_Net_ModeServeEvent(NULL) == 1 && YRQoL_Net_MapServeEvent(NULL) == 0);
	nsent = 0;
	ack(M_ACK, JOINER, 4, 0, 0);
	worker_pass();
	unsigned const packChunks = (packSize + MX_CHUNK - 1) / MX_CHUNK;
	check("the joiner's ACK starts the chunks", count(M_DATA, JOINER) == (int)packChunks && count(T_DATA, JOINER) == 0);
	{
		static uint8_t got[4096];
		for (int i = 0; i < nsent; i++)
			if (sent[i].type == M_DATA) memcpy(got + get32(sent[i].body + 4) * MX_CHUNK, sent[i].body + 8, sent[i].len - 8);
		check("... and they are our pack", !memcmp(got, pack, packSize));
	}
	ack(T_ACK, JOINER, 4, packChunks, 1);
	check("a map ACK moves no mode pack transfer", g_tx[K_MODE][0].used == 2);
	ack(M_ACK, JOINER, 4, packChunks, 1);
	check("the joiner's \"all there\" ends it", !g_tx[K_MODE][0].used && YRQoL_Net_ModeServeEvent(NULL) == 2);

	/* a map and a mode pack on their way to the same player at once */
	{
		static uint8_t map[3000];
		for (int i = 0; i < (int)sizeof map; i++) map[i] = (uint8_t)('A' + i % 26);
		FILE* f;
		char mp[MAX_PATH];
		here("BLNTM.YRM", mp);
		f = fopen(mp, "wb");
		fwrite(map, 1, sizeof map, f);
		fclose(f);
		char opts[475 - 67] = "3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,3000,BLNTM.YRM,AbCd=:test:@:";
		mx_options_sent(opts, sizeof opts);
		uint8_t b[8 + MX_NAME + MX_DIGEST] = { 0 };
		put32(b, 5);
		put32(b + 4, 3000);
		strcpy((char*)b + 8, "BLNTM.YRM");
		strcpy((char*)b + 8 + MX_NAME, "AbCd=");
		tick += MX_NEW_ID_MS;   /* a new transfer per player and kind at most once a second */
		in(JOINER, T_REQ, b, sizeof b);
		req(JOINER, 6, sha);
		worker_pass();
		check("a map and a mode pack go to one player side by side", g_tx[K_MAP][0].used && g_tx[K_MODE][0].used
			&& g_file[K_MAP].length == 3000 && g_file[K_MODE].length == packSize);
		in(JOINER, T_CANCEL, b, 4);
		check("cancelling the map leaves the mode pack's transfer", !g_tx[K_MAP][0].used && g_tx[K_MODE][0].used);
		DeleteFileA(mp);
		while (YRQoL_Net_MapServeEvent(NULL)) {}
		while (YRQoL_Net_ModeServeEvent(NULL)) {}
	}

	/* the host picks another mode: the transfer is over */
	YRQoL_Net_ModeAdvertise(otherSha, packPath);
	check("another pack advertised ends what was on its way", !g_tx[K_MODE][0].used && YRQoL_Net_ModeServeEvent(NULL) == 3);
	nsent = 0;
	req(JOINER, 7, sha);
	check("... and the old pack is refused from then on", count(M_REFUSE, JOINER) == 1);
	nsent = 0;
	req(JOINER, 8, otherSha);
	check("a file whose bytes aren't the advertised pack is not served", count(M_REFUSE, JOINER) == 1
		&& sent[last(M_REFUSE)].body[4] == MXR_CANT && !g_tx[K_MODE][0].used);
	YRQoL_Net_ModeAdvertise(sha, packPath);
	YRQoL_Net_ModeAdvertise(NULL, NULL);
	nsent = 0;
	req(JOINER, 9, sha);
	check("options with no pack: nothing is served", count(M_REFUSE, JOINER) == 1 && !g_madv.set);
	YRQoL_Net_ModeAdvertise(sha, packPath);
	room_with(0);
	check("we host no room: nothing is advertised", !g_madv.set && !g_file[K_MODE].data);
	while (YRQoL_Net_ModeServeEvent(NULL)) {}

	/* ---- the joiner ---- */
	remove_file(L"Custom Modes\\Net Test.blmode");
	char savedName[MX_NAME];
	mode_file_name(sha, savedName);
	wchar_t saved[MX_NAME + 16];
	_snwprintf(saved, MX_NAME + 16, L"Custom Modes\\%S", savedName);
	remove_file(saved);

	check("a fetch outside a room is refused", YRQoL_Net_ModeFetch(sha) == -1);
	mx_room(HOST, PORT, NULL, NULL, 0);
	nsent = 0;
	check("a fetch asks the room's host", YRQoL_Net_ModeFetch(sha) == 0);
	worker_pass();
	{
		int const k = last(M_REQ);
		check("... with a mode REQ naming the SHA-256, to the host only", count(M_REQ, HOST) == 1 && nsent == 1 && k >= 0
			&& sent[k].len == 36 && !memcmp(sent[k].body + 4, sha, 32));
	}
	check("a map fetch at the same time is its own", YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, NULL) == 0
		&& g_rx[K_MAP].state == MX_ASKING && g_rx[K_MODE].state == MX_ASKING);
	YRQoL_Net_MapCancel();
	check("... and cancelling it leaves the mode pack's", g_rx[K_MODE].state == MX_ASKING);
	{
		uint32_t const id = g_rx[K_MODE].id;
		offer(STRANGER, id, packSize, sha);
		check("an offer from anyone but the room's host is ignored", g_rx[K_MODE].state == MX_ASKING && !g_rx[K_MODE].data);
		offer(HOST, id + 1, packSize, sha);
		check("an offer for another request is ignored", g_rx[K_MODE].state == MX_ASKING);
		{
			uint8_t o[42] = { 0 };
			put32(o, id);
			put32(o + 4, packSize);
			o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
			memcpy(o + 10, sha, 32);
			in(HOST, T_OFFER, o, 42);
			check("a map OFFER doesn't answer a mode request", g_rx[K_MODE].state == MX_ASKING);
		}
		nsent = 0;
		offer(HOST, id, packSize, otherSha);
		check("an offer of another pack (SHA-256) is refused before a byte is stored", g_rx[K_MODE].state == MX_FAILED
			&& g_rx[K_MODE].reason == MXF_HASH && !g_rx[K_MODE].data && count(M_ACK, HOST) == 1 && sent[last(M_ACK)].body[8] == 2);
	}
	YRQoL_Net_ModeFetch(sha);
	offer(HOST, g_rx[K_MODE].id, MD_MAX_SIZE + 1, sha);
	check("an offer over 256 KB is refused before a byte is stored", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_TOO_BIG && !g_rx[K_MODE].data);
	YRQoL_Net_ModeFetch(sha);
	offer(HOST, g_rx[K_MODE].id, 0, sha);
	check("an empty offer is refused", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_SIZE);

	/* the good one */
	YRQoL_Net_ModeFetch(sha);
	{
		uint32_t const id = g_rx[K_MODE].id;
		offer(HOST, id, packSize, sha);
		check("a fitting offer is taken", g_rx[K_MODE].state == MX_RECEIVING);
		unsigned got = 0, total = 0;
		YRQoL_Net_ModeState(&got, &total, NULL, NULL, 0);
		check("... and its size is the progress's total", total == packSize && got == 0);
		chunks(HOST, id, pack, packSize);
		check("all chunks: checking", g_rx[K_MODE].state == MX_CHECKING);
		worker_pass();
		char name[MX_NAME] = "";
		int const st = YRQoL_Net_ModeState(NULL, NULL, NULL, name, sizeof name);
		check("checked and saved under our own name", st == MX_SAVED && !strcmp(name, savedName));
		check("... in Custom Modes, byte for byte, no temp file left", file_is(saved, pack, packSize) && !file_there(MX_MODE_TMP));
	}
	YRQoL_Net_ModeFetch(sha);
	offer(HOST, g_rx[K_MODE].id, packSize, sha);
	chunks(HOST, g_rx[K_MODE].id, pack, packSize);
	worker_pass();
	check("the very same pack already there counts as saved", g_rx[K_MODE].state == MX_SAVED);

	/* a different file under that name: never replaced */
	remove_file(saved);
	write_file(saved, other, otherSize);
	YRQoL_Net_ModeFetch(sha);
	offer(HOST, g_rx[K_MODE].id, packSize, sha);
	chunks(HOST, g_rx[K_MODE].id, pack, packSize);
	worker_pass();
	check("a different file of that name is never replaced", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_TAKEN
		&& file_is(saved, other, otherSize));
	remove_file(saved);

	/* bytes that are what was asked for, but no pack: the check refuses them */
	{
		static const char bad[] = "[Mode]\r\nName=No Rules\r\nBase=Battle\r\n";
		uint8_t badSha[32];
		sha256(bad, sizeof bad - 1, badSha);
		char badName[MX_NAME];
		mode_file_name(badSha, badName);
		wchar_t badPath[MX_NAME + 16];
		_snwprintf(badPath, MX_NAME + 16, L"Custom Modes\\%S", badName);
		YRQoL_Net_ModeFetch(badSha);
		offer(HOST, g_rx[K_MODE].id, sizeof bad - 1, badSha);
		chunks(HOST, g_rx[K_MODE].id, (const uint8_t*)bad, sizeof bad - 1);
		worker_pass();
		check("bytes that fail the mode pack check are refused", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_CHECK);
		check("... and nothing is saved", !file_there(badPath) && !file_there(MX_MODE_TMP));
	}
	/* bytes damaged on the way */
	{
		YRQoL_Net_ModeFetch(sha);
		uint32_t const id = g_rx[K_MODE].id;
		offer(HOST, id, packSize, sha);
		static uint8_t damaged[4096];
		memcpy(damaged, pack, packSize);
		damaged[100] ^= 1;
		chunks(HOST, id, damaged, packSize);
		worker_pass();
		check("bytes whose SHA-256 isn't the pack's are refused", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_HASH
			&& !file_there(saved));
	}
	YRQoL_Net_ModeFetch(sha);
	{
		uint8_t r[5];
		put32(r, g_rx[K_MODE].id);
		r[4] = MXR_CHANGED;
		in(HOST, T_REFUSE, r, 5);
		check("a map REFUSE doesn't end a mode fetch", g_rx[K_MODE].state == MX_ASKING);
		in(HOST, M_REFUSE, r, 5);
		check("the host's refusal ends the fetch", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_REFUSED);
	}
	YRQoL_Net_ModeFetch(sha);
	offer(HOST, g_rx[K_MODE].id, packSize, sha);
	nsent = 0;
	YRQoL_Net_ModeCancel();
	check("a cancel tells the host (mode CANCEL) and forgets the fetch", count(M_CANCEL, HOST) == 1 && g_rx[K_MODE].state == MX_IDLE);
	YRQoL_Net_ModeFetch(sha);
	tick += MX_ASK_GIVE_UP_MS + 1;
	worker_pass();
	check("a host that never answers: given up", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_NO_ANSWER);
	YRQoL_Net_ModeFetch(sha);
	mx_room(0, 0, NULL, NULL, 0);
	worker_pass();
	check("leaving the room ends the fetch", g_rx[K_MODE].state == MX_FAILED && g_rx[K_MODE].reason == MXF_NO_ROOM);

	{
		wchar_t dir[MAX_PATH];
		path_of(L"Custom Modes", dir);
		RemoveDirectoryW(dir);
	}
	printf("%s mapxfer-mode: %d failed\n", failed ? "FAIL" : "PASS", failed);
	return failed ? 1 : 0;
}
