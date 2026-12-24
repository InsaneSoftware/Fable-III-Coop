// Optional extra DLLs (graphics add-ons such as ReShade), loaded from my_new_launcher only.
//
// The launcher puts their full paths in F3L_PRELOAD, separated by ';'. Nothing is loaded when
// the variable is not set, and paths outside my_new_launcher are refused.
//
// They are loaded from DllMain, while the main thread is still inside the Windows loader.
// Loading from XLiveInitializeEx was tried first (2026-12-23): the game calls it on a second
// thread while the main thread goes on to Direct3DCreate9, and ReShade (about 300 ms to set
// up its hooks) finished only 12 ms before that call. In DllMain the order is fixed. An
// add-on loaded this way must be safe to load under the loader lock; ReShade is, because it
// is normally installed as a d3d9.dll proxy that Windows loads the same way.
#include "common.h"

void PreloadInit()
{
	static bool done = false;
	if (done) return;
	done = true;
	static wchar_t list[8192];
	DWORD n = GetEnvironmentVariableW(L"F3L_PRELOAD", list, _countof(list));
	if (n == 0 || n >= _countof(list)) return;
	const std::wstring& home = HomeDir();
	std::wstring all(list, n);
	size_t pos = 0;
	while (pos <= all.size()) {
		size_t end = all.find(L';', pos);
		if (end == std::wstring::npos) end = all.size();
		std::wstring path = all.substr(pos, end - pos);
		pos = end + 1;
		if (path.empty()) continue;
		if (path.size() <= home.size() || _wcsnicmp(path.c_str(), home.c_str(), home.size()) != 0 || path.find(L"..") != std::wstring::npos) {
			Log("Preload refused (not inside my_new_launcher): %ls", path.c_str());
			continue;
		}
		HMODULE m = LoadLibraryW(path.c_str());
		if (m) Log("Preload %ls -> %p", path.c_str(), m);
		else Log("Preload %ls failed, error %lu", path.c_str(), GetLastError());
	}
}
