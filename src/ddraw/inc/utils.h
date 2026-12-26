#ifndef UTILS_H
#define UTILS_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>


HMODULE WINAPI util_enumerate_modules(_In_opt_ HMODULE hModuleLast);
void util_pull_messages();
unsigned long util_get_crc32(char* filename);
DWORD util_get_timestamp(HMODULE mod);
FARPROC util_get_iat_proc(HMODULE mod, char* module_name, char* function_name);
BOOL util_caller_is_ddraw_wrapper(void* return_address);
BOOL util_is_bad_read_ptr(void* p);
BOOL util_is_minimized(HWND hwnd);
BOOL util_in_foreground();
BOOL util_is_avx_supported();
void util_limit_game_ticks();
void util_update_bnet_pos(int newX, int newY);
BOOL util_get_lowest_resolution(float ratio, SIZE* outRes, DWORD minWidth, DWORD minHeight, DWORD maxWidth, DWORD maxHeight);
void util_toggle_maximize();
void util_toggle_fullscreen();
BOOL util_unadjust_window_rect(LPRECT prc, DWORD dwStyle, BOOL fMenu, DWORD dwExStyle);
void util_set_window_rect(int x, int y, int width, int height, UINT flags);
BOOL CALLBACK util_enum_child_proc(HWND hwnd, LPARAM lParam);
void util_fix_childs_now();
HWND util_child_at(HWND parent, POINT pt, UINT flags);
BOOL util_forward_child_input(UINT msg, WPARAM wparam, int x, int y);
BOOL util_menu_wheel(WPARAM wparam);
BOOL util_remap_get_proc(HWND hwnd, LONG* proc);
BOOL util_remap_set_proc(HWND hwnd, LONG proc, LONG* old);

void util_hud_remap(int* x, int* y);
void __cdecl YRQoL_SetHudZone(int x0, int scale);
void __cdecl YRQoL_ExitLog(const char* stage);
void __cdecl YRQoL_PrepareExit(void);
void YRQoL_AltF4(void);
BOOL YRQoL_InNetworkMatch(void);
void util_pin_game_threads(DWORD_PTR system_affinity);
void util_pin_on_thread_attach();
DWORD_PTR util_pin_driver_start_begin();
void util_pin_driver_start_end(DWORD_PTR old_mask);

#endif
