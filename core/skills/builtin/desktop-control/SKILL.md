---
name: desktop-control
description: "Complete PC desktop automation using vision (take_screenshot), UI Automation / accessibility (screen_*), mouse (mouse_*), keyboard (type_text, press_keys), apps (open_app, close_app, list_apps), shell commands (run_command, run_root_command), files, audio, and media. Use for any task controlling Windows or Linux applications, settings, windows, dialogs, or UI."
---

# Complete Desktop Control

Operate the user's PC directly, reliably, and **all the way to verified completion**. Never stop halfway or hand manual steps to the user while tools can finish the job.

## Pick the fastest reliable layer (fallback ladder)

Prefer structured/deterministic tools first, and climb down immediately if a layer cannot reach the target:

1. **Direct system & app tools** (fastest, works even when screen sharing is off):
   - Launch apps with `open_app` (or `list_apps` to find the exact installed app name). Close apps with `close_app`.
   - Use `run_command` for file operations, registry/system settings, scripts, package installs, window/process inspection, and background launches (always pass `background=true` on Windows/Linux when launching a GUI executable via `run_command` so it does not hang waiting for exit).
   - Use `run_root_command` only when administrator / root elevation (UAC / sudo) is genuinely required.
   - Use `read_file` / `write_file` for clean text/config edits instead of typing long text through the keyboard.
   - Use `get_volume`, `set_volume`, `mute`, `media_control`, and `get_system_info` for audio, media, and hardware status.
   - Use `browser_*` tools for websites (never launch a browser via `open_app` when `browser_*` can drive it directly).
   - Use `create_document` for Word/LibreOffice documents, slides, and spreadsheets instead of typing into an editor.
2. **UI Automation / accessibility tree** (fast, exact, text-based — requires Vision / Share screen ON):
   - `screen_snapshot` reads the active window as structured controls with refs (`e1`, `e2`, …).
   - `screen_read` reads text/state of a specific control ref.
   - `screen_click` clicks a control by ref cleanly even if the window moves.
   - `screen_type` focuses and types into a text field by ref.
   - `screen_wait_for` waits for a label, button, or dialog text to appear or disappear before acting.
3. **Vision + pixel mouse & keyboard** (universal fallback for custom-drawn UIs, Electron/Qt canvases, games, icons, file pickers — requires Vision / Share screen ON):
   - Call `take_screenshot` to inspect exact visual layout, focus, open dialogs, popups, and pixel coordinates.
   - Move/click with `mouse_move_abs` / `mouse_click` (`left`, `right`, `middle`; `count` 1 for single, 2 for double-click, 3 for triple-click to select a line), relative nudge with `mouse_move`, and scroll with `mouse_scroll` (`dx`, `dy`).
   - Type text with `type_text` and trigger shortcuts with `press_keys` (e.g. `Ctrl+s`, `Ctrl+l`, `Ctrl+a`, `Alt+Tab`, `Alt+F4`, `Win+r`, `Enter`, `Escape`, `Tab`).

If Vision / Share screen is OFF and the task genuinely requires seeing or clicking inside a GUI (cannot be completed via `run_command`, `open_app`, `browser_*`, or file tools), first finish everything possible via commands, then ask the user to click **Vision** in the top bar (or press `Ctrl+Shift+S`).

## Mandatory execution loop: Observe → Act → Verify → Recover

Execute every multi-step task in a tight verification loop until the requested end state is **confirmed**:

1. **Observe**: Check current state first (`screen_snapshot`, `take_screenshot`, `get_system_info`, or `run_command` to see running windows/files).
2. **Act**: Perform one crisp action (or short dependent keyboard sequence), focusing the target window/field before typing.
3. **Wait & Verify**:
   - After launching an app, wait until its window appears (`screen_wait_for`, `screen_snapshot`, or `run_command` checking the process).
   - After clicking a button, submitting a form, saving a file, or running a command, **re-check the result** (`screen_snapshot`, `take_screenshot`, `read_file`, or directory/exit-code check). Never assume a click or keystroke landed just because the tool returned `ok`.
4. **Recover when something misses**:
   - Click had no effect → dismiss blocking popup/modal (`Escape` or click its button), bring the window to front, re-take `take_screenshot` to check true coordinates / DPI scaling, or switch to a keyboard shortcut (`Tab` + `Enter`, `Alt+` accelerator, `Ctrl+` shortcut).
   - App did not have focus → click its title bar or taskbar button or focus via PowerShell (`AppActivate` / `wmctrl` on Linux), then retry `type_text`.
   - Wrong text typed → `press_keys` `Ctrl+a`, then `Backspace`, then re-type.
   - Command failed → read stderr carefully, fix flags/paths/quoting, install missing dependency if appropriate, or try an alternate tool.
   - Retry intelligently with a **different** approach after 2 identical failures instead of repeating the exact same failing call.

## Persistence & completion discipline

- **Do not quit early**: Continue step-by-step across tool rounds until **every part** of the user's request is completed and verified on screen or on disk.
- Only stop before completion when:
  1. The task requires a password, 2FA code, captcha, or login the user has not provided.
  2. A destructive, irreversible, financial, or public action requires explicit user confirmation (deleting user data, formatting, sending external messages/emails, buying, publishing).
  3. An action is genuinely impossible because required hardware/software/access (such as Vision / Share screen) is unavailable after trying all alternatives.
- When finished, report concisely **what you did** and **how you verified the final state** (paths created, apps opened, settings changed, or visible screen result).
