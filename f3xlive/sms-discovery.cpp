// Scans the host exe for SecuROM hash constants so the service works with any build.
// Based on fable_edit_user2/Fable3SmsGeneric (GPL v2, see LICENSE-XLLN.txt).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "sms-discovery.h"
#include "sms-service.h"

static SmsConstants g_constants;
static bool g_discovered = false;

#define SMS_KNOWN_SEED 0x7A30DCF3
#define SMS_KNOWN_STEP 0x9A0F1C24
#define SMS_KNOWN_INI_TARGET 0xDE551B5C
#define SMS_KNOWN_BLOB_TARGET 0x68C4203A
#define SMS_MAX_SITES 64
#define SMS_WINDOW_START 0x08
#define SMS_WINDOW_END 0x28

static bool HasBytes(const uint8_t* haystack, size_t size, const uint8_t* needle, size_t needleSize, uint32_t* offsets, uint32_t* count, uint32_t maxCount)
{
	*count = 0;
	for (size_t i = 0; i + needleSize <= size; i++) {
		const uint8_t* at = haystack + i;
		uint32_t j = 0;
		while (j < needleSize && at[j] == needle[j]) {
			j++;
		}
		if (j == needleSize) {
			if (*count < maxCount) {
				offsets[*count] = (uint32_t)i;
			}
			(*count)++;
			i += needleSize - 1;
		}
	}
	return *count > 0;
}

static int CompareDwords(const void* a, const void* b)
{
	uint32_t x = *(const uint32_t*)a;
	uint32_t y = *(const uint32_t*)b;
	if (x < y) return -1;
	if (x > y) return 1;
	return 0;
}

static bool DominantDword(uint32_t* pool, uint32_t size, uint32_t imageBase, uint32_t imageSize, uint32_t* value)
{
	if (!pool || !size) {
		return false;
	}
	qsort(pool, size, sizeof(uint32_t), CompareDwords);
	uint32_t bestValue = 0;
	uint32_t bestCount = 0;
	for (uint32_t i = 0; i < size; ) {
		uint32_t j = i;
		while (j < size && pool[j] == pool[i]) {
			j++;
		}
		uint32_t v = pool[i];
		uint32_t count = j - i;
		if (count >= 2 && v >= 0x10000 && !(v >= imageBase && v < imageBase + imageSize) && count > bestCount) {
			bestCount = count;
			bestValue = v;
		}
		i = j;
	}
	if (!bestCount) {
		return false;
	}
	*value = bestValue;
	return true;
}

static bool TryHashIniFile(uint32_t seed, uint32_t step, uint32_t* hash)
{
	wchar_t path[MAX_PATH + 32] = {0};
	GetModuleFileNameW(0, path, MAX_PATH);
	wchar_t* lastSlash = wcsrchr(path, L'\\');
	if (lastSlash) {
		*lastSlash = 0;
	}
	wcscat_s(path, L"\\fableaudioex.ini");
	HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	uint8_t buffer[0x100] = {0};
	DWORD read = 0;
	BOOL ok = ReadFile(file, buffer, sizeof(buffer), &read, 0);
	CloseHandle(file);
	if (!ok || read < sizeof(buffer)) {
		return false;
	}
	*hash = SmsHashBuffer(buffer, seed, step);
	return true;
}

const SmsConstants* SmsDiscoverConstants()
{
	if (g_discovered) {
		return &g_constants;
	}
	g_discovered = true;

	g_constants.seed = SMS_KNOWN_SEED;
	g_constants.step = SMS_KNOWN_STEP;
	g_constants.iniTarget = SMS_KNOWN_INI_TARGET;
	g_constants.blobTarget = SMS_KNOWN_BLOB_TARGET;
	g_constants.sites = 0;
	g_constants.targetsFound = false;

	uint8_t* base = (uint8_t*)GetModuleHandleW(0);
	if (!base) {
		return &g_constants;
	}

	uint32_t siteCount = 0;
	uint32_t imageBase = (uint32_t)(uintptr_t)base;
	uint32_t imageSize = 0;
	uint32_t* evenPool = 0;
	uint32_t evenSize = 0;
	uint32_t* oddPool = 0;
	uint32_t oddSize = 0;

	uint8_t* dos = base;
	if (*(uint16_t*)dos != 0x5A4D) {
		return &g_constants;
	}
	uint8_t* pe = dos + *(uint32_t*)(dos + 0x3c);
	if (*(uint32_t*)pe != 0x00004550) {
		return &g_constants;
	}
	uint16_t sectionCount = *(uint16_t*)(pe + 6);
	uint16_t optionalSize = *(uint16_t*)(pe + 20);
	uint8_t* sections = pe + 24 + optionalSize;
	imageSize = *(uint32_t*)(pe + 24 + 56);

	const uint8_t stepBytes[4] = { 0x24, 0x1C, 0x0F, 0x9A };

	for (uint16_t s = 0; s < sectionCount && siteCount < SMS_MAX_SITES; s++) {
		uint8_t* header = sections + s * 40;
		uint32_t characteristics = *(uint32_t*)(header + 36);
		if (!(characteristics & 0x20000000) || !(characteristics & 0x40000000)) {
			continue;
		}
		uint32_t virtualAddress = *(uint32_t*)(header + 12);
		uint32_t virtualSize = *(uint32_t*)(header + 8);
		if (!virtualSize) {
			virtualSize = *(uint32_t*)(header + 16);
		}
		if (!virtualAddress || !virtualSize) {
			continue;
		}
		uint8_t* section = base + virtualAddress;

		uint32_t foundOffsets[SMS_MAX_SITES];
		uint32_t found = 0;
		HasBytes(section, virtualSize, stepBytes, sizeof(stepBytes), foundOffsets, &found, SMS_MAX_SITES);
		for (uint32_t i = 0; i < found && siteCount < SMS_MAX_SITES; i++) {
			uint32_t parity = siteCount & 1;
			siteCount++;

			uint32_t start = foundOffsets[i] + SMS_WINDOW_START;
			uint32_t end = foundOffsets[i] + SMS_WINDOW_END;
			if (start > virtualSize) {
				continue;
			}
			if (end > virtualSize) {
				end = virtualSize;
			}
			uint32_t* pool = parity ? oddPool : evenPool;
			uint32_t poolSize = parity ? oddSize : evenSize;
			uint32_t* grown = (uint32_t*)realloc(pool, (poolSize + (end - start)) * sizeof(uint32_t));
			if (!grown) {
				continue;
			}
			pool = grown;
			for (uint32_t off = start; off + 5 <= end; off++) {
				uint8_t b = section[off];
				uint32_t immediate = 0;
				if (b == 0x3D) {
					immediate = *(uint32_t*)(section + off + 1);
				} else if (b == 0x81 && (section[off + 1] & 0xF8) == 0xF8) {
					immediate = *(uint32_t*)(section + off + 2);
				} else {
					continue;
				}
				pool[poolSize++] = immediate;
			}
			if (parity) {
				oddPool = pool;
				oddSize = poolSize;
			} else {
				evenPool = pool;
				evenSize = poolSize;
			}
		}
	}

	g_constants.sites = siteCount;

	uint32_t iniValue = 0;
	uint32_t blobValue = 0;
	bool haveIni = DominantDword(evenPool, evenSize, imageBase, imageSize, &iniValue);
	bool haveBlob = DominantDword(oddPool, oddSize, imageBase, imageSize, &blobValue);
	free(evenPool);
	free(oddPool);

	if (haveIni && haveBlob && iniValue != blobValue) {
		uint32_t iniHash = 0;
		bool fileChecked = TryHashIniFile(g_constants.seed, g_constants.step, &iniHash);
		if (!fileChecked || iniHash == iniValue) {
			g_constants.iniTarget = iniValue;
			g_constants.blobTarget = blobValue;
			g_constants.targetsFound = true;
		}
	}
	return &g_constants;
}
