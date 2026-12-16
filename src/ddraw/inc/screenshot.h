#ifndef SCREENSHOT_H
#define SCREENSHOT_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ddsurface.h"

BOOL ss_take_screenshot(struct IDirectDrawSurfaceImpl* src);
BOOL ss_capture_bmp32(struct IDirectDrawSurfaceImpl* src, const char* filename);
BOOL ss_rec_start(struct IDirectDrawSurfaceImpl* src, DWORD fps, DWORD max_frames);
BOOL ss_rec_grab(struct IDirectDrawSurfaceImpl* src);
void ss_rec_stop();
void ss_write_present_bmp(const unsigned int* bgra, int w, int h);

#endif
