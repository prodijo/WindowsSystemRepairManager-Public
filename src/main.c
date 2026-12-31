#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define COBJMACROS
#include <windows.h>
#include <sddl.h>
#include <consoleapi.h>
#include "../resource.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <strsafe.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <ctype.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")

#define ID_CHECK       1001
#define ID_SCAN        1002
#define ID_RESTORE     1003
#define ID_SFC         1004
#define ID_FULL        1005
#define ID_CLEAR       1006
#define ID_SAVE        1007
#define ID_CANCEL      1008
#define ID_VIEW        1009
#define APP_VERSION    L"1.0.9.3"
#define ABOUT_VERSION  L"1.0.9.3"
#define ID_LOG         2001
#define ID_STATUS      2002
#define ID_PROGRESS    2003
#define WM_APP_LOG     (WM_APP + 1)
#define WM_OPERATION_DONE (WM_APP + 2)
#define WM_APP_PROGRESS (WM_APP + 3)
#define WM_APP_PROGRESS_RESET (WM_APP + 4)
#define WM_APP_STAGE (WM_APP + 5)
#define IDT_WORKER_COMPLETION 5001
#define ID_ABOUT 40001

#define COLOR_BG       RGB(243, 246, 250)
#define COLOR_HEADER   RGB(19, 34, 56)
#define COLOR_ACCENT   RGB(0, 120, 212)
#define COLOR_TEXT     RGB(32, 45, 61)
#define COLOR_MUTED    RGB(101, 116, 139)
#define COLOR_CARD     RGB(255, 255, 255)
#define COLOR_LOG_BG   RGB(255, 255, 255)
#define COLOR_LOG_TEXT RGB(32, 38, 46)

static HWND g_hwnd, g_log, g_status, g_progress;
static HWND g_buttons[5], g_title, g_subtitle, g_leftHeading, g_rightHeading;
static HWND g_hint, g_footer, g_clearButton, g_saveButton, g_viewButton, g_cancelButton, g_statusDot;
static HWND g_operationStatus, g_operationCommand;
static HWND g_logViewWindow, g_logViewEdit;
static wchar_t* g_eventLogBuffer = NULL;
static size_t g_eventLogLength = 0, g_eventLogCapacity = 0;
static BOOL g_eventLogIncomplete = FALSE;
static HANDLE g_worker;
/* The UI timer reads this result if the worker cannot post WM_OPERATION_DONE. */
static volatile LONG g_workerResult = 0;
static volatile LONG g_workerCompletionPostFailed = 0;
/* One identifier and monotonically increasing command number per repair workflow. */
static wchar_t g_sessionId[64] = L"UNINITIALIZED";
static volatile LONG g_operationSequence = 0;
static HFONT g_font, g_fontBold, g_fontSmall, g_fontMono;
static HBRUSH g_bgBrush, g_cardBrush, g_logBrush, g_headerBrush;
static BOOL g_busy = FALSE;
static volatile LONG g_cancelRequested = 0;
#define STOP_REASON_NONE 0
#define STOP_REASON_DISM_NOT_VERIFIED 1
#define STOP_REASON_SFC_NOT_VERIFIED 2
#define STOP_REASON_SCANHEALTH_CORRUPTION 3
#define STOP_REASON_SCANHEALTH_INCONCLUSIVE 4
static volatile LONG g_stopReason = STOP_REASON_NONE;

static BOOL IsCancellationRequested(void);
static BOOL IsAdmin(void);


static wchar_t g_dismExe[MAX_PATH], g_sfcExe[MAX_PATH];
static wchar_t g_cbsLog[MAX_PATH], g_dismLog[MAX_PATH], g_dismLogBak[MAX_PATH];

static BOOL InitSystemPaths(void)
{
    wchar_t win[MAX_PATH], sys[MAX_PATH];
    UINT w = GetSystemWindowsDirectoryW(win, MAX_PATH);
    UINT s = GetSystemDirectoryW(sys, MAX_PATH);
    if (!w || w >= MAX_PATH || !s || s >= MAX_PATH) return FALSE;
    return SUCCEEDED(StringCchPrintfW(g_dismExe, MAX_PATH, L"%s\\dism.exe", sys)) &&
        SUCCEEDED(StringCchPrintfW(g_sfcExe, MAX_PATH, L"%s\\sfc.exe", sys)) &&
        SUCCEEDED(StringCchPrintfW(g_cbsLog, MAX_PATH, L"%s\\Logs\\CBS\\CBS.log", win)) &&
        SUCCEEDED(StringCchPrintfW(g_dismLog, MAX_PATH, L"%s\\Logs\\DISM\\dism.log", win)) &&
        SUCCEEDED(StringCchPrintfW(g_dismLogBak, MAX_PATH, L"%s\\Logs\\DISM\\dism.log.bak", win));
}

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
    { ID_FULL,    L"Run full repair sequence", L"Runs CheckHealth and ScanHealth, repairs only when needed, then runs SFC /scannow." }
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
/* TRUE only while RunCommand is collecting output from DISM. */
static BOOL g_currentCommandIsDism = FALSE;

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
#define DIAG_INCONCLUSIVE 12
#define DIAG_RESTORE_UNVERIFIED_HEALTHY 13
static volatile LONG g_detectedDiagnostic = DIAG_NONE;
#define MAX_OPERATION_DIAGNOSTICS 8
typedef struct {
    wchar_t label[128];
    DWORD exitCode;
    int diagnostic;
} OPERATION_DIAGNOSTIC;
static OPERATION_DIAGNOSTIC g_operationDiagnostics[MAX_OPERATION_DIAGNOSTICS];
static int g_operationDiagnosticCount = 0;
static LARGE_INTEGER g_dismLogStartOffset;
static BOOL g_dismLogStartOffsetValid = FALSE;
static BY_HANDLE_FILE_INFORMATION g_dismLogFileIdentity;
static BOOL g_dismLogFileIdentityValid = FALSE;
static BYTE g_dismLogBoundaryBytes[64];
static DWORD g_dismLogBoundaryLength = 0;
static DWORD g_dismLogErrorCode = 0;
static LARGE_INTEGER g_sfcCbsStartOffset;
static BOOL g_sfcCbsStartOffsetValid = FALSE;
static BY_HANDLE_FILE_INFORMATION g_sfcCbsFileIdentity;
static BOOL g_sfcCbsFileIdentityValid = FALSE;
static BOOL g_concurrentServicingDetected = FALSE;
static BOOL g_dismLogRotationDetected = FALSE;
static BYTE g_sfcCbsBoundaryBytes[64];
static DWORD g_sfcCbsBoundaryLength = 0;

typedef struct {
    BOOL sawSrRecords;
    BOOL sawTransactionStart;
    BOOL inSfcTransaction;
    BOOL allTransactionsComplete;
    DWORD transactionCount;
    DWORD completedTransactionCount;
    BOOL sawVerifyComplete;
    /* Aggregate findings from completed transactions only. */
    BOOL sawCorruption;
    BOOL sawRepairAttempt;
    BOOL sawSuccessfulRepair;
    BOOL sawUnrepairable;
    /* Per-transaction flags prevent an empty later repair phase from being
       mistaken for completion of an earlier repair attempt. */
    BOOL transactionSawCorruption;
    BOOL transactionSawRepairAttempt;
    BOOL transactionSawRepairComplete;
    BOOL transactionSawUnrepairable;
    /* CBS emits a separate zero-component repair phase after verification.
       Its following transaction ends with Repair complete, not Verify complete. */
    BOOL pendingZeroComponentRepair;
    BOOL transactionIsZeroComponentRepair;
    DWORD zeroComponentRepairCount;
    DWORD srRecordCount;
} SFC_CBS_RESULT;

/* Detect other servicing clients before launching our own command. This is a
   conservative signal: a running servicing process can make shared CBS/DISM
   log attribution ambiguous, even when it is idle between servicing actions. */
static BOOL IsOtherServicingClientRunning(void)
{
    HANDLE snapshot;
    PROCESSENTRY32W entry;
    BOOL found = FALSE;
    DWORD currentPid = GetCurrentProcessId();
    snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return FALSE;
    ZeroMemory(&entry, sizeof(entry));
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == currentPid) continue;
            if (_wcsicmp(entry.szExeFile, L"TrustedInstaller.exe") == 0 ||
                _wcsicmp(entry.szExeFile, L"TiWorker.exe") == 0 ||
                _wcsicmp(entry.szExeFile, L"MoUsoCoreWorker.exe") == 0 ||
                _wcsicmp(entry.szExeFile, L"DismHost.exe") == 0) {
                found = TRUE;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

static BOOL IsCapturedFileIdentity(HANDLE file, const BY_HANDLE_FILE_INFORMATION* captured)
{
    BY_HANDLE_FILE_INFORMATION current;
    return captured && GetFileInformationByHandle(file, &current) &&
        current.dwVolumeSerialNumber == captured->dwVolumeSerialNumber &&
        current.nFileIndexHigh == captured->nFileIndexHigh &&
        current.nFileIndexLow == captured->nFileIndexLow;
}

static void CaptureSfcCbsStartOffset(void)
{
    HANDLE file;
    LARGE_INTEGER size;
    g_sfcCbsStartOffset.QuadPart = 0;
    g_sfcCbsStartOffsetValid = FALSE;
    g_sfcCbsFileIdentityValid = FALSE;
    g_sfcCbsBoundaryLength = 0;
    ZeroMemory(&g_sfcCbsFileIdentity, sizeof(g_sfcCbsFileIdentity));
    file = CreateFileW(g_cbsLog, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    if (GetFileSizeEx(file, &size) && GetFileInformationByHandle(file, &g_sfcCbsFileIdentity)) {
        g_sfcCbsStartOffset = size;
        g_sfcCbsStartOffsetValid = TRUE;
        g_sfcCbsFileIdentityValid = TRUE;
        if (size.QuadPart > 0) {
            DWORD wanted = size.QuadPart < (LONGLONG)sizeof(g_sfcCbsBoundaryBytes)
                ? (DWORD)size.QuadPart : (DWORD)sizeof(g_sfcCbsBoundaryBytes);
            LARGE_INTEGER boundary;
            DWORD got = 0;
            boundary.QuadPart = size.QuadPart - wanted;
            if (SetFilePointerEx(file, boundary, NULL, FILE_BEGIN) &&
                ReadFile(file, g_sfcCbsBoundaryBytes, wanted, &got, NULL) && got == wanted)
                g_sfcCbsBoundaryLength = wanted;
            else {
                g_sfcCbsStartOffsetValid = FALSE;
                g_sfcCbsFileIdentityValid = FALSE;
            }
        }
    }
    CloseHandle(file);
}

static void AnalyzeCbsLine(char* line, SFC_CBS_RESULT* result)
{
    char lower[8192];
    size_t i, n;
    BOOL isZeroComponentRepair;
    if (!line || !result) return;

    n = strlen(line);
    if (n >= sizeof(lower)) n = sizeof(lower) - 1;
    for (i = 0; i < n; ++i)
        lower[i] = (char)tolower((unsigned char)line[i]);
    lower[n] = '\0';

    if (!strstr(lower, "[sr]")) return;
    result->sawSrRecords = TRUE;
    ++result->srRecordCount;

    /* In the observed CBS format, "Repairing 0 components" is followed by
       a bookkeeping transaction (Begin... / Repair complete). It is not a
       component-verification transaction and must not require Verify complete. */
    if (strstr(lower, "repairing 0 components")) {
        result->pendingZeroComponentRepair = TRUE;
        return;
    }

    if (strstr(lower, "beginning verify and repair transaction")) {
        if (result->inSfcTransaction) {
            /* A new transaction before the previous one closed is ambiguous. */
            result->allTransactionsComplete = FALSE;
        }

        isZeroComponentRepair = result->pendingZeroComponentRepair;
        result->pendingZeroComponentRepair = FALSE;
        result->transactionIsZeroComponentRepair = isZeroComponentRepair;
        result->sawTransactionStart = TRUE;
        result->inSfcTransaction = TRUE;

        if (isZeroComponentRepair) {
            ++result->zeroComponentRepairCount;
        }
        else {
            ++result->transactionCount;
        }

        result->transactionSawCorruption = FALSE;
        result->transactionSawRepairAttempt = FALSE;
        result->transactionSawRepairComplete = FALSE;
        result->transactionSawUnrepairable = FALSE;
        return;
    }

    if (!result->inSfcTransaction) {
        /* Preserve failure evidence outside an open transaction as well. */
        if (result->transactionCount > 0) {
            if (strstr(lower, "cannot repair") || strstr(lower, "could not repair") ||
                strstr(lower, "unable to repair")) {
                result->sawUnrepairable = TRUE;
            }
            else if (strstr(lower, "repairing corrupted") || strstr(lower, "corrupt file") ||
                strstr(lower, "corruption detected") || strstr(lower, "found corrupt")) {
                result->sawCorruption = TRUE;
            }
        }
        return;
    }

    if (strstr(lower, "repairing corrupted file") || strstr(lower, "corrupt file") ||
        strstr(lower, "corruption detected") || strstr(lower, "found corrupt"))
        result->transactionSawCorruption = TRUE;

    if (strstr(lower, "repairing corrupted file") || strstr(lower, "repairing corrupted"))
        result->transactionSawRepairAttempt = TRUE;

    if (strstr(lower, "repair complete") || strstr(lower, "successfully repaired"))
        result->transactionSawRepairComplete = TRUE;

    if (strstr(lower, "cannot repair") || strstr(lower, "could not repair") ||
        strstr(lower, "unable to repair")) {
        result->transactionSawUnrepairable = TRUE;
        /* An unrepairable finding remains relevant even if the transaction is truncated. */
        result->sawUnrepairable = TRUE;
    }

    if (strstr(lower, "verify complete")) {
        /* A zero-component bookkeeping transaction is not counted as a verify batch.
           This branch is defensive; the tested CBS sequence ends it with Repair complete. */
        if (!result->transactionIsZeroComponentRepair) {
            result->sawVerifyComplete = TRUE;
            ++result->completedTransactionCount;
            result->sawCorruption |= result->transactionSawCorruption;
            result->sawRepairAttempt |= result->transactionSawRepairAttempt;
            result->sawUnrepairable |= result->transactionSawUnrepairable;
            if (result->transactionSawRepairAttempt && result->transactionSawRepairComplete)
                result->sawSuccessfulRepair = TRUE;
        }
        result->inSfcTransaction = FALSE;
        result->transactionIsZeroComponentRepair = FALSE;
        return;
    }

    /* The tested zero-component phase closes with Repair complete only.
       Do not treat this generic marker as proof that damaged files were repaired. */
    if (result->transactionIsZeroComponentRepair &&
        strstr(lower, "repair complete")) {
        result->inSfcTransaction = FALSE;
        result->transactionIsZeroComponentRepair = FALSE;
    }
}

/* Only inspect bytes appended after this SFC run began. If CBS.log was
   unavailable or rotated/truncated, do not fall back to older records. */
static BOOL ReadSfcCbsResult(SFC_CBS_RESULT* result)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    LARGE_INTEGER size;
    char* chunk = NULL;
    char* line = NULL;
    DWORD got, lineLength = 0, i;
    ULONGLONG remaining;
    BOOL success = FALSE, readComplete = TRUE;
    if (!result) return FALSE;
    ZeroMemory(result, sizeof(*result));
    result->allTransactionsComplete = TRUE;
    if (!g_sfcCbsStartOffsetValid) return FALSE;
    chunk = (char*)HeapAlloc(GetProcessHeap(), 0, 65536);
    line = (char*)HeapAlloc(GetProcessHeap(), 0, 8192);
    if (!chunk || !line) goto cleanup;
    file = CreateFileW(g_cbsLog, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) goto cleanup;
    if (!GetFileSizeEx(file, &size)) goto cleanup;
    /* Verify that CBS.log is still the same file and that the bytes immediately
       before the captured boundary are unchanged. This rejects common rotation
       and truncate/recreate cases instead of reading unrelated historical data. */
    {
        BY_HANDLE_FILE_INFORMATION currentIdentity;
        if (!g_sfcCbsFileIdentityValid ||
            !GetFileInformationByHandle(file, &currentIdentity) ||
            currentIdentity.dwVolumeSerialNumber != g_sfcCbsFileIdentity.dwVolumeSerialNumber ||
            currentIdentity.nFileIndexHigh != g_sfcCbsFileIdentity.nFileIndexHigh ||
            currentIdentity.nFileIndexLow != g_sfcCbsFileIdentity.nFileIndexLow)
            goto cleanup;
    }
    if (size.QuadPart < g_sfcCbsStartOffset.QuadPart) goto cleanup;
    if (g_sfcCbsBoundaryLength > 0) {
        BYTE boundaryBytes[64];
        LARGE_INTEGER boundary;
        DWORD boundaryGot = 0;
        boundary.QuadPart = g_sfcCbsStartOffset.QuadPart - g_sfcCbsBoundaryLength;
        if (!SetFilePointerEx(file, boundary, NULL, FILE_BEGIN) ||
            !ReadFile(file, boundaryBytes, g_sfcCbsBoundaryLength, &boundaryGot, NULL) ||
            boundaryGot != g_sfcCbsBoundaryLength ||
            memcmp(boundaryBytes, g_sfcCbsBoundaryBytes, g_sfcCbsBoundaryLength) != 0)
            goto cleanup;
    }
    if (!SetFilePointerEx(file, g_sfcCbsStartOffset, NULL, FILE_BEGIN)) goto cleanup;
    remaining = (ULONGLONG)(size.QuadPart - g_sfcCbsStartOffset.QuadPart);
    while (remaining > 0) {
        DWORD request = remaining < 65536 ? (DWORD)remaining : 65536;
        if (!ReadFile(file, chunk, request, &got, NULL) || got == 0) {
            readComplete = FALSE;
            break;
        }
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
            else { readComplete = FALSE; goto cleanup; }
        }
    }
    /* A trailing partial record is not reliable evidence of a completed SFC event. */
    if (lineLength != 0) readComplete = FALSE;
    success = readComplete && remaining == 0 && result->sawSrRecords && result->sawTransactionStart;
cleanup:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (chunk) HeapFree(GetProcessHeap(), 0, chunk);
    if (line) HeapFree(GetProcessHeap(), 0, line);
    return success;
}

static int ClassifySfcFromCbs(void)
{
    SFC_CBS_RESULT result;
    if (g_concurrentServicingDetected) return DIAG_NONE;
    if (!ReadSfcCbsResult(&result)) return DIAG_NONE;
    /* Every real component-verification batch must have its own Verify complete.
       Zero-component repair bookkeeping is counted separately and closes on Repair complete. */
    if (result.transactionCount > 0 && result.sawUnrepairable) return DIAG_SFC_PARTIAL;
    if (result.transactionCount == 0 || !result.sawVerifyComplete ||
        result.inSfcTransaction || result.pendingZeroComponentRepair ||
        !result.allTransactionsComplete ||
        result.completedTransactionCount != result.transactionCount)
        return DIAG_NONE;
    if (result.sawUnrepairable) return DIAG_SFC_PARTIAL;
    if (result.sawCorruption || result.sawRepairAttempt) {
        if (result.sawSuccessfulRepair) return DIAG_SFC_REPAIRED;
        return DIAG_NONE;
    }
    return DIAG_SFC_CLEAN;
}

/* Capture the DISM log boundary so diagnostics are limited to the current command. */
static void CaptureDismLogStartOffset(void)
{
    HANDLE file;
    LARGE_INTEGER size;
    g_dismLogStartOffset.QuadPart = 0;
    g_dismLogStartOffsetValid = FALSE;
    g_dismLogFileIdentityValid = FALSE;
    g_dismLogBoundaryLength = 0;
    g_dismLogErrorCode = 0;
    ZeroMemory(&g_dismLogFileIdentity, sizeof(g_dismLogFileIdentity));
    file = CreateFileW(g_dismLog, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    if (GetFileSizeEx(file, &size) && GetFileInformationByHandle(file, &g_dismLogFileIdentity)) {
        g_dismLogStartOffset = size;
        g_dismLogStartOffsetValid = TRUE;
        g_dismLogFileIdentityValid = TRUE;
        if (size.QuadPart > 0) {
            DWORD wanted = size.QuadPart < (LONGLONG)sizeof(g_dismLogBoundaryBytes)
                ? (DWORD)size.QuadPart : (DWORD)sizeof(g_dismLogBoundaryBytes);
            LARGE_INTEGER boundary;
            DWORD got = 0;
            boundary.QuadPart = size.QuadPart - wanted;
            if (SetFilePointerEx(file, boundary, NULL, FILE_BEGIN) &&
                ReadFile(file, g_dismLogBoundaryBytes, wanted, &got, NULL) && got == wanted)
                g_dismLogBoundaryLength = wanted;
            else {
                g_dismLogStartOffsetValid = FALSE;
                g_dismLogFileIdentityValid = FALSE;
            }
        }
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

/* Detect the RestoreHealth success sentence in one DISM log line.
   DISM logs may be written as single-byte text or UTF-16LE. */
static BOOL LineContainsDismRestoreSuccess(const BYTE* line, DWORD length)
{
    static const char phrase[] = "the restore operation completed successfully";
    DWORD i, j;
    const DWORD phraseLength = (DWORD)(sizeof(phrase) - 1);

    if (!line || length < phraseLength) return FALSE;

    for (i = 0; i + phraseLength <= length; ++i) {
        for (j = 0; j < phraseLength; ++j) {
            BYTE ch = line[i + j];
            if (ch >= 'A' && ch <= 'Z') ch = (BYTE)(ch - 'A' + 'a');
            if (ch != (BYTE)phrase[j]) break;
        }
        if (j == phraseLength) return TRUE;
    }

    if (length >= phraseLength * 2) {
        for (i = 0; i + phraseLength * 2 <= length; ++i) {
            for (j = 0; j < phraseLength; ++j) {
                BYTE ch = line[i + j * 2];
                if (line[i + j * 2 + 1] != 0) break;
                if (ch >= 'A' && ch <= 'Z') ch = (BYTE)(ch - 'A' + 'a');
                if (ch != (BYTE)phrase[j]) break;
            }
            if (j == phraseLength) return TRUE;
        }
    }
    return FALSE;
}

static DWORD ReadDismLogErrorCode(BOOL* trustworthy, BOOL* restoreSuccessFound)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    LARGE_INTEGER size;
    BYTE* chunk = NULL;
    BYTE* line = NULL;
    DWORD got, i, lineLength = 0;
    ULONGLONG remaining;
    DWORD found = 0;
    BOOL complete = FALSE;
    if (trustworthy) *trustworthy = FALSE;
    if (restoreSuccessFound) *restoreSuccessFound = FALSE;
    chunk = (BYTE*)HeapAlloc(GetProcessHeap(), 0, 32768);
    line = (BYTE*)HeapAlloc(GetProcessHeap(), 0, 8192);
    if (!chunk || !line) goto cleanup;
    file = CreateFileW(g_dismLog, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) goto cleanup;
    if (!GetFileSizeEx(file, &size)) goto cleanup;
    if (!g_dismLogStartOffsetValid || !g_dismLogFileIdentityValid) goto cleanup;
    if (!IsCapturedFileIdentity(file, &g_dismLogFileIdentity) ||
        size.QuadPart < g_dismLogStartOffset.QuadPart) {
        /* DISM may rotate dism.log to dism.log.bak. Verify whether the backup
           is the exact file captured before this command. We deliberately do
           not mine it blindly: if rotation occurred, the active log boundary
           is no longer sufficient to prove which records belong to this run. */
        HANDLE backup = CreateFileW(g_dismLogBak, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, NULL);
        g_dismLogRotationDetected = TRUE;
        if (backup != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER backupSize;
            if (GetFileSizeEx(backup, &backupSize) &&
                IsCapturedFileIdentity(backup, &g_dismLogFileIdentity) &&
                backupSize.QuadPart >= g_dismLogStartOffset.QuadPart)
                LogText(L"DISM log archive matches the file captured before this command.");
            CloseHandle(backup);
        }
        goto cleanup;
    }
    if (g_dismLogBoundaryLength > 0) {
        BYTE boundaryBytes[64];
        LARGE_INTEGER boundary;
        DWORD boundaryGot = 0;
        boundary.QuadPart = g_dismLogStartOffset.QuadPart - g_dismLogBoundaryLength;
        if (!SetFilePointerEx(file, boundary, NULL, FILE_BEGIN) ||
            !ReadFile(file, boundaryBytes, g_dismLogBoundaryLength, &boundaryGot, NULL) ||
            boundaryGot != g_dismLogBoundaryLength ||
            memcmp(boundaryBytes, g_dismLogBoundaryBytes, g_dismLogBoundaryLength) != 0)
            goto cleanup;
    }
    if (!SetFilePointerEx(file, g_dismLogStartOffset, NULL, FILE_BEGIN)) goto cleanup;
    remaining = (ULONGLONG)(size.QuadPart - g_dismLogStartOffset.QuadPart);
    while (remaining > 0) {
        DWORD request = remaining < 32768 ? (DWORD)remaining : 32768;
        if (!ReadFile(file, chunk, request, &got, NULL) || got == 0) goto cleanup;
        remaining -= got;
        for (i = 0; i < got; ++i) {
            BYTE ch = chunk[i];
            if (ch == '\n' || ch == '\r') {
                if (lineLength) {
                    DWORD code = FindDismErrorCodeInLine(line, lineLength);
                    if (code) found = code;
                    if (restoreSuccessFound && LineContainsDismRestoreSuccess(line, lineLength))
                        *restoreSuccessFound = TRUE;
                    lineLength = 0;
                }
            }
            else if (lineLength < 8192) line[lineLength++] = ch;
            else goto cleanup;
        }
    }
    /* Do not classify a trailing partial log line; it may still be written. */
    if (lineLength != 0) goto cleanup;
    complete = (remaining == 0);
cleanup:
    if (trustworthy) *trustworthy = complete;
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

static void RecordOperationDiagnostic(const wchar_t* label, DWORD exitCode, int diagnostic);

static void LogDiagnosticSummary(const wchar_t* label, DWORD exitCode)
{
    int d = (int)InterlockedCompareExchange(&g_detectedDiagnostic, DIAG_NONE, DIAG_NONE);
    BOOL isSfc = label && wcsstr(label, L"SFC") != NULL;
    BOOL isDism = label && wcsstr(label, L"DISM") != NULL;

    if (isDism) {
        BOOL dismLogTrustworthy = FALSE;
        BOOL restoreSuccessInLog = FALSE;
        BOOL isRestoreHealth = label && wcsstr(label, L"RestoreHealth") != NULL &&
            wcsstr(label, L"ScanHealth") == NULL;

        if (g_concurrentServicingDetected) {
            LogText(L"NOTE: Another Windows servicing client was detected. Shared DISM/CBS log evidence was not used for automatic attribution.");
        }
        else {
            g_dismLogErrorCode = ReadDismLogErrorCode(&dismLogTrustworthy, &restoreSuccessInLog);
        }

        if (g_dismLogRotationDetected)
            LogText(L"NOTE: DISM log rotation was detected. Log-based attribution was withheld because the current-run log segment could not be verified.");

        if (dismLogTrustworthy) {
            if (isRestoreHealth) {
                LogText(restoreSuccessInLog
                    ? L"DISM log read completed; RestoreHealth success marker found in the current-run log segment."
                    : L"DISM log read completed; no RestoreHealth success marker was found. Command output remains the primary success evidence.");
            }
            else {
                LogText(L"DISM log read completed for this operation; RestoreHealth-specific markers are not applicable.");
            }
        }

        if (g_dismLogErrorCode && dismLogTrustworthy) {
            wchar_t diagnosticLine[128];
            StringCchPrintfW(diagnosticLine, _countof(diagnosticLine),
                L"DISM log HRESULT: 0x%08lX", g_dismLogErrorCode);
            LogText(diagnosticLine);
            LogText(DescribeDismErrorCode(g_dismLogErrorCode));
        }

        if (exitCode != 0) {
            if (g_dismLogErrorCode && dismLogTrustworthy) d = DIAG_DISM_FAILED;
            else if (d != DIAG_SOURCE_MISSING) d = DIAG_OTHER_ERROR;
        }
        else if (g_dismLogErrorCode && dismLogTrustworthy) {
            /* A log HRESULT is retained as diagnostic context, but a single error
               record is not proof that this command failed when its process exit
               code is zero. Explicit command output and the follow-up verification
               path determine whether the operation can be accepted. */
            LogText(L"NOTE: A DISM HRESULT was present in the current log segment, but it is not treated as a failure by itself because the command exited successfully.");
        }
        if (exitCode == 0 && isRestoreHealth) {
            /* The process exit code and explicit RestoreHealth success sentence are
               the primary result evidence. DISM log attribution is supplementary:
               a missing, rotated, or concurrently modified log must not turn a
               successful command into an inconclusive result by itself. Explicit
               command-output failures and nonzero process exit codes are handled above. */
            if (d != DIAG_DISM_REPAIR_SUCCESS && d != DIAG_SOURCE_MISSING) {
                BOOL sourceError = dismLogTrustworthy &&
                    (g_dismLogErrorCode == 0x800F081F || g_dismLogErrorCode == 0x800F0906 ||
                        g_dismLogErrorCode == 0x800F0954);
                d = sourceError ? DIAG_SOURCE_MISSING : DIAG_INCONCLUSIVE;
            }
        }
        else if (d == DIAG_NONE || d == DIAG_OTHER_ERROR) {
            d = DIAG_INCONCLUSIVE;
        }
    }

    if (isSfc) {
        int cbsDiagnostic = ClassifySfcFromCbs();
        if (g_concurrentServicingDetected)
            LogText(L"NOTE: Another Windows servicing client was detected. CBS.log evidence was not used for automatic SFC attribution.");
        BOOL outputIsDefinitive = (d == DIAG_SFC_CLEAN || d == DIAG_SFC_REPAIRED ||
            d == DIAG_SFC_PARTIAL || d == DIAG_SFC_FAILED);
        BOOL cbsIsDefinitive = (cbsDiagnostic == DIAG_SFC_CLEAN ||
            cbsDiagnostic == DIAG_SFC_REPAIRED || cbsDiagnostic == DIAG_SFC_PARTIAL);

        if (exitCode != 0 && d != DIAG_SFC_PARTIAL && d != DIAG_SFC_FAILED) {
            d = DIAG_SFC_FAILED;
        }
        else if (outputIsDefinitive && cbsIsDefinitive && d != cbsDiagnostic) {
            /* Conflicting authoritative sources must never be reported as healthy. */
            d = DIAG_INCONCLUSIVE;
        }
        else if (!outputIsDefinitive && exitCode == 0) {
            /* SFC console text is localized on some Windows installations. When the
               command completed successfully and the current-run CBS transaction
               independently contains a complete, classifiable SFC result, use that
               result instead of returning INCONCLUSIVE solely because the console
               wording was not recognized. Missing or incomplete CBS evidence remains
               inconclusive; it is never treated as a clean result. */
            if (cbsIsDefinitive)
                d = cbsDiagnostic;
            else
                d = DIAG_INCONCLUSIVE;
        }
    }
    else if (exitCode != 0 && d != DIAG_DISM_FAILED && d != DIAG_SOURCE_MISSING && d != DIAG_OTHER_ERROR) {
        d = DIAG_OTHER_ERROR;
    }

    RecordOperationDiagnostic(label, exitCode, d);
}

static void RecordOperationDiagnostic(const wchar_t* label, DWORD exitCode, int diagnostic)
{
    OPERATION_DIAGNOSTIC* item;
    if (g_operationDiagnosticCount >= MAX_OPERATION_DIAGNOSTICS) return;
    item = &g_operationDiagnostics[g_operationDiagnosticCount++];
    ZeroMemory(item, sizeof(*item));
    if (label) StringCchCopyW(item->label, _countof(item->label), label);
    item->exitCode = exitCode;
    item->diagnostic = diagnostic;
}

/* Return the most recently classified operation result. The worker thread is the
   sole writer while an operation is running, so no additional lock is required. */
static int GetLastOperationDiagnostic(void)
{
    if (g_operationDiagnosticCount <= 0) return DIAG_NONE;
    return g_operationDiagnostics[g_operationDiagnosticCount - 1].diagnostic;
}

/* Locale-aware timestamps: follow the user's Windows regional date/time settings. */
static void FormatLocalTimestamp(wchar_t* output, size_t outputCount)
{
    SYSTEMTIME now;
    wchar_t datePart[80] = L"", timePart[80] = L"";
    GetLocalTime(&now);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &now, NULL,
        datePart, (int)_countof(datePart), NULL);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &now, NULL,
        timePart, (int)_countof(timePart));
    StringCchPrintfW(output, outputCount, L"%s %s", datePart, timePart);
}

static unsigned GetPriorTestCount(const wchar_t* label)
{
    unsigned count = 0;
    int i;
    if (!label) return 0;
    for (i = 0; i < g_operationDiagnosticCount; ++i) {
        if (_wcsicmp(g_operationDiagnostics[i].label, label) == 0)
            ++count;
    }
    return count;
}

static void BeginLogTest(const wchar_t* label, ULONGLONG* startedAt)
{
    wchar_t timestamp[180], heading[384];
    unsigned occurrence = GetPriorTestCount(label) + 1;
    LONG sequence = InterlockedIncrement(&g_operationSequence);
    FormatLocalTimestamp(timestamp, _countof(timestamp));
    if (startedAt) *startedAt = GetTickCount64();
    LogText(L"");
    LogText(L"============================================================");
    StringCchPrintfW(heading, _countof(heading), L"OPERATION #%ld", sequence);
    LogText(heading);
    StringCchPrintfW(heading, _countof(heading), L"SESSION ID: %s", g_sessionId);
    LogText(heading);
    if (occurrence > 1)
        StringCchPrintfW(heading, _countof(heading), L"TEST: %s  (RUN %u)", label ? label : L"Operation", occurrence);
    else
        StringCchPrintfW(heading, _countof(heading), L"TEST: %s", label ? label : L"Operation");
    LogText(heading);
    StringCchPrintfW(heading, _countof(heading), L"Started: %s", timestamp);
    LogText(heading);
    LogText(L"============================================================");
}

static const wchar_t* GetDiagnosticResultText(int diagnostic, DWORD exitCode)
{
    if (diagnostic == DIAG_DISM_HEALTHY || diagnostic == DIAG_SFC_CLEAN)
        return L"SUCCESS - no corruption or integrity violations detected";
    if (diagnostic == DIAG_DISM_REPAIR_SUCCESS || diagnostic == DIAG_SFC_REPAIRED)
        return L"SUCCESS - detected problems were reported as repaired";
    if (diagnostic == DIAG_DISM_REPAIRABLE)
        return L"WARNING - component-store errors detected; repair may be needed";
    if (diagnostic == DIAG_DISM_NONREPAIRABLE || diagnostic == DIAG_SFC_PARTIAL ||
        diagnostic == DIAG_SFC_FAILED || diagnostic == DIAG_DISM_FAILED ||
        diagnostic == DIAG_SOURCE_MISSING || diagnostic == DIAG_OTHER_ERROR)
        return L"FAILED / ATTENTION REQUIRED - review the diagnostic details";
    if (diagnostic == DIAG_RESTORE_UNVERIFIED_HEALTHY || diagnostic == DIAG_INCONCLUSIVE || diagnostic == DIAG_NONE)
        return L"NOT CONFIRMED - available evidence was insufficient";
    return exitCode == 0 ? L"COMPLETED - review diagnostic details" : L"FAILED - command returned an error";
}

static void EndLogTest(ULONGLONG startedAt, int diagnostic, DWORD exitCode)
{
    wchar_t line[256], timestamp[180];
    ULONGLONG elapsed = startedAt ? GetTickCount64() - startedAt : 0;
    unsigned hours = (unsigned)(elapsed / 3600000ULL);
    unsigned minutes = (unsigned)((elapsed / 60000ULL) % 60ULL);
    unsigned seconds = (unsigned)((elapsed / 1000ULL) % 60ULL);
    FormatLocalTimestamp(timestamp, _countof(timestamp));
    LogText(L"------------------------------------------------------------");
    StringCchPrintfW(line, _countof(line), L"RESULT: %s", GetDiagnosticResultText(diagnostic, exitCode));
    LogText(line);
    StringCchPrintfW(line, _countof(line), L"Completed: %s", timestamp);
    LogText(line);
    StringCchPrintfW(line, _countof(line), L"Duration: %02u:%02u:%02u", hours, minutes, seconds);
    LogText(line);
    LogText(L"============================================================");
}


static BOOL IsSfcResultAcceptable(void)
{
    int diagnostic = GetLastOperationDiagnostic();
    return diagnostic == DIAG_SFC_CLEAN || diagnostic == DIAG_SFC_REPAIRED;
}

static void LogOverallDiagnosticSummary(BOOL stopped)
{
    int i;
    BOOL hasFailure = FALSE;
    BOOL hasRepair = FALSE;
    BOOL hasDetectedIssue = FALSE;
    BOOL hasUnknown = FALSE;
    BOOL hasVerificationNote = FALSE;

    LogText(L"");
    LogText(L"============================================================");
    LogText(L"OPERATION SUMMARY");
    LogText(L"============================================================");

    if (g_operationDiagnosticCount == 0) hasUnknown = TRUE;

    for (i = 0; i < g_operationDiagnosticCount; ++i) {
        const OPERATION_DIAGNOSTIC* item = &g_operationDiagnostics[i];
        const wchar_t* result = L"Result could not be confirmed";
        int d = item->diagnostic;

        if (d == DIAG_DISM_HEALTHY) result = L"Windows component store is healthy";
        else if (d == DIAG_SFC_CLEAN) result = L"No damaged Windows system files found";
        else if (d == DIAG_DISM_REPAIRABLE) {
            result = L"Windows component store has errors; repair may be needed";
            hasDetectedIssue = TRUE;
        }
        else if (d == DIAG_DISM_NONREPAIRABLE) {
            result = L"Windows component store could not be repaired";
            hasFailure = TRUE;
        }
        else if (d == DIAG_DISM_REPAIR_SUCCESS || d == DIAG_SFC_REPAIRED) {
            result = L"Detected problems were reported as repaired";
            hasRepair = TRUE;
        }
        else if (d == DIAG_SFC_PARTIAL) {
            result = L"Some damaged Windows files could not be repaired";
            hasFailure = TRUE;
        }
        else if (d == DIAG_RESTORE_UNVERIFIED_HEALTHY) {
            result = L"Follow-up check found no errors; repair result could not be fully confirmed";
            hasVerificationNote = TRUE;
        }
        else if (d == DIAG_SFC_FAILED || d == DIAG_DISM_FAILED || d == DIAG_SOURCE_MISSING || d == DIAG_OTHER_ERROR) {
            result = L"The operation reported an error. See the log details.";
            hasFailure = TRUE;
        }
        else if (d == DIAG_INCONCLUSIVE || d == DIAG_NONE) {
            hasUnknown = TRUE;
        }

        {
            wchar_t line[384];
            LogText(item->label[0] ? item->label : L"Operation");
            StringCchPrintfW(line, _countof(line), L"  Result: %s", result);
            LogText(line);
        }
    }

    LogText(L"------------------------------------------------------------");
    LogText(L"OVERALL RESULT");

    if (stopped) {
        LogText(L"OPERATION STOPPED");
        LogText(L"The operation was stopped before all selected steps finished.");
    }
    else if (hasFailure) {
        LogText(L"PROBLEM DETECTED");
        LogText(L"One or more steps reported an error or could not complete the repair.");
    }
    else if (hasUnknown) {
        LogText(L"RESULT COULD NOT BE CONFIRMED");
        LogText(L"There was not enough information to confirm the Windows status.");
    }
    else if (hasVerificationNote) {
        LogText(L"COMPLETED - CHECK RESULT");
        LogText(L"The follow-up check found no errors, but the repair could not be fully confirmed.");
    }
    else if (hasRepair) {
        LogText(L"REPAIRS COMPLETED SUCCESSFULLY");
        LogText(L"Run a follow-up scan to check the current Windows status.");
    }
    else if (hasDetectedIssue) {
        LogText(L"ISSUE DETECTED");
        LogText(L"The scan detected component-store corruption. Review the recommended repair steps.");
    }
    else {
        LogText(L"NO ISSUES DETECTED");
        LogText(L"The completed checks did not detect the reported types of corruption.");
    }

    LogText(L"============================================================");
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
        if (numericProgress >= 0.0 && numericProgress <= 100.0 && g_hwnd) {
            /* Preserve tenths only for DISM. SFC keeps its existing integer path. */
            WPARAM progressValue = g_currentCommandIsDism
                ? (WPARAM)((numericProgress * 10.0) + 0.5)
                : (WPARAM)percentage;
            PostMessageW(g_hwnd, WM_APP_PROGRESS, progressValue,
                g_currentCommandIsDism ? 1 : 0);
        }
        /* Percentage output is used only to update the progress bar.
           Do not append SFC percentage lines to the operation log. */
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
    if (addLength > ((size_t)-1) - g_eventLogLength - 1) {
        g_eventLogIncomplete = TRUE;
        return;
    }
    required = g_eventLogLength + addLength + 1;
    if (required > g_eventLogCapacity) {
        newCapacity = g_eventLogCapacity ? g_eventLogCapacity : 4096;
        while (newCapacity < required && newCapacity < (((size_t)-1) / sizeof(wchar_t)) / 2)
            newCapacity *= 2;
        if (newCapacity < required) {
            g_eventLogIncomplete = TRUE;
            return;
        }
        if (g_eventLogBuffer)
            resized = (wchar_t*)HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                g_eventLogBuffer, newCapacity * sizeof(wchar_t));
        else
            resized = (wchar_t*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                newCapacity * sizeof(wchar_t));
        if (!resized) {
            g_eventLogIncomplete = TRUE;
            return;
        }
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
    g_eventLogIncomplete = FALSE;
    if (g_eventLogBuffer) g_eventLogBuffer[0] = L'\0';
}

/* Configure the standard Win32 EDIT control for plain-text log output.
   Rich Edit formatting is intentionally not used. */
static void ConfigurePlainLog(HWND edit)
{
    if (!edit) return;
    SendMessageW(edit, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
}

/* Append one plain-text line. The standard EDIT control handles the text,
   selection and scrolling without loading Rich Edit or applying formatting. */
static void AppendPlainLogLine(HWND edit, const wchar_t* text)
{
    LONG end;
    if (!edit || !text) return;

    end = (LONG)GetWindowTextLengthW(edit);
    SendMessageW(edit, EM_SETSEL, (WPARAM)end, (LPARAM)end);
    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)text);
    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
    end = (LONG)GetWindowTextLengthW(edit);
    SendMessageW(edit, EM_SETSEL, (WPARAM)end, (LPARAM)end);
    SendMessageW(edit, EM_SCROLLCARET, 0, 0);
}

static void AppendLogOnUiThread(const wchar_t* text)
{
    if (!text) return;

    /* Keep the plain-text event buffer unchanged for Save Log, while both
       visible plain-text EDIT controls receive the same complete lines. */
    AppendEventLogBuffer(text);
    if (g_log) AppendPlainLogLine(g_log, text);
    if (g_logViewEdit) AppendPlainLogLine(g_logViewEdit, text);
}

static void PopulatePlainLogFromBuffer(HWND edit, const wchar_t* buffer)
{
    const wchar_t* line;
    wchar_t* p;
    wchar_t* copy;
    size_t length;
    if (!edit) return;
    SetWindowTextW(edit, L"");
    if (!buffer || !*buffer) return;

    length = wcslen(buffer);
    copy = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, (length + 1) * sizeof(wchar_t));
    if (!copy) return;
    memcpy(copy, buffer, (length + 1) * sizeof(wchar_t));

    line = copy;
    for (p = copy; ; ++p) {
        if (*p == L'\r' || *p == L'\n' || *p == L'\0') {
            wchar_t saved = *p;
            *p = L'\0';
            if (saved && (p > line || line == copy)) AppendPlainLogLine(edit, line);
            if (!saved) break;
            if (saved == L'\r' && p[1] == L'\n') ++p;
            line = p + 1;
        }
    }
    HeapFree(GetProcessHeap(), 0, copy);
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
        SetWindowTextW(g_operationStatus, L"READY");
    if (!busy && g_operationCommand)
        SetWindowTextW(g_operationCommand, L"Select an operation");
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
    BOOL decodeSfcUtf16Le = (label && wcsstr(label, L"SFC") && wcsstr(label, L"fallback"));
    BOOL havePendingSfcByte = FALSE;
    BOOL firstSfcCodeUnit = TRUE;
    BYTE pendingSfcByte = 0;
    DWORD exitCode = 1;
    BOOL success = FALSE;
    ULONGLONG testStartedAt = 0;
    BOOL testSectionStarted = FALSE;
    int diagnosticCountAtStart = g_operationDiagnosticCount;

    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    InterlockedExchange(&g_detectedDiagnostic, DIAG_NONE);
    g_currentCommandIsDism = (exe && wcsstr(exe, L"dism.exe") != NULL);
    g_dismLogRotationDetected = FALSE;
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
    BeginLogTest(label, &testStartedAt);
    testSectionStarted = TRUE;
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

    {
        ULONGLONG processExitObservedAt = 0;
        BOOL pipeErrorLogged = FALSE;
        for (;;) {
            DWORD available = 0;
            if (PeekNamedPipe(rd, NULL, 0, NULL, &available, NULL)) {
                if (available > 0) {
                    char bytes[2048];
                    DWORD got = 0;
                    DWORD request = available < sizeof(bytes) ? available : (DWORD)sizeof(bytes);
                    if (ReadFile(rd, bytes, request, &got, NULL) && got > 0) {
                        int count = 0;
                        if (decodeSfcUtf16Le) {
                            /* sfc.exe writes UTF-16LE to a redirected pipe. Keep an
                               odd byte so a code unit split between reads stays intact. */
                            DWORD bi;
                            for (bi = 0; bi < got; ++bi) {
                                wchar_t ch;
                                if (!havePendingSfcByte) {
                                    pendingSfcByte = (BYTE)bytes[bi];
                                    havePendingSfcByte = TRUE;
                                    continue;
                                }
                                ch = (wchar_t)((WORD)pendingSfcByte | ((WORD)(BYTE)bytes[bi] << 8));
                                havePendingSfcByte = FALSE;
                                if (!(firstSfcCodeUnit && ch == 0xFEFF)) wide[count++] = ch;
                                firstSfcCodeUnit = FALSE;
                            }
                        }
                        else {
                            count = MultiByteToWideChar(CP_OEMCP, 0, bytes, (int)got, wide, 4095);
                            if (count <= 0)
                                count = MultiByteToWideChar(CP_ACP, 0, bytes, (int)got, wide, 4095);
                        }
                        if (count > 0) {
                            ProcessCommandOutput(wide, (size_t)count, outputLine,
                                4096, &outputLineLength,
                                lastProgressValue, _countof(lastProgressValue));
                        }
                    }
                    else if (GetLastError() == ERROR_BROKEN_PIPE) {
                        break;
                    }
                    else {
                        DWORD readError = GetLastError();
                        if (!pipeErrorLogged) {
                            StringCchPrintfW(line, 256,
                                L"WARNING: Command output could not be read completely. Windows error: %lu", readError);
                            LogText(line);
                            pipeErrorLogged = TRUE;
                        }
                        Sleep(50);
                    }
                }
                else {
                    DWORD waitResult = WaitForSingleObject(pi.hProcess, 50);
                    if (waitResult == WAIT_OBJECT_0) {
                        if (!processExitObservedAt) processExitObservedAt = GetTickCount64();
                        /* Allow a short drain period for buffered output. A child process
                           that inherited the pipe must not keep this reader alive forever. */
                        if (GetTickCount64() - processExitObservedAt >= 2000) break;
                    }
                    else if (waitResult == WAIT_FAILED && !pipeErrorLogged) {
                        StringCchPrintfW(line, 256,
                            L"WARNING: Could not query command process state. Windows error: %lu", GetLastError());
                        LogText(line);
                        pipeErrorLogged = TRUE;
                        Sleep(50);
                    }
                }
            }
            else {
                DWORD pipeError = GetLastError();
                if (pipeError == ERROR_BROKEN_PIPE) break;
                if (!pipeErrorLogged) {
                    StringCchPrintfW(line, 256,
                        L"WARNING: Command output pipe polling failed. Windows error: %lu", pipeError);
                    LogText(line);
                    pipeErrorLogged = TRUE;
                }
                /* Do not spin if output capture is unavailable. The active repair
                   process is still allowed to finish; it is never force-terminated. */
                if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
            }
        }
    }
    if (havePendingSfcByte)
        LogText(L"WARNING: SFC fallback output ended with an incomplete UTF-16LE byte.");
    if (outputLineLength > 0) {
        outputLine[outputLineLength] = L'\0';
        FlushCommandOutputLine(outputLine, lastProgressValue, _countof(lastProgressValue));
    }

    {
        DWORD waitResult = WaitForSingleObject(pi.hProcess, INFINITE);
        if (waitResult != WAIT_OBJECT_0) {
            DWORD waitError = (waitResult == WAIT_FAILED) ? GetLastError() : ERROR_GEN_FAILURE;
            StringCchPrintfW(line, 256,
                L"ERROR: Waiting for the command process failed. Result: %lu; Windows error: %lu",
                waitResult, waitError);
            LogText(line);
            exitCode = 1;
        }
        else if (!GetExitCodeProcess(pi.hProcess, &exitCode)) {
            DWORD exitError = GetLastError();
            StringCchPrintfW(line, 256,
                L"ERROR: Could not retrieve the command process exit code. Windows error: %lu", exitError);
            LogText(line);
            exitCode = 1;
        }
    }

    StringCchPrintfW(line, 256, L"Process exit code: %lu", exitCode);
    LogText(line);
    success = (exitCode == 0);
    LogText(success ? L"Command completed successfully." :
        L"ERROR: Command returned a non-zero exit code. Review the diagnostic output above and the Windows servicing logs for details.");
    LogDiagnosticSummary(label, exitCode);
    EndLogTest(testStartedAt,
        g_operationDiagnosticCount > diagnosticCountAtStart ? GetLastOperationDiagnostic() : DIAG_NONE,
        exitCode);
    testSectionStarted = FALSE;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

cleanup:
    /* Record failures that bypass normal command-result classification. */
    if (g_operationDiagnosticCount == diagnosticCountAtStart) {
        RecordOperationDiagnostic(label ? label : L"Command", exitCode, DIAG_OTHER_ERROR);
        LogText(L"DIAGNOSTIC: The command did not reach normal result classification; recording a technical error.");
    }
    if (testSectionStarted) {
        EndLogTest(testStartedAt, GetLastOperationDiagnostic(), exitCode);
        testSectionStarted = FALSE;
    }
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
        RecordOperationDiagnostic(label ? label : L"DISM command", 1, DIAG_OTHER_ERROR);
        return FALSE;
    }

    {
        BOOL commandSucceeded = RunCommand(g_dismExe, localizedArgs, label);
        BOOL isRestoreHealth = wcsstr(args, L"/RestoreHealth") != NULL;
        if (isRestoreHealth) {
            int diagnostic = GetLastOperationDiagnostic();
            BOOL definitiveFailure = !commandSucceeded ||
                diagnostic == DIAG_SOURCE_MISSING ||
                diagnostic == DIAG_DISM_FAILED ||
                diagnostic == DIAG_OTHER_ERROR;

            if (commandSucceeded && diagnostic == DIAG_DISM_REPAIR_SUCCESS) {
                LogText(L"RESTOREHEALTH COMMAND VERIFIED: process exit code is 0 and command output explicitly confirms that the restore operation completed successfully.");
                LogText(L"The DISM log is supplementary evidence; its success marker is reported separately and is not claimed by this message.");
                return TRUE;
            }

            /* A clean verification scan may resolve missing success evidence, but it
               must never override an explicit command failure or source-missing result.
               A standalone HRESULT line is retained as context, not treated as proof
               of failure without corroborating command evidence. */
            if (commandSucceeded && diagnostic == DIAG_INCONCLUSIVE && !definitiveFailure) {
                BOOL verificationSucceeded;
                LogText(L"RESTOREHEALTH RESULT INCONCLUSIVE: the command did not produce all required success evidence.");
                if (InterlockedCompareExchange(&g_cancelRequested, 0, 0) != 0) {
                    LogText(L"Cancellation was requested. The follow-up ScanHealth will not be started.");
                    return FALSE;
                }
                LogText(L"Running an additional DISM ScanHealth to verify the current component-store state before deciding whether SFC can start.");
                verificationSucceeded = RunDism(
                    L"/Online /Cleanup-Image /ScanHealth",
                    L"DISM /ScanHealth (component-store verification)");

                if (verificationSucceeded &&
                    GetLastOperationDiagnostic() == DIAG_DISM_HEALTHY) {
                    /* Preserve the distinction: RestoreHealth was not verified, but
                       the follow-up scan independently established a healthy store. */
                    if (g_operationDiagnosticCount >= 2 &&
                        wcsstr(g_operationDiagnostics[g_operationDiagnosticCount - 2].label, L"RestoreHealth")) {
                        g_operationDiagnostics[g_operationDiagnosticCount - 2].diagnostic =
                            DIAG_RESTORE_UNVERIFIED_HEALTHY;
                    }
                    LogText(L"RESTOREHEALTH FOLLOW-UP VERIFIED: the additional ScanHealth found no component store corruption.");
                    LogText(L"RestoreHealth itself remains unverified, but the current component-store state is healthy. The full repair sequence will continue to SFC.");
                    return TRUE;
                }

                {
                    int verificationDiagnostic = GetLastOperationDiagnostic();
                    if (verificationDiagnostic == DIAG_DISM_REPAIRABLE ||
                        verificationDiagnostic == DIAG_DISM_NONREPAIRABLE) {
                        InterlockedExchange(&g_stopReason, STOP_REASON_SCANHEALTH_CORRUPTION);
                        LogText(L"RESTOREHEALTH VERIFICATION FAILED: ScanHealth detected component-store corruption.");
                    }
                    else {
                        InterlockedExchange(&g_stopReason, STOP_REASON_SCANHEALTH_INCONCLUSIVE);
                        LogText(L"RESTOREHEALTH VERIFICATION FAILED: ScanHealth could not establish the current component-store state.");
                    }
                }
                LogText(L"The full repair sequence will stop here; SFC will not be started automatically.");
                LogText(L"Recommended action: sign out, sign in directly with the Windows Administrator account, and run Windows System Repair Manager again. If the problem continues, review the DISM and CBS logs.");
                return FALSE;
            }

            InterlockedExchange(&g_stopReason, STOP_REASON_DISM_NOT_VERIFIED);
            LogText(L"RESTOREHEALTH NOT VERIFIED: the process failed or the available evidence indicates a technical error.");
            if (diagnostic == DIAG_SOURCE_MISSING || g_dismLogErrorCode == 0x800F081F ||
                g_dismLogErrorCode == 0x800F0906 || g_dismLogErrorCode == 0x800F0954) {
                LogText(L"The repair source could not be used. A clean ScanHealth result will not override this RestoreHealth failure.");
            }
            else if (diagnostic == DIAG_INCONCLUSIVE || diagnostic == DIAG_NONE) {
                LogText(L"The RestoreHealth result could not be verified and the follow-up verification scan was not eligible to run or did not complete.");
            }
            else {
                LogText(L"DISM reported a failure. The full repair sequence will stop here; SFC will not be started automatically.");
            }
            LogText(L"Recommended action: sign out, sign in directly with the Windows Administrator account, and run Windows System Repair Manager again. If the problem continues, review the DISM and CBS logs.");
            return FALSE;
        }
        return commandSucceeded;
    }
}

static void StripAndProcessTerminalText(const wchar_t* input, size_t count,
    wchar_t* line, size_t lineCount, size_t* lineLength,
    wchar_t* lastProgressValue, size_t progressValueCount, int* escapeState)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        wchar_t ch = input[i];
        if (*escapeState == 1) {
            if (ch == L'[') *escapeState = 2;       /* CSI */
            else if (ch == L']') *escapeState = 3;  /* OSC: title and terminal metadata */
            else *escapeState = 0;                 /* Ignore other two-byte escapes. */
            continue;
        }
        if (*escapeState == 2) {
            if (ch >= L'@' && ch <= L'~') *escapeState = 0;
            continue;
        }
        if (*escapeState == 3) {
            if (ch == 0x07) *escapeState = 0;       /* OSC terminated by BEL */
            else if (ch == 0x1B) *escapeState = 4;  /* Possible ST terminator */
            continue;
        }
        if (*escapeState == 4) {
            *escapeState = (ch == L'\\') ? 0 : 3; /* OSC may end with ESC \ */
            continue;
        }
        if (ch == 0x1B) { *escapeState = 1; continue; }
        if (ch == 0x07) continue; /* Never display a stray terminal BEL control character. */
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

/* Read one byte from the pending prefix followed by the current input. */
static BOOL GetUtf8StreamByte(const BYTE* pending, size_t pendingLength,
    const BYTE* input, size_t inputLength, size_t index, BYTE* value)
{
    if (!value)
        return FALSE;

    if (index < pendingLength) {
        if (!pending)
            return FALSE;
        *value = pending[index];
        return TRUE;
    }

    index -= pendingLength;
    if (!input || index >= inputLength)
        return FALSE;

    *value = input[index];
    return TRUE;
}

/*
 * Decode ConPTY output as a UTF-8 byte stream.
 *
 * A ReadFile call can end in the middle of a multi-byte UTF-8 character.
 * Keep up to three trailing bytes and prepend them to the next read instead
 * of treating an incomplete read buffer as OEM-encoded text. Invalid byte
 * sequences are represented by U+FFFD so decoding can continue safely.
 */
static size_t DecodeUtf8Stream(const BYTE* input, size_t inputLength,
    BYTE* pending, size_t* pendingLength,
    wchar_t* output, size_t outputCapacity, BOOL flushPending)
{
    size_t prefixLength;
    size_t streamLength;
    size_t inputOffset = 0;
    size_t outputLength = 0;

    if (!pending || !pendingLength || !output || outputCapacity == 0)
        return 0;

    prefixLength = *pendingLength;
    if (prefixLength > 3)
        prefixLength = 0;

    /* The caller reads at most 4096 bytes; keep this routine bounded too. */
    if (prefixLength > 4096)
        prefixLength = 0;
    if (inputLength > 4096 - prefixLength)
        inputLength = 4096 - prefixLength;

    streamLength = prefixLength + inputLength;
    *pendingLength = 0;

    while (inputOffset < streamLength) {
        size_t remainingBytes = streamLength - inputOffset;
        BYTE lead = 0;
        BYTE secondByte = 0;
        DWORD codePoint = 0;
        size_t sequenceLength = 1;
        size_t j;
        BOOL valid = TRUE;

        if (!GetUtf8StreamByte(pending, prefixLength, input, inputLength,
            inputOffset, &lead)) {
            break;
        }

        if (lead <= 0x7F) {
            codePoint = lead;
            sequenceLength = 1;
        }
        else if (lead >= 0xC2 && lead <= 0xDF) {
            codePoint = lead & 0x1F;
            sequenceLength = 2;
        }
        else if (lead >= 0xE0 && lead <= 0xEF) {
            codePoint = lead & 0x0F;
            sequenceLength = 3;
        }
        else if (lead >= 0xF0 && lead <= 0xF4) {
            codePoint = lead & 0x07;
            sequenceLength = 4;
        }
        else {
            codePoint = 0xFFFD;
            sequenceLength = 1;
            valid = FALSE;
        }

        if (valid && remainingBytes < sequenceLength) {
            if (!flushPending) {
                size_t tailLength = remainingBytes;
                if (tailLength <= 3) {
                    for (j = 0; j < tailLength; ++j) {
                        BYTE tailByte = 0;
                        if (!GetUtf8StreamByte(pending, prefixLength,
                            input, inputLength, inputOffset + j, &tailByte)) {
                            tailLength = j;
                            break;
                        }
                        pending[j] = tailByte;
                    }
                    *pendingLength = tailLength;
                }
                break;
            }
            codePoint = 0xFFFD;
            sequenceLength = 1;
            valid = FALSE;
        }

        if (valid && sequenceLength > 1) {
            for (j = 1; j < sequenceLength; ++j) {
                BYTE continuation = 0;

                if (j >= remainingBytes ||
                    !GetUtf8StreamByte(pending, prefixLength, input,
                        inputLength, inputOffset + j, &continuation)) {
                    valid = FALSE;
                    break;
                }
                if (j == 1)
                    secondByte = continuation;
                if ((continuation & 0xC0) != 0x80) {
                    valid = FALSE;
                    break;
                }
                codePoint = (codePoint << 6) | (continuation & 0x3F);
            }

            /* Reject overlong encodings, UTF-16 surrogate values and values
               beyond the Unicode scalar range. */
            if (valid && ((sequenceLength == 3 && lead == 0xE0 && secondByte < 0xA0) ||
                (sequenceLength == 3 && lead == 0xED && secondByte >= 0xA0) ||
                (sequenceLength == 4 && lead == 0xF0 && secondByte < 0x90) ||
                (sequenceLength == 4 && lead == 0xF4 && secondByte > 0x8F) ||
                codePoint > 0x10FFFF ||
                (codePoint >= 0xD800 && codePoint <= 0xDFFF))) {
                valid = FALSE;
            }
        }

        if (!valid) {
            codePoint = 0xFFFD;
            sequenceLength = 1;
        }

        if (codePoint <= 0xFFFF) {
            if (outputLength >= outputCapacity)
                break;
            output[outputLength++] = (wchar_t)codePoint;
        }
        else {
            DWORD supplementary = codePoint - 0x10000;
            if (outputCapacity - outputLength < 2)
                break;
            output[outputLength++] = (wchar_t)(0xD800 + (supplementary >> 10));
            output[outputLength++] = (wchar_t)(0xDC00 + (supplementary & 0x3FF));
        }

        inputOffset += sequenceLength;
    }

    /* Preserve an incomplete UTF-8 tail for the next ReadFile call. */
    if (inputOffset < streamLength && *pendingLength == 0) {
        size_t tailLength = streamLength - inputOffset;
        if (tailLength <= 3) {
            size_t tailIndex;
            for (tailIndex = 0; tailIndex < tailLength; ++tailIndex) {
                BYTE tailByte = 0;
                if (!GetUtf8StreamByte(pending, prefixLength, input,
                    inputLength, inputOffset + tailIndex, &tailByte)) {
                    tailLength = tailIndex;
                    break;
                }
                pending[tailIndex] = tailByte;
            }
            *pendingLength = tailLength;
        }
    }

    return outputLength;
}

static BOOL RunSfcConPty(void)
{
    HANDLE inputRead = NULL, inputWrite = NULL, outputRead = NULL, outputWrite = NULL;
    HPCON pseudoConsole = NULL;
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    SIZE_T attributeSize = 0;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = NULL;
    wchar_t commandLine[MAX_PATH + 32];
    wchar_t line[256], lastProgressValue[32] = L"";
    wchar_t* outputLine = NULL;
    wchar_t* wide = NULL;
    size_t outputLineLength = 0;
    BYTE pendingUtf8[4] = { 0 };
    size_t pendingUtf8Length = 0;
    int escapeState = 0;
    BOOL success = FALSE, attributesInitialized = FALSE;
    BOOL outputPipeErrorLogged = FALSE;
    ULONGLONG testStartedAt = 0;
    BOOL testSectionStarted = FALSE;
    int diagnosticCountAtStart = g_operationDiagnosticCount;
    ULONGLONG processExitObservedAt = 0;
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
    /* Keep the existing fixed-size UTF-16 output buffer; read size accounts for pending bytes. */
    wide = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, 4096 * sizeof(wchar_t));
    if (!outputLine || !wide) {
        LogText(L"ERROR: Not enough memory to capture SFC output.");
        goto cleanup;
    }
    si.StartupInfo.cb = sizeof(si);
    if (!CreatePipe(&inputRead, &inputWrite, NULL, 0)) {
        DWORD pipeError = GetLastError();
        StringCchPrintfW(line, 256,
            L"ERROR: Could not create the SFC pseudo-console input pipe. Windows error: %lu", pipeError);
        LogText(line);
        goto cleanup;
    }
    if (!CreatePipe(&outputRead, &outputWrite, NULL, 0)) {
        DWORD pipeError = GetLastError();
        StringCchPrintfW(line, 256,
            L"ERROR: Could not create the SFC pseudo-console output pipe. Windows error: %lu", pipeError);
        LogText(line);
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
    if (FAILED(StringCchPrintfW(commandLine, _countof(commandLine),
        L"\"%s\" /scannow", g_sfcExe))) {
        LogText(L"ERROR: The SFC command line could not be prepared.");
        goto cleanup;
    }
    BeginLogTest(L"SFC /scannow", &testStartedAt);
    testSectionStarted = TRUE;
    StringCchPrintfW(line, 256, L"Executable: %s", g_sfcExe);
    LogText(line);
    LogText(L"Arguments: /scannow");
    LogText(L"Starting process with Windows pseudo-console to capture SFC progress...");
    if (!CreateProcessW(g_sfcExe, commandLine, NULL, NULL, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
        NULL, NULL, &si.StartupInfo, &pi)) {
        StringCchPrintfW(line, 256, L"ERROR: SFC process start failed. Windows error: %lu", GetLastError());
        LogText(line); goto cleanup;
    }
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(outputRead, NULL, 0, NULL, &available, NULL)) {
            DWORD pipeError = GetLastError();
            if (pipeError == ERROR_BROKEN_PIPE) break;
            if (!outputPipeErrorLogged) {
                StringCchPrintfW(line, 256,
                    L"WARNING: SFC progress output could not be read. Windows error: %lu", pipeError);
                LogText(line);
                outputPipeErrorLogged = TRUE;
            }
            if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
            continue;
        }
        if (available > 0) {
            char bytes[4096]; DWORD got = 0;
            /* Reserve space for any incomplete UTF-8 bytes from the prior read. */
            DWORD readCapacity = (DWORD)(sizeof(bytes) - pendingUtf8Length);
            DWORD request = available < readCapacity ? available : readCapacity;
            if (ReadFile(outputRead, bytes, request, &got, NULL) && got) {
                size_t chars = DecodeUtf8Stream((const BYTE*)bytes, got,
                    pendingUtf8, &pendingUtf8Length,
                    wide, 4096, FALSE);
                if (chars > 0) StripAndProcessTerminalText(wide, chars,
                    outputLine, 4096, &outputLineLength,
                    lastProgressValue, _countof(lastProgressValue), &escapeState);
            }
            else {
                DWORD readError = GetLastError();
                if (readError != ERROR_NO_DATA && !outputPipeErrorLogged) {
                    StringCchPrintfW(line, 256,
                        L"WARNING: SFC progress output read failed. Windows error: %lu", readError);
                    LogText(line);
                    outputPipeErrorLogged = TRUE;
                }
                Sleep(50);
            }
        }
        else {
            DWORD waitResult = WaitForSingleObject(pi.hProcess, 50);
            if (waitResult == WAIT_OBJECT_0) {
                if (!processExitObservedAt) processExitObservedAt = GetTickCount64();
                /* Drain any buffered final SFC output, but do not wait forever
                   if another inherited handle keeps the pseudo-console pipe open. */
                if (GetTickCount64() - processExitObservedAt >= 2000) break;
            }
            else if (waitResult == WAIT_FAILED && !outputPipeErrorLogged) {
                StringCchPrintfW(line, 256,
                    L"WARNING: Could not query SFC process state. Windows error: %lu", GetLastError());
                LogText(line);
                outputPipeErrorLogged = TRUE;
                Sleep(50);
            }
        }
    }
    /* Flush a final incomplete UTF-8 sequence as U+FFFD; never reinterpret it
       using the active OEM code page. */
    if (pendingUtf8Length > 0) {
        size_t chars = DecodeUtf8Stream(NULL, 0, pendingUtf8,
            &pendingUtf8Length, wide, 4096, TRUE);
        if (chars > 0) StripAndProcessTerminalText(wide, chars,
            outputLine, 4096, &outputLineLength,
            lastProgressValue, _countof(lastProgressValue), &escapeState);
    }
    if (outputLineLength) {
        outputLine[outputLineLength] = L'\0';
        FlushCommandOutputLine(outputLine, lastProgressValue, _countof(lastProgressValue));
    }
    {
        DWORD waitResult = WaitForSingleObject(pi.hProcess, INFINITE);
        if (waitResult != WAIT_OBJECT_0) {
            DWORD waitError = (waitResult == WAIT_FAILED) ? GetLastError() : ERROR_GEN_FAILURE;
            StringCchPrintfW(line, 256,
                L"ERROR: Waiting for the SFC process failed. Result: %lu; Windows error: %lu",
                waitResult, waitError);
            LogText(line);
            exitCode = 1;
        }
        else if (!GetExitCodeProcess(pi.hProcess, &exitCode)) {
            DWORD exitError = GetLastError();
            StringCchPrintfW(line, 256,
                L"ERROR: Could not retrieve the SFC process exit code. Windows error: %lu", exitError);
            LogText(line);
            exitCode = 1;
        }
    }
    StringCchPrintfW(line, 256, L"Process exit code: %lu", exitCode); LogText(line);
    success = (exitCode == 0);
    LogText(success ? L"Command completed successfully." :
        L"ERROR: Command returned a non-zero exit code. Review the diagnostic output above and the Windows servicing logs for details.");
    LogDiagnosticSummary(L"SFC /scannow", exitCode);
    EndLogTest(testStartedAt,
        g_operationDiagnosticCount > diagnosticCountAtStart ? GetLastOperationDiagnostic() : DIAG_NONE,
        exitCode);
    testSectionStarted = FALSE;
    if (success && !IsSfcResultAcceptable()) {
        success = FALSE;
        InterlockedExchange(&g_stopReason, STOP_REASON_SFC_NOT_VERIFIED);
        LogText(L"SFC RESULT NOT VERIFIED: the command did not produce a recognized clean or successfully repaired result.");
        LogText(L"The repair sequence will stop. Review the SFC output and CBS.log before attempting another repair.");
    }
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
    return RunCommand(g_sfcExe, L"/scannow", L"SFC /scannow (fallback mode)");

cleanup:
    /* Record failures that occur before the SFC child process can be started. */
    if (g_operationDiagnosticCount == diagnosticCountAtStart) {
        RecordOperationDiagnostic(L"SFC /scannow", exitCode, DIAG_OTHER_ERROR);
        LogText(L"DIAGNOSTIC: SFC did not reach normal result classification; recording a technical error.");
    }
    if (testSectionStarted) {
        EndLogTest(testStartedAt, GetLastOperationDiagnostic(), exitCode);
        testSectionStarted = FALSE;
    }
    if (attributes) {
        if (attributesInitialized) DeleteProcThreadAttributeList(attributes);
        HeapFree(GetProcessHeap(), 0, attributes);
    }
    if (outputRead) { CloseHandle(outputRead); outputRead = NULL; }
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
    BOOL commandSucceeded = RunSfcConPty();
    if (commandSucceeded && !IsSfcResultAcceptable()) {
        InterlockedExchange(&g_stopReason, STOP_REASON_SFC_NOT_VERIFIED);
        LogText(L"SFC RESULT NOT VERIFIED: no definitive successful SFC result was recorded.");
        LogText(L"No further repair steps will be started automatically.");
        return FALSE;
    }
    if (!commandSucceeded) {
        InterlockedExchange(&g_stopReason, STOP_REASON_SFC_NOT_VERIFIED);
        LogText(L"SFC did not complete with a verified successful result. No further repair steps will be started automatically.");
    }
    return commandSucceeded;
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
    case 4: {
        int checkHealthDiagnostic;
        int scanHealthDiagnostic;

        LogText(L"Starting the complete repair sequence.");

        /* Step 1: Check whether Windows has already recorded component-store corruption. */
        if (IsCancellationRequested()) return FALSE;
        ok = RunDism(L"/Online /Cleanup-Image /CheckHealth", L"DISM /CheckHealth");
        if (!ok || IsCancellationRequested()) return FALSE;
        checkHealthDiagnostic = GetLastOperationDiagnostic();

        /* Step 2: Perform the full scan before deciding whether repair is necessary. */
        ok = RunDism(L"/Online /Cleanup-Image /ScanHealth", L"DISM /ScanHealth");
        if (!ok || IsCancellationRequested()) return FALSE;
        scanHealthDiagnostic = GetLastOperationDiagnostic();

        /*
         * Skip RestoreHealth only when BOTH diagnostic commands explicitly report
         * a healthy component store. Unknown or inconclusive results are not treated
         * as healthy; in those cases the normal RestoreHealth validation path runs.
         */
        if (checkHealthDiagnostic == DIAG_DISM_HEALTHY &&
            scanHealthDiagnostic == DIAG_DISM_HEALTHY) {
            LogText(L"RESTOREHEALTH NOT REQUIRED");
            LogText(L"");
            LogText(L"RestoreHealth was not performed because the");
            LogText(L"Windows component store was found to be healthy.");
        }
        else {
            LogText(L"RESTOREHEALTH REQUIRED: at least one initial DISM check detected a problem or could not confirm a healthy component store.");
            if (IsCancellationRequested()) return FALSE;
            ok = RunDism(L"/Online /Cleanup-Image /RestoreHealth", L"DISM /RestoreHealth");
            if (!ok || IsCancellationRequested()) return FALSE;
        }

        /* SFC is the final step after the DISM checks and any required repair. */
        if (IsCancellationRequested()) return FALSE;
        return RunSfc();
    }
    default:
        return FALSE;
    }
}

/*
 * Complete a worker operation on the UI thread.
 * Both WM_OPERATION_DONE and the timer fallback call this routine, ensuring
 * the worker handle and busy state are finalized through one code path.
 */
static void FinishOperationOnUiThread(HWND hwnd, WPARAM result)
{
    /* A timer fallback and a queued completion message must never finalize twice. */
    if (!g_worker) return;

    WaitForSingleObject(g_worker, INFINITE);
    CloseHandle(g_worker);
    g_worker = NULL;

    KillTimer(hwnd, IDT_WORKER_COMPLETION);
    ShutdownBlockReasonDestroy(hwnd);
    SetBusy(FALSE);

    if (result == 2) {
        SetWindowTextW(g_status, L"Stopped safely after the current command - review the log");
        if (g_operationStatus) SetWindowTextW(g_operationStatus, L"STOPPED");
        if (g_operationCommand) SetWindowTextW(g_operationCommand, L"Remaining steps were skipped");
    }
    else {
        SetWindowTextW(g_status, result ? L"Completed successfully - review the log" : L"Completed with errors - review the log");
        if (g_operationStatus)
            SetWindowTextW(g_operationStatus, result ? L"COMPLETED" : L"COMPLETED WITH ERRORS");
        if (g_operationCommand)
            SetWindowTextW(g_operationCommand, result ? L"Operation successful" : L"Review View Log");
    }

    InvalidateRect(g_operationStatus, NULL, TRUE);
    if (result != 2) {
        LONG stopReason = InterlockedCompareExchange(&g_stopReason, STOP_REASON_NONE, STOP_REASON_NONE);
        if (stopReason == STOP_REASON_DISM_NOT_VERIFIED) {
            MessageBoxW(hwnd,
                L"DISM RestoreHealth could not be verified as successful, or DISM reported a technical failure. The automatic repair sequence has been stopped; SFC was not started.\n\nRecommended next step: sign out of Windows, sign in directly with the Windows Administrator account, and run Windows System Repair Manager again. If the problem continues, review the DISM and CBS logs.",
                L"DISM repair not verified", MB_OK | MB_ICONWARNING);
        }
        else if (stopReason == STOP_REASON_SCANHEALTH_CORRUPTION) {
            MessageBoxW(hwnd,
                L"The additional DISM ScanHealth verification detected component-store corruption. The automatic repair sequence has been stopped; SFC was not started.\n\nRecommended next step: sign out of Windows, sign in directly with the Windows Administrator account, and run Windows System Repair Manager again. If the problem continues, review the DISM and CBS logs.",
                L"Component-store corruption detected", MB_OK | MB_ICONWARNING);
        }
        else if (stopReason == STOP_REASON_SCANHEALTH_INCONCLUSIVE) {
            MessageBoxW(hwnd,
                L"The additional DISM ScanHealth verification could not establish whether the component store is healthy. The automatic repair sequence has been stopped; SFC was not started.\n\nRecommended next step: sign out of Windows, sign in directly with the Windows Administrator account, and run Windows System Repair Manager again. If the problem continues, review the DISM and CBS logs.",
                L"Component-store status not verified", MB_OK | MB_ICONWARNING);
        }
        else if (stopReason == STOP_REASON_SFC_NOT_VERIFIED) {
            MessageBoxW(hwnd,
                L"SFC /scannow did not produce a verified clean or successfully repaired result. The operation has been stopped.\n\nReview the SFC output and CBS.log. If SFC reports that some files could not be repaired, investigate those entries before repeating the repair.",
                L"SFC result not verified", MB_OK | MB_ICONWARNING);
        }
    }
}

static DWORD WINAPI Worker(void* parameter)
{
    WORK_ARGS* args = (WORK_ARGS*)parameter;
    int operation = args->operation;
    BOOL ok;
    free(args);
    g_operationDiagnosticCount = 0;
    InterlockedExchange(&g_operationSequence, 0);
    InterlockedExchange(&g_stopReason, STOP_REASON_NONE);
    ZeroMemory(g_operationDiagnostics, sizeof(g_operationDiagnostics));
    {
        GUID sessionGuid;
        HRESULT guidResult = CoCreateGuid(&sessionGuid);
        if (SUCCEEDED(guidResult)) {
            StringCchPrintfW(g_sessionId, _countof(g_sessionId),
                L"%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                sessionGuid.Data1, sessionGuid.Data2, sessionGuid.Data3,
                sessionGuid.Data4[0], sessionGuid.Data4[1], sessionGuid.Data4[2],
                sessionGuid.Data4[3], sessionGuid.Data4[4], sessionGuid.Data4[5],
                sessionGuid.Data4[6], sessionGuid.Data4[7]);
        }
        else {
            StringCchPrintfW(g_sessionId, _countof(g_sessionId),
                L"PID-%lu-TICK-%llu", GetCurrentProcessId(), GetTickCount64());
            LogText(L"WARNING: A GUID could not be generated; a process/tick-based session identifier is being used.");
        }
    }

    /* Capture external servicing activity once, before this workflow launches
       its own DISM/SFC processes. Do not re-scan between steps: TrustedInstaller
       may remain active after a command started by this application. */
    g_concurrentServicingDetected = IsOtherServicingClientRunning();
    LogText(L"============================================================");
    LogText(L"Windows System Repair Manager - operation started");
    {
        wchar_t sessionLine[128];
        StringCchPrintfW(sessionLine, _countof(sessionLine), L"SESSION ID: %s", g_sessionId);
        LogText(sessionLine);
    }
    {
        wchar_t selectedLine[256];
        StringCchPrintfW(selectedLine, 256, L"Selected operation: %s", GetOperationName(operation));
        LogText(selectedLine);
    }
    LogText(L"============================================================");
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    ok = RunOperation(operation);
    SetThreadExecutionState(ES_CONTINUOUS);
    LogText(L"");
    if (IsCancellationRequested()) {
        LogText(L"STOP COMPLETED");
        LogText(L"The current command finished.");
        LogText(L"Remaining repair steps were skipped.");
        LogOverallDiagnosticSummary(TRUE);
        InterlockedExchange(&g_workerResult, 2);
    }
    else {
        LogText(ok ? L"RESULT: Operation completed successfully."
            : L"RESULT: Operation did not complete successfully. Check the command exit code and diagnostic messages above. A non-zero exit code indicates that the command reported a problem; it does not by itself identify the cause.");
        LogOverallDiagnosticSummary(FALSE);
        InterlockedExchange(&g_workerResult, ok ? 1 : 0);
    }

    /* The UI timer is a fallback if the message queue rejects this completion
       notification. It observes the worker handle and applies the same result. */
    if (!PostMessageW(g_hwnd, WM_OPERATION_DONE,
        (WPARAM)InterlockedCompareExchange(&g_workerResult, 0, 0), 0)) {
        /* The UI timer will observe the signaled worker handle and recover. */
        InterlockedExchange(&g_workerCompletionPostFailed, 1);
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
    InterlockedExchange(&g_workerResult, 0);
    InterlockedExchange(&g_workerCompletionPostFailed, 0);
    SetBusy(TRUE);

    /* Poll the worker handle so completion is still detected if PostMessageW
       cannot enqueue WM_OPERATION_DONE. Do not start work without this fallback. */
    if (!SetTimer(g_hwnd, IDT_WORKER_COMPLETION, 250, NULL)) {
        free(args);
        SetBusy(FALSE);
        MessageBoxW(g_hwnd,
            L"The application could not initialize its operation-completion monitor. No repair command was started.",
            L"Unable to start operation", MB_OK | MB_ICONERROR);
        return;
    }

    g_worker = CreateThread(NULL, 0, Worker, args, 0, NULL);
    if (!g_worker) {
        KillTimer(g_hwnd, IDT_WORKER_COMPLETION);
        free(args);
        SetBusy(FALSE);
        MessageBoxW(g_hwnd, L"Could not start the operation thread.", L"Error", MB_ICONERROR);
        return;
    }

    ShutdownBlockReasonCreate(g_hwnd, L"Windows repair is still running.");
    PostOperationStage(GetOperationName(operation));
}

static HWND CreateControl(HWND parent, const wchar_t* className, const wchar_t* text,
    DWORD style, int id)
{
    return CreateWindowExW(0, className, text,
        WS_CHILD | WS_VISIBLE | style,
        0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
}

/* Cache the interactive desktop user's Documents path after a successful
   lookup. Reuse it if a later lookup of the Explorer token fails. */
static wchar_t g_interactiveDocumentsPath[MAX_PATH] = L"";

/* Resolve Documents using the interactive desktop user's Explorer token.
   This avoids resolving the elevated process account's profile when the
   application was started with alternate administrator credentials. */
static IShellItem* GetInteractiveUserDocumentsFolder(void)
{
    HWND shellWindow = NULL;
    DWORD shellProcessId = 0;
    HANDLE shellProcess = NULL;
    HANDLE shellToken = NULL;
    PWSTR documentsPath = NULL;
    IShellItem* documentsFolder = NULL;
    HRESULT hr = E_FAIL;
    const wchar_t* pathToUse = NULL;

    shellWindow = GetShellWindow();
    if (shellWindow) {
        GetWindowThreadProcessId(shellWindow, &shellProcessId);
        if (shellProcessId != 0) {
            shellProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shellProcessId);
            if (shellProcess && OpenProcessToken(shellProcess, TOKEN_QUERY, &shellToken)) {
                hr = SHGetKnownFolderPath(&FOLDERID_Documents, KF_FLAG_DEFAULT,
                    shellToken, &documentsPath);
                if (SUCCEEDED(hr) && documentsPath && documentsPath[0] &&
                    SUCCEEDED(StringCchCopyW(g_interactiveDocumentsPath,
                        ARRAYSIZE(g_interactiveDocumentsPath), documentsPath))) {
                    pathToUse = g_interactiveDocumentsPath;
                }
            }
        }
    }

    /* If the Explorer token cannot be queried now, reuse the path cached
       during the first successful lookup. */
    if (!pathToUse && g_interactiveDocumentsPath[0])
        pathToUse = g_interactiveDocumentsPath;

    if (pathToUse) {
        hr = SHCreateItemFromParsingName(pathToUse, NULL, &IID_IShellItem,
            (void**)&documentsFolder);
        if (FAILED(hr)) {
            if (documentsFolder) {
                IShellItem_Release(documentsFolder);
                documentsFolder = NULL;
            }
        }
    }

    if (documentsPath) CoTaskMemFree(documentsPath);
    if (shellToken) CloseHandle(shellToken);
    if (shellProcess) CloseHandle(shellProcess);
    return documentsFolder;
}

/* Open the native Windows save dialog and request the interactive desktop
   user's Documents folder as its initial location. */
static BOOL ShowLogSaveDialog(HWND owner, wchar_t* outputPath, size_t outputCount)
{
    IFileSaveDialog* dialog = NULL;
    IShellItem* resultItem = NULL;
    PWSTR selectedPath = NULL;
    HRESULT hr = E_FAIL;
    HRESULT initResult;
    DWORD options = 0;
    BOOL success = FALSE;
    BOOL uninitializeCom = FALSE;

    if (!outputPath || outputCount == 0) return FALSE;
    outputPath[0] = L'\0';

    initResult = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(initResult))
        uninitializeCom = TRUE;
    else if (initResult != RPC_E_CHANGED_MODE) {
        MessageBoxW(owner, L"The file dialog could not be initialized.",
            L"Save log", MB_ICONERROR | MB_OK);
        return FALSE;
    }

    hr = CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER,
        &IID_IFileSaveDialog, (void**)&dialog);
    if (FAILED(hr) || !dialog) goto cleanup;

    hr = IFileSaveDialog_GetOptions(dialog, &options);
    if (FAILED(hr)) goto cleanup;
    hr = IFileSaveDialog_SetOptions(dialog,
        options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT);
    if (FAILED(hr)) goto cleanup;
    hr = IFileSaveDialog_SetTitle(dialog, L"Choose where to save the operation log");
    if (FAILED(hr)) goto cleanup;
    hr = IFileSaveDialog_SetFileName(dialog, L"SystemRepair-log.txt");
    if (FAILED(hr)) goto cleanup;
    hr = IFileSaveDialog_SetDefaultExtension(dialog, L"txt");
    if (FAILED(hr)) goto cleanup;

    /* Request the interactive user's Documents folder for every dialog instance.
       SetFolder is applied after SetDefaultFolder so it is the explicit current
       folder requested immediately before the dialog is shown. Windows may still
       apply its own remembered-location behavior. */
    {
        IShellItem* documentsFolder = GetInteractiveUserDocumentsFolder();
        if (!documentsFolder) {
            MessageBoxW(owner,
                L"The signed-in user's Documents folder could not be determined. The log save dialog was not opened.",
                L"Save log", MB_ICONERROR | MB_OK);
            hr = HRESULT_FROM_WIN32(ERROR_CANCELLED);
            goto cleanup;
        }

        /* Set the preferred default folder, then the explicit current folder.
           This is the location requested from the Windows save-dialog API. */
        hr = IFileSaveDialog_SetDefaultFolder(dialog, documentsFolder);
        if (SUCCEEDED(hr))
            hr = IFileSaveDialog_SetFolder(dialog, documentsFolder);
        IShellItem_Release(documentsFolder);
        if (FAILED(hr)) goto cleanup;
    }

    hr = IFileSaveDialog_Show(dialog, owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) goto cleanup;
    if (FAILED(hr)) goto cleanup;

    hr = IFileSaveDialog_GetResult(dialog, &resultItem);
    if (FAILED(hr) || !resultItem) goto cleanup;
    hr = IShellItem_GetDisplayName(resultItem, SIGDN_FILESYSPATH, &selectedPath);
    if (FAILED(hr) || !selectedPath || !selectedPath[0]) goto cleanup;

    hr = StringCchCopyW(outputPath, outputCount, selectedPath);
    if (FAILED(hr)) {
        outputPath[0] = L'\0';
        MessageBoxW(owner, L"The selected file path is too long. The log was not saved.",
            L"Save log", MB_ICONERROR | MB_OK);
        goto cleanup;
    }
    success = TRUE;

cleanup:
    if (!success && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        wchar_t message[256];
        StringCchPrintfW(message, ARRAYSIZE(message),
            L"The save dialog could not be opened or completed. HRESULT: 0x%08lX",
            (unsigned long)hr);
        MessageBoxW(owner, message, L"Save log", MB_ICONERROR | MB_OK);
    }
    if (selectedPath) CoTaskMemFree(selectedPath);
    if (resultItem) IShellItem_Release(resultItem);
    if (dialog) IFileSaveDialog_Release(dialog);
    if (uninitializeCom) CoUninitialize();
    return success;
}

/* Return a user-facing path for files inside the interactive user's Downloads
   folder. Resolve the shell user's known folder because this process may be
   running under a different elevated account. The filesystem path is unchanged. */
static void GetLocalizedLogDisplayPath(const wchar_t* filePath,
    wchar_t* displayPath, size_t displayPathCount)
{
    typedef BOOL(WINAPI* PFN_OPENPROCESSTOKEN)(HANDLE, DWORD, PHANDLE);
    HWND shellWindow = NULL;
    DWORD shellProcessId = 0;
    HANDLE shellProcess = NULL;
    HANDLE shellToken = NULL;
    HMODULE advapiModule = NULL;
    BOOL unloadAdvapi = FALSE;
    PFN_OPENPROCESSTOKEN openProcessTokenFn = NULL;
    PWSTR downloadsPath = NULL;
    PWSTR localizedName = NULL;
    PIDLIST_ABSOLUTE downloadsIdList = NULL;
    HRESULT hr = E_FAIL;
    size_t downloadsLength;
    size_t filePathLength;

    if (!displayPath || displayPathCount == 0) return;
    displayPath[0] = L'\0';
    if (!filePath || !filePath[0]) return;

    /* The application can be elevated with alternate credentials. In that case,
       a NULL known-folder token resolves the administrator's profile, not the
       interactive desktop user's Downloads folder. */
    shellWindow = GetShellWindow();
    if (!shellWindow) goto fallback;
    GetWindowThreadProcessId(shellWindow, &shellProcessId);
    if (shellProcessId == 0) goto fallback;

    shellProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shellProcessId);
    if (!shellProcess) goto fallback;

    advapiModule = GetModuleHandleW(L"advapi32.dll");
    if (!advapiModule) {
        advapiModule = LoadLibraryW(L"advapi32.dll");
        if (!advapiModule) goto fallback;
        unloadAdvapi = TRUE;
    }
    {
        FARPROC openProcessTokenAddress = GetProcAddress(advapiModule, "OpenProcessToken");
        if (openProcessTokenAddress)
            memcpy(&openProcessTokenFn, &openProcessTokenAddress, sizeof(openProcessTokenFn));
    }
    if (!openProcessTokenFn || !openProcessTokenFn(shellProcess, TOKEN_QUERY, &shellToken))
        goto fallback;

    hr = SHGetKnownFolderPath(&FOLDERID_Downloads, KF_FLAG_DEFAULT,
        shellToken, &downloadsPath);
    if (FAILED(hr) || !downloadsPath || !downloadsPath[0]) goto fallback;

    downloadsLength = wcslen(downloadsPath);
    while (downloadsLength > 3 && downloadsPath[downloadsLength - 1] == L'\\')
        downloadsPath[--downloadsLength] = L'\0';
    filePathLength = wcslen(filePath);
    if (filePathLength < downloadsLength ||
        _wcsnicmp(filePath, downloadsPath, downloadsLength) != 0 ||
        (filePath[downloadsLength] != L'\\' && filePath[downloadsLength] != L'\0'))
        goto fallback;

    hr = SHGetKnownFolderIDList(&FOLDERID_Downloads, KF_FLAG_DEFAULT,
        shellToken, &downloadsIdList);
    if (FAILED(hr) || !downloadsIdList) goto fallback;

    hr = SHGetNameFromIDList(downloadsIdList, SIGDN_NORMALDISPLAY, &localizedName);
    if (FAILED(hr) || !localizedName || !localizedName[0]) goto fallback;

    {
        const wchar_t* relativePath = filePath + downloadsLength;
        if (*relativePath == L'\\') ++relativePath;
        if (SUCCEEDED(StringCchPrintfW(displayPath, displayPathCount,
            L"%s\\%s", localizedName, relativePath)))
            goto cleanup;
    }

fallback:
    /* Preserve a useful path if shell localization is unavailable. */
    StringCchCopyW(displayPath, displayPathCount, filePath);

cleanup:
    if (localizedName) CoTaskMemFree(localizedName);
    if (downloadsIdList) CoTaskMemFree(downloadsIdList);
    if (downloadsPath) CoTaskMemFree(downloadsPath);
    if (shellToken) CloseHandle(shellToken);
    if (shellProcess) CloseHandle(shellProcess);
    if (unloadAdvapi && advapiModule) FreeLibrary(advapiModule);
}

static void SaveLog(void)
{
    wchar_t path[MAX_PATH] = L"";
    wchar_t* buffer = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    SIZE_T dataBytes = 0;
    SIZE_T offset = 0;
    DWORD written = 0;
    DWORD errorCode = ERROR_SUCCESS;
    BOOL saveSucceeded = FALSE;
    BOOL closeSucceeded = TRUE;
    const WORD bom = 0xFEFF;

    /* Snapshot the event log before writing so the file contains one consistent buffer. */
    if (g_eventLogIncomplete) {
        MessageBoxW(g_hwnd,
            L"The application could not retain every log entry in memory. The visible log may contain more information than the saved file. Clear the log only after preserving any information you need, then retry if appropriate.",
            L"Log may be incomplete", MB_ICONWARNING | MB_OK);
        return;
    }
    if (g_eventLogLength > (((SIZE_T)-1) / sizeof(wchar_t)) - 1) {
        MessageBoxW(g_hwnd, L"The log is too large to save.", L"Save log", MB_ICONERROR | MB_OK);
        return;
    }
    if (g_eventLogLength > 0 && !g_eventLogBuffer) {
        MessageBoxW(g_hwnd, L"The log buffer is unavailable. The log could not be saved.",
            L"Save log", MB_ICONERROR | MB_OK);
        return;
    }

    dataBytes = (SIZE_T)g_eventLogLength * sizeof(wchar_t);
    buffer = (wchar_t*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
        ((SIZE_T)g_eventLogLength + 1) * sizeof(wchar_t));
    if (!buffer) {
        MessageBoxW(g_hwnd, L"Could not allocate memory for the log.", L"Save log", MB_ICONERROR | MB_OK);
        return;
    }
    if (dataBytes > 0)
        memcpy(buffer, g_eventLogBuffer, dataBytes);

choose_save_location:
    /* Request the interactive desktop user's Documents folder as the initial location. */
    if (!ShowLogSaveDialog(g_hwnd, path, ARRAYSIZE(path))) {
        HeapFree(GetProcessHeap(), 0, buffer);
        return;
    }

    /* The save dialog's FOS_OVERWRITEPROMPT option handles overwrite confirmation. */
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        errorCode = GetLastError();
        if (errorCode == ERROR_ACCESS_DENIED) {
            int answer = MessageBoxW(g_hwnd,
                L"Windows denied access to the selected folder, so the log could not be created.\n\n"
                L"Choose another folder, such as Documents or Downloads?",
                L"Folder access denied",
                MB_ICONWARNING | MB_OKCANCEL | MB_DEFBUTTON1);
            if (answer == IDOK) {
                errorCode = ERROR_SUCCESS;
                goto choose_save_location;
            }
            HeapFree(GetProcessHeap(), 0, buffer);
            return;
        }
        goto save_cleanup;
    }

    /* Write UTF-16 LE BOM, then all log bytes. Handle partial writes explicitly. */
    written = 0;
    if (!WriteFile(file, &bom, sizeof(bom), &written, NULL)) {
        errorCode = GetLastError();
        goto save_cleanup;
    }
    if (written != sizeof(bom)) {
        errorCode = ERROR_WRITE_FAULT;
        goto save_cleanup;
    }

    while (offset < dataBytes) {
        SIZE_T remaining = dataBytes - offset;
        DWORD chunk = remaining > (SIZE_T)0x7FFFFFFF ? 0x7FFFFFFF : (DWORD)remaining;
        written = 0;
        if (!WriteFile(file, (const BYTE*)buffer + offset, chunk, &written, NULL)) {
            errorCode = GetLastError();
            goto save_cleanup;
        }
        if (written == 0 || written > chunk) {
            errorCode = ERROR_WRITE_FAULT;
            goto save_cleanup;
        }
        offset += written;
    }

    if (!FlushFileBuffers(file)) {
        errorCode = GetLastError();
        goto save_cleanup;
    }
    saveSucceeded = TRUE;

save_cleanup:
    if (file != INVALID_HANDLE_VALUE) {
        closeSucceeded = CloseHandle(file);
        if (!closeSucceeded && saveSucceeded) {
            errorCode = GetLastError();
            saveSucceeded = FALSE;
        }
    }
    if (buffer) HeapFree(GetProcessHeap(), 0, buffer);

    if (saveSucceeded) {
        wchar_t message[MAX_PATH + 160];
        wchar_t displayPath[MAX_PATH + 64];

        GetLocalizedLogDisplayPath(path, displayPath, ARRAYSIZE(displayPath));
        StringCchPrintfW(message, ARRAYSIZE(message),
            L"The operation log was saved successfully.\n\nFile:\n%s",
            displayPath[0] ? displayPath : path);
        MessageBoxW(g_hwnd, message, L"Log saved",
            MB_ICONINFORMATION | MB_OK);
    }
    else {
        wchar_t systemMessage[256] = L"";
        wchar_t message[MAX_PATH + 512];
        if (errorCode != ERROR_SUCCESS) {
            FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                NULL, errorCode, 0, systemMessage, ARRAYSIZE(systemMessage), NULL);
        }
        StringCchPrintfW(message, ARRAYSIZE(message),
            L"The log could not be saved completely.\n\nFile:\n%s\n\nError: %lu\n%s",
            path, (unsigned long)errorCode,
            systemMessage[0] ? systemMessage : L"Windows did not provide an error description.");
        MessageBoxW(g_hwnd, message, L"Save log failed", MB_ICONERROR | MB_OK);
    }
}

static void LayoutControls(HWND hwnd)
{
    RECT rc;
    int width, height, margin, leftW, gap, rightX, rightW;
    int bodyY, buttonY, buttonH, buttonGap, hintH;
    int i, hintY, logTop, logBottom, actionY, footerY;
    int rowGap = 8, clearW = 82, viewW = 82, saveW = 100, cancelW = 200;
    HDWP defer;

    if (!IsWindow(hwnd)) return;
    GetClientRect(hwnd, &rc);
    width = rc.right - rc.left;
    height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return;

    /*
     * Responsive layout:
     * - Preserve the full two-column layout on normal displays.
     * - Compress operation cards on shorter displays instead of forcing
     *   an unnecessarily tall minimum window.
     * - Keep all command buttons and the footer inside the client area.
     */
    if (height < 600) {
        /* Compact mode for high-DPI laptop work areas (for example 1080p at
           175% scaling). Keep enough vertical room in each operation card
           for its description to wrap onto two lines instead of clipping it. */
        bodyY = 116;
        buttonH = 64;
        buttonGap = 3;
        hintH = 44;
    }
    else if (height < 680) {
        /* Compact high-DPI laptop layout. Keep enough card height for the
           operation descriptions to display two complete lines. */
        bodyY = 106;
        buttonH = 70;
        buttonGap = 2;
        hintH = 54;
    }
    else if (height < 780) {
        /* Standard layout: allow descriptions to use two readable lines. */
        bodyY = 132;
        buttonH = 72;
        buttonGap = 6;
        hintH = 64;
    }
    else {
        bodyY = 142;
        buttonH = 78;
        buttonGap = 8;
        hintH = 66;
    }

    margin = (width >= 1200) ? 28 : (width >= 960 ? 20 : 14);
    leftW = width * 35 / 100;
    if (leftW < 250) leftW = 250;
    if (leftW > 390) leftW = 390;
    gap = (width < 1000) ? 12 : ((width < 1120) ? 16 : 22);

    /* Ensure the two-column layout remains valid on narrow work areas. */
    if (margin * 2 + leftW + gap + 420 > width) {
        leftW = width - margin * 2 - gap - 420;
        if (leftW < 220) leftW = 220;
    }
    rightX = margin + leftW + gap;
    rightW = width - rightX - margin;
    if (rightW < 220) rightW = 220;

    /* Keep all four action buttons visible in the log column. */
    if (rightW < clearW + viewW + saveW + cancelW + rowGap * 3) {
        clearW = 70;
        viewW = 70;
        saveW = 86;
        cancelW = 158;
        rowGap = 5;
    }

    buttonY = bodyY + ((height < 680) ? 64 : 76);
    hintY = buttonY + 5 * (buttonH + buttonGap) + 2;
    logTop = bodyY + 40;
    actionY = height - 72;
    /* Keep the footer below the hint text rather than overlapping its last line. */
    footerY = height - 23;
    logBottom = actionY - 94;
    if (logBottom < logTop + 90) logBottom = logTop + 90;

    defer = BeginDeferWindowPos(19);
    if (defer) {
#define DEFER_MOVE(h, x, y, w, hgt) do { if ((h) && IsWindow(h)) defer = DeferWindowPos(defer, (h), NULL, (x), (y), (w), (hgt), SWP_NOZORDER | SWP_NOACTIVATE); } while (0)
        DEFER_MOVE(g_title, margin, 24, width - margin * 2, 38);
        DEFER_MOVE(g_subtitle, margin + 1, 67, width - margin * 2, 25);
        DEFER_MOVE(g_leftHeading, margin, bodyY, leftW, 28);
        DEFER_MOVE(g_rightHeading, rightX, bodyY, rightW, 28);
        DEFER_MOVE(g_operationStatus, margin + 1, bodyY + 30, leftW - 2, 20);
        DEFER_MOVE(g_operationCommand, margin + 1, bodyY + 50, leftW - 2, 24);
        for (i = 0; i < 5; ++i)
            DEFER_MOVE(g_buttons[i], margin, buttonY + i * (buttonH + buttonGap), leftW, buttonH);
        DEFER_MOVE(g_hint, margin, hintY, leftW, hintH);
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
        if (defer) EndDeferWindowPos(defer);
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
        MOVE_IF_VALID(g_operationStatus, margin + 1, bodyY + 30, leftW - 2, 20);
        MOVE_IF_VALID(g_operationCommand, margin + 1, bodyY + 50, leftW - 2, 24);
        for (i = 0; i < 5; ++i)
            MOVE_IF_VALID(g_buttons[i], margin, buttonY + i * (buttonH + buttonGap), leftW, buttonH);
        MOVE_IF_VALID(g_hint, margin, hintY, leftW, hintH);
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
            ConfigurePlainLog(g_logViewEdit);
            SetWindowSubclass(g_logViewEdit, LogEditSubclassProc, 2, 0);
            SendMessageW(g_logViewEdit, WM_SETFONT, (WPARAM)g_fontMono, TRUE);
            SendMessageW(g_logViewEdit, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
            if (g_eventLogBuffer)
                PopulatePlainLogFromBuffer(g_logViewEdit, g_eventLogBuffer);
        }
        CreateWindowExW(0, L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            620, 484, 92, 32, hwnd, (HMENU)(INT_PTR)2, GetModuleHandleW(NULL), NULL);
        return 0;
    case WM_SIZE:
    {
        int clientW = (int)LOWORD(lParam);
        int clientH = (int)HIWORD(lParam);
        int editW = clientW - 24;
        int editH = clientH - 60;
        HWND closeButton = GetDlgItem(hwnd, 2);
        if (editW < 80) editW = 80;
        if (editH < 80) editH = 80;
        if (g_logViewEdit)
            MoveWindow(g_logViewEdit, 12, 12, editW, editH, TRUE);
        if (closeButton)
            MoveWindow(closeButton, (clientW > 104) ? clientW - 104 : 12,
                (clientH > 40) ? clientH - 40 : 12, 92, 30, TRUE);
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

        /* Fit the log viewer to the actual monitor work area. The previous
           fixed 820x600 size could extend off-screen on scaled laptop displays. */
        {
            int workW = workRect.right - workRect.left;
            int workH = workRect.bottom - workRect.top;
            if (windowW > workW - 24) windowW = workW - 24;
            if (windowH > workH - 24) windowH = workH - 24;
            if (windowW < 360) windowW = (workW > 24) ? workW - 24 : workW;
            if (windowH < 260) windowH = (workH > 24) ? workH - 24 : workH;
        }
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
        HGDIOBJ oldFont = SelectObject(dc, g_fontBold);
        DrawTextW(dc, g_operations[index].title, -1, &titleRect,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, g_fontSmall);
        SetTextColor(dc, COLOR_MUTED);
        DrawTextW(dc, g_operations[index].description, -1, &descRect,
            DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, oldFont);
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

        StringCchPrintfW(versionText, ARRAYSIZE(versionText), L"Version %ls", ABOUT_VERSION);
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
        if (LOWORD(wParam) == IDOK) { EnableWindow(g_hwnd, TRUE); DestroyWindow(hwnd); return 0; }
        break;
    case WM_CLOSE:
        EnableWindow(g_hwnd, TRUE); DestroyWindow(hwnd); return 0;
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
        while (IsWindow(dialog)) {
            BOOL got = GetMessageW(&msg, NULL, 0, 0);
            if (got <= 0) {
                if (got == 0) PostQuitMessage((int)msg.wParam);
                break;
            }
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

        /* Header text is painted by the parent window. Avoid child STATIC
           windows here: their independent background erasure caused seams
           and repeated dark tabs at the bottom of the header on high-DPI systems. */
        g_title = NULL;
        g_subtitle = NULL;
        g_leftHeading = CreateControl(hwnd, L"STATIC", L"REPAIR OPERATIONS", SS_LEFT, 0);
        g_rightHeading = CreateControl(hwnd, L"STATIC", L"OPERATION LOG", SS_LEFT, 0);
        g_operationStatus = CreateControl(hwnd, L"STATIC", L"READY", SS_LEFT | SS_CENTERIMAGE, 0);
        g_operationCommand = CreateControl(hwnd, L"STATIC", L"Select an operation", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0);

        for (int i = 0; i < 5; ++i)
            g_buttons[i] = CreateControl(hwnd, L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP, g_operations[i].id);

        g_hint = CreateControl(hwnd, L"STATIC",
            L"Before starting: save work and connect power. DISM can take 30-60+ minutes and may pause. Light use is OK. Do not restart or close the app.",
            SS_LEFT | SS_NOPREFIX, 0);

        g_log = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_READONLY |
            WS_VSCROLL | WS_HSCROLL | ES_NOHIDESEL,
            0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)ID_LOG, GetModuleHandleW(NULL), NULL);
        if (g_log) {
            ConfigurePlainLog(g_log);
            SetWindowSubclass(g_log, LogEditSubclassProc, 1, 0);
        }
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

        SendMessageW(g_leftHeading, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_rightHeading, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_operationStatus, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        SendMessageW(g_operationCommand, WM_SETFONT, (WPARAM)g_fontSmall, TRUE);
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
        if (IsAdmin()) {
            LogText(L"Administrator privileges are active (elevated process token verified).");
            LogText(L"DISM and SFC child processes will inherit this elevated token.");
        }
        else {
            LogText(L"Application started with standard user privileges.");
            LogText(L"Administrator privileges are required for DISM and SFC operations.");
        }
        LogText(L"Select a diagnostic or repair operation.");
        ShowWindow(g_progress, SW_HIDE);
        ShowWindow(g_cancelButton, SW_HIDE);
        return 0;
    }
    case WM_SIZE:
        LayoutControls(hwnd);
        return 0;

    case WM_ERASEBKGND: {
        RECT rc, headerRc;
        HDC dc = (HDC)wParam;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, g_bgBrush ? g_bgBrush : (HBRUSH)(COLOR_WINDOW + 1));

        /* Paint the header as one parent-owned surface. No child controls
           overlap this band, so their background erasure cannot create tabs. */
        headerRc = rc;
        headerRc.bottom = (headerRc.bottom < 100) ? headerRc.bottom : 100;
        if (headerRc.bottom > headerRc.top)
            FillRect(dc, &headerRc,
                g_headerBrush ? g_headerBrush : (HBRUSH)(COLOR_WINDOW + 1));
        return 1;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT textRc, clientRc;
        HDC dc = BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &clientRc);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));

        textRc.left = (clientRc.right >= 1200) ? 28 : (clientRc.right >= 960 ? 20 : 14);
        textRc.top = 19; textRc.right = clientRc.right - textRc.left; textRc.bottom = 53;
        SelectObject(dc, g_fontBold);
        DrawTextW(dc, L"Windows System Repair Manager", -1, &textRc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

        textRc.left += 1; textRc.top = 61; textRc.bottom = 88;
        SelectObject(dc, g_font);
        DrawTextW(dc, L"DISM and System File Checker  |  Guided Windows maintenance", -1, &textRc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        EndPaint(hwnd, &ps);
        return 0;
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
        SetBkMode(dc, TRANSPARENT);
        if (control == g_operationStatus) {
            wchar_t stageText[96] = L"";
            GetWindowTextW(control, stageText, ARRAYSIZE(stageText));
            if (wcsstr(stageText, L"ERROR") || wcsstr(stageText, L"ERRORS")) SetTextColor(dc, RGB(190, 55, 55));
            else if (wcsstr(stageText, L"COMPLETED") || wcsstr(stageText, L"READY")) SetTextColor(dc, RGB(35, 125, 85));
            else SetTextColor(dc, COLOR_ACCENT);
        }
        else SetTextColor(dc, (control == g_operationCommand || control == g_hint || control == g_footer)
            ? COLOR_MUTED : COLOR_TEXT);
        return (LRESULT)(g_bgBrush ? g_bgBrush : GetStockObject(WHITE_BRUSH));
    }

    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, COLOR_LOG_TEXT);
        SetBkColor(dc, COLOR_LOG_BG);
        return (LRESULT)(g_logBrush ? g_logBrush : GetStockObject(WHITE_BRUSH));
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
                    LogText(L"STOP REQUESTED");
                    LogText(L"The current DISM/SFC command will finish normally.");
                    LogText(L"Remaining repair steps will be skipped.");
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
            {
                BOOL isDismProgress = (lParam != 0);
                unsigned rawProgress = (unsigned)wParam;
                unsigned wholeProgress = isDismProgress
                    ? (rawProgress + 5U) / 10U : rawProgress;
                SendMessageW(g_progress, PBM_SETPOS, (WPARAM)wholeProgress, 0);
                /* Keep STOP REQUESTED visible while the active command finishes.
                   DISM tenths are shown only when its output supplied a decimal. */
                if (g_status) {
                    wchar_t progressStatus[160];
                    if (IsCancellationRequested()) {
                        if (isDismProgress && (rawProgress % 10U) != 0)
                            StringCchPrintfW(progressStatus, 160,
                                L"Stop requested - current command: %u.%u%% complete",
                                rawProgress / 10U, rawProgress % 10U);
                        else
                            StringCchPrintfW(progressStatus, 160,
                                L"Stop requested - current command: %u%% complete", wholeProgress);
                    }
                    else {
                        if (isDismProgress && (rawProgress % 10U) != 0)
                            StringCchPrintfW(progressStatus, 160,
                                L"Operation progress: %u.%u%% complete",
                                rawProgress / 10U, rawProgress % 10U);
                        else
                            StringCchPrintfW(progressStatus, 160,
                                L"Operation progress: %u%% complete", wholeProgress);
                    }
                    SetWindowTextW(g_status, progressStatus);
                }
            }
        }
        return 0;

    case WM_APP_STAGE: {
        wchar_t* stage = (wchar_t*)lParam;
        if (stage) {
            if (g_operationStatus) {
                SetWindowTextW(g_operationStatus, L"RUNNING");
                InvalidateRect(g_operationStatus, NULL, TRUE);
            }
            if (g_operationCommand) {
                SetWindowTextW(g_operationCommand, stage);
                InvalidateRect(g_operationCommand, NULL, TRUE);
            }
            HeapFree(GetProcessHeap(), 0, stage);
        }
        return 0;
    }

    case WM_APP_LOG: {
        wchar_t* text = (wchar_t*)lParam;
        if (text) {
            if (wParam == 1) {
                if (g_log) AppendPlainLogLine(g_log, text);
            }
            else {
                AppendLogOnUiThread(text);
            }
            HeapFree(GetProcessHeap(), 0, text);
        }
        return 0;
    }

    case WM_OPERATION_DONE:
        FinishOperationOnUiThread(hwnd, wParam);
        return 0;

    case WM_TIMER:
        if (wParam == IDT_WORKER_COMPLETION && g_worker &&
            WaitForSingleObject(g_worker, 0) == WAIT_OBJECT_0) {
            /* The worker has exited. Use its published result if its posted
               completion message was lost or could not be queued. */
            WPARAM result = (WPARAM)InterlockedCompareExchange(&g_workerResult, 0, 0);
            if (InterlockedExchange(&g_workerCompletionPostFailed, 0)) {
                AppendLogOnUiThread(L"WARNING: The completion notification could not be queued. The UI recovered the final operation state using the worker handle.");
            }
            FinishOperationOnUiThread(hwnd, result);
        }
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lParam;
        MONITORINFO mi;
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        ZeroMemory(&mi, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(monitor, &mi)) {
            int workW = mi.rcWork.right - mi.rcWork.left;
            int workH = mi.rcWork.bottom - mi.rcWork.top;
            /* Preferred minimum keeps all labels readable. On smaller displays,
               allow the window to use the available work area and switch to compact layout. */
            mmi->ptMinTrackSize.x = (workW - 24 < 960) ? workW - 24 : 960;
            mmi->ptMinTrackSize.y = (workH - 24 < 760) ? workH - 24 : 760;

            /* Never enforce a minimum larger than the monitor's available work area.
               Keep a small positive tracking floor only for exceptionally tiny displays. */
            if (mmi->ptMinTrackSize.x < 320)
                mmi->ptMinTrackSize.x = (workW > 344) ? 320 : ((workW > 24) ? workW - 24 : 300);
            if (mmi->ptMinTrackSize.y < 320)
                mmi->ptMinTrackSize.y = (workH > 344) ? 320 : ((workH > 24) ? workH - 24 : 300);
        }
        else {
            mmi->ptMinTrackSize.x = 900;
            mmi->ptMinTrackSize.y = 620;
        }
        return 0;
    }

    case WM_QUERYENDSESSION:
        return g_worker ? FALSE : TRUE;

    case WM_CLOSE:
        if (g_worker) {
            if (IsCancellationRequested()) {
                MessageBoxW(hwnd,
                    L"A safe stop has already been requested. The active DISM/SFC command must finish before the application can close. Keep the application open until the operation completes.",
                    L"Stop already requested", MB_ICONINFORMATION | MB_OK);
                return 0;
            }
            {
                int answer = MessageBoxW(hwnd,
                    L"A DISM/SFC command is still running. It cannot be safely interrupted by closing this window.\n\nChoose Yes to request a stop after the current command finishes. Keep the application open until the command has completed. Choose No to continue waiting without requesting a stop.",
                    L"Operation in progress", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
                if (answer == IDYES) {
                    InterlockedExchange(&g_cancelRequested, 1);
                    if (g_cancelButton) EnableWindow(g_cancelButton, FALSE);
                    if (g_status) SetWindowTextW(g_status, L"Stop requested - waiting for current command...");
                    LogText(L"STOP REQUESTED");
                    LogText(L"The application will remain open until the current command finishes.");
                }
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
    DWORD mutexCreateError;
    BOOL isAdmin;
    PSECURITY_DESCRIPTOR mutexSecurityDescriptor = NULL;
    SECURITY_ATTRIBUTES mutexSecurityAttributes;
    (void)previous;
    (void)commandLine;

    /* Restrict implicit DLL lookup to the Windows system directory before
       loading application components or starting elevated repair operations. */
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        MessageBoxW(NULL, L"Secure DLL search configuration could not be enabled.",
            L"Windows System Repair Manager", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (!InitSystemPaths()) {
        MessageBoxW(NULL, L"Windows system paths could not be determined.",
            L"Windows System Repair Manager", MB_OK | MB_ICONERROR);
        return 1;
    }
    isAdmin = IsAdmin();

    /*
     * Create or open the named single-instance mutex before showing the UI.
     * Keep its handle open for the lifetime of this instance. Before an
     * elevation relaunch, close the handle so the elevated process can create
     * or open the same named mutex.
     *
     * The explicit DACL grants authenticated users access, while the medium
     * mandatory integrity label allows both standard- and high-integrity
     * processes in this session to use the mutex. Without this security
     * descriptor, a later standard-integrity launch may be denied access to
     * an object created by an elevated process.
     */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:(A;;GA;;;AU)S:(ML;;NW;;;ME)",
        SDDL_REVISION_1,
        &mutexSecurityDescriptor,
        NULL)) {
        MessageBoxW(NULL,
            L"The application could not prepare its single-instance security settings.",
            L"Windows System Repair Manager", MB_OK | MB_ICONERROR);
        return 1;
    }

    ZeroMemory(&mutexSecurityAttributes, sizeof(mutexSecurityAttributes));
    mutexSecurityAttributes.nLength = sizeof(mutexSecurityAttributes);
    mutexSecurityAttributes.lpSecurityDescriptor = mutexSecurityDescriptor;
    mutexSecurityAttributes.bInheritHandle = FALSE;

    SetLastError(ERROR_SUCCESS);
    singleInstanceMutex = CreateMutexW(&mutexSecurityAttributes, FALSE,
        L"Local\\WindowsSystemRepairManager_SingleInstance");
    /* Capture this immediately: LocalFree and later API calls may overwrite it. */
    mutexCreateError = GetLastError();
    LocalFree(mutexSecurityDescriptor);
    mutexSecurityDescriptor = NULL;

    if (!singleInstanceMutex) {
        DWORD mutexError = mutexCreateError;
        wchar_t errorMessage[256];
        StringCchPrintfW(errorMessage, ARRAYSIZE(errorMessage),
            L"The application could not create or access its single-instance lock. Error: %lu",
            mutexError);
        MessageBoxW(NULL, errorMessage,
            L"Windows System Repair Manager", MB_OK | MB_ICONERROR);
        return 1;
    }

    if (mutexCreateError == ERROR_ALREADY_EXISTS) {
        /*
         * Keep the single-instance behavior simple and reliable:
         * do not try to activate or manipulate a window owned by a process
         * that may be running at a different integrity level. Inform the user
         * and exit this second process.
         */
        MessageBoxW(NULL,
            L"Windows System Repair Manager is already running.\n\n"
            L"Only one instance of the application can run at a time.",
            L"Application already running",
            MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST | MB_TASKMODAL);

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

    {
        RECT workArea;
        int windowW = 1180, windowH = 840;
        int x, y;
        BOOL workAreaKnown = SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
        if (workAreaKnown) {
            int workW = workArea.right - workArea.left;
            int workH = workArea.bottom - workArea.top;
            int usableW = workW - 24;
            int usableH = workH - 24;

            /* Warn only when the display cannot accommodate even the absolute
               compact layout. Do not warn merely because the preferred size
               must be reduced to fit a 720p or similarly sized display. */
            if (usableW < 720 || usableH < 620) {
                MessageBoxW(NULL,
                    L"The available display area is smaller than the minimum usable size for Windows System Repair Manager.\n\n"
                    L"The application will open using the available space, but some controls or text may not fit. "
                    L"Increase the display resolution, use display scaling of 100%, or make more screen space available.",
                    L"Limited display space", MB_ICONWARNING | MB_OK);
            }

            if (windowW > usableW) windowW = usableW;
            if (windowH > usableH) windowH = usableH;

            /* Prefer a readable minimum when the monitor can provide it. */
            if (usableW >= 960 && windowW < 960) windowW = 960;
            if (usableH >= 760 && windowH < 760) windowH = 760;

            if (windowW < 520) windowW = (workW > 80) ? workW - 24 : workW;
            if (windowH < 420) windowH = (workH > 80) ? workH - 24 : workH;

            x = workArea.left + (workW - windowW) / 2;
            y = workArea.top + (workH - windowH) / 2;
        }
        else {
            x = CW_USEDEFAULT;
            y = CW_USEDEFAULT;
        }
        window = CreateWindowExW(0, wc.lpszClassName, L"Windows System Repair Manager",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, windowW, windowH,
            NULL, NULL, instance, NULL);
    }
    if (!window) {
        return 1;
    }

    SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP)));
    SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP)));
    g_hwnd = window;
    ShowWindow(window, showCommand);
    UpdateWindow(window);

    /* The main window is now visible before Windows displays the UAC prompt. */
    if (!isAdmin) {
        int answer = MessageBoxW(window,
            L"Windows System Repair Manager has started. Administrator privileges are required to run DISM and SFC operations.\n\n"
            L"Restart the application with administrator privileges now?",
            L"Administrator privileges required",
            MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON1);

        if (answer != IDYES) {
            DestroyWindow(window);
            CloseHandle(singleInstanceMutex);
            return 0;
        }
        else {
            wchar_t executable[MAX_PATH];
            SHELLEXECUTEINFOW sei;
            DWORD launchError;

            executable[0] = L'\0';
            if (!GetModuleFileNameW(NULL, executable, ARRAYSIZE(executable))) {
                MessageBoxW(window,
                    L"Windows System Repair Manager could not determine its executable path.",
                    L"Administrator privileges required", MB_OK | MB_ICONERROR);
                DestroyWindow(window);
                CloseHandle(singleInstanceMutex);
                return 1;
            }

            ZeroMemory(&sei, sizeof(sei));
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"runas";
            sei.lpFile = executable;
            sei.nShow = SW_SHOWNORMAL;

            /* Release the lock so the elevated instance can acquire it. */
            CloseHandle(singleInstanceMutex);
            singleInstanceMutex = NULL;

            if (!ShellExecuteExW(&sei)) {
                launchError = GetLastError();
                if (launchError != ERROR_CANCELLED) {
                    wchar_t errorMessage[256];
                    StringCchPrintfW(errorMessage, ARRAYSIZE(errorMessage),
                        L"Windows could not restart the application with administrator privileges. Error: %lu",
                        launchError);
                    MessageBoxW(window, errorMessage,
                        L"Administrator privileges required", MB_OK | MB_ICONERROR);
                }
            }
            else if (sei.hProcess) {
                CloseHandle(sei.hProcess);
            }

            DestroyWindow(window);
            return 0;
        }
    }

    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    return (int)message.wParam;
}