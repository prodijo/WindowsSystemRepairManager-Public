# Windows System Repair Manager

A native C / Win32 desktop utility for running selected Windows DISM and System File Checker operations from a graphical interface.

![Windows System Repair Manager](images/windows-system-repair-manager2.png)

**Version:** 1.0.9.0  
**Platform:** Windows 10 / Windows 11 (x64)

## Included operations

- DISM `/Online /Cleanup-Image /CheckHealth`
- DISM `/Online /Cleanup-Image /ScanHealth`
- DISM `/Online /Cleanup-Image /RestoreHealth`
- SFC `/scannow`
- Full sequence: CheckHealth, ScanHealth, RestoreHealth, then SFC.

The application requires administrator privileges. Administrator elevation is verified before repair operations are executed. DISM and SFC child processes inherit the elevated security context.

Each operation requires confirmation. Output is displayed in the application log.

**View log** opens a separate, resizable log window. **Save log** exports the log as a UTF-16 text file.

## Administrator privilege handling

Version 1.0.9.0 improves administrator privilege handling:

- Verifies that the application is running with an elevated process token.
- Checks administrator privileges before executing repair operations.
- Ensures DISM and SFC child processes inherit the elevated security context.
- Provides privilege status information in the application log.
- Prevents repair operations from being started without the required administrative privileges.

## Responsive user interface

Version 1.0.9.0 introduces improvements to window sizing and display compatibility:

- Adjusts the initial window size to the available monitor work area.
- Uses display-aware minimum window dimensions.
- Improves operation card heights and text visibility.
- Provides additional space for the introductory maintenance instructions.
- Preserves existing font sizes for readability.
- Uses a compact layout when available display space is limited.
- Displays a warning when the available screen area is below the minimum usable dimensions.

The interface is designed to accommodate common Windows display resolutions while retaining readable controls and operation descriptions.

## Diagnostics and error reporting

Version 1.0.8.0 introduced improvements to diagnostic information and error reporting:

- DISM output is requested in English to make error detection more consistent.
- DISM error reporting extracts HRESULT error codes from operation output and log information.
- DISM log identity and rotation checks help prevent incorrect error attribution.
- SFC diagnostics inspect relevant entries in `CBS.log`, including `[SR]` records.
- SFC transaction analysis checks whether a repair operation completed successfully.
- Concurrent Windows servicing processes are checked before the repair sequence.
- Diagnostic results use conservative classifications when the available log information is insufficient to identify a specific problem.

## Operation control

- Operations require user confirmation before execution.
- The application provides controlled stop and close behavior.
- The interface remains responsive during operations.
- Operation output and diagnostic information are written to the application log.

## Requirements

- Windows 10 or Windows 11 (64-bit).
- Administrator privileges.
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

Version 1.0.9.0 is a development build. The Release x64 build has completed successfully in Visual Studio 2026. Runtime testing across different Windows display configurations and administrator privilege scenarios may still be required.

## Application information

- Application: Windows System Repair Manager
- File version: 1.0.9.0
- Product version: 1.0.9.0
- Architecture: x64
- Language: C / Win32 API

---

Source code and project information are available in this repository.

## Download

**Download the latest version:**

Go to [Releases](../../releases/latest) and download
the ZIP package under **Assets**.

### Installation
1. Download the ZIP package.
2. Extract all files to a folder.
3. Run `WindowsSystemRepairManager.exe` as Administrator.

No installation is required.
