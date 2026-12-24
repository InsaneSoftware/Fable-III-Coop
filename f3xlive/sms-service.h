// Standalone SecuROM SMS service replacement: creates the shared-memory descriptor
// and message-only window the game's spot checks talk to, forges the blob at runtime.
// Based on fable_edit_user2/Fable3SmsGeneric (GPL v2, see LICENSE-XLLN.txt).
#pragma once
#include <windows.h>
#include <stdint.h>

void SmsSetInstance(HINSTANCE module);
void SmsSetLogDir(const wchar_t* dir);
bool SmsServiceShouldStart();
uint32_t SmsServiceBegin();
void SmsServiceEnd();
uint32_t SmsHashBuffer(const uint8_t* buffer, uint32_t seed, uint32_t step);
