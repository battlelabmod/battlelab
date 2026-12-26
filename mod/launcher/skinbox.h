// The message box of the launcher and the setup, in their look (skin.h), in place of Windows' own (MessageBoxW): the text in
// the steel frame, red buttons, "!" beside a warning or an error. A long text scrolls. It is a Windows dialog underneath
// (class #32770), so Tab, Enter and Esc work as in any box and the owner waits; scripts/test-launcher.py reads its text
// from the control SKINBOX_TEXT and presses its buttons by their ids (IDOK; IDYES, IDNO).
#pragma once
#include "skin.h"
#include <commctrl.h>
#pragma comment(lib, "comctl32.lib")

enum { SKINBOX_TEXT = 165, BX_W = 640, BX_TOP = 42, BX_FOOT = 66, BX_PAD = 18, BX_ICON = 52, BX_BAR = 12, BX_LINES = 14, BX_TIMER = 1 };

typedef struct {
	const wchar_t* title;
	const wchar_t* text;
	HWND owner, edit;
	UINT type;         // MessageBoxW's MB_ flags: MB_YESNO, MB_DEFBUTTON2, the icon
	int line, shown;   // a line's height in pixels, and how many are in view
	int hover, dragAt; // the button under the mouse; where the thumb is held, -1 = not held
} skin_box;

static BOOL BoxAlert(const skin_box* b)
{
	UINT icon = b->type & MB_ICONMASK;
	return icon == MB_ICONERROR || icon == MB_ICONWARNING;
}

static int BoxLines(const skin_box* b) { return (int)SendMessageW(b->edit, EM_GETLINECOUNT, 0, 0); }
static int BoxTop(const skin_box* b) { return (int)SendMessageW(b->edit, EM_GETFIRSTVISIBLELINE, 0, 0); }

// The scroll bar and its thumb; FALSE = every line is in view, no bar.
static BOOL BoxBar(HWND box, const skin_box* b, RECT* bar, RECT* thumb)
{
	RECT r;
	int count = BoxLines(b);
	GetWindowRect(b->edit, &r);
	MapWindowPoints(NULL, box, (POINT*)&r, 2);
	SetRect(bar, S(BX_W - 14 - 8 - BX_BAR), r.top, S(BX_W - 14 - 8), r.bottom);
	*thumb = *bar;
	if (count <= b->shown) return FALSE;
	int high = bar->bottom - bar->top, t = MulDiv(high, b->shown, count);
	if (t < S(24)) t = S(24);
	thumb->top += MulDiv(high - t, BoxTop(b), count - b->shown);
	thumb->bottom = thumb->top + t;
	return TRUE;
}

static void BoxScroll(HWND box, const skin_box* b, int top)
{
	RECT bar, thumb;
	int last = BoxLines(b) - b->shown;
	if (top > last) top = last;
	if (top < 0) top = 0;
	SendMessageW(b->edit, EM_LINESCROLL, 0, top - BoxTop(b));
	if (BoxBar(box, b, &bar, &thumb)) InvalidateRect(box, &bar, FALSE);
}

static void BoxWheel(HWND box, const skin_box* b, WPARAM wp)
{
	BoxScroll(box, b, BoxTop(b) - GET_WHEEL_DELTA_WPARAM(wp) * 3 / WHEEL_DELTA);
}

// The text: no caret, and the keys scroll it. It can still be selected and copied.
static LRESULT CALLBACK BoxText(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
	const skin_box* b = (const skin_box*)data;
	HWND box = GetParent(w);
	if (msg == WM_MOUSEWHEEL) { BoxWheel(box, b, wp); return 0; }
	if (msg == WM_KEYDOWN) {
		int top = BoxTop(b), to = wp == VK_UP ? top - 1 : wp == VK_DOWN ? top + 1 : wp == VK_PRIOR ? top - b->shown : wp == VK_NEXT ? top + b->shown
			: wp == VK_HOME ? 0 : wp == VK_END ? BoxLines(b) : -1000;
		if (to != -1000) { BoxScroll(box, b, to); return 0; }
	}
	if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, BoxText, id);
	LRESULT r = DefSubclassProc(w, msg, wp, lp);
	if (msg == WM_SETFOCUS) HideCaret(w);
	if (msg == WM_MOUSEMOVE && (wp & MK_LBUTTON)) BoxScroll(box, b, BoxTop(b));   // selecting past the edge scrolls: the bar follows
	return r;
}

static void BoxPaint(HWND box, const skin_box* b, HDC dc)
{
	RECT r, f, bar, thumb;
	int px = PX;
	GetClientRect(box, &r);
	Fill(dc, 0, 0, r.right, r.bottom, C_BG);
	Bevel(dc, &r, C_BLACK, C_BLACK, px);
	InflateRect(&r, -px, -px);
	Bevel(dc, &r, C_STEELHI, C_STEEL1, px);
	Txt(dc, g_fHead, C_GOLD, S(2), b->title, S(20), 0, S(BX_W - 90), S(BX_TOP), DT_SINGLELINE | DT_VCENTER);

	SetRect(&f, S(14), S(BX_TOP), S(BX_W - 14), r.bottom + px - S(BX_FOOT));
	Fill(dc, f.left - px, f.top - px, f.right + px, f.bottom + px, C_BLACK);
	Grad(dc, &f, C_STEEL1, C_STEEL2);
	Bevel(dc, &f, C_STEELHI, C_STEELLO, px);
	InflateRect(&f, -S(5), -S(5));
	Fill(dc, f.left, f.top, f.right, f.bottom, C_SCREEN);
	Bevel(dc, &f, RGB(5, 5, 5), RGB(0x66, 0x6b, 0x73), px);

	if (BoxAlert(b)) {
		RECT i = { S(14 + BX_PAD), f.top + S(BX_PAD - 5), S(14 + BX_PAD + 36), f.top + S(BX_PAD - 5 + 36) };
		SkinButton(dc, i, K_RED, L"", 0, 0);
		Txt(dc, g_fBig, C_GOLD, 0, L"!", i.left, i.top, i.right - i.left, i.bottom - i.top, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	}
	if (BoxBar(box, b, &bar, &thumb)) {
		Fill(dc, bar.left, bar.top, bar.right, bar.bottom, C_SCAN);
		Grad(dc, &thumb, C_STEEL1, C_STEEL2);
		Bevel(dc, &thumb, C_STEELHI, C_STEELLO, px);
	}
}

static HWND BoxButton(HWND box, int id, const wchar_t* text, int x, int y, int w, int h, DWORD style)
{
	HWND c = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | BS_NOTIFY | style, 0, 0, 10, 10, box, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
	SkinPlace(c, x, y, w, h);
	return c;
}

static void BoxBuild(HWND box, skin_box* b)
{
	wchar_t* text;
	wchar_t off[4];
	BOOL yesNo = (b->type & MB_TYPEMASK) == MB_YESNO;
	int left = 14 + BX_PAD + (BoxAlert(b) ? BX_ICON : 0), n = 0;
	TEXTMETRICW tm;

	if (GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) {   // the tests: not to be seen, as the launcher's window (SkinCentre)
		SetWindowLongW(box, GWL_EXSTYLE, GetWindowLongW(box, GWL_EXSTYLE) | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
		SetLayeredWindowAttributes(box, 0, 0, LWA_ALPHA);
	}
	SetWindowTextW(box, b->title);
	SendMessageW(box, WM_SETICON, ICON_BIG, (LPARAM)LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1)));

	HDC dc = GetDC(box);
	HFONT old = (HFONT)SelectObject(dc, g_fBody);
	GetTextMetricsW(dc, &tm);
	SelectObject(dc, old);
	ReleaseDC(box, dc);
	b->line = tm.tmHeight;

	// the text control wants \r\n, and no empty lines at the end
	text = (wchar_t*)malloc((wcslen(b->text) * 2 + 1) * sizeof(wchar_t));
	if (text) {
		for (const wchar_t* c = b->text; *c; c++) {
			if (*c == L'\n' && (c == b->text || c[-1] != L'\r')) text[n++] = L'\r';
			text[n++] = *c;
		}
		while (n && (text[n - 1] == L'\n' || text[n - 1] == L'\r')) n--;
		text[n] = 0;
	}
	b->edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_READONLY,
		S(left), S(BX_TOP + BX_PAD), S(BX_W - 14 - 8 - BX_BAR - 8 - left), S(200), box, (HMENU)(INT_PTR)SKINBOX_TEXT, GetModuleHandleW(NULL), NULL);
	SendMessageW(b->edit, EM_SETLIMITTEXT, 0, 0);
	SendMessageW(b->edit, WM_SETFONT, (WPARAM)g_fBody, 0);
	SetWindowTextW(b->edit, text ? text : b->text);
	free(text);
	SetWindowSubclass(b->edit, BoxText, 1, (DWORD_PTR)b);

	// as high as the text, up to BX_LINES lines; the whole box follows
	b->shown = BoxLines(b);
	if (b->shown > BX_LINES) b->shown = BX_LINES;
	int high = b->shown * b->line, least = BoxAlert(b) ? S(36) : S(24), down = high < least ? (least - high) / 2 : 0;
	SetWindowPos(b->edit, NULL, S(left), S(BX_TOP + BX_PAD) + down, S(BX_W - 14 - 8 - BX_BAR - 8 - left), high, SWP_NOZORDER | SWP_NOACTIVATE);
	int h = S(BX_TOP + 2 * BX_PAD + BX_FOOT) + (high < least ? least : high), by = MulDiv(h, 96, g_dpi) - 53;

	HWND first;
	if (yesNo) {
		HWND yes = BoxButton(box, IDYES, Tr(L"YES"), BX_W - 14 - 2 * 120 - 10, by, 120, 40, WS_TABSTOP);
		HWND no = BoxButton(box, IDNO, Tr(L"NO"), BX_W - 14 - 120, by, 120, 40, WS_TABSTOP);
		first = (b->type & MB_DEFMASK) == MB_DEFBUTTON2 ? no : yes;
	} else first = BoxButton(box, IDOK, Tr(L"OK"), BX_W - 14 - 120, by, 120, 40, WS_TABSTOP);
	BoxButton(box, IDCANCEL, L"", BX_W - 48, 3, 44, 36, 0);
	SendMessageW(box, DM_SETDEFID, GetDlgCtrlID(first), 0);

	// over the owner, or in the middle of the screen when there is none to see
	RECT at;
	if (b->owner && IsWindowVisible(b->owner) && !IsIconic(b->owner)) GetWindowRect(b->owner, &at);
	else SystemParametersInfoW(SPI_GETWORKAREA, 0, &at, 0);
	SetWindowPos(box, NULL, (at.left + at.right - S(BX_W)) / 2, (at.top + at.bottom - h) / 2, S(BX_W), h, SWP_NOZORDER | SWP_NOACTIVATE);
	b->dragAt = -1;
	SetTimer(box, BX_TIMER, 50, NULL);
	SetFocus(first);
}

static INT_PTR CALLBACK BoxProc(HWND box, UINT msg, WPARAM wp, LPARAM lp)
{
	skin_box* b = (skin_box*)GetWindowLongPtrW(box, DWLP_USER);
	POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
	RECT bar, thumb;

	if (msg == WM_INITDIALOG) {
		SetWindowLongPtrW(box, DWLP_USER, lp);
		BoxBuild(box, (skin_box*)lp);
		return FALSE;   // the focus is set
	}
	if (!b) return FALSE;
	switch (msg) {
	case WM_ERASEBKGND:
		SetWindowLongPtrW(box, DWLP_MSGRESULT, 1);
		return TRUE;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		RECT r;
		HDC dc = BeginPaint(box, &ps), mem = CreateCompatibleDC(dc);
		GetClientRect(box, &r);
		HBITMAP bmp = CreateCompatibleBitmap(dc, r.right, r.bottom), old = (HBITMAP)SelectObject(mem, bmp);
		BoxPaint(box, b, mem);
		BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
		SelectObject(mem, old);
		DeleteObject(bmp);
		DeleteDC(mem);
		EndPaint(box, &ps);
		return TRUE;
	}
	case WM_CTLCOLORSTATIC:   // the text (a read-only edit asks as a static)
		SetTextColor((HDC)wp, C_TEXT);
		SetBkColor((HDC)wp, C_SCREEN);
		SetDCBrushColor((HDC)wp, C_SCREEN);
		return (INT_PTR)GetStockObject(DC_BRUSH);
	case WM_DRAWITEM: {
		const DRAWITEMSTRUCT* d = (const DRAWITEMSTRUCT*)lp;
		wchar_t t[40];
		BOOL x = d->CtlID == IDCANCEL;
		GetWindowTextW(d->hwndItem, t, 40);
		SkinButton(d->hDC, d->rcItem, x ? K_TB : K_RED, t, (x ? QB_CLOSE : 0) | ((d->itemState & ODS_SELECTED) ? QB_DOWN : 0) | (b->hover == (int)d->CtlID ? QB_HOVER : 0)
			| ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT) ? QB_FOCUS : 0), 0);
		return TRUE;
	}
	case WM_TIMER: {   // which button is under the mouse
		POINT m;
		GetCursorPos(&m);
		HWND w = WindowFromPoint(m);
		int id = w && GetParent(w) == box ? GetDlgCtrlID(w) : 0, was = b->hover;
		if (id == was) return TRUE;
		b->hover = id;
		if (was) InvalidateRect(GetDlgItem(box, was), NULL, FALSE);
		if (id && id != SKINBOX_TEXT) InvalidateRect(GetDlgItem(box, id), NULL, FALSE);
		return TRUE;
	}
	case WM_NCHITTEST:   // its title moves it
		ScreenToClient(box, &p);
		if (p.y < 0 || p.y >= S(BX_TOP)) return FALSE;
		SetWindowLongPtrW(box, DWLP_MSGRESULT, HTCAPTION);
		return TRUE;
	case WM_MOUSEWHEEL: BoxWheel(box, b, wp); return TRUE;
	case WM_LBUTTONDOWN:
		if (!BoxBar(box, b, &bar, &thumb) || !PtInRect(&bar, p)) return FALSE;
		if (PtInRect(&thumb, p)) { b->dragAt = p.y - thumb.top; SetCapture(box); }
		else BoxScroll(box, b, BoxTop(b) + (p.y < thumb.top ? -b->shown : b->shown));
		return TRUE;
	case WM_MOUSEMOVE:
		if (b->dragAt < 0 || !BoxBar(box, b, &bar, &thumb)) return FALSE;
		{
			int room = (bar.bottom - bar.top) - (thumb.bottom - thumb.top), y = p.y - b->dragAt - bar.top;
			if (room > 0) BoxScroll(box, b, MulDiv(y < 0 ? 0 : y, BoxLines(b) - b->shown, room));
		}
		return TRUE;
	case WM_LBUTTONUP: if (b->dragAt >= 0) ReleaseCapture(); return TRUE;
	case WM_CAPTURECHANGED: b->dragAt = -1; return TRUE;
	case WM_COMMAND: {
		int id = LOWORD(wp), code = HIWORD(wp);
		BOOL yesNo = (b->type & MB_TYPEMASK) == MB_YESNO;
		if (code == BN_SETFOCUS && (id == IDOK || id == IDYES || id == IDNO)) { SendMessageW(box, DM_SETDEFID, id, 0); return TRUE; }   // Enter presses the one with the focus
		if (code != BN_CLICKED) return FALSE;
		if (id == IDCANCEL) id = yesNo ? IDNO : IDOK;   // Esc and the X
		if (yesNo ? id == IDYES || id == IDNO : id == IDOK) { KillTimer(box, BX_TIMER); EndDialog(box, id); return TRUE; }
		return FALSE;
	}
	}
	return FALSE;
}

// As MessageBoxW: IDOK, IDYES or IDNO. type: MB_OK or MB_YESNO, MB_DEFBUTTON2, an MB_ICON (0 = no sound and no "!").
static int SkinBox(HWND owner, const wchar_t* text, const wchar_t* title, UINT type)
{
	struct { DLGTEMPLATE t; WORD menu, cls, title; } box = { { WS_POPUP | WS_SYSMENU | WS_CLIPCHILDREN, 0, 0, 0, 0, 100, 100 }, 0, 0, 0 };
	skin_box b = { title, text, owner, NULL, type };
	if (!g_fBody) {   // before the program's own window
		g_dpi = SkinDpiAware();
		SkinFonts(GetModuleHandleW(NULL));
	}
	if (!owner) box.t.dwExtendedStyle = WS_EX_APPWINDOW;   // on the taskbar, as there is no window it belongs to
	wchar_t off[4];
	if ((type & MB_ICONMASK) && !GetEnvironmentVariableW(L"YRQOL_TEST_OFFSCREEN", off, 4)) MessageBeep(type & MB_ICONMASK);
	INT_PTR r = DialogBoxIndirectParamW(GetModuleHandleW(NULL), &box.t, owner, BoxProc, (LPARAM)&b);
	return r > 0 ? (int)r : MessageBoxW(owner, text, title, type);   // no box could be made: Windows' own
}
