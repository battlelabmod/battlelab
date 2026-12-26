// The look the launcher and the setup share (launcher.c, ../installer/installer.c): Red Alert
// reds and gold on dark steel, a framed "briefing screen" on the left, a column of bevelled buttons on the right and
// a status bar, all drawn here with GDI. No game art. The window is 960 x 600 at 96 DPI; every number below is in
// those pixels and goes through S() for the screen's scale.
#pragma once
#include <windows.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#include "lang.h"           // the texts in the game's languages: Tr, TrF
#include "launcher_gen.h"   // scripts/skin-gen.ps1: GEN_VERSION, GEN_SOURCE_URL, GEN_WEBSITE_URL, GEN_HAVE_FONT, k_news

#define C_BG RGB(0x17, 0x0a, 0x09)
#define C_PRI1 RGB(0x96, 0x19, 0x0f)
#define C_PRI2 RGB(0x56, 0x0c, 0x07)
#define C_PRIHI RGB(0xdc, 0x5a, 0x4d)
#define C_PRILO RGB(0x20, 0x04, 0x03)
#define C_PLAY1 RGB(0xc4, 0x21, 0x0f)
#define C_PLAY2 RGB(0x7a, 0x11, 0x09)
#define C_SCREEN RGB(0x0e, 0x07, 0x06)
#define C_SCAN RGB(0x16, 0x10, 0x0f)
#define C_FIELD RGB(0x07, 0x04, 0x04)
#define C_RULE RGB(0x7d, 0x15, 0x0d)
#define C_GOLD RGB(0xff, 0xd8, 0x3a)
#define C_GOLDDIM RGB(0xd1, 0xa9, 0x2c)
#define C_TEXT RGB(0xec, 0xe6, 0xda)
#define C_MUTED RGB(0xb5, 0xad, 0xa2)
#define C_STEEL1 RGB(0x42, 0x46, 0x4c)
#define C_STEEL2 RGB(0x1d, 0x1f, 0x22)
#define C_STEELHI RGB(0x7e, 0x84, 0x8d)
#define C_STEELLO RGB(0x06, 0x06, 0x07)
#define C_BLACK RGB(0, 0, 0)

// Where things are: the screen's content box, the first line under the wordmark, the button column.
enum { SCR_X = 49, SCR_Y = 84, SCR_W = 584, SCR_BOT = 521, BODY_Y = 228, SIDE_X = 682, SIDE_W = 264, WIN_W = 960, WIN_H = 600 };
// Button kinds and how one is drawn right now.
enum { K_RED, K_STEEL, K_GOLD, K_PLAY, K_CHECK, K_RADIO, K_TB };
enum { QB_HOVER = 1, QB_DOWN = 2, QB_DISABLED = 4, QB_FOCUS = 8, QB_CHECKED = 16, QB_LEFT = 32, QB_EXT = 64, QB_CLOSE = 128, QB_DISCORD = 256 };

static int g_dpi = 96;
static HFONT g_fWord, g_fPlay, g_fPlaySm, g_fSub, g_fHead, g_fBig, g_fBtn, g_fBody, g_fSmall, g_fRead, g_fReadV;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
#define PX (S(1) < 1 ? 1 : S(1))

static COLORREF Lit(COLORREF c, int pct)
{
	int r = GetRValue(c) * (100 + pct) / 100, g = GetGValue(c) * (100 + pct) / 100, b = GetBValue(c) * (100 + pct) / 100;
	return RGB(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
}

static void Fill(HDC dc, int l, int t, int r, int b, COLORREF c)
{
	RECT rc = { l, t, r, b };
	SetBkColor(dc, c);
	ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &rc, NULL, 0, NULL);
}

static void Grad(HDC dc, const RECT* r, COLORREF top, COLORREF bot)
{
	TRIVERTEX v[2] = {
		{ r->left, r->top, (COLOR16)(GetRValue(top) << 8), (COLOR16)(GetGValue(top) << 8), (COLOR16)(GetBValue(top) << 8), 0 },
		{ r->right, r->bottom, (COLOR16)(GetRValue(bot) << 8), (COLOR16)(GetGValue(bot) << 8), (COLOR16)(GetBValue(bot) << 8), 0 } };
	GRADIENT_RECT g = { 0, 1 };
	GradientFill(dc, v, 2, &g, 1, GRADIENT_FILL_RECT_V);
}

// A bevel of t pixels just inside r: hi along the top and left, lo along the bottom and right.
static void Bevel(HDC dc, const RECT* r, COLORREF hi, COLORREF lo, int t)
{
	Fill(dc, r->left, r->top, r->right, r->top + t, hi);
	Fill(dc, r->left, r->top, r->left + t, r->bottom, hi);
	Fill(dc, r->left, r->bottom - t, r->right, r->bottom, lo);
	Fill(dc, r->right - t, r->top, r->right, r->bottom, lo);
}

// --render's own check (scripts/test-launcher.py reads it): lint.txt next to the pictures names every text that doesn't
// fit its place, runs into another text or a button, or has letters its font lacks, in the language being drawn.
static FILE* g_lint;
static const wchar_t* g_lintAt = L"";   // the picture being drawn
static BOOL g_lintButtons;              // the page is drawn, its buttons come next
static struct { RECT r; wchar_t text[60]; } g_box[64];
static int g_boxN;

static void Lint(const wchar_t* what, const wchar_t* text)
{
	fwprintf(g_lint, L"%s: %s: %s\n", g_lintAt, what, text);
}

static void LintBox(int l, int t, int r, int b, const wchar_t* text)
{
	RECT me = { l, t + 2 * PX, r, b - 2 * PX }, both;
	for (int i = 0; i < g_boxN; i++)
		if (IntersectRect(&both, &me, &g_box[i].r) && wcsncmp(text, g_box[i].text, 59) != 0) Lint(g_box[i].text[0] ? g_box[i].text : L"a button", text);
	if (g_boxN < 64) { g_box[g_boxN].r = me; wcsncpy_s(g_box[g_boxN++].text, 60, text, _TRUNCATE); }
}

// A text just measured (m) in dc's font: where it may be is x, y, w and h (0 = as high as it needs).
static void LintText(HDC dc, const wchar_t* s, int track, const RECT* m, int x, int y, int w, int h, UINT fmt)
{
	static WORD glyph[2000];
	TEXTMETRICW tm;
	SIZE sz;
	int tw = m->right - m->left, th = m->bottom - m->top, n = (int)wcslen(s);
	if (!n || n > 2000) return;
	GetTextMetricsW(dc, &tm);
	if (fmt & DT_SINGLELINE) th = tm.tmHeight;   // with DT_VCENTER, m is the line's place in a very high box
	if (track && th <= tm.tmHeight) { GetTextExtentPoint32W(dc, s, n, &sz); tw = sz.cx - track; }   // DrawText measures without the letter-spacing
	if (tw > w && !(fmt & DT_PATH_ELLIPSIS)) Lint(L"too wide", s);
	if (h && th > h + ((fmt & DT_SINGLELINE) ? tm.tmInternalLeading : 0)) Lint(L"too high", s);   // one line may lose the space above and below it
	GetGlyphIndicesW(dc, s, n, glyph, GGI_MARK_NONEXISTING_GLYPHS);
	for (int i = 0; i < n; i++) if (glyph[i] == 0xffff && s[i] != L'\n') { Lint(L"letters the font lacks", s); break; }
	if (g_lintButtons) return;   // inside its button
	if (tw > w) tw = w;
	if (fmt & DT_RIGHT) x += w - tw;
	if (h && (fmt & DT_VCENTER)) y += (h - th) / 2;
	LintBox(x, y, x + tw, y + th, s);
	if (y + th > S(SCR_BOT) + S(8) && y < S(SCR_BOT)) Lint(L"below the screen", s);
}

// A text of more than one line, for DrawText in dc's font. Korean lines end between words, not inside one. Chinese ones are
// broken here: DrawText lets a line begin with a full stop and end with an opening quote.
static const wchar_t* TxtLines(HDC dc, const wchar_t* s, int w, UINT* fmt)
{
	static wchar_t out[2000];
	int n = 0;
	if (LangIs("ko")) *fmt |= DT_NOFULLWIDTHCHARBREAK;
	if (!LangIs("zh") || !(*fmt & DT_WORDBREAK)) return s;
	while (*s && n < 1990) {
		int len = (int)wcscspn(s, L"\n"), fit = 0;
		SIZE sz;
		GetTextExtentExPointW(dc, s, len, w - S(4), &fit, NULL, &sz);   // DrawText measures a little wider
		int cut = fit < 1 ? 1 : fit;
		while (cut > 1 && cut < len && (wcschr(L"\u3002\uFF0C\u3001\uFF1B\uFF1A\uFF01\uFF1F\u300D\uFF09\u300B", s[cut]) || wcschr(L"\u300C\uFF08\u300A", s[cut - 1])
			|| (s[cut] != L' ' && s[cut - 1] != L' ' && s[cut] < 0x2E80 && s[cut - 1] < 0x2E80))) cut--;   // the last: inside a Latin word or number
		if (cut == 1 && fit > 1) cut = fit;   // nowhere to break it (a long path)
		for (int i = 0; i < cut && n < 1990; i++) out[n++] = s[i];
		s += cut;
		if (cut < len) { out[n++] = L'\n'; while (*s == L' ') s++; }
		else if (*s) out[n++] = *s++;
	}
	out[n] = 0;
	return out;
}

// Draws s at x,y within w (and h when not 0); returns the height it takes.
static int Txt(HDC dc, HFONT f, COLORREF c, int track, const wchar_t* s, int x, int y, int w, int h, UINT fmt)
{
	HFONT old = (HFONT)SelectObject(dc, f);
	for (const wchar_t* k = s; track && *k; k++) if (*k >= 0x2E80) track = 0;   // DrawText runs letter-spaced Korean and Latin into each other
	s = TxtLines(dc, s, w, &fmt);
	RECT m = { x, y, x + w, y + 10000 }, r;
	SetTextColor(dc, c);
	SetBkMode(dc, TRANSPARENT);
	SetTextCharacterExtra(dc, track);
	if (track && (fmt & DT_CENTER) && (fmt & DT_SINGLELINE)) {
		// DT_CENTER leaves the letter-spacing out and pushes tracked labels off to the right: centre them by hand
		SIZE sz;
		GetTextExtentPoint32W(dc, s, (int)wcslen(s), &sz);
		sz.cx -= track;   // no spacing after the last letter
		if (sz.cx < w) { x += (w - sz.cx) / 2; w -= (w - sz.cx) / 2; fmt &= ~DT_CENTER; }
		m.left = x; m.right = x + w;
	}
	DrawTextW(dc, s, -1, &m, fmt | DT_CALCRECT | DT_NOPREFIX);
	if (g_lint) LintText(dc, s, track, &m, x, y, w, h, fmt);
	SetRect(&r, x, y, x + w, h ? y + h : m.bottom);
	DrawTextW(dc, s, -1, &r, fmt | DT_NOPREFIX | (h ? DT_END_ELLIPSIS : 0));
	SetTextCharacterExtra(dc, 0);
	SelectObject(dc, old);
	return m.bottom - y;
}

// The briefing screen's background with its scan lines; winTop is rc's top in window coordinates.
static void ScreenBg(HDC dc, const RECT* rc, int winTop)
{
	int step = S(3) < 2 ? 2 : S(3), base = S(64);
	Fill(dc, rc->left, rc->top, rc->right, rc->bottom, C_SCREEN);
	for (int y = rc->top; y < rc->bottom; y++) {
		int wy = winTop + (y - rc->top) - base;
		if (wy >= 0 && wy % step == 0) Fill(dc, rc->left, y, rc->right, y + 1, C_SCAN);
	}
}

// A sunken dark box: the progress bar's bed, and the frame around a text field.
static void Field(HDC dc, int x, int y, int w, int h)
{
	RECT r = { x, y, x + w, y + h };
	Fill(dc, x, y, x + w, y + h, C_FIELD);
	Bevel(dc, &r, RGB(5, 5, 5), RGB(0x5a, 0x5f, 0x66), 2 * PX);
}

// A segmented bar. pct < 0: a block of segments sliding across (busy, no known length).
static void Bar(HDC dc, int x, int y, int w, int h, int pct)
{
	int px = PX, seg = S(9), gap = S(3), in = S(3) + 2 * px;
	Field(dc, x, y, w, h);
	int l = x + in, rr = x + w - in, t = y + in, b = y + h - in, from = l, to;
	if (pct < 0) {
		int span = (rr - l) * 28 / 100, travel = rr - l + span;
		from = l - span + (int)((GetTickCount() / 4) % (travel > 0 ? travel : 1));
		to = from + span;
	} else to = l + (rr - l) * (pct > 100 ? 100 : pct) / 100;
	for (int sx = l; sx < rr; sx += seg + gap) {
		int a = sx < from ? from : sx, e = sx + seg > to ? to : sx + seg;
		if (e > rr) e = rr;
		if (e > a) Fill(dc, a, t, e, b, C_GOLD);
	}
}

// One button, drawn into rc of dc. winTop: rc's top in window coordinates (check boxes sit on the scan lines).
static void SkinButton(HDC dc, RECT rc, int kind, const wchar_t* text, UINT f, int winTop)
{
	int px = PX;
	BOOL hover = (f & QB_HOVER) != 0, down = (f & QB_DOWN) != 0, disabled = (f & QB_DISABLED) != 0;
	if (g_lint) LintBox(rc.left, rc.top, rc.right, rc.bottom, text);

	if (kind == K_TB) {
		// on the window's own colour, lit only under the mouse
		Fill(dc, rc.left, rc.top, rc.right, rc.bottom, hover || down ? ((f & QB_CLOSE) ? C_PLAY1 : RGB(0x3a, 0x22, 0x20)) : C_BG);
		Fill(dc, rc.left, rc.top, rc.right, rc.top + px, C_BLACK);
		if (f & QB_CLOSE) Fill(dc, rc.right - px, rc.top, rc.right, rc.bottom, C_BLACK);
		int cx = (rc.left + rc.right) / 2, cy = (rc.top + rc.bottom) / 2, a = S(5);
		HPEN pen = CreatePen(PS_SOLID, S(2) < 1 ? 1 : S(2), hover && (f & QB_CLOSE) ? RGB(255, 255, 255) : RGB(0xdc, 0xd6, 0xcb));
		HPEN old = (HPEN)SelectObject(dc, pen);
		if (f & QB_CLOSE) { MoveToEx(dc, cx - a, cy - a, NULL); LineTo(dc, cx + a + 1, cy + a + 1); MoveToEx(dc, cx + a, cy - a, NULL); LineTo(dc, cx - a - 1, cy + a + 1); }
		else { MoveToEx(dc, cx - a, cy + a, NULL); LineTo(dc, cx + a + 1, cy + a); }
		SelectObject(dc, old);
		DeleteObject(pen);
		return;
	}
	if (kind == K_CHECK || kind == K_RADIO) {
		BOOL on = (f & QB_CHECKED) != 0;
		ScreenBg(dc, &rc, winTop);
		int box = S(20), by = (rc.top + rc.bottom - box) / 2;
		RECT b = { rc.left + px, by, rc.left + px + box, by + box };
		COLORREF edge = disabled ? RGB(0x6a, 0x64, 0x5c) : hover ? C_GOLD : C_GOLDDIM;
		Fill(dc, b.left, b.top, b.right, b.bottom, on && kind == K_CHECK ? (disabled ? RGB(0x8a, 0x82, 0x70) : C_GOLD) : C_FIELD);
		Bevel(dc, &b, edge, edge, px);
		if (on && kind == K_RADIO) Fill(dc, b.left + S(5), b.top + S(5), b.right - S(5), b.bottom - S(5), disabled ? RGB(0x8a, 0x82, 0x70) : C_GOLD);
		if (on && kind == K_CHECK) {
			HPEN pen = CreatePen(PS_SOLID, S(3) < 2 ? 2 : S(3), RGB(0x1a, 0x12, 0x06));
			HPEN old = (HPEN)SelectObject(dc, pen);
			MoveToEx(dc, b.left + S(4), by + S(10), NULL);
			LineTo(dc, b.left + S(8), by + S(14));
			LineTo(dc, b.left + S(16), by + S(5));
			SelectObject(dc, old);
			DeleteObject(pen);
		}
		Txt(dc, g_fBody, disabled ? RGB(0x8a, 0x84, 0x7c) : C_TEXT, 0, text, b.right + S(12), rc.top, rc.right - b.right - S(12), rc.bottom - rc.top, DT_SINGLELINE | DT_VCENTER);
		if (f & QB_FOCUS) { RECT fr = { b.right + S(6), rc.top + S(8), rc.right, rc.bottom - S(8) }; SetTextColor(dc, RGB(255, 255, 255)); SetBkColor(dc, C_BLACK); DrawFocusRect(dc, &fr); }
		return;
	}

	COLORREF top, bot, hi, lo, fg;
	if (disabled) { top = RGB(0x34, 0x30, 0x2e); bot = RGB(0x21, 0x1e, 0x1d); hi = RGB(0x55, 0x50, 0x4c); lo = RGB(0x0b, 0x0a, 0x0a); fg = RGB(0x9a, 0x92, 0x88); }
	else if (kind == K_STEEL) { top = C_STEEL1; bot = C_STEEL2; hi = C_STEELHI; lo = C_STEELLO; fg = C_TEXT; }
	else if (kind == K_GOLD) { top = RGB(0xff, 0xe1, 0x68); bot = RGB(0xc7, 0x9a, 0x1b); hi = RGB(0xff, 0xf3, 0xb8); lo = RGB(0x6e, 0x53, 0x0a); fg = RGB(0x1a, 0x12, 0x06); }
	else if (kind == K_PLAY) { top = C_PLAY1; bot = C_PLAY2; hi = C_PRIHI; lo = C_PRILO; fg = C_GOLD; }
	else { top = C_PRI1; bot = C_PRI2; hi = C_PRIHI; lo = C_PRILO; fg = C_GOLD; }
	if (hover && !disabled) { top = Lit(top, kind == K_GOLD ? 0 : 22); bot = Lit(bot, 22); if (kind != K_GOLD) fg = Lit(fg, 10); }

	RECT in = { rc.left + px, rc.top + px, rc.right - px, rc.bottom - px };
	Fill(dc, rc.left, rc.top, rc.right, rc.bottom, C_BLACK);
	Grad(dc, &in, top, bot);
	if (down) Bevel(dc, &in, lo, hi, px); else Bevel(dc, &in, hi, lo, px);

	int off = down ? px : 0, w = rc.right - rc.left, h = rc.bottom - rc.top;
	if (kind == K_PLAY) {
		// the big one: Russo One, a size down when the word is long ("UNINSTALL")
		HFONT font = g_fPlay;
		SIZE sz;
		HFONT old = (HFONT)SelectObject(dc, font);
		SetTextCharacterExtra(dc, S(3));
		GetTextExtentPoint32W(dc, text, (int)wcslen(text), &sz);
		SetTextCharacterExtra(dc, 0);
		SelectObject(dc, old);
		if (sz.cx > w - S(24)) font = g_fPlaySm;
		if (!disabled) Txt(dc, font, RGB(0x30, 0x06, 0x03), S(3), text, rc.left + S(2), rc.top + S(2) + off, w, h, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
		Txt(dc, font, fg, S(3), text, rc.left, rc.top + off, w, h, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	} else if (f & QB_LEFT) {
		int tx = S(16);
		if (f & QB_DISCORD) {
			// the Discord mark (a controller-shaped face with two eyes), our own outline in the button's text colour
			static const POINT k[] = { {5,1},{9,0},{10,2},{14,2},{15,0},{19,1},{22,6},{24,14},{19,18},{17,15},{12,16},{7,15},{5,18},{0,14},{2,6} };
			POINT pt[15];
			int gx = rc.left + S(16), gy = (rc.top + rc.bottom) / 2 - S(9) + off;
			for (int i = 0; i < 15; i++) { pt[i].x = gx + S(k[i].x); pt[i].y = gy + S(k[i].y); }
			COLORREF eye = RGB((GetRValue(top) + GetRValue(bot)) / 2, (GetGValue(top) + GetGValue(bot)) / 2, (GetBValue(top) + GetBValue(bot)) / 2);
			HBRUSH br = CreateSolidBrush(fg), eb = CreateSolidBrush(eye);
			HPEN np = (HPEN)GetStockObject(NULL_PEN);
			HPEN op = (HPEN)SelectObject(dc, np);
			HBRUSH ob = (HBRUSH)SelectObject(dc, br);
			Polygon(dc, pt, 15);
			SelectObject(dc, eb);
			Ellipse(dc, gx + S(6), gy + S(7), gx + S(11), gy + S(13));
			Ellipse(dc, gx + S(13), gy + S(7), gx + S(18), gy + S(13));
			SelectObject(dc, ob);
			SelectObject(dc, op);
			DeleteObject(br);
			DeleteObject(eb);
			tx = S(16 + 24 + 12);
		}
		Txt(dc, g_fBtn, fg, S(2), text, rc.left + tx, rc.top + off, w - tx - S(24), h, DT_SINGLELINE | DT_VCENTER);
	}
	else
		Txt(dc, g_fBtn, fg, S(2), text, rc.left + S(2), rc.top + off, w - S(2), h, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	if (f & QB_EXT) {
		// "opens outside" mark: a box with an arrow leaving its corner
		int a = S(11), x = rc.right - S(16) - a, y = (rc.top + rc.bottom - a) / 2 + off;
		HPEN pen = CreatePen(PS_SOLID, S(2) < 1 ? 1 : S(2), fg);
		HPEN old = (HPEN)SelectObject(dc, pen);
		MoveToEx(dc, x + a / 2, y + S(2), NULL); LineTo(dc, x, y + S(2)); LineTo(dc, x, y + a); LineTo(dc, x + a - S(2), y + a); LineTo(dc, x + a - S(2), y + a / 2);
		MoveToEx(dc, x + a / 2, y + a / 2, NULL); LineTo(dc, x + a, y);
		MoveToEx(dc, x + a - S(4), y, NULL); LineTo(dc, x + a, y); LineTo(dc, x + a, y + S(5));
		SelectObject(dc, old);
		DeleteObject(pen);
	}
	if (f & QB_FOCUS) { RECT fr = { in.left + S(3), in.top + S(3), in.right - S(3), in.bottom - S(3) }; SetTextColor(dc, RGB(255, 255, 255)); SetBkColor(dc, C_BLACK); DrawFocusRect(dc, &fr); }
}

// The Battle Lab logo at the window's top left: the exe's own icon (resource 1, mod/icon/Battlelab.ico, which the
// build scripts embed), 44 window pixels, taken from the nearest size in the .ico. Nothing is drawn if it is missing.
// A load or a draw that fails is tried once more with the icon loaded again; --render's lint.txt says which call failed
// and with what error.
static void SkinLogo(HDC dc)
{
	static HICON ico;
	static int size;
	int sz = S(44);
	for (int go = 0; go < 2; go++) {
		SetLastError(0);
		if (!ico || size != sz) {
			if (ico) DestroyIcon(ico);
			ico = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, sz, sz, LR_DEFAULTCOLOR);
			size = sz;
		}
		if (ico && DrawIconEx(dc, S(12), S(5), ico, sz, sz, 0, NULL, DI_NORMAL)) return;
		if (g_lint) {
			wchar_t why[80];
			swprintf_s(why, 80, L"%s failed, error %lu", ico ? L"DrawIconEx" : L"LoadImage", GetLastError());
			Lint(go ? L"logo missing" : L"logo tried again", why);
		}
		if (ico) DestroyIcon(ico);
		ico = NULL;
	}
}

// The window without its content: background, title bar, hazard strip, the steel frame with the empty screen, the
// status bar's bed and the window's edge.
static void SkinChrome(HDC dc)
{
	int W = S(WIN_W), H = S(WIN_H), px = PX;
	RECT r;
	Fill(dc, 0, 0, W, H, C_BG);
	// No heading band and no window name up here: the logo at the left (the
	// user's later ask the same day), minimise and close at the right, on the window's own colour. The wordmark on
	// the screen says what this is.
	SkinLogo(dc);

	SetRect(&r, S(14), S(55), S(668), S(552));
	Fill(dc, r.left - px, r.top - px, r.right + px, r.bottom + px, C_BLACK);
	Grad(dc, &r, C_STEEL1, C_STEEL2);
	Bevel(dc, &r, C_STEELHI, C_STEELLO, px);
	SetRect(&r, S(21), S(62), S(661), S(545));
	ScreenBg(dc, &r, r.top);
	Bevel(dc, &r, RGB(5, 5, 5), RGB(0x66, 0x6b, 0x73), 2 * px);

	Fill(dc, 0, S(566), W, H, RGB(9, 5, 5));
	Fill(dc, 0, S(566), W, S(566) + px, C_BLACK);
	Fill(dc, 0, S(566) + px, W, S(566) + 2 * px, RGB(0x3a, 0x3d, 0x42));
	SetRect(&r, 0, 0, W, H);
	Bevel(dc, &r, C_BLACK, C_BLACK, px);
}

// "BATTLE LAB / YURI'S REVENGE" and the rule under it, at the top of the screen.
static void SkinWordmark(HDC dc)
{
	int x = S(SCR_X), w = S(SCR_W);
	Txt(dc, g_fWord, C_PRI1, S(1), L"BATTLE LAB", x + S(3), S(SCR_Y) + S(3), w, 0, DT_SINGLELINE);
	int y = S(SCR_Y) + Txt(dc, g_fWord, C_GOLD, S(1), L"BATTLE LAB", x, S(SCR_Y), w, 0, DT_SINGLELINE);
	Txt(dc, g_fSub, C_TEXT, S(10), Tr(L"YURI'S REVENGE"), x + S(2), y + S(2), w, 0, DT_SINGLELINE);
	Fill(dc, x, S(BODY_Y - 22), x + w, S(BODY_Y - 19), C_RULE);
	Fill(dc, x, S(BODY_Y - 22), x + S(64), S(BODY_Y - 19), C_GOLD);
}

// The two-line readout under the top buttons of the column.
static void SkinReadout(HDC dc, const wchar_t* l1, const wchar_t* v1, const wchar_t* l2, const wchar_t* v2)
{
	Field(dc, S(SIDE_X), S(257), S(SIDE_W), S(62));
	Txt(dc, g_fRead, C_MUTED, S(2), l1, S(696), S(266), S(120), S(22), DT_SINGLELINE | DT_VCENTER);
	Txt(dc, g_fReadV, C_GOLD, 0, v1, S(796), S(266), S(136), S(22), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
	Txt(dc, g_fRead, C_MUTED, S(2), l2, S(696), S(290), S(120), S(22), DT_SINGLELINE | DT_VCENTER);
	Txt(dc, g_fReadV, C_GOLD, 0, v2, S(796), S(290), S(136), S(22), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
}

#define STATUS_W 700   // the room for the status bar's line

// The status bar's line (gold for a notice) and the version at its right end.
static void SkinStatus(HDC dc, const wchar_t* text, BOOL gold)
{
	Txt(dc, g_fSmall, gold ? C_GOLD : C_TEXT, 0, text, S(14), S(568), S(STATUS_W), S(32), DT_SINGLELINE | DT_VCENTER);
	Txt(dc, g_fSmall, C_MUTED, 0, L"Battle Lab " GEN_VERSION L" (YR 1.001)", S(WIN_W - 14 - 220), S(568), S(220), S(32), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
}

static int CALLBACK SkinFontSeen(const LOGFONTW* lf, const TEXTMETRICW* tm, DWORD type, LPARAM lp)
{
	(void)lf; (void)tm; (void)type;
	*(BOOL*)lp = TRUE;
	return 0;
}

static BOOL SkinFontExists(const wchar_t* face)
{
	LOGFONTW lf = { 0 };
	BOOL seen = FALSE;
	HDC dc = GetDC(NULL);
	lf.lfCharSet = DEFAULT_CHARSET;
	wcscpy_s(lf.lfFaceName, LF_FACESIZE, face);
	EnumFontFamiliesExW(dc, &lf, SkinFontSeen, (LPARAM)&seen, 0);
	ReleaseDC(NULL, dc);
	return seen;
}

// The first of n fonts that is installed, NULL = none.
static const wchar_t* SkinFontOf(const wchar_t* const* face, int n)
{
	for (int i = 0; i < n; i++) if (SkinFontExists(face[i])) return face[i];
	return NULL;
}

static HFONT SkinFont(const wchar_t* face, int px, int weight)
{
	return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
}

// Loads RCDATA id (a font file built into the exe by scripts/skin-gen.ps1) for this process; TRUE when it took.
static BOOL SkinFontRes(int id)
{
	HRSRC res = FindResourceW(NULL, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
	DWORD count = 0;
	return res && AddFontMemResourceEx(LockResource(LoadResource(NULL, res)), SizeofResource(NULL, res), NULL, &count) && count;
}

// (Re)makes the fonts for g_dpi: the website's type. Russo One (inside the exe as RCDATA 2,
// SIL OFL) for the wordmark, headings, readout labels and every button label; Barlow (RCDATA 3-5, SIL OFL: Regular,
// Medium, SemiBold) for body text and readout values. Without them (a build with no downloads/): Bahnschrift's
// condensed cuts and Segoe UI (Windows 10 and later), Arial where those are missing (Wine). Neither has Korean or Chinese
// letters: those languages use Windows' own fonts for them (or what a Linux with Wine usually has) for all but the wordmark.
static void SkinFonts(HINSTANCE inst)
{
	(void)inst;
	static BOOL probed, russo, barlow;
	static const wchar_t* display = L"Arial Black";
	static const wchar_t* cond = L"Arial Narrow";
	static const wchar_t* body = L"Arial";
	static const wchar_t* bodyM = L"Arial";
	static const wchar_t* bodyB = L"Arial";
	static int condW = FW_BOLD, condB = FW_BOLD, bodyBW = FW_BOLD;
	if (!probed) {
		probed = TRUE;
#ifdef GEN_HAVE_FONT
		russo = SkinFontRes(2);
#endif
#ifdef GEN_HAVE_BARLOW
		barlow = SkinFontRes(3) & SkinFontRes(4) & SkinFontRes(5);
#endif
		if (russo) display = L"Russo One";
		else if (!SkinFontExists(display)) display = L"Arial";
		if (russo) { cond = L"Russo One"; condW = condB = FW_NORMAL; }
		else if (SkinFontExists(L"Bahnschrift SemiBold Condensed")) { cond = L"Bahnschrift SemiBold Condensed"; condW = FW_SEMIBOLD; }
		else if (SkinFontExists(L"Bahnschrift Condensed")) cond = L"Bahnschrift Condensed";
		else if (!SkinFontExists(cond)) cond = L"Arial";
		// Barlow's static cuts name each weight as its own family ("Barlow Medium", "Barlow SemiBold"), as GDI wants them
		if (barlow) { body = L"Barlow"; bodyM = L"Barlow Medium"; bodyB = L"Barlow SemiBold"; bodyBW = FW_NORMAL; }
		else if (SkinFontExists(L"Segoe UI")) { body = bodyM = L"Segoe UI"; bodyB = L"Segoe UI Semibold"; bodyBW = FW_NORMAL; }
		if (!barlow && !SkinFontExists(bodyB)) { bodyB = body; bodyBW = FW_SEMIBOLD; }
	}
	static const wchar_t* const korean[] = { L"Malgun Gothic", L"Noto Sans CJK KR", L"Noto Sans KR", L"NanumGothic", L"Gulim" };
	static const wchar_t* const chinese[] = { L"Microsoft JhengHei UI", L"Microsoft JhengHei", L"Noto Sans CJK TC", L"Noto Sans TC", L"WenQuanYi Micro Hei", L"PMingLiU" };
	const wchar_t* asian = LangIs("ko") ? SkinFontOf(korean, 5) : LangIs("zh") ? SkinFontOf(chinese, 6) : NULL;
	HFONT* all[] = { &g_fWord, &g_fPlay, &g_fPlaySm, &g_fSub, &g_fHead, &g_fBig, &g_fBtn, &g_fBody, &g_fSmall, &g_fRead, &g_fReadV };
	for (int i = 0; i < (int)(sizeof all / sizeof all[0]); i++) if (*all[i]) DeleteObject(*all[i]);
	g_fWord = SkinFont(display, 68, FW_NORMAL);
	if (asian) {
		g_fPlay = SkinFont(asian, 34, FW_BOLD);
		g_fPlaySm = SkinFont(asian, 26, FW_BOLD);
		g_fSub = SkinFont(asian, 20, FW_BOLD);
		g_fHead = SkinFont(asian, 15, FW_BOLD);
		g_fBig = SkinFont(asian, 25, FW_BOLD);
		g_fBtn = SkinFont(asian, 16, FW_BOLD);
		g_fBody = SkinFont(asian, 16, FW_NORMAL);
		g_fSmall = SkinFont(asian, 14, FW_NORMAL);
		g_fRead = SkinFont(asian, 13, FW_BOLD);
		g_fReadV = SkinFont(asian, 16, FW_BOLD);
		return;
	}
	g_fPlay = SkinFont(display, 36, FW_NORMAL);
	g_fPlaySm = SkinFont(display, 26, FW_NORMAL);
	// Russo One is far wider than a condensed cut: the same lines at smaller sizes
	g_fSub = SkinFont(cond, russo ? 19 : 24, condW);
	g_fHead = SkinFont(cond, russo ? 14 : 17, condB);
	g_fBig = SkinFont(cond, russo ? 25 : 32, condB);
	g_fBtn = SkinFont(cond, russo ? 14 : 20, condW);
	g_fBody = SkinFont(body, 17, FW_NORMAL);
	g_fSmall = SkinFont(bodyM, 15, FW_NORMAL);
	g_fRead = SkinFont(cond, russo ? 12 : 15, condW);
	g_fReadV = SkinFont(russo ? bodyB : cond, 18, russo ? bodyBW : condW);
}

// Sharp at any Windows scale: per-monitor where Windows has it (10 1703+), system-wide before that. Returns the DPI
// to lay the window out for; SkinWindowDpi corrects it once the window exists.
static int SkinDpiAware(void)
{
	HMODULE user = GetModuleHandleW(L"user32.dll");
	BOOL (WINAPI* setCtx)(HANDLE) = (BOOL (WINAPI*)(HANDLE))GetProcAddress(user, "SetProcessDpiAwarenessContext");
	UINT (WINAPI* dpiForSystem)(void) = (UINT (WINAPI*)(void))GetProcAddress(user, "GetDpiForSystem");
	if (!setCtx || !setCtx((HANDLE)-4)) SetProcessDPIAware();
	if (dpiForSystem) return (int)dpiForSystem();
	HDC dc = GetDC(NULL);
	int dpi = GetDeviceCaps(dc, LOGPIXELSX);
	ReleaseDC(NULL, dc);
	return dpi;
}

static int SkinWindowDpi(HWND w, int fallback)
{
	UINT (WINAPI* dpiForWindow)(HWND) = (UINT (WINAPI*)(HWND))GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
	return dpiForWindow ? (int)dpiForWindow(w) : fallback;
}

// The window's place for g_dpi: centred on the work area.
// Show the window in one piece: it stays cloaked (on screen for Windows, not
// drawn by the compositor) until the window and every child control have painted, then appears whole, instead of
// the owner-drawn buttons showing before the background and panel.
static void SkinShowWhole(HWND w, int cmd)
{
	BOOL cloak = TRUE;
	BOOL cloaked = SUCCEEDED(DwmSetWindowAttribute(w, DWMWA_CLOAK, &cloak, sizeof cloak));
	ShowWindow(w, cmd);
	RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
	if (cloaked) { GdiFlush(); DwmFlush(); cloak = FALSE; DwmSetWindowAttribute(w, DWMWA_CLOAK, &cloak, sizeof cloak); }
}

static void SkinCentre(HWND w)
{
	RECT work;
	wchar_t off[4];
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	// Tests (scripts/test-launcher.py) click by message and never need to see the window: fully see-through, mouse
	// passes through it, never takes the keyboard, not on the taskbar. (Moved off screen instead, Windows stops asking
	// the buttons to paint, and the tests check that they do.)
	if (GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {
		SetWindowLongW(w, GWL_EXSTYLE, GetWindowLongW(w, GWL_EXSTYLE) | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
		SetLayeredWindowAttributes(w, 0, 0, LWA_ALPHA);
	}
	SetWindowPos(w, NULL, work.left + (work.right - work.left - S(WIN_W)) / 2, work.top + (work.bottom - work.top - S(WIN_H)) / 2,
		S(WIN_W), S(WIN_H), SWP_NOZORDER | SWP_NOACTIVATE);
}

// A 96-DPI rectangle scaled so that neighbours still touch.
static void SkinPlace(HWND c, int x, int y, int w, int h)
{
	SetWindowPos(c, NULL, S(x), S(y), S(x + w) - S(x), S(y + h) - S(y), SWP_NOZORDER | SWP_NOACTIVATE);
}

// Opens lint.txt in dir for the pictures to come; SkinLintEnd looks at every text the status bar can show and closes it.
static void SkinLintStart(const wchar_t* dir)
{
	wchar_t p[MAX_PATH];
	CreateDirectoryW(dir, NULL);
	if (PathPrintf(p, MAX_PATH, L"%s\\lint.txt", dir) && _wfopen_s(&g_lint, p, L"w, ccs=UTF-8")) g_lint = NULL;
}

static void SkinLintEnd(void)
{
	HDC dc = GetDC(NULL);
	HFONT old = (HFONT)SelectObject(dc, g_fSmall);
	g_lintAt = L"status bar";
	for (int i = 0; g_lint && i < (int)(sizeof k_statusTexts / sizeof k_statusTexts[0]); i++) {
		SIZE sz;
		wchar_t t[400];
		int k = 0;
		for (const wchar_t* c = Tr(k_statusTexts[i]); *c && k < 370; c++) {
			// a number: the widest there is, 200 files (zipread.h); a name: 20 letters (a longer one is cut short: TrFit)
			const wchar_t* part = c[0] != L'%' ? NULL : c[1] == L'd' ? L"200" : c[1] == L's' ? L"A map name 20 letters" : c[1] == L'%' ? L"%" : NULL;
			if (part) { while (*part) t[k++] = *part++; c++; }
			else t[k++] = *c;
		}
		t[k] = 0;
		GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
		if (sz.cx > S(STATUS_W)) Lint(L"too wide", t);
	}

	SelectObject(dc, old);
	ReleaseDC(NULL, dc);
	if (g_lint) fclose(g_lint);
	g_lint = NULL;
}

// Writes what draw() paints (the window at g_dpi) to a 32-bit .bmp: nothing is read from the screen.
static void SkinRenderTo(const wchar_t* path, void (*draw)(HDC))
{
	int w = S(WIN_W), h = S(WIN_H);
	BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), w, h, 1, 32, BI_RGB } };
	void* bits = NULL;
	HDC screen = GetDC(NULL);
	HDC mem = CreateCompatibleDC(screen);
	HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
	ReleaseDC(NULL, screen);
	g_lintAt = wcsrchr(path, L'\\') ? wcsrchr(path, L'\\') + 1 : path;
	g_lintButtons = FALSE;
	g_boxN = 0;
	draw(mem);
	GdiFlush();
	BITMAPFILEHEADER fh = { 0x4d42, (DWORD)(sizeof fh + sizeof(BITMAPINFOHEADER) + w * h * 4), 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER) };
	HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
	if (f != INVALID_HANDLE_VALUE) {
		DWORD n;
		WriteFile(f, &fh, sizeof fh, &n, NULL);
		WriteFile(f, &bi.bmiHeader, sizeof(BITMAPINFOHEADER), &n, NULL);
		WriteFile(f, bits, w * h * 4, &n, NULL);
		CloseHandle(f);
	}
	SelectObject(mem, old);
	DeleteObject(bmp);
	DeleteDC(mem);
}
