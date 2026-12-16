/* Check of cnc-ddraw's cursor clip around a game menu in the resizable window.
 * Runs the real mouse.c (MOUSE_C) with the Windows calls that touch the
 * cursor faked: background tests never clip it, and tests may not use the real mouse. scripts/test-ddraw-mouse.ps1. */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <windows.h>
#include <windowsx.h>
#include "winapi_hooks.h"
#include "dd.h"
#include "hook.h"
#include "utils.h"
#include "config.h"

static BOOL menu_up, clipped, dragging;
static RECT clip;
static POINT cursor = { 50, 50 };   /* where the fake cursor is, in screen coordinates (MapWindowPoints is a no-op here) */
static DWORD tick = 1000;

static BOOL WINAPI t_GetClipCursor(LPRECT r)
{
    if (clipped) *r = clip;
    else SetRect(r, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN));
    return TRUE;
}
static HWND WINAPI t_FindWindowExA(HWND p, HWND after, LPCSTR c, LPCSTR t) { return menu_up && !after ? (HWND)2 : NULL; }
static BOOL WINAPI t_IsWindowVisible(HWND h) { return menu_up; }
static HWND WINAPI t_GetParent(HWND h) { return (HWND)1; }
static DWORD WINAPI t_GetTickCount(void) { return tick; }
/* mouse_menu_gone_check runs on the game window's GUI thread only: the fake window (HWND)1 is this thread's. */
static DWORD WINAPI t_GetWindowThreadProcessId(HWND h, LPDWORD pid) { if (pid) *pid = GetCurrentProcessId(); return h == (HWND)1 ? GetCurrentThreadId() : 0; }
#undef GetClipCursor
#undef FindWindowExA
#undef IsWindowVisible
#undef GetParent
#undef GetTickCount
#undef GetWindowThreadProcessId
#define GetClipCursor t_GetClipCursor
#define FindWindowExA t_FindWindowExA
#define IsWindowVisible t_IsWindowVisible
#define GetParent t_GetParent
#define GetTickCount t_GetTickCount
#define GetWindowThreadProcessId t_GetWindowThreadProcessId
#include MOUSE_C

static BOOL WINAPI s_ClipCursor(const RECT* r) { clipped = r != NULL; if (r) clip = *r; return TRUE; }
static HWND WINAPI s_GetForegroundWindow(void) { return (HWND)1; }
static SHORT WINAPI s_GetAsyncKeyState(int k) { return (SHORT)(dragging ? 0x8000 : 0); }
static int WINAPI s_MapWindowPoints(HWND a, HWND b, LPPOINT p, UINT n) { return 0; }
static BOOL WINAPI s_GetCursorPos(LPPOINT p) { *p = cursor; return TRUE; }
static BOOL WINAPI s_SetCursorPos(int x, int y) { cursor.x = x; cursor.y = y; return TRUE; }

CLIPCURSORPROC real_ClipCursor = s_ClipCursor;
GETFOREGROUNDWINDOWPROC real_GetForegroundWindow = s_GetForegroundWindow;
GETASYNCKEYSTATEPROC real_GetAsyncKeyState = s_GetAsyncKeyState;
MAPWINDOWPOINTSPROC real_MapWindowPoints = s_MapWindowPoints;
GETCURSORPOSPROC real_GetCursorPos = s_GetCursorPos;
SETCURSORPOSPROC real_SetCursorPos = s_SetCursorPos;
CNCDDRAW g_ddraw;
CNCDDRAWCONFIG g_config;
BOOL g_hook_active = TRUE;
BOOL util_is_minimized(HWND h) { return FALSE; }

static int fails;
static void check(const char* what, BOOL want)
{
    tick += 200;   /* past mouse_in_menu's 100 ms memory */
    mouse_keep_locked(MAKELPARAM(50, 50));
    printf("%s %s: cursor %s\n", clipped == want ? "PASS" : "FAIL", what, clipped ? "held in the window" : "free");
    if (clipped != want) fails++;
}

int main(void)
{
    g_ddraw.hwnd = (HWND)1;
    SetRect(&g_ddraw.mouse.rc, 0, 0, 800, 600);
    g_config.keep_mouse_locked = g_config.free_mouse_in_menus = TRUE;
    g_config.windowed = TRUE;
    g_config.fullscreen = FALSE;   /* the Alt+Enter window */
    g_mouse_locked = TRUE;
    s_ClipCursor(&g_ddraw.mouse.rc);
    check("window, battlefield", TRUE);
    menu_up = TRUE;
    check("window, menu open", FALSE);
    menu_up = FALSE;
    dragging = TRUE;
    check("window, menu closed, button still held", FALSE);
    dragging = FALSE;
    check("window, menu closed", TRUE);
    printf("%s window, menu closed: a cursor inside the game stays where it is (%ld,%ld)\n", cursor.x == 50 && cursor.y == 50 ? "PASS" : "FAIL", cursor.x, cursor.y);
    if (cursor.x != 50 || cursor.y != 50) fails++;
    /* The menu closes with the cursor on another monitor (no move over the game ever comes): it is put at
     * the game's centre, then clipped. */
    menu_up = TRUE;
    check("window, menu open again", FALSE);
    menu_up = FALSE;
    cursor.x = 2000; cursor.y = 300;
    check("window, menu closed with the cursor outside the game", TRUE);
    printf("%s window, menu closed with the cursor outside: put at the centre (%ld,%ld)\n", cursor.x == 400 && cursor.y == 300 ? "PASS" : "FAIL", cursor.x, cursor.y);
    if (cursor.x != 400 || cursor.y != 300) fails++;
    g_config.fullscreen = TRUE;
    menu_up = TRUE;
    check("fullscreen, menu open", FALSE);
    menu_up = FALSE;
    check("fullscreen, menu closed", TRUE);
    return fails != 0;
}
