/* What a finished download leaves on disk (mapxfer.c): the saved map or mode pack and the launcher's "Downloaded" list.
 * The real mapxfer.c with a faked clock and send, no thread, no sockets, no game. The two file checks (mapcheck.h,
 * modecheck.h; tested by test-launcher.py) always pass here, so a few bytes will do for a map. Files go in folders next
 * to this exe, removed at the end. scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <string.h>
static DWORD tick = 100000;
static DWORD WINAPI t_GetTickCount(void) { return tick; }
#define GetTickCount t_GetTickCount
#define CreateThread(a, b, c, d, e, f) ((HANDLE)0)   /* the test drives worker_pass() itself */
#include "../../launcher/mapcheck.h"
#include "../../launcher/modecheck.h"
static void (*duringCheck)(void);   /* what the player does while a file is checked */
static void during(void) { if (duringCheck) duringCheck(); }
static mapcheck_result t_mapcheck(const void* d, size_t n, mapcheck_info* i) { (void)d; (void)n; (void)i; during(); return MC_OK; }
static modecheck_result t_modecheck(const void* d, size_t n, modecheck_info* i) { (void)d; (void)n; (void)i; during(); return MD_OK; }
#define mapcheck_run t_mapcheck
#define modecheck_run t_modecheck
/* The game runs from a folder next to this exe whose name no Windows code page has whole (Cyrillic, CJK, Hebrew). */
#define ODD_FOLDER L"nettest \u0416\u5730\u05D0"
static int odd;
static DWORD WINAPI t_GetModuleFileNameW(HMODULE m, wchar_t* out, DWORD size)
{
	DWORD n = GetModuleFileNameW(m, out, size);
	if (!odd) return n;
	wcscpy(wcsrchr(out, L'\\') + 1, ODD_FOLDER L"\\gamemd.exe");
	return (DWORD)wcslen(out);
}
#define GetModuleFileNameW t_GetModuleFileNameW
#include "mapxfer.c"

enum { HOST = 0x0101A8C0 };
enum { PORT = 0x8813 };   /* 5000, network order */

static int failed;
static int t_send(uint32_t addr, uint16_t port, const void* data, int len) { (void)addr; (void)port; (void)data; (void)len; return 0; }
static void t_log(const char* fmt, ...) { (void)fmt; }
static void check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	failed += !ok;
}

static void in(int type, const void* body, int len)
{
	uint8_t f[MX_FRAME_MAX];
	mx_packet(HOST, PORT, f, build(f, type, body, len));
}

/* The host's offer and all chunks of data for the fetch of kind k that runs: it is in MX_CHECKING after this. */
static void deliver(int k, const void* data, unsigned size)
{
	uint8_t o[42] = { 0 }, d[8 + MX_CHUNK];
	put32(o, g_rx[k].id);
	put32(o + 4, size);
	o[8] = MX_CHUNK & 0xFF;
	o[9] = MX_CHUNK >> 8;
	sha256(data, size, o + 10);
	in(TY(k, T_OFFER), o, 42);
	put32(d, g_rx[k].id);
	for (uint32_t c = 0; c * MX_CHUNK < size; c++) {
		unsigned const n = size - c * MX_CHUNK < MX_CHUNK ? size - c * MX_CHUNK : MX_CHUNK;
		put32(d + 4, c);
		memcpy(d + 8, (const uint8_t*)data + c * MX_CHUNK, n);
		in(TY(k, T_DATA), d, 8 + n);
	}
}

static int file_is(const wchar_t* name, const void* data, unsigned size)
{
	wchar_t path[MAX_PATH];
	unsigned got = 0;
	game_path_w(name, path, MAX_PATH);
	uint8_t* d = read_file_w(path, &got, MC_MAX_SIZE);
	int const same = d && got == size && !memcmp(d, data, size);
	free(d);
	return same;
}
static int file_there(const wchar_t* name)
{
	wchar_t path[MAX_PATH];
	game_path_w(name, path, MAX_PATH);
	return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}
static void remove_file(const wchar_t* name)
{
	wchar_t path[MAX_PATH];
	game_path_w(name, path, MAX_PATH);
	DeleteFileW(path);
}
/* The launcher's line for a downloaded map. */
static unsigned list_line(char* out, const char* name, const void* data, unsigned size)
{
	uint8_t sha[32];
	int n = sprintf(out, "%s|", name);
	sha256(data, size, sha);
	for (int i = 0; i < 32; i++) n += sprintf(out + n, "%02x", sha[i]);
	return (unsigned)(n + sprintf(out + n, "\r\n"));
}

static void leave_room(void) { mx_room(0, 0, NULL, NULL, 0); }

static const char map[] = "[Basic]\r\nName=Save Test\r\n[Digest]\r\n1=AbCd=\r\n";
enum { MAP_SIZE = sizeof map - 1 };
static const uint8_t* map_sha(void)   /* as the host's room text names it */
{
	static uint8_t sha[32];
	sha256(map, MAP_SIZE, sha);
	return sha;
}

int main(void)
{
	mx_host const host = { t_send, t_log };
	char line[200];
	mx_init(&host);
	mx_room(HOST, PORT, NULL, NULL, 0);
	remove_file(L"Custom Maps\\BLNTS.YRM");
	remove_file(L"DownloadedMaps.txt");

	YRQoL_Net_MapFetch("BLNTS.YRM", "AbCd=", MAP_SIZE, map_sha());
	deliver(K_MAP, map, MAP_SIZE);
	worker_pass();
	check("a downloaded map is saved byte for byte, no temp file left", g_rx[K_MAP].state == MX_SAVED
		&& file_is(L"Custom Maps\\BLNTS.YRM", map, MAP_SIZE) && !file_there(MX_FILE_TMP));
	check("... and the launcher's list names it with its SHA-256",
		file_is(L"DownloadedMaps.txt", line, list_line(line, "BLNTS.YRM", map, MAP_SIZE)));
	remove_file(L"Custom Maps\\BLNTS.YRM");
	remove_file(L"DownloadedMaps.txt");

	/* bug-mapxfer-cancelled-still-saved: a cancel, or leaving the room, while the file is checked keeps nothing */
	{
		static const char pack[] = "[Mode]\r\nName=Save Test\r\n";
		uint8_t sha[32];
		char name[MX_NAME];
		wchar_t saved[MX_NAME + 16], dir[MAX_PATH];
		sha256(pack, sizeof pack - 1, sha);
		mode_file_name(sha, name);
		_snwprintf(saved, MX_NAME + 16, L"Custom Modes\\%S", name);
		for (int leave = 0; leave < 2; leave++) {
			mx_room(HOST, PORT, NULL, NULL, 0);
			duringCheck = leave ? leave_room : YRQoL_Net_MapCancel;
			YRQoL_Net_MapFetch("BLNTS.YRM", "AbCd=", MAP_SIZE, map_sha());
			deliver(K_MAP, map, MAP_SIZE);
			worker_pass();
			check(leave ? "leaving the room while a map is checked: no map, no list line, no temp file"
				: "a cancel while a map is checked: no map, no list line, no temp file",
				!file_there(L"Custom Maps\\BLNTS.YRM") && !file_there(L"DownloadedMaps.txt") && !file_there(MX_FILE_TMP)
				&& g_rx[K_MAP].state == (leave ? MX_FAILED : MX_IDLE));
			mx_room(HOST, PORT, NULL, NULL, 0);
			duringCheck = leave ? leave_room : YRQoL_Net_ModeCancel;
			YRQoL_Net_ModeFetch(sha);
			deliver(K_MODE, pack, sizeof pack - 1);
			worker_pass();
			check(leave ? "... and the same for a mode pack" : "... and for a mode pack", !file_there(saved)
				&& !file_there(MX_MODE_TMP) && g_rx[K_MODE].state == (leave ? MX_FAILED : MX_IDLE));
		}
		duringCheck = NULL;
		mx_room(HOST, PORT, NULL, NULL, 0);
		YRQoL_Net_ModeFetch(sha);
		deliver(K_MODE, pack, sizeof pack - 1);
		worker_pass();
		check("(not cancelled, the mode pack is saved)", file_is(saved, pack, sizeof pack - 1) && !file_there(MX_MODE_TMP));
		remove_file(saved);
		game_path_w(L"Custom Modes", dir, MAX_PATH);
		RemoveDirectoryW(dir);
	}

	/* bug-mapxfer-ansi-paths: the same from a game folder the code page can't spell */
	{
		wchar_t dir[MAX_PATH];
		uint32_t const joiner = 0x0201A8C0;
		uint16_t const port = PORT;
		game_path_w(ODD_FOLDER, dir, MAX_PATH);
		CreateDirectoryW(dir, NULL);
		odd = 1;
		YRQoL_Net_MapFetch("BLNTS.YRM", "AbCd=", MAP_SIZE, map_sha());
		deliver(K_MAP, map, MAP_SIZE);
		worker_pass();
		check("a game folder with letters outside the code page: the map is saved and listed there", g_rx[K_MAP].state == MX_SAVED
			&& file_is(L"Custom Maps\\BLNTS.YRM", map, MAP_SIZE)
			&& file_is(L"DownloadedMaps.txt", line, list_line(line, "BLNTS.YRM", map, MAP_SIZE)));
		check("... and the name counts as taken from then on", YRQoL_Net_MapFetch("BLNTS.YRM", "Other=", MAP_SIZE, map_sha()) == -4);
		mx_room(0, 0, &joiner, &port, 1);
		sprintf(line, "3173,0,1,10000,10,1,1,1,1,1,1,0,DESC,2,0,%u,BLNTS.YRM,AbCd=:test:@:", (unsigned)MAP_SIZE);
		mx_options_sent(line, (int)strlen(line) + 1);
		uint8_t b[8 + MX_NAME + MX_DIGEST] = { 0 }, f[MX_FRAME_MAX];
		put32(b, 1);
		put32(b + 4, MAP_SIZE);
		strcpy((char*)b + 8, "BLNTS.YRM");
		strcpy((char*)b + 8 + MX_NAME, "AbCd=");
		mx_packet(joiner, PORT, f, build(f, T_REQ, b, sizeof b));
		check("... and a host there serves its map", g_tx[K_MAP][0].used && g_file[K_MAP].length == MAP_SIZE
			&& !memcmp(g_file[K_MAP].data, map, MAP_SIZE));
		remove_file(L"Custom Maps\\BLNTS.YRM");
		remove_file(L"DownloadedMaps.txt");
		odd = 0;
		RemoveDirectoryW(dir);
	}

	printf("%s mapxfer-save: %d failed\n", failed ? "FAIL" : "PASS", failed);
	return failed ? 1 : 0;
}
