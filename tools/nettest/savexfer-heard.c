/* Who stays a match peer by talking to savexfer.c (board bug-savexfer-heard-keeps-dropped-alive): a dropped player must not,
 * a player in a long transfer or Ready step must. The real savexfer.c with a faked clock; no sockets, no game.
 * scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "savexfer.c"

enum { X = 0x020200C0, Y = 0x030200C0 };
static DWORD at[2];           /* as yrqolnet.c's g_mpeers: 20 s after its last sign a player is no match peer */
static int replies, learned, failed;
static uint8_t last[64];      /* the last small datagram sent to a peer */

static int idx(uint32_t a) { return a == X ? 0 : 1; }
static int is_peer(uint32_t a) { return at[idx(a)] && tick - at[idx(a)] <= 20000; }
static void t_heard(uint32_t a) { if (is_peer(a)) at[idx(a)] = tick; }
static void learn(uint32_t a, const sx_via* via) { (void)via; at[idx(a)] = tick; learned++; }
static int t_send(uint32_t a, const void* d, int n) { (void)a; memcpy(last, d, n < 64 ? n : 64); return 0; }
static int reply(uint32_t a, const sx_via* v, const void* d, int n) { (void)a; (void)v; replies += n == SX_HDR + 6 + SX_TAIL && ((const uint8_t*)d)[SX_HDR + 5] == V_DROPPED; return 0; }

static void in(uint32_t from, int type, uint32_t id, int len)   /* id, then zeros */
{
	uint8_t b[64] = { 0 }, f[96];
	sx_via const via = { 1, 1, 1 };
	put32(b, id);
	sx_packet(from, f, build(f, type, b, len), &via);
}

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

/* X sends each of these once a second for 60 s; each(): what our game does meanwhile. */
static void minute(uint32_t id, const int (*say)[2], int n, void (*each)(void))
{
	for (int t = 0; t < 60; t++) {
		tick += 1000;
		if (each) each();
		for (int i = 0; i < n; i++) in(X, say[i][0], id, say[i][1]);
	}
}

static const int ALL[][2] = { { T_OFFER, 48 }, { T_DATA, 12 }, { T_ACK, 9 }, { T_GO, 4 }, { T_GOACK, 4 }, { T_CANCEL, 4 }, { T_READY, 9 },
	{ T_READYACK, 8 }, { T_ANSWER, 6 } };
static const int READYS[][2] = { { T_READY, 9 }, { T_READYACK, 8 } };
static const int ACKS[][2] = { { T_ACK, 9 } };
static const int DATAS[][2] = { { T_DATA, 12 } };

static void ready_xy(void) { unsigned a[2] = { X, Y }; YRQoL_Net_ReadyState(7, 0, 0, a, 2, NULL, NULL); }
static void ready_y(void) { unsigned a[1] = { Y }; YRQoL_Net_ReadyState(7, 0, 0, a, 1, NULL, NULL); }
static void expect(void) { YRQoL_Net_SaveExpect(5000); }

static void fresh(void) { YRQoL_Net_SaveReset(); memset(&g_tx, 0, sizeof g_tx); memset(last, 0, sizeof last); at[0] = tick; }

static void receiving(void)
{
	g_rx.active = 1; g_rx.from = X; g_rx.id = 7; g_rx.chunks = 4; g_rx.size = 4 * SX_CHUNK;
	g_rx.startedAt = tick;
	g_rx.data = malloc(g_rx.size);
	g_rx.got = calloc(g_rx.chunks, 1);
}

int main(void)
{
	sx_host const host = { t_send, NULL, is_peer, t_heard, learn, NULL, reply, NULL };
	sx_init(&host);

	fresh();
	minute(7, ALL, sizeof ALL / sizeof *ALL, NULL);
	check("a dropped player that goes on sending is no match peer any more", !is_peer(X));
	YRQoL_Net_MatchState(55, 1);
	in(X, T_ASK, 55, 9);
	check("... and its ask is answered \"dropped\"", replies == 1);
	YRQoL_Net_MatchState(0, 0);

	fresh();
	ready_xy();
	minute(7, READYS, 2, NULL);
	check("... nor with the id of a Ready step that is over", !is_peer(X));
	fresh();
	minute(7, READYS, 2, ready_y);
	check("... nor of one that is on, when our game has no connection for it", !is_peer(X));
	fresh();
	receiving();
	g_rx.status = ST_OK;
	g_rx.go = g_rx.taken = 1;
	minute(7, ALL, sizeof ALL / sizeof *ALL, expect);
	check("... nor with the id of a save we loaded", !is_peer(X));

	fresh();
	minute(7, READYS, 2, ready_xy);
	check("a player in a long Ready step stays one", is_peer(X));
	fresh();
	g_tx.active = 1; g_tx.id = 7; g_tx.chunks = 100; g_tx.npeers = 1; g_tx.peer[0].addr = X;
	minute(7, ACKS, 1, NULL);
	check("a player who takes our save stays one", is_peer(X));
	g_tx.active = 0;
	minute(7, ACKS, 1, NULL);
	check("... until the transfer is over", !is_peer(X));
	fresh();
	receiving();
	minute(7, DATAS, 1, expect);
	check("a player whose save comes in stays one", is_peer(X));

	/* the late GO and a restarted game's first offer reach us from an address that went stale */
	fresh();
	receiving();
	g_rx.status = ST_OK;
	at[0] = 0;
	YRQoL_Net_SaveExpectFrom("192.0.2.2", 5000);
	in(X, T_GO, 7, 4);
	check("a late GO is heard and answered", learned == 1 && is_peer(X) && g_rx.go && last[4] == T_GOACK);
	fresh();
	at[0] = 0;
	YRQoL_Net_SaveExpectFrom("192.0.2.2", 5000);
	in(X, T_OFFER, 9, 48);
	check("a restarted game hears the offer of the PC it named", learned == 2 && is_peer(X) && last[4] == T_ACK);
	fresh();
	g_late.n = 1; g_late.id = 7; g_late.addr[0] = X;
	tick += 15000;
	in(X, T_GOACK, 7, 4);
	tick += 15000;
	check("a late GOACK counts", !g_late.n && is_peer(X));

	printf(failed ? "FAIL savexfer-heard (%d)\n" : "PASS savexfer-heard\n", failed);
	return failed != 0;
}
