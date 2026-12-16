/*
 * Battle Lab: a save game travels between the PCs of a running match (design in
 * docs/MULTIPLAYER-ONLINE.md "Leaving a game").
 *
 * A match that waits for a player who crashed goes on from a save of the waiting frame, which every PC loads. One PC
 * makes that save; this file carries it to the others and tells them when to load it. It rides on the match's own
 * path (LAN: datagrams between the games' own sockets; online: ZeroTier data frames between session members), so it
 * needs no port, no firewall rule and no address of its own. yrqolnet.c takes our datagrams out of the game's traffic
 * (sx_is_ours) before the game sees them.
 *
 * Datagram: "YQSV", type, version, body length (u16), body, FNV-1a 32 of everything before. Little-endian.
 *   OFFER  sender -> peer   id, frame, size, chunk size, SHA-256 of the file. Repeated until the peer answers.
 *   DATA   sender -> peer   id, chunk index, the chunk.
 *   ACK    peer -> sender   id, lowest chunk still missing, state (0 receiving, 1 complete and the hash fits,
 *                           2 failed, 3 busy).
 *   GO     sender -> peer   id: load it now. Repeated until GOACK. After SX_GO_GIVE_UP_MS the sender loads anyway;
 *                           a peer that has not answered still gets it every SX_GO_LATE_EVERY_MS for SX_GO_LATE_MS.
 *   GOACK  peer -> sender   id.
 *   CANCEL sender -> peer   id: forget it. Sent SX_CANCEL_TIMES times: nothing answers it.
 *   READY    any -> any     id, state (1 ready, 0 not ready), number: "my player's Ready for the load with this id"
 *                           (step 3b-1; state and number step 3b-2). Repeated until acknowledged. The number grows
 *                           with every press (1 Ready, 2 Not ready, 3 Ready...): only a newer one counts, so a late
 *                           "ready" cannot undo a newer "not ready". A 4-byte READY (id alone) is taken as "ready",
 *                           number 0; an older build cannot read ours (mixed builds are not supported).
 *   READYACK any -> any     id, number: heard.
 *   CHAT     any -> any     number, text (printable ASCII, at most SX_CHAT_MAX): a line a player typed in a waiting
 *                           box (step 3b-2 part 7). No frames run while the box is up, so it
 *                           cannot be a game event. Sent to every match peer, repeated until CHATACK or 10 s; taken
 *                           only from a match peer (sx_packet's is_peer check), once per sender and number, at most
 *                           two new lines a second per sender; our Phobos takes them with YRQoL_Net_ChatTake.
 *   CHATACK  any -> any     number: heard.
 * The id is also the resume marker the games switch to when they load (Phobos, Reconnect.cpp), so a transfer and the
 * load it leads to can't be mixed up with another one.
 *
 * Step 3a: an OFFER may carry a note after its 48 bytes: one byte for this receiver alone ("your house"), a length
 * (u16) and up to SX_NOTE_MAX bytes that our Phobos reads (the session a network save does not hold). This file does
 * not look inside it. And a game that was started again has no match peers, so it names the ONE address it expects
 * its save from (YRQoL_Net_SaveExpectFrom): while that wait is on, our datagrams from that address are taken too,
 * and it is answered through the socket its datagram came in on.
 *
 * Step 3b-1, the Ready step: after a load that brings a player back the match stays paused until every player has
 * pressed Ready. No frames run meanwhile, so the flag cannot be a game event: it is a datagram of ours. It is kept
 * by the SENDER'S ADDRESS and the load's id, never by a house the datagram names: a player speaks only for
 * themselves, and a flag for an older load does not count for a newer one. Nothing is done on a READY but noting it
 * (8 slots) and answering; our Phobos asks which of its connections' addresses have said it (YRQoL_Net_ReadyState).
 * Step 3b-2: a player may take Ready back twice per load (user: "make sure the ready/unready cant be abused"). Every
 * receiver enforces it from the number alone, so a modified game gains nothing by sending more: a "not ready" with a
 * number above SX_NOTREADY_LAST is taken as "ready", and lost datagrams cannot reset the count.
 *
 * Step 3b-1, the request: a game that was started again asks to get back in.
 *   ASK    asker -> each player in its match file   match id, its house, a try number. Once a second.
 *   ANSWER player -> asker   match id, house, verdict: 1 dropped (that house is out of our match), 2 ended (our match
 *                            of that id is over), 3 heard (a save is coming).
 * An ASK from a player of our match (is_peer: the crashed player's address is still called, the match waits for
 * them) is handed to our Phobos (YRQoL_Net_RejoinAsked), which decides whether this PC saves. An ASK from an address
 * the game no longer calls is answered here from what our Phobos said of its match (YRQoL_Net_MatchState): "dropped"
 * while it runs, "ended" once it is over; only for that match's id, at most one answer a second per address, no
 * state changes. The asker takes an offer and an answer only from the addresses it asked (YRQoL_Net_RejoinAsk).
 *
 * What a peer can make us do: only a PC the game itself sent match packets to in the last seconds is listened to
 * (is_peer), and a save is taken only while our game says one may come (YRQoL_Net_SaveExpect: its match stands still
 * in the reconnect dialog, waiting for a player; a match that runs takes none). One transfer at a time, at most
 * SX_MAX_SIZE bytes, written to ONE fixed file name in the game folder (SX_FILE_IN). Nothing from the wire is ever
 * used as a path or a name, and a file whose SHA-256 differs from the offer's is thrown away. The hash guards
 * against damage on the way, not against the sender: the save comes from a player in our match, and the game's
 * loader then reads it (a save is a memory image, far more than a map's text). The engine side (NetRejoin.cpp
 * OfferRefused) loads a taken save only for a house whose rejoin ask that PC answered itself, from another player
 * that did not ask, and here only the saver whose turn it is counts ("whose
 * save" below). Online every frame is signed with
 * the room's key (zt.c), so the sender is someone the host let into the room; on a LAN a datagram is trusted like
 * the game's own packets, and a machine on that LAN that fakes a player's address can do what that player can.
 *
 * What's in this file, in order (each part starts with a "---- name ----" comment):
 *   state              what the sender, the receivers, an asking game and the waiting boxes' chat keep
 *   datagrams          building, hashing and sending our datagrams
 *   receiving          sx_packet() and its handlers: chunks, acks, GO, Ready, asks and answers, chat
 *   the sender's clock tx_worker(): offers, chunks and repeats on their own thread
 *   for our Phobos     the calls our Phobos makes: offer a save, take one in, load it
 *   the request        a restarted game asking to get back in (ASK and its answers), GO, the Ready step, chat
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "savexfer.h"

#define SX_VERSION 1
#define SX_HDR 8
#define SX_TAIL 4
#define SX_CHUNK 1024u
#define SX_MAX_SIZE (64u << 20)
#define SX_MAX_PEERS 8
#define SX_WINDOW 48u          /* chunks in flight per peer */
#define SX_BURST 12            /* chunks per peer per worker pass */
#define SX_RTO_MS 300          /* no progress this long: send again from the lowest missing chunk */
#define SX_OFFER_MS 300
#define SX_REOFFER_MS 2000     /* an answered transfer that hears nothing this long: offered again from the start */
#define SX_GO_MS 200
#define SX_GIVE_UP_MS 180000   /* the whole transfer */
#define SX_QUIET_MS 10000      /* a save coming in that has had no chunk this long: its sender is gone (a live one sends
                                  again every SX_RTO_MS, and offers again after SX_REOFFER_MS) */
#define SX_GO_GIVE_UP_MS 30000 /* GO not acknowledged this long: our game loads without waiting for the answer */
#define SX_GO_LATE_MS 120000   /* ... and the GO still goes to those players this much longer (the late GO) */
#define SX_GO_LATE_EVERY_MS 500
#define SX_HOLD_MS (SX_GIVE_UP_MS + SX_GO_GIVE_UP_MS)   /* a finished save waits this long for its GO before another
                                                           PC's offer may replace it (the sender's GO window is over) */
#define SX_RX_OK_MS (SX_HOLD_MS + SX_GO_LATE_MS)   /* ... and after the late GO's window too, no GO can come for it */
#define SX_CANCEL_TIMES 8
#define SX_CANCEL_EVERY_MS 250
#define SX_HOLD_ASK_MS 20000   /* a whole save our game would refuse is held back this long (YRQoL_Net_SaveHold) */
#define SX_FILE_IN "BLRJIN.NET"
#define SX_FILE_TMP "BLRJIN.TMP"
#define SX_NOTE_MAX 960        /* an offer with its note fits one datagram of a chunk's size */

enum { T_OFFER = 1, T_DATA, T_ACK, T_GO, T_GOACK, T_CANCEL, T_READY, T_READYACK, T_ASK, T_ANSWER, T_CHAT, T_CHATACK };
#define SX_READY_MS 250        /* our Ready flag again to a player who has not acknowledged it */
#define SX_LIVE_MS 5000        /* our Phobos asks on every pass: not asked this long = the Ready step / the ask is over */
#define SX_NOTREADY_LAST 4     /* the newest number a "not ready" may carry: two take-backs (2 and 4), step 3b-2 */
enum { ST_RECEIVING = 0, ST_OK = 1, ST_FAILED = 2, ST_BUSY = 3 };
enum { V_DROPPED = 1, V_ENDED = 2, V_HEARD = 3 };
#define SX_ASK_MS 1000         /* a restarted game asks again */
#define SX_JOIN_MS 5000        /* a receiver besides the asker that has not answered the offer by then is left out */
#define SX_STALL_MS 30000      /* ... and one that answered but has taken the save no further for this long (board
                                  a hung game, or a modified one that stalls on purpose,
                                  kept everyone waiting SX_GIVE_UP_MS, then the honest save was given up). Longer than
                                  SX_HOLD_ASK_MS: an honest receiver that holds a whole save back says FAILED by then. */
#define SX_EXPECT_MAX 8
#define SX_TURN_MS 6000        /* the savers' turns, as our Phobos takes its own (NetRejoin.cpp, AskPoll) */
#define SX_GAP_MS 15000        /* after a save that did not arrive, Drop stays open this long (its RetryGapMs) */
#define SX_FIRST_MS 2000       /* a restarted game: every player who is there has answered its ask by then */

/* ---- state ---- */
static sx_host g_host;
static CRITICAL_SECTION g_sx;
static int g_ready;
static volatile DWORD g_expectUntil;   /* a save may come in until then (GetTickCount; 0 = none expected) */
/* A restarted game: the addresses its save (and the answers to its ask) may come from; none = match peers only.
   Written under g_sx; read without it by sx_packet's first check (a stale read only drops or takes one datagram). */
static volatile uint32_t g_expectSet[SX_EXPECT_MAX];
static volatile int g_nexpect;

/* The request (3b-1). Asker: what it asks and what it was answered. Waiting PC: the last ask from a match player,
   and its own match for the answers it gives by itself. */
static struct {
	uint32_t matchId; int house; uint32_t tries; DWORD last, heardAt; int answers;
	struct { DWORD first, last; } heard[SX_EXPECT_MAX];   /* "heard" from g_expectSet[i]: its first answer, its last */
	DWORD firstHeard;                                     /* ... and the first one of all */
} g_askOut;
static struct { uint32_t from, matchId; int house; int fresh; } g_askIn;
static volatile uint32_t g_matchId;
static volatile int g_matchState;      /* 0 none, 1 runs, 2 has ended */
static struct { uint32_t addr; DWORD at; } g_answered[4];

static int expected(void)
{
	DWORD until = g_expectUntil;
	return until && (int)(until - GetTickCount()) > 0;
}

static int expect_from(uint32_t addr)
{
	int n = g_nexpect;
	for (int i = 0; i < n && i < SX_EXPECT_MAX; i++)
		if (g_expectSet[i] == addr) return 1;
	return 0;
}

/* Whose save this game takes, and from when on. Every player who is there can save for a
   rejoin: the one with the lowest house number at once, each next one SX_TURN_MS later. A match that waits names them on
   every pass (YRQoL_Net_SaveTurns), a restarted game from its ask's answers (ask_turns). A save before its sender's turn
   is kept like one that is held back: its sender is not told we have it, its turn may still come (the PCs' clocks and who
   they hear differ a little). But it is in nobody's way: the saver whose turn it is takes its place, our game may save
   itself, and Drop stays open. A sender that loses its place so offers its save again (on_ack): when two savers cross,
   the player who asks takes one of them, the other gives up, and everybody else ends up with the first. */
static struct { uint32_t addr; int rank; DWORD since; } g_turn[SX_MAX_PEERS];   /* rank -1: no saver now */
static int g_nturn = -1;               /* -1 = nobody is named: any sender that gets here */
static int g_inMatch;                  /* our game is in the match and looks at each save (SaveHold); 0 = started again */
static DWORD g_endAt;                  /* a save that counted did not arrive then (0 = none) */

typedef struct {
	uint32_t addr;
	int optional;           /* not the asker: left out when it has not answered the offer within SX_JOIN_MS */
	int left;               /* left out: no longer counted, sent nothing */
	int started;            /* it answered the offer */
	int status;             /* ST_* as the peer reports it */
	int goAcked;
	uint8_t tag;            /* the note's byte for this receiver alone */
	uint32_t base, next;    /* lowest chunk it misses; next chunk to send */
	uint32_t said;          /* ... the lowest one by its last answer */
	DWORD lastOffer, lastProgress, lastGo;
	DWORD lastHeard;        /* its last answer (on_ack) */
	DWORD joinAt;           /* optional: SX_JOIN_MS counts from here */
	uint32_t best;          /* optional: the most it ever said it has (base goes back to 0 when it goes quiet) ... */
	DWORD advancedAt;       /* ... and when that last grew, or it first answered: SX_STALL_MS counts from here */
} sx_peer;

static struct {
	int active;             /* the worker runs */
	int result;             /* after it ended: 0 none, 3 failed, 4 every peer loaded on GO */
	int failed, cancel, go;
	uint32_t id, size, chunks;
	int frame;
	uint8_t hash[32];
	uint8_t* data;
	sx_peer peer[SX_MAX_PEERS];
	int npeers;
	DWORD startedAt, goAt;
	int noteLen;
	uint8_t note[SX_NOTE_MAX];
} g_tx;

/* After the GO window: the players who have the save but never answered GO, and until when it goes on to them. */
static struct { uint32_t id; uint32_t addr[SX_MAX_PEERS]; int n; DWORD until, last, goAt; } g_late;

/* Test only: YRQOL_TEST_GO_LOST=<ms> on the sender: every GO of the first <ms> after
   the word to load is not sent, as if lost on the way. */
static int go_lost(DWORD sinceGo)
{
	static int ms = -2;
	if (ms == -2) { char b[16]; ms = GetEnvironmentVariableA("YRQOL_TEST_GO_LOST", b, sizeof b) > 0 ? atoi(b) : 0; }
	return ms > 0 && sinceGo < (DWORD)ms;
}

static struct {
	int active;
	uint32_t from, id, size, chunks, have, lowest;
	int frame;
	int status;             /* ST_RECEIVING / ST_OK / ST_FAILED */
	int go;                 /* GO arrived: the game may take it */
	int taken;              /* the game took it (SaveTake); kept so a late GO is still answered */
	int hold;               /* our game would refuse it as things stand: its sender is not told we have it */
	DWORD heldAt;           /* ... since when, counted from the last chunk */
	int unseen;             /* our game has not looked at it yet (SaveHold) */
	int refused;            /* our game will not load it, whatever comes */
	int turn;               /* its sender's turn has come (it stays so for this save) */
	uint8_t hash[32];
	uint8_t* data;
	uint8_t* got;
	DWORD startedAt, lastAt;
	int noteLen;            /* the offer's note (0 = none) and its byte for us */
	uint8_t tag;
	uint8_t note[SX_NOTE_MAX];
} g_rx;

/* The note of the save our game took last (SaveTake copies it). Once a save is taken, another PC's offer is no longer
   answered BUSY and replaces g_rx, note included; the game reads this copy (SaveTakenNote) for the save it loads. */
static struct { int len; uint8_t tag; uint32_t from, id; uint8_t note[SX_NOTE_MAX]; } g_tk;

/* The Ready step. In: who told us they are ready, and for which load. Out: whom we told, and who acknowledged. */
#define SX_READY_IN 16          /* at most two loads' flags per player */
static struct { uint32_t addr, id, seq; DWORD at; int state, ignored; } g_rdyIn[SX_READY_IN];
static struct { uint32_t addr, id, seq; DWORD last; int state, acked; } g_rdyOut[SX_MAX_PEERS];
static uint32_t g_rdyCur;       /* the load our Phobos asks about now: its slots are never given up (review, 3b-2) */
static uint32_t g_rdyOf[SX_MAX_PEERS];   /* ... for these players, its connections ... */
static DWORD g_rdyAt;           /* ... and when it last asked */

/* Chat in the waiting boxes (step 3b-2 part 7). Out: the lines this PC said, until every peer acknowledged them or
   SX_CHAT_GIVE_UP_MS. In: lines heard and not yet taken by our Phobos; per sender the numbers already shown. */
#define SX_CHAT_MAX 80
#define SX_CHAT_MS 250
#define SX_CHAT_GIVE_UP_MS 10000
#define SX_CHAT_OUT 8
#define SX_CHAT_IN 16
#define SX_CHAT_SEEN 32
static uint32_t g_chatSeq;
static struct { uint32_t seq; int len; char text[SX_CHAT_MAX]; DWORD at, last; uint32_t to[SX_MAX_PEERS]; int nto; unsigned acked; } g_chatOut[SX_CHAT_OUT];
static struct { uint32_t from; char text[SX_CHAT_MAX + 1]; } g_chatIn[SX_CHAT_IN];
static int g_chatInN;
static struct { uint32_t addr; uint32_t seen[SX_CHAT_SEEN]; int next; DWORD rate[2]; } g_chatFrom[SX_MAX_PEERS];

#define LOG(...) do { if (g_host.log) g_host.log(__VA_ARGS__); } while (0)

/* ---- datagrams ---- */
static uint32_t fnv32(const uint8_t* p, int n)
{
	uint32_t h = 2166136261u;
	for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
	return h;
}

static int sha256(const void* data, ULONG len, uint8_t out[32])
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	int ok = 0;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0) {
		if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
			ok = BCryptHashData(h, (PUCHAR)data, len, 0) >= 0 && BCryptFinishHash(h, out, 32, 0) >= 0;
			BCryptDestroyHash(h);
		}
		BCryptCloseAlgorithmProvider(alg, 0);
	}
	return ok;
}

static void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

static int build(uint8_t* out, int type, const uint8_t* body, int len)
{
	memcpy(out, "YQSV", 4);
	out[4] = (uint8_t)type;
	out[5] = SX_VERSION;
	out[6] = (uint8_t)(len & 0xFF);
	out[7] = (uint8_t)(len >> 8);
	if (len) memcpy(out + SX_HDR, body, len);
	put32(out + SX_HDR + len, fnv32(out, SX_HDR + len));
	return SX_HDR + len + SX_TAIL;
}

int sx_is_ours(const void* data, int len)
{
	const uint8_t* p = (const uint8_t*)data;
	if (len < SX_HDR + SX_TAIL || memcmp(p, "YQSV", 4) != 0 || p[5] != SX_VERSION) return 0;
	int body = p[6] | (p[7] << 8);
	if (body != len - SX_HDR - SX_TAIL) return 0;
	return get32(p + SX_HDR + body) == fnv32(p, SX_HDR + body);
}

static void send_small(uint32_t to, int type, const uint8_t* body, int len)
{
	uint8_t f[SX_HDR + 96 + SX_TAIL];
	if (len > 96 || !g_host.send) return;
	g_host.send(to, f, build(f, type, body, len));
}

static void send_ack(uint32_t to, uint32_t id, uint32_t next, int status)
{
	uint8_t b[9];
	put32(b, id);
	put32(b + 4, next);
	b[8] = (uint8_t)status;
	send_small(to, T_ACK, b, 9);
}

static int turn_row(uint32_t from)   /* the sender's place in g_turn, -1 = not there; caller holds g_sx */
{
	for (int i = 0; i < g_nturn; i++)
		if (g_turn[i].addr == from) return i;
	return -1;
}

static int turn_now(uint32_t from)   /* this player may send us its save now; caller holds g_sx */
{
	int const i = turn_row(from);
	if (g_nturn < 0) return 1;
	if (i < 0 || g_turn[i].rank < 0) return 0;
	return (int)(GetTickCount() - g_turn[i].since) >= g_turn[i].rank * SX_TURN_MS;   /* signed: an answer may be 1 ms ahead */
}

static int rx_early(void)   /* the save's sender is not the one to send it (yet); caller holds g_sx */
{
	if (!g_rx.turn) g_rx.turn = turn_now(g_rx.from);
	return !g_rx.turn && !g_rx.refused;
}

static int rx_held(void)   /* its sender is not told that we have it; caller holds g_sx */
{
	return !g_rx.go && (g_rx.hold || g_rx.unseen || rx_early());
}

static int rx_weak(void)   /* as things stand our game would not load it: it is in nobody's way; caller holds g_sx */
{
	return g_rx.refused || rx_held();
}

static void rx_over(void)   /* the save that was coming in does not arrive; caller holds g_sx */
{
	if (g_rx.active && !g_rx.taken && g_rx.status != ST_FAILED && !rx_weak()) g_endAt = GetTickCount() | 1;
}

/* What the sender is told of the save: one that is held back still counts as coming in. */
static int rx_said(void)   /* caller holds g_sx */
{
	return g_rx.status == ST_OK && rx_held() ? ST_RECEIVING : g_rx.status;
}

static void rx_free(void)   /* caller holds g_sx */
{
	free(g_rx.data);
	free(g_rx.got);
	memset(&g_rx, 0, sizeof g_rx);
}

/* A save that can no longer lead to a load is forgotten: its sender died or
   never finishes it, and while it counted as "coming in" nobody could press Drop and this PC could not save for a rejoin.
   The limits are the sender's own, counted from a start that is never before the sender's, so no honest transfer is cut
   short, however slow: it gives up after SX_GIVE_UP_MS, and the last GO goes out SX_RX_OK_MS after the start. */
static void rx_expire(void)   /* caller holds g_sx */
{
	if (!g_rx.active || g_rx.go || g_rx.taken || g_rx.status == ST_FAILED) return;
	/* A sender that crashed in the middle kept the save "coming in" for the whole
	   SX_GIVE_UP_MS, and the next saver in line waits while one comes in (NetRejoin.cpp SaveComing). */
	if (g_rx.status == ST_RECEIVING && GetTickCount() - g_rx.lastAt > SX_QUIET_MS) {
		LOG("save: the incoming save is given up, its sender sent nothing for %d s", SX_QUIET_MS / 1000);
		rx_over();
		rx_free();
		return;
	}
	DWORD const limit = g_rx.status == ST_RECEIVING ? SX_GIVE_UP_MS : SX_RX_OK_MS;
	if (GetTickCount() - g_rx.startedAt <= limit) return;
	LOG("save: the incoming save is given up, its sender never %s", g_rx.status == ST_RECEIVING ? "finished it" : "said to load it");
	rx_over();
	rx_free();
}

/* ---- receiving ---- */
/* A datagram that fits what goes on here shows its sender is still in the match, and keeps it a match peer. Called by the
   handlers once they have checked that, never for just any datagram: a dropped player stayed a match peer for good by
   sending one every few seconds. */
static void heard(uint32_t from)
{
	if (g_host.heard) g_host.heard(from);
}

static int rx_on(void)   /* the save that comes in is still wanted, from a player of our match; caller holds g_sx */
{
	return g_rx.active && !g_rx.taken && g_rx.status != ST_FAILED && expected() && (g_nturn < 0 || turn_row(g_rx.from) >= 0);
}

/* That load's Ready step is on, and our game has a connection for this player (a dropped one has none). */
static int ready_on(uint32_t from, uint32_t id)   /* caller holds g_sx */
{
	if (!id || id != g_rdyCur || GetTickCount() - g_rdyAt > SX_LIVE_MS) return 0;
	for (int i = 0; i < SX_MAX_PEERS; i++)
		if (g_rdyOf[i] == from) return 1;
	return 0;
}

/* Every chunk is here: check the hash and put the file in place under its one fixed name. */
static void rx_finish(void)   /* caller holds g_sx */
{
	uint8_t hash[32];
	g_rx.status = ST_FAILED;
	if (!sha256(g_rx.data, g_rx.size, hash) || memcmp(hash, g_rx.hash, 32) != 0) {
		LOG("save: received %u bytes, but the hash differs: thrown away", g_rx.size);
		return;
	}
	HANDLE h = CreateFileA(SX_FILE_TMP, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		LOG("save: can't write the received save (error %lu)", GetLastError());
		return;
	}
	DWORD wrote = 0;
	BOOL ok = WriteFile(h, g_rx.data, g_rx.size, &wrote, NULL) && wrote == g_rx.size;
	CloseHandle(h);
	if (!ok || !MoveFileExA(SX_FILE_TMP, SX_FILE_IN, MOVEFILE_REPLACE_EXISTING)) {
		LOG("save: can't write the received save (error %lu)", GetLastError());
		DeleteFileA(SX_FILE_TMP);
		return;
	}
	g_rx.status = ST_OK;
	free(g_rx.data);   /* the file has it now */
	g_rx.data = NULL;
	LOG("save: received %u bytes for frame %d, hash ok", g_rx.size, g_rx.frame);
}

static void on_offer(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	int noteLen = 0;
	if (len != 48) {   /* with a note: [48][tag][u16 length][note] */
		if (len < 51) return;
		noteLen = b[49] | (b[50] << 8);
		if (noteLen > SX_NOTE_MAX || len != 51 + noteLen) return;
	}
	uint32_t id = get32(b), size = get32(b + 8), chunk = get32(b + 12);
	if (!id) return;
	if (g_tx.active) {   /* we are sending one ourselves */
		send_ack(from, id, 0, ST_BUSY);
		return;
	}
	if (g_rx.active && g_rx.id == id && g_rx.from == from) {   /* the offer again: say where we are */
		if (rx_on()) heard(from);
		if (g_rx.status != ST_RECEIVING || expected()) send_ack(from, id, g_rx.lowest, rx_said());
		return;
	}
	if (!expected()) return;   /* our match runs: no save is wanted (the sender asks again; we may be waiting by then) */
	if (g_nturn >= 0 && turn_row(from) < 0) return;   /* a player our match has dropped */
	DWORD now = GetTickCount();
	int const over = g_rx.active && rx_weak() && turn_now(from);   /* the saver whose turn it is; what we have is not from them */
	if (g_rx.active && g_rx.status == ST_RECEIVING && now - g_rx.lastAt < SX_QUIET_MS && !over) {
		send_ack(from, id, 0, ST_BUSY);   /* another transfer is still coming in */
		return;
	}
	if (g_rx.active && g_rx.go && !g_rx.taken) {   /* one is waiting to be loaded: the game takes it first */
		send_ack(from, id, 0, ST_BUSY);
		return;
	}
	/* A finished save that waits for its GO is kept against another PC's offer (with 3+ players, a saver that can't hear the first one saves too after 6 s; taking its offer threw the first
	   save away and its GO was then rejected). The second saver's transfer fails on our BUSY and it offers again
	   15 s later, so a first saver that died is replaced once its GO could no longer come. The same PC with a new
	   id (its first transfer failed and it saves again) is taken. */
	if (g_rx.active && g_rx.status == ST_OK && !g_rx.go && !g_rx.hold && g_rx.from != from && now - g_rx.lastAt < SX_HOLD_MS && !over) {
		LOG("save: another player offers a save while ours waits for the word to load: kept ours");
		send_ack(from, id, 0, ST_BUSY);
		return;
	}
	if (size == 0 || size > SX_MAX_SIZE || chunk != SX_CHUNK) {
		LOG("save: offer refused (size %u, chunk %u)", size, chunk);
		send_ack(from, id, 0, ST_FAILED);
		return;
	}
	if (g_rx.from == from) rx_over();   /* its last one did not arrive, and we were not told */
	else if (over) send_ack(g_rx.from, g_rx.id, 0, ST_BUSY);
	rx_free();
	g_rx.chunks = (size + SX_CHUNK - 1) / SX_CHUNK;
	g_rx.data = (uint8_t*)malloc(size);
	g_rx.got = (uint8_t*)calloc(g_rx.chunks, 1);
	if (!g_rx.data || !g_rx.got) {
		rx_free();
		send_ack(from, id, 0, ST_FAILED);
		return;
	}
	g_tx.result = 0;
	g_rx.active = 1;
	g_rx.from = from;
	g_rx.id = id;
	g_rx.frame = (int)get32(b + 4);
	g_rx.size = size;
	g_rx.startedAt = g_rx.lastAt = now;
	g_rx.unseen = g_inMatch;
	g_rx.turn = turn_now(from);
	memcpy(g_rx.hash, b + 16, 32);
	if (len != 48) {
		g_rx.tag = b[48];
		g_rx.noteLen = noteLen;
		memcpy(g_rx.note, b + 51, (size_t)noteLen);
	}
	LOG("save: a save of frame %d is coming in (%u bytes, %u chunks, note %d bytes)%s", g_rx.frame, size, g_rx.chunks, noteLen,
		g_rx.turn ? "" : ", before its sender's turn");
	send_ack(from, id, 0, ST_RECEIVING);
}

static void on_data(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len < 8 || !g_rx.active || g_rx.from != from || get32(b) != g_rx.id) return;
	if (rx_on()) heard(from);
	uint32_t index = get32(b + 4);
	int n = len - 8;
	if (g_rx.status == ST_RECEIVING && !expected()) return;   /* not wanted any more: no answer, the sender gives up */
	if (g_rx.status == ST_RECEIVING && index < g_rx.chunks) {
		uint32_t want = index == g_rx.chunks - 1 ? g_rx.size - index * SX_CHUNK : SX_CHUNK;
		if ((uint32_t)n != want) return;
		if (!g_rx.got[index]) {
			memcpy(g_rx.data + (size_t)index * SX_CHUNK, b + 8, want);
			g_rx.got[index] = 1;
			g_rx.have++;
			while (g_rx.lowest < g_rx.chunks && g_rx.got[g_rx.lowest]) g_rx.lowest++;
		}
		g_rx.lastAt = GetTickCount();
		if (g_rx.have == g_rx.chunks) rx_finish();
	}
	send_ack(from, g_rx.id, g_rx.lowest, rx_said());
}

static void on_go(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len != 4 || !g_rx.active || g_rx.from != from || get32(b) != g_rx.id || g_rx.status != ST_OK) return;
	if (!g_rx.go && !expected()) return;   /* the match went on without it */
	if (rx_held()) return;   /* our game would not load it (yet): no answer, so the sender says it again */
	if (rx_on()) heard(from);
	if (!g_rx.go) LOG("save: told to load it now");
	g_rx.go = 1;
	send_small(from, T_GOACK, b, 4);
}

static void on_cancel(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len != 4 || !g_rx.active || g_rx.from != from || get32(b) != g_rx.id || g_rx.go) return;
	LOG("save: the sender gave up");
	rx_over();
	rx_free();
}

static sx_peer* tx_peer(uint32_t from)   /* caller holds g_sx */
{
	for (int i = 0; i < g_tx.npeers; i++)
		if (g_tx.peer[i].addr == from && !g_tx.peer[i].left) return &g_tx.peer[i];
	return NULL;
}

static int tx_live(void)   /* receivers still counted; caller holds g_sx */
{
	int n = 0;
	for (int i = 0; i < g_tx.npeers; i++) n += !g_tx.peer[i].left;
	return n;
}

static void put_answer(uint8_t* b, uint32_t matchId, int house, int verdict)
{
	put32(b, matchId);
	b[4] = (uint8_t)house;
	b[5] = (uint8_t)verdict;
}

/* An ASK from a player of our match: kept for our Phobos, which decides. Our match is over: "ended" at once. */
static void on_ask(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len != 9 || !get32(b)) return;
	if (g_matchState == 2 && get32(b) == g_matchId) {
		uint8_t a[6];
		put_answer(a, g_matchId, b[4], V_ENDED);
		send_small(from, T_ANSWER, a, 6);
		return;
	}
	if (!g_askIn.fresh || g_askIn.from != from || g_askIn.house != b[4])
		LOG("rejoin: a player of our match asks to get back in (house %u)", b[4]);
	g_askIn.from = from;
	g_askIn.matchId = get32(b);
	g_askIn.house = b[4];
	g_askIn.fresh = 1;
}

/* An ASK from an address our game no longer calls: the one answer given outside the match, from what our Phobos said
   of its match. Only for that match's id; at most one a second per address; nothing else changes. */
static void on_ask_stranger(uint32_t from, const uint8_t* b, int len, const sx_via* via)
{
	uint8_t a[6], f[SX_HDR + 6 + SX_TAIL];
	int verdict, slot = 0;
	if (len != 9 || !via || !g_host.reply) return;
	uint32_t id = get32(b);
	int state = g_matchState;
	if (!id || id != g_matchId || !state) return;
	verdict = state == 1 ? V_DROPPED : V_ENDED;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_sx);
	for (int i = 0; i < 4; i++) {
		if (g_answered[i].addr == from) { slot = i; break; }
		if ((int)(g_answered[i].at - g_answered[slot].at) < 0) slot = i;   /* else the oldest */
	}
	int due = g_answered[slot].addr != from || now - g_answered[slot].at >= 1000;
	if (due) { g_answered[slot].addr = from; g_answered[slot].at = now; }
	LeaveCriticalSection(&g_sx);
	if (!due) return;
	put_answer(a, id, b[4], verdict);
	g_host.reply(from, via, f, build(f, T_ANSWER, a, 6));
	LOG("rejoin: asked by a PC our game no longer calls (house %u): answered \"%s\"", b[4], verdict == V_DROPPED ? "dropped" : "ended");
}

/* Asker: an answer from one of the PCs it asked. */
static void on_answer(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len != 6 || !expect_from(from) || !g_askOut.matchId || get32(b) != g_askOut.matchId || b[4] != g_askOut.house) return;
	if (b[5] < V_DROPPED || b[5] > V_HEARD) return;
	if (GetTickCount() - g_askOut.last <= SX_LIVE_MS) heard(from);   /* we still ask */
	int bit = 1 << (b[5] - 1);
	if (!(g_askOut.answers & bit))
		LOG("rejoin: answered \"%s\"", b[5] == V_DROPPED ? "dropped" : b[5] == V_ENDED ? "ended" : "heard, a save is coming");
	g_askOut.answers |= bit;
	if (b[5] != V_HEARD) return;
	DWORD const now = g_askOut.heardAt = GetTickCount() | 1;
	if (!g_askOut.firstHeard) g_askOut.firstHeard = now;
	for (int i = 0; i < g_nexpect; i++)
		if (g_expectSet[i] == from) {
			if (!g_askOut.heard[i].first) g_askOut.heard[i].first = now;
			g_askOut.heard[i].last = now;
		}
}

static void on_ack(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	sx_peer* p;
	if (len != 9 || !g_tx.active || get32(b) != g_tx.id || !(p = tx_peer(from))) return;
	heard(from);
	uint32_t next = get32(b + 4);
	if (p->optional && p->status == ST_RECEIVING && b[8] == ST_BUSY) {   /* busy with another save: offered again until SX_JOIN_MS */
		if (p->started) {   /* ... which took the place of ours */
			p->started = 0;
			p->base = p->next = p->best = 0;
			p->joinAt = GetTickCount();
		}
		return;
	}
	if (!p->started) p->advancedAt = GetTickCount();
	p->started = 1;
	p->lastHeard = GetTickCount();
	p->said = next;
	if (next > p->base && next <= g_tx.chunks) {
		p->base = next;
		p->lastProgress = GetTickCount();
	}
	if (next > p->best && next <= g_tx.chunks) {
		p->best = next;
		p->advancedAt = GetTickCount();
	}
	if (b[8] != ST_RECEIVING && p->status == ST_RECEIVING) {
		p->status = b[8];
		LOG("save: a player %s", b[8] == ST_OK ? "has the save" : b[8] == ST_BUSY ? "is busy with another save" : "could not take the save");
	}
}

static void on_goack(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	sx_peer* p;
	if (len == 4 && g_late.n && get32(b) == g_late.id) {   /* a late GO was heard */
		for (int i = 0; i < g_late.n; i++)
			if (g_late.addr[i] == from) {
				g_late.addr[i] = g_late.addr[--g_late.n];
				heard(from);
				LOG("save: a player answered the late word to load");
				break;
			}
		return;
	}
	if (len != 4 || !g_tx.active || get32(b) != g_tx.id || !(p = tx_peer(from))) return;
	heard(from);
	p->goAcked = 1;
}

static void on_ready(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	/* One slot per sender AND load: a late datagram for an older load must not wipe the flag for the newer one
	   (fresh-eyes review: the sender had its acknowledgement and would never have said it again). A sender keeps at
	   most two; its older one goes first, then a slot of a player the game no longer calls. */
	int slot = -1, empty = -1, own = -1, owned = 0, gone = -1, fresh = 0;
	uint32_t id = len == 4 || len == 9 ? get32(b) : 0;
	int state = len == 9 ? (b[4] & 1) : 1;
	uint32_t seq = len == 9 ? get32(b + 5) : 0;
	uint8_t ack[8];
	DWORD now = GetTickCount();
	if (!id) return;
	if (ready_on(from, id)) heard(from);
	for (int i = 0; i < SX_READY_IN; i++) {
		if (!g_rdyIn[i].addr) { if (empty < 0) empty = i; continue; }
		if (g_rdyIn[i].addr == from) {
			if (g_rdyIn[i].id == id) { slot = i; break; }
			owned++;
			/* Never the current load's slot: a sender that pushed it out with flags for made-up loads would start
			   its count of take-backs again from nothing (fresh-eyes review, 3b-2). */
			if (g_rdyIn[i].id != g_rdyCur && (own < 0 || (int)(g_rdyIn[i].at - g_rdyIn[own].at) < 0)) own = i;
		}
		else if (gone < 0 && (!g_host.is_peer || !g_host.is_peer(g_rdyIn[i].addr))) gone = i;
	}
	if (slot < 0) {
		if (g_rdyCur && id != g_rdyCur) return;   /* while a Ready step is on, only its own load counts */
		slot = owned >= 2 ? own : empty >= 0 ? empty : gone >= 0 ? gone : own;
		if (slot < 0) return;
		g_rdyIn[slot].addr = from;
		g_rdyIn[slot].id = id;
		g_rdyIn[slot].seq = 0;
		g_rdyIn[slot].state = 0;
		g_rdyIn[slot].ignored = 0;
		fresh = 1;
	}
	if (fresh || seq > g_rdyIn[slot].seq) {
		if (!state && seq > SX_NOTREADY_LAST) {   /* a third take-back: not allowed, the player stays ready */
			g_rdyIn[slot].ignored++;
			state = 1;
			LOG("ready: a \"not ready\" past the limit is ignored (load %08X, number %u)", id, seq);
		}
		if (fresh || state != g_rdyIn[slot].state)
			LOG("ready: a player says %s (load %08X, number %u)", state ? "Ready" : "not ready", id, seq);
		g_rdyIn[slot].seq = seq;
		g_rdyIn[slot].state = state;
	}
	g_rdyIn[slot].at = now;
	put32(ack, id);
	put32(ack + 4, seq);
	send_small(from, T_READYACK, ack, 8);
}

static void on_readyack(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	uint32_t seq;
	if (len != 4 && len != 8) return;
	seq = len == 8 ? get32(b + 4) : 0;
	if (ready_on(from, get32(b))) heard(from);
	for (int i = 0; i < SX_MAX_PEERS; i++)
		if (g_rdyOut[i].addr == from && g_rdyOut[i].id == get32(b) && seq >= g_rdyOut[i].seq) g_rdyOut[i].acked = 1;
}

static void on_chat(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len < 5 || len > 4 + SX_CHAT_MAX) return;
	uint32_t seq = get32(b);
	for (int i = 4; i < len; i++)
		if (b[i] < 0x20 || b[i] > 0x7E) return;   /* printable characters only */
	uint8_t ack[4];
	put32(ack, seq);
	int slot = -1, empty = -1, gone = -1;
	for (int i = 0; i < SX_MAX_PEERS; i++) {
		if (g_chatFrom[i].addr == from) { slot = i; break; }
		if (!g_chatFrom[i].addr) { if (empty < 0) empty = i; }
		else if (gone < 0 && g_host.is_peer && !g_host.is_peer(g_chatFrom[i].addr)) gone = i;
	}
	if (slot < 0) {
		slot = empty >= 0 ? empty : gone;
		if (slot < 0) return;   /* not acknowledged: said again, and taken once a slot is free */
		memset(&g_chatFrom[slot], 0, sizeof g_chatFrom[slot]);
		g_chatFrom[slot].addr = from;
	}
	for (int i = 0; i < SX_CHAT_SEEN; i++)
		if (g_chatFrom[slot].seen[i] == seq) {   /* shown once; a repeat is answered again (our answer was lost) */
			send_small(from, T_CHATACK, ack, 4);
			return;
		}
	DWORD now = GetTickCount();
	/* A third line within a second is not taken and not acknowledged: its sender says it again 250 ms later (review:
	   an acknowledged but dropped line was lost for good). A flood stays capped at two lines a second. */
	if (g_chatFrom[slot].rate[0] && now - g_chatFrom[slot].rate[0] < 1000) return;
	send_small(from, T_CHATACK, ack, 4);
	g_chatFrom[slot].seen[g_chatFrom[slot].next] = seq;
	g_chatFrom[slot].next = (g_chatFrom[slot].next + 1) % SX_CHAT_SEEN;
	g_chatFrom[slot].rate[0] = g_chatFrom[slot].rate[1];
	g_chatFrom[slot].rate[1] = now | 1;
	if (g_chatInN >= SX_CHAT_IN) {   /* nobody takes them: the oldest goes */
		memmove(&g_chatIn[0], &g_chatIn[1], sizeof g_chatIn[0] * (SX_CHAT_IN - 1));
		g_chatInN--;
	}
	g_chatIn[g_chatInN].from = from;
	memcpy(g_chatIn[g_chatInN].text, b + 4, len - 4);
	g_chatIn[g_chatInN].text[len - 4] = 0;
	g_chatInN++;
	LOG("chat: a line heard (number %u, %d characters)", seq, len - 4);
}

static void on_chatack(uint32_t from, const uint8_t* b, int len)   /* caller holds g_sx */
{
	if (len != 4) return;
	uint32_t seq = get32(b);
	for (int i = 0; i < SX_CHAT_OUT; i++)
		if (g_chatOut[i].seq == seq && g_chatOut[i].len)
			for (int k = 0; k < g_chatOut[i].nto; k++)
				if (g_chatOut[i].to[k] == from) g_chatOut[i].acked |= 1u << k;
}

void sx_packet(uint32_t from, const void* data, int len, const sx_via* via)
{
	const uint8_t* p = (const uint8_t*)data;
	if (!g_ready || !sx_is_ours(data, len)) return;
	int body = len - SX_HDR - SX_TAIL;
	if (g_host.is_peer && !g_host.is_peer(from)) {   /* not a player of our match */
		if (p[4] == T_ASK) {   /* a player we dropped, or of a match that is over: told so, nothing else */
			on_ask_stranger(from, p + SX_HDR, body, via);
			return;
		}
		/* A game that was started again waits for its save from the addresses it named (its match file, or the test
		   switch's one): the PC that offers it is taken as a player of our match from here on (answers go out the way
		   its datagram came in), and their answers to its ask are heard. Nobody else. */
		if (!expected() || !expect_from(from)) return;
		if (p[4] == T_ANSWER) {
			EnterCriticalSection(&g_sx);
			on_answer(from, p + SX_HDR, body);
			LeaveCriticalSection(&g_sx);
			return;
		}
		/* ... or its GO for the save we hold: that PC goes stale 20 s after its last datagram, and a GO that comes later
		   (the late GO) must still be heard */
		int lateGo = 0;
		if (p[4] == T_GO) {
			EnterCriticalSection(&g_sx);
			lateGo = g_rx.active && g_rx.from == from && g_rx.status == ST_OK && !g_rx.taken;
			LeaveCriticalSection(&g_sx);
		}
		if ((p[4] != T_OFFER && !lateGo) || !via || !g_host.learn) return;
		g_host.learn(from, via);
		if (!g_host.is_peer(from)) return;
		LOG(lateGo ? "save: the PC our save came from is heard again" : "save: the PC we expect our save from is heard");
	}
	/* Neither an ask nor chat is the match talking, so their handlers never call heard(): the asker stays silent, and a
	   dropped player who chats in its box must not keep itself a match peer (review). */
	EnterCriticalSection(&g_sx);
	switch (p[4]) {
	case T_OFFER: on_offer(from, p + SX_HDR, body); break;
	case T_DATA: on_data(from, p + SX_HDR, body); break;
	case T_ACK: on_ack(from, p + SX_HDR, body); break;
	case T_GO: on_go(from, p + SX_HDR, body); break;
	case T_GOACK: on_goack(from, p + SX_HDR, body); break;
	case T_CANCEL: on_cancel(from, p + SX_HDR, body); break;
	case T_READY: on_ready(from, p + SX_HDR, body); break;
	case T_READYACK: on_readyack(from, p + SX_HDR, body); break;
	case T_ASK: on_ask(from, p + SX_HDR, body); break;
	case T_ANSWER: on_answer(from, p + SX_HDR, body); break;
	case T_CHAT: on_chat(from, p + SX_HDR, body); break;
	case T_CHATACK: on_chatack(from, p + SX_HDR, body); break;
	}
	LeaveCriticalSection(&g_sx);
}

/* ---- the sender's clock ---- */
/* The sender's clock: offers, chunks, repeats. Datagrams are built under the lock and sent outside it. */
static DWORD WINAPI tx_worker(LPVOID unused)
{
	typedef struct { uint32_t to; int len; uint8_t f[SX_HDR + 8 + SX_CHUNK + SX_TAIL]; } out_t;
	out_t* out = (out_t*)malloc(sizeof(out_t) * SX_MAX_PEERS * (SX_BURST + 2));
	int cancels = 0;   /* the CANCELs of a transfer given up, left in out[] */
	(void)unused;
	for (;;) {
		int n = 0, done = 0;
		EnterCriticalSection(&g_sx);
		DWORD now = GetTickCount();
		if (!out || g_tx.cancel || g_tx.failed) {   /* given up: the players are told to forget it */
			uint8_t b[4];
			put32(b, g_tx.id);
			for (int i = 0; out && i < g_tx.npeers; i++) {
				out[n].to = g_tx.peer[i].addr;
				out[n].len = build(out[n].f, T_CANCEL, b, 4);
				n++;
			}
			cancels = n;
			if (GetEnvironmentVariableA("YRQOL_TEST_CANCEL_LOST", NULL, 0)) n = 0;   /* the test: the first one is lost */
			g_tx.result = 3;
			g_endAt = now | 1;
			done = 1;
		}
		else {
			int acked = 0;
			for (int i = 0; i < g_tx.npeers; i++) {
				sx_peer* p = &g_tx.peer[i];
				if (p->left) continue;
				if (p->optional && !p->started && now - p->joinAt > SX_JOIN_MS) {
					/* a player who never answers (truly gone) must not keep the transfer from finishing (3b-1): the
					   load's first wait then waits for them like any silent player, and Drop is the way past */
					p->left = 1;
					LOG("save: a player did not answer the offer within %d s: the save goes on without them", SX_JOIN_MS / 1000);
					continue;
				}
				if (p->optional && p->started && p->status == ST_RECEIVING && !g_tx.go && now - p->advancedAt > SX_STALL_MS) {
					/* answered, then stopped taking it (a hung game, or a modified one stalling on purpose): the others
					   load without them, and the load's first wait treats them like any silent player (Drop) */
					p->left = 1;
					LOG("save: a player took the save no further for %d s: it goes on without them", SX_STALL_MS / 1000);
					continue;
				}
				if (p->status == ST_RECEIVING) {
					int offer = 0;
					if (!p->started) offer = now - p->lastOffer >= SX_OFFER_MS;
					else {
						if (now - p->lastProgress > SX_RTO_MS) {
							/* nothing new acknowledged: again from the lowest missing chunk; with every chunk out
							   and no verdict, the offer again (the peer answers with where it is). It may have
							   started over (another save took our save's place for a while): from where it is. */
							if (p->said < p->base) p->base = p->said;
							if (p->base >= g_tx.chunks) offer = 1;
							/* The game that answered is gone (a hung game's
							   network thread answered the first offer, then the player ended it and started it again).
							   The new one knows nothing of this transfer and ignores its chunks: offer it again, from
							   the first chunk. A live receiver answers the offer with where it is. */
							if (now - p->lastHeard > SX_REOFFER_MS) {
								offer = 1;
								p->base = 0;
								p->lastHeard = now;
							}
							p->next = p->base;
							p->lastProgress = now;
						}
						if (p->next < p->base) p->next = p->base;
						for (int k = 0; k < SX_BURST && p->next < g_tx.chunks && p->next < p->base + SX_WINDOW; k++) {
							uint32_t at = p->next * SX_CHUNK;
							uint32_t len = g_tx.size - at < SX_CHUNK ? g_tx.size - at : SX_CHUNK;
							uint8_t* f = out[n].f;
							memcpy(f, "YQSV", 4);
							f[4] = T_DATA;
							f[5] = SX_VERSION;
							f[6] = (uint8_t)((len + 8) & 0xFF);
							f[7] = (uint8_t)((len + 8) >> 8);
							put32(f + SX_HDR, g_tx.id);
							put32(f + SX_HDR + 4, p->next);
							memcpy(f + SX_HDR + 8, g_tx.data + at, len);
							put32(f + SX_HDR + 8 + len, fnv32(f, SX_HDR + 8 + len));
							out[n].to = p->addr;
							out[n].len = SX_HDR + 8 + len + SX_TAIL;
							n++;
							p->next++;
						}
					}
					if (offer) {
						uint8_t b[51 + SX_NOTE_MAX];
						int blen = 48;
						put32(b, g_tx.id);
						put32(b + 4, (uint32_t)g_tx.frame);
						put32(b + 8, g_tx.size);
						put32(b + 12, SX_CHUNK);
						memcpy(b + 16, g_tx.hash, 32);
						if (g_tx.noteLen > 0) {
							b[48] = p->tag;
							b[49] = (uint8_t)(g_tx.noteLen & 0xFF);
							b[50] = (uint8_t)(g_tx.noteLen >> 8);
							memcpy(b + 51, g_tx.note, (size_t)g_tx.noteLen);
							blen = 51 + g_tx.noteLen;
						}
						out[n].to = p->addr;
						out[n].len = build(out[n].f, T_OFFER, b, blen);
						n++;
						p->lastOffer = now;
					}
				}
				else if (p->status != ST_OK) {
					if (p->optional) {   /* could not take it: the save goes on without them (fresh-eyes review) */
						p->left = 1;
						LOG("save: a player could not take the save: it goes on without them");
						continue;
					}
					g_tx.failed = 1;
				}
				if (g_tx.go && p->status == ST_OK) {
					if (p->goAcked) acked++;
					else if (now - p->lastGo >= SX_GO_MS) {
						uint8_t b[4];
						put32(b, g_tx.id);
						out[n].to = p->addr;
						out[n].len = build(out[n].f, T_GO, b, 4);
						if (!go_lost(now - g_tx.goAt)) n++;
						p->lastGo = now;
					}
				}
			}
			if (!g_tx.go && now - g_tx.startedAt > SX_GIVE_UP_MS) g_tx.failed = 1;
			if (!tx_live()) g_tx.failed = 1;   /* nobody left to send to */
			if (g_tx.go && (acked == tx_live() || now - g_tx.goAt > SX_GO_GIVE_UP_MS)) {
				g_tx.result = acked == tx_live() ? 4 : 3;
				done = 1;
				if (acked != tx_live()) {
					/* the GO window is over and our game loads now; whoever has the save but never answered the GO
					   (lost on the way) keeps getting it, or it sits in "Receiving the match..." while we play on
					   from the save */
					memset(&g_late, 0, sizeof g_late);
					for (int i = 0; i < g_tx.npeers; i++) {
						sx_peer* p = &g_tx.peer[i];
						if (!p->left && p->status == ST_OK && !p->goAcked) g_late.addr[g_late.n++] = p->addr;
					}
					if (g_late.n) {
						g_late.id = g_tx.id;
						g_late.goAt = g_tx.goAt;
						g_late.until = now + SX_GO_LATE_MS;
						LOG("save: %d player(s) did not answer the word to load: it goes on to them for %d s more",
							g_late.n, SX_GO_LATE_MS / 1000);
					}
				}
			}
		}
		if (done) {
			free(g_tx.data);
			g_tx.data = NULL;
			g_tx.active = 0;
		}
		LeaveCriticalSection(&g_sx);
		for (int i = 0; i < n; i++) g_host.send(out[i].to, out[i].f, out[i].len);
		if (done) break;
		Sleep(4);
	}
	/* Nothing answers a CANCEL, and a lost one kept Drop closed on a PC that had the whole save for up to SX_RX_OK_MS:
	  said again for a while. It names this transfer's id, so a newer save is safe. */
	for (int k = 1; cancels && k < SX_CANCEL_TIMES; k++) {
		Sleep(SX_CANCEL_EVERY_MS);
		for (int i = 0; i < cancels; i++)
			if (!g_host.is_peer || g_host.is_peer(out[i].to)) g_host.send(out[i].to, out[i].f, out[i].len);
	}
	if (cancels) {   /* nothing was told to load: no late GO, and a newer save's is not ours */
		free(out);
		return 0;
	}
	/* The late GO: until each answers, leaves the match, the time is up, or a new transfer or match takes over. */
	for (;;) {
		int n = 0, stop = 0;
		EnterCriticalSection(&g_sx);
		DWORD now = GetTickCount();
		if (!out || !g_late.n || g_tx.active || (int)(now - g_late.until) > 0) stop = 1;
		else if (now - g_late.last >= SX_GO_LATE_EVERY_MS) {
			uint8_t b[4];
			put32(b, g_late.id);
			for (int i = 0; i < g_late.n; i++) {
				if (g_host.is_peer && !g_host.is_peer(g_late.addr[i])) continue;   /* dropped: not ours any more */
				out[n].to = g_late.addr[i];
				out[n].len = build(out[n].f, T_GO, b, 4);
				n++;
			}
			g_late.last = now;
			if (!n) stop = 1;
			else if (go_lost(now - g_late.goAt)) n = 0;   /* the test: still lost */
		}
		if (stop) {
			if (g_late.n && !g_tx.active) LOG("save: %d player(s) never answered the word to load", g_late.n);
			memset(&g_late, 0, sizeof g_late);
		}
		LeaveCriticalSection(&g_sx);
		for (int i = 0; i < n; i++) g_host.send(out[i].to, out[i].f, out[i].len);
		if (stop) break;
		Sleep(50);
	}
	free(out);
	return 0;
}

void sx_init(const sx_host* host)
{
	g_host = *host;
	InitializeCriticalSection(&g_sx);
	g_ready = 1;
}

/* ---- for our Phobos ---- */

/* Offer this save (of game frame `frame`) to these match peers, each with its own byte of the note. id: the resume
   marker, not 0. Returns how many players it goes to; 0 = nobody to send to; -1 = not possible now. */
static int tx_start(const void* data, int len, unsigned id, int frame, const uint32_t* peers, const uint8_t* tags, int n,
	const void* note, int noteLen, int restOptional)
{
	if (!g_ready || !data || len <= 0 || (unsigned)len > SX_MAX_SIZE || !id) return -1;
	if (noteLen < 0 || noteLen > SX_NOTE_MAX || (noteLen && !note)) return -1;
	if (n <= 0) return 0;
	uint8_t* copy = (uint8_t*)malloc((size_t)len);
	uint8_t hash[32];
	if (!copy || !sha256(data, (ULONG)len, hash)) { free(copy); return -1; }
	memcpy(copy, data, (size_t)len);
	EnterCriticalSection(&g_sx);
	if (g_tx.active || (g_rx.active && g_rx.status == ST_RECEIVING && !rx_weak())) {
		LeaveCriticalSection(&g_sx);
		free(copy);
		return -1;
	}
	rx_free();
	memset(&g_tx, 0, sizeof g_tx);
	memset(&g_late, 0, sizeof g_late);   /* a new save: the last one's late GO is over */
	g_tx.id = id;
	g_tx.frame = frame;
	g_tx.size = (uint32_t)len;
	g_tx.chunks = ((uint32_t)len + SX_CHUNK - 1) / SX_CHUNK;
	g_tx.data = copy;
	memcpy(g_tx.hash, hash, 32);
	g_tx.npeers = n;
	g_tx.startedAt = GetTickCount();
	g_tx.noteLen = noteLen;
	if (noteLen) memcpy(g_tx.note, note, (size_t)noteLen);
	for (int i = 0; i < n; i++) {
		g_tx.peer[i].addr = peers[i];
		g_tx.peer[i].tag = tags ? tags[i] : 0;
		g_tx.peer[i].optional = restOptional && i > 0;
		g_tx.peer[i].lastOffer = g_tx.startedAt - SX_OFFER_MS;
		g_tx.peer[i].lastProgress = g_tx.peer[i].joinAt = g_tx.startedAt;
	}
	g_tx.active = 1;
	LeaveCriticalSection(&g_sx);
	HANDLE t = CreateThread(NULL, 0, tx_worker, NULL, 0, NULL);
	if (!t) {
		EnterCriticalSection(&g_sx);
		free(g_tx.data);
		memset(&g_tx, 0, sizeof g_tx);
		LeaveCriticalSection(&g_sx);
		return -1;
	}
	CloseHandle(t);
	LOG("save: sending %d bytes (frame %d) to %d player(s), note %d bytes", len, frame, n, noteLen);
	return n;
}

/* To every match peer, without a note (step 2). */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveSend(const void* data, int len, unsigned id, int frame)
{
	uint32_t peers[SX_MAX_PEERS];
	if (!g_ready || !g_host.peers) return -1;
	return tx_start(data, len, id, frame, peers, NULL, g_host.peers(peers, SX_MAX_PEERS), NULL, 0, 0);
}

/* To the receivers our Phobos names (addresses as the game has them, network byte order), each with its byte of the
   note ("your house"). An address that is not a match peer heard from lately is left out: the return value says how
   many receivers the save really goes to. */
static int send_to(const void* data, int len, unsigned id, int frame, const unsigned* addrs, const unsigned char* tags,
	int n, const void* note, int noteLen, int asked)
{
	uint32_t peers[SX_MAX_PEERS];
	uint8_t tag[SX_MAX_PEERS];
	int k = 0;
	if (!g_ready || !g_host.is_peer || !addrs || !tags || n < 0) return -1;
	for (int i = 0; i < n && k < SX_MAX_PEERS; i++) {
		int dup = 0;
		for (int j = 0; j < k; j++) dup |= peers[j] == addrs[i];
		if (dup || !addrs[i]) continue;
		if (!g_host.is_peer(addrs[i])) {
			LOG("save: a named receiver is not a player the game still calls: left out");
			if (asked && i == 0) return 0;   /* the one who asked is not there */
			continue;
		}
		peers[k] = addrs[i];
		tag[k++] = tags[i];
	}
	return tx_start(data, len, id, frame, peers, tag, k, note, noteLen, asked);
}

__declspec(dllexport) int __cdecl YRQoL_Net_SaveSendTo(const void* data, int len, unsigned id, int frame,
	const unsigned* addrs, const unsigned char* tags, int n, const void* note, int noteLen)
{
	return send_to(data, len, id, frame, addrs, tags, n, note, noteLen, 0);
}

/* The save for a player who asked to get back in (3b-1): addrs[0] is the asker, who must take it; every other receiver
   is left out when it has not answered the offer within SX_JOIN_MS (a player who is truly gone no longer keeps the
   transfer from finishing). Returns as YRQoL_Net_SaveSendTo; 0 also when the asker is not a player the game calls. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveSendAsked(const void* data, int len, unsigned id, int frame,
	const unsigned* addrs, const unsigned char* tags, int n, const void* note, int noteLen)
{
	return send_to(data, len, id, frame, addrs, tags, n, note, noteLen, 1);
}

/* Receiver: the note of the save that comes in (it arrives with the offer, so before the save itself is here: the Drop
   button asks whose save it is). Returns its length, 0 = none.
   tag: this receiver's own byte. from: the address the save came from (network byte order). */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveNote(void* buf, int size, int* tag, unsigned* from)
{
	int n = 0;
	if (!g_ready || !buf || size <= 0) return 0;
	EnterCriticalSection(&g_sx);
	if (g_rx.active && g_rx.status != ST_FAILED && g_rx.noteLen > 0 && g_rx.noteLen <= size) {
		n = g_rx.noteLen;
		memcpy(buf, g_rx.note, (size_t)n);
		if (tag) *tag = g_rx.tag;
		if (from) *from = g_rx.from;
	}
	LeaveCriticalSection(&g_sx);
	return n;
}

/* A game that was started again and waits to rejoin its match: a save may come in during the next `ms` milliseconds
   from this ONE address ("a.b.c.d": the PC of the match that will send it), besides the match peers it does not
   have. Called again and again while it waits; ms 0 or a bad address ends it. Returns 1 when the address was taken. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveExpectFrom(const char* ip, int ms)
{
	unsigned a[4] = { 0 }, v = 0;
	int part = 0, digits = 0, ok = ip && *ip && ms > 0;
	for (const char* c = ip; ok && *c; c++) {
		if (*c >= '0' && *c <= '9') {
			a[part] = a[part] * 10 + (unsigned)(*c - '0');
			if (++digits > 3 || a[part] > 255) ok = 0;
		}
		else if (*c == '.' && digits && part < 3) { part++; digits = 0; }
		else ok = 0;
	}
	if (ok && (part != 3 || !digits)) ok = 0;
	if (ok) v = a[0] | (a[1] << 8) | (a[2] << 16) | (a[3] << 24);   /* as in memory: network byte order */
	EnterCriticalSection(&g_sx);
	if (!ok || !v || v == 0xFFFFFFFFu) {
		g_nexpect = 0;
		memset(&g_askOut, 0, sizeof g_askOut);
		LeaveCriticalSection(&g_sx);
		return 0;
	}
	g_expectSet[0] = v;
	g_nexpect = 1;
	g_nturn = -1;
	g_inMatch = 0;
	g_expectUntil = (GetTickCount() + (DWORD)ms) | 1;
	LeaveCriticalSection(&g_sx);
	return 1;
}

/* ---- The request (3b-1) ---- */

/* A restarted game: whose save may come (g_turn), from who answered "heard" lately. A lower number that has not answered
   yet counts as there for the first moment, so nobody is first just by being quick. Caller holds g_sx. */
static void ask_turns(DWORD now)
{
	int rank = 0;
	DWORD since = g_askOut.firstHeard ? g_askOut.firstHeard : now;
	g_nturn = g_nexpect;
	g_inMatch = 0;
	for (int i = 0; i < g_nexpect; i++) {
		g_turn[i].addr = g_expectSet[i];
		g_turn[i].rank = rank;
		g_turn[i].since = since;
		if (!g_askOut.heard[i].first) rank += !g_askOut.firstHeard || (int)(now - g_askOut.firstHeard) < SX_FIRST_MS;
		else if ((int)(now - g_askOut.heard[i].last) < 3000) {
			rank++;
			if ((int)(g_askOut.heard[i].first - since) > 0) since = g_askOut.heard[i].first;
		}
	}
}

/* A game that was started again asks to get back into its match: ASK (match id, our house, a try number) to each of
   these addresses (its match file: network byte order, the lowest house number first) through the game's own socket, at
   most once a second, and for the next `ms` a save, and the answers, are taken from those addresses only. Called again
   and again while it waits.
   Returns what has been answered so far: bit 0 "dropped", bit 1 "ended", bit 2 "heard, a save is coming" (in the
   last 3 s). -1 = not possible (no address, no way out: online). A new match id or house starts the answers over. */
__declspec(dllexport) int __cdecl YRQoL_Net_RejoinAsk(unsigned matchId, int house, const unsigned* addrs, int n, int ms)
{
	uint32_t to[SX_EXPECT_MAX];
	int nto = 0, answers;
	if (!g_ready || !matchId || house < 0 || house > 255 || !addrs || n <= 0 || ms <= 0 || !g_host.send_any) return -1;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_sx);
	if (g_askOut.matchId != matchId || g_askOut.house != house) {
		memset(&g_askOut, 0, sizeof g_askOut);
		g_askOut.matchId = matchId;
		g_askOut.house = house;
		g_askOut.last = now - SX_ASK_MS;
	}
	int k = 0;
	for (int i = 0; i < n && k < SX_EXPECT_MAX; i++)
		if (addrs[i] && addrs[i] != 0xFFFFFFFFu) g_expectSet[k++] = addrs[i];
	g_nexpect = k;
	ask_turns(now);
	g_expectUntil = (now + (DWORD)ms) | 1;
	if (now - g_askOut.last >= SX_ASK_MS) {
		g_askOut.last = now;
		g_askOut.tries++;
		for (int i = 0; i < k; i++) to[nto++] = g_expectSet[i];
	}
	uint32_t tries = g_askOut.tries;
	answers = g_askOut.answers & 3;
	if (g_askOut.heardAt && now - g_askOut.heardAt < 3000) answers |= 4;   /* "heard" counts while it keeps coming */
	LeaveCriticalSection(&g_sx);
	if (!k) return -1;
	int sent = 0, notYet = 0;
	for (int i = 0; i < nto; i++) {
		uint8_t b[9], f[SX_HDR + 9 + SX_TAIL];
		put32(b, matchId);
		b[4] = (uint8_t)house;
		put32(b + 5, tries);
		int const r = g_host.send_any(to[i], f, build(f, T_ASK, b, 9));
		if (r == 0) sent++;
		else if (r == -2) notYet++;
	}
	if (nto && notYet == nto) {
		/* Nobody reachable yet (the online room is still coming back): this try does not
		   count, the next one goes in half a second; the caller's own time limit still runs. */
		EnterCriticalSection(&g_sx);
		if (g_askOut.matchId == matchId && g_askOut.house == house && g_askOut.tries == tries) {
			if (tries == 1) LOG("rejoin: waiting for the online room before asking");
			g_askOut.tries--;
			g_askOut.last = now - SX_ASK_MS + 500;
		}
		LeaveCriticalSection(&g_sx);
		return answers;
	}
	if (nto && !sent && tries == 1) {
		LOG("rejoin: the ask could not be sent");
		return -1;
	}
	return answers;
}

/* Waiting PC: an ask from a player of our match since the last call (once per ask datagram). 1 = one. */
__declspec(dllexport) int __cdecl YRQoL_Net_RejoinAsked(unsigned* from, unsigned* matchId, int* house)
{
	int r = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	if (g_askIn.fresh) {
		if (from) *from = g_askIn.from;
		if (matchId) *matchId = g_askIn.matchId;
		if (house) *house = g_askIn.house;
		g_askIn.fresh = 0;
		r = 1;
	}
	LeaveCriticalSection(&g_sx);
	return r;
}

/* Waiting PC: answer an ask (1 dropped, 3 heard). To a match peer only (the send callback knows no other address). */
__declspec(dllexport) void __cdecl YRQoL_Net_RejoinAnswer(unsigned to, unsigned matchId, int house, int verdict)
{
	uint8_t a[6];
	if (!g_ready || !to || verdict < V_DROPPED || verdict > V_HEARD) return;
	put_answer(a, matchId, house, verdict);
	send_small(to, T_ANSWER, a, 6);
}

/* Our match, for the answers given by this layer alone: state 1 = it runs (an ask with its id from an address our game
   no longer calls is answered "dropped"), 2 = it has ended ("ended"), 0 = none. */
__declspec(dllexport) void __cdecl YRQoL_Net_MatchState(unsigned matchId, int state)
{
	if (!g_ready) return;
	EnterCriticalSection(&g_sx);
	g_matchId = matchId;
	g_matchState = matchId && state >= 0 && state <= 2 ? state : 0;
	if (g_matchState != 1) memset(&g_askIn, 0, sizeof g_askIn);
	LeaveCriticalSection(&g_sx);
}

/* Where the save is.
   0 nothing.
   Sending:   1 on its way (a = players that have it, b = players); 2 every player has it (call SaveGo);
              3 failed or given up; 4 every player was told to load and said so.
   Receiving: 5 coming in (a = chunks here, b = chunks); 6 here and checked, waiting for the word to load;
              7 told to load (SaveTake). */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveStatus(int* a, int* b)
{
	int r = 0, x = 0, y = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	rx_expire();
	if (g_tx.active) {
		int ok = 0, acked = 0, live = tx_live();
		for (int i = 0; i < g_tx.npeers; i++) {
			if (g_tx.peer[i].left) continue;
			ok += g_tx.peer[i].status == ST_OK;
			acked += g_tx.peer[i].goAcked;
		}
		x = ok;
		y = live;
		r = g_tx.failed || !live ? 3 : ok < live ? 1 : g_tx.go && acked == live ? 4 : 2;
	}
	else if (g_rx.active && !g_rx.taken && g_rx.status != ST_FAILED) {
		x = (int)g_rx.have;
		y = (int)g_rx.chunks;
		r = g_rx.status == ST_RECEIVING ? 5 : g_rx.go ? 7 : 6;
	}
	else if (g_tx.result) r = g_tx.result;
	LeaveCriticalSection(&g_sx);
	if (a) *a = x;
	if (b) *b = y;
	return r;
}

/* Sender: every player has the save; tell them to load it (repeated until each has answered). 1 = started. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveGo(void)
{
	int ok = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	if (g_tx.active && !g_tx.failed && !g_tx.go) {
		ok = tx_live() > 0;
		for (int i = 0; i < g_tx.npeers; i++) ok &= g_tx.peer[i].left || g_tx.peer[i].status == ST_OK;
		if (ok) {
			g_tx.go = 1;
			g_tx.goAt = GetTickCount();
		}
	}
	LeaveCriticalSection(&g_sx);
	return ok;
}

/* The Ready step (3b-1). Our Phobos calls this once per pass while its match is held after the load with this id,
   and for a while after it left the hold. addrs: the addresses of its connections (network byte order, as the game
   has them). Returns a mask: bit i set = addrs[i]'s newest flag for this very load is "ready". seq > 0: this PC's
   own player has pressed the button seq times (state = what they chose last): each address that has not
   acknowledged that number yet is told again (every SX_READY_MS); *acked gets the mask of those that have.
   *ignored: bit i set = addrs[i] sent a "not ready" past the limit (step 3b-2). Sent only to match peers (the send
   callback knows no other address). */
__declspec(dllexport) unsigned __cdecl YRQoL_Net_ReadyState(unsigned id, int state, unsigned seq, const unsigned* addrs,
	int n, unsigned* acked, unsigned* ignored)
{
	unsigned mask = 0, done = 0, limited = 0;
	uint32_t to[SX_MAX_PEERS];
	int nto = 0;
	int const mine = seq > 0;
	if (acked) *acked = 0;
	if (ignored) *ignored = 0;
	if (!g_ready || !id || !addrs || n <= 0) return 0;
	if (n > SX_MAX_PEERS) n = SX_MAX_PEERS;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_sx);
	g_rdyCur = id;
	g_rdyAt = now;
	for (int i = 0; i < SX_MAX_PEERS; i++) g_rdyOf[i] = i < n ? addrs[i] : 0;
	for (int i = 0; i < n; i++) {
		if (!addrs[i]) continue;
		for (int k = 0; k < SX_READY_IN; k++)
			if (g_rdyIn[k].addr == addrs[i] && g_rdyIn[k].id == id) {
				if (g_rdyIn[k].state) mask |= 1u << i;
				if (g_rdyIn[k].ignored) limited |= 1u << i;
			}
		if (!mine) continue;
		int slot = -1;
		for (int k = 0; k < SX_MAX_PEERS; k++) {
			if (g_rdyOut[k].addr == addrs[i] && g_rdyOut[k].id == id) { slot = k; break; }
			if (slot < 0 && (!g_rdyOut[k].addr || g_rdyOut[k].id != id)) slot = k;   /* empty, or of an older load */
		}
		if (slot < 0) continue;
		if (g_rdyOut[slot].addr != addrs[i] || g_rdyOut[slot].id != id || g_rdyOut[slot].seq != seq) {
			g_rdyOut[slot].addr = addrs[i];
			g_rdyOut[slot].id = id;
			g_rdyOut[slot].seq = seq;
			g_rdyOut[slot].state = state ? 1 : 0;
			g_rdyOut[slot].acked = 0;
			g_rdyOut[slot].last = now - SX_READY_MS;
		}
		if (g_rdyOut[slot].acked) done |= 1u << i;
		else if (now - g_rdyOut[slot].last >= SX_READY_MS) {
			g_rdyOut[slot].last = now;
			to[nto++] = addrs[i];
		}
	}
	LeaveCriticalSection(&g_sx);
	for (int i = 0; i < nto; i++) {
		uint8_t b[9];
		put32(b, id);
		b[4] = (uint8_t)(state ? 1 : 0);
		put32(b + 5, seq);
		send_small(to[i], T_READY, b, 9);
	}
	if (acked) *acked = done;
	if (ignored) *ignored = limited;
	return mask;
}

/* Receiver: our game says a save may come in during the next `ms` milliseconds (it calls this again and again while
   its match waits for a player in the reconnect dialog). 0 = none is wanted. */
__declspec(dllexport) void __cdecl YRQoL_Net_SaveExpect(int ms)
{
	g_expectUntil = ms > 0 ? ((GetTickCount() + (DWORD)ms) | 1) : 0;
}

/* Receiver: who may send us a save now ("whose save" above): the players our match has a connection for, each with its
   place among the savers who are there (-1 = not a saver: nobody asked, or it asks itself). askMs: how long the ask has
   been heard here. Called with SaveExpect, on every pass. */
__declspec(dllexport) void __cdecl YRQoL_Net_SaveTurns(const unsigned* addrs, const int* ranks, int n, int askMs)
{
	if (!g_ready || !addrs || !ranks || n < 0) return;
	if (n > SX_MAX_PEERS) n = SX_MAX_PEERS;
	EnterCriticalSection(&g_sx);
	for (int i = 0; i < n; i++) {
		g_turn[i].addr = addrs[i];
		g_turn[i].rank = ranks[i];
		g_turn[i].since = GetTickCount() - (DWORD)askMs;
	}
	g_nturn = n;
	g_inMatch = 1;
	g_nexpect = 0;   /* a restarted game is back in its match: the addresses it asked are players like any other now */
	LeaveCriticalSection(&g_sx);
}

/* Receiver: 1 = the save that comes in is not from the saver whose turn it is; 2 = it is, but the last save did not
   arrive, less than SX_GAP_MS ago (saves one after another must not keep Drop closed). */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveEarly(void)
{
	int r = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	if (g_rx.active) r = rx_early() ? 1 : g_endAt && (int)(GetTickCount() - g_endAt) < SX_GAP_MS ? 2 : 0;
	LeaveCriticalSection(&g_sx);
	return r;
}

/* Receiver: our game does not take the save that is coming in (it has dropped a player of that match).
   Only while chunks are missing: its sender then waits for us and can't say GO. A
   save we have acknowledged stays, the GO for it may be on its way. 1 = forgotten. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveForget(void)
{
	int r = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	if (g_rx.active && g_rx.status == ST_RECEIVING) {
		rx_free();
		r = 1;
	}
	LeaveCriticalSection(&g_sx);
	return r;
}

/* Receiver: our game would refuse the save that is coming in, because the request it belongs to has not been heard here.
  On = 1 holds it back: the sender is not told that we have it, so nobody is
   told to load, and the request, which the restarted game repeats every second, can still arrive (on = 0). After
   SX_HOLD_ASK_MS the sender is told we can't take it, before anyone loads. on = 2: our game will not load it, whatever
   comes: it runs its course, in nobody's way. 1 = held from now on, 2 = given up. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveHold(int on)
{
	int r = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	if (g_rx.active && !g_rx.go && !g_rx.taken && g_rx.status != ST_FAILED) {
		g_rx.unseen = 0;
		g_rx.refused = on == 2;
		on = on == 1;
		if (on && !g_rx.hold) r = 1;
		g_rx.hold = on;
		if (!on) g_rx.heldAt = 0;
		else if (g_rx.status == ST_OK) {
			if (!g_rx.heldAt) g_rx.heldAt = GetTickCount() | 1;
			else if ((int)(GetTickCount() - g_rx.heldAt) > SX_HOLD_ASK_MS) {   /* signed: heldAt may be 1 ms ahead */
				g_rx.status = ST_FAILED;
				LOG("save: held back for %d s, its request was never heard here: the sender is told we can't take it", SX_HOLD_ASK_MS / 1000);
				r = 2;
			}
		}
	}
	LeaveCriticalSection(&g_sx);
	return r;
}

/* Sender: give up (the players are told to forget it). Receiver: forget what came in. */
__declspec(dllexport) void __cdecl YRQoL_Net_SaveReset(void)
{
	if (!g_ready) return;
	EnterCriticalSection(&g_sx);
	if (g_tx.active) g_tx.cancel = 1;
	g_tx.result = 0;
	memset(&g_late, 0, sizeof g_late);
	g_expectUntil = 0;
	g_nexpect = 0;
	g_nturn = -1;
	memset(&g_askOut, 0, sizeof g_askOut);
	memset(&g_askIn, 0, sizeof g_askIn);
	rx_free();
	memset(&g_tk, 0, sizeof g_tk);
	memset(g_rdyIn, 0, sizeof g_rdyIn); g_rdyCur = 0;
	memset(g_rdyOut, 0, sizeof g_rdyOut);
	LeaveCriticalSection(&g_sx);
}

/* Receiver: 1 once a save came in whole, its hash fits and its sender said to load it. Gives the resume marker, the
   frame it is of and the file's name in the game folder (always the same one). Once per transfer. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveTake(unsigned* id, int* frame, char* file, int size)
{
	int r = 0;
	if (!g_ready) return 0;
	EnterCriticalSection(&g_sx);
	if (g_rx.active && g_rx.status == ST_OK && g_rx.go && !g_rx.taken) {
		if (id) *id = g_rx.id;
		if (frame) *frame = g_rx.frame;
		if (file && size > 0) {
			strncpy(file, SX_FILE_IN, (size_t)size - 1);
			file[size - 1] = 0;
		}
		g_rx.taken = 1;   /* the id and the sender stay: a late GO is still answered, the same offer not taken twice */
		g_tk.len = g_rx.noteLen;   /* its note, for the load: another offer may replace g_rx from now on */
		g_tk.tag = g_rx.tag;
		g_tk.from = g_rx.from;
		g_tk.id = g_rx.id;
		if (g_tk.len > 0) memcpy(g_tk.note, g_rx.note, (size_t)g_tk.len);
		r = 1;
	}
	LeaveCriticalSection(&g_sx);
	return r;
}

/* Receiver: the note of the save SaveTake gave last, whatever has come in since (SaveNote is the save coming in now).
   Returns its length, 0 = none or it does not fit. tag, from: as SaveNote's. */
__declspec(dllexport) int __cdecl YRQoL_Net_SaveTakenNote(void* buf, int size, int* tag, unsigned* from)
{
	int n = 0;
	if (!g_ready || !buf || size <= 0) return 0;
	EnterCriticalSection(&g_sx);
	if (g_tk.len > 0 && g_tk.len <= size) {
		n = g_tk.len;
		memcpy(buf, g_tk.note, (size_t)n);
		if (tag) *tag = g_tk.tag;
		if (from) *from = g_tk.from;
	}
	LeaveCriticalSection(&g_sx);
	return n;
}

/* Chat in the waiting boxes (step 3b-2 part 7). Say: a line this PC's player typed (printable ASCII, cut to
   SX_CHAT_MAX), sent to every match peer the game calls now. Returns how many it goes to (0 = nobody to tell), -1 = not
   taken. Pump: called once per pass while a box is up; says each line again to a peer that has not acknowledged it,
   every SX_CHAT_MS, for SX_CHAT_GIVE_UP_MS. Take: the next line heard (1) with its sender's address, or 0. */
__declspec(dllexport) void __cdecl YRQoL_Net_ChatPump(void)
{
	typedef struct { uint32_t to; int len; uint8_t b[4 + SX_CHAT_MAX]; } out_t;
	/* Room for every line to every peer: with only 16 places, the first lines took them all on each pass while later
	   lines were stamped as sent without being sent, and could reach the give-up unsent (code review). */
	out_t out[SX_CHAT_OUT * SX_MAX_PEERS];
	int nout = 0;
	if (!g_ready) return;
	DWORD now = GetTickCount();
	EnterCriticalSection(&g_sx);
	for (int i = 0; i < SX_CHAT_OUT; i++) {
		if (!g_chatOut[i].len) continue;
		if (now - g_chatOut[i].at >= SX_CHAT_GIVE_UP_MS || g_chatOut[i].acked == (1u << g_chatOut[i].nto) - 1) {
			g_chatOut[i].len = 0;
			continue;
		}
		if (now - g_chatOut[i].last < SX_CHAT_MS) continue;
		g_chatOut[i].last = now;
		for (int k = 0; k < g_chatOut[i].nto && nout < SX_CHAT_OUT * SX_MAX_PEERS; k++) {
			if (g_chatOut[i].acked & (1u << k)) continue;
			out[nout].to = g_chatOut[i].to[k];
			put32(out[nout].b, g_chatOut[i].seq);
			memcpy(out[nout].b + 4, g_chatOut[i].text, g_chatOut[i].len);
			out[nout].len = 4 + g_chatOut[i].len;
			nout++;
		}
	}
	LeaveCriticalSection(&g_sx);
	for (int i = 0; i < nout; i++) send_small(out[i].to, T_CHAT, out[i].b, out[i].len);
}

__declspec(dllexport) int __cdecl YRQoL_Net_ChatSay(const char* text)
{
	if (!g_ready || !text || !g_host.peers) return -1;
	int len = 0;
	char clean[SX_CHAT_MAX];
	for (const char* c = text; *c && len < SX_CHAT_MAX; c++)
		if ((uint8_t)*c >= 0x20 && (uint8_t)*c <= 0x7E) clean[len++] = *c;
	if (!len) return -1;
	EnterCriticalSection(&g_sx);
	int slot = 0;
	for (int i = 0; i < SX_CHAT_OUT; i++) {
		if (!g_chatOut[i].len) { slot = i; break; }
		if ((int)(g_chatOut[i].at - g_chatOut[slot].at) < 0) slot = i;   /* all busy: the oldest goes */
	}
	memset(&g_chatOut[slot], 0, sizeof g_chatOut[slot]);
	if (!g_chatSeq) {   /* a game started again must not reuse the numbers its peers already saw (review) */
		LARGE_INTEGER q;
		QueryPerformanceCounter(&q);
		g_chatSeq = (GetTickCount() ^ (uint32_t)q.LowPart ^ ((uint32_t)q.HighPart << 16)) & 0x7FFFFFFF;
	}
	if (!++g_chatSeq) ++g_chatSeq;
	g_chatOut[slot].seq = g_chatSeq;
	g_chatOut[slot].len = len;
	memcpy(g_chatOut[slot].text, clean, len);
	g_chatOut[slot].nto = g_host.peers(g_chatOut[slot].to, SX_MAX_PEERS);
	g_chatOut[slot].at = GetTickCount();
	g_chatOut[slot].last = g_chatOut[slot].at - SX_CHAT_MS;
	int n = g_chatOut[slot].nto;
	if (!n) g_chatOut[slot].len = 0;
	LeaveCriticalSection(&g_sx);
	LOG("chat: we say a line (%d characters) to %d player(s)", len, n);
	YRQoL_Net_ChatPump();
	return n;
}

/* A new match: lines of the old one, heard or still being said, are forgotten (review: they reached a later box). The
   number this PC counts from stays, so a peer that still remembers our old numbers is not confused. */
__declspec(dllexport) void __cdecl YRQoL_Net_ChatReset(void)
{
	if (!g_ready) return;
	EnterCriticalSection(&g_sx);
	memset(g_chatOut, 0, sizeof g_chatOut);
	memset(g_chatIn, 0, sizeof g_chatIn);
	g_chatInN = 0;
	memset(g_chatFrom, 0, sizeof g_chatFrom);
	LeaveCriticalSection(&g_sx);
}

__declspec(dllexport) int __cdecl YRQoL_Net_ChatTake(unsigned* from, char* text, int size)
{
	int r = 0;
	if (!g_ready || !text || size <= 0) return 0;
	EnterCriticalSection(&g_sx);
	if (g_chatInN > 0) {
		if (from) *from = g_chatIn[0].from;
		strncpy(text, g_chatIn[0].text, (size_t)size - 1);
		text[size - 1] = 0;
		memmove(&g_chatIn[0], &g_chatIn[1], sizeof g_chatIn[0] * (SX_CHAT_IN - 1));
		g_chatInN--;
		r = 1;
	}
	LeaveCriticalSection(&g_sx);
	return r;
}
