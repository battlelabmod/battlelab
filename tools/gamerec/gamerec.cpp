// gamerec: records only one process's sound (and its child processes') to a WAV file, for tests
// (board lxzdq0nlp84fxpav6sh5). Windows process loopback: ActivateAudioInterfaceAsync with
// AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK, Windows 10 2004 (build 19041) or later. No other app's
// sound is captured, and nothing is played or changed.
//
//   gamerec.exe --name gamemd.exe --out x.wav [--seconds N] [--stopfile PATH]
//   gamerec.exe --pid 1234 --out x.wav
//   gamerec.exe --name gamemd.exe --mute [--out x.wav ...]
//
// --mute: silences the process on the speakers (its audio session's mute, the per-app switch of the Volume Mixer)
// for as long as gamerec runs and switches it back on at the end; the recording still gets the sound. Without
// --out it only mutes (until the process exits or the stop file appears), so a background test stays quiet.
//
// Stops after N seconds, when PATH exists, when the process exits, or on Ctrl+C. The WAV follows wall
// time: stretches where the game plays nothing are written as silence (from the packets' QPC times), so
// a position in the file is a time since the start. x.wav.json gets startEpochMs (the first sample's
// wall time), the format and counters. Format: 48000 Hz, 16-bit, stereo (the engine converts).
// Build: scripts/build-gamerec.ps1 -> tools/bin/gamerec/gamerec.exe.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <vector>

static const DWORD kRate = 48000, kChannels = 2, kBits = 16, kBlock = kChannels * kBits / 8;
static volatile LONG g_stop = 0;

static BOOL WINAPI on_ctrl(DWORD) { g_stop = 1; return TRUE; }

class Handler : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
	LONG ref = 1;
public:
	HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	HRESULT hr = E_FAIL;
	IAudioClient *client = nullptr;
	STDMETHOD(QueryInterface)(REFIID iid, void **out) override {
		if (iid == __uuidof(IUnknown) || iid == __uuidof(IActivateAudioInterfaceCompletionHandler))
			*out = static_cast<IActivateAudioInterfaceCompletionHandler *>(this);
		else if (iid == __uuidof(IAgileObject)) *out = static_cast<IAgileObject *>(this);
		else { *out = nullptr; return E_NOINTERFACE; }
		AddRef(); return S_OK;
	}
	STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&ref); }
	STDMETHOD_(ULONG, Release)() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return r; }
	STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation *op) override {
		IUnknown *unk = nullptr; HRESULT act = E_FAIL;
		hr = op->GetActivateResult(&act, &unk);
		if (SUCCEEDED(hr)) hr = act;
		if (SUCCEEDED(hr) && unk) hr = unk->QueryInterface(IID_PPV_ARGS(&client));
		if (unk) unk->Release();
		SetEvent(done); return S_OK;
	}
};

static DWORD find_pid(const wchar_t *name) {
	DWORD pid = 0; HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	PROCESSENTRY32W pe = { sizeof pe };
	if (snap != INVALID_HANDLE_VALUE && Process32FirstW(snap, &pe))
		do if (!_wcsicmp(pe.szExeFile, name)) { pid = pe.th32ProcessID; break; } while (Process32NextW(snap, &pe));
	if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
	return pid;
}

static void write_header(FILE *f, DWORD dataBytes) {
	DWORD riff = 36 + dataBytes, fmtLen = 16, rate = kRate, bps = kRate * kBlock;
	WORD pcm = 1, ch = kChannels, block = kBlock, bits = kBits;
	fseek(f, 0, SEEK_SET);
	fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmtLen, 4, 1, f);
	fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&bps, 4, 1, f);
	fwrite(&block, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&dataBytes, 4, 1, f);
	fseek(f, 0, SEEK_END);
}

// Mute or unmute every audio session of pid on the default speakers (the game has one per device it opened).
static int set_mute(DWORD pid, BOOL mute) {
	int hits = 0; IMMDeviceEnumerator *en = nullptr; IMMDevice *dev = nullptr; IAudioSessionManager2 *mgr = nullptr;
	IAudioSessionEnumerator *list = nullptr; int n = 0;
	if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return 0;
	if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
		SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void **)&mgr)) &&
		SUCCEEDED(mgr->GetSessionEnumerator(&list)) && SUCCEEDED(list->GetCount(&n)))
		for (int i = 0; i < n; i++) {
			IAudioSessionControl *c = nullptr; IAudioSessionControl2 *c2 = nullptr; ISimpleAudioVolume *v = nullptr; DWORD p = 0;
			if (SUCCEEDED(list->GetSession(i, &c)) && SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&c2))) &&
				SUCCEEDED(c2->GetProcessId(&p)) && p == pid && SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&v))))
				if (SUCCEEDED(v->SetMute(mute, nullptr))) hits++;
			if (v) v->Release(); if (c2) c2->Release(); if (c) c->Release();
		}
	if (list) list->Release(); if (mgr) mgr->Release(); if (dev) dev->Release(); en->Release();
	return hits;
}

static int fail(const char *what, HRESULT hr) { fprintf(stderr, "gamerec: %s failed (0x%08lX)\n", what, (unsigned long)hr); return 1; }

int wmain(int argc, wchar_t **argv) {
	DWORD pid = 0; const wchar_t *name = nullptr, *out = nullptr, *stopfile = nullptr; double seconds = 0; bool mute = false;
	for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--mute")) { mute = true; for (int k = i; k + 1 < argc; k++) argv[k] = argv[k + 1]; argc--; break; }
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!wcscmp(argv[i], L"--pid")) pid = wcstoul(argv[i + 1], nullptr, 10);
		else if (!wcscmp(argv[i], L"--name")) name = argv[i + 1];
		else if (!wcscmp(argv[i], L"--out")) out = argv[i + 1];
		else if (!wcscmp(argv[i], L"--seconds")) seconds = _wtof(argv[i + 1]);
		else if (!wcscmp(argv[i], L"--stopfile")) stopfile = argv[i + 1];
	}
	if ((!out && !mute) || (!pid && !name)) { fprintf(stderr, "usage: gamerec (--pid N | --name EXE) --out FILE.wav [--seconds N] [--stopfile PATH]\n"); return 2; }
	if (!pid && !(pid = find_pid(name))) { fprintf(stderr, "gamerec: %ls is not running\n", name); return 1; }
	HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
	SetConsoleCtrlHandler(on_ctrl, TRUE);

	HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(hr)) return fail("CoInitializeEx", hr);
	if (mute && !out) {   // mute only: keep the game's sessions muted (it may open one later) until it exits or the stop file
		int was = 0;
		for (;;) {
			int n = set_mute(pid, TRUE);
			if (n != was) { fprintf(stderr, "gamerec: muted %d session(s) of pid %lu\n", n, pid); was = n; }
			if (g_stop || (proc && WaitForSingleObject(proc, 500) == WAIT_OBJECT_0)) break;
			if (stopfile && GetFileAttributesW(stopfile) != INVALID_FILE_ATTRIBUTES) break;
		}
		set_mute(pid, FALSE);
		return 0;
	}
	AUDIOCLIENT_ACTIVATION_PARAMS ap = {};
	ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
	ap.ProcessLoopbackParams.TargetProcessId = pid;
	ap.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
	PROPVARIANT pv = {}; pv.vt = VT_BLOB; pv.blob.cbSize = sizeof ap; pv.blob.pBlobData = (BYTE *)&ap;
	Handler *h = new Handler(); IActivateAudioInterfaceAsyncOperation *op = nullptr;
	hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, h, &op);
	if (FAILED(hr)) return fail("ActivateAudioInterfaceAsync (needs Windows 10 2004+)", hr);
	WaitForSingleObject(h->done, 10000);
	if (FAILED(h->hr) || !h->client) return fail("process loopback activation", h->hr);
	IAudioClient *client = h->client;

	WAVEFORMATEX fmt = {};
	fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = kChannels; fmt.nSamplesPerSec = kRate;
	fmt.wBitsPerSample = kBits; fmt.nBlockAlign = kBlock; fmt.nAvgBytesPerSec = kRate * kBlock;
	hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
		AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
		2000000, 0, &fmt, nullptr);   // 200 ms buffer
	if (FAILED(hr)) return fail("IAudioClient::Initialize", hr);
	HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	client->SetEventHandle(ready);
	IAudioCaptureClient *cap = nullptr;
	hr = client->GetService(IID_PPV_ARGS(&cap));
	if (FAILED(hr)) return fail("GetService(IAudioCaptureClient)", hr);

	FILE *f = _wfopen(out, L"wb");
	if (!f) { fprintf(stderr, "gamerec: cannot write %ls\n", out); return 1; }
	write_header(f, 0);
	LARGE_INTEGER freq, q0; QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&q0);
	FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
	ULONGLONG startEpochMs = ((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ULL) / 10000;
	// QPC position from GetBuffer is in 100 ns units; q0 in 100 ns:
	ULONGLONG q0hns = (ULONGLONG)(q0.QuadPart * 10000000.0 / freq.QuadPart);
	hr = client->Start();
	if (FAILED(hr)) return fail("IAudioClient::Start", hr);
	fprintf(stderr, "gamerec: recording pid %lu to %ls\n", pid, out);
	if (mute) fprintf(stderr, "gamerec: muted %d session(s) on the speakers\n", set_mute(pid, TRUE));

	ULONGLONG written = 0, packets = 0, padded = 0, glitches = 0, silentPackets = 0;
	std::vector<BYTE> zeros(kRate * kBlock / 10);
	auto pad_to = [&](ULONGLONG frame) {
		while (written < frame) {
			ULONGLONG n = frame - written; if (n > zeros.size() / kBlock) n = zeros.size() / kBlock;
			fwrite(zeros.data(), kBlock, (size_t)n, f); written += n; padded += n;
		}
	};
	for (;;) {
		DWORD w = WaitForSingleObject(ready, 100);
		if (g_stop) break;
		if (proc && WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) break;
		if (stopfile && GetFileAttributesW(stopfile) != INVALID_FILE_ATTRIBUTES) break;
		LARGE_INTEGER now; QueryPerformanceCounter(&now);
		double elapsed = (now.QuadPart - q0.QuadPart) / (double)freq.QuadPart;
		if (seconds > 0 && elapsed >= seconds) break;
		if (w == WAIT_TIMEOUT) {   // no packets: the game is silent; keep the timeline (100 ms behind, in case one is late)
			ULONGLONG due = (ULONGLONG)((elapsed - 0.1) * kRate);
			if (elapsed > 0.1 && due > written) pad_to(due);
			continue;
		}
		UINT32 next = 0;
		while (SUCCEEDED(cap->GetNextPacketSize(&next)) && next) {
			BYTE *data; UINT32 frames; DWORD flags; UINT64 devpos, qpc;
			if (FAILED(cap->GetBuffer(&data, &frames, &flags, &devpos, &qpc))) break;
			if (qpc > q0hns) {   // place the packet at its own time; never move backwards
				ULONGLONG at = (ULONGLONG)((qpc - q0hns) / 1e7 * kRate);
				if (at > written + kRate / 50) pad_to(at);   // more than 20 ms of nothing before it
			}
			if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) glitches++;
			if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
				silentPackets++;
				for (UINT32 left = frames; left;) {
					UINT32 n = left < zeros.size() / kBlock ? left : (UINT32)(zeros.size() / kBlock);
					fwrite(zeros.data(), kBlock, n, f); left -= n;
				}
			} else fwrite(data, kBlock, frames, f);
			written += frames; packets++;
			cap->ReleaseBuffer(frames);
		}
	}
	client->Stop();
	if (mute) set_mute(pid, FALSE);
	write_header(f, (DWORD)(written * kBlock));
	fclose(f);
	wchar_t js[MAX_PATH + 8]; swprintf(js, MAX_PATH + 8, L"%ls.json", out);
	if (FILE *j = _wfopen(js, L"w")) {
		fprintf(j, "{\"pid\": %lu, \"startEpochMs\": %llu, \"rate\": %lu, \"channels\": %lu, \"bits\": %lu, "
			"\"seconds\": %.3f, \"packets\": %llu, \"paddedSeconds\": %.3f, \"silentPackets\": %llu, \"discontinuities\": %llu}\n",
			pid, startEpochMs, kRate, kChannels, kBits, written / (double)kRate, packets, padded / (double)kRate, silentPackets, glitches);
		fclose(j);
	}
	fprintf(stderr, "gamerec: %.1f s written (%llu packets, %.1f s of silence padding, %llu discontinuities)\n",
		written / (double)kRate, packets, padded / (double)kRate, glitches);
	return 0;
}
