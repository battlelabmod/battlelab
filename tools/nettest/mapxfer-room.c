/* The map transfer of a room (mapxfer.c, custom maps step 3): what a datagram can make
 * the host and the joiner do. The real mapxfer.c with a faked clock and send, no thread, no sockets, no game. The host
 * side is not reached by the one-PC game test (38b: netpeer hosts), so it is checked here. Files go next to this exe.
 * scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#define CreateThread(a, b, c, d, e, f) ((HANDLE)0)   /* the test drives worker_pass() itself */
/* A packet that comes in while the worker waits for the lock: run once, just before the lock is taken. */
static void (*whileWaiting)(void);
static void t_Enter(CRITICAL_SECTION* cs)
{
	void (*f)(void) = whileWaiting;
	whileWaiting = 0;
	if (f) f();
	EnterCriticalSection(cs);
}
#define EnterCriticalSection t_Enter
#include "mapxfer.c"

enum { HOST = 0x0101A8C0, JOINER = 0x0201A8C0, STRANGER = 0x0901A8C0 };
enum { PORT = 0x8813 };   /* 5000, network order */

static int failed;
static struct { uint32_t to; uint16_t port; int type; int len; uint8_t body[MX_CHUNK + 16]; } sent[4096];
static int nsent;

static int t_send(uint32_t addr, uint16_t port, const void* data, int len)
{
	if (nsent < 4096 && mx_is_ours(data, len)) {
		sent[nsent].to = addr;
		sent[nsent].port = port;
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

static uint16_t inPort = PORT;   /* the source port of what comes in */
static void in(uint32_t from, int type, const void* body, int len)
{
	uint8_t f[MX_FRAME_MAX];
	mx_packet(from, inPort, f, build(f, type, body, len));
}

static void req(uint32_t from, uint32_t id, const char* name, const char* digest, uint32_t length)
{
	uint8_t b[8 + MX_NAME + MX_DIGEST] = { 0 };
	put32(b, id);
	put32(b + 4, length);
	strncpy((char*)b + 8, name, MX_NAME - 1);
	strncpy((char*)b + 8 + MX_NAME, digest, MX_DIGEST - 1);
	in(from, T_REQ, b, sizeof b);
}

static void ack(uint32_t from, uint32_t id, uint32_t next, int state)
{
	uint8_t b[9];
	put32(b, id);
	put32(b + 4, next);
	b[8] = (uint8_t)state;
	in(from, T_ACK, b, 9);
}

static void options(const char* text)   /* our game sends its room options */
{
	char pk[475 - 67] = { 0 };
	strncpy(pk, text, sizeof pk - 1);
	mx_options_sent(pk, sizeof pk);
}

static void room_with(int joiners)
{
	uint32_t a[2] = { JOINER, 0x0301A8C0 };
	uint16_t p[2] = { PORT, PORT };
	mx_room(0, 0, a, p, joiners);
}

/* The game folder as a narrow path: these tests run from a plain one. */
static void here(const char* name, char* out)
{
	GetModuleFileNameA(NULL, out, MAX_PATH);
	strcpy(strrchr(out, '\\') + 1, name);
}

static void write_file(const char* name, const void* data, size_t n)
{
	char path[MAX_PATH];
	here(name, path);
	FILE* f = fopen(path, "wb");
	fwrite(data, 1, n, f);
	fclose(f);
}
static int file_there(const char* name)
{
	char path[MAX_PATH];
	here(name, path);
	return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}
static void remove_file(const char* name)
{
	char path[MAX_PATH];
	here(name, path);
	DeleteFileA(path);
}

static void late_chunk(void)   /* 16 ms later, a chunk and an ACK */
{
	tick += 16;
	g_rx[K_MAP].heardAt = tick;
	for (int i = 0; i < MX_MAX_TX; i++) g_tx[K_MAP][i].heardAt = tick;
}

int main(void)
{
	mx_host const host = { t_send, t_log };
	mx_init(&host);
	static uint8_t map[5000];
	for (int i = 0; i < (int)sizeof map; i++) map[i] = (uint8_t)('A' + i % 26);
	write_file("BLNT1.YRM", map, sizeof map);
	static uint8_t mapSha[32];   /* what the host's room text (BLF1) names */
	sha256(map, sizeof map, mapSha);

	/* ---- names and the game's digest ---- */
	check("a plain .yrm name is fine", mapname_ok("BLNT1.YRM") && mapname_ok("My Map 2.yrm") && mapname_ok("x.YRM"));
	check("the name the launcher's Import gives (8 hex letters of the SHA-256) is served, whatever the file was called",
		mapname_ok("1A2B3C4D.yrm") && mapname_ok("00000000.yrm") && mapname_ok("FFFFFFFF.yrm"));
	check("a path, a drive, \"..\" or a wildcard is refused", !mapname_ok("..\\evil.yrm") && !mapname_ok("a/b.yrm") && !mapname_ok("C:x.yrm")
		&& !mapname_ok("a..b.yrm") && !mapname_ok("a*.yrm") && !mapname_ok("a?.yrm") && !mapname_ok("a\"b.yrm") && !mapname_ok("a|b.yrm"));
	check("only .yrm files", !mapname_ok("map.map") && !mapname_ok("map.yrm.exe") && !mapname_ok("map.ini") && !mapname_ok(".yrm"));
	check("device names are refused", !mapname_ok("CON.yrm") && !mapname_ok("nul.yrm") && !mapname_ok("COM1.yrm") && !mapname_ok("lpt9.yrm")
		&& !mapname_ok("aux .yrm") && mapname_ok("CONSOLE.yrm") && mapname_ok("COM10.yrm"));
	check("a space or dot at an end, a control or non-ASCII letter is refused", !mapname_ok(" a.yrm") && !mapname_ok("a .yrm")
		&& !mapname_ok("a..yrm") && !mapname_ok("a\tb.yrm") && !mapname_ok("caf\xe9.yrm"));
	check("41 letters before .yrm are too many, 40 are fine", !mapname_ok("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.yrm")
		&& mapname_ok("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.yrm"));
	{
		char d[MX_DIGEST];
		const char* ok1 = "[Basic]\r\nName=x\r\n[Digest]\r\n1=abc+/=\r\n";
		const char* ok2 = "[Basic]\n[ Digest ]\n 1 = abc+/= ; comment\n";
		const char* two = "[Digest]\r\n1=abc\r\n[Other]\r\n[Digest]\r\n1=abd\r\n";
		const char* keys = "[Digest]\r\n1=abc\r\n1=abd\r\n";
		const char* none = "[Digest]\r\n2=abc\r\n";
		const char* longv = "[Digest]\r\n1=0123456789012345678901234567890123456789\r\n";
		check("the [Digest] value is read as the game reads it", ini_digest((const uint8_t*)ok1, strlen(ok1), d, sizeof d) && !strcmp(d, "abc+/=")
			&& ini_digest((const uint8_t*)ok2, strlen(ok2), d, sizeof d) && !strcmp(d, "abc+/="));
		check("two [Digest] sections, two keys 1, none, or an over-long value: not found",
			!ini_digest((const uint8_t*)two, strlen(two), d, sizeof d) && !ini_digest((const uint8_t*)keys, strlen(keys), d, sizeof d)
			&& !ini_digest((const uint8_t*)none, strlen(none), d, sizeof d) && !ini_digest((const uint8_t*)longv, strlen(longv), d, sizeof d));
		check("a lone CR in the file: not found", !ini_digest((const uint8_t*)"[Digest]\r1=abc\r", 16, d, sizeof d));
		/* a map with no [Digest] at all matches the game's default "No Digest" */
		const char* bare = "[Basic]\r\nName=x\r\n[Map]\r\nSize=0,0,50,50\r\n";
		const char* lower = "[Basic]\r\n[digest]\r\n2=abc\r\n";
		check("no [Digest] section: matches the game's \"No Digest\" only", digest_matches((const uint8_t*)bare, strlen(bare), "No Digest")
			&& !digest_matches((const uint8_t*)bare, strlen(bare), "abc") && !digest_matches((const uint8_t*)bare, strlen(bare), ""));
		check("a [Digest] section without a usable 1=, two of them, or a lone CR: never \"No Digest\"",
			!digest_matches((const uint8_t*)none, strlen(none), "No Digest") && !digest_matches((const uint8_t*)lower, strlen(lower), "No Digest")
			&& !digest_matches((const uint8_t*)two, strlen(two), "No Digest") && !digest_matches((const uint8_t*)"[Basic]\r1=abc\r", 14, "No Digest"));
		check("a [Digest] 1= value still has to be the options' one", digest_matches((const uint8_t*)ok1, strlen(ok1), "abc+/=")
			&& !digest_matches((const uint8_t*)ok1, strlen(ok1), "No Digest"));
	}

	/* ---- the host ---- */
	room_with(1);
	/* Custom Maps: the game folder's file first, then the one there */
	{
		wchar_t at[MAX_PATH];
		char dir[MAX_PATH];
		here("Custom Maps", dir);
		CreateDirectoryA(dir, NULL);
		int const game = map_find("BLNT1.YRM", at);
		check("a map in the game folder is found there", game == 1 && !wcsstr(at, L"Custom Maps"));
		int const none = map_find("BLNT3.YRM", at);
		check("a map nobody has would go to Custom Maps", none == 0 && wcsstr(at, L"\\Custom Maps\\BLNT3.YRM") && !taken("BLNT3.YRM"));
		write_file("Custom Maps\\BLNT3.YRM", map, sizeof map);
		int const mine = map_find("BLNT3.YRM", at);
		check("a map in Custom Maps is found, and its name is taken", mine == 1 && wcsstr(at, L"\\Custom Maps\\BLNT3.YRM") && taken("BLNT3.YRM"));
		write_file("BLNT3.YRM", map, 100);
		int const both = map_find("BLNT3.YRM", at);
		check("the same name in both: the game folder's", both == 1 && !wcsstr(at, L"Custom Maps"));
		remove_file("BLNT3.YRM");
		remove_file("Custom Maps\\BLNT3.YRM");
	}
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BLNT1.YRM,AbCd=:test,0,0,-2,-2,0,0,0:@:");
	check("our options are read: file, digest, length", g_adv.set && !strcmp(g_adv.name, "BLNT1.YRM") && !strcmp(g_adv.digest, "AbCd=") && g_adv.length == 5000);
	options("K0");
	check("a joiner's answer (K0) is not taken for options", g_adv.set && !strcmp(g_adv.name, "BLNT1.YRM"));
	{   /* bug-mapdl-split-options-refused: options of 400+ bytes go out as BLO1 pieces (Phobos RoomOptions.cpp) */
		static char longOpt[900], piece[475 - 67];
		strcpy(longOpt, "3173,0,1,10000,10,1,1,1,1,1,1,0,");
		for (int i = 0; i < 300; i++) strcat(longOpt, "D");   /* a long map description */
		strcat(longOpt, ",2,0,6000,BLSPLIT.YRM,SpLt=:");
		for (int p = 0; p < 8; p++) strcat(longOpt, "Player Name Long 19c,0,0,-2,-2,0,0,0:");   /* 8 players */
		strcat(longOpt, "@:");
		int const len = (int)strlen(longOpt), pieces = (len + 359) / 360;
		check("(the test's options are over 400 bytes, 2 pieces or more)", len >= 400 && pieces >= 2);
		for (int p = 0; p < pieces; p++) {
			int const pl = len - p * 360 < 360 ? len - p * 360 : 360;
			for (int rep = 0; rep < 2; rep++) {   /* each piece goes to every player */
				memset(piece, 0, sizeof piece);
				sprintf(piece, "BLO1,7,%d,%d,", p, pieces);
				memcpy(piece + strlen(piece), longOpt + p * 360, pl);
				mx_options_sent(piece, sizeof piece);
			}
			if (p < pieces - 1)
				check("a room's options in pieces: nothing changes before the last piece", !strcmp(g_adv.name, "BLNT1.YRM"));
		}
		check("... and with all pieces the map is read: file, digest, length",
			g_adv.set && !strcmp(g_adv.name, "BLSPLIT.YRM") && !strcmp(g_adv.digest, "SpLt=") && g_adv.length == 6000);
		/* a newer id starts over: its first piece alone changes nothing */
		memset(piece, 0, sizeof piece);
		strcpy(piece, "BLO1,8,0,3,3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BLNT1.YRM,AbCd=:");
		mx_options_sent(piece, sizeof piece);
		check("a newer id's first piece alone changes nothing", !strcmp(g_adv.name, "BLSPLIT.YRM"));
		memset(piece, 0, sizeof piece);
		strcpy(piece, "BLO1,x,0,1,3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BAD.YRM,AbCd=:");
		mx_options_sent(piece, sizeof piece);
		strcpy(piece, "BLO1,9,3,2,3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BAD.YRM,AbCd=:");
		mx_options_sent(piece, sizeof piece);
		check("a malformed piece is dropped", !strcmp(g_adv.name, "BLSPLIT.YRM"));
		options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BLNT1.YRM,AbCd=:test,0,0,-2,-2,0,0,0:@:");
		check("(back to the short options)", !strcmp(g_adv.name, "BLNT1.YRM"));
	}

	nsent = 0;
	req(STRANGER, 1, "BLNT1.YRM", "AbCd=", 5000);
	worker_pass();
	check("a request from an address not in our room gets no answer at all", nsent == 0 && !g_tx[K_MAP][0].used);

	req(JOINER, 2, "BLNT2.YRM", "AbCd=", 5000);
	req(JOINER, 3, "BLNT1.YRM", "XXXX=", 5000);
	req(JOINER, 4, "BLNT1.YRM", "AbCd=", 4999);
	check("a request for another file, digest or length is refused", count(T_REFUSE, JOINER) == 3 && !g_tx[K_MAP][0].used);

	nsent = 0;
	req(JOINER, 5, "BLNT1.YRM", "AbCd=", 5000);
	worker_pass();
	check("the advertised map is offered", count(T_OFFER, JOINER) == 1 && g_tx[K_MAP][0].used == 1);
	{
		uint8_t sha[32];
		sha256(map, sizeof map, sha);
		int k = -1;
		for (int i = 0; i < nsent; i++) if (sent[i].type == T_OFFER) k = i;
		check("... with its size and SHA-256", k >= 0 && get32(sent[k].body + 4) == 5000 && !memcmp(sent[k].body + 10, sha, 32));
	}
	check("a transfer start is told to our Phobos", YRQoL_Net_MapServeEvent(NULL) == 1);
	nsent = 0;
	ack(STRANGER, 5, 0, 0);
	worker_pass();
	check("an ACK from another address moves nothing", count(T_DATA, JOINER) == 0 && g_tx[K_MAP][0].used == 1);
	ack(JOINER, 5, 0, 0);
	worker_pass();
	check("the joiner's ACK starts the chunks", count(T_DATA, JOINER) == 5 && count(T_DATA, STRANGER) == 0);
	{
		static uint8_t got[5000];
		for (int i = 0; i < nsent; i++)
			if (sent[i].type == T_DATA) memcpy(got + get32(sent[i].body + 4) * MX_CHUNK, sent[i].body + 8, sent[i].len - 8);
		check("... and they are our file", !memcmp(got, map, sizeof map));
	}
	ack(JOINER, 5, 5, 1);
	check("the joiner's \"all there\" ends it", !g_tx[K_MAP][0].used && YRQoL_Net_MapServeEvent(NULL) == 2);

	/* lost chunks are sent again from the gap */
	nsent = 0;
	tick += MX_NEW_ID_MS;   /* a new transfer per player at most once a second */
	req(JOINER, 6, "BLNT1.YRM", "AbCd=", 5000);
	worker_pass();
	ack(JOINER, 6, 0, 0);
	worker_pass();
	nsent = 0;
	tick += MX_RTO_MS + 1;
	ack(JOINER, 6, 2, 0);
	worker_pass();
	check("an answer that took long: the next one gets longer too", count(T_DATA, JOINER) == 0);
	tick += MX_RTO_MS * 3;   /* the way there and back took MX_RTO_MS here: two and a half of those before anything goes again */
	worker_pass();
	check("chunks not acknowledged come again from the lowest missing one", count(T_DATA, JOINER) >= 3 && get32(sent[0].body + 4) == 2);

	/* the host picks another map: the transfer is over */
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,OTHER.YRM,EfGh=:test:@:");
	while (YRQoL_Net_MapServeEvent(NULL)) {}
	check("another map in our options ends what was on its way", !g_tx[K_MAP][0].used);
	nsent = 0;
	req(JOINER, 7, "BLNT1.YRM", "AbCd=", 5000);
	check("... and the old map is refused from then on", count(T_REFUSE, JOINER) == 1);

	/* a file we can't serve */
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,1,97641,NearOreF.MAP,C2h6=:test:@:");
	nsent = 0;
	req(JOINER, 8, "NearOreF.MAP", "C2h6=", 97641);
	check("a map that isn't a .yrm file of ours is refused", count(T_REFUSE, JOINER) == 1 && !g_tx[K_MAP][0].used);
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BLNOFILE.YRM,AbCd=:test:@:");
	while (YRQoL_Net_MapServeEvent(NULL)) {}
	nsent = 0;
	req(JOINER, 9, "BLNOFILE.YRM", "AbCd=", 5000);
	check("a map file we don't have is refused", count(T_REFUSE, JOINER) == 1 && !g_tx[K_MAP][0].used);
	/* bug-map-same-name-dead-end: a refusal that asking again can't change says so (MXR_CANT), and our chat is told */
	{
		int reason = -1;
		for (int i = 0; i < nsent; i++) if (sent[i].type == T_REFUSE) reason = sent[i].body[4];
		check("... as \"can't send\", not as \"changed\"", reason == MXR_CANT);
		unsigned a = 1;
		int const e = YRQoL_Net_MapServeEvent(&a);
		check("... and our room chat is told the file can't be read (event 5, that player)", e == 5 && a == JOINER);
		req(JOINER, 19, "BLNOFILE.YRM", "AbCd=", 5000);
		check("... once: the same player asking again within 10 s adds nothing", YRQoL_Net_MapServeEvent(NULL) == 0);
	}
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,My..Map.yrm,AbCd=:test:@:");
	{
		unsigned a = 1;
		int const e = YRQoL_Net_MapServeEvent(&a);
		check("picking a .yrm whose file name no joiner saves tells our chat at once (event 4, nobody in particular)", e == 4 && a == 0);
		nsent = 0;
		req(JOINER, 20, "My..Map.yrm", "AbCd=", 5000);
		int reason = -1;
		for (int i = 0; i < nsent; i++) if (sent[i].type == T_REFUSE) reason = sent[i].body[4];
		a = 1;
		int const e2 = YRQoL_Net_MapServeEvent(&a);
		check("... a request for it is refused as \"can't send\", and our chat names that player (event 4)", reason == MXR_CANT && e2 == 4 && a == JOINER);
	}
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,4999,BLNT1.YRM,AbCd=:test:@:");
	nsent = 0;
	req(JOINER, 10, "BLNT1.YRM", "AbCd=", 4999);
	check("a file whose size isn't what our options say is refused", count(T_REFUSE, JOINER) == 1 && !g_tx[K_MAP][0].used);

	/* the joiner leaves the room */
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BLNT1.YRM,AbCd=:test:@:");
	tick += MX_NEW_ID_MS;   /* a new transfer per player at most once a second */
	req(JOINER, 11, "BLNT1.YRM", "AbCd=", 5000);
	worker_pass();
	check("(a transfer runs)", g_tx[K_MAP][0].used == 1);
	room_with(0);
	worker_pass();
	check("a player who left the room gets nothing more", !g_tx[K_MAP][0].used);
	room_with(1);
	options("3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,5000,BLNT1.YRM,AbCd=:test:@:");
	tick += MX_NEW_ID_MS;   /* a new transfer per player at most once a second */
	req(JOINER, 12, "BLNT1.YRM", "AbCd=", 5000);
	worker_pass();
	tick += MX_QUIET_MS + 1;
	worker_pass();
	check("a player who goes quiet gets nothing more", !g_tx[K_MAP][0].used);
	req(JOINER, 13, "BLNT1.YRM", "AbCd=", 5000);
	tick += MX_NEW_ID_MS;
	req(JOINER, 14, "BLNT1.YRM", "AbCd=", 5000);
	{
		int n = 0;
		for (int i = 0; i < MX_MAX_TX; i++) n += g_tx[K_MAP][i].used != 0;
		check("one transfer per player: a new request replaces the old", n == 1 && g_tx[K_MAP][0].id == 14);
	}

	/* a flood of new request ids: one transfer, no chat flood */
	while (YRQoL_Net_MapServeEvent(NULL)) {}
	tick += MX_NEW_ID_MS;
	nsent = 0;
	for (uint32_t id = 100; id < 300; id++) {
		req(JOINER, id, "BLNT1.YRM", "AbCd=", 5000);
		ack(JOINER, id, 0, 0);
		tick += 2;   /* 200 requests in 0.4 s */
	}
	worker_pass();
	{
		int starts = 0, stops = 0, e;
		while ((e = YRQoL_Net_MapServeEvent(NULL)) != 0) { starts += e == 1; stops += e == 3; }
		check("200 new request ids in 0.4 s: one new transfer, the first", g_tx[K_MAP][0].used && g_tx[K_MAP][0].id == 100
			&& starts == 1 && stops == 1);
		check("... the others get no answer at all", count(T_REFUSE, JOINER) == 0 && count(T_OFFER, JOINER) <= 1);
	}
	req(JOINER, 100, "BLNT1.YRM", "AbCd=", 5000);
	check("the same request again is still answered at once", g_tx[K_MAP][0].used && g_tx[K_MAP][0].id == 100
		&& !YRQoL_Net_MapServeEvent(NULL));
	tick += MX_NEW_ID_MS;
	req(JOINER, 301, "BLNT1.YRM", "AbCd=", 5000);
	check("a second later a new request is taken (the real joiner asks again every 0.5 s)", g_tx[K_MAP][0].id == 301);
	while (YRQoL_Net_MapServeEvent(NULL)) {}
	tick += MX_NEW_ID_MS;
	ack(JOINER, 301, 0, 2);   /* the player stops it */
	req(JOINER, 302, "BLNT1.YRM", "AbCd=", 5000);
	req(JOINER, 303, "BLNT1.YRM", "AbCd=", 5000);
	ack(JOINER, 303, 0, 2);
	req(JOINER, 304, "BLNT1.YRM", "AbCd=", 5000);
	{
		int starts = 0, e;
		while ((e = YRQoL_Net_MapServeEvent(NULL)) != 0) starts += e == 1;
		check("stop and ask anew in a loop: still one start a second", starts == 1 && g_tx[K_MAP][0].id == 302);
	}

	/* bug-mapxfer-tick-outside-lock: an ACK handled while the worker waits for the lock */
	check("(a transfer runs)", g_tx[K_MAP][0].used);
	whileWaiting = late_chunk;
	worker_pass();
	check("host: an ACK while the worker waits for the lock doesn't stop the transfer", g_tx[K_MAP][0].used);

	/* the answers go to the port our room has for the player, not to the datagram's */
	tick += MX_NEW_ID_MS;
	nsent = 0;
	inPort = 0x3930;   /* 12345 */
	req(JOINER, 400, "BLNT1.YRM", "AbCd=", 5000);
	worker_pass();
	ack(JOINER, 400, 0, 0);
	worker_pass();
	req(JOINER, 400, "BLNT2.YRM", "AbCd=", 5000);   /* refused */
	inPort = PORT;
	{
		int toRoom = 0, toWire = 0;
		for (int i = 0; i < nsent; i++) { toRoom += sent[i].port == PORT; toWire += sent[i].port != PORT; }
		check("a request from another port: offer, chunks and refusal go to the room's port", count(T_OFFER, JOINER) == 1
			&& count(T_DATA, JOINER) > 0 && count(T_REFUSE, JOINER) == 1 && toRoom == nsent && toWire == 0);
	}
	room_with(0);
	worker_pass();
	while (YRQoL_Net_MapServeEvent(NULL)) {}

	/* ---- the joiner ---- */
	mx_room(HOST, PORT, NULL, NULL, 0);
	check("a name we don't save is refused before asking", YRQoL_Net_MapFetch("..\\x.yrm", "d", 100, mapSha) == -2);
	check("a map over 3 MB is refused before asking", YRQoL_Net_MapFetch("BLNT2.YRM", "d", MC_MAX_SIZE + 1, mapSha) == -3);
	nsent = 0;
	check("a fetch asks the room's host", YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha) == 0);
	worker_pass();
	check("... with a REQ to the host only", count(T_REQ, HOST) == 1 && nsent == 1);
	{
		uint8_t o[42] = { 0 };
		uint32_t const id = g_rx[K_MAP].id;
		put32(o, id); put32(o + 4, 5000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		in(STRANGER, T_OFFER, o, 42);
		check("an offer from anyone but the room's host is ignored", g_rx[K_MAP].state == MX_ASKING && !g_rx[K_MAP].data);
		put32(o, id + 1);
		in(HOST, T_OFFER, o, 42);
		check("an offer for another request is ignored", g_rx[K_MAP].state == MX_ASKING && !g_rx[K_MAP].data);
		put32(o, id); put32(o + 4, MC_MAX_SIZE + 1);
		in(HOST, T_OFFER, o, 42);
		check("an offer over 3 MB is refused before a byte is stored", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_TOO_BIG && !g_rx[K_MAP].data);
	}
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
	{
		uint8_t o[42] = { 0 };
		put32(o, g_rx[K_MAP].id); put32(o + 4, 4000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		in(HOST, T_OFFER, o, 42);
		check("an offer of another size than the options' is refused", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_SIZE && !g_rx[K_MAP].data);
	}
	/* a whole file whose hash fits, but it is no map: the check refuses it, nothing is saved */
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
	{
		uint32_t const id = g_rx[K_MAP].id;
		uint8_t o[42] = { 0 };
		put32(o, id); put32(o + 4, 5000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		sha256(map, sizeof map, o + 10);
		in(HOST, T_OFFER, o, 42);
		check("a fitting offer is taken", g_rx[K_MAP].state == MX_RECEIVING);
		uint8_t d[8 + MX_CHUNK];
		put32(d, id); put32(d + 4, 0);
		memcpy(d + 8, map, MX_CHUNK);
		in(STRANGER, T_DATA, d, sizeof d);
		check("a chunk from anyone but the host is ignored", g_rx[K_MAP].got == 0);
		in(HOST, T_DATA, d, 8 + 100);
		check("a chunk of the wrong length is ignored", g_rx[K_MAP].got == 0);
		put32(d + 4, 99);
		in(HOST, T_DATA, d, sizeof d);
		check("a chunk past the end is ignored", g_rx[K_MAP].got == 0);
		for (uint32_t k = 0; k < 5; k++) {
			unsigned const n = k < 4 ? MX_CHUNK : 5000 - 4 * MX_CHUNK;
			put32(d + 4, k);
			memcpy(d + 8, map + k * MX_CHUNK, n);
			in(HOST, T_DATA, d, 8 + n);
		}
		check("all chunks: checking", g_rx[K_MAP].state == MX_CHECKING);
		worker_pass();
		check("bytes that are no map are refused by the map check", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_CHECK);
		check("... and nothing is saved", !file_there("BLNT2.YRM") && !file_there("Custom Maps\\BLNT2.YRM") && !file_there("Custom Maps\\BLMAPDL.TMP"));
	}
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
	{
		uint32_t const id = g_rx[K_MAP].id;
		uint8_t o[42] = { 0 };
		put32(o, id); put32(o + 4, 5000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		sha256(map, sizeof map, o + 10);
		o[10] ^= 1;
		in(HOST, T_OFFER, o, 42);
		check("an offer of another SHA-256 than the host's room text names is refused before a byte is stored",
			g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_HASH && !g_rx[K_MAP].data);
	}
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, NULL);
	{
		uint8_t o[42] = { 0 };
		put32(o, g_rx[K_MAP].id); put32(o + 4, 5000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		sha256(map, sizeof map, o + 10);
		in(HOST, T_OFFER, o, 42);
		check("no SHA-256 from the host's room text: no offer is taken", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_HASH && !g_rx[K_MAP].data);
	}
	{   /* bug-mapxfer-offer-spoof-lan: the host's address from another port is not the host */
		uint8_t o[42] = { 0 }, r[5], d[8 + MX_CHUNK];
		YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
		uint32_t const id = g_rx[K_MAP].id;
		put32(o, id); put32(o + 4, 5000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		memcpy(o + 10, mapSha, 32);
		put32(r, id); r[4] = MXR_CHANGED;
		put32(d, id); put32(d + 4, 0); memcpy(d + 8, map, MX_CHUNK);
		nsent = 0;
		inPort = 0x3930;
		in(HOST, T_OFFER, o, 42);
		in(HOST, T_REFUSE, r, 5);
		check("an offer and a refusal from the host's address but another port are ignored", g_rx[K_MAP].state == MX_ASKING && !g_rx[K_MAP].data && nsent == 0);
		inPort = PORT;
		in(HOST, T_OFFER, o, 42);
		inPort = 0x3930;
		in(HOST, T_DATA, d, sizeof d);
		in(HOST, T_REFUSE, r, 5);
		check("... and so are chunks and a refusal while it receives", g_rx[K_MAP].state == MX_RECEIVING && g_rx[K_MAP].got == 0);
		inPort = PORT;
		in(HOST, T_DATA, d, sizeof d);
		check("... the host's own chunk is taken", g_rx[K_MAP].got == 1);
		whileWaiting = late_chunk;   /* bug-mapxfer-tick-outside-lock */
		worker_pass();
		check("joiner: a chunk while the worker waits for the lock doesn't stop the download", g_rx[K_MAP].state == MX_RECEIVING);
		YRQoL_Net_MapCancel();
	}
	{
		uint8_t bad[32];
		memcpy(bad, mapSha, 32);
		bad[0] ^= 1;
		YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, bad);
		uint32_t const id = g_rx[K_MAP].id;
		uint8_t o[42] = { 0 };
		put32(o, id); put32(o + 4, 5000); o[8] = MX_CHUNK & 0xFF; o[9] = MX_CHUNK >> 8;
		memcpy(o + 10, bad, 32);
		in(HOST, T_OFFER, o, 42);
		uint8_t d[8 + MX_CHUNK];
		put32(d, id);
		for (uint32_t k = 0; k < 5; k++) {
			unsigned const n = k < 4 ? MX_CHUNK : 5000 - 4 * MX_CHUNK;
			put32(d + 4, k);
			memcpy(d + 8, map + k * MX_CHUNK, n);
			in(HOST, T_DATA, d, 8 + n);
		}
		worker_pass();
		check("bytes whose SHA-256 isn't the offer's are refused", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_HASH && !file_there("BLNT2.YRM"));
	}
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
	{
		uint8_t r[5];
		put32(r, g_rx[K_MAP].id);
		r[4] = MXR_CHANGED;
		in(STRANGER, T_REFUSE, r, 5);
		check("a refusal from anyone but the host is ignored", g_rx[K_MAP].state == MX_ASKING);
		in(HOST, T_REFUSE, r, 5);
		check("the host's refusal ends the fetch", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_REFUSED);
		YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
		put32(r, g_rx[K_MAP].id);
		r[4] = MXR_CANT;
		in(HOST, T_REFUSE, r, 5);
		check("a host that can't send the map: its own reason, not \"try again\"", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_CANT);
	}
	/* bug-map-same-name-dead-end: a file of the host's name is already here (the game found no map of that name and
	   digest, so it is another map): not asked for, the download could never be saved */
	nsent = 0;
	check("a map whose file name is taken here is not asked for", YRQoL_Net_MapFetch("BLNT1.YRM", "ZzZz=", 5000, mapSha) == -4
		&& g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_TAKEN);
	worker_pass();
	check("... no REQ goes out", count(T_REQ, HOST) == 0);
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
	tick += MX_ASK_GIVE_UP_MS + 1;
	worker_pass();
	check("a host that never answers: given up", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_NO_ANSWER);
	YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha);
	mx_room(0, 0, NULL, NULL, 0);
	worker_pass();
	check("leaving the room ends the fetch", g_rx[K_MAP].state == MX_FAILED && g_rx[K_MAP].reason == MXF_NO_ROOM);
	check("a fetch outside a room is refused", YRQoL_Net_MapFetch("BLNT2.YRM", "AbCd=", 5000, mapSha) == -1);

	remove_file("BLNT1.YRM");
	printf("%s mapxfer: %d failed\n", failed ? "FAIL" : "PASS", failed);
	return failed ? 1 : 0;
}
