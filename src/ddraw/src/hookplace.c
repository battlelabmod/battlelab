/* YR QoL: hooks placed by the display DLL. This is the default launch since 0.3.0: Play.cmd (written by
 * install_apply.py) and play.sh set BATTLELAB_HOOK_DLLS and start gamemd.exe directly. Players have no Syringe.exe
 * since 0.3.0; a development copy's Play-classic.cmd keeps that older launch for comparing the two.
 *
 * gamemd.exe imports DDRAW.dll statically, so this DLL is loaded and initialised before the game's entry point runs.
 * When the setting hook_dlls (ddraw.ini, the game's section) or the environment variable BATTLELAB_HOOK_DLLS names
 * the hook DLLs in order (for example "CnCNet-Spawner.dll,Phobos.dll"), and the game was started without a
 * debugger (a game started by Syringe.exe has one, and Syringe places the hooks itself), DllMain only redirects the
 * game's entry point. When the entry point is reached (every static DLL initialised, the loader lock free), the code
 * below puts the entry bytes back, loads the hook DLLs in that order, sets their three feature flags and places every
 * hook their .syhks00 sections declare, all inside this process, then lets the game start.
 *
 * What a hook does once placed (the behaviour the hook DLLs are written for):
 * - the hooked address jumps to a stub; the bytes the hook declares as its size are replaced by that jump and NOPs;
 * - the stub calls each hook function declared at that address, in DLL order and then in declaration order, with a
 *   pointer to the saved registers (origin address, flags, EDI ESI EBP ESP EBX EDX ECX EAX);
 * - registers written by a hook are restored from that block, ESP included, and the flags come back as saved;
 * - a hook that returns an address ends the chain and the game goes on there; when every hook returns 0, the
 *   declared bytes run (relative jumps and calls in them re-targeted, short ones widened) and the game goes on after
 *   them, or after the 5-byte jump when the declared size is smaller (those bytes are lost: such hooks always return
 *   an address). Hooks at one address with different sizes use the largest.
 *
 * A report of every start goes to <game>\debug\hookplace.txt. */

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include "config.h"
#include "detours.h"
#include "hookplace.h"

#define HOOKPLACE_HOST_TIMESTAMP 0x3BDF544E   /* gamemd.exe 1.001 link time */
#define HOOKPLACE_HOST_ENTRY     0x007CD80F   /* its entry point */
#define HOOKPLACE_MAX_DLLS       8

typedef struct
{
    DWORD addr;
    DWORD size;
    const char* name;
    DWORD unused;
} hookplace_record;   /* one .syhks00 entry, 16 bytes */

typedef struct
{
    DWORD addr;
    DWORD size;
    void* func;
    const char* name;
    int dll;
    int order;
} hookplace_hook;

static char g_hp_dlls[512];
static BYTE g_hp_entry_bytes[5];
static HANDLE g_hp_log = INVALID_HANDLE_VALUE;
static BYTE* g_hp_code;
static SIZE_T g_hp_code_left;

static void hp_log(const char* fmt, ...)
{
    if (g_hp_log == INVALID_HANDLE_VALUE)
        return;

    char line[512];
    va_list args;
    va_start(args, fmt);
    int len = _vsnprintf(line, sizeof(line) - 3, fmt, args);
    va_end(args);

    /* A text that doesn't fit comes back as -1 with no terminator: keep the part that fit. */
    if (len < 0 || len > (int)sizeof(line) - 3)
        len = (int)sizeof(line) - 3;

    line[len++] = '\r';
    line[len++] = '\n';

    DWORD written;
    WriteFile(g_hp_log, line, (DWORD)len, &written, NULL);
}

/* The game folder, ending in a backslash, as wide characters: a folder name with letters outside this PC's
   Windows language (e.g. Korean on an English PC) comes back as '?' through the ANSI calls. False if too long. */
static BOOL hp_game_dir(WCHAR* dir, size_t room)
{
    DWORD n = GetModuleFileNameW(NULL, dir, (DWORD)room);
    WCHAR* slash = (n && n < room) ? wcsrchr(dir, L'\\') : NULL;

    if (!slash)
        return FALSE;

    slash[1] = 0;
    return TRUE;
}

static void hp_open_log(void)
{
    WCHAR path[MAX_PATH];

    if (!hp_game_dir(path, MAX_PATH) || wcslen(path) + 24 >= MAX_PATH)
        return;

    wcscat(path, L"debug");
    CreateDirectoryW(path, NULL);
    wcscat(path, L"\\hookplace.txt");

    g_hp_log = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* Executable memory for the stubs, handed out in order. */
static BYTE* hp_code_reserve(SIZE_T need)
{
    if (need > g_hp_code_left)
    {
        SIZE_T size = need > 0x100000 ? need : 0x100000;
        BYTE* block = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

        if (!block)
            return NULL;

        g_hp_code = block;
        g_hp_code_left = size;
    }

    return g_hp_code;
}

static void hp_code_commit(SIZE_T used)
{
    g_hp_code += used;
    g_hp_code_left -= used;
}

static BYTE* hp_put32(BYTE* p, DWORD value)
{
    memcpy(p, &value, 4);
    return p + 4;
}

/* opcode + rel32 to target, as written at p */
static BYTE* hp_put_rel(BYTE* p, BYTE opcode, DWORD target)
{
    *p++ = opcode;
    return hp_put32(p, target - (DWORD)(p + 4));
}

/* Restores the registers from the saved block, ESP last (a hook may have changed it):
 * popfd; pop edi; pop esi; pop ebp; pop eax (saved ESP); xchg eax, [esp+0Ch] (eax = saved EAX, its slot = ESP);
 * pop ebx; pop edx; pop ecx; pop esp. No instruction after popfd changes the flags. */
static const BYTE g_hp_restore[] = { 0x9D, 0x5F, 0x5E, 0x5D, 0x58, 0x87, 0x44, 0x24, 0x0C, 0x5B, 0x5A, 0x59, 0x5C };

#define HP_CALL_BLOCK_SIZE (2 + 5 + 1 + 5 + 3 + 2 + 2 + 6 + sizeof(g_hp_restore) + 7 + sizeof(g_hp_restore))

/* One hook function's call: save the registers, call it with the block, then either go on (it returned 0) or jump
 * where it said. The target is kept in the thread's TEB ArbitraryUserPointer (fs:[14h]) while the registers are
 * restored, so nothing is written below a changed ESP. */
static BYTE* hp_emit_call(BYTE* p, DWORD addr, void* func)
{
    *p++ = 0x60;                                   /* pushad */
    *p++ = 0x9C;                                   /* pushfd */
    *p++ = 0x68; p = hp_put32(p, addr);            /* push addr (the block's origin) */
    *p++ = 0x54;                                   /* push esp (the block) */
    p = hp_put_rel(p, 0xE8, (DWORD)func);          /* call func */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x08;         /* add esp, 8 */
    *p++ = 0x85; *p++ = 0xC0;                      /* test eax, eax */
    *p++ = 0x74; *p++ = (BYTE)(6 + sizeof(g_hp_restore) + 7);   /* jz next */
    *p++ = 0x64; *p++ = 0xA3; p = hp_put32(p, 0x14);            /* mov fs:[14h], eax */
    memcpy(p, g_hp_restore, sizeof(g_hp_restore)); p += sizeof(g_hp_restore);
    *p++ = 0x64; *p++ = 0xFF; *p++ = 0x25; p = hp_put32(p, 0x14); /* jmp fs:[14h] */
    memcpy(p, g_hp_restore, sizeof(g_hp_restore)); p += sizeof(g_hp_restore);   /* next: */
    return p;
}

#define HP_MAX_COPY 255   /* longest hooked byte run hp_copy_code takes */

static int hp_inside(DWORD target, DWORD addr, DWORD size)
{
    return target >= addr && target < addr + size;
}

/* Copies the bytes [addr, addr+size) to dst as code that runs the same from dst. Returns the bytes written, -1 when an
 * instruction can't be moved. */
static int hp_copy_code(BYTE* dst, DWORD addr, DWORD size, const char* name, int* warnings)
{
    BYTE* src = (BYTE*)addr;
    BYTE* end = src + size;
    BYTE* d = dst;
    /* Where each instruction of the hooked bytes starts in the copy (short jumps are widened, so offsets move). A
     * relative jump whose target is one of those instructions goes to the same instruction in the copy, as Syringe
     * does: a loop that ends in the hooked bytes keeps looping in the copy, not back through the hook. */
    LONG map[HP_MAX_COPY + 1];
    int pass;

    if (size > HP_MAX_COPY)
    {
        hp_log("ERROR %s at 0x%08X: size %u is more than %u bytes", name, addr, size, HP_MAX_COPY);
        return -1;
    }

    for (pass = 0; pass < 2; pass++)
    {
    LONG out = 0;

    if (pass == 0)
        for (DWORD k = 0; k <= size; k++)
            map[k] = -1;

    src = (BYTE*)addr;
    d = dst;

    while (src < end)
    {
        if (pass == 0)
            map[src - (BYTE*)addr] = out;

        BYTE op = src[0];
        DWORD len;
        DWORD target = 0;
        int relative = 1;

        if (op == 0xEB || (op >= 0x70 && op <= 0x7F))
        {
            len = 2;
            target = (DWORD)(src + 2) + (signed char)src[1];
        }
        else if (op == 0xE8 || op == 0xE9)
        {
            len = 5;
            target = (DWORD)(src + 5) + *(LONG UNALIGNED*)(src + 1);
        }
        else if (op == 0x0F && src[1] >= 0x80 && src[1] <= 0x8F)
        {
            len = 6;
            target = (DWORD)(src + 6) + *(LONG UNALIGNED*)(src + 2);
        }
        else if (op >= 0xE0 && op <= 0xE3)
        {
            hp_log("ERROR %s at 0x%08X: loop/jecxz at 0x%08X can't be moved", name, addr, (DWORD)src);
            return -1;
        }
        else
        {
            BYTE scratch[32];
            LONG extra = 0;
            BYTE* next = DetourCopyInstruction(scratch, NULL, src, NULL, &extra);

            if (!next || next <= src || next - src > 15)
            {
                hp_log("ERROR %s at 0x%08X: unknown instruction at 0x%08X", name, addr, (DWORD)src);
                return -1;
            }

            len = (DWORD)(next - src);
            relative = 0;
        }

        if (pass == 0)
        {
            /* the copy's length of this instruction, as pass 1 writes it */
            if (src + len > end)
                out += (LONG)(end - src);
            else if (relative && op == 0xEB)
                out += 5;
            else if (relative && op >= 0x70 && op <= 0x7F)
                out += 6;
            else
                out += (LONG)len;

            src += len;
            continue;
        }

        if (src + len > end)
        {
            /* The declared size ends inside this instruction: copy only the declared bytes, as declared. */
            memcpy(d, src, end - src);
            d += end - src;
            (*warnings)++;
            hp_log("note %s at 0x%08X: size %u ends inside the instruction at 0x%08X (%u bytes)",
                name, addr, size, (DWORD)src, len);
            break;
        }

        if (!relative)
        {
            LONG extra = 0;
            BYTE* next = DetourCopyInstruction(d, NULL, src, NULL, &extra);

            if (!next || extra)
            {
                hp_log("ERROR %s at 0x%08X: instruction at 0x%08X can't be moved", name, addr, (DWORD)src);
                return -1;
            }

            d += len;
        }
        else
        {
            if (hp_inside(target, addr, size) && target != (DWORD)src + len)
            {
                if (map[target - addr] >= 0)
                    target = (DWORD)dst + (DWORD)map[target - addr];   /* the same instruction in the copy */
                else
                {
                    (*warnings)++;
                    hp_log("note %s at 0x%08X: the jump at 0x%08X goes inside an instruction of the hooked bytes (0x%08X)",
                        name, addr, (DWORD)src, target);
                }
            }

            if (op == 0xEB)
                d = hp_put_rel(d, 0xE9, target);
            else if (op >= 0x70 && op <= 0x7F)
            {
                *d++ = 0x0F;
                d = hp_put_rel(d, (BYTE)(0x80 | (op & 0x0F)), target);
            }
            else if (op == 0x0F)
            {
                *d++ = 0x0F;
                d = hp_put_rel(d, src[1], target);
            }
            else
                d = hp_put_rel(d, op, target);
        }

        src += len;
    }
    }

    return (int)(d - dst);
}

static int hp_compare(const void* a, const void* b)
{
    const hookplace_hook* x = a;
    const hookplace_hook* y = b;

    if (x->addr != y->addr)
        return x->addr < y->addr ? -1 : 1;

    if (x->dll != y->dll)
        return x->dll - y->dll;

    return x->order - y->order;
}

/* The records of one loaded DLL's .syhks00 section (already relocated in memory). */
static hookplace_record* hp_records(HMODULE module, DWORD* count)
{
    BYTE* base = (BYTE*)module;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, section++)
    {
        if (memcmp(section->Name, ".syhks00", 8) == 0)
        {
            DWORD size = min(section->Misc.VirtualSize, section->SizeOfRawData);
            *count = size / sizeof(hookplace_record);
            return (hookplace_record*)(base + section->VirtualAddress);
        }
    }

    *count = 0;
    return NULL;
}

static void hp_fail(const char* what)
{
    hp_log("STOPPED: %s", what);

    if (g_hp_log != INVALID_HANDLE_VALUE)
        CloseHandle(g_hp_log);

    /* Started from Battle Lab.exe, the launcher says it in the player's language when it sees exit code 3; started
       any other way (Play.cmd by hand, play.sh), say it here, so the game never just fails to appear. It's safe at
       the entry point (no loader lock). */
    if (!GetEnvironmentVariableA("BATTLELAB_LAUNCHER", NULL, 0))
    {
        char text[512];
        _snprintf(text, sizeof(text) - 1,
            "Battle Lab's features couldn't be loaded into the game (%s).\n\n"
            "Phobos.dll may be missing or blocked, for example by your antivirus. "
            "Repair Battle Lab (in the launcher: Settings, then Repair), or check your antivirus.", what);
        text[sizeof(text) - 1] = 0;
        MessageBoxA(NULL, text, "Battle Lab", MB_ICONERROR | MB_SETFOREGROUND);
    }

    ExitProcess(3);
}

/* Runs at the game's entry point, before the game's own code. */
static void __cdecl hp_run(void)
{
    DWORD old;
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    VirtualProtect((void*)HOOKPLACE_HOST_ENTRY, 5, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)HOOKPLACE_HOST_ENTRY, g_hp_entry_bytes, 5);
    VirtualProtect((void*)HOOKPLACE_HOST_ENTRY, 5, old, &old);

    hp_open_log();
    hp_log("hooks placed by the display DLL; hook DLLs: %s", g_hp_dlls);

    WCHAR dir[MAX_PATH];

    if (!hp_game_dir(dir, MAX_PATH))
        hp_fail("no game folder");

    HMODULE modules[HOOKPLACE_MAX_DLLS];
    char names[HOOKPLACE_MAX_DLLS][64];
    DWORD counts[HOOKPLACE_MAX_DLLS];
    int dll_count = 0;
    DWORD total = 0;

    char list[512];
    strncpy(list, g_hp_dlls, sizeof(list) - 1);
    list[sizeof(list) - 1] = 0;

    for (char* tok = strtok(list, ",;"); tok; tok = strtok(NULL, ",;"))
    {
        while (*tok == ' ')
            tok++;

        size_t len = strlen(tok);

        while (len && tok[len - 1] == ' ')
            tok[--len] = 0;

        if (!len)
            continue;

        if (dll_count == HOOKPLACE_MAX_DLLS || len >= sizeof(names[0]) || wcslen(dir) + len >= MAX_PATH)
            hp_fail("too many hook DLLs, or a name too long");

        WCHAR path[MAX_PATH];
        size_t at = wcslen(dir);
        wcscpy(path, dir);

        if (!MultiByteToWideChar(CP_ACP, 0, tok, -1, path + at, (int)(MAX_PATH - at)))
            hp_fail("a hook DLL name can't be read");

        HMODULE module = LoadLibraryW(path);

        if (!module)
        {
            hp_log("could not load %s from the game folder (error %lu)", tok, GetLastError());
            hp_fail("a hook DLL didn't load");
        }

        /* The behaviour the hooks get (see the top of this file), announced the way the DLLs check for it. */
        static const char* const features[] = { "ESPModification", "ZFPreservation", "ReladdrInstructionFixup" };

        for (int f = 0; f < 3; f++)
        {
            BYTE* flag = (BYTE*)GetProcAddress(module, features[f]);

            if (flag)
            {
                VirtualProtect(flag, 1, PAGE_READWRITE, &old);
                *flag = 1;
                VirtualProtect(flag, 1, old, &old);
            }
        }

        strcpy(names[dll_count], tok);
        modules[dll_count] = module;
        hp_records(module, &counts[dll_count]);
        total += counts[dll_count];
        dll_count++;
    }

    if (!dll_count)
        hp_fail("no hook DLLs named");

    LARGE_INTEGER t_loaded;
    QueryPerformanceCounter(&t_loaded);

    hookplace_hook* hooks = HeapAlloc(GetProcessHeap(), 0, (total ? total : 1) * sizeof(hookplace_hook));

    if (!hooks)
        hp_fail("out of memory");

    DWORD hook_count = 0;
    int missing = 0;

    /* Test switch: the hook whose export has this name counts as missing (a placement error), so a test can check
       that the game stops with the message instead of running without it. */
    char test_missing[64];
    DWORD tn = GetEnvironmentVariableA("YRQOL_TEST_HOOK_MISSING", test_missing, sizeof(test_missing));

    if (tn == 0 || tn >= sizeof(test_missing))
        test_missing[0] = 0;

    for (int i = 0; i < dll_count; i++)
    {
        DWORD count;
        hookplace_record* rec = hp_records(modules[i], &count);
        DWORD used = 0;

        for (DWORD r = 0; r < count; r++)
        {
            if (!rec[r].addr)
                continue;

            void* func = rec[r].name ? (void*)GetProcAddress(modules[i], rec[r].name) : NULL;

            if (test_missing[0] && rec[r].name && strcmp(rec[r].name, test_missing) == 0)
                func = NULL;

            if (!func)
            {
                missing++;
                hp_log("ERROR %s: hook 0x%08X '%s' has no export", names[i], rec[r].addr, rec[r].name ? rec[r].name : "?");
                continue;
            }

            hookplace_hook* h = &hooks[hook_count++];
            h->addr = rec[r].addr;
            h->size = rec[r].size;
            h->func = func;
            h->name = rec[r].name;
            h->dll = i;
            h->order = (int)r;
            used++;
        }

        hp_log("%s: %lu hooks", names[i], used);
    }

    qsort(hooks, hook_count, sizeof(hookplace_hook), hp_compare);

    int addresses = 0, warnings = 0, errors = missing;
    DWORD placed = 0;
    DWORD last_end = 0;

    for (DWORD i = 0; i < hook_count;)
    {
        DWORD addr = hooks[i].addr;
        DWORD size = 0;
        DWORD j = i;

        for (; j < hook_count && hooks[j].addr == addr; j++)
            size = max(size, hooks[j].size);

        DWORD site_len = max(size, 5);

        if (addr < last_end)
        {
            errors++;
            hp_log("ERROR %s at 0x%08X overlaps the hook before it, not placed", hooks[i].name, addr);
            i = j;
            continue;
        }

        BYTE* stub = hp_code_reserve((j - i) * HP_CALL_BLOCK_SIZE + size * 3 + 32);

        if (!stub)
            hp_fail("out of memory for the stubs");

        BYTE* p = stub;

        for (DWORD k = i; k < j; k++)
            p = hp_emit_call(p, addr, hooks[k].func);

        int copied = hp_copy_code(p, addr, size, hooks[i].name, &warnings);

        if (copied < 0)
        {
            errors++;
            i = j;
            continue;
        }

        p += copied;
        p = hp_put_rel(p, 0xE9, addr + site_len);   /* after the jump (and the NOPs) */
        hp_code_commit((SIZE_T)(p - stub));

        BYTE* site = (BYTE*)addr;
        VirtualProtect(site, site_len, PAGE_EXECUTE_READWRITE, &old);
        site[0] = 0xE9;
        *(LONG UNALIGNED*)(site + 1) = (LONG)((DWORD)stub - (addr + 5));

        for (DWORD b = 5; b < size; b++)
            site[b] = 0x90;

        VirtualProtect(site, site_len, old, &old);

        last_end = addr + site_len;
        addresses++;
        placed += j - i;
        i = j;
    }

    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    HeapFree(GetProcessHeap(), 0, hooks);

    QueryPerformanceCounter(&t1);
    hp_log("placed %lu hooks at %d addresses; %d errors, %d notes; %.1f ms (loading the DLLs %.1f ms, placing %.1f ms)",
        placed, addresses, errors, warnings,
        (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart,
        (double)(t_loaded.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart,
        (double)(t1.QuadPart - t_loaded.QuadPart) * 1000.0 / (double)freq.QuadPart);

    /* A hook that isn't placed leaves that feature out on this PC only (a byte-patched gamemd.exe with the same
       timestamp, a DLL without an export): such a game could join friends and desync. Stop instead, with the same
       message as a DLL that didn't load (exit code 3, the launcher says it). */
    if (errors > 0)
    {
        char what[96];
        _snprintf(what, sizeof(what) - 1, "%d hook%s couldn't be placed", errors, errors == 1 ? "" : "s");
        what[sizeof(what) - 1] = 0;
        hp_fail(what);
    }

    CloseHandle(g_hp_log);
    g_hp_log = INVALID_HANDLE_VALUE;
}

/* Hook DLLs were named but the hooks won't be placed: the game runs as plain Yuri's Revenge. Say why in the log
   (Battle Lab.exe notices the missing Phobos.dll and tells the player). */
static void hp_skip(const char* why)
{
    hp_open_log();
    hp_log("SKIPPED, no hooks placed: %s", why);

    if (g_hp_log != INVALID_HANDLE_VALUE)
    {
        CloseHandle(g_hp_log);
        g_hp_log = INVALID_HANDLE_VALUE;
    }
}

/* DllMain: only check the host and redirect its entry point (nothing else under the loader lock). */
void hookplace_init(void)
{
    char dlls[512];
    DWORD n = GetEnvironmentVariableA("BATTLELAB_HOOK_DLLS", dlls, sizeof(dlls));

    if (n == 0 || n >= sizeof(dlls))
    {
        strncpy(dlls, g_config.hook_dlls, sizeof(dlls) - 1);
        dlls[sizeof(dlls) - 1] = 0;
    }

    char* s = dlls;

    while (*s == ' ')
        s++;

    if (!*s)
        return;

    if (IsDebuggerPresent())   /* started by Syringe.exe: it places the hooks */
    {
        hp_skip("a debugger is attached (Syringe.exe places the hooks)");
        return;
    }

    BYTE* exe = (BYTE*)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(exe + ((IMAGE_DOS_HEADER*)exe)->e_lfanew);

    if (nt->FileHeader.TimeDateStamp != HOOKPLACE_HOST_TIMESTAMP ||
        (DWORD)exe + nt->OptionalHeader.AddressOfEntryPoint != HOOKPLACE_HOST_ENTRY)
    {
        hp_skip("gamemd.exe isn't the version the hooks are for (timestamp or entry point differ)");
        return;
    }

    BYTE* thunk = VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

    if (!thunk)
    {
        hp_skip("out of memory for the entry thunk");
        return;
    }

    strncpy(g_hp_dlls, s, sizeof(g_hp_dlls) - 1);

    /* pushad; pushfd; call hp_run; popfd; popad; jmp entry */
    BYTE* p = thunk;
    *p++ = 0x60;
    *p++ = 0x9C;
    p = hp_put_rel(p, 0xE8, (DWORD)hp_run);
    *p++ = 0x9D;
    *p++ = 0x61;
    p = hp_put_rel(p, 0xE9, HOOKPLACE_HOST_ENTRY);

    DWORD old;
    BYTE* entry = (BYTE*)HOOKPLACE_HOST_ENTRY;
    memcpy(g_hp_entry_bytes, entry, 5);
    VirtualProtect(entry, 5, PAGE_EXECUTE_READWRITE, &old);
    hp_put_rel(entry, 0xE9, (DWORD)thunk);
    VirtualProtect(entry, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), entry, 5);
}
