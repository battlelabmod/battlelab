/* The note our game reads for the save it took is that save's, even when another PC's offer comes in between
 * SaveTake and the note read. The real savexfer.c with a faked clock; no sockets,
 * no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <string.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "savexfer.c"

enum { A = 0x0A0200C0, C = 0x0C0200C0, X = 0x0D0200C0 };
static int failed;
static uint32_t nextId = 100;

static int is_peer(uint32_t a) { return 1; }
static int peers(uint32_t* out, int max) { out[0] = A; out[1] = C; return 2; }
static void t_heard(uint32_t a) { }
static void learn(uint32_t a, const sx_via* via) { }
static int t_send(uint32_t a, const void* d, int n) { return 0; }
static int send_any(uint32_t a, const void* d, int n) { return 0; }

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static void in(uint32_t from, int type, const uint8_t* b, int len)
{
	static uint8_t f[SX_HDR + 51 + SX_NOTE_MAX + SX_TAIL];
	sx_via const via = { 1, 1, 1 };
	sx_packet(from, f, build(f, type, b, len), &via);
}

static uint32_t offer(uint32_t from, const char* note)   /* a new save of two chunks with a note; returns its id */
{
	uint8_t b[51 + 64] = { 0 };
	int const n = (int)strlen(note);
	put32(b, ++nextId);
	put32(b + 8, 2 * SX_CHUNK);
	put32(b + 12, SX_CHUNK);
	b[48] = 7;   /* our byte */
	b[49] = (uint8_t)n;
	b[50] = 0;
	memcpy(b + 51, note, (size_t)n);
	in(from, T_OFFER, b, 51 + n);
	return nextId;
}

static void small(uint32_t from, int type, uint32_t id) { uint8_t b[4]; put32(b, id); in(from, type, b, 4); }
static int coming(uint32_t from, uint32_t id) { return g_rx.active && g_rx.from == from && g_rx.id == id; }

static int note_is(int (__cdecl* fn)(void*, int, int*, unsigned*), const char* want, uint32_t wantFrom)
{
	char buf[SX_NOTE_MAX];
	unsigned from = 0;
	int tag = -1;
	int const n = fn(buf, sizeof buf, &tag, &from);
	return n == (int)strlen(want) && !memcmp(buf, want, (size_t)n) && from == wantFrom && tag == 7;
}

int main(void)
{
	sx_host const host = { t_send, peers, is_peer, t_heard, learn, NULL, NULL, send_any };
	unsigned id = 0;
	int frame = 0;
	char file[64] = "";
	sx_init(&host);
	YRQoL_Net_SaveReset();
	YRQoL_Net_SaveExpect(60000);

	uint32_t const a = offer(A, "note of A's save");
	check("A's offer comes in", coming(A, a));
	g_rx.status = ST_OK;   /* every chunk is here */
	small(A, T_GO, a);
	check("... and its sender says to load it", g_rx.go);
	check("the game takes it", YRQoL_Net_SaveTake(&id, &frame, file, sizeof file) && id == a);

	tick += 50;
	uint32_t const c = offer(C, "C's note, another save");
	check("C's offer right after the take replaces the one coming in (as before)", coming(C, c));
	check("SaveNote now gives C's note (the save coming in)", note_is(YRQoL_Net_SaveNote, "C's note, another save", C));
	check("SaveTakenNote still gives A's note for the save taken", note_is(YRQoL_Net_SaveTakenNote, "note of A's save", A));

	g_rx.status = ST_OK;
	small(C, T_GO, c);
	check("C's save is taken next", YRQoL_Net_SaveTake(&id, &frame, file, sizeof file) && id == c);
	check("... and SaveTakenNote follows it", note_is(YRQoL_Net_SaveTakenNote, "C's note, another save", C));

	YRQoL_Net_SaveReset();
	{
		char buf[16];
		check("SaveReset forgets the taken note", YRQoL_Net_SaveTakenNote(buf, sizeof buf, NULL, NULL) == 0);
	}

	printf(failed ? "FAIL savexfer-takenote (%d)\n" : "PASS savexfer-takenote\n", failed);
	return failed ? 1 : 0;
}
