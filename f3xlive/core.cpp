// Core: logging, handle table, notifications, overlapped results, start-up, render hooks,
// protected buffers and protected data.
#include "common.h"
#include "sms-service.h"
#include <stdarg.h>

static CRITICAL_SECTION g_logLock;
static CRITICAL_SECTION g_objLock;
static FILE* g_log = nullptr;
static std::wstring g_home;
static std::map<HANDLE, Obj*> g_objs;

const std::wstring& HomeDir() { return g_home; }

void LogInit(HMODULE self)
{
	InitializeCriticalSection(&g_logLock);
	InitializeCriticalSection(&g_objLock);
	wchar_t path[MAX_PATH * 2] = {};
	GetModuleFileNameW(self, path, MAX_PATH * 2 - 1);
	std::wstring p(path);
	size_t cut = p.find_last_of(L"\\/");
	p = p.substr(0, cut); // ...\my_new_launcher\bin
	cut = p.find_last_of(L"\\/");
	g_home = p.substr(0, cut + 1); // the my_new_launcher folder, with trailing slash
	std::wstring logs = g_home + L"logs";
	CreateDirectoryW(logs.c_str(), nullptr);
	g_log = _wfsopen((logs + L"\\xlive.log").c_str(), L"w", _SH_DENYWR);
	if (!g_log) {
		// A second game on this PC (co-op test): the first one holds xlive.log.
		wchar_t name[40];
		swprintf(name, 40, L"\\xlive_%lu.log", GetCurrentProcessId());
		g_log = _wfsopen((logs + name).c_str(), L"w", _SH_DENYWR);
	}
	wchar_t exe[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, exe, MAX_PATH - 1);
	Log("f3xlive loaded into %ls (pid %lu)", exe, GetCurrentProcessId());
}

void Log(const char* fmt, ...)
{
	if (!g_log) return;
	char line[1500];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	SYSTEMTIME t;
	GetLocalTime(&t);
	EnterCriticalSection(&g_logLock);
	fprintf(g_log, "%02d:%02d:%02d.%03d [%5lu] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId(), line);
	fflush(g_log);
	LeaveCriticalSection(&g_logLock);
}

// ---- handles -------------------------------------------------------------------------
void ObjLock() { EnterCriticalSection(&g_objLock); }
void ObjUnlock() { LeaveCriticalSection(&g_objLock); }

HANDLE ObjCreate(ObjType type, const char* what)
{
	HANDLE h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	Obj* o = new Obj();
	o->type = type;
	o->what = what;
	ObjLock();
	g_objs[h] = o;
	ObjUnlock();
	return h;
}

Obj* ObjGet(HANDLE h, ObjType type)
{
	auto it = g_objs.find(h);
	if (it == g_objs.end() || it->second->type != type) return nullptr;
	return it->second;
}

bool ObjClose(HANDLE h)
{
	ObjLock();
	auto it = g_objs.find(h);
	if (it == g_objs.end()) {
		ObjUnlock();
		return false;
	}
	delete it->second;
	g_objs.erase(it);
	ObjUnlock();
	CloseHandle(h);
	return true;
}

void NotifyAll(DWORD id, ULONG_PTR param)
{
	// Area is bits 25..30 of the id; listeners subscribe with a bit mask (1 << area).
	ULONGLONG areaBit = 1ull << ((id >> 25) & 0x3F);
	ObjLock();
	for (auto& kv : g_objs) {
		Obj* o = kv.second;
		if (o->type == OBJ_LISTENER && (o->areas & areaBit)) {
			o->queue.push_back({ id, param });
			SetEvent(kv.first);
		}
	}
	ObjUnlock();
}

// ---- overlapped ----------------------------------------------------------------------
DWORD Complete(PXOVERLAPPED ov, DWORD error, DWORD result)
{
	if (!ov) return error;
	ov->InternalLow = error;
	ov->InternalHigh = result;
	ov->dwExtendedError = error ? HRESULT_FROM_WIN32(error) : 0;
	if (ov->hEvent) SetEvent(ov->hEvent);
	if (ov->pCompletionRoutine) ov->pCompletionRoutine(error, result, (DWORD)(DWORD_PTR)ov);
	return ERROR_IO_PENDING;
}

// #1082
XAPI(DWORD) XGetOverlappedExtendedError(PXOVERLAPPED ov)
{
	if (!ov) return ERROR_INVALID_PARAMETER;
	LOG_GATED("XGetOverlappedExtendedError -> %08lx", ov->dwExtendedError);
	return ov->dwExtendedError;
}

// #1083
XAPI(DWORD) XGetOverlappedResult(PXOVERLAPPED ov, LPDWORD pdwResult, BOOL bWait)
{
	if (!ov) return ERROR_INVALID_PARAMETER;
	if (pdwResult) *pdwResult = (DWORD)ov->InternalHigh;
	LOG_GATED("XGetOverlappedResult -> %lu (result %lu)", (DWORD)ov->InternalLow, (DWORD)ov->InternalHigh);
	return (DWORD)ov->InternalLow;
}

// #5254
XAPI(DWORD) XCancelOverlapped(PXOVERLAPPED ov)
{
	LOG_GATED("XCancelOverlapped");
	return ERROR_SUCCESS;
}

// #5251
XAPI(BOOL) XCloseHandle(HANDLE h)
{
	bool ok = ObjClose(h);
	LOG_GATED("XCloseHandle(%p) -> %d", h, ok);
	if (!ok) {
		SetLastError(ERROR_INVALID_HANDLE);
		return FALSE;
	}
	return TRUE;
}

// ---- notifications -------------------------------------------------------------------
// #5270
XAPI(HANDLE) XNotifyCreateListener(ULONGLONG qwAreas)
{
	UserInit();
	HANDLE h = ObjCreate(OBJ_LISTENER, "listener");
	ObjLock();
	Obj* o = ObjGet(h, OBJ_LISTENER);
	o->areas = qwAreas;
	if (qwAreas & XNOTIFY_SYSTEM) {
		// A real client reports the sign-in shortly after start-up; tell every new listener.
		o->queue.push_back({ XN_SYS_SIGNINCHANGED, 1 });
		SetEvent(h);
	}
	if ((qwAreas & XNOTIFY_LIVE) && g_user.live) {
		// The game's LIVE listener sets its "online" flag only when it is told that the
		// connection to the service is up (parameter XONLINE_S_LOGON_CONNECTION_ESTABLISHED).
		o->queue.push_back({ XN_LIVE_CONNECTIONCHANGED, (ULONG_PTR)0x001510F0 });
		SetEvent(h);
	}
	ObjUnlock();
	Log("XNotifyCreateListener(areas %llx) -> %p", qwAreas, h);
	return h;
}

// #651
XAPI(BOOL) XNotifyGetNext(HANDLE h, DWORD dwMsgFilter, PDWORD pdwId, PULONG_PTR pParam)
{
	BOOL got = FALSE;
	DWORD id = 0;
	ULONG_PTR param = 0;
	ObjLock();
	Obj* o = ObjGet(h, OBJ_LISTENER);
	if (o) {
		for (auto it = o->queue.begin(); it != o->queue.end(); ++it) {
			if (!dwMsgFilter || it->first == dwMsgFilter) {
				id = it->first;
				param = it->second;
				o->queue.erase(it);
				got = TRUE;
				break;
			}
		}
		if (o->queue.empty()) ResetEvent(h);
	}
	ObjUnlock();
	if (got) {
		if (pdwId) *pdwId = id;
		if (pParam) *pParam = param;
		Log("XNotifyGetNext(%p, filter %08lx) -> id %08lx param %lx", h, dwMsgFilter, id, (DWORD)param);
	}
	return got;
}

// #652
XAPI(VOID) XNotifyPositionUI(DWORD dwPosition)
{
	Log("XNotifyPositionUI(%lu)", dwPosition);
}

// ---- start-up and render hooks -------------------------------------------------------
// #5297
XAPI(HRESULT) XLiveInitializeEx(XLIVE_INITIALIZE_INFO* pXii, DWORD dwVersion)
{
	Log("XLiveInitializeEx(version %08lx, cbSize %u, flags %08lx, d3d %p)", dwVersion,
		pXii ? pXii->cbSize : 0, pXii ? pXii->dwFlags : 0, pXii ? (void*)pXii->pD3D : nullptr);
	UserInit();
	return S_OK;
}

// #5002
XAPI(HRESULT) XLiveRender()
{
	LOG_GATED("XLiveRender");
	OverlayRender();
	return S_OK;
}

// #5005
XAPI(HRESULT) XLiveOnCreateDevice(IUnknown* pD3D, VOID* pD3DPP)
{
	Log("XLiveOnCreateDevice(%p, %p)", pD3D, pD3DPP);
	OverlaySetDevice(pD3D);
	return S_OK;
}

// #5007
XAPI(HRESULT) XLiveOnResetDevice(VOID* pD3DPP)
{
	Log("XLiveOnResetDevice(%p)", pD3DPP);
	OverlayDeviceReset();
	return S_OK;
}

// #5030
XAPI(BOOL) XLivePreTranslateMessage(const LPMSG lpMsg)
{
	LOG_GATED("XLivePreTranslateMessage");
	return FALSE;
}

// ---- protected buffers ---------------------------------------------------------------
// #5016
XAPI(HRESULT) XLivePBufferAllocate(DWORD dwSize, XLIVE_PROTECTED_BUFFER** ppBuffer)
{
	if (!ppBuffer) return E_POINTER;
	XLIVE_PROTECTED_BUFFER* b = (XLIVE_PROTECTED_BUFFER*)calloc(1, sizeof(DWORD) + dwSize + 4);
	if (!b) return E_OUTOFMEMORY;
	b->dwSize = dwSize;
	*ppBuffer = b;
	LOG_GATED("XLivePBufferAllocate(%lu) -> %p", dwSize, b);
	return S_OK;
}

// #5017
XAPI(HRESULT) XLivePBufferFree(XLIVE_PROTECTED_BUFFER* pBuffer)
{
	LOG_GATED("XLivePBufferFree(%p)", pBuffer);
	if (!pBuffer) return E_POINTER;
	free(pBuffer);
	return S_OK;
}

// #5294
XAPI(HRESULT) XLivePBufferGetByteArray(XLIVE_PROTECTED_BUFFER* pBuffer, DWORD dwOffset, BYTE* pbDest, DWORD dwSize)
{
	LOG_GATED("XLivePBufferGetByteArray(%p, off %lu, size %lu)", pBuffer, dwOffset, dwSize);
	if (!pBuffer || !pbDest) return E_POINTER;
	if (dwOffset + dwSize < dwOffset || dwOffset + dwSize > pBuffer->dwSize) return E_INVALIDARG;
	memcpy(pbDest, &pBuffer->bData + dwOffset, dwSize);
	return S_OK;
}

// ---- protected data ------------------------------------------------------------------
// The real client encrypts and signs. We wrap the bytes in a small header so that
// unprotecting gives back exactly what was protected. Not compatible with real GfWL data.
#pragma pack(push, 1)
struct ProtectHeader {
	DWORD magic; // 'F3PD'
	DWORD flags;
	DWORD length;
};
#pragma pack(pop)
static const DWORD PROTECT_MAGIC = 0x44503346;
static const HRESULT HR_INSUFFICIENT_BUFFER = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);

struct XLIVE_PROTECTED_DATA_INFORMATION {
	DWORD cbSize;
	DWORD dwFlags;
};

// #5036
XAPI(HRESULT) XLiveCreateProtectedDataContext(XLIVE_PROTECTED_DATA_INFORMATION* pInfo, HANDLE* phContext)
{
	if (!phContext) return E_POINTER;
	HANDLE h = ObjCreate(OBJ_PROTECT, "protect");
	ObjLock();
	ObjGet(h, OBJ_PROTECT)->flags = pInfo ? pInfo->dwFlags : 0;
	ObjUnlock();
	*phContext = h;
	Log("XLiveCreateProtectedDataContext(cbSize %lu, flags %08lx) -> %p", pInfo ? pInfo->cbSize : 0, pInfo ? pInfo->dwFlags : 0, h);
	return S_OK;
}

// #5037
XAPI(HRESULT) XLiveQueryProtectedDataInformation(HANDLE hContext, XLIVE_PROTECTED_DATA_INFORMATION* pInfo)
{
	if (!pInfo) return E_POINTER;
	ObjLock();
	Obj* o = ObjGet(hContext, OBJ_PROTECT);
	DWORD flags = o ? o->flags : 0;
	ObjUnlock();
	Log("XLiveQueryProtectedDataInformation(%p) -> %s flags %08lx", hContext, o ? "ok" : "bad handle", flags);
	if (!o) return E_HANDLE;
	pInfo->dwFlags = flags;
	return S_OK;
}

// #5038
XAPI(HRESULT) XLiveCloseProtectedDataContext(HANDLE hContext)
{
	bool ok = ObjClose(hContext);
	LOG_GATED("XLiveCloseProtectedDataContext(%p) -> %d", hContext, ok);
	return ok ? S_OK : E_HANDLE;
}

// #5034
XAPI(HRESULT) XLiveProtectData(BYTE* pIn, DWORD cbIn, BYTE* pOut, DWORD* pcbOut, HANDLE hContext)
{
	if (!pcbOut) return E_POINTER;
	DWORD need = cbIn + sizeof(ProtectHeader);
	if (!pOut || *pcbOut < need) {
		Log("XLiveProtectData(in %lu, out %p/%lu) -> need %lu", cbIn, pOut, *pcbOut, need);
		*pcbOut = need;
		return HR_INSUFFICIENT_BUFFER;
	}
	if (!pIn) return E_POINTER;
	ObjLock();
	Obj* o = ObjGet(hContext, OBJ_PROTECT);
	DWORD flags = o ? o->flags : 0;
	ObjUnlock();
	ProtectHeader h = { PROTECT_MAGIC, flags, cbIn };
	memmove(pOut + sizeof(h), pIn, cbIn);
	memcpy(pOut, &h, sizeof(h));
	*pcbOut = need;
	Log("XLiveProtectData(in %lu) -> ok, out %lu", cbIn, need);
	return S_OK;
}

// #5035
XAPI(HRESULT) XLiveUnprotectData(BYTE* pIn, DWORD cbIn, BYTE* pOut, DWORD* pcbOut, HANDLE* phContext)
{
	if (!pIn || !pcbOut) return E_POINTER;
	ProtectHeader h = {};
	if (cbIn >= sizeof(h)) memcpy(&h, pIn, sizeof(h));
	if (cbIn < sizeof(h) || h.magic != PROTECT_MAGIC || h.length > cbIn - sizeof(h)) {
		Log("XLiveUnprotectData(in %lu) -> not our data (first dword %08lx)", cbIn, h.magic);
		return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
	}
	if (!pOut || *pcbOut < h.length) {
		Log("XLiveUnprotectData(in %lu, out %p/%lu) -> need %lu", cbIn, pOut, *pcbOut, h.length);
		*pcbOut = h.length;
		return HR_INSUFFICIENT_BUFFER;
	}
	memmove(pOut, pIn + sizeof(h), h.length);
	*pcbOut = h.length;
	if (phContext) {
		HANDLE ctx = ObjCreate(OBJ_PROTECT, "protect");
		ObjLock();
		ObjGet(ctx, OBJ_PROTECT)->flags = h.flags;
		ObjUnlock();
		*phContext = ctx;
	}
	Log("XLiveUnprotectData(in %lu) -> ok, out %lu", cbIn, h.length);
	return S_OK;
}

// #5256: every enumerator we hand out is empty, except the friends list in co-op mode.
XAPI(DWORD) XEnumerate(HANDLE hEnum, PVOID pvBuffer, DWORD cbBuffer, PDWORD pcItemsReturned, PXOVERLAPPED ov)
{
	ObjLock();
	Obj* o = ObjGet(hEnum, OBJ_ENUM);
	const char* what = o ? o->what : "unknown handle";
	// `flags` marks an enumerator that has already given its items.
	bool first = o && !o->flags;
	if (o) o->flags = 1;
	ObjUnlock();
	if (first && CoopEnabled() && pvBuffer && !strcmp(what, "friends")) {
		Log("XEnumerate(%p friends, cb %lu)", hEnum, cbBuffer);
		DWORD n = CoopFillFriends(pvBuffer, cbBuffer);
		if (n) {
			if (pcItemsReturned) *pcItemsReturned = n;
			Log("  -> %lu friend(s)", n);
			return Complete(ov, ERROR_SUCCESS, n);
		}
	}
	Log("XEnumerate(%p %s, cb %lu) -> no more items", hEnum, what, cbBuffer);
	if (pcItemsReturned) *pcItemsReturned = 0;
	return Complete(ov, ERROR_NO_MORE_FILES, 0);
}

void SmsInit(HINSTANCE module)
{
	SmsSetInstance(module);
	std::wstring logDir = HomeDir() + L"logs\\";
	SmsSetLogDir(logDir.c_str());
	if (SmsServiceShouldStart()) {
		DWORD err = SmsServiceBegin();
		if (err == ERROR_SUCCESS) {
			Log("SMS service started (SecuROM replacement)");
		} else {
			Log("SMS service failed to start (%lu)", err);
		}
	}
}

BOOL WINAPI DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH) {
		DisableThreadLibraryCalls(hModule);
		LogInit(hModule);
		SmsInit(hModule);
		PreloadInit(); // must finish before the main thread reaches Direct3DCreate9; see gfx.cpp
	}
	return TRUE;
}
