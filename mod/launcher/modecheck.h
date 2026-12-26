// Battle Lab mode pack check: is this file a game mode pack that is safe to import and, later, to hand to the game?
//
// Header only, plain C that also compiles as C++ (the launcher will include it for "Import" on a Modes page; the engine
// will include it for a pack a host sends). It works on a byte buffer in memory: no Windows calls, no globals, nothing
// to initialise, no allocation.
//
//   modecheck_info info;
//   modecheck_result r = modecheck_run(bytes, size, &info);
//   r == MD_OK: the pack passed; info holds its name, base, AI switch, map filter and how many rules lines it has.
//   otherwise  : modecheck_reason(r) is an English reason for a log, modecheck_id(r) a short name for tests.
//
// The format ("support custom modes"). A pack is one text file, <name>.blmode. Players can import one, never make one in the game: it only
// re-tunes one of the game's own mode types and changes rules values, so it adds no new kind of game.
//
//   [Mode]
//   Name=Tank Rush          the name the lobby shows: 1..40 bytes of UTF-8, no control or invisible characters, at
//                           least one character that shows (not only spaces)
//   Base=Battle             which of the game's mode types it re-tunes: Battle, ManBattle, FreeForAll or Unholy
//   AI=yes                  optional, yes / no (default yes): AI players allowed
//   MapFilter=standard      optional (default standard): which maps list it, 1..32 letters, digits or _
//   Tooltip=...             optional, 0..120 bytes of UTF-8, no control characters
//
//   [General]               then the rules lines, read on top of rulesmd.ini as a stock mode's rules file is
//   RepairStep=1
//
// What is checked:
//   text      256 KB at most; no NUL or other control byte but tab, CR and LF; no line over 500 bytes (the game reads
//             an INI line into a 512-byte buffer); 2,000 sections at most; no byte order mark (the game's INI reader
//             doesn't skip one, so its first line would not be what this check read).
//   shape     every line is blank, a comment (;), a [section] header, or key=value inside a section; a header is
//             [name] with 1..64 bytes of name, no space just inside the brackets, and nothing after the ] but a
//             comment. Includes and inheritance are refused in every form (Phobos's [$Include] section and $Inherits=
//             key, the older [#include] and [Child]:[Parent]): any section or key whose name starts with $ or #.
//             A pack is read as it is written.
//   [Mode]    exactly once, only the five keys above, each at most once; Name and Base are required.
//   rules     at least one key=value line in a section other than [Mode].
//
// NOT checked: what the rules values mean (a value the game divides by, or a name of art that isn't there). The check
// never changes the file: every player must read the same bytes.
#ifndef BATTLELAB_MODECHECK_H
#define BATTLELAB_MODECHECK_H

#include <stddef.h>
#include <string.h>
#include "stocknames.h"

#define MD_MAX_SIZE (256u * 1024u)   // bytes; the stock mode rules files are 300 to 2,000 bytes
#define MD_MAX_LINE 500              // bytes in a line, without its line break (the game's buffer is 512)
#define MD_MAX_SECTIONS 2000
#define MD_MAX_SECTION_NAME 64
#define MD_MAX_NAME 40               // bytes of UTF-8
#define MD_MAX_TOOLTIP 120
#define MD_MAX_FILTER 32

typedef enum {
	MD_OK = 0,
	MD_EMPTY,          // no bytes at all
	MD_TOO_BIG,        // over 256 KB
	MD_NUL,            // a NUL byte: not a text file
	MD_CONTROL,        // another control byte (not tab, CR, LF)
	MD_LONG_LINE,      // a line over 500 bytes
	MD_MANY_SECTIONS,  // over 2,000 sections
	MD_BAD_HEADER,     // a [section] header that is not [name] with 1..64 bytes, has a space inside the brackets or something after the ]
	MD_INHERIT,        // inheritance: [Child]:[Parent], or a $Inherits= key (any key starting with $ or #)
	MD_INCLUDE,        // an include section: [$Include], [#include] (any section starting with $ or #)
	MD_OUTSIDE,        // a key=value line before the first section
	MD_BAD_LINE,       // a line inside a section that is not key=value
	MD_NO_MODE,        // no [Mode] section
	MD_MODE_TWICE,     // [Mode] twice, or one of its keys twice
	MD_UNKNOWN_KEY,    // a key in [Mode] that is not Name, Base, AI, MapFilter or Tooltip
	MD_BAD_NAME,       // Name missing, empty, over 40 bytes, not UTF-8 or with a control character
	MD_BAD_BASE,       // Base missing or not Battle, ManBattle, FreeForAll, Unholy
	MD_BAD_AI,         // AI not yes / no
	MD_BAD_FILTER,     // MapFilter empty, over 32 bytes or not letters, digits, _
	MD_BAD_TOOLTIP,    // Tooltip over 120 bytes, not UTF-8 or with a control character
	MD_NO_RULES,       // no rules line outside [Mode]
	MD_BOM,            // a byte order mark at the start
	MD_STOCK_NAME      // Name is one of the game's own modes' names, in any of its languages
} modecheck_result;

// The game's mode types a pack may re-tune: the section names of the game's own mode list (MPModesMD.ini), which pick
// the class (MPBattleClass, MPManBattleClass, MPFreeForAllClass, MPUnholyAllianceClass). Cooperative needs campaign
// data and Siege is used by no stock mode: neither is offered.
static const char* const modecheck_bases[] = { "Battle", "ManBattle", "FreeForAll", "Unholy" };
#define MD_BASE_COUNT 4

typedef struct {
	char name[MD_MAX_NAME + 1];        // UTF-8, as written (trimmed)
	char tooltip[MD_MAX_TOOLTIP + 1];  // UTF-8, may be empty
	char map_filter[MD_MAX_FILTER + 1];
	int base;                          // index into modecheck_bases, -1 when not known
	int ai;                            // 1 = AI players allowed
	int sections;                      // rules sections (not [Mode])
	int lines;                         // rules key=value lines
	int strangers;                     // sections of units or buildings the game doesn't have and the pack doesn't add (made for another mod); one alone is not counted
	int line;                          // refused: the line at fault (1 = the first), 0 = none in particular
	char line_text[36];                // refused: the start of that line (UTF-8, control bytes as '?', "..." when cut at 32 bytes), "" = none
} modecheck_info;

// Where a refusal points: line (1 = the first, 0 = none) and the start of that line, as written, for a message that says
// which line is wrong. Control bytes become '?'; a UTF-8 letter cut by the length is dropped whole.
static void md_at(const unsigned char* d, size_t size, size_t at, modecheck_info* info)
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

static const char* modecheck_id(modecheck_result r)
{
	static const char* const names[] = { "ok", "empty", "too-big", "nul", "control", "long-line", "many-sections", "bad-header",
		"inherit", "include", "outside", "bad-line", "no-mode", "mode-twice", "unknown-key", "bad-name", "bad-base", "bad-ai",
		"bad-filter", "bad-tooltip", "no-rules", "bom", "stock-name" };
	return (unsigned)r < sizeof names / sizeof names[0] ? names[r] : "unknown";
}

static const char* modecheck_reason(modecheck_result r)
{
	switch (r) {
	case MD_OK: return "the mode pack is fine";
	case MD_EMPTY: return "the file is empty";
	case MD_TOO_BIG: return "the file is over 256 KB";
	case MD_NUL: return "the file holds a NUL byte: not a text file";
	case MD_CONTROL: return "the file holds a control character";
	case MD_LONG_LINE: return "a line is over 500 bytes";
	case MD_MANY_SECTIONS: return "the file has over 2,000 sections";
	case MD_BAD_HEADER: return "a section header is not [name] with 1 to 64 letters";
	case MD_INHERIT: return "a section inherits from another ([A]:[B] or $Inherits=); packs can't use that";
	case MD_INCLUDE: return "the file includes other files ([$Include] or [#include]); packs can't use that";
	case MD_OUTSIDE: return "a line comes before the first section";
	case MD_BAD_LINE: return "a line in a section is not key=value";
	case MD_NO_MODE: return "there is no [Mode] section";
	case MD_MODE_TWICE: return "[Mode], or one of its keys, is there twice";
	case MD_UNKNOWN_KEY: return "[Mode] has a key other than Name, Base, AI, MapFilter, Tooltip";
	case MD_BAD_NAME: return "Name is missing, empty, over 40 bytes, or not plain text";
	case MD_BAD_BASE: return "Base is missing or not Battle, ManBattle, FreeForAll or Unholy";
	case MD_BAD_AI: return "AI is not yes or no";
	case MD_BAD_FILTER: return "MapFilter is not 1 to 32 letters, digits or _";
	case MD_BAD_TOOLTIP: return "Tooltip is over 120 bytes or not plain text";
	case MD_NO_RULES: return "the pack changes no rules (no line outside [Mode])";
	case MD_BOM: return "the file starts with a byte order mark; save it without one";
	case MD_STOCK_NAME: return "Name is the name of one of the game's own modes";
	}
	return "unknown";
}

static int md_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// d[s..e) equals the literal, case ignored
static int md_eq(const unsigned char* d, size_t s, size_t e, const char* lit)
{
	size_t n = strlen(lit);
	if (e - s != n) return 0;
	for (size_t i = 0; i < n; i++)
		if (md_lower(d[s + i]) != md_lower((unsigned char)lit[i])) return 0;
	return 1;
}

static void md_trim(const unsigned char* d, size_t* s, size_t* e)
{
	while (*s < *e && (d[*s] == ' ' || d[*s] == '\t')) (*s)++;
	while (*e > *s && (d[*e - 1] == ' ' || d[*e - 1] == '\t')) (*e)--;
}

// d[s..e) is valid UTF-8 (no overlong forms, no surrogates, nothing past U+10FFFF) with no control character and no
// invisible or direction-changing one (U+200B-200F, U+2028-202E, U+2060-2069, U+FEFF), and, when need_visible, at
// least one character that is not a space (U+0020, U+00A0, U+3000)
static int md_text(const unsigned char* d, size_t s, size_t e, int need_visible)
{
	size_t i = s;
	int visible = 0;
	while (i < e) {
		unsigned c = d[i];
		if (c < 0x20 || c == 0x7F) return 0;
		if (c < 0x80) { if (c != ' ') visible = 1; i++; continue; }
		size_t n;
		unsigned cp;
		if (c >= 0xC2 && c <= 0xDF) { n = 1; cp = c & 0x1F; }
		else if (c >= 0xE0 && c <= 0xEF) { n = 2; cp = c & 0x0F; }
		else if (c >= 0xF0 && c <= 0xF4) { n = 3; cp = c & 0x07; }
		else return 0;
		if (e - i <= n) return 0;
		for (size_t k = 1; k <= n; k++) {
			if ((d[i + k] & 0xC0) != 0x80) return 0;
			cp = (cp << 6) | (d[i + k] & 0x3F);
		}
		if ((n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
		if (cp >= 0x80 && cp < 0xA0) return 0;   // C1 controls
		if ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x2069) || cp == 0xFEFF) return 0;
		if (cp != 0xA0 && cp != 0x3000) visible = 1;
		i += n + 1;
	}
	return visible || !need_visible;
}

static void md_copy(char* out, size_t cap, const unsigned char* d, size_t s, size_t e)
{
	size_t n = e - s < cap - 1 ? e - s : cap - 1;
	memcpy(out, d + s, n);
	out[n] = 0;
}

// The name is one of the game's own modes', in any of its languages (ra2md.csf GUI:Battle ... GUI:Cooperative): such a
// pack would pass for the stock mode in the game's lists. Compared without case, spaces and ASCII punctuation.
static int md_stock_name(const unsigned char* d, size_t s, size_t e)
{
	static const char* const stock[] = {
		// English
		"battle", "teamalliance", "megawealth", "landrush", "meatgrinder", "navalwar", "freeforall",
		"unholyalliance", "cooperative",
		// German
		"schlacht", "teamb\xc3\xbcndnis", "megareichtum", "landsturm", "hartaufhart", "seeschlacht",
		"jedergegenjeden", "unheiligeallianz", "kooperativ",
		// French
		"bataille", "alliance", "richesses", "invasion", "chair\xc3\xa0" "canon", "bataillenavale",
		"libre\xc3\xa0tous", "alliancemalsaine", "coop\xc3\xa9ration",
		// Korean
		"\xec\xa0\x84\xed\x88\xac", "\xeb\x8f\x99\xeb\xa7\xb9\xec\x9e\x91\xec\xa0\x84",
		"\xeb\xa9\x94\xea\xb0\x80\xec\x9b\xb0\xec\x8a\xa4", "\xeb\x9e\x9c\xeb\x93\x9c\xeb\x9f\xac\xec\x8b\x9c",
		"\xec\x9c\xa1\xeb\xb0\x95\xec\xa0\x84", "\xed\x95\xb4\xec\x83\x81\xec\xa0\x84",
		"\xeb\x8f\x99\xeb\xa7\xb9\xec\x97\x86\xec\x9d\x8c",
		"\xeb\xb6\x80\xec\xa0\x95\xed\x95\x9c\xeb\x8f\x99\xeb\xa7\xb9", "\xed\x98\x91\xeb\x8f\x99",
		// Chinese
		"\xe4\xbd\x9c\xe6\x88\xb0", "\xe5\xb0\x8f\xe9\x9a\x8a\xe8\x81\xaf\xe7\x9b\x9f", "\xe5\xb7\xa8\xe5\xaf\x8c",
		"\xe6\x90\xb6\xe5\x9c\xb0\xe7\x9b\xa4", "\xe7\x94\x9f\xe6\xad\xbb\xe9\xac\xa5", "\xe6\xb5\xb7\xe6\x88\xb0",
		"\xe8\x87\xaa\xe7\x94\xb1\xe4\xba\xa4\xe6\x88\xb0", "\xe9\x82\xaa\xe6\x83\xa1\xe8\x81\xaf\xe7\x9b\x9f",
		"\xe5\x90\x88\xe4\xbd\x9c\xe6\xa8\xa1\xe5\xbc\x8f",
	};
	char folded[MD_MAX_NAME + 1];
	size_t n = 0;
	for (size_t i = s; i < e && n < MD_MAX_NAME; i++) {
		unsigned c = d[i];
		if (c < 0x80) {
			c = (unsigned)md_lower((int)c);
			if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) folded[n++] = (char)c;
		}
		else if (c == 0xC2 && i + 1 < e && d[i + 1] == 0xA0) i++;                              // no-break space
		else if (c == 0xE3 && i + 2 < e && d[i + 1] == 0x80 && d[i + 2] == 0x80) i += 2;        // wide space
		else if (c == 0xC3 && i + 1 < e && n + 1 < MD_MAX_NAME) {                              // capital accented letters
			unsigned const t = d[++i];
			folded[n++] = (char)c;
			folded[n++] = (char)(t >= 0x80 && t <= 0x9E && t != 0x97 ? t + 0x20 : t);
		}
		else folded[n++] = (char)c;
	}
	folded[n] = 0;
	for (size_t i = 0; i < sizeof stock / sizeof stock[0]; i++)
		if (!strcmp(folded, stock[i])) return 1;
	return 0;
}

// Sections that read like a unit or building (Strength= or TechLevel=, and Cost= or Owner=) whose name is in no type list
// of the stock game (stocknames.h) nor of the pack: the game never reads them. One alone is a leftover (1 of 11 packs people play
// has one), two or more = the pack changes another mod's units. d passed the check, so every line is a header or key=value.
static int md_strangers(const unsigned char* d, size_t size)
{
	struct { size_t s, e; } odd[64];
	int count = 0, body = 0, price = 0, left = 0;
	size_t pos = 0, hs = 0, he = 0;
	for (int pass = 0; pass < 2; pass++) {
		int listing = 0;
		pos = hs = he = 0;
		body = price = 0;
		while (pos <= size) {
			size_t ls = pos, s, e;
			while (pos < size && d[pos] != '\n') pos++;
			for (e = ls; e < pos && d[e] != ';' && d[e] != '\r'; e++) {}
			s = ls;
			md_trim(d, &s, &e);
			const int end = pos >= size;
			pos++;
			if (!end && s == e) continue;
			if (s < e && d[s] != '[') {
				size_t eq = s;
				while (eq < e && d[eq] != '=') eq++;
				size_t ke = eq, vs = eq < e ? eq + 1 : e, ve = e;
				md_trim(d, &s, &ke);
				md_trim(d, &vs, &ve);
				if (md_eq(d, s, ke, "Strength") || md_eq(d, s, ke, "TechLevel")) body = 1;
				if (md_eq(d, s, ke, "Cost") || md_eq(d, s, ke, "Owner")) price = 1;
				for (int i = 0; listing && i < count; i++)   // the pack adds that type itself
					if (odd[i].e - odd[i].s == ve - vs) {
						size_t k = 0;
						while (k < ve - vs && md_lower(d[vs + k]) == md_lower(d[odd[i].s + k])) k++;
						if (k == ve - vs) odd[i].e = odd[i].s;
					}
				if (!end) continue;
			}
			if (!pass && body && price && he > hs && count < 64) {
				unsigned h = 2166136261u;
				int list = 0;
				for (size_t i = hs; i < he; i++) h = (h ^ (unsigned)md_lower(d[i])) * 16777619u;
				while (list < SN_LISTS && !sn_has(list, h)) list++;
				if (list == SN_LISTS) { odd[count].s = hs; odd[count++].e = he; }
			}
			if (end) break;
			hs = s + 1;
			for (he = hs; he < e && d[he] != ']'; he++) {}
			body = price = listing = 0;
			for (int l = 0; pass && l < SN_LISTS; l++) listing |= md_eq(d, hs, he, sn_lists[l]);
		}
		if (count < 2) return 0;
	}
	for (int i = 0; i < count; i++) left += odd[i].e > odd[i].s;
	return left > 1 ? left : 0;
}

static modecheck_result modecheck_run(const unsigned char* d, size_t size, modecheck_info* info)
{
	enum { K_NAME, K_BASE, K_AI, K_FILTER, K_TIP, K_COUNT };
	static const char* const keys[K_COUNT] = { "Name", "Base", "AI", "MapFilter", "Tooltip" };
	size_t ks[K_COUNT], ke[K_COUNT];
	int seen[K_COUNT] = { 0 };
	int in_mode = 0, have_section = 0, modes = 0, sections = 0, lines = 0;
	size_t pos = 0;

	memset(info, 0, sizeof *info);
	info->base = -1;
	info->ai = 1;
	if (!d || size == 0) return MD_EMPTY;
	if (size > MD_MAX_SIZE) return MD_TOO_BIG;
	for (size_t i = 0; i < size; i++) {
		unsigned c = d[i];
		if (c == 0) { md_at(d, size, i, info); return MD_NUL; }
		if ((c < 0x20 && c != '\t' && c != '\r' && c != '\n') || c == 0x7F) { md_at(d, size, i, info); return MD_CONTROL; }
	}
	if (size >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) return MD_BOM;

	while (pos < size) {
		size_t ls = pos, le;
		while (pos < size && d[pos] != '\n') pos++;
		le = pos;
		if (pos < size) pos++;                       // the \n
		if (le > ls && d[le - 1] == '\r') le--;
		if (le - ls > MD_MAX_LINE) { md_at(d, size, ls, info); return MD_LONG_LINE; }
		for (size_t i = ls; i < le; i++)
			if (d[i] == '\r') { md_at(d, size, ls, info); return MD_CONTROL; }      // a lone CR inside a line
		// a comment runs from ; to the end of the line
		size_t ce = ls;
		while (ce < le && d[ce] != ';') ce++;
		size_t s = ls, e = ce;
		md_trim(d, &s, &e);
		if (s == e) continue;
		if (d[s] == '[') {
			size_t close = s + 1;
			while (close < e && d[close] != ']') close++;
			if (close >= e) { md_at(d, size, ls, info); return MD_BAD_HEADER; }
			size_t ns = s + 1, ne = close;
			if (close + 1 < e) {
				md_at(d, size, ls, info);
				if (d[close + 1] == ':') return MD_INHERIT;
				return MD_BAD_HEADER;
			}
			if (ns == ne || ne - ns > MD_MAX_SECTION_NAME) { md_at(d, size, ls, info); return MD_BAD_HEADER; }
			if (d[ns] == ' ' || d[ns] == '\t' || d[ne - 1] == ' ' || d[ne - 1] == '\t') { md_at(d, size, ls, info); return MD_BAD_HEADER; }
			for (size_t i = ns; i < ne; i++)
				if (d[i] == '[' || d[i] == '=') { md_at(d, size, ls, info); return MD_BAD_HEADER; }
			if (d[ns] == '$' || d[ns] == '#') { md_at(d, size, ls, info); return MD_INCLUDE; }
			if (++sections > MD_MAX_SECTIONS) return MD_MANY_SECTIONS;
			have_section = 1;
			in_mode = md_eq(d, ns, ne, "Mode");
			if (in_mode && ++modes > 1) { md_at(d, size, ls, info); return MD_MODE_TWICE; }
			if (!in_mode) info->sections++;
			continue;
		}
		size_t eq = s;
		while (eq < e && d[eq] != '=') eq++;
		if (!have_section) { md_at(d, size, ls, info); return MD_OUTSIDE; }
		if (eq >= e) { md_at(d, size, ls, info); return MD_BAD_LINE; }
		size_t kS = s, kE = eq, vS = eq + 1, vE = e;
		md_trim(d, &kS, &kE);
		md_trim(d, &vS, &vE);
		if (kS == kE) { md_at(d, size, ls, info); return MD_BAD_LINE; }
		if (d[kS] == '$' || d[kS] == '#') { md_at(d, size, ls, info); return MD_INHERIT; }
		if (!in_mode) { lines++; continue; }
		int k;
		for (k = 0; k < K_COUNT; k++)
			if (md_eq(d, kS, kE, keys[k])) break;
		if (k == K_COUNT) { md_at(d, size, ls, info); return MD_UNKNOWN_KEY; }
		if (seen[k]) { md_at(d, size, ls, info); return MD_MODE_TWICE; }
		seen[k] = 1;
		ks[k] = vS;
		ke[k] = vE;
	}

	if (!modes) return MD_NO_MODE;
	if (!seen[K_NAME] || ks[K_NAME] == ke[K_NAME] || ke[K_NAME] - ks[K_NAME] > MD_MAX_NAME || !md_text(d, ks[K_NAME], ke[K_NAME], 1))
		return MD_BAD_NAME;
	if (md_stock_name(d, ks[K_NAME], ke[K_NAME])) return MD_STOCK_NAME;
	md_copy(info->name, sizeof info->name, d, ks[K_NAME], ke[K_NAME]);
	if (!seen[K_BASE]) return MD_BAD_BASE;
	for (int b = 0; b < MD_BASE_COUNT; b++)
		if (md_eq(d, ks[K_BASE], ke[K_BASE], modecheck_bases[b])) info->base = b;
	if (info->base < 0) return MD_BAD_BASE;
	if (seen[K_AI]) {
		if (md_eq(d, ks[K_AI], ke[K_AI], "yes")) info->ai = 1;
		else if (md_eq(d, ks[K_AI], ke[K_AI], "no")) info->ai = 0;
		else return MD_BAD_AI;
	}
	if (seen[K_FILTER]) {
		size_t n = ke[K_FILTER] - ks[K_FILTER];
		if (n == 0 || n > MD_MAX_FILTER) return MD_BAD_FILTER;
		for (size_t i = ks[K_FILTER]; i < ke[K_FILTER]; i++) {
			int c = d[i];
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return MD_BAD_FILTER;
		}
		md_copy(info->map_filter, sizeof info->map_filter, d, ks[K_FILTER], ke[K_FILTER]);
	} else {
		md_copy(info->map_filter, sizeof info->map_filter, (const unsigned char*)"standard", 0, 8);
	}
	if (seen[K_TIP]) {
		if (ke[K_TIP] - ks[K_TIP] > MD_MAX_TOOLTIP || !md_text(d, ks[K_TIP], ke[K_TIP], 0)) return MD_BAD_TOOLTIP;
		md_copy(info->tooltip, sizeof info->tooltip, d, ks[K_TIP], ke[K_TIP]);
	}
	if (lines == 0) return MD_NO_RULES;
	info->lines = lines;
	info->strangers = md_strangers(d, size);
	return MD_OK;
}

#endif
