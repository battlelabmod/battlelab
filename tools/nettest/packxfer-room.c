/* The terrain pack transfer of a room (packxfer.c): host and joiner in one process, over a made-up way with delay, loss and a
 * slowest link, on a made-up clock; the files are real, next to this exe (its "Custom Maps" folder is made and removed).
 * scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static double clock_ms = 1000;
static double t_now(void) { return clock_ms; }
#define PX_NOW t_now
#define PX_TEST 1
#include "mapxfer.c"
#undef put32
#define put32 px_put32
#define get32 px_get32
#define from_host px_from_host
#define on_req px_on_req
#define on_offer px_on_offer
#define on_data px_on_data
#define on_refuse px_on_refuse
#include "packxfer.c"

enum { HOST = 0x0101A8C0, JOINER = 0x0201A8C0, STRANGER = 0x0901A8C0, PORT = 0x8813 };
static int failed;
static void check(const char* what, int ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); failed += !ok; }

/* ---- the way: each datagram arrives after delay ms and its turn on a link of rate bytes a ms (0 = any), or never ---- */
typedef struct { double at; uint32_t to; int len; uint8_t d[PX_CHUNK + 64]; } pkt;
static pkt* way;
static int nway, dropped, sentTo[16], cut;
static double delay_ms = 20, rate, linkFree, worstQueue;
static double busy_ms, busyAt;   /* a busy Wi-Fi: once chunks flow all of them take that much longer; 100 ms without any and it is quick again */
static double jitter_ms;   /* Wi-Fi: each datagram up to that much later, now and then four times as much */
static double poll_ms;   /* a LAN game reads its socket only when its turn comes: that often, 0 = at once */
static int loss_permille, queue_max = 1 << 30;
static uint8_t* spoil;   /* a chunk index to damage, with a right checksum */
static uint32_t spoilIndex;
static uint32_t rnd = 12345;
static uint32_t rand32(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return rnd; }

static int t_send(uint32_t addr, uint16_t port, const void* data, int len)
{
	int const type = ((const uint8_t*)data)[4] & 15;
	(void)port;
	sentTo[type]++;
	if (cut || (int)(rand32() % 1000) < loss_permille) { dropped++; return 0; }
	double at = clock_ms;
	if (rate && type == P_DATA) {
		double const start = linkFree > clock_ms ? linkFree : clock_ms;
		if ((start - clock_ms) * rate > queue_max) { dropped++; return 0; }
		linkFree = start + len / rate;
		at = linkFree;
		if (clock_ms > 60000 + 1000 || 1) if (start - clock_ms > worstQueue) worstQueue = start - clock_ms;
	}
	if (nway == 20000) { dropped++; return 0; }
	pkt* const p = &way[nway++];
	p->at = at + delay_ms;
	if (busy_ms && type == P_DATA) {
		static double from;
		if (clock_ms - busyAt > 100) from = clock_ms;
		busyAt = clock_ms;
		if (clock_ms - from > 50) p->at += busy_ms;
	}
	if (jitter_ms) p->at += jitter_ms * (rand32() % 1000) / 1000.0 * (rand32() % 20 ? 1 : 4);
	if (poll_ms) {   /* the next turn of the game that gets it, the two out of step; a turn now and then takes long */
		double const own = addr == HOST ? 0 : poll_ms * 0.4;
		double k = (double)(long long)((p->at - own) / poll_ms + 1);
		if ((long long)k % 7 == 3) k += 1;
		p->at = k * poll_ms + own;
	}
	p->to = addr;
	p->len = len;
	memcpy(p->d, data, len);
	if (type == P_DATA && spoil && get32(p->d + MX_HDR + 4) == spoilIndex) {
		uint8_t body[PX_CHUNK + PX_DATA_HDR];
		int const n = len - MX_HDR - MX_TAIL;
		memcpy(body, p->d + MX_HDR, n);
		body[PX_DATA_HDR] ^= 1;
		mx_frame(p->d, PTY(P_DATA), body, n);
	}
	return 0;
}
static char lastLog[256];
static void t_log(const char* fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(lastLog, sizeof lastLog, fmt, a); va_end(a); }

static void step(void)   /* 5 ms */
{
	clock_ms += 5;
	int const n = nway;
	int keep = 0;
	static pkt now;
	for (int i = 0; i < n; i++) {
		if (way[i].at > clock_ms) { if (keep != i) way[keep] = way[i]; keep++; continue; }
		now = way[i];
		mx_packet(now.to == HOST ? JOINER : HOST, PORT, now.d, now.len);   /* answers go to the end of the list */
	}
	memmove(&way[keep], &way[n], (size_t)(nway - n) * sizeof *way);
	nway = keep + nway - n;
	px_pass();
}

static int state(unsigned* got, int* reason) { unsigned total; return YRQoL_Net_PackState(got, &total, reason); }
static double run(double maxMs, int until, unsigned atBytes)
{
	double const from = clock_ms;
	unsigned got;
	int why;
	while (clock_ms - from < maxMs) { step(); int const s = state(&got, &why); if (s == until || s == PX_FAILED || (atBytes && got >= atBytes)) break; }
	return clock_ms - from;
}
static int events(void) { unsigned a; int k, all = 0; while ((k = YRQoL_Net_PackServeEvent(&a)) != 0) all = all * 10 + k; return all; }

/* ---- packs ---- */
static wchar_t exeDir[MAX_PATH], src[MAX_PATH], store[MAX_PATH];
static void write_file(const wchar_t* path, const void* d, unsigned n) { DWORD put; HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL); WriteFile(h, d, n, &put, NULL); CloseHandle(h); }
static void w32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

/* A small sound pack: one .mix with a snow list (964 tiles, the stock number) and a lot that isn't terrain, to make it big. */
static unsigned make_mix(uint8_t** out, unsigned filler)
{
	static char ini[16384];
	int n = sprintf(ini, "[General]\r\nRampBase=1\r\nRampSmooth=2\r\n"), tiles = 964, set = 0;   /* packread.h wants its ramps named */
	while (tiles > 0) { int const k = tiles > 60 ? 60 : tiles; n += sprintf(ini + n, "[TileSet%04d]\r\nSetName=S\r\nFileName=ts%02d\r\nTilesInSet=%d\r\n", set, set, k); tiles -= k; set++; }
	uint32_t const idA = pr_name_id("snowmd.ini"), idB = pr_name_id("filler.bin");
	unsigned const head = 4 + 6 + 24, size = head + n + filler;
	uint8_t* d = (uint8_t*)calloc(size, 1);
	d[4] = 2;
	w32(d + 6, n + filler);
	int const aFirst = (int32_t)idA < (int32_t)idB;
	uint8_t* const a = d + 10 + (aFirst ? 0 : 12);
	uint8_t* const b = d + 10 + (aFirst ? 12 : 0);
	w32(a, idA); w32(a + 4, 0); w32(a + 8, n);
	w32(b, idB); w32(b + 4, n); w32(b + 8, filler);
	memcpy(d + head, ini, n);
	for (unsigned i = 0; i < filler; i++) d[head + n + i] = (uint8_t)rand32();
	*out = d;
	return size;
}

static void unhex(const wchar_t* h, uint8_t id[32]) { for (int i = 0; i < 32; i++) { unsigned v; swscanf(h + 2 * i, L"%2x", &v); id[i] = (uint8_t)v; } }
static int there(const wchar_t* idHex, const wchar_t* tail) { wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%s%s%s", store, idHex, tail); return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static void gone(const wchar_t* idHex, const wchar_t* tail) { wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%s%s%s", store, idHex, tail); part_delete(p); }
static void rooms(uint32_t host, int joiner) { uint32_t a = JOINER; uint16_t p = PORT; mx_room(host, PORT, &a, &p, joiner); }
static void idle(int n) { while (n--) step(); }

int main(void)
{
	mx_host h = { t_send, t_log };
	uint8_t *a, *b, id[32], badId[32];
	wchar_t hex[PACKSTORE_ID], badHex[PACKSTORE_ID], pa[MAX_PATH], pb[MAX_PATH], bad[MAX_PATH], pbad[MAX_PATH];
	const wchar_t* paths[2];
	unsigned got;
	int why;
	way = (pkt*)malloc(20000 * sizeof *way);
	mx_init(&h);
	px_init(&h);
	GetModuleFileNameW(NULL, exeDir, MAX_PATH);
	wcsrchr(exeDir, L'\\')[1] = 0;
	packstore_dir(exeDir, store);
	swprintf(src, MAX_PATH, L"%spackxfer-src", exeDir);
	swprintf(bad, MAX_PATH, L"%spackxfer-bad", exeDir);
	CreateDirectoryW(src, NULL);
	CreateDirectoryW(bad, NULL);
	swprintf(pa, MAX_PATH, L"%s\\expandmd07.mix", src);
	swprintf(pb, MAX_PATH, L"%s\\Expandmd06.mix", src);
	swprintf(pbad, MAX_PATH, L"%s\\expandmd07.mix", bad);
	unsigned const na = make_mix(&a, 6000001), nb = make_mix(&b, 1500000);
	write_file(pa, a, na);
	write_file(pb, b, nb);
	write_file(pbad, a, na / 2);   /* a file that is no sound pack, honestly named by its id */
	paths[0] = pb; paths[1] = pa;
	check("a made-up pack has an id", packstore_id(paths, 2, hex));
	unhex(hex, id);
	paths[0] = pbad;
	packstore_id(paths, 1, badHex);
	unhex(badHex, badId);
	gone(hex, L""); gone(hex, L".part"); gone(badHex, L""); gone(badHex, L".part");

	/* names */
	check("names: a pack's own are fine", pack_name_ok(L"expandmd07.mix") && pack_name_ok(L"My pack \x4E2D.MIX"));
	check("names: no paths, devices, other kinds", !pack_name_ok(L"..\\a.mix") && !pack_name_ok(L"a/b.mix") && !pack_name_ok(L"c:x.mix") && !pack_name_ok(L"NUL.mix")
		&& !pack_name_ok(L"com1.mix") && !pack_name_ok(L"con .mix") && !pack_name_ok(L"a.dll") && !pack_name_ok(L"a.mix.exe") && !pack_name_ok(L".mix") && !pack_name_ok(L" a.mix"));

	/* not asked for, or no room */
	check("no room: no download", YRQoL_Net_PackFetch(id, 0) == -1 && state(&got, &why) == PX_FAILED && why == PXF_NO_ROOM);
	rooms(HOST, 1);   /* both roles in one process: we host JOINER's room and are in HOST's */

	/* the host has nothing to offer */
	YRQoL_Net_PackFetch(id, 0);
	run(20000, PX_SAVED, 0);
	check("a host that names no pack: refused", state(&got, &why) == PX_FAILED && why == PXF_REFUSED);

	/* a good way: 20 ms there, 20 back */
	YRQoL_Net_PackAdvertise(id, 0, src);
	YRQoL_Net_PackFetch(id, 0);
	double t = run(60000, PX_SAVED, 0);
	printf("     good way: %.1f MB in %.2f s\n", (na + nb) / 1048576.0, t / 1000);
	check("a pack of two files arrives, checked, under its id", state(&got, &why) == PX_SAVED && there(hex, L"\\expandmd07.mix") && there(hex, L"\\Expandmd06.mix") && got == na + nb);
	check("nothing else stays: no .part, no resume.bin", !there(hex, L".part") && !there(hex, L"\\resume.bin"));
	idle(100);
	check("the host's chat hears: started, done", events() == 12);
	check("on a good way: over 3 MB a second", (na + nb) / 1048576.0 / (t / 1000) > 3);
	{
		wchar_t p[MAX_PATH], again[PACKSTORE_ID], q[MAX_PATH];
		swprintf(p, MAX_PATH, L"%s%s\\expandmd07.mix", store, hex);
		swprintf(q, MAX_PATH, L"%s%s\\Expandmd06.mix", store, hex);
		paths[0] = p; paths[1] = q;
		check("byte for byte the host's", packstore_id(paths, 2, again) && !wcscmp(again, hex));
	}
	memset(sentTo, 0, sizeof sentTo);
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 0);
	check("already there: said before a chunk is sent", !sentTo[P_DATA]);
	check("already there: never replaced", state(&got, &why) == PX_FAILED && why == PXF_TAKEN && there(hex, L"\\expandmd07.mix") && !there(hex, L".part"));
	gone(hex, L"");
	events();

	/* lossy and slow: 1 MB/s, 60 ms each way, 2% lost, a router that keeps 300 KB */
	idle(300);
	delay_ms = 60; rate = 1000; loss_permille = 20; queue_max = 300000; linkFree = 0; worstQueue = 0;
	YRQoL_Net_PackFetch(id, 0);
	t = run(300000, PX_SAVED, 0);
	printf("     1 MB/s, 120 ms, 2%% lost: %.1f s, longest queue %.0f ms\n", t / 1000, worstQueue);
	check("lossy and slow: it arrives all the same", state(&got, &why) == PX_SAVED);
	gone(hex, L"");
	idle(300);

	/* no loss, 250 KB/s, a router that keeps 4 seconds: our own queue must stay short */
	loss_permille = 0; rate = 250; delay_ms = 30; queue_max = 1000000; worstQueue = 0;
	YRQoL_Net_PackFetch(id, 0);
	run(6000, PX_SAVED, 0);   /* past the climb */
	worstQueue = 0;
	t = run(300000, PX_SAVED, 0) + 6000;
	printf("     250 KB/s: %.1f s, longest queue after the start %.0f ms\n", t / 1000, worstQueue);
	check("a slow upload: the room waits 200 ms behind the pack at most", state(&got, &why) == PX_SAVED && worstQueue < 200);
	check("a slow upload: 80% of the link used", (na + nb) / 250.0 / t > 0.8);
	gone(hex, L"");
	idle(2000);
	events();

	/* Wi-Fi: a fast link that makes some chunks late and drops a few: no queue of ours, so no reason to slow down. least: about
	   what the pace before 2026-12-24 did here (3.8, 1.9, 0.3, 2.3 and 0.6 MB/s); a two-PC run showed what these ways show */
	{
		static struct { double delay, jitter, busy; int loss; double least; } const wifi[] = { { 3, 6, 0, 2, 3 }, { 10, 15, 0, 5, 1.9 }, { 25, 30, 0, 10, 0.33 }, { 2, 10, 50, 0, 2.3 }, { 2, 10, 70, 1, 0.58 } };
		for (int w = 0; w < 5; w++) {
			busy_ms = wifi[w].busy; delay_ms = wifi[w].delay; jitter_ms = wifi[w].jitter; loss_permille = wifi[w].loss; rate = 5000; queue_max = 300000;
			YRQoL_Net_PackFetch(id, 0);
			t = run(300000, PX_SAVED, 0);
			printf("     Wi-Fi, %.0f ms (%.0f more when busy), up to %.0f ms late, %.1f%% lost: %.1f s, %.2f MB/s\n", delay_ms, busy_ms, jitter_ms, loss_permille / 10.0, t / 1000, (na + nb) / t / 1048.576);
			check("Wi-Fi: no slower for it", state(&got, &why) == PX_SAVED && (na + nb) / t / 1048.576 > wifi[w].least);
			gone(hex, L"");
			jitter_ms = busy_ms = 0; loss_permille = 0;
			idle(2000);
			events();
		}
	}

	/* a LAN: any speed, but both games read only every 60 ms, sometimes 120 */
	rate = 0; delay_ms = 1; queue_max = 1 << 30; poll_ms = 60;
	YRQoL_Net_PackFetch(id, 0);
	t = run(300000, PX_SAVED, 0);
	printf("     LAN, read every 60 ms: %.1f s, %.2f MB/s\n", t / 1000, (na + nb) / 1048576.0 / (t / 1000));
	check("a LAN game that reads in bursts: over 1.5 MB a second", state(&got, &why) == PX_SAVED && (na + nb) / 1048576.0 / (t / 1000) > 1.5);
	poll_ms = 0;
	gone(hex, L"");
	idle(300); events();

	/* cut off, then on again */
	rate = 0; delay_ms = 20; queue_max = 1 << 30;
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 4000000);
	cut = 1;
	run(20000, PX_SAVED, 0);
	check("the way is cut: the download fails, what came stays", state(&got, &why) == PX_FAILED && why == PXF_NO_ANSWER && there(hex, L".part\\resume.bin"));
	idle(200);
	check("the host's chat hears: started, stopped", events() == 13);
	cut = 0; nway = 0;
	memset(sentTo, 0, sizeof sentTo);
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 0);
	printf("     going on: %d of %u chunks sent again\n", sentTo[P_DATA], (na + nb) / 1024);
	check("asked again: it goes on where it stopped", state(&got, &why) == PX_SAVED && sentTo[P_DATA] * 1024.0 < (na + nb) * 0.6);
	gone(hex, L"");

	/* stopped by the player */
	idle(300); events();
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 2000000);
	YRQoL_Net_PackCancel();
	idle(50);
	check("the player stops it: idle, the host hears, what came stays", state(&got, &why) == PX_IDLE && events() == 13 && there(hex, L".part\\resume.bin"));

	/* the host picks another map in the middle */
	idle(300);
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 4000000);
	YRQoL_Net_PackAdvertise(NULL, 0, NULL);
	idle(10);
	{
		wchar_t p[MAX_PATH];
		HANDLE f;
		swprintf(p, MAX_PATH, L"%s\\expandmd07.mix", src);
		f = CreateFileW(p, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
		check("the host names no pack any more: its files are free", f != INVALID_HANDLE_VALUE);
		if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
	}
	YRQoL_Net_PackCancel();
	idle(300); events();

	/* bytes changed on the way with a right checksum: refused at the end, nothing kept */
	YRQoL_Net_PackAdvertise(id, 0, src);
	gone(hex, L".part");
	spoil = a; spoilIndex = 77;
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 0);
	check("a changed byte: not saved, and nothing kept", state(&got, &why) == PX_FAILED && why == PXF_HASH && !there(hex, L"") && !there(hex, L".part"));
	spoil = NULL;

	/* an honest id over a file that is no sound pack */
	idle(300); events();
	YRQoL_Net_PackAdvertise(badId, 0, bad);
	YRQoL_Net_PackFetch(badId, 0);
	run(60000, PX_SAVED, 0);
	check("a damaged pack: the check refuses it, nothing kept", state(&got, &why) == PX_FAILED && why == PXF_CHECK && !there(badHex, L"") && !there(badHex, L".part"));

	/* the host's files are no longer the pack */
	idle(300); events();
	YRQoL_Net_PackAdvertise(id, 0, bad);
	YRQoL_Net_PackFetch(id, 0);
	run(60000, PX_SAVED, 0);
	check("the host's files aren't the pack: it can't send it", state(&got, &why) == PX_FAILED && why == PXF_CANT);

	/* what strangers and a lying host can do */
	{
		static uint8_t o[1100], f[1200];
		int n;
		idle(300);
		YRQoL_Net_PackAdvertise(id, 0, src);
		YRQoL_Net_PackFetch(id, 0);
		run(5000, PX_RECEIVING, 0);
		idle(5);
		uint32_t const get = g_get.id;
		unsigned const had = g_get.got;
		memset(o, 0x55, sizeof o);
		px_put32(o, get); px_put32(o + 4, g_get.low);
		n = mx_frame(f, PTY(P_DATA), o, PX_DATA_HDR + 1024);
		mx_packet(STRANGER, PORT, f, n);
		mx_packet(HOST, PORT + 1, f, n);
		px_put32(o + 4, 7000);   /* never asked for yet */
		n = mx_frame(f, PTY(P_DATA), o, PX_DATA_HDR + 1024);
		mx_packet(HOST, PORT, f, n);
		check("chunks from a stranger, another port, or not asked for: dropped", g_get.got == had);
		memset(sentTo, 0, sizeof sentTo);
		px_put32(o, 99); memcpy(o + 4, id, 32); o[36] = 0;
		n = mx_frame(f, PTY(P_REQ), o, 37);
		mx_packet(STRANGER, PORT, f, n);
		check("a request from outside the room: no answer", !sentTo[P_OFFER] && !sentTo[P_REFUSE] && !sentTo[P_WAIT]);
		YRQoL_Net_PackCancel();
		idle(300);
		YRQoL_Net_PackAdvertise(NULL, 0, NULL);
		int took = 0;
		for (int i = 0; i < 20000; i++) {   /* offers made of noise around a right head */
			cut = 1;
			YRQoL_Net_PackFetch(id, 0);
			for (int k = 0; k < 700; k++) o[k] = (uint8_t)rand32();
			px_put32(o, g_get.id); o[4] = 0; o[5] = 4;
			o[6] = (uint8_t)(rand32() % 10);
			if (i & 1) { o[43] = (uint8_t)(rand32() % 70); o[10] = 0; }
			n = mx_frame(f, PTY(P_OFFER), o, 7 + rand32() % 600);
			mx_packet(HOST, PORT, f, n);
			took += g_get.state == PX_RECEIVING;
			YRQoL_Net_PackCancel();
		}
		cut = 0;
		check("20,000 made-up offers: none taken", !took);
	}
	idle(300);
	gone(hex, L""); gone(hex, L".part");
	DeleteFileW(pa); DeleteFileW(pb); DeleteFileW(pbad);
	RemoveDirectoryW(src); RemoveDirectoryW(bad);
	RemoveDirectoryW(store);
	return failed;
}
