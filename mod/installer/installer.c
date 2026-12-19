// Battle Lab installer ("Battle Lab Setup.exe").
//
// One file for players: this program with a zip appended (scripts/package-release.ps1). It holds only Battle Lab's
// own files plus a private Python (scripts run the install step): never any game file. The player needs Yuri's
// Revenge installed (Steam, EA app / Origin, CD); the installer finds it, or asks for its folder, and makes a new
// "Battle Lab" folder with a copy of the game plus the mod, so the player's own game stays as it was.
//
// Pages: Welcome, Your game, Battle Lab folder, Controls (Classic / Hybrid / Modern), Shortcuts, Installing,
// Done ("Installation complete. See you on the battlefield, commander."). The install step itself is
// scripts/install_apply.py; its "STEP / PROGRESS / WARN / ERROR / DONE" lines drive the progress page.
//
// Repair and uninstall, the way Windows installers usually do it: a finished install
// registers Battle Lab in Settings > Apps (per user: HKCU ...\Uninstall\BattleLab, no admin needed) and keeps a copy
// of this setup in the Battle Lab folder ("Repair or Uninstall.exe"). Run again (from Settings > Apps, that copy or a
// newer setup), it opens on a maintenance page: Repair / update (the missing or changed files come back, the
// player's settings, saves and friends stay) or Uninstall (shortcuts, the Apps entry and the folder go; saved games
// and settings stay unless the player ticks the box, which also deletes the online identity in
// %LOCALAPPDATA%\BattleLab). A copy run from inside the Battle Lab folder first moves itself to %TEMP% (an exe can't
// delete itself) and deletes that temp copy when it closes.
//
// Built by scripts/build-installer.ps1. Test switch: --payload-dir DIR uses an unpacked payload folder instead of
// the appended zip. --uninstall / --maintenance open the maintenance page (Uninstall / Repair picked).
// From the launcher's Settings page and its updater (it has asked the player already): --maintenance --now repairs
// at once, --uninstall --now [--wipe] removes at once, --update is a newer setup's repair worded as an update;
// --wait-pid N waits for the launcher to close first.
//
// Language: Windows' own until the game's folder is picked, then the game's (a repair, update or uninstall: the installed
// game's). Every text the player sees goes through Tr / TrF (../launcher/lang.h, mod/lang/launcher).
//
// Its own file: first thing, before it waits for the launcher, the setup opens its
// own exe with writers and renames locked out (no FILE_SHARE_WRITE / FILE_SHARE_DELETE), hashes it through that
// handle and keeps the handle to the end; the packed files are unpacked from that handle (never re-read by path) into
// a folder made new with a random name that only this Windows user can open. --sha256 HEX (the launcher's update,
// the maintenance copy below) is the checksum the starter verified: a file that doesn't match stops Setup before
// anything is unpacked. Started by hand (no --sha256) it locks and unpacks the same way, with nothing to compare to.
//
// What's in this file, in order (each part starts with a "// ------ name" line):
//   payload                 the zip appended to this exe: a small inflate and unzip, unpacked into a private folder
//   Settings > Apps entry   registry entries (the Apps entry, the battlelab:// link) and file helpers
//   uninstall               removing Battle Lab's files, shortcuts and Wine menu entries (settings kept on request)
//   Windows Firewall        the rule that lets friends reach the game (one admin confirmation)
//   the install step        running install_apply.py (the Python step) and reading its result
//   finding the game        the search for the Steam game (Steam libraries, also under Wine), folder picker, shortcuts
//   pages                   the setup's pages and controls; starting the install, the uninstall or a repair
//   the launcher's look     drawing with the launcher's skin (skin.h)
//   window                  the window procedure (Proc) and wWinMain: arguments and start-up
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <netfw.h>
#include <stdio.h>
#include <wchar.h>
#include "../launcher/skin.h"   // the launcher's look: this setup is the launcher before Battle Lab is installed
#include "../launcher/safefile.h"   // private temp folders, random names, SHA-256 of an open file (shared with the launcher)

#ifndef YRQOL_VERSION
#define YRQOL_VERSION "0.0"
#endif
#define WIDEN2(x) L##x
#define WIDEN(x) WIDEN2(x)
#define TITLE Tr(L"Battle Lab: Yuri's Revenge Setup")

enum { P_WELCOME, P_GAME, P_DEST, P_CONTROLS, P_SHORTCUTS, P_INSTALL, P_DONE, P_MAINT, P_COUNT };
enum { M_INSTALL, M_REPAIR, M_UNINSTALL };
enum {
	ID_BACK = 100, ID_NEXT, ID_CANCEL, ID_HEAD, ID_TEXT, ID_GAMEPATH, ID_GAMEBROWSE, ID_GAMESTATUS, ID_DESTPATH,
	ID_DESTBROWSE, ID_DESTNOTE, ID_CLASSIC, ID_BOTH, ID_MODERN, ID_CLASSICT, ID_BOTHT, ID_MODERNT, ID_DESKTOP, ID_STARTMENU,
	ID_PROGRESS, ID_STEP, ID_PLAYNOW, ID_REPAIR, ID_REPAIRT, ID_UNINSTALL, ID_UNINSTALLT, ID_WIPE,
	ID_WEB, ID_GIT, ID_MIN, ID_XCLOSE, ID_DISCORD, ID_FWNOTE,  // the window's own: website, GitHub, minimise, close, Discord; the firewall's result (last page)
	ID_DESTDRIVES,  // the folder page: free space on each drive
	ID_DESTHINT,    // the folder page: Browse makes a folder of its own inside the one picked
	ID_GAMECLEAN    // the game page: use the clean game Setup also found (the one picked looks like another mod's)
};
#define REG_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\BattleLab"
#define MAINT_EXE L"Repair or Uninstall.exe"
// The Battle Lab folder's layout: the game copy and everything next to gamemd.exe are in
// this subfolder; the top holds Battle Lab.exe, MAINT_EXE, the launcher's settings, Licenses and Game
// (install_apply.py GAME_DIR, launcher.c GAME_DIR). An earlier Battle Lab had it all at the top; install_apply.py moves
// that into Game on its next repair, so every check here looks in both places.
#define GAME_DIR L"Game"
#define PRESETS_DIR L"Keyboard Presets"   // key presets (install_apply.py PRESETS_DIR)
// battlelab://join/<Room Code>: Rally Point's Join buttons open it through
// join.battlelab.games. Per user, like the Apps entry; uninstall removes it.
#define LINK_KEY L"Software\\Classes\\battlelab"
// Folders in %TEMP% a setup is started from (each + 16 random hex digits): the launcher's download, the maintenance copy
#define UPDATE_DIR L"BattleLab-Update-"
#define MAINT_DIR L"BattleLabMaintenance-"
// The longest install folder setup takes: the game's deepest file sits about 70 characters below it, and Windows
// stops at 260.
#define DEST_MAX 180
#define DEST_TOO_LONG Tr(L"That folder's path is too long for Windows (over 180 characters). Pick a folder with a shorter path.")
#define WM_APP_LINE (WM_APP + 1)
#define WM_APP_EXIT (WM_APP + 2)
#define WM_APP_NOW (WM_APP + 3)
#define WM_APP_REGISTER (WM_APP + 4)
#define WM_APP_ASK (WM_APP + 5)
#define TIMER_VALIDATE 1
#define TIMER_SKIN 2

static HWND g_wnd;
static int g_page;
static wchar_t g_payload[MAX_PATH];   // unpacked payload folder
static wchar_t g_tempDir[MAX_PATH];   // ours to delete at the end ("" = a --payload-dir was given)
static BOOL g_gameOk;
static wchar_t g_gameNotes[1200];      // the game page's warnings on a usable folder (install_apply.py game_notes), translated
static BOOL g_gameModded;              // ... and it looks like another mod's (its archives, its INIs, sizes not the stock game's)
static wchar_t g_gameClean[MAX_PATH];  // a clean Yuri's Revenge Setup also found ("" = none): offered on the game page
static BOOL g_notFound;                // the search found no Yuri's Revenge: the game page shows how to find it
static BOOL g_gameThere;               // ... but the picked folder has gamemd.exe: the right folder, whatever is wrong with it
static BOOL g_noDetect;                // --no-detect: skip the search (to see the not-found page)
static BOOL g_installing, g_installed;
// The firewall step: while it only waits for Windows' prompt the window can be closed (ASK_SHOWN -> ASK_CLOSED), but not
// once the player said Yes and the rules are being changed (ASK_SHOWN -> ASK_WORKING). Whoever swaps it first wins.
enum { ASK_NONE, ASK_SHOWN, ASK_WORKING, ASK_CLOSED };
static volatile LONG g_ask;
enum { FWR_NONE, FWR_OK, FWR_NO };      // what the last page says about the firewall: nothing, it's as it should be, it isn't
static volatile LONG g_fwResult;
static wchar_t g_error[600];
static wchar_t g_warn[1000];   // the install step's WARN lines, translated, one per line: listed on the Done page
static int g_mode;                     // M_INSTALL / M_REPAIR / M_UNINSTALL
static wchar_t g_inst[MAX_PATH];       // the registered Battle Lab folder ("" = none)
static wchar_t g_instGame[MAX_PATH];   // and the game folder it was copied from
static BOOL g_fromCopy;                // this update runs from the Game copy (the original game folder is gone)
static wchar_t g_selfDelete[MAX_PATH]; // this exe, when it is our own temp copy (deleted at the end)
static BOOL g_keptFiles;               // uninstall kept saves / settings in the folder
static BOOL g_keptSaves;               // ... and among them saved games or screenshots, not only the two settings files
static BOOL g_keptPresets;             // ... and among them key presets (a Keyboard Presets folder with files in it)
// From the launcher (mod/launcher/launcher.c), which has already asked the player:
static BOOL g_now;                     // --now: skip the maintenance page (repair, or with --uninstall the removal)
static BOOL g_update;                  // --update: a repair with a newer setup, worded as an update (implies --now)
static BOOL g_wipeArg;                 // --wipe: with --uninstall --now, "Also delete my saved games..." ticked
static DWORD g_waitPid;                // --wait-pid N: the launcher's process; wait for it to end (it locks Battle Lab.exe)
static wchar_t g_dirArg[MAX_PATH];     // --dir DIR: the folder of the launcher that started us ("" = not said: Settings > Apps, an older launcher)
static HANDLE g_self = INVALID_HANDLE_VALUE;   // this exe, open to the end with writers and renames locked out
static BYTE g_selfHash[32];            // its SHA-256, read through g_self

static HWND Ctl(int id) { return GetDlgItem(g_wnd, id); }

// ---------------------------------------------------------------- payload
// The exe ends with: zip bytes, then "BLPAYLD1" and the zip's size (8 bytes, little-endian).
// The zip is unpacked here, with no outside program (Windows' tar.exe is missing
// before Windows 10 1803 and under Wine, and a missing tool looked like a damaged download). Stored and deflated
// entries, sizes from the central directory, every file's CRC-32 checked.
static void DeleteTree(const wchar_t* dir);

typedef struct {
	const unsigned char* in;
	size_t inLen, inPos;
	unsigned bitBuf;
	int bitCnt;
	unsigned char* out;
	size_t outLen, outPos;
	int err;
} inf_t;
typedef struct { short count[16], symbol[288]; } huff_t;

static int Bits(inf_t* s, int need)
{
	unsigned v = s->bitBuf;
	while (s->bitCnt < need) {
		if (s->inPos >= s->inLen) { s->err = 1; return 0; }
		v |= (unsigned)s->in[s->inPos++] << s->bitCnt;
		s->bitCnt += 8;
	}
	s->bitBuf = v >> need;
	s->bitCnt -= need;
	return (int)(v & ((1u << need) - 1));
}

static int Decode(inf_t* s, const huff_t* h)
{
	int code = 0, first = 0, index = 0;
	for (int len = 1; len <= 15; len++) {
		code |= Bits(s, 1);
		if (s->err) return -1;
		int count = h->count[len];
		if (code - count < first) return h->symbol[index + (code - first)];
		index += count;
		first += count;
		first <<= 1;
		code <<= 1;
	}
	return -1;
}

// Canonical Huffman table from code lengths. 0 = complete, > 0 = incomplete, < 0 = over-subscribed.
static int Construct(huff_t* h, const short* length, int n)
{
	short offs[16];
	int left = 1;
	for (int len = 0; len <= 15; len++) h->count[len] = 0;
	for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
	if (h->count[0] == n) return 0;
	for (int len = 1; len <= 15; len++) {
		left <<= 1;
		left -= h->count[len];
		if (left < 0) return left;
	}
	offs[1] = 0;
	for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
	for (int sym = 0; sym < n; sym++)
		if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
	return left;
}

static BOOL Codes(inf_t* s, const huff_t* lencode, const huff_t* distcode)
{
	static const short lens[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const short lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const short dists[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const short dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	for (;;) {
		int sym = Decode(s, lencode);
		if (sym < 0) return FALSE;
		if (sym < 256) {
			if (s->outPos >= s->outLen) return FALSE;
			s->out[s->outPos++] = (unsigned char)sym;
		}
		else if (sym == 256) return TRUE;
		else {
			sym -= 257;
			if (sym >= 29) return FALSE;
			size_t len = (size_t)lens[sym] + Bits(s, lext[sym]);
			sym = Decode(s, distcode);
			if (sym < 0 || sym >= 30) return FALSE;
			size_t dist = (size_t)dists[sym] + Bits(s, dext[sym]);
			if (s->err || dist > s->outPos || len > s->outLen - s->outPos) return FALSE;
			while (len--) { s->out[s->outPos] = s->out[s->outPos - dist]; s->outPos++; }
		}
	}
}

// Raw deflate: exactly outLen bytes must come out.
static BOOL Inflate(const unsigned char* in, size_t inLen, unsigned char* out, size_t outLen)
{
	static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	inf_t s = { in, inLen, 0, 0, 0, out, outLen, 0, 0 };
	huff_t lencode, distcode;
	short lengths[320];
	int last;
	do {
		last = Bits(&s, 1);
		int type = Bits(&s, 2);
		if (s.err) return FALSE;
		if (type == 0) {
			s.bitBuf = 0;
			s.bitCnt = 0;
			if (s.inLen - s.inPos < 4) return FALSE;
			unsigned len = s.in[s.inPos] | (s.in[s.inPos + 1] << 8), nlen = s.in[s.inPos + 2] | (s.in[s.inPos + 3] << 8);
			s.inPos += 4;
			if (len != (~nlen & 0xFFFF) || len > s.inLen - s.inPos || len > s.outLen - s.outPos) return FALSE;
			memcpy(s.out + s.outPos, s.in + s.inPos, len);
			s.inPos += len;
			s.outPos += len;
		}
		else if (type == 1) {
			int i = 0;
			for (; i < 144; i++) lengths[i] = 8;
			for (; i < 256; i++) lengths[i] = 9;
			for (; i < 280; i++) lengths[i] = 7;
			for (; i < 288; i++) lengths[i] = 8;
			Construct(&lencode, lengths, 288);
			for (i = 0; i < 30; i++) lengths[i] = 5;
			Construct(&distcode, lengths, 30);
			if (!Codes(&s, &lencode, &distcode)) return FALSE;
		}
		else if (type == 2) {
			int nlen = Bits(&s, 5) + 257, ndist = Bits(&s, 5) + 1, ncode = Bits(&s, 4) + 4, index = 0;
			if (s.err || nlen > 286 || ndist > 30) return FALSE;
			for (; index < ncode; index++) lengths[order[index]] = (short)Bits(&s, 3);
			for (; index < 19; index++) lengths[order[index]] = 0;
			if (s.err || Construct(&lencode, lengths, 19) != 0) return FALSE;
			index = 0;
			while (index < nlen + ndist) {
				int sym = Decode(&s, &lencode);
				if (sym < 0) return FALSE;
				if (sym < 16) lengths[index++] = (short)sym;
				else {
					short len = 0;
					int rep;
					if (sym == 16) {
						if (index == 0) return FALSE;
						len = lengths[index - 1];
						rep = 3 + Bits(&s, 2);
					}
					else if (sym == 17) rep = 3 + Bits(&s, 3);
					else rep = 11 + Bits(&s, 7);
					if (s.err || index + rep > nlen + ndist) return FALSE;
					while (rep--) lengths[index++] = len;
				}
			}
			if (lengths[256] == 0) return FALSE;
			int e = Construct(&lencode, lengths, nlen);
			if (e < 0 || (e > 0 && nlen - lencode.count[0] != 1)) return FALSE;
			e = Construct(&distcode, lengths + nlen, ndist);
			if (e < 0 || (e > 0 && ndist - distcode.count[0] != 1)) return FALSE;
			if (!Codes(&s, &lencode, &distcode)) return FALSE;
		}
		else return FALSE;
	} while (!last);
	return s.outPos == s.outLen;
}

static unsigned Crc32(const unsigned char* p, size_t n)
{
	static unsigned table[256];
	if (!table[1])
		for (unsigned i = 0; i < 256; i++) {
			unsigned c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	unsigned c = 0xFFFFFFFFu;
	while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
	return ~c;
}

static unsigned Le16(const unsigned char* p) { return p[0] | (p[1] << 8); }
static unsigned Le32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

// Unpacks every entry of the zip under dir (which exists).
static BOOL UnzipTo(const unsigned char* zip, size_t size, const wchar_t* dir)
{
	if (size < 22) return FALSE;
	size_t eocd = size - 22, stop = size > 22 + 65535 ? size - 22 - 65535 : 0;
	while (Le32(zip + eocd) != 0x06054B50) { if (eocd == stop) return FALSE; eocd--; }
	unsigned entries = Le16(zip + eocd + 10), cdSize = Le32(zip + eocd + 12), cd = Le32(zip + eocd + 16);
	if (entries == 0xFFFF || cd == 0xFFFFFFFFu || cd > size || cdSize > size - cd) return FALSE;   // no zip64
	const unsigned char* p = zip + cd;
	const unsigned char* end = p + cdSize;
	for (unsigned i = 0; i < entries; i++) {
		if (end - p < 46 || Le32(p) != 0x02014B50) return FALSE;
		unsigned method = Le16(p + 10), crc = Le32(p + 16), csize = Le32(p + 20), usize = Le32(p + 24);
		unsigned nameLen = Le16(p + 28), extraLen = Le16(p + 30), commentLen = Le16(p + 32), local = Le32(p + 42);
		if ((size_t)(end - p) < 46 + (size_t)nameLen + extraLen + commentLen || nameLen == 0 || nameLen > 400) return FALSE;
		char name[404];
		memcpy(name, p + 46, nameLen);
		name[nameLen] = 0;
		p += 46 + nameLen + extraLen + commentLen;
		// Only plain relative names: nothing that could land outside dir.
		if (name[0] == '/' || name[0] == '\\' || strchr(name, ':') || strstr(name, "..")) return FALSE;
		wchar_t wname[404], path[MAX_PATH + 404];
		if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 404)) return FALSE;
		swprintf_s(path, MAX_PATH + 404, L"%s\\%s", dir, wname);
		if (wcslen(path) >= MAX_PATH - 1) return FALSE;
		size_t base = wcslen(dir) + 1;
		for (wchar_t* c = path + base; *c; c++) {
			if (*c != L'/' && *c != L'\\') continue;
			*c = 0;
			CreateDirectoryW(path, NULL);   // each folder on the way (there already: fine)
			*c = L'\\';
		}
		if (name[nameLen - 1] == '/') continue;   // a folder entry
		if (local > size || size - local < 30 || Le32(zip + local) != 0x04034B50) return FALSE;
		size_t data = (size_t)local + 30 + Le16(zip + local + 26) + Le16(zip + local + 28);
		if (data > size || csize > size - data) return FALSE;
		const unsigned char* bytes = zip + data;
		unsigned char* plain = NULL;
		if (method == 8) {
			plain = (unsigned char*)malloc(usize ? usize : 1);
			if (!plain || !Inflate(bytes, csize, plain, usize)) { free(plain); return FALSE; }
			bytes = plain;
		}
		else if (method != 0 || csize != usize) return FALSE;
		BOOL ok = Crc32(bytes, usize) == crc;
		if (ok) {
			HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
			DWORD w = 0;
			ok = f != INVALID_HANDLE_VALUE && WriteFile(f, bytes, usize, &w, NULL) && w == usize;
			if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
		}
		free(plain);
		if (!ok) return FALSE;
	}
	return TRUE;
}

// The unpack folder's name: BattleLabSetup-<16 random hex digits>. Tests can name it (YRQOL_TEST_UNPACK_NAME: letters,
// digits, - and _ only) to put a folder of that name there first; it is still made new, so that only stops Setup.
static BOOL UnpackName(wchar_t* out, int size)
{
	wchar_t t[48], rnd[17];
	DWORD n = GetEnvironmentVariableW(L"YRQOL_TEST_UNPACK_NAME", t, 48);
	BOOL plain = n > 0 && n < 48;
	for (DWORD i = 0; plain && i < n; i++) plain = (t[i] < 128 && iswalnum(t[i])) || t[i] == L'-' || t[i] == L'_';
	if (plain) { wcscpy_s(out, size, t); return TRUE; }
	if (!RandomHex16(rnd)) return FALSE;
	swprintf_s(out, size, L"BattleLabSetup-%s", rnd);
	return TRUE;
}

// The zip at the end of this exe, read through g_self (the handle that was locked and hashed at the start, never the
// path again), unpacked into a new private folder in %TEMP%.
enum { UNPACK_OK, UNPACK_DAMAGED, UNPACK_FOLDER };
static int UnpackPayload(void)
{
	if (g_self == INVALID_HANDLE_VALUE) return UNPACK_DAMAGED;
	LARGE_INTEGER size;
	if (!GetFileSizeEx(g_self, &size)) return UNPACK_DAMAGED;
	HANDLE map = size.QuadPart > 16 && size.QuadPart < 0x60000000 ? CreateFileMappingW(g_self, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
	const unsigned char* all = map ? (const unsigned char*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : NULL;
	int result = UNPACK_DAMAGED;
	if (all) {
		const unsigned char* tail = all + size.QuadPart - 16;
		unsigned long long zipSize = 0;
		memcpy(&zipSize, tail + 8, 8);
		if (memcmp(tail, "BLPAYLD1", 8) == 0 && zipSize != 0 && zipSize <= (unsigned long long)size.QuadPart - 16) {
			wchar_t tmp[MAX_PATH], name[64];
			DWORD tn = GetTempPathW(MAX_PATH, tmp);
			result = UNPACK_FOLDER;
			if (tn && tn < MAX_PATH - 80 && UnpackName(name, 64)) {
				swprintf_s(g_tempDir, MAX_PATH, L"%s%s", tmp, name);
				// made new, or not at all: a folder that is already there (put there beforehand) is never used or deleted
				if (!MakePrivateDir(g_tempDir)) g_tempDir[0] = 0;
				else {
					swprintf_s(g_payload, MAX_PATH, L"%s\\payload", g_tempDir);
					BOOL ok = UnzipTo(tail - zipSize, (size_t)zipSize, g_tempDir) && GetFileAttributesW(g_payload) != INVALID_FILE_ATTRIBUTES;
					if (!ok) { DeleteTree(g_tempDir); g_tempDir[0] = 0; }   // nothing left behind
					result = ok ? UNPACK_OK : UNPACK_DAMAGED;
				}
			}
		}
		UnmapViewOfFile(all);
	}
	if (map) CloseHandle(map);
	return result;
}

// This exe, read through g_self (the bytes that were hashed), written to dest (CREATE_NEW or CREATE_ALWAYS).
static BOOL CopySelf(const wchar_t* dest, DWORD disposition)
{
	static BYTE buf[65536];
	if (g_self == INVALID_HANDLE_VALUE) return FALSE;
	HANDLE out = CreateFileW(dest, GENERIC_WRITE, 0, NULL, disposition, FILE_ATTRIBUTE_NORMAL, NULL);
	if (out == INVALID_HANDLE_VALUE) return FALSE;
	BOOL ok = SetFilePointer(g_self, 0, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER;
	while (ok) {
		DWORD n = 0, w = 0;
		if (!ReadFile(g_self, buf, sizeof buf, &n, NULL)) { ok = FALSE; break; }
		if (!n) break;
		ok = WriteFile(out, buf, n, &w, NULL) && w == n;
	}
	CloseHandle(out);
	if (!ok) DeleteFileW(dest);   // never half an exe
	return ok;
}

// The folder of path, in dir, when it is one of ours in %TEMP% (UPDATE_DIR / MAINT_DIR + 16 hex digits, right in the
// temp folder): only such a folder is removed with the temp copy at the end.
static BOOL OurTempFolder(const wchar_t* path, wchar_t* dir)
{
	wchar_t tmp[MAX_PATH], longTmp[MAX_PATH], longDir[MAX_PATH];
	if (!PathCopy(dir, MAX_PATH, path)) return FALSE;
	wchar_t* slash = wcsrchr(dir, L'\\');
	if (!slash) return FALSE;
	*slash = 0;
	const wchar_t* name = wcsrchr(dir, L'\\');
	if (!name) return FALSE;
	name++;
	size_t pre = !_wcsnicmp(name, UPDATE_DIR, wcslen(UPDATE_DIR)) ? wcslen(UPDATE_DIR) : !_wcsnicmp(name, MAINT_DIR, wcslen(MAINT_DIR)) ? wcslen(MAINT_DIR) : 0;
	if (!pre || wcslen(name + pre) != 16 || wcsspn(name + pre, L"0123456789abcdef") != 16) return FALSE;
	DWORD tn = GetTempPathW(MAX_PATH, tmp), ln;
	if (!tn || tn >= MAX_PATH) return FALSE;
	// %TEMP% can be set as a short (8.3) path: compare the long forms
	if ((ln = GetLongPathNameW(tmp, longTmp, MAX_PATH)) && ln < MAX_PATH) wcscpy_s(tmp, MAX_PATH, longTmp);
	wcscpy_s(longDir, MAX_PATH, dir);
	if ((ln = GetLongPathNameW(dir, longTmp, MAX_PATH)) && ln < MAX_PATH) wcscpy_s(longDir, MAX_PATH, longTmp);
	size_t tl = wcslen(tmp);
	if (tl && tmp[tl - 1] == L'\\') tmp[--tl] = 0;
	const wchar_t* last = wcsrchr(longDir, L'\\');
	return last && (size_t)(last - longDir) == tl && !_wcsnicmp(longDir, tmp, tl);
}

// A stop with its reason: a message box for the player. Under the tests (YRQOL_TEST_OFFSCREEN, output redirected)
// the text goes to standard output instead, so nothing shows on screen.
static void Say(const wchar_t* text, UINT icon)
{
	wchar_t off[4];
	HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
	if (GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4) && out && out != INVALID_HANDLE_VALUE) {
		char u[2048];
		int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, u, sizeof u - 1, NULL, NULL);
		DWORD w;
		if (n > 0) { u[n - 1] = '\n'; WriteFile(out, u, (DWORD)n, &w, NULL); return; }
	}
	MessageBoxW(NULL, text, TITLE, icon);
}

static void DeleteTree(const wchar_t* dir)
{
	wchar_t from[MAX_PATH + 2] = { 0 };
	if (!dir[0] || !PathCopy(from, MAX_PATH, dir)) return;   // double-zero terminated
	SHFILEOPSTRUCTW op = { 0 };
	op.wFunc = FO_DELETE;
	op.pFrom = from;
	op.fFlags = FOF_NO_UI;
	SHFileOperationW(&op);
}

static BOOL IsDir(const wchar_t* p)
{
	DWORD a = GetFileAttributesW(p);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL FileThere(const wchar_t* dir, const wchar_t* name)
{
	wchar_t p[MAX_PATH];
	if (!PathPrintf(p, MAX_PATH, L"%s\\%s", dir, name)) return FALSE;
	return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

// ---------------------------------------------------------------- Settings > Apps entry
static void RegPut(HKEY k, const wchar_t* name, const wchar_t* value)
{
	RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)value, (DWORD)((wcslen(value) + 1) * sizeof(wchar_t)));
}

static void RegPutDword(HKEY k, const wchar_t* name, DWORD value)
{
	RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&value, sizeof value);
}

static unsigned long long FolderBytes(const wchar_t* dir)
{
	wchar_t pat[MAX_PATH];
	if (!dir[0] || !PathPrintf(pat, MAX_PATH, L"%s\\*", dir)) return 0;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return 0;
	unsigned long long total = 0;
	do {
		if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			wchar_t sub[MAX_PATH];
			if (PathPrintf(sub, MAX_PATH, L"%s\\%s", dir, fd.cFileName)) total += FolderBytes(sub);
		} else
			total += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	return total;
}

// battlelab:// opens the launcher with --join "<link>" (it checks the code and hands it to the game).
static void RegisterLink(const wchar_t* launcher)
{
	HKEY k;
	wchar_t cmd[MAX_PATH + 32];
	if (RegCreateKeyExW(HKEY_CURRENT_USER, LINK_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
	RegPut(k, NULL, L"URL:Battle Lab");
	RegPut(k, L"URL Protocol", L"");
	RegCloseKey(k);
	if (RegCreateKeyExW(HKEY_CURRENT_USER, LINK_KEY L"\\DefaultIcon", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
		swprintf_s(cmd, MAX_PATH + 32, L"\"%s\",0", launcher);
		RegPut(k, NULL, cmd);
		RegCloseKey(k);
	}
	if (RegCreateKeyExW(HKEY_CURRENT_USER, LINK_KEY L"\\shell\\open\\command", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
		swprintf_s(cmd, MAX_PATH + 32, L"\"%s\" --join \"%%1\"", launcher);
		RegPut(k, NULL, cmd);
		RegCloseKey(k);
	}
}

static void UnregisterInstall(void)
{
	RegDeleteKeyW(HKEY_CURRENT_USER, REG_KEY);
	RegDeleteTreeW(HKEY_CURRENT_USER, LINK_KEY);
}

// After an install or repair: the maintenance copy of this setup in the folder, and the Apps entry.
static void RegisterInstall(const wchar_t* dest, const wchar_t* game)
{
	wchar_t self[MAX_PATH], maint[MAX_PATH], cmd[MAX_PATH + 32], icon[MAX_PATH], date[16];
	SelfPath(self);
	// too long for the maintenance copy or the shortcut icon: no Apps entry rather than a stop half way
	if (!PathPrintf(maint, MAX_PATH, L"%s\\" MAINT_EXE, dest) || !PathPrintf(icon, MAX_PATH, L"%s\\Battle Lab.exe", dest)) return;
	// from the locked, hashed handle (the path is only the fall-back of a --payload-dir test run)
	if (_wcsicmp(self, maint) != 0 && !CopySelf(maint, CREATE_ALWAYS) && g_self == INVALID_HANDLE_VALUE && self[0]) CopyFileW(self, maint, FALSE);
	HKEY k;
	if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
	SYSTEMTIME st;
	GetLocalTime(&st);
	swprintf_s(date, 16, L"%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
	RegPut(k, L"DisplayName", Tr(L"Battle Lab: Yuri's Revenge"));
	RegPut(k, L"DisplayVersion", WIDEN(YRQOL_VERSION));
	RegPut(k, L"Publisher", L"Battle Lab");
	RegPut(k, L"DisplayIcon", icon);
	RegPut(k, L"InstallLocation", dest);
	RegPut(k, L"InstallDate", date);
	swprintf_s(cmd, MAX_PATH + 32, L"\"%s\" --uninstall", maint);
	RegPut(k, L"UninstallString", cmd);
	swprintf_s(cmd, MAX_PATH + 32, L"\"%s\" --maintenance", maint);
	RegPut(k, L"ModifyPath", cmd);
	RegPutDword(k, L"NoRepair", 1);   // Settings > Apps offers Modify, which opens our page (Repair is there)
	RegPutDword(k, L"EstimatedSize", (DWORD)(FolderBytes(dest) / 1024));
	RegPut(k, L"BattleLabGame", game);
	RegCloseKey(k);
	RegisterLink(icon);
}

static BOOL BattleLabFolder(const wchar_t* dir);

// The registered install's folder is still there: with the launcher, or without it (an antivirus took it, or it was
// deleted) while the folder still holds Battle Lab's own files, so Repair can put the launcher back and Uninstall can
// still remove the folder. Setup's own copy alone counts too: it is what an uninstall that couldn't finish leaves.
static BOOL InstallThere(const wchar_t* dir)
{
	return FileThere(dir, L"Battle Lab.exe") || FileThere(dir, MAINT_EXE) || BattleLabFolder(dir);
}

static BOOL TestMode(void);

// The registered install, if its folder is still there (InstallThere).
static BOOL ReadInstall(void)
{
	DWORD n = sizeof g_inst;
	g_inst[0] = g_instGame[0] = 0;
	wchar_t no[4];   // the offline checks see the first-install pages on a PC that has Battle Lab (scripts/test-launcher.py)
	if (TestMode() && GetEnvironmentVariableW(L"YRQOL_TEST_NOT_INSTALLED", no, 4)) return FALSE;
	if (RegGetValueW(HKEY_CURRENT_USER, REG_KEY, L"InstallLocation", RRF_RT_REG_SZ, NULL, g_inst, &n) != ERROR_SUCCESS) { g_inst[0] = 0; return FALSE; }
	n = sizeof g_instGame;
	if (RegGetValueW(HKEY_CURRENT_USER, REG_KEY, L"BattleLabGame", RRF_RT_REG_SZ, NULL, g_instGame, &n) != ERROR_SUCCESS) g_instGame[0] = 0;
	if (!InstallThere(g_inst)) { g_inst[0] = 0; return FALSE; }
	return TRUE;
}

// TRUE when a and b name the same folder: the same folder on disk when both can be opened (short names, links, case),
// else the same full path.
static BOOL SameFolder(const wchar_t* a, const wchar_t* b)
{
	BY_HANDLE_FILE_INFORMATION ia, ib;
	HANDLE ha = CreateFileW(a, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	HANDLE hb = CreateFileW(b, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	BOOL known = ha != INVALID_HANDLE_VALUE && hb != INVALID_HANDLE_VALUE && GetFileInformationByHandle(ha, &ia) && GetFileInformationByHandle(hb, &ib);
	if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
	if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
	if (known) return ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
	wchar_t fa[MAX_PATH], fb[MAX_PATH];
	DWORD na = GetFullPathNameW(a, MAX_PATH, fa, NULL), nb = GetFullPathNameW(b, MAX_PATH, fb, NULL);
	if (!na || na >= MAX_PATH || !nb || nb >= MAX_PATH) return FALSE;
	while (na > 3 && fa[na - 1] == L'\\') fa[--na] = 0;
	while (nb > 3 && fb[nb - 1] == L'\\') fb[--nb] = 0;
	return _wcsicmp(fa, fb) == 0;
}

// What a repair, update or uninstall may work on (after ReadInstall). The launcher says which folder it is in (--dir):
// Setup works only on the registered install, so a launcher in another copy (a backup, a moved folder) is refused and
// nothing is changed, the Apps entry included. Without --dir (Settings > Apps, an older launcher) it is as before.
enum { MT_OK, MT_GONE, MT_OTHER };
static int MaintTarget(const wchar_t* registered, BOOL there, const wchar_t* dir)
{
	if (dir[0]) return there && SameFolder(registered, dir) ? MT_OK : MT_OTHER;
	return there ? MT_OK : MT_GONE;
}

// TRUE while a program runs from that file (or something else holds it open).
static BOOL ExeHeld(const wchar_t* dir, const wchar_t* name)
{
	wchar_t p[MAX_PATH];
	if (!PathPrintf(p, MAX_PATH, L"%s\\%s", dir, name)) return FALSE;
	HANDLE f = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); return FALSE; }
	return GetLastError() == ERROR_SHARING_VIOLATION;
}

// TRUE while Battle Lab runs from that folder (the game holds gamemd.exe / Syringe.exe open).
static BOOL GameRunning(const wchar_t* dir)
{
	static const wchar_t* names[] = { L"gamemd.exe", L"Syringe.exe", GAME_DIR L"\\gamemd.exe", GAME_DIR L"\\Syringe.exe" };
	for (int i = 0; i < 4; i++) if (ExeHeld(dir, names[i])) return TRUE;
	return FALSE;
}

// TRUE while the launcher runs from that folder. One that is just closing (it started this setup and --wait-pid saw it
// go, or the player closed it a moment ago) gets a second to let go of its file.
static BOOL LauncherOpen(const wchar_t* dir)
{
	for (int i = 0; i < 10; i++) {
		if (!ExeHeld(dir, L"Battle Lab.exe")) return FALSE;
		Sleep(100);
	}
	return TRUE;
}

// Asked before an install, repair, update or uninstall changes anything in dir: the text that asks the player to close
// what runs from there, NULL when nothing does.
static const wchar_t* CloseFirst(const wchar_t* dir, BOOL uninstall)
{
	if (GameRunning(dir))
		return uninstall ? Tr(L"Battle Lab is running. Close it first, then try again.") : Tr(L"Battle Lab is running from that folder. Close it first, then try again.");
	return LauncherOpen(dir) ? Tr(L"The Battle Lab launcher is open. Close it first, then try again.") : NULL;
}

// ---------------------------------------------------------------- uninstall
static void PostLine(const wchar_t* text)
{
	size_t n = wcslen(text) + 1;
	wchar_t* w = (wchar_t*)malloc(sizeof(wchar_t) * n);
	wcscpy_s(w, n, text);
	PostMessageW(g_wnd, WM_APP_LINE, 0, (LPARAM)w);
}

// Kept unless the player asks for everything to go: saved games, screenshots, settings and key presets (the Keyboard
// Presets folder: the player's own or a friend's, not Battle Lab's; DeleteContents removes it when empty, as every
// install makes it). A game started from the
// main menu (Play.cmd, no spawner) saves as SAVExxxx.SAV in the game folder itself, and the campaign keeps its
// mission saves (ALL01UMD.SAV ...) there too, so every *.SAV at the top level stays
// (the game ships no .SAV file).
static BOOL KeptName(const wchar_t* name)
{
	static const wchar_t* keep[] = { L"Saved Games", L"Screenshots", L"RA2MD.INI", L"KeyboardMD.ini", PRESETS_DIR };
	for (int i = 0; i < (int)(sizeof keep / sizeof keep[0]); i++) if (!_wcsicmp(name, keep[i])) return TRUE;
	size_t const n = wcslen(name);
	return n > 4 && !_wcsicmp(name + n - 4, L".sav");
}

// A folder with nothing in it (or one that can't be listed: then it isn't taken for empty).
static BOOL EmptyFolder(const wchar_t* dir, const wchar_t* name)
{
	wchar_t pat[MAX_PATH];
	if (!PathPrintf(pat, MAX_PATH, L"%s\\%s\\*", dir, name)) return FALSE;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	BOOL empty = TRUE;
	do {
		if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) { empty = FALSE; break; }
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	return empty;
}

static BOOL SettingsName(const wchar_t* name)
{
	return !_wcsicmp(name, L"RA2MD.INI") || !_wcsicmp(name, L"KeyboardMD.ini");
}

// What an uninstall that kept the player's things leaves behind: nothing but kept names, and at least one of the
// two settings files (install always writes both). Setup takes such a folder for an earlier Battle Lab, so installing
// again goes back into it and finds the saves. A folder holding only
// "Screenshots" or only a save is not enough: that could be anyone's.
static BOOL OnlyGameFolder(const wchar_t* dir);
static BOOL LeftByUninstall(const wchar_t* dir)
{
	wchar_t pat[MAX_PATH];
	if (!dir[0] || !PathPrintf(pat, MAX_PATH, L"%s\\*", dir)) return FALSE;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	BOOL settings = FALSE, other = FALSE;
	do {
		if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
		if (!KeptName(fd.cFileName)) { other = TRUE; break; }
		if (SettingsName(fd.cFileName) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) settings = TRUE;
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	if (settings && !other) return TRUE;
	// The Game-folder layout's uninstall keeps those things in Game: the top then holds Game and nothing else.
	wchar_t game[MAX_PATH];
	return PathPrintf(game, MAX_PATH, L"%s\\" GAME_DIR, dir) && OnlyGameFolder(dir) && LeftByUninstall(game);
}

// Deletes dir's contents (the kept names stay when keep, at the top and in its Game folder).
// top: dir is the install folder or its Game folder, where the kept names live. Returns how many entries couldn't go.
static int DeleteContents(const wchar_t* dir, BOOL top, BOOL keep, const wchar_t* spare)
{
	// An over-long name counts as one entry that couldn't go (never a stop half way, never a shortened path; an
	// empty dir would make "\*", the root of the drive).
	wchar_t pat[MAX_PATH];
	if (!dir[0] || !PathPrintf(pat, MAX_PATH, L"%s\\*", dir)) return 1;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return 0;
	int failed = 0;
	do {
		if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
		// an empty Keyboard Presets folder is only the one every install makes: it goes
		BOOL emptyPresets = !_wcsicmp(fd.cFileName, PRESETS_DIR) && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EmptyFolder(dir, fd.cFileName);
		if (top && keep && KeptName(fd.cFileName) && !emptyPresets) {
			if (!_wcsicmp(fd.cFileName, PRESETS_DIR)) { g_keptFiles = g_keptPresets = TRUE; continue; }   // not saves (end page)
			g_keptFiles = TRUE;
			if (!SettingsName(fd.cFileName)) g_keptSaves = TRUE;
			continue;
		}
		wchar_t p[MAX_PATH];
		if (!PathPrintf(p, MAX_PATH, L"%s\\%s", dir, fd.cFileName)) { failed++; continue; }
		if (spare && !_wcsicmp(p, spare)) continue;
		if (top == 1 && !_wcsicmp(fd.cFileName, MAINT_EXE)) continue;   // goes last: RemoveInstallFiles
		BOOL link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0);
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && link) {
			// A junction or folder link: remove the link itself, never what it points to.
			if (!RemoveDirectoryW(p)) failed++;
		} else if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && top == 1 && !_wcsicmp(fd.cFileName, GAME_DIR)) {
			// The Game folder: its kept names stay too, and the folder with them.
			BOOL keptBefore = g_keptFiles;
			g_keptFiles = FALSE;
			failed += DeleteContents(p, 2, keep, spare);
			BOOL keptHere = g_keptFiles;
			g_keptFiles = keptBefore || keptHere;
			if (!keptHere && !RemoveDirectoryW(p)) failed++;
		} else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			failed += DeleteContents(p, FALSE, FALSE, spare);
			if (!RemoveDirectoryW(p)) failed++;
		} else {
			SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
			if (!DeleteFileW(p)) failed++;
		}
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	return failed;
}

static BOOL FileIn(const wchar_t* dir, const wchar_t* name)
{
	wchar_t p[MAX_PATH];
	if (!PathPrintf(p, MAX_PATH, L"%s\\%s", dir, name)) return FALSE;
	DWORD a = GetFileAttributesW(p);
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// A folder setup put Battle Lab in has one of Battle Lab's own files (install_apply.py writes both), in its Game
// folder or, from an earlier Battle Lab, at the top.
static BOOL BattleLabFolder(const wchar_t* dir)
{
	if (FileIn(dir, L"Battle Lab version.txt") || FileIn(dir, L"Play.cmd")) return TRUE;
	wchar_t game[MAX_PATH];
	return PathPrintf(game, MAX_PATH, L"%s\\" GAME_DIR, dir) && (FileIn(game, L"Battle Lab version.txt") || FileIn(game, L"Play.cmd"));
}

// TRUE when dir holds a real folder named Game (not a link) and nothing else.
static BOOL OnlyGameFolder(const wchar_t* dir)
{
	wchar_t pat[MAX_PATH];
	if (!dir[0] || !PathPrintf(pat, MAX_PATH, L"%s\\*", dir)) return FALSE;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	BOOL game = FALSE, other = FALSE;
	do {
		if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
		if (!_wcsicmp(fd.cFileName, GAME_DIR) && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) game = TRUE;
		else { other = TRUE; break; }
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	return game && !other;
}

// TRUE when dir exists and holds anything at all.
static BOOL FolderHasThings(const wchar_t* dir)
{
	wchar_t pat[MAX_PATH];
	if (!dir[0] || !PathPrintf(pat, MAX_PATH, L"%s\\*", dir)) return TRUE;   // can't look: taken as not empty (nothing gets deleted)
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	BOOL any = FALSE;
	do { if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) { any = TRUE; break; } } while (FindNextFileW(h, &fd));
	FindClose(h);
	return any;
}

// Uninstall's file removal: only in a folder that is Battle Lab's (or is already empty). *foreign = refused,
// nothing touched. Returns how many entries couldn't go. Setup's own copy there goes last, and stays while anything
// else couldn't go: the Apps entry starts it, so the player can run the uninstall again.
static int RemoveInstallFiles(const wchar_t* dir, BOOL keep, const wchar_t* spare, BOOL* foreign)
{
	*foreign = FALSE;
	if (FolderHasThings(dir) && !BattleLabFolder(dir) && !FileIn(dir, MAINT_EXE)) { *foreign = TRUE; return 0; }
	int failed = DeleteContents(dir, 1, keep, spare);
	wchar_t maint[MAX_PATH];
	if (!failed && FileIn(dir, MAINT_EXE) && PathPrintf(maint, MAX_PATH, L"%s\\" MAINT_EXE, dir) && !(spare && !_wcsicmp(maint, spare))) {
		SetFileAttributesW(maint, FILE_ATTRIBUTE_NORMAL);
		if (!DeleteFileW(maint)) failed++;
	}
	if (!failed && !g_keptFiles) RemoveDirectoryW(dir);
	return failed;
}

// The install folder for what the player typed or picked: a folder that already has other things in it (and isn't
// an earlier Battle Lab, or what an uninstall of one kept) gets a "Battle Lab" folder of its own inside it, so
// uninstall never empties it.
static BOOL DestNeedsOwnFolder(const wchar_t* dest)
{
	return FolderHasThings(dest) && !BattleLabFolder(dest) && !LeftByUninstall(dest);
}

// A Battle Lab shortcut there, only if it starts this install. TRUE when it was deleted.
static BOOL RemoveShortcut(REFKNOWNFOLDERID where, const wchar_t* dest)
{
	PWSTR folder;
	if (FAILED(SHGetKnownFolderPath(where, 0, NULL, &folder))) return FALSE;
	wchar_t lnk[MAX_PATH], target[MAX_PATH] = L"", want[MAX_PATH];
	BOOL fits = PathPrintf(lnk, MAX_PATH, L"%s\\Battle Lab.lnk", folder);
	CoTaskMemFree(folder);
	if (!fits || !PathPrintf(want, MAX_PATH, L"%s\\Battle Lab.exe", dest)) return FALSE;
	IShellLinkW* sl;
	if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void**)&sl))) return FALSE;
	IPersistFile* pf;
	if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void**)&pf))) {
		if (SUCCEEDED(pf->lpVtbl->Load(pf, lnk, STGM_READ))) sl->lpVtbl->GetPath(sl, target, MAX_PATH, NULL, 0);
		pf->lpVtbl->Release(pf);
	}
	sl->lpVtbl->Release(sl);
	return target[0] && !_wcsicmp(target, want) && DeleteFileW(lnk);
}

// Under Wine a shortcut also makes a Linux menu entry (winemenubuilder writes
// <XDG_DATA_HOME or ~/.local/share>/applications/wine/Programs/Battle Lab.desktop for the Start-menu one, and
// ~/Desktop/Battle Lab.desktop for the desktop one). Windows' shortcut going doesn't take it along, so the Linux menu
// kept an entry that started nothing. Removed with its shortcut, and only a file that is Wine's entry for a
// "Battle Lab" shortcut (other programs' files are left alone). YRQOL_TEST_WINE=1 (test mode) acts as Wine on Windows.
static BOOL UnderWine(void)
{
	wchar_t off[4];
	if (GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4) && GetEnvironmentVariableW(L"YRQOL_TEST_WINE", off, 4)) return TRUE;
	HMODULE nt = GetModuleHandleW(L"ntdll.dll");
	return nt && GetProcAddress(nt, "wine_get_version");
}

// A Linux path ("/home/player/...") as Wine's Z: drive sees it. FALSE when it isn't one or doesn't fit.
static BOOL LinuxToWine(const wchar_t* unixPath, wchar_t* out, size_t n)
{
	if (unixPath[0] != L'/' || !PathPrintf(out, n, L"Z:%s", unixPath)) return FALSE;
	for (wchar_t* c = out; *c; c++) if (*c == L'/') *c = L'\\';
	return TRUE;
}

// The Linux home folder as Wine sees it ("Z:\home\player"), from WINEHOMEDIR ("\??\Z:\home\player").
static BOOL WineHome(wchar_t* home)
{
	DWORD n = GetEnvironmentVariableW(L"WINEHOMEDIR", home, MAX_PATH);
	if (!n || n >= MAX_PATH) return FALSE;
	if (!wcsncmp(home, L"\\??\\", 4)) memmove(home, home + 4, (wcslen(home + 4) + 1) * sizeof(wchar_t));
	return home[0] != 0;
}

static BOOL WineEntryOfOurs(const wchar_t* path)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE) return FALSE;
	char buf[8192];
	DWORD got = 0;
	BOOL ok = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
	CloseHandle(f);
	if (!ok) return FALSE;
	buf[got] = 0;
	return strstr(buf, "[Desktop Entry]") && strstr(buf, "wine") && strstr(buf, "Battle Lab");
}

// Returns how many entries were removed. which: 1 = the Start-menu one, 2 = the desktop one.
static int RemoveWineEntries(int which)
{
	if (!UnderWine()) return 0;
	wchar_t home[MAX_PATH], data[MAX_PATH], xdg[MAX_PATH], p[MAX_PATH];
	if (!WineHome(home)) return 0;
	DWORD n = GetEnvironmentVariableW(L"XDG_DATA_HOME", xdg, MAX_PATH);
	if (!(n && n < MAX_PATH && LinuxToWine(xdg, data, MAX_PATH)) && !PathPrintf(data, MAX_PATH, L"%s\\.local\\share", home)) return 0;
	int removed = 0;
	if ((which & 1) && PathPrintf(p, MAX_PATH, L"%s\\applications\\wine\\Programs\\Battle Lab.desktop", data) && WineEntryOfOurs(p) && DeleteFileW(p)) removed++;
	if ((which & 2) && PathPrintf(p, MAX_PATH, L"%s\\Desktop\\Battle Lab.desktop", home) && WineEntryOfOurs(p) && DeleteFileW(p)) removed++;
	return removed;
}

// ---------------------------------------------------------------- Windows Firewall
// Online play: an inbound allow rule for this install's own gamemd.exe, so Windows doesn't interrupt the first online
// game with its prompt (setup.ps1 -Apply does the same for the dev copy).
// Looking needs no admin rights. A change goes through Windows' own firewall object, started elevated (COM elevation):
// one Windows confirmation, and no program, script or command line of ours ever runs as admin. Declined or failed:
// the install carries on, and Windows' prompt at the first online game is the fallback.
#define FW_NAME L"Battle Lab: Yuri's Revenge"
#define FW_GONE L"Battle Lab rule being removed"
enum { FW_ALLOW = 1, FW_BLOCK = 2, FW_OURS = 4 };   // enabled inbound allow / block rules for the exe; a rule Setup made
enum { FW_LOOK, FW_UNBLOCK, FW_REMOVE };

// The setup's offline checks (scripts/test-launcher.py) set YRQOL_TEST_OFFSCREEN: then no firewall change, no admin prompt.
static BOOL TestMode(void)
{
	wchar_t off[4];
	return GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4) != 0;
}

// Goes through the inbound rules for exe and returns which kinds there are (FW_ALLOW...), -1 = couldn't look. FW_UNBLOCK also turns the block
// rules off; FW_REMOVE also removes ours. Remove() takes only a name, and another Battle Lab folder's rule has the same
// one, so ours are renamed first.
static int FirewallRules(INetFwPolicy2* policy, const wchar_t* exe, int what)
{
	INetFwRules* rules = NULL;
	IUnknown* unk = NULL;
	IEnumVARIANT* it = NULL;
	int found = 0, gone = 0;
	BOOL listed = FALSE;
	long allowed = 0;   // the network types the allow rules cover together: Windows' own prompt makes one rule per type
	if (FAILED(policy->lpVtbl->get_Rules(policy, &rules))) return -1;
	if (SUCCEEDED(rules->lpVtbl->get__NewEnum(rules, &unk)) && SUCCEEDED(unk->lpVtbl->QueryInterface(unk, &IID_IEnumVARIANT, (void**)&it))) {
		VARIANT v;
		VariantInit(&v);
		listed = TRUE;
		while (it->lpVtbl->Next(it, 1, &v, NULL) == S_OK) {
			INetFwRule* r = NULL;
			if (v.vt == VT_DISPATCH && v.pdispVal && SUCCEEDED(v.pdispVal->lpVtbl->QueryInterface(v.pdispVal, &IID_INetFwRule, (void**)&r))) {
				BSTR app = NULL, name = NULL;
				r->lpVtbl->get_ApplicationName(r, &app);
				if (app && CompareStringOrdinal(app, -1, exe, -1, TRUE) == CSTR_EQUAL) {
					VARIANT_BOOL on = VARIANT_FALSE;
					NET_FW_ACTION action = NET_FW_ACTION_ALLOW;
					NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_OUT;
					r->lpVtbl->get_Enabled(r, &on);
					r->lpVtbl->get_Action(r, &action);
					r->lpVtbl->get_Direction(r, &dir);
					r->lpVtbl->get_Name(r, &name);
					if (dir == NET_FW_RULE_DIR_IN) {
						long profiles = 0;
						r->lpVtbl->get_Profiles(r, &profiles);
						if (on && action == NET_FW_ACTION_BLOCK) found |= FW_BLOCK;
						else if (on) allowed |= profiles;
						if (what == FW_UNBLOCK && on && action == NET_FW_ACTION_BLOCK) r->lpVtbl->put_Enabled(r, VARIANT_FALSE);
						if (name && (wcscmp(name, FW_NAME) == 0 || wcscmp(name, FW_GONE) == 0)) {
							found |= FW_OURS;
							BSTR tmp = what == FW_REMOVE ? SysAllocString(FW_GONE) : NULL;
							if (tmp && SUCCEEDED(r->lpVtbl->put_Name(r, tmp))) gone++;
							SysFreeString(tmp);
						}
					}
				}
				SysFreeString(app);
				SysFreeString(name);
				r->lpVtbl->Release(r);
			}
			VariantClear(&v);
		}
	}
	if (it) it->lpVtbl->Release(it);
	if (unk) unk->lpVtbl->Release(unk);
	for (; gone > 0; gone--) {
		BSTR tmp = SysAllocString(FW_GONE);
		rules->lpVtbl->Remove(rules, tmp);
		SysFreeString(tmp);
	}
	rules->lpVtbl->Release(rules);
	if (!listed) return -1;
	long const both = NET_FW_PROFILE2_PRIVATE | NET_FW_PROFILE2_PUBLIC;
	return (allowed & both) == both ? found | FW_ALLOW : found;
}

static int FirewallLook(const wchar_t* exe)
{
	INetFwPolicy2* policy = NULL;
	if (FAILED(CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER, &IID_INetFwPolicy2, (void**)&policy))) return -1;
	int found = FirewallRules(policy, exe, FW_LOOK);
	policy->lpVtbl->Release(policy);
	return found;
}

static void FirewallAdd(INetFwPolicy2* policy, const wchar_t* exe)
{
	INetFwRules* rules = NULL;
	INetFwRule* r = NULL;
	BSTR name = SysAllocString(FW_NAME), about = SysAllocString(Tr(L"Online play with friends (Battle Lab network layer)")), app = SysAllocString(exe);
	if (name && about && app && SUCCEEDED(policy->lpVtbl->get_Rules(policy, &rules))
		&& SUCCEEDED(CoCreateInstance(&CLSID_NetFwRule, NULL, CLSCTX_INPROC_SERVER, &IID_INetFwRule, (void**)&r))
		&& SUCCEEDED(r->lpVtbl->put_Name(r, name)) && SUCCEEDED(r->lpVtbl->put_Description(r, about))
		&& SUCCEEDED(r->lpVtbl->put_ApplicationName(r, app)) && SUCCEEDED(r->lpVtbl->put_Direction(r, NET_FW_RULE_DIR_IN))
		&& SUCCEEDED(r->lpVtbl->put_Action(r, NET_FW_ACTION_ALLOW))
		&& SUCCEEDED(r->lpVtbl->put_Profiles(r, NET_FW_PROFILE2_PRIVATE | NET_FW_PROFILE2_PUBLIC))
		&& SUCCEEDED(r->lpVtbl->put_Enabled(r, VARIANT_TRUE)))
		rules->lpVtbl->Add(rules, r);
	if (r) r->lpVtbl->Release(r);
	if (rules) rules->lpVtbl->Release(rules);
	SysFreeString(name);
	SysFreeString(about);
	SysFreeString(app);
}

// gamemd.exe of the Battle Lab in dest, as a firewall rule names it. FALSE under Wine (no Windows Firewall) and for a
// path with % in it (Windows would expand it, so the rule could name another program).
static BOOL FirewallExe(const wchar_t* dest, wchar_t* exe)
{
	wchar_t p[MAX_PATH];
	if (UnderWine() || wcschr(dest, L'%') || !PathPrintf(p, MAX_PATH, L"%s\\" GAME_DIR L"\\gamemd.exe", dest)) return FALSE;
	DWORD n = GetFullPathNameW(p, MAX_PATH, exe, NULL);
	return n && n < MAX_PATH;
}

static BOOL FirewallRight(int found, BOOL remove)
{
	return remove ? !(found & FW_OURS) : (found & (FW_ALLOW | FW_BLOCK)) == FW_ALLOW;
}

// Allows (or, for an uninstall, forgets) dest's gamemd.exe. Windows asks only when there is something to change. On a
// worker thread with COM started.
static void FirewallFix(const wchar_t* dest, BOOL remove)
{
	wchar_t exe[MAX_PATH];
	if (!FirewallExe(dest, exe)) return;
	int found = FirewallLook(exe);
	if (found < 0) return;
	if (FirewallRight(found, remove)) { g_fwResult = remove ? FWR_NONE : FWR_OK; return; }
	if (TestMode()) return;   // tests never raise an admin prompt
	// Say why first (the window shows it, then sets ASK_SHOWN), with time to read it, and ask only while Setup is in front:
	// for a program in the background Windows hides the prompt on the taskbar.
	g_ask = ASK_NONE;
	PostMessageW(g_wnd, WM_APP_ASK, 0, remove);
	while (g_ask == ASK_NONE) Sleep(50);
	Sleep(1500);
	while (g_ask == ASK_SHOWN && GetForegroundWindow() != g_wnd) Sleep(200);
	if (g_ask != ASK_SHOWN) return;
	g_fwResult = FWR_NO;
	BIND_OPTS3 bo = { sizeof bo };
	bo.hwnd = g_wnd;
	bo.dwClassContext = CLSCTX_LOCAL_SERVER;
	INetFwPolicy2* policy = NULL;
	HRESULT hr = CoGetObject(L"Elevation:Administrator!new:{E2B3C97F-6AE1-41AC-817A-F6F92166D7DD}", (BIND_OPTS*)&bo, &IID_INetFwPolicy2, (void**)&policy);
	if (FAILED(hr)) return;   // No, or Windows couldn't ask
	if (InterlockedCompareExchange(&g_ask, ASK_WORKING, ASK_SHOWN) == ASK_SHOWN) {
		found = FirewallRules(policy, exe, remove ? FW_REMOVE : FW_UNBLOCK);
		if (!remove && found >= 0 && !(found & FW_ALLOW)) FirewallAdd(policy, exe);
		found = FirewallLook(exe);
		if (found >= 0 && FirewallRight(found, remove)) g_fwResult = FWR_OK;
	}
	policy->lpVtbl->Release(policy);
}

typedef struct { wchar_t dest[MAX_PATH]; BOOL wipe; } uninst_t;
static DWORD WINAPI UninstallThread(LPVOID p)
{
	uninst_t job = *(uninst_t*)p;
	free(p);
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	PostLine(L"STEP Removing shortcuts");
	int wineEntries = (RemoveShortcut(&FOLDERID_Programs, job.dest) ? 1 : 0) | (RemoveShortcut(&FOLDERID_Desktop, job.dest) ? 2 : 0);
	RemoveWineEntries(wineEntries);
	PostLine(L"PROGRESS 1 4");
	PostLine(L"STEP Removing Battle Lab's files");
	wchar_t self[MAX_PATH];
	SelfPath(self);
	BOOL foreign = FALSE;
	int failed = RemoveInstallFiles(job.dest, !job.wipe, self, &foreign);
	PostLine(L"PROGRESS 3 4");
	if (job.wipe) {
		PostLine(L"STEP Removing your online identity");
		wchar_t la[MAX_PATH], dir[MAX_PATH];
		DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
		if (ln && ln < MAX_PATH && PathPrintf(dir, MAX_PATH, L"%s\\BattleLab", la)) {
			if (IsDir(dir)) DeleteTree(dir);
		}
	}
	if (foreign) {
		// Not Battle Lab's folder (or not any more): nothing in it was touched. The Apps entry still goes, so the
		// player isn't left with an uninstall that can never finish.
		UnregisterInstall();
		wchar_t e[MAX_PATH + 400];
		wcscpy_s(e, MAX_PATH + 400, L"ERROR ");
		TrF(e + 6, MAX_PATH + 394, L"%s doesn't look like Battle Lab's folder (no Battle Lab version.txt or Play.cmd in it or in its Game folder), so nothing in it was deleted. Battle Lab was removed from Windows' Apps list.", job.dest);
		PostLine(e);
	} else if (failed) {
		wchar_t e[MAX_PATH + 200];
		wcscpy_s(e, MAX_PATH + 200, L"ERROR ");
		TrF(e + 6, MAX_PATH + 194, L"%d files couldn't be removed from %s. Close anything using them and run the uninstall again.", failed, job.dest);
		PostLine(e);
	} else {
		UnregisterInstall();
		PostLine(L"PROGRESS 4 4");
		PostLine(L"DONE");
	}
	FirewallFix(job.dest, TRUE);   // also when files were left: a second uninstall may not be possible
	CoUninitialize();
	PostMessageW(g_wnd, WM_APP_EXIT, failed || foreign ? 1 : 0, 0);
	return 0;
}

// ---------------------------------------------------------------- the install step (Python)
static BOOL RunPython(const wchar_t* args, HANDLE* proc, HANDLE* out)
{
	wchar_t cmd[4096];
	swprintf_s(cmd, 4096, L"\"%s\\python\\python.exe\" -I \"%s\\scripts\\install_apply.py\" %s", g_payload, g_payload, args);
	SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
	HANDLE rd, wr;
	if (!CreatePipe(&rd, &wr, &sa, 0)) return FALSE;
	SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
	STARTUPINFOW si = { sizeof si };
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = wr;
	si.hStdError = wr;
	si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	PROCESS_INFORMATION pi;
	BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
	CloseHandle(wr);
	if (!ok) { CloseHandle(rd); return FALSE; }
	CloseHandle(pi.hThread);
	*proc = pi.hProcess;
	*out = rd;
	return TRUE;
}

// Runs "check" synchronously: "" = usable, else the reason in `why`.
// A folder typed or pasted as "E:\Games\Red Alert II\" (or with Explorer's
// "Copy as path" quotes, or spaces around it) was refused, or ran together with the next argument on the Python command
// line ("...\" turns the closing quote into an escaped one). Every read of the two folder boxes goes through FieldPath:
// quotes and spaces around it and trailing \ or / go, a drive root keeps its \ ("C:\").
static void TrimPath(wchar_t* p)
{
	size_t n = wcslen(p), i = 0;
	while (n && iswspace(p[n - 1])) p[--n] = 0;
	while (p[i] && iswspace(p[i])) i++;
	if (p[i] == L'"' && n > i + 1 && p[n - 1] == L'"') { p[--n] = 0; i++; }
	if (i) { memmove(p, p + i, (n - i + 1) * sizeof(wchar_t)); n -= i; }
	while (n && iswspace(p[n - 1])) p[--n] = 0;
	while (n > 1 && (p[n - 1] == L'\\' || p[n - 1] == L'/') && !(n == 3 && p[1] == L':')) p[--n] = 0;
	if (n == 2 && p[1] == L':') { p[2] = L'\\'; p[3] = 0; }   // "C:" alone means C's current folder: make it the root
	// Under Wine a folder copied from a Linux file manager is "/home/player/...":
	// Wine's Z: drive is the Linux root, so it becomes "Z:\home\player\...".
	wchar_t z[MAX_PATH], home[MAX_PATH];
	if (p[0] == L'/' && UnderWine() && LinuxToWine(p, z, MAX_PATH)) wcscpy_s(p, MAX_PATH, z);
	// "~" and "~/Games" are the Linux home folder there.
	else if (p[0] == L'~' && (!p[1] || p[1] == L'/' || p[1] == L'\\') && UnderWine() && WineHome(home) && PathPrintf(z, MAX_PATH, L"%s%s", home, p + 1)) {
		for (wchar_t* c = z; *c; c++) if (*c == L'/') *c = L'\\';
		wcscpy_s(p, MAX_PATH, z);
	}
}

// The install folder must be a full path, "C:\..." or "\\PC\share...": anything else would go by the folder Setup
// happens to run in, and the Apps entry and the shortcuts would hold it as typed. FALSE when it isn't one; else it is
// put in its plain form ("C:/Games/x/../y" = "C:\Games\y").
static BOOL FullDest(wchar_t* p)
{
#define SEP(c) ((c) == L'\\' || (c) == L'/')
	BOOL full = ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' && SEP(p[2]);
	if (SEP(p[0]) && SEP(p[1]) && p[2] && !SEP(p[2]) && p[2] != L'?' && p[2] != L'.') {
		size_t i = 2;
		while (p[i] && !SEP(p[i])) i++;
		full = p[i] && p[i + 1] && !SEP(p[i + 1]);
	}
#undef SEP
	wchar_t plain[MAX_PATH];
	DWORD n = full ? GetFullPathNameW(p, MAX_PATH, plain, NULL) : 0;
	if (!n || n >= MAX_PATH) return FALSE;
	wcscpy_s(p, MAX_PATH, plain);
	return TRUE;
}

static void FieldPath(int id, wchar_t* out)
{
	GetWindowTextW(GetDlgItem(g_wnd, id), out, MAX_PATH);
	TrimPath(out);
}

// A path for inside "..." on a command line: trailing backslashes doubled, so "C:\" stays a path and not \" (an
// escaped quote, by the rules Python and every MSVC program parse their command line with).
static const wchar_t* ArgPath(const wchar_t* p, wchar_t* buf, size_t size)
{
	size_t n = wcslen(p), k = 0;
	while (k < n && p[n - 1 - k] == L'\\') k++;
	if (!k || n + k >= size) return p;
	wcscpy_s(buf, size, p);
	for (size_t j = 0; j < k; j++) buf[n + j] = L'\\';
	buf[n + k] = 0;
	return buf;
}

static BOOL CheckGame(const wchar_t* dir, wchar_t* why, int size)
{
	why[0] = 0;
	if (!dir[0]) {
		TrF(why, size, L"Setup didn't find Yuri's Revenge on this PC. Battle Lab needs it: install the game first (Steam, EA app, "
			L"Origin or CD) and run Setup again. If it is installed, press Browse and pick the folder that has gamemd.exe in it.");
		return FALSE;
	}
	wchar_t args[MAX_PATH + 32], qdir[MAX_PATH + 4];
	if (wcslen(dir) >= MAX_PATH - 20 || !PathPrintf(args, MAX_PATH + 32, L"check --game \"%s\"", ArgPath(dir, qdir, MAX_PATH + 4))) {
		TrF(why, size, L"That folder's path is too long. Move the game to a folder with a shorter path, or pick a shorter one.");
		return FALSE;
	}
	HANDLE proc, out;
	if (!RunPython(args, &proc, &out)) { TrF(why, size, L"Setup couldn't check the folder."); return FALSE; }
	char text[4096] = { 0 };
	DWORD n = 0, total = 0;
	while (total < sizeof text - 1 && ReadFile(out, text + total, sizeof text - 1 - total, &n, NULL) && n) total += n;
	// More than fits (a folder with hundreds of another mod's files): read on to the end. Closing the pipe early made
	// the check end with an error, and a usable folder was refused.
	for (char rest[512]; total == sizeof text - 1 && ReadFile(out, rest, sizeof rest, &n, NULL) && n;) {}
	CloseHandle(out);
	WaitForSingleObject(proc, 10000);
	DWORD code = 1;
	GetExitCodeProcess(proc, &code);
	CloseHandle(proc);
	while (total && (text[total - 1] == '\n' || text[total - 1] == '\r')) text[--total] = 0;
	wchar_t said[4096], buf[1024];
	MultiByteToWideChar(CP_UTF8, 0, text, -1, said, 4096);
	if (code == 0) {
		// "OK", then a "WARN <text>" line per warning and "MODDED" when the folder looks like another mod's
		g_gameNotes[0] = 0;
		g_gameModded = FALSE;
		wchar_t* next = NULL;
		for (wchar_t* line = wcstok_s(said, L"\r\n", &next); line; line = wcstok_s(NULL, L"\r\n", &next)) {
			if (wcscmp(line, L"MODDED") == 0) g_gameModded = TRUE;
			else if (wcsncmp(line, L"WARN ", 5) == 0) {
				if (g_gameNotes[0]) wcscat_s(g_gameNotes, 1200, L"\n\n");
				const wchar_t* t = TrLine(line + 5, buf, 1024);
				if (wcslen(g_gameNotes) + wcslen(t) < 1190) wcscat_s(g_gameNotes, 1200, t);
			}
		}
		return TRUE;
	}
	wcsncpy_s(why, size, TrLine(said, buf, 1024), _TRUNCATE);
	return FALSE;
}

typedef struct { HANDLE proc, out; wchar_t firewall[MAX_PATH]; } job_t;   // firewall: the folder to allow after it ("" = leave it)
static DWORD WINAPI ReadLines(LPVOID p)
{
	job_t job = *(job_t*)p;
	free(p);
	char line[2048];
	int len = 0;
	char c;
	DWORD n;
	BOOL done = FALSE;
	while (ReadFile(job.out, &c, 1, &n, NULL) && n) {
		if (c == '\r') continue;
		if (c == '\n' || len == sizeof line - 1) {
			line[len] = 0;
			if (strcmp(line, "DONE") == 0) done = TRUE;
			wchar_t* w = (wchar_t*)malloc(sizeof(wchar_t) * (len + 1));
			MultiByteToWideChar(CP_UTF8, 0, line, -1, w, len + 1);
			PostMessageW(g_wnd, WM_APP_LINE, 0, (LPARAM)w);
			len = 0;
			continue;
		}
		line[len++] = c;
	}
	WaitForSingleObject(job.proc, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(job.proc, &code);
	CloseHandle(job.proc);
	CloseHandle(job.out);
	if (done && code == 0) PostMessageW(g_wnd, WM_APP_REGISTER, 0, 0);   // before Windows' prompt, which may wait a long time
	if (done && code == 0 && job.firewall[0] && SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) {
		FirewallFix(job.firewall, FALSE);
		CoUninitialize();
	}
	PostMessageW(g_wnd, WM_APP_EXIT, code, 0);
	return 0;
}

// ---------------------------------------------------------------- finding the game
static BOOL HasGame(const wchar_t* dir)
{
	wchar_t p[MAX_PATH];
	if (!PathPrintf(p, MAX_PATH, L"%s\\gamemd.exe", dir)) return FALSE;
	return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

// One registry view: view is KEY_WOW64_32KEY or KEY_WOW64_64KEY. Those are RegOpenKeyEx access bits; RegGetValue's own
// flags ignore them, so the key is opened in that view first (both reads used
// to see the 32-bit view, and this 32-bit setup never found a 64-bit-only entry).
static BOOL RegStringView(HKEY root, const wchar_t* key, const wchar_t* value, wchar_t* out, DWORD size, REGSAM view)
{
	HKEY k;
	if (RegOpenKeyExW(root, key, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS) return FALSE;
	DWORD bytes = size * sizeof(wchar_t);
	BOOL ok = RegGetValueW(k, NULL, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, out, &bytes) == ERROR_SUCCESS;
	RegCloseKey(k);
	return ok;
}

static BOOL RegString(HKEY root, const wchar_t* key, const wchar_t* value, wchar_t* out, DWORD size)
{
	return RegStringView(root, key, value, out, size, KEY_WOW64_32KEY) || RegStringView(root, key, value, out, size, KEY_WOW64_64KEY);
}

// A path that may name a file (old installs store the exe): its folder, if that holds gamemd.exe.
static BOOL TryDir(wchar_t* path, wchar_t* out)
{
	size_t n = wcslen(path);
	while (n && (path[n - 1] == L'\\' || path[n - 1] == L'"' || path[n - 1] == L' ')) path[--n] = 0;
	if (path[0] == L'"') memmove(path, path + 1, n * sizeof(wchar_t));
	if (HasGame(path)) return PathCopy(out, MAX_PATH, path);
	wchar_t* slash = wcsrchr(path, L'\\');
	if (slash) { *slash = 0; if (HasGame(path)) return PathCopy(out, MAX_PATH, path); }
	return FALSE;
}

// Steam libraries: <Steam>\steamapps\libraryfolders.vdf lists every library's "path" (a Linux Steam writes Linux
// paths there: "/home/player/Games/SteamLibrary", taken through Wine's Z: drive).
static BOOL SteamLibraries(wchar_t* steam, wchar_t* out)
{
	for (wchar_t* c = steam; *c; c++) if (*c == L'/') *c = L'\\';
	wchar_t vdf[MAX_PATH], cand[MAX_PATH];
	if (PathPrintf(cand, MAX_PATH, L"%s\\steamapps\\common\\Command & Conquer Red Alert II", steam) && HasGame(cand)) { wcscpy_s(out, MAX_PATH, cand); return TRUE; }
	if (!PathPrintf(vdf, MAX_PATH, L"%s\\steamapps\\libraryfolders.vdf", steam)) return FALSE;
	FILE* f = _wfopen(vdf, L"rb");
	if (!f) return FALSE;
	char line[1024];
	BOOL found = FALSE;
	while (!found && fgets(line, sizeof line, f)) {
		char* k = strstr(line, "\"path\"");
		if (!k) continue;
		char* a = strchr(k + 6, '"');
		char* b = a ? strchr(a + 1, '"') : NULL;
		if (!a || !b) continue;
		*b = 0;
		char lib[MAX_PATH];
		int j = 0;
		for (char* s = a + 1; *s && j < MAX_PATH - 1; s++) { if (s[0] == '\\' && s[1] == '\\') s++; lib[j++] = *s; }
		lib[j] = 0;
		wchar_t wlib[MAX_PATH], zlib[MAX_PATH];
		MultiByteToWideChar(CP_UTF8, 0, lib, -1, wlib, MAX_PATH);
		if (wlib[0] == L'/' && LinuxToWine(wlib, zlib, MAX_PATH)) wcscpy_s(wlib, MAX_PATH, zlib);
		if (PathPrintf(cand, MAX_PATH, L"%s\\steamapps\\common\\Command & Conquer Red Alert II", wlib) && HasGame(cand)) { wcscpy_s(out, MAX_PATH, cand); found = TRUE; }
	}
	fclose(f);
	return found;
}

static BOOL FindSteam(wchar_t* out)
{
	wchar_t steam[MAX_PATH];
	return RegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", steam, MAX_PATH) && SteamLibraries(steam, out);
}

// Under Wine the player's Steam is usually the Linux one, which the Wine prefix's registry knows nothing about:
//its usual folders in the Linux home (native, Flatpak, Snap).
static BOOL FindLinuxSteam(wchar_t* out)
{
	wchar_t home[MAX_PATH], steam[MAX_PATH];
	if (!UnderWine() || !WineHome(home)) return FALSE;
	static const wchar_t* roots[] = {
		L"%s\\.steam\\steam", L"%s\\.local\\share\\Steam", L"%s\\.steam\\root",
		L"%s\\.var\\app\\com.valvesoftware.Steam\\.local\\share\\Steam", L"%s\\snap\\steam\\common\\.local\\share\\Steam",
	};
	for (int i = 0; i < (int)(sizeof roots / sizeof roots[0]); i++)
		if (PathPrintf(steam, MAX_PATH, roots[i], home) && SteamLibraries(steam, out)) return TRUE;
	return FALSE;
}

// Every Yuri's Revenge Setup can find, the most likely first: `skip` of them are passed over (0 = the first one).
static BOOL FindGameAt(int skip, wchar_t* out)
{
	wchar_t v[MAX_PATH], seen[8][MAX_PATH];
	int n = 0;
#define FOUND(dir) do { BOOL again = FALSE; for (int j = 0; j < n; j++) again |= _wcsicmp(seen[j], dir) == 0; \
		if (!again && n < 8) { wcscpy_s(seen[n++], MAX_PATH, dir); if (skip-- == 0) return PathCopy(out, MAX_PATH, dir); } } while (0)
	if (FindSteam(v) || FindLinuxSteam(v)) FOUND(v);
	static const struct { HKEY root; const wchar_t* key; const wchar_t* value; } keys[] = {
		{ HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Steam App 2229850", L"InstallLocation" },
		{ HKEY_LOCAL_MACHINE, L"SOFTWARE\\Westwood\\Yuri's Revenge", L"InstallPath" },
		{ HKEY_LOCAL_MACHINE, L"SOFTWARE\\Westwood\\Red Alert 2", L"InstallPath" },
		{ HKEY_LOCAL_MACHINE, L"SOFTWARE\\EA Games\\Command and Conquer Red Alert II", L"Install Dir" },
		{ HKEY_LOCAL_MACHINE, L"SOFTWARE\\Electronic Arts\\EA Games\\Command and Conquer Red Alert II", L"Install Dir" },
		{ HKEY_LOCAL_MACHINE, L"SOFTWARE\\EA Games\\Command and Conquer The Ultimate Collection", L"Install Dir" },
	};
	wchar_t d[MAX_PATH];
	for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++)
		if (RegString(keys[i].root, keys[i].key, keys[i].value, v, MAX_PATH) && TryDir(v, d)) FOUND(d);
	// Usual folders of the EA app / Origin and the Ultimate Collection.
	static const wchar_t* dirs[] = {
		L"%ProgramFiles(x86)%\\Origin Games\\Command and Conquer Red Alert II",
		L"%ProgramFiles%\\EA Games\\Command and Conquer Red Alert II",
		L"%ProgramFiles(x86)%\\EA Games\\Command and Conquer Red Alert II",
		L"%ProgramFiles(x86)%\\Origin Games\\Command and Conquer The Ultimate Collection\\Red Alert 2",
		L"%ProgramFiles(x86)%\\EA Games\\Command & Conquer The First Decade\\Command & Conquer Red Alert(tm) II",
		L"%ProgramFiles(x86)%\\Westwood\\RA2",
		L"%ProgramFiles%\\Westwood\\RA2",
	};
	for (int i = 0; i < (int)(sizeof dirs / sizeof dirs[0]); i++) {
		ExpandEnvironmentStringsW(dirs[i], v, MAX_PATH);
		if (TryDir(v, d)) FOUND(d);
	}
#undef FOUND
	return FALSE;
}

static BOOL FindGame(wchar_t* out) { return FindGameAt(0, out); }

// The picked folder looks like another mod's: the first other folder found that is a clean, usable game ("" = none).
static void FindCleanGame(const wchar_t* picked)
{
	wchar_t cand[MAX_PATH], why[600], notes[1200];
	BOOL modded = g_gameModded;
	g_gameClean[0] = 0;
	wcscpy_s(notes, 1200, g_gameNotes);   // CheckGame writes the candidate's: the picked folder's go back after
	for (int i = 0; i < 8 && !g_noDetect && FindGameAt(i, cand); i++)
		if (_wcsicmp(cand, picked) && CheckGame(cand, why, 600) && !g_gameModded) { wcscpy_s(g_gameClean, MAX_PATH, cand); break; }
	wcscpy_s(g_gameNotes, 1200, notes);
	g_gameModded = modded;
}

// Where Windows' folder picker opens for a folder box's text: that folder, or
// the nearest folder above it that exists, so it doesn't open wherever Windows last was. With `up`, a last part
// "Battle Lab" is left out first: Browse on the Battle Lab box adds that again to the folder picked. FALSE (out empty)
// when nothing on the way exists, a drive that isn't there say: then Windows chooses.
static BOOL BrowseStart(const wchar_t* start, BOOL up, wchar_t* out)
{
	wchar_t at[MAX_PATH];
	out[0] = 0;
	if (!start || !start[0] || !PathCopy(at, MAX_PATH, start)) return FALSE;
	for (BOOL first = TRUE; at[0]; first = FALSE) {
		size_t n = wcslen(at);
		while (n > 3 && at[n - 1] == L'\\') at[--n] = 0;   // "C:\" keeps its backslash
		BOOL skip = first && up && n > 11 && _wcsicmp(at + n - 11, L"\\Battle Lab") == 0;
		DWORD a = skip ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(at);
		if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return PathCopy(out, MAX_PATH, at);
		wchar_t* cut = wcsrchr(at, L'\\');
		if (!cut || n <= 3) return FALSE;
		cut[cut - at == 2 ? 1 : 0] = 0;   // "C:\Games" -> "C:\"
	}
	return FALSE;
}

// Windows' folder picker, opened at BrowseStart's folder for the box's text `start`.
static BOOL BrowseFolder(const wchar_t* title, const wchar_t* start, BOOL up, wchar_t* path)
{
	IFileOpenDialog* d;
	if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void**)&d))) return FALSE;
	DWORD opt;
	d->lpVtbl->GetOptions(d, &opt);
	d->lpVtbl->SetOptions(d, opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
	d->lpVtbl->SetTitle(d, title);
	wchar_t at[MAX_PATH];
	IShellItem* folder;
	if (BrowseStart(start, up, at) && SUCCEEDED(SHCreateItemFromParsingName(at, NULL, &IID_IShellItem, (void**)&folder))) {
		d->lpVtbl->SetFolder(d, folder);
		folder->lpVtbl->Release(folder);
	}
	BOOL ok = FALSE;
	if (SUCCEEDED(d->lpVtbl->Show(d, g_wnd))) {
		IShellItem* it;
		if (SUCCEEDED(d->lpVtbl->GetResult(d, &it))) {
			PWSTR p;
			if (SUCCEEDED(it->lpVtbl->GetDisplayName(it, SIGDN_FILESYSPATH, &p))) { ok = PathCopy(path, MAX_PATH, p); CoTaskMemFree(p); }
			it->lpVtbl->Release(it);
		}
	}
	d->lpVtbl->Release(d);
	return ok;
}

// The folder page's "Free space: C: 120 GB, D: 850 GB" line: every fixed or removable drive
// that answers, in whole GB rounded down, "(not enough)" under the 2 GB the copy needs. --render shows made-up drives,
// so the pictures are the same on every PC and show no one's disks.
#define DEST_NEED_GB 2
static BOOL g_fakeDrives;

static void DriveSpaceText(wchar_t* out, size_t size)
{
	static const struct { const wchar_t* root; unsigned gb; } fake[] = { { L"C:\\", 120 }, { L"D:\\", 850 }, { L"E:\\", 1 } };
	wchar_t list[600] = L"";
	DWORD const mask = g_fakeDrives ? 0 : GetLogicalDrives();
	for (int i = 0; i < 26 + (g_fakeDrives ? 3 : 0); i++) {
		wchar_t root[4] = { (wchar_t)(L'A' + i % 26), L':', L'\\', 0 };
		ULONGLONG gb;
		if (g_fakeDrives) {
			if (i < 26) continue;
			wcscpy_s(root, 4, fake[i - 26].root);
			gb = fake[i - 26].gb;
		}
		else {
			ULARGE_INTEGER freeToUs;
			UINT const type = (mask >> i) & 1 ? GetDriveTypeW(root) : DRIVE_NO_ROOT_DIR;
			if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
			UINT const oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);   // an empty card reader: no "insert a disk" box
			BOOL const ok = GetDiskFreeSpaceExW(root, &freeToUs, NULL, NULL);
			SetErrorMode(oldMode);
			if (!ok) continue;
			gb = freeToUs.QuadPart >> 30;
		}
		wchar_t letter[3] = { root[0], L':', 0 }, num[24], item[80], marked[120];
		swprintf_s(num, 24, L"%llu", gb);
		TrF(item, 80, L"%s %s GB", letter, num);
		if (gb < DEST_NEED_GB) TrF(marked, 120, L"%s (not enough)", item);
		else wcscpy_s(marked, 120, item);
		if (list[0]) wcscat_s(list, 600, L", ");
		if (wcslen(list) + wcslen(marked) >= 599) break;
		wcscat_s(list, 600, marked);
	}
	if (list[0]) TrF(out, size, L"Free space: %s", list);
	else out[0] = 0;
}

static void MakeShortcut(REFKNOWNFOLDERID where, const wchar_t* dest)
{
	PWSTR folder;
	if (FAILED(SHGetKnownFolderPath(where, 0, NULL, &folder))) return;
	wchar_t lnk[MAX_PATH], target[MAX_PATH];
	BOOL fits = PathPrintf(lnk, MAX_PATH, L"%s\\Battle Lab.lnk", folder);
	CoTaskMemFree(folder);
	if (!fits || !PathPrintf(target, MAX_PATH, L"%s\\Battle Lab.exe", dest)) return;
	IShellLinkW* sl;
	if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void**)&sl))) return;
	sl->lpVtbl->SetPath(sl, target);
	sl->lpVtbl->SetWorkingDirectory(sl, dest);
	sl->lpVtbl->SetDescription(sl, Tr(L"Battle Lab: Yuri's Revenge"));
	sl->lpVtbl->SetIconLocation(sl, target, 0);   // the Battlelab icon embedded in Battle Lab.exe
	IPersistFile* pf;
	if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void**)&pf))) { pf->lpVtbl->Save(pf, lnk, TRUE); pf->lpVtbl->Release(pf); }
	sl->lpVtbl->Release(sl);
}

// ---------------------------------------------------------------- pages
typedef struct { int id, page; } member_t;
static const member_t k_members[] = {
	{ ID_GAMEPATH, P_GAME }, { ID_GAMEBROWSE, P_GAME }, { ID_GAMESTATUS, P_GAME },
	{ ID_DESTPATH, P_DEST }, { ID_DESTBROWSE, P_DEST }, { ID_DESTNOTE, P_DEST }, { ID_DESTDRIVES, P_DEST }, { ID_DESTHINT, P_DEST },
	{ ID_CLASSIC, P_CONTROLS }, { ID_BOTH, P_CONTROLS }, { ID_MODERN, P_CONTROLS },
	{ ID_CLASSICT, P_CONTROLS }, { ID_BOTHT, P_CONTROLS }, { ID_MODERNT, P_CONTROLS },
	{ ID_DESKTOP, P_SHORTCUTS }, { ID_STARTMENU, P_SHORTCUTS },
	{ ID_PROGRESS, P_INSTALL }, { ID_STEP, P_INSTALL }, { ID_PLAYNOW, P_DONE }, { ID_FWNOTE, P_DONE },
	{ ID_REPAIR, P_MAINT }, { ID_REPAIRT, P_MAINT }, { ID_UNINSTALL, P_MAINT }, { ID_UNINSTALLT, P_MAINT }, { ID_WIPE, P_MAINT },
};

static void ShowPage(int page);
static void Relabel(void);

// What the game page says under the folder box (why = what is wrong with it, "" = nothing picked yet).
static void GameStatus(const wchar_t* why)
{
	static const wchar_t* tips = TRN(L"How to find it:\n"
		L"•  Steam: in your Library, right-click Red Alert 2, then Manage > Browse local files.\n"
		L"•  Other copies: right-click the game's shortcut (desktop or Start menu), then Open file location.\n"
		L"Copy the folder's address from the top of that window and paste it in the box above.");
	static const wchar_t* tipsLinux = TRN(L"How to find it:\n"
		L"•  Steam: in your Library, right-click Red Alert 2, then Manage > Browse local files.\n"
		L"•  Other copies: open the game's folder in your file manager.\n"
		L"Copy the folder's address (it starts with /home/...) and paste it in the box above: Battle Lab finds it through Wine's Z: drive.");
	const wchar_t* tip = Tr(UnderWine() ? tipsLinux : tips);
	wchar_t text[1600];
	if (g_gameOk && g_gameClean[0]) {   // the first warning only, then the offer: the button needs the room below
		wchar_t clean[600];
		const wchar_t* end = wcsstr(g_gameNotes, L"\n\n");
		TrF(clean, 600, L"A clean Yuri's Revenge is also on this PC: %s. Battle Lab runs best on that one.", g_gameClean);
		_snwprintf_s(text, 1600, _TRUNCATE, L"%.*s\n\n%s", end ? (int)(end - g_gameNotes) : (int)wcslen(g_gameNotes), g_gameNotes, clean);
	}
	else if (g_gameOk && g_gameNotes[0]) _snwprintf_s(text, 1600, _TRUNCATE, L"%s", g_gameNotes);
	else if (g_gameOk) TrF(text, 1600, L"Found Yuri's Revenge here. Battle Lab only reads this folder: your game stays as it is.\n\n"
		L"Battle Lab will be in the same language as this game. To change it later, change the game's language in Steam, then run Setup again.");
	else {
		BOOL const how = g_notFound && !g_gameThere;
		_snwprintf_s(text, 1600, _TRUNCATE, L"%s%s%s", why, how && why[0] ? L"\n\n" : L"", how ? tip : L"");
	}
	SetWindowTextW(Ctl(ID_GAMESTATUS), text);
	ShowWindow(Ctl(ID_GAMECLEAN), g_page == P_GAME && g_gameOk && g_gameClean[0] ? SW_SHOW : SW_HIDE);
}

static void ValidateGame(void)
{
	wchar_t dir[MAX_PATH], why[600], exe[MAX_PATH];
	FieldPath(ID_GAMEPATH, dir);
	g_gameThere = dir[0] && PathPrintf(exe, MAX_PATH, L"%s\\gamemd.exe", dir) && GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES;
	g_gameNotes[0] = g_gameClean[0] = 0;
	g_gameOk = CheckGame(dir, why, 600);
	if (g_gameOk && g_gameModded) FindCleanGame(dir);
	GameStatus(g_notFound && !dir[0] ? L"" : why);
	EnableWindow(Ctl(ID_NEXT), g_gameOk);
	if (g_gameOk && LangPick(dir)) Relabel();   // from here on Setup speaks the game's language
}

static void ShowPage(int page)
{
	static const wchar_t* heads[P_COUNT] = {
		TRN(L"Welcome to Battle Lab"), TRN(L"Your Yuri's Revenge"), TRN(L"Where to put Battle Lab"), TRN(L"How do you like to play?"),
		TRN(L"Shortcuts"), TRN(L"Installing Battle Lab"), TRN(L"All set"), TRN(L"Battle Lab is installed"),
	};
	static const wchar_t* texts[P_COUNT] = {
		TRN(L"Battle Lab %s adds modern conveniences to Red Alert 2: Yuri's Revenge without changing how the game plays.\n\n"
		L"You need Yuri's Revenge already installed (Steam, EA app, Origin or CD). Battle Lab gets its own copy of the game "
		L"(about 2 GB), so your original game stays exactly as it is."),
		TRN(L"Setup looked for Yuri's Revenge on this PC. If the folder below is wrong or empty, press Browse and pick the folder "
		L"that has gamemd.exe in it."),
		TRN(L"Battle Lab goes in a new folder with its own copy of the game. You can keep the suggested place."),
		TRN(L"You can change each of these later in the game: Options > QoL Settings."),
		TRN(L"Where would you like to start Battle Lab from?"),
		L"",
		TRN(L"Installation complete. See you on the battlefield, commander."),
		L"",
	};
	g_page = page;
	wchar_t t[900];
	TrF(t, 900, texts[page], WIDEN(YRQOL_VERSION));
	if (page == P_MAINT) TrF(t, 900, L"In %s. What would you like to do?", g_inst);
	SetWindowTextW(Ctl(ID_HEAD), Tr(heads[page]));
	SetWindowTextW(Ctl(ID_TEXT), t);
	if (page == P_GAME && g_notFound)
		SetWindowTextW(Ctl(ID_TEXT), Tr(L"Setup couldn't find Yuri's Revenge on this PC. If it's installed, press Browse and pick its folder "
			L"(the one with gamemd.exe in it). If it isn't, install the game first (Steam, EA app, Origin or CD) and run Setup again."));
	if (page == P_GAME && g_mode == M_REPAIR)
		SetWindowTextW(Ctl(ID_TEXT), Tr(L"Repair copies missing game files again from your Yuri's Revenge, but setup can't find it where it was. "
			L"Press Browse and pick the folder that has gamemd.exe in it."));
	if (page == P_INSTALL && g_mode != M_INSTALL)
		SetWindowTextW(Ctl(ID_HEAD), g_mode != M_REPAIR ? Tr(L"Removing Battle Lab") : g_update ? Tr(L"Updating Battle Lab") : Tr(L"Repairing Battle Lab"));
	if (page == P_DONE && g_mode == M_REPAIR) {
		TrF(t, 900, g_update ? TRN(L"Battle Lab is updated to %s. Your settings, saved games and friends are as you left them.")
			: TRN(L"Battle Lab is repaired. Your settings, saved games and friends are as you left them."), WIDEN(YRQOL_VERSION));
		SetWindowTextW(Ctl(ID_TEXT), t);
	}
	if (page == P_DONE && g_mode == M_UNINSTALL) {
		SetWindowTextW(Ctl(ID_HEAD), Tr(L"Battle Lab was removed"));
		if (g_keptFiles && !g_keptSaves && g_keptPresets)
			TrF(t, 900, L"Your settings and key presets are still in %s, in case you come back. Delete that folder if you don't need them.", g_inst);
		else if (g_keptFiles && !g_keptSaves)
			TrF(t, 900, L"Your settings are still in %s, in case you come back. Delete that folder if you don't need them.", g_inst);
		else if (g_keptFiles)
			TrF(t, 900, L"Your saved games, screenshots, settings and key presets are still in %s, in case you come back. Delete that folder if you don't need them.", g_inst);
		else
			TrF(t, 900, L"Battle Lab and everything it kept are gone. Your own Yuri's Revenge is as it was.");
		SetWindowTextW(Ctl(ID_TEXT), t);
	}
	if (page == P_DEST) {   // read again each time: the player may have freed space on the way
		wchar_t drives[700];
		DriveSpaceText(drives, 700);
		SetWindowTextW(Ctl(ID_DESTDRIVES), drives);
	}
	BOOL const gone = g_mode == M_UNINSTALL;
	const wchar_t* fw = page != P_DONE || g_error[0] || g_fwResult == FWR_NONE ? L""
		: g_fwResult == FWR_OK ? (gone ? Tr(L"Its Windows Firewall rule is gone too.") : Tr(L"Windows Firewall lets friends reach your games."))
		: gone ? Tr(L"Its Windows Firewall rule is still there. You can delete it in Windows Defender Firewall, under Inbound Rules.")
		: Tr(L"Windows Firewall wasn't changed. If Windows asks the first time you play online, click Allow. To be asked by Setup again, run Repair.");
	if (page == P_DONE && !g_error[0] && !gone && g_warn[0]) {   // finished, but without something: the install step's WARN lines
		wchar_t note[1600];
		_snwprintf_s(note, 1600, _TRUNCATE, L"%s%s%s\n%s", fw, fw[0] ? L"\n\n" : L"", Tr(L"Not everything could be set up:"), g_warn);
		SetWindowTextW(Ctl(ID_FWNOTE), note);
	}
	else SetWindowTextW(Ctl(ID_FWNOTE), fw);
	for (int i = 0; i < (int)(sizeof k_members / sizeof k_members[0]); i++)
		ShowWindow(Ctl(k_members[i].id), k_members[i].page == page ? SW_SHOW : SW_HIDE);
	ShowWindow(Ctl(ID_GAMECLEAN), page == P_GAME && g_gameOk && g_gameClean[0] ? SW_SHOW : SW_HIDE);   // only with a clean game to offer
	// A fresh install that stopped (nothing installed) offers Back to the folder page
	BOOL const retry = page == P_DONE && g_mode == M_INSTALL && g_error[0] && !g_installed;
	ShowWindow(Ctl(ID_BACK), (page > P_WELCOME && page < P_INSTALL && g_mode == M_INSTALL) || (page == P_GAME && g_mode == M_REPAIR) || retry ? SW_SHOW : SW_HIDE);
	ShowWindow(Ctl(ID_CANCEL), page < P_INSTALL || page == P_MAINT ? SW_SHOW : SW_HIDE);
	BOOL uninstall = SendMessageW(Ctl(ID_UNINSTALL), BM_GETCHECK, 0, 0) == BST_CHECKED;
	SetWindowTextW(Ctl(ID_NEXT), page == P_SHORTCUTS ? Tr(L"Install") : page == P_DONE ? Tr(L"Finish")
		: page == P_MAINT ? (uninstall ? Tr(L"Uninstall") : Tr(L"Repair")) : page == P_GAME && g_mode == M_REPAIR ? Tr(L"Repair") : Tr(L"Next >"));
	ShowWindow(Ctl(ID_NEXT), page == P_INSTALL ? SW_HIDE : SW_SHOW);
	EnableWindow(Ctl(ID_NEXT), TRUE);
	if (page == P_MAINT) EnableWindow(Ctl(ID_WIPE), uninstall);
	if (page == P_DONE && g_mode != M_INSTALL) ShowWindow(Ctl(ID_PLAYNOW), g_mode == M_REPAIR && !g_error[0] ? SW_SHOW : SW_HIDE);
	if (page == P_GAME) ValidateGame();
	if (page == P_DONE && g_error[0]) {
		SetWindowTextW(Ctl(ID_HEAD), g_mode == M_REPAIR ? (g_update ? Tr(L"Battle Lab wasn't updated") : Tr(L"Battle Lab wasn't repaired")) : g_mode == M_UNINSTALL ? Tr(L"Battle Lab wasn't fully removed") : Tr(L"Battle Lab wasn't installed"));
		SetWindowTextW(Ctl(ID_TEXT), g_error);
		ShowWindow(Ctl(ID_PLAYNOW), SW_HIDE);
	}
	SetFocus(Ctl(ID_NEXT));
}

static void StartInstall(void)
{
	wchar_t game[MAX_PATH], dest[MAX_PATH], args[3 * MAX_PATH + 128];
	wchar_t qgame[MAX_PATH + 4], qdest[MAX_PATH + 4], qpay[MAX_PATH + 4];
	FieldPath(ID_GAMEPATH, game);
	FieldPath(ID_DESTPATH, dest);
	const wchar_t* running = CloseFirst(dest, FALSE);
	if (running) { MessageBoxW(g_wnd, running, TITLE, MB_ICONINFORMATION); return; }
	const wchar_t* preset = SendMessageW(Ctl(ID_CLASSIC), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"classic"
		: SendMessageW(Ctl(ID_MODERN), BM_GETCHECK, 0, 0) == BST_CHECKED ? L"modern" : L"hybrid";
	int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
	if (g_mode == M_REPAIR)
		swprintf_s(args, 3 * MAX_PATH + 128, L"--game \"%s\" --dest \"%s\" --payload \"%s\" --repair", ArgPath(game, qgame, MAX_PATH + 4),
			ArgPath(dest, qdest, MAX_PATH + 4), ArgPath(g_payload, qpay, MAX_PATH + 4));
	else
		swprintf_s(args, 3 * MAX_PATH + 128, L"--game \"%s\" --dest \"%s\" --payload \"%s\" --preset %s --screen %dx%d",
			ArgPath(game, qgame, MAX_PATH + 4), ArgPath(dest, qdest, MAX_PATH + 4), ArgPath(g_payload, qpay, MAX_PATH + 4), preset, w, h);
	HANDLE proc, out;
	g_warn[0] = 0;
	ShowPage(P_INSTALL);
	if (!RunPython(args, &proc, &out)) {
		TrF(g_error, 600, L"Setup couldn't start its install step. Try again, or download the installer again.");
		ShowPage(P_DONE);
		return;
	}
	g_installing = TRUE;
	job_t* job = (job_t*)malloc(sizeof *job);
	job->proc = proc;
	job->out = out;
	// not for an update: a player who said No would be asked again at each one (Repair asks again)
	wcscpy_s(job->firewall, MAX_PATH, g_update ? L"" : dest);
	CloseHandle(CreateThread(NULL, 0, ReadLines, job, 0, NULL));
}

static void StartUninstall(void)
{
	const wchar_t* running = CloseFirst(g_inst, TRUE);
	if (running) { MessageBoxW(g_wnd, running, TITLE, MB_ICONINFORMATION); return; }
	BOOL wipe = SendMessageW(Ctl(ID_WIPE), BM_GETCHECK, 0, 0) == BST_CHECKED;
	if (wipe && MessageBoxW(g_wnd, Tr(L"Also delete your saved games, settings, key presets and online identity? Your friends would have to add you again. This can't be undone."),
			TITLE, MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
		return;
	uninst_t* job = (uninst_t*)malloc(sizeof *job);
	wcscpy_s(job->dest, MAX_PATH, g_inst);
	job->wipe = wipe;
	g_mode = M_UNINSTALL;
	ShowPage(P_INSTALL);
	g_installing = TRUE;
	CloseHandle(CreateThread(NULL, 0, UninstallThread, job, 0, NULL));
}

// Maintenance page: Repair (straight to the copy when the game is still where it was) or Uninstall.
static void MaintenanceNext(void)
{
	if (SendMessageW(Ctl(ID_UNINSTALL), BM_GETCHECK, 0, 0) == BST_CHECKED) { StartUninstall(); return; }
	g_mode = M_REPAIR;
	SetWindowTextW(Ctl(ID_DESTPATH), g_inst);
	SetWindowTextW(Ctl(ID_GAMEPATH), g_instGame);
	wchar_t why[600], copy[MAX_PATH];
	g_fromCopy = FALSE;
	if (g_instGame[0] && CheckGame(g_instGame, why, 600)) StartInstall();
	// An update whose original game is gone (uninstalled, its drive unplugged) runs from Battle Lab's own copy of it,
	// so the player isn't left on a version friends can't join. The registered game folder stays the original's.
	else if (g_update && PathPrintf(copy, MAX_PATH, L"%s\\" GAME_DIR, g_inst) && CheckGame(copy, why, 600)) {
		g_fromCopy = TRUE;
		SetWindowTextW(Ctl(ID_GAMEPATH), copy);
		StartInstall();
	}
	else {
		wchar_t found[MAX_PATH] = L"";
		g_notFound = g_noDetect || !FindGame(found);
		if (!g_notFound) SetWindowTextW(Ctl(ID_GAMEPATH), found);
		ShowPage(P_GAME);
	}
}

static void OnLine(wchar_t* line)
{
	wchar_t buf[1024];
	if (wcsncmp(line, L"STEP ", 5) == 0) SetWindowTextW(Ctl(ID_STEP), TrLine(line + 5, buf, 1024));
	else if (wcsncmp(line, L"PROGRESS ", 9) == 0) {
		unsigned long long done = 0, total = 1;
		swscanf_s(line + 9, L"%llu %llu", &done, &total);
		SendMessageW(Ctl(ID_PROGRESS), PBM_SETPOS, total ? (WPARAM)(done * 1000 / total) : 0, 0);
	}
	else if (wcsncmp(line, L"ERROR ", 6) == 0) wcsncpy_s(g_error, 600, TrLine(line + 6, buf, 1024), _TRUNCATE);   // a long reason is cut, never a crash
	else if (wcsncmp(line, L"WARN ", 5) == 0) {   // the install finished without something: say what on the Done page
		const wchar_t* w = TrLine(line + 5, buf, 1024);
		if (!wcsstr(g_warn, w) && wcslen(g_warn) + wcslen(w) + 2 < sizeof g_warn / sizeof g_warn[0]) { wcscat_s(g_warn, 1000, w); wcscat_s(g_warn, 1000, L"\n"); }
	}
	else if (wcscmp(line, L"DONE") == 0) g_installed = TRUE;
	free(line);
}

static void Finish(void)
{
	wchar_t dest[MAX_PATH];
	FieldPath(ID_DESTPATH, dest);
	if (g_installed && SendMessageW(Ctl(ID_PLAYNOW), BM_GETCHECK, 0, 0) == BST_CHECKED) {
		wchar_t exe[MAX_PATH];
		if (PathPrintf(exe, MAX_PATH, L"%s\\Battle Lab.exe", dest)) ShellExecuteW(NULL, L"open", exe, NULL, dest, SW_SHOWNORMAL);
	}
	DestroyWindow(g_wnd);
}

// Every control keeps its id, class and behaviour from the plain wizard this was (tests and wizbot.py find them by
// id); only the place and the drawing are the launcher's. Coordinates are 96-DPI pixels of the 960 x 600 window.
// Texts the window paints itself (headings, descriptions, the progress bar) are real controls of no size: the code
// below sets and reads them as before, and PaintMain draws what they say.
static struct { int id, x, y, w, h; const wchar_t* text; } g_lay[48];   // text: in English
static int g_layN;

static HWND Add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id)
{
	HWND c = CreateWindowExW(0, cls, Tr(text), WS_CHILD | style, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)id, NULL, NULL);
	SendMessageW(c, WM_SETFONT, (WPARAM)g_fBody, TRUE);
	if (g_layN < 48) { g_lay[g_layN].id = id; g_lay[g_layN].x = x; g_lay[g_layN].y = y; g_lay[g_layN].w = w; g_lay[g_layN].h = h; g_lay[g_layN].text = text; g_layN++; }
	SkinPlace(c, x, y, w, h);
	return c;
}

// After the screen's scale changed: every control back to its place, with the new fonts.
static void Relayout(void)
{
	for (int i = 0; i < g_layN; i++) {
		SkinPlace(Ctl(g_lay[i].id), g_lay[i].x, g_lay[i].y, g_lay[i].w, g_lay[i].h);
		SendMessageW(Ctl(g_lay[i].id), WM_SETFONT, (WPARAM)g_fBody, TRUE);
	}
}

// The game page is up and the language changed: every text again, in its font.
static void Relabel(void)
{
	HWND focus = GetFocus();
	SkinFonts(NULL);
	Relayout();
	SetWindowTextW(g_wnd, TITLE);
	for (int i = 0; i < g_layN; i++) if (g_lay[i].text[0]) SetWindowTextW(Ctl(g_lay[i].id), Tr(g_lay[i].text));
	ShowPage(P_GAME);
	SetFocus(focus);
	RedrawWindow(g_wnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

enum { OPT_X = SCR_X, OPT_W = SCR_W, FIELD_Y = 214, FIELD_W = SCR_W - 142 };

static void Build(void)
{
	Add(L"STATIC", L"", WS_VISIBLE, 0, 0, 0, 0, ID_HEAD);
	Add(L"STATIC", L"", WS_VISIBLE, 0, 0, 0, 0, ID_TEXT);
	Add(L"EDIT", L"", ES_AUTOHSCROLL, SCR_X + 10, FIELD_Y + 9, FIELD_W - 20, 22, ID_GAMEPATH);
	Add(L"BUTTON", L"Browse...", BS_PUSHBUTTON, SCR_X + SCR_W - 130, FIELD_Y - 2, 130, 44, ID_GAMEBROWSE);
	Add(L"STATIC", L"", 0, 0, 0, 0, 0, ID_GAMESTATUS);
	Add(L"BUTTON", L"Use that one", BS_PUSHBUTTON, SCR_X, SCR_BOT - 44, 200, 44, ID_GAMECLEAN);
	Add(L"EDIT", L"", ES_AUTOHSCROLL, SCR_X + 10, FIELD_Y + 9, FIELD_W - 20, 22, ID_DESTPATH);
	Add(L"BUTTON", L"Browse...", BS_PUSHBUTTON, SCR_X + SCR_W - 130, FIELD_Y - 2, 130, 44, ID_DESTBROWSE);
	Add(L"STATIC", L"Needs about 2 GB of free space.", 0, 0, 0, 0, 0, ID_DESTNOTE);
	Add(L"STATIC", L"", 0, 0, 0, 0, 0, ID_DESTDRIVES);
	Add(L"STATIC", L"Battle Lab goes in its own folder inside the one you pick.", 0, 0, 0, 0, 0, ID_DESTHINT);
	Add(L"BUTTON", L"Classic", BS_AUTORADIOBUTTON | WS_GROUP, OPT_X, 190, OPT_W, 38, ID_CLASSIC);
	Add(L"STATIC", L"The original game's controls: no new mouse or keyboard behaviour (scrolling is smoother).", 0, 0, 0, 0, 0, ID_CLASSICT);
	Add(L"BUTTON", L"Hybrid (recommended)", BS_AUTORADIOBUTTON, OPT_X, 286, OPT_W, 38, ID_BOTH);
	Add(L"STATIC", L"The original keys, plus Shift-queued orders, middle-mouse scrolling, smarter double-clicks, a game clock and health bars on damaged units.", 0, 0, 0, 0, 0, ID_BOTHT);
	Add(L"BUTTON", L"Modern", BS_AUTORADIOBUTTON, OPT_X, 382, OPT_W, 38, ID_MODERN);
	Add(L"STATIC", L"Like newer strategy games: everything in Hybrid, plus build keys (Q W E R, then A S D F...), the control group bar and the on-screen readouts.", 0, 0, 0, 0, 0, ID_MODERNT);
	SendMessageW(Ctl(ID_BOTH), BM_SETCHECK, BST_CHECKED, 0);
	Add(L"BUTTON", L"A shortcut on the desktop", BS_AUTOCHECKBOX, OPT_X, 190, OPT_W, 44, ID_DESKTOP);
	Add(L"BUTTON", L"A shortcut in the Start menu", BS_AUTOCHECKBOX, OPT_X, 234, OPT_W, 44, ID_STARTMENU);
	SendMessageW(Ctl(ID_DESKTOP), BM_SETCHECK, BST_CHECKED, 0);
	SendMessageW(Ctl(ID_STARTMENU), BM_SETCHECK, BST_CHECKED, 0);
	Add(PROGRESS_CLASSW, L"", 0, 0, 0, 0, 0, ID_PROGRESS);
	SendMessageW(Ctl(ID_PROGRESS), PBM_SETRANGE32, 0, 1000);
	Add(L"STATIC", L"Starting...", 0, 0, 0, 0, 0, ID_STEP);
	Add(L"STATIC", L"", 0, 0, 0, 0, 0, ID_FWNOTE);
	Add(L"BUTTON", L"Play Battle Lab now", BS_AUTOCHECKBOX, OPT_X, 200, OPT_W, 44, ID_PLAYNOW);
	Add(L"BUTTON", L"Repair or update", BS_AUTORADIOBUTTON | WS_GROUP, OPT_X, 190, OPT_W, 38, ID_REPAIR);
	Add(L"STATIC", L"Puts back missing or broken files (and updates them to this version). Your settings, saved games and friends stay.", 0, 0, 0, 0, 0, ID_REPAIRT);
	Add(L"BUTTON", L"Uninstall", BS_AUTORADIOBUTTON, OPT_X, 286, OPT_W, 38, ID_UNINSTALL);
	Add(L"STATIC", L"Removes Battle Lab, its shortcuts and its entry in Settings > Apps. Everything in the Battle Lab folder goes, except your saved games, screenshots, settings and key presets. Your own Yuri's Revenge isn't touched.", 0, 0, 0, 0, 0, ID_UNINSTALLT);
	Add(L"BUTTON", L"Also delete my saved games, settings and online identity", BS_AUTOCHECKBOX, OPT_X + 32, 400, OPT_W - 32, 44, ID_WIPE);
	SendMessageW(Ctl(ID_REPAIR), BM_SETCHECK, BST_CHECKED, 0);
	SendMessageW(Ctl(ID_PLAYNOW), BM_SETCHECK, BST_CHECKED, 0);
	// The column on the right, where the launcher has Play: the step's own button, Back under it, Cancel at the foot.
	Add(L"BUTTON", L"Next >", WS_VISIBLE | BS_DEFPUSHBUTTON, SIDE_X, 55, SIDE_W, 86, ID_NEXT);
	Add(L"BUTTON", L"< Back", WS_VISIBLE | BS_PUSHBUTTON, SIDE_X, 149, SIDE_W, 44, ID_BACK);
	Add(L"BUTTON", L"Discord", WS_VISIBLE | BS_PUSHBUTTON, SIDE_X, 352, SIDE_W, 44, ID_DISCORD);   // the launcher's links, in its order
	Add(L"BUTTON", L"Website", WS_VISIBLE | BS_PUSHBUTTON, SIDE_X, 404, SIDE_W, 44, ID_WEB);
	Add(L"BUTTON", L"GitHub", WS_VISIBLE | BS_PUSHBUTTON, SIDE_X, 456, SIDE_W, 44, ID_GIT);
	Add(L"BUTTON", L"Cancel", WS_VISIBLE | BS_PUSHBUTTON, SIDE_X, 508, SIDE_W, 44, ID_CANCEL);
	Add(L"BUTTON", L"Minimise", WS_VISIBLE | BS_PUSHBUTTON, WIN_W - 92, 0, 46, 36, ID_MIN);
	Add(L"BUTTON", L"Close", WS_VISIBLE | BS_PUSHBUTTON, WIN_W - 46, 0, 46, 36, ID_XCLOSE);
	EnableWindow(Ctl(ID_WEB), _wcsnicmp(GEN_WEBSITE_URL, L"https://", 8) == 0);
	EnableWindow(Ctl(ID_GIT), _wcsnicmp(GEN_SOURCE_URL, L"https://", 8) == 0);
	EnableWindow(Ctl(ID_DISCORD), _wcsnicmp(GEN_DISCORD_URL, L"https://", 8) == 0);

	wchar_t game[MAX_PATH] = L"";
	g_notFound = g_noDetect || !FindGame(game);
	if (g_notFound) game[0] = 0;
	SetWindowTextW(Ctl(ID_GAMEPATH), game);
	PWSTR prof;
	wchar_t dest[MAX_PATH] = L"C:\\Games\\Battle Lab";
	if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Profile, 0, NULL, &prof))) {
		if (!PathPrintf(dest, MAX_PATH, L"%s\\Games\\Battle Lab", prof)) wcscpy_s(dest, MAX_PATH, L"C:\\Games\\Battle Lab");
		CoTaskMemFree(prof);
	}
	SetWindowTextW(Ctl(ID_DESTPATH), dest);
	if (g_inst[0]) {
		if (g_mode == M_UNINSTALL) { SendMessageW(Ctl(ID_REPAIR), BM_SETCHECK, BST_UNCHECKED, 0); SendMessageW(Ctl(ID_UNINSTALL), BM_SETCHECK, BST_CHECKED, 0); }
		BOOL uninstallNow = g_now && g_mode == M_UNINSTALL;
		g_mode = M_INSTALL;   // decided on the maintenance page
		ShowPage(P_MAINT);
		// The launcher already asked: carry on as if the player had pressed Repair / Uninstall on this page.
		if (uninstallNow && g_wipeArg) SendMessageW(Ctl(ID_WIPE), BM_SETCHECK, BST_CHECKED, 0);
		if (g_now) PostMessageW(g_wnd, WM_APP_NOW, 0, 0);
	} else
		ShowPage(P_WELCOME);
}

// ---------------------------------------------------------------- the launcher's look
static BOOL Shown(int id) { return (GetWindowLongW(Ctl(id), GWL_STYLE) & WS_VISIBLE) != 0; }

// The text of one of the no-size controls, drawn at its place on the screen (96-DPI numbers).
static int PageText(HDC dc, int id, HFONT f, COLORREF c, int x, int y, int w, int h)
{
	wchar_t t[1600];
	if (!Shown(id)) return 0;
	GetWindowTextW(Ctl(id), t, 1600);
	if (f == g_fBig) CharUpperW(t);
	return Txt(dc, f, c, f == g_fBig ? S(2) : 0, t, S(x), S(y), S(w), h ? S(h) : 0, DT_WORDBREAK);
}

// Everything but the buttons and the two text fields.
static void PaintMain(HDC dc)
{
	int top = g_page == P_WELCOME ? BODY_Y : SCR_Y;
	SkinChrome(dc);
	if (g_page == P_WELCOME) SkinWordmark(dc);
	PageText(dc, ID_HEAD, g_fBig, C_GOLD, SCR_X, top, SCR_W, 0);
	PageText(dc, ID_TEXT, g_fBody, C_TEXT, SCR_X, top + 46, SCR_W, SCR_BOT - top - 46);
	if (Shown(ID_GAMEPATH) || Shown(ID_DESTPATH)) Field(dc, S(SCR_X), S(FIELD_Y), S(FIELD_W), S(40));
	PageText(dc, ID_GAMESTATUS, g_fBody, g_gameOk ? C_GOLD : C_TEXT, SCR_X, FIELD_Y + 58, SCR_W,
		(Shown(ID_GAMECLEAN) ? SCR_BOT - 52 : SCR_BOT + 18) - FIELD_Y - 58);

	PageText(dc, ID_DESTHINT, g_fSmall, C_MUTED, SCR_X, FIELD_Y + 46, FIELD_W, 0);   // one line under the box
	PageText(dc, ID_DESTNOTE, g_fBody, C_MUTED, SCR_X, FIELD_Y + 72, SCR_W, 0);
	PageText(dc, ID_DESTDRIVES, g_fBody, C_MUTED, SCR_X, FIELD_Y + 154, SCR_W, 0);   // below a note of up to three lines
	PageText(dc, ID_FWNOTE, g_fBody, C_MUTED, SCR_X, 264, SCR_W, 0);
	PageText(dc, ID_CLASSICT, g_fSmall, C_MUTED, OPT_X + 32, 228, OPT_W - 32, 44);
	PageText(dc, ID_BOTHT, g_fSmall, C_MUTED, OPT_X + 32, 324, OPT_W - 32, 44);
	PageText(dc, ID_MODERNT, g_fSmall, C_MUTED, OPT_X + 32, 420, OPT_W - 32, 44);
	PageText(dc, ID_REPAIRT, g_fSmall, C_MUTED, OPT_X + 32, 228, OPT_W - 32, 44);
	PageText(dc, ID_UNINSTALLT, g_fSmall, C_MUTED, OPT_X + 32, 324, OPT_W - 32, 66);
	if (Shown(ID_PROGRESS)) Bar(dc, S(SCR_X), S(top + 60), S(SCR_W), S(20), (int)SendMessageW(Ctl(ID_PROGRESS), PBM_GETPOS, 0, 0) / 10);
	PageText(dc, ID_STEP, g_fBody, C_MUTED, SCR_X, top + 92, SCR_W, 0);
	SkinReadout(dc, Tr(L"VERSION"), GEN_VERSION, Tr(L"INSTALLED"), g_inst[0] ? Tr(L"YES") : Tr(L"NO"));
	wchar_t step[200];
	TrF(step, 200, L"Ready.");
	if (g_installing) GetWindowTextW(Ctl(ID_STEP), step, 200);
	SkinStatus(dc, step, FALSE);
}

// One of the buttons, drawn the launcher's way into rc of dc (winTop: rc's top in window coordinates).
static void DrawCtl(HDC dc, RECT rc, int id, UINT f, int winTop)
{
	wchar_t t[80], shown[80];
	int kind = K_STEEL, n = 0;
	GetWindowTextW(Ctl(id), t, 80);
	switch (id) {
	case ID_NEXT: kind = K_PLAY; break;
	case ID_CANCEL: kind = K_RED; f |= QB_LEFT; break;
	case ID_BACK: f |= QB_LEFT; break;
	case ID_WEB: case ID_GIT: f |= QB_LEFT | QB_EXT; break;
	case ID_DISCORD: f |= QB_LEFT | QB_EXT | QB_DISCORD; break;
	case ID_MIN: kind = K_TB; break;
	case ID_XCLOSE: kind = K_TB; f |= QB_CLOSE; break;
	case ID_CLASSIC: case ID_BOTH: case ID_MODERN: case ID_REPAIR: case ID_UNINSTALL: kind = K_RADIO; break;
	case ID_DESKTOP: case ID_STARTMENU: case ID_PLAYNOW: case ID_WIPE: kind = K_CHECK; break;
	}
	if (kind == K_RADIO || kind == K_CHECK) {
		if (SendMessageW(Ctl(id), BM_GETCHECK, 0, 0) == BST_CHECKED) f |= QB_CHECKED;
		SkinButton(dc, rc, kind, t, f, winTop);
		return;
	}
	// "Next >", "< Back", "Browse..." keep their names for the code and the tests; drawn as NEXT, BACK, BROWSE
	for (const wchar_t* c = t; *c && n < 79; c++) if (*c != L'<' && *c != L'>' && *c != L'.') shown[n++] = *c;
	while (n && shown[n - 1] == L' ') n--;
	shown[n] = 0;
	const wchar_t* text = shown[0] == L' ' ? shown + 1 : shown;
	CharUpperW(shown);
	if (id == ID_NEXT && g_page == P_WELCOME) text = Tr(L"INSTALL");
	if (id == ID_NEXT && g_page == P_DONE && Shown(ID_PLAYNOW) && SendMessageW(Ctl(ID_PLAYNOW), BM_GETCHECK, 0, 0) == BST_CHECKED) text = Tr(L"PLAY");
	if (id == ID_CANCEL && g_page == P_WELCOME) text = Tr(L"EXIT");
	SkinButton(dc, rc, kind, text, f, winTop);
}

// The no-size controls change from many places (and from the install step's lines): repaint when what they say,
// or the bar's position, is no longer what was painted.
static void SkinWatch(void)
{
	static unsigned last;
	static const int ids[] = { ID_HEAD, ID_TEXT, ID_GAMESTATUS, ID_DESTNOTE, ID_STEP };
	unsigned h = 2166136261u ^ (unsigned)g_page;
	for (int i = 0; i < 5; i++) {
		wchar_t t[720];
		int n = GetWindowTextW(Ctl(ids[i]), t, 720);
		for (int k = 0; k < n; k++) h = (h ^ t[k]) * 16777619u;
		h = (h ^ (unsigned)Shown(ids[i])) * 16777619u;
	}
	h = (h ^ (unsigned)SendMessageW(Ctl(ID_PROGRESS), PBM_GETPOS, 0, 0)) * 16777619u;
	h = (h ^ (unsigned)g_gameOk ^ ((unsigned)g_installing << 1)) * 16777619u;
	if (h != last) { last = h; InvalidateRect(g_wnd, NULL, FALSE); }
}

// Test switch --render DIR [SCALE%]: every page as a .bmp, drawn off screen (nothing is read from the screen).
static void DrawAll(HDC mem)
{
	PaintMain(mem);
	g_lintButtons = TRUE;
	for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
		wchar_t cls[16], t[MAX_PATH];
		RECT wr;
		int id = GetDlgCtrlID(c);
		if (!Shown(id)) continue;
		GetClassNameW(c, cls, 16);
		GetWindowRect(c, &wr);
		MapWindowPoints(NULL, g_wnd, (POINT*)&wr, 2);
		if (wr.right <= wr.left) continue;
		if (!_wcsicmp(cls, L"Button")) DrawCtl(mem, wr, id, IsWindowEnabled(c) ? 0 : QB_DISABLED, wr.top);
		else if (!_wcsicmp(cls, L"Edit")) { GetWindowTextW(c, t, MAX_PATH); Txt(mem, g_fBody, C_TEXT, 0, t, wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top, DT_SINGLELINE); }
	}
}

static void RenderAll(const wchar_t* dir)
{
	enum { V_FOUND = 1, V_WRONG, V_LINUX, V_REMOVE, V_FAILED, V_SAVES, V_SETTINGS, V_NOTE, V_WARN, V_MODDED, V_DISC };   // variants of a page
	static const struct { const wchar_t* name; int page, mode, variant; } k[] = {
		{ L"setup-welcome", P_WELCOME, M_INSTALL }, { L"setup-game", P_GAME, M_INSTALL }, { L"setup-dest", P_DEST, M_INSTALL },
		{ L"setup-controls", P_CONTROLS, M_INSTALL }, { L"setup-shortcuts", P_SHORTCUTS, M_INSTALL },
		{ L"setup-installing", P_INSTALL, M_INSTALL }, { L"setup-done", P_DONE, M_INSTALL }, { L"setup-maint", P_MAINT, M_INSTALL },
		{ L"setup-updating", P_INSTALL, M_REPAIR }, { L"setup-removed", P_DONE, M_UNINSTALL },
		{ L"setup-game-found", P_GAME, M_INSTALL, V_FOUND }, { L"setup-game-wrong", P_GAME, M_REPAIR, V_WRONG }, { L"setup-game-linux", P_GAME, M_INSTALL, V_LINUX },
		{ L"setup-dest-note", P_DEST, M_INSTALL, V_NOTE }, { L"setup-maint-remove", P_MAINT, M_INSTALL, V_REMOVE }, { L"setup-updated", P_DONE, M_REPAIR },
		{ L"setup-failed", P_DONE, M_INSTALL, V_FAILED }, { L"setup-removed-saves", P_DONE, M_UNINSTALL, V_SAVES },
		{ L"setup-removed-settings", P_DONE, M_UNINSTALL, V_SETTINGS }, { L"setup-done-warn", P_DONE, M_INSTALL, V_WARN },
		{ L"setup-game-modded", P_GAME, M_INSTALL, V_MODDED }, { L"setup-game-disc", P_GAME, M_REPAIR, V_DISC },
	};
	SkinLintStart(dir);
	g_fakeDrives = TRUE;
	wcscpy_s(g_inst, MAX_PATH, L"C:\\Users\\Player\\Games\\Battle Lab");
	for (int i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
		wchar_t path[MAX_PATH], buf[600];
		int v = k[i].variant;
		g_mode = k[i].mode;
		g_update = k[i].mode == M_REPAIR;
		g_installed = v != V_FAILED;
		g_fwResult = k[i].mode == M_INSTALL ? FWR_OK : FWR_NO;
		g_keptFiles = v == V_SAVES || v == V_SETTINGS;
		g_keptSaves = v == V_SAVES;
		g_error[0] = 0;
		g_warn[0] = 0;
		if (v == V_WARN) {   // the two longest warnings, as OnLine collects them
			_snwprintf_s(g_warn, 1000, _TRUNCATE, L"%s\n", TrLine(L"A game file (thememd.ini) wasn't found, so Battle Lab's changes to it are missing. Repair or reinstall the game, then run Repair in the launcher.", buf, 600));
			wcscat_s(g_warn, 1000, TrLine(L"Setup couldn't read the game's default keys. Battle Lab's default keys are added the next time you run Repair.", buf, 600));
			wcscat_s(g_warn, 1000, L"\n");
			wcscat_s(g_warn, 1000, TrLine(L"Restore Defaults on the Keyboard page won't work, because Setup couldn't read the game's default keys.", buf, 600));
			wcscat_s(g_warn, 1000, L"\n");
		}
		if (v == V_FAILED) TrF(g_error, 600, L"The install step stopped unexpectedly and nothing was installed. Run Setup again; if it stops again, download the installer again.");
		SendMessageW(Ctl(ID_REPAIR), BM_SETCHECK, v != V_REMOVE, 0);
		SendMessageW(Ctl(ID_UNINSTALL), BM_SETCHECK, v == V_REMOVE, 0);
		g_notFound = v != V_FOUND && v != V_MODDED;
		g_gameOk = FALSE;
		g_gameThere = FALSE;
		g_gameNotes[0] = g_gameClean[0] = 0;
		ShowPage(k[i].page);
		if (v == V_MODDED) {   // the three longest notes, a clean game found
			g_gameOk = TRUE;
			SetWindowTextW(Ctl(ID_GAMEPATH), L"C:\\Games\\Red Alert 2 Mods");
			_snwprintf_s(g_gameNotes, 1200, _TRUNCATE, L"%s\n\n", TrLine(L"Files of another mod are in your game folder (expandmd06.mix, expandmd07.mix, rulesmd.ini). Battle Lab leaves them out of its copy and uses the game's own files.", buf, 600));
			wcscat_s(g_gameNotes, 1200, TrLine(L"Some game files differ from the Steam / EA app release (ra2md.mix, multimd.mix). If the game doesn't start, use a clean install of the game.", buf, 600));
			wcscpy_s(g_gameClean, MAX_PATH, L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Command & Conquer Red Alert II");
			GameStatus(L"");
			EnableWindow(Ctl(ID_NEXT), TRUE);
		}
		if (v == V_FOUND) {
			g_gameOk = TRUE;
			SetWindowTextW(Ctl(ID_GAMEPATH), L"C:\\Games\\Red Alert 2");
			GameStatus(L"");
			EnableWindow(Ctl(ID_NEXT), TRUE);
		}
		if (v == V_WRONG || v == V_LINUX) {
			if (v == V_LINUX) { SetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", L"1"); SetEnvironmentVariableW(L"YRQOL_TEST_WINE", L"1"); }
			g_gameOk = FALSE;
			GameStatus(TrLine(L"That's Red Alert 2 without Yuri's Revenge. Pick the folder that has gamemd.exe (Yuri's Revenge).", buf, 600));
			SetEnvironmentVariableW(L"YRQOL_TEST_WINE", NULL);
		}
		if (v == V_DISC) {   // the longest reason install_apply.py check_game gives for a folder that has the game
			SetWindowTextW(Ctl(ID_GAMEPATH), L"C:\\Games\\Red Alert 2");
			g_gameThere = TRUE;   // after the path: setting it checks the folder
			GameStatus(TrLine(L"Some game files are missing there (multimd.mix, mapsmd03.mix, movmd03.mix). If you installed the game from CDs, copy them from the Yuri's Revenge disc into that folder. "
				L"Otherwise repair or reinstall the game. Then try again.", buf, 600));
		}
		if (v == V_NOTE) SetWindowTextW(Ctl(ID_DESTNOTE), Tr(L"That folder already has other things in it, so Battle Lab gets a folder of its own inside it. Press Next to go on."));
		if (k[i].page == P_INSTALL) {
			SendMessageW(Ctl(ID_PROGRESS), PBM_SETPOS, 460, 0);
			SetWindowTextW(Ctl(ID_STEP), TrLine(L"Copying your game", buf, 600));
		}
		swprintf_s(path, MAX_PATH, L"%s\\%s.bmp", dir, k[i].name);
		SkinRenderTo(path, DrawAll);
		if (v == V_FOUND || v == V_MODDED || v == V_DISC) SetWindowTextW(Ctl(ID_GAMEPATH), L"");
		if (v == V_MODDED) { g_gameNotes[0] = g_gameClean[0] = 0; ShowWindow(Ctl(ID_GAMECLEAN), SW_HIDE); }
	}
	SkinLintEnd();
}

// ---------------------------------------------------------------- window
static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg)
	{
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLORBTN: {
		// only seen where the buttons can't be custom drawn (no themes): plain controls on the screen's colour
		static HBRUSH screen;
		if (!screen) screen = CreateSolidBrush(C_SCREEN);
		SetTextColor((HDC)wp, C_TEXT);
		SetBkColor((HDC)wp, C_SCREEN);
		return (LRESULT)screen;
	}
	case WM_CTLCOLOREDIT: {
		static HBRUSH field;
		if (!field) field = CreateSolidBrush(C_FIELD);
		SetTextColor((HDC)wp, C_TEXT);
		SetBkColor((HDC)wp, C_FIELD);
		return (LRESULT)field;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		int w = S(WIN_W), h = S(WIN_H);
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
	case WM_NOTIFY: {
		// Every button (push, radio, check box) is the system's own control, drawn by us instead of the theme.
		NMCUSTOMDRAW* cd = (NMCUSTOMDRAW*)lp;
		wchar_t cls[16];
		if (cd->hdr.code != NM_CUSTOMDRAW || cd->dwDrawStage != CDDS_PREPAINT) break;
		GetClassNameW(cd->hdr.hwndFrom, cls, 16);
		if (_wcsicmp(cls, L"Button")) break;
		RECT wr, rc;
		GetWindowRect(cd->hdr.hwndFrom, &wr);
		MapWindowPoints(NULL, hwnd, (POINT*)&wr, 2);
		GetClientRect(cd->hdr.hwndFrom, &rc);
		BOOL keys = !(SendMessageW(hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
		UINT f = ((cd->uItemState & CDIS_HOT) ? QB_HOVER : 0) | ((cd->uItemState & CDIS_SELECTED) ? QB_DOWN : 0)
			| ((cd->uItemState & CDIS_DISABLED) || !IsWindowEnabled(cd->hdr.hwndFrom) ? QB_DISABLED : 0) | ((cd->uItemState & CDIS_FOCUS) && keys ? QB_FOCUS : 0);
		HDC mem = CreateCompatibleDC(cd->hdc);
		HBITMAP bmp = CreateCompatibleBitmap(cd->hdc, rc.right, rc.bottom);
		HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
		DrawCtl(mem, rc, (int)cd->hdr.idFrom, f, wr.top);
		BitBlt(cd->hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
		if (cd->hdr.idFrom == ID_NEXT) SetPropW(hwnd, L"BattleLabDrawn", (HANDLE)1);   // for the tests: our drawing ran
		SelectObject(mem, old);
		DeleteObject(bmp);
		DeleteDC(mem);
		return CDRF_SKIPDEFAULT;
	}
	case WM_NCHITTEST: {
		POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
		ScreenToClient(hwnd, &pt);
		if (pt.y < S(36) && pt.x < S(WIN_W - 92)) return HTCAPTION;   // drag by our own title bar
		break;
	}
	case 0x02E0: {   // WM_DPICHANGED: moved to a screen with another scale
		const RECT* to = (const RECT*)lp;
		g_dpi = HIWORD(wp);
		SkinFonts((HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
		SetWindowPos(hwnd, NULL, to->left, to->top, S(WIN_W), S(WIN_H), SWP_NOZORDER | SWP_NOACTIVATE);
		Relayout();
		InvalidateRect(hwnd, NULL, TRUE);
		return 0;
	}
	case WM_COMMAND:
		switch (LOWORD(wp))
		{
		case ID_NEXT:
			if (g_page == P_GAME) {   // a folder typed a moment ago
				KillTimer(hwnd, TIMER_VALIDATE);
				ValidateGame();
				if (!g_gameOk) break;
			}
			if (g_page == P_MAINT) MaintenanceNext();
			else if (g_page == P_GAME && g_mode == M_REPAIR) StartInstall();
			else if (g_page == P_SHORTCUTS) StartInstall();
			else if (g_page == P_DONE) Finish();
			else if (g_page == P_DEST) {
				wchar_t dest[MAX_PATH];
				FieldPath(ID_DESTPATH, dest);
				BOOL full = FullDest(dest);
				SetWindowTextW(Ctl(ID_DESTPATH), dest);   // the trimmed path is the one shown and installed to
				if (!dest[0]) { SetWindowTextW(Ctl(ID_DESTNOTE), Tr(L"Pick a folder for Battle Lab.")); break; }
				if (!full) { SetWindowTextW(Ctl(ID_DESTNOTE), Tr(L"Type the whole path, with its drive, such as C:\\Games\\Battle Lab.")); break; }
				// Battle Lab's own files sit a few folders deep inside it: leave them room under Windows' 260-character limit
				if (wcslen(dest) > DEST_MAX) { SetWindowTextW(Ctl(ID_DESTNOTE), DEST_TOO_LONG); break; }
				if (DestNeedsOwnFolder(dest)) {
					size_t n = wcslen(dest);
					while (n > 3 && dest[n - 1] == L'\\') dest[--n] = 0;
					wchar_t own[MAX_PATH];
					if (!PathPrintf(own, MAX_PATH, n && dest[n - 1] == L'\\' ? L"%sBattle Lab" : L"%s\\Battle Lab", dest) || wcslen(own) > DEST_MAX) {
						SetWindowTextW(Ctl(ID_DESTNOTE), DEST_TOO_LONG);
						break;
					}
					SetWindowTextW(Ctl(ID_DESTPATH), own);
					SetWindowTextW(Ctl(ID_DESTNOTE), Tr(L"That folder already has other things in it, so Battle Lab gets a folder of its own inside it. Press Next to go on."));
					break;
				}
				ShowPage(P_CONTROLS);
			}
			else ShowPage(g_page + 1);
			break;
		case ID_BACK:
			if (g_page == P_GAME && g_mode == M_REPAIR) { g_mode = M_INSTALL; ShowPage(P_MAINT); }
			else if (g_page == P_DONE && g_mode == M_INSTALL && g_error[0] && !g_installed) { g_error[0] = 0; ShowPage(P_DEST); }
			else if (g_page > P_WELCOME) ShowPage(g_page - 1);
			break;
		case ID_REPAIR: case ID_UNINSTALL:
			if (HIWORD(wp) == BN_CLICKED && g_page == P_MAINT) ShowPage(P_MAINT);   // button text, the Also-delete box
			break;
		case ID_CANCEL: DestroyWindow(hwnd); break;
		case ID_XCLOSE: SendMessageW(hwnd, WM_CLOSE, 0, 0); break;
		case ID_MIN: ShowWindow(hwnd, SW_MINIMIZE); break;
		case ID_WEB: ShellExecuteW(hwnd, L"open", GEN_WEBSITE_URL, NULL, NULL, SW_SHOWNORMAL); break;
		case ID_GIT: ShellExecuteW(hwnd, L"open", GEN_SOURCE_URL, NULL, NULL, SW_SHOWNORMAL); break;
		case ID_DISCORD: ShellExecuteW(hwnd, L"open", GEN_DISCORD_URL, NULL, NULL, SW_SHOWNORMAL); break;
		case ID_PLAYNOW: InvalidateRect(Ctl(ID_NEXT), NULL, FALSE); break;   // the big button reads PLAY or FINISH
		case ID_GAMEBROWSE: {
			wchar_t p[MAX_PATH], box[MAX_PATH];
			FieldPath(ID_GAMEPATH, box);
			if (BrowseFolder(Tr(L"Pick your Yuri's Revenge folder (the one with gamemd.exe)"), box, FALSE, p)) { SetWindowTextW(Ctl(ID_GAMEPATH), p); ValidateGame(); }
			break;
		}
		case ID_DESTBROWSE: {
			wchar_t p[MAX_PATH], box[MAX_PATH];
			FieldPath(ID_DESTPATH, box);
			if (BrowseFolder(Tr(L"Pick a folder for Battle Lab"), box, TRUE, p)) {
				wchar_t full[MAX_PATH];
				if (PathPrintf(full, MAX_PATH, L"%s\\Battle Lab", p)) SetWindowTextW(Ctl(ID_DESTPATH), full);
				else SetWindowTextW(Ctl(ID_DESTNOTE), DEST_TOO_LONG);
			}
			break;
		}
		case ID_GAMECLEAN: {
			wchar_t clean[MAX_PATH];
			wcscpy_s(clean, MAX_PATH, g_gameClean);
			SetWindowTextW(Ctl(ID_GAMEPATH), clean);
			ValidateGame();
			break;
		}
		case ID_GAMEPATH:
			if (HIWORD(wp) == EN_CHANGE && g_page == P_GAME) SetTimer(hwnd, TIMER_VALIDATE, 400, NULL);
			break;
		}
		return 0;
	case WM_TIMER:
		if (wp == TIMER_SKIN) { SkinWatch(); return 0; }
		if (wp == TIMER_VALIDATE) {
			KillTimer(hwnd, TIMER_VALIDATE);
			if (g_page == P_GAME) ValidateGame();
		}
		return 0;
	case WM_APP_LINE:
		OnLine((wchar_t*)lp);
		return 0;
	case WM_APP_NOW:
		if (g_page == P_MAINT) MaintenanceNext();
		return 0;
	case WM_APP_REGISTER: {   // the files are in place (an install, repair or update)
		wchar_t dest[MAX_PATH], game[MAX_PATH];
		FieldPath(ID_DESTPATH, dest);
		FieldPath(ID_GAMEPATH, game);
		if (g_mode == M_INSTALL && SendMessageW(Ctl(ID_DESKTOP), BM_GETCHECK, 0, 0) == BST_CHECKED) MakeShortcut(&FOLDERID_Desktop, dest);
		if (g_mode == M_INSTALL && SendMessageW(Ctl(ID_STARTMENU), BM_GETCHECK, 0, 0) == BST_CHECKED) MakeShortcut(&FOLDERID_Programs, dest);
		RegisterInstall(dest, g_fromCopy ? g_instGame : game);   // an update from the copy keeps the original's folder
		// Explorer caches icons by path, so an update that brings a new Battlelab icon kept showing the old one
		// on existing shortcuts and the Start menu. Tell the shell Battle Lab.exe changed, then flush the cache.
		wchar_t exe[MAX_PATH];
		if (PathPrintf(exe, MAX_PATH, L"%s\\Battle Lab.exe", dest)) SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, exe, NULL);
		SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
		return 0;
	}
	case WM_APP_ASK:
		SetWindowTextW(Ctl(ID_STEP), lp ? Tr(L"Last step: click Yes when Windows asks to remove the firewall rule.")
			: Tr(L"Last step: click Yes when Windows asks, so friends can reach your games."));
		RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
		if (GetForegroundWindow() != hwnd) {
			FLASHWINFO fi = { sizeof fi, hwnd, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0 };
			FlashWindowEx(&fi);
		}
		InterlockedExchange(&g_ask, ASK_SHOWN);
		return 0;
	case WM_APP_EXIT:
		g_installing = FALSE;
		if (g_mode == M_UNINSTALL) {
			if (wp && !g_error[0]) TrF(g_error, 600, L"The uninstall stopped unexpectedly. Run it again from Settings > Apps.");
		} else if (!(wp == 0 && g_installed) && !g_error[0]) {
			if (g_mode == M_REPAIR)   // an update or repair that stopped half way
				TrF(g_error, 600, L"The update stopped unexpectedly, so Battle Lab may be only partly updated. Run Repair from \"Repair or Uninstall.exe\" in your Battle Lab folder (or Settings > Apps) to finish it.");
			else
				TrF(g_error, 600, L"The install step stopped unexpectedly and nothing was installed. Run Setup again; if it stops again, download the installer again.");
		}
		ShowPage(P_DONE);
		return 0;
	case WM_CLOSE:
		if (g_installing && InterlockedCompareExchange(&g_ask, ASK_CLOSED, ASK_SHOWN) != ASK_SHOWN) return 0;   // the copy is running: wait for it
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		RemovePropW(hwnd, L"BattleLabDrawn");
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

// Our temp copy (g_selfDelete): a hidden cmd deletes it once this process has exited, then its folder when that is one
// of ours in %TEMP% (rmdir without /s: only ever an empty folder).
// cmd expands %NAME% even inside quotes: a path with % in it is never handed to it (the copy then stays in %TEMP%, a
// small leftover, rather than cmd deleting some other file).
static void SelfDeleteLater(void)
{
	if (g_self != INVALID_HANDLE_VALUE) { CloseHandle(g_self); g_self = INVALID_HANDLE_VALUE; }
	if (!g_selfDelete[0] || wcschr(g_selfDelete, L'%')) return;
	wchar_t sys[MAX_PATH], dir[MAX_PATH], rm[MAX_PATH + 16] = L"", cmd[3 * MAX_PATH + 128];
	GetSystemDirectoryW(sys, MAX_PATH);
	if (OurTempFolder(g_selfDelete, dir)) PathPrintf(rm, MAX_PATH + 16, L" & rmdir \"%s\"", dir);
	swprintf_s(cmd, 3 * MAX_PATH + 128, L"\"%s\\cmd.exe\" /c ping -n 3 127.0.0.1 >nul & del /f /q \"%s\"%s", sys, g_selfDelete, rm);
	STARTUPINFOW si = { sizeof si };
	PROCESS_INFORMATION pi;
	if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
}

// A setup that stops before its window (a refused update, a wrong copy): its temp copy goes too.
static int SetupStops(int code)
{
	SelfDeleteLater();
	return code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdLine, int show)
{
	(void)prev; (void)show;
	g_dpi = SkinDpiAware();
	// Inherited by the install step: if it ever crashes it ends at once, with no system crash window holding it open.
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
	InitCommonControlsEx(&icc);

	LangPick(L"");
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	BOOL ready = FALSE, maint = FALSE, fromTemp = FALSE;
	const wchar_t* renderDir = NULL;
	const wchar_t* wantHash = NULL;   // --sha256 HEX: what the launcher (or the maintenance copy's original) verified
	for (int i = 1; i < argc; i++) {
		if (wcscmp(argv[i], L"--sha256") == 0) wantHash = i + 1 < argc ? argv[i + 1] : L"";
		if (i + 1 < argc && wcscmp(argv[i], L"--payload-dir") == 0) { GetFullPathNameW(argv[i + 1], MAX_PATH, g_payload, NULL); ready = TRUE; }
		if (wcscmp(argv[i], L"--uninstall") == 0) { maint = TRUE; g_mode = M_UNINSTALL; }
		if (wcscmp(argv[i], L"--maintenance") == 0) maint = TRUE;
		if (wcscmp(argv[i], L"--from-temp") == 0) fromTemp = TRUE;
		if (wcscmp(argv[i], L"--no-detect") == 0) g_noDetect = TRUE;
		if (i + 1 < argc && wcscmp(argv[i], L"--render") == 0) {
			renderDir = argv[i + 1];
			ready = g_noDetect = TRUE;
			int scale = i + 2 < argc ? _wtoi(argv[i + 2]) : 100;
			g_dpi = 96 * (scale >= 50 && scale <= 400 ? scale : 100) / 100;
		}
		if (wcscmp(argv[i], L"--now") == 0) g_now = TRUE;
		if (wcscmp(argv[i], L"--update") == 0) { maint = TRUE; g_now = TRUE; g_update = TRUE; }
		if (wcscmp(argv[i], L"--wipe") == 0) g_wipeArg = TRUE;
		if (i + 1 < argc && wcscmp(argv[i], L"--dir") == 0) wcsncpy_s(g_dirArg, MAX_PATH, argv[i + 1], _TRUNCATE);
		if (i + 1 < argc && wcscmp(argv[i], L"--wait-pid") == 0) g_waitPid = wcstoul(argv[i + 1], NULL, 10);
		// Test switch (only under YRQOL_TEST_OFFSCREEN) --selftest-delete DIR: uninstall's file removal on DIR alone
		// (kept names stay), prints "DELETE failed=N kept=0|1 saves=0|1 foreign=0|1" and exits. Checks that folder links are not
		// followed and that a folder without Battle Lab's files is left alone. --selftest-dest DIR: "DEST own=0|1",
		// whether the folder step would give Battle Lab a folder of its own inside DIR.
		wchar_t off[4];
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-delete") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			BOOL foreign;
			int failed = RemoveInstallFiles(argv[i + 1], TRUE, NULL, &foreign);
			wchar_t line[80];
			swprintf_s(line, 80, L"DELETE failed=%d kept=%d saves=%d presets=%d foreign=%d", failed, g_keptFiles ? 1 : 0, g_keptSaves ? 1 : 0, g_keptPresets ? 1 : 0, foreign ? 1 : 0);
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-running DIR install|uninstall (test mode): "RUNNING <what Setup asks the player to close first>" or
		// "RUNNING none", the check StartInstall and StartUninstall make.
		if (i + 2 < argc && wcscmp(argv[i], L"--selftest-running") == 0 && TestMode()) {
			const wchar_t* t = CloseFirst(argv[i + 1], wcscmp(argv[i + 2], L"uninstall") == 0);
			wchar_t line[300];
			swprintf_s(line, 300, L"RUNNING %s", t ? t : L"none");
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-find-linux (test mode): "FIND <folder>" or "FIND none", the Linux Steam search alone.
		if (wcscmp(argv[i], L"--selftest-find-linux") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			wchar_t found[MAX_PATH], line[MAX_PATH + 8];
			swprintf_s(line, MAX_PATH + 8, L"FIND %s", FindLinuxSteam(found) ? found : L"none");
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-wine-menu (test mode): removes Wine's Linux menu entries as uninstall does after both shortcuts went,
		// prints "WINE removed=N".
		if (wcscmp(argv[i], L"--selftest-wine-menu") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			wchar_t line[40];
			swprintf_s(line, 40, L"WINE removed=%d", RemoveWineEntries(3));
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-reg-views (test mode): "VIEWS [<32-bit view>] [<64-bit view>]", HKLM's ProgramFilesDir read in each
		// registry view alone, as the game search reads its keys.
		if (wcscmp(argv[i], L"--selftest-reg-views") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			wchar_t a[MAX_PATH] = L"", b[MAX_PATH] = L"", line[2 * MAX_PATH + 16];
			const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
			if (!RegStringView(HKEY_LOCAL_MACHINE, key, L"ProgramFilesDir", a, MAX_PATH, KEY_WOW64_32KEY)) a[0] = 0;
			if (!RegStringView(HKEY_LOCAL_MACHINE, key, L"ProgramFilesDir", b, MAX_PATH, KEY_WOW64_64KEY)) b[0] = 0;
			swprintf_s(line, 2 * MAX_PATH + 16, L"VIEWS [%s] [%s]", a, b);
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-target REGISTERED DIR (test mode; DIR "" = no --dir): "TARGET ok|gone|other", what a repair, update or
		// uninstall started with --dir DIR does when the registry names REGISTERED.
		if (i + 2 < argc && wcscmp(argv[i], L"--selftest-target") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			int t = MaintTarget(argv[i + 1], InstallThere(argv[i + 1]), argv[i + 2]);
			Say(t == MT_OK ? L"TARGET ok" : t == MT_GONE ? L"TARGET gone" : L"TARGET other", MB_ICONINFORMATION);
			return 0;
		}
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-dest") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			Say(DestNeedsOwnFolder(argv[i + 1]) ? L"DEST own=1" : L"DEST own=0", MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-drives real|fake (test mode): "DRIVES <the folder page's free-space line>", this PC's drives or
		// --render's made-up ones.
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-drives") == 0 && TestMode()) {
			wchar_t drives[700], line[720];
			g_fakeDrives = wcscmp(argv[i + 1], L"fake") == 0;
			DriveSpaceText(drives, 700);
			swprintf_s(line, 720, L"DRIVES %s", drives);
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-firewall EXE (test mode): "FIREWALL allow=0|1 block=0|1 ours=0|1", the rules Setup sees for EXE (only looks).
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-firewall") == 0 && TestMode()) {
			wchar_t line[64];
			int f = FirewallLook(argv[i + 1]);
			if (f < 0) wcscpy_s(line, 64, L"FIREWALL unknown");
			else swprintf_s(line, 64, L"FIREWALL allow=%d block=%d ours=%d", !!(f & FW_ALLOW), !!(f & FW_BLOCK), !!(f & FW_OURS));
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-browse TEXT [up]: "BROWSE [<the folder the picker opens at>]".
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-browse") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			wchar_t at[MAX_PATH], line[MAX_PATH + 16];
			BrowseStart(argv[i + 1], i + 2 < argc && wcscmp(argv[i + 2], L"up") == 0, at);
			swprintf_s(line, MAX_PATH + 16, L"BROWSE [%s]", at);
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-fulldest TEXT (test mode): "FULL [<the folder Battle Lab would go into>]" or "FULL refused".
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-fulldest") == 0 && TestMode()) {
			wchar_t p[MAX_PATH], line[MAX_PATH + 16];
			wcsncpy_s(p, MAX_PATH, argv[i + 1], _TRUNCATE);
			TrimPath(p);
			if (FullDest(p)) swprintf_s(line, MAX_PATH + 16, L"FULL [%s]", p);
			else wcscpy_s(line, MAX_PATH + 16, L"FULL refused");
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
		// --selftest-path TEXT: "PATH [<TEXT as a folder box gives it>] ARGS <n>
		// [<--game's value>]", the trimmed path put on a command line as StartInstall does and parsed back.
		if (i + 1 < argc && wcscmp(argv[i], L"--selftest-path") == 0 && GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
			wchar_t p[MAX_PATH], q[MAX_PATH + 4], cl[2 * MAX_PATH + 64], line[3 * MAX_PATH + 64];
			wcsncpy_s(p, MAX_PATH, argv[i + 1], _TRUNCATE);
			TrimPath(p);
			swprintf_s(cl, 2 * MAX_PATH + 64, L"x --game \"%s\" --dest \"D:\\BL\"", ArgPath(p, q, MAX_PATH + 4));
			int n = 0;
			LPWSTR* av = CommandLineToArgvW(cl, &n);
			swprintf_s(line, 3 * MAX_PATH + 64, L"PATH [%s] ARGS %d [%s]", p, n, av && n > 2 ? av[2] : L"");
			if (av) LocalFree(av);
			Say(line, MB_ICONINFORMATION);
			return 0;
		}
	}
	(void)cmdLine;
	if (!maint) g_now = FALSE;   // --now only means something with --maintenance / --uninstall / --update
	wchar_t self[MAX_PATH];
	BOOL haveSelf = SelfPath(self);
	if (!haveSelf && !renderDir) {
		Say(Tr(L"Setup can't run from a folder with a path this long. Move it to a shorter folder (your Downloads folder, say) and run it again."), MB_ICONERROR);
		return 1;
	}
	// --from-temp is believed only for a file in one of our own folders right in %TEMP% (BattleLab-Update- /
	// BattleLabMaintenance- + 16 hex): started with it from anywhere else (the Battle Lab folder itself, say), the
	// setup behaves as without it, so it never deletes 'Repair or Uninstall.exe' at the end. Settled here, before the
	// first refusal, so a refused update (wrong checksum, wrong copy) removes its temp copy too.
	wchar_t tempDir[MAX_PATH];
	if (fromTemp && (!haveSelf || !OurTempFolder(self, tempDir))) fromTemp = FALSE;
	if (fromTemp) wcscpy_s(g_selfDelete, MAX_PATH, self);
	if (!renderDir) {
		// Before anything else, and before waiting for the launcher: this exe, opened with writers and renames locked
		// out until Setup ends, hashed through that handle. Everything later reads it through g_self, never by path. A
		// file swapped in at the path after the launcher let go (the checked one renamed away) fails the --sha256 check
		// here, so its packed files are never unpacked or run.
		g_self = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		BOOL hashed = g_self != INVALID_HANDLE_VALUE && Sha256File(g_self, g_selfHash);
		BYTE want[32];
		if (wantHash && (!ParseHex32(wantHash, want) || !hashed || memcmp(want, g_selfHash, 32) != 0)) {
			Say(Tr(L"This setup file isn't the one Battle Lab downloaded and checked: it was changed or replaced after the check, "
				L"so Setup stopped. Nothing was installed or changed.\n\nOpen Battle Lab and update again, or download the setup "
				L"again from the Battle Lab page."), MB_ICONERROR);
			return SetupStops(1);
		}
		if (!hashed && !ready) {
			Say(Tr(L"Setup couldn't read its own file (another program may be writing to it). Close that program and run Setup "
				L"again, or download the installer again."), MB_ICONERROR);
			return SetupStops(1);
		}
		if (!hashed && g_self != INVALID_HANDLE_VALUE) { CloseHandle(g_self); g_self = INVALID_HANDLE_VALUE; }   // --payload-dir only
	}
	if (g_waitPid) {
		// The launcher started us and is closing: it holds Battle Lab.exe open until it has gone.
		HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, g_waitPid);
		if (p) { WaitForSingleObject(p, 15000); CloseHandle(p); }
	}
	if (!renderDir && ReadInstall()) LangPick(g_inst);
	int target = maint && !renderDir ? MaintTarget(g_inst, g_inst[0] != 0, g_dirArg) : MT_OK;
	if (maint && target == MT_GONE) {
		MessageBoxW(NULL, Tr(L"Battle Lab isn't installed any more, so there is nothing to repair or remove."), TITLE, MB_ICONINFORMATION);
		UnregisterInstall();   // a leftover Settings > Apps entry
		return SetupStops(0);
	}
	if (maint && target == MT_OTHER) {
		// a copy other than the registered one: never touch the registered install, nor unregister it
		wchar_t reg[MAX_PATH] = L"", t[3 * MAX_PATH + 600];
		DWORD rn = sizeof reg;
		if (RegGetValueW(HKEY_CURRENT_USER, REG_KEY, L"InstallLocation", RRF_RT_REG_SZ, NULL, reg, &rn) != ERROR_SUCCESS) reg[0] = 0;
		const wchar_t* what = g_update ? Tr(L"To update this copy, download Battle Lab Setup from the Battle Lab page and install it into this folder.")
			: g_mode == M_UNINSTALL ? Tr(L"To remove this copy, delete its folder (its saved games and settings are inside it).")
			: Tr(L"To repair this copy, download Battle Lab Setup from the Battle Lab page and install it into this folder.");
		if (g_inst[0])
			TrF(t, 3 * MAX_PATH + 600, L"This copy of Battle Lab (in %s) isn't the one Battle Lab Setup installed, which is in %s. "
				L"Setup only repairs, updates or removes the installed copy, so nothing was changed in either folder.\n\n%s", g_dirArg, g_inst, what);
		else if (reg[0])
			TrF(t, 3 * MAX_PATH + 600, L"This copy of Battle Lab (in %s) isn't the one Battle Lab Setup installed (in %s, a folder that isn't there any more), "
				L"so nothing was changed.\n\n%s", g_dirArg, reg, what);
		else
			TrF(t, 3 * MAX_PATH + 600, L"This copy of Battle Lab (in %s) isn't the one Battle Lab Setup installed, so nothing was changed.\n\n%s", g_dirArg, what);
		MessageBoxW(NULL, t, TITLE, MB_ICONINFORMATION);
		return SetupStops(0);
	}
	// Run from inside the Battle Lab folder: carry on from a temp copy, so the folder (and this file) can be replaced or
	// removed. The copy is written from g_self (the bytes hashed above) as %TEMP%\BattleLabMaintenance-<random>\Repair or
	// Uninstall.exe, in a folder made new that only this user can open, held open with writers locked out until it has
	// started, and told this file's checksum (--sha256): it checks its own file against it like a launcher's update.
	size_t instLen = wcslen(g_inst);
	if (!fromTemp && instLen && !_wcsnicmp(self, g_inst, instLen) && self[instLen] == L'\\' && g_self != INVALID_HANDLE_VALUE) {
		wchar_t tmp[MAX_PATH], rnd[17], dir[MAX_PATH], copy[MAX_PATH], hex[65], cmd[3 * MAX_PATH + 170], dirq[MAX_PATH + 8];
		DWORD tn = GetTempPathW(MAX_PATH, tmp);
		if (tn && tn < MAX_PATH - 80 && RandomHex16(rnd)) {
			if (PathPrintf(dir, MAX_PATH, L"%s" MAINT_DIR L"%s", tmp, rnd) && PathPrintf(copy, MAX_PATH, L"%s\\" MAINT_EXE, dir) && MakePrivateDir(dir)) {
				HANDLE held = CopySelf(copy, CREATE_NEW) ? CreateFileW(copy, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
				BOOL started = FALSE;
				if (held != INVALID_HANDLE_VALUE) {
					HexOf32(g_selfHash, hex);
					swprintf_s(cmd, 3 * MAX_PATH + 170, L"\"%s\" %s%s%s%s --from-temp --sha256 %s%s%s%s", copy, g_mode == M_UNINSTALL ? L"--uninstall" : L"--maintenance",
						g_now ? L" --now" : L"", g_wipeArg ? L" --wipe" : L"", g_update ? L" --update" : L"", hex,
						g_dirArg[0] ? L" --dir \"" : L"", ArgPath(g_dirArg, dirq, MAX_PATH + 8), g_dirArg[0] ? L"\"" : L"");
					STARTUPINFOW si = { sizeof si };
					PROCESS_INFORMATION pi;
					started = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
					if (started) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
					CloseHandle(held);
				}
				if (started) return 0;
				DeleteFileW(copy);
				RemoveDirectoryW(dir);
			}
		}
	}
	if (!ready) {
		int u = UnpackPayload();
		if (u == UNPACK_FOLDER) {
			wchar_t tmp[MAX_PATH] = L"", t[MAX_PATH + 400];
			GetTempPathW(MAX_PATH, tmp);
			TrF(t, MAX_PATH + 400, L"Setup needs a new folder of its own in %s to unpack its files, and couldn't make one "
				L"(a folder of that name may be there already). Nothing was installed or changed. Run Setup again.", tmp);
			Say(t, MB_ICONERROR);
			return SetupStops(1);
		}
		if (u != UNPACK_OK) {
			Say(Tr(L"This installer file is damaged or incomplete. Download it again."), MB_ICONERROR);
			return SetupStops(1);
		}
	}

	WNDCLASSEXW wc = { sizeof wc };
	wc.style = CS_DROPSHADOW;
	wc.lpfnWndProc = Proc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	// The Battlelab icon (build-installer.ps1 embeds it): the big one for Alt+Tab, a real 16 px one for the taskbar.
	wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
	wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
	wc.lpszClassName = L"BattleLabSetup";
	RegisterClassExW(&wc);
	// The launcher's window (mod/launcher/skin.h): 960 x 600 at 96 DPI, no system frame, scaled to the screen it is on.
	g_wnd = CreateWindowExW(0, L"BattleLabSetup", TITLE, WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
		0, 0, S(WIN_W), S(WIN_H), NULL, NULL, inst, NULL);
	if (!renderDir) g_dpi = SkinWindowDpi(g_wnd, g_dpi);
	SkinCentre(g_wnd);
	SkinFonts(inst);
	Build();
	if (renderDir) { RenderAll(renderDir); return 0; }
	SetTimer(g_wnd, TIMER_SKIN, 100, NULL);
	SkinShowWhole(g_wnd, SW_SHOW);
	MSG m;
	while (GetMessageW(&m, NULL, 0, 0)) {
		if (!IsDialogMessageW(g_wnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
	}
	if (g_tempDir[0]) DeleteTree(g_tempDir);
	CoUninitialize();
	if (g_self != INVALID_HANDLE_VALUE) { CloseHandle(g_self); g_self = INVALID_HANDLE_VALUE; }
	SelfDeleteLater();
	return 0;
}
