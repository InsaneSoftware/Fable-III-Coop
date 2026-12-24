// Test for the players window and invitations: a small Direct3D 9 window that plays the
// game's part. Usage: uitest <xlive.dll> <host|guest> <out.bmp> [seconds]
//   host : creates a session, opens the players window, invites every player it sees
//   guest: waits for an invitation; prints what XInviteGetAcceptedInfo gives
// The last frame is saved as a bitmap so the drawing can be looked at.
#include <winsock2.h>
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

#pragma pack(push, 1)
struct XNKID { BYTE ab[8]; };
struct XNKEY { BYTE ab[16]; };
struct XNADDR { IN_ADDR ina, inaOnline; WORD wPortOnline; BYTE abEnet[6]; BYTE abOnline[20]; };
#pragma pack(pop)
struct XSESSION_INFO { XNKID sessionID; XNADDR hostAddress; XNKEY keyExchangeKey; };
struct XINVITE_INFO { ULONGLONG invitee, inviter; DWORD title; XSESSION_INFO host; BOOL fromGameInvite; };
struct XOVERLAPPED { ULONG_PTR a, b, c; DWORD_PTR d; HANDLE e; void* f; DWORD g; };

static HMODULE g_dll;
template <typename T> static T Fn(int ordinal)
{
	T f = (T)GetProcAddress(g_dll, MAKEINTRESOURCEA(ordinal));
	if (!f) { printf("FAIL: ordinal %d missing\n", ordinal); ExitProcess(2); }
	return f;
}

static bool SaveBmp(IDirect3DDevice9* dev, const char* path)
{
	IDirect3DSurface9* back = nullptr;
	if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) return false;
	D3DSURFACE_DESC d;
	back->GetDesc(&d);
	D3DLOCKED_RECT lr;
	if (FAILED(back->LockRect(&lr, nullptr, D3DLOCK_READONLY))) { back->Release(); return false; }
	BITMAPFILEHEADER fh = {};
	BITMAPINFOHEADER ih = {};
	ih.biSize = sizeof(ih); ih.biWidth = d.Width; ih.biHeight = -(LONG)d.Height; ih.biPlanes = 1; ih.biBitCount = 32;
	fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
	FILE* f = fopen(path, "wb");
	if (f) {
		fwrite(&fh, 1, sizeof(fh), f); fwrite(&ih, 1, sizeof(ih), f);
		for (UINT y = 0; y < d.Height; y++) fwrite((BYTE*)lr.pBits + y * lr.Pitch, 1, d.Width * 4, f);
		fclose(f);
	}
	back->UnlockRect();
	back->Release();
	return f != nullptr;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	if (argc < 4) { printf("usage: uitest <xlive.dll> <host|guest> <out.bmp> [seconds]\n"); return 2; }
	bool host = strcmp(argv[2], "host") == 0;
	int seconds = argc > 4 ? atoi(argv[4]) : 8;
	char me[32] = "?";
	GetEnvironmentVariableA("F3L_PLAYER", me, sizeof(me));
	g_dll = LoadLibraryA(argv[1]);
	if (!g_dll) { printf("FAIL: cannot load %s\n", argv[1]); return 2; }

	WNDCLASSA wc = {};
	wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "f3uitest";
	RegisterClassA(&wc);
	HWND wnd = CreateWindowA("f3uitest", "f3 ui test", WS_OVERLAPPEDWINDOW, 50, 50, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
	RECT rc = { 0, 0, 1280, 720 };
	AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
	SetWindowPos(wnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);
	ShowWindow(wnd, SW_SHOWNOACTIVATE);
	IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
	D3DPRESENT_PARAMETERS pp = {};
	pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_COPY; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
	pp.BackBufferWidth = 1280; pp.BackBufferHeight = 720; pp.hDeviceWindow = wnd; pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
	IDirect3DDevice9* dev = nullptr;
	if (!d3d || FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, wnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev))) { printf("[%s] FAIL: no Direct3D device\n", me); return 1; }

	auto XLiveInitializeEx = Fn<HRESULT(__stdcall*)(void*, DWORD)>(5297);
	auto XLiveOnCreateDevice = Fn<HRESULT(__stdcall*)(IUnknown*, void*)>(5005);
	auto XLiveRender = Fn<HRESULT(__stdcall*)()>(5002);
	auto XNotifyCreateListener = Fn<HANDLE(__stdcall*)(ULONGLONG)>(5270);
	auto XNotifyGetNext = Fn<BOOL(__stdcall*)(HANDLE, DWORD, DWORD*, ULONG_PTR*)>(651);
	auto XSessionCreate = Fn<DWORD(__stdcall*)(DWORD, DWORD, DWORD, DWORD, ULONGLONG*, XSESSION_INFO*, XOVERLAPPED*, HANDLE*)>(5300);
	auto XShowFriendsUI = Fn<DWORD(__stdcall*)(DWORD)>(5275);
	auto XShowGameInviteUI = Fn<DWORD(__stdcall*)(DWORD, const ULONGLONG*, DWORD, const wchar_t*)>(5208);
	auto XInviteGetAcceptedInfo = Fn<DWORD(__stdcall*)(DWORD, XINVITE_INFO*)>(5315);
	auto XFriendsCreateEnumerator = Fn<DWORD(__stdcall*)(DWORD, DWORD, DWORD, DWORD*, HANDLE*)>(5312);
	auto XEnumerate = Fn<DWORD(__stdcall*)(HANDLE, void*, DWORD, DWORD*, XOVERLAPPED*)>(5256);
	auto XSessionJoinRemote = Fn<DWORD(__stdcall*)(HANDLE, DWORD, const ULONGLONG*, const BOOL*, XOVERLAPPED*)>(5326);

	XLiveInitializeEx(nullptr, 0);
	XLiveOnCreateDevice(dev, &pp);
	HANDLE listener = XNotifyCreateListener(0x2F);
	XSESSION_INFO info = {};
	ULONGLONG nonce = 0;
	HANDLE session = nullptr;
	XSessionCreate(0x2F, 0, 1, 1, &nonce, &info, nullptr, &session);

	bool uiOpened = false, uiClosed = false, invited = false, accepted = false, infoOk = false;
	DWORD start = GetTickCount();
	int frames = 0;
	while (GetTickCount() - start < (DWORD)seconds * 1000) {
		MSG msg;
		while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
		DWORD t = GetTickCount() - start;
		if (host && t > 2500 && !uiOpened) { XShowFriendsUI(0); uiOpened = true; }
		if (host && t > 3500 && !invited) {
			DWORD cb = 0; HANDLE e = nullptr;
			static BYTE buf[0xC4 * 100];
			DWORD n = 0;
			if (XFriendsCreateEnumerator(0, 0, 100, &cb, &e) == 0 && XEnumerate(e, buf, sizeof(buf), &n, nullptr) == 0 && n > 0) {
				ULONGLONG xuid = *(ULONGLONG*)buf;
				XShowGameInviteUI(0, &xuid, 1, nullptr);
				printf("[%s] invited %016llx\n", me, xuid);
				BOOL priv = FALSE;
				XSessionJoinRemote(session, 1, &xuid, &priv, nullptr); // as the game does when the guest arrives
				invited = true;
			}
		}
		DWORD id = 0; ULONG_PTR param = 0;
		while (XNotifyGetNext(listener, 0, &id, &param)) {
			if (id == 0x00000009) { if (param) printf("[%s] XN_SYS_UI open\n", me); else { printf("[%s] XN_SYS_UI closed\n", me); uiClosed = true; } }
			if (id == 0x02000002) {
				accepted = true;
				XINVITE_INFO ii = {};
				DWORD r = XInviteGetAcceptedInfo((DWORD)param, &ii);
				infoOk = r == 0 && ii.title == 0x4D53090A && ii.inviter != 0 && ii.host.hostAddress.ina.S_un.S_un_b.s_b1 == 10 && ii.fromGameInvite;
				printf("[%s] XN_LIVE_INVITE_ACCEPTED: result %lu, inviter %016llx, host %s, session %02x%02x.., game invite %d\n", me, r, ii.inviter,
					inet_ntoa(ii.host.hostAddress.ina), ii.host.sessionID.ab[0], ii.host.sessionID.ab[1], ii.fromGameInvite);
			}
		}
		dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(70, 110, 150), 1.0f, 0);
		dev->BeginScene();
		dev->EndScene();
		XLiveRender();
		frames++;
		if (GetTickCount() - start > (DWORD)seconds * 1000 - 600 && argv[3][0] != '-') { SaveBmp(dev, argv[3]); argv[3][0] = '-'; }
		dev->Present(nullptr, nullptr, nullptr, nullptr);
		Sleep(15);
	}
	bool pass = host ? (uiOpened && invited) : (accepted == (getenv("F3L_TEST_ACCEPT_INVITES") != nullptr) && (!accepted || infoOk));
	printf("[%s] %s (%s; frames %d, invited %d, accepted %d, info ok %d)\n", me, pass ? "PASS" : "FAIL", argv[2], frames, invited, accepted, infoOk);
	return pass ? 0 : 1;
}
