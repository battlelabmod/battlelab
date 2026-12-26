/* The check the network layer runs on a map a host sends (mapxfer.c calls mapcheck_run): packed blocks bigger than the
 * game's own buffers are refused, the sizes the map tools write pass. The game fills an 8,192-byte block buffer (8,257
 * bytes for the packed overlays) without a check of its own. The launcher's Import: scripts/test-launcher.py.
 * scripts/test-net-layer.ps1 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include "mapxfer.c"

static int failed;
static char text[2 * 1024 * 1024];
static size_t tn;
static unsigned char raw[512 * 1024];
static size_t rn;

/* One block: its header, then the data; LCW (overlays) as one long fill or stored, LZO1X (terrain) stored. */
static void head(size_t c, size_t u) { raw[rn++] = (unsigned char)c; raw[rn++] = (unsigned char)(c >> 8); raw[rn++] = (unsigned char)u; raw[rn++] = (unsigned char)(u >> 8); }
static void lcw_fill(int n) { head(5, n); raw[rn++] = 0xFE; raw[rn++] = (unsigned char)n; raw[rn++] = (unsigned char)(n >> 8); raw[rn++] = 0xFF; raw[rn++] = 0x80; }
static void lcw_stored(int n)
{
	size_t at = rn;
	rn += 4;
	for (int k = 0; k < n; k += 63) { int m = n - k < 63 ? n - k : 63; raw[rn++] = (unsigned char)(0x80 | m); memset(raw + rn, 0xFF, m); rn += m; }
	raw[rn++] = 0x80;
	size_t end = rn, c = end - at - 4;
	rn = at; head(c, n); rn = end;
}
static void lzo_stored(int n)
{
	int z = (n - 19) / 255, r = (n - 19) % 255;
	head((size_t)z + 1 + 1 + n + 3, n);
	memset(raw + rn, 0, z + 1); rn += z + 1;
	raw[rn++] = (unsigned char)(r + 1);
	memset(raw + rn, 0, n); rn += n;
	raw[rn++] = 0x11; raw[rn++] = 0; raw[rn++] = 0;
}
/* Writes raw as the section's base64 lines and empties it. */
static void section(const char* name)
{
	static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	tn += sprintf(text + tn, "[%s]\n", name);
	for (size_t i = 0, line = 1; i < rn; line++) {
		tn += sprintf(text + tn, "%u=", (unsigned)line);
		for (int q = 0; q < 17 && i < rn; q++, i += 3) {
			unsigned v = raw[i] << 16 | (i + 1 < rn ? raw[i + 1] << 8 : 0) | (i + 2 < rn ? raw[i + 2] : 0);
			text[tn++] = a[v >> 18]; text[tn++] = a[v >> 12 & 63];
			text[tn++] = i + 1 < rn ? a[v >> 6 & 63] : '='; text[tn++] = i + 2 < rn ? a[v & 63] : '=';
		}
		text[tn++] = '\n';
	}
	rn = 0;
}
/* A small map: one terrain block, the overlays in blocks of `block` bytes, the first of them stored or a fill. */
static mapcheck_result map(int terrain, int block, int stored)
{
	mapcheck_info info;
	tn = sprintf(text, "[Basic]\nName=x\n[Map]\nSize=0,0,80,86\n[Waypoints]\n0=50050\n1=60060\n");
	lzo_stored(terrain);
	section("IsoMapPack5");
	for (int s = 0; s < 2; s++) {
		for (int k = 0; k < 262144; k += block) if (stored && !k) lcw_stored(block); else lcw_fill(block);
		section(s ? "OverlayDataPack" : "OverlayPack");
	}
	return mapcheck_run((const unsigned char*)text, tn, &info);
}
static void check(const char* what, mapcheck_result got, mapcheck_result want)
{
	printf("%s %s (%s)\n", got == want ? "ok  " : "FAIL", what, mapcheck_id(got));
	failed += got != want;
}

int main(void)
{
	check("blocks of 8,192 bytes, as the map tools write them, pass", map(8192, 8192, 0), MC_OK);
	check("an overlay block of 4,096 bytes, stored passes", map(8192, 4096, 1), MC_OK);
	check("a terrain block of 8,193 bytes is refused", map(8193, 8192, 0), MC_BAD_ISO);
	check("overlay blocks of 16,384 bytes are refused", map(8192, 16384, 0), MC_BAD_OVERLAY);
	check("an overlay block packed into more than 8,257 bytes is refused", map(8192, 8192, 1), MC_BAD_OVERLAY);
	return failed;
}
