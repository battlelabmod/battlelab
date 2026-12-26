#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <windowsx.h>
#include "debug.h"
#include "winapi_hooks.h"
#include "dd.h"
#include "hook.h"
#include "utils.h"
#include "config.h"
#include "mouse.h"
#include "wndproc.h"


BOOL g_mouse_locked;
BOOL g_mouse_user_unlocked; /* YR QoL: unlocked by the unlock hotkey; keep_mouse_locked leaves it alone until a click */
static BOOL mouse_free_for_menu; /* YR QoL: the cursor clip was left off for a menu and must come back after it */

void mouse_lock()
{
    if (g_vin.active)   /* background test mode: never touch the real cursor */
        return;

    if (g_config.devmode || g_ddraw.bnet_active || !g_ddraw.hwnd)
        return;

    if (g_hook_active && !g_mouse_locked && !util_is_minimized(g_ddraw.hwnd))
    {
        int game_count = InterlockedExchangeAdd((LONG*)&g_ddraw.show_cursor_count, 0);
        int cur_count = real_ShowCursor(TRUE) - 1;
        real_ShowCursor(FALSE);

        if (cur_count > game_count)
        {
            while (real_ShowCursor(FALSE) > game_count);
        }
        else if (cur_count < game_count)
        {
            while (real_ShowCursor(TRUE) < game_count);
        }

        real_SetCursor((HCURSOR)InterlockedExchangeAdd((LONG*)&g_ddraw.old_cursor, 0));

        RECT rc = { 0 };
        real_GetClientRect(g_ddraw.hwnd, &rc);
        real_MapWindowPoints(g_ddraw.hwnd, HWND_DESKTOP, (LPPOINT)&rc, 2);
        OffsetRect(&rc, g_ddraw.render.viewport.x, g_ddraw.render.viewport.y);

        int cur_x = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.x, 0);
        int cur_y = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.y, 0);

        real_SetCursorPos(
            g_config.adjmouse ? (int)(rc.left + (cur_x * g_ddraw.mouse.scale_x)) : rc.left + cur_x,
            g_config.adjmouse ? (int)(rc.top + (cur_y * g_ddraw.mouse.scale_y)) : rc.top + cur_y);

        CopyRect(&rc, &g_ddraw.mouse.rc);
        real_MapWindowPoints(g_ddraw.hwnd, HWND_DESKTOP, (LPPOINT)&rc, 2);

        /* YR QoL: locked (cursor hidden, input to the game) but not clipped while a menu is up */
        mouse_free_for_menu = mouse_in_menu();

        if (!mouse_free_for_menu)
            real_ClipCursor(&rc);

        g_mouse_locked = TRUE;
        g_mouse_user_unlocked = FALSE;
    }
}

/* YR QoL (keep_mouse_locked): in borderless fullscreen with the game in front, keep the cursor on the game screen in
 * menus too. Windows can drop a cursor clip when windows change (YR's menus are real dialogs, created and destroyed
 * as you go), while g_mouse_locked still says locked; and a released lock otherwise only comes back on a click the
 * game window itself receives. Called on every mouse move over the game window (dialogs pass theirs through). */
/* YR QoL (free_mouse_in_menus): a game menu is up. YR's menus are real dialogs (#32770) inside the game window;
 * the battlefield has none. GUI thread only. */
BOOL mouse_in_menu()
{
    /* This runs on every mouse move and hit test. The dialog found last time is
     * checked first (one call while a menu stays up), and with no menu up the search runs at most every 100 ms.
     * A menu that opens inside that gap is let go on the next move after it (mouse_keep_locked releases the clip
     * whenever this says a menu is up), so the cursor is held at most a tenth of a second too long. */
    static HWND last_dlg, last_parent;
    static DWORD none_at;
    static BOOL none_valid;

    if (!g_config.free_mouse_in_menus || !g_ddraw.hwnd)
        return FALSE;

    if (last_parent != g_ddraw.hwnd)
    {
        last_parent = g_ddraw.hwnd;
        last_dlg = NULL;
        none_valid = FALSE;
    }

    if (last_dlg && IsWindowVisible(last_dlg) && GetParent(last_dlg) == g_ddraw.hwnd)
        return TRUE;

    last_dlg = NULL;
    DWORD now = GetTickCount();

    if (none_valid && now - none_at < 100)
        return FALSE;

    for (HWND dlg = FindWindowExA(g_ddraw.hwnd, NULL, "#32770", NULL); dlg; dlg = FindWindowExA(g_ddraw.hwnd, dlg, "#32770", NULL))
    {
        if (IsWindowVisible(dlg))
        {
            last_dlg = dlg;
            none_valid = FALSE;
            return TRUE;
        }
    }

    none_at = now;
    none_valid = TRUE;
    return FALSE;
}

/* YR QoL (free_mouse_in_menus): a menu had let the cursor go and is gone now: hold the cursor again, in the resizable
 * window too. Called on every mouse move over the game (mouse_keep_locked) and from the game's own cursor reads
 * (fake_GetCursorPos), because a menu can close with the cursor on another monitor (the match loads, the pause menu
 * is left by a key), and then no move over the game ever comes: the game read the clamped edge position and the map
 * edge-scrolled by itself until the mouse came back. A cursor outside the game screen is first put at its centre, so
 * the clip doesn't park it on the edge. GUI thread only (mouse_in_menu). */
void mouse_menu_gone_check()
{
    if (g_vin.active || !mouse_free_for_menu || !g_mouse_locked || g_config.devmode || !g_ddraw.hwnd)
        return;

    if (GetWindowThreadProcessId(g_ddraw.hwnd, NULL) != GetCurrentThreadId() || mouse_in_menu())
        return;

    if (real_GetForegroundWindow() != g_ddraw.hwnd || util_is_minimized(g_ddraw.hwnd))
        return;

    /* Not while a button is held (dragging a slider, box-selecting, or a window being moved in). */
    if ((real_GetAsyncKeyState(VK_LBUTTON) | real_GetAsyncKeyState(VK_RBUTTON) | real_GetAsyncKeyState(VK_MBUTTON)) & 0x8000)
        return;

    RECT rc;
    CopyRect(&rc, &g_ddraw.mouse.rc);
    real_MapWindowPoints(g_ddraw.hwnd, HWND_DESKTOP, (LPPOINT)&rc, 2);

    POINT pt;

    if (real_GetCursorPos(&pt) && !PtInRect(&rc, pt))
    {
        TRACE("mouse_menu_gone_check: cursor at %d,%d outside the game, put at the centre\n", pt.x, pt.y);
        real_SetCursorPos((rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2);
    }

    real_ClipCursor(&rc);
    mouse_free_for_menu = FALSE;
}

void mouse_keep_locked(LPARAM client_pos)
{
    if (g_vin.active)
        return;

    /* Menus: let the cursor go (to another monitor) without unlocking, so clicks and the game's cursor carry on.
     * Back on the battlefield the code below clips it again. */
    if (g_mouse_locked && mouse_in_menu())
    {
        RECT have = { 0 };
        RECT desk = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), 0, 0 };
        desk.right = desk.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        desk.bottom = desk.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);

        if (GetClipCursor(&have) && !EqualRect(&have, &desk))
            real_ClipCursor(NULL);

        mouse_free_for_menu = TRUE;
        return;
    }

    /* The menu is gone: hold the cursor again, in the resizable window too (the rest is borderless fullscreen only). */
    mouse_menu_gone_check();

    if (!g_config.keep_mouse_locked || !g_config.fullscreen || g_config.devmode || g_mouse_user_unlocked ||
        !g_hook_active || !g_ddraw.hwnd || g_ddraw.bnet_active)
        return;

    if (real_GetForegroundWindow() != g_ddraw.hwnd || util_is_minimized(g_ddraw.hwnd))
        return;

    /* Not while a button is held (dragging a slider, box-selecting, or a window being moved in). */
    if ((real_GetAsyncKeyState(VK_LBUTTON) | real_GetAsyncKeyState(VK_RBUTTON) | real_GetAsyncKeyState(VK_MBUTTON)) & 0x8000)
        return;

    if (!g_mouse_locked)
    {
        /* mouse_lock() puts the cursor at g_ddraw.cursor: make that where it is now, so it doesn't jump. */
        int x = GET_X_LPARAM(client_pos);
        int y = GET_Y_LPARAM(client_pos);

        if (x < g_ddraw.render.viewport.x || y < g_ddraw.render.viewport.y ||
            x >= g_ddraw.render.viewport.x + g_ddraw.render.viewport.width ||
            y >= g_ddraw.render.viewport.y + g_ddraw.render.viewport.height)
            return;

        x = min((int)((x - g_ddraw.render.viewport.x) * g_ddraw.mouse.unscale_x), (int)g_ddraw.width - 1);
        y = min((int)((y - g_ddraw.render.viewport.y) * g_ddraw.mouse.unscale_y), (int)g_ddraw.height - 1);

        InterlockedExchange((LONG*)&g_ddraw.cursor.x, x);
        InterlockedExchange((LONG*)&g_ddraw.cursor.y, y);

        mouse_lock();
        return;
    }

    RECT want;
    RECT have = { 0 };
    CopyRect(&want, &g_ddraw.mouse.rc);
    real_MapWindowPoints(g_ddraw.hwnd, HWND_DESKTOP, (LPPOINT)&want, 2);

    if (GetClipCursor(&have) && !EqualRect(&want, &have))
        real_ClipCursor(&want);
}

void mouse_unlock()
{
    if (g_vin.active)
        return;

    if (g_config.devmode || !g_hook_active || !g_ddraw.hwnd)
        return;

    if (g_mouse_locked)
    {
        /* YR QoL: a menu had let the cursor go (free_mouse_in_menus), so the real cursor is where the player put it,
         * maybe on another monitor: leave it there instead of pulling it back to the game's last cursor spot. */
        BOOL was_free = mouse_free_for_menu;

        g_mouse_locked = FALSE;
        mouse_free_for_menu = FALSE;

        real_ClipCursor(NULL);
        ReleaseCapture();

        RECT client = { 0 };
        real_GetClientRect(g_ddraw.hwnd, &client);
        real_MapWindowPoints(g_ddraw.hwnd, HWND_DESKTOP, (LPPOINT)&client, 2);

        RECT rc;
        CopyRect(&rc, &client);
        OffsetRect(&rc, g_ddraw.render.viewport.x, g_ddraw.render.viewport.y);

        int cur_x = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.x, 0);
        int cur_y = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.y, 0);

        /* The same when the real cursor is already outside the game window for any other reason. */
        POINT real_pt;
        BOOL outside = real_GetCursorPos(&real_pt) && !PtInRect(&client, real_pt);

        if (!was_free && !outside)
        {
            real_SetCursorPos(
                (int)(rc.left + (cur_x * g_ddraw.mouse.scale_x)),
                (int)(rc.top + (cur_y * g_ddraw.mouse.scale_y)));
        }

        real_SetCursor(LoadCursor(NULL, IDC_ARROW));

        while (real_ShowCursor(TRUE) < 0);
    }
}

/* YR QoL: the player starts dragging an edge of the frameless window (or Alt + drag) while the lock is set (a menu
 * after a click). Let the cursor go for the drag: drop the lock and the clip and show the real cursor, so it is
 * visible during the drag, and dd_SetDisplayMode at the end of the drag finds no lock to restore and doesn't warp the
 * cursor to the window's centre. Unlike mouse_unlock this neither releases the capture (the drag loop holds it) nor
 * moves the cursor. The lock comes back on the next click, as after any unlock. */
void mouse_unlock_for_size_move()
{
    if (g_vin.active || g_config.devmode || !g_hook_active || !g_ddraw.hwnd || !g_mouse_locked)
        return;

    g_mouse_locked = FALSE;
    mouse_free_for_menu = FALSE;

    real_ClipCursor(NULL);
    real_SetCursor(LoadCursor(NULL, IDC_ARROW));

    while (real_ShowCursor(TRUE) < 0);
}

/* ------------------------------------------------------------------ YR QoL background test mode (mouse.h) */

YRQOL_VINPUT g_vin;

/* The game's own top-level windows never activate or come to the front in background mode: the person using the PC
 * keeps their window and focus. cnc-ddraw calls these through its real_* pointers (the game's calls end there too). */
static SETWINDOWPOSPROC vin_org_SetWindowPos;
static SHOWWINDOWPROC vin_org_ShowWindow;
static SETFOREGROUNDWINDOWPROC vin_org_SetForegroundWindow;

void vin_log(const char* what, HWND hwnd)
{
    char cls[64] = { 0 };
    if (hwnd) GetClassNameA(hwnd, cls, sizeof(cls) - 1);
    FILE* f = fopen("debug\\yrqol-vin.txt", "a");
    if (!f) return;
    HWND fg = real_GetForegroundWindow();
    fprintf(f, "%lu %s %p %s active=%p fgOurs=%d fgNull=%d\n", GetTickCount(), what, hwnd, cls, GetActiveWindow(), fg && vin_own_window(fg), !fg);
    fclose(f);
}

BOOL vin_own_window(HWND hwnd)
{
    DWORD pid = 0;

    return hwnd && GetWindowThreadProcessId(hwnd, &pid) && pid == GetCurrentProcessId();
}

static BOOL vin_top_level(HWND hwnd)
{
    DWORD pid = 0;

    return hwnd && !(GetWindowLongA(hwnd, GWL_STYLE) & WS_CHILD) &&
        GetWindowThreadProcessId(hwnd, &pid) && pid == GetCurrentProcessId();
}

static BOOL WINAPI vin_SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    if (vin_own_window(hwnd))
        flags |= SWP_NOACTIVATE;

    if (vin_top_level(hwnd))
    {

        if (after == HWND_TOPMOST)
            after = g_vin.watching ? HWND_TOP : HWND_BOTTOM;
        else if ((after == HWND_TOP || after == HWND_NOTOPMOST) && !g_vin.watching)
            flags |= SWP_NOZORDER;
    }

    return vin_org_SetWindowPos(hwnd, after, x, y, cx, cy, flags);
}

static BOOL WINAPI vin_ShowWindow(HWND hwnd, int cmd)
{
    if (vin_own_window(hwnd))   /* game dialogs too (their style doesn't always say top-level) */
    {
        if (cmd == SW_SHOWNORMAL || cmd == SW_SHOWDEFAULT || cmd == SW_RESTORE || cmd == SW_SHOWMAXIMIZED)
            cmd = SW_SHOWNOACTIVATE;
        else if (cmd == SW_SHOW)
            cmd = SW_SHOWNA;
    }

    BOOL was = vin_org_ShowWindow(hwnd, cmd);

    /* shown without activation still lands on top of the person's window: send it to the back (vin_created) */
    if (vin_top_level(hwnd) && !g_vin.watching && cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINNOACTIVE &&
        cmd != SW_FORCEMINIMIZE && cmd != SW_SHOWMINIMIZED)
        vin_org_SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    return was;
}

static BOOL WINAPI vin_SetForegroundWindow(HWND hwnd)
{
    return vin_top_level(hwnd) ? TRUE : vin_org_SetForegroundWindow(hwnd);
}

static HWND vin_user_window;   /* the last foreground window that isn't ours */

static void vin_note_user_window()
{
    HWND fg = vin_org_SetForegroundWindow ? real_GetForegroundWindow() : NULL;

    if (fg && !vin_top_level(fg))
        vin_user_window = fg;
}

/* Something activated the game window anyway (a new process may take the foreground once): give it back. */
void vin_give_back(HWND previous)
{
    if (g_vin.watching)
        return;

    HWND to = previous && IsWindow(previous) && !vin_top_level(previous) ? previous : vin_user_window;

    if (to && IsWindow(to) && vin_org_SetForegroundWindow)
        vin_org_SetForegroundWindow(to);
}

/* Message pump (game thread): the window can be activated before cnc-ddraw sees it (at creation), so look now and then. */
void vin_pump_check()
{
    static DWORD next;
    DWORD now = GetTickCount();

    if (!g_vin.active || (int)(now - next) < 0)
        return;

    next = now + 250;

    HWND fg = real_GetForegroundWindow();

    if (g_vin.watching)
    {
        if (fg && !vin_top_level(fg))   /* they went back to another window: hide the game again */
        {
            InterlockedExchange(&g_vin.watching, 0);
            vin_user_window = fg;
            vin_log("watch-end", fg);
        }
        return;
    }

    /* Ours, or none at all: a blocked activation (vin_cbt_proc) can leave nothing in front. */
    if (!fg || vin_top_level(fg))
    {
        vin_log("give-back", fg);
        vin_give_back(NULL);
    }
    else
        vin_user_window = fg;
}

/* Background mode: the game's windows don't activate (a menu opening calls SetFocus, which would bring the game to
 * the front: Syringe debugs the game, and the game can take the foreground). The focus the game asks for is kept
 * here instead, and vin_key sends keys there. Game GUI thread hook (keyboard_hook_init). */
static HHOOK vin_cbt_hook;
static HWND vin_focus;

/* The person switched to the game to watch the test: a click on its window (fMouse), its taskbar
 * button or thumbnail, or Alt+Tab / Task View (the shell's window is in front when it activates ours). */
static BOOL vin_user_switch(HWND fg, LPARAM lparam)
{
    CBTACTIVATESTRUCT* a = (CBTACTIVATESTRUCT*)lparam;
    char cls[64] = { 0 };

    if (a && a->fMouse)
        return TRUE;

    if (!fg || !GetClassNameA(fg, cls, sizeof(cls) - 1))
        return FALSE;

    return !strcmp(cls, "Shell_TrayWnd") || !strcmp(cls, "Shell_SecondaryTrayWnd") || !strcmp(cls, "TaskListThumbnailWnd") ||
        !strcmp(cls, "XamlExplorerHostIslandWindow") || !strcmp(cls, "MultitaskingViewFrame") || !strcmp(cls, "ForegroundStaging") ||
        !strcmp(cls, "TaskSwitcherWnd") || !strcmp(cls, "TopLevelWindowForOverflowXamlIsland");
}

static LRESULT CALLBACK vin_cbt_proc(int code, WPARAM wparam, LPARAM lparam)
{
    if (code == HCBT_ACTIVATE && g_vin.active)
    {
        HWND fg = real_GetForegroundWindow();

        if (!g_vin.watching && fg && !vin_top_level(fg) && vin_user_switch(fg, lparam))
        {
            InterlockedExchange(&g_vin.watching, 1);
            vin_log("watch", fg);
            return CallNextHookEx(vin_cbt_hook, code, wparam, lparam);   /* let it come to the front */
        }

        if (!g_vin.watching && (!fg || !vin_top_level(fg)))
        {
            /* Windows has already taken the foreground from the person's window by now: give it straight back */
            if (!fg)
                vin_give_back(NULL);

            return 1;   /* prevent */
        }
    }

    if (code == HCBT_SETFOCUS && g_vin.active && wparam)
        vin_focus = (HWND)wparam;

    return CallNextHookEx(vin_cbt_hook, code, wparam, lparam);
}

HWND vin_set_focus(HWND hwnd)
{
    HWND old = vin_get_focus();

    vin_focus = hwnd;
    return old;
}

HWND vin_get_focus()
{
    return vin_focus && IsWindow(vin_focus) ? vin_focus : NULL;
}

static DWORD vin_cbt_thread;

/* A letter's case. The menus' text boxes and the match chat read WM_CHAR, which
 * TranslateMessage makes from the posted key and this thread's real key state: with Caps Lock on at the PC, a test's "hi"
 * arrived as "HI". In background mode the case follows the test's own Shift alone (fake_ToAscii does the same for ToAscii).
 * YRQOL_TEST_CAPSLOCK=1 (tests): this thread sees Caps Lock on; the real key and its light are not touched. */
static HHOOK vin_msg_hook;
static BOOL vin_test_caps;

static LRESULT CALLBACK vin_msg_proc(int code, WPARAM wparam, LPARAM lparam)
{
    MSG* m = (MSG*)lparam;

    if (code == HC_ACTION && wparam == PM_REMOVE && g_vin.active && m)
    {
        BYTE keys[256];

        if (vin_test_caps && m->message == WM_KEYDOWN && GetKeyboardState(keys))
        {
            keys[VK_CAPITAL] |= 1;
            SetKeyboardState(keys);
        }

        if (m->message == WM_CHAR)
        {
            BOOL shift = vin_key_state(VK_SHIFT) != 0;

            if (m->wParam >= 'a' && m->wParam <= 'z' && shift)
                m->wParam -= 'a' - 'A';
            else if (m->wParam >= 'A' && m->wParam <= 'Z' && !shift)
                m->wParam += 'a' - 'A';
        }
    }

    return CallNextHookEx(vin_msg_hook, code, wparam, lparam);
}

static void vin_hook_thread(DWORD tid)
{
    if (!g_vin.active || !tid || (vin_cbt_hook && vin_cbt_thread == tid))
        return;

    if (vin_cbt_hook)
        UnhookWindowsHookEx(vin_cbt_hook);

    vin_cbt_hook = real_SetWindowsHookExA(WH_CBT, vin_cbt_proc, NULL, tid);
    vin_cbt_thread = vin_cbt_hook ? tid : 0;

    if (vin_msg_hook)
        UnhookWindowsHookEx(vin_msg_hook);

    vin_msg_hook = real_SetWindowsHookExA(WH_GETMESSAGE, vin_msg_proc, NULL, tid);
}

void vin_hook_init()
{
    vin_hook_thread(g_ddraw.gui_thread_id);

    /* cnc-ddraw has just taken over the game window (SetCooperativeLevel): tell the game it is in front, as the
     * real activation at launch used to (vin_created). YR waits for this right after creating its primary surface. */
    if (g_vin.active && g_ddraw.hwnd && g_ddraw.wndproc)
    {
        SendMessageA(g_ddraw.hwnd, WM_ACTIVATEAPP, TRUE, 0);
        CallWindowProcA(g_ddraw.wndproc, g_ddraw.hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
        CallWindowProcA(g_ddraw.wndproc, g_ddraw.hwnd, WM_SETFOCUS, 0, 0);
        vin_log("activate", g_ddraw.hwnd);
    }
}

/* (user request, 2026-12-02) Each launch used to put the game in front of the person: the hook went in only at
 * SetCooperativeLevel, after the window was created and shown, so Windows activated it once (the launch flash) and
 * vin_pump_check gave the foreground back up to 250 ms later. Now the hook goes in before the first top-level
 * window is created, on the creating thread (fake_CreateWindowExA, before the create). */
void vin_hook_early(HWND parent, DWORD style)
{
    if (!g_vin.active || g_ddraw.gui_thread_id || parent || (style & WS_CHILD))
        return;

    vin_hook_thread(GetCurrentThreadId());
}

/* ...and after the create: that activation was also what told the game it is in front (WM_ACTIVATEAPP: YR only runs
 * while it thinks so; without it the window stayed black and never reached the menu), so it gets one of its own. And
 * a window shown without activation still goes to the top of the z-order, over the person's window, so ours goes to
 * the bottom instead. */
void vin_created(HWND hwnd, HWND parent, DWORD style)
{
    static BOOL told;

    if (!g_vin.active || !hwnd || parent || (style & WS_CHILD))
        return;

    if (!told)
    {
        told = TRUE;
        SendMessageA(hwnd, WM_ACTIVATEAPP, TRUE, 0);
        vin_log("activateapp", hwnd);
    }

    if (!g_vin.watching && IsWindowVisible(hwnd))
        vin_org_SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

HWND vin_focus_window(HWND hwnd)
{
    /* The focus the game last asked for (fake_SetFocus / vin_cbt_proc), else Windows' own. */
    if (vin_focus && IsWindow(vin_focus) && IsWindowVisible(vin_focus) && (vin_focus == hwnd || IsChild(hwnd, vin_focus)))
        return vin_focus;

    HWND f = real_GetFocus();

    if (f && (f == hwnd || IsChild(hwnd, f)))
        return f;

    return hwnd;
}

void vin_init()
{
    char buf[8] = { 0 };

    g_vin.active = GetEnvironmentVariableA("YRQOL_BGINPUT", buf, sizeof(buf)) && buf[0] == '1';
    buf[0] = 0;
    g_vin.swap_buttons = GetEnvironmentVariableA("YRQOL_TEST_SWAPBUTTONS", buf, sizeof(buf)) && buf[0] == '1';
    buf[0] = 0;
    vin_test_caps = GetEnvironmentVariableA("YRQOL_TEST_CAPSLOCK", buf, sizeof(buf)) && buf[0] == '1';
    vin_user_window = g_vin.active ? real_GetForegroundWindow() : NULL;

    if (g_vin.active && !vin_org_SetWindowPos)
    {
        vin_org_SetWindowPos = real_SetWindowPos;
        real_SetWindowPos = vin_SetWindowPos;
        vin_org_ShowWindow = real_ShowWindow;
        real_ShowWindow = vin_ShowWindow;
        vin_org_SetForegroundWindow = real_SetForegroundWindow;
        real_SetForegroundWindow = vin_SetForegroundWindow;
    }
}

/* GUI thread (handles WM_YRQOL_VRELEASE): end background mode for good and give the game to the person, who plays
 * on from here (twopc.ps1 -Lobby: the script sets up the room with virtual input, then hands over). Every other
 * virtual-input path is gated on g_vin.active, so clearing it is the switch; the window wrappers and the CBT hook
 * go too, and the focus the game asked for virtually becomes the real focus. */
void vin_release()
{
    if (!g_vin.active)
        return;

    HWND focus = vin_get_focus();
    HWND capture = GetCapture();

    vin_away(g_ddraw.hwnd, FALSE);
    g_vin.active = FALSE;

    if (capture && vin_own_window(capture))   /* a virtual press still held: the real mouse would go to that control */
        ReleaseCapture();
    InterlockedExchange(&g_vin.watching, 0);
    memset((void*)g_vin.keys, 0, sizeof(g_vin.keys));

    if (vin_cbt_hook)
    {
        UnhookWindowsHookEx(vin_cbt_hook);
        vin_cbt_hook = NULL;
        vin_cbt_thread = 0;
    }

    if (vin_msg_hook)
    {
        UnhookWindowsHookEx(vin_msg_hook);
        vin_msg_hook = NULL;
    }

    if (vin_org_SetWindowPos)
    {
        real_SetWindowPos = vin_org_SetWindowPos;
        real_ShowWindow = vin_org_ShowWindow;
        real_SetForegroundWindow = vin_org_SetForegroundWindow;
    }

    vin_focus = NULL;
    vin_log("release", g_ddraw.hwnd);

    if (g_ddraw.hwnd)
    {
        real_SetWindowPos(g_ddraw.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        real_SetForegroundWindow(g_ddraw.hwnd);   /* Windows may refuse (foreground lock): then it flashes in the taskbar */
    }

    if (focus && IsWindow(focus))
        real_SetFocus(focus);
}

static BOOL vin_down(int vk)
{
    return g_vin.keys[vk & 0xFF] != 0;
}

SHORT vin_key_state(int vk)
{
    vk &= 0xFF;

    BOOL down = vin_down(vk);

    if (vk == VK_SHIFT) down = down || vin_down(VK_LSHIFT) || vin_down(VK_RSHIFT);
    if (vk == VK_CONTROL) down = down || vin_down(VK_LCONTROL) || vin_down(VK_RCONTROL);
    if (vk == VK_MENU) down = down || vin_down(VK_LMENU) || vin_down(VK_RMENU);

    return down ? (SHORT)0x8000 : 0;
}

static WPARAM vin_mk()
{
    WPARAM mk = 0;

    if (vin_key_state(VK_LBUTTON)) mk |= MK_LBUTTON;
    if (vin_key_state(VK_RBUTTON)) mk |= MK_RBUTTON;
    if (vin_key_state(VK_MBUTTON)) mk |= MK_MBUTTON;
    if (vin_key_state(VK_SHIFT)) mk |= MK_SHIFT;
    if (vin_key_state(VK_CONTROL)) mk |= MK_CONTROL;

    return mk;
}

/* The window a click at game pixel (x, y) reaches: the deepest visible, enabled child (statics pass clicks on). */
static HWND vin_target(HWND hwnd, int x, int y)
{
    POINT pt = { x, y };
    HWND parent = hwnd;

    for (int depth = 0; depth < 8; depth++)
    {
        HWND child = util_child_at(parent, pt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);

        if (!child || child == parent)
            break;

        char class_name[16] = { 0 };
        GetClassNameA(child, class_name, sizeof(class_name) - 1);

        if (_strcmpi(class_name, "Static") == 0)
            break;

        real_MapWindowPoints(parent, child, &pt, 1);
        parent = child;
    }

    return parent;
}

/* GUI thread (handles WM_YRQOL_VMOUSE / VWHEEL). The button state changes first, as with a real mouse (the game
 * and Phobos ask GetAsyncKeyState while they handle the click). The message itself is then posted the way Windows
 * would have delivered it, so the game's message hooks (Phobos EscapeBack: zoom wheel, room buttons) see it too:
 * to the control holding the capture in its own coordinates, otherwise to the game window marked with VIN_MARK,
 * where fake_WndProc takes the position as game pixels and routes it like a real one (dialogs included). */
LRESULT vin_mouse(HWND hwnd, UINT msg, int delta, LPARAM xy)
{
    if (!g_vin.active || !g_ddraw.width)
        return 0;

    vin_note_user_window();

    int x = max(0, min(GET_X_LPARAM(xy), (int)g_ddraw.width - 1));
    int y = max(0, min(GET_Y_LPARAM(xy), (int)g_ddraw.height - 1));

    HWND cap = GetCapture();

    /* A second press soon after, at the same spot, is a double-click for windows whose class asks for them. */
    static UINT last_msg;
    static DWORD last_tick;
    static int last_x, last_y;

    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN)
    {
        DWORD now = GetTickCount();

        if (msg == last_msg && now - last_tick <= GetDoubleClickTime() && abs(x - last_x) <= 2 && abs(y - last_y) <= 2)
        {
            HWND target = cap ? cap : vin_target(hwnd, x, y);

            /* A press that fake_WndProc forwards to a dialog control gets its double-click there, as a real
             * press does (util_child_dblclk): leave it plain here. */
            BOOL forwarded = !cap && target && target != g_ddraw.hwnd && g_config.fixchilds == FIX_CHILDS_REMAP_INPUT;

            if (target && !forwarded && (GetClassLongA(target, GCL_STYLE) & CS_DBLCLKS))
                msg += WM_LBUTTONDBLCLK - WM_LBUTTONDOWN;

            last_msg = 0;
        }
        else
        {
            last_msg = msg;
            last_tick = now;
            last_x = x;
            last_y = y;
        }
    }

    switch (msg)
    {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: g_vin.keys[VK_LBUTTON] = 1; break;
    case WM_LBUTTONUP: g_vin.keys[VK_LBUTTON] = 0; break;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: g_vin.keys[VK_RBUTTON] = 1; break;
    case WM_RBUTTONUP: g_vin.keys[VK_RBUTTON] = 0; break;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: g_vin.keys[VK_MBUTTON] = 1; break;
    case WM_MBUTTONUP: g_vin.keys[VK_MBUTTON] = 0; break;
    }

    if (g_vin.away)   /* pressed in another program: the button is down, but no message comes and the cursor stays */
        return 1;

    InterlockedExchange(&g_vin.x, x);
    InterlockedExchange(&g_vin.y, y);

    int hx = x, hy = y;
    util_hud_remap(&hx, &hy);
    InterlockedExchange((LONG*)&g_ddraw.cursor.x, hx);
    InterlockedExchange((LONG*)&g_ddraw.cursor.y, hy);

    WPARAM mk = vin_mk();

    if (msg == WM_MOUSEWHEEL)
        mk |= (WPARAM)(WORD)(SHORT)delta << 16;

    if (cap && cap != hwnd && msg != WM_MOUSEWHEEL && IsChild(hwnd, cap))
    {
        POINT pt = { x, y };
        real_MapWindowPoints(hwnd, cap, &pt, 1);
        PostMessageA(cap, msg, mk, MAKELPARAM(pt.x, pt.y));
        return 1;
    }

    PostMessageA(hwnd, msg, mk | VIN_MARK, MAKELPARAM(x, y));
    return 1;
}

/* GUI thread (handles WM_YRQOL_VKEY): key state first, then the keystroke to the focused window, like Windows. */
LRESULT vin_key(HWND hwnd, WPARAM vk, LPARAM lparam)
{
    if (!g_vin.active)
        return 0;

    vk &= 0xFF;

    BOOL up = (lparam & 0x80000000) != 0;
    BYTE v = up ? 0 : 1;

    g_vin.keys[vk] = v;

    if (vk == VK_SHIFT) g_vin.keys[VK_LSHIFT] = v;
    if (vk == VK_CONTROL) g_vin.keys[VK_LCONTROL] = v;
    if (vk == VK_MENU) g_vin.keys[VK_LMENU] = v;

    if (g_vin.away)
        return 1;

    BOOL alt = vin_key_state(VK_MENU) != 0;

    /* Alt+Enter (cnc-ddraw's keyboard hook doesn't see posted keys) */
    if (!up && alt && vk == g_config.hotkeys.toggle_fullscreen)
    {
        util_toggle_fullscreen();
        return 1;
    }

    /* Alt+F4 likewise (a test can leave a network match the way a player does) */
    if (!up && alt && vk == VK_F4 && g_config.alt_f4_quits)
    {
        YRQoL_AltF4();
        return 1;
    }

    if (alt || vk == VK_MENU)
        lparam |= 1 << 29;

    if (up)
        lparam |= 0xC0000000;

    UINT msg = (alt || vk == VK_MENU) && !vin_key_state(VK_CONTROL) ?
        (up ? WM_SYSKEYUP : WM_SYSKEYDOWN) : (up ? WM_KEYUP : WM_KEYDOWN);

    HWND target = vin_focus_window(hwnd);

    PostMessageA(target, msg, vk, lparam);
    return 1;
}

/* GUI thread (handles WM_YRQOL_VSYNC): vin_mouse and vin_key change the key state at once and post the message itself,
 * which fake_WndProc may post on to a dialog control. A release that arrives before the game got that far takes the
 * state back too early, and the click is lost. So yrbot waits for this number before its next input. */
LRESULT vin_sync(HWND hwnd, WPARAM rounds, LPARAM number)
{
    if (!g_vin.active)
        return 0;

    if (rounds > 0 && rounds <= 8)
        PostMessageA(hwnd, WM_YRQOL_VSYNC, rounds - 1, number);
    else
        SetPropA(hwnd, VIN_SYNC_PROP, (HANDLE)number);

    return 1;
}

/* GUI thread (handles WM_YRQOL_VSTALL): a busy game, for the test of the above. */
LRESULT vin_stall(WPARAM ms)
{
    if (!g_vin.active)
        return 0;

    Sleep((DWORD)min(ms, 3000));
    return 1;
}

/* GUI thread (handles WM_YRQOL_VRESIZE): what Windows does while a player drags the window's bottom-right corner, without
 * the mouse: the size-move messages, and for each step WM_SIZING (it adjusts the rect: aspect ratio, smallest size) and
 * then the window's new size. It has to run in here: WM_SIZING's rect can't be sent from another process. */
LRESULT vin_resize(HWND hwnd, int width, int height)
{
    RECT start, client;
    const int steps = 12;

    if (!g_vin.active || !g_config.windowed || g_config.fullscreen || width <= 0 || height <= 0 ||
        !real_GetWindowRect(hwnd, &start) || !real_GetClientRect(hwnd, &client))
        return 0;

    SendMessageA(hwnd, WM_ENTERSIZEMOVE, 0, 0);

    for (int i = 1; i <= steps; i++)
    {
        RECT rc = start;

        rc.right += (width - client.right) * i / steps;
        rc.bottom += (height - client.bottom) * i / steps;

        SendMessageA(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&rc);
        real_SetWindowPos(
            hwnd, NULL, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    SendMessageA(hwnd, WM_EXITSIZEMOVE, 0, 0);
    return 1;
}

/* GUI thread (handles WM_YRQOL_VAWAY): from now on the virtual buttons and keys are pressed in another program, as
 * when a player with a windowed game clicks elsewhere: GetAsyncKeyState reports them, the game gets no message. */
LRESULT vin_away(HWND hwnd, BOOL away)
{
    if (!g_vin.active)
        return 0;

    g_vin.away = away;

    if (away)
        SetPropA(hwnd, VIN_AWAY_PROP, (HANDLE)1);
    else
        RemovePropA(hwnd, VIN_AWAY_PROP);

    return 1;
}
