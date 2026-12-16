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
#include <windows.h>
#include <shellapi.h>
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
#include "safefile.h"   // shared with the setup: private temp folders, random names, SHA-256 of an open file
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

enum { ID_MIN = 100, ID_CLOSE, ID_PLAY = 110, ID_UPDATE, ID_SETTINGS, ID_WEB, ID_GIT, ID_EXIT, ID_DISCORD,
	ID_A = 120, ID_B, ID_BACK = 130, ID_AUTO, ID_CLOSEPLAY, ID_FOLDER, ID_REPAIR, ID_UNINSTALL,
	ID_WIPE = 140, ID_UNYES, ID_UNNO, ID_STATE = 150, ID_UPDCMD };   // ID_UPDCMD: test mode, the update command not run
enum { SC_HOME, SC_SETTINGS, SC_UNINSTALL };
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
static DWORD g_playStart;
static int g_hover;                     // id of the button under the mouse (0 = none)
static wchar_t g_note[200];             // a line in the status bar until g_noteUntil
static DWORD g_noteUntil;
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

static void Note(const wchar_t* text)
{
	wcsncpy_s(g_note, 200, text, _TRUNCATE);
	g_noteUntil = GetTickCount() + 8000;
	if (g_wnd) InvalidateRect(g_wnd, NULL, FALSE);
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

static const wchar_t* HintFor(int id)
{
	static wchar_t buf[120];
	switch (id) {
	case ID_PLAY: return Tr(L"Start Yuri's Revenge with Battle Lab.");
	case ID_UPDATE:
		if (!g_newer) return Tr(L"See if a newer Battle Lab is out.");
		TrF(buf, 120, L"Battle Lab %s is out. Click to update.", g_rel.tag);
		return buf;
	case ID_SETTINGS: return Tr(L"Launcher options, repair and uninstall.");
	case ID_WEB: return IsWindowEnabled(Ctl(id)) ? Tr(L"Open the Battle Lab website in your browser.") : Tr(L"The website isn't set up yet.");
	case ID_DISCORD: return IsWindowEnabled(Ctl(id)) ? Tr(L"Join the community Discord.") : Tr(L"The community Discord isn't set up yet.");
	case ID_GIT: return IsWindowEnabled(Ctl(id)) ? Tr(L"Open Battle Lab's source code and releases on GitHub.") : Tr(L"The GitHub page isn't set up yet.");
	case ID_EXIT: case ID_CLOSE: return Tr(L"Close the launcher.");
	case ID_REPAIR: return g_canMaint ? Tr(L"Put back missing or broken files.") : Tr(L"Only for a copy installed with Battle Lab Setup.");
	case ID_UNINSTALL: return g_canMaint ? Tr(L"Remove Battle Lab from this PC.") : Tr(L"Only for a copy installed with Battle Lab Setup.");
	case ID_FOLDER: return Tr(L"Open the Battle Lab folder in Explorer.");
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
			Txt(dc, g_fBody, C_TEXT, 0, g_hookFail ? HookFailText() : g_canMaint ? Tr(L"Yuri's Revenge closed before its window came up. Try again; if it keeps happening, use Settings, then Repair.")
				: Tr(L"Yuri's Revenge closed before its window came up. Try again."), x, y + S(42), w, 0, DT_WORDBREAK);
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
	} else {
		Txt(dc, g_fBig, C_GOLD, S(2), Tr(L"UNINSTALL BATTLE LAB?"), x, S(SCR_Y), w, S(44), DT_SINGLELINE | DT_VCENTER);
		Txt(dc, g_fBody, C_TEXT, 0, Tr(L"Battle Lab, its shortcuts and its entry in Windows Settings › Apps are removed. Your own Yuri's Revenge isn't touched."),
			x, S(140), w, 0, DT_WORDBREAK);
		Txt(dc, g_fSmall, C_MUTED, 0, Tr(L"Left unticked, your saved games, screenshots and settings stay in the folder in case you come back."), x, S(254), w, 0, DT_WORDBREAK);
	}

	SkinReadout(dc, Tr(L"INSTALLED"), GEN_VERSION, Tr(L"NEWEST"), g_upd == U_CHECKING ? Tr(L"CHECKING") : g_latest[0] ? g_latest : Tr(L"NOT CHECKED"));
	// status bar: what the button under the mouse does (as the game's own menus do), else a notice or the download
	const wchar_t* hint = g_hover ? HintFor(g_hover) : NULL;
	BOOL note = !hint && g_note[0];
	wchar_t dl[120] = L"";
	LONGLONG sd = g_dlDone, st = g_dlTotal;   // the download thread writes these: read each once
	if (g_upd == U_DOWNLOADING && st > 0)
		TrF(dl, 120, L"Downloading Battle Lab %s: %d%% of %d MB", g_rel.tag, (int)(sd * 100 / st), (int)((st + 524288) / 1048576));
	else if (g_upd == U_DOWNLOADING) TrF(dl, 120, L"Downloading Battle Lab %s", g_rel.tag);
	SkinStatus(dc, hint ? hint : note ? g_note : dl[0] ? dl : Tr(L"Ready."), note);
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

// Shows, places, names and enables every button for the state we are in.
static void Layout(void)
{
	BOOL updating = g_upd == U_DOWNLOADING || g_upd == U_VERIFYING;
	BOOL busy = updating || g_play == PL_STARTING || g_play == PL_RUNNING;
	BOOL home = g_screen == SC_HOME, set = g_screen == SC_SETTINGS, un = g_screen == SC_UNINSTALL;
	HWND focus = GetFocus();
	wchar_t t[80];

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
	if (home && g_play == PL_FAILED) { a = Tr(L"OK"); if (g_hookFail || g_plain) by = BODY_Y + 170; }   // the longer text needs room
	else if (home && g_play == PL_IDLE) {
		if (g_upd == U_CURRENT || g_upd == U_OFF) a = Tr(L"OK");
		else if (g_upd == U_AVAILABLE) { a = Tr(L"UPDATE NOW"); b = Tr(L"LATER"); by = BODY_Y + 222; }
		else if (g_upd == U_DOWNLOADING) { b = Tr(L"CANCEL"); by = BODY_Y + 114; }
		else if (g_upd == U_ERROR) { a = Tr(L"TRY AGAIN"); b = Tr(L"CLOSE"); by = BODY_Y + 112; }
	}
	if (a) SetText(ID_A, a);
	if (b) SetText(ID_B, b);
	Place(ID_A, SCR_X, by, 160, 44, a != NULL);
	Place(ID_B, a ? SCR_X + 170 : SCR_X, by, 160, 44, b != NULL);

	Place(ID_BACK, SCR_X + SCR_W - 130, SCR_Y, 130, 44, set);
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
		SetFocus(Ctl(un ? ID_UNNO : set ? ID_BACK : a ? ID_A : b ? ID_B : busy ? ID_EXIT : ID_PLAY));

	swprintf_s(t, 80, L"screen=%d upd=%d play=%d newer=%d err=%d ok=%d hook=%d plain=%d", g_screen, g_upd, g_play, g_newer, g_upd == U_ERROR ? g_err : 0, g_dlOk, g_hookFail, g_plain);
	SetWindowTextW(Ctl(ID_STATE), t);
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
	wchar_t comspec[MAX_PATH];   // Windows' own cmd.exe by its full path (not %ComSpec%, not a search from this folder)
	UINT sn = GetSystemDirectoryW(comspec, MAX_PATH - 10);
	if (!sn || sn >= MAX_PATH - 10) return FALSE;
	wcscat_s(comspec, MAX_PATH, L"\\cmd.exe");
	if (!PathPrintf(cmd, 4096, L"\"%ls\" /c \"\"%lsPlay.cmd\" %ls\"", comspec, g_game, args ? args : L"")) return FALSE;   // a command line too long to pass on
	if (g_proc) { CloseHandle(g_proc); g_proc = NULL; }
	// The game's display DLL shows its own (English) box when the hook DLLs don't load, unless it was started from
	// here: then the launcher says it, in the player's language (exit code 3, see the timer).
	SetEnvironmentVariableW(L"BATTLELAB_LAUNCHER", L"1");
	if (!Run(cmd, CREATE_NO_WINDOW, &g_proc)) return FALSE;
	g_hookFail = FALSE;
	g_plain = FALSE;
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
	else Note(Tr(L"That couldn't be started. Use Windows Settings › Apps instead."));
}

static void Maintenance(const wchar_t* args)
{
	wchar_t exe[MAX_PATH];
	if (GameRunningHere()) { Note(Tr(L"Yuri's Revenge is running. Close it first.")); return; }
	if (!PathPrintf(exe, MAX_PATH, L"%s" MAINT_EXE, g_dir)) { Note(Tr(L"That couldn't be started. Use Windows Settings › Apps instead.")); return; }
	HandOver(exe, args);
}

static void SaveSettings(void)
{
	WritePrivateProfileStringW(L"Launcher", L"CheckUpdates", g_autoCheck ? L"1" : L"0", g_ini);
	WritePrivateProfileStringW(L"Launcher", L"CloseOnPlay", g_closeOnPlay ? L"1" : L"0", g_ini);
}

static void OnCommand(int id)
{
	switch (id) {
	case ID_MIN: ShowWindow(g_wnd, SW_MINIMIZE); return;
	case ID_CLOSE: case ID_EXIT: SendMessageW(g_wnd, WM_CLOSE, 0, 0); return;
	case ID_PLAY:
		if (StartGame(L"")) Layout();
		else Note(Tr(L"Play.cmd is missing from Battle Lab's Game folder."));
		return;
	case ID_UPDATE:
		if (g_newer) { g_upd = U_AVAILABLE; g_screen = SC_HOME; Layout(); }
		else StartCheck(FALSE);
		return;
	case ID_SETTINGS: g_screen = g_screen == SC_HOME ? SC_SETTINGS : SC_HOME; Layout(); return;
	case ID_WEB: ShellExecuteW(g_wnd, L"open", GEN_WEBSITE_URL, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_GIT: ShellExecuteW(g_wnd, L"open", GEN_SOURCE_URL, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_DISCORD: ShellExecuteW(g_wnd, L"open", GEN_DISCORD_URL, NULL, NULL, SW_SHOWNORMAL); return;
	case ID_A:
		if (g_play == PL_FAILED) g_play = PL_IDLE;
		else if (g_upd == U_AVAILABLE) {
			// The setup updates the installed Battle Lab (the one in Windows' Apps list), so only that copy offers it.
			if (!g_canMaint && !g_test) Note(Tr(L"This copy wasn't installed with Battle Lab Setup. Get the new version from the GitHub page."));
			else StartDownload();
			return;
		}
		else if (g_upd == U_ERROR) { g_upd = U_IDLE; StartCheck(FALSE); return; }
		else g_upd = U_IDLE;
		Layout();
		return;
	case ID_B:
		if (g_upd == U_DOWNLOADING) { g_cancel = 1; return; }
		g_upd = U_IDLE;
		Layout();
		return;
	case ID_BACK: g_screen = SC_HOME; Layout(); return;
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
		else if (g_screen == SC_SETTINGS) OnCommand(ID_BACK);
		else if (g_play == PL_FAILED || g_upd == U_CURRENT || g_upd == U_AVAILABLE || g_upd == U_ERROR || g_upd == U_OFF) { g_play = g_play == PL_FAILED ? PL_IDLE : g_play; g_upd = U_IDLE; Layout(); }
		return;
	}
}

static void SetHover(int id)
{
	if (id == g_hover) return;
	int old = g_hover;
	g_hover = id;
	if (old) InvalidateRect(Ctl(old), NULL, FALSE);
	if (id) InvalidateRect(Ctl(id), NULL, FALSE);
	RECT bar = { 0, S(566), S(960), S(600) };
	InvalidateRect(g_wnd, &bar, FALSE);
}

static void TrackHover(void)
{
	POINT p;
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
	case WM_DRAWITEM: {
		DRAWITEMSTRUCT* d = (DRAWITEMSTRUCT*)lp;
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
	case WM_COMMAND:
		if (HIWORD(wp) == BN_CLICKED || LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) OnCommand(LOWORD(wp));
		return 0;
	case WM_TIMER:
		if (wp == TIMER_ANIM) {
			RECT bar = { S(SCR_X), S(BODY_Y + 40), S(SCR_X + SCR_W), S(BODY_Y + 70) };
			InvalidateRect(hwnd, &bar, FALSE);
			return 0;
		}
		if (g_hover) TrackHover();
		if (g_note[0] && (int)(GetTickCount() - g_noteUntil) > 0) { g_note[0] = 0; InvalidateRect(hwnd, NULL, FALSE); }
		if (g_play == PL_STARTING) {
			BOOL ended = WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0;
			if (GameWindowShown() || (!ended && GetTickCount() - g_playStart > 120000)) {
				g_plain = HookModuleLoaded(GameWindowShown() ? OurGameWindow() : NULL) == 0;
				if (g_closeOnPlay || g_direct) {
					if (g_plain) MessageBoxW(hwnd, PlainText(), L"Battle Lab", MB_ICONWARNING);
					DestroyWindow(hwnd);
					return 0;
				}
				g_play = PL_RUNNING;
				Layout();
				ShowWindow(hwnd, SW_MINIMIZE);
			} else if (ended) {
				DWORD code = 0;
				g_hookFail = GetExitCodeProcess(g_proc, &code) && code == 3;   // cmd passes on gamemd.exe's exit code
				if (g_direct) {
					if (g_hookFail) MessageBoxW(hwnd, HookFailText(), L"Battle Lab", MB_ICONERROR);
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
			if (GameRunningHere()) { g_upd = U_AVAILABLE; Note(Tr(L"Yuri's Revenge is running. Close it, then update.")); }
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
		DrawBtn(mem, wr, id, id == g_hover, FALSE, !IsWindowEnabled(c), FALSE, wr.top);
	}
}

static void RenderAll(const wchar_t* dir)
{
	static const struct { const wchar_t* name; int screen, upd, play; BOOL newer; int err; BOOL maint, hook, plain; } k[] = {
		{ L"home", SC_HOME, U_IDLE, PL_IDLE, FALSE, 0 }, { L"starting", SC_HOME, U_IDLE, PL_STARTING, FALSE, 0 },
		{ L"failed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0 }, { L"checking", SC_HOME, U_CHECKING, PL_IDLE, FALSE, 0 },
		{ L"current", SC_HOME, U_CURRENT, PL_IDLE, FALSE, 0 }, { L"off", SC_HOME, U_OFF, PL_IDLE, FALSE, 0 },
		{ L"available", SC_HOME, U_AVAILABLE, PL_IDLE, TRUE, 0 }, { L"downloading", SC_HOME, U_DOWNLOADING, PL_IDLE, TRUE, 0 },
		{ L"verifying", SC_HOME, U_VERIFYING, PL_IDLE, TRUE, 0 }, { L"error", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_CONNECT },
		{ L"home-newer", SC_HOME, U_IDLE, PL_IDLE, TRUE, 0 }, { L"settings", SC_SETTINGS, U_IDLE, PL_IDLE, FALSE, 0 },
		{ L"uninstall", SC_UNINSTALL, U_IDLE, PL_IDLE, FALSE, 0 }, { L"refused", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_SIG },
		{ L"running", SC_HOME, U_IDLE, PL_RUNNING, FALSE, 0 }, { L"failed-installed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE },
		{ L"settings-installed", SC_SETTINGS, U_IDLE, PL_IDLE, FALSE, 0, TRUE }, { L"error-limit", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_LIMIT },
		{ L"error-none", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_NONE }, { L"error-bad", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_BAD },
		{ L"error-hash", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_HASH }, { L"error-disk", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_DISK },
		{ L"error-run", SC_HOME, U_ERROR, PL_IDLE, FALSE, R_RUN }, { L"failed-hooks", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, FALSE, TRUE },
		{ L"failed-hooks-installed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, TRUE },
		{ L"plain", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, FALSE, FALSE, TRUE }, { L"plain-installed", SC_HOME, U_IDLE, PL_FAILED, FALSE, 0, TRUE, FALSE, TRUE },
	};
	wcscpy_s(g_rel.tag, 32, L"9.9.9");
	wcscpy_s(g_rel.notes, 1500, L"• First sample line of release notes.\n• Second sample line, long enough to show how a line wraps inside the notes box of the launcher.\n• Third.");
	g_rel.size = 28619021;
	SkinLintStart(dir);
	for (int i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
		wchar_t path[MAX_PATH];
		g_screen = k[i].screen; g_upd = k[i].upd; g_play = k[i].play; g_newer = k[i].newer; g_err = k[i].err;
		g_canMaint = k[i].maint;
		g_hookFail = k[i].hook;
		g_plain = k[i].plain;
		g_errDownload = g_err >= R_HASH;
		g_dlDone = 13000000; g_dlTotal = 28619021;
		wcscpy_s(g_latest, 32, k[i].newer ? L"9.9.9" : k[i].upd == U_CURRENT ? GEN_VERSION : L"");
		g_hover = i == 0 ? ID_PLAY : 0;
		g_wipe = FALSE;
		Layout();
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

// 0 = done (the game was open: brought forward), 1 = refused, 2 = start the game.
static int JoinLink(const wchar_t* link)
{
	char canon[16];
	if (!ParseJoinLink(link, canon)) {
		MessageBoxW(NULL, Tr(L"This Join link doesn't hold a Room Code. Ask the host for their code and use Join with Room Code "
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
		MessageBoxW(NULL, Tr(L"Battle Lab couldn't pass the Room Code to the game (its folder can't be written to). Use Join with "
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
		MessageBoxW(NULL, Tr(L"Battle Lab's folder has a path too long for Windows. Move the Battle Lab folder somewhere with a shorter path "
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
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-join") == 0) return SelfTestJoin(argv[2], argv[3]);
	if (argc >= 4 && wcscmp(argv[1], L"--selftest-lang") == 0) return SelfTestLang(argv[2], argv[3]);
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
	static const int ids[] = { ID_PLAY, ID_UPDATE, ID_SETTINGS, ID_A, ID_B, ID_BACK, ID_AUTO, ID_CLOSEPLAY, ID_FOLDER, ID_REPAIR,
		ID_UNINSTALL, ID_WIPE, ID_UNYES, ID_UNNO, ID_DISCORD, ID_WEB, ID_GIT, ID_EXIT, ID_MIN, ID_CLOSE };
	static const wchar_t* names[] = { TRN(L"PLAY"), TRN(L"CHECK FOR UPDATES"), TRN(L"SETTINGS"), TRN(L"OK"), TRN(L"CLOSE"), TRN(L"BACK"),
		TRN(L"Check for updates when the launcher opens"), TRN(L"Close the launcher when the game starts"), TRN(L"OPEN FOLDER"), TRN(L"REPAIR"),
		TRN(L"UNINSTALL"), TRN(L"Also delete my saved games, screenshots and settings"), TRN(L"UNINSTALL"), TRN(L"CANCEL"), L"DISCORD", TRN(L"WEBSITE"), L"GITHUB", TRN(L"EXIT"),
		TRN(L"Minimise"), TRN(L"Close") };
	for (int i = 0; i < (int)(sizeof ids / sizeof ids[0]); i++)
		CreateWindowExW(0, L"BUTTON", Tr(names[i]), WS_CHILD | BS_OWNERDRAW | (ids[i] == ID_MIN || ids[i] == ID_CLOSE ? 0 : WS_TABSTOP),
			0, 0, 10, 10, g_wnd, (HMENU)(INT_PTR)ids[i], inst, NULL);
	CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_STATE, inst, NULL);
	CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_UPDCMD, inst, NULL);

	if (renderDir) { RenderAll(renderDir); DestroyWindow(g_wnd); return 0; }

	if (g_direct && !StartGame(args)) {
		MessageBoxW(NULL, Tr(L"Couldn't start Play.cmd in Battle Lab's Game folder."), L"Battle Lab", MB_ICONERROR);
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
