// Battle Lab: the Terrain Expansion, a fan-made pack of terrain tiles (version 2.02a, one file: expandmd06.mix) that many
// community maps were made with. Battle Lab doesn't ship, host or download it: the player brings a copy of their own.
//
// It lies in Custom Maps as expandmd06.mix, beside the maps (so an update, a repair and "keep my maps" keep it too). The launcher's
// Import puts it there and Delete takes it away; a file copied there by hand counts as well. It is never read from the
// game folder itself: there the game would use it in every match, and it changes tiles that the game's own maps use (a
// room where one player has it and another doesn't would go out of sync). The game opens it only for a match on a map
// that needs it (Phobos' TerrainPack.cpp).
//
// Only this one version counts, known by its SHA-256: so everyone in a room who has it has the same terrain.
//   terrainpack_check(path)   TP_NONE no such file (or it can't be read), TP_OTHER another file, TP_OK the pack
#ifndef BATTLELAB_TERRAINPACK_H
#define BATTLELAB_TERRAINPACK_H

#include <windows.h>
#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "bcrypt.lib")

#define TERRAINPACK_FILE L"expandmd06.mix"
#define TERRAINPACK_SIZE 69058078

typedef enum { TP_NONE, TP_OTHER, TP_OK } terrainpack_result;

static terrainpack_result terrainpack_check(const wchar_t* path)
{
	static const unsigned char want[32] = {
		0x0b, 0x55, 0xe2, 0x2a, 0x7d, 0x2b, 0x5f, 0x52, 0x47, 0x7a, 0xed, 0xa4, 0xe7, 0x58, 0x84, 0xc9,
		0x79, 0xf7, 0x44, 0x12, 0xc8, 0x27, 0x66, 0x73, 0x7f, 0xf8, 0x8f, 0x76, 0x52, 0x08, 0xa6, 0xc0 };
	terrainpack_result r = TP_NONE;
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	LARGE_INTEGER size;
	unsigned char sha[32];
	const DWORD step = 1 << 20;
	unsigned char* buf;
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
	if (f == INVALID_HANDLE_VALUE) return TP_NONE;
	if (!GetFileSizeEx(f, &size)) { CloseHandle(f); return TP_NONE; }
	if (size.QuadPart != TERRAINPACK_SIZE) { CloseHandle(f); return TP_OTHER; }
	buf = (unsigned char*)malloc(step);
	if (buf && BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0) {
		if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
			DWORD got = 0;
			BOOL ok;
			while ((ok = ReadFile(f, buf, step, &got, NULL)) != FALSE && got && (ok = BCryptHashData(h, buf, got, 0) >= 0) != FALSE) {}
			if (ok && BCryptFinishHash(h, sha, 32, 0) >= 0) r = memcmp(sha, want, 32) ? TP_OTHER : TP_OK;
			BCryptDestroyHash(h);
		}
		BCryptCloseAlgorithmProvider(alg, 0);
	}
	free(buf);
	CloseHandle(f);
	return r;
}

#endif
