# Windows System Repair Manager

A native C / Win32 desktop utility for running selected Windows DISM and System File Checker operations from a graphical interface.

![Windows System Repair Manager](images/windows-system-repair-manager3.png)

**Version:** 1.0.9.3  
**Platform:** Windows 10 / Windows 11 (x64)

## Included operations

- DISM `/Online /Cleanup-Image /CheckHealth`
- DISM `/Online /Cleanup-Image /ScanHealth`
- DISM `/Online /Cleanup-Image /RestoreHealth`
- SFC `/scannow`
- Full sequence: CheckHealth and ScanHealth, followed by RestoreHealth only when both checks do not explicitly confirm a healthy component store. SFC `/scannow` runs as the final step.

The application starts with standard user privileges and requests administrator elevation after the main window has opened. Administrator privileges are required before repair operations can be executed. DISM and SFC child processes inherit the elevated security context.

Each operation requires confirmation. Output is displayed in the application log.

**View log** opens a separate, resizable log window. **Save log** exports the log as a UTF-16 text file.

## Administrator privilege handling

Version 1.0.9.3 includes an administrator elevation workflow:

- Starts the application with standard user privileges.
- Opens the main application window before requesting administrator elevation.
- Displays a confirmation prompt asking whether to restart with administrator privileges.
- Uses the standard Windows User Account Control (UAC) prompt to request elevation.
- Relaunches the application with administrator privileges when elevation is approved.
- Closes the original non-elevated process after a successful elevated relaunch.
- Verifies that the application is running with an elevated process token before executing repair operations.
- Ensures DISM and SFC child processes inherit the elevated security context.
- Prevents repair operations from being started without the required administrative privileges.

If administrator elevation is declined or cancelled, the application closes without starting repair operations.

## Responsive user interface

Version 1.0.9.0 introduced improvements to window sizing and display compatibility:

- Adjusts the initial window size to the available monitor work area.
- Uses display-aware minimum window dimensions.
- Improves operation card heights and text visibility.
- Provides additional space for the introductory maintenance instructions.
- Preserves existing font sizes for readability.
- Uses a compact layout when available display space is limited.
- Displays a warning when the available screen area is below the minimum usable dimensions.

The interface is designed to accommodate common Windows display resolutions while retaining readable controls and operation descriptions.

## Diagnostics and error reporting

Versions 1.0.9.0–1.0.9.3 include improvements to DISM verification, SFC diagnostics and error reporting:

- DISM output is requested in English to make error detection more consistent.
- DISM error reporting extracts HRESULT error codes from operation output and log information.
- DISM log identity and rotation checks help prevent incorrect error attribution.
- SFC diagnostics inspect relevant entries in `CBS.log`, including `[SR]` records.
- SFC transaction analysis checks whether repair operations completed successfully.
- SFC diagnostics handle multiple verification transactions and zero-component bookkeeping transactions.
- UTF-8 output decoding preserves incomplete byte sequences across read boundaries.
- SFC fallback output handling preserves incomplete UTF-16LE byte sequences across read boundaries.
- Concurrent Windows servicing processes are checked before the repair sequence.
- Diagnostic results use conservative classifications when the available log information is insufficient to identify a specific problem.
- RestoreHealth verification and recovery handling have been improved.
- Operation completion notification includes a fallback mechanism to prevent the interface from remaining in a running state if the normal completion message cannot be delivered.
- Additional diagnostic information helps interpret repair results.
- Windows system paths are resolved dynamically using Windows API functions rather than relying on a fixed `C:\Windows` location.

### RestoreHealth verification

The Full Repair sequence uses the following logic:

- CheckHealth and ScanHealth are performed first.
- RestoreHealth is skipped only when both checks explicitly confirm that the component store is healthy.
- If either check reports corruption or does not explicitly confirm a healthy component store, RestoreHealth is performed.
- If RestoreHealth succeeds and its result is verified, the sequence continues to SFC.
- If RestoreHealth is inconclusive without a definitive technical failure, the application automatically runs an additional ScanHealth operation.
- If the follow-up ScanHealth confirms that no component store corruption is detected, the sequence continues to SFC.
- The diagnostic summary distinguishes an unverified RestoreHealth result from an independently verified healthy component store.
- If the follow-up ScanHealth detects corruption or cannot confirm a healthy component store, the repair sequence stops and recommends administrator assistance.
- Explicit technical failures, including missing repair source errors and recorded HRESULT errors, are not overridden by a successful follow-up ScanHealth result.

This approach avoids unnecessary RestoreHealth operations when the component store is already confirmed healthy and provides an additional verification step when the RestoreHealth result is inconclusive.

## Log saving and error handling

Version 1.0.9.3 includes improvements to log saving and error handling:

- Saves diagnostic output as a UTF-16 text file.
- Handles access-denied errors when creating a log file.
- Allows the user to retry saving the log to another location.
- Preserves the log data when a save attempt fails.
- Keeps the existing log content available for another save attempt.
- Resolves the interactive user's Documents folder when selecting the default log save location, including when the application is running with elevated privileges.

## Operation control

- Operations require user confirmation before execution.
- The application provides controlled stop and close behavior.
- The interface remains responsive during operations.
- Operation output and diagnostic information are written to the application log.
- Operation completion is handled on the UI thread, with a fallback mechanism for completion notification.

## Requirements

- Windows 10 or Windows 11 (64-bit).
- Administrator privileges for repair operations.
- Microsoft Visual Studio runtime components, if required by the build.

## Build

The project is developed in native C using the Windows API and Microsoft Visual Studio.

Build configuration:

- Configuration: Release
- Platform: x64

## Safety notes

Windows repair operations can modify system components and configuration.

- Review the selected operation before confirming it.
- Do not interrupt Windows servicing unless necessary.
- Keep important data backed up.

The application provides diagnostic information but does not guarantee that every Windows servicing problem can be automatically identified or repaired.

## Development status

Version 1.0.9.3 is a development and testing release.

The source code includes improvements to memory and resource handling, diagnostic processing, output decoding, operation completion handling and Windows system path resolution.

Runtime testing should include:

- Normal SFC and DISM operations.
- Full Repair sequence when RestoreHealth is not required.
- Full Repair sequence when RestoreHealth is required.
- SFC output handling and diagnostic classification.
- Log saving and administrator elevation scenarios.
- Windows installations where the operating system is not installed on drive C:.
- Verification that the application remains stable during and after repair operations.

Further runtime testing across different Windows configurations, administrator privilege scenarios, and DISM repair outcomes may still be required.

## Application information

- Application: Windows System Repair Manager
- File version: 1.0.9.3
- Product version: 1.0.9.3
- Architecture: x64
- Language: C / Win32 API

---

Source code and project information are available in this repository.

## Download

**Download the latest version:**

Go to [Releases](../../releases/latest) and download the ZIP package under **Assets**.

### Installation

1. Download the ZIP package.
2. Extract all files to a folder.
3. Run `WindowsSystemRepairManager.exe` normally.
4. When prompted, approve administrator elevation if you want to run repair operations.

No installation is required.
