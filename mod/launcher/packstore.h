// Battle Lab: where a player's terrain packs are kept, and in which order.
//
// A terrain pack is one or more .mix files that belong together (Terrain Expansion 2.02a is one file, the changed "TX2" two). The player
// brings them, or gets the host's from the host in a room (mod/engine/net/packxfer.c); Battle Lab ships and hosts none.
//
//   Custom Maps\expandmd06.mix                 Terrain Expansion 2.02a, where it has always been (terrainpack.h; the game opens it there)
//   Custom Maps\Terrain Packs\<id>\*.mix        every other pack, its files under their own names. <id> = the pack's identity, 64 hex letters
//   Custom Maps\Terrain Packs\order.txt         the player's order, one id a line, the one to use first on top; "2.02a" for the one above
//
// A pack's identity is the SHA-256 over its files, in the order the game reads them (the name that sorts last wins, as expandmd07.mix over
// expandmd06.mix): for each, its name in small letters, a NUL, then the SHA-256 of its bytes. Two players with the same files have the
// same id, whatever the files' dates or the folder they came from. Rooms will match packs by it.
//
// A pack in the order that isn't there any more is left out; one that is there but not in the order comes after the others, by id.
// Plain C, Win32 only, so that the game (Phobos) and the net layer can read the same folder later.
//
//   packstore_dir(game, out)                      the store's folder, FALSE when the path is too long
//   packstore_id(paths, count, id)                a set of files' id, FALSE when one can't be read (or two have the same name)
//   packstore_list(game, classic, ids, max)       the packs in the player's order ("2.02a" among them when classic), the count
//   packstore_save(game, classic, first, last)    writes the order, with first on top and last at the end (either may be NULL);
//                                                 FALSE when it couldn't be written
//   packstore_name(folder, id, out, size)         a pack's name for the player: TRUE = one Battle Lab knows, FALSE = its files' names
#ifndef BATTLELAB_PACKSTORE_H
#define BATTLELAB_PACKSTORE_H

#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#pragma comment(lib, "bcrypt.lib")

#define PACKSTORE_FOLDER L"Terrain Packs"
#define PACKSTORE_CLASSIC L"2.02a"
#define PACKSTORE_MAX 32      // packs kept; more aren't listed
#define PACKSTORE_FILES 8     // files in one pack (packread.h's PR_MAX_FILES)
#define PACKSTORE_ID 65       // 64 hex letters and the NUL

typedef wchar_t packstore_id_t[PACKSTORE_ID];

static BOOL packstore_dir(const wchar_t* game, wchar_t out[MAX_PATH])
{
	int n = _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%sCustom Maps\\%s\\", game, PACKSTORE_FOLDER);
	return n > 0;
}

static BOOL packstore_is_id(const wchar_t* s)
{
	int i;
	for (i = 0; i < 64; i++) if (!iswxdigit(s[i]) || iswupper(s[i])) return FALSE;
	return s[64] == 0;
}

// The SHA-256 of a whole file, read in steps.
static BOOL packstore_file_sha(const wchar_t* path, unsigned char out[32])
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	BOOL ok = FALSE;
	const DWORD step = 1 << 20;
	unsigned char* buf;
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
	if (f == INVALID_HANDLE_VALUE) return FALSE;
	buf = (unsigned char*)malloc(step);
	if (buf && BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0) {
		if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
			DWORD got = 0;
			BOOL read;
			ok = TRUE;
			while ((read = ReadFile(f, buf, step, &got, NULL)) != FALSE && got) if (BCryptHashData(h, buf, got, 0) < 0) { ok = FALSE; break; }
			ok = ok && read && BCryptFinishHash(h, out, 32, 0) >= 0;
			BCryptDestroyHash(h);
		}
		BCryptCloseAlgorithmProvider(alg, 0);
	}
	free(buf);
	CloseHandle(f);
	return ok;
}

static const wchar_t* packstore_base(const wchar_t* path)
{
	const wchar_t* b = path;
	const wchar_t* p;
	for (p = path; *p; p++) if (*p == L'\\' || *p == L'/') b = p + 1;
	return b;
}

// Packs whose names Battle Lab knows, by id; any other is named by its files. folder: with or without the \\ at its end, or NULL.
static BOOL packstore_name(const wchar_t* folder, const wchar_t* id, wchar_t* out, size_t size)
{
	static const struct { const wchar_t* id; const wchar_t* name; } known[] = {
		{ L"3a4f3f1e10489ef978fbb209a8d85cac4e1548a87d54075dd3ae3a46ddc5797a", L"Terrain Expansion TX2" },
	};
	wchar_t pattern[MAX_PATH];
	WIN32_FIND_DATAW fd;
	HANDLE h;
	size_t i, n;
	out[0] = 0;
	for (i = 0; i < sizeof known / sizeof *known; i++)
		if (!wcscmp(id, known[i].id)) { wcsncpy_s(out, size, known[i].name, _TRUNCATE); return TRUE; }
	n = folder ? wcslen(folder) : 0;
	if (!n || _snwprintf_s(pattern, MAX_PATH, _TRUNCATE, folder[n - 1] == L'\\' ? L"%s*.mix" : L"%s\\*.mix", folder) <= 0) return FALSE;
	h = FindFirstFileW(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		if (out[0]) wcsncat_s(out, size, L", ", _TRUNCATE);
		wcsncat_s(out, size, fd.cFileName, _TRUNCATE);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	return FALSE;
}

// The order the game reads a pack's files in: the name that sorts last first.
static int __cdecl packstore_cmp(const void* a, const void* b)
{
	return _wcsicmp(packstore_base(*(const wchar_t* const*)b), packstore_base(*(const wchar_t* const*)a));
}

// The id of files whose SHA-256s are known already, in the game's order; names may have a folder before them.
static BOOL packstore_id_of(const wchar_t* const* names, const unsigned char (*shas)[32], int count, wchar_t id[PACKSTORE_ID])
{
	unsigned char all[PACKSTORE_FILES * (MAX_PATH * 3 + 1 + 32)], sum[32];
	size_t used = 0;
	int i;
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	BOOL ok = FALSE;
	if (count < 1 || count > PACKSTORE_FILES) return FALSE;
	for (i = 0; i < count; i++) {
		wchar_t low[MAX_PATH];
		int n;
		if (i && _wcsicmp(packstore_base(names[i - 1]), packstore_base(names[i])) <= 0) return FALSE;   // not in order, or the same name twice: one folder can't hold both
		if (wcscpy_s(low, MAX_PATH, packstore_base(names[i]))) return FALSE;
		_wcslwr_s(low, MAX_PATH);
		n = WideCharToMultiByte(CP_UTF8, 0, low, -1, (char*)all + used, MAX_PATH * 3 + 1, NULL, NULL);   // with its NUL
		if (n <= 0) return FALSE;
		used += (size_t)n;
		memcpy(all + used, shas[i], 32);
		used += 32;
	}
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return FALSE;
	if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
		ok = BCryptHashData(h, all, (ULONG)used, 0) >= 0 && BCryptFinishHash(h, sum, 32, 0) >= 0;
		BCryptDestroyHash(h);
	}
	BCryptCloseAlgorithmProvider(alg, 0);
	for (i = 0; ok && i < 32; i++) swprintf_s(id + 2 * i, PACKSTORE_ID - 2 * i, L"%02x", sum[i]);
	return ok;
}

// Sorts paths into the game's order (in place) and gives the set's id.
static BOOL packstore_id(const wchar_t** paths, int count, wchar_t id[PACKSTORE_ID])
{
	unsigned char shas[PACKSTORE_FILES][32];
	int i;
	if (count < 1 || count > PACKSTORE_FILES) return FALSE;
	qsort((void*)paths, (size_t)count, sizeof *paths, packstore_cmp);
	for (i = 0; i < count; i++) if (!packstore_file_sha(paths[i], shas[i])) return FALSE;
	return packstore_id_of(paths, (const unsigned char (*)[32])shas, count, id);
}

static int packstore_has(packstore_id_t* ids, int count, const wchar_t* id)
{
	int i;
	for (i = 0; i < count; i++) if (!wcscmp(ids[i], id)) return 1;
	return 0;
}

static BOOL packstore_there(const wchar_t* dir, const wchar_t* id)
{
	wchar_t path[MAX_PATH];
	DWORD a;
	if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s%s", dir, id) <= 0) return FALSE;
	a = GetFileAttributesW(path);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int __cdecl packstore_by_id(const void* a, const void* b) { return wcscmp((const wchar_t*)a, (const wchar_t*)b); }

static int packstore_list(const wchar_t* game, BOOL classic, packstore_id_t* ids, int max)
{
	wchar_t dir[MAX_PATH], path[MAX_PATH];
	packstore_id_t rest[PACKSTORE_MAX];
	int count = 0, more = 0, i;
	FILE* f;
	WIN32_FIND_DATAW fd;
	HANDLE h;
	if (!packstore_dir(game, dir)) return classic && max > 0 ? (wcscpy_s(ids[0], PACKSTORE_ID, PACKSTORE_CLASSIC), 1) : 0;
	if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sorder.txt", dir) > 0 && !_wfopen_s(&f, path, L"rb") && f) {
		char line[128];
		while (count < max && fgets(line, sizeof line, f)) {
			wchar_t id[PACKSTORE_ID];
			size_t n = strcspn(line, "\r\n");
			if (n >= PACKSTORE_ID) continue;
			line[n] = 0;
			if (!MultiByteToWideChar(CP_UTF8, 0, line, -1, id, PACKSTORE_ID)) continue;
			if (packstore_has(ids, count, id)) continue;
			if (!wcscmp(id, PACKSTORE_CLASSIC) ? classic : packstore_is_id(id) && packstore_there(dir, id)) wcscpy_s(ids[count++], PACKSTORE_ID, id);
		}
		fclose(f);
	}
	if (classic && count < max && !packstore_has(ids, count, PACKSTORE_CLASSIC)) wcscpy_s(ids[count++], PACKSTORE_ID, PACKSTORE_CLASSIC);
	if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s*", dir) > 0 && (h = FindFirstFileW(path, &fd)) != INVALID_HANDLE_VALUE) {
		do {
			if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && packstore_is_id(fd.cFileName) && !packstore_has(ids, count, fd.cFileName)
				&& more < PACKSTORE_MAX) wcscpy_s(rest[more++], PACKSTORE_ID, fd.cFileName);
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	qsort(rest, (size_t)more, sizeof rest[0], packstore_by_id);
	for (i = 0; i < more && count < max; i++) wcscpy_s(ids[count++], PACKSTORE_ID, rest[i]);
	return count;
}

// Writes the order as it is now, with first (if not NULL) on top and last (if not NULL) at the end; through a temp file.
static BOOL packstore_save(const wchar_t* game, BOOL classic, const wchar_t* first, const wchar_t* last)
{
	packstore_id_t ids[PACKSTORE_MAX];
	wchar_t dir[MAX_PATH], path[MAX_PATH], temp[MAX_PATH];
	int count = packstore_list(game, classic, ids, PACKSTORE_MAX), i;
	FILE* f;
	BOOL ok = TRUE;
	if ((first && !packstore_has(ids, count, first)) || (last && !packstore_has(ids, count, last)) || !packstore_dir(game, dir)) return FALSE;
	if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sorder.txt", dir) <= 0 || _snwprintf_s(temp, MAX_PATH, _TRUNCATE, L"%sorder.new", dir) <= 0) return FALSE;
	CreateDirectoryW(dir, NULL);
	if (_wfopen_s(&f, temp, L"wb") || !f) return FALSE;
	if (first) ok = fprintf(f, "%ls\r\n", first) > 0;
	for (i = 0; ok && i < count; i++)
		if ((!first || wcscmp(ids[i], first)) && (!last || wcscmp(ids[i], last))) ok = fprintf(f, "%ls\r\n", ids[i]) > 0;
	if (ok && last && (!first || wcscmp(first, last))) ok = fprintf(f, "%ls\r\n", last) > 0;
	ok = !fclose(f) && ok;
	ok = ok && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
	if (!ok) DeleteFileW(temp);
	return ok;
}

#endif
