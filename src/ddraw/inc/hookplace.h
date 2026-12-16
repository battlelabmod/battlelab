#ifndef HOOKPLACE_H
#define HOOKPLACE_H

/* YR QoL: hooks placed by the display DLL (the default launch since 0.3.0). With the setting hook_dlls (or the
 * environment variable BATTLELAB_HOOK_DLLS) naming the hook DLLs in order, and gamemd.exe started without a debugger,
 * this DLL loads them and places their .syhks00 hooks itself before the game's entry point runs. */
void hookplace_init(void);

#endif
