/* Several players download the host's terrain pack at once: the real host and
 * three real joiners (packxfer.c) in one process, all on the host's one slow upload, on a made-up clock. The helpers and the
 * made-up packs are packxfer-room.c's; a joiner's state is swapped in when its turn comes, and each has a store of its own.
 * scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
static DWORD WINAPI t_GetTickCount(void);
#define GetTickCount t_GetTickCount
#define CreateThread(a, b, c, d, e, f) ((HANDLE)0)   /* the test drives the map's worker_pass() itself */
#define main room_main
#include "packxfer-room.c"
#undef main

static DWORD WINAPI t_GetTickCount(void) { return (DWORD)clock_ms; }

enum { N = 3 };
#define BEFORE_LAN 0.48    /* s, measured here with 64 chunks always on the way */
#define BEFORE_POLL 2.88
#define BEFORE_FAST 1.60
static uint32_t const addr[N] = { 0x0201A8C0, 0x0301A8C0, 0x0401A8C0 };
static char getOf[N][sizeof g_get], diskOf[N][sizeof g_disk];
static int cur;
static void use(int k)
{
	if (k != cur) {
		memcpy(getOf[cur], &g_get, sizeof g_get); memcpy(diskOf[cur], &g_disk, sizeof g_disk);
		memcpy(&g_get, getOf[k], sizeof g_get); memcpy(&g_disk, diskOf[k], sizeof g_disk);
		cur = k;
	}
	wchar_t s[16];
	swprintf(s, 16, L"several%d", k + 1);
	SetEnvironmentVariableW(L"YRQOL_TEST_PACKSTORE", s);
}

/* ---- the way: every player's chunks wait their turn on the host's one link; then the player's own distance ---- */
typedef struct { double at; uint32_t to, from; int len; uint8_t d[PX_CHUNK + 64]; } pkt3;
static pkt3* w3;
static int n3, lost3, full3;
static double poll3;   /* a LAN game reads its socket only that often (0 = at once) */
static double far_ms[N] = { 30, 30, 30 }, up = 250, free3, keep3 = 1000000;   /* bytes a ms; bytes the router keeps */
static double qWorst, qSum; static int qN;      /* how long a chunk (so also a packet of the room) waits on the link */
static unsigned bytesTo[N];
static int which(uint32_t a) { for (int i = 0; i < N; i++) if (addr[i] == a) return i; return -1; }

static int send3(uint32_t to, uint16_t port, const void* data, int len)
{
	int const kind = ((const uint8_t*)data)[4] >> 4;   /* 0 a map, 1 a mode, 2 a pack: the map is player 2's, the mode player 3's */
	int const k = to != HOST ? which(to) : kind == 2 ? cur : 1 + kind;
	double at = clock_ms;
	(void)port;
	if (k < 0 || n3 == 20000) { lost3++; return 0; }
	if (to != HOST) {   /* the host's upload, whatever it carries */
		double const start = free3 > clock_ms ? free3 : clock_ms;
		if ((start - clock_ms) * up > keep3) { full3++; return 0; }
		free3 = start + len / up;
		at = free3;
		if (start - clock_ms > qWorst) qWorst = start - clock_ms;
		if (len > 500) bytesTo[k] += len;
	}
	pkt3* const p = &w3[n3++];
	p->at = at + far_ms[k];
	if (poll3) p->at = ((double)(long long)(p->at / poll3 + 1)) * poll3 + (to == HOST ? 0 : poll3 * 0.4);
	p->to = to;
	p->from = to == HOST ? addr[k] : HOST;
	p->len = len;
	memcpy(p->d, data, len);
	return 0;
}

static void step3(void)   /* 5 ms */
{
	clock_ms += 5;
	int const n = n3;
	int keep = 0;
	static pkt3 now;
	for (int i = 0; i < n; i++) {
		if (w3[i].at > clock_ms) { if (keep != i) w3[keep] = w3[i]; keep++; continue; }
		now = w3[i];
		if (now.to != HOST) use(which(now.to));
		mx_packet(now.from, PORT, now.d, now.len);
	}
	memmove(&w3[keep], &w3[n], (size_t)(n3 - n) * sizeof *w3);
	n3 = keep + n3 - n;
	worker_pass();
	serve_pass();
	for (int k = 0; k < N; k++) { use(k); get_pass(); }
	qSum += free3 > clock_ms ? free3 - clock_ms : 0;
	qN++;
}

static int st(int k, unsigned* got, int* why) { unsigned total; use(k); return YRQoL_Net_PackState(got, &total, why); }
static unsigned gotOf(int k) { unsigned g; int w; st(k, &g, &w); return g; }
static double doneAt[N];
static void go3(double ms)
{
	double const to = clock_ms + ms;
	while (clock_ms < to) {
		step3();
		int busy = 0;
		for (int k = 0; k < N; k++) {
			unsigned g; int w; int const s = st(k, &g, &w);
			if (s == PX_SAVED && !doneAt[k]) doneAt[k] = clock_ms;
			busy |= s >= PX_ASKING && s <= PX_CHECKING;
		}
		if (!busy) break;
	}
}
static void queue0(void) { qWorst = qSum = 0; qN = 0; }
static uint8_t idG[32];
static wchar_t hexG[PACKSTORE_ID];
static void ask(int k) { doneAt[k] = 0; use(k); YRQoL_Net_PackFetch(idG, 0); }
static void members(int n) { static uint16_t const ports[N] = { PORT, PORT, PORT }; mx_room(HOST, PORT, addr, ports, n); }
static void store_of(int k, wchar_t out[MAX_PATH]) { swprintf(out, MAX_PATH, L"%sseveral%d\\Custom Maps\\Terrain Packs\\", exeDir, k + 1); }
static void clean(void)
{
	for (int k = 0; k < N; k++) {
		wchar_t s[MAX_PATH], p[MAX_PATH];
		use(k); YRQoL_Net_PackCancel(); get_pass();
		store_of(k, s);
		swprintf(p, MAX_PATH, L"%s%s", s, hexG); part_delete(p);
		swprintf(p, MAX_PATH, L"%s%s.part", s, hexG); part_delete(p);
	}
	go3(500); for (int i = 0; i < 400; i++) step3();
	while (events()) {}
	free3 = 0;
	for (int k = 0; k < N; k++) { doneAt[k] = 0; bytesTo[k] = 0; }
	queue0();
}
static int saved(int k)
{
	unsigned g; int w; wchar_t s[MAX_PATH], p[MAX_PATH], q[MAX_PATH], id[PACKSTORE_ID];
	const wchar_t* paths[2] = { p, q };
	if (st(k, &g, &w) != PX_SAVED) { printf("     player %d: state %d, reason %d, %u bytes (%s)\n", k + 1, st(k, &g, &w), w, g, g_get.detail); return 0; }
	store_of(k, s);
	swprintf(p, MAX_PATH, L"%s%s\\expandmd07.mix", s, hexG);
	swprintf(q, MAX_PATH, L"%s%s\\Expandmd06.mix", s, hexG);
	return packstore_id(paths, 2, id) && !wcscmp(id, hexG);
}
static void said(const char* what, double from)
{
	printf("     %s: done after %.1f / %.1f / %.1f s; the link's queue %.0f ms on average, %.0f at worst\n", what,
		doneAt[0] ? (doneAt[0] - from) / 1000 : 0, doneAt[1] ? (doneAt[1] - from) / 1000 : 0, doneAt[2] ? (doneAt[2] - from) / 1000 : 0, qN ? qSum / qN : 0, qWorst);
}

int main(void)
{
	mx_host h = { send3, t_log };
	uint8_t *a, *b;
	wchar_t pa[MAX_PATH], pb[MAX_PATH];
	const wchar_t* paths[2] = { pb, pa };
	double from;
	w3 = (pkt3*)malloc(20000 * sizeof *w3);
	mx_init(&h);
	px_init(&h);
	GetModuleFileNameW(NULL, exeDir, MAX_PATH);
	wcsrchr(exeDir, L'\\')[1] = 0;
	swprintf(src, MAX_PATH, L"%spackxfer-src", exeDir);
	CreateDirectoryW(src, NULL);
	swprintf(pa, MAX_PATH, L"%s\\expandmd07.mix", src);
	swprintf(pb, MAX_PATH, L"%s\\Expandmd06.mix", src);
	unsigned const na = make_mix(&a, 6000001), nb = make_mix(&b, 1500000), size = na + nb;
	write_file(pa, a, na);
	write_file(pb, b, nb);
	packstore_id(paths, 2, hexG);
	unhex(hexG, idG);
	members(N);
	YRQoL_Net_PackAdvertise(idG, 0, src);
	clean();

	/* one alone: what the others are measured against */
	from = clock_ms;
	ask(0); go3(8000); queue0(); go3(600000);
	said("one alone, 250 KB/s", from);
	double const q1 = qWorst;
	check("one alone: it arrives", saved(0));
	clean();

	/* one alone for minutes: the quickest time is measured again every minute, with our own queue in it by then */
	up = 25;
	from = clock_ms;
	ask(0); go3(40000);
	double first = 0, later = 0;
	for (int m = 0; m < 4; m++) {
		queue0(); go3(60000);
		if (doneAt[0]) break;
		printf("     one alone, 25 KB/s, minute %d to %d: queue %.0f ms on average, %.0f at worst\n", m + 1, m + 2, qSum / qN, qWorst);
		if (!m) first = qSum / qN; else if (qSum / qN > later) later = qSum / qN;
	}
	go3(900000);
	check("one alone for minutes: it arrives", saved(0));
	check("one alone for minutes: the room waits no longer in the last minute than in the first (30 ms more at most)", later && later < first + 30);
	up = 250;
	clean();

	/* all three at once */
	from = clock_ms;
	for (int k = 0; k < N; k++) ask(k);
	go3(8000); queue0(); go3(40000);
	unsigned g[N], least = ~0u, most = 0;
	for (int k = 0; k < N; k++) { g[k] = gotOf(k); if (g[k] < least) least = g[k]; if (g[k] > most) most = g[k]; }
	printf("     three at once, after 48 s: %u / %u / %u KB\n", g[0] / 1024, g[1] / 1024, g[2] / 1024);
	go3(900000);
	said("three at once", from);
	double const last3 = clock_ms - from, q3 = qWorst;
	check("three at once: all three have the pack, byte for byte", saved(0) & saved(1) & saved(2));
	check("three at once: each gets 60% of what the quickest gets, or more", least >= most * 0.6 && most <= size);
	check("three at once: the room waits 200 ms behind them at most", q3 < 200);
	check("three at once: 80% of the upload used", 3.0 * size / up / last3 > 0.8);
	printf("     longest queue: %.0f ms for one, %.0f for three\n", q1, q3);
	clean();

	/* one after the other: who starts late can take the others' queue for the way's own length */
	from = clock_ms;
	ask(0); go3(10000);
	ask(1); go3(10000);
	ask(2); go3(5000); queue0();
	unsigned g0[N]; for (int k = 0; k < N; k++) g0[k] = gotOf(k);
	go3(30000);
	for (int k = 0; k < N; k++) g[k] = gotOf(k) - g0[k];
	printf("     10 s apart, in 30 s with all three on: %u / %u / %u KB; queue %.0f ms on average, %.0f at worst\n", g[0] / 1024, g[1] / 1024, g[2] / 1024, qSum / qN, qWorst);
	least = ~0u; most = 0;
	for (int k = 0; k < N; k++) { if (g[k] < least) least = g[k]; if (g[k] > most) most = g[k]; }
	check("10 s apart: each gets 60% of what the quickest gets, or more", least >= most * 0.6);
	check("10 s apart: the room waits 200 ms behind them at most", qWorst < 200);
	go3(900000);
	said("10 s apart", from);
	check("10 s apart: all three have the pack", saved(0) & saved(1) & saved(2));
	clean();

	/* one stops, one leaves the room: the third goes on, and gets the whole link */
	for (int k = 0; k < N; k++) ask(k);
	go3(12000);
	use(1); YRQoL_Net_PackCancel();
	go3(3000);
	members(2);                       /* the third has left */
	use(2); YRQoL_Net_PackCancel(); 
	go3(500);
	{ unsigned ad; int k, stops[N] = { 0 }; while ((k = YRQoL_Net_PackServeEvent(&ad)) != 0) if (k == 3 && which(ad) >= 0) stops[which(ad)]++;
	  check("one stops, one leaves: the host hears of each once, not of the one who goes on", !stops[0] && stops[1] == 1 && stops[2] == 1); }
	go3(5000);
	unsigned const before = gotOf(0);
	double const t0 = clock_ms;
	go3(10000);
	double const rateNow = (gotOf(0) - before) / (clock_ms - t0);
	printf("     the one who goes on: %.0f KB/s of 250\n", rateNow);
	check("the one who goes on gets the link that is free now (80%)", rateNow > up * 0.8 || doneAt[0]);
	ask(1);                           /* the one who stopped goes on beside it */
	go3(900000);
	check("the one who stopped goes on later, beside the other: both have the pack", saved(0) & saved(1));
	members(N);
	clean();

	/* one is cut off without a word (its game crashed) */
	for (int k = 0; k < N; k++) ask(k);
	go3(12000);
	far_ms[2] = 1e12;
	{ double const cutAt = clock_ms; int freed = 0; while (clock_ms - cutAt < 20000) { step3(); freed = !tx_of(addr[2]); if (freed) break; }
	  check("one is gone without a word: its place is free after 12 s", freed && clock_ms - cutAt < 14000); }
	go3(900000);
	check("one is gone without a word: the other two have the pack", saved(0) & saved(1));
	{ int keep = 0; for (int i = 0; i < n3; i++) if (w3[i].at < 1e11) w3[keep++] = w3[i]; n3 = keep; }
	far_ms[2] = 30;
	clean();

	/* unlike ways: one near, one far, one very far */
	far_ms[0] = 5; far_ms[1] = 40; far_ms[2] = 120;
	from = clock_ms;
	for (int k = 0; k < N; k++) ask(k);
	go3(8000); queue0(); go3(900000);
	said("5, 40 and 120 ms away", from);
	check("near, far and very far: all three have the pack", saved(0) & saved(1) & saved(2));
	far_ms[0] = far_ms[1] = far_ms[2] = 30;
	clean();

	/* each lacks something else: the first the pack, the second only the map, the third only the mode */
	{
		static uint8_t map[1500000], mode[200000];
		uint8_t mapSha[32], modeSha[32];
		wchar_t p1[MAX_PATH], p2[MAX_PATH];
		char opt[475 - 67] = { 0 };
		double mapAt = 0, modeAt = 0;
		for (unsigned i = 0; i < sizeof map; i++) map[i] = (uint8_t)('A' + i % 26);
		for (unsigned i = 0; i < sizeof mode; i++) mode[i] = (uint8_t)('a' + i % 26);
		swprintf(p1, MAX_PATH, L"%sBLSEV1.YRM", exeDir); swprintf(p2, MAX_PATH, L"%sBLSEV1.BLMODE", exeDir);
		write_file(p2, mode, sizeof mode);
		sha256(map, sizeof map, mapSha); sha256(mode, sizeof mode, modeSha);
		sprintf(opt, "3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,%u,BLSEV1.YRM,No Digest:test,0,0,-2,-2,0,0,0:@:", (unsigned)sizeof map);
		mx_options_sent(opt, sizeof opt);
		YRQoL_Net_ModeAdvertise(modeSha, p2);
		from = clock_ms;
		ask(0); go3(10000);
		int const f1 = YRQoL_Net_MapFetch("BLSEV1.YRM", "No Digest", sizeof map, mapSha), f2 = YRQoL_Net_ModeFetch(modeSha);
		write_file(p1, map, sizeof map);   /* one folder for host and joiner here: the joiner has looked by now that it is not there */
		unsigned const p0 = gotOf(0);
		queue0();
		double const t1 = clock_ms;
		while (clock_ms - t1 < 60000 && !(mapAt && modeAt)) {
			step3();
			if (!mapAt && (g_rx[K_MAP].state == MX_FAILED || g_rx[K_MAP].state == MX_SAVED)) mapAt = clock_ms;
			if (!modeAt && (g_rx[K_MODE].state == MX_FAILED || g_rx[K_MODE].state == MX_SAVED)) modeAt = clock_ms;
		}
		printf("     pack, map (1.5 MB) and mode (200 KB): map after %.1f s, mode after %.1f s, pack %u KB meanwhile; queue %.0f ms on average, %.0f at worst\n",
			(mapAt - t1) / 1000, (modeAt - t1) / 1000, (gotOf(0) - p0) / 1024, qSum / qN, qWorst);
		check("each lacks something else: the room waits 300 ms behind them at most", qWorst < 300);
		/* made of letters only, so the check at the end refuses both: every byte has come by then */
		check("each lacks something else: all of the map and the mode come beside the pack", !f1 && !f2 && g_rx[K_MAP].reason == MXF_CHECK && g_rx[K_MODE].reason == MXF_CHECK);
		go3(900000);
		check("each lacks something else: the pack arrives", saved(0));
		check("... and nobody else was sent any of it", !gotOf(1) && !gotOf(2));
		DeleteFileW(p1); DeleteFileW(p2);
	}
	clean();

	/* a map alone, no pack beside it: on ways that are not slow it takes no longer than with 64 chunks always on the way */
	{
		static uint8_t map[1500000];
		static struct { const char* what; double up, far_, poll, before; } const way[] = {
			{ "LAN", 100000, 0.5, 0, BEFORE_LAN }, { "LAN, read every 60 ms", 100000, 0.5, 60, BEFORE_POLL }, { "2 MB/s, 30 ms", 2000, 30, 0, BEFORE_FAST } };
		uint8_t mapSha[32]; char opt[475 - 67]; wchar_t p1[MAX_PATH];
		for (unsigned i = 0; i < sizeof map; i++) map[i] = (uint8_t)('A' + i % 26);
		sha256(map, sizeof map, mapSha);
		for (int w = 0; w < 3; w++) {
			char name[16]; sprintf(name, "BLSEV%d.YRM", w + 4);
			swprintf(p1, MAX_PATH, L"%sBLSEV%d.YRM", exeDir, w + 4);
			memset(opt, 0, sizeof opt);
			sprintf(opt, "3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,%u,%s,No Digest:test,0,0,-2,-2,0,0,0:@:", (unsigned)sizeof map, name);
			mx_options_sent(opt, sizeof opt);
			up = way[w].up; far_ms[1] = way[w].far_; poll3 = way[w].poll;
			for (int i = 0; i < 1000; i++) step3();
			YRQoL_Net_MapFetch(name, "No Digest", sizeof map, mapSha);
			write_file(p1, map, sizeof map);
			double const t1 = clock_ms;
			while (clock_ms - t1 < 60000 && g_rx[K_MAP].state != MX_FAILED && g_rx[K_MAP].state != MX_SAVED) step3();
			double const s = (clock_ms - t1) / 1000;
			printf("     a map (1.5 MB) alone, %s: %.2f s (before: %.2f)\n", way[w].what, s, way[w].before);
			check("a map alone: all of it came", g_rx[K_MAP].reason == MXF_CHECK);
			check("a map alone: not slower than before (5% and 0.1 s are let pass)", s <= way[w].before * 1.05 + 0.1);
			DeleteFileW(p1);
		}
		far_ms[1] = 30; poll3 = 0; up = 250;
	}
	clean();

	/* a common upload: 1 MB/s */
	up = 1000;
	from = clock_ms;
	for (int k = 0; k < N; k++) ask(k);
	go3(3000); queue0(); go3(900000);
	said("1 MB/s, three at once", from);
	check("1 MB/s: all three have the pack", saved(0) & saved(1) & saved(2));
	clean();

	/* a whole pack's size: over five minutes at 250 KB/s; after a while the way itself gets 60 ms longer */
	YRQoL_Net_PackAdvertise(NULL, 0, NULL);
	for (int i = 0; i < 20; i++) step3();
	up = 250;
	{
		uint8_t* c; unsigned const nc = make_mix(&c, 78000001);
		write_file(pa, c, nc);
		free(c);
		packstore_id(paths, 2, hexG); unhex(hexG, idG);
		YRQoL_Net_PackAdvertise(idG, 0, src);
		from = clock_ms;
		ask(0); go3(8000);
		double worst = 0;
		for (int m = 0; m < 5; m++) {
			queue0(); go3(60000);
			if (doneAt[0]) break;
			printf("     78 MB, 250 KB/s, minute %d: queue %.0f ms on average, %.0f at worst\n", m + 1, qSum / qN, qWorst);
			if (qWorst > worst) worst = qWorst;
			if (m == 2) far_ms[0] = 60;
		}
		go3(900000);
		double const took = doneAt[0] - from;
		check("78 MB: the room waits 200 ms behind it at most, for five minutes", worst < 200);
		check("78 MB: it arrives, 85% of the upload used, on a way that gets longer", saved(0) && (nc + nb) / up / took > 0.85);
		far_ms[0] = 30;
	}
	clean();

	YRQoL_Net_PackAdvertise(NULL, 0, NULL);
	for (int i = 0; i < 20; i++) step3();
	DeleteFileW(pa); DeleteFileW(pb); RemoveDirectoryW(src);
	for (int k = 0; k < N; k++) {
		wchar_t p[MAX_PATH];
		store_of(k, p); p[wcslen(p) - 1] = 0;
		for (int up1 = 0; up1 < 3; up1++) { RemoveDirectoryW(p); *wcsrchr(p, L'\\') = 0; }
	}
	return failed;
}
