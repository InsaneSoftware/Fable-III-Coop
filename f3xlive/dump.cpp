// Formatting helpers for the co-op research log: hex dumps, addresses, keys, properties,
// contexts and session structures. Every read of game memory goes through SafeRead, so a
// bad pointer from the game ends up as "<unreadable>" in the log instead of a crash.
#include "common.h"

bool SafeRead(const void* p, void* out, size_t n)
{
	if (!p) return false;
	__try {
		memcpy(out, p, n);
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return false;
	}
}

std::string Hex(const void* p, size_t n, size_t max)
{
	if (!p) return "<null>";
	size_t show = n < max ? n : max;
	std::vector<BYTE> buf(show ? show : 1);
	if (show && !SafeRead(p, buf.data(), show)) return "<unreadable>";
	std::string s;
	char t[4];
	for (size_t i = 0; i < show; i++) {
		sprintf(t, "%02x", buf[i]);
		s += t;
		if ((i & 3) == 3 && i + 1 < show) s += ' ';
	}
	if (n > show) s += "...";
	return s;
}

static std::string Ip(IN_ADDR a)
{
	char t[32];
	const BYTE* b = (const BYTE*)&a;
	sprintf(t, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
	return t;
}

std::string StrInAddr(IN_ADDR a) { return Ip(a); }

std::string StrSockAddr(const struct sockaddr* sa, int len)
{
	sockaddr_in in;
	if (!sa) return "<null>";
	if (len < (int)sizeof(in) || !SafeRead(sa, &in, sizeof(in))) return "<bad sockaddr>";
	char t[64];
	sprintf(t, "%s:%u", Ip(in.sin_addr).c_str(), ntohs(in.sin_port));
	if (in.sin_family != AF_INET) {
		char f[24];
		sprintf(f, " (family %d)", in.sin_family);
		return std::string(t) + f;
	}
	return t;
}

std::string StrXnAddr(const XNADDR* p)
{
	XNADDR a;
	if (!p) return "<null>";
	if (!SafeRead(p, &a, sizeof(a))) return "<unreadable>";
	char t[64];
	sprintf(t, ":%u", ntohs(a.wPortOnline));
	return "{ina " + Ip(a.ina) + " online " + Ip(a.inaOnline) + t + " enet " + Hex(a.abEnet, 6, 6) + " abOnline " + Hex(a.abOnline, 20, 20) + "}";
}

std::string StrXnkid(const XNKID* p) { return p ? Hex(p, 8, 8) : "<null>"; }
std::string StrXnkey(const XNKEY* p) { return p ? Hex(p, 16, 16) : "<null>"; }

std::string StrSessionFlags(DWORD f)
{
	static const struct { DWORD bit; const char* name; } names[] = {
		{ 0x001, "HOST" }, { 0x002, "PRESENCE" }, { 0x004, "STATS" }, { 0x008, "MATCHMAKING" },
		{ 0x010, "ARBITRATION" }, { 0x020, "PEER_NETWORK" }, { 0x080, "SOCIAL_MATCHMAKING" },
		{ 0x100, "INVITES_DISABLED" }, { 0x200, "JOIN_VIA_PRESENCE_DISABLED" },
		{ 0x400, "JOIN_IN_PROGRESS_DISABLED" }, { 0x800, "JOIN_VIA_PRESENCE_FRIENDS_ONLY" },
	};
	char t[16];
	sprintf(t, "%08lx", f);
	std::string s = t;
	const char* sep = " [";
	for (auto& n : names) if (f & n.bit) { s += sep; s += n.name; sep = "|"; }
	if (sep[0] == '|') s += "]";
	return s;
}

static std::string DataValue(const XUSER_DATA& d)
{
	char t[96];
	switch (d.type) {
	case XUSER_DATA_TYPE_CONTEXT: sprintf(t, "context %lu", (DWORD)d.nData); return t;
	case XUSER_DATA_TYPE_INT32: sprintf(t, "int32 %ld (0x%08lx)", d.nData, (DWORD)d.nData); return t;
	case XUSER_DATA_TYPE_INT64: sprintf(t, "int64 %lld (0x%016llx)", d.i64Data, (ULONGLONG)d.i64Data); return t;
	case XUSER_DATA_TYPE_DOUBLE: sprintf(t, "double %g", d.dblData); return t;
	case XUSER_DATA_TYPE_FLOAT: sprintf(t, "float %g", d.fData); return t;
	case XUSER_DATA_TYPE_DATETIME: sprintf(t, "datetime %08lx%08lx", d.ftData.dwHighDateTime, d.ftData.dwLowDateTime); return t;
	case XUSER_DATA_TYPE_UNICODE: {
		sprintf(t, "unicode cb %lu ", d.string.cbData);
		wchar_t w[65] = {};
		DWORD cb = d.string.cbData < 128 ? d.string.cbData : 128;
		if (!d.string.pwszData || !SafeRead(d.string.pwszData, w, cb)) return std::string(t) + "<unreadable>";
		char a[65] = {};
		for (int i = 0; i < 64 && w[i]; i++) a[i] = w[i] < 0x7f && w[i] >= 0x20 ? (char)w[i] : '?';
		return std::string(t) + "'" + a + "'";
	}
	case XUSER_DATA_TYPE_BINARY:
		sprintf(t, "binary cb %lu ", d.binary.cbData);
		return std::string(t) + Hex(d.binary.pbData, d.binary.cbData, 64);
	case XUSER_DATA_TYPE_NULL: return "null";
	}
	sprintf(t, "type %u raw ", d.type);
	return std::string(t) + Hex(&d, sizeof(d), sizeof(d));
}

void LogProperties(const char* label, const void* pProps, DWORD count)
{
	if (!count) return;
	if (!pProps) { Log("  %s: %lu properties, pointer is null", label, count); return; }
	for (DWORD i = 0; i < count && i < 64; i++) {
		XUSER_PROPERTY p;
		if (!SafeRead((const XUSER_PROPERTY*)pProps + i, &p, sizeof(p))) { Log("  %s[%lu]: <unreadable>", label, i); return; }
		Log("  %s[%lu]: id %08lx = %s", label, i, p.dwPropertyId, DataValue(p.value).c_str());
	}
}

void LogContexts(const char* label, const void* pContexts, DWORD count)
{
	if (!count) return;
	if (!pContexts) { Log("  %s: %lu contexts, pointer is null", label, count); return; }
	for (DWORD i = 0; i < count && i < 64; i++) {
		XUSER_CONTEXT c;
		if (!SafeRead((const XUSER_CONTEXT*)pContexts + i, &c, sizeof(c))) { Log("  %s[%lu]: <unreadable>", label, i); return; }
		Log("  %s[%lu]: id %08lx = %lu", label, i, c.dwContextId, c.dwValue);
	}
}

void LogSessionInfo(const char* label, const XSESSION_INFO* p)
{
	XSESSION_INFO s;
	if (!p) { Log("  %s: <null>", label); return; }
	if (!SafeRead(p, &s, sizeof(s))) { Log("  %s: <unreadable>", label); return; }
	Log("  %s: XNKID %s  XNKEY %s", label, StrXnkid(&s.sessionID).c_str(), StrXnkey(&s.keyExchangeKey).c_str());
	Log("  %s: host XNADDR %s", label, StrXnAddr(&s.hostAddress).c_str());
}

std::string StrXuids(const XUID* p, DWORD count)
{
	if (!p) return "<null>";
	std::string s;
	for (DWORD i = 0; i < count && i < 16; i++) {
		XUID x;
		if (!SafeRead(p + i, &x, sizeof(x))) return s + "<unreadable>";
		char t[24];
		sprintf(t, "%s%016llx", i ? " " : "", x);
		s += t;
	}
	if (count > 16) s += " ...";
	return s;
}

std::string StrDwords(const DWORD* p, DWORD count)
{
	if (!p) return "<null>";
	std::string s;
	for (DWORD i = 0; i < count && i < 16; i++) {
		DWORD x;
		if (!SafeRead(p + i, &x, sizeof(x))) return s + "<unreadable>";
		char t[16];
		sprintf(t, "%s%lu", i ? " " : "", x);
		s += t;
	}
	return s;
}

std::string StrOv(PXOVERLAPPED ov)
{
	if (!ov) return "ov null (synchronous)";
	XOVERLAPPED o;
	if (!SafeRead(ov, &o, sizeof(o))) return "ov <unreadable>";
	char t[96];
	sprintf(t, "ov %p (event %p, routine %p)", ov, o.hEvent, o.pCompletionRoutine);
	return t;
}
