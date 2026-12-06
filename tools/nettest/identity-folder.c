/* The online identity's folder when the Windows account name has letters Windows' own language doesn't use (board
 * bug-online-identity-foreign-letters): files written there must be found again by the next start. The real yrqolnet.c;
 * no sockets, no game. Works in a folder of its own in TEMP. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define _CRT_NON_CONFORMING_SWPRINTFS
#include <winsock2.h>
#include <windows.h>
#include "yrqolnet.c"

static int failed;
static void check(const char* what, int ok) { printf("%s  identity-folder: %s\n", ok ? "ok  " : "FAIL", what); failed |= !ok; }

static void resolve(void) { g_ztdirResolved = 0; strcpy(g_ztdir, "zerotier"); zt_resolve_dir(); }

/* NAME: the folder YRQOL_ZT_HOME names, below TEMP\blnet. The identity is written by char path, as libzt does. A name
   with foreign letters and no short name (Windows gives the Polish one none) keeps it in the game folder. */
static void home(const WCHAR* top, const WCHAR* name, const char* what, int plain, int local)
{
	WCHAR dir[MAX_PATH], file[MAX_PATH];
	char path[MAX_PATH], first[MAX_PATH];
	_snwprintf(dir, MAX_PATH, L"%s\\%s", top, name);
	SetEnvironmentVariableW(L"YRQOL_ZT_HOME", local ? NULL : dir);
	if (local) SetEnvironmentVariableW(L"LOCALAPPDATA", dir);      /* as in a player's game: BattleLab\zerotier below it */
	const WCHAR* sub = local ? L"\\BattleLab" : L"";
	if (local) CreateDirectoryW(dir, NULL);
	resolve();
	strcpy(first, g_ztdir);
	snprintf(path, sizeof path, "%s\\identity.secret", g_ztdir);
	FILE* f = fopen(path, "w");
	if (f) { fputs("x", f); fclose(f); }
	_snwprintf(file, MAX_PATH, L"%s%s\\zerotier\\identity.secret", dir, sub);
	int const there = GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES;
	check(what, f && (there || (!plain && GetFileAttributesW(L"zerotier\\identity.secret") != INVALID_FILE_ATTRIBUTES)));
	printf("      (kept in %s)\n", there ? "the player's folder" : "the game folder");
	resolve();
	check("  the same folder after a restart", !strcmp(first, g_ztdir) && file_exists(g_ztdir, "identity.secret"));
	if (plain) check("  an ordinary name is not shortened", strstr(g_ztdir, "plain name") != NULL);
	DeleteFileW(file);
	DeleteFileW(L"zerotier\\identity.secret");
	RemoveDirectoryW(L"zerotier");
	_snwprintf(file, MAX_PATH, L"%s%s\\zerotier", dir, sub);
	RemoveDirectoryW(file);
	if (local) { _snwprintf(file, MAX_PATH, L"%s\\BattleLab", dir); RemoveDirectoryW(file); }
	RemoveDirectoryW(dir);
}

int main(void)
{
	WCHAR top[MAX_PATH];
	InitializeCriticalSection(&g_lock);
	GetTempPathW(MAX_PATH - 64, top);
	wcscat(top, L"blnet");
	CreateDirectoryW(top, NULL);
	SetCurrentDirectoryW(top);                        /* the "game folder": nothing to move from */
	SetEnvironmentVariableA("YRQOL_ZT_DIR", NULL);
	home(top, L"plain name", "ordinary name", 1, 0);
	home(top, L"\xBC30\xD2C0\xB7A9", "Korean name", 0, 0);
	home(top, L"\xD55C\xAD6D", "Korean account name (LOCALAPPDATA)", 0, 1);
	home(top, L"\x0141ukasz", "Polish name (best-fit letter)", 0, 0);
	SetCurrentDirectoryW(L"\\");
	RemoveDirectoryW(top);
	return failed;
}
