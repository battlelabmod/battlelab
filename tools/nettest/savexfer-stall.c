/* A receiver that stops taking a rejoin's save (board bug-rejoin-slow-receiver-holds-all, bug-rejoin-saves-modified-left):
 * a player besides the asker who answered the offer, then took the save no further for SX_STALL_MS, is left out, and the
 * others load without them; a slow one that still moves, and the asker, are not. The real savexfer.c and its sending
 * thread, with a faked clock; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static volatile DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "savexfer.c"

/* X crashed and asks to get back in; A and C are the others in the match. This game saves for X. */
enum { A = 0x0A0200C0, C = 0x0C0200C0, X = 0x0D0200C0 };
static int failed;
static uint32_t nextId = 500;

static int is_peer(uint32_t a) { return a == A || a == C || a == X; }
static int peers(uint32_t* out, int max) { out[0] = X; out[1] = A; out[2] = C; return 3; }
static void t_heard(uint32_t a) {}
static void learn(uint32_t a, const sx_via* via) {}
static int t_send(uint32_t a, const void* d, int n) { return 0; }

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static void ack(uint32_t from, uint32_t id, uint32_t next, int status)   /* a receiver's answer, as savexfer.c sends it */
{
	uint8_t b[9], f[64];
	sx_via const via = { 1, 1, 1 };
	put32(b, id);
	put32(b + 4, next);
	b[8] = (uint8_t)status;
	sx_packet(from, f, build(f, T_ACK, b, 9), &via);
}

/* the clock goes on; the sending thread gets a moment of real time at each step to look */
static void go_on(int ms) { for (; ms > 0; ms -= 1000) { tick += 1000; Sleep(15); } }
static int live(void) { int a, b; YRQoL_Net_SaveStatus(&a, &b); return b; }

static uint32_t start(void)   /* a save of 3 chunks for X; A and C may be left out */
{
	static uint8_t data[3 * SX_CHUNK];
	unsigned addrs[3] = { X, A, C };
	unsigned char tags[3] = { 3, 0, 2 };
	YRQoL_Net_SaveReset();          /* the last one, if it still runs, is given up ... */
	while (g_tx.active) Sleep(5);   /* ... and its thread is done */
	tick += 100000;
	if (YRQoL_Net_SaveSendAsked(data, sizeof data, ++nextId, 9, addrs, tags, 3, NULL, 0) != 3) printf("FAIL the save did not start\n");
	Sleep(15);
	ack(X, nextId, 0, ST_RECEIVING);
	ack(A, nextId, 0, ST_RECEIVING);
	ack(C, nextId, 0, ST_RECEIVING);
	return nextId;
}

int main(void)
{
	sx_host const host = { t_send, peers, is_peer, t_heard, learn, NULL, NULL, NULL };
	uint32_t id;
	setvbuf(stdout, NULL, _IONBF, 0);
	sx_init(&host);

	/* A takes one chunk, then nothing more (its game hangs, or it stalls on purpose) */
	id = start();
	ack(X, id, 3, ST_OK);
	ack(C, id, 3, ST_OK);
	ack(A, id, 1, ST_RECEIVING);
	go_on(28000);
	check("a player who stopped taking the save still counts after 28 s", live() == 3 && YRQoL_Net_SaveStatus(NULL, NULL) == 1);
	check("... and nobody is told to load yet", !YRQoL_Net_SaveGo());
	ack(A, id, 1, ST_RECEIVING);   /* it still answers, but takes nothing new: that is no progress */
	go_on(3000);
	check("... after 31 s with no progress it is left out: 2 players, both have it", live() == 2 && YRQoL_Net_SaveStatus(NULL, NULL) == 2);
	check("... and the others are told to load (well before the 180 s give-up)", YRQoL_Net_SaveGo());
	ack(X, id, 3, ST_OK);
	{ uint8_t b[4], f[32]; sx_via const via = { 1, 1, 1 }; put32(b, id); sx_packet(X, f, build(f, T_GOACK, b, 4), &via); sx_packet(C, f, build(f, T_GOACK, b, 4), &via); }
	go_on(2000);
	check("... and the save ends as loaded by every player still counted", YRQoL_Net_SaveStatus(NULL, NULL) == 4);

	/* A is slow but moves: a new chunk every 20 s */
	id = start();
	ack(X, id, 3, ST_OK);
	ack(C, id, 3, ST_OK);
	go_on(20000); ack(A, id, 1, ST_RECEIVING);
	go_on(20000); ack(A, id, 2, ST_RECEIVING);
	go_on(20000);
	check("a slow player who still takes the save is not left out (60 s)", live() == 3);
	ack(A, id, 3, ST_OK);
	check("... and once it has it, everyone is told to load", YRQoL_Net_SaveGo());
	YRQoL_Net_SaveReset();

	/* the asker itself stops: it is never left out (without it the save is for nobody) */
	id = start();
	ack(A, id, 3, ST_OK);
	ack(C, id, 3, ST_OK);
	ack(X, id, 1, ST_RECEIVING);
	go_on(40000);
	check("the asker who stopped taking it is not left out (40 s)", live() == 3 && YRQoL_Net_SaveStatus(NULL, NULL) == 1);
	YRQoL_Net_SaveReset();

	/* an honest player that holds the whole save back (its game hasn't heard the request): it says FAILED within
	   SX_HOLD_ASK_MS, before SX_STALL_MS, so it leaves as one that could not take it, not as a stalled one */
#ifdef SX_STALL_MS   /* older sources have none */
	check("SX_STALL_MS is longer than SX_HOLD_ASK_MS", SX_STALL_MS > SX_HOLD_ASK_MS);
#endif

	YRQoL_Net_SaveReset();
	while (g_tx.active) Sleep(5);
	printf(failed ? "FAIL savexfer-stall (%d)\n" : "PASS savexfer-stall\n", failed);
	return failed != 0;
}
