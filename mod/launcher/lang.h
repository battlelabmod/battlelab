// The launcher's and the setup's texts in the game's languages. The English text in the code is the key, as in the mod's
// menus: mod/lang/launcher/<code>.json holds one language, scripts/launcher-lang.py turns them into launcher_lang.h
// (skin-gen.ps1). No translation: the English text.
//   Tr(L"text")                  the text in the language picked
//   TrF(out, size, L"%s is out", ...)   a sentence with parts in it, printed to out; cut when it doesn't fit, never a stop
//   TrFit(out, size, L"\"%s\" is in", line, name)   the same for the status bar: a long name is cut short (launcher.c)
//   TRN(L"text")                 marks a text in a table; whoever shows it calls Tr
#pragma once
#include <windows.h>
#include <wchar.h>
#include "safefile.h"
#include "launcher_lang.h"

#define TRN(s) s

static const LangTable* g_lang;   // NULL: English

static const wchar_t* Tr(const wchar_t* english)
{
	for (unsigned i = 0; g_lang && i < g_lang->Count; i++)
		if (wcscmp(g_lang->Lines[i].English, english) == 0) return g_lang->Lines[i].Text;
	return english;
}

static void TrF(wchar_t* out, size_t size, const wchar_t* english, ...)
{
	va_list a;
	va_start(a, english);
	_vsnwprintf_s(out, size, _TRUNCATE, Tr(english), a);
	va_end(a);
}

// A line of the install step (install_apply.py writes English): a text of the table, or one with a single %s in it, which
// keeps what the line has there.
static const wchar_t* TrLine(const wchar_t* line, wchar_t* buf, size_t size)
{
	size_t n = wcslen(line);
	for (unsigned i = 0; g_lang && i < g_lang->Count; i++) {
		const wchar_t* en = g_lang->Lines[i].English;
		const wchar_t* part = wcsstr(en, L"%s");
		if (!part) { if (wcscmp(en, line) == 0) return g_lang->Lines[i].Text; continue; }
		size_t head = part - en, tail = wcslen(part + 2);
		if (!head || n < head + tail || wcsstr(part + 2, L"%") || wcsncmp(line, en, head) != 0 || wcscmp(line + n - tail, part + 2) != 0) continue;
		const wchar_t* tr = g_lang->Lines[i].Text;
		const wchar_t* at = wcsstr(tr, L"%s");   // launcher-lang.py check: it has one too
		if (!at) continue;
		_snwprintf_s(buf, size, _TRUNCATE, L"%.*s%.*s%s", (int)(at - tr), tr, (int)(n - head - tail), line + head, at + 2);
		return buf;
	}
	return line;
}

// The language number in the game's string table, -1 = not found: the number the mod's menus go by too (Lang.cpp,
// StringTable::Language). ra2md.csf is loose in the folder, or in langmd.mix, whose index is plain.
static int GameLanguage(const wchar_t* dir)
{
	wchar_t p[MAX_PATH];
	DWORD csf[6] = { 0 }, n = 0, off = 0;
	HANDLE f = PathPrintf(p, MAX_PATH, L"%s\\ra2md.csf", dir) ? CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
	if (f == INVALID_HANDLE_VALUE && PathPrintf(p, MAX_PATH, L"%s\\langmd.mix", dir)) {
		BYTE head[10], entry[12];   // flags (0x20000 = encrypted index), number of files, size; per file its id, place and size
		f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		if (f != INVALID_HANDLE_VALUE && ReadFile(f, head, 10, &n, NULL) && n == 10 && !head[0] && !head[1] && !(head[2] & 2)) {
			int count = head[4] | head[5] << 8;
			for (int i = 0; i < count && !off && ReadFile(f, entry, 12, &n, NULL) && n == 12; i++)
				if (*(DWORD UNALIGNED*)entry == 0xBD835079) off = 10 + count * 12 + *(DWORD UNALIGNED*)(entry + 4);   // mix.py mix_id('ra2md.csf')
		}
		if (f != INVALID_HANDLE_VALUE && (!off || SetFilePointer(f, off, NULL, FILE_BEGIN) != off)) { CloseHandle(f); f = INVALID_HANDLE_VALUE; }
	}
	if (f == INVALID_HANDLE_VALUE) return -1;
	BOOL ok = ReadFile(f, csf, sizeof csf, &n, NULL) && n == sizeof csf && csf[0] == 0x43534620;   // " FSC"
	CloseHandle(f);
	return ok ? (int)csf[5] : -1;
}

// Picks the language of the game in dir (the folder itself or its Game folder); with no game there, Windows' own display
// language. A language there is no text for = English. TRUE when it changed. YRQOL_TEST_LANG=de|fr|ko|zh|en is for the tests and
// --render; RA2MD.INI [QoL] MenuLanguage overrides it as it does for the mod's menus.
static BOOL LangPick(const wchar_t* dir)
{
	const LangTable* was = g_lang;
	wchar_t code[8] = L"", p[MAX_PATH];
	int csf = -1;
	DWORD n = GetEnvironmentVariableW(L"YRQOL_TEST_LANG", code, 8);
	if (n >= 8) code[0] = 0;
	if (!code[0] && dir[0]) {
		static const wchar_t* where[] = { L"%s", L"%s\\Game" };
		for (int i = 0; i < 2 && csf < 0 && !code[0]; i++) {
			wchar_t ini[MAX_PATH];
			if (!PathPrintf(p, MAX_PATH, where[i], dir)) continue;
			csf = GameLanguage(p);
			if (csf >= 0 && PathPrintf(ini, MAX_PATH, L"%s\\RA2MD.INI", p)) GetPrivateProfileStringW(L"QoL", L"MenuLanguage", L"", code, 8, ini);
		}
	}
	if (!code[0] && csf < 0) {
		WORD win = PRIMARYLANGID(GetUserDefaultUILanguage());
		// Simplified Chinese Windows too: the game has no Simplified text, and Traditional is readable
		wcscpy_s(code, 8, win == LANG_GERMAN ? L"de" : win == LANG_FRENCH ? L"fr" : win == LANG_KOREAN ? L"ko" : win == LANG_CHINESE ? L"zh" : L"en");
	}
	g_lang = NULL;
	for (int i = 0; i < (int)(sizeof LangTables / sizeof LangTables[0]); i++) {
		const char* c = LangTables[i].Code;
		if (code[0] ? towlower(code[0]) == c[0] && towlower(code[1]) == c[1] && !code[2] : csf == LangTables[i].Csf) g_lang = &LangTables[i];
	}
	return g_lang != was;
}

static BOOL LangIs(const char* code) { return g_lang && strcmp(g_lang->Code, code) == 0; }
