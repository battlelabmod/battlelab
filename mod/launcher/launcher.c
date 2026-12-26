// Battle Lab launcher ("Battle Lab.exe" in the game folder).
//
// Started with no arguments it opens the launcher window: Play, Check for updates, Settings (launcher options,
// Repair, Uninstall), links to the website and GitHub. Started with game arguments it starts the game at once
// (they go to Play.cmd, which adds the fixed game switches) and only shows "Starting Yuri's Revenge".
//
// Play.cmd is a batch file (it starts gamemd.exe; up to 0.2.x it started Syringe.exe, a console program): started
// from Explorer, a black console window stays up while the game loads. The launcher runs Play.cmd with no console.
//
// Updates: the newest GitHub release of the repo in tools/manifest.json release.sourceUrl (baked in by
// scripts/build-launcher.ps1). A newer tag offers the download of BattleLab-Setup.exe; it is checked against the
// release's BattleLab-Setup.exe.sha256 and its signature BattleLab-Setup.exe.sig (Battle Lab's release key, public
// half built in from release-pubkey.h), then run with --update (the setup's own "Repair or
// update", worded as an update) and --sha256 <what was checked> while the launcher closes; the setup checks its own
// file against that before it unpacks anything. No signature or a wrong one:
// refused, nothing is run. Repair and Uninstall hand over to "Repair or Uninstall.exe" the same way
// (mod/installer/installer.c). Every button is a real child BUTTON (owner drawn), so tests click them by id and
// read the hidden ID_STATE text. Test switches: --render DIR [SCALE%] writes every screen as a .bmp (drawn off
// screen, nothing is captured) and what doesn't fit to lint.txt, YRQOL_TEST_LANG=de|fr|ko|zh|en picks the language;
// --selftest-update FILE runs check + download + checksum with no window and never
// starts what it downloaded; YRQOL_TEST_UPDATE_API=http://127.0.0.1:PORT/... points the update check at a local
// test server (loopback only; a download is then never run).
//
// Every text the player sees is in the installed game's language: Tr / TrF (lang.h), mod/lang/launcher.
//
// What's in this file, in order (each part starts with a "// ------ name" line):
//   small helpers        version compare, is the game running, the status line
//   update source        which GitHub releases page the update check asks
//   http                 WinHTTP requests and downloads
//   the release answer   reading GitHub's JSON, checking the files' checksums and signature, downloading
//   drawing              the window, with the look shared with Setup (skin.h)
//   state and layout     what the window shows and where
//   actions              Play, Check for updates, Settings, links
//   test switches        screenshots and the update self-test, for scripts/test-launcher.py
//   join links           battlelab://join/<Room Code>, opened from Discord
//   start-up             wWinMain: arguments and the window
#define COBJMACROS   // C calls for the file boxes' COM interfaces (IFileDialog_Show and the like)
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wchar.h>
#include <ctype.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <tlhelp32.h>
#include "skin.h"   // the look shared with the setup: colours, fonts, buttons, the window frame
#include "skinbox.h"   // its message box
#include "safefile.h"   // shared with the setup: private temp folders, random names, SHA-256 of an open file
#include "mapcache.h"   // what the check said about the maps already here, so each is checked whole once
#include "mapname.h"    // the map file names a room can send (also built into the game)
#include "mapcheck.h"   // is a file a map the game can load (also built into the game for maps a host sends)
#include "modecheck.h"  // is a file a mode pack the game can take (custom modes)
#include "terrainpack.h" // the player's own copy of the Terrain Expansion, for the maps that need it
#include "packread.h"   // what a terrain pack holds, and whether it is sound
#include "packstore.h"  // where the terrain packs are kept, and in which order
#include "zipread.h"    // the files of a zip given to Import
#include "stockfiles.h"   // the stock game's files (scripts/mix.py STOCK_FILES): what a game that didn't start lacks
#ifdef YRQOL_TEST_KEY
#include "test_pubkey.h"     // test builds only (build-launcher.ps1 -TestPubKey, made by test-launcher.py): a throwaway key
#else
#include "release-pubkey.h"  // Battle Lab's release key, public half (scripts/release-key.ps1)
#endif
typedef char k_releasePubIs72Bytes[sizeof k_releasePub == 72 ? 1 : -1];

#define CLASS_NAME L"BattleLabLauncher"
#define TITLE Tr(L"Battle Lab: Yuri's Revenge")
#define MAINT_EXE L"Repair or Uninstall.exe"
#define SETUP_NAME L"BattleLab-Setup.exe"
#define INI_NAME L"BattleLabLauncher.ini"
#define GAME_DIR L"Game"   // install_apply.py GAME_DIR, installer.c GAME_DIR

enum { ID_MIN = 100, ID_CLOSE, ID_PLAY = 110, ID_UPDATE, ID_SETTINGS, ID_WEB, ID_GIT, ID_EXIT, ID_DISCORD, ID_KEYS, ID_MAPS, ID_MIMPORT,
	ID_A = 120, ID_B, ID_BACK = 130, ID_AUTO, ID_CLOSEPLAY, ID_FOLDER, ID_REPAIR, ID_UNINSTALL, ID_KEXPORT, ID_KIMPORT, ID_KFOLDER, ID_MFOLDER,
	ID_WIPE = 140, ID_UNYES, ID_UNNO, ID_STATE = 150, ID_UPDCMD, ID_NOTE, ID_MODES = 160, ID_DIMPORT, ID_DFOLDER, ID_MDELETE, ID_DDELETE, ID_IMPORTLIST, ID_DRAWN, ID_ROWS, ID_MEXPORT, ID_DEXPORT, ID_MFIRST };   // ID_UPDCMD: test mode, the update command not run; ID_NOTE: the status bar's note; ID_DRAWN: test builds, what the status bar last drew; ID_ROWS: the list on the Maps and Modes pages
enum { SC_HOME, SC_SETTINGS, SC_UNINSTALL, SC_KEYS, SC_MAPS, SC_MODES };
enum { U_IDLE, U_CHECKING, U_CURRENT, U_AVAILABLE, U_DOWNLOADING, U_VERIFYING, U_ERROR, U_OFF };
enum { PL_IDLE, PL_STARTING, PL_RUNNING, PL_FAILED };
// results of the update check / download
enum { R_NEWER, R_CURRENT, R_CONNECT, R_LIMIT, R_NONE, R_BAD, R_HASH, R_DISK, R_RUN, R_CANCEL, R_OK, R_SIG };
#define WM_APP_CHECK (WM_APP + 1)      // lParam = check_t*
#define WM_APP_PROGRESS (WM_APP + 2)
#define WM_APP_DOWNLOAD (WM_APP + 3)   // wParam = R_*, lParam = the verified file's handle (R_OK)
#define TIMER_TICK 1
#define TIMER_ANIM 2


typedef struct { wchar_t tag[32]; wchar_t notes[1500]; wchar_t exeUrl[700]; wchar_t shaUrl[700]; wchar_t sigUrl[700]; unsigned long long size; } release_t;
typedef struct { int code; BOOL silent; release_t rel; } check_t;

static HINSTANCE g_inst;
static HWND g_wnd;
static wchar_t g_dir[MAX_PATH];         // the folder this exe is in, with the trailing backslash
// The folder Play.cmd and the game are in, with the trailing backslash: g_dir + GAME_DIR in a setup install (board
// the Battle Lab folder holds only the launcher, the setup's copy, Licenses and Game), g_dir
// itself in the dev copy and in an earlier Battle Lab that its next repair hasn't moved into Game yet.
static wchar_t g_game[MAX_PATH];
static wchar_t g_ini[MAX_PATH];
static int g_screen, g_upd, g_play;
static BOOL g_newer;                    // a newer release is known (the Update button turns gold)
static release_t g_rel;
static wchar_t g_latest[32];            // "Newest" on the readout ("" = not checked)
static int g_err;                       // R_* for U_ERROR
static BOOL g_errDownload;
static BOOL g_autoCheck = TRUE, g_closeOnPlay = FALSE, g_wipe;   // The launcher stays open by default
static BOOL g_canMaint;                 // "Repair or Uninstall.exe" is here (a setup install, not the dev copy)
static BOOL g_direct;                   // started with game arguments: no launcher, just start the game
static HANDLE g_proc;                   // Play.cmd
static BOOL g_hookFail;                 // Play.cmd ended with exit code 3: the display DLL couldn't load the hook DLLs (hookplace.c)
static const wchar_t* HookFailText(void);
static BOOL g_plain;                    // the game's window came up without Phobos.dll loaded: plain Yuri's Revenge (other ddraw.dll, other gamemd.exe)
static const wchar_t* PlainText(void);
static const wchar_t* GenericFailText(void);
static DWORD g_playStart;
static wchar_t g_failText[1200];        // the failed screen's text when the game closed early: the file it names, the exit code
static wchar_t g_details[8000];         // Copy details on that screen (FailDiag): no folder names in it
static BOOL g_selftestFail;             // --selftest-faildiag: the original game folder is YRQOL_TEST_SOURCE
static int g_hover;                     // id of the button under the mouse (0 = none)
static wchar_t g_presets[400];          // the key presets' names, for the Keys screen
static int g_presetCount;               // how many (the tests read it on the state line)
static int g_mapCount;                  // how many custom maps (maps= on the state line)
static int g_dlCount;                   // how many downloaded from a host in a room (dl= on the state line)
static BOOL g_terrain;                  // the Terrain Expansion is in Custom Maps (tx= on the state line)
static int g_modeCount;                 // how many valid packs imported by hand (modes= on the state line)
static int g_dlModeCount;               // how many downloaded from a host in a room, Custom Modes\BLDL-<hex>.blmode (mdl= on the state line)
#define MODES_MAX 32                    // the most packs the game takes (CustomModes.cpp); past it the rest don't load
#define MODE_LIST_MAX 64
typedef struct { wchar_t file[MAX_PATH]; wchar_t item[120]; } mode_line;
static mode_line g_modeList[MODE_LIST_MAX];   // for Import, which refuses a pack that is there already
static int g_modeListCount;
// The list on the Maps and on the Modes page, one line each, in the order of the kinds. bad: a map the game leaves out of
// its list (those come first). name: what the player calls it; text: the whole line; file: its path.
typedef enum { ROW_HEAD, ROW_NONE, ROW_TERRAIN, ROW_OWN, ROW_HEAD_DL, ROW_NONE_DL, ROW_DL } row_kind;
typedef struct { row_kind kind; BOOL bad; int at; wchar_t name[200], text[280], file[MAX_PATH]; } list_row;   // at: the order it was added in
typedef struct { list_row* e; int count, room, stamp; } row_set;   // stamp: another one each time it is read anew
static row_set g_mapRows, g_modeRows;
static int g_rowStamp;
static wchar_t g_note[200];             // a line in the status bar until g_noteUntil
static DWORD g_noteUntil;
static BOOL g_noteStays;                // it says why something wasn't done: no time limit, it goes with the next action
static int g_noteOver;                  // the button under the mouse when the line came: its hint waits until the mouse goes to another one
static int g_importShown;               // ImportStep
static volatile LONG g_netBusy, g_cancel;
static volatile LONGLONG g_dlDone, g_dlTotal;
static int g_dlOk;                      // downloads that passed the checksum (shown to the tests in ID_STATE)
// update source
static BOOL g_updOk, g_test;
static wchar_t g_api[400], g_assetPrefix[400];

static HWND Ctl(int id) { return GetDlgItem(g_wnd, id); }

// ---------------------------------------------------------------- small helpers
static BOOL StartsWithI(const wchar_t* s, const wchar_t* prefix) { return _wcsnicmp(s, prefix, wcslen(prefix)) == 0; }
static BOOL EndsWith(const wchar_t* s, const wchar_t* suffix)
{
	size_t a = wcslen(s), b = wcslen(suffix);
	return a >= b && wcscmp(s + a - b, suffix) == 0;
}

// 1 when a is newer than b, -1 when older, 0 when equal: up to four dot-separated numbers ("0.10.0" > "0.9.0").
static int VerCmp(const wchar_t* a, const wchar_t* b)
{
	for (int i = 0; i < 4; i++) {
		unsigned long x = 0, y = 0;
		if (*a >= L'0' && *a <= L'9') { x = wcstoul(a, (wchar_t**)&a, 10); if (*a == L'.') a++; } else a = L"";
		if (*b >= L'0' && *b <= L'9') { y = wcstoul(b, (wchar_t**)&b, 10); if (*b == L'.') b++; } else b = L"";
		if (x != y) return x > y ? 1 : -1;
	}
	return 0;
}

// The game's window class. Test builds only (build-launcher.ps1 -TestPubKey): YRQOL_TEST_GAME_CLASS names another,
// so scripts/test-launcher.py can stand a copy of the launcher in for the game without a window yrbot would take
// for a real one.
static const wchar_t* GameClass(void)
{
#ifdef YRQOL_TEST_KEY
	static wchar_t cls[64];
	DWORD n = GetEnvironmentVariableW(L"YRQOL_TEST_GAME_CLASS", cls, 64);
	if (n > 0 && n < 64) return cls;
#endif
	return L"Yuri's Revenge";
}

// Two paths name the same file (volume and file id: no case, short-name or slash games).
static BOOL SameFile(const wchar_t* a, const wchar_t* b)
{
	BY_HANDLE_FILE_INFORMATION ia, ib;
	BOOL same = FALSE;
	HANDLE fa = CreateFileW(a, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
	HANDLE fb = CreateFileW(b, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
	if (fa != INVALID_HANDLE_VALUE && fb != INVALID_HANDLE_VALUE && GetFileInformationByHandle(fa, &ia) && GetFileInformationByHandle(fb, &ib))
		same = ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
	if (fa != INVALID_HANDLE_VALUE) CloseHandle(fa);
	if (fb != INVALID_HANDLE_VALUE) CloseHandle(fb);
	return same;
}

typedef struct { const wchar_t* exe; const wchar_t* cls; HWND found; } gamewin_t;

// EnumWindows callback for OurGameWindow: stops at the first window of the game class whose process runs g->exe.
static BOOL CALLBACK GameWindowEnum(HWND w, LPARAM lp)
{
	gamewin_t* g = (gamewin_t*)lp;
	wchar_t cls[64], path[1024];
	DWORD pid = 0, n = 1024;
	if (!GetClassNameW(w, cls, 64) || wcscmp(cls, g->cls) != 0) return TRUE;
	GetWindowThreadProcessId(w, &pid);
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!h) return TRUE;
	BOOL ok = QueryFullProcessImageNameW(h, 0, path, &n);
	CloseHandle(h);
	if (ok && SameFile(path, g->exe)) { g->found = w; return FALSE; }
	return TRUE;
}

// The window of the game in this folder (g_game's gamemd.exe), not just any "Yuri's Revenge" window on the PC
// (another copy of the game, vanilla or another mod, counted as ours, so Play
// never said the game didn't start). Play and the Room Code refuse while a game runs from this folder
// (GameRunningHere), so a window found here is the one this launcher started.
static HWND OurGameWindow(void)
{
	wchar_t exe[MAX_PATH];
	if (!PathPrintf(exe, MAX_PATH, L"%sgamemd.exe", g_game)) return NULL;
	gamewin_t g = { exe, GameClass(), NULL };
	EnumWindows(GameWindowEnum, (LPARAM)&g);
	return g.found;
}

static BOOL GameWindowShown(void)
{
	HWND w = OurGameWindow();
	return w && IsWindowVisible(w);
}

// The hook DLL whose presence in the game says Battle Lab is loaded. Test builds only: YRQOL_TEST_HOOK_MODULE names
// another, since test-launcher.py's stand-in game (a copy of the launcher) loads no Phobos.dll.
static const wchar_t* HookModuleName(void)
{
#ifdef YRQOL_TEST_KEY
	static wchar_t name[64];
	DWORD n = GetEnvironmentVariableW(L"YRQOL_TEST_HOOK_MODULE", name, 64);
	if (n > 0 && n < 64) return name;
#endif
	return L"Phobos.dll";
}

// The game's window is up: is Phobos.dll loaded in it? Our ddraw.dll loads it at the game's entry point, before the
// window. Not loaded = plain Yuri's Revenge: another ddraw.dll (a player's own, DDrawCompat, Wine's builtin), a
// gamemd.exe the hooks don't fit, or a debugger attached. 1 loaded, 0 not, -1 can't tell (then nothing is said).
static int HookModuleLoaded(HWND game)
{
	DWORD pid = 0;
	if (!game || !GetWindowThreadProcessId(game, &pid) || !pid) return -1;
	HANDLE snap = INVALID_HANDLE_VALUE;
	for (int i = 0; i < 5 && snap == INVALID_HANDLE_VALUE; i++) {   // ERROR_BAD_LENGTH: the process was loading a module
		snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
		if (snap == INVALID_HANDLE_VALUE && GetLastError() != ERROR_BAD_LENGTH) break;
	}
	if (snap == INVALID_HANDLE_VALUE) return -1;
	MODULEENTRY32W m = { sizeof m };
	int found = -1;
	if (Module32FirstW(snap, &m)) {
		found = 0;
		do {
			if (_wcsicmp(m.szModule, HookModuleName()) == 0) { found = 1; break; }
		} while (Module32NextW(snap, &m));
	}
	CloseHandle(snap);
	return found;
}

// The game (or Syringe) is running from this folder: its exe can't be opened for writing (the setup's own test).
static BOOL GameRunningHere(void)
{
	static const wchar_t* names[] = { L"gamemd.exe", L"Syringe.exe" };
	for (int i = 0; i < 2; i++) {
		wchar_t p[MAX_PATH];
		if (!PathPrintf(p, MAX_PATH, L"%s%s", g_game, names[i])) continue;
		HANDLE f = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
		if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
		else if (GetLastError() == ERROR_SHARING_VIOLATION) return TRUE;
	}
	return FALSE;
}

static void TrackHover(void);
static void NoteFor(const wchar_t* text, BOOL stays)
{
	wcsncpy_s(g_note, 200, text, _TRUNCATE);
	g_noteUntil = GetTickCount() + 8000;
	g_noteStays = stays;
	if (g_wnd) TrackHover();   // a file box or a menu may have closed with the mouse over another button
	g_noteOver = g_hover;
	if (g_wnd) SetWindowTextW(GetDlgItem(g_wnd, ID_NOTE), g_note);   // hidden: for the tests
	if (g_wnd) InvalidateRect(g_wnd, NULL, FALSE);
}

// What was done: 8 seconds. Why something wasn't: until the player's next action.
static void Note(const wchar_t* text) { NoteFor(text, FALSE); }
static void NoteNo(const wchar_t* text) { NoteFor(text, TRUE); }

// TrF for the status bar's one line, with a name (or a file's line, line > 0: its number goes in first) in quotes: a long
// name is cut short, so that the sentence after it still fits.
static void TrFit(wchar_t* out, size_t size, const wchar_t* english, int line, const wchar_t* name)
{
	wchar_t cut[128];
	size_t n = wcslen(name);
	HDC dc = GetDC(NULL);
	HGDIOBJ old = SelectObject(dc, g_fSmall);
	if (n > 120) n = 120;
	for (;; n--) {
		SIZE sz;
		if (n && IS_HIGH_SURROGATE(name[n - 1])) n--;
		swprintf_s(cut, 128, name[n] ? L"%.*s..." : L"%.*s", (int)n, name);
		if (line > 0) TrF(out, size, english, line, cut); else TrF(out, size, english, cut);
		if (n < 2 || (GetTextExtentPoint32W(dc, out, (int)wcslen(out), &sz) && sz.cx <= S(STATUS_W))) break;
	}
	SelectObject(dc, old);
	ReleaseDC(NULL, dc);
}

// ---------------------------------------------------------------- update source
// "https://github.com/<owner>/<repo>" -> the release API address and the only place a download may come from.
static void InitUpdateSource(void)
{
	wchar_t env[400];
	DWORD n = GetEnvironmentVariableW(L"YRQOL_TEST_UPDATE_API", env, 400);
	if (n > 0 && n < 400 && wcsncmp(env, L"http://127.0.0.1:", 17) == 0) {
		const wchar_t* slash = wcschr(env + 17, L'/');
		if (slash) {
			wcscpy_s(g_api, 400, env);
			wcsncpy_s(g_assetPrefix, 400, env, slash - env + 1);
			g_test = g_updOk = TRUE;
			return;
		}
	}
	const wchar_t* src = GEN_SOURCE_URL;
	if (!StartsWithI(src, L"https://github.com/")) return;
	wchar_t owner[100] = L"", repo[100] = L"";
	const wchar_t* p = src + 19;
	const wchar_t* q = wcschr(p, L'/');
	if (!q || q == p || q - p >= 100) return;
	wcsncpy_s(owner, 100, p, q - p);
	p = q + 1;
	q = wcschr(p, L'/');
	size_t len = q ? (size_t)(q - p) : wcslen(p);
	if (!len || len >= 100) return;
	wcsncpy_s(repo, 100, p, len);
	if (EndsWith(repo, L".git")) repo[wcslen(repo) - 4] = 0;
	for (const wchar_t* c = owner; *c; c++) if (!(iswalnum(*c) || *c == L'-' || *c == L'_' || *c == L'.')) return;
	for (const wchar_t* c = repo; *c; c++) if (!(iswalnum(*c) || *c == L'-' || *c == L'_' || *c == L'.')) return;
	if (!repo[0]) return;
	swprintf_s(g_api, 400, L"https://api.github.com/repos/%s/%s/releases/latest", owner, repo);
	swprintf_s(g_assetPrefix, 400, L"https://github.com/%s/%s/releases/download/", owner, repo);
	g_updOk = TRUE;
}

// ---------------------------------------------------------------- http
// GET url into memory (mem / memLen, at most memCap bytes) or into file (at most fileCap bytes). https only; plain
// http is taken for 127.0.0.1 in test mode alone. Returns 0 and the HTTP status, or a non-zero error.
static int HttpGet(const wchar_t* url, const wchar_t* accept, BYTE** mem, DWORD* memLen, DWORD memCap,
	HANDLE file, unsigned long long fileCap, int* status, BOOL progress)
{
	wchar_t host[256], path[2048], extra[2048];
	URL_COMPONENTS uc = { sizeof uc };
	uc.lpszHostName = host; uc.dwHostNameLength = 256;
	uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
	uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
	if (!WinHttpCrackUrl(url, 0, 0, &uc)) return 1;
	BOOL secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
	if (!secure && !(g_test && uc.nScheme == INTERNET_SCHEME_HTTP && wcscmp(host, L"127.0.0.1") == 0)) return 1;
	wcsncat_s(path, 2048, extra, _TRUNCATE);

	int err = 2;
	HINTERNET ses = WinHttpOpen(L"BattleLab-Launcher/" GEN_VERSION, 4 /* WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY */, NULL, NULL, 0);
	if (!ses) ses = WinHttpOpen(L"BattleLab-Launcher/" GEN_VERSION, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
	HINTERNET con = NULL, req = NULL;
	BYTE* buf = NULL;
	DWORD got = 0;
	if (!ses) goto done;
	WinHttpSetTimeouts(ses, 10000, 10000, 15000, 30000);
	con = WinHttpConnect(ses, host, uc.nPort, 0);
	if (!con) goto done;
	const wchar_t* types[] = { accept, NULL };
	req = WinHttpOpenRequest(con, L"GET", path, NULL, WINHTTP_NO_REFERER, types, secure ? WINHTTP_FLAG_SECURE : 0);
	if (!req) goto done;
	if (!secure) {
		DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
		WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never);
	}
	if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) goto done;
	if (!WinHttpReceiveResponse(req, NULL)) goto done;
	DWORD code = 0, sz = sizeof code;
	if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &sz, NULL)) goto done;
	*status = (int)code;
	if (progress) {
		wchar_t cl[32] = L"";
		sz = sizeof cl;
		g_dlDone = 0;
		g_dlTotal = WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, NULL, cl, &sz, NULL) ? _wcstoi64(cl, NULL, 10) : 0;
	}
	if (mem) { buf = (BYTE*)malloc(memCap + 1); if (!buf) goto done; }
	unsigned long long total = 0;
	DWORD lastPost = 0;
	for (;;) {
		BYTE chunk[16384];
		DWORD n = 0;
		if (g_cancel) { err = 3; goto done; }
		if (!WinHttpReadData(req, chunk, sizeof chunk, &n)) goto done;
		if (!n) break;
		total += n;
		if (mem) {
			if (got + n > memCap) goto done;   // more than this answer may be
			memcpy(buf + got, chunk, n);
			got += n;
		} else if (code == 200) {
			DWORD wrote = 0;
			if (total > fileCap) goto done;
			if (!WriteFile(file, chunk, n, &wrote, NULL) || wrote != n) { err = 4; goto done; }
		}
		if (progress) {
			g_dlDone = (LONGLONG)total;
			DWORD now = GetTickCount();
			if (now - lastPost > 80 && g_wnd) { lastPost = now; PostMessageW(g_wnd, WM_APP_PROGRESS, 0, 0); }
		}
	}
	if (mem) { buf[got] = 0; *mem = buf; *memLen = got; buf = NULL; }
	err = 0;
done:
	free(buf);
	if (req) WinHttpCloseHandle(req);
	if (con) WinHttpCloseHandle(con);
	if (ses) WinHttpCloseHandle(ses);
	return err;
}

// ---------------------------------------------------------------- the release answer (JSON)
// The value of "key": "..." after from, unescaped. A quote inside a JSON string is always written \", so the text
// "key" with its own quotes can only ever be a real key.
static const wchar_t* JsonStr(const wchar_t* from, const wchar_t* key, wchar_t* out, int cap)
{
	wchar_t pat[64];
	swprintf_s(pat, 64, L"\"%s\"", key);
	for (const wchar_t* p = from; (p = wcsstr(p, pat)) != NULL; p += wcslen(pat)) {
		const wchar_t* q = p + wcslen(pat);
		while (*q == L' ' || *q == L'\t' || *q == L'\r' || *q == L'\n') q++;
		if (*q != L':') continue;
		q++;
		while (*q == L' ' || *q == L'\t' || *q == L'\r' || *q == L'\n') q++;
		if (*q != L'"') continue;   // null, a number...
		q++;
		int n = 0;
		while (*q && *q != L'"') {
			wchar_t c = *q++;
			if (c == L'\\') {
				c = *q++;
				if (!c) { q--; break; }   // the text ends inside an escape: stay on its end
				if (c == L'n') c = L'\n';
				else if (c == L'r') c = L'\r';
				else if (c == L't') c = L'\t';
				else if (c == L'b' || c == L'f') c = L' ';
				else if (c == L'u') {
					wchar_t hex[5] = { 0 };
					int i = 0;
					while (i < 4 && iswxdigit(*q)) hex[i++] = *q++;
					c = i == 4 ? (wchar_t)wcstoul(hex, NULL, 16) : L' ';
					if (!c) c = L' ';
				}
			}
			if (n < cap - 1) out[n++] = c;
		}
		out[n] = 0;
		return *q ? q + 1 : q;
	}
	return NULL;
}

// Release notes for the screen: markdown headings and emphasis marks dropped, list dashes as bullets, no blank lines.
static void TidyNotes(wchar_t* s)
{
	wchar_t* w = s;
	BOOL lineStart = TRUE;
	for (const wchar_t* r = s; *r; r++) {
		wchar_t c = *r;
		if (c == L'\r') continue;
		if (lineStart) {
			if (c == L'\n' || c == L' ' || c == L'\t' || c == L'#') continue;
			if ((c == L'-' || c == L'*') && r[1] == L' ') { *w++ = 0x2022; *w++ = L' '; r++; lineStart = FALSE; continue; }
			lineStart = FALSE;
		}
		if (c == L'*' || c == L'`') continue;
		if (c == L'\n') lineStart = TRUE;
		*w++ = c;
	}
	while (w > s && (w[-1] == L'\n' || w[-1] == L' ')) w--;
	*w = 0;
}

// A download may only come from this repo's own release files (or the test server in test mode).
static BOOL UrlAllowed(const wchar_t* url, const wchar_t* fileName)
{
	size_t pre = wcslen(g_assetPrefix);
	if (!pre || wcslen(url) <= pre) return FALSE;
	if (g_test ? wcsncmp(url, g_assetPrefix, pre) != 0 : !StartsWithI(url, g_assetPrefix)) return FALSE;
	// After the prefix exactly "<tag>/<file>": one folder from a small alphabet, so no "..", query, escape or
	// second folder can lead anywhere else.
	const wchar_t* tag = url + pre;
	const wchar_t* slash = wcschr(tag, L'/');
	if (!slash || slash == tag || tag[0] == L'.' || wcscmp(slash + 1, fileName) != 0) return FALSE;
	for (const wchar_t* c = tag; c < slash; c++)
		if (!((*c >= L'0' && *c <= L'9') || (*c >= L'a' && *c <= L'z') || (*c >= L'A' && *c <= L'Z') || *c == L'.' || *c == L'-' || *c == L'_')) return FALSE;
	return TRUE;
}

static int CheckRelease(release_t* rel)
{
	BYTE* raw = NULL;
	DWORD len = 0;
	int status = 0;
	memset(rel, 0, sizeof *rel);
	if (HttpGet(g_api, L"application/vnd.github+json", &raw, &len, 1 << 20, NULL, 0, &status, FALSE)) return R_CONNECT;
	if (status != 200) { free(raw); return status == 404 ? R_NONE : status == 403 || status == 429 ? R_LIMIT : R_BAD; }
	int n = MultiByteToWideChar(CP_UTF8, 0, (const char*)raw, (int)len, NULL, 0);
	wchar_t* js = (wchar_t*)malloc((n + 1) * sizeof(wchar_t));
	if (!js) { free(raw); return R_BAD; }
	MultiByteToWideChar(CP_UTF8, 0, (const char*)raw, (int)len, js, n);
	js[n] = 0;
	free(raw);

	int result = R_BAD;
	wchar_t tag[64];
	if (JsonStr(js, L"tag_name", tag, 64)) {
		const wchar_t* v = tag[0] == L'v' || tag[0] == L'V' ? tag + 1 : tag;
		BOOL ok = *v >= L'0' && *v <= L'9' && wcslen(v) < 32;
		for (const wchar_t* c = v; *c; c++) if (!(iswalnum(*c) || *c == L'.' || *c == L'-')) ok = FALSE;
		if (ok) {
			wcscpy_s(rel->tag, 32, v);
			if (VerCmp(v, GEN_VERSION) <= 0) result = R_CURRENT;
			else {
				JsonStr(js, L"body", rel->notes, 1500);
				TidyNotes(rel->notes);
				wchar_t url[700];
				const wchar_t* p = js;
				while ((p = JsonStr(p, L"browser_download_url", url, 700)) != NULL) {
					if (wcslen(url) >= 699) continue;   // cut short by our buffer: not an address to trust
					if (UrlAllowed(url, SETUP_NAME)) {
						wcscpy_s(rel->exeUrl, 700, url);
						// this file's "size": the last one before its address (GitHub's order inside one asset)
						const wchar_t* at = NULL;
						for (const wchar_t* s = js; (s = wcsstr(s, L"\"size\"")) != NULL && s < p; s += 6) at = s;
						if (at) { at += 6; while (*at == L' ' || *at == L':') at++; rel->size = _wcstoui64(at, NULL, 10); }
					}
					else if (UrlAllowed(url, SETUP_NAME L".sha256")) wcscpy_s(rel->shaUrl, 700, url);
					else if (UrlAllowed(url, SETUP_NAME L".sig")) wcscpy_s(rel->sigUrl, 700, url);
				}
				// all three files from the same release folder: the checksum's address is the setup's plus ".sha256",
				// the signature's plus ".sig". A release without its signature is never offered (R_SIG).
				size_t el = wcslen(rel->exeUrl);
				result = el && wcsncmp(rel->shaUrl, rel->exeUrl, el) == 0 && wcscmp(rel->shaUrl + el, L".sha256") == 0 ? R_NEWER : R_BAD;
				if (result == R_NEWER && !(wcsncmp(rel->sigUrl, rel->exeUrl, el) == 0 && wcscmp(rel->sigUrl + el, L".sig") == 0)) result = R_SIG;
			}
		}
	}
	free(js);
	return result;
}

static BOOL Sha256Mem(const void* data, DWORD len, BYTE out[32])
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	BOOL ok = FALSE;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return FALSE;
	if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
		ok = BCryptHashData(h, (PUCHAR)data, len, 0) >= 0 && BCryptFinishHash(h, out, 32, 0) >= 0;
		BCryptDestroyHash(h);
	}
	BCryptCloseAlgorithmProvider(alg, 0);
	return ok;
}

// The release's signature (BattleLab-Setup.exe.sig, scripts/package-release.ps1): ECDSA P-256 with Battle Lab's
// release key over the SHA-256 of the text "BattleLab-Setup.exe\n<version>\n<the setup's SHA-256, lowercase hex>\n",
// as the 64 bytes r||s that BCrypt uses (not DER). The version is the release's tag without its "v", so an older
// signed setup can't be passed off as a newer release. TRUE only when it verifies with the key built in.
static BOOL SignatureOk(const BYTE fileHash[32], const wchar_t* version, const BYTE* sig, DWORD sigLen)
{
	char msg[160];
	BYTE digest[32];
	if (sigLen != 64 || wcslen(version) >= 32) return FALSE;
	int n = sprintf_s(msg, sizeof msg, "BattleLab-Setup.exe\n%ls\n", version);
	if (n <= 0) return FALSE;
	for (int i = 0; i < 32; i++) n += sprintf_s(msg + n, sizeof msg - n, "%02x", fileHash[i]);
	msg[n++] = '\n';
	if (!Sha256Mem(msg, (DWORD)n, digest)) return FALSE;
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_KEY_HANDLE key = NULL;
	BOOL ok = FALSE;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) < 0) return FALSE;
	if (BCryptImportKeyPair(alg, NULL, BCRYPT_ECCPUBLIC_BLOB, &key, (PUCHAR)k_releasePub, sizeof k_releasePub, 0) >= 0) {
		ok = BCryptVerifySignature(key, NULL, digest, 32, (PUCHAR)sig, 64, 0) == 0;   // STATUS_SUCCESS, nothing else
		BCryptDestroyKey(key);
	}
	BCryptCloseAlgorithmProvider(alg, 0);
	return ok;
}

// A downloaded setup goes: the file, then its own folder (empty by then; RemoveDirectory never takes anything else).
static void DropDownload(const wchar_t* path)
{
	wchar_t dir[MAX_PATH];
	DeleteFileW(path);
	wcscpy_s(dir, MAX_PATH, path);
	wchar_t* slash = wcsrchr(dir, L'\\');
	if (slash) { *slash = 0; RemoveDirectoryW(dir); }
}

// Downloads the release's setup and checks it against the release's .sha256 and its signature (.sig). On R_OK,
// *verified is the file, open for reading with writers locked out, so what was checked is what gets run, and
// hash is its SHA-256 (the setup gets it as --sha256 and checks its own file against it before it reads anything
// from it). The file is %TEMP%\BattleLab-Update-<random>\BattleLab-Setup.exe, in a
// folder made new for it that only this Windows user can open.
static int DownloadRelease(const release_t* rel, wchar_t* path, HANDLE* verified, BYTE hash[32])
{
	wchar_t tmp[MAX_PATH], dir[MAX_PATH], rnd[17];
	int status = 0;
	*verified = INVALID_HANDLE_VALUE;
	if (!UrlAllowed(rel->exeUrl, SETUP_NAME) || !UrlAllowed(rel->shaUrl, SETUP_NAME L".sha256")) return R_BAD;
	if (!UrlAllowed(rel->sigUrl, SETUP_NAME L".sig")) return R_SIG;
	// a folder name nobody can guess, made new (one already there = R_DISK), and CREATE_NEW below
	DWORD tn = GetTempPathW(MAX_PATH, tmp);
	if (!tn || tn > MAX_PATH - 64 || !RandomHex16(rnd)) return R_DISK;
	swprintf_s(dir, MAX_PATH, L"%sBattleLab-Update-%s", tmp, rnd);
	swprintf_s(path, MAX_PATH, L"%s\\" SETUP_NAME, dir);

	BYTE* sha = NULL;
	DWORD shaLen = 0;
	int e = HttpGet(rel->shaUrl, L"*/*", &sha, &shaLen, 4096, NULL, 0, &status, FALSE);
	if (e || status != 200) { free(sha); return e == 3 ? R_CANCEL : R_CONNECT; }
	BYTE want[32];
	BOOL hexOk = shaLen >= 64;
	for (int i = 0; hexOk && i < 32; i++) {
		char two[3] = { (char)sha[i * 2], (char)sha[i * 2 + 1], 0 }, *end;
		want[i] = (BYTE)strtoul(two, &end, 16);
		if (end != two + 2 || !isxdigit((unsigned char)two[0]) || !isxdigit((unsigned char)two[1])) hexOk = FALSE;
	}
	free(sha);
	if (!hexOk) return R_BAD;

	// the signature: exactly 64 bytes (r||s); gone from the release = refused like a wrong one
	BYTE* sigData = NULL;
	DWORD sigLen = 0;
	BYTE sig[64];
	e = HttpGet(rel->sigUrl, L"*/*", &sigData, &sigLen, 4096, NULL, 0, &status, FALSE);
	if (e || status != 200) { free(sigData); return e == 3 ? R_CANCEL : !e && status == 404 ? R_SIG : R_CONNECT; }
	BOOL sigOk = sigLen == sizeof sig;
	if (sigOk) memcpy(sig, sigData, sizeof sig);
	free(sigData);
	if (!sigOk) return R_SIG;

	if (!MakePrivateDir(dir)) return R_DISK;
	HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) { RemoveDirectoryW(dir); return R_DISK; }
	e = HttpGet(rel->exeUrl, L"application/octet-stream", NULL, NULL, 0, f, 600ull * 1024 * 1024, &status, TRUE);
	CloseHandle(f);
	int result = e == 3 ? R_CANCEL : e == 4 ? R_DISK : e || status != 200 ? R_CONNECT : R_OK;
	if (result == R_OK) {
		BYTE have[32];
		if (g_wnd) PostMessageW(g_wnd, WM_APP_PROGRESS, 1, 0);
		f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (f == INVALID_HANDLE_VALUE) result = R_DISK;
		else if (!Sha256File(f, have) || memcmp(have, want, 32) != 0) { CloseHandle(f); result = R_HASH; }
		else if (!SignatureOk(have, rel->tag, sig, sizeof sig)) { CloseHandle(f); result = R_SIG; }
		else { *verified = f; memcpy(hash, have, 32); }
	}
	if (result != R_OK) DropDownload(path);
	return result;
}

static wchar_t g_dlPath[MAX_PATH];
static BYTE g_dlHash[32];   // the SHA-256 DownloadRelease verified for g_dlPath

// This launcher's folder as the setup's --dir takes it: no trailing backslash (before a closing quote it would escape
// it), except at a drive's top ("C:\." there). The setup works only on the registered install and refuses another
// copy.
static void DirArg(wchar_t* out, size_t size)
{
	wcscpy_s(out, size, g_dir);
	size_t n = wcslen(out);
	if (n && out[n - 1] == L'\\') out[--n] = 0;
	if (n == 2 && out[1] == L':') wcscat_s(out, size, L"\\.");
}

// How the checked setup is started: an update, from its temp folder, told the checksum the launcher verified.
// UPDATE_CMD holds the longest download path and install folder with room to spare; FALSE (never a cut command,
// never swprintf_s ending the launcher) when it doesn't fit.
#define UPDATE_CMD (3 * MAX_PATH + 128)
static BOOL UpdateCommand(wchar_t* cmd, size_t size)
{
	wchar_t hex[65], dir[MAX_PATH + 2];
	HexOf32(g_dlHash, hex);
	DirArg(dir, MAX_PATH + 2);
	return PathPrintf(cmd, size, L"\"%s\" --update --from-temp --sha256 %s --dir \"%s\" --wait-pid %lu", g_dlPath, hex, dir, GetCurrentProcessId());
}

static DWORD WINAPI CheckThread(LPVOID p)
{
	check_t* c = (check_t*)p;
	c->code = CheckRelease(&c->rel);
	InterlockedExchange(&g_netBusy, 0);
	if (!PostMessageW(g_wnd, WM_APP_CHECK, 0, (LPARAM)c)) free(c);
	return 0;
}

// The checked download waits here for whoever takes it first: the window (WM_APP_DOWNLOAD), or the thread itself or
// the launcher's exit when the window has gone. Whoever takes it closes it; the others find nothing (board
// closed while the download was being checked, the file stayed in %TEMP%).
static volatile LONG g_dlPending;
static HANDLE g_dlFile = INVALID_HANDLE_VALUE;

static HANDLE TakeDownload(void)
{
	return InterlockedExchange(&g_dlPending, 0) ? g_dlFile : INVALID_HANDLE_VALUE;
}

static void DiscardDownload(void)
{
	HANDLE f = TakeDownload();
	if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); DropDownload(g_dlPath); }
}

static DWORD WINAPI DownloadThread(LPVOID p)
{
	release_t* rel = (release_t*)p;
	HANDLE f = INVALID_HANDLE_VALUE;
	int r = DownloadRelease(rel, g_dlPath, &f, g_dlHash);
	free(rel);
	if (r == R_OK) {
		g_dlFile = f;
		InterlockedExchange(&g_dlPending, 1);
		wchar_t hold[8];   // test mode: stay "checking the download" a while, so a test can close the window then
		if (g_test && GetEnvironmentVariableW(L"YRQOL_TEST_DL_HOLD", hold, 8)) Sleep((DWORD)_wtoi(hold));
	}
	// closed (or cancelled) meanwhile: nobody will run it
	if (g_cancel && r == R_OK) { DiscardDownload(); r = R_CANCEL; }
	if (!PostMessageW(g_wnd, WM_APP_DOWNLOAD, r, 0)) DiscardDownload();
	InterlockedExchange(&g_netBusy, 0);   // last: the launcher's exit waits for this, then discards what is left
	return 0;
}

// ---------------------------------------------------------------- drawing
static int KindOf(int id)
{
	switch (id) {
	case ID_MIN: case ID_CLOSE: return K_TB;
	case ID_PLAY: return K_PLAY;
	case ID_UPDATE: return g_newer && g_upd != U_DOWNLOADING && g_upd != U_VERIFYING ? K_GOLD : K_RED;
	case ID_A: return g_upd == U_AVAILABLE && g_play == PL_IDLE ? K_GOLD : K_RED;
	case ID_AUTO: case ID_CLOSEPLAY: case ID_WIPE: return K_CHECK;
	case ID_SETTINGS: case ID_EXIT: case ID_UNINSTALL: case ID_UNYES: return K_RED;
	}
	return K_STEEL;
}

static BOOL Checked(int id) { return id == ID_AUTO ? g_autoCheck : id == ID_CLOSEPLAY ? g_closeOnPlay : g_wipe; }

// One of our buttons, drawn into rc of dc (winTop: rc's top in window coordinates).
// A list's heading with how many it holds: "Your maps (152)".
static const wchar_t* Counted(wchar_t out[120], const wchar_t* heading, int count)
{
	_snwprintf_s(out, 120, _TRUNCATE, L"%s (%d)", heading, count);
	return out;
}

static void DrawBtn(HDC dc, RECT rc, int id, BOOL hover, BOOL down, BOOL disabled, BOOL focus, int winTop)
{
	int kind = KindOf(id);
	wchar_t text[80];
	GetWindowTextW(Ctl(id), text, 80);
	UINT f = (hover ? QB_HOVER : 0) | (down ? QB_DOWN : 0) | (disabled ? QB_DISABLED : 0) | (focus ? QB_FOCUS : 0)
		| (kind == K_CHECK && Checked(id) ? QB_CHECKED : 0) | (id == ID_CLOSE ? QB_CLOSE : 0)
		| (id == ID_UPDATE || id == ID_SETTINGS || id == ID_WEB || id == ID_GIT || id == ID_DISCORD || id == ID_EXIT ? QB_LEFT : 0)
		| (id == ID_WEB || id == ID_GIT || id == ID_DISCORD ? QB_EXT : 0) | (id == ID_DISCORD ? QB_DISCORD : 0);
	SkinButton(dc, rc, kind, text, f, winTop);
}

// ---------------------------------------------------------------- the list on the Maps and Modes pages
// A list box of Windows' own (arrow keys, first letters and screen readers work as anywhere) whose lines we draw, with a scroll bar of
// ours beside it: the window draws that and takes its clicks. One control for both pages, filled with the page's lines.
enum { ROW_H = 23, LIST_Y = 238, LIST_W = 418, LIST_BAR = 12 };
static int g_listScreen, g_listStamp;   // what is in the list box now
static BOOL g_barDrag;                  // the thumb is held, g_barAt below its top
static int g_barAt;

static const row_set* RowsHere(void) { return g_screen == SC_MAPS ? &g_mapRows : g_screen == SC_MODES ? &g_modeRows : NULL; }
static int RowsShown(void) { return g_screen == SC_MODES ? 10 : 12; }
static int ListMsg(UINT msg, WPARAM wp, LPARAM lp) { return (int)SendMessageW(Ctl(ID_ROWS), msg, wp, lp); }

// The line picked in the list, NULL = none.
static const list_row* Picked(void)
{
	const row_set* rows = RowsHere();
	int at = rows && g_listScreen == g_screen && g_listStamp == rows->stamp ? ListMsg(LB_GETCURSEL, 0, 0) : LB_ERR;
	return at >= 0 && at < rows->count ? &rows->e[at] : NULL;
}

// Is it a map or a mode, not a heading or the Terrain Expansion?
static BOOL OnePicked(void) { return Picked() && (Picked()->kind == ROW_OWN || Picked()->kind == ROW_DL); }

static BOOL DeletablePicked(void)
{
	const list_row* r = Picked();
	return OnePicked() || (r && r->kind == ROW_TERRAIN) || (r && r->kind == ROW_HEAD_DL && g_screen == SC_MAPS && g_dlCount > 0);
}

// The terrain packs on the Maps page (one line each, in the player's order), and whether the picked line is one that isn't first.
static int TerrainRows(void)
{
	int n = 0;
	for (int i = 0; i < g_mapRows.count; i++) n += g_mapRows.e[i].kind == ROW_TERRAIN;
	return n;
}

static BOOL FirstablePicked(void)
{
	const list_row* r = g_screen == SC_MAPS ? Picked() : NULL;
	return r && r->kind == ROW_TERRAIN && r > g_mapRows.e && r[-1].kind == ROW_TERRAIN;
}

static RECT ListFrame(void)
{
	RECT r = { S(SCR_X), S(LIST_Y), S(SCR_X + LIST_W), S(LIST_Y) + RowsShown() * S(ROW_H) + 2 * PX };
	return r;
}

// Where the scroll bar and its thumb are; FALSE = every line is in view, no bar.
static BOOL ListBar(RECT* bar, RECT* thumb)
{
	const row_set* rows = RowsHere();
	int count = rows ? rows->count : 0, shown = RowsShown();
	RECT f = ListFrame();
	SetRect(bar, f.right - PX - S(LIST_BAR), f.top + PX, f.right - PX, f.bottom - PX);
	*thumb = *bar;
	if (count <= shown) return FALSE;
	int high = bar->bottom - bar->top, t = MulDiv(high, shown, count);
	if (t < S(24)) t = S(24);
	thumb->top += MulDiv(high - t, ListMsg(LB_GETTOPINDEX, 0, 0), count - shown);
	thumb->bottom = thumb->top + t;
	return TRUE;
}

static void ListScroll(int top)
{
	const row_set* rows = RowsHere();
	RECT f = ListFrame();
	if (!rows) return;
	if (top > rows->count - RowsShown()) top = rows->count - RowsShown();
	ListMsg(LB_SETTOPINDEX, top < 0 ? 0 : top, 0);
	InvalidateRect(g_wnd, &f, FALSE);
}

// The mouse on the scroll bar: hold the thumb, or press above or below it for a page. TRUE = it was ours.
static BOOL ListPress(POINT p)
{
	RECT bar, thumb;
	if (!RowsHere() || !ListBar(&bar, &thumb) || !PtInRect(&bar, p)) return FALSE;
	if (PtInRect(&thumb, p)) { g_barDrag = TRUE; g_barAt = p.y - thumb.top; SetCapture(g_wnd); }
	else ListScroll(ListMsg(LB_GETTOPINDEX, 0, 0) + (p.y < thumb.top ? -RowsShown() : RowsShown()));
	return TRUE;
}

static void ListDrag(int y)
{
	RECT bar, thumb;
	if (!RowsHere() || !ListBar(&bar, &thumb)) return;
	int room = (bar.bottom - bar.top) - (thumb.bottom - thumb.top);
	if (room > 0) ListScroll(MulDiv(max(0, y - g_barAt - bar.top), RowsHere()->count - RowsShown(), room));
}

// The page's lines into the list box when they changed or the page did. After a change on the same page nothing is picked, so a second
// press on Delete deletes nothing, and the list stays where it was scrolled to.
static void ListFill(void)
{
	const row_set* rows = RowsHere();
	if (!rows) { g_listScreen = 0; return; }
	ListMsg(LB_SETITEMHEIGHT, 0, S(ROW_H));
	if (g_listScreen == g_screen && g_listStamp == rows->stamp) return;
	int top = g_listScreen == g_screen ? ListMsg(LB_GETTOPINDEX, 0, 0) : 0;
	ListMsg(WM_SETREDRAW, FALSE, 0);
	ListMsg(LB_RESETCONTENT, 0, 0);
	for (int i = 0; i < rows->count; i++) ListMsg(LB_ADDSTRING, 0, (LPARAM)rows->e[i].text);
	g_listScreen = g_screen;
	g_listStamp = rows->stamp;
	ListScroll(top);
	ListMsg(WM_SETREDRAW, TRUE, 0);
	InvalidateRect(Ctl(ID_ROWS), NULL, TRUE);
}

static void DrawRow(HDC dc, const RECT* rc, const list_row* r, BOOL picked, BOOL focus)
{
	BOOL head = r->kind == ROW_HEAD || r->kind == ROW_HEAD_DL, dim = r->bad || r->kind == ROW_NONE || r->kind == ROW_NONE_DL;
	int in = S(head ? 8 : 20);
	Fill(dc, rc->left, rc->top, rc->right, rc->bottom, picked ? C_PRI2 : C_FIELD);
	Txt(dc, head ? g_fBody : g_fSmall, head ? C_GOLDDIM : dim && !picked ? C_MUTED : C_TEXT, 0, r->text, rc->left + in, rc->top,
		rc->right - rc->left - in - S(4), rc->bottom - rc->top, DT_SINGLELINE | DT_VCENTER);
	if (focus) Bevel(dc, rc, C_GOLDDIM, C_GOLDDIM, PX);
}

// Its frame and scroll bar, on the page (PaintMain).
static void DrawListFrame(HDC dc)
{
	RECT f = ListFrame(), bar, thumb;
	Fill(dc, f.left, f.top, f.right, f.bottom, C_FIELD);
	Bevel(dc, &f, C_RULE, C_RULE, PX);
	if (!ListBar(&bar, &thumb)) return;
	Fill(dc, bar.left, bar.top, bar.right, bar.bottom, C_SCAN);
	Grad(dc, &thumb, C_STEEL1, C_STEEL2);
	Bevel(dc, &thumb, C_STEELHI, C_STEELLO, PX);
}

static const wchar_t* HintFor(int id)
{
	static wchar_t buf[120];
	switch (id) {
	case ID_PLAY: return Tr(L"Start Yuri's Revenge with Battle Lab.");
	case ID_UPDATE:
		if (!g_newer) return Tr(L"See if a newer Battle Lab is out.");
		TrF(buf, 120, L"Battle Lab %s is out. Click to update.", g_rel.tag);
		return buf;
	case ID_SETTINGS: return Tr(L"Launcher options, your keys and maps, repair and uninstall.");
	case ID_WEB: return IsWindowEnabled(Ctl(id)) ? Tr(L"Open the Battle Lab website in your browser.") : Tr(L"The website isn't set up yet.");
	case ID_DISCORD: return IsWindowEnabled(Ctl(id)) ? Tr(L"Join the community Discord.") : Tr(L"The community Discord isn't set up yet.");
	case ID_GIT: return IsWindowEnabled(Ctl(id)) ? Tr(L"Open Battle Lab's source code and releases on GitHub.") : Tr(L"The GitHub page isn't set up yet.");
	case ID_EXIT: case ID_CLOSE: return Tr(L"Close the launcher.");
	case ID_REPAIR: return g_canMaint ? Tr(L"Put back missing or broken files.") : Tr(L"Only for a copy installed with Battle Lab Setup.");
	case ID_UNINSTALL: return g_canMaint ? Tr(L"Remove Battle Lab from this PC.") : Tr(L"Only for a copy installed with Battle Lab Setup.");
	case ID_FOLDER: return Tr(L"Open the Battle Lab folder in Explorer.");
	case ID_KEYS: return Tr(L"Export your keys, or import a friend's.");
	case ID_KEXPORT: return Tr(L"Save the keys you use now to a file you can share.");
	case ID_KIMPORT: return Tr(L"Add a keys file to your presets.");
	case ID_KFOLDER: return Tr(L"Open the Keyboard Presets folder in Explorer.");
	case ID_MAPS: return Tr(L"Add, share or delete maps.");
	case ID_MIMPORT: case ID_DIMPORT: return Tr(L"Check maps, mode packs or a zip of them, and add them.");
	case ID_MFOLDER: return Tr(L"Open the Custom Maps folder, where your maps are, in Explorer.");
	case ID_MFIRST: return Tr(L"Pick a terrain pack, then use it first for a map that more than one of your packs fit.");
	case ID_MEXPORT: return Tr(L"Pick a map in the list, then save a copy you can share.");
	case ID_MDELETE: return Picked() && Picked()->kind == ROW_HEAD_DL ? Tr(L"Delete the maps you downloaded in rooms. A host can send them again.")
		: Tr(L"Pick a map to delete, or the Downloaded maps line to delete all of those.");
	case ID_ROWS: return Picked() ? Picked()->text : NULL;   // in full: the list cuts a long line
	case ID_MODES: return Tr(L"Add, share or delete game modes.");
	case ID_DFOLDER: return Tr(L"Open the Custom Modes folder in Explorer.");
	case ID_DEXPORT: return Tr(L"Pick a mode in the list, then save a copy you can share.");
	case ID_DDELETE: return Tr(L"Pick a mode to delete. It goes to the Recycle Bin if this drive has one.");
	}
	return NULL;
}

static const wchar_t* ErrText(void)
{
	switch (g_err) {
	case R_LIMIT: return Tr(L"GitHub is limiting requests from this network right now. Try again in an hour. You can still play.");
	case R_NONE: return Tr(L"No Battle Lab release has been published yet.");
	case R_BAD: return Tr(L"The newest release couldn't be read. Try again later, or get it from the GitHub page.");
	case R_HASH: return Tr(L"The download didn't match the released file, so it was thrown away. Try again.");
	case R_SIG: return Tr(L"The newest release isn't signed by Battle Lab, so it was not installed and nothing was run. Your Battle Lab is unchanged and you can still play.");
	case R_DISK: return Tr(L"The update couldn't be saved to your temporary folder. Free some disk space and try again.");
	case R_RUN: return Tr(L"The update was downloaded but couldn't be started. Try again.");
	}
	return Tr(L"GitHub didn't answer. Check your internet connection and try again. You can still play.");
}

// Everything but the buttons.
static void PaintMain(HDC dc)
{
	int px = PX;
	RECT r;
	SkinChrome(dc);

	int x = S(SCR_X), w = S(SCR_W), y;
	if (g_screen == SC_HOME) {
		SkinWordmark(dc);
		y = S(BODY_Y);
		wchar_t t[400];
		if (g_play == PL_STARTING) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"STARTING YURI'S REVENGE"), x, y, w, 0, DT_SINGLELINE);
			Bar(dc, x, y + S(44), w, S(20), -1);
			Txt(dc, g_fBody, C_MUTED, 0, Tr(L"Loading the game."), x, y + S(74), w, 0, DT_WORDBREAK);
		} else if (g_play == PL_RUNNING) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"YURI'S REVENGE IS RUNNING"), x, y, w, 0, DT_SINGLELINE);
			Txt(dc, g_fBody, C_TEXT, 0, Tr(L"The launcher is ready again when you leave the game."), x, y + S(42), w, 0, DT_WORDBREAK);
		} else if (g_play == PL_FAILED && g_plain) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"THE GAME RAN WITHOUT BATTLE LAB"), x, y, w, 0, DT_SINGLELINE);
			Txt(dc, g_fBody, C_TEXT, 0, PlainText(), x, y + S(42), w, 0, DT_WORDBREAK);
		} else if (g_play == PL_FAILED) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"THE GAME DIDN'T START"), x, y, w, 0, DT_SINGLELINE);
			Txt(dc, g_fBody, C_TEXT, 0, g_hookFail ? HookFailText() : g_failText[0] ? g_failText : GenericFailText(), x, y + S(42), w, 0, DT_WORDBREAK);
		} else if (g_upd == U_CHECKING) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"CHECKING FOR UPDATES"), x, y, w, 0, DT_SINGLELINE);
			Bar(dc, x, y + S(44), w, S(20), -1);
			Txt(dc, g_fBody, C_MUTED, 0, Tr(L"Asking GitHub for the newest Battle Lab release."), x, y + S(74), w, 0, DT_WORDBREAK);
		} else if (g_upd == U_CURRENT) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"YOU'RE UP TO DATE"), x, y, w, 0, DT_SINGLELINE);
			TrF(t, 400, L"Battle Lab %s is the newest version.", GEN_VERSION);
			Txt(dc, g_fBody, C_TEXT, 0, t, x, y + S(42), w, 0, DT_WORDBREAK);
		} else if (g_upd == U_OFF) {
			Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"UPDATES AREN'T SET UP YET"), x, y, w, 0, DT_SINGLELINE);
			Txt(dc, g_fBody, C_TEXT, 0, Tr(L"This build of Battle Lab has no release page to check. Nothing was sent anywhere."), x, y + S(42), w, 0, DT_WORDBREAK);
		} else if (g_upd == U_AVAILABLE) {
			TrF(t, 400, L"BATTLE LAB %s IS OUT", g_rel.tag);
			Txt(dc, g_fBig, C_GOLD, S(2), t, x, y, w, 0, DT_SINGLELINE);
			TrF(t, 400, L"You have %s. Online play needs everyone on the same version.", GEN_VERSION);
			Txt(dc, g_fBody, C_TEXT, 0, t, x, y + S(40), w, 0, DT_SINGLELINE);
			SetRect(&r, x, y + S(72), x + w, y + S(178));
			Fill(dc, r.left, r.top, r.right, r.bottom, RGB(0x15, 0x0e, 0x0d));
			Bevel(dc, &r, C_RULE, C_RULE, px);
			Txt(dc, g_fSmall, C_MUTED, 0, g_rel.notes[0] ? g_rel.notes : Tr(L"This release has no notes."), r.left + S(14), r.top + S(9), w - S(28), S(88), DT_WORDBREAK | DT_EDITCONTROL);
			if (g_rel.size) TrF(t, 400, L"Download: about %d MB. Your settings, saved games and friends stay.", (int)((g_rel.size + 524288) / 1048576));
			else TrF(t, 400, L"Your settings, saved games and friends stay.");
			Txt(dc, g_fSmall, C_MUTED, 0, t, x, y + S(188), w, 0, DT_SINGLELINE);
		} else if (g_upd == U_DOWNLOADING || g_upd == U_VERIFYING) {
			LONGLONG done = g_dlDone, total = g_dlTotal;
			int pct = g_upd == U_VERIFYING ? 100 : total > 0 ? (int)(done * 100 / total) : 0;
			TrF(t, 400, g_upd == U_VERIFYING ? TRN(L"CHECKING THE DOWNLOAD") : TRN(L"DOWNLOADING BATTLE LAB %s"), g_rel.tag);
			Txt(dc, g_fBig, C_GOLD, S(2), t, x, y, w, 0, DT_SINGLELINE);
			Bar(dc, x, y + S(44), w, S(20), g_upd == U_DOWNLOADING && total <= 0 ? -1 : pct);
			if (g_upd == U_VERIFYING) TrF(t, 400, L"Making sure the file is the one that was released.");
			else if (total > 0) TrF(t, 400, L"%d%% of %d MB", pct, (int)((total + 524288) / 1048576));
			else TrF(t, 400, L"%d MB", (int)(done / 1048576));
			Txt(dc, g_fBody, C_MUTED, 0, t, x, y + S(74), w, 0, DT_SINGLELINE);
		} else if (g_upd == U_ERROR) {
			Txt(dc, g_fBig, C_GOLD, S(2), g_err == R_SIG ? Tr(L"UPDATE REFUSED") : g_errDownload ? Tr(L"THE UPDATE DIDN'T DOWNLOAD") : Tr(L"COULDN'T CHECK FOR UPDATES"), x, y, w, 0, DT_SINGLELINE);
			Txt(dc, g_fBody, C_TEXT, 0, ErrText(), x, y + S(42), w, 0, DT_WORDBREAK);
		} else {
			TrF(t, 400, L"WHAT'S NEW IN %s", GEN_VERSION);
			Txt(dc, g_fHead, C_GOLDDIM, S(3), t, x, y, w, 0, DT_SINGLELINE);
			y += S(28);
			for (int i = 0; i < GEN_NEWS_COUNT; i++) {
				RECT m = { 0, 0, w - S(20), 0 };
				HFONT old = (HFONT)SelectObject(dc, g_fBody);
				const wchar_t* news = Tr(k_news[i]);
				UINT fmt = DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX;
				const wchar_t* lines = TxtLines(dc, news, w - S(20), &fmt);
				DrawTextW(dc, lines, -1, &m, fmt);

				SelectObject(dc, old);
				if (y + m.bottom > S(SCR_BOT)) { if (g_lint) Lint(L"left out", news); break; }
				Fill(dc, x + px, y + S(8), x + px + S(8), y + S(16), C_PRIHI);
				y += Txt(dc, g_fBody, C_TEXT, 0, news, x + S(20), y, w - S(20), 0, DT_WORDBREAK) + S(8);
			}
		}
	} else if (g_screen == SC_SETTINGS) {
		Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"SETTINGS"), x, S(SCR_Y), w, S(44), DT_SINGLELINE | DT_VCENTER);
		Txt(dc, g_fHead, C_GOLDDIM, S(3), Tr(L"LAUNCHER"), x, S(144), w, 0, DT_SINGLELINE);
		Fill(dc, x, S(167), x + w, S(167) + px, C_RULE);
		Txt(dc, g_fHead, C_GOLDDIM, S(3), Tr(L"INSTALLATION"), x, S(274), w, 0, DT_SINGLELINE);
		Fill(dc, x, S(297), x + w, S(297) + px, C_RULE);
		wchar_t folder[MAX_PATH];
		wcscpy_s(folder, MAX_PATH, g_dir);
		size_t n = wcslen(folder);
		if (n > 3) folder[n - 1] = 0;
		int tw = w - S(166);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Installed in"), x, S(307), tw, 0, DT_SINGLELINE);
		Txt(dc, g_fSmall, C_MUTED, 0, folder, x, S(330), tw, S(22), DT_SINGLELINE | DT_PATH_ELLIPSIS);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Repair"), x, S(365), tw, 0, DT_SINGLELINE);
		Txt(dc, g_fSmall, C_MUTED, 0, g_canMaint ? Tr(L"Puts back missing or broken files. Your settings, saved games and friends stay.")
			: Tr(L"This copy wasn't installed with Battle Lab Setup, so there is nothing to repair it from."), x, S(388), tw, S(44), DT_WORDBREAK);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Uninstall"), x, S(437), tw, 0, DT_SINGLELINE);
		Txt(dc, g_fSmall, C_MUTED, 0, Tr(L"Removes Battle Lab and its shortcuts. Your own Yuri's Revenge isn't touched."), x, S(460), tw, S(44), DT_WORDBREAK);
	} else if (g_screen == SC_KEYS) {
		Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"KEYS"), x, S(SCR_Y), w, S(44), DT_SINGLELINE | DT_VCENTER);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Share your keys, or use someone else's. In the game, pick a set on the Keyboard page under Key style."),
			x, S(140), w, 0, DT_WORDBREAK);
		Txt(dc, g_fHead, C_GOLDDIM, S(3), Tr(L"KEY PRESETS"), x, S(204), w, 0, DT_SINGLELINE);
		Fill(dc, x, S(227), x + w, S(227) + px, C_RULE);
		int tw = w - S(166);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Export"), x, S(237), tw, 0, DT_SINGLELINE);
		Txt(dc, g_fSmall, C_MUTED, 0, Tr(L"Saves the keys you use now to a file you can share."), x, S(260), tw, S(44), DT_WORDBREAK);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Import"), x, S(309), tw, 0, DT_SINGLELINE);
		Txt(dc, g_fSmall, C_MUTED, 0, Tr(L"Adds a keys file to your presets: an exported one, or someone's KeyboardMD.ini."), x, S(332), tw, S(44), DT_WORDBREAK);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Your presets"), x, S(381), tw, 0, DT_SINGLELINE);
		Txt(dc, g_fSmall, C_MUTED, 0, g_presets[0] ? g_presets : Tr(L"None yet."), x, S(404), tw, S(44), DT_WORDBREAK | DT_END_ELLIPSIS);
	} else if (g_screen == SC_MAPS) {
		Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"MAPS"), x, S(SCR_Y), w, S(44), DT_SINGLELINE | DT_VCENTER);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Add maps someone sent you, or pick one to share or delete. In the game, they are in the map list."),
			x, S(140), w, 0, DT_WORDBREAK);
		Txt(dc, g_fHead, C_GOLDDIM, S(3), Tr(L"CUSTOM MAPS"), x, S(204), w, 0, DT_SINGLELINE);
		Fill(dc, x, S(227), x + w, S(227) + px, C_RULE);
		DrawListFrame(dc);
	} else if (g_screen == SC_MODES) {
		Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"MODES"), x, S(SCR_Y), w, S(44), DT_SINGLELINE | DT_VCENTER);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Add game modes someone sent you, or pick one to share or delete."), x, S(140), w, 0, DT_WORDBREAK);
		Txt(dc, g_fHead, C_GOLDDIM, S(3), Tr(L"CUSTOM MODES"), x, S(204), w, 0, DT_SINGLELINE);
		Fill(dc, x, S(227), x + w, S(227) + px, C_RULE);
		DrawListFrame(dc);
		// at the game's limit the rest don't load: say so where it is seen (the room's chat line sends players here)
		if (g_modeCount + g_dlModeCount >= MODES_MAX)
			Txt(dc, g_fSmall, C_GOLD, 0, Tr(L"You have 32 modes, the most the game takes. Delete one before you add another."), x, S(478), w, S(40), DT_WORDBREAK | DT_END_ELLIPSIS);
		else Txt(dc, g_fSmall, C_MUTED, 0, Tr(L"Modes you add here can be played in rooms, and most of them in Skirmish too."), x, S(478), w, S(40), DT_WORDBREAK | DT_END_ELLIPSIS);
	} else {
		Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"UNINSTALL BATTLE LAB?"), x, S(SCR_Y), w, S(44), DT_SINGLELINE | DT_VCENTER);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Battle Lab, its shortcuts and its entry in Windows Settings › Apps are removed. Your own Yuri's Revenge isn't touched."),
			x, S(140), w, 0, DT_WORDBREAK);
		Txt(dc, g_fSmall, C_MUTED, 0, Tr(L"Left unticked, your saved games, screenshots, settings, key presets, maps and modes stay in the folder in case you come back."), x, S(254), w, 0, DT_WORDBREAK);
	}

	SkinReadout(dc, Tr(L"INSTALLED"), GEN_VERSION, Tr(L"NEWEST"), g_upd == U_CHECKING ? Tr(L"CHECKING") : g_latest[0] ? g_latest : Tr(L"NOT CHECKED"));
	// status bar: what the button under the mouse does (as the game's own menus do), else a notice or the download
	// (a fresh notice comes before the hint of the button it was pressed with, where the mouse still is)
	const wchar_t* hint = g_hover && !(g_note[0] && g_hover == g_noteOver) ? HintFor(g_hover) : NULL;
	BOOL note = !hint && g_note[0];
	wchar_t dl[120] = L"";
	LONGLONG sd = g_dlDone, st = g_dlTotal;   // the download thread writes these: read each once
	if (g_upd == U_DOWNLOADING && st > 0)
		TrF(dl, 120, L"Downloading Battle Lab %s: %d%% of %d MB", g_rel.tag, (int)(sd * 100 / st), (int)((st + 524288) / 1048576));
	else if (g_upd == U_DOWNLOADING) TrF(dl, 120, L"Downloading Battle Lab %s", g_rel.tag);
	const wchar_t* line = hint ? hint : note ? g_note : dl[0] ? dl : Tr(L"Ready.");
	SkinStatus(dc, line, note);
#ifdef YRQOL_TEST_KEY
	SetWindowTextW(GetDlgItem(g_wnd, ID_DRAWN), line);
#endif
}

// ---------------------------------------------------------------- state and layout
static void Place(int id, int x, int y, int w, int h, BOOL show)
{
	HWND c = Ctl(id);
	if (show) SkinPlace(c, x, y, w, h);
	ShowWindow(c, show ? SW_SHOWNA : SW_HIDE);
}

static void SetText(int id, const wchar_t* t)
{
	wchar_t now[80];
	GetWindowTextW(Ctl(id), now, 80);
	if (wcscmp(now, t)) SetWindowTextW(Ctl(id), t);
}

#define LIST_TEXT 600
static void ListAdd(wchar_t into[LIST_TEXT], const wchar_t* item);

// Shows, places, names and enables every button for the state we are in.
static void Layout(void)
{
	BOOL updating = g_upd == U_DOWNLOADING || g_upd == U_VERIFYING;
	BOOL busy = updating || g_play == PL_STARTING || g_play == PL_RUNNING;
	BOOL home = g_screen == SC_HOME, set = g_screen == SC_SETTINGS, un = g_screen == SC_UNINSTALL, keys = g_screen == SC_KEYS, maps = g_screen == SC_MAPS, modes = g_screen == SC_MODES;
	HWND focus = GetFocus();
	wchar_t t[120];

	Place(ID_MIN, 868, 0, 46, 36, TRUE);
	Place(ID_CLOSE, 914, 0, 46, 36, TRUE);
	Place(ID_PLAY, 682, 55, 264, 86, TRUE);
	Place(ID_UPDATE, 682, 149, 264, 44, TRUE);
	Place(ID_SETTINGS, 682, 201, 264, 44, TRUE);
	Place(ID_DISCORD, 682, 352, 264, 44, TRUE);
	Place(ID_WEB, 682, 404, 264, 44, TRUE);
	Place(ID_GIT, 682, 456, 264, 44, TRUE);
	Place(ID_EXIT, 682, 508, 264, 44, TRUE);

	SetText(ID_PLAY, g_play == PL_STARTING ? Tr(L"STARTING") : g_play == PL_RUNNING ? Tr(L"RUNNING") : Tr(L"PLAY"));
	if (g_newer) TrF(t, 80, L"UPDATE TO %s", g_rel.tag); else TrF(t, 80, L"CHECK FOR UPDATES");
	SetText(ID_UPDATE, t);
	EnableWindow(Ctl(ID_PLAY), !busy);
	EnableWindow(Ctl(ID_UPDATE), !busy);
	EnableWindow(Ctl(ID_SETTINGS), !busy);
	EnableWindow(Ctl(ID_WEB), StartsWithI(GEN_WEBSITE_URL, L"https://"));
	EnableWindow(Ctl(ID_GIT), StartsWithI(GEN_SOURCE_URL, L"https://"));
	EnableWindow(Ctl(ID_DISCORD), StartsWithI(GEN_DISCORD_URL, L"https://"));

	// the screen's own one or two buttons
	const wchar_t* a = NULL;
	const wchar_t* b = NULL;
	int by = BODY_Y + 100;
	if (home && g_play == PL_FAILED) { a = Tr(L"OK"); b = g_plain ? NULL : Tr(L"COPY DETAILS"); by = BODY_Y + 170; }   // the longer texts need room
	else if (home && g_play == PL_IDLE) {
		if (g_upd == U_CURRENT || g_upd == U_OFF) a = Tr(L"OK");
		else if (g_upd == U_AVAILABLE) { a = Tr(L"UPDATE NOW"); b = Tr(L"LATER"); by = BODY_Y + 222; }
		else if (g_upd == U_DOWNLOADING) { b = Tr(L"CANCEL"); by = BODY_Y + 114; }
		else if (g_upd == U_ERROR) { a = Tr(L"TRY AGAIN"); b = Tr(L"CLOSE"); by = BODY_Y + 112; }
	}
	if (a) SetText(ID_A, a);
	if (b) SetText(ID_B, b);
	Place(ID_A, SCR_X, by, 160, 44, a != NULL);
	Place(ID_B, a ? SCR_X + 170 : SCR_X, by, home && g_play == PL_FAILED ? 240 : 160, 44, b != NULL);   // COPY DETAILS is long in some languages

	Place(ID_BACK, SCR_X + SCR_W - 130, SCR_Y, 130, 44, set || keys || maps || modes);
	Place(ID_KEYS, SCR_X + SCR_W - 234, SCR_Y, 100, 44, set);
	Place(ID_MAPS, SCR_X + SCR_W - 328, SCR_Y, 90, 44, set);
	Place(ID_MODES, SCR_X + SCR_W - 422, SCR_Y, 90, 44, set);
	if (maps || modes) {
		RECT f = ListFrame();
		SetWindowPos(Ctl(ID_ROWS), NULL, f.left + PX, f.top + PX, f.right - f.left - 2 * PX - S(LIST_BAR), f.bottom - f.top - 2 * PX, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	ListFill();   // before the buttons that go by what is picked
	ShowWindow(Ctl(ID_ROWS), maps || modes ? SW_SHOWNA : SW_HIDE);
	Place(ID_DIMPORT, SCR_X + SCR_W - 150, 238, 150, 44, modes);
	Place(ID_DEXPORT, SCR_X + SCR_W - 150, 290, 150, 44, modes);
	Place(ID_DDELETE, SCR_X + SCR_W - 150, 342, 150, 44, modes);
	Place(ID_DFOLDER, SCR_X + SCR_W - 150, 394, 150, 44, modes);
	EnableWindow(Ctl(ID_DEXPORT), OnePicked());
	EnableWindow(Ctl(ID_DDELETE), DeletablePicked());
	Place(ID_MIMPORT, SCR_X + SCR_W - 150, 238, 150, 44, maps);
	Place(ID_MEXPORT, SCR_X + SCR_W - 150, 290, 150, 44, maps);
	Place(ID_MDELETE, SCR_X + SCR_W - 150, 342, 150, 44, maps);
	Place(ID_MFOLDER, SCR_X + SCR_W - 150, 394, 150, 44, maps);
	Place(ID_MFIRST, SCR_X + SCR_W - 150, 446, 150, 44, maps && TerrainRows() >= 2);   // only with more than one terrain pack
	EnableWindow(Ctl(ID_MFIRST), FirstablePicked());
	EnableWindow(Ctl(ID_MEXPORT), OnePicked());
	EnableWindow(Ctl(ID_MDELETE), DeletablePicked());
	Place(ID_KEXPORT, SCR_X + SCR_W - 150, 238, 150, 44, keys);
	Place(ID_KIMPORT, SCR_X + SCR_W - 150, 310, 150, 44, keys);
	Place(ID_KFOLDER, SCR_X + SCR_W - 150, 382, 150, 44, keys);
	Place(ID_AUTO, SCR_X, 172, SCR_W, 44, set);
	Place(ID_CLOSEPLAY, SCR_X, 216, SCR_W, 44, set);
	Place(ID_FOLDER, SCR_X + SCR_W - 150, 308, 150, 44, set);
	Place(ID_REPAIR, SCR_X + SCR_W - 150, 370, 150, 44, set);
	Place(ID_UNINSTALL, SCR_X + SCR_W - 150, 442, 150, 44, set);
	EnableWindow(Ctl(ID_REPAIR), g_canMaint);
	EnableWindow(Ctl(ID_UNINSTALL), g_canMaint);
	Place(ID_WIPE, SCR_X, 206, SCR_W, 44, un);
	Place(ID_UNYES, SCR_X, 310, 160, 44, un);
	Place(ID_UNNO, SCR_X + 170, 310, 160, 44, un);

	// keep the keyboard on something that is still there
	if (focus && (GetParent(focus) == g_wnd) && (!IsWindowVisible(focus) || !IsWindowEnabled(focus)))
		SetFocus(Ctl(un ? ID_UNNO : maps || modes ? ID_ROWS : set || keys ? ID_BACK : a ? ID_A : b ? ID_B : busy ? ID_EXIT : ID_PLAY));

	wchar_t line[760], own[LIST_TEXT] = L"";   // the names of your own maps or modes follow after " | ", for the test to read
	const row_set* rows = RowsHere();
	for (int i = 0; rows && i < rows->count; i++) if (rows->e[i].kind == ROW_TERRAIN || rows->e[i].kind == ROW_OWN) ListAdd(own, rows->e[i].text);
	// the tile counts the map check takes from the pack (txt=- while it uses 2.02a's or there is none)
	wchar_t tiles[80] = L"-";
	if (mc_terrain_pack && mc_pack_read) swprintf_s(tiles, 80, L"%ld,%ld,%ld,%ld,%ld,%ld", mc_pack_tiles[0], mc_pack_tiles[1], mc_pack_tiles[2], mc_pack_tiles[3], mc_pack_tiles[4], mc_pack_tiles[5]);
	swprintf_s(line, 760, L"screen=%d upd=%d play=%d newer=%d err=%d ok=%d hook=%d plain=%d presets=%d maps=%d dl=%d modes=%d mdl=%d mfull=%d prog=%d tx=%d txt=%s%s%s", g_screen, g_upd, g_play, g_newer, g_upd == U_ERROR ? g_err : 0, g_dlOk, g_hookFail, g_plain, g_presetCount, g_mapCount, g_dlCount, g_modeCount, g_dlModeCount, g_modeCount + g_dlModeCount >= MODES_MAX, g_importShown, g_terrain, tiles,
		own[0] ? L" | " : L"", own);
	SetWindowTextW(Ctl(ID_STATE), line);
	InvalidateRect(g_wnd, NULL, FALSE);
	if (g_upd == U_CHECKING || g_play == PL_STARTING || (g_upd == U_DOWNLOADING && g_dlTotal <= 0)) SetTimer(g_wnd, TIMER_ANIM, 40, NULL);
	else KillTimer(g_wnd, TIMER_ANIM);
}

// ---------------------------------------------------------------- actions
// The game closed with exit code 3: its display DLL couldn't load or place the hooks of Phobos.dll (missing, blocked
// by an antivirus, a path too long; hookplace.c hp_fail).
static const wchar_t* HookFailText(void)
{
	return g_canMaint ? Tr(L"Battle Lab's features couldn't be loaded into the game. Phobos.dll may be missing or blocked, for example by your antivirus. Use Settings, then Repair; if it happens again, check your antivirus.")
		: Tr(L"Battle Lab's features couldn't be loaded into the game. Phobos.dll may be missing or blocked, for example by your antivirus. Reinstall Battle Lab, or check your antivirus.");
}

// The game's window came up without Phobos.dll (HookModuleLoaded).
static const wchar_t* PlainText(void)
{
	return g_canMaint ? Tr(L"Yuri's Revenge started without Battle Lab's features: its display file ddraw.dll was replaced, or gamemd.exe isn't the one Battle Lab was set up for. Close the game, then use Settings, then Repair.")
		: Tr(L"Yuri's Revenge started without Battle Lab's features: its display file ddraw.dll was replaced, or gamemd.exe isn't the one Battle Lab was set up for. Reinstall Battle Lab.");
}

static const wchar_t* GenericFailText(void)
{
	return g_canMaint ? Tr(L"Yuri's Revenge closed before its window came up. Try again; if it keeps happening, use Settings, then Repair.")
		: Tr(L"Yuri's Revenge closed before its window came up. Try again.");
}

// ---------------------------------------------------------------- a game that closed before its window came up
// the stock files Battle Lab's copy and the original game lack or have on top, the
// exit code, and Copy details for a bug report.

// The original game folder Setup copied from (its Apps entry), when this launcher is that install's; FALSE otherwise
// (the dev copy, a moved folder) or when the folder is gone.
static BOOL SourceGame(wchar_t* out)
{
	wchar_t inst[MAX_PATH], test[8];
	DWORD n = sizeof inst;
	out[0] = 0;
	if (g_selftestFail) return GetEnvironmentVariableW(L"YRQOL_TEST_SOURCE", out, MAX_PATH) && GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
	if (GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", test, 8)) return FALSE;   // the tests never read the player's own install
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\BattleLab", L"InstallLocation",
		RRF_RT_REG_SZ, NULL, inst, &n) != ERROR_SUCCESS) return FALSE;
	size_t a = wcslen(inst), b = wcslen(g_dir);
	while (a && inst[a - 1] == L'\\') inst[--a] = 0;
	if (b < 1 || a != b - 1 || _wcsnicmp(inst, g_dir, a)) return FALSE;
	n = MAX_PATH * sizeof(wchar_t);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\BattleLab", L"BattleLabGame",
		RRF_RT_REG_SZ, NULL, out, &n) != ERROR_SUCCESS) { out[0] = 0; return FALSE; }
	return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

// What the failed screen says (also --render's samples): `what` names the cause (FAIL_*), `names` the files.
enum { FAIL_NONE, FAIL_COPY_MISSING, FAIL_SOURCE_MISSING, FAIL_EXTRA, FAIL_DIFFERS };
static void FailText(int what, const wchar_t* names, DWORD code)
{
	wchar_t cause[900], ex[100], hex[16];
	swprintf_s(hex, 16, L"0x%08lX", code);
	if (what == FAIL_COPY_MISSING && g_canMaint) TrF(cause, 900, L"Yuri's Revenge closed before its window came up: Battle Lab's game is missing %s. Use Settings, then Repair.", names);
	else if (what == FAIL_COPY_MISSING) TrF(cause, 900, L"Yuri's Revenge closed before its window came up: Battle Lab's game is missing %s. Reinstall Battle Lab.", names);
	else if (what == FAIL_SOURCE_MISSING) TrF(cause, 900, L"Yuri's Revenge closed before its window came up: your game folder is missing %s too, so Repair can't put it back. Repair or reinstall Yuri's Revenge, then use Settings, then Repair.", names);
	else if (what == FAIL_EXTRA && g_canMaint) TrF(cause, 900, L"Yuri's Revenge closed before its window came up: Battle Lab's game has another mod's files in it (%s). Use Settings, then Repair: it takes them out.", names);
	else if (what == FAIL_EXTRA) TrF(cause, 900, L"Yuri's Revenge closed before its window came up: Battle Lab's game has another mod's files in it (%s). Move them out of its Game folder.", names);
	else if (what == FAIL_DIFFERS) TrF(cause, 900, L"Yuri's Revenge closed before its window came up. Some game files differ from the Steam / EA app release (%s). If it keeps happening, use a clean install of the game, then run Setup again.", names);
	else wcscpy_s(cause, 900, GenericFailText());
	TrF(ex, 100, L"Exit code: %s", hex);
	_snwprintf_s(g_failText, 1200, _TRUNCATE, L"%s\n%s", cause, ex);
}

// Drive paths ("D:\Games\Battle Lab\...\file") cut to the last name, so Copy details holds no folder names.
static void StripPaths(wchar_t* t)
{
	for (wchar_t* p = t; *p; p++) {
		BOOL drive = iswalpha(p[0]) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/');
		BOOL unc = p[0] == L'\\' && p[1] == L'\\';
		if (!drive && !unc) continue;
		wchar_t* end = p;
		// an apostrophe inside a name (O'Brien) is part of the path; one before a space or the line's end closes a quote
		while (*end && !wcschr(L"\r\n\"<>|", *end) && !(*end == L'\'' && !iswalnum(end[1]))) end++;
		wchar_t* last = NULL;
		for (wchar_t* q = p; q < end; q++) if (*q == L'\\' || *q == L'/') last = q;
		if (last) memmove(p, last + 1, (wcslen(last + 1) + 1) * sizeof(wchar_t));
	}
}

// The last `bytes` of a text file as UTF-16 (FALSE: not there).
static BOOL ReadTail(const wchar_t* path, DWORD bytes, wchar_t* out, int size)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
	out[0] = 0;
	if (f == INVALID_HANDLE_VALUE) return FALSE;
	LARGE_INTEGER len = { 0 };
	GetFileSizeEx(f, &len);
	if (len.QuadPart > bytes) { LARGE_INTEGER at; at.QuadPart = len.QuadPart - bytes; SetFilePointerEx(f, at, NULL, FILE_BEGIN); }
	char* buf = (char*)calloc(bytes + 1, 1);
	DWORD got = 0;
	if (buf) ReadFile(f, buf, bytes, &got, NULL);
	CloseHandle(f);
	if (!buf) return FALSE;
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buf, (int)got, out, size - 1);
	if (!n) n = MultiByteToWideChar(CP_ACP, 0, buf, (int)got, out, size - 1);
	out[n > 0 ? n : 0] = 0;
	free(buf);
	return TRUE;
}

static void Detail(const wchar_t* fmt, ...)
{
	size_t n = wcslen(g_details);
	va_list a;
	va_start(a, fmt);
	_vsnwprintf_s(g_details + n, 8000 - n, _TRUNCATE, fmt, a);
	va_end(a);
}

static void DetailReport(const wchar_t* what, const StockReport* r)
{
	Detail(L"%s: missing %s; other files missing %s; other mods' archives %s; size differs %s\r\n", what,
		r->needs[0] ? r->needs : L"-", r->other[0] ? r->other : L"-", r->extra[0] ? r->extra : L"-", r->differs[0] ? r->differs : L"-");
}

// The game ended with `code` before its window came up: the text of the failed screen and Copy details.
static void FailDiag(DWORD code)
{
	wchar_t game[MAX_PATH], source[MAX_PATH], path[MAX_PATH], text[8192];
	StockReport copy, src;
	wcscpy_s(game, MAX_PATH, g_game);
	for (size_t n = wcslen(game); n > 3 && game[n - 1] == L'\\'; n--) game[n - 1] = 0;
	BOOL haveCopy = StockCheck(game, &copy), haveSrc = SourceGame(source) && StockCheck(source, &src);
	if (g_hookFail) FailText(FAIL_NONE, L"", code);
	else if (haveCopy && copy.needs[0]) FailText(haveSrc && src.needs[0] ? FAIL_SOURCE_MISSING : FAIL_COPY_MISSING, haveSrc && src.needs[0] ? src.needs : copy.needs, code);
	else if (haveCopy && copy.extra[0]) FailText(FAIL_EXTRA, copy.extra, code);
	// A missing file the game starts without (copy.other) is not named as the cause: it is in Copy details only.
	else if (haveCopy && copy.differs[0]) FailText(FAIL_DIFFERS, copy.differs, code);
	else FailText(FAIL_NONE, L"", code);
	if (g_hookFail) g_failText[0] = 0;   // its own text (HookFailText); the details still go to Copy details

	g_details[0] = 0;
	Detail(L"Battle Lab %s: Yuri's Revenge closed before its window came up, exit code 0x%08lX\r\n", GEN_VERSION, code);
	if (haveCopy) DetailReport(L"Battle Lab's game", &copy); else Detail(L"Battle Lab's game: not readable\r\n");
	if (haveSrc) DetailReport(L"Original game", &src); else Detail(L"Original game: not known or not there\r\n");
	// hookplace.txt (the display DLL's report of this start): its summary, its errors and why it stopped
	Detail(L"hookplace.txt:\r\n");
	if (PathPrintf(path, MAX_PATH, L"%sdebug\\hookplace.txt", g_game) && ReadTail(path, 8000, text, 8192)) {
		int shown = 0;
		wchar_t* next = NULL;
		for (wchar_t* line = wcstok_s(text, L"\r\n", &next); line && shown < 12; line = wcstok_s(NULL, L"\r\n", &next))
			if (StartsWithI(line, L"placed ") || StartsWithI(line, L"STOPPED") || StartsWithI(line, L"SKIPPED") || StartsWithI(line, L"ERROR")
				|| StartsWithI(line, L"could not load") || StartsWithI(line, L"hooks placed")) { Detail(L"  %.300s\r\n", line); shown++; }
	} else Detail(L"  (none)\r\n");
	// debug.log only exists after a start with -LOG (the next start after this one has it)
	Detail(L"debug.log (last lines):\r\n");
	if (PathPrintf(path, MAX_PATH, L"%sdebug\\debug.log", g_game) && ReadTail(path, 3000, text, 8192)) {
		wchar_t* first = wcschr(text, L'\n');   // the first line is cut part way
		Detail(L"%s\r\n", first ? first + 1 : text);
	} else Detail(L"  (none: the next start writes it)\r\n");
	StripPaths(g_details);
}

static void CopyDetails(void)
{
	size_t bytes = (wcslen(g_details) + 1) * sizeof(wchar_t);
	HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
	void* p = h ? GlobalLock(h) : NULL;
	if (!p) { if (h) GlobalFree(h); return; }
	memcpy(p, g_details, bytes);
	GlobalUnlock(h);
	if (OpenClipboard(g_wnd) && EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, h)) { CloseClipboard(); Note(Tr(L"The details are copied. Paste them into your bug report.")); return; }
	CloseClipboard();
	GlobalFree(h);
}

static BOOL Run(const wchar_t* cmd, DWORD flags, HANDLE* proc)
{
	static wchar_t buf[4096];
	STARTUPINFOW si = { sizeof si };
	PROCESS_INFORMATION pi;
	wcsncpy_s(buf, 4096, cmd, _TRUNCATE);
	if (!CreateProcessW(NULL, buf, NULL, NULL, FALSE, flags, NULL, g_dir, &si, &pi)) return FALSE;
	CloseHandle(pi.hThread);
	if (proc) *proc = pi.hProcess; else CloseHandle(pi.hProcess);
	return TRUE;
}

static BOOL StartGame(const wchar_t* args)
{
	// cmd /c ""<dir>Play.cmd" <args>": the outer quotes are cmd's own (its /c quote rule)
	static wchar_t cmd[4096];
#ifdef YRQOL_TEST_KEY
	// Test builds only: a copy of the launcher named gamemd.exe stands in for the game, and starts none itself. A key
	// typed while it had the focus pressed its Play and left another one open.
	wchar_t self[MAX_PATH];
	DWORD len = GetModuleFileNameW(NULL, self, MAX_PATH);
	if (len > 11 && len < MAX_PATH && !_wcsicmp(self + len - 11, L"\\gamemd.exe")) return FALSE;
#endif
	wchar_t comspec[MAX_PATH];   // Windows' own cmd.exe by its full path (not %ComSpec%, not a search from this folder)
	UINT sn = GetSystemDirectoryW(comspec, MAX_PATH - 10);
	if (!sn || sn >= MAX_PATH - 10) return FALSE;
	wcscat_s(comspec, MAX_PATH, L"\\cmd.exe");
	// The start after one that failed writes debug.log (-LOG), for Copy details
	BOOL log = GetPrivateProfileIntW(L"Launcher", L"LogNextStart", 0, g_ini) != 0;
	if (!PathPrintf(cmd, 4096, L"\"%ls\" /c \"\"%lsPlay.cmd\" %ls%ls\"", comspec, g_game, args ? args : L"", log ? L" -LOG" : L"")) return FALSE;   // a command line too long to pass on
	if (g_proc) { CloseHandle(g_proc); g_proc = NULL; }
	// The game's display DLL shows its own (English) box when the hook DLLs don't load, unless it was started from
	// here: then the launcher says it, in the player's language (exit code 3, see the timer).
	SetEnvironmentVariableW(L"BATTLELAB_LAUNCHER", L"1");
	if (!Run(cmd, CREATE_NO_WINDOW, &g_proc)) return FALSE;
	g_hookFail = FALSE;
	g_plain = FALSE;
	g_details[0] = 0;   // an earlier failed start's
	g_playStart = GetTickCount();
	g_play = PL_STARTING;
	g_screen = SC_HOME;
	return TRUE;
}

static void StartCheck(BOOL silent)
{
	if (!g_updOk) { if (!silent) { g_upd = U_OFF; g_screen = SC_HOME; Layout(); } return; }
	if (InterlockedCompareExchange(&g_netBusy, 1, 0) != 0) return;
	check_t* c = (check_t*)calloc(1, sizeof *c);
	if (!c) { InterlockedExchange(&g_netBusy, 0); return; }
	c->silent = silent;
	g_cancel = 0;
	if (!silent) { g_upd = U_CHECKING; g_screen = SC_HOME; Layout(); }
	CloseHandle(CreateThread(NULL, 0, CheckThread, c, 0, NULL));
}

static void StartDownload(void)
{
	if (InterlockedCompareExchange(&g_netBusy, 1, 0) != 0) return;
	release_t* rel = (release_t*)malloc(sizeof *rel);
	if (!rel) { InterlockedExchange(&g_netBusy, 0); return; }
	*rel = g_rel;
	g_cancel = 0;
	g_dlDone = 0;
	g_dlTotal = (LONGLONG)g_rel.size;
	g_upd = U_DOWNLOADING;
	Layout();
	CloseHandle(CreateThread(NULL, 0, DownloadThread, rel, 0, NULL));
}

// Hands over to the setup (repair, uninstall or an update) and closes: the setup replaces or removes this exe.
static void HandOver(const wchar_t* exe, const wchar_t* args)
{
	wchar_t cmd[3 * MAX_PATH], dir[MAX_PATH + 2];
	DirArg(dir, MAX_PATH + 2);
	if (PathPrintf(cmd, 3 * MAX_PATH, L"\"%s\" %s --dir \"%s\" --wait-pid %lu", exe, args, dir, GetCurrentProcessId()) && Run(cmd, 0, NULL)) DestroyWindow(g_wnd);
	else NoteNo(Tr(L"That couldn't be started. Use Windows Settings › Apps instead."));
}

static void Maintenance(const wchar_t* args)
{
	wchar_t exe[MAX_PATH];
	if (GameRunningHere()) { NoteNo(Tr(L"Yuri's Revenge is running. Close it first.")); return; }
	if (!PathPrintf(exe, MAX_PATH, L"%s" MAINT_EXE, g_dir)) { NoteNo(Tr(L"That couldn't be started. Use Windows Settings › Apps instead.")); return; }
	HandOver(exe, args);
}

// ---------------------------------------------------------------- keys
// Export and import of the game's keys (Keys screen). The game's Keyboard page lists every .ini in the game folder's
// "Keyboard Presets" folder under Key style (KeyboardMenu.cpp): a file there is KeyboardMD.ini's [Hotkey] section
// (Command=KeyCode) plus an optional [Preset] BuildKeys=yes|no. Export writes the keys in use now (KeyboardMD.ini,
// and RA2MD.INI [QoL] ModernControls as BuildKeys) to a file the player picks (the box starts in Keyboard Presets,
// Import's in Downloads: KeysStartFolder); Import copies a file's keys into the
// folder under the file's own name ("<name> 2" when that is taken). Only lines of a command name and a number are
// copied, so a file from someone else brings nothing else along. Test switches: YRQOL_TEST_KEYS_EXPORT /
// YRQOL_TEST_KEYS_IMPORT = the file to use instead of asking with Windows' file box.
static BOOL PresetDir(wchar_t* out)
{
	return PathPrintf(out, MAX_PATH, L"%sKeyboard Presets\\", g_game);
}

// A file saved as UTF-8 with a byte order mark (Notepad can do that): Windows' profile functions read the mark as part
// of the first line, so the file's first section ([Hotkey] or [Preset]) would be lost. Such a file is read from a copy
// without the mark in the temp folder: `out` is that copy (TRUE: delete it when done) or the file itself (FALSE).
static BOOL WithoutBom(const wchar_t* path, wchar_t* out)
{
	static char data[1 << 20];
	DWORD read = 0, written = 0, temp;
	wcscpy_s(out, MAX_PATH, path);
	HANDLE in = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (in == INVALID_HANDLE_VALUE) return FALSE;
	BOOL ok = ReadFile(in, data, sizeof data, &read, NULL);
	CloseHandle(in);
	if (!ok || read < 3 || read == sizeof data || (BYTE)data[0] != 0xEF || (BYTE)data[1] != 0xBB || (BYTE)data[2] != 0xBF) return FALSE;
	wchar_t copy[MAX_PATH];
	temp = GetTempPathW(MAX_PATH, copy);
	if (!temp || temp > MAX_PATH - 32) return FALSE;
	wcscat_s(copy, MAX_PATH, L"BattleLab keys import.ini");
	HANDLE o = CreateFileW(copy, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
	if (o == INVALID_HANDLE_VALUE) return FALSE;
	ok = WriteFile(o, data + 3, read - 3, &written, NULL) && written == read - 3;
	CloseHandle(o);
	if (!ok) { DeleteFileW(copy); return FALSE; }
	wcscpy_s(out, MAX_PATH, copy);
	return TRUE;
}

static void ListPresets(void)
{
	wchar_t dir[MAX_PATH], pattern[MAX_PATH];
	WIN32_FIND_DATAW fd;
	g_presets[0] = 0;
	g_presetCount = 0;
	if (!PresetDir(dir) || !PathPrintf(pattern, MAX_PATH, L"%s*.ini", dir)) return;
	HANDLE h = FindFirstFileW(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		size_t n = wcslen(fd.cFileName);
		wchar_t file[MAX_PATH], read[MAX_PATH], probe[4];
		if (n <= 4 || _wcsicmp(fd.cFileName + n - 4, L".ini") || !PathPrintf(file, MAX_PATH, L"%s%s", dir, fd.cFileName)) continue;
		BOOL copy = WithoutBom(file, read);
		DWORD keys = GetPrivateProfileSectionW(L"Hotkey", probe, 4, read);
		if (copy) DeleteFileW(read);
		if (!keys) continue;   // a file with no keys isn't a preset
		fd.cFileName[n - 4] = 0;
		g_presetCount++;
		if (g_presets[0]) wcscat_s(g_presets, 400, L", ");
		if (wcslen(g_presets) + wcslen(fd.cFileName) >= 390) { wcscat_s(g_presets, 400, L"..."); break; }
		wcscat_s(g_presets, 400, fd.cFileName);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
}

// A mouse button's key code (1, 2, 4, 5, 6, with any modifier bits): the game would run the command on every click, so
// neither Export nor Import passes one on. The game then uses the command's default key (KeyboardMenu.cpp).
static BOOL MouseKey(long key)
{
	key &= 0xFF;
	return key == 1 || key == 2 || (key >= 4 && key <= 6);
}

// A file's [Hotkey] lines that are a command name (printable ASCII, no brackets) = a number 0-65535, as a section for
// WritePrivateProfileSectionW (each line ends in 0, the whole in a second 0). Returns how many there are.
static int KeyLines(const wchar_t* path, wchar_t* out, size_t cap)
{
	static wchar_t raw[65536];
	size_t used = 0;
	int lines = 0;
	DWORD n = GetPrivateProfileSectionW(L"Hotkey", raw, 65536, path);
	out[0] = out[1] = 0;
	for (const wchar_t* p = raw; n && *p; p += wcslen(p) + 1) {
		const wchar_t* eq = wcschr(p, L'=');
		if (!eq || eq == p) continue;
		const wchar_t* end = eq;   // "Follow = 70" is written as Follow=70
		while (end > p && end[-1] == L' ') end--;
		if (end == p) continue;
		BOOL ok = TRUE;
		for (const wchar_t* c = p; c < end && ok; c++) ok = *c >= 0x20 && *c < 0x7F && *c != L'[' && *c != L']' && *c != L';';
		const wchar_t* v = eq + 1;
		while (*v == L' ') v++;
		long key = 0;
		int digits = 0;
		for (; *v >= L'0' && *v <= L'9' && digits < 6; v++, digits++) key = key * 10 + (*v - L'0');
		while (*v == L' ') v++;
		if (!ok || !digits || *v || key > 0xFFFF || MouseKey(key) || end - p > 120) continue;   // no command name is that long
		wchar_t line[160];
		int len = swprintf_s(line, 160, L"%.*s=%ld", (int)(end - p), p, key);
		if (len <= 0 || used + len + 2 > cap) continue;
		wcscpy_s(out + used, cap - used, line);
		used += len + 1;
		out[used] = 0;
		lines++;
	}
	return lines;
}

// Where the keys file boxes start: Export in the Keyboard Presets folder (made first when missing), so a file saved
// there is a preset in the game at once; Import in Downloads, where a file someone sent usually is. No trailing slash.
static BOOL KeysStartFolder(BOOL save, wchar_t* out)
{
	out[0] = 0;
	if (save) {
		if (!PresetDir(out)) return FALSE;
		CreateDirectoryW(out, NULL);
	} else {
		PWSTR p = NULL;
		BOOL ok = SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Downloads, 0, NULL, &p)) && p && wcslen(p) < MAX_PATH - 1;
		if (ok) wcscpy_s(out, MAX_PATH, p);
		CoTaskMemFree(p);
		if (!ok) return FALSE;
	}
	size_t n = wcslen(out);
	if (n > 3 && out[n - 1] == L'\\') out[n - 1] = 0;
	DWORD a = GetFileAttributesW(out);
	if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) { out[0] = 0; return FALSE; }
	return TRUE;
}

// Windows' own file box (IFileDialog), which starts in `start` every time: the older box's lpstrInitialDir is used
// only until the player has picked a folder once, then Windows opens wherever they last were. 1 = a file was picked,
// 0 = cancelled, -1 = the box couldn't be made or failed (the caller falls back to the older one), -2 = the picked
// file's path is too long for us, -3 = the picks don't fit in path. bundle: the box of Import on the Maps and Modes pages, which takes several files; path
// (cap letters) gets them one after the other, each ended by a 0, with one more 0 after the last.
#define BUNDLE_TYPES L"*.yrm;*.mpr;*.map;*.blmode;*.zip;*.mix"
// What the file box says it shows ("Maps, mode packs, terrain packs and zips (*.yrm, ...)"), in the player's language
static const wchar_t* PickLabel(BOOL bundle)
{
	static wchar_t label[160];
	_snwprintf_s(label, 160, _TRUNCATE, L"%s (%s)", bundle ? Tr(L"Maps, mode packs, terrain packs and zips") : Tr(L"Key presets"),
		bundle ? L"*.yrm, *.mpr, *.map, *.blmode, *.zip, *.mix" : L"*.ini");
	return label;
}
// saveAs: the file name a save box offers, of type ext; NULL: that of the keys.
static int PickFileShell(BOOL save, BOOL bundle, const wchar_t* saveAs, const wchar_t* ext, const wchar_t* start, wchar_t* path, DWORD cap)
{
	IFileDialog* d = NULL;
	IShellItem* folder = NULL;
	IShellItem* item = NULL;
	IFileOpenDialog* many = NULL;
	IShellItemArray* items = NULL;
	PWSTR name = NULL;
	int result = -1;
	HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	if (FAILED(CoCreateInstance(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileDialog, (void**)&d)))
		goto done;
	wchar_t type[16];
	swprintf_s(type, 16, L"*.%s", ext);
	COMDLG_FILTERSPEC filter = { saveAs ? type : PickLabel(bundle), bundle ? BUNDLE_TYPES : type };
	FILEOPENDIALOGOPTIONS opts = 0;
	IFileDialog_GetOptions(d, &opts);
	IFileDialog_SetOptions(d, opts | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST | (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST) | (bundle ? FOS_ALLOWMULTISELECT : 0));
	IFileDialog_SetFileTypes(d, 1, &filter);
	IFileDialog_SetDefaultExtension(d, ext);
	if (save) IFileDialog_SetFileName(d, saveAs ? saveAs : L"My Battle Lab keys.ini");
	if (start[0] && SUCCEEDED(SHCreateItemFromParsingName(start, NULL, &IID_IShellItem, (void**)&folder)))
		IFileDialog_SetFolder(d, folder);
	HRESULT shown = IFileDialog_Show(d, g_wnd);
	if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) { result = 0; goto done; }
	if (bundle) {
		DWORD count = 0, at = 0;
		if (FAILED(shown) || FAILED(IFileDialog_QueryInterface(d, &IID_IFileOpenDialog, (void**)&many)) || FAILED(IFileOpenDialog_GetResults(many, &items))
			|| FAILED(IShellItemArray_GetCount(items, &count)) || !count) goto done;
		for (DWORD i = 0; i < count; i++) {
			if (FAILED(IShellItemArray_GetItemAt(items, i, &item)) || FAILED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &name))) goto done;
			DWORD n = (DWORD)wcslen(name) + 1;
			if (n > MAX_PATH || n + 1 > cap - at) { result = n > MAX_PATH ? -2 : -3; goto done; }
			wcscpy_s(path + at, cap - at, name);
			at += n;
			CoTaskMemFree(name);
			name = NULL;
			IShellItem_Release(item);
			item = NULL;
		}
		path[at] = 0;
		result = 1;
		goto done;
	}
	// Any other failure (a shell extension, Wine's item dialog) gets the older box rather than nothing at all
	if (FAILED(shown) || FAILED(IFileDialog_GetResult(d, &item)) || FAILED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &name)))
		goto done;
	if (wcslen(name) >= MAX_PATH) { result = -2; goto done; }
	wcscpy_s(path, MAX_PATH, name);
	result = 1;
done:
	CoTaskMemFree(name);
	if (item) IShellItem_Release(item);
	if (items) IShellItemArray_Release(items);
	if (many) IFileOpenDialog_Release(many);
	if (folder) IShellItem_Release(folder);
	if (d) IFileDialog_Release(d);
	if (SUCCEEDED(init)) CoUninitialize();
	return result;
}

// The older box gives several picks as the folder, a 0, then each name and a 0: make them whole paths, as PickFileShell
// gives them. One pick is a whole path already (its name starts before the first 0).
static BOOL OlderBoxPaths(wchar_t* path, DWORD nameAt, DWORD cap)
{
	size_t dir = wcslen(path), at = 0;
	if (nameAt <= dir) { path[dir + 1] = 0; return TRUE; }
	wchar_t* out = (wchar_t*)malloc(cap * sizeof(wchar_t));
	if (!out) return FALSE;
	const wchar_t* slash = dir && path[dir - 1] == L'\\' ? L"" : L"\\";
	for (const wchar_t* p = path + dir + 1; *p; p += wcslen(p) + 1) {
		size_t n = dir + wcslen(slash) + wcslen(p) + 1;
		if (at + n + 1 > cap) { free(out); NoteNo(Tr(L"Too many files at once. Pick fewer of them.")); return FALSE; }
		if (n > MAX_PATH) { free(out); NoteNo(Tr(L"That folder's path is too long. Pick a file in a shorter one.")); return FALSE; }
		swprintf_s(out + at, cap - at, L"%s%s%s", path, slash, p);
		at += n;
	}
	out[at] = 0;
	memcpy(path, out, (at + 1) * sizeof(wchar_t));
	free(out);
	return TRUE;
}

// page: L"maps" or L"modes" for their Import (several files, as PickFileShell's bundle), NULL for the keys boxes. The test
// switches of Import, YRQOL_TEST_MAPS_IMPORT and YRQOL_TEST_MODES_IMPORT, take several paths with | between them.
static BOOL PickFiles(BOOL save, const wchar_t* page, wchar_t* path, DWORD cap)
{
	const BOOL modes = page && !wcscmp(page, L"modes");
	const wchar_t* ext = !page ? L"ini" : modes ? L"blmode" : L"yrm";
	const wchar_t* test = modes ? L"YRQOL_TEST_MODES_IMPORT" : page ? L"YRQOL_TEST_MAPS_IMPORT" : save ? L"YRQOL_TEST_KEYS_EXPORT" : L"YRQOL_TEST_KEYS_IMPORT";
	wchar_t start[MAX_PATH], log[MAX_PATH];
	KeysStartFolder(save, start);
	// test switch: YRQOL_TEST_KEYS_START=<file> gets a line "export|<folder>" or "import|<folder>" per box opened,
	// and for the Maps and Modes pages a line "types|<what the box says it shows>"
	if (GetEnvironmentVariableW(L"YRQOL_TEST_KEYS_START", log, MAX_PATH) - 1 < MAX_PATH - 1) {
		FILE* f = NULL;
		if (!_wfopen_s(&f, log, L"a, ccs=UTF-8") && f) { fwprintf(f, L"%s|%s\n", page ? page : save ? L"export" : L"import", start); if (page) fwprintf(f, L"types|%s\n", PickLabel(TRUE)); fclose(f); }
	}
	DWORD n = GetEnvironmentVariableW(test, path, cap - 1);
	if (n - 1 < cap - 2) {
		path[n + 1] = 0;
		for (DWORD i = 0; page && i < n; i++) if (path[i] == L'|') path[i] = 0;
		return TRUE;
	}
	int shell = PickFileShell(save, page != NULL, NULL, ext, start, path, cap);
	if (shell == -2) { NoteNo(Tr(L"That folder's path is too long. Pick a file in a shorter one.")); return FALSE; }
	if (shell == -3) { NoteNo(Tr(L"Too many files at once. Pick fewer of them.")); return FALSE; }
	if (shell >= 0) return shell == 1;
	OPENFILENAMEW ofn = { sizeof ofn };
	ofn.lpstrInitialDir = start[0] ? start : NULL;
	ofn.hwndOwner = g_wnd;
	wchar_t filter[240] = L"";   // the label, a 0, the types, two 0s
	wcscpy_s(filter, 160, PickLabel(page != NULL));
	wcscpy_s(filter + wcslen(filter) + 1, 78, page ? BUNDLE_TYPES : L"*.ini");
	ofn.lpstrFilter = filter;
	ofn.lpstrFile = path;
	ofn.nMaxFile = cap - 1;
	ofn.lpstrDefExt = ext;
	ofn.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST) | (page ? OFN_EXPLORER | OFN_ALLOWMULTISELECT : 0);
	if (save) wcscpy_s(path, cap, L"My Battle Lab keys.ini"); else path[0] = path[1] = 0;
	if (save) return GetSaveFileNameW(&ofn);
	if (!GetOpenFileNameW(&ofn)) {
		if (page && CommDlgExtendedError() == FNERR_BUFFERTOOSMALL) NoteNo(Tr(L"Too many files at once. Pick fewer of them."));
		return FALSE;
	}
	return !page || OlderBoxPaths(path, ofn.nFileOffset, cap);
}

static BOOL PickFile(BOOL save, wchar_t* path) { return PickFiles(save, NULL, path, MAX_PATH); }

// Where to save a map or a mode: path has the file name to offer (of type ext) and gets the whole path. The box starts in Downloads,
// where Import's does.
static BOOL PickSaveAs(const wchar_t* ext, wchar_t path[MAX_PATH])
{
	wchar_t start[MAX_PATH], name[MAX_PATH];
	wcscpy_s(name, MAX_PATH, path);
	DWORD n = GetEnvironmentVariableW(L"YRQOL_TEST_ITEM_EXPORT", start, MAX_PATH);
	if (n - 1 < MAX_PATH - 1) return PathPrintf(path, MAX_PATH, L"%s\\%s", start, name);
	KeysStartFolder(FALSE, start);
	int shell = PickFileShell(TRUE, FALSE, name, ext, start, path, MAX_PATH);
	if (shell == -2) { NoteNo(Tr(L"That folder's path is too long. Pick a file in a shorter one.")); return FALSE; }
	if (shell >= 0) return shell == 1;
	OPENFILENAMEW ofn = { sizeof ofn };
	wchar_t filter[40] = L"";   // the type twice, each with a 0, and one more 0
	swprintf_s(filter, 20, L"*.%s", ext);
	wcscpy_s(filter + wcslen(filter) + 1, 19, filter);
	wcscpy_s(path, MAX_PATH, name);
	ofn.hwndOwner = g_wnd;
	ofn.lpstrInitialDir = start[0] ? start : NULL;
	ofn.lpstrFilter = filter;
	ofn.lpstrFile = path;
	ofn.nMaxFile = MAX_PATH;
	ofn.lpstrDefExt = ext;
	ofn.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT;
	return GetSaveFileNameW(&ofn);
}

static void ExportKeys(void)
{
	static wchar_t keys[65536];
	wchar_t from[MAX_PATH], ra2md[MAX_PATH], path[MAX_PATH], modern[8];
	if (!PathPrintf(from, MAX_PATH, L"%sKeyboardMD.ini", g_game) || !PathPrintf(ra2md, MAX_PATH, L"%sRA2MD.INI", g_game)) return;
	if (!KeyLines(from, keys, 65536)) { NoteNo(Tr(L"There are no keys to export yet. Start the game once first.")); return; }
	if (!PickFile(TRUE, path)) return;
	GetPrivateProfileStringW(L"QoL", L"ModernControls", L"no", modern, 8, ra2md);
	BOOL build = modern[0] == L'y' || modern[0] == L'Y' || modern[0] == L't' || modern[0] == L'T' || modern[0] == L'1';
	wchar_t scratch[MAX_PATH];
	if (!PathPrintf(scratch, MAX_PATH, L"%s.new", path)) { NoteNo(Tr(L"The keys couldn't be saved there. Pick another folder.")); return; }
	DeleteFileW(scratch);
	BOOL written = WritePrivateProfileSectionW(L"Hotkey", keys, scratch) && WritePrivateProfileStringW(L"Preset", L"BuildKeys", build ? L"yes" : L"no", scratch);
	WritePrivateProfileStringW(NULL, NULL, NULL, scratch);
	if (!written || !MoveFileExW(scratch, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(scratch);   // the old file, if there was one, is left as it was
		NoteNo(Tr(L"The keys couldn't be saved there. Pick another folder."));
		return;
	}
	ListPresets();   // the box starts in Keyboard Presets: a file saved there is a preset now
	Note(Tr(L"Keys exported. Share the file; others add it with Import."));
}

// A name Windows keeps for a device (CON, PRN, AUX, NUL, COM1-9, LPT1-9): "CON.ini" or "CON.yrm" can't be a file.
static BOOL DeviceName(const wchar_t* name)
{
	static const wchar_t* devices[] = { L"CON", L"PRN", L"AUX", L"NUL" };
	for (int i = 0; i < 4; i++) if (!_wcsicmp(name, devices[i])) return TRUE;
	return wcslen(name) == 4 && (!_wcsnicmp(name, L"COM", 3) || !_wcsnicmp(name, L"LPT", 3)) && name[3] >= L'1' && name[3] <= L'9';
}

// The longest preset name, as the game's Save Preset allows (KeyboardMenu.cpp MaxPresetName).
#define PRESET_NAME_MAX 40

// A name a preset can't have as it is (KeyboardMenu.cpp PresetNameProblem): Key style's own lines, Classic, Modern
// and Custom, Custom also in every language the game has (the player may switch); or a name Windows keeps for a
// device (CON, PRN, AUX, NUL, COM1-9, LPT1-9: "CON.ini" can't be a file). Import adds such a file as "<name> 2".
static BOOL PresetNameTaken(const wchar_t* name)
{
	if (!_wcsicmp(name, L"Classic") || !_wcsicmp(name, L"Modern") || !_wcsicmp(name, Tr(L"Custom")) || !_wcsicmp(name, L"Custom"))
		return TRUE;
	for (int i = 0; i < (int)(sizeof LangTables / sizeof LangTables[0]); i++)
		for (unsigned j = 0; j < LangTables[i].Count; j++)
			if (!wcscmp(LangTables[i].Lines[j].English, L"Custom") && !_wcsicmp(name, LangTables[i].Lines[j].Text)) return TRUE;
	return DeviceName(name);
}

static void ImportKeys(void)
{
	static wchar_t keys[65536];
	wchar_t path[MAX_PATH], read[MAX_PATH], dir[MAX_PATH], name[80], target[MAX_PATH], build[8], t[200];
	if (!PickFile(FALSE, path) || !PresetDir(dir)) return;
	BOOL copy = WithoutBom(path, read);
	int lines = KeyLines(read, keys, 65536);
	build[0] = 0;
	GetPrivateProfileStringW(L"Preset", L"BuildKeys", L"", build, 8, read);
	if (copy) DeleteFileW(read);
	if (!lines) { NoteNo(Tr(L"That file has no keys in it. A keys file has a [Hotkey] section, like KeyboardMD.ini.")); return; }
	// the preset's name: the file's own, without folder and extension, by the rules of the game's Save Preset
	// (KeyboardMenu.cpp PresetNameProblem): only letters Windows allows, 40 at most, no space or dot at the end
	const wchar_t* base = wcsrchr(path, L'\\');
	const wchar_t* slash = wcsrchr(path, L'/');
	base = slash > base ? slash : base;
	base = base ? base + 1 : path;
	const wchar_t* ext = wcsrchr(base, L'.');
	if (!ext) ext = base + wcslen(base);
	size_t n = 0;
	for (; base < ext && n < PRESET_NAME_MAX; base++) if (*base >= 0x20 && !wcschr(L"<>:\"/\\|?*", *base)) name[n++] = *base;
	if (n && IS_HIGH_SURROGATE(name[n - 1])) n--;   // the cut fell inside a letter written as two (an emoji)
	name[n] = 0;
	while (n && (name[n - 1] == L' ' || name[n - 1] == L'.')) name[--n] = 0;
	if (!name[0] || !_wcsicmp(name, L"KeyboardMD")) wcscpy_s(name, 80, Tr(L"Imported keys"));
	CreateDirectoryW(dir, NULL);
	wchar_t shown[80];
	wcscpy_s(shown, 80, name);
	BOOL own = PresetNameTaken(name);   // Key style's own lines, or a name Windows keeps
	BOOL found = FALSE;
	for (int i = 1; i < 100 && !found; i++) {
		if (i > 1) swprintf_s(shown, 80, L"%s %d", name, i);
		if (!PathPrintf(target, MAX_PATH, L"%s%s.ini", dir, shown)) { NoteNo(Tr(L"The keys couldn't be added to the Keyboard Presets folder.")); return; }
		found = !(i == 1 && own) && GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES;
	}
	if (!found) { NoteNo(Tr(L"There are too many presets with that name. Rename the file and import it again.")); return; }
	if (!WritePrivateProfileSectionW(L"Hotkey", keys, target)
		|| (build[0] && !WritePrivateProfileStringW(L"Preset", L"BuildKeys", (build[0] == L'y' || build[0] == L'Y' || build[0] == L't' || build[0] == L'T' || build[0] == L'1') ? L"yes" : L"no", target))) {
		NoteNo(Tr(L"The keys couldn't be added to the Keyboard Presets folder."));
		return;
	}
	WritePrivateProfileStringW(NULL, NULL, NULL, target);
	ListPresets();
	TrFit(t, 200, L"Added \"%s\". In the game, pick it on the Keyboard page under Key style.", -1, shown);
	Note(t);
}

// ---------------------------------------------------------------- maps
// Custom maps (Maps screen). Import checks a file
// with mapcheck.h (the same code the game will use for a map a host sends) and, when it passes, copies its bytes
// UNCHANGED to <game folder>\Custom Maps\<name>.yrm: the game's digest of a map must be the same for every player, so a map is
// never rewritten. The game lists the *.yrm of its own folder and of Custom Maps (Phobos' CustomMaps.cpp); the same name in both is
// the game folder's map, here too.
// Which files are "ours": every *.yrm in the game folder or in Custom Maps. The game ships none (its maps are .mmx, .yro and .map, in MIX
// archives or loose), so the list needs no file of its own, a map copied there by hand counts too, and Uninstall keeps
// *.yrm and Custom Maps (installer.c KeptName). The file is named by its content: the first 8 hex
// letters of its SHA-256, upper case (an 8.3 ASCII name, so two friends who import the same file get the same name, which
// is what the game matches a room's map by, and a host can always serve it); the next 8 if another file in the game
// folder or Custom Maps has that name (any extension). The player never sees it: the game's map list shows the map's [Basic] Name, and
// so does this screen. A file whose bytes are already a map here is not added again. Test switches: YRQOL_TEST_MAPS_IMPORT = the file to use instead of asking
// with Windows' file box; --selftest-map OUT FILE... writes what the check says about each file.

static BOOL MapsDir(wchar_t* out)
{
	return PathPrintf(out, MAX_PATH, L"%sCustom Maps\\", g_game);
}

// Where maps are read: 0 = the game folder, 1 = Custom Maps. FALSE: the path is too long.
static BOOL MapsFrom(int which, wchar_t* out)
{
	return which ? MapsDir(out) : PathPrintf(out, MAX_PATH, L"%s", g_game);
}

static BOOL InGameFolder(const wchar_t* file)
{
	wchar_t path[MAX_PATH];
	return PathPrintf(path, MAX_PATH, L"%s%s", g_game, file) && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// Reads a whole file of at most cap bytes into a new buffer (free it). NULL: it can't be read, or *big: over the cap.
static BYTE* ReadFileUpTo(const wchar_t* path, DWORD cap, DWORD* size, BOOL* big)
{
	LARGE_INTEGER len;
	DWORD got = 0;
	BYTE* data;
	*size = 0;
	*big = FALSE;
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return NULL;
	if (GetFileType(h) != FILE_TYPE_DISK || !GetFileSizeEx(h, &len) || len.QuadPart < 0) { CloseHandle(h); return NULL; }
	if (len.QuadPart > cap) { *big = TRUE; CloseHandle(h); return NULL; }
	data = (BYTE*)malloc((size_t)len.QuadPart + 1);
	if (!data || !ReadFile(h, data, (DWORD)len.QuadPart, &got, NULL) || got != (DWORD)len.QuadPart) { free(data); CloseHandle(h); return NULL; }
	CloseHandle(h);
	*size = got;
	return data;
}

// The same for a map or a mode: at most the map size cap.
static BYTE* ReadMapFile(const wchar_t* path, DWORD* size, BOOL* big) { return ReadFileUpTo(path, MC_MAX_SIZE, size, big); }

// What Import did with a file; t = what it tells the player about it. IM_ADDED_NOTE: added, and t says more than that
// (it changes the rules, it plays in rooms only).
// IM_OTHER: not added, and nothing about it says it is meant to be a map or a mode (a readme, a picture).
typedef enum { IM_ADDED, IM_ADDED_NOTE, IM_HAVE, IM_NOT, IM_OTHER } import_result;

// Its text, cut when it is too long.
static void Say(wchar_t t[200], const wchar_t* text) { wcsncpy_s(t, 200, text, _TRUNCATE); }

static const wchar_t* BaseName(const wchar_t* path)
{
	const wchar_t* back = wcsrchr(path, L'\\');
	const wchar_t* slash = wcsrchr(path, L'/');
	back = slash > back ? slash : back;
	return back ? back + 1 : path;
}

// What Import says about a file the check refused, in player words.
static const wchar_t* MapRefusal(mapcheck_result r)
{
	switch (r) {
	case MC_TOO_BIG: return Tr(L"Not added: that file is over 3 MB, more than any map needs.");
	case MC_EMPTY: case MC_NUL: case MC_CONTROL: case MC_LONG_LINE: case MC_MANY_SECTIONS:
		return Tr(L"Not added: that isn't a normal map file (binary data, huge lines or far too many parts).");
	case MC_NO_MAP: case MC_NO_BASIC: case MC_NO_ISO: case MC_DUPLICATE: case MC_REPEATED_LINE: case MC_NAME_TWIN:
		return Tr(L"Not added: that map is incomplete. A part every map has is missing, or there twice.");
	case MC_BAD_SIZE: return Tr(L"Not added: that map's size isn't one the game can load.");
	case MC_SHORT_LIST: return Tr(L"Not added: a line of that map's buildings or units has values missing. The game would crash loading it.");
	case MC_BAD_SPOT: return Tr(L"Not added: a soldier on that map stands on a spot that doesn't exist. The game could crash loading it.");
	case MC_NO_TERRAIN: return Tr(L"Not added: that map needs terrain from another mod, which Battle Lab doesn't support.");   // one the Terrain Expansion helps: AddFile
	case MC_MISSION: return Tr(L"Not added: that's a single-player mission, not a multiplayer map.");
	case MC_BAD_PLAYERS: return Tr(L"Not added: that map isn't set up for 2 to 8 players.");
	case MC_FEW_STARTS: return Tr(L"Not added: that map has fewer than 2 start positions.");
	case MC_PACKED_LINE: case MC_BAD_BASE64: case MC_BAD_ISO: case MC_BAD_OVERLAY: case MC_BAD_PREVIEW:
		return Tr(L"Not added: that map's terrain or picture data is damaged.");
	default: return Tr(L"Not added: that file couldn't be read.");
	}
}

// A check's line ("line" and "line_text" of mapcheck_info / modecheck_info) in a message: the text as wide letters, UTF-8
// first (packs are UTF-8), else the system's code page (a map's own text usually is).
static void CheckLine(const char* text, wchar_t* out, int size)
{
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, out, size) <= 0
		&& MultiByteToWideChar(CP_ACP, 0, text, -1, out, size) <= 0) out[0] = 0;
}

// What Import says about a map refused for its text, when the check named the line: one short line for the status bar.
static const wchar_t* MapRefusalAt(mapcheck_result r, const mapcheck_info* info, wchar_t* out, size_t size)
{
	wchar_t text[40];
	if (info->line <= 0 || (r != MC_NUL && r != MC_CONTROL && r != MC_LONG_LINE)) return MapRefusal(r);
	CheckLine(info->line_text, text, 40);
	TrFit(out, size, L"Not added: line %d isn't normal map text: \"%s\"", info->line, text);
	return out;
}

// Maps downloaded from a host in a room: the game's network layer (mod/engine/net/mapxfer.c) adds each map file it saves
// in Custom Maps to this list in the game folder, one a line: "<file name>|<SHA-256, 64 hex letters>". A file counts as downloaded only
// while its bytes are the ones that were saved: another map the player put there under that name is their own.
#define DOWNLOADED_LIST L"DownloadedMaps.txt"
#define DOWNLOADED_NAME 100

// The list's text ('\0'-ended), all of it. NULL: there is none, or it can't be read. Caller frees.
static char* ReadDownloaded(void)
{
	wchar_t path[MAX_PATH];
	LARGE_INTEGER len;
	char* buf = NULL;
	DWORD got = 0;
	if (!PathPrintf(path, MAX_PATH, L"%s%s", g_game, DOWNLOADED_LIST)) return NULL;
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return NULL;
	if (GetFileSizeEx(f, &len) && len.QuadPart >= 0 && len.QuadPart < 0x1000000) buf = (char*)calloc((size_t)len.QuadPart + 1, 1);
	if (buf && (!ReadFile(f, buf, (DWORD)len.QuadPart, &got, NULL) || got != (DWORD)len.QuadPart)) { free(buf); buf = NULL; }
	CloseHandle(f);
	return buf;
}

// One line of the list at p into name and sha; returns where the next one starts, NULL at the end of the list.
// name is empty for a line the network layer never writes (no hash, a path, not a .yrm): nothing is done with those.
static const char* DownloadedLine(const char* p, wchar_t name[DOWNLOADED_NAME], BYTE sha[32])
{
	name[0] = 0;
	if (!p || !*p) return NULL;
	const char* e = p + strcspn(p, "\r\n");
	const char* bar = (const char*)memchr(p, '|', (size_t)(e - p));
	size_t n = bar ? (size_t)(bar - p) : 0;
	BOOL ok = bar && e - bar == 65 && n > 4 && n < DOWNLOADED_NAME;
	for (size_t i = 0; ok && i < n; i++) ok = p[i] >= 0x20 && p[i] < 0x7F && !strchr("<>:\"/\\|?*", p[i]);
	for (int i = 0; ok && i < 64; i++) {
		char c = (char)tolower((unsigned char)bar[1 + i]);
		int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (v < 0) ok = FALSE;
		else sha[i / 2] = (BYTE)(i % 2 ? sha[i / 2] | v : v << 4);
	}
	ok = ok && !_strnicmp(p + n - 4, ".yrm", 4);
	if (ok) {
		for (size_t i = 0; i < n; i++) name[i] = (wchar_t)p[i];
		name[n] = 0;
	}
	return e + strspn(e, "\r\n");
}

// Is <file> (a name in Custom Maps, e.g. "Friend Map.yrm"; case as Windows: ignored) on the list with this SHA-256?
// sha NULL: with any.
static BOOL DownloadedHas(const char* list, const wchar_t* file, const BYTE* sha)
{
	wchar_t name[DOWNLOADED_NAME];
	BYTE was[32];
	for (const char* p = list; (p = DownloadedLine(p, name, was)) != NULL;)
		if (name[0] && !_wcsicmp(name, file) && (!sha || !memcmp(sha, was, 32))) return TRUE;
	return FALSE;
}

// Write the list again without <file> (an imported map took a name a deleted download had) and, with mine set, without
// every map of that SHA-256 (the player imported it: it is their own now); no lines left: no file.
static void DownloadedDrop(const wchar_t* file, const BYTE* mine)
{
	wchar_t path[MAX_PATH], name[DOWNLOADED_NAME];
	BYTE sha[32];
	BOOL hit = FALSE;
	char* list = ReadDownloaded();
	for (const char* q = list; !hit && (q = DownloadedLine(q, name, sha)) != NULL;)
		hit = name[0] && (!_wcsicmp(name, file) || (mine && !memcmp(sha, mine, 32)));
	if (!hit || !PathPrintf(path, MAX_PATH, L"%s%s", g_game, DOWNLOADED_LIST)) { free(list); return; }
	char* out = (char*)malloc(2 * strlen(list) + 3);   // a line may gain its line end
	size_t len = 0;
	const char* p = list;
	for (const char* next; out && (next = DownloadedLine(p, name, sha)) != NULL; p = next) {
		size_t n = strcspn(p, "\r\n");
		if (!name[0] || !_wcsicmp(name, file) || (mine && !memcmp(sha, mine, 32))) continue;
		memcpy(out + len, p, n);
		len += n;
		out[len++] = '\r';
		out[len++] = '\n';
	}
	if (out && len) {
		HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		DWORD put = 0;
		if (f != INVALID_HANDLE_VALUE) { WriteFile(f, out, (DWORD)len, &put, NULL); CloseHandle(f); }
	} else if (out) DeleteFileW(path);
	free(out);
	free(list);
}

// A map's title ([Basic] Name, in the game's code page as the game reads it) into out; FALSE = it has none.
static BOOL MapTitle(const mapcheck_info* info, wchar_t* out, int size)
{
	if (!info->title[0]) return FALSE;
	int n = MultiByteToWideChar(CP_ACP, 0, info->title, -1, out, size);
	if (n <= 0) return FALSE;
	for (wchar_t* p = out; *p; p++) if (*p < 0x20) *p = L' ';
	return out[0] != 0;
}

// Add item to a text of at most 600 letters: after ", ", or "..." once and nothing more when it no longer fits
// (the _s functions end the launcher on a text that is too long).
static void ListAdd(wchar_t into[LIST_TEXT], const wchar_t* item)
{
	size_t n = wcslen(into);
	if (n >= 5 && !wcscmp(into + n - 5, L", ...")) return;
	if (n + 2 + wcslen(item) + 5 >= LIST_TEXT) { wcscat_s(into, LIST_TEXT, n ? L", ..." : L"..."); return; }
	if (n) wcscat_s(into, LIST_TEXT, L", ");
	wcscat_s(into, LIST_TEXT, item);
}

// By name, as Windows sorts for the player's language, "Map 2" before "Map 10".
static int NameOrder(const wchar_t* a, const wchar_t* b)
{
	int r = CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a, -1, b, -1);
	return r ? r - CSTR_EQUAL : _wcsicmp(a, b);
}

static int __cdecl RowOrder(const void* a, const void* b)
{
	const list_row* x = (const list_row*)a;
	const list_row* y = (const list_row*)b;
	if (x->kind == ROW_TERRAIN && y->kind == ROW_TERRAIN) return x->at - y->at;   // the terrain packs in the player's order
	return x->kind != y->kind ? (int)x->kind - (int)y->kind : x->bad != y->bad ? (int)y->bad - (int)x->bad : NameOrder(x->text, y->text);
}

// A list is read anew: RowsStart, RowAdd for each line in any order, RowsEnd.
static void RowsStart(row_set* rows) { rows->count = 0; rows->stamp = ++g_rowStamp; }

static void RowAdd(row_set* rows, row_kind kind, BOOL bad, const wchar_t* name, const wchar_t* text, const wchar_t* file)
{
	if (rows->count == rows->room) {
		int room = rows->room ? rows->room * 2 : 64;
		list_row* more = (list_row*)realloc(rows->e, room * sizeof *more);
		if (!more) return;
		rows->e = more;
		rows->room = room;
	}
	list_row* r = &rows->e[rows->count++];
	r->kind = kind;
	r->bad = bad;
	r->at = rows->count;
	wcsncpy_s(r->name, ARRAYSIZE(r->name), name, _TRUNCATE);
	wcsncpy_s(r->text, ARRAYSIZE(r->text), text, _TRUNCATE);
	wcsncpy_s(r->file, MAX_PATH, file, _TRUNCATE);
}

// Adds the two headings, sorts (the folder's order is that of the file names, hash letters for an imported map), and puts the file name
// behind lines that would read the same: two versions of a map often share a title.
static void RowsEnd(row_set* rows, const wchar_t* ownHead, int own, const wchar_t* dlHead, int dl, const wchar_t* none)
{
	wchar_t head[120];
	RowAdd(rows, ROW_HEAD, FALSE, L"", Counted(head, ownHead, own), L"");
	if (!own) RowAdd(rows, ROW_NONE, FALSE, L"", none, L"");
	RowAdd(rows, ROW_HEAD_DL, FALSE, L"", Counted(head, dlHead, dl), L"");
	if (!dl) RowAdd(rows, ROW_NONE_DL, FALSE, L"", none, L"");
	qsort(rows->e, rows->count, sizeof *rows->e, RowOrder);
	for (int i = 0, j; i < rows->count; i = j) {
		for (j = i + 1; j < rows->count && rows->e[j].kind == rows->e[i].kind && !_wcsicmp(rows->e[j].text, rows->e[i].text); j++) {}
		for (int k = i; j - i > 1 && k < j; k++) {
			list_row* r = &rows->e[k];
			wchar_t was[ARRAYSIZE(r->text)];
			const wchar_t* file = BaseName(r->file);
			const wchar_t* ext = wcsrchr(file, L'.');
			int n = ext ? (int)(ext - file) : (int)wcslen(file);
			if (n > 60) n = 60;
			wcscpy_s(was, ARRAYSIZE(was), r->text);
			_snwprintf_s(r->text, ARRAYSIZE(r->text), _TRUNCATE, L"%s (%.*s)", was, n, file);
			wcscpy_s(was, ARRAYSIZE(was), r->name);
			_snwprintf_s(r->name, ARRAYSIZE(r->name), _TRUNCATE, L"%s (%.*s)", was, n, file);
		}
	}
}

// Why the game leaves a map out of its list, in a few words: the reasons Import gives (MapRefusal). expansion: the Terrain
// Expansion, which isn't here, would do (mapcheck_info).
static const wchar_t* MapUnplayable(mapcheck_result r, BOOL expansion)
{
	switch (r) {
	case MC_TOO_BIG: return Tr(L"over 3 MB");
	case MC_EMPTY: case MC_NUL: case MC_CONTROL: case MC_LONG_LINE: case MC_MANY_SECTIONS: return Tr(L"not a normal map file");
	case MC_BAD_SIZE: return Tr(L"a size the game can't load");
	case MC_SHORT_LIST: return Tr(L"a building or unit line has values missing");
	case MC_BAD_SPOT: return Tr(L"a soldier on a spot that doesn't exist");
	case MC_NO_TERRAIN: return expansion ? Tr(L"needs the Terrain Expansion") : Tr(L"needs another mod's terrain");
	case MC_MISSION: return Tr(L"a single-player mission");
	case MC_BAD_PLAYERS: return Tr(L"not set up for 2 to 8 players");
	case MC_FEW_STARTS: return Tr(L"fewer than 2 start positions");
	case MC_PACKED_LINE: case MC_BAD_BASE64: case MC_BAD_ISO: case MC_BAD_OVERLAY: case MC_BAD_PREVIEW: return Tr(L"damaged terrain or picture data");
	default: return Tr(L"a part is missing, or there twice");
	}
}

// The Terrain Expansion (terrainpack.h) lies in Custom Maps. The whole file is read (69 MB) only when its size or time isn't the one
// looked at last. Sets g_terrain and what the map check allows.
#define TERRAIN_NAME L"Terrain Expansion 2.02a"
static BOOL TerrainPath(wchar_t* out) { return PathPrintf(out, MAX_PATH, L"%sCustom Maps\\%s", g_game, TERRAINPACK_FILE); }

// The map check's tile counts from the pack itself (packread.h): mc_pack_read = 1 when it could be read, else the map check
// keeps 2.02a's counts. The file is mapped, not copied.
static void TerrainCount(const wchar_t* path)
{
	packread_file file = { NULL, 0 };
	packread_info info;
	LARGE_INTEGER size = { 0 };
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
	HANDLE map = h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &size) && !size.HighPart && size.LowPart ? CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
	file.data = map ? (const unsigned char*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : NULL;
	file.size = file.data ? size.LowPart : 0;
	mc_pack_read = file.data && packread_run(&file, 1, &info) == PR_OK;
	if (mc_pack_read) { memcpy(mc_pack_tiles, info.tiles, sizeof mc_pack_tiles); packread_free(&info); }
	else memset(mc_pack_tiles, 0, sizeof mc_pack_tiles);
	if (file.data) UnmapViewOfFile(file.data);
	if (map) CloseHandle(map);
	if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

static void TerrainLook(void)
{
	static WIN32_FILE_ATTRIBUTE_DATA last;
	WIN32_FILE_ATTRIBUTE_DATA now;
	wchar_t path[MAX_PATH];
	memset(&now, 0, sizeof now);
	if (!TerrainPath(path) || !GetFileAttributesExW(path, GetFileExInfoStandard, &now)) { memset(&last, 0, sizeof last); g_terrain = FALSE; }
	else if (now.nFileSizeLow != last.nFileSizeLow || CompareFileTime(&now.ftLastWriteTime, &last.ftLastWriteTime)) {
		terrainpack_result r = terrainpack_check(path);
		g_terrain = r == TP_OK;
		if (g_terrain) TerrainCount(path);
		if (r == TP_NONE) memset(&now, 0, sizeof now);   // couldn't be read now: look again next time
		last = now;
	}
	if (!g_terrain) { mc_pack_read = 0; memset(mc_pack_tiles, 0, sizeof mc_pack_tiles); }
	mc_terrain_pack = g_terrain;
}

// Import of a .mix, whatever its name (a browser makes it "expandmd06 (1).mix"): the contents decide. Any other version, or another mod's
// file, isn't taken: everyone in a room must have the same terrain.
static BOOL g_untilRestart;   // Import: one plain file while the game runs. It reads modes and lists maps only when it starts
static import_result AddTerrain(const wchar_t* from, wchar_t t[200])
{
	wchar_t dir[MAX_PATH], path[MAX_PATH], temp[MAX_PATH];
	if (terrainpack_check(from) != TP_OK) {
		Say(t, Tr(L"Not added: that isn't version 2.02a of the Terrain Expansion, the one Battle Lab takes."));
		return IM_NOT;
	}
	TerrainLook();
	if (g_terrain) { Say(t, Tr(L"Not added: you already have the Terrain Expansion.")); return IM_HAVE; }
	BOOL ok = MapsDir(dir) && TerrainPath(path) && PathPrintf(temp, MAX_PATH, L"%s.new", path);
	if (ok) {
		CreateDirectoryW(dir, NULL);
		// through a temp file, checked again after the copy: half a file never counts as the pack
		ok = CopyFileW(from, temp, FALSE) && SetFileAttributesW(temp, FILE_ATTRIBUTE_NORMAL) && terrainpack_check(temp) == TP_OK
			&& MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
		if (!ok) DeleteFileW(temp);
	}
	TerrainLook();
	if (!ok || !g_terrain) { Say(t, Tr(L"Not added: the Terrain Expansion couldn't be saved in the Custom Maps folder. Is the disk full?")); return IM_NOT; }
	if (g_untilRestart) Say(t, Tr(L"Added the Terrain Expansion. Restart the game to use it."));
	else Say(t, Tr(L"Added the Terrain Expansion. Maps that need it now work, in rooms if every player has it."));
	return IM_ADDED_NOTE;
}

// Every other terrain pack (packstore.h): its own folder under Custom Maps\Terrain Packs, named by its id. The game plays
// maps with them in Skirmish and in rooms where every player has the host's.
static void PackName(const wchar_t* folder, wchar_t out[200])
{
	wchar_t name[160];
	if (packstore_name(folder, BaseName(folder), name, ARRAYSIZE(name))) wcscpy_s(out, 200, name);
	else TrF(out, 200, L"Terrain pack: %s", name);
}

// A folder and what is in it, gone (a half-made pack's); no Recycle Bin, the files are copies.
static void PackFolderGone(const wchar_t* folder)
{
	wchar_t pattern[MAX_PATH], path[MAX_PATH];
	WIN32_FIND_DATAW fd;
	if (!PathPrintf(pattern, MAX_PATH, L"%s\\*", folder)) return;
	HANDLE h = FindFirstFileW(pattern, &fd);
	if (h != INVALID_HANDLE_VALUE) {
		do {
			if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && PathPrintf(path, MAX_PATH, L"%s\\%s", folder, fd.cFileName)) {
				SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
				DeleteFileW(path);
			}
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	RemoveDirectoryW(folder);
}

// packread.h on the files as they are on disk (mapped, not copied), in the game's order (packstore_id sorts them).
static packread_result PackRead(const wchar_t** paths, int count)
{
	packread_file files[PR_MAX_FILES];
	HANDLE h[PR_MAX_FILES], map[PR_MAX_FILES];
	packread_info info;
	packread_result r = PR_OK;
	int i;
	if (count > PR_MAX_FILES) return PR_NOT_MIX;
	for (i = 0; i < count; i++) {
		LARGE_INTEGER size = { 0 };
		h[i] = CreateFileW(paths[i], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
		map[i] = h[i] != INVALID_HANDLE_VALUE && GetFileSizeEx(h[i], &size) && !size.HighPart && size.LowPart ? CreateFileMappingW(h[i], NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
		files[i].data = map[i] ? (const unsigned char*)MapViewOfFile(map[i], FILE_MAP_READ, 0, 0, 0) : NULL;
		files[i].size = files[i].data ? size.LowPart : 0;
		if (!files[i].data) r = PR_NOT_MIX;
	}
	if (r == PR_OK) {
		r = packread_run(files, count, &info);
		if (r == PR_OK) packread_free(&info);
	}
	for (i = 0; i < count; i++) {
		if (files[i].data) UnmapViewOfFile(files[i].data);
		if (map[i]) CloseHandle(map[i]);
		if (h[i] != INVALID_HANDLE_VALUE) CloseHandle(h[i]);
	}
	return r;
}

// Import of one or more .mix files picked together: one pack. Checked whole (packread.h) before it is kept, and again after the copy.
static import_result AddPack(const wchar_t** paths, int count, wchar_t t[200])
{
	wchar_t dir[MAX_PATH], temp[MAX_PATH], to[MAX_PATH], copy[PACKSTORE_FILES][MAX_PATH];
	const wchar_t* copies[PACKSTORE_FILES];
	wchar_t id[PACKSTORE_ID], again[PACKSTORE_ID];
	if (count > PACKSTORE_FILES) { Say(t, Tr(L"Not added: a terrain pack has at most 8 files.")); return IM_NOT; }
	if (!packstore_id(paths, count, id)) { Say(t, Tr(L"Not added: that file couldn't be read.")); return IM_NOT; }
	switch (PackRead(paths, count)) {
	case PR_OK: break;
	case PR_DAMAGED: case PR_FEWER: Say(t, Tr(L"Not added: that terrain pack is damaged, or lacks tiles the game's own maps use.")); return IM_NOT;
	case PR_NOMEM: Say(t, Tr(L"Not added: there wasn't enough memory to check that terrain pack.")); return IM_NOT;
	default: Say(t, Tr(L"Not added: that isn't a terrain pack Battle Lab can read.")); return IM_NOT;
	}
	if (!packstore_dir(g_game, dir) || !PathPrintf(to, MAX_PATH, L"%s%s", dir, id) || !PathPrintf(temp, MAX_PATH, L"%s%s.new", dir, id)) {
		Say(t, Tr(L"Not added: the terrain pack couldn't be saved in the Custom Maps folder. Is the disk full?"));
		return IM_NOT;
	}
	if (GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES) { Say(t, Tr(L"Not added: you already have that terrain pack.")); return IM_HAVE; }
	wchar_t maps[MAX_PATH];
	BOOL ok = MapsDir(maps);
	if (ok) {
		CreateDirectoryW(maps, NULL);
		CreateDirectoryW(dir, NULL);
		PackFolderGone(temp);   // a copy that was cut off last time
		ok = CreateDirectoryW(temp, NULL);
	}
	for (int i = 0; ok && i < count; i++) {
		ok = PathPrintf(copy[i], MAX_PATH, L"%s\\%s", temp, BaseName(paths[i])) && CopyFileW(paths[i], copy[i], TRUE)
			&& SetFileAttributesW(copy[i], FILE_ATTRIBUTE_NORMAL);
		copies[i] = copy[i];
	}
	// half a pack never counts: the copies must give the same id, then the folder gets its name
	ok = ok && packstore_id(copies, count, again) && !wcscmp(id, again) && MoveFileExW(temp, to, MOVEFILE_WRITE_THROUGH);
	if (!ok) {
		PackFolderGone(temp);
		Say(t, Tr(L"Not added: the terrain pack couldn't be saved in the Custom Maps folder. Is the disk full?"));
		return IM_NOT;
	}
	TerrainLook();
	packstore_save(g_game, g_terrain, NULL, id);   // a new one comes last; without the order file it would anyway
	if (g_untilRestart) Say(t, Tr(L"Added the terrain pack. Restart the game to use it."));
	else Say(t, Tr(L"Added the terrain pack. Maps that need it now work, in rooms if every player has it."));
	return IM_ADDED_NOTE;
}

// The Maps screen's lists: every *.yrm in the game folder and in Custom Maps, "(rules changed)" after one whose sections change the game's
// rules; the ones in Custom Maps on the downloaded list (name and bytes) under "Downloaded maps", the others (imported by hand) under "Your maps".
// One that fails the whole check (copied in by hand: Import and a download never save it) isn't in the game's list (Phobos'
// CustomMaps.cpp); here it comes first, "(not playable: <why>)".
static void ListMapsFrom(int which, mapcache* cache)
{
	wchar_t dir[MAX_PATH], pattern[MAX_PATH];
	WIN32_FIND_DATAW fd;
	if (!MapsFrom(which, dir) || !PathPrintf(pattern, MAX_PATH, L"%s*.yrm", dir)) return;
	HANDLE h = FindFirstFileW(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	char* list = ReadDownloaded();
	do {
		wchar_t file[MAX_PATH], item[200];
		size_t n = wcslen(fd.cFileName);
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n <= 4 || _wcsicmp(fd.cFileName + n - 4, L".yrm")   // "x.yrm_bak" matches *.yrm by its short name
			|| (which && InGameFolder(fd.cFileName)) || !PathPrintf(file, MAX_PATH, L"%s%s", dir, fd.cFileName)) continue;
		DWORD size;
		BOOL big;
		mapcheck_info info;
		BYTE sha[32];
		BYTE* data = ReadMapFile(file, &size, &big);
		BOOL dl = which && data && DownloadedHas(list, fd.cFileName, NULL) && Sha256Mem(data, size, sha) && DownloadedHas(list, fd.cFileName, sha);
		fd.cFileName[n - 4] = 0;
		if (dl) g_dlCount++;
		else g_mapCount++;
		BOOL ok = data && mapcheck_look(data, size, &info) == MC_OK;
		mapcheck_result whole = big ? MC_TOO_BIG : MC_OK;   // a file that can't be read now: nothing is said about it
		if (data && !mapcache_find(cache, file, &whole)) {
			mapcheck_info all;
			whole = mapcheck_run(data, size, &all);
			mapcache_add(cache, file, whole);
		}
		BOOL bad = whole != MC_OK && whole != MC_NOMEM;
		BOOL rules = ok && info.rules_changed, missing = ok && info.missing;
		mapcheck_info lacks;   // which terrain it lacks isn't in the cache; with the Terrain Expansion here it is never that
		BOOL expansion = whole == MC_NO_TERRAIN && !g_terrain && mapcheck_run(data, size, &lacks) == MC_NO_TERRAIN && lacks.expansion;
		free(data);
		// The map's own title, as the game's list shows it (an imported map's file is named by its hash); none: the file
		// name. A name copied in by hand can be up to 255 letters: show the first 60 and "..." (swprintf_s / wcscpy_s would
		// end the launcher on a name that doesn't fit; _TRUNCATE cuts a long translation instead).
		wchar_t shown[64];
		if (!data || !MapTitle(&info, shown, 64)) {   // info: also of a refused map, as far as the check came
			if (wcslen(fd.cFileName) > 60) _snwprintf_s(shown, 64, _TRUNCATE, L"%.60s...", fd.cFileName);
			else wcscpy_s(shown, 64, fd.cFileName);
		}
		if (bad) {
			TrF(item, 200, L"%s (not playable: %s)", shown, MapUnplayable(whole, expansion));
			RowAdd(&g_mapRows, dl ? ROW_DL : ROW_OWN, TRUE, shown, item, file);
			continue;
		}
		if (rules && missing) _snwprintf_s(item, 120, _TRUNCATE, L"%s (%s, %s)", shown, Tr(L"rules changed"), Tr(L"objects missing"));
		else if (rules || missing) _snwprintf_s(item, 120, _TRUNCATE, L"%s (%s)", shown, rules ? Tr(L"rules changed") : Tr(L"objects missing"));
		else wcscpy_s(item, 120, shown);
		RowAdd(&g_mapRows, dl ? ROW_DL : ROW_OWN, FALSE, shown, item, file);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	free(list);
}

static void ListMaps(void)
{
	mapcache cache;
	TerrainLook();
	wchar_t path[MAX_PATH];
	RowsStart(&g_mapRows);
	g_mapCount = 0;
	g_dlCount = 0;
	mapcache_open(&cache, PathPrintf(path, MAX_PATH, L"%s%s", g_game, L"CheckedMapsLauncher.dat") ? path : L"");
	ListMapsFrom(0, &cache);
	ListMapsFrom(1, &cache);
	mapcache_close(&cache);
	packstore_id_t ids[PACKSTORE_MAX];
	wchar_t dir[MAX_PATH], name[200];
	int packs = packstore_list(g_game, g_terrain, ids, PACKSTORE_MAX);
	for (int i = 0; i < packs; i++) {
		if (!wcscmp(ids[i], PACKSTORE_CLASSIC)) {
			if (TerrainPath(path)) RowAdd(&g_mapRows, ROW_TERRAIN, FALSE, TERRAIN_NAME, TERRAIN_NAME, path);
		} else if (packstore_dir(g_game, dir) && PathPrintf(path, MAX_PATH, L"%s%s", dir, ids[i])) {
			PackName(path, name);
			RowAdd(&g_mapRows, ROW_TERRAIN, FALSE, name, name, path);
		}
	}
	RowsEnd(&g_mapRows, Tr(L"Your maps"), g_mapCount, Tr(L"Downloaded maps"), g_dlCount, Tr(L"No maps yet."));
}

static int DeleteToBin(const wchar_t* file);
static void PickedGone(BOOL modes);

static void DeleteTerrain(const list_row* r)
{
	wchar_t path[MAX_PATH], t[200];
	if (!TerrainPath(path)) return;
	if (_wcsicmp(r->file, path)) {   // one of the other packs: its folder
		if (GetFileAttributesW(r->file) == INVALID_FILE_ATTRIBUTES) { PickedGone(FALSE); return; }
		int went = DeleteToBin(r->file);
		ListMaps();
		if (went < 0 || GetFileAttributesW(r->file) != INVALID_FILE_ATTRIBUTES) {
			NoteNo(Tr(L"That terrain pack couldn't be deleted. Close the game and try again."));
			return;
		}
		TrFit(t, 200, L"Deleted the terrain pack \"%s\".", -1, r->name);
		Note(t);
		return;
	}
	int went = DeleteToBin(path);
	ListMaps();
	NoteFor(went < 0 || g_terrain ? Tr(L"The Terrain Expansion couldn't be deleted. Close the game and try again.")
		: Tr(L"Deleted the Terrain Expansion. Until it is back, maps that need it and saved games on them can't be played."), went < 0 || g_terrain);
}

// The downloaded maps: every map on the downloaded list goes to the Recycle Bin where there is one, then the list.
// Only plain names in Custom Maps (DownloadedLine), never the game folder, and only a file whose bytes are still the downloaded ones: a map
// the player put there since under that name stays.
static void DeleteDownloaded(void)
{
	wchar_t dir[MAX_PATH], path[MAX_PATH], t[200], name[DOWNLOADED_NAME];
	BYTE was[32], sha[32];
	char* list = ReadDownloaded();
	int gone = 0, binned = 0, lost = 0, left = list ? 0 : 1;   // a list that can't be read is never deleted
	for (const char* p = list; (p = DownloadedLine(p, name, was)) != NULL;) {
		DWORD size;
		BOOL big;
		if (!name[0] || !MapsDir(dir) || !PathPrintf(path, MAX_PATH, L"%s%s", dir, name) || GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) continue;
		BYTE* data = ReadMapFile(path, &size, &big);
		if (!data) { if (!big) left++; continue; }   // in use; over the map cap: never a download
		BOOL same = Sha256Mem(data, size, sha) && !memcmp(sha, was, 32);
		free(data);
		if (!same) continue;
		int went = DeleteToBin(path);
		if (went < 0) { left++; continue; }
		gone++;
		if (went == 2) binned++;
		else if (went == 1) lost++;
	}
	free(list);
	if (!left && PathPrintf(path, MAX_PATH, L"%s%s", g_game, DOWNLOADED_LIST)) DeleteFileW(path);
	ListMaps();
	if (left) NoteNo(Tr(L"Some downloaded maps couldn't be deleted. Close the game and try again."));
	else {
		// where they went only when it is so for every one of them
		BOOL running = gone && GameRunningHere();
		if (gone && binned == gone) {
			if (running) TrF(t, 200, L"Downloaded maps moved to the Recycle Bin: %d. The game still lists them until you restart it.", gone);
			else TrF(t, 200, L"Downloaded maps moved to the Recycle Bin: %d.", gone);
		}
		else if (gone && lost == gone) {
			if (running) TrF(t, 200, L"Downloaded maps deleted for good: %d. The game still lists them until you restart it.", gone);
			else TrF(t, 200, L"Downloaded maps deleted for good: %d. There is no Recycle Bin for them here.", gone);
		}
		else if (running) TrF(t, 200, L"Downloaded maps deleted: %d. The game still lists them until you restart it.", gone);
		else TrF(t, 200, L"Downloaded maps deleted: %d.", gone);
		Note(t);
	}
}

// Does the game folder (which 0) or Custom Maps (1) have a file or folder called <name> with any extension (or none)?
static BOOL FolderHasName(int which, const wchar_t* name)
{
	wchar_t dir[MAX_PATH], pattern[MAX_PATH];
	WIN32_FIND_DATAW fd;
	if (!MapsFrom(which, dir) || !PathPrintf(pattern, MAX_PATH, L"%s%s.*", dir, name)) return TRUE;
	HANDLE h = FindFirstFileW(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	FindClose(h);
	return TRUE;
}

// The maps one Import finds already there: listed once when it needs them first, each read (its SHA-256) only when a file of
// the same size is imported, and at most once. A big pack would otherwise read the same maps again for every file in it.
typedef struct { int which; DWORD size; BOOL hashed; BYTE sha[32]; wchar_t file[MAX_PATH]; } have_map;
static struct { BOOL listed, modes; have_map* e; int count, room; mapcache checked; } g_have;   // modes: g_modeList is up to date

static void HaveAdd(int which, DWORD size, const BYTE* sha, const wchar_t* file)
{
	if (g_have.count == g_have.room) {
		int room = g_have.room ? g_have.room * 2 : 256;
		have_map* e = (have_map*)realloc(g_have.e, room * sizeof *e);
		if (!e) return;
		g_have.e = e;
		g_have.room = room;
	}
	have_map* m = &g_have.e[g_have.count++];
	m->which = which;
	m->size = size;
	m->hashed = sha != NULL;
	if (sha) memcpy(m->sha, sha, 32);
	wcscpy_s(m->file, MAX_PATH, file);
}

// Before and after one Import. The checks it makes are kept for the Maps screen's list (mapcache.h), which would make them again.
static void HaveStart(void)
{
	wchar_t path[MAX_PATH];
	memset(&g_have, 0, sizeof g_have);
	mapcache_open(&g_have.checked, PathPrintf(path, MAX_PATH, L"%s%s", g_game, L"CheckedMapsLauncher.dat") ? path : L"");
	for (unsigned i = 0; i < g_have.checked.count; i++) g_have.checked.e[i].seen = 1;   // keep them all: ListMaps drops the old ones
}

static void HaveEnd(void)
{
	mapcache_close(&g_have.checked);
	free(g_have.e);
	memset(&g_have, 0, sizeof g_have);
}

// Can a room send a map file of this name (mapname.h)? One copied in by hand can have any.
static BOOL SendableName(const wchar_t* file)
{
	char name[MAPNAME_MAX];
	size_t i = 0;
	for (; file[i]; i++) {
		if (i + 1 >= MAPNAME_MAX || file[i] > 0x7E) return FALSE;
		name[i] = (char)file[i];
	}
	name[i] = 0;
	return mapname_ok(name);
}

static int DeleteToBin(const wchar_t* file);

// The *.yrm in the game folder and Custom Maps with these bytes: TRUE = there is one under a name a room can send; *unsendable
// = there is one under a name it can't. went: those are deleted, 2 = to the Recycle Bin, 0 or 1 = deleted, -1 = one is still there.
static BOOL MapAlreadyIn(DWORD size, const BYTE sha[32], BOOL* unsendable, int* went)
{
	wchar_t dir[MAX_PATH], pattern[MAX_PATH], file[MAX_PATH];
	for (int which = 0; which < 2 && !g_have.listed; which++) {
		WIN32_FIND_DATAW fd;
		if (!MapsFrom(which, dir) || !PathPrintf(pattern, MAX_PATH, L"%s*.yrm", dir)) continue;
		HANDLE h = FindFirstFileW(pattern, &fd);
		if (h == INVALID_HANDLE_VALUE) continue;
		do {
			size_t n = wcslen(fd.cFileName);
			if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !fd.nFileSizeHigh && n > 4 && !_wcsicmp(fd.cFileName + n - 4, L".yrm"))
				HaveAdd(which, fd.nFileSizeLow, NULL, fd.cFileName);
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	g_have.listed = TRUE;
	BOOL found = FALSE;
	*unsendable = FALSE;
	if (went) *went = 2;
	for (int i = 0; i < g_have.count; i++) {
		have_map* m = &g_have.e[i];
		if (m->size != size) continue;
		if (!m->hashed) {
			DWORD got = 0;
			BOOL big = FALSE;
			BYTE* have = MapsFrom(m->which, dir) && PathPrintf(file, MAX_PATH, L"%s%s", dir, m->file) ? ReadMapFile(file, &got, &big) : NULL;
			m->hashed = have && got == size && Sha256Mem(have, got, m->sha);
			free(have);
		}
		if (!m->hashed || memcmp(m->sha, sha, 32)) continue;
		if (SendableName(m->file)) { found = TRUE; continue; }
		*unsendable = TRUE;
		if (!went) continue;
		int gone = MapsFrom(m->which, dir) && PathPrintf(file, MAX_PATH, L"%s%s", dir, m->file) ? DeleteToBin(file) : -1;
		if (gone < *went) *went = gone;
		if (gone >= 0) m->size = 0;   // matches no map
	}
	return found;
}

// Adds a map that passed the check. file: its file name, no folder.
static import_result AddMap(const BYTE* data, DWORD size, const mapcheck_info* info, const wchar_t* file, wchar_t t[200])
{
	wchar_t dir[MAX_PATH], title[64], shown[80], target[MAX_PATH], temp[MAX_PATH];
	BYTE hash[32];
	// what the player is told: the map's title as the game's list shows it; none: the file's own name
	if (!MapTitle(info, title, 64)) {
		const wchar_t* ext = wcsrchr(file, L'.');
		size_t n = ext ? (size_t)(ext - file) : wcslen(file);
		_snwprintf_s(title, 64, _TRUNCATE, L"%.*s", (int)(n > 60 ? 60 : n), file);
		if (!title[0]) wcscpy_s(title, 64, Tr(L"Imported map"));
	}
	BOOL hashed = Sha256Mem(data, size, hash), renames = FALSE;
	if (hashed && MapAlreadyIn(size, hash, &renames, NULL)) {
		// one you had downloaded in a room is your own from now on: off the downloaded list, so Delete keeps it
		DownloadedDrop(L"", hash);
		TrFit(t, 200, L"\"%s\" is already in your maps.", -1, title);
		return IM_HAVE;
	}
	// the name: 8 hex letters of the SHA-256 (the same on every PC), the next 8 when the game folder or Custom Maps has that name
	BOOL found = FALSE;
	if (hashed)
		for (int i = 0; i + 4 <= 32 && !found; i += 4) {
			swprintf_s(shown, 80, L"%02X%02X%02X%02X", hash[i], hash[i + 1], hash[i + 2], hash[i + 3]);
			found = !FolderHasName(0, shown) && !FolderHasName(1, shown);
		}
	if (!found) { Say(t, Tr(L"Not added: the map couldn't be saved in the Custom Maps folder. Is the disk full?")); return IM_NOT; }
	// the bytes as they are, through a temp file: a stopped copy never leaves half a map for the game to list
	BOOL ok = MapsDir(dir) && PathPrintf(target, MAX_PATH, L"%s%s.yrm", dir, shown) && PathPrintf(temp, MAX_PATH, L"%s%s.yrm.new", dir, shown)
		&& (CreateDirectoryW(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
	if (ok) {
		DWORD put = 0;
		DeleteFileW(temp);
		HANDLE o = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
		ok = o != INVALID_HANDLE_VALUE;
		if (ok) {
			ok = WriteFile(o, data, size, &put, NULL) && put == size && FlushFileBuffers(o);
			CloseHandle(o);
			ok = ok && MoveFileExW(temp, target, MOVEFILE_WRITE_THROUGH);   // no REPLACE: a map is never written over
			if (!ok) DeleteFileW(temp);
		}
	}
	if (!ok) { Say(t, Tr(L"Not added: the map couldn't be saved in the Custom Maps folder. Is the disk full?")); return IM_NOT; }
	mapcache_add(&g_have.checked, target, MC_OK);
	PathPrintf(temp, MAX_PATH, L"%s.yrm", shown);
	HaveAdd(1, size, hash, temp);
	DownloadedDrop(temp, NULL);   // a download of that name was deleted by hand: this one is imported
	// here already, under a file name rooms can't send: this copy takes the old one's place
	int went = -1;
	if (renames) MapAlreadyIn(size, hash, &renames, &went);
	if (went >= 0) {
		if (went < 2) TrFit(t, 200, L"\"%s\" has a new file name now, so rooms can send it. The old copy was deleted.", -1, title);
		else if (g_untilRestart) TrFit(t, 200, L"\"%s\" has a new file name; the old copy is in the Recycle Bin. Restart the game to see it.", -1, title);
		else TrFit(t, 200, L"\"%s\" has a new file name now, so rooms can send it. The old copy is in the Recycle Bin.", -1, title);
		return IM_ADDED_NOTE;
	}
	// objects of another mod: the game leaves them out, the map plays
	if (g_untilRestart) {
		if (info->rules_changed && info->missing) TrFit(t, 200, L"Added \"%s\". It changes rules and lacks some objects. Restart the game to see it.", -1, title);
		else if (info->missing) TrFit(t, 200, L"Added \"%s\". Some objects will be missing. Restart the game to see it.", -1, title);
		else if (info->rules_changed) TrFit(t, 200, L"Added \"%s\". It changes game rules. Restart the game to see it.", -1, title);
		else TrFit(t, 200, L"Added \"%s\". Restart the game to see it.", -1, title);
	}
	else if (info->rules_changed && info->missing) TrFit(t, 200, L"Added \"%s\". It changes game rules, and objects this game doesn't have will be missing.", -1, title);
	else if (info->missing) TrFit(t, 200, L"Added \"%s\". It uses objects this game doesn't have: they will be missing.", -1, title);
	else if (info->rules_changed) TrFit(t, 200, L"Added \"%s\". It changes game rules. In the game, pick it in the map list.", -1, title);
	else TrFit(t, 200, L"Added \"%s\". In the game, pick it in the map list.", -1, title);
	return info->rules_changed || info->missing ? IM_ADDED_NOTE : IM_ADDED;
}

// ---------------------------------------------------------------- modes
// Custom modes (Modes screen), the same way as maps: Import checks a file with modecheck.h and, when it passes, copies
// its bytes UNCHANGED to <game folder>\Custom Modes\<name>.blmode (every player must read the same rules). The folder is
// made on the first import; Uninstall keeps it (installer.c KeptName). The game does not read these yet.
// Test switch: YRQOL_TEST_MODES_IMPORT = the file to use instead of asking with Windows' file box.
static BOOL ModesDir(wchar_t* out)
{
	return PathPrintf(out, MAX_PATH, L"%sCustom Modes\\", g_game);
}

// The Modes screen's lists: the Name of every valid *.blmode in the Custom Modes folder (a file the check refuses isn't
// one); a pack downloaded in a room (saved as BLDL-<hex>.blmode, mapxfer.c) under "Downloaded modes", the others under "Your
// modes". Each also goes in g_modeList, for Import. A pack Skirmish doesn't list (its Base isn't Battle or Free For
// All: the game's own rule) is marked "(rooms only)".
static void ListModes(void)
{
	wchar_t dir[MAX_PATH], pattern[MAX_PATH];
	WIN32_FIND_DATAW fd;
	RowsStart(&g_modeRows);
	g_modeCount = 0;
	g_dlModeCount = 0;
	g_modeListCount = 0;
	HANDLE h = ModesDir(dir) && PathPrintf(pattern, MAX_PATH, L"%s*.blmode", dir) ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
	if (h != INVALID_HANDLE_VALUE) do {
		wchar_t file[MAX_PATH], item[120];
		size_t n = wcslen(fd.cFileName);
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n <= 7 || _wcsicmp(fd.cFileName + n - 7, L".blmode")   // "x.blmode_bak" matches by its short name
			|| !PathPrintf(file, MAX_PATH, L"%s%s", dir, fd.cFileName)) continue;
		DWORD size;
		BOOL big;
		modecheck_info info;
		BYTE* data = ReadMapFile(file, &size, &big);
		BOOL ok = data && modecheck_run(data, size, &info) == MD_OK;
		free(data);
		if (!ok || !MultiByteToWideChar(CP_UTF8, 0, info.name, -1, item, 120)) continue;
		BOOL dl = !_wcsnicmp(fd.cFileName, L"BLDL-", 5);
		if (dl) g_dlModeCount++;
		else g_modeCount++;
		if (g_modeListCount < MODE_LIST_MAX) {
			// a hand-imported pack by its Name and, when they differ, its file (two packs can share a Name)
			wcscpy_s(g_modeList[g_modeListCount].file, MAX_PATH, file);
			fd.cFileName[n - 7] = 0;
			if (dl || !wcscmp(fd.cFileName, item)) wcscpy_s(g_modeList[g_modeListCount].item, 120, item);
			else _snwprintf_s(g_modeList[g_modeListCount].item, 120, _TRUNCATE, L"%s (%s)", item, fd.cFileName);
			g_modeListCount++;
		}
		wchar_t shown[160];
		if (info.base == 0 || info.base == 2) wcscpy_s(shown, 160, item);
		else TrF(shown, 160, L"%s (rooms only)", item);
		RowAdd(&g_modeRows, dl ? ROW_DL : ROW_OWN, FALSE, item, shown, file);
	} while (FindNextFileW(h, &fd));
	if (h != INVALID_HANDLE_VALUE) FindClose(h);
	RowsEnd(&g_modeRows, Tr(L"Your modes"), g_modeCount, Tr(L"Downloaded modes"), g_dlModeCount, Tr(L"No modes yet."));
}

// Windows tells through this whether a deleted file is in the Recycle Bin: the item it became there, none = gone for good
// (no bin on that drive, or switched off). Only PostDeleteItem does anything.
typedef struct { IFileOperationProgressSink face; BOOL binned; } delete_sink;
static HRESULT STDMETHODCALLTYPE DsQuery(IFileOperationProgressSink* s, REFIID id, void** out)
{
	if (!IsEqualIID(id, &IID_IUnknown) && !IsEqualIID(id, &IID_IFileOperationProgressSink)) { *out = NULL; return E_NOINTERFACE; }
	*out = s;
	return S_OK;
}
static ULONG STDMETHODCALLTYPE DsRef(IFileOperationProgressSink* s) { (void)s; return 1; }   // on the caller's stack, outlives the operation
static HRESULT STDMETHODCALLTYPE DsNone(IFileOperationProgressSink* s) { (void)s; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsFinish(IFileOperationProgressSink* s, HRESULT r) { (void)s; (void)r; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPreRename(IFileOperationProgressSink* s, DWORD f, IShellItem* i, LPCWSTR n) { (void)s; (void)f; (void)i; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPostRename(IFileOperationProgressSink* s, DWORD f, IShellItem* i, LPCWSTR n, HRESULT r, IShellItem* c) { (void)s; (void)f; (void)i; (void)n; (void)r; (void)c; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPreTo(IFileOperationProgressSink* s, DWORD f, IShellItem* i, IShellItem* to, LPCWSTR n) { (void)s; (void)f; (void)i; (void)to; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPostTo(IFileOperationProgressSink* s, DWORD f, IShellItem* i, IShellItem* to, LPCWSTR n, HRESULT r, IShellItem* c) { (void)s; (void)f; (void)i; (void)to; (void)n; (void)r; (void)c; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPreDelete(IFileOperationProgressSink* s, DWORD f, IShellItem* i) { (void)s; (void)f; (void)i; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPostDelete(IFileOperationProgressSink* s, DWORD f, IShellItem* i, HRESULT r, IShellItem* c)
{
	(void)f; (void)i;
	if (SUCCEEDED(r) && c) ((delete_sink*)s)->binned = TRUE;
	return S_OK;
}
static HRESULT STDMETHODCALLTYPE DsPreNew(IFileOperationProgressSink* s, DWORD f, IShellItem* to, LPCWSTR n) { (void)s; (void)f; (void)to; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsPostNew(IFileOperationProgressSink* s, DWORD f, IShellItem* to, LPCWSTR n, LPCWSTR t, DWORD a, HRESULT r, IShellItem* c) { (void)s; (void)f; (void)to; (void)n; (void)t; (void)a; (void)r; (void)c; return S_OK; }
static HRESULT STDMETHODCALLTYPE DsProgress(IFileOperationProgressSink* s, UINT all, UINT done) { (void)s; (void)all; (void)done; return S_OK; }
static IFileOperationProgressSinkVtbl g_deleteSink = { DsQuery, DsRef, DsRef, DsNone, DsFinish, DsPreRename, DsPostRename, DsPreTo, DsPostTo, DsPreTo, DsPostTo,
	DsPreDelete, DsPostDelete, DsPreNew, DsPostNew, DsProgress, DsNone, DsNone, DsNone };

// Delete a file, to the Recycle Bin where there is one. 2 = it is in the Recycle Bin, 1 = gone for good, 0 = deleted but
// Windows (or Wine) didn't say where it went, -1 = not deleted. Test switch: YRQOL_TEST_NO_BIN = as on a drive without one.
static int DeleteToBin(const wchar_t* file)
{
	wchar_t from[MAX_PATH + 1] = L"", off[4];
	delete_sink sink = { { &g_deleteSink }, FALSE };
	IFileOperation* op = NULL;
	IShellItem* item = NULL;
	DWORD flags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | (GetEnvironmentVariableW(L"YRQOL_TEST_NO_BIN", off, 4) ? 0 : FOF_ALLOWUNDO);
	HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	BOOL told = SUCCEEDED(CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation, (void**)&op))
		&& SUCCEEDED(SHCreateItemFromParsingName(file, NULL, &IID_IShellItem, (void**)&item))
		&& SUCCEEDED(IFileOperation_SetOperationFlags(op, flags)) && SUCCEEDED(IFileOperation_SetOwnerWindow(op, g_wnd))
		&& SUCCEEDED(IFileOperation_DeleteItem(op, item, &sink.face)) && SUCCEEDED(IFileOperation_PerformOperations(op));
	if (item) IShellItem_Release(item);
	if (op) IFileOperation_Release(op);
	if (SUCCEEDED(init)) CoUninitialize();
	if (GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES) return told ? (sink.binned ? 2 : 1) : 0;
	if (told) return -1;   // in use
	// no IFileOperation that works (Wine's is a stub): the older call; double-NUL ended
	wcscpy_s(from, MAX_PATH, file);
	from[wcslen(from) + 1] = 0;
	SHFILEOPSTRUCTW old = { g_wnd, FO_DELETE, from, NULL, (FILEOP_FLAGS)flags };
	return !SHFileOperationW(&old) && !old.fAnyOperationsAborted && GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES ? 0 : -1;
}

// The picked line's file went away by hand since the list was read: read it again and say so.
static void PickedGone(BOOL modes)
{
	if (modes) ListModes(); else ListMaps();
	NoteNo(Tr(L"That file isn't there any more. The list is up to date again."));
}

// USE FIRST on the Maps page: the picked terrain pack goes to the top of the player's order.
static void TerrainFirst(void)
{
	wchar_t path[MAX_PATH], t[200];
	if (!FirstablePicked()) return;
	const list_row r = *Picked();   // a copy: the list is read anew below
	BOOL classic = TerrainPath(path) && !_wcsicmp(r.file, path);
	BOOL ok = GetFileAttributesW(r.file) != INVALID_FILE_ATTRIBUTES && packstore_save(g_game, g_terrain, classic ? PACKSTORE_CLASSIC : BaseName(r.file), NULL);
	ListMaps();
	if (!ok) { NoteNo(Tr(L"The order of the terrain packs couldn't be saved. Is the disk full?")); return; }
	TrFit(t, 200, L"\"%s\" is used first now when more than one of your terrain packs fit a map.", -1, r.name);
	Note(t);
}

// DELETE on the Maps and Modes pages: the line picked in the list. A map or a mode goes to the Recycle Bin (one someone sent can't be had
// back otherwise); so do the Terrain Expansion and, by the line "Downloaded maps", every downloaded map. The game reads the folders when
// it starts, so a running game keeps what it had until it restarts.
static void DeletePicked(void)
{
	wchar_t t[200];
	const BOOL modes = g_screen == SC_MODES;
	if (!DeletablePicked()) return;
	const list_row r = *Picked();   // a copy: the list is read anew below
	if (r.kind == ROW_TERRAIN) { DeleteTerrain(&r); return; }
	if (r.kind == ROW_HEAD_DL) { DeleteDownloaded(); return; }
	if (GetFileAttributesW(r.file) == INVALID_FILE_ATTRIBUTES) { PickedGone(modes); return; }
	int went = DeleteToBin(r.file);
	if (went >= 0 && !modes && r.kind == ROW_DL) DownloadedDrop(BaseName(r.file), NULL);
	if (modes) ListModes(); else ListMaps();
	if (went < 0) {
		NoteNo(modes ? Tr(L"That mode couldn't be deleted. Close the game and try again.") : Tr(L"That map couldn't be deleted. Close the game and try again."));
		return;
	}
	if (GameRunningHere()) {
		if (went == 2) TrFit(t, 200, L"Deleted \"%s\" (in the Recycle Bin). The game still has it until you restart it.", -1, r.name);
		else if (went == 1) TrFit(t, 200, L"Deleted \"%s\" for good (no Recycle Bin). The game still has it until you restart it.", -1, r.name);
		else TrFit(t, 200, L"Deleted \"%s\". The game still has it until you restart it.", -1, r.name);
	}
	else if (went == 2) TrFit(t, 200, L"Deleted \"%s\". It is in the Recycle Bin.", -1, r.name);
	else if (went == 1) TrFit(t, 200, L"Deleted \"%s\". It is gone for good: there is no Recycle Bin for it here.", -1, r.name);
	else TrFit(t, 200, L"Deleted \"%s\".", -1, r.name);
	Note(t);
}

// A file name (no extension) from the text from..end: only letters Windows allows, `most` at most, no space or dot at the end.
static void FileStem(const wchar_t* from, const wchar_t* end, size_t most, wchar_t name[80])
{
	size_t n = 0;
	for (; from < end && n < most; from++) if (*from >= 0x20 && !wcschr(L"<>:\"/\\|?*", *from)) name[n++] = *from;
	if (n && IS_HIGH_SURROGATE(name[n - 1])) n--;   // the cut fell inside a letter written as two (an emoji)
	name[n] = 0;
	while (n && (name[n - 1] == L' ' || name[n - 1] == L'.')) name[--n] = 0;
}

// Is that file in a folder the game reads maps or modes from?
static BOOL WhereTheGameReads(const wchar_t* path)
{
	wchar_t dir[MAX_PATH];
	const size_t n = BaseName(path) - path;
	for (int i = 0; i < 3; i++)
		if ((i == 2 ? ModesDir(dir) : MapsFrom(i, dir)) && wcslen(dir) == n && !_wcsnicmp(dir, path, n)) return TRUE;
	return FALSE;
}

// EXPORT on the Maps and Modes pages: a copy of the picked map or mode, the bytes as they are, under the name the player knows it by (in
// the game's folder an imported map is called something like 9F3A22C1.yrm). Test switch: YRQOL_TEST_ITEM_EXPORT = the folder
// to save in instead of asking with Windows' file box.
static void ExportPicked(void)
{
	wchar_t name[80], path[MAX_PATH], temp[MAX_PATH], t[200];
	const BOOL modes = g_screen == SC_MODES;
	const wchar_t* ext = modes ? L"blmode" : L"yrm";
	if (!OnePicked()) return;
	const list_row r = *Picked();
	FileStem(r.name, r.name + wcslen(r.name), 70, name);
	if (!name[0] || DeviceName(name)) {
		const wchar_t* file = BaseName(r.file);
		FileStem(file, wcsrchr(file, L'.') ? wcsrchr(file, L'.') : file + wcslen(file), 70, name);
	}
	if (!PathPrintf(path, MAX_PATH, L"%s.%s", name, ext) || !PickSaveAs(ext, path)) return;
	if (GetFileAttributesW(r.file) == INVALID_FILE_ATTRIBUTES) { PickedGone(modes); return; }
	if (WhereTheGameReads(path)) { NoteNo(Tr(L"The game reads that folder, so the copy would be listed twice. Pick another one.")); return; }
	// through a temp file: a stopped copy never leaves half a file, or takes the place of the one that was there
	if (!PathPrintf(temp, MAX_PATH, L"%s.new", path) || !CopyFileW(r.file, temp, FALSE) || !SetFileAttributesW(temp, FILE_ATTRIBUTE_NORMAL)
		|| !MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(temp);
		NoteNo(Tr(L"It couldn't be saved there. Pick another folder."));
		return;
	}
	TrFit(t, 200, L"Exported \"%s\". Share the file; others add it with Import.", -1, r.name);
	Note(t);
}

// What Import says about a pack the check refused, in player words.
static const wchar_t* ModeRefusal(modecheck_result r)
{
	switch (r) {
	case MD_TOO_BIG: return Tr(L"Not added: that file is over 256 KB, more than any mode pack needs.");
	case MD_BOM: return Tr(L"Not added: save that file as UTF-8 without BOM and import it again.");
	case MD_EMPTY: case MD_NUL: case MD_CONTROL: case MD_LONG_LINE: case MD_MANY_SECTIONS: case MD_BAD_HEADER: case MD_BAD_LINE: case MD_OUTSIDE:
		return Tr(L"Not added: that isn't a normal mode pack (binary data, huge lines or lines that don't belong).");
	case MD_INHERIT: case MD_INCLUDE:
		return Tr(L"Not added: that pack inherits from or includes other sections or files. Mode packs can't.");
	case MD_NO_MODE: return Tr(L"Not added: that pack has no [Mode] part, with its Name= and Base= lines.");
	case MD_MODE_TWICE: case MD_UNKNOWN_KEY: case MD_BAD_NAME: case MD_BAD_BASE: case MD_BAD_AI: case MD_BAD_FILTER: case MD_BAD_TOOLTIP:
		return Tr(L"Not added: the [Mode] part of that pack is missing or wrong.");
	case MD_STOCK_NAME: return Tr(L"Not added: that pack is named like one of the game's own modes. It needs a name of its own.");
	case MD_NO_RULES: return Tr(L"Not added: that pack changes no rules.");
	default: return Tr(L"Not added: that file couldn't be read.");
	}
}

// The same, naming the line when the check found one at fault: one short line for the status bar (a pack maker can find it).
static const wchar_t* ModeRefusalAt(modecheck_result r, const modecheck_info* info, wchar_t* out, size_t size)
{
	wchar_t text[40];
	if (info->line <= 0) return ModeRefusal(r);
	CheckLine(info->line_text, text, 40);
	switch (r) {
	case MD_INHERIT: case MD_INCLUDE:
		TrFit(out, size, L"Not added: line %d uses something mode packs can't use: \"%s\"", info->line, text); break;
	case MD_MODE_TWICE: case MD_UNKNOWN_KEY:
		TrFit(out, size, L"Not added: line %d of the [Mode] part is wrong: \"%s\"", info->line, text); break;
	default:
		TrFit(out, size, L"Not added: line %d doesn't belong in a mode pack: \"%s\"", info->line, text); break;
	}
	return out;
}

// Does the Custom Modes folder have a file called <name> with any extension?
static BOOL ModesHaveName(const wchar_t* dir, const wchar_t* name)
{
	wchar_t pattern[MAX_PATH];
	WIN32_FIND_DATAW fd;
	if (!PathPrintf(pattern, MAX_PATH, L"%s%s.*", dir, name)) return TRUE;
	HANDLE h = FindFirstFileW(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	FindClose(h);
	return TRUE;
}

// Adds a mode pack that passed the check. file: its file name, no folder.
static import_result AddMode(const BYTE* data, DWORD size, const modecheck_info* info, const wchar_t* file, wchar_t t[200])
{
	wchar_t dir[MAX_PATH], name[80], shown[80], target[MAX_PATH], temp[MAX_PATH];
	// The game loads a pack's bytes once (a copy is skipped) and at most MODES_MAX packs (the rest don't load): refuse
	// both here, so "Added" means the game will have it.
	if (!g_have.modes) ListModes();
	g_have.modes = TRUE;
	for (int i = 0; i < g_modeListCount; i++) {
		DWORD have = 0;
		BOOL haveBig = FALSE;
		WIN32_FILE_ATTRIBUTE_DATA a;
		if (GetFileAttributesExW(g_modeList[i].file, GetFileExInfoStandard, &a) && a.nFileSizeLow != size) continue;
		BYTE* other = ReadMapFile(g_modeList[i].file, &have, &haveBig);
		BOOL same = other && have == size && !memcmp(other, data, size);
		free(other);
		if (same) { TrFit(t, 200, L"Not added: you already have that mode, as \"%s\".", -1, g_modeList[i].item); return IM_HAVE; }
	}
	if (g_modeCount + g_dlModeCount >= MODES_MAX) { Say(t, Tr(L"Not added: you have 32 modes, the most the game takes. Delete one first.")); return IM_NOT; }
	if (!ModesDir(dir)) { Say(t, Tr(L"Not added: the mode couldn't be saved in the Custom Modes folder. Is the disk full?")); return IM_NOT; }
	// the name: the file's own, without folder and extension, by the rules of the key presets
	const wchar_t* base = file;
	const wchar_t* ext = wcsrchr(base, L'.');
	if (!ext) ext = base + wcslen(base);
	FileStem(base, ext, PRESET_NAME_MAX, name);
	if (!name[0]) wcscpy_s(name, 80, Tr(L"Imported mode"));
	BOOL found = FALSE;
	wcscpy_s(shown, 80, name);
	for (int i = 1; i < 100 && !found; i++) {
		if (i > 1) swprintf_s(shown, 80, L"%s %d", name, i);
		found = !DeviceName(shown) && !ModesHaveName(dir, shown);
	}
	if (!found) { Say(t, Tr(L"There are too many modes with that name. Rename the file and import it again.")); return IM_NOT; }
	// the bytes as they are, through a temp file: a stopped copy never leaves half a pack in the list
	CreateDirectoryW(dir, NULL);
	BOOL ok = PathPrintf(target, MAX_PATH, L"%s%s.blmode", dir, shown) && PathPrintf(temp, MAX_PATH, L"%s%s.blmode.new", dir, shown);
	if (ok) {
		DWORD put = 0;
		DeleteFileW(temp);
		HANDLE o = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
		ok = o != INVALID_HANDLE_VALUE;
		if (ok) {
			ok = WriteFile(o, data, size, &put, NULL) && put == size && FlushFileBuffers(o);
			CloseHandle(o);
			ok = ok && MoveFileExW(temp, target, MOVEFILE_WRITE_THROUGH);   // no REPLACE: a pack is never written over
			if (!ok) DeleteFileW(temp);
		}
	}
	if (!ok) { Say(t, Tr(L"Not added: the mode couldn't be saved in the Custom Modes folder. Is the disk full?")); return IM_NOT; }
	g_have.modes = FALSE;
	// Skirmish lists only Battle and Free For All types (the game's own rule); the other bases play in rooms.
	const BOOL skirmish = info->base == 0 || info->base == 2;
	// the player is told the pack's own Name, as the Modes page and the game show it (not the file's)
	wchar_t title[120];
	if (!MultiByteToWideChar(CP_UTF8, 0, info->name, -1, title, 120) || !title[0]) wcscpy_s(title, 120, shown);
	if (g_untilRestart) {
		if (info->strangers) TrFit(t, 200, L"Added \"%s\". It was made for another mod. Restart the game to see it.", -1, title);
		else if (skirmish) TrFit(t, 200, L"Added \"%s\". Restart the game to see it.", -1, title);
		else TrFit(t, 200, L"Added \"%s\". It plays in rooms only. Restart the game to see it.", -1, title);
	}
	else if (info->strangers) TrFit(t, 200, L"Added \"%s\". It was made for another mod: it changes units this game doesn't have.", -1, title);
	else if (skirmish) TrFit(t, 200, L"Added \"%s\". You can play it in Skirmish and in rooms.", -1, title);
	else TrFit(t, 200, L"Added \"%s\". You can play it in rooms only, not in Skirmish.", -1, title);
	return skirmish && !info->strangers ? IM_ADDED : IM_ADDED_NOTE;
}

// ---------------------------------------------------------------- import
// Import on the Maps page and on the Modes page is the same: any number of maps, mode packs and zips of them, each file
// sorted by what it holds, not by the page. One plain file is answered in the status bar as ever; more than one, or a
// zip, with a count there and, when there is more to say, a box that lists the files.
typedef struct { int maps, modes, have, not, files, others; wchar_t* text; size_t len, cap; } import_tally;

// Has the file a section of that name ("[Map]")? The checks refuse a broken file before they get to say what it is.
static BOOL HasPart(const BYTE* data, DWORD size, const char* part)
{
	size_t n = strlen(part);
	for (DWORD i = 0; i + n <= size; i++) {
		if (data[i] == '[' && !_strnicmp((const char*)data + i, part, n)) return TRUE;
		while (i < size && data[i] != '\n') i++;
		while (i + 1 < size && (data[i + 1] == ' ' || data[i + 1] == '\t')) i++;   // the next i++ is on the line's first letter
	}
	return FALSE;
}

static BOOL HasExt(const wchar_t* file, const wchar_t* ext)
{
	const wchar_t* dot = wcsrchr(file, L'.');
	return dot && !_wcsicmp(dot, ext);
}

// An archive Import can't open: a .rar or a .7z, or a zip in a zip. By how it starts, or by its name when it is too big to be read.
static BOOL IsArchive(const BYTE* data, DWORD size, const wchar_t* file)
{
	if (!data) return HasExt(file, L".rar") || HasExt(file, L".7z") || HasExt(file, L".zip");
	return size >= 6 && (!memcmp(data, "Rar!\x1A\x07", 6) || !memcmp(data, "7z\xBC\xAF\x27\x1C", 6) || !memcmp(data, "PK\3\4", 4));
}

// One file: a map, a mode pack or neither. data NULL: it couldn't be read, or big: over 3 MB. *mode: it went to the modes.
static import_result AddFile(const BYTE* data, DWORD size, BOOL big, const wchar_t* file, BOOL* mode, wchar_t t[200])
{
	const BOOL mapName = HasExt(file, L".yrm") || HasExt(file, L".mpr") || HasExt(file, L".map"), modeName = HasExt(file, L".blmode");
	mapcheck_info map;
	modecheck_info pack;
	*mode = FALSE;
	t[0] = 0;
	if ((data || big) && IsArchive(data, size, file)) {
		Say(t, Tr(L"Not added: Battle Lab can't open that archive. Unpack it and import the files."));
		return IM_NOT;
	}
	if (!_wcsicmp(file, TERRAINPACK_FILE)) {   // only out of a zip: a loose .mix goes to AddTerrain
		Say(t, Tr(L"Not added: the Terrain Expansion is in that zip. Unpack it and import expandmd06.mix."));
		return IM_NOT;
	}
	if (!data) {
		Say(t, big && modeName ? ModeRefusal(MD_TOO_BIG) : MapRefusal(big ? MC_TOO_BIG : MC_NOMEM));
		return big && !mapName && !modeName ? IM_OTHER : IM_NOT;
	}
	mapcheck_result asMap = mapcheck_run(data, size, &map);
	if (asMap == MC_NO_TERRAIN && map.expansion) {
		Say(t, Tr(L"Not added: that map needs the Terrain Expansion. Import expandmd06.mix (version 2.02a) first."));
		return IM_NOT;
	}
	modecheck_result asMode = modecheck_run(data, size, &pack);
	if (asMap == MC_OK && asMode == MD_OK) { Say(t, Tr(L"Not added: that file is a map and a mode pack in one.")); return IM_NOT; }
	if (asMap == MC_OK) return AddMap(data, size, &map, file, t);
	if (asMode == MD_OK) { *mode = TRUE; return AddMode(data, size, &pack, file, t); }
	const wchar_t* why;
	if (mapName || (!modeName && HasPart(data, size, "[Map]"))) why = MapRefusalAt(asMap, &map, t, 200);
	else if (modeName || HasPart(data, size, "[Mode]")) why = ModeRefusalAt(asMode, &pack, t, 200);
	else { Say(t, Tr(L"Not added: that isn't a map or a mode pack.")); return IM_OTHER; }
	if (why != t) Say(t, why);
	return IM_NOT;
}

static const wchar_t* ZipRefusal(zip_result r)
{
	switch (r) {
	case ZR_DAMAGED: return Tr(L"Not added: that zip is damaged. Get it again.");
	case ZR_TOO_BIG: return Tr(L"Not added: that zip is too big (at most 64 MB and 200 files). Unpack it and import the files.");
	case ZR_PASSWORD: return Tr(L"Not added: that zip has a password. Unpack it and import the files.");
	case ZR_KIND: return Tr(L"Not added: Battle Lab can't read that kind of zip. Unpack it and import the files.");
	default: return Tr(L"Not added: that file couldn't be read.");
	}
}

static void TallyText(import_tally* all, const wchar_t* a, const wchar_t* b, const wchar_t* c)
{
	size_t need = all->len + wcslen(a) + wcslen(b) + wcslen(c) + 1;
	if (need > all->cap) {
		wchar_t* more = (wchar_t*)realloc(all->text, need * 2 * sizeof(wchar_t));
		if (!more) return;
		all->text = more;
		all->cap = need * 2;
	}
	swprintf_s(all->text + all->len, all->cap - all->len, L"%s%s%s", a, b, c);
	all->len = need - 1;
}

static void TallyFile(import_tally* all, import_result r, BOOL mode, const wchar_t* file, const wchar_t* t)
{
	all->files++;
	if (r == IM_HAVE) all->have++;
	else if (r == IM_NOT || r == IM_OTHER) { all->not++; TallyText(all, file, L"\r\n", L""); TallyText(all, t, L"\r\n\r\n", L""); }
	else {
		if (mode) all->modes++; else all->maps++;
		if (r == IM_ADDED_NOTE) TallyText(all, t, L"\r\n\r\n", L"");
	}
}

// The box: the count, then the files not added, each with its reason, and what else there is to know. It scrolls, so it
// lists them all. The tests read its text and press OK.
static void ShowImportBox(const wchar_t* text)
{
	SkinBox(g_wnd, text, L"Battle Lab", MB_OK);
}

// A zip: named .zip, or it starts like one whatever its name.
static BOOL IsZip(const wchar_t* path)
{
	BYTE head[4] = { 0 };
	DWORD got = 0;
	if (HasExt(path, L".zip")) return TRUE;
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	BOOL ok = GetFileType(h) == FILE_TYPE_DISK && ReadFile(h, head, 4, &got, NULL) && got == 4 && !memcmp(head, "PK\3\4", 4);
	CloseHandle(h);
	return ok;
}

// The files of a zip into *list: all of them in memory before the first is added. t = why not.
static BOOL ReadZip(const wchar_t* path, zip_list* list, wchar_t t[200])
{
	DWORD size;
	BOOL big;
	list->count = 0;
	BYTE* data = ReadFileUpTo(path, ZIP_MAX_SIZE, &size, &big);
	zip_result r = data ? zip_read(data, size, list) : big ? ZR_TOO_BIG : ZR_NOMEM;
	free(data);
	if (r == ZR_TOO_BIG && zip_lists(path, TERRAINPACK_FILE, TERRAINPACK_SIZE)) Say(t, Tr(L"Not added: the Terrain Expansion is in that zip. Unpack it and import expandmd06.mix."));   // it alone is over the limit
	else if (r != ZR_OK) Say(t, ZipRefusal(r));
	else if (!list->count) Say(t, Tr(L"Not added: there is nothing in that zip."));
	return r == ZR_OK && list->count > 0;
}

// A pack of many files takes seconds: from half a second on, the status bar says how far it is (four times a second), and
// asking for messages keeps Windows from calling the window "Not responding". Only messages sent to us run here: the filter
// matches nothing, so clicks and keys wait until the import is done. g_importShown: how often it was shown, for the tests.
static void ImportStep(int done, int total)
{
	static DWORD next;
	MSG m;
	DWORD now = GetTickCount();
	if (!total) { next = now + 500; g_importShown = 0; return; }   // the import starts
	PeekMessageW(&m, NULL, WM_APP + 0x3FF0, WM_APP + 0x3FF0, PM_NOREMOVE);
	if ((int)(now - next) < 0) return;
	next = now + 250;
	g_importShown++;
	TrF(g_note, 200, L"Adding files: %d of %d", done, total);   // not Note: the tests wait for the result there
	g_noteUntil = now + 8000;
	g_noteStays = FALSE;
	TrackHover();
	g_noteOver = g_hover;
	RedrawWindow(g_wnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
}

static BOOL IsTerrain(const wchar_t* path) { return HasExt(path, L".mix"); }   // AddTerrain looks at what is in it

static void Import(const wchar_t* page)
{
	static wchar_t paths[65536];
	wchar_t t[200] = L"";
	import_tally all = { 0 };
	BOOL mode, one;
	if (!PickFiles(FALSE, page, paths, ARRAYSIZE(paths))) return;
	zip_list* zip = (zip_list*)malloc(sizeof(zip_list));
	if (!zip) return;
	HCURSOR was = SetCursor(LoadCursorW(NULL, IDC_WAIT));
	one = !paths[wcslen(paths) + 1];
	const BOOL running = GameRunningHere();
	g_untilRestart = running && one && !IsZip(paths);   // more than one: the count says it, once
	int total = 0, done = 0;
	for (const wchar_t* path = paths; *path; path += wcslen(path) + 1) total++;
	// the terrain first: a map picked together with it can need it. The .mix files picked together are one pack; 2.02a alone is
	// the Terrain Expansion the game opens today (AddTerrain), anything else a pack of its own (AddPack).
	TerrainLook();
	const wchar_t* mix[PACKSTORE_FILES];
	int mixes = 0;
	for (const wchar_t* path = paths; *path; path += wcslen(path) + 1)
		if (IsTerrain(path)) { if (mixes < PACKSTORE_FILES) mix[mixes] = path; mixes++; }
	if (mixes && mixes == total) { one = TRUE; g_untilRestart = running; }   // only the files of one pack: said as of one file, no box
	if (mixes) {
		import_result r = mixes == 1 && terrainpack_check(mix[0]) == TP_OK ? AddTerrain(mix[0], t) : AddPack(mix, mixes, t);
		TallyFile(&all, r, FALSE, BaseName(mix[0]), t);
		if (r == IM_ADDED_NOTE) all.maps--;   // no map: the box's line says what it is
	}
	HaveStart();
	ImportStep(0, 0);
	for (const wchar_t* path = paths; *path; path += wcslen(path) + 1) {
		const wchar_t* file = BaseName(path);
		ImportStep(++done, total);
		if (IsTerrain(path)) continue;
		if (IsZip(path)) {
			if (!ReadZip(path, zip, t)) { TallyFile(&all, IM_NOT, FALSE, file, t); continue; }
			int others = 0;   // a readme, a picture: only counted, a map pack often has some
			for (int i = 0; i < zip->count; i++) {
				const zip_file* f = &zip->file[i];
				ImportStep(i + 1, zip->count);
				import_result r = AddFile(f->data, f->size, f->big, f->name, &mode, t);
				if (r == IM_OTHER) others++;
				else TallyFile(&all, r, mode, f->name, t);
			}
			if (others == zip->count) {   // nothing usable in it: said as of a zip that is refused
				Say(t, Tr(L"Not added: there are no maps or mode packs in that zip."));
				TallyFile(&all, IM_NOT, FALSE, file, t);
			} else {
				one = FALSE;
				all.others += others;
			}
			zip_free(zip);
		} else {
			DWORD size;
			BOOL big;
			BYTE* data = ReadMapFile(path, &size, &big);
			import_result r = AddFile(data, size, big, file, &mode, t);
			free(data);
			TallyFile(&all, r, mode, file, t);
		}
	}
	free(zip);
	HaveEnd();
	ListMaps();
	ListModes();
	SetCursor(was);
	g_untilRestart = FALSE;
	if (!one && running && all.maps + all.modes > 0)
		TrF(t, 200, L"Maps added: %d. Modes added: %d. Already here: %d. Not added: %d. Restart the game to see them.", all.maps, all.modes, all.have, all.not);
	else if (!one) TrF(t, 200, L"Maps added: %d. Game modes added: %d. Already here: %d. Not added: %d.", all.maps, all.modes, all.have, all.not);
	NoteFor(t, all.not > 0);   // one plain file, or one zip that was refused: just what happened to it
	Layout();  // the test line's maps= and modes= counts follow the lists
	if (!one && all.len) {
		import_tally box = { 0 };
		wchar_t skipped[100];
		TrF(skipped, 100, L"Other files skipped: %d", all.others);
		TallyText(&box, t, L"\r\n\r\n", all.text);
		if (all.others) TallyText(&box, skipped, L"\r\n", L"");
		if (box.text) { ShowImportBox(box.text); NoteFor(t, all.not > 0); }   // its time starts when the box is closed
		free(box.text);
	}
	free(all.text);
}

static void SaveSettings(void)
{
	WritePrivateProfileStringW(L"Launcher", L"CheckUpdates", g_autoCheck ? L"1" : L"0", g_ini);
	WritePrivateProfileStringW(L"Launcher", L"CloseOnPlay", g_closeOnPlay ? L"1" : L"0", g_ini);
}

static void OnCommand(int id)
{
	if (g_noteStays) { g_note[0] = 0; g_noteStays = FALSE; InvalidateRect(g_wnd, NULL, FALSE); }
	switch (id) {
	case ID_MIN: ShowWindow(g_wnd, SW_MINIMIZE); return;
	case ID_CLOSE: case ID_EXIT: SendMessageW(g_wnd, WM_CLOSE, 0, 0); return;
	case ID_PLAY:
		if (StartGame(L"")) Layout();
		else NoteNo(Tr(L"Play.cmd is missing from Battle Lab's Game folder."));
		return;
	case ID_UPDATE:
		if (g_newer) { g_upd = U_AVAILABLE; g_screen = SC_HOME; Layout(); }
		else StartCheck(FALSE);
		return;
	case ID_SETTINGS: g_screen = g_screen == SC_HOME ? SC_SETTINGS : SC_HOME; Layout(); return;
	case ID_KEYS: ListPresets(); g_screen = SC_KEYS; Layout(); return;
	case ID_KEXPORT: ExportKeys(); Layout(); return;   // Layout: the test line's presets= count follows the list
	case ID_KIMPORT: ImportKeys(); Layout(); return;
	case ID_MAPS: ListMaps(); g_screen = SC_MAPS; Layout(); return;
	case ID_MIMPORT: Import(L"maps"); return;
	case ID_MFOLDER: { wchar_t dir[MAX_PATH]; if (MapsDir(dir)) { CreateDirectoryW(dir, NULL); ShellExecuteW(g_wnd, L"open", dir, NULL, NULL, SW_SHOWNORMAL); } return; }
	case ID_MEXPORT: case ID_DEXPORT: ExportPicked(); Layout(); return;
	case ID_MDELETE: case ID_DDELETE: DeletePicked(); Layout(); return;   // Layout: the list and the test line follow
	case ID_MFIRST: TerrainFirst(); Layout(); return;   // Layout: the list and the test line follow
	case ID_MODES: ListModes(); g_screen = SC_MODES; Layout(); return;
	case ID_DIMPORT: Import(L"modes"); return;
	case ID_DFOLDER: { wchar_t dir[MAX_PATH]; if (ModesDir(dir)) { CreateDirectoryW(dir, NULL); ShellExecuteW(g_wnd, L"open", dir, NULL, NULL, SW_SHOWNORMAL); } return; }
	case ID_KFOLDER: { wchar_t dir[MAX_PATH]; if (PresetDir(dir)) { CreateDirectoryW(dir, NULL); ShellExecuteW(g_wnd, L"open", dir, NULL, NULL, SW_SHOWNORMAL); } return; }
	case ID_WEB: ShellExecuteW(g_wnd, L"open", GEN_WEBSITE_URL, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_GIT: ShellExecuteW(g_wnd, L"open", GEN_SOURCE_URL, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_DISCORD: ShellExecuteW(g_wnd, L"open", GEN_DISCORD_URL, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_A:
		if (g_play == PL_FAILED) g_play = PL_IDLE;
		else if (g_upd == U_AVAILABLE) {
			// The setup updates the installed Battle Lab (the one in Windows' Apps list), so only that copy offers it.
			if (!g_canMaint && !g_test) NoteNo(Tr(L"This copy wasn't installed with Battle Lab Setup. Get the new version from the GitHub page."));
			else StartDownload();
			return;
		}
		else if (g_upd == U_ERROR) { g_upd = U_IDLE; StartCheck(FALSE); return; }
		else g_upd = U_IDLE;
		Layout();
		return;
	case ID_B:
		if (g_play == PL_FAILED) { if (!g_plain) CopyDetails(); return; }
		if (g_upd == U_DOWNLOADING) { g_cancel = 1; return; }
		g_upd = U_IDLE;
		Layout();
		return;
	case ID_BACK: g_screen = g_screen == SC_KEYS || g_screen == SC_MAPS || g_screen == SC_MODES ? SC_SETTINGS : SC_HOME; Layout(); return;   // Keys, Maps and Modes are pages of Settings
	case ID_AUTO: g_autoCheck = !g_autoCheck; SaveSettings(); InvalidateRect(Ctl(id), NULL, FALSE); return;
	case ID_CLOSEPLAY: g_closeOnPlay = !g_closeOnPlay; SaveSettings(); InvalidateRect(Ctl(id), NULL, FALSE); return;
	case ID_WIPE: g_wipe = !g_wipe; InvalidateRect(Ctl(id), NULL, FALSE); return;
	case ID_FOLDER: ShellExecuteW(g_wnd, L"open", g_dir, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_REPAIR: Maintenance(L"--maintenance --now"); return;
	case ID_UNINSTALL: g_wipe = FALSE; g_screen = SC_UNINSTALL; Layout(); return;
	case ID_UNNO: g_screen = SC_SETTINGS; Layout(); return;
	case ID_UNYES: Maintenance(g_wipe ? L"--uninstall --now --wipe" : L"--uninstall --now"); return;
	case IDOK: {   // Enter: press the button that has the keyboard
		HWND f = GetFocus();
		if (f && GetParent(f) == g_wnd) SendMessageW(f, BM_CLICK, 0, 0);
		return;
	}
	case IDCANCEL:   // Esc: back out of where we are
		if (g_screen == SC_UNINSTALL) OnCommand(ID_UNNO);
		else if (g_screen == SC_SETTINGS || g_screen == SC_KEYS || g_screen == SC_MAPS || g_screen == SC_MODES) OnCommand(ID_BACK);
		else if (g_play == PL_FAILED || g_upd == U_CURRENT || g_upd == U_AVAILABLE || g_upd == U_ERROR || g_upd == U_OFF) { g_play = g_play == PL_FAILED ? PL_IDLE : g_play; g_upd = U_IDLE; Layout(); }
		return;
	}
}

static void SetHover(int id)
{
	if (id == g_hover) return;
	int old = g_hover;
	g_hover = id;
	if (id && id != g_noteOver) g_noteOver = 0;
	if (old) InvalidateRect(Ctl(old), NULL, FALSE);
	if (id) InvalidateRect(Ctl(id), NULL, FALSE);
	RECT bar = { 0, S(566), S(960), S(600) };
	InvalidateRect(g_wnd, &bar, FALSE);
}

static void TrackHover(void)
{
	POINT p;
#ifdef YRQOL_TEST_KEY
	// the tests never move the mouse: they name the button it is over (1 = none)
	int at = (int)(INT_PTR)GetPropW(g_wnd, L"BattleLabHover");
	if (at) { SetHover(at == 1 ? 0 : at); return; }
#endif
	GetCursorPos(&p);
	if (WindowFromPoint(p) != g_wnd && GetParent(WindowFromPoint(p)) != g_wnd) { SetHover(0); return; }
	ScreenToClient(g_wnd, &p);
	HWND c = ChildWindowFromPointEx(g_wnd, p, CWP_SKIPINVISIBLE);
	SetHover(c && c != g_wnd ? GetDlgCtrlID(c) : 0);
}

static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg)
	{
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		int w = S(960), h = S(600);
		HDC mem = CreateCompatibleDC(dc);
		HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
		HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
		PaintMain(mem);
		BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top, mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
		SelectObject(mem, old);
		DeleteObject(bmp);
		DeleteDC(mem);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_MEASUREITEM:
		((MEASUREITEMSTRUCT*)lp)->itemHeight = S(ROW_H);
		return TRUE;
	case WM_CTLCOLORLISTBOX:   // below the last line
		SetDCBrushColor((HDC)wp, C_FIELD);
		return (LRESULT)GetStockObject(DC_BRUSH);
	case WM_CTLCOLORBTN:
		// Windows fills an owner-drawn button with this brush before it asks us to draw it. Its own is a pale grey, which could
		// be seen (and photographed) as a white button for a moment: an empty one leaves the old picture until ours is there.
		return (LRESULT)GetStockObject(NULL_BRUSH);
	case WM_DRAWITEM: {
		DRAWITEMSTRUCT* d = (DRAWITEMSTRUCT*)lp;
		if (d->CtlID == ID_ROWS) {
			const row_set* rows = RowsHere();
			if (rows && g_listScreen == g_screen && g_listStamp == rows->stamp && d->itemID < (UINT)rows->count)
				DrawRow(d->hDC, &d->rcItem, &rows->e[d->itemID], (d->itemState & ODS_SELECTED) != 0, (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT));
			return TRUE;
		}
		RECT wr;
		GetWindowRect(d->hwndItem, &wr);
		MapWindowPoints(NULL, hwnd, (POINT*)&wr, 2);
		// off screen first: a button repaints on every hover change
		int w = d->rcItem.right, h = d->rcItem.bottom;
		HDC mem = CreateCompatibleDC(d->hDC);
		HBITMAP bmp = CreateCompatibleBitmap(d->hDC, w, h);
		HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
		DrawBtn(mem, d->rcItem, (int)d->CtlID, g_hover == (int)d->CtlID, (d->itemState & ODS_SELECTED) != 0,
			(d->itemState & ODS_DISABLED) != 0, (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT), wr.top);
		BitBlt(d->hDC, 0, 0, w, h, mem, 0, 0, SRCCOPY);
		if (d->CtlID == ID_PLAY) SetPropW(hwnd, L"BattleLabDrawn", (HANDLE)1);   // for the tests: our drawing ran
		SelectObject(mem, old);
		DeleteObject(bmp);
		DeleteDC(mem);
		return TRUE;
	}
	case WM_NCHITTEST: {
		POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
		ScreenToClient(hwnd, &p);
		if (p.y < S(36) && p.x < S(868)) return HTCAPTION;   // drag by our own title bar
		break;
	}
	case WM_SETCURSOR:
		TrackHover();
		break;
	case WM_LBUTTONDOWN: {
		POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
		if (ListPress(p)) return 0;
		break;
	}
	case WM_MOUSEMOVE:
		if (g_barDrag) { ListDrag((short)HIWORD(lp)); return 0; }
		break;
	case WM_LBUTTONUP:
		if (g_barDrag) ReleaseCapture();
		break;
	case WM_CAPTURECHANGED:
		g_barDrag = FALSE;
		break;
	case WM_MOUSEWHEEL: {   // the list box has no scroll bar of its own, so it leaves the wheel to us, as the buttons do
		static int rest;
		UINT lines = 3;
		SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
		if (!RowsHere()) return 0;
		if (lines == WHEEL_PAGESCROLL || lines > (UINT)RowsShown()) lines = RowsShown();
		rest += GET_WHEEL_DELTA_WPARAM(wp) * (int)lines;
		if (rest / WHEEL_DELTA) ListScroll(ListMsg(LB_GETTOPINDEX, 0, 0) - rest / WHEEL_DELTA);
		rest %= WHEEL_DELTA;
		return 0;
	}
	case WM_COMMAND:
		if (LOWORD(wp) == ID_ROWS) {
			if (HIWORD(wp) != LBN_SELCHANGE) return 0;
			if (g_noteStays) { g_note[0] = 0; g_noteStays = FALSE; }
			Layout();   // which buttons are on, and the scroll bar
			return 0;
		}
		if (HIWORD(wp) == BN_CLICKED || LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) OnCommand(LOWORD(wp));
		return 0;
	case WM_TIMER:
		if (wp == TIMER_ANIM) {
			RECT bar = { S(SCR_X), S(BODY_Y + 40), S(SCR_X + SCR_W), S(BODY_Y + 70) };
			InvalidateRect(hwnd, &bar, FALSE);
			return 0;
		}
		if (g_hover) TrackHover();
		if (g_note[0] && !g_noteStays && (int)(GetTickCount() - g_noteUntil) > 0) { g_note[0] = 0; InvalidateRect(hwnd, NULL, FALSE); }
		if (g_play == PL_STARTING) {
			BOOL ended = WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0;
			if (GameWindowShown() || (!ended && GetTickCount() - g_playStart > 120000)) {
				g_plain = HookModuleLoaded(GameWindowShown() ? OurGameWindow() : NULL) == 0;
				if (GameWindowShown() && GetPrivateProfileIntW(L"Launcher", L"LogNextStart", 0, g_ini)) WritePrivateProfileStringW(L"Launcher", L"LogNextStart", NULL, g_ini);
				if (g_closeOnPlay || g_direct) {
					g_play = PL_RUNNING;   // once: the timer keeps running while a box is open
					if (g_plain) SkinBox(hwnd, PlainText(), L"Battle Lab", MB_ICONWARNING);
					DestroyWindow(hwnd);
					return 0;
				}
				g_play = PL_RUNNING;
				Layout();
				ShowWindow(hwnd, SW_MINIMIZE);
			} else if (ended) {
				DWORD code = 0;
				g_hookFail = GetExitCodeProcess(g_proc, &code) && code == 3;   // cmd passes on gamemd.exe's exit code
				FailDiag(code);
				WritePrivateProfileStringW(L"Launcher", L"LogNextStart", L"1", g_ini);
				if (g_direct) {   // no launcher window: the same text in a box (it used to close silently)
					// Once: the timer keeps running while the box is open, so the state leaves PL_STARTING first. Not in
					// the offline checks (YRQOL_TEST_OFFSCREEN), which start the game this way with no game to start.
					wchar_t box[1600], off[4];
					g_play = PL_FAILED;
					KillTimer(hwnd, (UINT_PTR)wp);
					if (GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) { DestroyWindow(hwnd); return 0; }
					_snwprintf_s(box, 1600, _TRUNCATE, L"%s\n\n%s", g_hookFail ? HookFailText() : g_failText,
						Tr(L"Press Yes to copy the details for a bug report."));
					if (SkinBox(hwnd, box, L"Battle Lab", MB_ICONERROR | MB_YESNO) == IDYES) CopyDetails();
					DestroyWindow(hwnd);
					return 0;
				}
				g_play = PL_FAILED;
				Layout();
			}
		} else if (g_play == PL_RUNNING && WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0) {
			g_play = g_plain ? PL_FAILED : PL_IDLE;   // a game that ran without Battle Lab: say why when the player is back
			Layout();
			if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);   // back on screen when the player leaves the game
			SetForegroundWindow(hwnd);
		}
		return 0;
	case WM_APP_CHECK: {
		check_t* c = (check_t*)lp;
		if (c->code == R_NEWER) { g_rel = c->rel; g_newer = TRUE; wcscpy_s(g_latest, 32, c->rel.tag); }
		else if (c->code == R_CURRENT) wcscpy_s(g_latest, 32, VerCmp(c->rel.tag, GEN_VERSION) < 0 ? GEN_VERSION : c->rel.tag);
		if (!c->silent && g_upd == U_CHECKING) {
			if (c->code == R_NEWER) g_upd = U_AVAILABLE;
			else if (c->code == R_CURRENT) g_upd = U_CURRENT;
			else { g_upd = U_ERROR; g_err = c->code; g_errDownload = FALSE; }
		}
		free(c);
		Layout();
		return 0;
	}
	case WM_APP_PROGRESS:
		if (wp == 1 && g_upd == U_DOWNLOADING) { g_upd = U_VERIFYING; Layout(); }
		else { RECT body = { S(SCR_X), S(BODY_Y + 40), S(SCR_X + SCR_W), S(BODY_Y + 104) }; InvalidateRect(hwnd, &body, FALSE); }
		return 0;
	case WM_APP_DOWNLOAD: {
		HANDLE f = wp == R_OK ? TakeDownload() : INVALID_HANDLE_VALUE;
		if (wp == R_OK && f == INVALID_HANDLE_VALUE) wp = R_CANCEL;   // already discarded
		if (wp == R_OK) g_dlOk++;
		if (wp == R_OK && g_test) {
			// test mode never runs what it downloaded; the tests read the command it would have run
			wchar_t cmd[UPDATE_CMD];
			if (!UpdateCommand(cmd, UPDATE_CMD)) cmd[0] = 0;
			SetWindowTextW(Ctl(ID_UPDCMD), cmd);
			CloseHandle(f);
			DropDownload(g_dlPath);
			g_upd = U_AVAILABLE;
			Note(L"Test mode: the download was checked and not run.");
		} else if (wp == R_OK) {
			// f keeps writers out of the checked file until the setup has started from it; after that the setup
			// holds its own file locked and checks it against --sha256 before it reads its packed files from it
			wchar_t cmd[UPDATE_CMD];
			BOOL fits = UpdateCommand(cmd, UPDATE_CMD);
			BOOL ok = GameRunningHere() || !fits ? FALSE : Run(cmd, 0, NULL);
			CloseHandle(f);
			if (ok) { DestroyWindow(hwnd); return 0; }
			DropDownload(g_dlPath);
			if (GameRunningHere()) { g_upd = U_AVAILABLE; NoteNo(Tr(L"Yuri's Revenge is running. Close it, then update.")); }
			else { g_upd = U_ERROR; g_err = R_RUN; g_errDownload = TRUE; }
		} else if (wp == R_CANCEL) g_upd = U_AVAILABLE;
		else { g_upd = U_ERROR; g_err = (int)wp; g_errDownload = TRUE; }
		Layout();
		return 0;
	}
	case 0x02E0: {   // WM_DPICHANGED: moved to a screen with another scale
		const RECT* to = (const RECT*)lp;
		g_dpi = HIWORD(wp);
		SkinFonts(g_inst);
		SetWindowPos(hwnd, NULL, to->left, to->top, S(960), S(600), SWP_NOZORDER | SWP_NOACTIVATE);
		Layout();
		return 0;
	}
	case WM_CLOSE:
		g_cancel = 1;   // a check or download on its way stops, and a download being checked is discarded
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		RemovePropW(hwnd, L"BattleLabDrawn");
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- test switches
// The whole window as it would be drawn: the background, then every button that is showing.
static void DrawAll(HDC mem)
{
	PaintMain(mem);
	g_lintButtons = TRUE;
	for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
		int id = GetDlgCtrlID(c);
		if (id == ID_STATE || !(GetWindowLongW(c, GWL_STYLE) & WS_VISIBLE)) continue;
		RECT wr;
		GetWindowRect(c, &wr);
		MapWindowPoints(NULL, g_wnd, (POINT*)&wr, 2);
		if (id == ID_ROWS) {
			for (int i = 0; i < RowsShown() && i < RowsHere()->count; i++) {
				RECT rc = { wr.left, wr.top + i * S(ROW_H), wr.right, wr.top + (i + 1) * S(ROW_H) };
				DrawRow(mem, &rc, &RowsHere()->e[i], i == ListMsg(LB_GETCURSEL, 0, 0), FALSE);
			}
			continue;
		}
		DrawBtn(mem, wr, id, id == g_hover, FALSE, !IsWindowEnabled(c), FALSE, wr.top);
	}
}

static void RenderAll(const wchar_t* dir)
{
	static const struct { const wchar_t* name; int screen, upd, play; BOOL newer; int err; BOOL maint, hook, plain; int fail; } k[] = {
		{ L"home", SC_HOME, U_IDLE, PL_IDLE, FALSE, 0 }, { L"starting", SC_HOME, U_IDLE, PL_STARTING, FALSE, 0 },
		{ L"failed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0 }, { L"checking", SC_HOME, U_CHECKING, PL_IDLE, FALSE, 0 },
		{ L"current", SC_HOME, U_CURRENT, PL_IDLE, FALSE, 0 }, { L"off", SC_HOME, U_OFF, PL_IDLE, FALSE, 0 },
		{ L"available", SC_HOME, U_AVAILABLE, PL_IDLE, TRUE, 0 }, { L"downloading", SC_HOME, U_DOWNLOADING, PL_IDLE, TRUE, 0 },
		{ L"verifying", SC_HOME, U_VERIFYING, PL_IDLE, TRUE, 0 }, { L"error", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_CONNECT },
		{ L"home-newer", SC_HOME, U_IDLE, PL_IDLE, TRUE, 0 }, { L"settings", SC_SETTINGS, U_IDLE, PL_IDLE, FALSE, 0 },
		{ L"uninstall", SC_UNINSTALL, U_IDLE, PL_IDLE, FALSE, 0 }, { L"keys", SC_KEYS, U_IDLE, PL_IDLE, FALSE, 0 }, { L"maps", SC_MAPS, U_IDLE, PL_IDLE, FALSE, 0 }, { L"modes", SC_MODES, U_IDLE, PL_IDLE, FALSE, 0 }, { L"refused", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_SIG },
		{ L"running", SC_HOME, U_IDLE, PL_RUNNING, FALSE, 0 }, { L"failed-installed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE },
		{ L"settings-installed", SC_SETTINGS, U_IDLE, PL_IDLE, FALSE, 0, TRUE }, { L"error-limit", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_LIMIT },
		{ L"error-none", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_NONE }, { L"error-bad", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_BAD },
		{ L"error-hash", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_HASH }, { L"error-disk", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_DISK },
		{ L"error-run", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_RUN }, { L"failed-hooks", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, FALSE, TRUE },
		{ L"failed-hooks-installed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, TRUE },
		{ L"plain", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, FALSE, FALSE, TRUE }, { L"plain-installed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, FALSE, TRUE },
		// a game that closed early, what FailDiag names (fail: FAIL_*), the longest names a player is likely to see
		{ L"failed-copy-missing", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, FALSE, FALSE, FAIL_COPY_MISSING },
		{ L"failed-copy-missing-dev", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, FALSE, FALSE, FALSE, FAIL_COPY_MISSING },
		{ L"failed-source-missing", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, FALSE, FALSE, FAIL_SOURCE_MISSING },
		{ L"failed-extra", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, FALSE, FALSE, FAIL_EXTRA },
		{ L"failed-extra-dev", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, FALSE, FALSE, FALSE, FAIL_EXTRA },
		{ L"failed-differs", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, FALSE, FALSE, FAIL_DIFFERS },
	};
	wcscpy_s(g_rel.tag, 32, L"9.9.9");
	wcscpy_s(g_rel.notes, 1500, L"• First sample line of release notes.\n• Second sample line, long enough to show how a line wraps inside the notes box of the launcher.\n• Third.");
	g_rel.size = 28619021;
	g_mapCount = 152; g_dlCount = 103; g_modeCount = 12; g_dlModeCount = 18;   // headings with numbers as long as they get
	for (int m = 0; m < 2; m++) {
		row_set* rows = m ? &g_modeRows : &g_mapRows;
		wchar_t name[40];
		RowsStart(rows);
		for (int i = 0; i < (m ? 12 : 4); i++) {
			swprintf_s(name, 40, m ? L"Sample mode %d" : L"Sample map %d", i + 1);
			RowAdd(rows, ROW_OWN, FALSE, name, name, L"");
		}
		for (int i = 0; i < 18; i++) {
			swprintf_s(name, 40, L"Sample download %d", i + 1);
			RowAdd(rows, ROW_DL, FALSE, name, name, L"");
		}
		if (m) RowsEnd(rows, Tr(L"Your modes"), g_modeCount, Tr(L"Downloaded modes"), g_dlModeCount, L"");
		else RowsEnd(rows, Tr(L"Your maps"), g_mapCount, Tr(L"Downloaded maps"), g_dlCount, L"");
	}
	SkinLintStart(dir);
	for (int i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
		wchar_t path[MAX_PATH];
		g_screen = k[i].screen; g_upd = k[i].upd; g_play = k[i].play; g_newer = k[i].newer; g_err = k[i].err;
		g_canMaint = k[i].maint;
		g_hookFail = k[i].hook;
		g_plain = k[i].plain;
		g_failText[0] = 0;
		if (StartsWithI(k[i].name, L"failed-") && !k[i].hook)
			FailText(k[i].fail, k[i].fail == FAIL_EXTRA ? L"expandmd06.mix, expandmd07.mix" : k[i].fail == FAIL_DIFFERS
				? L"ra2md.mix, multimd.mix, expandmd01.mix" : L"movmd03.mix, expandmd01.mix", 0xC0000005);
		g_errDownload = g_err >= R_HASH;
		g_dlDone = 13000000; g_dlTotal = 28619021;
		wcscpy_s(g_latest, 32, k[i].newer ? L"9.9.9" : k[i].upd == U_CURRENT ? GEN_VERSION : L"");
		g_hover = i == 0 ? ID_PLAY : 0;
		g_wipe = FALSE;
		Layout();
		if (RowsHere()) { ListMsg(LB_SETCURSEL, 1, 0); Layout(); }
		swprintf_s(path, MAX_PATH, L"%s\\%s.bmp", dir, k[i].name);
		SkinRenderTo(path, DrawAll);
	}
	SkinLintEnd();
}

// Check, download and checksum with no window; one line per step in out. Never runs what it downloaded.
static int SelfTestUpdate(const wchar_t* out)
{
	static release_t rel;
	static const char* names[] = { "NEWER", "CURRENT", "CONNECT", "LIMIT", "NONE", "BAD", "HASH", "DISK", "RUN", "CANCEL", "OK", "SIG" };
	FILE* f = NULL;
	if (_wfopen_s(&f, out, L"w") || !f) return 2;
	if (!g_updOk) { fprintf(f, "CHECK OFF\n"); fclose(f); return 0; }
	int r = CheckRelease(&rel);
	fprintf(f, "CHECK %s %ls\n", names[r], rel.tag);
	if (r == R_NEWER) {
		wchar_t path[MAX_PATH];
		HANDLE h;
		BYTE hash[32];
		r = DownloadRelease(&rel, path, &h, hash);
		fprintf(f, "DOWNLOAD %s\n", names[r]);
		if (r == R_OK) { CloseHandle(h); DropDownload(path); }
	}
	fclose(f);
	return 0;
}

// --selftest-map OUT FILE...: one line per file, "<result id>|<code>|<rules 0|1>|<starts>|<w>x<h>|<first rules section>|<look>"
// (mapcheck.h; look = 1: mapcheck_look, the lists' quick look, passes it with the same answers), for scripts/test-launcher.py. No window.
static int SelfTestMap(const wchar_t* out, int argc, wchar_t** argv)
{
	FILE* f = NULL;
	if (_wfopen_s(&f, out, L"w") || !f) return 2;
	// YRQOL_TEST_PACK_TILES=<6 counts>: as if this PC had a pack with those tiles (mc_pack_tiles); "2.02a": the pack, not read
	char pack[80];
	DWORD n = GetEnvironmentVariableA("YRQOL_TEST_PACK_TILES", pack, sizeof pack);
	if (n && n < sizeof pack) {
		mc_terrain_pack = 1;
		mc_pack_read = sscanf_s(pack, "%ld,%ld,%ld,%ld,%ld,%ld", mc_pack_tiles, mc_pack_tiles + 1, mc_pack_tiles + 2, mc_pack_tiles + 3, mc_pack_tiles + 4, mc_pack_tiles + 5) == 6;
	}
	for (int i = 0; i < argc; i++) {
		DWORD size;
		BOOL big;
		mapcheck_info info;
		BYTE* data = ReadMapFile(argv[i], &size, &big);
		mapcheck_result r = data ? mapcheck_run(data, size, &info) : big ? MC_TOO_BIG : MC_NOMEM;
		if (!data) memset(&info, 0, sizeof info);
		int const expansion = info.expansion;
		info.expansion = 0;   // the quick look doesn't unpack the terrain
		mapcheck_info quick;
		int look = data && mapcheck_look(data, size, &quick) == MC_OK && !memcmp(&quick, &info, sizeof info);   // both start zeroed
		free(data);
		fprintf(f, "%s|%d|%d|%d|%dx%d|%s|%d|%d\n", mapcheck_id(r), (int)r, info.rules_changed, info.starts, info.width, info.height, info.rules_section, look, info.missing + 2 * expansion);
	}
	fclose(f);
	return 0;
}

// --selftest-pack OUT FILE...: the files together are one terrain pack, the one that wins first. One line,
// "<result id>|<entries>|<not terrain>|<tiles of each theater>|<entry it is about>" (packread.h), then the terrain's numbers, one a line. No window.
static int SelfTestPack(const wchar_t* out, int argc, wchar_t** argv)
{
	packread_file files[PR_MAX_FILES];
	packread_info info;
	FILE* f = NULL;
	if (argc > PR_MAX_FILES || _wfopen_s(&f, out, L"w") || !f) return 2;
	for (int i = 0; i < argc; i++) {
		LARGE_INTEGER size = { 0 };
		HANDLE h = CreateFileW(argv[i], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		HANDLE map = h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &size) && !size.HighPart ? CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
		files[i].data = map ? (const unsigned char*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : NULL;
		files[i].size = files[i].data ? size.LowPart : 0;   // the process ends right after: nothing is closed
	}
	packread_result r = packread_run(files, argc, &info);
	fprintf(f, "%s|%d|%d|%ld,%ld,%ld,%ld,%ld,%ld|%08lX\n", packread_id(r), info.entries, info.other,
		info.tiles[0], info.tiles[1], info.tiles[2], info.tiles[3], info.tiles[4], info.tiles[5], info.bad);
	for (int i = 0; i < info.idCount; i++) fprintf(f, "%08lX\n", info.ids[i]);
	packread_free(&info);
	fclose(f);
	return 0;
}

// --selftest-mode OUT FILE...: one line per file, "<result id>|<code>|<base>|ai=0|1|<map filter>|<rules sections>|<rules lines>|<name>|<another mod's units>"
// (modecheck.h), for scripts/test-launcher.py. No window.
static int SelfTestMode(const wchar_t* out, int argc, wchar_t** argv)
{
	FILE* f = NULL;
	if (_wfopen_s(&f, out, L"w") || !f) return 2;
	for (int i = 0; i < argc; i++) {
		DWORD size;
		BOOL big;
		modecheck_info info;
		BYTE* data = ReadMapFile(argv[i], &size, &big);
		modecheck_result r = data ? modecheck_run(data, size, &info) : big ? MD_TOO_BIG : MD_EMPTY;
		if (!data) { memset(&info, 0, sizeof info); info.base = -1; }
		free(data);
		fprintf(f, "%s|%d|%s|%d|%s|%d|%d|%s|%d\n", modecheck_id(r), (int)r, info.base >= 0 ? modecheck_bases[info.base] : "-", info.ai,
			info.map_filter, info.sections, info.lines, info.name, info.strangers);
	}
	fclose(f);
	return 0;
}

// --selftest-picks OUT CAP FOLDER NAME...: what OlderBoxPaths makes of the older file box's answer for these picks, a path a
// line, or "no" when they don't fit in CAP letters. No window.
static int SelfTestPicks(const wchar_t* out, int argc, wchar_t** argv)
{
	static wchar_t paths[65536];
	FILE* f = NULL;
	if (argc < 3 || _wfopen_s(&f, out, L"w, ccs=UTF-8") || !f) return 2;
	DWORD cap = (DWORD)_wtoi(argv[0]), at = 0, nameAt = (DWORD)wcslen(argv[1]) + 1;
	if (cap > ARRAYSIZE(paths)) cap = ARRAYSIZE(paths);
	if (argc == 3) swprintf_s(paths, ARRAYSIZE(paths), L"%s\\%s", argv[1], argv[2]);   // one pick: a whole path
	else for (int i = 1; i < argc; i++) { wcscpy_s(paths + at, ARRAYSIZE(paths) - at, argv[i]); at += (DWORD)wcslen(argv[i]) + 1; }
	if (!OlderBoxPaths(paths, nameAt, cap)) fwprintf(f, L"no\n");
	else for (const wchar_t* p = paths; *p; p += wcslen(p) + 1) fwprintf(f, L"%s\n", p);
	fclose(f);
	return 0;
}

// --selftest-zip OUT FILE...: per zip a line "zip|<result id>|<files>" (zipread.h), then per file in it "file|<size>|<big 0|1>|<SHA-256>|<name>",
// for scripts/test-launcher.py. Nothing is added, no window.
static int SelfTestZip(const wchar_t* out, int argc, wchar_t** argv)
{
	FILE* f = NULL;
	zip_list* list = (zip_list*)malloc(sizeof(zip_list));
	if (!list || _wfopen_s(&f, out, L"w, ccs=UTF-8") || !f) return 2;
	for (int i = 0; i < argc; i++) {
		DWORD size;
		BOOL big;
		BYTE* data = ReadFileUpTo(argv[i], ZIP_MAX_SIZE, &size, &big);
		list->count = 0;
		zip_result r = data ? zip_read(data, size, list) : big ? ZR_TOO_BIG : ZR_NOMEM;
		free(data);
		fwprintf(f, L"zip|%hs|%d\n", zip_id(r), list->count);
		for (int k = 0; k < list->count; k++) {
			BYTE sha[32] = { 0 };
			const zip_file* e = &list->file[k];
			if (e->data) Sha256Mem(e->data, e->size, sha);
			fwprintf(f, L"file|%u|%d|", e->size, e->big);
			for (int b = 0; b < 32; b++) fwprintf(f, L"%02x", sha[b]);
			fwprintf(f, L"|%s\n", e->name);
		}
		zip_free(list);
	}
	free(list);
	fclose(f);
	return 0;
}

// ---------------------------------------------------------------- join links
// --join battlelab://join/<Room Code>: Setup registers the link, Rally Point's Join
// buttons on Discord open it through join.battlelab.games. The code goes to yrqol-join.txt in the game folder as
// "<unix seconds> <code>"; the game's menu pass (FriendsHub.cpp JoinLinkPass) reads and deletes it, and joins the room.
// Same code rules as the game (zt_parse_code): spaces and dashes don't count, small letters are fine, I / L = 1, O = 0.
// The link must start with battlelab://join/ (any case); "join/" further in doesn't count.
// canon gets the 12 code characters, no dashes; FALSE = no Room Code.
static BOOL ParseJoinLink(const wchar_t* link, char canon[16])
{
	static const char b32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
	static const wchar_t prefix[] = L"battlelab://join/";
	const size_t plen = ARRAYSIZE(prefix) - 1;
	canon[0] = 0;
	if (!link || _wcsnicmp(link, prefix, plen) != 0) return FALSE;
	const wchar_t* p = link + plen;
	int n = 0;
	BOOL bad = FALSE;
	for (; *p && !bad; p++) {
		wchar_t c = *p;
		if (c == L'%' && p[1] == L'2' && (p[2] == L'D' || p[2] == L'd')) { p += 2; continue; }   // an escaped dash
		if (c == L'%' && p[1] == L'2' && p[2] == L'0') { p += 2; continue; }                    // an escaped space
		if (c == L' ' || c == L'-' || c == L'/') continue;
		if (c >= L'a' && c <= L'z') c -= 32;
		if (c == L'I' || c == L'L') c = L'1';
		if (c == L'O') c = L'0';
		if (c > 127 || !c || !strchr(b32, (char)c) || n >= 12) { bad = TRUE; break; }
		canon[n++] = (char)c;
	}
	canon[n] = 0;
	if (bad || n != 12) { SecureZeroMemory(canon, 16); return FALSE; }
	return TRUE;
}

// --selftest-join LINK FILE (scripts/test-launcher.py): writes "JOIN <code>" or "JOIN bad" to FILE, no window, no game.
static int SelfTestJoin(const wchar_t* link, const wchar_t* out)
{
	char canon[16];
	FILE* f = NULL;
	if (_wfopen_s(&f, out, L"w") || !f) return 2;
	fprintf(f, "JOIN %s\n", ParseJoinLink(link, canon) ? canon : "bad");
	fclose(f);
	return 0;
}

// --selftest-lang DIR FILE: writes "LANG <code>" to FILE, the language the launcher takes with the game in DIR.
static int SelfTestLang(const wchar_t* dir, const wchar_t* out)
{
	FILE* f = NULL;
	if (_wfopen_s(&f, out, L"w") || !f) return 2;
	LangPick(dir);
	fprintf(f, "LANG %s\n", g_lang ? g_lang->Code : "en");
	fclose(f);
	return 0;
}

// FailDiag on a made-up game folder (scripts/test-launcher.py): "TEXT <the failed screen's text>", then Copy details.
static int SelfTestFail(const wchar_t* dir, const wchar_t* code, const wchar_t* out)
{
	FILE* f = NULL;
	if (_wfopen_s(&f, out, L"w, ccs=UTF-8") || !f) return 2;
	g_selftestFail = TRUE;
	PathPrintf(g_game, MAX_PATH, L"%s\\", dir);
	g_canMaint = TRUE;
	g_hookFail = wcstoul(code, NULL, 0) == 3;
	FailDiag(wcstoul(code, NULL, 0));
	fwprintf(f, L"TEXT %s\n%s", g_failText, g_details);
	fclose(f);
	return 0;
}

// 0 = done (the game was open: brought forward), 1 = refused, 2 = start the game.
static int JoinLink(const wchar_t* link)
{
	char canon[16];
	if (!ParseJoinLink(link, canon)) {
		SkinBox(NULL, Tr(L"This Join link doesn't hold a Room Code. Ask the host for their code and use Join with Room Code "
			L"in Battle Lab's Multiplayer screen."), L"Battle Lab", MB_ICONINFORMATION);
		return 1;
	}
	wchar_t path[MAX_PATH];
	char text[64];
	int len = sprintf_s(text, sizeof text, "%lld %s\n", (long long)_time64(NULL), canon);
	SecureZeroMemory(canon, sizeof canon);
	HANDLE f = PathPrintf(path, MAX_PATH, L"%syrqol-join.txt", g_game)
		? CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
	DWORD put = 0;
	BOOL ok = f != INVALID_HANDLE_VALUE && len > 0 && WriteFile(f, text, (DWORD)len, &put, NULL) && put == (DWORD)len;
	if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
	SecureZeroMemory(text, sizeof text);
	if (!ok) {
		SkinBox(NULL, Tr(L"Battle Lab couldn't pass the Room Code to the game (its folder can't be written to). Use Join with "
			L"Room Code in the Multiplayer screen instead."), L"Battle Lab", MB_ICONERROR);
		return 1;
	}
	if (GameRunningHere()) {
		HWND w = OurGameWindow();   // the game the Room Code went to, not another copy open on the PC
		if (w) { if (IsIconic(w)) ShowWindow(w, SW_RESTORE); SetForegroundWindow(w); }
		return 0;
	}
	return 2;
}

// ---------------------------------------------------------------- start-up
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show)
{
	(void)prev; (void)show;
	g_inst = inst;
	DWORD n = SelfPath(g_dir) ? (DWORD)wcslen(g_dir) : 0;
	while (n > 0 && g_dir[n - 1] != L'\\') n--;
	g_dir[n] = 0;
	LangPick(L"");
	// Every file the launcher opens is g_dir + a short name: a folder too long for the longest of them is refused
	// here, once, with a message (swprintf_s used to end the program with none).
	if (!n || n + wcslen(MAINT_EXE) >= MAX_PATH || !PathPrintf(g_ini, MAX_PATH, L"%s" INI_NAME, g_dir)) {
		SkinBox(NULL, Tr(L"Battle Lab's folder has a path too long for Windows. Move the Battle Lab folder somewhere with a shorter path "
			L"and start it again."), L"Battle Lab", MB_ICONERROR);
		return 1;
	}
	{
		wchar_t play[MAX_PATH];   // n + "Game\Play.cmd" is shorter than n + MAINT_EXE, checked above
		BOOL sub = PathPrintf(g_game, MAX_PATH, L"%s" GAME_DIR L"\\", g_dir) && PathPrintf(play, MAX_PATH, L"%sPlay.cmd", g_game)
			&& GetFileAttributesW(play) != INVALID_FILE_ATTRIBUTES;
		if (!sub) wcscpy_s(g_game, MAX_PATH, g_dir);
	}
	LangPick(g_game);   // the launcher speaks the installed game's language
	InitUpdateSource();

	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	const wchar_t* renderDir = NULL;
	int renderScale = 100;
	if (argc >= 3 && wcscmp(argv[1], L"--selftest-update") == 0) return SelfTestUpdate(argv[2]);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-map") == 0) return SelfTestMap(argv[2], argc - 3, argv + 3);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-pack") == 0) return SelfTestPack(argv[2], argc - 3, argv + 3);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-mode") == 0) return SelfTestMode(argv[2], argc - 3, argv + 3);
	if (argc >= 6 && wcscmp(argv[1], L"--selftest-picks") == 0) return SelfTestPicks(argv[2], argc - 3, argv + 3);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-zip") == 0) return SelfTestZip(argv[2], argc - 3, argv + 3);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-join") == 0) return SelfTestJoin(argv[2], argv[3]);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-lang") == 0) return SelfTestLang(argv[2], argv[3]);
	if (argc >= 5 && wcscmp(argv[1], L"--selftest-faildiag") == 0) return SelfTestFail(argv[2], argv[3], argv[4]);
	wchar_t boxTest[4];
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-box") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", boxTest, 4))   // --selftest-box TYPE TEXT: one message box (MB_ flags); exits with the answer
		return SkinBox(NULL, argv[3], L"Battle Lab", (UINT)_wtoi(argv[2]));
	if (argc >= 3 && wcscmp(argv[1], L"--join") == 0) {
		int r = JoinLink(argv[2]);
		if (r != 2) return r;
		g_direct = TRUE;   // start the game as a shortcut with game arguments would, with none
		args = L"";
	}
	else if (argc >= 3 && wcscmp(argv[1], L"--render") == 0) { renderDir = argv[2]; if (argc >= 4) renderScale = _wtoi(argv[3]); }
	else if (args && args[0]) g_direct = TRUE;

	wchar_t testOff[4];
	if (!renderDir && !g_direct && !GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", testOff, 4)) {
		// one launcher at a time: bring the open one forward. Not in tests (scripts/test-launcher.py): a launcher
		// the player has open would swallow the test's and be brought to the front.
		HWND other = FindWindowW(CLASS_NAME, NULL);
		if (other) { if (IsIconic(other)) ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); return 0; }
	}

	g_dpi = SkinDpiAware();
	if (renderDir) g_dpi = 96 * (renderScale >= 50 && renderScale <= 400 ? renderScale : 100) / 100;

	g_autoCheck = GetPrivateProfileIntW(L"Launcher", L"CheckUpdates", 1, g_ini) != 0;
	g_closeOnPlay = GetPrivateProfileIntW(L"Launcher", L"CloseOnPlay", 0, g_ini) != 0;
	wchar_t maint[MAX_PATH];
	g_canMaint = PathPrintf(maint, MAX_PATH, L"%s" MAINT_EXE, g_dir) && GetFileAttributesW(maint) != INVALID_FILE_ATTRIBUTES;

	WNDCLASSEXW wc = { sizeof wc };
	wc.style = CS_DROPSHADOW;
	wc.lpfnWndProc = Proc;
	wc.hInstance = inst;
	wc.lpszClassName = CLASS_NAME;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));   // the Battlelab icon (build-launcher.ps1 embeds it)
	wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
	RegisterClassExW(&wc);

	g_wnd = CreateWindowExW(0, CLASS_NAME, TITLE, WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
		0, 0, S(WIN_W), S(WIN_H), NULL, NULL, inst, NULL);
	if (!g_wnd) return 1;
	if (!renderDir) g_dpi = SkinWindowDpi(g_wnd, g_dpi);
	SkinCentre(g_wnd);
	SkinFonts(g_inst);

	// the buttons, in Tab order
	static const int ids[] = { ID_PLAY, ID_UPDATE, ID_SETTINGS, ID_A, ID_B, ID_KEYS, ID_MAPS, ID_MODES, ID_BACK, ID_AUTO, ID_CLOSEPLAY, ID_FOLDER, ID_REPAIR,
		ID_UNINSTALL, ID_KEXPORT, ID_KIMPORT, ID_KFOLDER, ID_MIMPORT, ID_MEXPORT, ID_MDELETE, ID_MFOLDER, ID_MFIRST, ID_DIMPORT, ID_DEXPORT, ID_DDELETE, ID_DFOLDER, ID_WIPE, ID_UNYES, ID_UNNO, ID_DISCORD, ID_WEB, ID_GIT, ID_EXIT, ID_MIN, ID_CLOSE };
	static const wchar_t* names[] = { TRN(L"PLAY"), TRN(L"CHECK FOR UPDATES"), TRN(L"SETTINGS"), TRN(L"OK"), TRN(L"CLOSE"), TRN(L"KEYS"), TRN(L"MAPS"), TRN(L"MODES"), TRN(L"BACK"),
		TRN(L"Check for updates when the launcher opens"), TRN(L"Close the launcher when the game starts"), TRN(L"OPEN FOLDER"), TRN(L"REPAIR"),
		TRN(L"UNINSTALL"), TRN(L"EXPORT"), TRN(L"IMPORT"), TRN(L"OPEN FOLDER"), TRN(L"IMPORT"), TRN(L"EXPORT"), TRN(L"DELETE"), TRN(L"OPEN FOLDER"), TRN(L"USE FIRST"), TRN(L"IMPORT"), TRN(L"EXPORT"), TRN(L"DELETE"), TRN(L"OPEN FOLDER"), TRN(L"Also delete my saved games, screenshots, settings and custom content"), TRN(L"UNINSTALL"), TRN(L"CANCEL"), L"DISCORD", TRN(L"WEBSITE"), L"GITHUB", TRN(L"EXIT"),
		TRN(L"Minimise"), TRN(L"Close") };
	for (int i = 0; i < (int)(sizeof ids / sizeof ids[0]); i++) {
		if (ids[i] == ID_MIMPORT)
			CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_TABSTOP | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
				0, 0, 10, 10, g_wnd, (HMENU)(INT_PTR)ID_ROWS, inst, NULL);
		CreateWindowExW(0, L"BUTTON", Tr(names[i]), WS_CHILD | BS_OWNERDRAW | (ids[i] == ID_MIN || ids[i] == ID_CLOSE ? 0 : WS_TABSTOP),
			0, 0, 10, 10, g_wnd, (HMENU)(INT_PTR)ids[i], inst, NULL);
	}
	CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_STATE, inst, NULL);
	CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_UPDCMD, inst, NULL);
	CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_NOTE, inst, NULL);
#ifdef YRQOL_TEST_KEY
	CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_DRAWN, inst, NULL);
#endif

	if (renderDir) { RenderAll(renderDir); DestroyWindow(g_wnd); return 0; }

	if (g_direct && !StartGame(args)) {
		SkinBox(NULL, Tr(L"Couldn't start Play.cmd in Battle Lab's Game folder."), L"Battle Lab", MB_ICONERROR);
		return 1;
	}
	Layout();
	SetTimer(g_wnd, TIMER_TICK, 200, NULL);
	SkinShowWhole(g_wnd, g_direct ? SW_SHOWNOACTIVATE : SW_SHOW);
	if (!g_direct) { SetFocus(Ctl(ID_PLAY)); if (g_autoCheck) StartCheck(TRUE); }

	MSG m;
	while (GetMessageW(&m, NULL, 0, 0) > 0) {
		if (!IsDialogMessageW(g_wnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
	}
	// a check or download still on its way must not post to a window that has gone. A download gets longer (a read
	// can wait up to 30 s for the server), since its file is removed only when it ends; the window is gone already.
	g_cancel = 1;
	BOOL downloading = g_upd == U_DOWNLOADING || g_upd == U_VERIFYING;
	for (int i = 0; i < (downloading ? 700 : 100) && g_netBusy; i++) Sleep(50);
	if (!g_netBusy) DiscardDownload();   // posted to the window, but it went before taking it
	if (g_proc) CloseHandle(g_proc);
	return 0;
}
