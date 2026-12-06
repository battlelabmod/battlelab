/* Check of cnc-ddraw's cursor clip around a game menu in the resizable window (board
 * bug-ddraw-window-cursor-unclipped-after-menu). Runs the real mouse.c (MOUSE_C) with the Windows calls that touch the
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
#undef GetClipCursor
#undef FindWindowExA
#undef IsWindowVisible
#undef GetParent
#undef GetTickCount
#define GetClipCursor t_GetClipCursor
#define FindWindowExA t_FindWindowExA
#define IsWindowVisible t_IsWindowVisible
#define GetParent t_GetParent
#define GetTickCount t_GetTickCount
#include MOUSE_C

static BOOL WINAPI s_ClipCursor(const RECT* r) { clipped = r != NULL; if (r) clip = *r; return TRUE; }
static HWND WINAPI s_GetForegroundWindow(void) { return (HWND)1; }
static SHORT WINAPI s_GetAsyncKeyState(int k) { return (SHORT)(dragging ? 0x8000 : 0); }
static int WINAPI s_MapWindowPoints(HWND a, HWND b, LPPOINT p, UINT n) { return 0; }

CLIPCURSORPROC real_ClipCursor = s_ClipCursor;
GETFOREGROUNDWINDOWPROC real_GetForegroundWindow = s_GetForegroundWindow;
GETASYNCKEYSTATEPROC real_GetAsyncKeyState = s_GetAsyncKeyState;
MAPWINDOWPOINTSPROC real_MapWindowPoints = s_MapWindowPoints;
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
    g_config.fullscreen = TRUE;
    menu_up = TRUE;
    check("fullscreen, menu open", FALSE);
    menu_up = FALSE;
    check("fullscreen, menu closed", TRUE);
    return fails != 0;
}
