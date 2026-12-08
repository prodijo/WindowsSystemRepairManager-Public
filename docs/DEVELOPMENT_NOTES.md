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
3. Start the full sequence and request a stop during CheckHealth or ScanHealth; verify the active command completes and later steps do not start.
4. Start RestoreHealth and request a stop; verify the application waits for RestoreHealth to finish and does not start SFC afterward.
5. Try closing the main window during an active operation; verify the warning and safe-stop request behavior.
6. Open View log while the operation is running and confirm new lines appear with normal line breaks.
7. Verify Save log produces a readable UTF-16 text file.
8. Confirm the icon appears in the title bar, taskbar, and executable properties.

The authoring environment cannot execute MSVC or run Windows DISM/SFC. Runtime behavior must be confirmed on the target Windows system.
