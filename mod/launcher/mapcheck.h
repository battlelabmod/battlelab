// Battle Lab map check: is this file a Red Alert 2 / Yuri's Revenge multiplayer map that is safe to hand to the game?
//
// Header only, plain C that also compiles as C++ (the launcher includes it for "Import" on the Maps page; the engine's
// in-room download will include it for a map a host sends). It works on a byte buffer in memory: no Windows calls, no
// globals, nothing to initialise. The only allocation is malloc / free inside mapcheck_run (about 2.5 MB at the most).
//
//   mapcheck_info info;
//   mapcheck_result r = mapcheck_run(bytes, size, &info);
//   r == MC_OK: the map passed; info.rules_changed says whether it holds sections that change the game's rules.
//   otherwise  : mapcheck_reason(r) is an English reason for a log, mapcheck_id(r) a short name for tests.
//   mapcheck_look: the same without unpacking the packed sections, about 10 times faster, for listing maps that are already there.
//
// What is checked:
//   text        3 MB at most; no NUL byte or other control character but tab and line ends (LF or CR LF); no line over 511 bytes but [Basic]'s Briefing (the game reads an INI line into a 512-byte
//               buffer and drops the rest of a longer one, so it would not read what was checked); 20,000 sections
//               at most. A last line with no line end is left out, as the game leaves it out.
//   names       the game finds a section, and a key in it, by a 32-bit hash of its exact name: [map] is no [Map], and another name can
//               share a hash with one the game looks for. So the sections and keys this check reads count only in the exact
//               spelling, and a section (or a key of [Map], [Basic], [Preview]) with such a twin name is refused.
//   shape       [Map] with a Size of x,y,w,h (w and h 8..512), [Basic], [IsoMapPack5]; none of the packed or key sections
//               twice, no key twice in [Map], [Basic] and [Preview]; MinPlayer / MaxPlayer in [Basic], when given, 1..8; at least 2 start waypoints
//               (numbers 0..7) in [Waypoints]. Stock maps carry no MinPlayer / MaxPlayer: the waypoints decide.
//   packed data [IsoMapPack5], [OverlayPack], [OverlayDataPack] and [PreviewPack] are base64 (standard alphabet, padding
//               only at the end) in lines "<number>=<127 letters at most>", no number twice, then chunks of [uint16 packed size][uint16 unpacked size][data]. Every chunk is
//               really unpacked with a bounded decoder (LZO1X for the terrain and the preview, LCW / Westwood format 80
//               for the overlays) that never reads or writes outside its buffers, and must give the size its header
//               says. A chunk may hold 8,192 bytes unpacked, an overlay chunk 8,257 packed: the game's own buffers, which
//               it fills without a check; an overlay chunk must hold its end byte and must not overtake its own packed
//               data, which the game keeps at the end of the same buffer. Totals: overlays exactly 262144 bytes each; preview exactly [Preview] Size w*h*3 (and [Preview]
//               must be there); terrain at most 11 bytes a cell of the (2w-1)*h cells plus 64.
//   rules       a section that is not on the normal list (below) sets info.rules_changed. The sections the file's own
//               [TeamTypes], [TaskForces] and [ScriptTypes] name by an id ("059E871C", no rules section has such a name) are
//               normal, and the game's 14 countries named in [Houses] with only a house's lines; so is a stock yard section [NAYARD] / [GAYARD] /
//               [YAYARD] that holds only Name, UIName and TechLevel lines (29 of the 53 stock maps carry them), and a
//               lamp's light section (only the five Light lines, and Name / Image: how a lamp looks, 14 stock maps).
//
//   mission     [Basic] names the house the player gets (Player=Americans) and MultiplayerOnly isn't yes: a single-player
//               mission. All 45 of the game's own have both; none of its 322 multiplayer maps or of 730 community maps has a
//               Player= line (18 of those have MultiplayerOnly=no or none, so that alone says nothing).
//   strangers   not refused: a unit, soldier, aircraft, building or tree placed on the map whose name neither the game
//               (stocknames.h) nor the map's own type lists have. The game leaves it out. info.missing counts them (made for another mod).
//   lists       each line of [Structures], [Units], [Infantry] and [Aircraft] has the values the game reads without a check
//               (6, or 5 before NewINIFormat=4), and a section with NodeCount=N has its lines 000 .. N-1 with 3 values each.
//   tiles       [Map] Theater (none = TEMPERATE) is one of the game's six, and every terrain record's tile number is one that
//               theater has (or "no tile"): a map made with a fan-made terrain pack names tiles past the stock ones. While
//               mc_terrain_pack is 1 (this PC has the Terrain Expansion, terrainpack.h) that pack's tiles count too: as many
//               as mc_pack_tiles says when the pack was read (packread.h), else as many as 2.02a has.
//
// NOT checked: what the object and trigger lists say beyond that (the game parses them; we only cap the file, the line and the
// section count), that the terrain records lie inside the map, that the preview picture is a picture, the actions a
// trigger runs. The check never changes the file: the game's digest of the map must stay the same for every player.
#ifndef BATTLELAB_MAPCHECK_H
#define BATTLELAB_MAPCHECK_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "stocknames.h"

#define MC_MAX_SIZE (3u * 1024u * 1024u)   // bytes; the largest stock maps are about 370 KB
#define MC_MAX_LINE 511                    // bytes in a line, without its line break: what the game's 512-byte INI
                                           // line buffer keeps (the longest stock map line is 469)
#define MC_MAX_BRIEFING 4096               // bytes in [Basic]'s Briefing line (the longest of 730 community maps: 1,778)
#define MC_MAX_PACKED_LINE 127             // letters in a packed section's line, after "1=": the game keeps no more (map tools write 70)
#define MC_MAX_SECTIONS 20000
#define MC_MIN_DIM 8                       // [Map] Size width and height
#define MC_MAX_DIM 512
#define MC_OVERLAY_BYTES 262144u           // 512 x 512 cells, one byte each
#define MC_MAX_BLOCK 8192u                 // bytes a chunk may unpack to: the game's block size (every stock map keeps to it)
#define MC_MAX_LCW (MC_MAX_BLOCK + 65u)    // packed bytes of an LCW chunk: the game reads it into the end of its 8,257-byte
                                           // buffer and checks nothing, so a longer one starts in front of it

typedef enum {
	MC_OK = 0,
	MC_EMPTY,          // no bytes at all
	MC_TOO_BIG,        // over 3 MB
	MC_NUL,            // a NUL byte: not a text file
	MC_CONTROL,        // another control character (not tab, CR, LF), or a CR with no LF after it
	MC_LONG_LINE,      // a line over 511 bytes ([Basic] Briefing: 4,096)
	MC_MANY_SECTIONS,  // over 20,000 sections
	MC_NO_MAP,         // no [Map] section
	MC_NO_BASIC,       // no [Basic] section
	MC_NO_ISO,         // no [IsoMapPack5] section
	MC_DUPLICATE,      // [Map], [Basic], [Waypoints], [Preview] or a packed section twice
	MC_REPEATED_LINE,  // a key twice in [Map], [Basic] or [Preview]
	MC_NAME_TWIN,      // a section or key whose name the game can't tell from one this check knows
	MC_BAD_SIZE,       // [Map] Size missing or not x,y,w,h with w and h 8..512
	MC_BAD_PLAYERS,    // MinPlayer / MaxPlayer outside 1..8
	MC_FEW_STARTS,     // fewer than 2 start waypoints (0..7)
	MC_PACKED_LINE,    // a packed section has a line the game reads differently: over 127 letters, no line number, a number twice
	MC_BAD_BASE64,     // a packed section is not base64
	MC_BAD_ISO,        // the terrain does not unpack, or its size does not fit [Map] Size
	MC_BAD_OVERLAY,    // an overlay section does not unpack to 262144 bytes
	MC_BAD_PREVIEW,    // the preview does not unpack to [Preview] Size, or has no [Preview] Size
	MC_NOMEM,          // could not get memory to check it
	MC_SHORT_LIST,     // a line of [Structures], [Units], [Infantry], [Aircraft] or of a house's base list with too few values
	MC_NO_TERRAIN,     // [Map] Theater, or a terrain tile, that the game doesn't have (a fan-made terrain pack's)
	MC_BAD_SPOT,       // an [Infantry] line whose place in its cell isn't one of the game's five (0-4)
	MC_MISSION         // a single-player mission: [Basic] Player=<house>, and MultiplayerOnly isn't yes
} mapcheck_result;

typedef struct {
	int rules_changed;           // 1 = a section outside the normal list (first one in rules_section)
	int starts;                  // start waypoints found (0..8)
	int width, height;           // [Map] Size
	char rules_section[48];      // its name, cut to fit
	int missing;                 // placed objects whose type the game doesn't have: they won't be on the map
	char title[64];              // [Basic] Name as the game reads it (63 bytes at most, comment cut); "" = none
	int expansion;               // 1 = its terrain needs the Terrain Expansion, and fits it (MC_OK with mc_terrain_pack, else MC_NO_TERRAIN)
	int line;                    // refused for its text (NUL, control, long line): the line at fault (1 = the first), else 0
	char line_text[36];          // that line's start (control bytes as '?', "..." when cut at 32 bytes), "" = none
} mapcheck_info;

// Where a refusal points: line (1 = the first, 0 = none) and the start of that line, as written, for a message that says
// which line is wrong. Control bytes become '?'; a UTF-8 letter cut by the length is dropped whole.
static void mc_at(const unsigned char* d, size_t size, size_t at, mapcheck_info* info)
{
	size_t ls = at, i, n = 0;
	int line = 1;
	if (at > size) at = size;
	for (i = 0; i < at; i++)
		if (d[i] == '\n') line++;
	ls = at;
	while (ls > 0 && d[ls - 1] != '\n') ls--;
	for (i = ls; i < size && d[i] != '\n' && n < 32; i++) {
		if (d[i] == '\r' && i + 1 < size && d[i + 1] == '\n') break;
		info->line_text[n++] = (d[i] < 0x20 || d[i] == 0x7F) ? '?' : (char)d[i];
	}
	if (i < size && (d[i] & 0xC0) == 0x80) {   // cut inside a letter
		while (n && (info->line_text[n - 1] & 0xC0) == 0x80) n--;
		if (n) n--;
	}
	int cut = i < size && d[i] != '\n' && !(d[i] == '\r' && i + 1 < size && d[i + 1] == '\n');
	while (n && (info->line_text[n - 1] == ' ' || info->line_text[n - 1] == '\t')) n--;
	if (cut) { memcpy(info->line_text + n, "...", 3); n += 3; }
	info->line_text[n] = 0;
	info->line = line;
}

static const char* mapcheck_id(mapcheck_result r)
{
	static const char* const names[] = { "ok", "empty", "too-big", "nul", "control", "long-line", "many-sections", "no-map", "no-basic", "no-iso",
		"duplicate", "repeated-line", "name-twin", "bad-size", "bad-players", "few-starts", "packed-line", "bad-base64", "bad-iso", "bad-overlay", "bad-preview", "no-memory", "short-list", "no-terrain", "bad-spot", "mission" };
	return (unsigned)r < sizeof names / sizeof names[0] ? names[r] : "unknown";
}

static const char* mapcheck_reason(mapcheck_result r)
{
	switch (r) {
	case MC_OK: return "the map passed";
	case MC_EMPTY: return "the file is empty";
	case MC_TOO_BIG: return "the file is over 3 MB";
	case MC_NUL: return "the file holds binary data (a NUL byte)";
	case MC_CONTROL: return "the file holds a control character, or a line end the game doesn't know (a lone CR)";
	case MC_LONG_LINE: return "the file has a line over 511 bytes";
	case MC_MANY_SECTIONS: return "the file has over 20000 sections";
	case MC_NO_MAP: return "there is no [Map] section";
	case MC_NO_BASIC: return "there is no [Basic] section";
	case MC_NO_ISO: return "there is no [IsoMapPack5] section";
	case MC_DUPLICATE: return "a section that must be there once is there twice";
	case MC_REPEATED_LINE: return "a line of [Map], [Basic] or [Preview] is there twice";
	case MC_NAME_TWIN: return "a section or line has a made-up name the game takes for another one";
	case MC_BAD_SIZE: return "[Map] Size is missing or not a size the game can load";
	case MC_BAD_PLAYERS: return "MinPlayer / MaxPlayer are not within 1 to 8";
	case MC_FEW_STARTS: return "fewer than 2 start positions (waypoints 0 to 7)";
	case MC_PACKED_LINE: return "a packed section has a line over 127 letters, without a line number or with one that is there twice";
	case MC_BAD_BASE64: return "a packed section is not valid base64";
	case MC_BAD_ISO: return "the terrain data does not unpack or does not fit the map's size";
	case MC_BAD_OVERLAY: return "the overlay data does not unpack to its full size";
	case MC_BAD_PREVIEW: return "the preview picture does not unpack to the size [Preview] gives";
	case MC_NOMEM: return "not enough memory to check the map";
	case MC_SHORT_LIST: return "a line of [Structures], [Units], [Infantry], [Aircraft] or of a house's base list has fewer values than the game reads";
	case MC_BAD_SPOT: return "an [Infantry] line's place in its cell isn't 0 to 4";
	case MC_MISSION: return "the map is a single-player mission ([Basic] Player=, and not MultiplayerOnly)";
	case MC_NO_TERRAIN: return "the map uses terrain the game doesn't have (its [Map] Theater, or a tile number past the theater's last)";
	}
	return "unknown";
}

// ---------------------------------------------------------------- bounded decoders
// Each returns 1 when `in` unpacks to exactly `outlen` bytes in `out`, else 0. They never read past inlen or write past
// outlen, whatever the input says.

#define MC_IN(n) do { if (inlen - ip < (size_t)(n)) return 0; } while (0)
#define MC_LIT(n) do { size_t n_ = (size_t)(n); if (inlen - ip < n_ || outlen - op < n_) return 0; memcpy(out + op, in + ip, n_); ip += n_; op += n_; } while (0)
// copy `len` bytes from `dist` bytes back (the run may overlap what it writes, as LZ77 does)
#define MC_BACK(dist, len) do { size_t d_ = (size_t)(dist), l_ = (size_t)(len), m_; if (d_ == 0 || d_ > op || outlen - op < l_) return 0; \
	m_ = op - d_; while (l_--) out[op++] = out[m_++]; } while (0)

// LZO1X (the terrain and the preview). Opcodes as in the reference decoder; the stream ends with a "match at distance 0".
static int mc_lzo1x(const unsigned char* in, size_t inlen, unsigned char* out, size_t outlen)
{
	size_t ip = 0, op = 0, t, off, d;
	MC_IN(1);
	if (in[ip] > 17) {
		t = in[ip++] - 17u;
		if (t < 4) goto match_next;
		MC_LIT(t);
		goto first_literal_run;
	}
	for (;;) {
		MC_IN(1);
		t = in[ip++];
		if (t >= 16) goto match;
		if (t == 0) {
			for (;;) { MC_IN(1); if (in[ip]) break; t += 255; ip++; }
			t += 15 + in[ip++];
		}
		MC_LIT(t + 3);
	first_literal_run:
		MC_IN(1);
		t = in[ip++];
		if (t >= 16) goto match;
		MC_IN(1);
		MC_BACK(1 + 0x0800 + (t >> 2) + ((size_t)in[ip++] << 2), 3);
		goto match_done;
		for (;;) {
		match:
			if (t >= 64) {
				MC_IN(1);
				MC_BACK(1 + ((t >> 2) & 7) + ((size_t)in[ip++] << 3), (t >> 5) + 1);
			} else if (t >= 32) {
				t &= 31;
				if (t == 0) {
					for (;;) { MC_IN(1); if (in[ip]) break; t += 255; ip++; }
					t += 31 + in[ip++];
				}
				MC_IN(2);
				MC_BACK(1 + (in[ip] >> 2) + ((size_t)in[ip + 1] << 6), t + 2);
				ip += 2;
			} else if (t >= 16) {
				off = (t & 8) << 11;
				t &= 7;
				if (t == 0) {
					for (;;) { MC_IN(1); if (in[ip]) break; t += 255; ip++; }
					t += 7 + in[ip++];
				}
				MC_IN(2);
				d = (in[ip] >> 2) + ((size_t)in[ip + 1] << 6);
				ip += 2;
				if (off == 0 && d == 0) return op == outlen;   // the end marker
				MC_BACK(0x4000 + off + d, t + 2);
			} else {
				MC_IN(1);
				MC_BACK(1 + (t >> 2) + ((size_t)in[ip++] << 2), 2);
			}
		match_done:
			t = in[ip - 2] & 3;
			if (t == 0) break;
		match_next:
			MC_LIT(t);
			MC_IN(1);
			t = in[ip++];
		}
	}
}

// LCW / Westwood format 80 (the overlays). Copies from the output are relative (short form) or from its start.
// The game unpacks until it meets the end byte, whatever the sizes say, so the byte must be there. It also unpacks inside
// one buffer, the packed data at its end: output that gets ahead of the input still to read there would change it, so
// such a block is refused (MC_ROOM: `end` bytes written while the next byte to read is in[ip]). inlen <= MC_MAX_LCW.
#define MC_ROOM(end) do { if ((end) > MC_MAX_LCW - inlen + ip) return 0; } while (0)
static int mc_lcw(const unsigned char* in, size_t inlen, unsigned char* out, size_t outlen)
{
	size_t ip = 0, op = 0, n, from, lead, words;
	for (;;) {
		unsigned c;
		MC_ROOM(op);                                  // also covers the bytes of a literal run: both sides move together
		MC_IN(1);
		c = in[ip++];
		if (c == 0x80) return op == outlen;
		if (!(c & 0x80)) {                            // 0cccpppp pppppppp: copy c+3 from p back
			MC_IN(1);
			n = ((c >> 4) & 7) + 3;
			MC_BACK((size_t)((c & 15) << 8) | in[ip++], n);
		} else if (!(c & 0x40)) {                     // 10cccccc: c literal bytes
			MC_LIT(c & 0x3F);
		} else if (c == 0xFE) {                       // 11111110 cccc vv: c times v
			MC_IN(3);
			n = (size_t)in[ip] | ((size_t)in[ip + 1] << 8);
			if (outlen - op < n) return 0;
			memset(out + op, in[ip + 2], n);
			ip += 3;
			// the game fills up to the next multiple of 4, then 8 bytes at a time: a few bytes past the run's end
			lead = 4 - (op & 3);
			words = n > lead ? (n - lead) / 4 : 0;
			MC_ROOM(op + lead + (words + 1) / 2 * 8);
			op += n;
		} else {                                      // 11cccccc pppp, or 11111111 cccc pppp: copy from p of the output
			if (c == 0xFF) { MC_IN(4); n = (size_t)in[ip] | ((size_t)in[ip + 1] << 8); ip += 2; }
			else { MC_IN(2); n = (c & 0x3F) + 3; }
			from = (size_t)in[ip] | ((size_t)in[ip + 1] << 8);
			ip += 2;
			if (from >= op || outlen - op < n) return 0;
			while (n--) out[op++] = out[from++];
		}
	}
}

// ---------------------------------------------------------------- text helpers
typedef struct { size_t name, name_len, body, end; } mc_section;   // body..end = the lines after the header

static int mc_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// Is d[s..e) the text lit, ignoring case?
static int mc_eq(const unsigned char* d, size_t s, size_t e, const char* lit)
{
	size_t n = strlen(lit), i;
	if (e - s != n) return 0;
	for (i = 0; i < n; i++) if (mc_lower(d[s + i]) != mc_lower((unsigned char)lit[i])) return 0;
	return 1;
}

// The same, with upper and lower case counted as different, as the game does.
static int mc_exact(const unsigned char* d, size_t s, size_t e, const char* lit)
{
	size_t n = strlen(lit);
	return e - s == n && memcmp(d + s, lit, n) == 0;
}

// The number the game finds a section or key name by: a CRC-32 of its letters, the last 1 to 3 of them filled up to 4 bytes
// with their count and then the first of them.
static unsigned mc_game_hash(const unsigned char* p, size_t n)
{
	unsigned crc = 0xFFFFFFFFu;
	size_t i, whole = n & ~(size_t)3, left = n & 3, all = left ? whole + 4 : whole;
	int bit;
	for (i = 0; i < all; i++) {
		crc ^= i < whole + left ? p[i] : i == whole + left ? (unsigned)left : p[whole];
		for (bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (crc & 1 ? 0xEDB88320u : 0u);
	}
	return ~crc;
}

// Does the game take the name d[s..e) for lit, though it is another one?
static int mc_twin(const unsigned char* d, size_t s, size_t e, unsigned hash, const char* lit)
{
	return hash == mc_game_hash((const unsigned char*)lit, strlen(lit)) && !mc_exact(d, s, e, lit);
}

static void mc_trim(const unsigned char* d, size_t* s, size_t* e)
{
	while (*s < *e && (d[*s] == ' ' || d[*s] == '\t')) (*s)++;
	while (*e > *s && (d[*e - 1] == ' ' || d[*e - 1] == '\t' || d[*e - 1] == '\r')) (*e)--;
}

// The next line from *pos (up to the line break; a final "\r" is left out). 0 at the end of the text.
static int mc_line(const unsigned char* d, size_t end, size_t* pos, size_t* ls, size_t* le)
{
	size_t p = *pos;
	if (p >= end) return 0;
	*ls = p;
	while (p < end && d[p] != '\n') p++;
	*le = p;
	*pos = p < end ? p + 1 : p;
	if (*le > *ls && d[*le - 1] == '\r') (*le)--;
	return 1;
}

// A line "key=value" (key and value trimmed). Comment lines (";") and lines with no "=" are not.
static int mc_pair(const unsigned char* d, size_t ls, size_t le, size_t* ks, size_t* ke, size_t* vs, size_t* ve)
{
	size_t eq = ls;
	mc_trim(d, &ls, &le);
	if (ls >= le || d[ls] == ';') return 0;
	eq = ls;
	while (eq < le && d[eq] != '=') eq++;
	if (eq >= le) return 0;
	*ks = ls; *ke = eq; *vs = eq + 1; *ve = le;
	mc_trim(d, ks, ke);
	mc_trim(d, vs, ve);
	return 1;
}

// The value of the first line "key=" in a section (the key spelled exactly so).
static int mc_get(const unsigned char* d, const mc_section* sec, const char* key, size_t* vs, size_t* ve)
{
	size_t pos = sec->body, ls, le, ks, ke;
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le))
		if (mc_pair(d, ls, le, &ks, &ke, vs, ve) && mc_exact(d, ks, ke, key)) return 1;
	return 0;
}

// A whole number d[s..e) of 1..9 digits.
static int mc_int(const unsigned char* d, size_t s, size_t e, long* out)
{
	long v = 0;
	size_t i;
	mc_trim(d, &s, &e);
	if (s >= e || e - s > 9) return 0;
	for (i = s; i < e; i++) { if (d[i] < '0' || d[i] > '9') return 0; v = v * 10 + (d[i] - '0'); }
	*out = v;
	return 1;
}

// "x,y,w,h" of whole numbers.
static int mc_four(const unsigned char* d, size_t s, size_t e, long v[4])
{
	int i;
	for (i = 0; i < 4; i++) {
		size_t c = s;
		while (c < e && d[c] != ',') c++;
		if (!mc_int(d, s, c, &v[i])) return 0;
		if (i < 3) { if (c >= e) return 0; s = c + 1; }
		else if (c != e) return 0;
	}
	return 1;
}

// ---------------------------------------------------------------- packed sections
static int mc_b64(int c)
{
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}

// Does the game read a packed section's lines as mc_unbase64 does? It copies each value into 128 bytes and drops the
// rest, skips a line with no name, and finds a line by a hash of its name, so a name that is there twice gives one
// line's text two times. So: values of 127 letters at most, and names that are whole numbers up to 99999 (no two of
// those share a hash), each once. The order is free. seen: scratch of 12,500 bytes.
static int mc_packed_lines(const unsigned char* d, const mc_section* sec, unsigned char* seen)
{
	size_t pos = sec->body, ls, le, ks, ke, vs, ve;
	long n;
	memset(seen, 0, 12500);
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve)) continue;   // blank, a comment, or refused by mc_unbase64
		if (ve - vs > MC_MAX_PACKED_LINE) return 0;
		if (ke - ks > 5 || (ke - ks > 1 && d[ks] == '0') || !mc_int(d, ks, ke, &n)) return 0;
		if (seen[n >> 3] & (1 << (n & 7))) return 0;
		seen[n >> 3] |= (unsigned char)(1 << (n & 7));
	}
	return 1;
}

// Decodes a packed section's lines ("1=<text>", "2=<text>" ...: the text of all of them in a row is one base64 stream)
// into a new buffer. Returns the length (0 = not base64 or empty), *mem the buffer (free it) or NULL when out of memory.
static size_t mc_unbase64(const unsigned char* d, const mc_section* sec, unsigned char** mem, int* nomem)
{
	size_t pos = sec->body, ls, le, ks, ke, vs, ve, i, n = 0, cap = (sec->end - sec->body) / 4 * 3 + 8;
	unsigned long acc = 0;
	int quad = 0, pad = 0, ended = 0;
	unsigned char* out = (unsigned char*)malloc(cap);
	*mem = out;
	*nomem = 0;
	if (!out) { *nomem = 1; return 0; }
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		size_t a = ls, b = le;
		mc_trim(d, &a, &b);
		if (a >= b) continue;                                   // a blank line
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve)) { if (d[a] == ';') continue; return 0; }
		for (i = vs; i < ve; i++) {
			int v;
			if (ended) return 0;                                // nothing may follow the padding
			if (d[i] == '=') {                                  // padding: only at the end of the stream, 1 or 2 of them
				if (quad < 2) return 0;
				pad++;
				if (quad + pad == 4) {
					if (pad == 1) { out[n++] = (unsigned char)(acc >> 10); out[n++] = (unsigned char)(acc >> 2); }
					else out[n++] = (unsigned char)(acc >> 4);
					ended = 1;
					quad = 0;
				}
				continue;
			}
			v = mc_b64(d[i]);
			if (v < 0 || pad || n + 3 > cap) return 0;          // not base64, or a letter after a single "="
			acc = ((acc << 6) | (unsigned long)v) & 0xFFFFFFu;
			if (++quad == 4) { out[n++] = (unsigned char)(acc >> 16); out[n++] = (unsigned char)(acc >> 8); out[n++] = (unsigned char)acc; acc = 0; quad = 0; }
		}
	}
	if (quad != 0) return 0;                                    // a cut-off quad (or a lone "=")
	return n;
}

// The game's theaters and how many terrain tiles each has: the sum of TilesInSet over [TileSet0000] .. in the theater's INI
// (temperatmd.ini ..., the same in every language). A tile past them, or an unknown theater, crashes the game
// while the map loads (tried 2026-12-20).
// expansion = the same with the Terrain Expansion 2.02a. Its snowmd.ini has [TileSet0173] twice; the smaller count is used.
static const struct { const char* name; long tiles, expansion; } mc_theaters[] = {
	{ "TEMPERATE", 838, 1096 }, { "SNOW", 964, 2299 }, { "URBAN", 1081, 1499 }, { "DESERT", 726, 1215 }, { "NEWURBAN", 1175, 2109 }, { "LUNAR", 198, 750 } };

// 1 = this PC has the Terrain Expansion (terrainpack_check said TP_OK). Each program that includes this file sets its own.
static int mc_terrain_pack;

// The tiles of each theater with this PC's pack, in mc_theaters' order, as packread.h counts them (packread_info.tiles), set
// beside mc_terrain_pack by a program that read the pack; mc_pack_read = 1 then. A 0 there: the pack has no list for that
// theater, so only the stock tiles. Not read: 2.02a's counts (the expansion column), the one pack taken so far.
static long mc_pack_tiles[6];
static int mc_pack_read;

// The first tile number of theater k past the pack's tiles. Without a pack: past 2.02a's, the pack a player could import, so
// that info.expansion still says whether it would help.
static long mc_pack_limit(int k)
{
	if (!mc_terrain_pack || !mc_pack_read) return mc_theaters[k].expansion;
	return mc_pack_tiles[k] > mc_theaters[k].tiles ? mc_pack_tiles[k] : mc_theaters[k].tiles;
}

// The tile numbers in the terrain's records, as the game reads them: 11 bytes each (cell x and y, 2 bytes each; the tile, 4
// bytes; sub-tile, height, ice), a record may go on in the next chunk, and cell 0,0 ends them.
// over: 1 = a tile past the stock ones, 2 = also past the pack's (mc_pack_limit).
typedef struct { long tiles, expansion; int at, ended, over; unsigned char rec[11]; } mc_tiles;

static void mc_tile_records(mc_tiles* t, const unsigned char* p, size_t n)
{
	while (n-- && !t->ended) {
		t->rec[t->at++] = *p++;
		if (t->at == 4 && !(t->rec[0] | t->rec[1] | t->rec[2] | t->rec[3])) t->ended = 1;
		if (t->at == 8) {
			unsigned long tile = (unsigned long)t->rec[4] | (unsigned long)t->rec[5] << 8 | (unsigned long)t->rec[6] << 16 | (unsigned long)t->rec[7] << 24;
			if (tile >= (unsigned long)t->tiles && tile != 0xFFFFul && tile != 0xFFFFFFFFul && t->over < 2)   // the last two: no tile
				t->over = tile >= (unsigned long)t->expansion ? 2 : 1;
		}
		if (t->at == 11) t->at = 0;
	}
}

// Unpacks every chunk of a packed section in turn into one 64 KB scratch buffer; *total gets the sum of their unpacked
// sizes, which must not pass `cap`. 1 = fine. lcw: the chunks are LCW, else LZO1X. tiles: the terrain's records, or NULL.
static int mc_chunks(const unsigned char* data, size_t len, int lcw, unsigned char* scratch, size_t cap, size_t* total, mc_tiles* tiles)
{
	size_t p = 0;
	*total = 0;
	if (len == 0) return 0;
	while (p < len) {
		size_t c, u;
		if (len - p < 4) return 0;
		c = (size_t)data[p] | ((size_t)data[p + 1] << 8);
		u = (size_t)data[p + 2] | ((size_t)data[p + 3] << 8);
		p += 4;
		if (c == 0 || u == 0 || c > len - p) return 0;
		if (u > MC_MAX_BLOCK || (lcw && c > MC_MAX_LCW)) return 0;   // the game has no room for it
		if (u > cap - *total) return 0;
		if (!(lcw ? mc_lcw(data + p, c, scratch, u) : mc_lzo1x(data + p, c, scratch, u))) return 0;
		if (tiles) mc_tile_records(tiles, scratch, u);
		*total += u;
		p += c;
	}
	return 1;
}

// ---------------------------------------------------------------- rules
static const char* const mc_normal[] = { "Basic", "Map", "Preview", "PreviewPack", "IsoMapPack5", "OverlayPack", "OverlayDataPack",
	"Waypoints", "Structures", "Units", "Infantry", "Aircraft", "Terrain", "Smudge", "CellTags", "Tags", "Triggers", "Events", "Actions",
	"TaskForces", "ScriptTypes", "TeamTypes", "AITriggerTypes", "AITriggerTypesEnable", "VariableNames", "Houses", "Header",
	"SpecialFlags", "Lighting", "Digest", "Ranking", "Tubes", "MultiplayerDialogSettings", "Briefing" };

typedef struct { size_t s, n; } mc_span;
#define MC_SET_SLOTS 131072u   // a power of 2; the set takes at most half of it

static unsigned mc_hash(const unsigned char* p, size_t n)
{
	unsigned h = 2166136261u;
	while (n--) { h ^= (unsigned)mc_lower(*p++); h *= 16777619u; }
	return h;
}

static int mc_same(const unsigned char* d, size_t as, size_t an, size_t bs, size_t bn)
{
	size_t i;
	if (an != bn) return 0;
	for (i = 0; i < an; i++) if (mc_lower(d[as + i]) != mc_lower(d[bs + i])) return 0;
	return 1;
}

static int mc_has(const unsigned char* d, const mc_span* tab, size_t s, size_t n)
{
	unsigned i = mc_hash(d + s, n) & (MC_SET_SLOTS - 1);
	while (tab[i].n) { if (mc_same(d, tab[i].s, tab[i].n, s, n)) return 1; i = (i + 1) & (MC_SET_SLOTS - 1); }
	return 0;
}

// Adds the values of one section's lines ("0=Americans", "7=059E871C") to the set.
static void mc_collect(const unsigned char* d, const mc_section* sec, mc_span* tab, size_t* count)
{
	size_t pos = sec->body, ls, le, ks, ke, vs, ve;
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		unsigned i;
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve) || vs >= ve || *count >= MC_SET_SLOTS / 2) continue;
		if (mc_has(d, tab, vs, ve - vs)) continue;
		i = mc_hash(d + vs, ve - vs) & (MC_SET_SLOTS - 1);
		while (tab[i].n) i = (i + 1) & (MC_SET_SLOTS - 1);
		tab[i].s = vs; tab[i].n = ve - vs;
		(*count)++;
	}
}

// A stock yard section: [NAYARD], [GAYARD] or [YAYARD] with only Name, UIName and TechLevel lines. Half of the stock maps
// carry them (they hide a yard from the build menu on land maps, or show it on water maps); they are not a rules change.
static int mc_stock_yard(const unsigned char* d, const mc_section* sec)
{
	size_t pos = sec->body, ls, le, ks, ke, vs, ve;
	if (!(mc_eq(d, sec->name, sec->name + sec->name_len, "NAYARD") || mc_eq(d, sec->name, sec->name + sec->name_len, "GAYARD")
		|| mc_eq(d, sec->name, sec->name + sec->name_len, "YAYARD"))) return 0;
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le))
		if (mc_pair(d, ls, le, &ks, &ke, &vs, &ve) && !(mc_eq(d, ks, ke, "Name") || mc_eq(d, ks, ke, "UIName") || mc_eq(d, ks, ke, "TechLevel"))) return 0;
	return 1;
}

// A lamp's light: a section of the five Light lines (and Name / Image) only. It changes how a lamp looks, not how the game plays;
// 14 stock maps carry some ([INYELWLAMP], [NEGLAMP] ...).
static int mc_light_only(const unsigned char* d, const mc_section* sec)
{
	static const char* const keys[] = { "LightVisibility", "LightIntensity", "LightRedTint", "LightGreenTint", "LightBlueTint" };
	size_t pos = sec->body, ls, le, ks, ke, vs, ve, k;
	int lights = 0;
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve)) continue;
		for (k = 0; k < sizeof keys / sizeof keys[0] && !mc_eq(d, ks, ke, keys[k]); k++) {}
		if (k < sizeof keys / sizeof keys[0]) lights = 1;
		else if (!(mc_eq(d, ks, ke, "Name") || mc_eq(d, ks, ke, "Image"))) return 0;
	}
	return lights;
}

// A section one of the file's own lists names: is it what the list says? Else a map could list "General" as a team and hide
// its [General] section. Teams, task forces and scripts have an id of 8 hex digits, the first 0 to 9 (and "-G" for the
// game's own): no section of the rules has such a name. A house is one of the game's countries and holds a house's lines.
static int mc_listed(const unsigned char* d, const mc_section* sec)
{
	static const char* const houses[] = { "Neutral", "Special", "Americans", "Alliance", "French", "Germans", "British", "Africans", "Arabs",
		"Confederation", "Russians", "YuriCountry", "GDI", "Nod" };
	static const char* const lines[] = { "Country", "TechLevel", "Credits", "IQ", "Edge", "PlayerControl", "Color", "Allies", "PercentBuilt",
		"NodeCount", "UIName", "RatioAITriggerTeam", "RatioTeamAircraft", "RatioTeamInfantry", "RatioTeamUnits" };
	size_t s = sec->name, n = sec->name_len, pos = sec->body, ls, le, ks, ke, vs, ve, i;
	long node;
	for (i = 0; i < 8 && i < n && ((d[s + i] >= '0' && d[s + i] <= '9') || (i && d[s + i] >= 'A' && d[s + i] <= 'F')); i++) {}
	if (i == 8 && (n == 8 || mc_exact(d, s + 8, s + n, "-G"))) return 1;
	for (i = 0; i < sizeof houses / sizeof houses[0] && !mc_exact(d, s, s + n, houses[i]); i++) {}
	if (i == sizeof houses / sizeof houses[0]) return 0;
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve) || mc_int(d, ks, ke, &node)) continue;   // a number: a building of its base
		for (i = 0; i < sizeof lines / sizeof lines[0] && !mc_eq(d, ks, ke, lines[i]); i++) {}
		if (i == sizeof lines / sizeof lines[0]) return 0;
	}
	return 1;
}

static void mc_find_rules(const unsigned char* d, const mc_section* secs, size_t count, mapcheck_info* info, mc_span* tab)
{
	size_t i, j, listed = 0;
	static const char* const lists[] = { "Houses", "TeamTypes", "TaskForces", "ScriptTypes" };
	for (i = 0; i < count; i++)
		for (j = 0; j < sizeof lists / sizeof lists[0]; j++)
			if (mc_eq(d, secs[i].name, secs[i].name + secs[i].name_len, lists[j])) mc_collect(d, &secs[i], tab, &listed);
	for (i = 0; i < count; i++) {
		size_t k, n = secs[i].name_len;
		int normal = 0;
		for (k = 0; k < sizeof mc_normal / sizeof mc_normal[0] && !normal; k++)
			normal = mc_eq(d, secs[i].name, secs[i].name + n, mc_normal[k]);
		if (normal || mc_stock_yard(d, &secs[i]) || mc_light_only(d, &secs[i]) || (mc_has(d, tab, secs[i].name, n) && mc_listed(d, &secs[i]))) continue;
		info->rules_changed = 1;
		if (n > sizeof info->rules_section - 1) n = sizeof info->rules_section - 1;
		memcpy(info->rules_section, d + secs[i].name, n);
		info->rules_section[n] = 0;
		return;
	}
}

// Objects placed on the map that the game will leave out: their type is in no list of the stock game (stocknames.h) and in
// none of the map's own. The map's lists are read only when a name isn't stock, which few maps have. tab is cleared here.
static void mc_find_missing(const unsigned char* d, const mc_section* secs, size_t count, mapcheck_info* info, mc_span* tab)
{
	static const struct { const char* section; int list, value; } placed[] = { { "Infantry", SN_INFANTRY, 1 }, { "Units", SN_VEHICLE, 1 },
		{ "Aircraft", SN_AIRCRAFT, 1 }, { "Structures", SN_BUILDING, 1 }, { "Terrain", SN_TERRAIN, 0 } };
	size_t i, j, k, own = 0;
	int listed = 0;
	for (i = 0; i < count; i++)
		for (j = 0; j < sizeof placed / sizeof placed[0]; j++) {
			size_t pos = secs[i].body, ls, le, ks, ke, vs, ve;
			if (!mc_exact(d, secs[i].name, secs[i].name + secs[i].name_len, placed[j].section)) continue;
			while (pos < secs[i].end && mc_line(d, secs[i].end, &pos, &ls, &le)) {
				size_t s, e;
				int n = placed[j].value;
				if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve)) continue;
				for (s = vs; n && s < ve; s++) if (d[s] == ',') n--;
				if (n) continue;
				for (e = s; e < ve && d[e] != ',' && d[e] != ';'; e++) {}
				mc_trim(d, &s, &e);
				if (s >= e || sn_has(placed[j].list, mc_hash(d + s, e - s))) continue;
				if (!listed) {
					listed = 1;
					memset(tab, 0, MC_SET_SLOTS * sizeof(mc_span));
					for (k = 0; k < count * SN_LISTS; k++)
						if (mc_exact(d, secs[k / SN_LISTS].name, secs[k / SN_LISTS].name + secs[k / SN_LISTS].name_len, sn_lists[k % SN_LISTS])) mc_collect(d, &secs[k / SN_LISTS], tab, &own);
				}
				if (!mc_has(d, tab, s, e - s)) info->missing++;
			}
		}
}

// Is a key twice in a section? Of two such lines mc_get takes the first, the game perhaps the other.
static int mc_repeats(const unsigned char* d, const mc_section* sec, mc_span* tab)
{
	size_t pos = sec->body, ls, le, ks, ke, vs, ve, count = 0;
	memset(tab, 0, MC_SET_SLOTS * sizeof(mc_span));
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		unsigned i;
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve) || ks >= ke) continue;   // the game skips a line with no key
		if (count == MC_SET_SLOTS / 2 || mc_has(d, tab, ks, ke - ks)) return 1;
		i = mc_hash(d + ks, ke - ks) & (MC_SET_SLOTS - 1);
		while (tab[i].n) i = (i + 1) & (MC_SET_SLOTS - 1);
		tab[i].s = ks; tab[i].n = ke - ks;
		count++;
	}
	return 0;
}

// Has a section a key the game takes for one this check reads ("Size" ...), though it is another name?
static int mc_key_twin(const unsigned char* d, const mc_section* sec)
{
	static const char* const keys[] = { "Size", "Name", "MinPlayer", "MaxPlayer", "Theater" };
	size_t pos = sec->body, ls, le, ks, ke, vs, ve, k;
	while (pos < sec->end && mc_line(d, sec->end, &pos, &ls, &le)) {
		unsigned hash;
		if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve)) continue;
		hash = mc_game_hash(d + ks, ke - ks);
		for (k = 0; k < sizeof keys / sizeof keys[0]; k++) if (mc_twin(d, ks, ke, hash, keys[k])) return 1;
	}
	return 0;
}

// ---------------------------------------------------------------- lists the game reads without a check
// The game reads a line of [Structures], [Units], [Infantry] and [Aircraft], and a house's base list, into a 128-byte
// buffer and takes its values one after the other with strtok, without looking whether the next one is there: a line
// with too few hands a null text to atoi, and the game crashes while the map loads.
// These count the values as the game does: the comment after ';' cut off, the rest trimmed, its first 127 bytes kept,
// empty values between two commas skipped.
static int mc_values(const unsigned char* d, size_t vs, size_t ve)
{
	size_t i, end;
	int n = 0, in = 0;
	for (end = vs; end < ve && d[end] != ';'; end++) {}
	mc_trim(d, &vs, &end);
	if (end - vs > 127) end = vs + 127;
	for (i = vs; i < end; i++) {
		if (d[i] == ',') in = 0;
		else if (!in) { in = 1; n++; }
	}
	return n;
}

// The n-th of those values (0 = the first) as the game's atoi reads it, clamped to -1..1000: a sign, then digits.
static int mc_value_int(const unsigned char* d, size_t vs, size_t ve, int n)
{
	size_t i, end;
	int in = 0, neg = 0, v = 0;
	for (end = vs; end < ve && d[end] != ';'; end++) {}
	mc_trim(d, &vs, &end);
	if (end - vs > 127) end = vs + 127;
	for (i = vs; i < end; i++) {
		if (d[i] == ',') { in = 0; continue; }
		if (in) continue;
		in = 1;
		if (n--) continue;
		while (i < end && (d[i] == ' ' || (d[i] >= 9 && d[i] <= 13))) i++;
		if (i < end && (d[i] == '-' || d[i] == '+')) neg = d[i++] == '-';
		for (; i < end && d[i] >= '0' && d[i] <= '9'; i++) if (v < 1000) v = v * 10 + (d[i] - '0');
		return neg && v ? -1 : v < 1000 ? v : 1000;
	}
	return 0;
}

// A number as the game's INI reader takes it: "$hex", "hex" ending in h, else atoi (sign, then digits up to the first
// other letter). The comment is cut off first. Clamped to 0..10,000,000 here; that is all a count needs.
static long mc_ini_int(const unsigned char* d, size_t vs, size_t ve)
{
	size_t end;
	long v = 0;
	int neg = 0, hex = 0;
	for (end = vs; end < ve && d[end] != ';'; end++) {}
	mc_trim(d, &vs, &end);
	if (vs < end && d[vs] == '$') { hex = 1; vs++; }
	else if (end > vs && (d[end - 1] == 'h' || d[end - 1] == 'H')) { hex = 1; end--; }
	if (!hex && vs < end && (d[vs] == '-' || d[vs] == '+')) { neg = d[vs] == '-'; vs++; }
	for (; vs < end; vs++) {
		int c = mc_lower(d[vs]), digit = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (digit < 0) break;
		v = v * (hex ? 16 : 10) + digit;
		if (v > 10000000) v = 10000000;
	}
	return neg ? -v : v;
}

// 1 = a line of an object list, or a house's base list, has fewer values than the game reads without a check:
//   [Structures], [Units], [Aircraft]  house, type, strength, x, y, facing        (one fewer, a single cell number,
//   [Infantry]                         house, type, strength, x, y, sub-position   in a map older than NewINIFormat=4)
//   (the last value of an [Infantry] line picks one of five places in the cell from a table, also without a check: 2 =
//   it is not 0 to 4, and the game would read past the table)
//   a section with NodeCount=N         lines 000 .. N-1, each building type, x, y; a missing one is read as empty
static int mc_short_lists(const unsigned char* d, const mc_section* secs, size_t count, const mc_section* basic)
{
	static const char* const lists[] = { "Structures", "Units", "Infantry", "Aircraft" };
	size_t i, j, vs, ve, pos, ls, le, ks, ke;
	int need = 6;
	if (mc_get(d, basic, "NewINIFormat", &vs, &ve) && mc_ini_int(d, vs, ve) < 4) need = 5;
	for (i = 0; i < count; i++) {
		long nodes, lines = 0, seen = 0;
		unsigned char* got;
		for (j = 0; j < sizeof lists / sizeof lists[0]; j++) {
			if (!mc_exact(d, secs[i].name, secs[i].name + secs[i].name_len, lists[j])) continue;
			pos = secs[i].body;
			while (pos < secs[i].end && mc_line(d, secs[i].end, &pos, &ls, &le))
				if (mc_pair(d, ls, le, &ks, &ke, &vs, &ve) && ks < ke && vs < ve) {
					int spot;
					if (mc_values(d, vs, ve) < need) return 1;
					if (j == 2 && ((spot = mc_value_int(d, vs, ve, need - 1)) < 0 || spot > 4)) return 2;
				}
		}
		// a base list: every line 000 .. NodeCount-1 there, with 3 values or more
		if (!mc_get(d, &secs[i], "NodeCount", &vs, &ve) || (nodes = mc_ini_int(d, vs, ve)) <= 0) continue;
		pos = secs[i].body;
		while (pos < secs[i].end && mc_line(d, secs[i].end, &pos, &ls, &le)) lines++;
		if (nodes > lines) return 1;   // not every one of them can be there
		got = (unsigned char*)calloc((size_t)nodes, 1);
		if (!got) return 1;
		pos = secs[i].body;
		while (pos < secs[i].end && mc_line(d, secs[i].end, &pos, &ls, &le)) {
			long n = 0;
			size_t k;
			if (!mc_pair(d, ls, le, &ks, &ke, &vs, &ve) || ke - ks < 3 || ke - ks > 8) continue;
			for (k = ks; k < ke && d[k] >= '0' && d[k] <= '9'; k++) n = n * 10 + (d[k] - '0');
			// the game asks for the key "%03d": three digits, or more with no leading 0
			if (k != ke || (ke - ks > 3 && d[ks] == '0') || n >= nodes || vs >= ve) continue;
			if (mc_values(d, vs, ve) < 3) { free(got); return 1; }
			if (!got[n]) { got[n] = 1; seen++; }
		}
		free(got);
		if (seen < nodes) return 1;
	}
	return 0;
}

// ---------------------------------------------------------------- the check
enum { MC_S_MAP, MC_S_BASIC, MC_S_ISO, MC_S_OVL, MC_S_OVD, MC_S_PREVIEW, MC_S_PREVPACK, MC_S_WAY, MC_S_COUNT };

static mapcheck_result mc_check(const unsigned char* d, size_t size, mapcheck_info* info, int unpack)
{
	static const char* const core[MC_S_COUNT] = { "Map", "Basic", "IsoMapPack5", "OverlayPack", "OverlayDataPack", "Preview", "PreviewPack", "Waypoints" };
	mapcheck_result r = MC_OK;
	mc_section* secs = NULL;
	mc_span* tab = NULL;
	unsigned char* scratch = NULL;
	unsigned char* data = NULL;
	long found[MC_S_COUNT], any[MC_S_COUNT], sz[4], v, lo = 0, hi = 0;
	size_t count = 0, pos, ls, le, vs, ve, total, cap, len;
	int k, nomem, starts;
	unsigned hash, known[sizeof mc_normal / sizeof mc_normal[0]];
	mapcheck_info local;
	mc_tiles tiles;

	if (!info) info = &local;
	memset(info, 0, sizeof *info);
	if (size == 0) return MC_EMPTY;
	if (size > MC_MAX_SIZE) return MC_TOO_BIG;
	{
		const unsigned char* nul = (const unsigned char*)memchr(d, 0, size);
		if (nul) { mc_at(d, size, (size_t)(nul - d), info); return MC_NUL; }
	}
	// The game skips every control character at the start of a line and drops a CR wherever it is; mc_line and mc_trim
	// don't, so a section or a value could be hidden from this check.
	for (pos = 0; pos < size; pos++) {
		if (d[pos] >= 0x20 || d[pos] == '\t' || d[pos] == '\n') continue;
		if (d[pos] != '\r' || (pos + 1 < size && d[pos + 1] != '\n')) { mc_at(d, size, pos, info); return MC_CONTROL; }
	}
	// The game drops a last line that no line end follows: what was in it is not there (a map that ends inside its terrain so
	// has a piece missing), and nothing in it can do harm.
	while (size && d[size - 1] != '\n') size--;
	for (k = 0; k < MC_S_COUNT; k++) found[k] = any[k] = -1;   // found: spelled exactly; any: in any case

	for (k = 0; k < (int)(sizeof mc_normal / sizeof mc_normal[0]); k++) known[k] = mc_game_hash((const unsigned char*)mc_normal[k], strlen(mc_normal[k]));

	secs = (mc_section*)malloc(sizeof(mc_section) * MC_MAX_SECTIONS);
	if (!secs) return MC_NOMEM;
	// the lines: section headers, the line cap
	pos = 0;
	while (mc_line(d, size, &pos, &ls, &le)) {
		size_t a = ls, b = le, close;
		// one long line is let through: "Briefing=" in [Basic], which many map tools write longer. The game keeps its first 511
		// bytes, drops the rest (never reads it as a line of its own) and shows a multiplayer map's briefing nowhere.
		if (le - ls > MC_MAX_LINE && !(le - ls <= MC_MAX_BRIEFING && count && (long)(count - 1) == found[MC_S_BASIC]
			&& memcmp(d + ls, "Briefing=", 9) == 0)) { mc_at(d, size, ls, info); r = MC_LONG_LINE; goto done; }
		mc_trim(d, &a, &b);
		if (a >= b || d[a] != '[') continue;
		for (close = a + 1; close < b && d[close] != ']'; close++) {}
		if (close >= b) continue;
		if (count == MC_MAX_SECTIONS) { r = MC_MANY_SECTIONS; goto done; }
		if (count) secs[count - 1].end = ls;
		secs[count].name = a + 1; secs[count].name_len = close - a - 1;
		secs[count].body = pos; secs[count].end = size;
		for (k = 0; k < MC_S_COUNT; k++) {
			if (!mc_eq(d, secs[count].name, secs[count].name + secs[count].name_len, core[k])) continue;
			if (any[k] >= 0) { r = MC_DUPLICATE; goto done; }
			any[k] = (long)count;
			if (mc_exact(d, secs[count].name, secs[count].name + secs[count].name_len, core[k])) found[k] = (long)count;
		}
		hash = mc_game_hash(d + secs[count].name, secs[count].name_len);
		for (k = 0; k < (int)(sizeof mc_normal / sizeof mc_normal[0]); k++)
			if (hash == known[k] && !mc_exact(d, secs[count].name, secs[count].name + secs[count].name_len, mc_normal[k])) { r = MC_NAME_TWIN; goto done; }
		count++;
	}
	if (found[MC_S_MAP] < 0) { r = MC_NO_MAP; goto done; }
	if (found[MC_S_BASIC] < 0) { r = MC_NO_BASIC; goto done; }
	if (found[MC_S_ISO] < 0) { r = MC_NO_ISO; goto done; }
	tab = (mc_span*)malloc(MC_SET_SLOTS * sizeof(mc_span));
	if (!tab) { r = MC_NOMEM; goto done; }
	if (mc_repeats(d, &secs[found[MC_S_MAP]], tab) || mc_repeats(d, &secs[found[MC_S_BASIC]], tab)
		|| (found[MC_S_PREVIEW] >= 0 && mc_repeats(d, &secs[found[MC_S_PREVIEW]], tab))) { r = MC_REPEATED_LINE; goto done; }
	if (mc_key_twin(d, &secs[found[MC_S_MAP]]) || mc_key_twin(d, &secs[found[MC_S_BASIC]])
		|| (found[MC_S_PREVIEW] >= 0 && mc_key_twin(d, &secs[found[MC_S_PREVIEW]]))) { r = MC_NAME_TWIN; goto done; }
	// the title the game's map list shows ([Basic] Name, read into 64 bytes); the file name is never shown
	if (mc_get(d, &secs[found[MC_S_BASIC]], "Name", &vs, &ve)) {
		size_t n = 0;
		for (; vs < ve && d[vs] != ';' && n < sizeof info->title - 1; vs++) info->title[n++] = (char)d[vs];
		while (n && info->title[n - 1] == ' ') n--;
		info->title[n] = 0;
	}

	// a single-player mission; MultiplayerOnly as the game reads a yes/no: by its first letter (1, Y or T is yes)
	if (mc_get(d, &secs[found[MC_S_BASIC]], "Player", &vs, &ve)) {
		size_t e;
		for (e = vs; e < ve && d[e] != ';'; e++) {}
		mc_trim(d, &vs, &e);
		if (vs < e && (!mc_get(d, &secs[found[MC_S_BASIC]], "MultiplayerOnly", &vs, &ve) || vs >= ve || !strchr("1YyTt", d[vs]))) { r = MC_MISSION; goto done; }
	}

	// [Map] Size=x,y,w,h
	if (!mc_get(d, &secs[found[MC_S_MAP]], "Size", &vs, &ve) || !mc_four(d, vs, ve, sz)
		|| sz[2] < MC_MIN_DIM || sz[2] > MC_MAX_DIM || sz[3] < MC_MIN_DIM || sz[3] > MC_MAX_DIM || sz[0] > MC_MAX_DIM || sz[1] > MC_MAX_DIM) { r = MC_BAD_SIZE; goto done; }
	info->width = (int)sz[2];
	info->height = (int)sz[3];

	// [Map] Theater: the game takes TEMPERATE when there is none, and looks a name up in any case
	memset(&tiles, 0, sizeof tiles);
	tiles.tiles = mc_theaters[0].tiles;
	tiles.expansion = mc_pack_limit(0);
	if (mc_get(d, &secs[found[MC_S_MAP]], "Theater", &vs, &ve)) {
		size_t e;
		for (e = vs; e < ve && d[e] != ';'; e++) {}
		mc_trim(d, &vs, &e);
		for (k = 0; vs < e && k < (int)(sizeof mc_theaters / sizeof mc_theaters[0]) && !mc_eq(d, vs, e, mc_theaters[k].name); k++) {}
		if (k == (int)(sizeof mc_theaters / sizeof mc_theaters[0])) { r = MC_NO_TERRAIN; goto done; }
		tiles.tiles = mc_theaters[k].tiles;
		tiles.expansion = mc_pack_limit(k);
	}

	// players: the stock maps have neither key and the game reads neither (the start waypoints decide); other clients write
	// MinPlayer=1, so only a number that is no player count is refused
	if (mc_get(d, &secs[found[MC_S_BASIC]], "MinPlayer", &vs, &ve)) { if (!mc_int(d, vs, ve, &lo) || lo < 1 || lo > 8) { r = MC_BAD_PLAYERS; goto done; } }
	if (mc_get(d, &secs[found[MC_S_BASIC]], "MaxPlayer", &vs, &ve)) { if (!mc_int(d, vs, ve, &hi) || hi < 1 || hi > 8) { r = MC_BAD_PLAYERS; goto done; } }
	starts = 0;
	if (found[MC_S_WAY] >= 0) {
		const mc_section* w = &secs[found[MC_S_WAY]];
		size_t ks, ke, ws, we, p = w->body;
		int seen = 0;
		while (p < w->end && mc_line(d, w->end, &p, &ls, &le))
			if (mc_pair(d, ls, le, &ks, &ke, &ws, &we) && ws < we && mc_int(d, ks, ke, &v) && v >= 0 && v <= 7) seen |= 1 << v;
		for (k = 0; k < 8; k++) starts += (seen >> k) & 1;
	}
	info->starts = starts;
	if (starts < 2) { r = MC_FEW_STARTS; goto done; }
	k = mc_short_lists(d, secs, count, &secs[found[MC_S_BASIC]]);
	if (k) { r = k == 2 ? MC_BAD_SPOT : MC_SHORT_LIST; goto done; }

	// the packed sections: base64, then every chunk unpacked and counted
	scratch = (unsigned char*)malloc(65536 + 16);
	if (!scratch) { r = MC_NOMEM; goto done; }
	for (k = 0; unpack && k < 4; k++) {
		static const int which[4] = { MC_S_ISO, MC_S_OVL, MC_S_OVD, MC_S_PREVPACK };
		static const mapcheck_result bad[4] = { MC_BAD_ISO, MC_BAD_OVERLAY, MC_BAD_OVERLAY, MC_BAD_PREVIEW };
		if (found[which[k]] < 0) { if (k == 0) { r = MC_NO_ISO; goto done; } continue; }
		if (!mc_packed_lines(d, &secs[found[which[k]]], scratch)) { r = MC_PACKED_LINE; goto done; }
		len = mc_unbase64(d, &secs[found[which[k]]], &data, &nomem);
		if (nomem) { r = MC_NOMEM; goto done; }
		if (!len) { r = MC_BAD_BASE64; goto done; }
		if (k == 0) cap = (size_t)((2 * sz[2] - 1) * sz[3]) * 11 + 64;
		else if (k == 3) {
			long pv[4];
			if (found[MC_S_PREVIEW] < 0 || !mc_get(d, &secs[found[MC_S_PREVIEW]], "Size", &vs, &ve) || !mc_four(d, vs, ve, pv)
				|| pv[2] < 1 || pv[3] < 1 || pv[2] > 4096 || pv[3] > 4096) { r = MC_BAD_PREVIEW; goto done; }
			cap = (size_t)pv[2] * (size_t)pv[3] * 3;
		} else cap = MC_OVERLAY_BYTES;
		// A preview whose first chunk says it is longer than the whole section: how map makers hide a map's picture. The game
		// compares the two before it unpacks anything and leaves the picture black.
		if (k == 3 && len >= 4 && ((size_t)data[0] | (size_t)data[1] << 8) > len - 4) { free(data); data = NULL; continue; }
		if (!mc_chunks(data, len, k == 1 || k == 2, scratch, cap, &total, k == 0 ? &tiles : NULL)) { r = bad[k]; goto done; }
		if ((k == 1 || k == 2) && total != MC_OVERLAY_BYTES) { r = bad[k]; goto done; }
		if (k == 3 && total != cap) { r = bad[k]; goto done; }
		if (k == 0 && total < 11) { r = bad[k]; goto done; }
		if (k == 0) info->expansion = tiles.over == 1;
		if (k == 0 && tiles.over > (mc_terrain_pack ? 1 : 0)) { r = MC_NO_TERRAIN; goto done; }
		free(data);
		data = NULL;
	}

	mc_find_missing(d, secs, count, info, tab);

	// rules
	memset(tab, 0, MC_SET_SLOTS * sizeof(mc_span));
	mc_find_rules(d, secs, count, info, tab);
done:
	free(tab);
	free(data);
	free(scratch);
	free(secs);
		return r;
}

// The whole check: for a file about to be added (import, download).
static mapcheck_result mapcheck_run(const unsigned char* d, size_t size, mapcheck_info* info)
{
	return mc_check(d, size, info, 1);
}

// Everything but the packed sections (terrain, overlay, preview), which take most of the time: for listing maps that
// are in the game folder already (their title, "rules changed"). MC_OK here doesn't mean the terrain unpacks.
static mapcheck_result mapcheck_look(const unsigned char* d, size_t size, mapcheck_info* info)
{
	return mc_check(d, size, info, 0);
}

#undef MC_IN
#undef MC_LIT
#undef MC_BACK
#undef MC_ROOM

#endif
