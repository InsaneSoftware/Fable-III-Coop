// Per-build DRM constants recovered from the running host image, so the service does
// not depend on any particular Fable3.exe version.
// Based on fable_edit_user2/Fable3SmsGeneric (GPL v2, see LICENSE-XLLN.txt).
#pragma once
#include <windows.h>
#include <stdint.h>

struct SmsConstants {
	uint32_t seed;
	uint32_t step;
	uint32_t iniTarget;
	uint32_t blobTarget;
	uint32_t sites;
	bool targetsFound;
};

const SmsConstants* SmsDiscoverConstants();
