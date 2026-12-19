#ifndef MOUSE_H
#define MOUSE_H

void mouse_lock();
void mouse_unlock();
void mouse_unlock_for_size_move();
void mouse_keep_locked(LPARAM client_pos);
BOOL mouse_in_menu();
void mouse_menu_gone_check();

extern BOOL g_mouse_user_unlocked;

extern BOOL g_mouse_locked;

/* YR QoL background test mode (environment YRQOL_BGINPUT=1, set by run-tests -Background).
 * The test driver posts WM_YRQOL_VMOUSE / VWHEEL / VKEY instead of moving the real mouse and pressing real keys.
 * The game sees a virtual cursor and virtual key/button state; the real cursor is never moved or clipped, real
 * mouse input to the game window is ignored, and the game keeps running behind other windows. */
#define VIN_MARK 0x4000   /* in a mouse message's wParam: re-posted by vin_mouse (MK_ flags stop at 0x0040) */
typedef struct
{
    BOOL active;
    volatile LONG watching;   /* the person switched to the game window to watch: it may stay in front */
    volatile LONG x, y;   /* the virtual cursor in game pixels (before util_hud_remap) */
    volatile BYTE keys[256];
    BOOL away;           /* yrbot `away on`: buttons and keys are pressed in another program */
    BOOL swap_buttons;   /* YRQOL_TEST_SWAPBUTTONS=1: GetAsyncKeyState reports the buttons as a swapped mouse would */
} YRQOL_VINPUT;
extern YRQOL_VINPUT g_vin;
void vin_init();
void vin_release();
void vin_give_back(HWND previous);
void vin_pump_check();
void vin_hook_init();
void vin_hook_early(HWND parent, DWORD style);
void vin_created(HWND hwnd, HWND parent, DWORD style);
BOOL vin_own_window(HWND hwnd);
void vin_log(const char* what, HWND hwnd);
HWND vin_set_focus(HWND hwnd);
HWND vin_get_focus();
HWND vin_focus_window(HWND hwnd);
SHORT vin_key_state(int vk);
LRESULT vin_mouse(HWND hwnd, UINT msg, int delta, LPARAM xy);
LRESULT vin_key(HWND hwnd, WPARAM vk, LPARAM lparam);
#define VIN_SYNC_PROP "YRQOL_VSYNC"
LRESULT vin_sync(HWND hwnd, WPARAM rounds, LPARAM number);
LRESULT vin_stall(WPARAM ms);
#define VIN_AWAY_PROP "YRQOL_AWAY"   /* set on the game window meanwhile: QoL::GameInFront in our Phobos answers no */
LRESULT vin_away(HWND hwnd, BOOL away);
LRESULT vin_resize(HWND hwnd, int width, int height);

#endif
