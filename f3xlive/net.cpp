// Networking: Winsock pass-through, XNet, sessions, online storage.
// Without a co-op server sessions succeed locally and reach nobody. With one (coop.cpp) the
// hosted session is published, searches answer from the server's player list and the game's
// socket is carried through the server.
#include "common.h"

// ---- Winsock pass-through ------------------------------------------------------------
// Research logging: every datagram's peer address and first bytes are logged. The first 96
// packets in each direction pass, after that only every power of two.
static const LONG PACKET_LOG_LIMIT = 96;
static const size_t PACKET_LOG_BYTES = 48;
static LogGateN g_sendGate, g_recvGate;

// Overlapped receives finish later; remember where the data and the sender will land.
struct PendingRecv { char* buf; ULONG len; struct sockaddr* from; LPINT fromLen; };
static CRITICAL_SECTION g_recvLock;
static bool g_recvLockReady = false;
static std::map<LPWSAOVERLAPPED, PendingRecv> g_pendingRecv;
static void RecvLock()
{
	if (!g_recvLockReady) { InitializeCriticalSection(&g_recvLock); g_recvLockReady = true; }
	EnterCriticalSection(&g_recvLock);
}

static void LogRecv(SOCKET s, const PendingRecv& r, DWORD bytes, const char* how)
{
	if (!g_recvGate.pass(PACKET_LOG_LIMIT)) return;
	int fl = 0;
	if (r.fromLen) SafeRead(r.fromLen, &fl, sizeof(fl));
	Log("RECV sock %u %s: %lu bytes from %s (#%ld): %s", (unsigned)s, how, bytes,
		StrSockAddr(r.from, fl).c_str(), g_recvGate.count, Hex(r.buf, bytes, PACKET_LOG_BYTES).c_str());
}

// #1
XAPI(INT) XWSAStartup(WORD wVersionRequested, LPWSADATA lpWSAData)
{
	INT r = WSAStartup(wVersionRequested, lpWSAData);
	Log("XWSAStartup(%04x) -> %d", wVersionRequested, r);
	return r;
}

// #2
XAPI(INT) XWSACleanup()
{
	Log("XWSACleanup");
	return WSACleanup();
}

// #3
XAPI(SOCKET) XSocketCreate(int af, int type, int protocol)
{
	// 254 is the Xbox "VDP" protocol (UDP with voice framing); plain UDP stands in for it.
	int real = protocol == 254 ? IPPROTO_UDP : protocol;
	SOCKET s = socket(af, type, real);
	Log("XSocketCreate(af %d, type %d, protocol %d%s) -> %u (err %d)", af, type, protocol,
		protocol == 254 ? " VDP, opened as UDP" : "", (unsigned)s, s == INVALID_SOCKET ? WSAGetLastError() : 0);
	if (protocol == 254) {
		UserInit();
		CoopAdoptSocket(s);
	}
	return s;
}

// #4
XAPI(INT) XSocketClose(SOCKET s)
{
	Log("XSocketClose(%u)", (unsigned)s);
	CoopDropSocket(s);
	return closesocket(s);
}

// #6
XAPI(INT) XSocketIOCTLSocket(SOCKET s, LONG cmd, ULONG* argp)
{
	ULONG arg = 0;
	if (argp) SafeRead(argp, &arg, sizeof(arg));
	INT r = ioctlsocket(s, cmd, argp);
	Log("XSocketIOCTLSocket(%u, cmd %08lx%s, arg %lu) -> %d", (unsigned)s, (DWORD)cmd,
		cmd == (LONG)FIONBIO ? " FIONBIO" : cmd == (LONG)FIONREAD ? " FIONREAD" : "", arg, r);
	return r;
}

// #11
XAPI(INT) XSocketBind(SOCKET s, const struct sockaddr* name, int namelen)
{
	INT r = bind(s, name, namelen);
	int err = r ? WSAGetLastError() : 0;
	if (r && CoopOwnsSocket(s) && name && namelen >= (int)sizeof(sockaddr_in)) {
		// Packets go through the server, so the local port does not matter. A second game on
		// the same PC finds port 1000 taken and gets any free port instead.
		sockaddr_in any = *(const sockaddr_in*)name;
		any.sin_port = 0;
		if (bind(s, (const sockaddr*)&any, sizeof(any)) == 0) {
			Log("XSocketBind(%u, %s): port in use (err %d), bound to a free port instead", (unsigned)s, StrSockAddr(name, namelen).c_str(), err);
			return 0;
		}
	}
	Log("XSocketBind(%u, %s, len %d) -> %d (err %d)", (unsigned)s, StrSockAddr(name, namelen).c_str(), namelen, r, err);
	if (r) WSASetLastError(err);
	return r;
}

// #16
XAPI(BOOL) XWSAGetOverlappedResult(SOCKET s, LPWSAOVERLAPPED lpOverlapped, LPDWORD lpcbTransfer, BOOL fWait, LPDWORD lpdwFlags)
{
	if (CoopOwnsSocket(s)) return CoopOverlappedResult(s, lpOverlapped, lpcbTransfer, fWait, lpdwFlags);
	BOOL ok = WSAGetOverlappedResult(s, lpOverlapped, lpcbTransfer, fWait, lpdwFlags);
	int err = ok ? 0 : WSAGetLastError();
	if (ok || err != WSA_IO_INCOMPLETE) {
		PendingRecv r = {};
		bool had = false;
		RecvLock();
		auto it = g_pendingRecv.find(lpOverlapped);
		if (it != g_pendingRecv.end()) { r = it->second; had = true; g_pendingRecv.erase(it); }
		LeaveCriticalSection(&g_recvLock);
		if (had && ok) LogRecv(s, r, lpcbTransfer ? *lpcbTransfer : 0, "overlapped");
		else if (had) LOG_GATED("RECV sock %u overlapped failed, err %d", (unsigned)s, err);
	}
	if (!ok) WSASetLastError(err);
	return ok;
}

// #21
XAPI(INT) XWSARecvFrom(SOCKET s, LPWSABUF lpBuffers, DWORD dwBufferCount, LPDWORD lpNumberOfBytesRecvd, LPDWORD lpFlags, struct sockaddr* lpFrom, LPINT lpFromlen, LPWSAOVERLAPPED lpOverlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine)
{
	PendingRecv r = {};
	if (lpBuffers && dwBufferCount) { r.buf = lpBuffers[0].buf; r.len = lpBuffers[0].len; }
	r.from = lpFrom;
	r.fromLen = lpFromlen;
	LOG_GATED("XWSARecvFrom(%u, buffers %lu, first len %lu, overlapped %p, routine %p)", (unsigned)s, dwBufferCount, r.len, lpOverlapped, lpCompletionRoutine);
	if (CoopOwnsSocket(s)) return CoopRecvFrom(s, lpBuffers, dwBufferCount, lpNumberOfBytesRecvd, lpFlags, lpFrom, lpFromlen, lpOverlapped);
	if (lpOverlapped) {
		RecvLock();
		g_pendingRecv[lpOverlapped] = r;
		LeaveCriticalSection(&g_recvLock);
	}
	INT rc = WSARecvFrom(s, lpBuffers, dwBufferCount, lpNumberOfBytesRecvd, lpFlags, lpFrom, lpFromlen, lpOverlapped, lpCompletionRoutine);
	int err = rc ? WSAGetLastError() : 0;
	if (rc == 0) {
		// Finished at once. With an overlapped structure the game still collects the result
		// through XWSAGetOverlappedResult or the event, so drop the pending entry here.
		if (lpOverlapped) {
			RecvLock();
			g_pendingRecv.erase(lpOverlapped);
			LeaveCriticalSection(&g_recvLock);
		}
		LogRecv(s, r, lpNumberOfBytesRecvd ? *lpNumberOfBytesRecvd : 0, "immediate");
	}
	else if (err != WSA_IO_PENDING) {
		if (lpOverlapped) {
			RecvLock();
			g_pendingRecv.erase(lpOverlapped);
			LeaveCriticalSection(&g_recvLock);
		}
		LOG_GATED("XWSARecvFrom(%u) failed, err %d", (unsigned)s, err);
	}
	if (rc) WSASetLastError(err);
	return rc;
}

// #25
XAPI(INT) XWSASendTo(SOCKET s, LPWSABUF lpBuffers, DWORD dwBufferCount, LPDWORD lpNumberOfBytesSent, DWORD dwFlags, const struct sockaddr* lpTo, int iToLen, LPWSAOVERLAPPED lpOverlapped, LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine)
{
	bool log = g_sendGate.pass(PACKET_LOG_LIMIT);
	if (log) {
		DWORD total = 0;
		for (DWORD i = 0; lpBuffers && i < dwBufferCount; i++) total += lpBuffers[i].len;
		Log("SEND sock %u: %lu bytes in %lu buffer(s) to %s (#%ld, overlapped %p): %s", (unsigned)s, total, dwBufferCount,
			StrSockAddr(lpTo, iToLen).c_str(), g_sendGate.count, lpOverlapped,
			lpBuffers && dwBufferCount ? Hex(lpBuffers[0].buf, lpBuffers[0].len, PACKET_LOG_BYTES).c_str() : "");
		for (DWORD i = 1; lpBuffers && i < dwBufferCount && i < 4; i++)
			Log("  buffer %lu (%lu bytes): %s", i, lpBuffers[i].len, Hex(lpBuffers[i].buf, lpBuffers[i].len, PACKET_LOG_BYTES).c_str());
	}
	if (CoopOwnsSocket(s) && CoopIsVipAddr(lpTo, iToLen)) return CoopSendTo(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, lpTo, lpOverlapped);
	INT rc = WSASendTo(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpTo, iToLen, lpOverlapped, lpCompletionRoutine);
	if (rc) {
		int err = WSAGetLastError();
		if (err != WSA_IO_PENDING && log) Log("  send failed, err %d", err);
		WSASetLastError(err);
	}
	return rc;
}

// #27
XAPI(INT) XSocketWSAGetLastError()
{
	return WSAGetLastError();
}

// ---- XNet ----------------------------------------------------------------------------
static void LocalXnAddr(XNADDR* a)
{
	IN_ADDR vip = CoopVip();
	if (vip.s_addr) {
		// Signed in to our server: other players reach us at this virtual address.
		CoopXnAddr(a, vip, g_user.xuid);
		return;
	}
	memset(a, 0, sizeof(*a));
	a->ina.s_addr = htonl(INADDR_LOOPBACK);
	char host[256] = {};
	if (gethostname(host, sizeof(host) - 1) == 0) {
		addrinfo hints = {};
		hints.ai_family = AF_INET;
		addrinfo* res = nullptr;
		if (getaddrinfo(host, nullptr, &hints, &res) == 0 && res) {
			a->ina = ((sockaddr_in*)res->ai_addr)->sin_addr;
			freeaddrinfo(res);
		}
	}
	a->inaOnline = a->ina;
	a->wPortOnline = htons(1000);
	DWORD id = (DWORD)g_user.xuid;
	a->abEnet[0] = 0x02;
	memcpy(a->abEnet + 2, &id, 4);
	memcpy(a->abOnline, &g_user.xuid, 8);
}

// #51
XAPI(INT) XNetStartup(const VOID* pxnsp)
{
	Log("XNetStartup(params %p: %s)", pxnsp, pxnsp ? Hex(pxnsp, 16, 16).c_str() : "default");
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
	return 0;
}

// #52
XAPI(INT) XNetCleanup()
{
	Log("XNetCleanup");
	return 0;
}

// #53
// Real random bytes. rand() was used here first, but it is never seeded, so every player
// got the same session id and key (seen 2026-12-24: all sessions were 828b78ae d6cd2a95).
extern "C" BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG length); // RtlGenRandom, advapi32
#pragma comment(lib, "advapi32.lib")
static void RandomBytes(void* p, size_t n)
{
	if (!p || !n) return;
	if (!SystemFunction036(p, (ULONG)n)) {
		LARGE_INTEGER t;
		QueryPerformanceCounter(&t);
		ULONGLONG x = (ULONGLONG)t.QuadPart ^ ((ULONGLONG)GetCurrentProcessId() << 32) ^ g_user.xuid;
		for (size_t i = 0; i < n; i++) { x = x * 6364136223846793005ull + 1442695040888963407ull; ((BYTE*)p)[i] = (BYTE)(x >> 56); }
	}
}

XAPI(INT) XNetRandom(BYTE* pb, UINT cb)
{
	RandomBytes(pb, cb);
	LOG_GATED("XNetRandom(%u bytes) -> %s", cb, Hex(pb, cb, 16).c_str());
	return 0;
}

// #55
XAPI(INT) XNetRegisterKey(const XNKID* pxnkid, const XNKEY* pxnkey)
{
	Log("XNetRegisterKey(XNKID %s, XNKEY %s) -> 0", StrXnkid(pxnkid).c_str(), StrXnkey(pxnkey).c_str());
	return 0;
}

// #56
XAPI(INT) XNetUnregisterKey(const XNKID* pxnkid)
{
	Log("XNetUnregisterKey(XNKID %s) -> 0", StrXnkid(pxnkid).c_str());
	return 0;
}

// #57
XAPI(INT) XNetXnAddrToInAddr(const XNADDR* pxna, const XNKID* pxnkid, IN_ADDR* pina)
{
	if (!pxna || !pina) {
		Log("XNetXnAddrToInAddr(XNADDR %p, XNKID %p, out %p) -> WSAEINVAL", pxna, pxnkid, pina);
		return WSAEINVAL;
	}
	*pina = pxna->ina;
	Log("XNetXnAddrToInAddr(XNADDR %s, XNKID %s) -> %s", StrXnAddr(pxna).c_str(), StrXnkid(pxnkid).c_str(), StrInAddr(*pina).c_str());
	return 0;
}

// #60
XAPI(INT) XNetInAddrToXnAddr(IN_ADDR ina, XNADDR* pxna, XNKID* pxnkid)
{
	if (pxnkid) memset(pxnkid, 0, sizeof(*pxnkid));
	for (auto& p : CoopPeers()) {
		if (p.vip.s_addr != ina.s_addr) continue;
		if (pxna) CoopXnAddr(pxna, p.vip, p.xuid);
		if (pxnkid && p.hasSession) *pxnkid = p.id;
		Log("XNetInAddrToXnAddr(%s) -> player %s, XNADDR %s, XNKID %s", StrInAddr(ina).c_str(), p.name, StrXnAddr(pxna).c_str(), StrXnkid(pxnkid).c_str());
		return 0;
	}
	if (pxna) {
		LocalXnAddr(pxna);
		pxna->ina = ina;
		pxna->inaOnline = ina;
	}
	Log("XNetInAddrToXnAddr(%s, want XNKID %s) -> XNADDR %s (invented from the address, XNKID zero)", StrInAddr(ina).c_str(),
		pxnkid ? "yes" : "no", StrXnAddr(pxna).c_str());
	return 0;
}

// #63
XAPI(INT) XNetUnregisterInAddr(IN_ADDR ina)
{
	Log("XNetUnregisterInAddr(%s) -> 0", StrInAddr(ina).c_str());
	return 0;
}

// #64
XAPI(INT) XNetXnAddrToMachineId(const XNADDR* pxna, ULONGLONG* pqwMachineId)
{
	if (!pxna || !pqwMachineId) return WSAEINVAL;
	ULONGLONG id = 0;
	memcpy(&id, pxna->abOnline, 8);
	*pqwMachineId = 0xFA00000000000000ull | (id & 0x0000FFFFFFFFFFFFull);
	LOG_GATED("XNetXnAddrToMachineId(XNADDR %s) -> %016llx", StrXnAddr(pxna).c_str(), *pqwMachineId);
	return 0;
}

// #65
XAPI(INT) XNetConnect(IN_ADDR ina)
{
	Log("XNetConnect(%s) -> 0", StrInAddr(ina).c_str());
	return 0;
}

// #66
XAPI(DWORD) XNetGetConnectStatus(IN_ADDR ina)
{
	LOG_GATED("XNetGetConnectStatus(%s) -> CONNECTED", StrInAddr(ina).c_str());
	return XNET_CONNECT_STATUS_CONNECTED;
}

// #69
XAPI(INT) XNetQosListen(const XNKID* pxnkid, const BYTE* pb, UINT cb, DWORD dwBitsPerSec, DWORD dwFlags)
{
	Log("XNetQosListen(XNKID %s, data %u bytes, bits/s %lu, flags %08lx%s%s%s%s%s) -> 0", StrXnkid(pxnkid).c_str(), cb, dwBitsPerSec, dwFlags,
		dwFlags & XNET_QOS_LISTEN_ENABLE ? " ENABLE" : "", dwFlags & XNET_QOS_LISTEN_DISABLE ? " DISABLE" : "",
		dwFlags & XNET_QOS_LISTEN_SET_DATA ? " SET_DATA" : "", dwFlags & XNET_QOS_LISTEN_SET_BITSPERSEC ? " SET_BITSPERSEC" : "",
		dwFlags & XNET_QOS_LISTEN_RELEASE ? " RELEASE" : "");
	if (pb && cb) Log("  qos data: %s", Hex(pb, cb, 128).c_str());
	return 0;
}

// #73
XAPI(DWORD) XNetGetTitleXnAddr(XNADDR* pxna)
{
	UserInit();
	if (pxna) LocalXnAddr(pxna);
	LOG_GATED("XNetGetTitleXnAddr -> XNADDR %s, flags STATIC|ETHERNET", StrXnAddr(pxna).c_str());
	return XNET_GET_XNADDR_STATIC | XNET_GET_XNADDR_ETHERNET;
}

// #5310
XAPI(DWORD) XOnlineStartup()
{
	Log("XOnlineStartup");
	return ERROR_SUCCESS;
}

// #5311
XAPI(DWORD) XOnlineCleanup()
{
	Log("XOnlineCleanup");
	return ERROR_SUCCESS;
}

// #5324
XAPI(DWORD) XOnlineGetNatType()
{
	LOG_GATED("XOnlineGetNatType -> open");
	return 1;
}

// #5313
XAPI(DWORD) XPresenceInitialize(DWORD cPeerSubscriptions)
{
	Log("XPresenceInitialize(%lu)", cPeerSubscriptions);
	return ERROR_SUCCESS;
}

// ---- sessions ------------------------------------------------------------------------
// The session we host and publish on the co-op server (the game hosts one at a time).
static HANDLE g_hostSession = nullptr;
static XSESSION_INFO g_hostInfo;

// #5300
XAPI(DWORD) XSessionCreate(DWORD dwFlags, DWORD dwUserIndex, DWORD dwMaxPublicSlots, DWORD dwMaxPrivateSlots, ULONGLONG* pqwSessionNonce, PXSESSION_INFO pSessionInfo, PXOVERLAPPED ov, PHANDLE ph)
{
	ULONGLONG nonceIn = 0;
	if (pqwSessionNonce) SafeRead(pqwSessionNonce, &nonceIn, sizeof(nonceIn));
	Log("XSessionCreate(flags %s, user %lu, public %lu, private %lu, nonce in %016llx, info %p, %s, handle out %p)",
		StrSessionFlags(dwFlags).c_str(), dwUserIndex, dwMaxPublicSlots, dwMaxPrivateSlots, nonceIn, pSessionInfo, StrOv(ov).c_str(), ph);
	LogSessionInfo("info in ", pSessionInfo);
	if (!ph) return ERROR_INVALID_PARAMETER;
	UserInit();
	if (pSessionInfo) {
		// When joining (not hosting) the title fills this in itself; only invent one for a host.
		bool empty = true;
		for (int i = 0; i < 8; i++) if (pSessionInfo->sessionID.ab[i]) empty = false;
		if (empty) {
			RandomBytes(pSessionInfo->sessionID.ab, 8);
			RandomBytes(pSessionInfo->keyExchangeKey.ab, 16);
			LocalXnAddr(&pSessionInfo->hostAddress);
		}
	}
	if (pqwSessionNonce && !*pqwSessionNonce) RandomBytes(pqwSessionNonce, sizeof(*pqwSessionNonce));
	*ph = ObjCreate(OBJ_SESSION, "session");
	if ((dwFlags & XSESSION_CREATE_HOST) && pSessionInfo) {
		g_hostSession = *ph;
		g_hostInfo = *pSessionInfo;
		CoopSetSession(true, &g_hostInfo.sessionID, &g_hostInfo.keyExchangeKey, dwFlags, dwMaxPublicSlots, dwMaxPrivateSlots);
	}
	LogSessionInfo("info out", pSessionInfo);
	Log("  -> handle %p, nonce %016llx", *ph, pqwSessionNonce ? *pqwSessionNonce : 0);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5317
XAPI(DWORD) XSessionWriteStats(HANDLE hSession, XUID xuid, DWORD dwNumViews, CONST VOID* pViews, PXOVERLAPPED ov)
{
	Log("XSessionWriteStats(%p, xuid %016llx, views %lu, %s)", hSession, xuid, dwNumViews, StrOv(ov).c_str());
	// XSESSION_VIEW_PROPERTIES: view id, property count, pointer to XUSER_PROPERTY array.
	struct View { DWORD id; DWORD count; const void* props; };
	for (DWORD i = 0; pViews && i < dwNumViews && i < 16; i++) {
		View v;
		if (!SafeRead((const View*)pViews + i, &v, sizeof(v))) break;
		Log("  view %lu: id %08lx, %lu properties", i, v.id, v.count);
		LogProperties("stat", v.props, v.count);
	}
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5318
XAPI(DWORD) XSessionStart(HANDLE hSession, DWORD dwFlags, PXOVERLAPPED ov)
{
	Log("XSessionStart(%p, flags %08lx, %s)", hSession, dwFlags, StrOv(ov).c_str());
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5322
XAPI(DWORD) XSessionModify(HANDLE hSession, DWORD dwFlags, DWORD dwMaxPublicSlots, DWORD dwMaxPrivateSlots, PXOVERLAPPED ov)
{
	Log("XSessionModify(%p, flags %s, public %lu, private %lu, %s)", hSession, StrSessionFlags(dwFlags).c_str(), dwMaxPublicSlots, dwMaxPrivateSlots, StrOv(ov).c_str());
	if (hSession && hSession == g_hostSession)
		CoopSetSession(true, &g_hostInfo.sessionID, &g_hostInfo.keyExchangeKey, dwFlags, dwMaxPublicSlots, dwMaxPrivateSlots);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5325
XAPI(DWORD) XSessionLeaveLocal(HANDLE hSession, DWORD dwUserCount, CONST DWORD* pdwUserIndexes, PXOVERLAPPED ov)
{
	Log("XSessionLeaveLocal(%p, users %lu [%s], %s)", hSession, dwUserCount, StrDwords(pdwUserIndexes, dwUserCount).c_str(), StrOv(ov).c_str());
	return Complete(ov, ERROR_SUCCESS, 0);
}

// Who the game has in its session right now. It adds a player with XSessionJoinRemote (the
// host for its guest, and the guest for its host) and removes them with XSessionLeaveRemote.
static std::vector<ULONGLONG> g_members;
static SRWLOCK g_membersLock = SRWLOCK_INIT;

static void MembersChange(const XUID* xuids, DWORD count, bool add)
{
	AcquireSRWLockExclusive(&g_membersLock);
	if (!xuids) g_members.clear();
	for (DWORD i = 0; xuids && i < count && i < 16; i++) {
		XUID x;
		if (!SafeRead(xuids + i, &x, sizeof(x))) break;
		for (size_t k = 0; k < g_members.size(); k++)
			if (g_members[k] == x) { g_members.erase(g_members.begin() + k); break; }
		if (add) g_members.push_back(x);
	}
	ReleaseSRWLockExclusive(&g_membersLock);
}

bool SessionHasMember(ULONGLONG xuid)
{
	AcquireSRWLockShared(&g_membersLock);
	bool found = false;
	for (ULONGLONG m : g_members) found = found || m == xuid;
	ReleaseSRWLockShared(&g_membersLock);
	return found;
}

// #5326
XAPI(DWORD) XSessionJoinRemote(HANDLE hSession, DWORD dwXuidCount, CONST XUID* pXuids, CONST BOOL* pfPrivateSlots, PXOVERLAPPED ov)
{
	Log("XSessionJoinRemote(%p, xuids %lu [%s], private [%s], %s)", hSession, dwXuidCount, StrXuids(pXuids, dwXuidCount).c_str(),
		StrDwords((const DWORD*)pfPrivateSlots, dwXuidCount).c_str(), StrOv(ov).c_str());
	MembersChange(pXuids, dwXuidCount, true);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5327
XAPI(DWORD) XSessionJoinLocal(HANDLE hSession, DWORD dwUserCount, CONST DWORD* pdwUserIndexes, CONST BOOL* pfPrivateSlots, PXOVERLAPPED ov)
{
	Log("XSessionJoinLocal(%p, users %lu [%s], private [%s], %s)", hSession, dwUserCount, StrDwords(pdwUserIndexes, dwUserCount).c_str(),
		StrDwords((const DWORD*)pfPrivateSlots, dwUserCount).c_str(), StrOv(ov).c_str());
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5329
XAPI(DWORD) XSessionFlushStats(HANDLE hSession, PXOVERLAPPED ov)
{
	Log("XSessionFlushStats(%p, %s)", hSession, StrOv(ov).c_str());
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5330
XAPI(DWORD) XSessionDelete(HANDLE hSession, PXOVERLAPPED ov)
{
	Log("XSessionDelete(%p, %s)", hSession, StrOv(ov).c_str());
	MembersChange(nullptr, 0, false); // a deleted session has nobody in it
	if (hSession && hSession == g_hostSession) {
		g_hostSession = nullptr;
		CoopSetSession(false, nullptr, nullptr, 0, 0, 0);
	}
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5332
XAPI(DWORD) XSessionEnd(HANDLE hSession, PXOVERLAPPED ov)
{
	Log("XSessionEnd(%p, %s)", hSession, StrOv(ov).c_str());
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5336
XAPI(DWORD) XSessionLeaveRemote(HANDLE hSession, DWORD dwXuidCount, CONST XUID* pXuids, PXOVERLAPPED ov)
{
	Log("XSessionLeaveRemote(%p, xuids %lu [%s], %s)", hSession, dwXuidCount, StrXuids(pXuids, dwXuidCount).c_str(), StrOv(ov).c_str());
	MembersChange(pXuids, dwXuidCount, false);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// Reads one search property (an XUSER_PROPERTY array) as a 64-bit value.
static bool SearchValue(const VOID* pProps, DWORD count, DWORD id, ULONGLONG* out)
{
	for (DWORD i = 0; pProps && i < count && i < 32; i++) {
		XUSER_PROPERTY p;
		if (!SafeRead((const XUSER_PROPERTY*)pProps + i, &p, sizeof(p))) return false;
		if (p.dwPropertyId != id) continue;
		*out = (id >> 28) == XUSER_DATA_TYPE_INT64 ? (ULONGLONG)p.value.i64Data : (ULONGLONG)(DWORD)p.value.nData;
		return true;
	}
	return false;
}

static bool PeerValue(const CoopPeer& p, DWORD id, ULONGLONG* out)
{
	for (auto& v : p.values) if (v.first == id) { *out = v.second; return true; }
	return false;
}

// Procedure 3 asks for one player's session (property 20000011 = xuid). Procedure 1 asks
// for strangers in the same region (1000000A); the position limits it also sends are not
// applied here, the game sorts out who is near.
static DWORD CoopSearch(const char* name, DWORD dwNumResults, const VOID* pProps, DWORD cProps, DWORD* pcb, PXSESSION_SEARCHRESULT_HEADER out, PXOVERLAPPED ov)
{
	ULONGLONG xuid = 0, region = 0;
	bool byXuid = SearchValue(pProps, cProps, 0x20000011, &xuid);
	bool byRegion = SearchValue(pProps, cProps, 0x1000000A, &region);
	std::vector<CoopPeer> found;
	for (auto& p : CoopPeers()) {
		if (!p.hasSession) continue;
		ULONGLONG v = 0;
		if (byXuid) { if (p.xuid != xuid) continue; }
		else if (byRegion) { if (!PeerValue(p, 0x1000000A, &v) || (DWORD)v != (DWORD)region) continue; }
		found.push_back(p);
	}
	return CoopSearchResults(name, found, dwNumResults, pcb, out, ov);
}

static DWORD EmptySearch(const char* name, DWORD* pcbResultsBuffer, PXSESSION_SEARCHRESULT_HEADER pSearchResults, PXOVERLAPPED ov)
{
	if (!pcbResultsBuffer) {
		Log("  %s -> ERROR_INVALID_PARAMETER (no size pointer)", name);
		return ERROR_INVALID_PARAMETER;
	}
	if (!pSearchResults || *pcbResultsBuffer < sizeof(XSESSION_SEARCHRESULT_HEADER)) {
		Log("  %s -> ERROR_INSUFFICIENT_BUFFER, need %u bytes (size query)", name, (unsigned)sizeof(XSESSION_SEARCHRESULT_HEADER));
		*pcbResultsBuffer = sizeof(XSESSION_SEARCHRESULT_HEADER);
		return ERROR_INSUFFICIENT_BUFFER;
	}
	pSearchResults->dwSearchResults = 0;
	pSearchResults->pResults = nullptr;
	Log("  %s -> 0 sessions", name);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5319
XAPI(DWORD) XSessionSearchEx(DWORD dwProcedureIndex, DWORD dwUserIndex, DWORD dwNumResults, DWORD dwNumUsers, WORD wNumProperties, WORD wNumContexts, VOID* pSearchProperties, VOID* pSearchContexts, DWORD* pcbResultsBuffer, PXSESSION_SEARCHRESULT_HEADER pSearchResults, PXOVERLAPPED ov)
{
	Log("XSessionSearchEx(procedure %lu, user %lu, max results %lu, users %lu, properties %u, contexts %u, cb %lu, results %p, %s)",
		dwProcedureIndex, dwUserIndex, dwNumResults, dwNumUsers, wNumProperties, wNumContexts, pcbResultsBuffer ? *pcbResultsBuffer : 0, pSearchResults, StrOv(ov).c_str());
	LogProperties("property", pSearchProperties, wNumProperties);
	LogContexts("context", pSearchContexts, wNumContexts);
	if (CoopEnabled()) return CoopSearch("XSessionSearchEx", dwNumResults, pSearchProperties, wNumProperties, pcbResultsBuffer, pSearchResults, ov);
	return EmptySearch("XSessionSearchEx", pcbResultsBuffer, pSearchResults, ov);
}

// #5320
XAPI(DWORD) XSessionSearchByID(XNKID sessionID, DWORD dwUserIndex, DWORD* pcbResultsBuffer, PXSESSION_SEARCHRESULT_HEADER pSearchResults, PXOVERLAPPED ov)
{
	Log("XSessionSearchByID(XNKID %s, user %lu, cb %lu, results %p, %s)", StrXnkid(&sessionID).c_str(), dwUserIndex,
		pcbResultsBuffer ? *pcbResultsBuffer : 0, pSearchResults, StrOv(ov).c_str());
	if (CoopEnabled()) {
		std::vector<CoopPeer> found;
		for (auto& p : CoopPeers())
			if (p.hasSession && !memcmp(&p.id, &sessionID, sizeof(XNKID))) found.push_back(p);
		return CoopSearchResults("XSessionSearchByID", found, 1, pcbResultsBuffer, pSearchResults, ov);
	}
	return EmptySearch("XSessionSearchByID", pcbResultsBuffer, pSearchResults, ov);
}

// #5321
XAPI(DWORD) XSessionSearch(DWORD dwProcedureIndex, DWORD dwUserIndex, DWORD dwNumResults, WORD wNumProperties, WORD wNumContexts, VOID* pSearchProperties, VOID* pSearchContexts, DWORD* pcbResultsBuffer, PXSESSION_SEARCHRESULT_HEADER pSearchResults, PXOVERLAPPED ov)
{
	Log("XSessionSearch(procedure %lu, user %lu, max results %lu, properties %u, contexts %u, cb %lu, results %p, %s)",
		dwProcedureIndex, dwUserIndex, dwNumResults, wNumProperties, wNumContexts, pcbResultsBuffer ? *pcbResultsBuffer : 0, pSearchResults, StrOv(ov).c_str());
	LogProperties("property", pSearchProperties, wNumProperties);
	LogContexts("context", pSearchContexts, wNumContexts);
	if (CoopEnabled()) return CoopSearch("XSessionSearch", dwNumResults, pSearchProperties, wNumProperties, pcbResultsBuffer, pSearchResults, ov);
	return EmptySearch("XSessionSearch", pcbResultsBuffer, pSearchResults, ov);
}

// #5315
XAPI(DWORD) XInviteGetAcceptedInfo(DWORD dwUserIndex, XINVITE_INFO* pInfo)
{
	DWORD r = OverlayAcceptedInfo(pInfo);
	if (r != ERROR_SUCCESS) {
		Log("XInviteGetAcceptedInfo(user %lu, out %p) -> ERROR_FUNCTION_FAILED (no accepted invite)", dwUserIndex, pInfo);
		return r;
	}
	Log("XInviteGetAcceptedInfo(user %lu) -> inviter %016llx, %s", dwUserIndex, pInfo ? pInfo->xuidInviter : 0, pInfo && pInfo->fFromGameInvite ? "game invite" : "join");
	if (pInfo) LogSessionInfo("  invite", &pInfo->hostInfo);
	return ERROR_SUCCESS;
}

// ---- online storage ------------------------------------------------------------------
static DWORD BuildPath(LPCWSTR item, WCHAR* out, DWORD* pcch)
{
	if (!out || !pcch) return ERROR_INVALID_PARAMETER;
	std::wstring p = L"f3l://storage/";
	p += item ? item : L"";
	if (*pcch < p.size() + 1) {
		Log("  -> ERROR_INSUFFICIENT_BUFFER (have %lu, need %u characters)", *pcch, (unsigned)p.size() + 1);
		*pcch = (DWORD)p.size() + 1;
		return ERROR_INSUFFICIENT_BUFFER;
	}
	wcscpy(out, p.c_str());
	*pcch = (DWORD)p.size() + 1;
	Log("  -> '%ls'", out);
	return ERROR_SUCCESS;
}

// #5344
XAPI(DWORD) XStorageBuildServerPath(DWORD dwUserIndex, DWORD StorageFacility, CONST VOID* pvInfo, DWORD dwInfoSize, LPCWSTR lpwszItemName, WCHAR* pwszServerPath, DWORD* pdwServerPathLength)
{
	Log("XStorageBuildServerPath(user %lu, facility %lu, info %lu bytes [%s], item '%ls', out %p, cch %lu)", dwUserIndex, StorageFacility, dwInfoSize,
		pvInfo ? Hex(pvInfo, dwInfoSize, 32).c_str() : "", lpwszItemName ? lpwszItemName : L"", pwszServerPath, pdwServerPathLength ? *pdwServerPathLength : 0);
	return BuildPath(lpwszItemName, pwszServerPath, pdwServerPathLength);
}

// #5309
XAPI(DWORD) XStorageBuildServerPathByXuid(XUID xuid, DWORD StorageFacility, CONST VOID* pvInfo, DWORD dwInfoSize, LPCWSTR lpwszItemName, WCHAR* pwszServerPath, DWORD* pdwServerPathLength)
{
	Log("XStorageBuildServerPathByXuid(xuid %016llx, facility %lu, info %lu bytes [%s], item '%ls', out %p, cch %lu)", xuid, StorageFacility, dwInfoSize,
		pvInfo ? Hex(pvInfo, dwInfoSize, 32).c_str() : "", lpwszItemName ? lpwszItemName : L"", pwszServerPath, pdwServerPathLength ? *pdwServerPathLength : 0);
	return BuildPath(lpwszItemName, pwszServerPath, pdwServerPathLength);
}

// #5305
XAPI(DWORD) XStorageUploadFromMemory(DWORD dwUserIndex, CONST WCHAR* wszServerPath, DWORD dwBufferSize, CONST BYTE* pbBuffer, PXOVERLAPPED ov)
{
	Log("XStorageUploadFromMemory(user %lu, '%ls', %lu bytes, %s) -> accepted, not stored", dwUserIndex, wszServerPath ? wszServerPath : L"", dwBufferSize, StrOv(ov).c_str());
	Log("  data: %s", Hex(pbBuffer, dwBufferSize, 96).c_str());
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5345
XAPI(DWORD) XStorageDownloadToMemory(DWORD dwUserIndex, CONST WCHAR* wszServerPath, DWORD dwBufferSize, BYTE* pbBuffer, DWORD cbResults, VOID* pResults, PXOVERLAPPED ov)
{
	Log("XStorageDownloadToMemory(user %lu, '%ls', buffer %lu bytes, results %lu bytes, %s) -> ERROR_FILE_NOT_FOUND", dwUserIndex,
		wszServerPath ? wszServerPath : L"", dwBufferSize, cbResults, StrOv(ov).c_str());
	if (pResults && cbResults) memset(pResults, 0, cbResults);
	return Complete(ov, ERROR_FILE_NOT_FOUND, 0);
}

// #5306
XAPI(DWORD) XStorageEnumerate(DWORD dwUserIndex, CONST WCHAR* wszServerPath, DWORD dwStartingIndex, DWORD dwMaxResultsToReturn, DWORD cbResults, VOID* pResults, PXOVERLAPPED ov)
{
	Log("XStorageEnumerate(user %lu, '%ls', start %lu, max %lu, results %lu bytes, %s) -> empty", dwUserIndex, wszServerPath ? wszServerPath : L"",
		dwStartingIndex, dwMaxResultsToReturn, cbResults, StrOv(ov).c_str());
	if (pResults && cbResults) memset(pResults, 0, cbResults);
	return Complete(ov, ERROR_SUCCESS, 0);
}
