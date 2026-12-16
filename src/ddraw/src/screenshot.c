#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <time.h>
#include "dd.h"
#include "ddpalette.h"
#include "ddsurface.h"
#include "lodepng.h"
#include "blt.h"
#include "config.h"

static BOOL ss_screenshot_bmp(char* filename, IDirectDrawSurfaceImpl* src);

static BOOL ss_screenshot_8bit(char* filename, IDirectDrawSurfaceImpl* src)
{
    LodePNGState state;

    lodepng_state_init(&state);

    for (int i = 0; i < 256; i++)
    {
        RGBQUAD* c = &src->palette->data_rgb[i];
        lodepng_palette_add(&state.info_png.color, c->rgbRed, c->rgbGreen, c->rgbBlue, 255);
        lodepng_palette_add(&state.info_raw, c->rgbRed, c->rgbGreen, c->rgbBlue, 255);
    }

    state.info_png.color.colortype = LCT_PALETTE;
    state.info_png.color.bitdepth = 8;
    state.info_raw.colortype = LCT_PALETTE;
    state.info_raw.bitdepth = 8;
    state.encoder.auto_convert = 0;

    unsigned char* dst_buf = NULL;
    size_t dst_buf_size = 0;

    unsigned int error = 
        lodepng_encode(
            &dst_buf, 
            &dst_buf_size, 
            dds_GetBuffer(src), 
            src->pitch / src->bytes_pp, /* can't specify pitch so we use bitmap real width */
            src->height,
            &state);

    if (!error && dst_buf)
        lodepng_save_file(dst_buf, dst_buf_size, filename);

    lodepng_state_cleanup(&state);

    if (dst_buf)
        free(dst_buf);

    return !error;
}

static BOOL ss_screenshot_16bit(char* filename, IDirectDrawSurfaceImpl* src)
{
    unsigned int error = TRUE;
    unsigned int* buf = malloc(src->width * src->height * 4);

    if (buf)
    {
        if (g_config.rgb555)
        {
            blt_rgb555_to_rgba8888(
                buf,
                0,
                0,
                src->width,
                src->height,
                src->width * 4,
                dds_GetBuffer(src),
                0,
                0,
                src->pitch);
        }
        else
        {
            blt_rgb565_to_rgba8888(
                buf,
                0,
                0,
                src->width,
                src->height,
                src->width * 4,
                dds_GetBuffer(src),
                0,
                0,
                src->pitch);
        }

        error = lodepng_encode32_file(filename, (unsigned char*)buf, src->width, src->height);

        free(buf);
    }

    return !error;
}

static BOOL ss_screenshot_32bit(char* filename, IDirectDrawSurfaceImpl* src)
{
    unsigned int error = TRUE;
    unsigned int* buf = malloc(src->width * src->height * 4);

    if (buf)
    {
        blt_bgra8888_to_rgba8888(
            buf,
            0,
            0,
            src->width,
            src->height,
            src->width * 4,
            dds_GetBuffer(src),
            0,
            0,
            src->pitch);

        error = lodepng_encode32_file(filename, (unsigned char*)buf, src->width, src->height);

        free(buf);
    }

    return !error;
}

/* YR QoL: the surface as an uncompressed, top-down 32-bit BMP (bytes B,G,R,A) so a test driver can read it
 * without decoding. Overwrites filename every call; no once-per-second limit like the timestamped hotkey shots. */
BOOL ss_capture_bmp32(IDirectDrawSurfaceImpl* src, const char* filename)
{
    if (!src || !dds_GetBuffer(src) || !src->width || !src->height)
        return FALSE;

    DWORD w = src->width, h = src->height;
    unsigned int* buf = malloc(w * h * 4);

    if (!buf)
        return FALSE;

    unsigned char* bits = (unsigned char*)dds_GetBuffer(src);
    BOOL ok = TRUE;

    for (DWORD y = 0; y < h && ok; y++)
    {
        unsigned char* row = bits + y * src->pitch;
        unsigned int* out = buf + y * w;

        if (src->bpp == 32)
        {
            for (DWORD x = 0; x < w; x++)
                out[x] = ((unsigned int*)row)[x] | 0xFF000000;
        }
        else if (src->bpp == 16)
        {
            for (DWORD x = 0; x < w; x++)
            {
                unsigned int p = ((unsigned short*)row)[x], r, g, b;

                if (g_config.rgb555)
                {
                    r = (p >> 10) & 31; g = (p >> 5) & 31; b = p & 31;
                    r = r * 255 / 31; g = g * 255 / 31; b = b * 255 / 31;
                }
                else
                {
                    r = (p >> 11) & 31; g = (p >> 5) & 63; b = p & 31;
                    r = r * 255 / 31; g = g * 255 / 63; b = b * 255 / 31;
                }

                out[x] = 0xFF000000 | (r << 16) | (g << 8) | b;
            }
        }
        else if (src->bpp == 8 && src->palette)
        {
            for (DWORD x = 0; x < w; x++)
                out[x] = ((unsigned int*)src->palette->data_rgb)[row[x]] | 0xFF000000;
        }
        else
        {
            ok = FALSE;
        }
    }

    if (ok)
    {
        BITMAPINFOHEADER bih = { 0 };
        bih.biSize = sizeof(bih);
        bih.biWidth = w;
        bih.biHeight = -(LONG)h; /* top-down */
        bih.biPlanes = 1;
        bih.biBitCount = 32;
        bih.biCompression = BI_RGB;
        bih.biSizeImage = w * h * 4;

        BITMAPFILEHEADER bfh = { 0 };
        bfh.bfType = 0x4D42; /* "BM" */
        bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
        bfh.bfSize = bfh.bfOffBits + bih.biSizeImage;

        HANDLE f = CreateFileA(filename, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD n = 0;

        ok = f != INVALID_HANDLE_VALUE &&
            WriteFile(f, &bfh, sizeof(bfh), &n, NULL) &&
            WriteFile(f, &bih, sizeof(bih), &n, NULL) &&
            WriteFile(f, buf, bih.biSizeImage, &n, NULL);

        if (f != INVALID_HANDLE_VALUE)
            CloseHandle(f);
    }

    free(buf);
    return ok;
}

BOOL ss_take_screenshot(IDirectDrawSurfaceImpl* src)
{
    if (!src || !dds_GetBuffer(src) || !src->width || !src->height)
        return FALSE;

    char title[128];
    char filename[128];
    char str_time[64];
    time_t t = time(NULL);

    strncpy(title, g_ddraw.title, sizeof(g_ddraw.title));

    for (int i = 0; i < strlen(title); i++)
    {
        if (title[i] == ' ')
        {
            title[i] = '_';
        }
        else
        {
            title[i] = tolower(title[i]);
        }
    }

    CreateDirectoryA(g_config.screenshot_dir, NULL);

    strftime(str_time, sizeof(str_time), "%Y-%m-%d_%H-%M-%S", localtime(&t));
    _snprintf(filename, sizeof(filename) - 1, "%s%s_%s.png", g_config.screenshot_dir, title, str_time);

    if (FILE_EXISTS(filename))
        return FALSE;

    if (src->bpp == 8 && src->palette)
    {
        if (!ss_screenshot_8bit(filename, src))
        {
            memcpy(&src->bmi->bmiColors[0], src->palette->data_rgb, 256 * sizeof(int));

            return ss_screenshot_bmp(filename, src);
        }

        return TRUE;
    }
    else if (src->bpp == 16)
    {
        if (!ss_screenshot_16bit(filename, src))
            return ss_screenshot_bmp(filename, src);

        return TRUE;
    }
    else if (src->bpp == 32)
    {
        if (!ss_screenshot_32bit(filename, src))
            return ss_screenshot_bmp(filename, src);

        return TRUE;
    }
    
    return FALSE;
}

static BOOL ss_screenshot_bmp(char* filename, IDirectDrawSurfaceImpl* src)
{
    BOOL result = TRUE;

    // make sure file extension is correct
    char* ext = filename + strlen(filename) - 4;

    if (_strcmpi(ext, ".png") == 0)
    {
        strncpy(ext, ".bmp", 5);
    }

    // Create the .BMP file.  
    HANDLE hf = CreateFile(
        filename,
        GENERIC_READ | GENERIC_WRITE,
        0,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        (HANDLE)NULL);

    if (hf == INVALID_HANDLE_VALUE)
        return FALSE;

    PBITMAPINFOHEADER pbih = (PBITMAPINFOHEADER)src->bmi;
    BITMAPFILEHEADER hdr;

    hdr.bfType = 0x4d42;        // 0x42 = "B" 0x4d = "M"  
    // Compute the size of the entire file.  
    hdr.bfSize = (DWORD)(sizeof(BITMAPFILEHEADER) + pbih->biSize + pbih->biClrUsed * sizeof(RGBQUAD) + pbih->biSizeImage);
    hdr.bfReserved1 = 0;
    hdr.bfReserved2 = 0;

    // Compute the offset to the array of color indices.  
    hdr.bfOffBits = (DWORD)sizeof(BITMAPFILEHEADER) + pbih->biSize + pbih->biClrUsed * sizeof(RGBQUAD);

    // Copy the BITMAPFILEHEADER into the .BMP file.  
    DWORD tmp;
    if (!WriteFile(hf, (LPVOID)&hdr, sizeof(BITMAPFILEHEADER), (LPDWORD)&tmp, NULL))
    {
        result = FALSE;
    }

    // Copy the BITMAPINFOHEADER and RGBQUAD array into the file.  
    if (!WriteFile(hf, (LPVOID)pbih, sizeof(BITMAPINFOHEADER) + pbih->biClrUsed * sizeof(RGBQUAD), (LPDWORD)&tmp, (NULL)))
    {
        result = FALSE;
    }

    // Copy the array of color indices into the .BMP file.  
    DWORD cb = pbih->biSizeImage;
    if (!WriteFile(hf, (LPSTR)dds_GetBuffer(src), (int)cb, (LPDWORD)&tmp, NULL))
    {
        result = FALSE;
    }     

    // Close the .BMP file.  
    if (!CloseHandle(hf))
    {
        result = FALSE;
    }

    return result;
}

/* YR QoL: frame recording (WM_YRQOL_REC_START / _STOP / _GRAB) for the website's video loops. A recorder thread asks
 * the window thread for the game's frame buffer at a fixed rate (the window thread is the game's own thread, so a
 * frame is never half drawn) and appends the raw pixels to <screenshotdir>yrqol-rec.raw; a frame the game could not
 * hand over in time is written again, so the file always plays at the asked rate. When it ends (frame limit or
 * _STOP) it writes <screenshotdir>yrqol-rec.txt (size, pixel format, frames, how many came late). Only the game's own
 * pixels, like WM_YRQOL_CAPTURE; never on unless asked. 16- and 32-bit surfaces only. */
#include "wndproc.h"

static struct
{
    HANDLE thread;
    volatile LONG stop;
    DWORD fps, max_frames, w, h, bpp, size;
    unsigned char* buf; /* allocated and freed on the window thread only */
    /* 1 while one thread uses buf: a grab whose SendMessageTimeout timed out
       is still delivered later and could copy into buf while the recorder thread writes it out. The window thread
       never waits for it: a grab that finds buf busy is skipped (it is a late one; the recorder has moved on). */
    volatile LONG busy;
} g_rec;

BOOL ss_rec_grab(IDirectDrawSurfaceImpl* src)
{
    if (!g_rec.buf || !src || !dds_GetBuffer(src) || src->width != g_rec.w || src->height != g_rec.h ||
        src->bpp != g_rec.bpp)
        return FALSE;

    if (InterlockedCompareExchange(&g_rec.busy, 1, 0) != 0)
        return FALSE;

    unsigned char* bits = (unsigned char*)dds_GetBuffer(src);
    DWORD row = g_rec.w * (g_rec.bpp / 8);

    for (DWORD y = 0; y < g_rec.h; y++)
        memcpy(g_rec.buf + y * row, bits + y * src->pitch, row);

    InterlockedExchange(&g_rec.busy, 0);
    return TRUE;
}

static DWORD WINAPI ss_rec_thread(LPVOID unused)
{
    char raw[MAX_PATH] = { 0 }, txt[MAX_PATH] = { 0 };
    _snprintf(raw, sizeof(raw) - 1, "%syrqol-rec.raw", g_config.screenshot_dir);
    _snprintf(txt, sizeof(txt) - 1, "%syrqol-rec.txt", g_config.screenshot_dir);

    HANDLE hf = CreateFileA(raw, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);

    DWORD n = 0, late = 0, repeated = 0, misses = 0, tmp = 0;
    DWORD late_at[64], late_ms[64], max_grab = 0, max_write = 0;
    BOOL have = FALSE;
    LARGE_INTEGER freq, t0, now, t1, t2;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    while (hf != INVALID_HANDLE_VALUE && n < g_rec.max_frames && !g_rec.stop)
    {
        QueryPerformanceCounter(&now);
        LONGLONG elapsed = (now.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart;
        LONGLONG due = (LONGLONG)n * 1000 / g_rec.fps;

        if (elapsed < due)
        {
            Sleep(1);
            continue;
        }

        DWORD_PTR res = 0;
        BOOL got = SendMessageTimeoutA(g_ddraw.hwnd, WM_YRQOL_REC_GRAB, 0, 0, SMTO_ABORTIFHUNG, 250, &res) && res == 1;
        QueryPerformanceCounter(&t1);
        DWORD grab_ms = (DWORD)((t1.QuadPart - now.QuadPart) * 1000 / freq.QuadPart);

        if (grab_ms > max_grab)
            max_grab = grab_ms;

        if (got)
        {
            have = TRUE;
        }
        else if (!have)
        {
            /* nothing to write yet: the clock starts with the first frame */
            if (++misses > 40)
                break;

            QueryPerformanceCounter(&t0);
            continue;
        }
        else
        {
            repeated++;
        }

        if (elapsed > due + 1000 / g_rec.fps)
        {
            /* where the late frames are: frame index and how far behind it was (ms), for yrqol-rec.txt */
            if (late < 64)
            {
                late_at[late] = n;
                late_ms[late] = (DWORD)(elapsed - due);
            }

            late++;
        }

        /* the window thread holds buf only for one memcpy (a late grab), so wait for it here */
        while (InterlockedCompareExchange(&g_rec.busy, 1, 0) != 0)
            Sleep(0);

        BOOL wrote = WriteFile(hf, g_rec.buf, g_rec.size, &tmp, NULL) && tmp == g_rec.size;
        InterlockedExchange(&g_rec.busy, 0);
        QueryPerformanceCounter(&t2);
        DWORD write_ms = (DWORD)((t2.QuadPart - t1.QuadPart) * 1000 / freq.QuadPart);

        if (write_ms > max_write)
            max_write = write_ms;

        if (!wrote)
            break;

        n++;
    }

    if (hf != INVALID_HANDLE_VALUE)
        CloseHandle(hf);

    FILE* f = fopen(txt, "w");

    if (f)
    {
        fprintf(f, "width=%lu\nheight=%lu\nbpp=%lu\nrgb555=%d\nfps=%lu\nframes=%lu\nlate=%lu\nrepeated=%lu\n",
            g_rec.w, g_rec.h, g_rec.bpp, g_config.rgb555 ? 1 : 0, g_rec.fps, n, late, repeated);
        /* slowest answer of the game's window thread and slowest disk write (ms), then the late frames as
           frame:ms-behind (the first 64): tells a game stall from a slow disk */
        fprintf(f, "maxgrab=%lu\nmaxwrite=%lu\nlateat=", max_grab, max_write);

        for (DWORD i = 0; i < late && i < 64; i++)
            fprintf(f, "%s%lu:%lu", i ? "," : "", late_at[i], late_ms[i]);

        fprintf(f, "\n");
        fclose(f);
    }

    return 0;
}

/* Window thread. fps 1..60 (0 = 30), max_frames 1..1800 (0 = 300). Returns 1 if the recording started. */
BOOL ss_rec_start(IDirectDrawSurfaceImpl* src, DWORD fps, DWORD max_frames)
{
    if (g_rec.thread)
    {
        if (WaitForSingleObject(g_rec.thread, 0) != WAIT_OBJECT_0)
            return FALSE; /* one recording at a time */

        CloseHandle(g_rec.thread);
        g_rec.thread = NULL;
    }

    if (!src || !dds_GetBuffer(src) || !src->width || !src->height || (src->bpp != 16 && src->bpp != 32))
        return FALSE;

    g_rec.fps = !fps ? 30 : fps > 60 ? 60 : fps;
    g_rec.max_frames = !max_frames ? 300 : max_frames > 1800 ? 1800 : max_frames;
    g_rec.w = src->width;
    g_rec.h = src->height;
    g_rec.bpp = src->bpp;
    g_rec.size = g_rec.w * g_rec.h * (g_rec.bpp / 8);

    free(g_rec.buf);
    g_rec.buf = malloc(g_rec.size);

    if (!g_rec.buf)
        return FALSE;

    char txt[MAX_PATH] = { 0 };
    CreateDirectoryA(g_config.screenshot_dir, NULL);
    _snprintf(txt, sizeof(txt) - 1, "%syrqol-rec.txt", g_config.screenshot_dir);
    DeleteFileA(txt);

    InterlockedExchange(&g_rec.stop, 0);
    g_rec.thread = CreateThread(NULL, 0, ss_rec_thread, NULL, 0, NULL);

    return g_rec.thread != NULL;
}

void ss_rec_stop()
{
    InterlockedExchange(&g_rec.stop, 1);
}

/* YR QoL: <screenshotdir>yrqol-present.bmp, the picture as presented (WM_YRQOL_CAPTURE_PRESENT), from any renderer:
 * top-down 32-bit BGRA rows, w * h pixels. */
void ss_write_present_bmp(const unsigned int* bgra, int w, int h)
{
    char path[MAX_PATH] = { 0 };
    CreateDirectoryA(g_config.screenshot_dir, NULL);
    _snprintf(path, sizeof(path) - 1, "%syrqol-present.bmp", g_config.screenshot_dir);

    BITMAPINFOHEADER bih = { 0 };
    bih.biSize = sizeof(bih);
    bih.biWidth = w;
    bih.biHeight = -h;
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = w * h * 4;

    BITMAPFILEHEADER bfh = { 0 };
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
    bfh.bfSize = bfh.bfOffBits + bih.biSizeImage;

    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD n = 0;

    if (f != INVALID_HANDLE_VALUE)
    {
        WriteFile(f, &bfh, sizeof(bfh), &n, NULL);
        WriteFile(f, &bih, sizeof(bih), &n, NULL);
        WriteFile(f, bgra, bih.biSizeImage, &n, NULL);
        CloseHandle(f);
    }
}
