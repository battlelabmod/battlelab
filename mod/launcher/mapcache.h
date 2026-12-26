// Battle Lab: what the whole map check (mapcheck.h) said about the maps in the game folder and in Custom Maps, kept in a
// small file, so each map is checked whole once and not at every start (a big map takes up to 16 ms).
//
// Header only, C and C++. The game (Phobos' CustomMaps.cpp) and the launcher (its Maps screen) each keep a file of their
// own, because each has its own copy of the check: a file written by another build of the program isn't used (the stamp
// is the build's date and time), so a changed check looks at every map again. The stamp also says whether this PC had the Terrain
// Expansion (mc_terrain_pack, set before the open) and its tile counts (mc_pack_tiles): adding, deleting or changing it changes the answers.
//   mapcache c; mapcache_open(&c, L"<file>");
//   for each map: if (!mapcache_find(&c, path, &r)) { r = mapcheck_run(...); mapcache_add(&c, path, r); }
//   mapcache_close(&c);   // writes the file if something is new; maps not asked for since the open are dropped
// A map is known by its path as given (case ignored), its size and the time it was last written.
#ifndef BATTLELAB_MAPCACHE_H
#define BATTLELAB_MAPCACHE_H

#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "mapcheck.h"

#define MAPCACHE_MAX 20000   // maps; past that they are checked each time

typedef struct { unsigned __int64 path, size, time; unsigned result, seen; } mapcache_entry;
typedef struct { unsigned magic, stamp, count, sum; } mapcache_head;
typedef struct {
	wchar_t file[MAX_PATH];
	mapcache_entry* e;
	unsigned count, room;
	int changed;
	int checked;          // maps added since the open: how many whole checks were needed (tests)
} mapcache;

static unsigned mapcache_hash(const void* p, size_t n)
{
	const unsigned char* b = (const unsigned char*)p;
	unsigned h = 2166136261u;
	while (n--) h = (h ^ *b++) * 16777619u;
	return h;
}

static unsigned mapcache_stamp(void)
{
	static const char built[] = __DATE__ " " __TIME__;
	unsigned const pack = mc_terrain_pack && mc_pack_read ? mapcache_hash(mc_pack_tiles, sizeof mc_pack_tiles) : 0;   // another pack, other answers
	return mapcache_hash(built, sizeof built) ^ (mc_terrain_pack ? 0x54455252u : 0) ^ pack;
}

// The map's path, size and time as an entry; 0 = there is no such file.
static int mapcache_key(const wchar_t* path, mapcache_entry* k)
{
	WIN32_FILE_ATTRIBUTE_DATA a;
	unsigned __int64 h = 14695981039346656037ull;
	if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
	for (; *path; path++) {
		wchar_t c = *path;
		CharLowerBuffW(&c, 1);
		h = (h ^ (unsigned short)c) * 1099511628211ull;
	}
	memset(k, 0, sizeof *k);
	k->path = h;
	k->size = (unsigned __int64)a.nFileSizeHigh << 32 | a.nFileSizeLow;
	k->time = (unsigned __int64)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
	return 1;
}

static void mapcache_open(mapcache* c, const wchar_t* file)
{
	mapcache_head head;
	LARGE_INTEGER len;
	DWORD got = 0, bytes;
	HANDLE f;
	memset(c, 0, sizeof *c);
	if (wcslen(file) + 5 > MAX_PATH) return;   // no room for ".new": nothing is kept
	wcscpy_s(c->file, MAX_PATH, file);
	f = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	if (ReadFile(f, &head, sizeof head, &got, NULL) && got == sizeof head && head.magic == 0x314D4C42 && head.stamp == mapcache_stamp()
		&& head.count <= MAPCACHE_MAX && GetFileSizeEx(f, &len) && len.QuadPart == (LONGLONG)(sizeof head + head.count * sizeof(mapcache_entry))) {
		bytes = head.count * (DWORD)sizeof(mapcache_entry);
		c->e = (mapcache_entry*)malloc(bytes + 1);
		if (c->e && ReadFile(f, c->e, bytes, &got, NULL) && got == bytes && mapcache_hash(c->e, bytes) == head.sum) c->count = c->room = head.count;
		else { free(c->e); c->e = NULL; }
	}
	CloseHandle(f);
}

// 1 = this very file was checked before: *r is what the check said.
static int mapcache_find(mapcache* c, const wchar_t* path, mapcheck_result* r)
{
	mapcache_entry k;
	unsigned i;
	if (!mapcache_key(path, &k)) return 0;
	for (i = 0; i < c->count; i++) {
		if (c->e[i].path != k.path || c->e[i].size != k.size || c->e[i].time != k.time) continue;
		c->e[i].seen = 1;
		*r = (mapcheck_result)c->e[i].result;
		return 1;
	}
	return 0;
}

// The whole check just said r about this file. Running out of memory says nothing about the map: not kept.
static void mapcache_add(mapcache* c, const wchar_t* path, mapcheck_result r)
{
	mapcache_entry k;
	c->checked++;
	if (r == MC_NOMEM || c->count >= MAPCACHE_MAX || !mapcache_key(path, &k)) return;
	if (c->count == c->room) {
		unsigned const room = c->room + 64;
		mapcache_entry* e = (mapcache_entry*)realloc(c->e, room * sizeof *e);
		if (!e) return;
		c->e = e;
		c->room = room;
	}
	k.result = (unsigned)r;
	k.seen = 1;
	c->e[c->count++] = k;
	c->changed = 1;
}

static void mapcache_close(mapcache* c)
{
	mapcache_head head;
	wchar_t temp[MAX_PATH];
	unsigned i, n = 0;
	for (i = 0; i < c->count; i++) {
		if (!c->e[i].seen) { c->changed = 1; continue; }
		c->e[n] = c->e[i];
		c->e[n++].seen = 0;
	}
	if (c->changed && c->file[0]) {
		DWORD put = 0, bytes = n * (DWORD)sizeof(mapcache_entry);
		HANDLE f;
		head.magic = 0x314D4C42;   // "BLM1"
		head.stamp = mapcache_stamp();
		head.count = n;
		head.sum = mapcache_hash(c->e, bytes);
		wcscpy_s(temp, MAX_PATH, c->file);
		wcscat_s(temp, MAX_PATH, L".new");
		f = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (f != INVALID_HANDLE_VALUE) {
			BOOL ok = WriteFile(f, &head, sizeof head, &put, NULL) && put == sizeof head
				&& (!bytes || (WriteFile(f, c->e, bytes, &put, NULL) && put == bytes));
			CloseHandle(f);
			if (!ok || !MoveFileExW(temp, c->file, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temp);
		}
	}
	free(c->e);
	memset(c, 0, sizeof *c);
}

#endif
