# Windows System Repair Manager

A native C / Win32 desktop utility for running selected Windows DISM and System File Checker operations from a graphical interface.

![Windows System Repair Manager](images/windows-system-repair-manager2.png)

**Version:** 1.0.8.0  
**Platform:** Windows 10 / Windows 11 (x64)

## Included operations

- DISM `/Online /Cleanup-Image /CheckHealth`
- DISM `/Online /Cleanup-Image /ScanHealth`
- DISM `/Online /Cleanup-Image /RestoreHealth`
- SFC `/scannow`
- Full sequence: CheckHealth, ScanHealth, RestoreHealth, then SFC.

The application requests administrator privileges. Each operation requires confirmation. Output is displayed in the application log.

**View log** opens a separate, resizable log window. **Save log** exports the log as a UTF-16 text file.

## Diagnostics and error reporting

Version 1.0.8.0 includes improvements to diagnostic information and error reporting:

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

Version 1.0.8.0 is a development build. The Release x64 build has completed successfully in Visual Studio 2026. Further runtime testing may still be required in different Windows environments.

## Application information

- Application: Windows System Repair Manager
- File version: 1.0.8.0
- Product version: 1.0.8.0
- Architecture: x64
- Language: C / Win32 API

---

Source code and project information are available in this repository.
