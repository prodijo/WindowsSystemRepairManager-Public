# Development notes — version 1.0.9

## Changes in version 1.0.9

### Diagnostic reliability refinements

- SFC/CBS parsing now requires exactly one complete verify-and-repair transaction in the bytes appended during the current SFC run. Multiple transaction starts, missing transaction completion, or incomplete records are not accepted as authoritative CBS evidence.
- Improved SFC/CBS analysis: only CBS.log bytes appended after the current SFC run began are considered.
- Removed the previous fallback that could inspect older CBS.log content after rotation or truncation.
- Require an SFC verify/repair transaction marker and a completed verification phase before CBS evidence can classify the result.
- Compare definitive SFC command output with current-run CBS evidence; conflicting results are classified as inconclusive rather than reported as healthy or repaired.
- Treat a non-zero SFC exit code as a failed operation unless the result already identifies an unrepaired condition.
- At workflow start, the application checks for other common Windows servicing clients (TrustedInstaller, TiWorker, MoUsoCoreWorker and DismHost). If one is already running, shared CBS/DISM log evidence for that workflow is excluded from automatic attribution; direct command output and exit status remain available. This is a conservative process-level check, not proof that another servicing session is actively modifying files.
- DISM log identity changes and truncation are detected. The application checks whether `dism.log.bak` matches the pre-command log file, records the rotation condition, and withholds HRESULT attribution when the log boundary can no longer be proven. It does not reuse historical error records.
- Improved DISM RestoreHealth result validation. A successful command result is no longer classified as inconclusive solely because the current-run DISM log lacks a RestoreHealth-specific success marker or its log evidence is incomplete.
- Explicit technical RestoreHealth failures, including identifiable HRESULT errors and repair-source failures, remain blocking and are not overridden by a subsequent clean ScanHealth result.
- If RestoreHealth is inconclusive, the application automatically runs an additional ScanHealth verification and explains why it is being performed.
- If the additional ScanHealth confirms that no component-store corruption is detected, the workflow continues to SFC.
- If ScanHealth detects component-store corruption, the workflow stops and displays the existing recommendation to sign out and sign in using an Administrator account.
- If the ScanHealth result cannot be verified, the workflow stops and reports that component-store health could not be established.
- Improved diagnostic messages to distinguish detected component-store corruption from an inconclusive verification result.
- Replaced repeated per-command diagnostic paragraphs and the verbose final report with one concise diagnostic summary at the end of the log.

### UI and version information

- No UI controls or layout changes were made.
- Existing safe-stop behavior, View Log and Save Log functionality remain unchanged.
- Updated executable and README version metadata to 1.0.9.
- The application UI, diagnostic messages, and source comments remain in English.
- The application version remains 1.0.9; these are diagnostic reliability refinements, not a version increment.

## Validation required on Windows

- Rebuild All in Visual Studio x64 and inspect all compiler warnings and errors.
- Run SFC with a clean result, a repairable result if a safe test environment is available, and a failure/incomplete scenario.
- Confirm CBS.log rotation/truncation or unavailable CBS.log produces an inconclusive result rather than reusing old records.
- Confirm conflicting SFC output and CBS evidence produce an inconclusive result.
- Test DISM CheckHealth, ScanHealth, RestoreHealth and the full sequence.
- Confirm RestoreHealth success proceeds to SFC when verified.
- Confirm an inconclusive RestoreHealth result triggers the additional ScanHealth verification.
- Confirm a clean ScanHealth result allows the workflow to continue to SFC.
- Confirm detected component-store corruption and an unverifiable ScanHealth result both stop the workflow with the appropriate notification.
- Confirm explicit technical RestoreHealth failures are not overridden by a clean ScanHealth result.
- Confirm the final diagnostic report appears once, at the end of the log, and Save Log includes it.
- Confirm the existing UI, safe-stop behavior, View Log and header rendering remain unchanged.

The authoring environment cannot execute MSVC or run Windows DISM/SFC. Runtime validation must be completed on the target Windows system before release.

---

# Development notes — version 1.0.7

## Changes in version 1.0.7

- Incremented the application version from 1.0.6 to 1.0.7.
- Includes the current DISM diagnostic and SFC/CBS analysis work from the development package.
- The application UI, diagnostic messages, and source comments remain in English.
- Build and runtime behavior must be verified in Visual Studio on Windows before release.

---

# Development notes — version 1.0.6 (maintenance update)

## Changes retained in version 1.0.6

- Kept the application version at 1.0.6; this is a maintenance correction, not a version increment.
- Kept the existing application layout and controls while improving resize-time positioning with deferred window positioning and a single redraw pass.
- Adjusted operation-card text rectangles and drawing flags to reduce title/description overlap and clipping when the window is resized.
- Kept the ConPTY input pipe open for the full pseudo-console session. Closing the input writer immediately after creating the pseudo-console could cause console applications such as SFC to exit with `STATUS_CONTROL_C_EXIT` (0xC000013A) on some Windows builds.
- Closed the ConPTY input writer after the SFC process exits; the existing safe-stop policy remains unchanged.
- Updated executable version metadata and README version information to 1.0.6.

## Windows validation still required

1. Rebuild All in Visual Studio 2026 / x64 and inspect all compiler warnings and errors.
2. Run SFC /scannow and confirm it remains active until SFC finishes, with progress output where available.
3. Resize the main window repeatedly at its minimum size and at larger sizes; confirm operation-card titles, descriptions, log, status, action buttons and footer remain readable and do not overlap.
4. Test CheckHealth, ScanHealth, RestoreHealth and the full sequence.
5. Request a safe stop during a command and confirm the current DISM/SFC process is allowed to finish and later steps are skipped.
6. Confirm View log, Save log, Help / About and the application icon still work.

The authoring environment cannot execute MSVC or run Windows DISM/SFC. These runtime checks must be completed on the target Windows system.

---

# Development notes — version 1.0.3

## Changes in 1.0.3

- Retained the 1.0.2 Windows 11-style UI, responsive control layout, minimum window size, View log window, Save log and application icon.
- Added confirmation before requesting a safe stop after the active DISM/SFC command.
- Improved the status text and log message when a stop is requested and when the workflow stops.
- Added a safe-stop option to the main-window close prompt while a repair command is active. The main window remains open until the active command finishes.
- Added a preflight cancellation check so a command is not started if a stop request has already been registered.
- Fixed newline handling in the separate log-view window.
- Added Windows executable version metadata for 1.0.3.
- Removed an unused critical-section object.

## Safety design

The application intentionally does not call `TerminateProcess` on DISM or SFC. A user stop request is cooperative: it allows the current command to finish and prevents later commands in the full sequence from starting. A running single-command operation also finishes before the application reports the safe stop. This avoids pretending that Windows servicing can always be cancelled safely.

## Required Windows testing

1. Rebuild All in Visual Studio 2026 / x64 and confirm there are no warnings or errors.
2. Run CheckHealth and ScanHealth, verify output and exit-code logging.
3. Start the full sequence and request a stop during CheckHealth or ScanHealth; verify the active command completes and later commands do not start.
4. Start RestoreHealth and request a stop; verify the application waits for RestoreHealth to finish and does not start SFC afterward.
5. Try closing the main window during an active operation; verify the warning and safe-stop request behavior.
6. Open View log while the operation is running and confirm new lines appear with normal line breaks.
7. Verify Save log produces a readable UTF-16 text file.
8. Confirm the icon appears in the title bar, taskbar, and executable properties.

The authoring environment cannot execute MSVC or run Windows DISM/SFC. Runtime behavior must be confirmed on the target Windows system.
