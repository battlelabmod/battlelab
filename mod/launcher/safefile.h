// Shared by the launcher (launcher.c) and the setup (../installer/installer.c), board sec-update-payload-reread:
// folders in %TEMP% that nobody else can open or plant beforehand, names nobody can guess, and the SHA-256 of an
// open file. Both link advapi32.lib and bcrypt.lib.
#pragma once
#include <windows.h>
#include <sddl.h>
#include <bcrypt.h>
#include <wchar.h>
#include <stdarg.h>
#include <stdio.h>

// 16 hex digits from the system's random generator (64 bits) into out. FALSE if it failed.
static BOOL RandomHex16(wchar_t out[17])
{
	static const wchar_t hx[] = L"0123456789abcdef";
	BYTE r[8];
	if (BCryptGenRandom(NULL, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return FALSE;
	for (int i = 0; i < 8; i++) { out[2 * i] = hx[r[i] >> 4]; out[2 * i + 1] = hx[r[i] & 15]; }
	out[16] = 0;
	return TRUE;
}

// Makes path as a NEW folder that only this Windows user and SYSTEM can open: its own access list, nothing
// inherited, so a temp folder shared between users (C:\Temp) gives the others no way in. FALSE when it couldn't,
// and also when something of that name is already there (ERROR_ALREADY_EXISTS): a folder put there beforehand is
// never used. What is created inside inherits the same list.
static BOOL MakePrivateDir(const wchar_t* path)
{
	HANDLE tok;
	DWORD_PTR buf[(sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE) / sizeof(DWORD_PTR) + 1];
	DWORD n = 0;
	wchar_t* sid = NULL;
	PSECURITY_DESCRIPTOR sd = NULL;
	BOOL ok = FALSE;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return FALSE;
	if (GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n) && ConvertSidToStringSidW(((TOKEN_USER*)buf)->User.Sid, &sid)) {
		wchar_t sddl[256] = L"D:P(A;OICI;FA;;;";   // P: protected, nothing inherited from the folder above
		if (wcscat_s(sddl, 256, sid) == 0 && wcscat_s(sddl, 256, L")(A;OICI;FA;;;SY)") == 0
			&& ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL)) {
			SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
			ok = CreateDirectoryW(path, &sa);   // fails with ERROR_ALREADY_EXISTS if anything has that name
			LocalFree(sd);
		}
		LocalFree(sid);
	}
	CloseHandle(tok);
	return ok;
}

// SHA-256 of everything in an open file, read from its start through that handle.
static BOOL Sha256File(HANDLE f, BYTE out[32])
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	BOOL ok = FALSE;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return FALSE;
	if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
		static BYTE buf[65536];
		DWORD n;
		ok = SetFilePointer(f, 0, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER;
		while (ok) {
			if (!ReadFile(f, buf, sizeof buf, &n, NULL)) { ok = FALSE; break; }   // a read error is a failure, never a short hash
			if (!n) break;
			ok = BCryptHashData(h, buf, n, 0) >= 0;
		}
		ok = ok && BCryptFinishHash(h, out, 32, 0) >= 0;
		BCryptDestroyHash(h);
	}
	BCryptCloseAlgorithmProvider(alg, 0);
	return ok;
}

// 32 bytes as 64 lowercase hex digits (what --sha256 carries).
static void HexOf32(const BYTE h[32], wchar_t out[65])
{
	static const wchar_t hx[] = L"0123456789abcdef";
	for (int i = 0; i < 32; i++) { out[2 * i] = hx[h[i] >> 4]; out[2 * i + 1] = hx[h[i] & 15]; }
	out[64] = 0;
}

// Exactly 64 hex digits (either case) into 32 bytes; FALSE for anything else.
static BOOL ParseHex32(const wchar_t* s, BYTE out[32])
{
	for (int i = 0; i < 64; i++) {
		wchar_t c = s[i];
		int v = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
		if (v < 0) return FALSE;
		if (i & 1) out[i / 2] = (BYTE)(out[i / 2] | v); else out[i / 2] = (BYTE)(v << 4);
	}
	return s[64] == 0;
}

// Paths that may not fit (board bug-installer-long-path-abort): swprintf_s and wcscpy_s END THE PROGRAM when the
// text is longer than the buffer, so a very long %TEMP% or install path stopped the setup or the launcher dead, an
// uninstall half way. These cut nothing: when the whole text does not fit they leave out EMPTY and answer FALSE,
// and the caller treats that as "couldn't" (never a shortened path, which could name some other file).
static BOOL PathPrintf(wchar_t* out, size_t size, const wchar_t* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	int n = _vsnwprintf_s(out, size, _TRUNCATE, fmt, a);
	va_end(a);
	if (n >= 0) return TRUE;
	if (size) out[0] = 0;
	return FALSE;
}

static BOOL PathCopy(wchar_t* out, size_t size, const wchar_t* src)
{
	if (size && wcslen(src) < size) { wcscpy_s(out, size, src); return TRUE; }
	if (size) out[0] = 0;
	return FALSE;
}

// This exe's full path into out (MAX_PATH): FALSE, out empty, when it didn't fit (GetModuleFileNameW then cuts it).
static BOOL SelfPath(wchar_t out[MAX_PATH])
{
	DWORD n = GetModuleFileNameW(NULL, out, MAX_PATH);
	if (n && n < MAX_PATH) return TRUE;
	out[0] = 0;
	return FALSE;
}
