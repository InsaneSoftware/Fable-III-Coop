// End-to-end test of the co-op path without the game: loads xlive.dll and makes the calls
// Fable III makes (socket, hosted session, friends list, search by id, connect, packets).
// Run two of these with different F3L_PLAYER against one f3server; each must find the other
// through the friends list and receive the other's packet.
//   nettest.exe <path to xlive.dll> [seconds]
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#pragma pack(push, 4)
struct XNKID { BYTE ab[8]; };
struct XNKEY { BYTE ab[16]; };
struct XNADDR { IN_ADDR ina, inaOnline; WORD wPortOnline; BYTE abEnet[6]; BYTE abOnline[20]; };
struct XSESSION_INFO { XNKID sessionID; XNADDR hostAddress; XNKEY keyExchangeKey; };
struct XOVERLAPPED { ULONG_PTR InternalLow, InternalHigh, InternalContext; HANDLE hEvent; void* pCompletionRoutine; DWORD_PTR dwCompletionContext; DWORD dwExtendedError; };
struct FRIEND { ULONGLONG xuid; char tag[16]; DWORD state; XNKID session; DWORD title; FILETIME t; XNKID inv; FILETIME it; DWORD cch; WCHAR rp[64]; };
#pragma pack(pop)
struct XUSER_DATA { BYTE type; union { LONG n; LONGLONG i64; double d; float f; }; };
struct XUSER_PROPERTY { DWORD id; XUSER_DATA value; };
struct XUSER_CONTEXT { DWORD id, value; };
struct SEARCHRESULT { XSESSION_INFO info; DWORD openPub, openPriv, filledPub, filledPriv, cProps, cCtx; XUSER_PROPERTY* props; XUSER_CONTEXT* ctx; };
struct SEARCHHEADER { DWORD count; SEARCHRESULT* results; };

static HMODULE g_dll;
template <typename T> static T Fn(int ordinal)
{
	T f = (T)GetProcAddress(g_dll, MAKEINTRESOURCEA(ordinal));
	if (!f) { printf("FAIL: ordinal %d missing\n", ordinal); ExitProcess(2); }
	return f;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	if (argc < 2) { printf("usage: nettest <xlive.dll> [seconds]\n"); return 2; }
	int seconds = argc > 2 ? atoi(argv[2]) : 12;
	g_dll = LoadLibraryA(argv[1]);
	if (!g_dll) { printf("FAIL: cannot load %s (%lu)\n", argv[1], GetLastError()); return 2; }
	char me[32] = "?";
	GetEnvironmentVariableA("F3L_PLAYER", me, sizeof(me));

	auto XLiveInitializeEx = Fn<HRESULT(__stdcall*)(void*, DWORD)>(5297);
	auto XNetStartup = Fn<INT(__stdcall*)(const void*)>(51);
	auto XSocketCreate = Fn<SOCKET(__stdcall*)(int, int, int)>(3);
	auto XSocketBind = Fn<INT(__stdcall*)(SOCKET, const sockaddr*, int)>(11);
	auto XSocketIOCTLSocket = Fn<INT(__stdcall*)(SOCKET, LONG, ULONG*)>(6);
	auto XWSARecvFrom = Fn<INT(__stdcall*)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, sockaddr*, LPINT, LPWSAOVERLAPPED, void*)>(21);
	auto XWSASendTo = Fn<INT(__stdcall*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED, void*)>(25);
	auto XWSAGetOverlappedResult = Fn<BOOL(__stdcall*)(SOCKET, LPWSAOVERLAPPED, LPDWORD, BOOL, LPDWORD)>(16);
	auto XSocketWSAGetLastError = Fn<INT(__stdcall*)()>(27);
	auto XNetGetTitleXnAddr = Fn<DWORD(__stdcall*)(XNADDR*)>(73);
	auto XNetXnAddrToMachineId = Fn<INT(__stdcall*)(const XNADDR*, ULONGLONG*)>(64);
	auto XNetRegisterKey = Fn<INT(__stdcall*)(const XNKID*, const XNKEY*)>(55);
	auto XNetXnAddrToInAddr = Fn<INT(__stdcall*)(const XNADDR*, const XNKID*, IN_ADDR*)>(57);
	auto XNetInAddrToXnAddr = Fn<INT(__stdcall*)(IN_ADDR, XNADDR*, XNKID*)>(60);
	auto XNetConnect = Fn<INT(__stdcall*)(IN_ADDR)>(65);
	auto XNetGetConnectStatus = Fn<DWORD(__stdcall*)(IN_ADDR)>(66);
	auto XUserSetContext = Fn<void(__stdcall*)(DWORD, DWORD, DWORD)>(5277);
	auto XUserSetProperty = Fn<void(__stdcall*)(DWORD, DWORD, DWORD, const void*)>(5276);
	auto XSessionCreate = Fn<DWORD(__stdcall*)(DWORD, DWORD, DWORD, DWORD, ULONGLONG*, XSESSION_INFO*, XOVERLAPPED*, HANDLE*)>(5300);
	auto XSessionModify = Fn<DWORD(__stdcall*)(HANDLE, DWORD, DWORD, DWORD, XOVERLAPPED*)>(5322);
	auto XFriendsCreateEnumerator = Fn<DWORD(__stdcall*)(DWORD, DWORD, DWORD, DWORD*, HANDLE*)>(5312);
	auto XEnumerate = Fn<DWORD(__stdcall*)(HANDLE, void*, DWORD, DWORD*, XOVERLAPPED*)>(5256);
	auto XGetOverlappedResult = Fn<DWORD(__stdcall*)(XOVERLAPPED*, DWORD*, BOOL)>(1083);
	auto XCloseHandle = Fn<BOOL(__stdcall*)(HANDLE)>(5251);
	auto XSessionSearchByID = Fn<DWORD(__stdcall*)(XNKID, DWORD, DWORD*, SEARCHHEADER*, XOVERLAPPED*)>(5320);
	auto XSessionSearch = Fn<DWORD(__stdcall*)(DWORD, DWORD, DWORD, WORD, WORD, void*, void*, DWORD*, SEARCHHEADER*, XOVERLAPPED*)>(5321);
	auto XUserGetSigninInfo = Fn<DWORD(__stdcall*)(DWORD, DWORD, void*)>(5267);

	XLiveInitializeEx(nullptr, 0);
	XNetStartup(nullptr);
	struct { ULONGLONG xuid; DWORD flags, state, guest, sponsored; char name[16]; } si = {};
	XUserGetSigninInfo(0, 0, &si);
	ULONGLONG myXuid = si.xuid;

	SOCKET s = XSocketCreate(AF_INET, SOCK_DGRAM, 254);
	sockaddr_in local = {};
	local.sin_family = AF_INET;
	local.sin_port = htons(1000);
	if (XSocketBind(s, (sockaddr*)&local, sizeof(local)) != 0) { printf("[%s] FAIL: bind\n", me); return 1; }
	ULONG nb = 1;
	XSocketIOCTLSocket(s, FIONBIO, &nb);

	char rxbuf[1264];
	WSABUF rx = { sizeof(rxbuf), rxbuf };
	WSAOVERLAPPED rov = {};
	rov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
	sockaddr_in from = {};
	int fromLen = sizeof(from);
	DWORD got = 0, rflags = 0;
	auto arm = [&]() -> bool { // true when a packet is already there
		fromLen = sizeof(from);
		rflags = 0;
		int rc = XWSARecvFrom(s, &rx, 1, &got, &rflags, (sockaddr*)&from, &fromLen, &rov, nullptr);
		if (rc == 0) return true;
		if (XSocketWSAGetLastError() != WSA_IO_PENDING) { printf("[%s] FAIL: recv error %d\n", me, XSocketWSAGetLastError()); ExitProcess(1); }
		return false;
	};
	bool ready = arm();

	Sleep(1500); // the game creates its session seconds after start-up
	XNADDR mine = {};
	XNetGetTitleXnAddr(&mine);
	ULONGLONG myMachine = 0;
	XNetXnAddrToMachineId(&mine, &myMachine);
	printf("[%s] xuid %016llx, address %s\n", me, myXuid, inet_ntoa(mine.ina));

	XUserSetContext(0, 0x800A, 1);
	XUserSetContext(0, 0x800B, 0);
	XSESSION_INFO info = {};
	XOVERLAPPED ov = {};
	HANDLE hs = nullptr;
	ULONGLONG nonce = 0;
	XSessionCreate(0x32F, 0, 1, 1, &nonce, &info, &ov, &hs);
	DWORD region = 0xB0ED7AAA, zero = 0;
	float pos = 12.5f;
	XUserSetProperty(0, 0x20000011, 8, &myXuid);
	XUserSetProperty(0, 0x1000000A, 4, &region);
	XUserSetProperty(0, 0x5000000B, 4, &pos);
	XUserSetProperty(0, 0x10000012, 4, &zero);
	XSessionModify(hs, 0x12F, 1, 1, &ov);
	XSessionModify(hs, 0x2F, 1, 1, &ov);

	bool sent = false, received = false, searched = false, regionOk = false;
	DWORD end = GetTickCount() + seconds * 1000;
	static FRIEND friends[100];
	static BYTE results[65536];
	while (GetTickCount() < end && !(sent && received && regionOk)) {
		// receive
		DWORD n = 0, fl = 0;
		if (ready || XWSAGetOverlappedResult(s, &rov, &n, FALSE, &fl)) {
			if (ready) n = got;
			XNADDR who = {};
			XNKID kid = {};
			XNetInAddrToXnAddr(from.sin_addr, &who, &kid);
			ULONGLONG theirXuid = 0;
			memcpy(&theirXuid, who.abOnline, 8);
			printf("[%s] packet: %lu bytes from %s:%u (xuid %016llx): %.*s\n", me, n, inet_ntoa(from.sin_addr), ntohs(from.sin_port), theirXuid, (int)n, rxbuf);
			if (n > 6 && !memcmp(rxbuf, "hello ", 6) && theirXuid && theirXuid != myXuid && ntohs(from.sin_port) == 1000) received = true;
			ready = arm();
			continue;
		}
		if (!sent) {
			DWORD cb = 0;
			HANDLE he = nullptr;
			XFriendsCreateEnumerator(0, 0, 100, &cb, &he);
			XOVERLAPPED eov = {};
			DWORD items = 0;
			XEnumerate(he, friends, sizeof(friends), nullptr, &eov);
			DWORD err = XGetOverlappedResult(&eov, &items, FALSE);
			XCloseHandle(he);
			for (DWORD i = 0; err == 0 && i < items && !sent; i++) {
				FRIEND& f = friends[i];
				if (f.title != 0x4D53090A || (f.state & 0x11) != 0x11) continue;
				DWORD need = 0;
				XOVERLAPPED sov = {};
				DWORD rc = XSessionSearchByID(f.session, 0, &need, nullptr, nullptr);
				if (rc != ERROR_INSUFFICIENT_BUFFER || need > sizeof(results)) { printf("[%s] FAIL: size query gave %lu, need %lu\n", me, rc, need); return 1; }
				SEARCHHEADER* h = (SEARCHHEADER*)results;
				XSessionSearchByID(f.session, 0, &need, h, &sov);
				if (h->count != 1) { printf("[%s] search by id: %lu results\n", me, h->count); continue; }
				searched = true;
				SEARCHRESULT& r = h->results[0];
				ULONGLONG propXuid = 0, machine = 0;
				for (DWORD k = 0; k < r.cProps; k++) if (r.props[k].id == 0x20000011) propXuid = (ULONGLONG)r.props[k].value.i64;
				XNetXnAddrToMachineId(&r.info.hostAddress, &machine);
				if (propXuid != f.xuid || machine == myMachine) { printf("[%s] FAIL: result xuid %016llx, friend %016llx\n", me, propXuid, f.xuid); return 1; }
				IN_ADDR ina = {};
				XNetRegisterKey(&r.info.sessionID, &r.info.keyExchangeKey);
				XNetXnAddrToInAddr(&r.info.hostAddress, &r.info.sessionID, &ina);
				XNetConnect(ina);
				if (!ina.s_addr || XNetGetConnectStatus(ina) != 2) { printf("[%s] FAIL: no address or not connected\n", me); return 1; }
				char msg[64];
				sprintf(msg, "hello from %s", me);
				WSABUF tx[2] = { { 6, msg }, { (ULONG)strlen(msg) - 6, msg + 6 } };
				sockaddr_in to = {};
				to.sin_family = AF_INET;
				to.sin_port = htons(1000);
				to.sin_addr = ina;
				DWORD done = 0;
				for (int k = 0; k < 3; k++) XWSASendTo(s, tx, 2, &done, 0, (sockaddr*)&to, sizeof(to), nullptr, nullptr);
				printf("[%s] found friend %s (%016llx) at %s, %lu props %lu contexts, sent %lu bytes\n", me, f.tag, f.xuid, inet_ntoa(ina), r.cProps, r.cCtx, done);
				sent = true;
			}
		}
		if (sent && !regionOk) {
			// The "strangers in my region" search must find the other player as well.
			XUSER_PROPERTY props[2] = {};
			props[0].id = 0x1000000A; props[0].value.type = 1; props[0].value.n = (LONG)region;
			props[1].id = 0x10000012; props[1].value.type = 1;
			DWORD need = 0;
			XSessionSearch(1, 0, 50, 2, 0, props, nullptr, &need, nullptr, nullptr);
			XOVERLAPPED sov = {};
			SEARCHHEADER* h = (SEARCHHEADER*)results;
			if (need <= sizeof(results) && XSessionSearch(1, 0, 50, 2, 0, props, nullptr, &need, h, &sov) != ERROR_INSUFFICIENT_BUFFER && h->count >= 1) regionOk = true;
		}
		Sleep(100);
	}
	printf("[%s] %s (friend search %d, sent %d, received %d, region search %d)\n", me, sent && received && regionOk ? "PASS" : "FAIL", searched, sent, received, regionOk);
	Sleep(1500); // let the other side finish receiving before we disappear
	return sent && received && regionOk ? 0 : 1;
}
