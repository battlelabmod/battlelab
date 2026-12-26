#include <windows.h>
#include <intrin.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <math.h>
#include "ddraw.h"
#include "debug.h"
#include "dd.h"
#include "ddsurface.h"
#include "hook.h"
#include "mouse.h"
#include "render_d3d9.h"
#include "utils.h"
#include "wndproc.h"
#include "config.h"
#include "versionhelpers.h"


/*
    The following code is licensed under the MIT license:
    DetourEnumerateModules
    Copyright (c) Microsoft Corporation
    https://github.com/microsoft/Detours
*/
#define MM_ALLOCATION_GRANULARITY 0x10000

HMODULE WINAPI util_enumerate_modules(_In_opt_ HMODULE hModuleLast)
{
    PBYTE pbLast = (PBYTE)hModuleLast + MM_ALLOCATION_GRANULARITY;

    MEMORY_BASIC_INFORMATION mbi;
    ZeroMemory(&mbi, sizeof(mbi));

    // Find the next memory region that contains a mapped PE image.
    //
    for (;; pbLast = (PBYTE)mbi.BaseAddress + mbi.RegionSize) {
        if (VirtualQuery(pbLast, &mbi, sizeof(mbi)) <= 0) {
            break;
        }

        // Skip uncommitted regions and guard pages.
        //
        if ((mbi.State != MEM_COMMIT) ||
            ((mbi.Protect & 0xff) == PAGE_NOACCESS) ||
            (mbi.Protect & PAGE_GUARD)) {
            continue;
        }

        __try {
            PIMAGE_DOS_HEADER pDosHeader = (PIMAGE_DOS_HEADER)pbLast;
            if (pDosHeader->e_magic != IMAGE_DOS_SIGNATURE ||
                (DWORD)pDosHeader->e_lfanew > mbi.RegionSize ||
                (DWORD)pDosHeader->e_lfanew < sizeof(*pDosHeader)) {
                continue;
            }

            PIMAGE_NT_HEADERS pNtHeader = (PIMAGE_NT_HEADERS)((PBYTE)pDosHeader +
                pDosHeader->e_lfanew);
            if (pNtHeader->Signature != IMAGE_NT_SIGNATURE) {
                continue;
            }

            return (HMODULE)pDosHeader;
        }
#if defined(_MSC_VER)
#pragma prefast(suppress:28940, "A bad pointer means this probably isn't a PE header.")
#endif
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
            EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            continue;
        }
    }
    return NULL;
}

void util_pull_messages()
{
    if (g_config.fix_not_responding &&
        g_ddraw.hwnd &&
        g_ddraw.last_msg_pull_tick + 1000 < timeGetTime() &&
        GetCurrentThreadId() == g_ddraw.gui_thread_id &&
        !IsWine())
    {
        /* workaround for "Not Responding" window problem */
        //g_ddraw.last_msg_pull_tick = timeGetTime();
        MSG msg;
        if (real_PeekMessageA(&msg, g_ddraw.hwnd, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
}

DWORD util_get_timestamp(HMODULE mod)
{
    if (!mod || mod == INVALID_HANDLE_VALUE)
        return 0;

    PIMAGE_DOS_HEADER dos_header = (PIMAGE_DOS_HEADER)mod;
    if (dos_header->e_magic != IMAGE_DOS_SIGNATURE)
        return 0;

    PIMAGE_NT_HEADERS nt_headers = (PIMAGE_NT_HEADERS)((DWORD)dos_header + (DWORD)dos_header->e_lfanew);
    if (nt_headers->Signature != IMAGE_NT_SIGNATURE)
        return 0;

    return nt_headers->FileHeader.TimeDateStamp;
}

FARPROC util_get_iat_proc(HMODULE mod, char* module_name, char* function_name)
{
    if (!mod || mod == INVALID_HANDLE_VALUE)
        return NULL;

    __try
    {
        PIMAGE_DOS_HEADER dos_header = (PIMAGE_DOS_HEADER)mod;
        if (dos_header->e_magic != IMAGE_DOS_SIGNATURE)
            return NULL;

        PIMAGE_NT_HEADERS nt_headers = (PIMAGE_NT_HEADERS)((DWORD)mod + (DWORD)dos_header->e_lfanew);
        if (nt_headers->Signature != IMAGE_NT_SIGNATURE)
            return NULL;

        DWORD import_desc_rva = nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        if (!import_desc_rva)
            return NULL;

        PIMAGE_IMPORT_DESCRIPTOR import_desc = (PIMAGE_IMPORT_DESCRIPTOR)((DWORD)mod + import_desc_rva);

        while (import_desc->FirstThunk)
        {
            if (!import_desc->OriginalFirstThunk || !import_desc->Name)
            {
                import_desc++;
                continue;
            }

            char* imp_module_name = (char*)((DWORD)mod + import_desc->Name);

            if (_stricmp(imp_module_name, module_name) == 0)
            {
                PIMAGE_THUNK_DATA first_thunk = (void*)((DWORD)mod + import_desc->FirstThunk);
                PIMAGE_THUNK_DATA o_first_thunk = (void*)((DWORD)mod + import_desc->OriginalFirstThunk);

                while (first_thunk->u1.Function)
                {
                    if (!o_first_thunk->u1.AddressOfData)
                    {
                        first_thunk++;
                        o_first_thunk++;
                        continue;
                    }

                    PIMAGE_IMPORT_BY_NAME import = (void*)((DWORD)mod + o_first_thunk->u1.AddressOfData);

                    if ((o_first_thunk->u1.Ordinal & IMAGE_ORDINAL_FLAG) == 0)
                    {
#if defined(__GNUC__)
                        if (util_is_bad_read_ptr((void*)import->Name))
                            continue;
#endif

                        if (strcmp((const char*)import->Name, function_name) == 0 && first_thunk->u1.Function)
                        {
                            return (FARPROC)first_thunk->u1.Function;
                        }
                    }

                    first_thunk++;
                    o_first_thunk++;
                }
            }

            import_desc++;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    return NULL;
}

BOOL util_caller_is_ddraw_wrapper(void* return_address)
{
    BOOL (WINAPI *getModuleHandleExA)(DWORD, LPCSTR, HMODULE*) = 
        (void*)real_GetProcAddress(real_LoadLibraryA("Kernel32.dll"), "GetModuleHandleExA");

    if (!getModuleHandleExA)
        return FALSE;

    void* directDrawCreate = (void*)util_get_iat_proc(GetModuleHandleA(NULL), "ddraw.dll", "DirectDrawCreate");
    void* directDrawCreateEx = (void*)util_get_iat_proc(GetModuleHandleA(NULL), "ddraw.dll", "DirectDrawCreateEx");

    TRACE("%s directDrawCreate = %p, directDrawCreateEx = %p\n", __FUNCTION__, directDrawCreate, directDrawCreateEx);

    HMODULE mod = NULL;
    DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;

    HMODULE D3dHook_dll = GetModuleHandleA("D3dHook.dll");
    if (D3dHook_dll)
    {
        if ((getModuleHandleExA(flags, return_address, &mod) && mod == D3dHook_dll) ||
            (getModuleHandleExA(flags, directDrawCreate, &mod) && mod == D3dHook_dll) ||
            (getModuleHandleExA(flags, directDrawCreateEx, &mod) && mod == D3dHook_dll))
        {
            MessageBoxA(
                NULL,
                "Error: You cannot combine cnc-ddraw with other DirectDraw wrappers. \n\n"
                    "Please disable D3DWindower and then try to start the game again.",
                "Conflicting DirectDraw wrapper detected - cnc-ddraw",
                MB_OK | MB_TOPMOST);

            return TRUE;
        }
    }

    HMODULE wndmode_dll = GetModuleHandleA("wndmode.dll");
    if (wndmode_dll)
    {
        if ((getModuleHandleExA(flags, return_address, &mod) && mod == wndmode_dll) ||
            (getModuleHandleExA(flags, directDrawCreate, &mod) && mod == wndmode_dll) ||
            (getModuleHandleExA(flags, directDrawCreateEx, &mod) && mod == wndmode_dll))
        {
            MessageBoxA(
                NULL,
                "Error: You cannot combine cnc-ddraw with other DirectDraw wrappers. \n\n"
                    "Please remove/disable wndmode.dll and then try to start the game again.",
                "Conflicting DirectDraw wrapper detected - cnc-ddraw",
                MB_OK | MB_TOPMOST);

            return TRUE;
        }
    }

    HMODULE windmode_dll = GetModuleHandleA("windmode.dll");
    if (windmode_dll)
    {
        if ((getModuleHandleExA(flags, return_address, &mod) && mod == windmode_dll) ||
            (getModuleHandleExA(flags, directDrawCreate, &mod) && mod == windmode_dll) ||
            (getModuleHandleExA(flags, directDrawCreateEx, &mod) && mod == windmode_dll))
        {
            MessageBoxA(
                NULL,
                "Error: You cannot combine cnc-ddraw with other DirectDraw wrappers. \n\n"
                    "Please remove/disable windmode.dll and then try to start the game again.",
                "Conflicting DirectDraw wrapper detected - cnc-ddraw",
                MB_OK | MB_TOPMOST);

            return TRUE;
        }
    }

    HMODULE dxwnd_dll = GetModuleHandleA("dxwnd.dll");
    if (dxwnd_dll)
    {
        if ((getModuleHandleExA(flags, return_address, &mod) && mod == dxwnd_dll) ||
            (getModuleHandleExA(flags, directDrawCreate, &mod) && mod == dxwnd_dll) ||
            (getModuleHandleExA(flags, directDrawCreateEx, &mod) && mod == dxwnd_dll))
        {
            MessageBoxA(
                NULL,
                "Error: You cannot combine cnc-ddraw with other DirectDraw wrappers. \n\n"
                    "Please disable DxWnd and then try to start the game again.",
                "Conflicting DirectDraw wrapper detected - cnc-ddraw",
                MB_OK | MB_TOPMOST);

            return TRUE;
        }
    }

    HMODULE age_dll = GetModuleHandleA("age.dll");
    if (age_dll)
    {
        if ((getModuleHandleExA(flags, return_address, &mod) && mod == age_dll) ||
            (getModuleHandleExA(flags, directDrawCreate, &mod) && mod == age_dll) ||
            (getModuleHandleExA(flags, directDrawCreateEx, &mod) && mod == age_dll))
        {
            HKEY hkey;
            LONG status =
                RegOpenKeyExA(HKEY_CURRENT_USER, "SOFTWARE\\Voobly\\Voobly\\game\\13", 0L, KEY_READ, &hkey);

            if (status == ERROR_SUCCESS)
            {
                char windowed[256] = { 0 };
                DWORD size = sizeof(windowed);
                RegQueryValueExA(hkey, "windowmode", NULL, NULL, (PVOID)&windowed, &size);
                RegCloseKey(hkey);

                if (tolower(windowed[0]) == 't')
                {
                    MessageBoxA(
                        NULL,
                        "Error: You cannot combine cnc-ddraw with other DirectDraw wrappers. \n\n"
                            "Please disable the other wrapper by clicking in the game room on the very top "
                            "on 'Game', now select 'DirectX' and disable 'Start in Window-Mode'.",
                        "Conflicting DirectDraw wrapper detected - cnc-ddraw",
                        MB_OK | MB_TOPMOST);

                    return TRUE;
                }
            }
        }
    }

    return FALSE;
}

BOOL util_is_bad_read_ptr(void* p)
{
    MEMORY_BASIC_INFORMATION mbi = { 0 };
    if (VirtualQuery(p, &mbi, sizeof(mbi)))
    {
        DWORD mask = (
            PAGE_READONLY |
            PAGE_READWRITE |
            PAGE_WRITECOPY |
            PAGE_EXECUTE_READ |
            PAGE_EXECUTE_READWRITE |
            PAGE_EXECUTE_WRITECOPY);

        BOOL b = !(mbi.Protect & mask);

        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
            b = TRUE;

        return b;
    }

    return TRUE;
}

BOOL util_is_minimized(HWND hwnd)
{
    RECT rc = { 0 };

    return IsIconic(hwnd) || (real_GetClientRect(hwnd, &rc) && (rc.right - rc.left == 0 || rc.bottom - rc.top == 0));
}

BOOL util_in_foreground()
{
    DWORD process_id = 0;

    return GetWindowThreadProcessId(real_GetForegroundWindow(), &process_id) && process_id == GetCurrentProcessId();
}

BOOL util_is_avx_supported()
{
    const DWORD XMM_STATE_BIT = 1 << 1;
    const DWORD YMM_STATE_BIT = 1 << 2;
    const DWORD OS_AVX_BITS = XMM_STATE_BIT | YMM_STATE_BIT;

    const DWORD AVX_BIT = 1 << 28;
    const DWORD OSXSAVE_BIT = 1 << 27;
    const DWORD XSAVE_BIT = 1 << 26;
    const DWORD CPU_AVX_BITS = AVX_BIT | OSXSAVE_BIT | XSAVE_BIT;

    BOOL result = FALSE;

    __try
    {
        int info[4] = { 0 };
        __cpuid(info, 0);

        if (info[0] >= 1)
        {
            __cpuid(info, 1);

            if ((info[2] & CPU_AVX_BITS) == CPU_AVX_BITS)
            {
                unsigned int xcr0 = 0;

#ifdef _MSC_VER
                xcr0 = (unsigned int)_xgetbv(_XCR_XFEATURE_ENABLED_MASK);
#elif __AVX__
                __asm__("xgetbv" : "=a" (xcr0) : "c" (0) : "%edx");
#endif

                result = (xcr0 & OS_AVX_BITS) == OS_AVX_BITS;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    return result;
}

void util_limit_game_ticks()
{
    if (GetCurrentThreadId() != g_ddraw.gui_thread_id)
        return;

    /*
    static void (WINAPI * getSystemTimePreciseAsFileTime)(LPFILETIME);

    if (!getSystemTimePreciseAsFileTime)
    {
        getSystemTimePreciseAsFileTime = GetProcAddress(LoadLibraryA("Kernel32.dll"), "GetSystemTimePreciseAsFileTime");

        //if (!getSystemTimePreciseAsFileTime)
        //    getSystemTimePreciseAsFileTime = GetSystemTimeAsFileTime;
    }


    if (1)
    {
        FILETIME ft = { 0 };
        getSystemTimePreciseAsFileTime(&ft);

        if (CompareFileTime((FILETIME*)&g_ddraw.ticks_limiter.due_time, &ft) == -1)
        {
            memcpy(&g_ddraw.ticks_limiter.due_time, &ft, sizeof(LARGE_INTEGER));
        }
        else
        {
            while (TRUE)
            {
                getSystemTimePreciseAsFileTime(&ft);
                if (CompareFileTime((FILETIME*)&g_ddraw.ticks_limiter.due_time, &ft) <= 0)
                    break;
            }
        }

        g_ddraw.ticks_limiter.due_time.QuadPart += g_ddraw.ticks_limiter.tick_length_ns;
    }
    else */
    if (g_ddraw.ticks_limiter.htimer)
    {
        FILETIME ft = { 0 };
        GetSystemTimeAsFileTime(&ft);

        if (CompareFileTime((FILETIME*)&g_ddraw.ticks_limiter.due_time, &ft) == -1)
        {
            memcpy(&g_ddraw.ticks_limiter.due_time, &ft, sizeof(LARGE_INTEGER));
        }
        else
        {
            WaitForSingleObject(g_ddraw.ticks_limiter.htimer, g_ddraw.ticks_limiter.tick_length * 2);
        }

        g_ddraw.ticks_limiter.due_time.QuadPart += g_ddraw.ticks_limiter.tick_length_ns;
        SetWaitableTimer(g_ddraw.ticks_limiter.htimer, &g_ddraw.ticks_limiter.due_time, 0, NULL, NULL, FALSE);
    }
    else
    {
        static DWORD next_game_tick;

        if (!next_game_tick)
        {
            next_game_tick = timeGetTime();
            return;
        }

        next_game_tick += g_ddraw.ticks_limiter.tick_length;
        DWORD tick_count = timeGetTime();

        int sleep_time = next_game_tick - tick_count;

        if (sleep_time <= 0 || sleep_time > g_ddraw.ticks_limiter.tick_length)
        {
            next_game_tick = tick_count;
        }
        else
        {
            Sleep(sleep_time);
        }
    }
}

void util_update_bnet_pos(int new_x, int new_y)
{
    static int old_x = -32000;
    static int old_y = -32000;

    if (old_x == -32000 || old_y == -32000 || !g_ddraw.bnet_active)
    {
        old_x = new_x;
        old_y = new_y;
        return;
    }

    POINT pt = { 0, 0 };
    real_ClientToScreen(g_ddraw.hwnd, &pt);

    RECT mainrc;
    SetRect(&mainrc, pt.x, pt.y, pt.x + g_ddraw.width, pt.y + g_ddraw.height);

    int adj_y = 0;
    int adj_x = 0;

    HWND hwnd = FindWindowEx(HWND_DESKTOP, NULL, "SDlgDialog", NULL);

    while (hwnd != NULL)
    {
        RECT rc;
        real_GetWindowRect(hwnd, &rc);

        OffsetRect(&rc, new_x - old_x, new_y - old_y);

        real_SetWindowPos(
            hwnd,
            0,
            rc.left,
            rc.top,
            0,
            0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

        if (rc.bottom - rc.top <= g_ddraw.height)
        {
            if (rc.bottom > mainrc.bottom && abs(mainrc.bottom - rc.bottom) > abs(adj_y))
            {
                adj_y = mainrc.bottom - rc.bottom;
            }
            else if (rc.top < mainrc.top && abs(mainrc.top - rc.top) > abs(adj_y))
            {
                adj_y = mainrc.top - rc.top;
            }
        }

        if (rc.right - rc.left <= g_ddraw.width)
        {
            if (rc.right > mainrc.right && abs(mainrc.right - rc.right) > abs(adj_x))
            {
                adj_x = mainrc.right - rc.right;
            }
            else if (rc.left < mainrc.left && abs(mainrc.left - rc.left) > abs(adj_x))
            {
                adj_x = mainrc.left - rc.left;
            }
        }

        hwnd = FindWindowEx(HWND_DESKTOP, hwnd, "SDlgDialog", NULL);
    }

    if (adj_x || adj_y)
    {
        HWND hwnd = FindWindowEx(HWND_DESKTOP, NULL, "SDlgDialog", NULL);

        while (hwnd != NULL)
        {
            RECT rc;
            real_GetWindowRect(hwnd, &rc);

            OffsetRect(&rc, adj_x, adj_y);

            real_SetWindowPos(
                hwnd,
                0,
                rc.left,
                rc.top,
                0,
                0,
                SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

            hwnd = FindWindowEx(HWND_DESKTOP, hwnd, "SDlgDialog", NULL);
        }
    }

    old_x = new_x;
    old_y = new_y;
}

BOOL util_get_lowest_resolution(
    float ratio,
    SIZE* out_res,
    DWORD min_width,
    DWORD min_height,
    DWORD max_width,
    DWORD max_height)
{
    BOOL result = FALSE;
    int org_ratio = (int)((ratio + 0.005f) * 100);
    SIZE lowest = { .cx = max_width + 1, .cy = max_height + 1 };
    DWORD i = 0;
    DEVMODE m;
    memset(&m, 0, sizeof(DEVMODE));
    m.dmSize = sizeof(DEVMODE);

    while (real_EnumDisplaySettingsA(NULL, i, &m))
    {
        if (m.dmPelsWidth >= min_width &&
            m.dmPelsHeight >= min_height &&
            m.dmPelsWidth <= max_width &&
            m.dmPelsHeight <= max_height &&
            m.dmPelsWidth <= lowest.cx &&
            m.dmPelsHeight <= lowest.cy)
        {
            int res_ratio = (int)((((float)m.dmPelsWidth / m.dmPelsHeight) + 0.005f) * 100);

            if (abs(res_ratio - org_ratio) <= 5)
            {
                result = TRUE;
                out_res->cx = lowest.cx = m.dmPelsWidth;
                out_res->cy = lowest.cy = m.dmPelsHeight;
            }
        }

        memset(&m, 0, sizeof(DEVMODE));
        m.dmSize = sizeof(DEVMODE);
        i++;
    }

    return result;
}

void util_toggle_maximize()
{
    if (!g_config.resizable || !g_config.windowed || g_config.fullscreen || !g_ddraw.width)
        return;

    /* Do not allow cnc-ddraw maximize while macOS maximize is active */
    if (IsMacOS() && !g_config.window_rect.left && !g_config.window_rect.top)
        return;

    RECT client_rc;
    RECT dst_rc;

    LONG style = real_GetWindowLongA(g_ddraw.hwnd, GWL_STYLE);
    LONG exstyle = real_GetWindowLongA(g_ddraw.hwnd, GWL_EXSTYLE);
    BOOL got_menu = GetMenu(g_ddraw.hwnd) != NULL;

    if (real_GetClientRect(g_ddraw.hwnd, &client_rc) && SystemParametersInfo(SPI_GETWORKAREA, 0, &dst_rc, 0))
    {
        int width = (dst_rc.right - dst_rc.left);
        int height = (dst_rc.bottom - dst_rc.top);
        int x = dst_rc.left;
        int y = dst_rc.top;

        if (client_rc.right != g_ddraw.width || client_rc.bottom != g_ddraw.height)
        {
            dst_rc.left = 0;
            dst_rc.top = 0;
            dst_rc.right = g_ddraw.width;
            dst_rc.bottom = g_ddraw.height;

            AdjustWindowRectEx(&dst_rc, style, got_menu, exstyle);
        }
        else if (g_config.boxing)
        {
            dst_rc.left = 0;
            dst_rc.top = 0;
            dst_rc.right = g_ddraw.width;
            dst_rc.bottom = g_ddraw.height;

            for (int i = 20; i-- > 1;)
            {
                if (width >= g_ddraw.width * i && height - 20 >= g_ddraw.height * i)
                {
                    dst_rc.right = g_ddraw.width * i;
                    dst_rc.bottom = g_ddraw.height * i;
                    break;
                }
            }

            AdjustWindowRectEx(&dst_rc, style, got_menu, exstyle);
        }
        else if (g_config.maintas)
        {
            util_unadjust_window_rect(&dst_rc, style, got_menu, exstyle);

            int w = dst_rc.right - dst_rc.left;
            int h = dst_rc.bottom - dst_rc.top;

            double dst_ar;
            double src_ar = (double)h / w;

            if (g_config.aspect_ratio[0])
            {
                char* e = &g_config.aspect_ratio[0];

                DWORD cx = strtoul(e, &e, 0);
                DWORD cy = strtoul(e + 1, &e, 0);

                dst_ar = (double)cy / cx;
            }
            else
            {
                dst_ar = (double)g_ddraw.height / g_ddraw.width;
            }

            dst_rc.top = 0;
            dst_rc.left = 0;
            dst_rc.right = w;
            dst_rc.bottom = (LONG)round(dst_ar * w);

            if (src_ar < dst_ar)
            {
                dst_rc.right = (LONG)round(((double)dst_rc.right / dst_rc.bottom) * h);
                dst_rc.bottom = h;
            }

            AdjustWindowRectEx(&dst_rc, style, got_menu, exstyle);
        }

        RECT pos_rc;
        pos_rc.left = (width / 2) - ((dst_rc.right - dst_rc.left) / 2) + x;
        pos_rc.top = (height / 2) - ((dst_rc.bottom - dst_rc.top) / 2) + y;
        pos_rc.right = (dst_rc.right - dst_rc.left);
        pos_rc.bottom = (dst_rc.bottom - dst_rc.top);

        util_unadjust_window_rect(&pos_rc, style, got_menu, exstyle);
        util_unadjust_window_rect(&dst_rc, style, got_menu, exstyle);

        util_set_window_rect(
            pos_rc.left,
            pos_rc.top,
            dst_rc.right - dst_rc.left,
            dst_rc.bottom - dst_rc.top,
            0);
    }
}

void util_toggle_fullscreen()
{
    /* Disable ALT+ENTER on battle.net */
    if (g_ddraw.bnet_active || !g_ddraw.width)
        return;

    /* Do not allow ALT+ENTER while macOS maximize is active */
    if (IsMacOS() && !g_config.window_rect.left && !g_config.window_rect.top)
        return;

    if (g_config.toggle_borderless && g_config.windowed)
    {
        if (!g_config.fullscreen)
        {
            mouse_unlock();

            g_config.upscaled_state = g_config.fullscreen = TRUE;
            dd_SetDisplayMode(0, 0, 0, 0);

            mouse_lock();
        }
        else
        {
            mouse_unlock();

            g_config.upscaled_state = g_config.fullscreen = FALSE;
            dd_SetDisplayMode(0, 0, 0, 0);

            //mouse_lock();
        }
    }
    else 
    {
        if (g_config.windowed)
        {
            mouse_unlock();

            if (g_config.toggle_upscaled)
            {
                g_config.upscaled_state = g_config.fullscreen = TRUE;
            }

            g_config.window_state = g_config.windowed = FALSE;
            dd_SetDisplayMode(0, 0, 0, SDM_LEAVE_WINDOWED);
            util_update_bnet_pos(0, 0);

            mouse_lock();
        }
        else
        {
            mouse_unlock();

            if (g_config.toggle_upscaled)
            {
                g_config.upscaled_state = g_config.fullscreen = FALSE;
            }

            g_config.window_state = g_config.windowed = TRUE;

            if (g_ddraw.renderer == d3d9_render_main && !g_config.nonexclusive)
            {
                d3d9_reset(g_config.windowed);
            }
            else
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

                ChangeDisplaySettings(NULL, g_ddraw.bnet_active ? CDS_FULLSCREEN : 0);
            }

            dd_SetDisplayMode(0, 0, 0, SDM_LEAVE_FULLSCREEN);
            //mouse_lock();
        }
    }
}

BOOL util_unadjust_window_rect(LPRECT prc, DWORD dwStyle, BOOL fMenu, DWORD dwExStyle)
{
    RECT rc;
    SetRectEmpty(&rc);

    BOOL fRc = AdjustWindowRectEx(&rc, dwStyle, fMenu, dwExStyle);

    if (fRc)
    {
        prc->left -= rc.left;
        prc->top -= rc.top;
        prc->right -= rc.right;
        prc->bottom -= rc.bottom;
    }

    return fRc;
}

void util_set_window_rect(int x, int y, int width, int height, UINT flags)
{
    if (g_config.windowed)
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

        if ((flags & SWP_NOMOVE) == 0)
        {
            g_config.window_rect.left = x;
            g_config.window_rect.top = y;
        }

        if ((flags & SWP_NOSIZE) == 0)
        {
            g_config.window_rect.bottom = height;
            g_config.window_rect.right = width;
        }

        dd_SetDisplayMode(0, 0, 0, 0);
    }
}

/* YR QoL: fixchilds=5 (FIX_CHILDS_REMAP_INPUT).
 * Red Alert 2 / Yuri's Revenge build their menus from real Win32 dialogs laid out in game pixels. The game paints
 * them into the DirectDraw surface, so the picture upscales fine, but Windows hit-tests the unscaled dialog
 * windows, so clicks on the upscaled picture miss their buttons. Upstream gives up on upscaling while a child
 * window exists. Here every dialog and its controls answer WM_NCHITTEST with HTTRANSPARENT, so all mouse input
 * reaches the game window, where util_forward_child_input() re-sends it, in game pixels, to the control under the
 * cursor. Approach after robnadin/cnc-ddraw-ra2 (MIT). */

/* YR QoL: window properties by atom. A property named by a string is looked up in
 * the global atom table on every call, and these are read for every message a menu control gets (under Wine each
 * lookup is a wineserver round trip); the atom is added once and passed as MAKEINTATOM. The same global atom as the
 * string, so a property set one way is found the other. */
static LPCSTR util_prop_atom(volatile ATOM* atom, const char* name)
{
    if (!*atom)
        *atom = GlobalAddAtomA(name);

    return *atom ? (LPCSTR)(ULONG_PTR)(WORD)*atom : name;
}

static volatile ATOM g_qol_atom_prev_proc, g_qol_atom_slider, g_qol_atom_slider_ready;

#define QOL_PREV_PROC util_prop_atom(&g_qol_atom_prev_proc, "yrqol_prev_proc")

/* RA2's slider (its own msctls_trackbar32 handler, YRpp OwnerDraw.h SliderData) caches the thumb offset in pixels
 * whenever its position is set. Windows creates dialog controls from dialog units at the window's DPI, so on a
 * 175% screen the slider starts out ~1.9x as wide as the game later makes it, and the offset cached during
 * WM_INITDIALOG puts the thumb far right of the track. Setting the position again once the game has laid the
 * dialog out recomputes it. (DDrawCompat avoids this by accident: it shows the game dialogs at half their
 * physical size.)
 * The game lays some dialogs out a while after they appear (Options: Visual Details and Difficulty were still
 * wide 150 ms in), so the re-set also runs shortly after every resize or show of the slider, and once more as a
 * backstop a little later.
 * The slider is marked (QOL_SLIDER_PROP = 1) when it is subclassed, on the renderer thread; the timers start on
 * the first message it handles on the game's GUI thread (SetTimer needs the owning thread). A posted start
 * message alone was not enough: on the Skirmish screen it never arrived. */
#define QOL_SLIDER_FIX (WM_APP + 152)
#define QOL_SLIDER_TIMER 0x59514C
#define QOL_SLIDER_TIMER_LATE 0x59514D
#define QOL_SLIDER_PROP util_prop_atom(&g_qol_atom_slider, "yrqol_slider")
#define QOL_SLIDER_READY_PROP util_prop_atom(&g_qol_atom_slider_ready, "yrqol_slider_ready")
#define QOL_SLIDER_GETPOS 0x400
#define QOL_SLIDER_SETPOS 0x405

/* The real cursor position in game pixels, relative to hwnd's client area. */
static void util_game_cursor(HWND hwnd, POINT* pt)
{
    pt->x = pt->y = 0;

    if (g_vin.active)
    {
        pt->x = InterlockedExchangeAdd(&g_vin.x, 0);
        pt->y = InterlockedExchangeAdd(&g_vin.y, 0);
        real_MapWindowPoints(g_ddraw.hwnd, hwnd, pt, 1);
        return;
    }

    if (!real_GetCursorPos(pt) || !real_ScreenToClient(g_ddraw.hwnd, pt))
        return;

    if (g_ddraw.render.viewport.width > 0 && g_ddraw.render.viewport.height > 0)
    {
        pt->x = (LONG)((pt->x - g_ddraw.render.viewport.x) * ((float)g_ddraw.width / g_ddraw.render.viewport.width));
        pt->y = (LONG)((pt->y - g_ddraw.render.viewport.y) * ((float)g_ddraw.height / g_ddraw.render.viewport.height));
    }

    pt->x = max(0, min(pt->x, (LONG)g_ddraw.width - 1));
    pt->y = max(0, min(pt->y, (LONG)g_ddraw.height - 1));

    real_MapWindowPoints(g_ddraw.hwnd, hwnd, pt, 1);
}

static LRESULT CALLBACK util_remap_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    WNDPROC prev = (WNDPROC)GetPropA(hwnd, QOL_PREV_PROC);

    if (!prev)
        return DefWindowProcA(hwnd, msg, wparam, lparam);

    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;

    /* The wheel goes to the focused control: scroll the list the cursor is on instead. */
    if (msg == WM_MOUSEWHEEL && util_menu_wheel(wparam))
        return 0;

    /* Wait a moment: the game finishes laying the dialog out after this window is first seen. QOL_SLIDER_FIX only
     * counts for a window we marked as a slider; any other control gets the message as it came.
     * */
    if ((msg == QOL_SLIDER_FIX && GetPropA(hwnd, QOL_SLIDER_PROP)) || GetPropA(hwnd, QOL_SLIDER_PROP) == (HANDLE)1)
    {
        SetPropA(hwnd, QOL_SLIDER_PROP, (HANDLE)2);
        SetTimer(hwnd, QOL_SLIDER_TIMER, 150, NULL);
        SetTimer(hwnd, QOL_SLIDER_TIMER_LATE, 1000, NULL);

        if (msg == QOL_SLIDER_FIX)
            return 0;
    }

    /* Resized or shown by the game: re-set once it settles (SetTimer restarts a running timer). */
    if (GetPropA(hwnd, QOL_SLIDER_PROP) &&
        ((msg == WM_WINDOWPOSCHANGED && lparam &&
            (!(((WINDOWPOS*)lparam)->flags & SWP_NOSIZE) || (((WINDOWPOS*)lparam)->flags & SWP_SHOWWINDOW))) ||
        (msg == WM_SHOWWINDOW && wparam)))
    {
        RemovePropA(hwnd, QOL_SLIDER_READY_PROP);
        SetTimer(hwnd, QOL_SLIDER_TIMER, 60, NULL);
    }

    /* Don't paint the thumb until its offset has been re-set. Drawn at the stale offset it can land outside the
     * track, where a neighbouring static (the Game Speed value label) caches it in its saved background and puts it
     * back every time its text changes: a second thumb right of the track. */
    if (msg == WM_PAINT && GetPropA(hwnd, QOL_SLIDER_PROP) && !GetPropA(hwnd, QOL_SLIDER_READY_PROP))
    {
        ValidateRect(hwnd, NULL);
        return 0;
    }

    if (msg == WM_TIMER && (wparam == QOL_SLIDER_TIMER || wparam == QOL_SLIDER_TIMER_LATE))
    {
        KillTimer(hwnd, wparam);
        SetPropA(hwnd, QOL_SLIDER_READY_PROP, (HANDLE)1);

        /* Not while the player is dragging it. */
        if (GetCapture() == hwnd)
        {
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }

        LRESULT pos = CallWindowProcA(prev, hwnd, QOL_SLIDER_GETPOS, 0, 0);

        CallWindowProcA(prev, hwnd, QOL_SLIDER_SETPOS, TRUE, pos > 0 ? pos - 1 : pos + 1);
        CallWindowProcA(prev, hwnd, QOL_SLIDER_SETPOS, TRUE, pos);

        /* The thumb drawn at the old offset may sit outside the slider: repaint the whole dialog. */
        HWND dlg = GetParent(hwnd);
        RedrawWindow(dlg ? dlg : hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        return 0;
    }

    /* A control that captured the mouse (slider drag, list scroll) gets raw messages straight from Windows,
     * in unscaled screen space: convert them like everything else. */
    if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL && GetCapture() == hwnd)
    {
        POINT pt;
        util_game_cursor(hwnd, &pt);
        lparam = MAKELPARAM(pt.x, pt.y);
    }

    if (msg == WM_NCDESTROY)
    {
        real_SetWindowLongA(hwnd, GWL_WNDPROC, (LONG)prev);
        RemovePropA(hwnd, QOL_PREV_PROC);
        RemovePropA(hwnd, QOL_SLIDER_PROP);
        RemovePropA(hwnd, QOL_SLIDER_READY_PROP);
    }

    return CallWindowProcA(prev, hwnd, msg, wparam, lparam);
}

static BOOL CALLBACK util_remap_subclass(HWND hwnd, LPARAM lparam)
{
    if (GetPropA(hwnd, QOL_PREV_PROC))
        return TRUE;

    WNDPROC prev = (WNDPROC)real_GetWindowLongA(hwnd, GWL_WNDPROC);

    /* The property goes first so a message arriving mid-swap still finds the original procedure. */
    if (prev && prev != util_remap_proc && SetPropA(hwnd, QOL_PREV_PROC, (HANDLE)prev))
    {
        real_SetWindowLongA(hwnd, GWL_WNDPROC, (LONG)util_remap_proc);

        char class_name[32] = { 0 };
        GetClassNameA(hwnd, class_name, sizeof(class_name) - 1);

        /* Marked here, started on the game's GUI thread (this runs on the renderer); the posted message makes it
         * start even if the slider gets no other message for a while. */
        if (_strcmpi(class_name, "msctls_trackbar32") == 0)
        {
            SetPropA(hwnd, QOL_SLIDER_PROP, (HANDLE)1);
            PostMessageA(hwnd, QOL_SLIDER_FIX, 0, 0);
        }
    }

    return TRUE;
}

/* The game subclasses some controls itself after we did (the Skirmish sliders), which would cut util_remap_proc out
 * of the chain. fake_SetWindowLongA / fake_GetWindowLongA call these for windows we subclassed: the game's procedure
 * goes in behind ours (it becomes the "previous" one we call), and the game reads back the one it set. */
BOOL util_remap_get_proc(HWND hwnd, LONG* proc)
{
    HANDLE prev = GetPropA(hwnd, QOL_PREV_PROC);

    if (!prev)
        return FALSE;

    *proc = (LONG)prev;
    return TRUE;
}

BOOL util_remap_set_proc(HWND hwnd, LONG proc, LONG* old)
{
    HANDLE prev = GetPropA(hwnd, QOL_PREV_PROC);

    if (!prev || !proc || (WNDPROC)proc == util_remap_proc)
        return FALSE;

    *old = (LONG)prev;
    SetPropA(hwnd, QOL_PREV_PROC, (HANDLE)proc);
    return TRUE;
}

/* YR QoL: the mouse wheel scrolls the game's menu lists (Keyboard page, load/save, Skirmish lists, an open
 * drop-down such as the resolution list). The game ignores the wheel, and in menus it never reached a control here
 * (the cursor isn't locked there). Target: an open drop-down list first, else the list under the cursor, or the
 * list next to the scroll bar under it. Scrolls by WM_VSCROLL lines, which the game's list draws like its arrows. */
static BOOL CALLBACK util_find_dropdown(HWND hwnd, LPARAM lparam)
{
    char class_name[32] = { 0 };
    GetClassNameA(hwnd, class_name, sizeof(class_name) - 1);

    if (_strcmpi(class_name, "ComboLBox") == 0 && IsWindowVisible(hwnd))
    {
        *(HWND*)lparam = hwnd;
        return FALSE;
    }

    return TRUE;
}

static BOOL util_is_class(HWND hwnd, const char* name)
{
    char class_name[32] = { 0 };
    GetClassNameA(hwnd, class_name, sizeof(class_name) - 1);
    return _strcmpi(class_name, name) == 0;
}

/* The visible list box in parent nearest to rc (the scroll bar the cursor is on) that overlaps it vertically. */
static HWND util_list_beside(HWND parent, const RECT* rc)
{
    HWND best = NULL;
    LONG best_gap = 0x7FFFFFFF;

    for (HWND w = GetWindow(GetWindow(parent, GW_CHILD), GW_HWNDFIRST); w; w = GetWindow(w, GW_HWNDNEXT))
    {
        RECT r;

        if (!IsWindowVisible(w) || !util_is_class(w, "ListBox") || !real_GetWindowRect(w, &r))
            continue;

        if (r.bottom <= rc->top || r.top >= rc->bottom)
            continue;

        LONG gap = r.right <= rc->left ? rc->left - r.right : r.left >= rc->right ? r.left - rc->right : 0;

        if (gap < best_gap && gap < 64)
        {
            best_gap = gap;
            best = w;
        }
    }

    return best;
}

BOOL util_menu_wheel(WPARAM wparam)
{
    static int remainder;
    int delta = GET_WHEEL_DELTA_WPARAM(wparam);

    if (!g_ddraw.hwnd || !delta)
        return FALSE;

    HWND list = NULL;
    EnumThreadWindows(GetCurrentThreadId(), util_find_dropdown, (LPARAM)&list);

    if (!list)
    {
        POINT pt;
        util_game_cursor(g_ddraw.hwnd, &pt);
        HWND parent = g_ddraw.hwnd;

        for (int depth = 0; depth < 8 && !list; depth++)
        {
            HWND child = ChildWindowFromPointEx(parent, pt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);

            if (!child || child == parent)
                break;

            if (util_is_class(child, "ListBox") || util_is_class(child, "ComboLBox"))
            {
                list = child;
            }
            else if (util_is_class(child, "ScrollBar"))
            {
                RECT rc;

                if (real_GetWindowRect(child, &rc))
                    list = util_list_beside(parent, &rc);

                break;
            }

            real_MapWindowPoints(parent, child, &pt, 1);
            parent = child;
        }
    }

    /* An open game drop-down (Skirmish Side / Color ...) is a custom "ComboDropWin" with a real ScrollBar beside it
     * (both children of the dialog): scroll it the way its arrows do. */
    HWND drop_sb = NULL;

    if (!list)
    {
        POINT pt;
        util_game_cursor(g_ddraw.hwnd, &pt);

        for (HWND dlg = GetWindow(g_ddraw.hwnd, GW_CHILD); dlg && !drop_sb; dlg = GetWindow(dlg, GW_HWNDNEXT))
        {
            if (!IsWindowVisible(dlg))
                continue;

            for (HWND w = GetWindow(dlg, GW_CHILD); w; w = GetWindow(w, GW_HWNDNEXT))
            {
                RECT rc;

                if (!IsWindowVisible(w) || !util_is_class(w, "ComboDropWin") || !real_GetWindowRect(w, &rc))
                    continue;

                for (HWND s = GetWindow(dlg, GW_CHILD); s; s = GetWindow(s, GW_HWNDNEXT))
                {
                    RECT sr;

                    if (IsWindowVisible(s) && util_is_class(s, "ScrollBar") && real_GetWindowRect(s, &sr) &&
                        sr.top < rc.bottom && sr.bottom > rc.top && labs(sr.left - rc.right) < 8)
                    {
                        drop_sb = s;
                        break;
                    }
                }

                break;
            }
        }
    }

    if (!list && !drop_sb)
        return FALSE;

    /* 3 lines per notch (Windows' default); fine-grained wheels add up. */
    remainder += delta * 3;
    int lines = remainder / WHEEL_DELTA;
    remainder -= lines * WHEEL_DELTA;

    if (drop_sb)
    {
        /* The game's scroll bar ignores WM_VSCROLL; press its arrow (top or bottom end) once per line instead. */
        RECT sr;
        GetClientRect(drop_sb, &sr);
        int w = sr.right - sr.left, h = sr.bottom - sr.top;
        LPARAM at = MAKELPARAM(w / 2, lines > 0 ? min(w / 2, h / 2) : max(h - w / 2, h / 2));

        for (int i = 0; i < abs(lines); i++)
        {
            SendMessageA(drop_sb, WM_LBUTTONDOWN, MK_LBUTTON, at);
            SendMessageA(drop_sb, WM_LBUTTONUP, 0, at);
        }

        if (GetCapture() == drop_sb)
            ReleaseCapture();

        return TRUE;
    }

    /* The game's lists have no Windows scroll bar (their arrows are separate game controls), so WM_VSCROLL does
     * nothing: move the top row instead, which the game's list and its scroll bar follow. */
    if (lines)
    {
        LRESULT count = SendMessageA(list, LB_GETCOUNT, 0, 0);
        LRESULT top = SendMessageA(list, LB_GETTOPINDEX, 0, 0);

        if (count > 0 && top >= 0)
        {
            LRESULT want = top - lines;

            if (want < 0)
                want = 0;

            if (want > count - 1)
                want = count - 1;

            if (want != top)
            {
                SendMessageA(list, LB_SETTOPINDEX, (WPARAM)want, 0);
                InvalidateRect(list, NULL, FALSE);
            }
        }
    }

    return TRUE;
}

/* YR QoL: a double-click on a forwarded control. Real presses reach the game window,
 * whose class doesn't ask for double-clicks, so Windows sends it two plain presses and never WM_LBUTTONDBLCLK; the
 * control under them then never saw a double-click either (the friends list's double-click join made its click
 * sound and nothing else). Make it here as Windows would have for the control itself: a second press of the same
 * button on the same control, within the double-click time and close to the first, is a double-click when the
 * control's class asks for them (list boxes do). x, y: game pixels. Background input (vin_mouse) leaves forwarded
 * presses to this too, so the tests' double-clicks take the same path as a player's. */
static UINT util_child_dblclk(UINT msg, HWND target, int x, int y)
{
    static UINT last_msg;
    static HWND last_target;
    static DWORD last_tick;
    static int last_x, last_y;

    if (msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK)
    {
        last_msg = 0;
        return msg;
    }

    if (msg != WM_LBUTTONDOWN && msg != WM_RBUTTONDOWN && msg != WM_MBUTTONDOWN)
        return msg;

    DWORD now = GetTickCount();
    int tol_x = max(2, GetSystemMetrics(SM_CXDOUBLECLK) / 2);
    int tol_y = max(2, GetSystemMetrics(SM_CYDOUBLECLK) / 2);

    if (msg == last_msg && target == last_target && now - last_tick <= GetDoubleClickTime() &&
        abs(x - last_x) <= tol_x && abs(y - last_y) <= tol_y && (GetClassLongA(target, GCL_STYLE) & CS_DBLCLKS))
    {
        last_msg = 0;
        return msg + (WM_LBUTTONDBLCLK - WM_LBUTTONDOWN);
    }

    last_msg = msg;
    last_target = target;
    last_tick = now;
    last_x = x;
    last_y = y;
    return msg;
}

/* Plain text (a Static without SS_NOTIFY) lets clicks through to whatever is under it, as in Windows. */
static BOOL util_is_plain_text(HWND hwnd)
{
    char class_name[16] = { 0 };
    GetClassNameA(hwnd, class_name, sizeof(class_name) - 1);

    return _strcmpi(class_name, "Static") == 0 && !(real_GetWindowLongA(hwnd, GWL_STYLE) & SS_NOTIFY);
}

/* ChildWindowFromPointEx (pt in parent's client coordinates, flags CWP_SKIP*), but plain text gives way to a control
 * lying under it at that point: in a Cooperative room the mission text covers the difficulty slider. Nothing under the
 * text: the text itself, as ChildWindowFromPointEx says. */
HWND util_child_at(HWND parent, POINT pt, UINT flags)
{
    HWND top = ChildWindowFromPointEx(parent, pt, flags);

    if (!top || top == parent || !util_is_plain_text(top))
        return top;

    POINT screen = pt;
    real_MapWindowPoints(parent, HWND_DESKTOP, &screen, 1);

    for (HWND hwnd = GetWindow(top, GW_HWNDNEXT); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT))
    {
        RECT rc;

        if (!real_GetWindowRect(hwnd, &rc) || !PtInRect(&rc, screen))
            continue;

        if ((flags & CWP_SKIPINVISIBLE) && !IsWindowVisible(hwnd))
            continue;

        if ((flags & CWP_SKIPDISABLED) && !IsWindowEnabled(hwnd))
            continue;

        if (!util_is_plain_text(hwnd))
            return hwnd;
    }

    return top;
}

/* x, y: the cursor in game pixels. Returns TRUE when the message went to a dialog control instead of the game. */
BOOL util_forward_child_input(UINT msg, WPARAM wparam, int x, int y)
{
    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHOVER)
        return FALSE;

    /* Dialogs sit at their game-pixel positions in the game window's client area, so game pixels are also
     * client coordinates. Walk down to the deepest visible, enabled window under the point. */
    POINT pt;
    POINT parent_pt;
    HWND target;

    for (int attempt = 0; ; attempt++)
    {
        pt.x = x;
        pt.y = y;
        parent_pt = pt;
        HWND parent = g_ddraw.hwnd;
        target = NULL;

        for (int depth = 0; depth < 8; depth++)
        {
            HWND child = util_child_at(parent, pt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);

            if (!child || child == parent)
                break;

            parent_pt = pt;
            real_MapWindowPoints(parent, child, &pt, 1);
            target = parent = child;
        }

        if (!target || GetPropA(target, QOL_PREV_PROC))
            break;

        /* YR QoL: a box that has just opened isn't remapped yet. The renderer
         * only notices it at its next frame and asks this (GUI) thread to remap it with a posted message, which
         * can come after a click made at once: that click went to the game window behind the box and was lost
         * (tests click the moment the box's test line is logged; a player can hit the same gap). Remap now and
         * look again. Only for a press, so moves over a control that is never remapped (Edit) cost nothing. */
        if (attempt > 0 ||
            !(msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN ||
              msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK) ||
            GetCurrentThreadId() != GetWindowThreadProcessId(g_ddraw.hwnd, NULL))
            break;

        util_fix_childs_now();

        if (g_vin.active)
            vin_log("late-remap", target);   /* a test run's evidence that the gap was hit (debug\yrqol-vin.txt) */
    }

    if (!target || !GetPropA(target, QOL_PREV_PROC))
        return FALSE;

    char class_name[32] = { 0 };
    GetClassNameA(target, class_name, sizeof(class_name) - 1);

    /* Static controls are transparent to clicks; with no control under the text (util_child_at), a real click lands on
     * the dialog behind it. */
    if (_strcmpi(class_name, "Static") == 0)
    {
        HWND owner = GetParent(target);

        if (owner && owner != g_ddraw.hwnd)
        {
            target = owner;
            pt = parent_pt;
            GetClassNameA(target, class_name, sizeof(class_name) - 1);
        }
    }

    msg = util_child_dblclk(msg, target, x, y);

    /* Plain mouse messages, as Windows would have sent them. A control that captures the mouse on button-down
     * (buttons, checkboxes, sliders) then gets the rest of the gesture straight from Windows, and
     * util_remap_proc converts those messages, so press, drag and release all behave natively. */
    PostMessageA(target, msg, wparam, MAKELPARAM(pt.x, pt.y));
    return TRUE;
}

/* YR QoL: one WM_YRQOL_FIX_CHILDS in the queue at a time (see util_enum_child_proc). */
static volatile LONG g_qol_fix_childs_posted;

static BOOL CALLBACK util_remap_needed(HWND hwnd, LPARAM lparam)
{
    if (GetPropA(hwnd, QOL_PREV_PROC))
        return TRUE;

    WNDPROC prev = (WNDPROC)real_GetWindowLongA(hwnd, GWL_WNDPROC);

    /* The same test as util_remap_subclass: a window it would leave alone never counts as work to do. */
    if (!prev || prev == util_remap_proc)
        return TRUE;

    *(BOOL*)lparam = TRUE;
    return FALSE;
}

/* On the game's GUI thread (wndproc.c, WM_YRQOL_FIX_CHILDS): the window changes the renderer left to us. */
void util_fix_childs_now()
{
    InterlockedExchange(&g_qol_fix_childs_posted, 0);

    if (g_ddraw.hwnd && g_config.fixchilds == FIX_CHILDS_REMAP_INPUT)
        EnumChildWindows(g_ddraw.hwnd, util_enum_child_proc, 0);
}

BOOL CALLBACK util_enum_child_proc(HWND hwnd, LPARAM lparam)
{
    IDirectDrawSurfaceImpl* this = (IDirectDrawSurfaceImpl*)lparam;

    RECT size;
    RECT pos;

    if (real_GetClientRect(hwnd, &size) && real_GetWindowRect(hwnd, &pos))
    {
        char class_name[MAX_PATH] = { 0 };
        GetClassNameA(hwnd, class_name, sizeof(class_name) - 1);

        LONG exstyle = real_GetWindowLongA(hwnd, GWL_EXSTYLE);
        HWND parent = GetParent(hwnd);

#ifdef _DEBUG_X
        LONG style = real_GetWindowLongA(hwnd, GWL_STYLE);

        TRACE("util_enum_child_proc class=%s, hwnd=%p, width=%u, height=%u, left=%d, top=%d, parent=%p, style=%08X\n", 
            class_name, hwnd, size.right, size.bottom, pos.left, pos.top, parent, style);

        dbg_dump_wnd_styles(style, exstyle);
#endif

        if (parent != g_ddraw.hwnd || size.right <= 1 || size.bottom <= 1 || _strcmpi(class_name, "Edit") == 0)
            return TRUE;

        /* YR QoL: the renderer calls this holding g_ddraw.cs. SetWindowLong on a
         * window of the game's GUI thread waits for that thread (it is sent the style / procedure change), and the
         * GUI thread may at that moment wait for g_ddraw.cs (releasing the primary surface on a mode switch): both
         * hung, seen as a load from the main menu that never finished. So off the GUI thread only look, and ask the
         * GUI thread to do the changes (WM_YRQOL_FIX_CHILDS -> util_fix_childs_now). */
        if (g_config.fixchilds == FIX_CHILDS_REMAP_INPUT &&
            GetCurrentThreadId() != GetWindowThreadProcessId(g_ddraw.hwnd, NULL))
        {
            BOOL needed = !(exstyle & WS_EX_TRANSPARENT);

            if (!needed)
                util_remap_needed(hwnd, (LPARAM)&needed);

            if (!needed)
                EnumChildWindows(hwnd, util_remap_needed, (LPARAM)&needed);

            if (needed)
            {
                /* A posted message can get lost (the game's own procedure is put back when DirectDraw is released,
                 * dd_Release): ask again when the last one was not answered within half a second. */
                static DWORD posted_at;
                DWORD now = GetTickCount();

                if (InterlockedExchange(&g_qol_fix_childs_posted, 1) == 0 || now - posted_at > 500)
                {
                    posted_at = now;

                    if (!PostMessageA(g_ddraw.hwnd, WM_YRQOL_FIX_CHILDS, 0, 0))
                        InterlockedExchange(&g_qol_fix_childs_posted, 0);
                }
            }

            return strcmp(class_name, "TMediaPlayer") == 0;
        }

        if (g_config.fixchilds == FIX_CHILDS_REMAP_INPUT)
        {
            util_remap_subclass(hwnd, 0);
            EnumChildWindows(hwnd, util_remap_subclass, 0);
        }

        if (g_config.fixchilds == FIX_CHILDS_DETECT_HIDE ||
            g_config.fixchilds == FIX_CHILDS_DETECT_HIDE_NOSCALE ||
            g_config.fixchilds == FIX_CHILDS_REMAP_INPUT ||
            strcmp(class_name, "Cc2EditClassTh") == 0 ||
            strcmp(class_name, "msctls_statusbar32") == 0 ||
            strcmp(class_name, "VideoRenderer") == 0 ||
            strcmp(class_name, "MCIQTZ_Window") == 0 ||
            strcmp(class_name, "MCIAVI") == 0 ||
            strcmp(class_name, "AVIWnd32") == 0 ||
            strcmp(class_name, "MCIWndClass") == 0 ||
            strcmp(class_name, "AVI Window") == 0)
        {
            if (g_config.fixchilds == FIX_CHILDS_DETECT_HIDE_NOSCALE)
            {
                g_ddraw.got_child_windows = g_ddraw.child_window_exists = TRUE;
            }

            if (!(exstyle & WS_EX_TRANSPARENT))
            {
                real_SetWindowLongA(hwnd, GWL_EXSTYLE, exstyle | WS_EX_TRANSPARENT);

                real_SetWindowPos(
                    hwnd,
                    0,
                    0,
                    0,
                    0,
                    0,
                    SWP_ASYNCWINDOWPOS | SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER
                );
            }
        }
        else if (!(exstyle & WS_EX_TRANSPARENT))
        {
            g_ddraw.got_child_windows = g_ddraw.child_window_exists = TRUE;

            if (g_config.fixchilds == FIX_CHILDS_DETECT_PAINT)
            {
                HDC dst_dc = GetDC(hwnd);
                HDC src_dc;

                dds_GetDC(this, &src_dc);

                real_MapWindowPoints(HWND_DESKTOP, g_ddraw.hwnd, (LPPOINT)&pos, 2);

                real_BitBlt(dst_dc, 0, 0, size.right, size.bottom, src_dc, pos.left, pos.top, SRCCOPY);

                ReleaseDC(hwnd, dst_dc);
            }
        }

        if (strcmp(class_name, "TMediaPlayer") == 0)
            return TRUE;
    }

#ifdef _DEBUG_X
    return TRUE;
#else
    return FALSE;
#endif
}

/* YR QoL HUD scale spike: game pixels at x >= hud_x0 belong to a HUD that the game draws at 1/scale and
 * stretches to the screen, so the mouse there is mapped back (x0 + (x - x0) / scale, y / scale). Set by our Phobos. */
static volatile LONG g_hud_x0 = 0;
static volatile LONG g_hud_scale = 0;

void __cdecl YRQoL_SetHudZone(int x0, int scale)
{
    InterlockedExchange(&g_hud_x0, x0);
    InterlockedExchange(&g_hud_scale, scale);
}

void util_hud_remap(int* x, int* y)
{
    LONG x0 = InterlockedExchangeAdd(&g_hud_x0, 0);
    LONG scale = InterlockedExchangeAdd(&g_hud_scale, 0);

    if (scale <= 1 || x0 <= 0 || *x < x0)
        return;

    /* YR's menus are child dialogs drawn 1:1; while one is up the mouse is left alone */
    for (HWND child = GetWindow(g_ddraw.hwnd, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
    {
        if (IsWindowVisible(child))
            return;
    }

    *x = x0 + (*x - x0) / scale;
    *y = *y / scale;
}

/*
    YR QoL: the game's threads on one core, the display's on the others.
    singlecpu=false + pin_game_threads=true: the process may use every core, but each thread stays on core 0 as
    with singlecpu=true, except the threads whose start address lies in cnc-ddraw itself (the display thread, the
    screen recorder) or in a module named in pin_free_modules (the graphics driver's threads). Those may use every
    core but core 0, so they no longer take turns with the game loop. Threads that exist are set once; every thread
    started later is set in DLL_THREAD_ATTACH, on itself, before its own code runs.
    Under Wine the sound threads are freed as well: they are Wine's own (its software mixer and the threads that feed
    the sound server), run no code of the game, and together take about 8% of a slow PC's core 0 (on Windows: 0.3%).
*/
static const char* const g_pin_wine_free_modules[] = {
    "dsound.dll", "mmdevapi.dll", "winepulse.drv", "winealsa.drv", "wineoss.drv"
};

static volatile LONG g_pin_active;
static DWORD_PTR g_pin_free_mask;
static LONG g_pin_count_pinned;
static LONG g_pin_count_freed;

typedef LONG(NTAPI* NTQUERYINFORMATIONTHREADPROC)(HANDLE, int, PVOID, ULONG, PULONG);

static BOOL util_pin_is_free_module(HMODULE mod)
{
    extern HMODULE g_ddraw_module;
    char path[MAX_PATH];
    char list[sizeof(g_config.pin_free_modules)];

    if (!mod)
        return FALSE;

    if (mod == g_ddraw_module)
        return TRUE;

    DWORD len = GetModuleFileNameA(mod, path, sizeof(path));

    if (len == 0 || len >= sizeof(path))
        return FALSE;

    char* name = strrchr(path, '\\');
    name = name ? name + 1 : path;

    if (IsWine())
    {
        for (int i = 0; i < _countof(g_pin_wine_free_modules); i++)
        {
            if (_strcmpi(g_pin_wine_free_modules[i], name) == 0)
                return TRUE;
        }
    }

    strncpy(list, g_config.pin_free_modules, sizeof(list) - 1);
    list[sizeof(list) - 1] = 0;

    char* ctx = NULL;

    for (char* s = strtok_s(list, ", ", &ctx); s; s = strtok_s(NULL, ", ", &ctx))
    {
        if (_strcmpi(s, name) == 0)
            return TRUE;
    }

    return FALSE;
}

/* TRUE if the thread should leave core 0: its start address is in cnc-ddraw, in a pin_free_modules DLL or, under Wine,
   in one of Wine's sound DLLs */
static BOOL util_pin_thread_is_free(HANDLE thread)
{
    static NTQUERYINFORMATIONTHREADPROC query;

    if (!query)
        query = (NTQUERYINFORMATIONTHREADPROC)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");

    if (!query)
        return FALSE;

    PVOID start = NULL;

    /* 9 = ThreadQuerySetWin32StartAddress: the thread procedure passed to CreateThread */
    if (query(thread, 9, &start, sizeof(start), NULL) != 0 || !start)
        return FALSE;

    HMODULE mod = NULL;

    if (!GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCSTR)start,
        &mod))
    {
        return FALSE;
    }

    return util_pin_is_free_module(mod);
}

static void util_pin_set_thread(HANDLE thread)
{
    if (util_pin_thread_is_free(thread))
    {
        if (SetThreadAffinityMask(thread, g_pin_free_mask))
            InterlockedIncrement(&g_pin_count_freed);
    }
    else
    {
        if (SetThreadAffinityMask(thread, 1))
            InterlockedIncrement(&g_pin_count_pinned);
    }
}

/* DLL_THREAD_ATTACH: runs on the new thread under the loader lock, before the thread's own procedure */
void util_pin_on_thread_attach()
{
    if (InterlockedExchangeAdd(&g_pin_active, 0))
        util_pin_set_thread(GetCurrentThread());
}

/*
    Under Wine the graphics driver's own threads are plain Linux threads: Windows calls can't see or set them, and
    each takes the mask of the thread that creates it, here the game's. So that thread leaves core 0 for the call
    that starts the driver, and goes back right after. 0 = nothing was changed.
*/
DWORD_PTR util_pin_driver_start_begin()
{
    if (!InterlockedExchangeAdd(&g_pin_active, 0) || !IsWine())
        return 0;

    return SetThreadAffinityMask(GetCurrentThread(), g_pin_free_mask);
}

void util_pin_driver_start_end(DWORD_PTR old_mask)
{
    if (old_mask)
        SetThreadAffinityMask(GetCurrentThread(), old_mask);
}

typedef LONG(NTAPI* NTGETNEXTTHREADPROC)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);

/* Sets every thread of the process; FALSE if the threads can't be listed */
static BOOL util_pin_all_threads()
{
    /* NtGetNextThread walks only this process's threads; a toolhelp snapshot lists every thread on the system
       (tens of milliseconds a pass), so it is only the fallback */
    static NTGETNEXTTHREADPROC next_thread;
    static BOOL looked;

    if (!looked)
    {
        next_thread = (NTGETNEXTTHREADPROC)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtGetNextThread");
        looked = TRUE;
    }

    if (next_thread)
    {
        HANDLE thread = NULL;
        HANDLE next = NULL;
        int count = 0;

        while (next_thread(
            GetCurrentProcess(), thread, THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, 0, 0, &next) == 0)
        {
            if (thread)
                CloseHandle(thread);

            thread = next;
            util_pin_set_thread(thread);
            count++;
        }

        if (thread)
            CloseHandle(thread);

        if (count > 0)
            return TRUE;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);

    if (snap == INVALID_HANDLE_VALUE)
        return FALSE;

    DWORD pid = GetCurrentProcessId();
    THREADENTRY32 te = { 0 };
    te.dwSize = sizeof(te);

    if (Thread32First(snap, &te))
    {
        do
        {
            if (te.th32OwnerProcessID != pid)
                continue;

            HANDLE thread = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);

            if (thread)
            {
                util_pin_set_thread(thread);
                CloseHandle(thread);
            }

            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    }

    CloseHandle(snap);
    return TRUE;
}

/*
    Some threads never reach DLL_THREAD_ATTACH: on Windows 11 one DirectSound thread (dsound.dll+0x5CC20) starts
    after DirectDraw and kept the process mask (all cores) in the first census. This thread of ours (it starts in
    cnc-ddraw, so it runs off core 0) sets every thread again: after 2 s, then at twice the wait each time, then
    every 30 s. A pass is one walk over this process's threads and one SetThreadAffinityMask per thread.
*/
static DWORD WINAPI util_pin_watch_thread(LPVOID unused)
{
    DWORD wait = 2000;

    for (;;)
    {
        Sleep(wait);

        if (wait < 30000)
            wait = min(wait * 2, 30000);

        if (!InterlockedExchangeAdd(&g_pin_active, 0))
            break;

        util_pin_all_threads();
    }

    return 0;
}

/* Called instead of SetProcessAffinityMask(proc, system_affinity) when pin_game_threads is on */
void util_pin_game_threads(DWORD_PTR system_affinity)
{
    static BOOL watching;
    HANDLE proc = GetCurrentProcess();

    g_pin_free_mask = system_affinity & ~(DWORD_PTR)1;

    /* From here every new thread sets itself (it can't take g_pin_free_mask until the process is freed below,
       but the snapshot after that catches it) */
    InterlockedExchange(&g_pin_active, 1);

    /* Windows (and Wine) give every thread the new process mask here, so the threads that exist are set right
       after it; the moment in between is a few microseconds */
    if (!SetProcessAffinityMask(proc, system_affinity))
    {
        InterlockedExchange(&g_pin_active, 0);
        TRACE("pin_game_threads: SetProcessAffinityMask failed (%u), staying on CPU0\n", GetLastError());
        return;
    }

    if (!util_pin_all_threads())
    {
        /* Can't reach the threads that exist: go back to today's pin rather than free them all */
        InterlockedExchange(&g_pin_active, 0);
        SetProcessAffinityMask(proc, 1);
        TRACE("pin_game_threads: no thread snapshot (%u), back to CPU0\n", GetLastError());
        return;
    }

    if (!watching)
    {
        HANDLE watch = CreateThread(NULL, 0, util_pin_watch_thread, NULL, 0, NULL);

        if (watch)
        {
            watching = TRUE;
            CloseHandle(watch);
        }
    }

    TRACE(
        "pin_game_threads: free mask=%08X, %d threads on CPU0, %d freed\n",
        (DWORD)g_pin_free_mask,
        g_pin_count_pinned,
        g_pin_count_freed);
}
