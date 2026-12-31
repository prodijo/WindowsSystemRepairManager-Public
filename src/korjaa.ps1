param([Parameter(Mandatory = $true)][string]$Path)

$full = (Resolve-Path -LiteralPath $Path).Path
$script:src = [IO.File]::ReadAllText($full).Replace("`r`n", "`n")
$script:errors = @()

function Fix([string]$name, [string]$old, [string]$new, [int]$count = 1) {
    $old = $old.Replace("`r", "")
    $new = $new.Replace("`r", "")
    $n = $script:src.Split([string[]]@($old), [StringSplitOptions]::None).Length - 1
    if ($n -ne $count) { $script:errors += "$name (loytyi $n, odotettiin $count)"; return }
    $script:src = $script:src.Replace($old, $new)
}

# --- Polut ilman kovakoodattua C:\Windows-kansiota ---
Fix "polku CBS"      'L"C:\\Windows\\Logs\\CBS\\CBS.log"'       'g_cbsLog' 2
Fix "polku dism.log" 'L"C:\\Windows\\Logs\\DISM\\dism.log"'     'g_dismLog' 2
Fix "polku bak"      'L"C:\\Windows\\Logs\\DISM\\dism.log.bak"' 'g_dismLogBak'
Fix "polku dism.exe" 'L"C:\\Windows\\System32\\dism.exe"'       'g_dismExe'
Fix "polku sfc.exe"  'L"C:\\Windows\\System32\\sfc.exe"'        'g_sfcExe'

Fix "polkumuuttujat" 'static BOOL IsAdmin(void);' @'
static BOOL IsAdmin(void);

#pragma comment(linker, "/DEPENDENTLOADFLAG:0x800")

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
'@

Fix "alustus" '    isAdmin = IsAdmin();' @'
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!InitSystemPaths()) {
        MessageBoxW(NULL, L"Windows system paths could not be determined.",
            L"Windows System Repair Manager", MB_OK | MB_ICONERROR);
        return 1;
    }
    isAdmin = IsAdmin();
'@

Fix "sfc komentorivi" '    wchar_t commandLine[] = L"\"C:\\Windows\\System32\\sfc.exe\" /scannow";' '    wchar_t commandLine[MAX_PATH + 32];'
Fix "sfc komento" '    si.lpAttributeList = attributes;' @'
    si.lpAttributeList = attributes;
    StringCchPrintfW(commandLine, _countof(commandLine), L"\"%s\" /scannow", g_sfcExe);
'@
Fix "sfc loki" '    LogText(L"Executable: C:\\Windows\\System32\\sfc.exe");' @'
    StringCchPrintfW(line, 256, L"Executable: %s", g_sfcExe);
    LogText(line);
'@
Fix "sfc kaynnistys" 'CreateProcessW(NULL, commandLine,' 'CreateProcessW(g_sfcExe, commandLine,'

# --- CBS.log-jasennys ---
Fix "cbs portti" '    if (!result->inSfcTransaction) return;' '    if (result->transactionCount == 0) return;'
Fix "cbs eran loppu" '    if (strstr(lower, "verify complete")) {' @'
    if (result->inSfcTransaction &&
        (strstr(lower, "verify complete") || strstr(lower, "repair complete"))) {
'@
Fix "cbs korjaamaton" '    if (result.transactionCount == 0 || !result.sawVerifyComplete ||' @'
    if (result.transactionCount > 0 && result.sawUnrepairable) return DIAG_SFC_PARTIAL;
    if (result.transactionCount == 0 || !result.sawVerifyComplete ||
'@

# --- Lahdevirhe ei saa muuttua epaselvaksi ---
Fix "lahdevirhe" @'
            if (d != DIAG_DISM_REPAIR_SUCCESS)
                d = DIAG_INCONCLUSIVE;
'@ @'
            if (d != DIAG_DISM_REPAIR_SUCCESS && d != DIAG_SOURCE_MISSING) {
                BOOL sourceError = dismLogTrustworthy &&
                    (g_dismLogErrorCode == 0x800F081F || g_dismLogErrorCode == 0x800F0906 ||
                     g_dismLogErrorCode == 0x800F0954);
                d = sourceError ? DIAG_SOURCE_MISSING : DIAG_INCONCLUSIVE;
            }
'@

# --- SFC:n varapolun UTF-16 ---
Fix "utf16 muuttujat" @'
    size_t outputLineLength = 0;
    DWORD exitCode = 1;
'@ @'
    size_t outputLineLength = 0;
    BYTE carry = 0;
    DWORD hasCarry = 0;
    DWORD exitCode = 1;
'@

Fix "utf16 luku" @'
                    char bytes[2048];
                    DWORD got = 0;
                    DWORD request = available < sizeof(bytes) ? available : (DWORD)sizeof(bytes);
                    if (ReadFile(rd, bytes, request, &got, NULL) && got > 0) {
                        int count = MultiByteToWideChar(CP_OEMCP, 0, bytes, (int)got, wide, 4095);
                        if (count <= 0)
                            count = MultiByteToWideChar(CP_ACP, 0, bytes, (int)got, wide, 4095);
                        if (count > 0) {
'@ @'
                    char bytes[2049];
                    DWORD got = 0;
                    DWORD request = available < 2048 ? available : 2048;
                    if (hasCarry) bytes[0] = (char)carry;
                    if (ReadFile(rd, bytes + hasCarry, request, &got, NULL) && got > 0) {
                        int count;
                        if (g_currentCommandIsDism) {
                            count = MultiByteToWideChar(CP_OEMCP, 0, bytes, (int)got, wide, 4095);
                            if (count <= 0)
                                count = MultiByteToWideChar(CP_ACP, 0, bytes, (int)got, wide, 4095);
                        }
                        else {
                            /* sfc.exe writes UTF-16LE to a redirected pipe. */
                            DWORD total = got + hasCarry;
                            count = (int)(total / 2);
                            memcpy(wide, bytes, (size_t)count * sizeof(wchar_t));
                            hasCarry = total & 1;
                            if (hasCarry) carry = (BYTE)bytes[total - 1];
                        }
                        if (count > 0) {
'@

# --- Pseudokonsolin sulkemisjarjestys ---
Fix "conpty" @'
    if (pseudoConsole && pClosePseudoConsole) pClosePseudoConsole(pseudoConsole);
    if (inputRead) CloseHandle(inputRead);
'@ @'
    if (outputRead) { CloseHandle(outputRead); outputRead = NULL; }
    if (pseudoConsole && pClosePseudoConsole) pClosePseudoConsole(pseudoConsole);
    if (inputRead) CloseHandle(inputRead);
'@

# --- Lepotila ja sammutus ---
Fix "lepotila" '    ok = RunOperation(operation);' @'
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    ok = RunOperation(operation);
    SetThreadExecutionState(ES_CONTINUOUS);
'@
Fix "sammutusesto" '    PostOperationStage(GetOperationName(operation));' @'
    ShutdownBlockReasonCreate(g_hwnd, L"Windows repair is still running.");
    PostOperationStage(GetOperationName(operation));
'@
Fix "sammutuseston poisto" @'
    KillTimer(hwnd, IDT_WORKER_COMPLETION);
    SetBusy(FALSE);
'@ @'
    KillTimer(hwnd, IDT_WORKER_COMPLETION);
    ShutdownBlockReasonDestroy(hwnd);
    SetBusy(FALSE);
'@
Fix "queryendsession" @'
    case WM_CLOSE:
        if (g_worker) {
'@ @'
    case WM_QUERYENDSESSION:
        return g_worker ? FALSE : TRUE;

    case WM_CLOSE:
        if (g_worker) {
'@

# --- Pienet korjaukset ---
Fix "tallennusdialogi" 'The log save dialog was not opened.",
                L"Save log", MB_ICONERROR | MB_OK);' 'The log save dialog was not opened.",
                L"Save log", MB_ICONERROR | MB_OK);
            hr = HRESULT_FROM_WIN32(ERROR_CANCELLED);'

Fix "about ok" 'if (LOWORD(wParam) == IDOK) { DestroyWindow(hwnd); return 0; }' 'if (LOWORD(wParam) == IDOK) { EnableWindow(g_hwnd, TRUE); DestroyWindow(hwnd); return 0; }'
Fix "about sulje" '        DestroyWindow(hwnd); return 0;
    }' '        EnableWindow(g_hwnd, TRUE); DestroyWindow(hwnd); return 0;
    }'
Fix "about silmukka" '        while (IsWindow(dialog) && GetMessageW(&msg, NULL, 0, 0) > 0) {' @'
        while (IsWindow(dialog)) {
            BOOL got = GetMessageW(&msg, NULL, 0, 0);
            if (got <= 0) {
                if (got == 0) PostQuitMessage((int)msg.wParam);
                break;
            }
'@

Fix "fontti valinta" '        SelectObject(dc, g_fontBold);
        DrawTextW(dc, g_operations[index].title' '        HGDIOBJ oldFont = SelectObject(dc, g_fontBold);
        DrawTextW(dc, g_operations[index].title'
Fix "fontti palautus" 'DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);' 'DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, oldFont);'

if ($script:errors.Count -gt 0) {
    Write-Host "Mitaan ei muutettu. Naita kohtia ei loytynyt odotetusti:" -ForegroundColor Red
    $script:errors | ForEach-Object { Write-Host "  $_" }
    exit 1
}

Copy-Item -LiteralPath $full -Destination "$full.bak" -ErrorAction Stop
[IO.File]::WriteAllText($full, $script:src.Replace("`n", "`r`n"), (New-Object Text.UTF8Encoding $true))
Write-Host "Valmis. Alkuperainen tiedosto: $full.bak" -ForegroundColor Green
