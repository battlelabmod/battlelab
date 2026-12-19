#ifndef WNDPROC_H
#define WNDPROC_H

#define WM_AUTORENDERER WM_APP+111
#define WM_WINEFULLSCREEN WM_APP+112
#define WM_D3D9DEVICELOST WM_APP+113
#define WM_SIZE_DDRAW WM_APP+114
#define WM_MOVE_DDRAW WM_APP+115
#define WM_DISPLAYCHANGE_DDRAW WM_APP+116
#define WM_TOGGLE_FULLSCREEN WM_APP+117
#define WM_TOGGLE_MAXIMIZE WM_APP+118
#define WM_RESTORE_STYLE WM_APP+119
/* YR QoL: write the game's frame buffer to <screenshotdir>yrqol-capture.bmp (test driver screenshots).
 * Only the game's own pixels, in game resolution, whatever the window mode. Returns 1 on success. */
#define WM_YRQOL_CAPTURE WM_APP+151
/* YR QoL: write the picture as presented to the window (scaled, with its borders; any renderer) to
 * <screenshotdir>yrqol-present.bmp on the next frame. Returns 1 if a capture was queued (the file appears a frame later). */
#define WM_YRQOL_CAPTURE_PRESENT WM_APP+152
extern volatile LONG g_yrqol_present_capture;
/* YR QoL: record the game's frame buffer to <screenshotdir>yrqol-rec.raw (screenshot.c ss_rec_start): wParam = frames
 * per second (0 = 30), lParam = frames to record (0 = 300, at most 1800). Returns 1 if it started. _STOP ends it
 * early; <screenshotdir>yrqol-rec.txt appears when the file is complete. _GRAB is the recorder thread's own. */
#define WM_YRQOL_REC_START WM_APP+153
#define WM_YRQOL_REC_STOP WM_APP+154
#define WM_YRQOL_REC_GRAB WM_APP+155
/* YR QoL background test mode (mouse.h g_vin): wParam = WM_MOUSEMOVE / WM_LBUTTONDOWN / ..., lParam = MAKELPARAM(x, y)
 * in game pixels. VWHEEL: wParam = signed wheel delta, lParam = x, y. VKEY: wParam = virtual-key code, lParam = the
 * keystroke lParam (scan code << 16, extended bit 24, bit 31 set on release). Ignored unless YRQOL_BGINPUT=1. */
#define WM_YRQOL_VMOUSE WM_APP+160
#define WM_YRQOL_VWHEEL WM_APP+161
#define WM_YRQOL_VKEY WM_APP+162
/* YR QoL: end background mode, the person plays on with the real mouse and keyboard (mouse.h vin_release) */
#define WM_YRQOL_VRELEASE WM_APP+163
/* YR QoL: the renderer found dialog controls that still need our subclass / WS_EX_TRANSPARENT; the GUI thread does
 * it (utils.c util_fix_childs_now), because the renderer holds g_ddraw.cs and must not wait for the GUI thread */
#define WM_YRQOL_FIX_CHILDS WM_APP+164
/* YR QoL: which renderer draws the picture now (test driver `renderer NAME`):
 * 1 = Direct3D 9, 2 = OpenGL, 3 = GDI, 0 = none yet. A renderer that failed to start has already fallen back to GDI. */
#define WM_YRQOL_RENDERER WM_APP+165
/* YR QoL background test mode: has the game handled the test's last input? yrbot posts VSYNC (wParam = rounds left,
 * lParam = a number) after each press, release and key; it goes to the back of the queue wParam more times, behind
 * the messages that input turned into, and then the number is the window's property VIN_SYNC_PROP (mouse.c vin_sync).
 * VSTALL: hold the game up for wParam ms (at most 3000), as a busy game does. Both only with YRQOL_BGINPUT=1. */
#define WM_YRQOL_VSYNC WM_APP+166
#define WM_YRQOL_VSTALL WM_APP+167
/* YR QoL background test mode: wParam 1 = the player is in another program now, 0 = back in the game (mouse.c vin_away) */
#define WM_YRQOL_VAWAY WM_APP+168
/* YR QoL background test mode: resize the window as a drag of its bottom-right corner does, to a client area of
 * wParam x lParam (mouse.c vin_resize). Returns 1 if the drag was run. */
#define WM_YRQOL_VRESIZE WM_APP+169

#define IDT_TIMER_LEAVE_BNET 541287654
#define IDT_TIMER_LINUX_FIX_WINDOW_SIZE 345267753
#define IDT_TIMER_DESKTOP_CHANGE 345267754

#define CNC_DDRAW_SET_FULLSCREEN 1
#define CNC_DDRAW_SET_WINDOWED 2

#ifndef WM_UNICHAR
#define WM_UNICHAR 0x0109
#endif

LRESULT CALLBACK fake_WndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

#endif
