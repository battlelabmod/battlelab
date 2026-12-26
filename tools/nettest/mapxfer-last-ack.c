/* A map or mode pack download whose last "I have all of it" is lost on the way. Host
 * and joiner are both the real mapxfer.c in this one process: what one sends is handed to the other. A faked clock, no
 * thread, no sockets, no game; the two file checks always pass here, so any bytes will do. Files go next to this exe,
 * removed at the end. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <string.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#define CreateThread(a, b, c, d, e, f) ((HANDLE)0)   /* the test drives worker_pass() itself */
#include "../../launcher/mapcheck.h"
#include "../../launcher/modecheck.h"
static void (*duringCheck)(void);   /* what comes in while a file is checked */
static void during(void) { if (duringCheck) duringCheck(); }
static mapcheck_result t_mapcheck(const void* d, size_t n, mapcheck_info* i) { (void)d; (void)n; (void)i; during(); return MC_OK; }
static modecheck_result t_modecheck(const void* d, size_t n, modecheck_info* i) { (void)d; (void)n; (void)i; during(); return MD_OK; }
#define mapcheck_run t_mapcheck
#define modecheck_run t_modecheck
#include "mapxfer.c"

enum { HOST = 0x0101A8C0, JOINER = 0x0201A8C0, STRANGER = 0x0901A8C0 };
enum { PORT = 0x8813 };   /* 5000, network order */
enum { BYTES = 5 * 1024 + 300 };

static int failed, kind;
static struct { uint32_t to; int len; uint8_t f[MX_FRAME_MAX]; } wire[1024];
static int nwire;
static int dones, dropDones, answered;   /* "I have all of it" ACKs sent; how many of them are lost; answered in a check */

static int t_send(uint32_t addr, uint16_t port, const void* data, int len)
{
	const uint8_t* p = (const uint8_t*)data;
	(void)port;
	if ((p[4] & 0x0F) == T_ACK && len == MX_HDR + 9 + MX_TAIL && p[MX_HDR + 8] == 1) {
		dones++;
		if (dropDones > 0) { dropDones--; return 0; }
	}
	if (nwire < 1024) { wire[nwire].to = addr; wire[nwire].len = len; memcpy(wire[nwire].f, data, len); nwire++; }
	return 0;
}
static void t_log(const char* fmt, ...) { (void)fmt; }

static void check(const char* what, int ok)
{
	printf("%s %s: %s\n", ok ? "ok  " : "FAIL", kname[kind], what);
	failed += !ok;
}

/* Everything on the wire arrives, answers included; then the clock and both workers (one thread here) go on. */
static void step(void)
{
	worker_pass();
	for (int i = 0; i < nwire; i++) mx_packet(wire[i].to == HOST ? JOINER : HOST, PORT, wire[i].f, wire[i].len);
	nwire = 0;
	tick += 50;
}

/* The last chunk once more, from this address. */
static void repeat(uint32_t from, uint32_t id)
{
	uint8_t d[8 + MX_CHUNK] = { 0 }, f[MX_FRAME_MAX];
	put32(d, id);
	put32(d + 4, BYTES / MX_CHUNK);
	mx_packet(from, PORT, f, build(f, TY(kind, T_DATA), d, 8 + BYTES % MX_CHUNK));
}
static void in_check(void)
{
	int const before = dones;
	repeat(HOST, g_rx[kind].id);
	answered = dones - before;
}

static void write_file(const wchar_t* name, const void* data, size_t n)
{
	wchar_t path[MAX_PATH];
	game_path_w(name, path, MAX_PATH);
	FILE* f = _wfopen(path, L"wb");
	fwrite(data, 1, n, f);
	fclose(f);
}
static void remove_file(const wchar_t* name)
{
	wchar_t path[MAX_PATH];
	game_path_w(name, path, MAX_PATH);
	DeleteFileW(path);
}

/* One download from ask to saved, its first `lost` last ACKs lost. Returns the host's events as digits (12 = started,
   has it all; 13 = started, stopped). */
static int run(int lost, const uint8_t* data, const uint8_t sha[32])
{
	int events = 0, e;
	unsigned who;
	while (serve_event(kind, &who)) {}
	dones = 0;
	dropDones = lost;
	tick += 60000;
	if (kind == K_MAP) {
		remove_file(L"BLNTA.YRM");
		YRQoL_Net_MapFetch("BLNTA.YRM", "AbCd=", BYTES, sha);
		write_file(L"BLNTA.YRM", data, BYTES);   /* the host's own file: the same folder here, so only now */
	} else {
		YRQoL_Net_ModeFetch(sha);
	}
	for (int i = 0; i < 400; i++) {   /* 20 seconds: past MX_QUIET_MS */
		step();
		while ((e = serve_event(kind, &who)) != 0) events = events * 10 + e;
	}
	return events;
}

int main(void)
{
	mx_host const host = { t_send, t_log };
	static uint8_t data[BYTES];
	uint8_t sha[32];
	uint32_t a[1] = { JOINER };
	uint16_t p[1] = { PORT };
	wchar_t packPath[MAX_PATH], saved[MAX_PATH];
	char opts[100];
	mx_init(&host);
	mx_room(HOST, PORT, a, p, 1);
	int n = sprintf((char*)data, "[Basic]\r\nName=Ack Test\r\n[Digest]\r\n1=AbCd=\r\n;");
	memset(data + n, 'x', BYTES - n);
	sha256(data, BYTES, sha);
	sprintf(opts, "1,0,%u,BLNTA.YRM,AbCd=:", (unsigned)BYTES);
	mx_options_sent(opts, (int)strlen(opts));
	write_file(L"BLNTA.PACK", data, BYTES);
	game_path_w(L"BLNTA.PACK", packPath, MAX_PATH);
	YRQoL_Net_ModeAdvertise(sha, packPath);

	for (kind = 0; kind < K_N; kind++) {
		mx_rx* const x = &g_rx[kind];
		check("nothing lost: the host counts it as done", run(0, data, sha) == 12 && x->state == MX_SAVED && dones == 1);
		check("the last ACK lost: the host sends again, is answered and counts it as done", run(1, data, sha) == 12 && x->state == MX_SAVED && dones >= 2);
		check("... lost three times over: still done", run(3, data, sha) == 12 && x->state == MX_SAVED);
		int const before = dones;
		repeat(STRANGER, x->id);
		repeat(HOST, x->id + 1);
		check("a repeat from another address or of another transfer is not answered", dones == before);
		repeat(HOST, x->id);
		check("a repeat of this one is", dones == before + 1);
		nwire = 0;
		duringCheck = in_check;
		answered = 0;
		run(1, data, sha);
		duringCheck = 0;
		check("a repeat while the file is checked is answered too", answered == 1);
		_snwprintf(saved, MAX_PATH, L"Custom Modes\\%S", x->name);
		if (kind == K_MODE) remove_file(saved);
	}
	remove_file(L"BLNTA.YRM");
	remove_file(L"BLNTA.PACK");
	printf("%s mapxfer-last-ack: %d failed\n", failed ? "FAIL" : "PASS", failed);
	return failed ? 1 : 0;
}
