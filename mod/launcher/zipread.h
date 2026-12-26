// Reads a zip someone sent (Settings > Maps / Modes > Import) into memory: every file in it, or a reason why not. Nothing
// is written here and no name in the zip is ever used as a path: a file keeps only the last part of its name, for messages
// and for a map or mode with no name of its own. The zip is taken whole or not at all.
//   zip_read(data, size, &list)   list.file[0..count) on ZR_OK (free it with zip_free, always)
// Limits: ZIP_MAX_SIZE for the zip and for all of it unpacked, ZIP_MAX_FILES files in it, ZIP_MAX_ENTRIES entries of
// any kind, ZIP_MAX_FILE for one file (a bigger one is not unpacked, only named: big = TRUE). Folders and a Mac's helper
// files (zip_mac_helper) are left out and don't count as files; empty files are left out too, but count.
#pragma once
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "inflate.h"
#include "mapcheck.h"

#define ZIP_MAX_SIZE 0x4000000u      // 64 MB
#define ZIP_MAX_FILES 200            // real files: what the message to the player says
#define ZIP_MAX_ENTRIES 1000         // with the folders and a Mac's helper files
#define ZIP_MAX_FILE MC_MAX_SIZE     // no map or mode is bigger
#define ZIP_NAME 100

typedef enum { ZR_OK, ZR_DAMAGED, ZR_TOO_BIG, ZR_PASSWORD, ZR_KIND, ZR_NOMEM } zip_result;
typedef struct { wchar_t name[ZIP_NAME]; BYTE* data; DWORD size; BOOL big; } zip_file;
typedef struct { zip_file file[ZIP_MAX_FILES]; int count; } zip_list;

static const char* zip_id(zip_result r)
{
	static const char* ids[] = { "ok", "damaged", "too-big", "password", "kind", "no-memory" };
	return ids[r];
}

static void zip_free(zip_list* list)
{
	for (int i = 0; i < list->count; i++) free(list->file[i].data);
	list->count = 0;
}

// The last part of an entry's name, for people: UTF-8, else the old DOS letters; no control or text direction letters.
// Read as letters before it is split: in Chinese and Japanese DOS letters the second byte can be a backslash's.
// FALSE: it ends in a slash, so it is a folder.
static BOOL zip_name(const char* name, int len, wchar_t out[ZIP_NAME])
{
	wchar_t* wide = (wchar_t*)malloc((size_t)len * sizeof(wchar_t));
	int n = 0, from = 0, k = 0;
	if (wide) n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, len, wide, len);
	if (wide && n <= 0) n = MultiByteToWideChar(CP_OEMCP, 0, name, len, wide, len);
	for (int i = 0; i < n; i++) if (wide[i] == L'/' || wide[i] == L'\\') from = i + 1;
	const BOOL folder = n > 0 && from == n;
	for (int i = from; i < n && k < ZIP_NAME - 1; i++) {
		wchar_t c = wide[i];
		if (c < 0x20 || (c >= 0x7F && c < 0xA0) || (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF) continue;
		out[k++] = c;
	}
	free(wide);
	if (k && IS_HIGH_SURROGATE(out[k - 1])) k--;
	if (!k) out[k++] = L'_';
	out[k] = 0;
	return !folder;
}

// What a Mac adds to its zips by itself: the __MACOSX folder, "._" files (one per file) and .DS_Store (one per folder).
static BOOL zip_mac_helper(const char* name, unsigned len, const wchar_t* shown)
{
	if (!wcsncmp(shown, L"._", 2) || !wcscmp(shown, L".DS_Store")) return TRUE;
	for (unsigned i = 0; i + 9 <= len; i++)
		if ((i == 0 || name[i - 1] == '/') && !memcmp(name + i, "__MACOSX/", 9)) return TRUE;
	return FALSE;
}

static zip_result zip_read_all(const BYTE* zip, size_t size, zip_list* list)
{
	if (size > ZIP_MAX_SIZE) return ZR_TOO_BIG;
	if (size < 22) return ZR_DAMAGED;
	// the end record: the last one whose comment ends inside the file
	size_t eocd = size - 22, stop = size > 22 + 65535 ? size - 22 - 65535 : 0;
	while (Le32(zip + eocd) != 0x06054B50 || Le16(zip + eocd + 20) > size - 22 - eocd) { if (eocd == stop) return ZR_DAMAGED; eocd--; }
	unsigned entries = Le16(zip + eocd + 10), cdSize = Le32(zip + eocd + 12), cd = Le32(zip + eocd + 16);
	if (entries == 0xFFFF || cd == 0xFFFFFFFFu || cdSize == 0xFFFFFFFFu || (eocd >= 20 && Le32(zip + eocd - 20) == 0x07064B50)) return ZR_KIND;   // zip64
	if (Le16(zip + eocd + 4) || Le16(zip + eocd + 6) || Le16(zip + eocd + 8) != entries) return ZR_KIND;   // in several parts
	if (cd > eocd || cdSize > eocd - cd) return ZR_DAMAGED;
	if (entries > ZIP_MAX_ENTRIES) return ZR_TOO_BIG;

	// the limits first, over the whole list: nothing is unpacked from a zip that breaks one
	const BYTE* end = zip + cd + cdSize;
	const BYTE* p = zip + cd;
	unsigned __int64 packed = 0, plain = 0;
	unsigned files = 0;
	wchar_t shown[ZIP_NAME];
	for (unsigned i = 0; i < entries; i++) {
		if (end - p < 46 || Le32(p) != 0x02014B50) return ZR_DAMAGED;
		unsigned flags = Le16(p + 8), method = Le16(p + 10), csize = Le32(p + 20), usize = Le32(p + 24), local = Le32(p + 42);
		size_t all = 46 + (size_t)Le16(p + 28) + Le16(p + 30) + Le16(p + 32);
		if ((size_t)(end - p) < all || !Le16(p + 28)) return ZR_DAMAGED;
		if (flags & 0x2041) return ZR_PASSWORD;   // encrypted, strongly encrypted, hidden names
		if (csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu || local == 0xFFFFFFFFu) return ZR_KIND;
		if (method != 0 && method != 8) return ZR_KIND;
		packed += csize;
		plain += usize;
		if (zip_name((const char*)p + 46, Le16(p + 28), shown) && !zip_mac_helper((const char*)p + 46, Le16(p + 28), shown)) files++;
		p += all;
	}
	if (files > ZIP_MAX_FILES || plain > ZIP_MAX_SIZE) return ZR_TOO_BIG;
	if (packed > size) return ZR_DAMAGED;   // entries that share their data: no zip program makes that

	p = zip + cd;
	for (unsigned i = 0; i < entries; i++) {
		unsigned method = Le16(p + 10), crc = Le32(p + 16), csize = Le32(p + 20), usize = Le32(p + 24), nameLen = Le16(p + 28), local = Le32(p + 42);
		const char* name = (const char*)p + 46;
		p += 46 + nameLen + Le16(p + 30) + Le16(p + 32);
		if (!zip_name(name, (int)nameLen, shown) || zip_mac_helper(name, nameLen, shown)) continue;
		if (local > cd || cd - local < 30 || Le32(zip + local) != 0x04034B50) return ZR_DAMAGED;
		size_t data = (size_t)local + 30 + Le16(zip + local + 26) + Le16(zip + local + 28);
		if (data > cd || csize > cd - data || (method == 0 && csize != usize)) return ZR_DAMAGED;
		if (!usize) { if (crc) return ZR_DAMAGED; continue; }
		zip_file* f = &list->file[list->count];
		memset(f, 0, sizeof *f);
		memcpy(f->name, shown, sizeof shown);
		f->size = usize;
		f->big = usize > ZIP_MAX_FILE;
		list->count++;
		if (f->big) {
			// not unpacked, so no CRC to tell a wrong size by: the file's own header must give the same one (flag 8: it has none)
			if (!(Le16(zip + local + 6) & 8) && Le32(zip + local + 22) != usize) return ZR_DAMAGED;
			continue;
		}
		f->data = (BYTE*)malloc(usize);
		if (!f->data) return ZR_NOMEM;
		if (method == 0) memcpy(f->data, zip + data, usize);
		else if (!Inflate(zip + data, csize, f->data, usize)) return ZR_DAMAGED;
		if (Crc32(f->data, usize) != crc) return ZR_DAMAGED;
	}
	return ZR_OK;
}

// Does the zip at path, one too big to be read, list a file of that name, or a .mix of that size? Only its list of files is
// read (the last 1 MB at most); a zip that can't be read this way gives FALSE.
static BOOL zip_lists(const wchar_t* path, const wchar_t* file, DWORD mixSize)
{
	const DWORD tail = 1 << 20;
	LARGE_INTEGER size, from;
	DWORD got = 0;
	BOOL found = FALSE;
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return FALSE;
	BYTE* data = (BYTE*)malloc(tail);
	if (data && GetFileType(h) == FILE_TYPE_DISK && GetFileSizeEx(h, &size)) {
		from.QuadPart = size.QuadPart > tail ? size.QuadPart - tail : 0;
		if (!SetFilePointerEx(h, from, NULL, FILE_BEGIN) || !ReadFile(h, data, tail, &got, NULL)) got = 0;
	}
	CloseHandle(h);
	for (DWORD eocd = got; data && eocd-- > 0;) {
		if (got - eocd < 22 || Le32(data + eocd) != 0x06054B50) continue;
		unsigned cdSize = Le32(data + eocd + 12);
		if (cdSize > eocd) break;   // the list lies right before its end record
		const BYTE* p = data + eocd - cdSize;
		const BYTE* end = data + eocd;
		while (!found && end - p >= 46 && Le32(p) == 0x02014B50) {
			wchar_t shown[ZIP_NAME];
			unsigned nameLen = Le16(p + 28);
			size_t all = 46 + (size_t)nameLen + Le16(p + 30) + Le16(p + 32);
			if (!nameLen || (size_t)(end - p) < all) break;
			if (zip_name((const char*)p + 46, (int)nameLen, shown)) {
				const wchar_t* dot = wcsrchr(shown, L'.');
				found = !_wcsicmp(shown, file) || (dot && !_wcsicmp(dot, L".mix") && Le32(p + 24) == mixSize);
			}
			p += all;
		}
		break;
	}
	free(data);
	return found;
}

static zip_result zip_read(const BYTE* zip, size_t size, zip_list* list)
{
	list->count = 0;
	zip_result r = zip_read_all(zip, size, list);
	if (r != ZR_OK) zip_free(list);
	return r;
}
