// Battle Lab: reads a terrain pack someone brought (one or more .mix files that belong together) before the game may open it.
//
// Header only, plain C that also compiles as C++, like mapcheck.h. It works on the files' bytes in memory (a mapped view will do) and
// never writes to them.
//
//   packread_file files[] = { { bytes, size }, ... };   // the file that wins comes first: expandmd07.mix before expandmd06.mix, as in the game
//   packread_info info;
//   packread_result r = packread_run(files, count, &info);
//   r == PR_OK: info.tiles[t] = how many tiles theater t has with the pack (0 = the pack has no list for it: the game's own counts),
//               in the order of packread_theaters; info.ids = the names (as the archive's numbers) of the terrain in it, sorted.
//               packread_uses(&info, id) says whether an entry is terrain. packread_free(&info) when done.
//
// What is checked:
//   archive     plain .mix files (the two known packs are); an encrypted one is refused, so is one whose list or entries lie outside the file.
//   lists       a theater's list (temperatmd.ini ...) has [TileSet0000] on without a gap; TilesInSet as the game reads it. No theater may
//               have fewer tiles than the stock game: its own maps use them all. A set that is there twice counts with its smaller number.
//   terrain     only what the lists name is terrain: the lists themselves, the tiles (<FileName>01.tem, 01a.tem ...), their animations
//               (Tile01Anim=NAME, NAME.tem) and the terrain palette (isotem.pal). Everything else in the archive (rules, art, pictures of
//               buildings) is counted in info.other, and is not for the game.
//   numbers     the game looks these up in tables of its own without a look at their size, so
//               they must fit: at most 255 sets, 5 sets that cast shadows (of up to 40 tiles), MarbleMadness a set of the list, the sets of
//               [General] that the ground's edges, ramps and falling cliffs come from with as many tiles as are counted from their first
//               (pr_sets_ok); in a tile, a cell's terrain type 0..15 and ramp 0..20, and at most 119 cells.
//   writing     what the game would read otherwise than we do is "damaged": a number written as hex, a known name in other capitals, a
//               line over 500 letters, a zero byte or a lone carriage return.
//   tiles       every tile's own table is inside its file: the game follows those offsets without a look.
//   animations  the same for every animation's frames.
//   work        a list can name one entry a million times, and a picture's lines can overlap, so that a made-up pack would keep us busy for
//               days: more than four times the pack's size in bytes looked at is "damaged" (the known packs take less than one).
// NOT checked: that every tile a list names has a file (the stock archives hold many of them, and they aren't at hand here), and that a
//               tile's variants (01a ...) have a cell wherever the tile has one: the stock game has one that doesn't (ovrpsb03a.ubn).
#ifndef BATTLELAB_PACKREAD_H
#define BATTLELAB_PACKREAD_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define PR_THEATERS 6
#define PR_MAX_FILES 8
#define PR_MAX_TILES 20000   // in one theater; the biggest list known has 2,315
#define PR_MAX_SETS 255      // the game's table has 256 places and takes one more than there are sets; the biggest list known has 208
#define PR_MAX_CASTERS 5
#define PR_MAX_CASTER_TILES 40
#define PR_MAX_CELLS 119     // cells of one tile that are there: the game's list has 120 places, the last for its end; 48 is the most known
#define PR_MAX_LINE 500      // the game reads 511 letters of a line

typedef enum { PR_OK, PR_NOT_MIX, PR_LOCKED, PR_DAMAGED, PR_NO_TERRAIN, PR_FEWER, PR_NOMEM } packread_result;

typedef struct { const unsigned char* data; size_t size; } packread_file;

typedef struct {
	long tiles[PR_THEATERS];
	int entries, other;     // entries under different names, and those of them that aren't terrain
	unsigned long* ids;     // the terrain, sorted
	int idCount;
	unsigned long bad;      // PR_DAMAGED: the entry it is about, or 0
} packread_info;

// In mapcheck.h's order (mc_theaters), with the stock counts from there.
static const struct { const char* name; const char* list; const char* ext; long stock; } packread_theaters[PR_THEATERS] = {
	{ "TEMPERATE", "temperatmd.ini", "tem", 838 }, { "SNOW", "snowmd.ini", "sno", 964 }, { "URBAN", "urbanmd.ini", "urb", 1081 },
	{ "DESERT", "desertmd.ini", "des", 726 }, { "NEWURBAN", "urbannmd.ini", "ubn", 1175 }, { "LUNAR", "lunarmd.ini", "lun", 198 } };

typedef struct { unsigned long id; const unsigned char* data; size_t size; } pr_entry;

static const char* packread_id(packread_result r)
{
	static const char* const ids[] = { "ok", "not-mix", "locked", "damaged", "no-terrain", "fewer-tiles", "no-memory" };
	return ids[r];
}

static unsigned long pr_u16(const unsigned char* p) { return (unsigned long)p[0] | (unsigned long)p[1] << 8; }
static unsigned long pr_u32(const unsigned char* p) { return pr_u16(p) | pr_u16(p + 2) << 16; }

// The number a .mix knows a name by (scripts/mix.py mix_id): CRC-32 of the capitals, filled up to four letters in Westwood's way.
static unsigned long pr_name_id(const char* name)
{
	unsigned char s[72];
	unsigned long c = 0xFFFFFFFFul;
	size_t n = strlen(name), i, whole = n & ~(size_t)3;
	int k;
	if (n > 64) return 0;
	for (i = 0; i < n; i++) s[i] = (unsigned char)(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]);
	if (n & 3) {
		size_t const left = n & 3;
		s[n] = (unsigned char)left;
		for (i = n + 1; i < whole + 4; i++) s[i] = s[whole];
		n = whole + 4;
	}
	for (i = 0; i < n; i++) for (c ^= s[i], k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320ul : c >> 1;
	return c ^ 0xFFFFFFFFul;
}

// The sort orders are __cdecl, as qsort wants: the game's DLL, which reads packs too, calls __stdcall by default.
static int __cdecl pr_by_id(const void* a, const void* b)
{
	unsigned long const x = ((const pr_entry*)a)->id, y = ((const pr_entry*)b)->id;
	const unsigned char* const p = ((const pr_entry*)a)->data; const unsigned char* const q = ((const pr_entry*)b)->data;
	return x != y ? (x < y ? -1 : 1) : p < q ? -1 : p > q;
}

static int __cdecl pr_by_number(const void* a, const void* b)
{
	unsigned long const x = *(const unsigned long*)a, y = *(const unsigned long*)b;
	return x < y ? -1 : x > y;
}

static const pr_entry* pr_find(const pr_entry* e, int count, unsigned long id)
{
	int lo = 0, hi = count;
	while (lo < hi) { int const mid = lo + (hi - lo) / 2; if (e[mid].id < id) lo = mid + 1; else hi = mid; }
	return lo < count && e[lo].id == id ? e + lo : NULL;
}

// One archive's list of entries. out NULL: only checks it. *count gets how many.
static packread_result pr_archive(const packread_file* f, pr_entry* out, int* count)
{
	size_t at = 0, body, n, i;
	*count = 0;
	if (f->size < 10) return PR_NOT_MIX;
	if (!pr_u16(f->data)) {
		unsigned long const flags = pr_u32(f->data);
		if (flags & ~0x30000ul) return PR_NOT_MIX;
		if (flags & 0x20000ul) return PR_LOCKED;
		at = 4;
	}
	n = pr_u16(f->data + at);
	body = at + 6 + n * 12;
	if (!n || body > f->size || pr_u32(f->data + at + 2) > f->size - body) return PR_NOT_MIX;
	for (i = 0; i < n; i++) {
		const unsigned char* const p = f->data + at + 6 + i * 12;
		size_t const from = pr_u32(p + 4), size = pr_u32(p + 8);
		if (from > f->size - body || size > f->size - body - from) return PR_NOT_MIX;
		if (out) { out[i].id = pr_u32(p); out[i].data = f->data + body + from; out[i].size = size; }
	}
	*count = (int)n;
	return PR_OK;
}

// A tile file: how many cells wide and high, 60, 30, an offset per cell (0 = none), then the cells: 52 bytes, 900 of picture, and by
// its flags a depth picture (2) and a part that sticks out (1), at offsets from the cell.
static int pr_tile_ok(const unsigned char* d, size_t size, unsigned long long* work)
{
	unsigned long w, h, i, cells = 0;
	if (size < 16) return 0;
	w = pr_u32(d); h = pr_u32(d + 4);
	if (!w || !h || w > 64 || h > 64 || pr_u32(d + 8) != 60 || pr_u32(d + 12) != 30 || (size - 16) / 4 < w * h) return 0;
	if (*work < w * h * 4) return 0;
	*work -= w * h * 4;
	for (i = 0; i < w * h; i++) {
		size_t const at = pr_u32(d + 16 + i * 4);
		size_t left;
		const unsigned char* c;
		unsigned long flags;
		if (!at) continue;
		if (at > size || size - at < 952) return 0;
		c = d + at; left = size - at;
		if (++cells > PR_MAX_CELLS || c[41] > 15 || c[42] > 20) return 0;   // terrain type, ramp (c[40]: how high)
		flags = pr_u32(c + 36);
		if ((flags & 2) && (pr_u32(c + 12) > left || left - pr_u32(c + 12) < 900)) return 0;
		if (flags & 1) {
			unsigned long const cx = pr_u32(c + 28), cy = pr_u32(c + 32), pic = pr_u32(c + 8), depth = pr_u32(c + 16);
			if (cx > 4096 || cy > 4096 || pic > left || left - pic < (size_t)cx * cy) return 0;
			if ((flags & 2) && depth && (depth > left || left - depth < (size_t)cx * cy)) return 0;
		}
	}
	return 1;
}

// A picture with frames (.shp): 0, width, height, frames; per frame 24 bytes: x, y, w, h, how it is packed, a color, 0, its offset.
static int pr_shp_ok(const unsigned char* d, size_t size, unsigned long long* work)
{
	unsigned long i, frames;
	if (size < 8 || pr_u16(d)) return 0;
	frames = pr_u16(d + 6);
	if (!frames || (size - 8) / 24 < frames) return 0;
	if (*work < frames * 24) return 0;
	*work -= frames * 24;
	for (i = 0; i < frames; i++) {
		const unsigned char* const p = d + 8 + i * 24;
		unsigned long const w = pr_u16(p + 4), h = pr_u16(p + 6);
		size_t at = pr_u32(p + 20);
		unsigned long y;
		if (!at || !w || !h) continue;
		if (pr_u16(p) + w > pr_u16(d + 2) || pr_u16(p + 2) + h > pr_u16(d + 4) || at > size) return 0;
		if (!(p[8] & 2)) { if (size - at < (size_t)w * h) return 0; continue; }
		for (y = 0; y < h; y++) {   // each line begins with its own length
			unsigned long line, k, x = 0;
			if (size - at < 2) return 0;
			line = pr_u16(d + at);
			if (line < 2 || line > size - at || *work < line) return 0;
			*work -= line;
			for (k = 2; k < line; k++) {   // 0, n = n empty dots
				if (d[at + k]) { x++; continue; }
				if (++k >= line) return 0;
				x += d[at + k];
			}
			if (x > w) return 0;
			at += line;
		}
	}
	return 1;
}

typedef struct { const char* key; size_t keyLen; const char* value; size_t valueLen; } pr_line;

// The next line of a list: 1 = "[key]", 2 = "key=value", 0 = the end. Comments and outer blanks are cut.
static int pr_next(const char** at, const char* end, pr_line* l)
{
	while (*at < end) {
		const char* s = *at; const char* e = s; const char* q;
		while (e < end && *e != '\n') e++;
		*at = e < end ? e + 1 : e;
		for (q = s; q < e && *q != ';'; q++) {}
		e = q;
		while (s < e && (unsigned char)*s <= ' ') s++;
		while (e > s && (unsigned char)e[-1] <= ' ') e--;
		if (s == e) continue;
		if (*s == '[') {
			for (q = ++s; q < e && *q != ']'; q++) {}
			if (q == e) continue;
			l->key = s; l->keyLen = (size_t)(q - s);
			return 1;
		}
		for (q = s; q < e && *q != '='; q++) {}
		if (q == e) continue;
		l->key = s; l->keyLen = (size_t)(q - s); l->value = q + 1; l->valueLen = (size_t)(e - q - 1);
		while (l->keyLen && (unsigned char)l->key[l->keyLen - 1] <= ' ') l->keyLen--;
		while (l->valueLen && (unsigned char)*l->value <= ' ') { l->value++; l->valueLen--; }
		return 2;
	}
	return 0;
}

static int pr_same(const char* a, size_t n, const char* b)
{
	size_t i;
	if (strlen(b) != n) return 0;
	for (i = 0; i < n; i++) if ((a[i] | 32) != (b[i] | 32)) return 0;
	return 1;
}

typedef struct { const pr_entry* all; int count; unsigned long* ids; int used, room; unsigned long bad; int nomem; unsigned long long work; } pr_scan;

// Takes the entry of this name as terrain, when the pack has it and it is sound (kind 0 tile, 1 animation, 2 anything). 1 = it is there.
static int pr_take(pr_scan* s, const char* name, int kind)
{
	unsigned long const id = pr_name_id(name);
	const pr_entry* const e = pr_find(s->all, s->count, id);
	if (!e) return 0;
	if ((kind == 0 && !pr_tile_ok(e->data, e->size, &s->work)) || (kind == 1 && !pr_shp_ok(e->data, e->size, &s->work))) { if (!s->bad) s->bad = id; return 1; }
	if (s->used == s->room) {
		int const room = s->room ? s->room * 2 : 4096;
		unsigned long* const more = (unsigned long*)realloc(s->ids, (size_t)room * sizeof *more);
		if (!more) { s->nomem = 1; return 1; }
		s->ids = more; s->room = room;
	}
	s->ids[s->used++] = id;
	return 1;
}

static void pr_name(char out[64], const char* stem, size_t n, int number, char letter, const char* ext)
{
	size_t at = n;
	memcpy(out, stem, n);
	if (number > 0) {
		if (number > 99999) number = 99999;
		if (number >= 10000) out[at++] = (char)('0' + number / 10000 % 10);
		if (number >= 1000) out[at++] = (char)('0' + number / 1000 % 10);
		if (number >= 100) out[at++] = (char)('0' + number / 100 % 10);
		out[at++] = (char)('0' + number / 10 % 10);
		out[at++] = (char)('0' + number % 10);
	}
	if (letter) out[at++] = letter;
	out[at++] = '.';
	memcpy(out + at, ext, strlen(ext) + 1);
}

// A number as the game reads it: a sign, then digits, up to the first other letter. *ok = 0 for the ways to write hex ($1F, 1Fh).
static long pr_number(const pr_line* l, int* ok)
{
	size_t i = 0;
	long n = 0;
	int const minus = l->valueLen && *l->value == '-';
	if (!l->valueLen || *l->value == '$' || (l->value[l->valueLen - 1] | 32) == 'h') { *ok = 0; return 0; }
	if (minus || *l->value == '+') i = 1;
	for (; i < l->valueLen && l->value[i] >= '0' && l->value[i] <= '9' && n < 100000000; i++) n = n * 10 + l->value[i] - '0';
	return minus ? -n : n;
}

// Is this the key? The game tells capitals apart: one that differs only in them is not the key there (*ok = 0).
static int pr_key(const pr_line* l, const char* name, int* ok)
{
	if (!pr_same(l->key, l->keyLen, name)) return 0;
	if (memcmp(l->key, name, l->keyLen)) *ok = 0;
	return 1;
}

typedef struct { long tiles, last, marble; int have, counted, caster; char file[2][32]; } pr_set;   // file[1]: the name in the second [TileSet####] of the same number

// The sets of [General] that the game takes tiles from by counting on from the set's first: a cell's ground is changed to such a tile
// when a match loads, and the tile is used at once. "with": the set that must be there too (itself: none).
enum { PG_RAMPBASE, PG_RAMPSMOOTH, PG_ROUGH, PG_ROUGHLAT, PG_SAND, PG_SANDLAT, PG_GREEN, PG_GREENLAT, PG_PAVE, PG_PAVELAT, PG_CLIFFS, PG_SLOPES, PG_COUNT };
static const struct { const char* key; int tiles, with; } pr_general[PG_COUNT] = {
	{ "RampBase", 20, PG_RAMPSMOOTH }, { "RampSmooth", 12, PG_RAMPBASE }, { "RoughTile", 1, PG_ROUGHLAT }, { "ClearToRoughLat", 16, PG_ROUGH },
	{ "SandTile", 1, PG_SAND }, { "ClearToSandLat", 16, PG_SAND }, { "GreenTile", 1, PG_GREEN }, { "ClearToGreenLat", 16, PG_GREEN },
	{ "PaveTile", 1, PG_PAVE }, { "ClearToPaveLat", 16, PG_PAVE }, { "DestroyableCliffs", 2, PG_SLOPES }, { "SlopeSetPieces", 4, PG_SLOPES } };

// Tiles of a bridge, counted from 1 in its set.
static const char* const pr_bridge[] = { "BridgeTopLeft1", "BridgeTopLeft2", "BridgeBottomRight1", "BridgeBottomRight2", "BridgeTopRight1",
	"BridgeTopRight2", "BridgeBottomLeft1", "BridgeBottomLeft2", "BridgeMiddle1", "BridgeMiddle2" };

// Do the numbers of a list of n sets fit the game's tables? general: the set each of pr_general names, -1 = not there.
static int pr_sets_ok(const pr_set* sets, int n, const long* general)
{
	int i, k, casters = 0;
	if (n > PR_MAX_SETS) return 0;
	for (i = 0; i < n; i++) {
		if (!sets[i].counted || sets[i].marble >= n) return 0;   // the game's list ends at a set without a number of tiles
		if (sets[i].last != -1 && sets[i].last != sets[i].tiles) return 0;   // "LastTilesInSet": it would shift every number after it
		if (sets[i].caster && (++casters > PR_MAX_CASTERS || sets[i].tiles > PR_MAX_CASTER_TILES)) return 0;
	}
	for (k = 0; k < PG_COUNT; k++) {
		long const from = general[k], with = general[pr_general[k].with];
		long after = 0, before = 0;
		if (from < 0 || from >= n) {   // the game knows no such set then; its ramps it must know
			if (k == PG_RAMPBASE) return 0;
			continue;
		}
		if (with < 0 || with >= n) return 0;
		for (i = 0; i < n; i++) if (i < from) before += sets[i].tiles; else after += sets[i].tiles;
		if (after < pr_general[k].tiles || (k == PG_RAMPBASE && !before)) return 0;   // the ramps: also the tile before their first
	}
	return 1;
}

// Is the list written so that the game reads what we read?
static int pr_plain(const char* at, const char* end)
{
	const char* line = at;
	for (; at < end; at++) {
		if (!*at || (*at == '\r' && at + 1 < end && at[1] != '\n')) return 0;
		if (*at == '\n') line = at + 1;
		else if (at - line >= PR_MAX_LINE) return 0;
	}
	return 1;
}

// One theater's list: the number of its tiles, or -1 when the list makes no sense. Takes what it names.
static long pr_list(pr_scan* s, const pr_entry* list, const char* ext)
{
	const char* at = (const char*)list->data;
	const char* const end = at + list->size;
	int const room = 1000;
	pr_set* const sets = (pr_set*)calloc((size_t)room, sizeof *sets);
	long total = 0, general[PG_COUNT];
	int now = -1, counted = 0, inGeneral = 0, ok = 1, i, k, kind, stop = 0;
	pr_line l;
	char name[64];
	if (!sets) { s->nomem = 1; return -1; }
	if (!pr_plain(at, end)) stop = 1;
	for (k = 0; k < PG_COUNT; k++) general[k] = -1;
	for (k = 0; k < room; k++) sets[k].last = -1;
	while (!stop && ok && !s->bad && !s->nomem && (kind = pr_next(&at, end, &l)) != 0) {
		if (kind == 1) {
			now = -1; counted = 0;
			inGeneral = pr_key(&l, "General", &ok);
			if (l.keyLen == 11 && pr_same(l.key, 7, "tileset")) {
				if (memcmp(l.key, "TileSet", 7)) ok = 0;
				for (now = 0, k = 7; k < 11 && now >= 0; k++) now = l.key[k] >= '0' && l.key[k] <= '9' ? now * 10 + l.key[k] - '0' : -1;
				if (now >= room) stop = 1;
				else if (now >= 0) sets[now].have++;
			}
		}
		else if (!l.valueLen) continue;   // the game leaves such a line out
		else if (inGeneral) {   // a name that is there twice must say the same
			for (k = 0; k < PG_COUNT; k++) if (pr_key(&l, pr_general[k].key, &ok)) {
				long const n = pr_number(&l, &ok);
				if (n < 0 || (general[k] != -1 && general[k] != n)) stop = 1;
				general[k] = n;
			}
			for (k = 0; k < (int)(sizeof pr_bridge / sizeof *pr_bridge); k++) if (pr_key(&l, pr_bridge[k], &ok)) {
				long const n = pr_number(&l, &ok);
				if (n < 1 || n > PR_MAX_TILES) stop = 1;
			}
		}
		else if (now >= 0 && pr_key(&l, "TilesInSet", &ok)) {
			long const n = pr_number(&l, &ok);
			if (n < 0 || n > PR_MAX_TILES || (counted && n != counted - 1)) stop = 1;   // twice in one section: the same number
			else if (!counted) {
				if (sets[now].have == 1 || n < sets[now].tiles) sets[now].tiles = n;
				sets[now].counted = 1;
				counted = (int)n + 1;
			}
		}
		else if (now >= 0 && (pr_key(&l, "MarbleMadness", &ok) || pr_key(&l, "NonMarbleMadness", &ok))) {
			long const n = pr_number(&l, &ok);
			if (n < -1) stop = 1;
			if (n > sets[now].marble) sets[now].marble = n;
		}
		else if (now >= 0 && pr_key(&l, "LastTilesInSet", &ok)) sets[now].last = pr_number(&l, &ok);
		else if (now >= 0 && pr_key(&l, "ShadowCaster", &ok)) { if (strchr("yYtT1", *l.value)) sets[now].caster = 1; }
		else if (now >= 0 && pr_same(l.key, l.keyLen, "filename")) {
			char* const to = sets[now].file[sets[now].have > 1];
			if (l.valueLen >= sizeof sets[now].file[0]) stop = 1;
			else if (!*to) { memcpy(to, l.value, l.valueLen); to[l.valueLen] = 0; }
		}
		// TileNNAnim=NAME, in the section of a set's own name
		else if (l.keyLen >= 9 && l.keyLen <= 12 && l.valueLen && l.valueLen < 32 && pr_same(l.key, 4, "tile") && pr_same(l.key + l.keyLen - 4, 4, "anim")) {
			pr_name(name, l.value, l.valueLen, 0, 0, ext);
			pr_take(s, name, 1);
		}
	}
	for (i = 0; !stop && i < room && sets[i].have; i++) {
		total += sets[i].tiles;
		if (total > PR_MAX_TILES) stop = 1;
	}
	for (k = i; !stop && k < room; k++) if (sets[k].have) stop = 1;   // a gap: the game stops there, the numbers after it would mean nothing
	if (!ok || (!stop && !pr_sets_ok(sets, i, general))) stop = 1;
	for (k = 0; !stop && k < i && !s->bad && !s->nomem; k++) {
		int f, t;
		for (f = 0; f < 2; f++) {
			size_t const n = strlen(sets[k].file[f]);
			if (!n || (f && !strcmp(sets[k].file[0], sets[k].file[1]))) continue;
			for (t = 1; t <= sets[k].tiles; t++) {
				char letter;
				pr_name(name, sets[k].file[f], n, t, 0, ext);
				pr_take(s, name, 0);
				for (letter = 'a'; letter <= 'z'; letter++) { pr_name(name, sets[k].file[f], n, t, letter, ext); pr_take(s, name, 0); }
			}
		}
	}
	free(sets);
	return stop ? -1 : total;
}

static void packread_free(packread_info* info) { free(info->ids); info->ids = NULL; info->idCount = 0; }

static int packread_uses(const packread_info* info, unsigned long id)
{
	return info->idCount && bsearch(&id, info->ids, (size_t)info->idCount, sizeof id, pr_by_number) != NULL;
}

static packread_result packread_run(const packread_file* files, int count, packread_info* info)
{
	packread_result r = PR_OK;
	pr_entry* all;
	pr_scan s;
	size_t room = 0;
	int i, n, k, lists = 0, kept = 0;
	memset(info, 0, sizeof *info);
	memset(&s, 0, sizeof s);
	if (count < 1 || count > PR_MAX_FILES) return PR_NOT_MIX;
	for (i = 0; i < count; i++) { if ((r = pr_archive(files + i, NULL, &n)) != PR_OK) return r; room += (size_t)n; }
	all = (pr_entry*)malloc(room * sizeof *all);
	if (!all) return PR_NOMEM;
	for (i = 0; i < count; i++) {   // a name that an earlier file has counts there; twice in one file: the first after sorting
		int const before = kept;
		int own = 0;
		pr_archive(files + i, all + before, &n);
		qsort(all + before, (size_t)n, sizeof *all, pr_by_id);
		for (k = 0; k < n; k++) {
			pr_entry const e = all[before + k];
			if ((own && all[before + own - 1].id == e.id) || (before && pr_find(all, before, e.id))) continue;
			all[before + own++] = e;
		}
		kept = before + own;
		qsort(all, (size_t)kept, sizeof *all, pr_by_id);
	}
	s.all = all; s.count = kept;
	s.work = 16ull << 20;
	for (i = 0; i < count; i++) s.work += 4ull * files[i].size;
	for (i = 0; r == PR_OK && i < PR_THEATERS; i++) {
		char name[64] = "iso";
		const pr_entry* const list = pr_find(all, kept, pr_name_id(packread_theaters[i].list));
		if (!list) continue;
		lists++;
		pr_take(&s, packread_theaters[i].list, 2);
		memcpy(name + 3, packread_theaters[i].ext, 3); memcpy(name + 6, ".pal", 5);
		{
			const pr_entry* const pal = pr_find(all, kept, pr_name_id(name));
			if (pal && pal->size != 768) { r = PR_DAMAGED; info->bad = pal->id; break; }
		}
		pr_take(&s, name, 2);
		info->tiles[i] = pr_list(&s, list, packread_theaters[i].ext);
		if (s.nomem) r = PR_NOMEM;
		else if (s.bad) { r = PR_DAMAGED; info->bad = s.bad; }
		else if (info->tiles[i] < 0) { r = PR_DAMAGED; info->bad = list->id; }
		else if (info->tiles[i] < packread_theaters[i].stock) r = PR_FEWER;
	}
	if (r == PR_OK && !lists) r = PR_NO_TERRAIN;
	free(all);
	if (r != PR_OK) { free(s.ids); return r; }
	qsort(s.ids, (size_t)s.used, sizeof *s.ids, pr_by_number);
	for (i = 0; i < s.used; i++) if (!i || s.ids[i] != s.ids[i - 1]) s.ids[info->idCount++] = s.ids[i];
	info->ids = s.ids;
	info->entries = kept;
	info->other = kept - info->idCount;
	return PR_OK;
}

#endif
