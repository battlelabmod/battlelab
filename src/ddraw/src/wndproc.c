#include <windows.h>
#include <windowsx.h>
#include <math.h>
#include "dllmain.h"
#include "dd.h"
#include "hook.h"
#include "mouse.h"
#include "render_d3d9.h"
#include "render_ogl.h"
#include "render_gdi.h"
#include "config.h"
#include "screenshot.h"
#include "winapi_hooks.h"
#include "directinput.h"
#include "wndproc.h"
#include "utils.h"
#include "debug.h"
#include "versionhelpers.h"

/* YR QoL: the frame recorder (WM_YRQOL_REC_START, website video loops and test 94) writes up to gigabytes, so it
 * only starts for a game launched by our test tools: YRQOL_CAPTURE=1 (run-tests) or background input (YRQOL_BGINPUT=1,
 * run-tests -Background and twopc). Any other program on the PC could otherwise post it to a player's game.
 *The single-frame captures stay open: one fixed file, overwritten. */
static BOOL yrqol_recording_allowed()
{
    static int allowed = -1;

    if (allowed < 0)
    {
        char buf[8] = { 0 };
        allowed = g_vin.active || (GetEnvironmentVariableA("YRQOL_CAPTURE", buf, sizeof(buf)) && buf[0] == '1');
    }

    return allowed == 1;
}

/* YR QoL: the desktop's size changed (WM_DISPLAYCHANGE). Acted on half a second after the last message: docking sends
 * several, and the taskbar's place follows later. Waits for a minimized window to come back and for a drag to end. */
static BOOL g_in_size_move = FALSE;
static LPARAM g_test_desktop = 0;

static void CALLBACK desktop_change_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
    if (g_config.windowed && (util_is_minimized(hwnd) || g_in_size_move))
        return; /* the timer comes again */

    KillTimer(hwnd, id);

    if (!IsZoomed(hwnd) && !g_ddraw.bnet_active)
        dd_desktop_changed(LOWORD(g_test_desktop), HIWORD(g_test_desktop));
}

static void desktop_change_noted(HWND hwnd, LPARAM size)
{
    char buf[8] = { 0 };

    /* YRQOL_TEST_DESKTOP=1 (tests): the size in the message counts as the desktop's, so no test changes the real one */
    if (GetEnvironmentVariableA("YRQOL_TEST_DESKTOP", buf, sizeof(buf)) && buf[0] == '1')
        g_test_desktop = size;

    if (g_config.windowed && hwnd == g_ddraw.hwnd)
        SetTimer(hwnd, IDT_TIMER_DESKTOP_CHANGE, 500, desktop_change_timer);
}

LRESULT CALLBACK fake_WndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
#ifdef _DEBUG
    if (uMsg != WM_MOUSEMOVE && uMsg != WM_NCMOUSEMOVE && uMsg != WM_NCHITTEST && uMsg != WM_SETCURSOR &&
        uMsg != WM_KEYUP && uMsg != WM_KEYDOWN && uMsg != WM_CHAR && uMsg != WM_DEADCHAR && uMsg != WM_INPUT &&
        uMsg != WM_UNICHAR && uMsg != WM_IME_CHAR && uMsg != WM_IME_KEYDOWN && uMsg != WM_IME_KEYUP && uMsg != WM_TIMER &&
        uMsg != WM_D3D9DEVICELOST && uMsg != WM_NULL)
    {
        TRACE(
            "     uMsg = %s (%d), wParam = %08X (%d), lParam = %08X (%d, LO=%d HI=%d)\n",
            dbg_mes_to_str(uMsg),
            uMsg,
            wParam,
            wParam,
            lParam,
            lParam,
            (int)(short)LOWORD(lParam),
            (int)(short)HIWORD(lParam));
    }
#endif

    static BOOL in_size_move = FALSE;
    static int redraw_count = 0;

    switch (uMsg)
    {
    case WM_NCLBUTTONDOWN:
    {
        /* YR QoL: no moving or resizing in a network match (YRQoL_InNetworkMatch). Here as well as at WM_SYSCOMMAND:
           Windows already waits for the mouse in here before it sends that. Only a window with a frame gets this;
           the frameless one has no edges or top strip then (WM_NCHITTEST). */
        if ((wParam == HTCAPTION || (wParam >= HTSIZEFIRST && wParam <= HTSIZELAST)) && YRQoL_InNetworkMatch())
            return 0;

        return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);
    }
    case WM_NULL:
    case WM_MOVING:
    case WM_NCLBUTTONUP:
    case WM_NCPAINT:
    case WM_CANCELMODE:
    case WM_DISPLAYCHANGE:
    {
        if (uMsg == WM_DISPLAYCHANGE)
            desktop_change_noted(hWnd, lParam);

        return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);
    }
    case WM_GETMINMAXINFO:
    {
        MINMAXINFO* mmi = (MINMAXINFO*)lParam;

        if (g_config.windowed && g_ddraw.width)
        {
            RECT rc = { 0, 0, g_ddraw.render.width, g_ddraw.render.height };

            AdjustWindowRectEx(
                &rc,
                real_GetWindowLongA(g_ddraw.hwnd, GWL_STYLE),
                GetMenu(g_ddraw.hwnd) != NULL,
                real_GetWindowLongA(g_ddraw.hwnd, GWL_EXSTYLE));

            if (mmi->ptMaxTrackSize.x < rc.right - rc.left)
                mmi->ptMaxTrackSize.x = rc.right - rc.left;

            if (mmi->ptMaxTrackSize.y < rc.bottom - rc.top)
                mmi->ptMaxTrackSize.y = rc.bottom - rc.top;

            /*
            RECT rcmin = { 0, 0, g_ddraw.width, g_ddraw.height };

            AdjustWindowRectEx(
                &rcmin,
                real_GetWindowLongA(g_ddraw.hwnd, GWL_STYLE),
                GetMenu(g_ddraw.hwnd) != NULL,
                real_GetWindowLongA(g_ddraw.hwnd, GWL_EXSTYLE));

            mmi->ptMinTrackSize.x = rcmin.right - rcmin.left;
            mmi->ptMinTrackSize.y = rcmin.bottom - rcmin.top;
            */

            return 0;
        }

        return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);
    }
    case WM_KILLFOCUS:
    case WM_NCACTIVATE:
    {
        if (g_config.noactivateapp)
        {
            return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);
        }

        break;
    }
    case WM_NCHITTEST:
    {
        /* YR QoL: frameless window (windowed mode with border=false). While the cursor is free (not held by the
           battlefield), the outer 8 px (at 96 DPI) resize the window like a frame would, and Alt + drag anywhere
           moves it. In a menu the lock stays set while the cursor is let go (free_mouse_in_menus), so a menu counts
           as free too: after the first click on a menu screen the edges stopped resizing. Not in a network match:
           the others would wait while the mouse button is down. */
        if (g_config.windowed && !g_config.fullscreen && !g_config.border && (!g_mouse_locked || mouse_in_menu()) &&
            !g_config.devmode && !YRQoL_InNetworkMatch())
        {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            RECT rc;

            if (real_GetWindowRect(hWnd, &rc) && !IsZoomed(hWnd))
            {
                /* Hit tests come with every mouse move; the DPI is read at most once a
                   second (it changes only with a display setting) instead of a GetDC each time. */
                static int dpi_cached;
                static DWORD dpi_at;
                DWORD now = GetTickCount();

                if (!dpi_cached || now - dpi_at > 1000)
                {
                    HDC hdc = GetDC(hWnd);
                    dpi_cached = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
                    if (hdc) ReleaseDC(hWnd, hdc);
                    dpi_at = now;
                }

                int dpi = dpi_cached;
                int edge = MulDiv(8, dpi > 0 ? dpi : 96, 96);

                if (g_config.resizable)
                {
                    BOOL left = pt.x < rc.left + edge, right = pt.x >= rc.right - edge;
                    BOOL top = pt.y < rc.top + edge, bottom = pt.y >= rc.bottom - edge;

                    if (top && left) return HTTOPLEFT;
                    if (top && right) return HTTOPRIGHT;
                    if (bottom && left) return HTBOTTOMLEFT;
                    if (bottom && right) return HTBOTTOMRIGHT;
                    if (left) return HTLEFT;
                    if (right) return HTRIGHT;
                    if (top) return HTTOP;
                    if (bottom) return HTBOTTOM;
                }

                /* The top strip (24 px at 96 DPI, under the resize edge) drags the window like a title bar would.
                   Only while the cursor is free, so the battlefield's top edge still
                   scrolls the map; in a match Ctrl+Tab frees the cursor. */
                if (pt.y < rc.top + edge + MulDiv(24, dpi > 0 ? dpi : 96, 96))
                    return HTCAPTION;

                if (real_GetAsyncKeyState(VK_MENU) & 0x8000)
                    return HTCAPTION;
            }
        }

        if (g_mouse_locked || g_config.devmode)
        {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };

            if (!g_config.windowed || real_ScreenToClient(g_ddraw.hwnd, &pt))
            {
                int x = max(pt.x - g_ddraw.mouse.x_adjust, 0);
                int y = max(pt.y - g_ddraw.mouse.y_adjust, 0);

                if (g_config.adjmouse)
                {
                    x = (DWORD)(roundf(x * g_ddraw.mouse.unscale_x));
                    y = (DWORD)(roundf(y * g_ddraw.mouse.unscale_y));
                }

                pt.x = min(x, g_ddraw.width - 1);
                pt.y = min(y, g_ddraw.height - 1);
            }
            else
            {
                pt.x = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.x, 0);
                pt.y = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.y, 0);
            }

            CallWindowProcA(g_ddraw.wndproc, hWnd, uMsg, wParam, MAKELPARAM(pt.x, pt.y));
        }

        LRESULT result = real_DefWindowProcA(hWnd, uMsg, wParam, lParam);

        if (!g_config.resizable)
        {
            switch (result)
            {
            case HTBOTTOM:
            case HTBOTTOMLEFT:
            case HTBOTTOMRIGHT:
            case HTLEFT:
            case HTRIGHT:
            case HTTOP:
            case HTTOPLEFT:
            case HTTOPRIGHT:
                return HTBORDER;
            }
        }

        return result;
    }
    case WM_SETCURSOR:
    {
        /* show resize cursor on window borders */
        if ((HWND)wParam == g_ddraw.hwnd)
        {
            WORD message = HIWORD(lParam);

            if (message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN)
            {
                WORD htcode = LOWORD(lParam);

                switch (htcode)
                {
                case HTCAPTION:
                case HTMINBUTTON:
                case HTMAXBUTTON:
                case HTCLOSE:
                case HTBOTTOM:
                case HTBOTTOMLEFT:
                case HTBOTTOMRIGHT:
                case HTLEFT:
                case HTRIGHT:
                case HTTOP:
                case HTTOPLEFT:
                case HTTOPRIGHT:
                    return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);
                case HTCLIENT:
                    if (!g_mouse_locked && !g_config.devmode)
                    {
                        real_SetCursor(LoadCursor(NULL, IDC_ARROW));
                        return TRUE;
                    }
                default:
                    break;
                }
            }
        }

        break;
    }
    case WM_SIZE_DDRAW:
    {
        uMsg = WM_SIZE;
        break;
    }
    case WM_MOVE_DDRAW:
    {
        uMsg = WM_MOVE;
        break;
    }
    case WM_DISPLAYCHANGE_DDRAW:
    {
        uMsg = WM_DISPLAYCHANGE;
        break;
    }
    case WM_YRQOL_VMOUSE:
        return vin_mouse(hWnd, (UINT)wParam, 0, lParam);
    case WM_YRQOL_VWHEEL:
        return vin_mouse(hWnd, WM_MOUSEWHEEL, (int)wParam, lParam);
    case WM_YRQOL_VKEY:
        return vin_key(hWnd, wParam, lParam);
    case WM_YRQOL_VSYNC:
        return vin_sync(hWnd, wParam, lParam);
    case WM_YRQOL_VSTALL:
        return vin_stall(wParam);
    case WM_YRQOL_VAWAY:
        return vin_away(hWnd, wParam != 0);
    case WM_YRQOL_VRESIZE:
        return vin_resize(hWnd, (int)wParam, (int)lParam);
    case WM_YRQOL_VRELEASE:
        vin_release();
        return 0;
    case WM_YRQOL_FIX_CHILDS:
        util_fix_childs_now();
        return 0;
    case WM_YRQOL_CAPTURE:
    {
        char path[MAX_PATH] = { 0 };
        CreateDirectoryA(g_config.screenshot_dir, NULL);
        _snprintf(path, sizeof(path) - 1, "%syrqol-capture.bmp", g_config.screenshot_dir);
        return ss_capture_bmp32(g_ddraw.primary, path) ? 1 : 0;
    }
    case WM_YRQOL_REC_START:
        if (!yrqol_recording_allowed())
            return 0;
        return ss_rec_start(g_ddraw.primary, (DWORD)wParam, (DWORD)lParam) ? 1 : 0;
    case WM_YRQOL_REC_STOP:
        ss_rec_stop();
        return 1;
    case WM_YRQOL_REC_GRAB:
        return ss_rec_grab(g_ddraw.primary) ? 1 : 0;
    case WM_YRQOL_CAPTURE_PRESENT:
    {
        if (g_ddraw.renderer != d3d9_render_main && g_ddraw.renderer != ogl_render_main &&
            g_ddraw.renderer != gdi_render_main)
            return 0;
        InterlockedExchange(&g_yrqol_present_capture, 1);
        ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
        return 1;
    }
    case WM_YRQOL_RENDERER:
    {
        if (g_ddraw.renderer == d3d9_render_main) return 1;
        if (g_ddraw.renderer == ogl_render_main) return 2;
        if (g_ddraw.renderer == gdi_render_main) return 3;
        return 0;
    }
    case WM_D3D9DEVICELOST:
    {
        if (((!g_config.windowed && !g_config.nonexclusive) || !util_is_minimized(g_ddraw.hwnd)) &&
            g_ddraw.renderer == d3d9_render_main &&
            d3d9_on_device_lost())
        {
            if (!g_config.windowed)
                mouse_lock();
        }
        return 0;
    }
    case WM_TIMER:
    {
        switch (wParam)
        {
        case IDT_TIMER_LEAVE_BNET:
        {
            KillTimer(g_ddraw.hwnd, IDT_TIMER_LEAVE_BNET);

            if (!g_config.windowed)
                g_ddraw.bnet_was_fullscreen = FALSE;

            if (!g_ddraw.bnet_active)
            {
                if (g_ddraw.bnet_was_fullscreen)
                {
                    int ws = g_config.window_state;
                    util_toggle_fullscreen();
                    g_config.window_state = ws;
                    g_ddraw.bnet_was_fullscreen = FALSE;
                }
                else if (g_ddraw.bnet_was_upscaled)
                {
                    util_set_window_rect(0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                    g_ddraw.bnet_was_upscaled = FALSE;
                }
            }

            return 0;
        }
        case IDT_TIMER_LINUX_FIX_WINDOW_SIZE:
        {
            KillTimer(g_ddraw.hwnd, IDT_TIMER_LINUX_FIX_WINDOW_SIZE);
            util_set_window_rect(0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            return 0;
        }
        }
        break;
    }
    case WM_WINDOWPOSCHANGED:
    {
        WINDOWPOS* pos = (WINDOWPOS*)lParam;

        /*
        dbg_dump_swp_flags(pos->flags);
        TRACE(
            "     hwndInsertAfter=%p, x=%d, y=%d, cx=%d, cy=%d\n",
            pos->hwndInsertAfter, pos->x, pos->y, pos->cx, pos->cy);
        */

        if (IsWine() &&
            !g_config.windowed &&
            (pos->x > 0 || pos->y > 0) &&
            g_ddraw.last_set_window_pos_tick + 500 < timeGetTime())
        {
            PostMessage(g_ddraw.hwnd, WM_WINEFULLSCREEN, 0, 0);
        }

        break;
    }
    case WM_WINEFULLSCREEN:
    {
        if (!g_config.windowed)
        {
            g_ddraw.last_set_window_pos_tick = timeGetTime();

            int menu_height = GetMenu(g_ddraw.hwnd) ? real_GetSystemMetrics(SM_CYMENU) : 0;

            real_SetWindowPos(
                g_ddraw.hwnd,
                HWND_TOPMOST,
                1,
                1,
                g_ddraw.render.width,
                g_ddraw.render.height + menu_height,
                SWP_SHOWWINDOW);

            real_SetWindowPos(
                g_ddraw.hwnd,
                HWND_TOPMOST,
                0,
                0,
                g_ddraw.render.width,
                g_ddraw.render.height + menu_height,
                SWP_SHOWWINDOW);
        }
        return 0;
    }
    case WM_ENTERSIZEMOVE:
    {
        if (g_config.windowed)
        {
            in_size_move = g_in_size_move = TRUE;
            mouse_unlock_for_size_move(); /* YR QoL: cursor shown during the drag, not warped after it */
        }
        break;
    }
    case WM_EXITSIZEMOVE:
    {
        if (g_config.windowed)
        {
            in_size_move = g_in_size_move = FALSE;

            if (!g_ddraw.render.thread)
                dd_SetDisplayMode(0, 0, 0, 0);
        }
        break;
    }
    case WM_SIZING:
    {
        RECT* windowrc = (RECT*)lParam;

        if (g_config.windowed)
        {
            if (in_size_move)
            {
                if (g_ddraw.render.thread)
                {
                    EnterCriticalSection(&g_ddraw.cs);
                    g_ddraw.render.run = FALSE;
                    ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
                    LeaveCriticalSection(&g_ddraw.cs);

                    WaitForSingleObject(g_ddraw.render.thread, INFINITE);
                    g_ddraw.render.thread = NULL;
                }

                RECT clientrc = { 0 };

                /* maintain aspect ratio */
                if (g_config.maintas &&
                    CopyRect(&clientrc, windowrc) &&
                    util_unadjust_window_rect(
                        &clientrc, 
                        real_GetWindowLongA(hWnd, GWL_STYLE),
                        GetMenu(hWnd) != NULL,
                        real_GetWindowLongA(hWnd, GWL_EXSTYLE)) &&
                    SetRect(&clientrc, 0, 0, clientrc.right - clientrc.left, clientrc.bottom - clientrc.top))
                {
                    double scale_h;
                    double scale_w;

                    if (g_config.aspect_ratio[0])
                    {
                        char* e = &g_config.aspect_ratio[0];

                        DWORD cx = strtoul(e, &e, 0);
                        DWORD cy = strtoul(e + 1, &e, 0);

                        scale_h = (double)cy / cx;
                        scale_w = (double)cx / cy;
                    }
                    else
                    {
                        scale_h = (double)g_ddraw.height / g_ddraw.width;
                        scale_w = (double)g_ddraw.width / g_ddraw.height;
                    }

                    switch (wParam)
                    {
                    case WMSZ_BOTTOMLEFT:
                    case WMSZ_BOTTOMRIGHT:
                    case WMSZ_LEFT:
                    case WMSZ_RIGHT:
                    {
                        windowrc->bottom += (LONG)round(scale_h * clientrc.right - clientrc.bottom);
                        break;
                    }
                    case WMSZ_TOP:
                    case WMSZ_BOTTOM:
                    {
                        windowrc->right += (LONG)round(scale_w * clientrc.bottom - clientrc.right);
                        break;
                    }
                    case WMSZ_TOPRIGHT:
                    case WMSZ_TOPLEFT:
                    {
                        windowrc->top -= (LONG)round(scale_h * clientrc.right - clientrc.bottom);
                        break;
                    }
                    }
                }

                /* enforce minimum window size */
                if (CopyRect(&clientrc, windowrc) &&
                    util_unadjust_window_rect(
                        &clientrc, 
                        real_GetWindowLongA(hWnd, GWL_STYLE),
                        GetMenu(hWnd) != NULL,
                        real_GetWindowLongA(hWnd, GWL_EXSTYLE)) &&
                    SetRect(&clientrc, 0, 0, clientrc.right - clientrc.left, clientrc.bottom - clientrc.top))
                {
                    if (clientrc.right < g_ddraw.width)
                    {
                        switch (wParam)
                        {
                        case WMSZ_TOPRIGHT:
                        case WMSZ_BOTTOMRIGHT:
                        case WMSZ_RIGHT:
                        case WMSZ_BOTTOM:
                        case WMSZ_TOP:
                        {
                            windowrc->right += g_ddraw.width - clientrc.right;
                            break;
                        }
                        case WMSZ_TOPLEFT:
                        case WMSZ_BOTTOMLEFT:
                        case WMSZ_LEFT:
                        {
                            windowrc->left -= g_ddraw.width - clientrc.right;
                            break;
                        }
                        }
                    }

                    if (clientrc.bottom < g_ddraw.height)
                    {
                        switch (wParam)
                        {
                        case WMSZ_BOTTOMLEFT:
                        case WMSZ_BOTTOMRIGHT:
                        case WMSZ_BOTTOM:
                        case WMSZ_RIGHT:
                        case WMSZ_LEFT:
                        {
                            windowrc->bottom += g_ddraw.height - clientrc.bottom;
                            break;
                        }
                        case WMSZ_TOPLEFT:
                        case WMSZ_TOPRIGHT:
                        case WMSZ_TOP:
                        {
                            windowrc->top -= g_ddraw.height - clientrc.bottom;
                            break;
                        }
                        }
                    }
                }

                /* save new window position */
                if (CopyRect(&clientrc, windowrc) &&
                    util_unadjust_window_rect(
                        &clientrc, 
                        real_GetWindowLongA(hWnd, GWL_STYLE),
                        GetMenu(hWnd) != NULL,
                        real_GetWindowLongA(hWnd, GWL_EXSTYLE)))
                {
                    g_config.window_rect.left = clientrc.left;
                    g_config.window_rect.top = clientrc.top;
                    g_config.window_rect.right = clientrc.right - clientrc.left;
                    g_config.window_rect.bottom = clientrc.bottom - clientrc.top;
                }

                return TRUE;
            }
        }
        break;
    }
    case WM_SIZE:
    {
        if (g_config.windowed)
        {
            WORD width = LOWORD(lParam);
            WORD height = HIWORD(lParam);

            if (wParam == SIZE_RESTORED)
            {
                /* macOS maximize hack */
                if (in_size_move && g_ddraw.render.thread && IsMacOS())
                {
                    EnterCriticalSection(&g_ddraw.cs);
                    g_ddraw.render.run = FALSE;
                    ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
                    LeaveCriticalSection(&g_ddraw.cs);

                    WaitForSingleObject(g_ddraw.render.thread, INFINITE);
                    g_ddraw.render.thread = NULL;
                }

                if (in_size_move && !g_ddraw.render.thread)
                {
                    g_config.window_rect.right = width;
                    g_config.window_rect.bottom = height;
                }
                else if (!in_size_move && g_ddraw.render.thread && !g_config.fullscreen && IsLinux())
                {
                    if (width != g_ddraw.render.width || height != g_ddraw.render.height)
                    {
                        KillTimer(g_ddraw.hwnd, IDT_TIMER_LINUX_FIX_WINDOW_SIZE);

                        g_config.window_rect.right = width;
                        g_config.window_rect.bottom = height;

                        dd_SetDisplayMode(0, 0, 0, 0);

                        if (width < g_ddraw.width || height < g_ddraw.height)
                        {
                            /* Can't enforce minimum window size in linux because there is no WM_SIZING and 
                               WM_GETMINMAXINFO is ignored for whatever reasons */

                            SetTimer(g_ddraw.hwnd, IDT_TIMER_LINUX_FIX_WINDOW_SIZE, 1000, (TIMERPROC)NULL);
                        }
                    }
                }
            }
            else if (wParam == SIZE_MAXIMIZED)
            {
                if (!in_size_move && g_ddraw.render.thread && !g_config.fullscreen && IsLinux())
                {
                    if (width != g_ddraw.render.width || height != g_ddraw.render.height)
                    {
                        KillTimer(g_ddraw.hwnd, IDT_TIMER_LINUX_FIX_WINDOW_SIZE);

                        g_config.window_rect.right = width;
                        g_config.window_rect.bottom = height;

                        dd_SetDisplayMode(0, 0, 0, 0);

                        if (width < g_ddraw.width || height < g_ddraw.height)
                        {
                            /* Can't enforce minimum window size in linux because there is no WM_SIZING and
                               WM_GETMINMAXINFO is ignored for whatever reasons */

                            SetTimer(g_ddraw.hwnd, IDT_TIMER_LINUX_FIX_WINDOW_SIZE, 1000, (TIMERPROC)NULL);
                        }
                    }
                }
            }
        }

        if (g_ddraw.got_child_windows)
        {
            redraw_count = 2;
            RedrawWindow(hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }

        return real_DefWindowProcA(hWnd, uMsg, wParam, lParam); /* Carmageddon fix */
    }
    case WM_MOVE:
    {
        if (g_config.windowed)
        {
            int x = (int)(short)LOWORD(lParam);
            int y = (int)(short)HIWORD(lParam);

            if (x != -32000 && y != -32000)
            {
                util_update_bnet_pos(x, y);
            }

            if (in_size_move || (IsLinux() && !g_config.fullscreen && g_ddraw.render.thread))
            {
                if (x != -32000)
                    g_config.window_rect.left = x; /* -32000 = Exit/Minimize */

                if (y != -32000)
                    g_config.window_rect.top = y;
            }
        }

        if (g_ddraw.got_child_windows)
            RedrawWindow(hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);

        return real_DefWindowProcA(hWnd, uMsg, wParam, lParam); /* Carmageddon fix */
    }
    case WM_RESTORE_STYLE:
    {
        if (!IsWine()) /* hack: disable aero snap */
        {
            LONG style = real_GetWindowLongA(g_ddraw.hwnd, GWL_STYLE);

            if (!(style & WS_MAXIMIZEBOX))
            {
                real_SetWindowLongA(g_ddraw.hwnd, GWL_STYLE, style | WS_MAXIMIZEBOX);
            }
        }
        return 0;
    }
    case WM_CLOSE:
    {
        /* yrqol: another program asks the window to close (Task View, Task Manager's End task). Windows' default
           destroyed the window and left the game running without one. The game never sends this to itself: its own
           exit posts WM_DESTROY. */
        YRQoL_ExitLog("cnc-ddraw: window closed (WM_CLOSE)");
        YRQoL_AltF4();
        return 0;
    }
    case WM_SYSCOMMAND:
    {
        /* YR QoL: the system menu's Move and Size too (Shift + right-click on the taskbar button) */
        if (((wParam & ~0x0F) == SC_MOVE || (wParam & ~0x0F) == SC_SIZE) && YRQoL_InNetworkMatch())
            return 0;

        if ((wParam & ~0x0F) == SC_MOVE && !IsWine()) /* hack: disable aero snap */
        {
            LONG style = real_GetWindowLongA(g_ddraw.hwnd, GWL_STYLE);

            if ((style & WS_MAXIMIZEBOX))
            {
                real_SetWindowLongA(g_ddraw.hwnd, GWL_STYLE, style & ~WS_MAXIMIZEBOX);
                PostMessageA(g_ddraw.hwnd, WM_RESTORE_STYLE, 0, 0);
            }
        }

        if (wParam == SC_MAXIMIZE)
        {
            if (IsWine())
                return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);

            if (g_config.resizable)
            {
                util_toggle_maximize();
            }

            return 0;
        }

        if ((wParam & ~0x0F) == SC_CLOSE)
        {
            /* yrqol: closed from the taskbar (Close window, the thumbnail's X): the same way out as Alt+F4, so a
               network match is left first and the others don't wait for someone who isn't coming back.
               Not asked of GameHandlesClose: CnCNet-Spawner.dll sets it, and the game itself ignores SC_CLOSE. */
            YRQoL_ExitLog("cnc-ddraw: window closed (SC_CLOSE)");
            YRQoL_AltF4();
            return 0;
        }

        if (wParam == SC_KEYMENU && GetMenu(g_ddraw.hwnd) == NULL)
            return 0;

        if (!GameHandlesClose)
            return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);

        break;
    }
    case WM_WINDOWPOSCHANGING:
    {
        WINDOWPOS* pos = (WINDOWPOS*)lParam;

        /*
        dbg_dump_swp_flags(pos->flags);
        TRACE(
            "     hwndInsertAfter=%p, x=%d, y=%d, cx=%d, cy=%d\n",
            pos->hwndInsertAfter, pos->x, pos->y, pos->cx, pos->cy);
        */
        
        /* workaround for a bug where sometimes a background window steals the focus */
        if (g_mouse_locked)
        {
            if (pos->flags == SWP_NOMOVE + SWP_NOSIZE)
            {
                mouse_unlock();

                if (real_GetForegroundWindow() == g_ddraw.hwnd)
                    mouse_lock();
            }
        }
        break;
    }
    case WM_MOUSELEAVE:
    {
        //mouse_unlock();
        return 0;
    }
    case WM_ACTIVATE:
    {
        /* YR QoL background test mode: hand the foreground straight back to the window the person was using */
        if (g_vin.active && LOWORD(wParam) != WA_INACTIVE)
            vin_give_back((HWND)lParam);   /* not while the person is watching (vin_cbt_proc) */

        if (LOWORD(wParam) == WA_ACTIVE || LOWORD(wParam) == WA_CLICKACTIVE)
        {
            if (g_ddraw.got_child_windows)
                RedrawWindow(hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }

        if (LOWORD(wParam) == WA_INACTIVE)
        {
            if (g_config.windowed && !g_config.fullscreen && lParam && GetParent((HWND)lParam) == hWnd)
            {
                char class_name[MAX_PATH] = { 0 };
                GetClassNameA((HWND)lParam, class_name, sizeof(class_name) - 1);

                if (strcmp(class_name, "#32770") == 0) // dialog box
                {
                    mouse_unlock();

                    /*
                    // Center to main window
                    RECT rc_main = { 0 };
                    RECT rc_dialog = { 0 };
                    RECT rc = { 0 };

                    real_GetWindowRect(hWnd, &rc_main);
                    real_GetWindowRect((HWND)lParam, &rc_dialog);
                    CopyRect(&rc, &rc_main);

                    OffsetRect(&rc_dialog, -rc_dialog.left, -rc_dialog.top);
                    OffsetRect(&rc, -rc.left, -rc.top);
                    OffsetRect(&rc, -rc_dialog.right, -rc_dialog.bottom);

                    real_SetWindowPos(
                        (HWND)lParam,
                        HWND_TOP,
                        rc_main.left + (rc.right / 2),
                        rc_main.top + (rc.bottom / 2),
                        0, 0,
                        SWP_NOSIZE);
                     */
                }
            }
        }

        if (g_config.windowed || g_config.noactivateapp)
        {
            /* let it pass through once (Atrox) */
            static BOOL one_time;

            if (!one_time)
            {
                one_time = TRUE;

                if (LOWORD(wParam))
                    break;
            }

            return 0;
        }

        break;
    }
    case WM_ACTIVATEAPP:
    {
        if (wParam)
        {
            if (!g_config.windowed)
            {
                if (g_ddraw.renderer != d3d9_render_main || g_config.nonexclusive)
                {
                    ChangeDisplaySettings(&g_ddraw.render.mode, CDS_FULLSCREEN);
                    real_ShowWindow(g_ddraw.hwnd, SW_RESTORE);
                    mouse_lock();
                }
            }
            else if (g_config.fullscreen && real_GetForegroundWindow() == g_ddraw.hwnd)
            {
                mouse_lock();
            }

            ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
        }
        else
        {
            if (!g_config.windowed && !g_mouse_locked && g_config.noactivateapp && !g_config.devmode)
                return 0;

            mouse_unlock();

            if (IsWine() && g_ddraw.last_set_window_pos_tick + 500 > timeGetTime())
                return 0;

            if (!g_config.windowed)
            {
                if (g_ddraw.renderer != d3d9_render_main || g_config.nonexclusive)
                {
                    real_ShowWindow(g_ddraw.hwnd, SW_MINIMIZE);
                    ChangeDisplaySettings(NULL, g_ddraw.bnet_active ? CDS_FULLSCREEN : 0);
                }
            }
        }

        if (wParam && g_config.fix_alt_key_stuck)
        {
            INPUT ip;
            memset(&ip, 0, sizeof(ip));

            ip.type = INPUT_KEYBOARD;
            ip.ki.wVk = VK_MENU;
            ip.ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &ip, sizeof(ip));

            if (g_dinput_hook_active)
            {
                ip.type = INPUT_KEYBOARD;
                ip.ki.wScan = 56; // LeftAlt
                ip.ki.dwFlags = KEYEVENTF_KEYUP | KEYEVENTF_SCANCODE;
                SendInput(1, &ip, sizeof(ip));
            }
        }

        if (g_config.windowed || g_config.noactivateapp)
        {
            /* let it pass through once (tiberian sun / ClueFinders) */
            static BOOL one_time;
        
            if (!one_time)
            {
                one_time = TRUE;

                if (wParam)
                    break;
            }
            
            if (wParam && g_ddraw.alt_key_down && !g_config.fix_alt_key_stuck)
            {
                PostMessageA(g_ddraw.hwnd, WM_SYSKEYUP, VK_MENU, 0);
                g_ddraw.alt_key_down = FALSE;
            }

            return 0;
        }
        break;
    }
    case WM_AUTORENDERER:
    {
        mouse_unlock();
        real_SetWindowPos(g_ddraw.hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        real_SetWindowPos(g_ddraw.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        mouse_lock();
        return 0;
    }
    case WM_TOGGLE_FULLSCREEN:
    {
        if (!g_config.fullscreen || g_config.toggle_upscaled || (g_config.windowed && g_config.toggle_borderless))
        {
            /* Check if we are fullscreen/borderless already */
            if (wParam == CNC_DDRAW_SET_FULLSCREEN && (!g_config.windowed || g_config.fullscreen))
                return 0;

            /* Check if we are windowed already */
            if (wParam == CNC_DDRAW_SET_WINDOWED && g_config.windowed && !g_config.fullscreen)
                return 0;

            util_toggle_fullscreen();
        }

        return 0;
    }
    case WM_TOGGLE_MAXIMIZE:
    {
        if (g_config.resizable)
        {
            util_toggle_maximize();
        }

        return 0;
    }
    case WM_NCLBUTTONDBLCLK:
    {
        if (g_config.resizable)
        {
            util_toggle_maximize();
        }

        return 0;
    }
    case WM_SYSKEYDOWN:
    {
        break;
    }
    case WM_SYSKEYUP:
    {
        if (wParam == VK_TAB || (wParam && wParam == g_config.hotkeys.toggle_fullscreen))
        {
            return real_DefWindowProcA(hWnd, uMsg, wParam, lParam);
        }

        break;
    }
    case WM_KEYDOWN:
    {
        break;
    }
    case WM_KEYUP:
    {
        break;
    }
    /* button up messages reactivate cursor lock */
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    /* YR QoL: so does pressing the middle button, so a middle-drag pan works without a click first (windowed mode) */
    case WM_MBUTTONDOWN:
    {
        if (!g_config.devmode && !g_mouse_locked && !g_vin.active)
        {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);

            if (x > g_ddraw.render.viewport.x + g_ddraw.render.viewport.width ||
                x < g_ddraw.render.viewport.x ||
                y > g_ddraw.render.viewport.y + g_ddraw.render.viewport.height ||
                y < g_ddraw.render.viewport.y)
            {
                x = g_ddraw.width / 2;
                y = g_ddraw.height / 2;
            }
            else
            {
                x = (DWORD)((x - g_ddraw.render.viewport.x) * g_ddraw.mouse.unscale_x);
                y = (DWORD)((y - g_ddraw.render.viewport.y) * g_ddraw.mouse.unscale_y);
            }

            x = min(x, g_ddraw.width - 1);
            y = min(y, g_ddraw.height - 1);

            InterlockedExchange((LONG*)&g_ddraw.cursor.x, x);
            InterlockedExchange((LONG*)&g_ddraw.cursor.y, y);

            mouse_lock();
            return 0;
        }
        /* fall through for lParam */
    }
    /* down messages are ignored if we have no cursor lock */
    case WM_XBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHOVER:
    case WM_LBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MOUSEMOVE:
    {
        /* YR QoL background test mode: only the virtual mouse (vin_mouse) reaches the game, in game pixels */
        if (g_vin.active)
        {
            if (!(LOWORD(wParam) & VIN_MARK))
                return 0;

            wParam &= ~(WPARAM)VIN_MARK;
        }

        if (uMsg == WM_MOUSEMOVE)
            mouse_keep_locked(lParam);

        /* YR QoL: in menus the wheel scrolls the list under the cursor (the cursor isn't locked there) */
        if (uMsg == WM_MOUSEWHEEL && g_config.fixchilds == FIX_CHILDS_REMAP_INPUT && util_menu_wheel(wParam))
            return 0;

        if (!g_config.devmode && !g_mouse_locked && !g_vin.active)
        {
            return 0;
        }

        if (uMsg == WM_MOUSEWHEEL && !g_vin.active)
        {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            real_ScreenToClient(g_ddraw.hwnd, &pt);
            lParam = MAKELPARAM(pt.x, pt.y);
        }

        int x = max(GET_X_LPARAM(lParam) - g_ddraw.mouse.x_adjust, 0);
        int y = max(GET_Y_LPARAM(lParam) - g_ddraw.mouse.y_adjust, 0);

        if (g_config.adjmouse)
        {
            x = (DWORD)(roundf(x * g_ddraw.mouse.unscale_x));
            y = (DWORD)(roundf(y * g_ddraw.mouse.unscale_y));
        }

        if (g_vin.active)
        {
            x = GET_X_LPARAM(lParam);
            y = GET_Y_LPARAM(lParam);
        }

        x = min(x, g_ddraw.width - 1);
        y = min(y, g_ddraw.height - 1);

        util_hud_remap(&x, &y);
        InterlockedExchange((LONG*)&g_ddraw.cursor.x, x);
        InterlockedExchange((LONG*)&g_ddraw.cursor.y, y);

        lParam = MAKELPARAM(x, y);

        /* YR QoL: a click on an upscaled dialog goes to the real control under it */
        if (g_config.fixchilds == FIX_CHILDS_REMAP_INPUT && util_forward_child_input(uMsg, wParam, x, y))
            return 0;

        break;
    }
    case WM_PARENTNOTIFY:
    {
        switch (LOWORD(wParam))
        {
        case WM_DESTROY: /* Workaround for invisible menu on Load/Save/Delete in Tiberian Sun */
            redraw_count = 2;
            break;
        case WM_LBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_XBUTTONDOWN:
        {
            if (!g_config.devmode && !g_mouse_locked && !g_vin.active)
            {
                int x = GET_X_LPARAM(lParam);
                int y = GET_Y_LPARAM(lParam);

                if (x > g_ddraw.render.viewport.x + g_ddraw.render.viewport.width ||
                    x < g_ddraw.render.viewport.x ||
                    y > g_ddraw.render.viewport.y + g_ddraw.render.viewport.height ||
                    y < g_ddraw.render.viewport.y)
                {
                    x = g_ddraw.width / 2;
                    y = g_ddraw.height / 2;
                }
                else
                {
                    x = (DWORD)((x - g_ddraw.render.viewport.x) * g_ddraw.mouse.unscale_x);
                    y = (DWORD)((y - g_ddraw.render.viewport.y) * g_ddraw.mouse.unscale_y);
                }

                x = min(x, g_ddraw.width - 1);
                y = min(y, g_ddraw.height - 1);

                InterlockedExchange((LONG*)&g_ddraw.cursor.x, x);
                InterlockedExchange((LONG*)&g_ddraw.cursor.y, y);

                mouse_lock();
            }
            break;
        }
        }
        break;
    }
    case WM_PAINT:
    {
        if (redraw_count > 0)
        {
            redraw_count--;
            RedrawWindow(hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }

        if (g_ddraw.primary)
        {
            ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
        }

        break;
    }
    case WM_ERASEBKGND:
    {
        if (g_ddraw.primary && (g_ddraw.render.viewport.x != 0 || g_ddraw.render.viewport.y != 0))
        {
            InterlockedExchange(&g_ddraw.render.clear_screen, TRUE);
            ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
        }
        break;
    }
    }

    return CallWindowProcA(g_ddraw.wndproc, hWnd, uMsg, wParam, lParam);
}
