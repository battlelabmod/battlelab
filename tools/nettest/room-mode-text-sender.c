/* The host's game-mode text (cmd 23 "BLM1,...") is taken only from our room's host: another member could otherwise make
 * a joiner map the host's mode number to another pack. The room's options, whole or in pieces, and every other text but a
 * joiner's own K / A answers likewise. The real yrqolnet.c;
 * no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define _CRT_NON_CONFORMING_SWPRINTFS
#include <winsock2.h>
#include <windows.h>
#include "yrqolnet.c"

int zt_log_ok(int who) { (void)who; return 0; }   /* zt.c's log cap; not linked here */

static int failed;
static void check(const char* what, int ok) { printf("%s  room-mode-text-sender: %s\n", ok ? "ok  " : "FAIL", what); failed |= !ok; }

static void packet(char p[475], int cmd, const char* text)
{
	memset(p, 0, 475);
	*(unsigned short*)(p + 4) = 0x1236;
	*(unsigned*)(p + 20) = (unsigned)cmd;
	memcpy(p + 24, "Player", 6);
	if (text) memcpy(p + 67, text, strlen(text));
}

int main(void)
{
	InitializeCriticalSection(&g_lock);
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);   /* inet_ntoa in the filter's log line */
	setvbuf(stdout, NULL, _IONBF, 0);
	uint32_t const host = 0x0A000001, other = 0x0A000002;
	char p[475];

	packet(p, 23, "BLM1,12,00ff,4142");
	check("not in a room: nobody's game-mode text is taken", room_mode_text_spoof(host, p, 475));

	packet(p, 23, "0,1,2,3");
	check("hosting, or not in a room: nobody's options text is taken", room_mode_text_spoof(other, p, 475));
	packet(p, 23, "A1");
	check("hosting: a joiner's answer is taken", !room_mode_text_spoof(other, p, 475));
	packet(p, 23, "BLM1,12,00ff,4142");

	/* we asked the host to join and it let us in (cmd 7) */
	char j[475];
	packet(j, 6, NULL);
	kick_follow_send(host, j, 475);
	packet(j, 7, NULL);
	kick_follow_recv(host, htons(1234), j, 475);
	check("in the room: the host's game-mode text is taken", !room_mode_text_spoof(host, p, 475));
	check("in the room: another member's game-mode text is dropped", room_mode_text_spoof(other, p, 475));

	static const char* const hostOnly[] = {
		"0,1,2,3", "BLO1,1,0,2,0,1,2,3", "BLO1,1,1,2,4,5", " 0,1,2,3", "-1,1,2,3", "Q0,1,2,3", "k1", "",
		"O7name", "W1", "Z1", "C1", "L1", "G1", "P1", "R1,2,3,4" };
	for (int i = 0; i < (int)(sizeof hostOnly / sizeof *hostOnly); i++) {
		char what[120];
		packet(p, 23, hostOnly[i]);
		snprintf(what, sizeof what, "text \"%s\": the host's is taken, another member's dropped", hostOnly[i]);
		check(what, !room_mode_text_spoof(host, p, 475) && room_mode_text_spoof(other, p, 475));
	}
	static const char* const anyone[] = { "K0", "K1", "K2", "A0", "A1" };
	for (int i = 0; i < (int)(sizeof anyone / sizeof *anyone); i++) {
		char what[120];
		packet(p, 23, anyone[i]);
		snprintf(what, sizeof what, "another member's %s answer is taken", anyone[i]);
		check(what, !room_mode_text_spoof(other, p, 475));
	}
	packet(p, 12, "BLM1,12,00ff,4142");
	check("a chat line starting BLM1, is not a room text", !room_mode_text_spoof(other, p, 475));
	packet(p, 23, "BLM1,12,00ff,4142");
	check("a short datagram is not a room packet", !room_mode_text_spoof(other, p, 100));

	packet(p, 23, "BLF1,00ff,5000,A.yrm");
	check("the map's text (BLF1): the host's is taken, another member's dropped",
		!room_mode_text_spoof(host, p, 475) && room_mode_text_spoof(other, p, 475));
	packet(p, 23, "BLM1,12,00ff,4142");

	/* bug-mapxfer-offer-spoof-lan: the host's port is the one it let us in from */
	char q[475];
	packet(q, 2, NULL);
	kick_follow_recv(host, htons(4321), q, 475);
	check("a packet with the host's address from another port doesn't change the host's port", g_kickHostPort == htons(1234));
	packet(q, 7, NULL);
	kick_follow_recv(host, htons(4321), q, 475);
	check("... nor does a second \"you're in\"", g_kickHostPort == htons(1234));

	/* the host closed its room */
	packet(j, 10, NULL);
	kick_follow_recv(host, htons(1234), j, 475);
	check("after the host left, its address no longer counts", room_mode_text_spoof(host, p, 475));
	return failed;
}
