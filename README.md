# Windows System Repair Manager

A native C / Win32 desktop utility for running selected Windows DISM and System File Checker operations from a graphical interface.

![Windows System Repair Manager](images/windows-system-repair-manager2.png)

**Version:** 1.0.7  
**Platform:** Windows 10 / Windows 11 (x64)

## Included operations

- DISM `/Online /Cleanup-Image /CheckHealth`
- DISM `/Online /Cleanup-Image /ScanHealth`
- DISM `/Online /Cleanup-Image /RestoreHealth`
- SFC `/scannow`
- Full sequence: CheckHealth, ScanHealth, RestoreHealth, then SFC

The application requests administrator privileges. Each operation requires confirmation. Output is displayed in the application log.

**View log** opens a separate, resizable log window. **Save log** exports the log as a UTF-16 text file. The interface uses a responsive layout, a minimum window size, and the included multi-resolution application icon.

## Diagnostics and error reporting

Version 1.0.7 includes improvements to diagnostic information and error reporting:

- DISM output is requested in English to make error detection more consistent.
- DISM error reporting extracts HRESULT error codes from the operation output and log.
- SFC diagnostics inspect relevant entries in `CBS.log`, including `[SR]` records.
- Diagnostic results use conservative classification when the available log information is insufficient to identify a specific problem.

These diagnostics are intended to provide more useful information when an operation fails. They do not replace the Windows servicing logs or guarantee that every error can be identified.

## Memory and reliability improvements

- Large temporary buffers used when reading SFC and DISM log files are allocated dynamically from the process heap.
- Allocated memory is released through cleanup paths.
- These changes reduce stack usage in the diagnostic functions and improve memory management.

## Stop and close behavior

- **Stop after current step** asks for confirmation, then requests a safe stop. The active DISM/SFC process is allowed to finish; the next command in a multi-step sequence is not started.
- If the user tries to close the main window while a command is running, the application explains that the active command cannot safely be interrupted. The user can request a stop after the current command or continue waiting.
- The application does not force-terminate DISM or SFC. Windows does not provide a general-purpose, guaranteed-safe cancellation mechanism for an active servicing operation. A forced termination could leave servicing work incomplete.
- **Clear log** is disabled while a command is running. **Save log** and **View log** remain available.

## Requirements

- Windows 10 or Windows 11
- Visual Studio 2026 with Desktop development with C++
- Windows 10/11 SDK
- x64 build

## Build

1. Open `WindowsSystemRepairManager.sln`.
2. Select `Debug` or `Release` and `x64`.
3. Run **Build > Rebuild Solution**.

## Safety notes

- Review the selected operation before starting it.
- `RestoreHealth` can take a long time and may use Windows Update or configured repair sources.
- Keep the computer powered on during repair operations.
- The full sequence stops if an earlier command returns a non-zero exit code.
- Do not use Visual Studio's **Stop Debugging** as a normal way to interrupt an active DISM/SFC operation. It terminates the application under the debugger and cannot provide the same orderly stop behavior.
- Test on a non-critical Windows installation before relying on the application for system maintenance.

## Application icon

`resources/app.ico` is included in the project resources and is used for the executable, title bar, and taskbar.

## Development status — not a finished release

**This is a development build, not a finished or release-ready application.** Version 1.0.7 is still under development. Features and behavior may change, and further code review, compilation, and runtime testing are required.

This maintenance update includes:

- A ConPTY input-pipe lifetime correction for SFC.
- A revised window resize layout.
- Defensive checks when repositioning optional child controls.
- A Windows SDK-compatible `wWinMain` definition using wide-character parameter types and SAL annotations.
- Reduced stack usage in the SFC and DISM diagnostic functions through dynamic heap allocation.

The source package has not been independently compiled or runtime-tested in a Windows/MSVC environment as part of this update. Rebuild it in Visual Studio 2026 and test the UI, DISM/SFC operations, stop/close behavior, logging, diagnostics, and error paths before relying on it. Do not treat this development build as verified or production-ready.

## Source code and downloads

Anyone can build the application from the publicly available source code. However, binaries built by third parties are not official releases and are not verified or digitally signed by the project maintainer.

The complete source code is available in this repository. Select **Code → Download ZIP** to download the source package. No official executable release is currently available.
