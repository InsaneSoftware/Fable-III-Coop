// A silent voice engine. The game calls it every frame once it reaches the menu, so
// XHVCreateEngine must hand out a working object even though no voice is carried.
// Method order and argument counts follow the Xbox IXHVEngine interface and were
// checked against the call sites in Fable3.exe.
#include "common.h"

struct VoiceEngine;
#define VM(ret) static ret __stdcall

VM(LONG) V_AddRef(VoiceEngine*) { return 2; }
VM(LONG) V_Release(VoiceEngine*) { return 1; }
VM(HRESULT) V_Lock(VoiceEngine*, DWORD) { return S_OK; }
VM(HRESULT) V_StartLocalProcessingModes(VoiceEngine*, DWORD, const VOID*, DWORD) { return S_OK; }
VM(HRESULT) V_StopLocalProcessingModes(VoiceEngine*, DWORD, const VOID*, DWORD) { return S_OK; }
VM(HRESULT) V_StartRemoteProcessingModes(VoiceEngine*, XUID, const VOID*, DWORD) { return S_OK; }
VM(HRESULT) V_StopRemoteProcessingModes(VoiceEngine*, XUID, const VOID*, DWORD) { return S_OK; }
VM(HRESULT) V_SetMaxDecodePackets(VoiceEngine*, DWORD) { return S_OK; }
VM(HRESULT) V_RegisterLocalTalker(VoiceEngine*, DWORD) { return S_OK; }
VM(HRESULT) V_UnregisterLocalTalker(VoiceEngine*, DWORD) { return S_OK; }
VM(HRESULT) V_RegisterRemoteTalker(VoiceEngine*, XUID, VOID*, VOID*, VOID*) { return S_OK; }
VM(HRESULT) V_UnregisterRemoteTalker(VoiceEngine*, XUID) { return S_OK; }
VM(HRESULT) V_GetRemoteTalkers(VoiceEngine*, PDWORD pdwCount, PXUID)
{
	if (pdwCount) *pdwCount = 0;
	return S_OK;
}
VM(BOOL) V_IsHeadsetPresent(VoiceEngine*, DWORD) { return FALSE; }
VM(BOOL) V_IsLocalTalking(VoiceEngine*, DWORD) { return FALSE; }
VM(BOOL) V_IsRemoteTalking(VoiceEngine*, XUID) { return FALSE; }
VM(DWORD) V_GetDataReadyFlags(VoiceEngine*) { return 0; }
VM(HRESULT) V_GetLocalChatData(VoiceEngine*, DWORD, PBYTE, PDWORD pdwSize, PDWORD pdwPackets)
{
	if (pdwSize) *pdwSize = 0;
	if (pdwPackets) *pdwPackets = 0;
	return S_OK;
}
VM(HRESULT) V_SetPlaybackPriority(VoiceEngine*, XUID, DWORD, DWORD) { return S_OK; }
VM(HRESULT) V_SubmitIncomingChatData(VoiceEngine*, XUID, const BYTE*, PDWORD) { return S_OK; }

static const void* g_voiceVtbl[] = {
	V_AddRef, V_Release, V_Lock,                                   // 00 04 08
	V_StartLocalProcessingModes, V_StopLocalProcessingModes,       // 0C 10
	V_StartRemoteProcessingModes, V_StopRemoteProcessingModes,     // 14 18
	V_SetMaxDecodePackets,                                         // 1C
	V_RegisterLocalTalker, V_UnregisterLocalTalker,                // 20 24
	V_RegisterRemoteTalker, V_UnregisterRemoteTalker,              // 28 2C
	V_GetRemoteTalkers,                                            // 30
	V_IsHeadsetPresent, V_IsLocalTalking, V_IsRemoteTalking,       // 34 38 3C
	V_GetDataReadyFlags,                                           // 40
	V_GetLocalChatData, V_SetPlaybackPriority,                     // 44 48
	V_SubmitIncomingChatData,                                      // 4C
};

struct VoiceEngine {
	const void** vtbl;
	BYTE reserved[0x300];
};
static VoiceEngine g_voice = { g_voiceVtbl };

// #5008
XAPI(HRESULT) XHVCreateEngine(VOID* pParams, PHANDLE phWorkerThread, VOID** ppEngine)
{
	Log("XHVCreateEngine -> silent engine");
	if (!ppEngine) return E_INVALIDARG;
	if (phWorkerThread) *phWorkerThread = nullptr;
	*ppEngine = &g_voice;
	return S_OK;
}
