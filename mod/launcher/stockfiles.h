// The top-level files of Yuri's Revenge 1.001 as Steam and the EA app sell it: the same
// table as scripts/mix.py STOCK_FILES (scripts/test-installer.py checks they agree). Required: the game doesn't start
// without it. Size: the same in every Steam language edition; 0 where it differs by language (text, voices, films).
#pragma once
#include <windows.h>
#include <wchar.h>

typedef struct { const wchar_t* Name; BOOL Required; LONGLONG Size; } StockFile;
static const StockFile k_stock[] = {
	{ L"ra2.mix", TRUE, 281888480 }, { L"ra2md.mix", TRUE, 204527696 },
	{ L"language.mix", TRUE, 0 }, { L"langmd.mix", TRUE, 0 },
	{ L"multi.mix", FALSE, 18666588 }, { L"multimd.mix", TRUE, 31264268 },
	{ L"maps01.mix", FALSE, 3823604 }, { L"maps02.mix", FALSE, 3170324 }, { L"mapsmd03.mix", TRUE, 4419780 },
	{ L"expandmd01.mix", TRUE, 4813968 },
	{ L"theme.mix", FALSE, 76862662 }, { L"thememd.mix", FALSE, 46859102 }, { L"wdt.mix", FALSE, 6181704 },
	{ L"movies01.mix", FALSE, 0 }, { L"movies02.mix", FALSE, 0 }, { L"movmd03.mix", TRUE, 0 },
	{ L"binkw32.dll", TRUE, 286208 }, { L"blowfish.dll", FALSE, 225331 },
};
#define STOCK_COUNT ((int)(sizeof k_stock / sizeof k_stock[0]))

// What a folder lacks or has on top of the stock game, as comma lists of names (each "" when nothing):
// needs = missing required, other = missing optional, extra = .mix files that aren't the stock game's, differs = a size
// that isn't the stock one. FALSE when the folder can't be read.
typedef struct { wchar_t needs[300], other[300], extra[300], differs[300]; } StockReport;

static void StockAdd(wchar_t* list, const wchar_t* name)
{
	if (wcslen(list) + wcslen(name) + 3 >= 300) return;   // a long list is cut, never a stop
	if (list[0]) wcscat_s(list, 300, L", ");
	wcscat_s(list, 300, name);
}

static BOOL StockCheck(const wchar_t* dir, StockReport* r)
{
	wchar_t pat[MAX_PATH + 4];
	ZeroMemory(r, sizeof *r);
	BOOL have[STOCK_COUNT] = { 0 };
	if (!dir[0] || _snwprintf_s(pat, MAX_PATH + 4, _TRUNCATE, L"%s\\*", dir) < 0) return FALSE;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		LONGLONG size = ((LONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
		BOOL stock = FALSE;
		for (int i = 0; i < STOCK_COUNT; i++)
			if (_wcsicmp(fd.cFileName, k_stock[i].Name) == 0) {
				stock = have[i] = TRUE;
				if (k_stock[i].Size && size != k_stock[i].Size) StockAdd(r->differs, fd.cFileName);
			}
		size_t n = wcslen(fd.cFileName);
		if (!stock && n > 4 && _wcsicmp(fd.cFileName + n - 4, L".mix") == 0) StockAdd(r->extra, fd.cFileName);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	for (int i = 0; i < STOCK_COUNT; i++)
		if (!have[i]) StockAdd(k_stock[i].Required ? r->needs : r->other, k_stock[i].Name);
	return TRUE;
}
