/* The "host left" box must not open before the game has read the host's sign-off: it held the game in the dead room,
 * so our own sign-off reached the host only once the player closed the box. The real yrqolnet.c with
 * a faked clock; no sockets, no game. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define _CRT_NON_CONFORMING_SWPRINTFS
#include <winsock2.h>
#include <windows.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#include "yrqolnet.c"

static int failed;
static void check(const char* what, int ok) { printf("%s  host-left-notice: %s\n", ok ? "ok  " : "FAIL", what); failed |= !ok; }

static int take(void)   /* the kind of the notice our Phobos would show now, 0 = none */
{
	int kind = 0;
	wchar_t text[240];
	return YRQoL_Net_TakeNotice(&kind, text, 240) ? kind : 0;
}

static void game_sends(int cmd)
{
	char p[475] = { 0 };
	*(unsigned short*)(p + 4) = 0x1236;
	*(unsigned*)(p + 20) = (unsigned)cmd;
	kick_follow_send(0xFFFFFFFF, p, sizeof p);
}

int main(void)
{
	InitializeCriticalSection(&g_lock);
	zt_notice(ZT_NOTICE_HOST_LEFT, "Lost contact with the host.");
	check("not shown in the moment the host is gone", take() == 0);
	tick += 100;
	game_sends(4);
	check("another packet of the game doesn't let it through", take() == 0);
	tick += 200;
	game_sends(10);
	check("shown once the game has signed off", take() == ZT_NOTICE_HOST_LEFT);
	check("shown once only", take() == 0);

	tick += 5000;
	zt_notice(ZT_NOTICE_HOST_LEFT, "The host closed the game.");
	check("an earlier sign-off doesn't count for the next room", take() == 0);
	tick += HOST_LEFT_WAIT_MS - 1;
	check("still waiting just before the limit", take() == 0);
	tick += 1;
	check("shown at the limit if the game never signs off", take() == ZT_NOTICE_HOST_LEFT);

	zt_notice(ZT_NOTICE_KICKED, "The host removed you from the game.");
	check("a removal is shown at once, as before", take() == ZT_NOTICE_KICKED);
	return failed;
}
