// Overlay UI requests, downloadable content and marketplace. The friends, guide and invite
// requests open our players window (overlay.cpp) in co-op mode; everything else is logged
// and answered at once.
#include "common.h"

// #5208
XAPI(DWORD) XShowGameInviteUI(DWORD dwUserIndex, CONST XUID* pXuidRecipients, DWORD cRecipients, LPCWSTR wszUnused)
{
	Log("XShowGameInviteUI(user %lu, recipients %lu [%s], text '%ls')", dwUserIndex, cRecipients,
		pXuidRecipients ? StrXuids(pXuidRecipients, cRecipients).c_str() : "none: the guide picks", wszUnused ? wszUnused : L"");
	if (!CoopEnabled()) return ERROR_SUCCESS;
	if (pXuidRecipients && cRecipients) {
		// The game named the players itself: no window needed.
		for (DWORD i = 0; i < cRecipients && i < 16; i++) CoopInvite(pXuidRecipients[i]);
		return ERROR_SUCCESS;
	}
	if (!OverlayOpen()) Log("  players window cannot be drawn yet");
	return ERROR_SUCCESS;
}

// #5215
XAPI(DWORD) XShowGuideUI(DWORD dwUserIndex)
{
	Log("XShowGuideUI(user %lu)", dwUserIndex);
	OverlayOpen();
	return ERROR_SUCCESS;
}

// #5216
XAPI(DWORD) XShowKeyboardUI(DWORD dwUserIndex, DWORD dwFlags, LPCWSTR wseDefaultText, LPCWSTR wszTitleText, LPCWSTR wszDescriptionText, LPWSTR wszResultText, DWORD cchResultText, PXOVERLAPPED ov)
{
	Log("XShowKeyboardUI(title '%ls', default '%ls') -> default text", wszTitleText ? wszTitleText : L"", wseDefaultText ? wseDefaultText : L"");
	if (wszResultText && cchResultText) {
		wcsncpy(wszResultText, wseDefaultText ? wseDefaultText : L"", cchResultText);
		wszResultText[cchResultText - 1] = 0;
	}
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5252
XAPI(DWORD) XShowGamerCardUI(DWORD dwUserIndex, XUID XuidPlayer)
{
	Log("XShowGamerCardUI(user %lu, xuid %016llx)", dwUserIndex, XuidPlayer);
	return ERROR_SUCCESS;
}

// #5260
XAPI(DWORD) XShowSigninUI(DWORD cPanes, DWORD dwFlags)
{
	Log("XShowSigninUI(panes %lu, flags %08lx) -> already signed in", cPanes, dwFlags);
	NotifyAll(XN_SYS_SIGNINCHANGED, 1);
	return ERROR_SUCCESS;
}

// #5266
XAPI(DWORD) XShowMessageBoxUI(DWORD dwUserIndex, LPCWSTR wszTitle, LPCWSTR wszText, DWORD cButtons, LPCWSTR* pwszButtons, DWORD dwFocusButton, DWORD dwFlags, MESSAGEBOX_RESULT* pResult, PXOVERLAPPED ov)
{
	Log("XShowMessageBoxUI(title '%ls', text '%ls', buttons %lu, focus %lu, flags %08lx)", wszTitle ? wszTitle : L"", wszText ? wszText : L"", cButtons, dwFocusButton, dwFlags);
	for (DWORD i = 0; pwszButtons && i < cButtons; i++) Log("  button %lu: '%ls'", i, pwszButtons[i] ? pwszButtons[i] : L"");
	if (pResult) {
		memset(pResult, 0, sizeof(*pResult));
		pResult->dwButtonPressed = dwFocusButton;
	}
	return Complete(ov, ERROR_SUCCESS, 0);
}

// #5275
XAPI(DWORD) XShowFriendsUI(DWORD dwUserIndex)
{
	Log("XShowFriendsUI(user %lu)", dwUserIndex);
	OverlayOpen();
	return ERROR_SUCCESS;
}

// #5365
XAPI(DWORD) XShowMarketplaceUI(DWORD dwUserIndex, DWORD dwEntryPoint, ULONGLONG qwOfferID, DWORD dwContentCategories)
{
	Log("XShowMarketplaceUI(entry %lu, offer %016llx)", dwEntryPoint, qwOfferID);
	return ERROR_SUCCESS;
}

// #5303
XAPI(DWORD) XStringVerify(DWORD dwFlags, CONST CHAR* szLocale, DWORD dwNumStrings, CONST STRING_DATA* pStringData, DWORD cbResults, STRING_VERIFY_RESPONSE* pResults, PXOVERLAPPED ov)
{
	Log("XStringVerify(strings %lu) -> all accepted", dwNumStrings);
	DWORD need = sizeof(STRING_VERIFY_RESPONSE) + dwNumStrings * sizeof(HRESULT);
	if (!pResults || cbResults < need) return ERROR_INSUFFICIENT_BUFFER;
	memset(pResults, 0, need);
	pResults->wNumStrings = (WORD)dwNumStrings;
	pResults->pStringResult = (HRESULT*)(pResults + 1);
	return Complete(ov, ERROR_SUCCESS, 0);
}

// ---- downloadable content ------------------------------------------------------------
// #5360
XAPI(HRESULT) XLiveContentCreateEnumerator(DWORD cItems, VOID* pContentRetrievalInfo, DWORD* pcbBuffer, HANDLE* phContent)
{
	Log("XLiveContentCreateEnumerator(items %lu) -> empty list", cItems);
	if (!phContent) return E_POINTER;
	if (pcbBuffer) *pcbBuffer = cItems * 1024;
	*phContent = ObjCreate(OBJ_ENUM, "content");
	return S_OK;
}

// #5350
XAPI(HRESULT) XLiveContentCreateAccessHandle(DWORD dwTitleId, VOID* pContentInfo, DWORD dwLicenseInfoVersion, VOID* xebBuffer, DWORD dwOffset, HANDLE* phAccess, PXOVERLAPPED ov)
{
	Log("XLiveContentCreateAccessHandle -> no content");
	if (phAccess) *phAccess = nullptr;
	return E_FAIL;
}

// #5355
XAPI(HRESULT) XLiveContentGetPath(DWORD dwUserIndex, VOID* pContentInfo, WCHAR* pszPath, DWORD* pcchPath)
{
	Log("XLiveContentGetPath -> no content");
	return E_FAIL;
}

// #5356
XAPI(HRESULT) XLiveContentGetDisplayName(DWORD dwUserIndex, VOID* pContentInfo, WCHAR* pszDisplayName, DWORD* pcchDisplayName)
{
	Log("XLiveContentGetDisplayName -> no content");
	return E_FAIL;
}

// ---- marketplace ---------------------------------------------------------------------
// #5372
XAPI(DWORD) XMarketplaceCreateOfferEnumerator(DWORD dwUserIndex, DWORD dwOfferType, DWORD dwContentCategories, DWORD cItem, DWORD* pcbBuffer, HANDLE* phEnum)
{
	Log("XMarketplaceCreateOfferEnumerator(type %lu, items %lu) -> empty list", dwOfferType, cItem);
	if (!phEnum) return ERROR_INVALID_PARAMETER;
	if (pcbBuffer) *pcbBuffer = cItem * (sizeof(XMARKETPLACE_CONTENTOFFER_INFO) + 1024);
	*phEnum = ObjCreate(OBJ_ENUM, "offers");
	return ERROR_SUCCESS;
}

// #5376
XAPI(DWORD) XMarketplaceCreateOfferEnumeratorByOffering(DWORD dwUserIndex, DWORD cItem, CONST ULONGLONG* pqwOfferings, WORD cOfferings, DWORD* pcbBuffer, HANDLE* phEnum)
{
	Log("XMarketplaceCreateOfferEnumeratorByOffering(items %lu, offerings %u) -> empty list", cItem, cOfferings);
	if (!phEnum) return ERROR_INVALID_PARAMETER;
	if (pcbBuffer) *pcbBuffer = cItem * (sizeof(XMARKETPLACE_CONTENTOFFER_INFO) + 1024);
	*phEnum = ObjCreate(OBJ_ENUM, "offers");
	return ERROR_SUCCESS;
}

// #5374
XAPI(DWORD) XMarketplaceGetDownloadStatus(DWORD dwUserIndex, ULONGLONG qwOfferID, LPDWORD pdwResult)
{
	LOG_GATED("XMarketplaceGetDownloadStatus(offer %016llx) -> not found", qwOfferID);
	if (pdwResult) *pdwResult = ERROR_NOT_FOUND;
	return ERROR_NOT_FOUND;
}
