/* Whose save a rejoin takes (board bug-rejoin-saver-race): the saver's whose turn it is, and nobody else's; a save that is
 * not theirs is in nobody's way. The real savexfer.c with a faked clock; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "savexfer.c"

/* Four players: house 0 (A), 1 (B: this game, in the match), 2 (C) and 3 (X, who crashed and asks to get back in). */
enum { A = 0x0A0200C0, C = 0x0C0200C0, X = 0x0D0200C0 };
static DWORD at[3];           /* as yrqolnet.c's g_mpeers: 20 s after its last sign a player is no match peer */
static int failed, learned, said;   /* said: the state in our last ACK */
static uint32_t busyTo;       /* whom we told "busy" last */
static uint32_t nextId = 100;

static int idx(uint32_t a) { return a == A ? 0 : a == C ? 1 : 2; }
static int is_peer(uint32_t a) { return at[idx(a)] && tick - at[idx(a)] <= 20000; }
static int peers(uint32_t* out, int max) { out[0] = X; return 1; }
static void t_heard(uint32_t a) { if (is_peer(a)) at[idx(a)] = tick; }
static void learn(uint32_t a, const sx_via* via) { at[idx(a)] = tick; learned++; }
static int t_send(uint32_t a, const void* d, int n)
{
	if (((const uint8_t*)d)[4] == T_ACK && (said = ((const uint8_t*)d)[SX_HDR + 8]) == ST_BUSY) busyTo = a;
	return 0;
}
static int send_any(uint32_t a, const void* d, int n) { return 0; }

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static void in(uint32_t from, int type, const uint8_t* b, int len)
{
	uint8_t f[96];
	sx_via const via = { 1, 1, 1 };
	said = -1;
	sx_packet(from, f, build(f, type, b, len), &via);
}

static uint32_t offer(uint32_t from)   /* a new save of two chunks; returns its id */
{
	uint8_t b[48] = { 0 };
	put32(b, ++nextId);
	put32(b + 8, 2 * SX_CHUNK);
	put32(b + 12, SX_CHUNK);
	in(from, T_OFFER, b, 48);
	return nextId;
}

static void small(uint32_t from, int type, uint32_t id) { uint8_t b[4]; put32(b, id); in(from, type, b, 4); }
static void chunk(uint32_t from, uint32_t id, uint32_t index)   /* one whole chunk of a save, as its sender sends it */
{
	static uint8_t b[8 + SX_CHUNK], f[SX_HDR + 8 + SX_CHUNK + SX_TAIL];
	sx_via const via = { 1, 1, 1 };
	put32(b, id);
	put32(b + 4, index);
	sx_packet(from, f, build(f, T_DATA, b, sizeof b), &via);
}
static int coming(uint32_t from, uint32_t id) { return g_rx.active && g_rx.from == from && g_rx.id == id; }

/* What our game does on every pass of its wait. askMs < 0: nobody asks. dropped: X has no connection any more. */
static int askedFor = -1, dropped, thereA = 1;
static void pass(void)
{
	unsigned addrs[3] = { A, C, X };
	int ranks[3] = { 0, 1 + thereA, -1 };
	if (askedFor < 0) ranks[0] = ranks[1] = -1;
	void (__cdecl* turns)(const unsigned*, const int*, int, int) =   /* older sources have none */
		(void*)GetProcAddress(GetModuleHandleA(NULL), "YRQoL_Net_SaveTurns");
	if (turns) turns(addrs, ranks, 3 - dropped, askedFor < 0 ? 0 : tick - askedFor);
	YRQoL_Net_SaveExpect(5000);
	if (g_rx.active) YRQoL_Net_SaveHold(askedFor < 0 && turns ? 2 : 0);
}
static void go_on(int ms) { for (; ms > 0; ms -= 500) { tick += 500; at[0] = at[1] = tick; pass(); YRQoL_Net_SaveStatus(NULL, NULL); } }

static int loads(uint32_t from, uint32_t id)   /* every chunk is here, and its sender says to load it */
{
	if (!coming(from, id)) return 0;
	g_rx.status = ST_OK;
	small(from, T_GO, id);
	return g_rx.go;
}

static void fresh(int ask)
{
	YRQoL_Net_SaveReset();
	tick += 100000;
	at[0] = at[1] = at[2] = tick;
	askedFor = ask ? tick : -1;
	dropped = 0;
	thereA = 1;
	pass();
}

static void answer(uint32_t from) { uint8_t b[6]; put_answer(b, 55, 3, V_HEARD); in(from, T_ANSWER, b, 6); }
static void ask(void) { unsigned a[2] = { A, C }; YRQoL_Net_RejoinAsk(55, 3, a, 2, 5000); }

int main(void)
{
	sx_host const host = { t_send, peers, is_peer, t_heard, learn, NULL, NULL, send_any };
	uint32_t a, c;
	sx_init(&host);

	/* a player still in the match: A saves at once, C only when A does not */
	fresh(1);
	c = offer(C); pass();
	check("C sends its save first: it is not loaded", !loads(C, c));
	a = offer(A); pass();
	check("... A's takes its place", coming(A, a));
	c = offer(C); pass();
	check("... and keeps it", coming(A, a) && said == ST_BUSY);
	check("... and is loaded", loads(A, a));

	fresh(1);
	go_on(12000);
	c = offer(C); pass();
	check("A never saves: C's save is loaded when its turn comes", loads(C, c));
	fresh(1);
	go_on(11000);
	c = offer(C); pass();
	if (g_rx.active) g_rx.status = ST_OK;
	go_on(2000);
	check("... also when it is here a moment before that", loads(C, c));
	fresh(1);
	thereA = 0;
	go_on(6000);
	c = offer(C); pass();
	check("A is gone too: C's save is loaded a turn earlier", loads(C, c));

	/* A's save does not arrive, again and again; C joins in. Drop is open for 15 s after each (SaveEarly 2). */
	int (__cdecl* early)(void) = (void*)GetProcAddress(GetModuleHandleA(NULL), "YRQoL_Net_SaveEarly");
	fresh(1);
	go_on(60000);
	a = offer(A); pass();
	check("a save that comes in holds Drop", early && early() == 0);
	go_on(5000);
	small(A, T_CANCEL, a);
	c = offer(C); pass();
	check("... the next one does not, after one that did not arrive", early && early() == 2);
	check("... and is loaded all the same", loads(C, c));
	fresh(1);
	go_on(60000);
	a = offer(A); pass(); go_on(5000);
	small(A, T_CANCEL, a);
	go_on(15500);
	a = offer(A); pass();
	check("A's second save, 15 s later, holds it again", early && early() == 0 && loads(A, a));

	/* two savers cross: B has C's save, A's takes its place, and C (the sender) keeps offering for a while */
	fresh(1);
	offer(C); pass();
	offer(A);
	check("a save whose place is taken: its sender is told at once", g_rx.from == A && busyTo == C);
	fresh(1);
	g_tx.active = 1; g_tx.id = 7; g_tx.chunks = 9; g_tx.npeers = 1;
	g_tx.peer[0].addr = A; g_tx.peer[0].optional = g_tx.peer[0].started = 1; g_tx.peer[0].base = 5;
	{ uint8_t b[9] = { 7, 0, 0, 0, 0, 0, 0, 0, ST_BUSY }; in(A, T_ACK, b, 9); }
	check("... and offers it again instead of going on without them", g_tx.peer[0].status == ST_RECEIVING && !g_tx.peer[0].started && !g_tx.peer[0].base);
	memset(&g_tx, 0, sizeof g_tx);

	/* nobody asks */
	fresh(0);
	c = offer(C); pass();
	askedFor = tick; pass();
	a = offer(A); pass();
	check("a save nobody asked for does not hold up the real one", coming(A, a) && loads(A, a));
	fresh(0);
	dropped = 1;
	for (int t = 0; t < 60; t++) {
		uint8_t b[12] = { 0 };
		go_on(1000);
		if (t % 2 == 0) offer(X);
		put32(b, nextId);
		in(X, T_DATA, b, 12);
	}
	check("a dropped player's saves don't keep it a match peer while the match waits for another", !is_peer(X));

	/* the restarted game itself (it asks A and C) */
	fresh(0);
	YRQoL_Net_SaveReset();
	ask(); answer(C);
	c = offer(C);
	check("restarted game: C sends its save first: it is not loaded", !loads(C, c));
	tick += 300; answer(A); ask();
	a = offer(A);
	check("... A's takes its place and is loaded", loads(A, a));
	fresh(0);
	YRQoL_Net_SaveReset();
	ask(); answer(C);
	c = offer(C);
	if (g_rx.active) g_rx.status = ST_OK;
	for (int t = 0; t < 5; t++) { tick += 500; answer(C); ask(); }
	check("... A is not there: C's save is loaded", loads(C, c));
	fresh(0);
	YRQoL_Net_SaveReset();
	for (int t = 0; t < 14; t++) { ask(); answer(A); answer(C); tick += 500; }
	ask();
	c = offer(C);
	check("... A is there but never saves: C's save is loaded", loads(C, c));
	/* ... is back in its match, which then waits for C; A was dropped long ago */
	fresh(0);
	YRQoL_Net_SaveReset();
	ask();
	at[0] = 0;
	pass();
	learned = 0;
	offer(A);
	check("... and back in its match it learns no player from a save any more", !learned);

	/* the saver crashes in the middle of sending (board bug-rejoin-next-saver-waits): the next one takes over within seconds */
	fresh(1);
	a = offer(A); pass();
	chunk(A, a, 0);
	for (int t = 0; t < 4; t++) { go_on(8000); chunk(A, a, 0); }   /* a slow sender: the same chunk again every 8 s */
	check("a save whose sender is slow but still sends keeps coming in", coming(A, a) && YRQoL_Net_SaveStatus(NULL, NULL) == 5);
	go_on(9500);
	check("... its sender sends nothing for 9 s: it still counts", coming(A, a) && YRQoL_Net_SaveStatus(NULL, NULL) == 5);
	go_on(1000);
	check("... for 10 s: it is given up: the next saver no longer waits for it (status 0)", !g_rx.active && YRQoL_Net_SaveStatus(NULL, NULL) == 0);
	c = offer(C); pass();
	check("... and C's save after it is taken and loaded", loads(C, c));

	/* last: it starts the sender's thread */
	fresh(0);
	offer(C); pass();
	check("a save nobody asked for does not keep this PC from saving", YRQoL_Net_SaveSend("save", 4, 7, 1) == 1);

	printf(failed ? "FAIL savexfer-saver (%d)\n" : "PASS savexfer-saver\n", failed);
	return failed != 0;
}
