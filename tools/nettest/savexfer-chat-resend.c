/* Waiting-box chat resends: with several peers that never acknowledge
 * and several lines queued, every line must still go to every peer on each resend, none stamped as sent unsent.
 * The real savexfer.c with a faked clock; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "savexfer.c"

#define NPEERS 4   /* 4 x 5 = 20 sends a pass: more than the 16 places the pump had */
#define NLINES 5
static const uint32_t PEER[NPEERS] = { 0x020200C0, 0x030200C0, 0x040200C0, 0x050200C0 };
static uint32_t seqs[NLINES];
static int nseqs;
static int sent[NLINES][NPEERS];   /* chat datagrams per line and peer since the last reset */
static int failed;

static int pidx(uint32_t a) { for (int i = 0; i < NPEERS; i++) if (PEER[i] == a) return i; return -1; }
static int t_peers(uint32_t* out, int max) { int n = 0; for (int i = 0; i < NPEERS && n < max; i++) out[n++] = PEER[i]; return n; }
static int t_is_peer(uint32_t a) { return pidx(a) >= 0; }
static int t_send(uint32_t a, const void* d, int n)
{
	const uint8_t* p = (const uint8_t*)d;
	if (n < SX_HDR + 4 || p[4] != T_CHAT) return 0;
	uint32_t const seq = get32(p + SX_HDR);
	int const k = pidx(a);
	for (int i = 0; i < nseqs; i++)
		if (seqs[i] == seq && k >= 0) sent[i][k]++;
	return 0;
}

static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static int every(int min)
{
	for (int i = 0; i < NLINES; i++)
		for (int k = 0; k < NPEERS; k++)
			if (sent[i][k] < min) return 0;
	return 1;
}

int main(void)
{
	sx_host const host = { t_send, t_peers, t_is_peer, NULL, NULL, NULL, NULL, NULL };
	sx_init(&host);
	YRQoL_Net_ChatReset();

	/* Five lines said in one pass (its sequence number is the newest). */
	for (int i = 0; i < NLINES; i++) {
		char line[16];
		sprintf(line, "line %d", i);
		check("a line is taken for 4 peers", YRQoL_Net_ChatSay(line) == NPEERS);
		seqs[nseqs++] = g_chatSeq;
	}

	/* Nobody acknowledges: each resend pass must reach every line and every peer. */
	memset(sent, 0, sizeof sent);
	tick += SX_CHAT_MS;
	YRQoL_Net_ChatPump();
	check("one resend pass sends all 5 lines to all 4 peers (20 datagrams)", every(1));

	memset(sent, 0, sizeof sent);
	for (int t = 0; t < 10; t++) { tick += SX_CHAT_MS; YRQoL_Net_ChatPump(); }
	check("ten passes later every line has been sent again to every peer each pass", every(10));

	/* After the give-up, nothing is sent any more. */
	tick += SX_CHAT_GIVE_UP_MS;
	YRQoL_Net_ChatPump();
	memset(sent, 0, sizeof sent);
	tick += SX_CHAT_MS;
	YRQoL_Net_ChatPump();
	int none = 1;
	for (int i = 0; i < NLINES; i++) for (int k = 0; k < NPEERS; k++) none &= !sent[i][k];
	check("after the give-up nothing is sent", none);

	printf("%s savexfer-chat-resend\n", failed ? "FAIL" : "PASS");
	return failed;
}
