// The players window and game invitations, drawn inside the game.
//
// Games for Windows Live drew its "guide" over the game from XLiveRender, which the game
// calls once per frame. We do the same with one textured rectangle: the window is painted
// with GDI into a bitmap, copied to a texture and drawn over the finished frame.
//
// What the game expects (Fable3.exe, found by disassembly):
// - It sends an invitation with XShowGameInviteUI(user, no recipients): the guide lets the
//   player pick someone.
// - It learns about an accepted invitation, or a "join" chosen in the guide, from the
//   notification XN_LIVE_INVITE_ACCEPTED (0x2000002, 0xb74740), then calls
//   XInviteGetAcceptedInfo and checks that the title id is its own.
// - XShowFriendsUI (the LIVE room in the Sanctuary) and XShowGuideUI (Options > LIVE) only
//   open the guide.
//
// Keys are polled while the game window is in front. F8 opens and closes the window; another
// key can be set with "players_key=" in coop.ini (F1..F12, Insert, End, Pause). Home, the
// key GfWL used, is ReShade's menu key. While the window is open the game is told so with
// XN_SYS_UI, as GfWL did.
#include "common.h"
#include <d3d9.h>

static const DWORD FABLE3_TITLE = 0x4D53090A;
static const DWORD INVITE_LIFETIME_MS = 120000;
static const DWORD TOAST_MS = 12000;

namespace {

struct Lock {
	CRITICAL_SECTION cs;
	Lock() { InitializeCriticalSection(&cs); }
	void in() { EnterCriticalSection(&cs); }
	void out() { LeaveCriticalSection(&cs); }
} g_cs;

// ---- state shared between threads (under g_cs) ----
IDirect3DDevice9* g_dev = nullptr; // not AddRef'ed: the game owns it
bool g_dropTexture = false;        // device was reset or replaced
bool g_open = false;
bool g_wantOpen = false, g_wantClose = false;
int g_selected = 0;
ULONGLONG g_selectedXuid = 0;
std::wstring g_message;            // one line of feedback inside the window
ULONGLONG g_inviteFrom = 0;        // pending invitation
DWORD g_inviteTick = 0;
std::wstring g_toast;
DWORD g_toastUntil = 0;
bool g_haveAccepted = false;
XINVITE_INFO g_accepted;
bool g_dirty = true;

// ---- render thread only ----
IDirect3DTexture9* g_tex = nullptr;
int g_texW = 0, g_texH = 0;
HDC g_dc = nullptr;
HBITMAP g_bmp = nullptr;
DWORD* g_bits = nullptr;
int g_bmpW = 0, g_bmpH = 0;
DWORD g_lastPaint = 0;
bool g_keyDown[256];
int g_key = VK_F8;                 // opens and closes the window
std::wstring g_keyName = L"F8";

void ReadKey()
{
	FILE* f = _wfopen((HomeDir() + L"coop.ini").c_str(), L"r");
	if (!f) return;
	char line[200];
	while (fgets(line, sizeof(line), f)) {
		if (_strnicmp(line, "players_key=", 12) != 0) continue;
		char* v = line + 12;
		for (char* c = v; *c; c++) if (*c == '\r' || *c == '\n' || *c == ' ') *c = 0;
		int vk = 0;
		if ((v[0] == 'F' || v[0] == 'f') && atoi(v + 1) >= 1 && atoi(v + 1) <= 12) vk = VK_F1 + atoi(v + 1) - 1;
		else if (_stricmp(v, "Insert") == 0) vk = VK_INSERT;
		else if (_stricmp(v, "End") == 0) vk = VK_END;
		else if (_stricmp(v, "Pause") == 0) vk = VK_PAUSE;
		if (vk) {
			g_key = vk;
			g_keyName.clear();
			for (char* c = v; *c; c++) g_keyName += (wchar_t)(c == v ? toupper(*c) : tolower(*c));
		}
		else Log("Overlay: players_key '%s' in coop.ini is not a key we know, keeping %ls", v, g_keyName.c_str());
	}
	fclose(f);
	Log("Overlay: the players window opens with %ls", g_keyName.c_str());
}

std::wstring Wide(const char* s)
{
	std::wstring w;
	for (; s && *s; s++) w += (wchar_t)(unsigned char)*s;
	return w;
}

bool FindPeer(ULONGLONG xuid, CoopPeer* out)
{
	for (auto& p : CoopPeers())
		if (p.xuid == xuid) { *out = p; return true; }
	return false;
}

void Toast(const std::wstring& text)
{
	g_cs.in();
	g_toast = text;
	g_toastUntil = GetTickCount() + TOAST_MS;
	g_dirty = true;
	g_cs.out();
}

// Hands the game a session to join, the way an accepted invitation arrives.
void Accept(const CoopPeer& peer, bool fromInvite)
{
	XINVITE_INFO info = {};
	info.xuidInvitee = g_user.xuid;
	info.xuidInviter = peer.xuid;
	info.dwTitleID = FABLE3_TITLE;
	info.hostInfo.sessionID = peer.id;
	info.hostInfo.keyExchangeKey = peer.key;
	CoopXnAddr(&info.hostInfo.hostAddress, peer.vip, peer.xuid);
	info.fFromGameInvite = fromInvite;
	g_cs.in();
	g_accepted = info;
	g_haveAccepted = true;
	g_cs.out();
	Log("Overlay: %s %s (%016llx), session %s -> XN_LIVE_INVITE_ACCEPTED", fromInvite ? "accepted the invitation of" : "joining",
		peer.name, peer.xuid, StrXnkid(&peer.id).c_str());
	NotifyAll(XN_LIVE_INVITE_ACCEPTED, 0);
}

void SetOpen(bool open)
{
	g_cs.in();
	bool was = g_open;
	g_open = open;
	g_dirty = true;
	if (open && !was) g_message.clear();
	g_cs.out();
	if (was == open) return;
	Log("Overlay: players window %s", open ? "opened" : "closed");
	NotifyAll(XN_SYS_UI, open ? 1 : 0);
}

// ---- painting ------------------------------------------------------------------------
bool EnsureBitmap(int w, int h)
{
	if (g_bmp && g_bmpW == w && g_bmpH == h) return true;
	if (g_bmp) { DeleteObject(g_bmp); g_bmp = nullptr; }
	if (!g_dc) g_dc = CreateCompatibleDC(nullptr);
	BITMAPINFO bi = {};
	bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
	bi.bmiHeader.biWidth = w;
	bi.bmiHeader.biHeight = -h; // top-down
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	void* bits = nullptr;
	g_bmp = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!g_bmp) return false;
	SelectObject(g_dc, g_bmp);
	g_bits = (DWORD*)bits;
	g_bmpW = w;
	g_bmpH = h;
	return true;
}

void Fill(int x, int y, int w, int h, COLORREF c)
{
	RECT r = { x, y, x + w, y + h };
	HBRUSH b = CreateSolidBrush(c);
	FillRect(g_dc, &r, b);
	DeleteObject(b);
}

void Text(HFONT font, COLORREF c, int x, int y, int w, int h, const std::wstring& s, UINT fmt = DT_LEFT)
{
	RECT r = { x, y, x + w, y + h };
	SelectObject(g_dc, font);
	SetTextColor(g_dc, c);
	SetBkMode(g_dc, TRANSPARENT);
	DrawTextW(g_dc, s.c_str(), (int)s.size(), &r, fmt | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
}

const COLORREF C_BACK = RGB(18, 20, 26), C_EDGE = RGB(196, 160, 84), C_TEXT = RGB(236, 232, 220), C_DIM = RGB(150, 148, 140),
	C_SEL = RGB(64, 52, 28), C_GOOD = RGB(140, 200, 120);

struct Snapshot {
	bool open;
	int selected;
	std::wstring message, toast;
	ULONGLONG inviteFrom;
	std::vector<CoopPeer> peers;
};

// Paints the players window (or, when it is closed, the small notice) at scale `s`.
// Returns the size used.
void Paint(const Snapshot& st, float s, int* outW, int* outH)
{
	auto px = [s](int v) { return (int)(v * s + 0.5f); };
	HFONT fTitle = CreateFontW(-px(22), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
	HFONT fText = CreateFontW(-px(17), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
	HFONT fSmall = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
	int w, h;
	if (!st.open) {
		w = px(460); h = px(56);
		if (EnsureBitmap(w, h)) {
			Fill(0, 0, w, h, C_EDGE);
			Fill(px(2), px(2), w - px(4), h - px(4), C_BACK);
			Text(fText, C_TEXT, px(16), 0, w - px(32), h, st.toast);
		}
	}
	else {
		const int rows = 8;
		w = px(600); h = px(60 + 34 * rows + 96);
		if (EnsureBitmap(w, h)) {
			Fill(0, 0, w, h, C_EDGE);
			Fill(px(2), px(2), w - px(4), h - px(4), C_BACK);
			int pad = px(20), y = px(10);
			CoopPeer inviter;
			bool invite = st.inviteFrom && [&] { for (auto& p : st.peers) if (p.xuid == st.inviteFrom) { inviter = p; return true; } return false; }();
			Text(fTitle, C_EDGE, pad, y, w - 2 * pad, px(40), invite ? L"Invitation" : L"Players online");
			Text(fSmall, C_DIM, pad, y, w - 2 * pad, px(40), L"signed in as " + Wide(g_user.name), DT_RIGHT);
			y += px(46);
			Fill(pad, y, w - 2 * pad, px(1), C_EDGE);
			y += px(8);
			int listTop = y;
			if (invite) {
				Text(fText, C_TEXT, pad, y + px(40), w - 2 * pad, px(34), Wide(inviter.name) + L" invites you to their world.", DT_CENTER);
				Text(fText, C_DIM, pad, y + px(84), w - 2 * pad, px(34), L"Your own game is left as it was last saved.", DT_CENTER);
			}
			else if (st.peers.empty()) {
				Text(fText, C_DIM, pad, y + px(60), w - 2 * pad, px(34), L"Nobody else is online on this server.", DT_CENTER);
			}
			else {
				int first = st.selected >= rows ? st.selected - rows + 1 : 0;
				for (int i = 0; i < rows && first + i < (int)st.peers.size(); i++) {
					const CoopPeer& p = st.peers[first + i];
					int ry = y + px(34) * i;
					if (first + i == st.selected) Fill(pad - px(6), ry, w - 2 * pad + px(12), px(32), C_SEL);
					Text(fText, C_TEXT, pad, ry, px(260), px(32), Wide(p.name));
					bool joinable = p.hasSession && !(p.flags & XSESSION_CREATE_JOIN_VIA_PRESENCE_DISABLED);
					// A guest gives up its own session, so "with you" must be checked first.
					bool withUs = SessionHasMember(p.xuid);
					Text(fText, withUs ? C_EDGE : joinable ? C_GOOD : C_DIM, pad + px(270), ry, w - 2 * pad - px(270), px(32),
						withUs ? L"playing with you" : !p.hasSession ? L"in the menu" : joinable ? L"in a game, can be joined" : L"in a game", DT_RIGHT);
				}
			}
			y = listTop + px(34) * rows + px(6);
			Fill(pad, y, w - 2 * pad, px(1), C_EDGE);
			y += px(6);
			Text(fText, C_GOOD, pad, y, w - 2 * pad, px(30), st.message, DT_CENTER);
			y += px(34);
			Text(fSmall, C_DIM, pad, y, w - 2 * pad, px(30),
				invite ? L"Enter  accept          Esc  decline"
				: L"Up / Down  select      Enter  invite to my world      J  join their world      Esc  close", DT_CENTER);
		}
	}
	GdiFlush();
	// GDI leaves the alpha byte at zero: make the whole panel nearly opaque.
	if (g_bits) for (int i = 0; i < g_bmpW * g_bmpH; i++) g_bits[i] = (g_bits[i] & 0x00FFFFFF) | 0xEE000000;
	DeleteObject(fTitle);
	DeleteObject(fText);
	DeleteObject(fSmall);
	*outW = w;
	*outH = h;
}

void DropTexture()
{
	if (g_tex) { g_tex->Release(); g_tex = nullptr; }
	g_texW = g_texH = 0;
}

bool Upload(IDirect3DDevice9* dev)
{
	if (!g_bits) return false;
	if (!g_tex || g_texW != g_bmpW || g_texH != g_bmpH) {
		DropTexture();
		// Managed pool first: such a texture survives a device reset by itself.
		if (FAILED(dev->CreateTexture(g_bmpW, g_bmpH, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_tex, nullptr)) &&
			FAILED(dev->CreateTexture(g_bmpW, g_bmpH, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_tex, nullptr))) {
			g_tex = nullptr;
			LOG_GATED("Overlay: cannot create a %dx%d texture", g_bmpW, g_bmpH);
			return false;
		}
		g_texW = g_bmpW;
		g_texH = g_bmpH;
	}
	D3DLOCKED_RECT lr;
	if (FAILED(g_tex->LockRect(0, &lr, nullptr, 0))) return false;
	for (int y = 0; y < g_bmpH; y++) memcpy((BYTE*)lr.pBits + y * lr.Pitch, g_bits + y * g_bmpW, g_bmpW * 4);
	g_tex->UnlockRect(0);
	return true;
}

struct Vertex { float x, y, z, rhw, u, v; };

void Draw(IDirect3DDevice9* dev, bool centered)
{
	IDirect3DSurface9* back = nullptr;
	if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) || !back) return;
	D3DSURFACE_DESC desc;
	back->GetDesc(&desc);
	IDirect3DStateBlock9* saved = nullptr;
	if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &saved)) || !saved) { back->Release(); return; }
	IDirect3DSurface9* oldTarget = nullptr;
	dev->GetRenderTarget(0, &oldTarget);
	if (oldTarget != back) dev->SetRenderTarget(0, back);
	bool began = SUCCEEDED(dev->BeginScene()); // fails when the game is still inside its own scene: fine

	D3DVIEWPORT9 vp = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
	dev->SetViewport(&vp);
	dev->SetVertexShader(nullptr);
	dev->SetPixelShader(nullptr);
	dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
	dev->SetTexture(0, g_tex);
	for (DWORD i = 1; i < 8; i++) dev->SetTexture(i, nullptr);
	dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
	dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
	dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
	dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
	dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
	dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
	const DWORD rs[][2] = {
		{ D3DRS_ZENABLE, FALSE }, { D3DRS_ZWRITEENABLE, FALSE }, { D3DRS_ALPHATESTENABLE, FALSE }, { D3DRS_ALPHABLENDENABLE, TRUE },
		{ D3DRS_SRCBLEND, D3DBLEND_SRCALPHA }, { D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA }, { D3DRS_BLENDOP, D3DBLENDOP_ADD },
		{ D3DRS_SEPARATEALPHABLENDENABLE, FALSE }, { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_LIGHTING, FALSE },
		{ D3DRS_FOGENABLE, FALSE }, { D3DRS_STENCILENABLE, FALSE }, { D3DRS_SCISSORTESTENABLE, FALSE }, { D3DRS_CLIPPLANEENABLE, 0 },
		{ D3DRS_COLORWRITEENABLE, 0xF }, { D3DRS_SRGBWRITEENABLE, FALSE }, { D3DRS_FILLMODE, D3DFILL_SOLID },
	};
	for (auto& r : rs) dev->SetRenderState((D3DRENDERSTATETYPE)r[0], r[1]);

	float w = (float)g_texW, h = (float)g_texH;
	float x = centered ? ((float)desc.Width - w) / 2 : (float)desc.Width - w - h * 0.5f;
	float y = centered ? ((float)desc.Height - h) / 2 : h * 0.5f;
	x = (float)(int)x - 0.5f;
	y = (float)(int)y - 0.5f;
	Vertex v[4] = { { x, y, 0, 1, 0, 0 }, { x + w, y, 0, 1, 1, 0 }, { x, y + h, 0, 1, 0, 1 }, { x + w, y + h, 0, 1, 1, 1 } };
	dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(Vertex));

	if (began) dev->EndScene();
	if (oldTarget != back) dev->SetRenderTarget(0, oldTarget);
	if (oldTarget) oldTarget->Release();
	saved->Apply();
	saved->Release();
	back->Release();
}

// ---- keys ----------------------------------------------------------------------------
bool Pressed(int vk)
{
	bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
	bool hit = down && !g_keyDown[vk];
	g_keyDown[vk] = down;
	return hit;
}

bool GameInFront()
{
	HWND fg = GetForegroundWindow();
	DWORD pid = 0;
	if (fg) GetWindowThreadProcessId(fg, &pid);
	return pid == GetCurrentProcessId();
}

void Keys(const Snapshot& st)
{
	const int keys[] = { g_key, VK_UP, VK_DOWN, VK_RETURN, VK_ESCAPE, 'J' };
	if (!GameInFront()) {
		for (int k : keys) g_keyDown[k] = (GetAsyncKeyState(k) & 0x8000) != 0;
		return;
	}
	bool home = Pressed(g_key), up = Pressed(VK_UP), down = Pressed(VK_DOWN), enter = Pressed(VK_RETURN), esc = Pressed(VK_ESCAPE), join = Pressed('J');
	if (!st.open) {
		if (home) SetOpen(true);
		return;
	}
	if (home) { SetOpen(false); return; }
	CoopPeer inviter;
	if (st.inviteFrom && FindPeer(st.inviteFrom, &inviter)) {
		if (enter || esc) {
			g_cs.in();
			g_inviteFrom = 0;
			g_cs.out();
			SetOpen(false);
			if (enter) {
				if (inviter.hasSession) Accept(inviter, true);
				else Toast(Wide(inviter.name) + L" is no longer in a game");
			}
			else Log("Overlay: declined the invitation of %s", inviter.name);
		}
		return;
	}
	if (esc) { SetOpen(false); return; }
	int count = (int)st.peers.size();
	if (count == 0) return;
	int sel = st.selected;
	if (up) sel = (sel + count - 1) % count;
	if (down) sel = (sel + 1) % count;
	if (sel != st.selected) {
		g_cs.in();
		g_selected = sel;
		g_selectedXuid = st.peers[sel].xuid;
		g_message.clear();
		g_dirty = true;
		g_cs.out();
	}
	const CoopPeer& p = st.peers[sel];
	std::wstring msg;
	if ((enter || join) && SessionHasMember(p.xuid)) msg = Wide(p.name) + L" is already playing with you.";
	else if (enter) {
		if (!CoopHaveSession()) msg = L"Load a save first, then invite.";
		else {
			CoopInvite(p.xuid);
			msg = L"Invitation sent to " + Wide(p.name) + L".";
			Log("Overlay: invited %s (%016llx)", p.name, p.xuid);
		}
	}
	else if (join) {
		if (!p.hasSession) msg = Wide(p.name) + L" is not in a game yet.";
		else {
			SetOpen(false);
			Accept(p, false);
			return;
		}
	}
	if (!msg.empty()) {
		g_cs.in();
		g_message = msg;
		g_dirty = true;
		g_cs.out();
	}
}

} // namespace

// ---- called from the rest of the DLL -------------------------------------------------
void OverlaySetDevice(void* device)
{
	g_cs.in();
	g_dev = (IDirect3DDevice9*)device;
	g_dropTexture = true;
	g_cs.out();
}

void OverlayDeviceReset()
{
	g_cs.in();
	g_dropTexture = true;
	g_cs.out();
}

// XShowFriendsUI, XShowGuideUI and XShowGameInviteUI without recipients.
bool OverlayOpen()
{
	if (!CoopEnabled()) return false;
	g_cs.in();
	g_wantOpen = true;
	bool drawn = g_dev != nullptr;
	g_cs.out();
	return drawn;
}

// The server passed on an invitation.
void OverlayInviteReceived(ULONGLONG from)
{
	CoopPeer peer;
	if (!FindPeer(from, &peer)) { Log("Overlay: invitation from an unknown player %016llx ignored", from); return; }
	Log("Overlay: %s (%016llx) invites us", peer.name, from);
	char test[8] = {};
	if (GetEnvironmentVariableA("F3L_TEST_ACCEPT_INVITES", test, sizeof(test)) && test[0] == '1') { // test harness only
		if (peer.hasSession) Accept(peer, true);
		return;
	}
	g_cs.in();
	g_inviteFrom = from;
	g_inviteTick = GetTickCount();
	g_cs.out();
	Toast(Wide(peer.name) + L" invites you to their world  -  press " + g_keyName);
}

DWORD OverlayAcceptedInfo(XINVITE_INFO* out)
{
	g_cs.in();
	bool have = g_haveAccepted;
	if (have && out) *out = g_accepted;
	g_cs.out();
	return have ? ERROR_SUCCESS : ERROR_FUNCTION_FAILED;
}

// From XLiveRender, on the game's render thread, once per frame.
void OverlayRender()
{
	if (!CoopEnabled()) return;
	static bool keyRead = false;
	if (!keyRead) { keyRead = true; ReadKey(); }
	DWORD now = GetTickCount();
	g_cs.in();
	IDirect3DDevice9* dev = g_dev;
	bool drop = g_dropTexture;
	g_dropTexture = false;
	bool wantOpen = g_wantOpen;
	g_wantOpen = false;
	if (g_inviteFrom && now - g_inviteTick > INVITE_LIFETIME_MS) { g_inviteFrom = 0; g_dirty = true; }
	g_cs.out();
	if (drop) DropTexture();
	if (!dev) return;
	if (wantOpen) SetOpen(true);

	Snapshot st;
	st.peers = CoopPeers();
	g_cs.in();
	// Keep the selection on the same player while the list changes.
	int sel = 0;
	for (int i = 0; i < (int)st.peers.size(); i++)
		if (st.peers[i].xuid == g_selectedXuid) sel = i;
	if (!st.peers.empty()) g_selectedXuid = st.peers[sel].xuid;
	g_selected = sel;
	st.open = g_open;
	st.selected = sel;
	st.message = g_message;
	st.inviteFrom = g_inviteFrom;
	bool toast = !g_toast.empty() && (LONG)(g_toastUntil - now) > 0;
	st.toast = toast ? g_toast : L"";
	g_cs.out();

	Keys(st);

	g_cs.in();
	bool open = g_open;
	bool dirty = g_dirty;
	g_dirty = false;
	st.open = open;
	st.selected = g_selected;
	st.message = g_message;
	st.inviteFrom = g_inviteFrom;
	g_cs.out();
	if (!open && !toast) {
		// Nothing to show: hold no texture, so we never keep the game's device alive.
		DropTexture();
		return;
	}
	if (dirty || !g_tex || now - g_lastPaint > 500) {
		IDirect3DSurface9* back = nullptr;
		float scale = 1.0f;
		if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back) {
			D3DSURFACE_DESC d;
			back->GetDesc(&d);
			back->Release();
			scale = (float)d.Height / 900.0f;
			if (scale < 1.0f) scale = 1.0f;
			if (scale > 3.0f) scale = 3.0f;
		}
		int w, h;
		Paint(st, scale, &w, &h);
		g_lastPaint = now;
		if (!Upload(dev)) return;
	}
	Draw(dev, open);
}
