// f3xlive: a small Games for Windows Live (xlive.dll) replacement written for Fable III.
// Struct definitions in xdefs.h come from the XLLN project (GPL v2, see LICENSE-XLLN.txt).
#pragma once
#define NOMINMAX
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <unknwn.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include "xdefs.h"

#define XAPI(ret) extern "C" ret __stdcall

// ---- logging -------------------------------------------------------------------------
void LogInit(HMODULE self);
void Log(const char* fmt, ...);
const std::wstring& HomeDir(); // my_new_launcher\ (parent of the folder holding this DLL)
void PreloadInit(); // gfx.cpp: optional add-on DLLs named in F3L_PRELOAD
void SmsInit(HINSTANCE module); // core.cpp: SecuROM SMS service replacement

// Lets a noisy call through the first few times, then only at powers of two.
struct LogGate {
	volatile LONG count = 0;
	bool pass() {
		LONG c = InterlockedIncrement(&count);
		return c <= 8 || (c & (c - 1)) == 0;
	}
};
#define LOG_GATED(...) do { static LogGate gate__; if (gate__.pass()) Log(__VA_ARGS__); } while (0)
// Same idea with a larger allowance, for packets: the first `limit` pass, then powers of two.
struct LogGateN {
	volatile LONG count = 0;
	bool pass(LONG limit) {
		LONG c = InterlockedIncrement(&count);
		return c <= limit || (c & (c - 1)) == 0;
	}
};

// ---- dump helpers (dump.cpp) ---------------------------------------------------------
bool SafeRead(const void* p, void* out, size_t n);
std::string Hex(const void* p, size_t n, size_t max = 64);
std::string StrInAddr(IN_ADDR a);
std::string StrSockAddr(const struct sockaddr* sa, int len);
std::string StrXnAddr(const XNADDR* p);
std::string StrXnkid(const XNKID* p);
std::string StrXnkey(const XNKEY* p);
std::string StrSessionFlags(DWORD f);
std::string StrXuids(const XUID* p, DWORD count);
std::string StrDwords(const DWORD* p, DWORD count);
std::string StrOv(PXOVERLAPPED ov);
void LogProperties(const char* label, const void* pProps, DWORD count);
void LogContexts(const char* label, const void* pContexts, DWORD count);
void LogSessionInfo(const char* label, const XSESSION_INFO* p);

// ---- handles -------------------------------------------------------------------------
enum ObjType { OBJ_LISTENER = 1, OBJ_ENUM, OBJ_SESSION, OBJ_PROTECT, OBJ_CONTENT };

struct Obj {
	ObjType type;
	const char* what = "";
	// listener
	ULONGLONG areas = 0;
	std::deque<std::pair<DWORD, ULONG_PTR>> queue;
	// protected data context
	DWORD flags = 0;
};

HANDLE ObjCreate(ObjType type, const char* what);
Obj* ObjGet(HANDLE h, ObjType type); // call with ObjLock held
bool ObjClose(HANDLE h);
void ObjLock();
void ObjUnlock();
void NotifyAll(DWORD id, ULONG_PTR param);

// ---- overlapped ----------------------------------------------------------------------
// Finishes an operation at once. Returns what the X function itself must return.
DWORD Complete(PXOVERLAPPED ov, DWORD error, DWORD result);

// ---- local user ----------------------------------------------------------------------
struct LocalUser {
	char name[XUSER_NAME_SIZE];
	ULONGLONG xuid;
	bool live; // signed in "to LIVE" instead of locally
};
extern LocalUser g_user;
void UserInit();
std::wstring ProfileDir();

// ---- co-op (coop.cpp) ----------------------------------------------------------------
// Another player as our server reports them. `values` holds the properties and contexts of
// their session (an id without a type in its top four bits is a context).
struct CoopPeer {
	ULONGLONG xuid;
	IN_ADDR vip;
	char name[XUSER_NAME_SIZE];
	bool hasSession;
	XNKID id;
	XNKEY key;
	DWORD flags, pub, priv;
	std::vector<std::pair<DWORD, ULONGLONG>> values;
};
void CoopStart();    // from UserInit; does nothing unless LIVE mode and a server is configured
bool CoopEnabled();
IN_ADDR CoopVip();   // our virtual address, 0.0.0.0 until the server has answered
std::vector<CoopPeer> CoopPeers();
void CoopXnAddr(XNADDR* a, IN_ADDR ina, ULONGLONG xuid);
void CoopSetValue(DWORD id, const void* data, DWORD cb);
void CoopSetSession(bool have, const XNKID* id, const XNKEY* key, DWORD flags, DWORD pub, DWORD priv);
DWORD CoopFriendCount();
DWORD CoopFillFriends(void* buffer, DWORD cb);
DWORD CoopSearchResults(const char* name, const std::vector<CoopPeer>& found, DWORD maxResults, DWORD* pcb, PXSESSION_SEARCHRESULT_HEADER out, PXOVERLAPPED ov);
bool CoopOwnsSocket(SOCKET s);
bool CoopIsVipAddr(const struct sockaddr* to, int len);
void CoopAdoptSocket(SOCKET s);
void CoopDropSocket(SOCKET s);
int CoopRecvFrom(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD received, LPDWORD flags, struct sockaddr* from, LPINT fromLen, LPWSAOVERLAPPED ov);
BOOL CoopOverlappedResult(SOCKET s, LPWSAOVERLAPPED ov, LPDWORD transferred, BOOL wait, LPDWORD flags);
bool CoopHaveSession();          // we host a session others could be invited to
void CoopInvite(ULONGLONG xuid); // asks the server to pass an invitation on

// Players the game has added to its session (XSessionJoinRemote), i.e. who we play with now.
bool SessionHasMember(ULONGLONG xuid);

// ---- players window and invitations (overlay.cpp) ------------------------------------
void OverlaySetDevice(void* d3dDevice9);
void OverlayDeviceReset();
void OverlayRender();
bool OverlayOpen(); // false when nothing can be drawn (no co-op, or no device yet)
void OverlayInviteReceived(ULONGLONG from);
DWORD OverlayAcceptedInfo(XINVITE_INFO* out);

int CoopSendTo(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD sent, const struct sockaddr* to, LPWSAOVERLAPPED ov);
