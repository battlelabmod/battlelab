#include <windows.h>
#include <stdio.h>
#include "fps_limiter.h"
#include "dd.h"
#include "ddsurface.h"
#include "opengl_utils.h"
#include "utils.h"
#include "wndproc.h"
#include "hook.h"
#include "debug.h"
#include "config.h"
#include "screenshot.h"


/* YR QoL: the frame's blit, drawn into the window's DC every frame and into a memory DIB of the same size for the
 * presented-frame capture (WM_YRQOL_CAPTURE_PRESENT). */
static void gdi_blit(HDC dc)
{
    int lines_copied = 0;

    if (g_ddraw.bnet_active)
    {
        RECT rc = { 0, 0, g_ddraw.render.width, g_ddraw.render.height };
        FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        lines_copied = 1;
    }
    else if (!g_ddraw.child_window_exists &&
        (g_ddraw.render.width != g_ddraw.width || g_ddraw.render.height != g_ddraw.height))
    {
        lines_copied = real_StretchDIBits(
            dc,
            g_ddraw.render.viewport.x,
            g_ddraw.render.viewport.y,
            g_ddraw.render.viewport.width,
            g_ddraw.render.viewport.height,
            0,
            0,
            g_ddraw.width,
            g_ddraw.height,
            g_ddraw.primary->surface,
            g_ddraw.primary->bmi,
            DIB_RGB_COLORS,
            SRCCOPY);
    }

    if (lines_copied == 0 || lines_copied == GDI_ERROR)
    {
        real_SetDIBitsToDevice(
            dc,
            0,
            0,
            g_ddraw.width,
            g_ddraw.height,
            0,
            0,
            0,
            g_ddraw.height,
            g_ddraw.primary->surface,
            g_ddraw.primary->bmi,
            DIB_RGB_COLORS);
    }
}

/* YR QoL: the picture as presented: the window's client size, black around the picture, the same GDI calls. */
static void gdi_capture_present(void)
{
    int w = g_ddraw.render.width, h = g_ddraw.render.height;
    if (w <= 0 || h <= 0)
        return;

    BITMAPINFO bmi = { 0 };
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = NULL;
    HDC mem = CreateCompatibleDC(NULL);
    HBITMAP bmp = mem ? CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;

    if (bmp && bits)
    {
        HGDIOBJ old = SelectObject(mem, bmp);
        RECT rc = { 0, 0, w, h };
        FillRect(mem, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        gdi_blit(mem);
        GdiFlush();

        unsigned int* px = (unsigned int*)bits;
        for (int i = 0; i < w * h; i++)
            px[i] |= 0xFF000000;

        ss_write_present_bmp(px, w, h);
        SelectObject(mem, old);
    }

    if (bmp)
        DeleteObject(bmp);

    if (mem)
        DeleteDC(mem);
}

DWORD WINAPI gdi_render_main(void)
{
    static DWORD warning_end_tick = 0;
    static char warning_text[512] = { 0 };

    if (g_ddraw.show_driver_warning)
    {
        g_ddraw.show_driver_warning = FALSE;

        TRACE("     Switched to GDI renderer\n");        

        warning_end_tick = timeGetTime() + (15 * 1000);

        if (!g_config.windowed)
            PostMessage(g_ddraw.hwnd, WM_AUTORENDERER, 0, 0);

        _snprintf(
            warning_text, 
            sizeof(warning_text) - 1,
            "-WARNING- Using slow software rendering, please update your graphics card driver (%s)",
            strlen(g_oglu_version) > 10 ? "" : g_oglu_version);
    }

    /* YR QoL: only the first start waits (see render_d3d9.c) */
    static BOOL started = FALSE;
    if (!started)
    {
        started = TRUE;
        Sleep(500);
    }

    fpsl_init();

    DWORD timeout = g_config.minfps > 0 ? g_ddraw.minfps_tick_len : INFINITE;

    while (g_ddraw.render.run &&
        (g_config.minfps < 0 || WaitForSingleObject(g_ddraw.render.sem, timeout) != WAIT_FAILED) &&
        g_ddraw.render.run)
    {
#if _DEBUG
        dbg_draw_frame_info_start();
#endif

        fpsl_frame_start();

        EnterCriticalSection(&g_ddraw.cs);

        if (g_ddraw.primary && 
            g_ddraw.primary->bpp == g_ddraw.bpp &&
            g_ddraw.primary->width == g_ddraw.width &&
            g_ddraw.primary->height == g_ddraw.height &&
            (g_ddraw.bpp == 16 || g_ddraw.bpp == 32 || g_ddraw.primary->palette))
        {
            if (g_config.lock_surfaces)
                EnterCriticalSection(&g_ddraw.primary->cs);

            if (warning_end_tick)
            {
                if (timeGetTime() < warning_end_tick)
                {
                    HDC primary_dc;
                    dds_GetDC(g_ddraw.primary, &primary_dc);

                    RECT rc = { 0, 0, g_ddraw.width, g_ddraw.height };
                    DrawText(primary_dc, warning_text, -1, &rc, DT_NOCLIP | DT_CENTER);
                }
                else
                {
                    warning_end_tick = 0;
                }
            }

            if (g_config.fixchilds)
            {
                g_ddraw.child_window_exists = FALSE;
                EnumChildWindows(g_ddraw.hwnd, util_enum_child_proc, (LPARAM)g_ddraw.primary);
            }

            if (g_ddraw.bpp == 8 && g_ddraw.primary->palette)
            {
                memcpy(&g_ddraw.primary->bmi->bmiColors[0], g_ddraw.primary->palette->data_rgb, 256 * sizeof(int));
            }

            if (InterlockedExchange(&g_ddraw.render.clear_screen, FALSE) || g_ddraw.child_window_exists)
            {
                RECT rc = { 0, 0, g_ddraw.render.width, g_ddraw.render.height };
                FillRect(g_ddraw.render.hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
            }

            gdi_blit(g_ddraw.render.hdc);

            if (InterlockedExchange(&g_yrqol_present_capture, 0))
                gdi_capture_present();

            if (g_config.lock_surfaces)
                LeaveCriticalSection(&g_ddraw.primary->cs);
        }

        LeaveCriticalSection(&g_ddraw.cs);

        /* Force redraw for GDI games (ClueFinders) */
        if (!g_ddraw.primary)
        {
            RedrawWindow(g_ddraw.hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }

        if (!g_ddraw.render.run)
            break;

#if _DEBUG
        dbg_draw_frame_info_end();
#endif

        fpsl_frame_end();
    }

    return TRUE;
}
