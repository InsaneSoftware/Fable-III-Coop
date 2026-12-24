// The local player: sign-in state, profile settings (saved to disk), achievements, stats.
#include "common.h"

LocalUser g_user = { "Player", 0, false };
static bool g_userReady = false;

std::wstring ProfileDir()
{
	std::wstring dir = HomeDir() + L"profile";
	CreateDirectoryW(dir.c_str(), nullptr);
	wchar_t name[XUSER_NAME_SIZE] = {};
	for (int i = 0; i < XUSER_NAME_SIZE - 1 && g_user.name[i]; i++) name[i] = (wchar_t)g_user.name[i];
	dir += L"\\";
	dir += name;
	CreateDirectoryW(dir.c_str(), nullptr);
	return dir + L"\\";
}

// ---- starter save --------------------------------------------------------------------
// Save file layout (found by disassembly, Fable3.exe 0x749830 and 0x404260): body, then a
// protected 4-byte checksum of the body (our 12-byte "F3PD" header + the value), then a
// dword holding the size of that protected block (16). The checksum is CRC-32 with the
// usual table but start value 0 and no final inversion.
static DWORD SaveCrc(const BYTE* p, size_t n)
{
	DWORD c = 0;
	for (size_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
	}
	return c;
}

static bool ReadWhole(const std::wstring& path, std::vector<BYTE>& out)
{
	FILE* f = _wfopen(path.c_str(), L"rb");
	if (!f) return false;
	BYTE buf[4096];
	size_t n;
	out.clear();
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
	fclose(f);
	return true;
}

static bool WriteSaveFile(const std::wstring& path, const std::vector<BYTE>& body)
{
	std::vector<BYTE> out = body;
	DWORD tail[5] = { 0x44503346 /* F3PD */, 1, 4, SaveCrc(body.data(), body.size()), 16 };
	out.insert(out.end(), (BYTE*)tail, (BYTE*)tail + sizeof(tail));
	FILE* f = _wfopen(path.c_str(), L"wb");
	if (!f) return false;
	bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
	fclose(f);
	return ok;
}

// Replaces the number inside <tag type="uint">...</tag>.
static bool SetXmlUint(std::string& xml, const char* tag, DWORD value)
{
	std::string open = std::string("<") + tag + " type=\"uint\">";
	size_t a = xml.find(open);
	if (a == std::string::npos) return false;
	a += open.size();
	size_t b = xml.find('<', a);
	if (b == std::string::npos) return false;
	char num[16];
	sprintf(num, "%lu", value);
	xml.replace(a, b - a, num);
	return true;
}

// A save names its owner: *_chaptersave.bin is XML with <PlayerID> (u64_upper = low half of
// the xuid, u64_lower = high half; the game's own naming). With another player's id the game
// says "Your last save game is corrupted". So a copied save gets the new player's id, a new
// checksum, and *_checksumsave.bin (the total size of the other save files) is redone.
static void AdoptSave(const std::wstring& dir)
{
	WIN32_FIND_DATAW fd;
	HANDLE find = FindFirstFileW((dir + L"\\*_chaptersave.bin").c_str(), &fd);
	if (find == INVALID_HANDLE_VALUE) return;
	std::vector<std::wstring> chapters;
	do chapters.push_back(fd.cFileName); while (FindNextFileW(find, &fd));
	FindClose(find);
	for (auto& name : chapters) {
		std::wstring path = dir + L"\\" + name;
		std::vector<BYTE> d;
		if (!ReadWhole(path, d) || d.size() < 4 + 20) continue;
		DWORD len = 0;
		memcpy(&len, d.data(), 4);
		if (len > d.size() - 4 - 20) { Log("Starter save: %ls has an unexpected layout, left as it is", name.c_str()); continue; }
		std::string xml((const char*)d.data() + 4, len);
		if (!SetXmlUint(xml, "u64_upper", (DWORD)g_user.xuid) || !SetXmlUint(xml, "u64_lower", (DWORD)(g_user.xuid >> 32))) {
			Log("Starter save: no PlayerID in %ls, left as it is", name.c_str());
			continue;
		}
		std::vector<BYTE> body(4 + xml.size());
		DWORD newLen = (DWORD)xml.size();
		memcpy(body.data(), &newLen, 4);
		memcpy(body.data() + 4, xml.data(), xml.size());
		bool ok = WriteSaveFile(path, body);
		// The checksum file of this save set: same prefix, total size of its other files.
		std::wstring prefix = name.substr(0, name.size() - wcslen(L"chaptersave.bin"));
		ULONGLONG total = 0;
		HANDLE all = FindFirstFileW((dir + L"\\" + prefix + L"*.bin").c_str(), &fd);
		if (all != INVALID_HANDLE_VALUE) {
			do {
				if (wcsstr(fd.cFileName, L"checksumsave.bin")) continue;
				total += fd.nFileSizeLow;
			} while (FindNextFileW(all, &fd));
			FindClose(all);
		}
		std::vector<BYTE> sum(4);
		DWORD t = (DWORD)total;
		memcpy(sum.data(), &t, 4);
		ok = WriteSaveFile(dir + L"\\" + prefix + L"checksumsave.bin", sum) && ok;
		Log("Starter save: %ls now belongs to %016llx (%s), total size %lu", name.c_str(), g_user.xuid, ok ? "written" : "WRITE FAILED", t);
	}
}

// With F3L_STARTER_SAVE=1 (a launcher option) a player without saves gets a copy of
// my_new_launcher\starter-save, a save in which co-op is already unlocked. Existing saves are
// never touched: nothing is copied when the player's folder already holds a save file, and a
// file that is already there is kept.
static void StarterSave()
{
	char on[8] = {};
	if (GetEnvironmentVariableA("F3L_STARTER_SAVE", on, sizeof(on)) == 0 || on[0] != '1') return;
	// The save belongs together with the game's two profile records (title settings 63E83FFF
	// and 63E83FFE): with a fresh profile the game reports the copied save as corrupted.
	for (const wchar_t* name : { L"setting_63E83FFF.bin", L"setting_63E83FFE.bin" }) {
		std::wstring src = HomeDir() + L"starter-save\\profile\\" + name;
		std::wstring dst = ProfileDir() + name;
		if (CopyFileW(src.c_str(), dst.c_str(), TRUE)) Log("Starter save: copied profile record %ls", name);
	}
	std::wstring from = HomeDir() + L"starter-save\\";
	WIN32_FIND_DATAW fd;
	HANDLE find = FindFirstFileW((from + L"*.bin").c_str(), &fd);
	if (find == INVALID_HANDLE_VALUE) return;
	wchar_t profile[MAX_PATH] = {};
	DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) { FindClose(find); return; }
	std::wstring dir = profile;
	const wchar_t* parts[] = { L"\\Saved Games", L"\\Lionhead Studios", L"\\Fable 3" };
	for (const wchar_t* part : parts) {
		dir += part;
		CreateDirectoryW(dir.c_str(), nullptr);
	}
	wchar_t id[20];
	swprintf(id, 20, L"\\%016llX", g_user.xuid);
	dir += id;
	CreateDirectoryW(dir.c_str(), nullptr);
	WIN32_FIND_DATAW have;
	HANDLE existing = FindFirstFileW((dir + L"\\*.bin").c_str(), &have);
	if (existing != INVALID_HANDLE_VALUE) {
		// This player already has a save.
		FindClose(existing);
		FindClose(find);
		return;
	}
	int copied = 0;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		if (CopyFileW((from + fd.cFileName).c_str(), (dir + L"\\" + fd.cFileName).c_str(), TRUE)) copied++;
	} while (FindNextFileW(find, &fd));
	FindClose(find);
	Log("Starter save: new player, copied %d file(s) to %ls", copied, dir.c_str());
	if (copied) AdoptSave(dir);
}

void UserInit()
{
	if (g_userReady) return;
	g_userReady = true;
	// The launcher passes the player name and mode through the environment.
	char name[64] = {};
	DWORD n = GetEnvironmentVariableA("F3L_PLAYER", name, sizeof(name));
	if (n == 0 || n >= sizeof(name)) strcpy(name, "Player");
	int o = 0;
	for (int i = 0; name[i] && o < XUSER_NAME_SIZE - 1; i++) {
		char c = name[i];
		bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
		if (ok) g_user.name[o++] = c;
	}
	g_user.name[o] = 0;
	if (!o) strcpy(g_user.name, "Player");
	char live[8] = {};
	g_user.live = GetEnvironmentVariableA("F3L_LIVE", live, sizeof(live)) > 0 && live[0] == '1';
	// A stable id from the name, so saves belong to the same player on every start.
	DWORD hash = 2166136261u;
	for (const char* p = g_user.name; *p; p++) hash = (hash ^ (BYTE)*p) * 16777619u;
	// The game names its save folder after the xuid, so the xuid must be the same in local
	// and LIVE mode or the player's saves disappear when the mode is switched. 0xE... is the
	// "offline" range; nothing seen so far in the game checks the range.
	g_user.xuid = 0xE000000000000000ull | hash;
	Log("Local user '%s' xuid %016llx (%s)", g_user.name, g_user.xuid, g_user.live ? "live" : "local");
	StarterSave();
	CoopStart();
}

static bool ValidUser(DWORD idx)
{
	UserInit();
	return idx == 0;
}

// #5262
XAPI(DWORD) XUserGetSigninState(DWORD dwUserIndex)
{
	DWORD state = ValidUser(dwUserIndex) ? (g_user.live ? eXUserSigninState_SignedInToLive : eXUserSigninState_SignedInLocally) : eXUserSigninState_NotSignedIn;
	LOG_GATED("XUserGetSigninState(%lu) -> %lu", dwUserIndex, state);
	return state;
}

// #5263
XAPI(DWORD) XUserGetName(DWORD dwUserIndex, LPSTR szUserName, DWORD cchUserName)
{
	LOG_GATED("XUserGetName(%lu, cch %lu)", dwUserIndex, cchUserName);
	if (!szUserName || !cchUserName) return ERROR_INVALID_PARAMETER;
	if (!ValidUser(dwUserIndex)) return ERROR_NOT_LOGGED_ON;
	strncpy(szUserName, g_user.name, cchUserName);
	szUserName[cchUserName - 1] = 0;
	return ERROR_SUCCESS;
}

// #5267
XAPI(DWORD) XUserGetSigninInfo(DWORD dwUserIndex, DWORD dwFlags, PXUSER_SIGNIN_INFO pInfo)
{
	LOG_GATED("XUserGetSigninInfo(%lu, flags %lu)", dwUserIndex, dwFlags);
	if (!pInfo) return ERROR_INVALID_PARAMETER;
	memset(pInfo, 0, sizeof(*pInfo));
	if (!ValidUser(dwUserIndex)) return ERROR_NO_SUCH_USER;
	pInfo->xuid = g_user.xuid;
	pInfo->dwInfoFlags = g_user.live ? XUSER_INFO_FLAG_LIVE_ENABLED : 0;
	pInfo->UserSigninState = g_user.live ? eXUserSigninState_SignedInToLive : eXUserSigninState_SignedInLocally;
	strcpy(pInfo->szUserName, g_user.name);
	return ERROR_SUCCESS;
}

// #5264
XAPI(DWORD) XUserAreUsersFriends(DWORD dwUserIndex, PXUID pXuids, DWORD dwXuidCount, PBOOL pfResult, PXOVERLAPPED ov)
{
	Log("XUserAreUsersFriends(user %lu, xuids %lu [%s], %s) -> FALSE", dwUserIndex, dwXuidCount, StrXuids(pXuids, dwXuidCount).c_str(), StrOv(ov).c_str());
	if (pfResult) *pfResult = FALSE;
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5265
XAPI(DWORD) XUserCheckPrivilege(DWORD dwUserIndex, DWORD PrivilegeType, PBOOL pfResult)
{
	LOG_GATED("XUserCheckPrivilege(user %lu, type %lu%s) -> %s", dwUserIndex, PrivilegeType,
		PrivilegeType == 254 ? " MULTIPLAYER_SESSIONS" : PrivilegeType == 252 ? " COMMUNICATIONS" : PrivilegeType == 244 ? " PRESENCE" : "",
		dwUserIndex == 0 ? "allowed" : "not logged on");
	if (!pfResult) return ERROR_INVALID_PARAMETER;
	*pfResult = FALSE;
	if (!ValidUser(dwUserIndex)) return ERROR_NOT_LOGGED_ON;
	*pfResult = TRUE;
	return ERROR_SUCCESS;
}

// #5276
XAPI(VOID) XUserSetProperty(DWORD dwUserIndex, DWORD dwPropertyId, DWORD cbValue, CONST VOID* pvValue)
{
	// Logged whenever the value changes (the game repeats the same values about once a second).
	static CRITICAL_SECTION lock;
	static bool ready = false;
	static std::map<DWORD, std::string> last;
	if (!ready) { InitializeCriticalSection(&lock); ready = true; }
	std::string v = Hex(pvValue, cbValue, 64);
	if (dwUserIndex == 0) CoopSetValue(dwPropertyId, pvValue, cbValue);
	EnterCriticalSection(&lock);
	bool changed = last[dwPropertyId] != v;
	if (changed) last[dwPropertyId] = v;
	LeaveCriticalSection(&lock);
	if (changed) Log("XUserSetProperty(user %lu, id %08lx, cb %lu) = %s", dwUserIndex, dwPropertyId, cbValue, v.c_str());
}

// #5277
XAPI(VOID) XUserSetContext(DWORD dwUserIndex, DWORD dwContextId, DWORD dwContextValue)
{
	// Logged whenever the value changes (the game repeats the same values about once a second).
	static CRITICAL_SECTION lock;
	static bool ready = false;
	static std::map<DWORD, DWORD> last;
	if (!ready) { InitializeCriticalSection(&lock); ready = true; }
	if (dwUserIndex == 0) CoopSetValue(dwContextId, &dwContextValue, 4);
	EnterCriticalSection(&lock);
	auto it = last.find(dwContextId);
	bool changed = it == last.end() || it->second != dwContextValue;
	last[dwContextId] = dwContextValue;
	LeaveCriticalSection(&lock);
	if (changed) Log("XUserSetContext(user %lu, id %08lx, value %lu)", dwUserIndex, dwContextId, dwContextValue);
}

// #5314
XAPI(DWORD) XUserMuteListQuery(DWORD dwUserIndex, XUID XuidRemoteTalker, BOOL* pfOnMuteList)
{
	if (pfOnMuteList) *pfOnMuteList = FALSE;
	LOG_GATED("XUserMuteListQuery(user %lu, xuid %016llx) -> not muted", dwUserIndex, XuidRemoteTalker);
	return ERROR_SUCCESS;
}

// ---- achievements, stats, friends ----------------------------------------------------
// #5278
XAPI(DWORD) XUserWriteAchievements(DWORD dwNumAchievements, CONST XUSER_ACHIEVEMENT* pAchievements, PXOVERLAPPED ov)
{
	for (DWORD i = 0; pAchievements && i < dwNumAchievements; i++)
		Log("XUserWriteAchievements: user %lu achievement %lu", pAchievements[i].dwUserIndex, pAchievements[i].dwAchievementId);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5280
XAPI(DWORD) XUserCreateAchievementEnumerator(DWORD dwTitleId, DWORD dwUserIndex, XUID xuid, DWORD dwDetailFlags, DWORD dwStartingIndex, DWORD cItem, PDWORD pcbBuffer, PHANDLE phEnum)
{
	Log("XUserCreateAchievementEnumerator(title %08lx, start %lu, count %lu)", dwTitleId, dwStartingIndex, cItem);
	if (!phEnum) return ERROR_INVALID_PARAMETER;
	if (pcbBuffer) *pcbBuffer = cItem * (DWORD)XACHIEVEMENT_SIZE_FULL;
	*phEnum = ObjCreate(OBJ_ENUM, "achievements");
	return ERROR_SUCCESS;
}

// #5281
XAPI(DWORD) XUserReadStats(DWORD dwTitleId, DWORD dwNumXuids, CONST XUID* pXuids, DWORD dwNumStatsSpecs, CONST XUSER_STATS_SPEC* pSpecs, DWORD* pcbResults, XUSER_STATS_READ_RESULTS* pResults, PXOVERLAPPED ov)
{
	Log("XUserReadStats(title %08lx, xuids %lu [%s], specs %lu, cb %lu, results %p, %s)", dwTitleId, dwNumXuids, StrXuids(pXuids, dwNumXuids).c_str(),
		dwNumStatsSpecs, pcbResults ? *pcbResults : 0, pResults, StrOv(ov).c_str());
	for (DWORD i = 0; pSpecs && i < dwNumStatsSpecs && i < 8; i++)
		Log("  spec %lu: view %08lx, %lu columns: %s", i, pSpecs[i].dwViewId, pSpecs[i].dwNumColumnIds, Hex(pSpecs[i].rgwColumnIds, pSpecs[i].dwNumColumnIds * 2, 64).c_str());
	if (!pcbResults) return ERROR_INVALID_PARAMETER;
	DWORD need = sizeof(XUSER_STATS_READ_RESULTS) + dwNumStatsSpecs * sizeof(XUSER_STATS_VIEW);
	if (!pResults || *pcbResults < need) {
		*pcbResults = need;
		return ERROR_INSUFFICIENT_BUFFER;
	}
	memset(pResults, 0, need);
	pResults->dwNumViews = dwNumStatsSpecs;
	pResults->pViews = (PXUSER_STATS_VIEW)(pResults + 1);
	for (DWORD i = 0; i < dwNumStatsSpecs; i++) pResults->pViews[i].dwViewId = pSpecs[i].dwViewId;
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5312
XAPI(DWORD) XFriendsCreateEnumerator(DWORD dwUserIndex, DWORD dwStartingIndex, DWORD dwFriendsToReturn, DWORD* pcbBuffer, HANDLE* ph)
{
	Log("XFriendsCreateEnumerator(user %lu, start %lu, count %lu, cb out %p, handle out %p) -> %lu friend(s), %lu bytes", dwUserIndex, dwStartingIndex,
		dwFriendsToReturn, pcbBuffer, ph, CoopFriendCount(), dwFriendsToReturn * 512);
	if (!ph) return ERROR_INVALID_PARAMETER;
	if (pcbBuffer) *pcbBuffer = dwFriendsToReturn * 512;
	*ph = ObjCreate(OBJ_ENUM, "friends");
	return ERROR_SUCCESS;
}

// #5273
XAPI(DWORD) XUserReadGamerPictureByKey(CONST XUSER_DATA* pGamercardPictureKey, BOOL fSmall, PBYTE pbTextureBuffer, DWORD dwPitch, DWORD dwHeight, PXOVERLAPPED ov)
{
	Log("XUserReadGamerPictureByKey(key %s, small %d, pitch %lu, height %lu, %s)", Hex(pGamercardPictureKey, sizeof(XUSER_DATA), 16).c_str(), fSmall, dwPitch, dwHeight, StrOv(ov).c_str());
	if (pbTextureBuffer) memset(pbTextureBuffer, 0, dwPitch * dwHeight);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5282
XAPI(DWORD) XUserReadGamerPicture(DWORD dwUserIndex, BOOL fSmall, PBYTE pbTextureBuffer, DWORD dwPitch, DWORD dwHeight, PXOVERLAPPED ov)
{
	Log("XUserReadGamerPicture(%lu, pitch %lu, height %lu)", dwUserIndex, dwPitch, dwHeight);
	if (pbTextureBuffer) memset(pbTextureBuffer, 0, dwPitch * dwHeight);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// ---- profile settings ----------------------------------------------------------------
// A setting id encodes its type (top 4 bits), its maximum size (12 bits) and its number.
static DWORD SettingType(DWORD id) { return (id >> 28) & 0xF; }
static DWORD SettingMax(DWORD id) { return (id >> 16) & 0xFFF; }
static bool SettingIsTitle(DWORD id) { return (id & 0x3FFF) >= 0x3FFD; }
enum { XT_CONTEXT = 0, XT_INT32 = 1, XT_INT64 = 2, XT_DOUBLE = 3, XT_UNICODE = 4, XT_FLOAT = 5, XT_BINARY = 6, XT_DATETIME = 7 };

static std::wstring SettingPath(DWORD id)
{
	wchar_t name[40];
	swprintf(name, 40, L"setting_%08lX.bin", id);
	return ProfileDir() + name;
}

static bool SettingLoad(DWORD id, std::vector<BYTE>& out)
{
	FILE* f = _wfopen(SettingPath(id).c_str(), L"rb");
	if (!f) return false;
	BYTE buf[4096];
	size_t n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	out.assign(buf, buf + n);
	return true;
}

static void SettingStore(DWORD id, const void* data, DWORD len)
{
	FILE* f = _wfopen(SettingPath(id).c_str(), L"wb");
	if (!f) {
		Log("  could not write setting %08lx", id);
		return;
	}
	fwrite(data, 1, len, f);
	fclose(f);
}

static DWORD ReadSettings(bool byXuid, DWORD dwNumSettingIds, CONST DWORD* pdwSettingIds, DWORD* pcbResults, PXUSER_READ_PROFILE_SETTING_RESULT pResults, PXOVERLAPPED ov)
{
	if (!pcbResults || (dwNumSettingIds && !pdwSettingIds)) return ERROR_INVALID_PARAMETER;
	DWORD need = sizeof(XUSER_READ_PROFILE_SETTING_RESULT) + dwNumSettingIds * sizeof(XUSER_PROFILE_SETTING);
	for (DWORD i = 0; i < dwNumSettingIds; i++) need += SettingMax(pdwSettingIds[i]);
	if (!pResults || *pcbResults < need) {
		Log("  need %lu bytes (given %lu)", need, *pcbResults);
		*pcbResults = need;
		return ERROR_INSUFFICIENT_BUFFER;
	}
	memset(pResults, 0, need);
	pResults->dwSettingsLen = dwNumSettingIds;
	pResults->pSettings = (XUSER_PROFILE_SETTING*)(pResults + 1);
	BYTE* extra = (BYTE*)(pResults->pSettings + dwNumSettingIds);
	for (DWORD i = 0; i < dwNumSettingIds; i++) {
		DWORD id = pdwSettingIds[i];
		XUSER_PROFILE_SETTING* s = &pResults->pSettings[i];
		s->dwSettingId = id;
		s->data.type = (BYTE)SettingType(id);
		if (byXuid) s->user.xuid = g_user.xuid;
		else s->user.dwUserIndex = 0;
		std::vector<BYTE> stored;
		bool have = SettingLoad(id, stored);
		if (!have) {
			s->source = SettingIsTitle(id) ? XSOURCE_NO_VALUE : XSOURCE_DEFAULT;
			Log("  setting %08lx: no stored value", id);
		}
		else {
			s->source = XSOURCE_TITLE;
			DWORD len = (DWORD)stored.size();
			if (s->data.type == XT_BINARY || s->data.type == XT_UNICODE) {
				if (len > SettingMax(id)) len = SettingMax(id);
				memcpy(extra, stored.data(), len);
				s->data.binary.cbData = len;
				s->data.binary.pbData = extra;
			}
			else {
				if (len > 8) len = 8;
				memcpy(&s->data.i64Data, stored.data(), len);
			}
			Log("  setting %08lx: %lu bytes", id, len);
		}
		extra += SettingMax(id);
	}
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5331
XAPI(DWORD) XUserReadProfileSettings(DWORD dwTitleId, DWORD dwUserIndex, DWORD dwNumSettingIds, CONST DWORD* pdwSettingIds, DWORD* pcbResults, PXUSER_READ_PROFILE_SETTING_RESULT pResults, PXOVERLAPPED ov)
{
	Log("XUserReadProfileSettings(title %08lx, user %lu, count %lu)", dwTitleId, dwUserIndex, dwNumSettingIds);
	if (!ValidUser(dwUserIndex)) return ERROR_NOT_LOGGED_ON;
	return ReadSettings(false, dwNumSettingIds, pdwSettingIds, pcbResults, pResults, ov);
}

// #5339
XAPI(DWORD) XUserReadProfileSettingsByXuid(DWORD dwTitleId, DWORD dwUserIndexRequester, DWORD dwNumFor, CONST XUID* pxuidFor, DWORD dwNumSettingIds, CONST DWORD* pdwSettingIds, DWORD* pcbResults, PXUSER_READ_PROFILE_SETTING_RESULT pResults, PXOVERLAPPED ov)
{
	Log("XUserReadProfileSettingsByXuid(title %08lx, requester %lu, xuids %lu [%s], settings %lu [%s], cb %lu, %s)", dwTitleId, dwUserIndexRequester, dwNumFor,
		StrXuids(pxuidFor, dwNumFor).c_str(), dwNumSettingIds, Hex(pdwSettingIds, dwNumSettingIds * 4, 64).c_str(), pcbResults ? *pcbResults : 0, StrOv(ov).c_str());
	UserInit();
	return ReadSettings(true, dwNumSettingIds, pdwSettingIds, pcbResults, pResults, ov);
}

// #5337
XAPI(DWORD) XUserWriteProfileSettings(DWORD dwUserIndex, DWORD dwNumSettings, CONST XUSER_PROFILE_SETTING* pSettings, PXOVERLAPPED ov)
{
	Log("XUserWriteProfileSettings(user %lu, count %lu)", dwUserIndex, dwNumSettings);
	if (!ValidUser(dwUserIndex)) return ERROR_NOT_LOGGED_ON;
	for (DWORD i = 0; pSettings && i < dwNumSettings; i++) {
		const XUSER_PROFILE_SETTING* s = &pSettings[i];
		if (s->data.type == XT_BINARY || s->data.type == XT_UNICODE) {
			DWORD len = s->data.binary.cbData;
			if (len > 4096) len = 4096;
			SettingStore(s->dwSettingId, s->data.binary.pbData, s->data.binary.pbData ? len : 0);
			Log("  setting %08lx: stored %lu bytes", s->dwSettingId, len);
		}
		else {
			SettingStore(s->dwSettingId, &s->data.i64Data, 8);
			Log("  setting %08lx: stored value %lld", s->dwSettingId, s->data.i64Data);
		}
	}
	return Complete(ov, ERROR_SUCCESS, 0);
}
