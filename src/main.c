#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <consoleapi.h>
#include "../resource.h"
#include <commctrl.h>
#include <shellapi.h>
#include <commdlg.h>
#include <strsafe.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <ctype.h>

#define ID_CHECK       1001
#define ID_SCAN        1002
#define ID_RESTORE     1003
#define ID_SFC         1004
#define ID_FULL        1005
#define ID_CLEAR       1006
#define ID_SAVE        1007
#define ID_CANCEL      1008
#define ID_VIEW        1009
#define APP_VERSION    L"1.0.7"
#define ID_LOG         2001
#define ID_STATUS      2002
#define ID_PROGRESS    2003
#define WM_APP_LOG     (WM_APP + 1)
#define WM_OPERATION_DONE (WM_APP + 2)
#define WM_APP_PROGRESS (WM_APP + 3)
#define WM_APP_PROGRESS_RESET (WM_APP + 4)
#define WM_APP_STAGE (WM_APP + 5)
#define ID_ABOUT 40001

#define COLOR_BG       RGB(243, 246, 250)
#define COLOR_HEADER   RGB(19, 34, 56)
#define COLOR_ACCENT   RGB(0, 120, 212)
#define COLOR_TEXT     RGB(32, 45, 61)
#define COLOR_MUTED    RGB(101, 116, 139)
#define COLOR_CARD     RGB(255, 255, 255)
#define COLOR_LOG_BG   RGB(16, 25, 39)
#define COLOR_LOG_TEXT RGB(224, 232, 242)

static HWND g_hwnd, g_log, g_status, g_progress;
static HWND g_buttons[5], g_title, g_subtitle, g_leftHeading, g_rightHeading;
static HWND g_hint, g_footer, g_clearButton, g_saveButton, g_viewButton, g_cancelButton, g_statusDot;
static HWND g_operationStatus;
static HWND g_logViewWindow, g_logViewEdit;
static wchar_t* g_eventLogBuffer = NULL;
static size_t g_eventLogLength = 0, g_eventLogCapacity = 0;
static HANDLE g_worker;
static HFONT g_font, g_fontBold, g_fontSmall, g_fontMono;
static HBRUSH g_bgBrush, g_cardBrush, g_logBrush, g_headerBrush;
static BOOL g_busy = FALSE;
static volatile LONG g_cancelRequested = 0;

static BOOL IsCancellationRequested(void);

static const wchar_t* GetOperationName(int operation)
{
    switch (operation) {
    case 0: return L"DISM CheckHealth";
    case 1: return L"DISM ScanHealth";
    case 2: return L"DISM RestoreHealth";
    case 3: return L"SFC /scannow";
    case 4: return L"Full repair sequence";
    default: return L"Unknown operation";
    }
}

typedef struct { int operation; } WORK_ARGS;

typedef struct {
    int id;
    const wchar_t* title;
    const wchar_t* description;
} OPERATION_INFO;

static const OPERATION_INFO g_operations[5] = {
    { ID_CHECK,   L"DISM  |  CheckHealth",   L"Quickly checks whether component-store corruption is already flagged." },
    { ID_SCAN,    L"DISM  |  ScanHealth",    L"Performs a more detailed scan of the Windows component store." },
    { ID_RESTORE, L"DISM  |  RestoreHealth", L"Attempts to repair the component store using Windows repair sources." },
    { ID_SFC,     L"SFC  |  ScanNow",        L"Scans protected Windows system files and repairs integrity violations." },
    { ID_FULL,    L"Run full repair sequence", L"CheckHealth, ScanHealth, RestoreHealth, then SFC /scannow." }
};

/* Log destinations: 0 = main log and View Log, 1 = main log only. */
static void PostLogText(const wchar_t* text, WPARAM destination)
{
    size_t len;
    wchar_t* copy;
    if (!text || !g_hwnd) return;
    len = wcslen(text);
    copy = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, (len + 1) * sizeof(wchar_t));
    if (!copy) return;
    memcpy(copy, text, (len + 1) * sizeof(wchar_t));
    if (!PostMessageW(g_hwnd, WM_APP_LOG, destination, (LPARAM)copy))
        HeapFree(GetProcessHeap(), 0, copy);
}

static void LogText(const wchar_t* text)
{
    PostLogText(text, 0);
}

/* Progress updates remain visible in the main window but are omitted from View Log. */
static void LogMainProgressText(const wchar_t* text)
{
    PostLogText(text, 1);
}

/* Update the visible operation indicator on the UI thread. */
static void PostOperationStage(const wchar_t* text)
{
    size_t len;
    wchar_t* copy;
    if (!text || !g_hwnd) return;
    len = wcslen(text);
    copy = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, (len + 1) * sizeof(wchar_t));
    if (!copy) return;
    memcpy(copy, text, (len + 1) * sizeof(wchar_t));
    if (!PostMessageW(g_hwnd, WM_APP_STAGE, 0, (LPARAM)copy))
        HeapFree(GetProcessHeap(), 0, copy);
}

static BOOL IsProgressLine(const wchar_t* line, wchar_t* value, size_t valueCount)
{
    const wchar_t* percent;
    const wchar_t* start;
    size_t length;

    if (!line || !value || valueCount == 0) return FALSE;
    percent = wcschr(line, L'%');
    if (!percent) return FALSE;

    start = percent;
    while (start > line && ((start[-1] >= L'0' && start[-1] <= L'9') || start[-1] == L'.'))
        --start;
    if (start == percent) return FALSE;

    length = (size_t)(percent - start);
    if (length >= valueCount) return FALSE;
    memcpy(value, start, length * sizeof(wchar_t));
    value[length] = L'\0';
    return TRUE;
}

static BOOL g_progressHasValue = FALSE;

/* Switch the common-controls progress bar between marquee and percentage modes. */
static void SetProgressMarqueeMode(BOOL marquee)
{
    LONG_PTR style;
    if (!g_progress || !IsWindow(g_progress)) return;

    style = GetWindowLongPtrW(g_progress, GWL_STYLE);
    if (marquee) style |= PBS_MARQUEE;
    else style &= ~((LONG_PTR)PBS_MARQUEE);
    SetWindowLongPtrW(g_progress, GWL_STYLE, style);
    SetWindowPos(g_progress, NULL, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    SendMessageW(g_progress, PBM_SETMARQUEE, marquee ? TRUE : FALSE, marquee ? 35 : 0);
}

/* Best-effort recognition of standard English DISM/SFC result messages.
   Unknown/localized output is never guessed; the raw diagnostic text remains in the log. */
#define DIAG_NONE 0
#define DIAG_DISM_HEALTHY 1
#define DIAG_DISM_REPAIRABLE 2
#define DIAG_DISM_NONREPAIRABLE 3
#define DIAG_DISM_REPAIR_SUCCESS 4
#define DIAG_SFC_CLEAN 5
#define DIAG_SFC_REPAIRED 6
#define DIAG_SFC_PARTIAL 7
#define DIAG_SFC_FAILED 8
#define DIAG_SOURCE_MISSING 9
#define DIAG_OTHER_ERROR 10
#define DIAG_DISM_FAILED 11
static volatile LONG g_detectedDiagnostic = DIAG_NONE;
static LARGE_INTEGER g_dismLogStartOffset;
static BOOL g_dismLogStartOffsetValid = FALSE;
static DWORD g_dismLogErrorCode = 0;
static LARGE_INTEGER g_sfcCbsStartOffset;
static BOOL g_sfcCbsStartOffsetValid = FALSE;

typedef struct {
    BOOL sawSrRecords;
    BOOL sawVerifyComplete;
    BOOL sawCorruption;
    BOOL sawRepairAttempt;
    BOOL sawRepairComplete;
    BOOL sawUnrepairable;
    DWORD srRecordCount;
} SFC_CBS_RESULT;

static void CaptureSfcCbsStartOffset(void)
{
    HANDLE file;
    LARGE_INTEGER size;
    g_sfcCbsStartOffset.QuadPart = 0;
    g_sfcCbsStartOffsetValid = FALSE;
    file = CreateFileW(L"C:\\Windows\\Logs\\CBS\\CBS.log", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    if (GetFileSizeEx(file, &size)) {
        g_sfcCbsStartOffset = size;
        g_sfcCbsStartOffsetValid = TRUE;
    }
    CloseHandle(file);
}

static void AnalyzeCbsLine(char* line, SFC_CBS_RESULT* result)
{
    char lower[8192];
    size_t i, n;
    if (!line || !result) return;
    n = strlen(line);
    if (n >= sizeof(lower)) n = sizeof(lower) - 1;
    for (i = 0; i < n; ++i) lower[i] = (char)tolower((unsigned char)line[i]);
    lower[n] = '\0';
    if (!strstr(lower, "[sr]")) return;
    result->sawSrRecords = TRUE;
    ++result->srRecordCount;
    if (strstr(lower, "verify complete")) result->sawVerifyComplete = TRUE;
    if ((strstr(lower, "corrupt") || strstr(lower, "corruption")) &&
        !strstr(lower, "no corruption") && !strstr(lower, "no corrupt"))
        result->sawCorruption = TRUE;
    if (strstr(lower, "repairing corrupted file") || strstr(lower, "repairing corrupted"))
        result->sawRepairAttempt = TRUE;
    if (strstr(lower, "repair complete") || strstr(lower, "successfully repaired"))
        result->sawRepairComplete = TRUE;
    if (strstr(lower, "cannot repair") || strstr(lower, "could not repair") ||
        strstr(lower, "unable to repair")) result->sawUnrepairable = TRUE;
}

/* Read only CBS records appended during this SFC run. The parser uses the
   language-neutral [SR] servicing records and deliberately returns UNKNOWN
   when the available records do not prove a complete result. */
static BOOL ReadSfcCbsResult(SFC_CBS_RESULT* result)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    LARGE_INTEGER size, start;
    char* chunk = NULL;
    char* line = NULL;
    DWORD got, lineLength = 0, i;
    ULONGLONG remaining;
    BOOL success = FALSE;
    if (!result) return FALSE;
    ZeroMemory(result, sizeof(*result));
    chunk = (char*)HeapAlloc(GetProcessHeap(), 0, 65536);
    line = (char*)HeapAlloc(GetProcessHeap(), 0, 8192);
    if (!chunk || !line) goto cleanup;
    file = CreateFileW(L"C:\\Windows\\Logs\\CBS\\CBS.log", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) goto cleanup;
    if (!GetFileSizeEx(file, &size)) goto cleanup;
    start.QuadPart = 0;
    if (g_sfcCbsStartOffsetValid && size.QuadPart >= g_sfcCbsStartOffset.QuadPart)
        start = g_sfcCbsStartOffset;
    /* If CBS.log rotated during the scan, inspect the current file from its start. */
    if (size.QuadPart > 16LL * 1024LL * 1024LL && start.QuadPart == 0)
        start.QuadPart = size.QuadPart - 16LL * 1024LL * 1024LL;
    if (!SetFilePointerEx(file, start, NULL, FILE_BEGIN)) goto cleanup;
    remaining = (ULONGLONG)(size.QuadPart - start.QuadPart);
    while (remaining > 0) {
        DWORD request = remaining < 65536 ? (DWORD)remaining : 65536;
        if (!ReadFile(file, chunk, request, &got, NULL) || got == 0) break;
        remaining -= got;
        for (i = 0; i < got; ++i) {
            char ch = chunk[i];
            if (ch == '\n' || ch == '\r') {
                if (lineLength) {
                    line[lineLength] = '\0';
                    AnalyzeCbsLine(line, result);
                    lineLength = 0;
                }
            }
            else if (lineLength + 1 < 8192) line[lineLength++] = ch;
            else lineLength = 0;
        }
    }
    if (lineLength) { line[lineLength] = '\0'; AnalyzeCbsLine(line, result); }
    success = result->sawSrRecords;
cleanup:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (chunk) HeapFree(GetProcessHeap(), 0, chunk);
    if (line) HeapFree(GetProcessHeap(), 0, line);
    return success;
}

static int ClassifySfcFromCbs(void)
{
    SFC_CBS_RESULT result;
    if (!ReadSfcCbsResult(&result)) return DIAG_NONE;
    if (result.sawUnrepairable) return DIAG_SFC_PARTIAL;
    if (result.sawCorruption && result.sawRepairComplete) return DIAG_SFC_REPAIRED;
    if (result.sawCorruption || result.sawRepairAttempt) return DIAG_NONE;
    if (result.sawVerifyComplete) return DIAG_SFC_CLEAN;
    return DIAG_NONE;
}

/* Capture the DISM log boundary so diagnostics are limited to the current command. */
static void CaptureDismLogStartOffset(void)
{
    HANDLE file;
    LARGE_INTEGER size;
    g_dismLogStartOffset.QuadPart = 0;
    g_dismLogStartOffsetValid = FALSE;
    g_dismLogErrorCode = 0;
    file = CreateFileW(L"C:\\Windows\\Logs\\DISM\\dism.log", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    if (GetFileSizeEx(file, &size)) {
        g_dismLogStartOffset = size;
        g_dismLogStartOffsetValid = TRUE;
    }
    CloseHandle(file);
}

static int HexValueA(unsigned char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* Find an HRESULT on a DISM log line containing an error/failure marker.
   Both ANSI/UTF-8-like and UTF-16LE byte layouts are handled. */
static DWORD FindDismErrorCodeInLine(const BYTE* line, DWORD length)
{
    DWORD i;
    BOOL hasErrorWord = FALSE;
    for (i = 0; i + 4 < length; ++i) {
        if ((line[i] == 'e' || line[i] == 'E') &&
            (line[i + 1] == 'r' || line[i + 1] == 'R') &&
            (line[i + 2] == 'r' || line[i + 2] == 'R') &&
            (line[i + 3] == 'o' || line[i + 3] == 'O') &&
            (line[i + 4] == 'r' || line[i + 4] == 'R')) {
            hasErrorWord = TRUE; break;
        }
        if (i + 11 < length && (line[i] == 'e' || line[i] == 'E') && line[i + 1] == 0 &&
            (line[i + 2] == 'r' || line[i + 2] == 'R') && line[i + 3] == 0 &&
            (line[i + 4] == 'r' || line[i + 4] == 'R') && line[i + 5] == 0 &&
            (line[i + 6] == 'o' || line[i + 6] == 'O') && line[i + 7] == 0 &&
            (line[i + 8] == 'r' || line[i + 8] == 'R') && line[i + 9] == 0) {
            hasErrorWord = TRUE; break;
        }
    }
    if (!hasErrorWord) return 0;
    for (i = 0; i + 9 < length; ++i) {
        DWORD value = 0;
        int j, nibble;
        BOOL wide = (i + 19 < length && line[i] == '0' && line[i + 1] == 0 && line[i + 2] == 'x' && line[i + 3] == 0);
        if (wide) {
            for (j = 0; j < 8; ++j) {
                nibble = HexValueA(line[i + 4 + (DWORD)j * 2]);
                if (nibble < 0 || line[i + 5 + (DWORD)j * 2] != 0) break;
                value = (value << 4) | (DWORD)nibble;
            }
            if (j == 8) return value;
        }
        else if (line[i] == '0' && line[i + 1] == 'x') {
            for (j = 0; j < 8; ++j) {
                nibble = HexValueA(line[i + 2 + (DWORD)j]);
                if (nibble < 0) break;
                value = (value << 4) | (DWORD)nibble;
            }
            if (j == 8) return value;
        }
    }
    return 0;
}

static DWORD ReadDismLogErrorCode(void)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    LARGE_INTEGER size, start;
    BYTE* chunk = NULL;
    BYTE* line = NULL;
    DWORD got, i, lineLength = 0;
    ULONGLONG remaining;
    DWORD found = 0;
    chunk = (BYTE*)HeapAlloc(GetProcessHeap(), 0, 32768);
    line = (BYTE*)HeapAlloc(GetProcessHeap(), 0, 8192);
    if (!chunk || !line) goto cleanup;
    file = CreateFileW(L"C:\\Windows\\Logs\\DISM\\dism.log", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) goto cleanup;
    if (!GetFileSizeEx(file, &size)) goto cleanup;
    start.QuadPart = 0;
    if (g_dismLogStartOffsetValid && size.QuadPart >= g_dismLogStartOffset.QuadPart)
        start = g_dismLogStartOffset;
    else goto cleanup; /* Do not risk classifying an old error from an unrelated DISM run. */
    if (!SetFilePointerEx(file, start, NULL, FILE_BEGIN)) goto cleanup;
    remaining = (ULONGLONG)(size.QuadPart - start.QuadPart);
    while (remaining > 0) {
        DWORD request = remaining < 32768 ? (DWORD)remaining : 32768;
        if (!ReadFile(file, chunk, request, &got, NULL) || got == 0) break;
        remaining -= got;
        for (i = 0; i < got; ++i) {
            BYTE ch = chunk[i];
            if (ch == '\n' || ch == '\r') {
                if (lineLength) {
                    DWORD code = FindDismErrorCodeInLine(line, lineLength);
                    if (code) found = code;
                    lineLength = 0;
                }
            }
            else if (lineLength < 8192) line[lineLength++] = ch;
            else lineLength = 0;
        }
    }
    if (lineLength) {
        DWORD code = FindDismErrorCodeInLine(line, lineLength);
        if (code) found = code;
    }
cleanup:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (chunk) HeapFree(GetProcessHeap(), 0, chunk);
    if (line) HeapFree(GetProcessHeap(), 0, line);
    return found;
}

static const wchar_t* DescribeDismErrorCode(DWORD code)
{
    switch (code) {
    case 0x800F081F: return L"The required repair source files could not be found. Check the repair source and Windows Update connectivity.";
    case 0x800F0906: return L"The source files could not be downloaded. Check network access and Windows Update availability.";
    case 0x800F0954: return L"The repair operation could not use the configured update source. Review Windows Update or WSUS policy settings.";
    case 0x800F0831: return L"A required component manifest is missing or damaged. Review the DISM and CBS servicing logs.";
    case 0x800F0922: return L"The servicing operation failed. Review available disk space, servicing prerequisites, and the DISM log.";
    default: return L"DISM reported an HRESULT that is not in the built-in explanation list. Review the DISM log for details.";
    }
}

static void AnalyzeDiagnosticLine(const wchar_t* line)
{
    wchar_t lower[2048];
    size_t i, n;
    int detected = DIAG_NONE;
    if (!line) return;
    n = wcslen(line);
    if (n >= _countof(lower)) n = _countof(lower) - 1;
    for (i = 0; i < n; ++i) lower[i] = (wchar_t)towlower(line[i]);
    lower[n] = L'\0';

    if (wcsstr(lower, L"no component store corruption detected")) detected = DIAG_DISM_HEALTHY;
    else if (wcsstr(lower, L"the component store is repairable")) detected = DIAG_DISM_REPAIRABLE;
    else if (wcsstr(lower, L"the component store cannot be repaired")) detected = DIAG_DISM_NONREPAIRABLE;
    else if (wcsstr(lower, L"the restore operation completed successfully")) detected = DIAG_DISM_REPAIR_SUCCESS;
    else if (wcsstr(lower, L"windows resource protection did not find any integrity violations")) detected = DIAG_SFC_CLEAN;
    else if (wcsstr(lower, L"windows resource protection found corrupt files and successfully repaired them")) detected = DIAG_SFC_REPAIRED;
    else if (wcsstr(lower, L"windows resource protection found corrupt files but was unable to fix some of them")) detected = DIAG_SFC_PARTIAL;
    else if (wcsstr(lower, L"windows resource protection could not perform the requested operation")) detected = DIAG_SFC_FAILED;
    else if (wcsstr(lower, L"the source files could not be found") || wcsstr(lower, L"source files could not be found")) detected = DIAG_SOURCE_MISSING;
    else if (wcsstr(lower, L"error: 0x") || wcsstr(lower, L"error code")) detected = DIAG_OTHER_ERROR;
    if (detected != DIAG_NONE) InterlockedExchange(&g_detectedDiagnostic, detected);
}

static void LogDiagnosticSummary(const wchar_t* label, DWORD exitCode)
{
    int d = (int)InterlockedCompareExchange(&g_detectedDiagnostic, DIAG_NONE, DIAG_NONE);
    BOOL isSfc = label && wcsstr(label, L"SFC") != NULL;
    BOOL isDism = label && wcsstr(label, L"DISM") != NULL;
    if (isDism && (exitCode != 0 || d == DIAG_NONE || d == DIAG_OTHER_ERROR)) {
        g_dismLogErrorCode = ReadDismLogErrorCode();
        if (g_dismLogErrorCode) d = DIAG_DISM_FAILED;
        else if (exitCode != 0 && d != DIAG_SOURCE_MISSING) d = DIAG_OTHER_ERROR;
    }
    if (isSfc && (d == DIAG_NONE || d == DIAG_SFC_CLEAN)) {
        int cbsDiagnostic = ClassifySfcFromCbs();
        if (cbsDiagnostic != DIAG_NONE) d = cbsDiagnostic;
    }
    LogText(L"--- Diagnostic summary ---");
    if (d == DIAG_SOURCE_MISSING) {
        LogText(L"Finding: Required repair source files could not be found.");
        LogText(L"Suggested action: Check Windows Update connectivity or provide a matching Windows repair source.");
    }
    else if (d == DIAG_DISM_HEALTHY) LogText(L"Finding: DISM reported no component store corruption.");
    else if (d == DIAG_DISM_REPAIRABLE) LogText(L"Finding: DISM reported component store corruption that is repairable.");
    else if (d == DIAG_DISM_NONREPAIRABLE) LogText(L"Finding: DISM reported component store corruption that it cannot repair.");
    else if (d == DIAG_DISM_REPAIR_SUCCESS) LogText(L"Finding: DISM reported that the restore operation completed successfully.");
    else if (d == DIAG_DISM_FAILED) {
        wchar_t codeLine[128];
        StringCchPrintfW(codeLine, _countof(codeLine), L"DISM HRESULT: 0x%08lX", g_dismLogErrorCode);
        LogText(L"Finding: DISM reported an error during the current operation.");
        LogText(DescribeDismErrorCode(g_dismLogErrorCode));
        LogText(codeLine);
        LogText(L"Technical log: C:\\Windows\\Logs\\DISM\\dism.log");
    }
    else if (d == DIAG_SFC_CLEAN) LogText(L"Finding: SFC reported no Windows system-file integrity violations.");
    else if (d == DIAG_SFC_REPAIRED) LogText(L"Finding: SFC found corrupt system files and successfully repaired them.");
    else if (d == DIAG_SFC_PARTIAL) {
        LogText(L"Finding: SFC found corrupt system files but could not repair some of them.");
        LogText(L"Suggested action: Run DISM RestoreHealth, then run SFC /scannow again.");
        LogText(L"Additional technical details are recorded in the Windows servicing logs.");
    }
    else if (d == DIAG_SFC_FAILED) {
        LogText(L"Finding: SFC could not complete the requested operation.");
        LogText(L"Suggested action: Review the error details. If the problem persists, run the scan from Windows Recovery Environment.");
        LogText(L"Additional technical details are recorded in the Windows servicing logs.");
    }
    else if (exitCode != 0) {
        LogText(L"Finding: The command returned a non-zero exit code; the specific cause was not identified automatically.");
        if (isSfc) {
            LogText(L"Additional technical details are recorded in the Windows servicing logs.");
        }
        else {
            LogText(L"Technical log: C:\\Windows\\Logs\\DISM\\dism.log");
        }
    }
    else if (isSfc) {
        LogText(L"Finding: SFC scan completed successfully.");
        LogText(L"The exact integrity result was not available for automatic classification.");
    }
    else {
        LogText(L"Finding: The process completed with exit code 0. No specific health result was recognized in its output.");
        LogText(L"Technical log: C:\\Windows\\Logs\\DISM\\dism.log");
    }
    if (exitCode != 0 || d == DIAG_SFC_PARTIAL || d == DIAG_SFC_FAILED ||
        d == DIAG_DISM_REPAIRABLE || d == DIAG_DISM_NONREPAIRABLE || d == DIAG_DISM_FAILED || d == DIAG_SOURCE_MISSING || d == DIAG_OTHER_ERROR) {
        LogText(L"Note: Review the raw command output above for full technical details.");
    }
}

static void FlushCommandOutputLine(const wchar_t* line, wchar_t* lastProgressValue, size_t valueCount)
{
    wchar_t currentProgress[32];
    const wchar_t* p = line;

    if (!line) return;
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'\0') return;

    if (IsProgressLine(p, currentProgress, valueCount)) {
        double numericProgress;
        int percentage;
        if (wcscmp(currentProgress, lastProgressValue) == 0) return;
        StringCchCopyW(lastProgressValue, valueCount, currentProgress);
        numericProgress = _wtof(currentProgress);
        percentage = (int)(numericProgress + 0.5);
        if (percentage >= 0 && percentage <= 100 && g_hwnd)
            PostMessageW(g_hwnd, WM_APP_PROGRESS, (WPARAM)percentage, 0);
        LogMainProgressText(p);
        return;
    }

    lastProgressValue[0] = L'\0';
    AnalyzeDiagnosticLine(p);
    LogText(p);
}

static void ProcessCommandOutput(const wchar_t* text, size_t count,
    wchar_t* line, size_t lineCount,
    size_t* lineLength, wchar_t* lastProgressValue,
    size_t progressValueCount)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        wchar_t ch = text[i];
        if (ch == L'\r' || ch == L'\n') {
            line[*lineLength] = L'\0';
            FlushCommandOutputLine(line, lastProgressValue, progressValueCount);
            *lineLength = 0;
        }
        else if (*lineLength + 1 < lineCount) {
            line[(*lineLength)++] = ch;
        }
        else {
            line[*lineLength] = L'\0';
            FlushCommandOutputLine(line, lastProgressValue, progressValueCount);
            *lineLength = 0;
            line[(*lineLength)++] = ch;
        }
    }
}

/* Force a complete repaint after scrolling the native EDIT log controls.
   This avoids stale text fragments on some Windows/DPI/display combinations. */
static LRESULT CALLBACK LogEditSubclassProc(HWND hwnd, UINT message,
    WPARAM wParam, LPARAM lParam, UINT_PTR subclassId, DWORD_PTR refData)
{
    (void)refData; /* Required by the subclass callback signature. */
    LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);

    switch (message) {
    case WM_VSCROLL:
    case WM_HSCROLL:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_KEYUP:
        RedrawWindow(hwnd, NULL, NULL,
            RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, LogEditSubclassProc, subclassId);
        break;
    }

    return result;
}

static void AppendEventLogBuffer(const wchar_t* text)
{
    size_t addLength, required, newCapacity;
    wchar_t* resized;
    if (!text) return;
    addLength = wcslen(text) + 2; /* text plus CR/LF */
    required = g_eventLogLength + addLength + 1;
    if (required > g_eventLogCapacity) {
        newCapacity = g_eventLogCapacity ? g_eventLogCapacity : 4096;
        while (newCapacity < required && newCapacity < (((size_t)-1) / sizeof(wchar_t)) / 2)
            newCapacity *= 2;
        if (newCapacity < required) return;
        if (g_eventLogBuffer)
            resized = (wchar_t*)HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                g_eventLogBuffer, newCapacity * sizeof(wchar_t));
        else
            resized = (wchar_t*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                newCapacity * sizeof(wchar_t));
        if (!resized) return;
        g_eventLogBuffer = resized;
        g_eventLogCapacity = newCapacity;
    }
    memcpy(g_eventLogBuffer + g_eventLogLength, text, (addLength - 2) * sizeof(wchar_t));
    g_eventLogLength += addLength - 2;
    g_eventLogBuffer[g_eventLogLength++] = L'\r';
    g_eventLogBuffer[g_eventLogLength++] = L'\n';
    g_eventLogBuffer[g_eventLogLength] = L'\0';
}

static void ClearEventLogBuffer(void)
{
    g_eventLogLength = 0;
    if (g_eventLogBuffer) g_eventLogBuffer[0] = L'\0';
}

static void AppendLogOnUiThread(const wchar_t* text)
{
    int n;
    if (!text) return;
    AppendEventLogBuffer(text);
    if (!g_log) return;
    n = GetWindowTextLengthW(g_log);
    SendMessageW(g_log, EM_SETSEL, (WPARAM)n, (LPARAM)n);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)text);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
    SendMessageW(g_log, EM_SCROLLCARET, 0, 0);
    if (g_logViewEdit) {
        int vn = GetWindowTextLengthW(g_logViewEdit);
        SendMessageW(g_logViewEdit, EM_SETSEL, (WPARAM)vn, (LPARAM)vn);
        SendMessageW(g_logViewEdit, EM_REPLACESEL, FALSE, (LPARAM)text);
        SendMessageW(g_logViewEdit, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
        SendMessageW(g_logViewEdit, EM_SCROLLCARET, 0, 0);
    }
}

static void SetBusy(BOOL busy)
{
    int i;
    g_busy = busy;
    for (i = 0; i < 5; ++i)
        if (g_buttons[i]) EnableWindow(g_buttons[i], !busy);
    if (g_clearButton) EnableWindow(g_clearButton, !busy);
    if (g_saveButton) EnableWindow(g_saveButton, !busy);
    if (g_cancelButton) {
        EnableWindow(g_cancelButton, busy && !IsCancellationRequested());
        ShowWindow(g_cancelButton, busy ? SW_SHOW : SW_HIDE);
    }
    if (g_progress) {
        g_progressHasValue = FALSE;
        SendMessageW(g_progress, PBM_SETRANGE32, 0, 100);
        SendMessageW(g_progress, PBM_SETPOS, 0, 0);
        SetProgressMarqueeMode(busy);
        ShowWindow(g_progress, busy ? SW_SHOW : SW_HIDE);
    }
    if (g_status) SetWindowTextW(g_status, busy ? L"Running - do not shut down Windows" : L"Ready");
    if (!busy && g_operationStatus)
        SetWindowTextW(g_operationStatus, L"READY  |  Select an operation");
    if (g_statusDot) InvalidateRect(g_statusDot, NULL, TRUE);
}

static BOOL RunCommand(const wchar_t* exe, const wchar_t* args, const wchar_t* label)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t cmd[1024], line[256];
    wchar_t* outputLine = NULL;
    wchar_t* wide = NULL;
    wchar_t lastProgressValue[32] = L"";
    size_t outputLineLength = 0;
    DWORD exitCode = 1;
    BOOL success = FALSE;

    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    InterlockedExchange(&g_detectedDiagnostic, DIAG_NONE);
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_PROGRESS_RESET, 0, 0);

    outputLine = (wchar_t*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096 * sizeof(wchar_t));
    wide = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, 4096 * sizeof(wchar_t));
    if (!outputLine || !wide) {
        LogText(L"ERROR: Not enough memory to capture command output.");
        goto cleanup;
    }

    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        StringCchPrintfW(line, 256, L"ERROR: Cannot create output pipe. Windows error: %lu", GetLastError());
        LogText(line);
        goto cleanup;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    if (FAILED(StringCchPrintfW(cmd, 1024, L"\"%s\" %s", exe, args))) {
        LogText(L"ERROR: Command line is too long.");
        goto cleanup;
    }

    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    if (label && wcsstr(label, L"SFC")) CaptureSfcCbsStartOffset();
    if (label && wcsstr(label, L"DISM")) CaptureDismLogStartOffset();
    PostOperationStage(label);
    LogText(L"");
    LogText(label);
    StringCchPrintfW(line, 256, L"Executable: %s", exe);
    LogText(line);
    StringCchPrintfW(line, 256, L"Arguments: %s", args);
    LogText(line);
    LogText(L"Starting process...");

    if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        StringCchPrintfW(line, 256, L"ERROR: Process start failed. Windows error: %lu", GetLastError());
        LogText(line);
        goto cleanup;
    }

    CloseHandle(wr);
    wr = NULL;

    for (;;) {
        char bytes[2048];
        DWORD got = 0;
        BOOL readOk = ReadFile(rd, bytes, sizeof(bytes), &got, NULL);
        if (readOk && got > 0) {
            int count = MultiByteToWideChar(CP_OEMCP, 0, bytes, (int)got, wide, 4095);
            if (count <= 0)
                count = MultiByteToWideChar(CP_ACP, 0, bytes, (int)got, wide, 4095);
            if (count > 0) {
                ProcessCommandOutput(wide, (size_t)count, outputLine,
                    4096, &outputLineLength,
                    lastProgressValue, _countof(lastProgressValue));
            }
        }
        else {
            if (!readOk && GetLastError() == ERROR_BROKEN_PIPE) break;
            if (!readOk) break;
        }
    }
    if (outputLineLength > 0) {
        outputLine[outputLineLength] = L'\0';
        FlushCommandOutputLine(outputLine, lastProgressValue, _countof(lastProgressValue));
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &exitCode)) exitCode = 1;

    StringCchPrintfW(line, 256, L"Process exit code: %lu", exitCode);
    LogText(line);
    success = (exitCode == 0);
    LogText(success ? L"Command completed successfully." :
        L"ERROR: Command returned a non-zero exit code. Review the diagnostic output above and the Windows servicing logs for details.");
    LogDiagnosticSummary(label, exitCode);

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

cleanup:
    if (wr) CloseHandle(wr);
    if (rd) CloseHandle(rd);
    if (wide) HeapFree(GetProcessHeap(), 0, wide);
    if (outputLine) HeapFree(GetProcessHeap(), 0, outputLine);
    return success;
}

static BOOL RunDism(const wchar_t* args, const wchar_t* label)
{
    wchar_t localizedArgs[1024];

    /* Force DISM command-line messages to English so result recognition is independent
       of the installed Windows display language. This does not change Windows language settings. */
    if (!args || FAILED(StringCchPrintfW(localizedArgs, _countof(localizedArgs), L"%s /English", args))) {
        LogText(L"ERROR: Could not prepare the DISM command-line arguments.");
        return FALSE;
    }

    return RunCommand(L"C:\\Windows\\System32\\dism.exe", localizedArgs, label);
}

static void StripAndProcessTerminalText(const wchar_t* input, size_t count,
    wchar_t* line, size_t lineCount, size_t* lineLength,
    wchar_t* lastProgressValue, size_t progressValueCount, int* escapeState)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        wchar_t ch = input[i];
        if (*escapeState == 1) {
            *escapeState = (ch == L'[') ? 2 : 0; /* CSI sequences are stripped; other escapes are ignored. */
            continue;
        }
        if (*escapeState == 2) {
            if (ch >= L'@' && ch <= L'~') *escapeState = 0;
            continue;
        }
        if (ch == 0x1B) { *escapeState = 1; continue; }
        if (ch == L'\b') { if (*lineLength) --(*lineLength); continue; }
        if (ch == L'\r' || ch == L'\n') {
            line[*lineLength] = L'\0';
            FlushCommandOutputLine(line, lastProgressValue, progressValueCount);
            *lineLength = 0;
        }
        else if (*lineLength + 1 < lineCount) {
            line[(*lineLength)++] = ch;
        }
    }
}

static BOOL RunSfcConPty(void)
{
    HANDLE inputRead = NULL, inputWrite = NULL, outputRead = NULL, outputWrite = NULL;
    HPCON pseudoConsole = NULL;
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    SIZE_T attributeSize = 0;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = NULL;
    wchar_t commandLine[] = L"\"C:\\Windows\\System32\\sfc.exe\" /scannow";
    wchar_t line[256], lastProgressValue[32] = L"";
    wchar_t* outputLine = NULL;
    wchar_t* wide = NULL;
    size_t outputLineLength = 0;
    int escapeState = 0;
    BOOL success = FALSE, attributesInitialized = FALSE;
    DWORD exitCode = 1;
    HRESULT hr;
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    typedef HRESULT(WINAPI* PFN_CREATE_PSEUDOCONSOLE)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
    typedef void (WINAPI* PFN_CLOSE_PSEUDOCONSOLE)(HPCON);
    PFN_CREATE_PSEUDOCONSOLE pCreatePseudoConsole = kernel32 ?
        (PFN_CREATE_PSEUDOCONSOLE)GetProcAddress(kernel32, "CreatePseudoConsole") : NULL;
    PFN_CLOSE_PSEUDOCONSOLE pClosePseudoConsole = kernel32 ?
        (PFN_CLOSE_PSEUDOCONSOLE)GetProcAddress(kernel32, "ClosePseudoConsole") : NULL;
    COORD consoleSize;

    ZeroMemory(&si, sizeof(si)); ZeroMemory(&pi, sizeof(pi));
    InterlockedExchange(&g_detectedDiagnostic, DIAG_NONE);
    CaptureSfcCbsStartOffset();
    PostOperationStage(L"SFC /scannow");
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_PROGRESS_RESET, 0, 0);
    outputLine = (wchar_t*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096 * sizeof(wchar_t));
    wide = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, 4096 * sizeof(wchar_t));
    if (!outputLine || !wide) {
        LogText(L"ERROR: Not enough memory to capture SFC output.");
        goto cleanup;
    }
    si.StartupInfo.cb = sizeof(si);
    if (!CreatePipe(&inputRead, &inputWrite, NULL, 0) ||
        !CreatePipe(&outputRead, &outputWrite, NULL, 0)) {
        LogText(L"ERROR: Could not create the SFC pseudo-console pipes.");
        goto cleanup;
    }
    if (!pCreatePseudoConsole || !pClosePseudoConsole) {
        LogText(L"Windows pseudo-console support is unavailable on this Windows version.");
        LogText(L"Falling back to redirected SFC output; percentage reporting may not be available.");
        goto fallback;
    }
    consoleSize.X = 120; consoleSize.Y = 30;
    hr = pCreatePseudoConsole(consoleSize, inputRead, outputWrite, 0, &pseudoConsole);
    if (FAILED(hr)) {
        StringCchPrintfW(line, 256, L"ERROR: Windows pseudo-console initialization failed (0x%08lX).", (DWORD)hr);
        LogText(line);
        LogText(L"Falling back to redirected SFC output; percentage reporting may not be available.");
        goto fallback;
    }
    CloseHandle(inputRead); inputRead = NULL;
    CloseHandle(outputWrite); outputWrite = NULL;
    /* Keep inputWrite open for the entire ConPTY session. Closing the input
       pipe immediately can deliver an end-of-input condition to the pseudo
       console and cause console applications such as SFC to terminate with
       STATUS_CONTROL_C_EXIT (0xC000013A) on some Windows builds. */

    InitializeProcThreadAttributeList(NULL, 1, 0, &attributeSize);
    attributes = (LPPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, attributeSize);
    if (!attributes || !InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize)) {
        LogText(L"ERROR: Could not initialize the SFC pseudo-console process attributes.");
        goto cleanup;
    }
    attributesInitialized = TRUE;
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
        pseudoConsole, sizeof(pseudoConsole), NULL, NULL)) {
        LogText(L"ERROR: Could not attach SFC to the Windows pseudo-console.");
        goto cleanup;
    }
    si.lpAttributeList = attributes;
    LogText(L""); LogText(L"SFC /scannow");
    LogText(L"Executable: C:\\Windows\\System32\\sfc.exe");
    LogText(L"Arguments: /scannow");
    LogText(L"Starting process with Windows pseudo-console to capture SFC progress...");
    if (!CreateProcessW(NULL, commandLine, NULL, NULL, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
        NULL, NULL, &si.StartupInfo, &pi)) {
        StringCchPrintfW(line, 256, L"ERROR: SFC process start failed. Windows error: %lu", GetLastError());
        LogText(line); goto cleanup;
    }
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(outputRead, NULL, 0, NULL, &available, NULL)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) break;
            if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
            continue;
        }
        if (available > 0) {
            char bytes[4096]; DWORD got = 0;
            DWORD request = available < sizeof(bytes) ? available : (DWORD)sizeof(bytes);
            if (ReadFile(outputRead, bytes, request, &got, NULL) && got) {
                int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)got, wide, 4095);
                if (chars <= 0) chars = MultiByteToWideChar(CP_OEMCP, 0, bytes, (int)got, wide, 4095);
                if (chars > 0) StripAndProcessTerminalText(wide, (size_t)chars,
                    outputLine, 4096, &outputLineLength,
                    lastProgressValue, _countof(lastProgressValue), &escapeState);
            }
        }
        else if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
            break;
        }
    }
    if (outputLineLength) {
        outputLine[outputLineLength] = L'\0';
        FlushCommandOutputLine(outputLine, lastProgressValue, _countof(lastProgressValue));
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &exitCode)) exitCode = 1;
    StringCchPrintfW(line, 256, L"Process exit code: %lu", exitCode); LogText(line);
    success = (exitCode == 0);
    LogText(success ? L"Command completed successfully." :
        L"ERROR: Command returned a non-zero exit code. Review the diagnostic output above and the Windows servicing logs for details.");
    LogDiagnosticSummary(L"SFC /scannow", exitCode);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    /* The child has exited; it is now safe to close the ConPTY input side. */
    if (inputWrite) { CloseHandle(inputWrite); inputWrite = NULL; }
    goto cleanup;

fallback:
    if (pseudoConsole && pClosePseudoConsole) { pClosePseudoConsole(pseudoConsole); pseudoConsole = NULL; }
    if (inputRead) { CloseHandle(inputRead); inputRead = NULL; }
    if (inputWrite) { CloseHandle(inputWrite); inputWrite = NULL; }
    if (outputRead) { CloseHandle(outputRead); outputRead = NULL; }
    if (outputWrite) { CloseHandle(outputWrite); outputWrite = NULL; }
    if (attributes) { HeapFree(GetProcessHeap(), 0, attributes); attributes = NULL; }
    if (wide) { HeapFree(GetProcessHeap(), 0, wide); wide = NULL; }
    if (outputLine) { HeapFree(GetProcessHeap(), 0, outputLine); outputLine = NULL; }
    return RunCommand(L"C:\\Windows\\System32\\sfc.exe", L"/scannow", L"SFC /scannow (fallback mode)");

cleanup:
    if (attributes) {
        if (attributesInitialized) DeleteProcThreadAttributeList(attributes);
        HeapFree(GetProcessHeap(), 0, attributes);
    }
    if (pseudoConsole && pClosePseudoConsole) pClosePseudoConsole(pseudoConsole);
    if (inputRead) CloseHandle(inputRead);
    if (inputWrite) CloseHandle(inputWrite);
    if (outputRead) CloseHandle(outputRead);
    if (outputWrite) CloseHandle(outputWrite);
    if (wide) HeapFree(GetProcessHeap(), 0, wide);
    if (outputLine) HeapFree(GetProcessHeap(), 0, outputLine);
    return success;
}

static BOOL RunSfc(void)
{
    return RunSfcConPty();
}

static BOOL IsCancellationRequested(void)
{
    return InterlockedCompareExchange(&g_cancelRequested, 0, 0) != 0;
}

static BOOL RunOperation(int op)
{
    BOOL ok;
    /* Honour a stop request before starting any new command. */
    if (IsCancellationRequested()) return FALSE;
    switch (op) {
    case 0:
        return RunDism(L"/Online /Cleanup-Image /CheckHealth", L"DISM /Online /Cleanup-Image /CheckHealth");
    case 1:
        return RunDism(L"/Online /Cleanup-Image /ScanHealth", L"DISM /Online /Cleanup-Image /ScanHealth");
    case 2:
        return RunDism(L"/Online /Cleanup-Image /RestoreHealth", L"DISM /Online /Cleanup-Image /RestoreHealth");
    case 3:
        return RunSfc();
    case 4:
        LogText(L"Starting the complete repair sequence.");
        if (IsCancellationRequested()) return FALSE;
        ok = RunDism(L"/Online /Cleanup-Image /CheckHealth", L"DISM /CheckHealth");
        if (!ok || IsCancellationRequested()) return FALSE;
        ok = RunDism(L"/Online /Cleanup-Image /ScanHealth", L"DISM /ScanHealth");
        if (!ok || IsCancellationRequested()) return FALSE;
        ok = RunDism(L"/Online /Cleanup-Image /RestoreHealth", L"DISM /RestoreHealth");
        if (!ok || IsCancellationRequested()) return FALSE;
        return RunSfc();
    default:
        return FALSE;
    }
}

static DWORD WINAPI Worker(void* parameter)
{
    WORK_ARGS* args = (WORK_ARGS*)parameter;
    int operation = args->operation;
    BOOL ok;
    free(args);

    LogText(L"============================================================");
    LogText(L"Windows System Repair Manager - operation started");
    {
        wchar_t selectedLine[256];
        StringCchPrintfW(selectedLine, 256, L"Selected operation: %s", GetOperationName(operation));
        LogText(selectedLine);
    }
    LogText(L"============================================================");
    ok = RunOperation(operation);
    LogText(L"");
    if (IsCancellationRequested()) {
        LogText(L"Stop request completed. The active DISM/SFC command finished; no remaining repair steps were started.");
        PostMessageW(g_hwnd, WM_OPERATION_DONE, 2, 0);
    }
    else {
        LogText(ok ? L"RESULT: Operation completed successfully."
            : L"RESULT: Operation did not complete successfully. Check the command exit code and diagnostic messages above. A non-zero exit code indicates that the command reported a problem; it does not by itself identify the cause.");
        PostMessageW(g_hwnd, WM_OPERATION_DONE, (WPARAM)ok, 0);
    }
    return 0;
}

static void StartOperation(int operation)
{
    WORK_ARGS* args;
    if (g_worker) return;

    if (MessageBoxW(g_hwnd,
        operation == 2 || operation == 4
        ? L"This operation can take a long time and may use Windows Update or configured repair sources. Save your work before continuing. Start?"
        : L"Run the selected Windows diagnostic operation now?",
        L"Confirm operation", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return;

    args = (WORK_ARGS*)malloc(sizeof(*args));
    if (!args) {
        MessageBoxW(g_hwnd, L"Not enough memory to start the operation.", L"Error", MB_ICONERROR);
        return;
    }

    args->operation = operation;
    InterlockedExchange(&g_cancelRequested, 0);
    SetBusy(TRUE);
    PostOperationStage(GetOperationName(operation));
    g_worker = CreateThread(NULL, 0, Worker, args, 0, NULL);
    if (!g_worker) {
        free(args);
        SetBusy(FALSE);
        MessageBoxW(g_hwnd, L"Could not start the operation thread.", L"Error", MB_ICONERROR);
    }
}

static HWND CreateControl(HWND parent, const wchar_t* className, const wchar_t* text,
    DWORD style, int id)
{
    return CreateWindowExW(0, className, text,
        WS_CHILD | WS_VISIBLE | style,
        0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

static void SaveLog(void)
{
    OPENFILENAMEW ofn;
    wchar_t path[MAX_PATH] = L"WindowsSystemRepairManager-log.txt";
    int length;
    wchar_t* buffer;
    HANDLE file;
    DWORD written = 0;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"txt";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    /* Save the concise event log, not the main window's percentage progress stream. */
    length = (int)g_eventLogLength;
    buffer = (wchar_t*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
        ((SIZE_T)length + 1) * sizeof(wchar_t));
    if (!buffer) {
        MessageBoxW(g_hwnd, L"Could not allocate memory for the log.", L"Save log", MB_ICONERROR);
        return;
    }
    if (g_eventLogBuffer && g_eventLogLength)
        memcpy(buffer, g_eventLogBuffer, g_eventLogLength * sizeof(wchar_t));
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        MessageBoxW(g_hwnd, L"Could not create the log file.", L"Save log", MB_ICONERROR);
    }
    else {
        /* UTF-16 LE log file with BOM */
        {
            const WORD bom = 0xFEFF;
            WriteFile(file, &bom, sizeof(bom), &written, NULL);
            WriteFile(file, buffer, (DWORD)(wcslen(buffer) * sizeof(wchar_t)), &written, NULL);
        }
        CloseHandle(file);
    }
    HeapFree(GetProcessHeap(), 0, buffer);
}

static void LayoutControls(HWND hwnd)
{
    RECT rc;
    int width, height, margin, leftW, gap, rightX, rightW;
    int bodyY = 142, buttonY, buttonH = 74, buttonGap = 8;
    int i, hintY, logTop, logBottom, actionY, footerY;
    int rowGap = 8, clearW = 82, viewW = 82, saveW = 100, cancelW = 200;
    HDWP defer;

    if (!IsWindow(hwnd)) return;
    GetClientRect(hwnd, &rc);
    width = rc.right - rc.left;
    height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return;

    margin = (width >= 1200) ? 28 : 22;
    leftW = width * 35 / 100;
    if (leftW < 300) leftW = 300;
    if (leftW > 390) leftW = 390;
    gap = (width < 1120) ? 16 : 22;
    rightX = margin + leftW + gap;
    rightW = width - rightX - margin;
    if (rightW < 260) rightW = 260;

    /* Keep the action row inside the log column at the minimum window size. */
    if (rightW < clearW + viewW + saveW + cancelW + rowGap * 3) {
        clearW = 74;
        viewW = 74;
        saveW = 92;
        cancelW = 176;
        rowGap = 6;
    }

    buttonY = bodyY + 60;
    hintY = buttonY + 5 * (buttonH + buttonGap) + 2;
    logTop = bodyY + 40;
    actionY = height - 72;
    footerY = height - 27;
    logBottom = actionY - 94;
    if (logBottom < logTop + 150) logBottom = logTop + 150;

    defer = BeginDeferWindowPos(19);
    if (defer) {
#define DEFER_MOVE(h, x, y, w, hgt) do { if ((h) && IsWindow(h)) defer = DeferWindowPos(defer, (h), NULL, (x), (y), (w), (hgt), SWP_NOZORDER | SWP_NOACTIVATE); } while (0)
        DEFER_MOVE(g_title, margin, 24, width - margin * 2, 38);
        DEFER_MOVE(g_subtitle, margin + 1, 67, width - margin * 2, 25);
        DEFER_MOVE(g_leftHeading, margin, bodyY, leftW, 28);
        DEFER_MOVE(g_rightHeading, rightX, bodyY, rightW, 28);
        DEFER_MOVE(g_operationStatus, margin + 1, bodyY + 31, leftW - 2, 24);
        for (i = 0; i < 5; ++i)
            DEFER_MOVE(g_buttons[i], margin, buttonY + i * (buttonH + buttonGap), leftW, buttonH);
        DEFER_MOVE(g_hint, margin, hintY, leftW, 62);
        DEFER_MOVE(g_log, rightX, logTop, rightW, logBottom - logTop);
        DEFER_MOVE(g_progress, rightX, logBottom + 10, rightW, 8);
        DEFER_MOVE(g_statusDot, rightX, logBottom + 31, 12, 12);
        DEFER_MOVE(g_status, rightX + 22, logBottom + 25, rightW - 22, 28);
        DEFER_MOVE(g_clearButton, rightX, actionY, clearW, 34);
        DEFER_MOVE(g_viewButton, rightX + clearW + rowGap, actionY, viewW, 34);
        DEFER_MOVE(g_saveButton, rightX + clearW + viewW + rowGap * 2, actionY, saveW, 34);
        DEFER_MOVE(g_cancelButton, rightX + rightW - cancelW, actionY, cancelW, 34);
        DEFER_MOVE(g_footer, margin, footerY, width - margin * 2, 20);
#undef DEFER_MOVE
        if (defer) {
            EndDeferWindowPos(defer);
        }
    }
    if (!defer) {
#define MOVE_IF_VALID(control, x, y, w, hgt) do { \
            HWND moveHwnd = (control); \
            if (moveHwnd && IsWindow(moveHwnd)) \
                MoveWindow(moveHwnd, (x), (y), (w), (hgt), FALSE); \
        } while (0)
        MOVE_IF_VALID(g_title, margin, 24, width - margin * 2, 38);
        MOVE_IF_VALID(g_subtitle, margin + 1, 67, width - margin * 2, 25);
        MOVE_IF_VALID(g_leftHeading, margin, bodyY, leftW, 28);
        MOVE_IF_VALID(g_rightHeading, rightX, bodyY, rightW, 28);
        MOVE_IF_VALID(g_operationStatus, margin + 1, bodyY + 31, leftW - 2, 24);
        for (i = 0; i < 5; ++i)
            MOVE_IF_VALID(g_buttons[i], margin, buttonY + i * (buttonH + buttonGap), leftW, buttonH);
        MOVE_IF_VALID(g_hint, margin, hintY, leftW, 62);
        MOVE_IF_VALID(g_log, rightX, logTop, rightW, logBottom - logTop);
        MOVE_IF_VALID(g_progress, rightX, logBottom + 10, rightW, 8);
        MOVE_IF_VALID(g_statusDot, rightX, logBottom + 31, 12, 12);
        MOVE_IF_VALID(g_status, rightX + 22, logBottom + 25, rightW - 22, 28);
        MOVE_IF_VALID(g_clearButton, rightX, actionY, clearW, 34);
        MOVE_IF_VALID(g_viewButton, rightX + clearW + rowGap, actionY, viewW, 34);
        MOVE_IF_VALID(g_saveButton, rightX + clearW + viewW + rowGap * 2, actionY, saveW, 34);
        MOVE_IF_VALID(g_cancelButton, rightX + rightW - cancelW, actionY, cancelW, 34);
        MOVE_IF_VALID(g_footer, margin, footerY, width - margin * 2, 20);
#undef MOVE_IF_VALID
    }

    /* Repaint the parent background as well as all child controls after a resize.
       The header uses transparent STATIC controls, so suppressing background
       erasure here can leave stale white control rectangles after restore. */
    RedrawWindow(hwnd, NULL, NULL,
        RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

static LRESULT CALLBACK LogViewProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE:
        g_logViewEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL |
            ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_READONLY,
            12, 12, 700, 460, hwnd, (HMENU)(INT_PTR)1, GetModuleHandleW(NULL), NULL);
        if (g_logViewEdit) {
            SetWindowSubclass(g_logViewEdit, LogEditSubclassProc, 2, 0);
            SendMessageW(g_logViewEdit, WM_SETFONT, (WPARAM)g_fontMono, TRUE);
            SendMessageW(g_logViewEdit, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
            if (g_eventLogBuffer)
                SetWindowTextW(g_logViewEdit, g_eventLogBuffer);
        }
        CreateWindowExW(0, L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            620, 484, 92, 32, hwnd, (HMENU)(INT_PTR)2, GetModuleHandleW(NULL), NULL);
        return 0;
    case WM_SIZE:
        if (g_logViewEdit)
            MoveWindow(g_logViewEdit, 12, 12, LOWORD(lParam) - 24, HIWORD(lParam) - 60, TRUE);
        {
            HWND closeButton = GetDlgItem(hwnd, 2);
            if (closeButton)
                MoveWindow(closeButton, LOWORD(lParam) - 104, HIWORD(lParam) - 40, 92, 30, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == 2) DestroyWindow(hwnd);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_logViewWindow = NULL;
        g_logViewEdit = NULL;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static void ShowLogView(void)
{
    WNDCLASSEXW wc;
    if (g_logViewWindow) {
        ShowWindow(g_logViewWindow, SW_SHOWNORMAL);
        SetForegroundWindow(g_logViewWindow);
        return;
    }
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpfnWndProc = LogViewProc;
    wc.lpszClassName = L"WSRM_LogViewWindow";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);
    {
        RECT ownerRect;
        RECT workRect;
        int windowW = 820;
        int windowH = 600;
        int x, y;
        MONITORINFO mi;
        HMONITOR monitor;

        GetWindowRect(g_hwnd, &ownerRect);
        monitor = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
        ZeroMemory(&mi, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(monitor, &mi))
            workRect = mi.rcWork;
        else {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &workRect, 0);
        }

        /* Keep the log viewer centered over the main window and on-screen. */
        x = ownerRect.left + ((ownerRect.right - ownerRect.left) - windowW) / 2;
        y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - windowH) / 2;
        if (x < workRect.left) x = workRect.left;
        if (y < workRect.top) y = workRect.top;
        if (x + windowW > workRect.right) x = workRect.right - windowW;
        if (y + windowH > workRect.bottom) y = workRect.bottom - windowH;

        g_logViewWindow = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName,
            L"Windows System Repair Manager - Operation Details",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, windowW, windowH,
            g_hwnd, NULL, wc.hInstance, NULL);
    }
}

static void DrawOperationButton(const DRAWITEMSTRUCT* dis)
{
    HDC dc = dis->hDC;
    RECT r = dis->rcItem;
    BOOL selected = (dis->itemState & ODS_SELECTED) != 0;
    BOOL disabled = (dis->itemState & ODS_DISABLED) != 0;
    COLORREF fill = disabled ? RGB(239, 242, 246) : (selected ? RGB(225, 239, 251) : COLOR_CARD);
    COLORREF border = selected ? COLOR_ACCENT : RGB(222, 229, 237);
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    int index = (int)dis->CtlID - ID_CHECK;
    RECT titleRect, descRect;
    SetBkMode(dc, TRANSPARENT);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 12, 12);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);

    if (index >= 0 && index < 5) {
        RECT accent = { r.left + 1, r.top + 10, r.left + 5, r.bottom - 10 };
        HBRUSH accentBrush = CreateSolidBrush(disabled ? RGB(190, 198, 208) : COLOR_ACCENT);
        FillRect(dc, &accent, accentBrush);
        DeleteObject(accentBrush);

        titleRect = r;
        titleRect.left += 20;
        titleRect.right -= 12;
        titleRect.top += 7;
        titleRect.bottom = titleRect.top + 23;
        descRect = r;
        descRect.left += 20;
        descRect.right -= 12;
        descRect.top = titleRect.bottom + 1;
        descRect.bottom -= 6;

        SetTextColor(dc, disabled ? COLOR_MUTED : COLOR_TEXT);
        SelectObject(dc, g_fontBold);
        DrawTextW(dc, g_operations[index].title, -1, &titleRect,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, g_fontSmall);
        SetTextColor(dc, COLOR_MUTED);
        DrawTextW(dc, g_operations[index].description, -1, &descRect,
            DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    if (dis->itemState & ODS_FOCUS) {
        RECT focus = r;
        InflateRect(&focus, -7, -7);
        DrawFocusRect(dc, &focus);
    }
}

#define ABOUT_CLASS L"WSRM_AboutWindow"

static HWND AboutAddRow(HWND parent, HINSTANCE instance, const wchar_t* text,
    int x, int y, int width, int height, DWORD style, BOOL bold)
{
    HWND row = CreateWindowExW(0, L"STATIC", text,
        WS_CHILD | WS_VISIBLE | style | SS_NOPREFIX, x, y, width, height,
        parent, NULL, instance, NULL);
    if (row && bold) SendMessageW(row, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
    else if (row) SendMessageW(row, WM_SETFONT, (WPARAM)g_font, TRUE);
    return row;
}

static LRESULT CALLBACK AboutProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        HINSTANCE instance = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
        HICON icon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
            64, 64, LR_DEFAULTCOLOR | LR_SHARED);
        HWND iconControl;
        wchar_t versionText[64];

        iconControl = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_ICON, 30, 28, 64, 64,
            hwnd, NULL, instance, NULL);
        if (iconControl && icon)
            SendMessageW(iconControl, STM_SETICON, (WPARAM)icon, 0);

        StringCchPrintfW(versionText, ARRAYSIZE(versionText), L"Version %ls", APP_VERSION);
        AboutAddRow(hwnd, instance, L"Windows System Repair Manager", 116, 30, 440, 34,
            SS_LEFT | SS_CENTERIMAGE, TRUE);
        AboutAddRow(hwnd, instance, versionText, 116, 66, 440, 28,
            SS_LEFT | SS_CENTERIMAGE, FALSE);

        /* Section heading and author information */
        AboutAddRow(hwnd, instance, L"ABOUT", 30, 124, 530, 26,
            SS_LEFT | SS_CENTERIMAGE, TRUE);
        AboutAddRow(hwnd, instance, L"Developed by Jorma Rodionoff", 30, 164, 530, 28,
            SS_LEFT | SS_CENTERIMAGE, TRUE);
        AboutAddRow(hwnd, instance, L"Copyright \u00A9 2026 Jorma Rodionoff. All rights reserved.",
            30, 196, 530, 26, SS_LEFT | SS_CENTERIMAGE, FALSE);

        /* Separate description rows have enough height for DPI and font metrics. */
        AboutAddRow(hwnd, instance,
            L"Developed using Microsoft Visual Studio and the C programming language.",
            30, 242, 530, 42, SS_LEFT, FALSE);
        AboutAddRow(hwnd, instance,
            L"Built for Microsoft Windows using native Win32 APIs and Windows servicing tools.",
            30, 292, 530, 42, SS_LEFT, FALSE);
        AboutAddRow(hwnd, instance,
            L"Diagnostic and repair interface for DISM and System File Checker (SFC).",
            30, 342, 530, 42, SS_LEFT, FALSE);

        CreateWindowExW(0, L"BUTTON", L"OK",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            478, 414, 82, 32, hwnd, (HMENU)(INT_PTR)IDOK, instance, NULL);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, COLOR_TEXT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wParam, &rc, GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK) { DestroyWindow(hwnd); return 0; }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd); return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static void ShowAbout(void)
{
    WNDCLASSW wc;
    HWND dialog;
    RECT owner, wr;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = AboutProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = ABOUT_CLASS;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!GetClassInfoW(wc.hInstance, ABOUT_CLASS, &wc)) RegisterClassW(&wc);
    dialog = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
        ABOUT_CLASS, L"About Windows System Repair Manager",
        WS_POPUP | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
        610, 500, g_hwnd, NULL, wc.hInstance, NULL);
    if (!dialog) return;
    SendMessageW(dialog, WM_SETICON, ICON_BIG,
        (LPARAM)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR | LR_SHARED));
    SendMessageW(dialog, WM_SETICON, ICON_SMALL,
        (LPARAM)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR | LR_SHARED));
    GetWindowRect(g_hwnd, &owner); GetWindowRect(dialog, &wr);
    SetWindowPos(dialog, NULL,
        owner.left + ((owner.right - owner.left) - (wr.right - wr.left)) / 2,
        owner.top + ((owner.bottom - owner.top) - (wr.bottom - wr.top)) / 2,
        0, 0, SWP_NOSIZE | SWP_NOZORDER);
    EnableWindow(g_hwnd, FALSE);
    ShowWindow(dialog, SW_SHOW); UpdateWindow(dialog);
    {
        MSG msg;
        while (IsWindow(dialog) && GetMessageW(&msg, NULL, 0, 0) > 0) {
            if (!IsDialogMessageW(dialog, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        }
    }
    EnableWindow(g_hwnd, TRUE); SetForegroundWindow(g_hwnd);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        {
            HMENU menu = CreateMenu();
            HMENU help = CreatePopupMenu();
            if (menu && help) {
                AppendMenuW(help, MF_STRING, ID_ABOUT, L"&About Windows System Repair Manager...");
                AppendMenuW(menu, MF_POPUP, (UINT_PTR)help, L"&Help");
                SetMenu(hwnd, menu);
            }
        }
        g_font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fontBold = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fontSmall = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fontMono = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

        g_title = CreateControl(hwnd, L"STATIC", L"Windows System Repair Manager", SS_LEFT, 0);
        g_subtitle = CreateControl(hwnd, L"STATIC", L"DISM and System File Checker  |  Guided Windows maintenance", SS_LEFT, 0);
        g_leftHeading = CreateControl(hwnd, L"STATIC", L"REPAIR OPERATIONS", SS_LEFT, 0);
        g_rightHeading = CreateControl(hwnd, L"STATIC", L"OPERATION LOG", SS_LEFT, 0);
        g_operationStatus = CreateControl(hwnd, L"STATIC", L"READY  |  Select an operation", SS_LEFT | SS_CENTERIMAGE, 0);

        for (int i = 0; i < 5; ++i)
            g_buttons[i] = CreateControl(hwnd, L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP, g_operations[i].id);

        g_hint = CreateControl(hwnd, L"STATIC",
            L"Before starting: save your work and keep the PC connected to power. RestoreHealth can take a long time.",
            SS_LEFT, 0);

        g_log = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
            WS_VSCROLL | WS_HSCROLL | ES_NOHIDESEL,
            0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)ID_LOG, GetModuleHandleW(NULL), NULL);
        if (g_log)
            SetWindowSubclass(g_log, LogEditSubclassProc, 1, 0);
        g_progress = CreateControl(hwnd, PROGRESS_CLASSW, L"", PBS_SMOOTH, ID_PROGRESS);
        g_statusDot = CreateControl(hwnd, L"STATIC", L"", SS_OWNERDRAW, 0);
        g_status = CreateControl(hwnd, L"STATIC", L"Ready - select an operation", SS_LEFT, ID_STATUS);
        g_clearButton = CreateControl(hwnd, L"BUTTON", L"Clear log", BS_PUSHBUTTON | WS_TABSTOP, ID_CLEAR);
        g_viewButton = CreateControl(hwnd, L"BUTTON", L"View log", BS_PUSHBUTTON | WS_TABSTOP, ID_VIEW);
        g_saveButton = CreateControl(hwnd, L"BUTTON", L"Save log...", BS_PUSHBUTTON | WS_TABSTOP, ID_SAVE);
        g_cancelButton = CreateControl(hwnd, L"BUTTON", L"Stop after current command", BS_PUSHBUTTON | WS_TABSTOP, ID_CANCEL);
        g_footer = CreateControl(hwnd, L"STATIC",
            L"Administrative privileges are required. Review each operation before running it.",
            SS_LEFT, 0);

        SendMessageW(g_title, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_subtitle, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_leftHeading, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_rightHeading, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_operationStatus, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_hint, WM_SETFONT, (WPARAM)g_fontSmall, TRUE);
        if (g_log) {
            SendMessageW(g_log, WM_SETFONT, (WPARAM)g_fontMono, TRUE);
            SendMessageW(g_log, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
        }
        SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_clearButton, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_viewButton, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_saveButton, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_cancelButton, WM_SETFONT, (WPARAM)g_fontSmall, TRUE);
        SendMessageW(g_footer, WM_SETFONT, (WPARAM)g_fontSmall, TRUE);

        g_bgBrush = CreateSolidBrush(COLOR_BG);
        g_cardBrush = CreateSolidBrush(COLOR_CARD);
        g_logBrush = CreateSolidBrush(COLOR_LOG_BG);
        g_headerBrush = CreateSolidBrush(COLOR_HEADER);

        LogText(L"Windows System Repair Manager " APP_VERSION);
        LogText(L"Administrator privileges are active.");
        LogText(L"Select a diagnostic or repair operation.");
        ShowWindow(g_progress, SW_HIDE);
        ShowWindow(g_cancelButton, SW_HIDE);
        return 0;
    }
    case WM_SIZE:
        LayoutControls(hwnd);
        return 0;

    case WM_ERASEBKGND: {
        RECT rc;
        HDC dc = (HDC)wParam;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, g_bgBrush ? g_bgBrush : (HBRUSH)(COLOR_WINDOW + 1));
        rc.bottom = 112;
        {
            HBRUSH header = CreateSolidBrush(COLOR_HEADER);
            FillRect(dc, &rc, header);
            DeleteObject(header);
        }
        return 1;
    }

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT* dis = (DRAWITEMSTRUCT*)lParam;
        if (dis->CtlID >= ID_CHECK && dis->CtlID <= ID_FULL) {
            DrawOperationButton(dis);
            return TRUE;
        }
        if (dis->hwndItem == g_statusDot) {
            HBRUSH b = CreateSolidBrush(g_busy ? RGB(230, 160, 35) : RGB(35, 155, 95));
            HBRUSH old = (HBRUSH)SelectObject(dis->hDC, b);
            Ellipse(dis->hDC, dis->rcItem.left, dis->rcItem.top, dis->rcItem.right, dis->rcItem.bottom);
            SelectObject(dis->hDC, old);
            DeleteObject(b);
            return TRUE;
        }
        break;
    }

    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        HWND control = (HWND)lParam;
        if (control == g_title || control == g_subtitle) {
            /* Paint the header controls with an explicit opaque header background.
               A NULL_BRUSH with transparent STATIC controls can leave white
               rectangles after the window is minimized and restored. */
            SetBkMode(dc, OPAQUE);
            SetBkColor(dc, COLOR_HEADER);
            SetTextColor(dc, RGB(255, 255, 255));
            return (LRESULT)(g_headerBrush ? g_headerBrush : GetStockObject(BLACK_BRUSH));
        }
        SetBkMode(dc, TRANSPARENT);
        if (control == g_operationStatus) {
            wchar_t stageText[320] = L"";
            GetWindowTextW(control, stageText, ARRAYSIZE(stageText));
            if (wcsstr(stageText, L"ERROR") || wcsstr(stageText, L"ERRORS")) SetTextColor(dc, RGB(190, 55, 55));
            else if (wcsstr(stageText, L"COMPLETED") || wcsstr(stageText, L"READY")) SetTextColor(dc, RGB(35, 125, 85));
            else SetTextColor(dc, COLOR_ACCENT);
        }
        else SetTextColor(dc, (control == g_hint || control == g_footer) ? COLOR_MUTED : COLOR_TEXT);
        return (LRESULT)(g_bgBrush ? g_bgBrush : GetStockObject(WHITE_BRUSH));
    }

    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, COLOR_LOG_TEXT);
        SetBkColor(dc, COLOR_LOG_BG);
        return (LRESULT)(g_logBrush ? g_logBrush : GetStockObject(BLACK_BRUSH));
    }

    case WM_COMMAND:
        if (HIWORD(wParam) == BN_CLICKED) {
            int id = LOWORD(wParam);
            if (id == ID_ABOUT) ShowAbout();
            else if (id >= ID_CHECK && id <= ID_FULL) StartOperation(id - ID_CHECK);
            else if (id == ID_CLEAR && !g_worker) {
                SetWindowTextW(g_log, L"");
                ClearEventLogBuffer();
                if (g_logViewEdit) SetWindowTextW(g_logViewEdit, L"");
            }
            else if (id == ID_VIEW) ShowLogView();
            else if (id == ID_SAVE) SaveLog();
            else if (id == ID_CANCEL && g_busy && !IsCancellationRequested()) {
                int answer = MessageBoxW(hwnd,
                    L"The current DISM/SFC command will continue until Windows finishes it. The application will then stop and will not start any remaining repair steps.\n\nThis is the safe stop method; the active system-repair process will not be force-terminated. Request stop?",
                    L"Stop after current command", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
                if (answer == IDYES) {
                    InterlockedExchange(&g_cancelRequested, 1);
                    EnableWindow(g_cancelButton, FALSE);
                    SetWindowTextW(g_status, L"Stop requested - waiting for current command...");
                    LogText(L"STOP REQUESTED: the active DISM/SFC command will not be force-terminated. The workflow will stop after the current command finishes; remaining repair steps will be skipped.");
                }
            }
        }
        return 0;

    case WM_APP_PROGRESS_RESET:
        if (g_busy && g_progress) {
            g_progressHasValue = FALSE;
            SendMessageW(g_progress, PBM_SETRANGE32, 0, 100);
            SendMessageW(g_progress, PBM_SETPOS, 0, 0);
            SetProgressMarqueeMode(TRUE);
            if (g_status) SetWindowTextW(g_status, L"Running - waiting for operation progress...");
        }
        return 0;

    case WM_APP_PROGRESS:
        if (g_busy && g_progress) {
            if (!g_progressHasValue) {
                SetProgressMarqueeMode(FALSE);
                SendMessageW(g_progress, PBM_SETRANGE32, 0, 100);
                g_progressHasValue = TRUE;
            }
            SendMessageW(g_progress, PBM_SETPOS, (WPARAM)wParam, 0);
            if (g_status) {
                wchar_t progressStatus[96];
                StringCchPrintfW(progressStatus, 96, L"Operation progress: %u%% complete", (unsigned)wParam);
                SetWindowTextW(g_status, progressStatus);
            }
        }
        return 0;

    case WM_APP_STAGE: {
        wchar_t* stage = (wchar_t*)lParam;
        if (stage) {
            if (g_operationStatus) {
                wchar_t display[320];
                StringCchPrintfW(display, ARRAYSIZE(display), L"RUNNING  |  %ls", stage);
                SetWindowTextW(g_operationStatus, display);
                InvalidateRect(g_operationStatus, NULL, TRUE);
            }
            HeapFree(GetProcessHeap(), 0, stage);
        }
        return 0;
    }

    case WM_APP_LOG: {
        wchar_t* text = (wchar_t*)lParam;
        if (text) {
            if (wParam == 1) {
                int n = g_log ? GetWindowTextLengthW(g_log) : 0;
                if (g_log) {
                    SendMessageW(g_log, EM_SETSEL, (WPARAM)n, (LPARAM)n);
                    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)text);
                    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
                    SendMessageW(g_log, EM_SCROLLCARET, 0, 0);
                }
            }
            else {
                AppendLogOnUiThread(text);
            }
            HeapFree(GetProcessHeap(), 0, text);
        }
        return 0;
    }

    case WM_OPERATION_DONE:
        if (g_worker) {
            WaitForSingleObject(g_worker, INFINITE);
            CloseHandle(g_worker);
            g_worker = NULL;
        }
        SetBusy(FALSE);
        if (wParam == 2) {
            SetWindowTextW(g_status, L"Stopped safely after the current command - review the log");
            if (g_operationStatus) SetWindowTextW(g_operationStatus, L"STOPPED  |  Remaining steps were skipped");
        }
        else {
            SetWindowTextW(g_status, wParam ? L"Completed successfully - review the log" : L"Completed with errors - review the log");
            if (g_operationStatus) SetWindowTextW(g_operationStatus,
                wParam ? L"COMPLETED  |  Operation successful" : L"COMPLETED WITH ERRORS  |  Review View Log");
        }
        InvalidateRect(g_operationStatus, NULL, TRUE);
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lParam;
        mmi->ptMinTrackSize.x = 1020;
        mmi->ptMinTrackSize.y = 820;
        return 0;
    }

    case WM_CLOSE:
        if (g_worker) {
            int answer = MessageBoxW(hwnd,
                L"A DISM/SFC command is still running. It cannot be safely interrupted by closing this window.\n\nChoose Yes to request a stop after the current command finishes. Keep the application open until the command has completed. Choose No to continue waiting without requesting a stop.",
                L"Operation in progress", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
            if (answer == IDYES && !IsCancellationRequested()) {
                InterlockedExchange(&g_cancelRequested, 1);
                if (g_cancelButton) EnableWindow(g_cancelButton, FALSE);
                if (g_status) SetWindowTextW(g_status, L"Stop requested - waiting for current command...");
                LogText(L"STOP REQUESTED from the window-close prompt. The application will remain open until the current DISM/SFC command finishes.");
            }
            return 0;
        }
        if (g_logViewWindow) DestroyWindow(g_logViewWindow);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (g_font) DeleteObject(g_font);
        if (g_fontBold) DeleteObject(g_fontBold);
        if (g_fontSmall) DeleteObject(g_fontSmall);
        if (g_fontMono) DeleteObject(g_fontMono);
        if (g_bgBrush) DeleteObject(g_bgBrush);
        if (g_cardBrush) DeleteObject(g_cardBrush);
        if (g_logBrush) DeleteObject(g_logBrush);
        if (g_headerBrush) DeleteObject(g_headerBrush);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static BOOL IsAdmin(void)
{
    BOOL isAdmin = FALSE;
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
    PSID adminSid = NULL;
    if (AllocateAndInitializeSid(&ntAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
        DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminSid)) {
        CheckTokenMembership(NULL, adminSid, &isAdmin);
        FreeSid(adminSid);
    }
    return isAdmin;
}

int WINAPI wWinMain(
    _In_ HINSTANCE instance,
    _In_opt_ HINSTANCE previous,
    _In_ PWSTR commandLine,
    _In_ int showCommand)
{
    WNDCLASSEXW wc;
    MSG message;
    HWND window;
    HANDLE singleInstanceMutex;
    (void)previous;
    (void)commandLine;

    if (!IsAdmin()) {
        wchar_t executable[MAX_PATH];
        GetModuleFileNameW(NULL, executable, MAX_PATH);
        ShellExecuteW(NULL, L"runas", executable, NULL, NULL, SW_SHOWNORMAL);
        return 0;
    }

    /*
     * Enforce one elevated instance per interactive Windows session.
     * Create the mutex AFTER elevation: otherwise the unelevated launcher
     * could hold it while starting the elevated process and block that process.
     * The mutex handle remains open for the lifetime of this process.
     */
    SetLastError(ERROR_SUCCESS);
    singleInstanceMutex = CreateMutexW(NULL, FALSE,
        L"Local\\WindowsSystemRepairManager_1_0_6_SingleInstance");
    if (!singleInstanceMutex) {
        MessageBoxW(NULL,
            L"The application could not create its single-instance lock.",
            L"Windows System Repair Manager", MB_OK | MB_ICONERROR);
        return 1;
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existingWindow = FindWindowW(L"WSRM_MainWindow", NULL);
        if (existingWindow && IsWindow(existingWindow)) {
            if (IsIconic(existingWindow))
                ShowWindow(existingWindow, SW_RESTORE);
            else
                ShowWindow(existingWindow, SW_SHOW);
            SetForegroundWindow(existingWindow);
            FlashWindow(existingWindow, TRUE);
        }
        CloseHandle(singleInstanceMutex);
        return 0;
    }

    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&controls);

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpfnWndProc = WndProc;
    wc.lpszClassName = L"WSRM_MainWindow";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    window = CreateWindowExW(0, wc.lpszClassName, L"Windows System Repair Manager",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1180, 840,
        NULL, NULL, instance, NULL);
    if (!window) {
        return 1;
    }

    SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP)));
    SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP)));
    g_hwnd = window;
    ShowWindow(window, showCommand);
    UpdateWindow(window);

    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    return (int)message.wParam;
}
