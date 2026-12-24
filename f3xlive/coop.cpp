// Co-op: the link to our own server (f3server) and everything built on it.
//
// Active only in LIVE mode with a server configured (environment variable F3L_SERVER, or a
// line "server=host:port" in my_new_launcher\coop.ini). Without it the DLL behaves as before.
//
// Control channel (TCP, text lines): we publish our session, the server pushes every other
// player's name, virtual address and session. That list is kept here, so friends lists and
// session searches are answered from memory without waiting on the network.
//
// Game packets (UDP): the game talks to virtual addresses 10.254.x.y, port 1000. Its socket
// is emulated: sends are wrapped and go to the server, which forwards them; a thread of ours
// receives, unwraps and completes the game's pending receive.
#include "common.h"

static const WORD COOP_DEFAULT_PORT = 31003;
static const DWORD FABLE3_TITLE_ID = 0x4D53090A;

struct CsLock {
	CRITICAL_SECTION cs;
	CsLock() { InitializeCriticalSection(&cs); }
	void in() { EnterCriticalSection(&cs); }
	void out() { LeaveCriticalSection(&cs); }
};
static CsLock g_lock;

static bool g_enabled = false;
static char g_host[128];
static char g_port[8];

// ---- state shared with the server thread ---------------------------------------------
static std::map<ULONGLONG, CoopPeer> g_peers;
static IN_ADDR g_vip = {};
static ULONGLONG g_token = 0;
static bool g_welcomed = false;
static sockaddr_in g_serverUdp = {};
static bool g_serverUdpKnown = false;

// Our own session and the values (properties and contexts) that describe it.
static bool g_haveSession = false;
static XNKID g_sessionId;
static XNKEY g_sessionKey;
static DWORD g_sessionFlags, g_sessionPublic, g_sessionPrivate;
static std::map<DWORD, ULONGLONG> g_values;
static bool g_dirty = false;
static std::string g_outbox; // extra lines for the server

// ---- small helpers -------------------------------------------------------------------
static std::string ToHex(const void* p, size_t n)
{
	static const char* d = "0123456789abcdef";
	std::string s;
	for (size_t i = 0; i < n; i++) {
		BYTE b = ((const BYTE*)p)[i];
		s += d[b >> 4];
		s += d[b & 15];
	}
	return s;
}

static bool FromHex(const std::string& s, void* out, size_t n)
{
	if (s.size() != n * 2) return false;
	for (size_t i = 0; i < n; i++) {
		int v = 0;
		for (int k = 0; k < 2; k++) {
			char c = s[i * 2 + k];
			int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
			if (x < 0) return false;
			v = v * 16 + x;
		}
		((BYTE*)out)[i] = (BYTE)v;
	}
	return true;
}

static std::vector<std::string> Split(const std::string& s)
{
	std::vector<std::string> out;
	size_t pos = 0;
	while (pos <= s.size()) {
		size_t end = s.find(' ', pos);
		if (end == std::string::npos) end = s.size();
		out.push_back(s.substr(pos, end - pos));
		pos = end + 1;
	}
	return out;
}

bool CoopEnabled() { return g_enabled; }

IN_ADDR CoopVip()
{
	g_lock.in();
	IN_ADDR a = g_vip;
	g_lock.out();
	return a;
}

std::vector<CoopPeer> CoopPeers()
{
	std::vector<CoopPeer> out;
	g_lock.in();
	for (auto& kv : g_peers) out.push_back(kv.second);
	g_lock.out();
	return out;
}

void CoopXnAddr(XNADDR* a, IN_ADDR ina, ULONGLONG xuid)
{
	memset(a, 0, sizeof(*a));
	a->ina = ina;
	a->inaOnline = ina;
	a->wPortOnline = htons(1000);
	DWORD id = (DWORD)xuid;
	a->abEnet[0] = 0x02;
	memcpy(a->abEnet + 2, &id, 4);
	memcpy(a->abOnline, &xuid, 8);
}

// ---- publishing our session ----------------------------------------------------------
void CoopSetValue(DWORD id, const void* data, DWORD cb)
{
	if (!g_enabled) return;
	DWORD type = id >> 28;
	if (type == XUSER_DATA_TYPE_UNICODE || type == XUSER_DATA_TYPE_BINARY || cb > 8) return;
	ULONGLONG v = 0;
	if (!data || !SafeRead(data, &v, cb)) return;
	g_lock.in();
	auto it = g_values.find(id);
	if (it == g_values.end() || it->second != v) {
		g_values[id] = v;
		g_dirty = true;
	}
	g_lock.out();
}

void CoopSetSession(bool have, const XNKID* id, const XNKEY* key, DWORD flags, DWORD pub, DWORD priv)
{
	if (!g_enabled) return;
	g_lock.in();
	g_haveSession = have;
	if (have) {
		if (id) g_sessionId = *id;
		if (key) g_sessionKey = *key;
		g_sessionFlags = flags;
		g_sessionPublic = pub;
		g_sessionPrivate = priv;
	}
	g_dirty = true;
	g_lock.out();
}

// Call with the lock held.
bool CoopHaveSession()
{
	g_lock.in();
	bool have = g_haveSession && g_welcomed;
	g_lock.out();
	return have;
}

void CoopInvite(ULONGLONG xuid)
{
	char line[40];
	sprintf(line, "INVITE %016llx\n", xuid);
	g_lock.in();
	if (g_welcomed && g_outbox.size() < 4096) g_outbox += line;
	g_lock.out();
}

static std::string SessionLine()
{
	if (!g_haveSession) return "NOSESSION\n";
	std::string blob;
	for (auto& kv : g_values) {
		blob += ToHex(&kv.first, 4);
		blob += ToHex(&kv.second, 8);
	}
	char nums[64];
	sprintf(nums, " %lx %lu %lu ", g_sessionFlags, g_sessionPublic, g_sessionPrivate);
	return "SESSION " + ToHex(&g_sessionId, 8) + " " + ToHex(&g_sessionKey, 16) + nums + (blob.empty() ? "-" : blob) + "\n";
}

// ---- server thread -------------------------------------------------------------------
static void HandleLine(const std::string& line)
{
	std::vector<std::string> p = Split(line);
	if (p[0] == "WELCOME" && p.size() >= 3) {
		IN_ADDR a = {};
		a.s_addr = inet_addr(p[1].c_str());
		ULONGLONG tok = _strtoui64(p[2].c_str(), nullptr, 16);
		g_lock.in();
		g_vip = a;
		g_token = tok;
		g_welcomed = true;
		g_dirty = true; // publish whatever we already have
		g_lock.out();
		Log("Co-op: signed in to the server, our address is %s", StrInAddr(a).c_str());
	}
	else if (p[0] == "PEER" && p.size() >= 5) {
		CoopPeer peer = {};
		peer.xuid = _strtoui64(p[1].c_str(), nullptr, 16);
		peer.vip.s_addr = inet_addr(p[2].c_str());
		strncpy(peer.name, p[3].c_str(), sizeof(peer.name) - 1);
		if (p[4] != "-" && p.size() >= 10 && FromHex(p[4], &peer.id, 8) && FromHex(p[5], &peer.key, 16)) {
			peer.hasSession = true;
			peer.flags = strtoul(p[6].c_str(), nullptr, 16);
			peer.pub = strtoul(p[7].c_str(), nullptr, 10);
			peer.priv = strtoul(p[8].c_str(), nullptr, 10);
			const std::string& blob = p[9];
			for (size_t i = 0; i + 24 <= blob.size() && peer.values.size() < 32; i += 24) {
				DWORD id = 0;
				ULONGLONG v = 0;
				if (FromHex(blob.substr(i, 8), &id, 4) && FromHex(blob.substr(i + 8, 16), &v, 8)) peer.values.push_back({ id, v });
			}
		}
		bool isNew, joinChanged;
		g_lock.in();
		auto it = g_peers.find(peer.xuid);
		isNew = it == g_peers.end();
		joinChanged = isNew || it->second.hasSession != peer.hasSession || it->second.flags != peer.flags;
		g_peers[peer.xuid] = peer;
		g_lock.out();
		if (joinChanged)
			Log("Co-op: %s %s (%016llx) at %s, %s", isNew ? "player" : "update for", peer.name, peer.xuid, StrInAddr(peer.vip).c_str(),
				!peer.hasSession ? "no session" : (peer.flags & XSESSION_CREATE_JOIN_VIA_PRESENCE_DISABLED) ? "session not joinable" : "session joinable");
		if (joinChanged) NotifyAll(XN_FRIENDS_PRESENCE_CHANGED, 0);
	}
	else if (p[0] == "GONE" && p.size() >= 2) {
		ULONGLONG xuid = _strtoui64(p[1].c_str(), nullptr, 16);
		g_lock.in();
		g_peers.erase(xuid);
		g_lock.out();
		Log("Co-op: player %016llx left", xuid);
		NotifyAll(XN_FRIENDS_PRESENCE_CHANGED, 0);
	}
	else if (p[0] == "INVITED" && p.size() >= 2) OverlayInviteReceived(_strtoui64(p[1].c_str(), nullptr, 16));
	else if (p[0] == "ERROR") Log("Co-op: server says: %s", line.c_str());
}

static bool SendAll(SOCKET s, const std::string& text)
{
	size_t done = 0;
	while (done < text.size()) {
		int n = send(s, text.data() + done, (int)(text.size() - done), 0);
		if (n <= 0) return false;
		done += n;
	}
	return true;
}

static DWORD WINAPI ServerThread(LPVOID)
{
	bool saidDown = false;
	for (;;) {
		addrinfo hints = {};
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		addrinfo* res = nullptr;
		SOCKET s = INVALID_SOCKET;
		if (getaddrinfo(g_host, g_port, &hints, &res) == 0 && res) {
			s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (s != INVALID_SOCKET && connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
				closesocket(s);
				s = INVALID_SOCKET;
			}
			if (s != INVALID_SOCKET) {
				g_lock.in();
				memcpy(&g_serverUdp, res->ai_addr, sizeof(g_serverUdp));
				g_serverUdpKnown = true;
				g_lock.out();
			}
			freeaddrinfo(res);
		}
		if (s == INVALID_SOCKET) {
			if (!saidDown) Log("Co-op: cannot reach the server %s:%s, will keep trying", g_host, g_port);
			saidDown = true;
			Sleep(5000);
			continue;
		}
		saidDown = false;
		BOOL on = TRUE;
		setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
		char hello[96];
		sprintf(hello, "HELLO 1 %016llx %s\n", g_user.xuid, g_user.name);
		bool ok = SendAll(s, hello);
		std::string acc;
		DWORD lastPing = GetTickCount(), lastRx = GetTickCount();
		while (ok) {
			fd_set r;
			FD_ZERO(&r);
			FD_SET(s, &r);
			timeval tv = { 0, 200000 };
			int sel = select(0, &r, nullptr, nullptr, &tv);
			if (sel < 0) break;
			if (sel > 0) {
				char buf[4096];
				int n = recv(s, buf, sizeof(buf), 0);
				if (n <= 0) break;
				lastRx = GetTickCount();
				acc.append(buf, n);
				size_t nl;
				while ((nl = acc.find('\n')) != std::string::npos) {
					std::string line = acc.substr(0, nl);
					acc.erase(0, nl + 1);
					if (!line.empty() && line.back() == '\r') line.pop_back();
					if (!line.empty()) HandleLine(line);
				}
				if (acc.size() > 65536) break;
			}
			std::string out;
			g_lock.in();
			if (g_welcomed && g_dirty) {
				out = SessionLine();
				g_dirty = false;
			}
			out += g_outbox;
			g_outbox.clear();
			g_lock.out();
			if (!out.empty()) ok = SendAll(s, out);
			DWORD now = GetTickCount();
			if (now - lastPing > 20000) {
				lastPing = now;
				ok = ok && SendAll(s, "PING\n");
			}
			if (now - lastRx > 60000) break;
		}
		closesocket(s);
		g_lock.in();
		g_peers.clear();
		g_welcomed = false;
		g_token = 0;
		g_lock.out();
		Log("Co-op: connection to the server lost, reconnecting");
		NotifyAll(XN_FRIENDS_PRESENCE_CHANGED, 0);
		Sleep(3000);
	}
}

void CoopStart()
{
	static bool started = false;
	if (started) return;
	started = true;
	if (!g_user.live) return;
	char server[160] = {};
	DWORD n = GetEnvironmentVariableA("F3L_SERVER", server, sizeof(server));
	if (n == 0 || n >= sizeof(server)) {
		server[0] = 0;
		FILE* f = _wfopen((HomeDir() + L"coop.ini").c_str(), L"r");
		if (f) {
			char line[200];
			while (fgets(line, sizeof(line), f)) {
				if (strncmp(line, "server=", 7) != 0) continue;
				strncpy(server, line + 7, sizeof(server) - 1);
				for (char* c = server; *c; c++) if (*c == '\r' || *c == '\n' || *c == ' ') *c = 0;
			}
			fclose(f);
		}
	}
	if (!server[0]) {
		Log("Co-op: no server configured (F3L_SERVER or coop.ini), sessions stay local");
		return;
	}
	char* colon = strrchr(server, ':');
	int port = COOP_DEFAULT_PORT;
	if (colon) {
		*colon = 0;
		port = atoi(colon + 1);
		if (port <= 0 || port > 65535) port = COOP_DEFAULT_PORT;
	}
	strncpy(g_host, server, sizeof(g_host) - 1);
	sprintf(g_port, "%d", port);
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
	g_enabled = true;
	Log("Co-op: server %s:%s", g_host, g_port);
	HANDLE t = CreateThread(nullptr, 0, ServerThread, nullptr, 0, nullptr);
	if (t) CloseHandle(t);
}

// ---- friends -------------------------------------------------------------------------
// Everyone on the server is a friend. XONLINE_FRIEND as the game reads it (0xC4 bytes).
#pragma pack(push, 4)
struct XONLINE_FRIEND {
	XUID xuid;
	CHAR szGamertag[16];
	DWORD dwFriendState;
	XNKID sessionID;
	DWORD dwTitleID;
	FILETIME ftUserTime;
	XNKID xnkidInvite;
	FILETIME gameinviteTime;
	DWORD cchRichPresence;
	WCHAR wszRichPresence[64];
};
#pragma pack(pop)
static_assert(sizeof(XONLINE_FRIEND) == 0xC4, "XONLINE_FRIEND must be 0xC4 bytes");
static const DWORD FRIENDSTATE_ONLINE = 0x01, FRIENDSTATE_PLAYING = 0x02, FRIENDSTATE_JOINABLE = 0x10;

DWORD CoopFriendCount()
{
	g_lock.in();
	DWORD n = (DWORD)g_peers.size();
	g_lock.out();
	return n;
}

// Fills the buffer of a friends enumerator. Returns the number of friends written.
DWORD CoopFillFriends(void* buffer, DWORD cb)
{
	std::vector<CoopPeer> peers = CoopPeers();
	DWORD n = 0;
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	for (auto& p : peers) {
		if ((n + 1) * sizeof(XONLINE_FRIEND) > cb) break;
		XONLINE_FRIEND* f = (XONLINE_FRIEND*)buffer + n++;
		memset(f, 0, sizeof(*f));
		f->xuid = p.xuid;
		strncpy(f->szGamertag, p.name, sizeof(f->szGamertag) - 1);
		f->dwFriendState = FRIENDSTATE_ONLINE | FRIENDSTATE_PLAYING;
		f->dwTitleID = FABLE3_TITLE_ID;
		f->ftUserTime = now;
		if (p.hasSession) {
			f->sessionID = p.id;
			if (!(p.flags & XSESSION_CREATE_JOIN_VIA_PRESENCE_DISABLED)) f->dwFriendState |= FRIENDSTATE_JOINABLE;
		}
		Log("  friend %s xuid %016llx state %02lx session %s", f->szGamertag, f->xuid, f->dwFriendState, StrXnkid(&f->sessionID).c_str());
	}
	return n;
}

// ---- session search results ----------------------------------------------------------
static const DWORD MAX_RESULT_VALUES = 32;

DWORD CoopSearchResults(const char* name, const std::vector<CoopPeer>& found, DWORD maxResults, DWORD* pcb, PXSESSION_SEARCHRESULT_HEADER out, PXOVERLAPPED ov)
{
	if (!pcb) {
		Log("  %s -> ERROR_INVALID_PARAMETER (no size pointer)", name);
		return ERROR_INVALID_PARAMETER;
	}
	if (maxResults == 0) maxResults = 1;
	DWORD count = (DWORD)found.size();
	if (count > maxResults) count = maxResults;
	DWORD need = sizeof(XSESSION_SEARCHRESULT_HEADER);
	for (DWORD i = 0; i < count; i++) need += sizeof(XSESSION_SEARCHRESULT) + (DWORD)found[i].values.size() * sizeof(XUSER_PROPERTY);
	if (!out || *pcb < need) {
		// Size query: ask for room for the largest answer, the list may grow before the real call.
		DWORD most = sizeof(XSESSION_SEARCHRESULT_HEADER) + maxResults * (sizeof(XSESSION_SEARCHRESULT) + MAX_RESULT_VALUES * sizeof(XUSER_PROPERTY));
		Log("  %s -> ERROR_INSUFFICIENT_BUFFER, need %lu bytes (had %lu)", name, most, *pcb);
		*pcb = most;
		return ERROR_INSUFFICIENT_BUFFER;
	}
	memset(out, 0, need);
	out->dwSearchResults = count;
	XSESSION_SEARCHRESULT* r = (XSESSION_SEARCHRESULT*)(out + 1);
	out->pResults = count ? r : nullptr;
	BYTE* extra = (BYTE*)(r + count);
	for (DWORD i = 0; i < count; i++, r++) {
		const CoopPeer& p = found[i];
		r->info.sessionID = p.id;
		r->info.keyExchangeKey = p.key;
		CoopXnAddr(&r->info.hostAddress, p.vip, p.xuid);
		// The host sits in a private slot (seen in XSessionJoinLocal).
		r->dwOpenPublicSlots = p.pub;
		r->dwOpenPrivateSlots = p.priv ? p.priv - 1 : 0;
		r->dwFilledPrivateSlots = p.priv ? 1 : 0;
		// Contexts (ids without a type in the top four bits) first, then properties.
		XUSER_CONTEXT* ctx = (XUSER_CONTEXT*)extra;
		for (auto& v : p.values) {
			if (v.first >> 28) continue;
			ctx[r->cContexts].dwContextId = v.first;
			ctx[r->cContexts].dwValue = (DWORD)v.second;
			r->cContexts++;
		}
		extra += r->cContexts * sizeof(XUSER_CONTEXT);
		XUSER_PROPERTY* prop = (XUSER_PROPERTY*)extra;
		for (auto& v : p.values) {
			if (!(v.first >> 28)) continue;
			prop[r->cProperties].dwPropertyId = v.first;
			prop[r->cProperties].value.type = (BYTE)(v.first >> 28);
			prop[r->cProperties].value.i64Data = (LONGLONG)v.second;
			r->cProperties++;
		}
		extra += r->cProperties * sizeof(XUSER_PROPERTY);
		r->pContexts = r->cContexts ? ctx : nullptr;
		r->pProperties = r->cProperties ? prop : nullptr;
		Log("  result %lu: %s xuid %016llx, XNKID %s, host %s, %lu properties, %lu contexts", i, p.name, p.xuid, StrXnkid(&p.id).c_str(),
			StrInAddr(p.vip).c_str(), r->cProperties, r->cContexts);
	}
	Log("  %s -> %lu session(s)", name, count);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// ---- the game's socket ---------------------------------------------------------------
struct RxPacket { IN_ADDR from; std::vector<BYTE> data; };
struct RxWaiter { LPWSAOVERLAPPED ov; char* buf; ULONG len; struct sockaddr* from; LPINT fromLen; };
static SOCKET g_sock = INVALID_SOCKET;
static std::deque<RxPacket> g_rxQueue;
static std::deque<RxWaiter> g_rxWaiters;
static LogGateN g_relayRxGate;

static bool IsVip(IN_ADDR a) { return (ntohl(a.s_addr) & 0xFFFF0000) == 0x0AFE0000; }

bool CoopOwnsSocket(SOCKET s)
{
	if (!g_enabled) return false;
	g_lock.in();
	bool own = s == g_sock && s != INVALID_SOCKET;
	g_lock.out();
	return own;
}

bool CoopIsVipAddr(const struct sockaddr* to, int len)
{
	if (!to || len < (int)sizeof(sockaddr_in) || to->sa_family != AF_INET) return false;
	return IsVip(((const sockaddr_in*)to)->sin_addr);
}

// Copies one packet into a game buffer. Returns the bytes copied.
static DWORD Deliver(const RxPacket& p, char* buf, ULONG len, struct sockaddr* from, LPINT fromLen)
{
	DWORD n = (DWORD)p.data.size();
	if (n > len) n = len;
	if (buf && n) memcpy(buf, p.data.data(), n);
	if (from && fromLen && *fromLen >= (int)sizeof(sockaddr_in)) {
		sockaddr_in a = {};
		a.sin_family = AF_INET;
		a.sin_port = htons(1000);
		a.sin_addr = p.from;
		memcpy(from, &a, sizeof(a));
		*fromLen = sizeof(a);
	}
	return n;
}

static void FinishOverlapped(LPWSAOVERLAPPED ov, DWORD bytes)
{
	ov->Internal = 0;
	ov->InternalHigh = bytes;
	HANDLE ev = (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1);
	if (ev) SetEvent(ev);
}

static DWORD WINAPI SocketThread(LPVOID param)
{
	SOCKET s = (SOCKET)(ULONG_PTR)param;
	std::vector<char> buf(4096);
	DWORD lastHello = 0;
	bool saidRelay = false;
	for (;;) {
		g_lock.in();
		bool mine = g_sock == s;
		ULONGLONG token = g_token;
		sockaddr_in server = g_serverUdp;
		bool known = g_serverUdpKnown;
		g_lock.out();
		if (!mine) break;
		DWORD now = GetTickCount();
		if (token && known && now - lastHello > 2000) {
			// Tells the server which address our game packets come from, and keeps a NAT open.
			lastHello = now;
			char hello[11] = { 'F', '3', 1 };
			memcpy(hello + 3, &token, 8);
			sendto(s, hello, sizeof(hello), 0, (sockaddr*)&server, sizeof(server));
		}
		fd_set r;
		FD_ZERO(&r);
		FD_SET(s, &r);
		timeval tv = { 0, 200000 };
		int sel = select(0, &r, nullptr, nullptr, &tv);
		if (sel < 0) {
			Sleep(50);
			continue;
		}
		if (sel == 0) continue;
		sockaddr_in from = {};
		int fl = sizeof(from);
		int n = recvfrom(s, buf.data(), (int)buf.size(), 0, (sockaddr*)&from, &fl);
		if (n < 3 || !known || from.sin_addr.s_addr != server.sin_addr.s_addr || from.sin_port != server.sin_port) continue;
		if (buf[0] != 'F' || buf[1] != '3') continue;
		if (buf[2] == 1) {
			if (!saidRelay) Log("Co-op: the server confirmed our packet relay");
			saidRelay = true;
			continue;
		}
		if (buf[2] != 2 || n < 7) continue;
		RxPacket p;
		memcpy(&p.from, buf.data() + 3, 4);
		p.data.assign((BYTE*)buf.data() + 7, (BYTE*)buf.data() + n);
		if (g_relayRxGate.pass(96))
			Log("RECV relay: %d bytes from %s:1000 (#%ld): %s", n - 7, StrInAddr(p.from).c_str(), g_relayRxGate.count, Hex(p.data.data(), p.data.size(), 48).c_str());
		g_lock.in();
		if (g_sock == s) {
			if (!g_rxWaiters.empty()) {
				RxWaiter w = g_rxWaiters.front();
				g_rxWaiters.pop_front();
				FinishOverlapped(w.ov, Deliver(p, w.buf, w.len, w.from, w.fromLen));
			}
			else if (g_rxQueue.size() < 512) g_rxQueue.push_back(std::move(p));
		}
		g_lock.out();
	}
	return 0;
}

void CoopAdoptSocket(SOCKET s)
{
	if (!g_enabled || s == INVALID_SOCKET) return;
	// Without this Windows reports a failed send as an error on the next receive.
	DWORD off = 0, got = 0;
	WSAIoctl(s, 0x9800000C /* SIO_UDP_CONNRESET */, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
	g_lock.in();
	g_sock = s;
	g_rxQueue.clear();
	g_rxWaiters.clear();
	g_lock.out();
	HANDLE t = CreateThread(nullptr, 0, SocketThread, (LPVOID)(ULONG_PTR)s, 0, nullptr);
	if (t) CloseHandle(t);
	Log("Co-op: socket %u carries game packets through the server", (unsigned)s);
}

void CoopDropSocket(SOCKET s)
{
	if (!g_enabled) return;
	g_lock.in();
	if (g_sock == s) {
		g_sock = INVALID_SOCKET;
		g_rxQueue.clear();
		g_rxWaiters.clear();
	}
	g_lock.out();
}

int CoopRecvFrom(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD received, LPDWORD flags, struct sockaddr* from, LPINT fromLen, LPWSAOVERLAPPED ov)
{
	char* buf = bufs && count ? bufs[0].buf : nullptr;
	ULONG len = bufs && count ? bufs[0].len : 0;
	if (flags) *flags = 0;
	g_lock.in();
	if (!g_rxQueue.empty()) {
		DWORD n = Deliver(g_rxQueue.front(), buf, len, from, fromLen);
		g_rxQueue.pop_front();
		if (received) *received = n;
		if (ov) FinishOverlapped(ov, n);
		g_lock.out();
		return 0;
	}
	if (!ov) {
		g_lock.out();
		WSASetLastError(WSAEWOULDBLOCK);
		return SOCKET_ERROR;
	}
	ov->Internal = 0x103; // STATUS_PENDING
	ov->InternalHigh = 0;
	HANDLE ev = (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1);
	if (ev) ResetEvent(ev);
	for (auto it = g_rxWaiters.begin(); it != g_rxWaiters.end(); ++it)
		if (it->ov == ov) { g_rxWaiters.erase(it); break; }
	g_rxWaiters.push_back({ ov, buf, len, from, fromLen });
	g_lock.out();
	WSASetLastError(WSA_IO_PENDING);
	return SOCKET_ERROR;
}

BOOL CoopOverlappedResult(SOCKET s, LPWSAOVERLAPPED ov, LPDWORD transferred, BOOL wait, LPDWORD flags)
{
	if (!ov) {
		WSASetLastError(WSAEINVAL);
		return FALSE;
	}
	for (;;) {
		g_lock.in();
		bool pending = false;
		for (auto& w : g_rxWaiters) if (w.ov == ov) pending = true;
		g_lock.out();
		if (!pending) break;
		if (!wait) {
			WSASetLastError(WSA_IO_INCOMPLETE);
			return FALSE;
		}
		HANDLE ev = (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1);
		if (ev) WaitForSingleObject(ev, 100);
		else Sleep(5);
		if (!CoopOwnsSocket(s)) {
			WSASetLastError(WSAENOTSOCK);
			return FALSE;
		}
	}
	if (transferred) *transferred = (DWORD)ov->InternalHigh;
	if (flags) *flags = 0;
	return TRUE;
}

int CoopSendTo(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD sent, const struct sockaddr* to, LPWSAOVERLAPPED ov)
{
	char packet[2048] = { 'F', '3', 2 };
	memcpy(packet + 3, &((const sockaddr_in*)to)->sin_addr, 4);
	DWORD total = 0;
	for (DWORD i = 0; bufs && i < count; i++) {
		if (7 + total + bufs[i].len > sizeof(packet)) {
			WSASetLastError(WSAEMSGSIZE);
			return SOCKET_ERROR;
		}
		memcpy(packet + 7 + total, bufs[i].buf, bufs[i].len);
		total += bufs[i].len;
	}
	g_lock.in();
	sockaddr_in server = g_serverUdp;
	bool known = g_serverUdpKnown && g_token;
	g_lock.out();
	// Not signed in to the server: the packet is lost, as on a network without the peer.
	if (known) sendto(s, packet, 7 + total, 0, (const sockaddr*)&server, sizeof(server));
	if (sent) *sent = total;
	if (ov) FinishOverlapped(ov, total);
	return 0;
}
