// Battle Lab: the map file names a room can send. Header only, C and C++.
// The game's network layer (mod/engine/net/mapxfer.c) refuses to send or save any other; the launcher's Import gives a map
// copied in by hand under such a name its usual one.
#ifndef BATTLELAB_MAPNAME_H
#define BATTLELAB_MAPNAME_H

#include <ctype.h>
#include <string.h>

#define MAPNAME_MAX 64   // MX_NAME in mapxfer.c

/* The rules for the name a downloaded map is saved under (the host's map file name, unchanged: the game looks the
   map up by it). 1 = fine. */
static int mapname_ok(const char* s)
{
	size_t const n = strnlen(s, MAPNAME_MAX);
	if (n < 5 || n >= MAPNAME_MAX || n - 4 > 40 || _stricmp(s + n - 4, ".yrm") != 0) return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char const c = (unsigned char)s[i];
		if (c < 0x20 || c > 0x7E || strchr("\\/:*?\"<>|", c)) return 0;
	}
	if (s[0] == ' ' || s[0] == '.' || s[n - 5] == ' ' || s[n - 5] == '.' || strstr(s, "..")) return 0;
	char base[8] = { 0 };
	size_t b = 0;
	while (b < n && s[b] != '.' && b < 7) { base[b] = (char)toupper((unsigned char)s[b]); b++; }
	if (s[b] == '.' || b == n) {   /* the part before the first dot, as Windows compares device names */
		while (b > 0 && base[b - 1] == ' ') base[--b] = 0;
		static const char* const dev[] = { "CON", "PRN", "AUX", "NUL" };
		for (int i = 0; i < 4; i++) if (!strcmp(base, dev[i])) return 0;
		if (b == 4 && (!strncmp(base, "COM", 3) || !strncmp(base, "LPT", 3)) && base[3] >= '0' && base[3] <= '9') return 0;
	}
	return 1;
}

#endif
