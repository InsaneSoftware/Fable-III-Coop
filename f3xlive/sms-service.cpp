// SecuROM SMS service replacement: creates the shared-memory descriptor and
// message-only window the game's spot checks talk to, forges the blob at runtime.
// Based on fable_edit_user2/Fable3SmsGeneric (GPL v2, see LICENSE-XLLN.txt).
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "sms-service.h"
#include "sms-discovery.h"

#define SMS_STRUCT_SIZE 0x6C4
#define SMS_STRUCT_HEADER 0x00080309
#define SMS_STRUCT_OFF_WINDOW 0x004
#define SMS_STRUCT_OFF_FLAG 0x00C
#define SMS_STRUCT_OFF_KEY 0x044
#define SMS_STRUCT_OFF_VER_MAJOR 0x068
#define SMS_STRUCT_OFF_VER_MINOR 0x06A
#define SMS_STRUCT_OFF_VER_PATCH 0x06C
#define SMS_STRUCT_OFF_COMPANY 0x0A8
#define SMS_STRUCT_OFF_HOST_PATH 0x2A8
#define SMS_STRUCT_OFF_SERVICE_PID 0x6C0
#define SMS_SERVICE_VERSION 0x0001000B

#define SMS_QUERY_PID 2
#define SMS_QUERY_OPEN 4
#define SMS_QUERY_CHALLENGE 9
#define SMS_QUERY_SIZE 10
#define SMS_QUERY_READ 7
#define SMS_QUERY_CLOSE 6

#define SMS_CHALLENGE 0x7E57C0DE

static HINSTANCE sms_instance;
static wchar_t sms_log_dir[MAX_PATH + 32] = {0};

static uint32_t sms_hash_seed = 0x7A30DCF3;
static uint32_t sms_hash_step = 0x9A0F1C24;
static uint32_t sms_blob_hash = 0x68C4203A;

#define SMS_CLASS_SIZE 64
#define SMS_CLASS_NAME_SIZE (SMS_CLASS_SIZE - 28 + 1)

static HWND sms_window = 0;
static wchar_t sms_window_class[SMS_CLASS_SIZE] = {0};
static wchar_t sms_mapping_name[MAX_PATH + 32] = {0};
static HANDLE sms_mapping = 0;
static void* sms_mapping_view = 0;
static uint32_t sms_session_key = 0;
static bool sms_last_query_was_size = false;
static uint8_t sms_blob[0x100];
static HANDLE sms_thread = 0;
static bool sms_should_start = false;
static bool sms_take_over_mapping = false;
static bool sms_should_start_resolved = false;

static uint32_t rol3(uint32_t value)
{
	return (value << 3) | (value >> 29);
}

uint32_t SmsHashBuffer(const uint8_t* buffer, uint32_t seed, uint32_t step)
{
	uint32_t hash = buffer[0] ^ seed;
	for (uint32_t i = 1; i < 0x100; i++) {
		hash = buffer[i] ^ rol3(hash) ^ step;
	}
	return hash;
}

static void SmsAppendFile(const wchar_t* name, const char* text)
{
	if (!sms_log_dir[0]) {
		return;
	}
	wchar_t path[MAX_PATH + 64] = {0};
	wcsncpy_s(path, sms_log_dir, _TRUNCATE);
	wcsncat_s(path, name, _TRUNCATE);
	FILE* file = 0;
	if (_wfopen_s(&file, path, L"a") != 0 || !file) {
		return;
	}
	fprintf(file, "%s\n", text);
	fclose(file);
}

static void SmsLog(const char* format, ...)
{
	char line[512];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
	va_end(args);
	OutputDebugStringA(line);
	SmsAppendFile(L"sms-service.log", line);
}

void SmsSetInstance(HINSTANCE module)
{
	sms_instance = module;
}

void SmsSetLogDir(const wchar_t* dir)
{
	if (dir) {
		wcsncpy_s(sms_log_dir, dir, _TRUNCATE);
	}
}

bool SmsServiceShouldStart()
{
	if (sms_should_start_resolved) {
		return sms_should_start;
	}
	sms_should_start_resolved = true;

	const SmsConstants* constants = SmsDiscoverConstants();
	sms_hash_seed = constants->seed;
	sms_hash_step = constants->step;
	sms_blob_hash = constants->blobTarget;

	wchar_t exeName[MAX_PATH] = {0};
	GetModuleFileNameW(0, exeName, MAX_PATH);
	wchar_t* exeBase = wcsrchr(exeName, L'\\');
	exeBase = exeBase ? exeBase + 1 : exeName;
	_wcslwr_s(exeName, MAX_PATH);
	bool nameMatches = wcsncmp(exeBase, L"fable3", 6) == 0;

	sms_should_start = nameMatches || constants->sites >= 2;

	if (sms_should_start) {
		SmsLog("[sms] %s host \"%ls\": sites=%u targets=%s ini target 0x%08x blob target 0x%08x -> serving."
			, __func__
			, exeBase
			, constants->sites
			, constants->targetsFound ? "found" : "default"
			, constants->iniTarget
			, sms_blob_hash
		);
	}
	return sms_should_start;
}

static bool GenerateBlobPass()
{
	uint32_t state = GetTickCount() ^ (GetCurrentProcessId() << 16) ^ 0x5EED;
	for (uint32_t i = 0; i < 0xF6; i++) {
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		sms_blob[i] = (uint8_t)state;
	}
	sms_blob[0xF7] = 0;
	sms_blob[0xF9] = 0;
	sms_blob[0xFB] = 0;

	uint32_t s = sms_blob[0] ^ sms_hash_seed;
	for (uint32_t i = 1; i < 0xF6; i++) {
		s = sms_blob[i] ^ rol3(s) ^ sms_hash_step;
	}

	uint32_t wanted = sms_blob_hash ^ sms_hash_step;
	uint32_t rs = rol3(s);
	for (uint32_t e = 0; e < 256; e++) {
		uint32_t sE = e ^ rs ^ sms_hash_step;
		uint32_t s1 = rol3(sE) ^ sms_hash_step;
		uint32_t r1 = rol3(s1);
		for (uint32_t x = 0; x < 256; x++) {
			uint32_t sX = x ^ r1 ^ sms_hash_step;
			uint32_t s2 = rol3(sX) ^ sms_hash_step;
			uint32_t r2 = rol3(s2);
			for (uint32_t y = 0; y < 256; y++) {
				uint32_t sY = y ^ r2 ^ sms_hash_step;
				uint32_t sB = rol3(sY) ^ sms_hash_step;
				uint32_t baseA = rol3(sB) ^ sms_hash_step;
				uint32_t baseB = rol3(baseA) ^ sms_hash_step;
				uint32_t base3 = rol3(baseB) ^ sms_hash_step;
				if (((rol3(base3) ^ wanted) & 0xFFFFC000) != 0) {
					continue;
				}
				uint32_t rsB = rol3(sB);
				for (uint32_t a = 0; a < 256; a++) {
					uint32_t hA = a ^ rsB ^ sms_hash_step;
					uint32_t rA = rol3(hA);
					for (uint32_t b = 0; b < 256; b++) {
						uint32_t hB = b ^ rA ^ sms_hash_step;
						uint32_t b3 = rol3(hB) ^ sms_hash_step;
						if (((rol3(b3) ^ wanted) & 0xFFFFF800) != 0) {
							continue;
						}
						uint32_t c = (((wanted >> 3) ^ b3) & 0xE0) | (b3 & 0x1F);
						uint32_t last = sms_blob_hash ^ rol3(c ^ b3) ^ sms_hash_step;
						if (last >= 256) {
							continue;
						}
						sms_blob[0xF6] = (uint8_t)e;
						sms_blob[0xF8] = (uint8_t)x;
						sms_blob[0xFA] = (uint8_t)y;
						sms_blob[0xFC] = (uint8_t)a;
						sms_blob[0xFD] = (uint8_t)b;
						sms_blob[0xFE] = (uint8_t)c;
						sms_blob[0xFF] = (uint8_t)last;
						return true;
					}
				}
			}
		}
	}
	return false;
}

static void GenerateBlob()
{
	while (!GenerateBlobPass()) {
		Sleep(0);
	}
}

static void TraceQuery(uint32_t operation, uint32_t* request, LRESULT result)
{
	if (!request) {
		return;
	}
	char line[256];
	_snprintf_s(line, sizeof(line), _TRUNCATE, "op=%u req=[%08x %08x %08x %08x %08x %08x] -> %08x"
		, operation
		, request[0], request[1], request[2], request[3], request[4], request[5]
		, (uint32_t)result
	);
	OutputDebugStringA(line);
	SmsAppendFile(L"sms-service-trace.log", line);
}

static bool IsWritableMemory(const void* address, size_t size)
{
	if (!address) {
		return false;
	}
	MEMORY_BASIC_INFORMATION info;
	if (!VirtualQuery(address, &info, sizeof(info))) {
		return false;
	}
	if (info.State != MEM_COMMIT) {
		return false;
	}
	if (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) {
		return false;
	}
	DWORD writable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
	if (!(info.Protect & writable)) {
		return false;
	}
	return ((size_t)address + size) <= ((size_t)info.BaseAddress + info.RegionSize);
}

static LRESULT HandleRead(uint32_t* request)
{
	uint8_t* destination = (uint8_t*)request[2];
	if (!IsWritableMemory(destination, 0x100)) {
		destination = (uint8_t*)request[4];
		if (!IsWritableMemory(destination, 0x100)) {
			return 0;
		}
	}
	memcpy(destination, sms_blob, 0x100);
	if (sms_last_query_was_size) {
		return 0;
	}
	request[3] = 0x100;
	return 1;
}

static LRESULT CALLBACK SmsWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
	if (message != sms_session_key) {
		return DefWindowProcW(window, message, wParam, lParam);
	}

	uint32_t* request = (uint32_t*)lParam;
	bool requestValid = request && IsWritableMemory(request, 0x18);

	LRESULT result = 0;
	switch (wParam) {
		case SMS_QUERY_PID: {
			result = GetCurrentProcessId();
			break;
		}
		case SMS_QUERY_OPEN: {
			result = 1;
			break;
		}
		case SMS_QUERY_CHALLENGE: {
			result = SMS_CHALLENGE;
			if (requestValid) {
				request[0] = SMS_CHALLENGE;
				request[2] = SMS_CHALLENGE;
			}
			break;
		}
		case SMS_QUERY_SIZE: {
			result = requestValid ? (request[1] | request[2]) : 0;
			break;
		}
		case SMS_QUERY_READ: {
			result = requestValid ? HandleRead(request) : 0;
			break;
		}
		case SMS_QUERY_CLOSE: {
			result = 0;
			break;
		}
		default: {
			result = 0;
			break;
		}
	}

	sms_last_query_was_size = (wParam == SMS_QUERY_SIZE);

	if (requestValid) {
		TraceQuery((uint32_t)wParam, request, result);
	}

	return result;
}

static uint32_t Random15()
{
	static uint32_t state = 0;
	if (!state) {
		state = GetTickCount() ^ (GetCurrentProcessId() << 8) ^ 0x5EED;
	}
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state & 0x7FFF;
}

static void FindParentProcess(DWORD* parentPid, wchar_t* parentPath, size_t parentPathSize)
{
	*parentPid = 0;
	parentPath[0] = 0;
	DWORD gamePid = GetCurrentProcessId();
	HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot != INVALID_HANDLE_VALUE) {
		PROCESSENTRY32W entry;
		memset(&entry, 0, sizeof(entry));
		entry.dwSize = sizeof(entry);
		if (Process32FirstW(snapshot, &entry)) {
			do {
				if (entry.th32ProcessID == gamePid) {
					*parentPid = entry.th32ParentProcessID;
					break;
				}
			} while (Process32NextW(snapshot, &entry));
		}
		CloseHandle(snapshot);
	}
	if (*parentPid) {
		HANDLE parent = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, *parentPid);
		if (parent) {
			DWORD size = (DWORD)parentPathSize;
			if (!QueryFullProcessImageNameW(parent, 0, parentPath, &size)) {
				parentPath[0] = 0;
			}
			CloseHandle(parent);
		}
	}
}

static DWORD WINAPI SmsServiceThread(void* parameter)
{
	DWORD parentPid = 0;
	wchar_t parentPath[MAX_PATH] = {0};
	FindParentProcess(&parentPid, parentPath, MAX_PATH);
	if (!parentPath[0]) {
		GetModuleFileNameW(0, parentPath, MAX_PATH);
		parentPid = GetCurrentProcessId();
	}
	wchar_t* parentExeBase = wcsrchr(parentPath, L'\\');
	parentExeBase = parentExeBase ? parentExeBase + 1 : parentPath;
	uint32_t now = GetTickCount();
	uint32_t tick = now > 1000 ? now - 1000 : 0;
	wchar_t parentExeName[SMS_CLASS_NAME_SIZE] = {0};
	wcsncpy_s(parentExeName, parentExeBase, _TRUNCATE);
	_snwprintf_s(sms_window_class, _countof(sms_window_class), _TRUNCATE, L"%s_%08X_%08X_%08X", parentExeName, parentPid, tick, Random15());

	WNDCLASSW windowClass;
	memset(&windowClass, 0, sizeof(windowClass));
	windowClass.lpfnWndProc = SmsWindowProc;
	windowClass.hInstance = sms_instance;
	windowClass.lpszClassName = sms_window_class;
	if (!RegisterClassW(&windowClass)) {
		SmsLog("[sms] %s RegisterClass failed (%u).", __func__, GetLastError());
		sms_window_class[0] = 0;
		return 0;
	}

	sms_window = CreateWindowExW(0, sms_window_class, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, 0, sms_instance, 0);
	if (!sms_window) {
		SmsLog("[sms] %s CreateWindow failed (%u).", __func__, GetLastError());
		UnregisterClassW(sms_window_class, sms_instance);
		sms_window_class[0] = 0;
		return 0;
	}

	if (sms_take_over_mapping) {
		sms_mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, sms_mapping_name);
		if (!sms_mapping) {
			SmsLog("[sms] %s OpenFileMapping(FILE_MAP_WRITE) for take-over failed (%u).", __func__, GetLastError());
		}
	} else {
		sms_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, SMS_STRUCT_SIZE, sms_mapping_name);
	}
	if (!sms_mapping) {
		if (!sms_take_over_mapping) {
			SmsLog("[sms] %s CreateFileMapping failed (%u).", __func__, GetLastError());
		}
		DestroyWindow(sms_window);
		sms_window = 0;
		UnregisterClassW(sms_window_class, sms_instance);
		sms_window_class[0] = 0;
		return 0;
	}
	sms_mapping_view = MapViewOfFile(sms_mapping, FILE_MAP_WRITE, 0, 0, SMS_STRUCT_SIZE);
	if (!sms_mapping_view) {
		SmsLog("[sms] %s MapViewOfFile failed (%u).", __func__, GetLastError());
		CloseHandle(sms_mapping);
		sms_mapping = 0;
		DestroyWindow(sms_window);
		sms_window = 0;
		UnregisterClassW(sms_window_class, sms_instance);
		sms_window_class[0] = 0;
		return 0;
	}

	uint8_t* descriptor = (uint8_t*)sms_mapping_view;
	memset(descriptor, 0, SMS_STRUCT_SIZE);
	*(uint32_t*)(descriptor + 0x0) = SMS_STRUCT_HEADER;
	*(HWND*)(descriptor + SMS_STRUCT_OFF_WINDOW) = sms_window;
	*(uint32_t*)(descriptor + SMS_STRUCT_OFF_FLAG) = 1;
	for (uint32_t offset = 0x10; offset < 0x60; offset += 4) {
		*(uint32_t*)(descriptor + offset) = Random15();
	}
	sms_session_key = Random15();
	while (!sms_session_key) {
		sms_session_key = Random15();
	}
	*(uint32_t*)(descriptor + SMS_STRUCT_OFF_KEY) = sms_session_key;
	*(uint16_t*)(descriptor + SMS_STRUCT_OFF_VER_MAJOR) = 0x0308;
	*(uint16_t*)(descriptor + SMS_STRUCT_OFF_VER_MINOR) = 0x0009;
	*(uint32_t*)(descriptor + SMS_STRUCT_OFF_VER_PATCH) = SMS_SERVICE_VERSION;
	memcpy(descriptor + SMS_STRUCT_OFF_COMPANY, "Sony DADC Austria AG", 20);
	wcsncpy((wchar_t*)(descriptor + SMS_STRUCT_OFF_HOST_PATH), parentPath, MAX_PATH - 1);
	*(uint32_t*)(descriptor + SMS_STRUCT_OFF_SERVICE_PID) = parentPid;

	GenerateBlob();
	uint32_t blobHash = SmsHashBuffer(sms_blob, sms_hash_seed, sms_hash_step);
	if (blobHash != sms_blob_hash) {
		SmsLog("[sms] %s blob generation produced hash 0x%08x instead of 0x%08x."
			, __func__
			, blobHash
			, sms_blob_hash
		);
	}

	SmsLog("[sms] %s service active: window class \"%ls\", key 0x%04x, blob hash 0x%08x (target 0x%08x)."
		, __func__
		, sms_window_class
		, sms_session_key
		, blobHash
		, sms_blob_hash
	);

	MSG message;
	while (GetMessageW(&message, 0, 0, 0) > 0) {
		TranslateMessage(&message);
		DispatchMessageW(&message);
	}

	DestroyWindow(sms_window);
	sms_window = 0;
	UnregisterClassW(sms_window_class, sms_instance);
	sms_window_class[0] = 0;
	return 0;
}

static uint32_t HostImageSize()
{
	uint8_t* base = (uint8_t*)GetModuleHandleW(0);
	if (!base || *(uint16_t*)base != 0x5A4D) {
		return 0;
	}
	uint8_t* pe = base + *(uint32_t*)(base + 0x3c);
	if (*(uint32_t*)pe != 0x00004550) {
		return 0;
	}
	return *(uint32_t*)(pe + 24 + 56);
}

static void PatchAt(uint32_t rva, const uint8_t* expect, uint32_t expectSize, const uint8_t* patch, uint32_t patchSize, const char* what)
{
	uint8_t* base = (uint8_t*)GetModuleHandleW(0);
	uint32_t imageSize = HostImageSize();
	uint32_t span = expectSize > patchSize ? expectSize : patchSize;
	if (!base || !imageSize || rva >= imageSize || span > imageSize - rva) {
		SmsLog("[sms] %s skipped %s patch: RVA 0x%x is outside the host image.", __func__, what, rva);
		return;
	}
	uint8_t* at = base + rva;
	if (memcmp(at, expect, expectSize) != 0) {
		SmsLog("[sms] %s skipped %s patch: unexpected bytes at RVA 0x%x.", __func__, what, rva);
		return;
	}
	DWORD oldProtect = 0;
	if (!VirtualProtect(at, patchSize, PAGE_EXECUTE_READWRITE, &oldProtect)) {
		SmsLog("[sms] %s VirtualProtect failed for %s patch (%u).", __func__, what, GetLastError());
		return;
	}
	memcpy(at, patch, patchSize);
	VirtualProtect(at, patchSize, oldProtect, &oldProtect);
	FlushInstructionCache(GetCurrentProcess(), at, patchSize);
	SmsLog("[sms] %s applied %s patch at RVA 0x%x.", __func__, what, rva);
}

uint32_t SmsServiceBegin()
{
	const SmsConstants* constants = SmsDiscoverConstants();
	if (constants->sites >= 2) {
		static const uint8_t gateExpect[1] = { 0x74 };
		static const uint8_t gatePatch[2] = { 0x90, 0x90 };
		PatchAt(0x21567C, gateExpect, 1, gatePatch, 2, "launcher gate");
		static const uint8_t mutexExpect[1] = { 0x68 };
		static const uint8_t mutexPatch[5] = { 0x6A, 0x00, 0x90, 0x90, 0x90 };
		PatchAt(0x1CF195, mutexExpect, 1, mutexPatch, 5, "multiple instances");
	} else {
		SmsLog("[sms] %s host carries no SecuROM stub (%u hash sites); patches skipped."
			, __func__
			, constants->sites
		);
	}

	wchar_t titleExeName[MAX_PATH] = {0};
	GetModuleFileNameW(0, titleExeName, MAX_PATH);
	wchar_t* titleExeBase = wcsrchr(titleExeName, L'\\');
	titleExeBase = titleExeBase ? titleExeBase + 1 : titleExeName;

	_snwprintf_s(sms_mapping_name, _countof(sms_mapping_name), _TRUNCATE, L"-=[SMS_%s_SMS]=-", titleExeBase);

	HANDLE existingMapping = OpenFileMappingW(FILE_MAP_READ, FALSE, sms_mapping_name);
	if (existingMapping) {
		uint32_t ownerAnswer = 0;
		void* view = MapViewOfFile(existingMapping, FILE_MAP_READ, 0, 0, SMS_STRUCT_SIZE);
		if (view) {
			HWND ownerWindow = *(HWND*)((uint8_t*)view + SMS_STRUCT_OFF_WINDOW);
			uint32_t ownerKey = *(uint32_t*)((uint8_t*)view + SMS_STRUCT_OFF_KEY);
			UnmapViewOfFile(view);
			DWORD_PTR answer = 0;
			if (ownerWindow && ownerKey && SendMessageTimeoutW(ownerWindow, ownerKey, SMS_QUERY_PID, 0, SMTO_ABORTIFHUNG, 300, &answer)) {
				ownerAnswer = (uint32_t)answer;
			}
		}
		CloseHandle(existingMapping);
		if (ownerAnswer == GetCurrentProcessId()) {
			SmsLog("[sms] %s mapping \"%ls\" already serves this process; service not started."
				, __func__
				, sms_mapping_name
			);
			return ERROR_SUCCESS;
		}
		SmsLog("[sms] %s mapping \"%ls\" is served by another instance (op 2 answered %u); taking the descriptor over."
			, __func__
			, sms_mapping_name
			, ownerAnswer
		);
		sms_take_over_mapping = true;
	}

	sms_thread = CreateThread(0, 0, SmsServiceThread, 0, 0, 0);
	if (!sms_thread) {
		return GetLastError();
	}

	HMODULE pinned = 0;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
		, (LPCWSTR)(void*)&SmsServiceThread
		, &pinned
	);

	return ERROR_SUCCESS;
}

void SmsServiceEnd()
{
	if (sms_window) {
		PostMessageW(sms_window, WM_QUIT, 0, 0);
	}
	if (sms_thread) {
		CloseHandle(sms_thread);
		sms_thread = 0;
	}
	if (sms_mapping_view) {
		UnmapViewOfFile(sms_mapping_view);
		sms_mapping_view = 0;
	}
	if (sms_mapping) {
		CloseHandle(sms_mapping);
		sms_mapping = 0;
	}
}
