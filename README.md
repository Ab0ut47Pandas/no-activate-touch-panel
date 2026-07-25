# NoActivateTouchPanel

Small native Win32 proof of concept for testing whether a touchscreen-style control panel can receive mouse, pointer, or injected touch input without taking foreground focus away from a game or another active application.

This repository is source-only. Build outputs, debug symbols, and local CSV logs are intentionally excluded.

This is intended for Windows 11 and Visual Studio 2022. It deliberately uses C++ and the Win32 API only. It does not use Electron, WinUI, WPF, Qt, browser controls, hooks, DLL injection, process modification, game-memory access, or anti-cheat bypass techniques.

## Status

Experimental proof of concept. This is not an official Corsair, Elgato, or Microsoft project.

## What It Builds

One Visual Studio project builds one executable with two modes:

- Default mode: `NoActivateTouchPanel.exe`
  - Borderless `WS_POPUP` control panel.
  - Extended styles: `WS_EX_NOACTIVATE`, `WS_EX_TOOLWINDOW`, and by default `WS_EX_TOPMOST`.
  - Buttons: `Test Action`, `Send F13`, `Launch Notepad`, `Inject Touch`, and `Exit`.
- Focus test mode: `NoActivateTouchPanel.exe --focus-test`
  - Normal foreground test window named `FocusTestWindow`.
  - Contains a multiline text field, keypress counter, active-state label, and F13 flash box.

## Build Instructions

1. Open `NoActivateTouchPanel.sln` in Visual Studio 2022.
2. Select `Debug | x64` or `Release | x64`.
3. Build the solution.

Command-line build, from a Visual Studio Developer PowerShell:

```powershell
msbuild .\NoActivateTouchPanel.sln /p:Configuration=Debug /p:Platform=x64
```

Expected debug output path:

```text
bin\x64\Debug\NoActivateTouchPanel.exe
```

## Run Instructions

Open two terminals from the build output directory.

Start the foreground test window:

```powershell
.\NoActivateTouchPanel.exe --focus-test
```

Start the no-activate panel:

```powershell
.\NoActivateTouchPanel.exe
```

Optional: run the panel without topmost behavior:

```powershell
.\NoActivateTouchPanel.exe --notopmost
```

## Manual Test Checklist

1. Start `FocusTestWindow`.
2. Click inside its text field and type continuously, or hold a movement key such as `W`.
3. Start `NoActivateTouchPanel.exe`.
4. Click `Test Action` on the panel with the mouse.
5. Confirm the panel counter increments.
6. Confirm `FocusTestWindow` remains foreground and active.
7. Confirm keyboard input still goes to the `FocusTestWindow` text field after clicking the panel.
8. Click `Send F13`.
9. Confirm the F13 flash box lights in `FocusTestWindow`, if `SendInput` is permitted.
10. Click `Inject Touch`.
11. Confirm a synthetic touch is attempted at the center of `Test Action`.
12. Click `Launch Notepad`.
13. Observe that Notepad may intentionally become foreground. This demonstrates that the panel itself can remain inactive even when an action launches a normal foreground application.
14. Inspect `NoActivateTouchPanel.log.csv` next to the executable.

## Expected Results

- Normal mouse clicks should trigger panel buttons.
- The panel should not become the foreground or active window.
- `FocusTestWindow` should remain foreground after `Test Action` and `Send F13`.
- The log should show foreground HWND/title/executable before and after each button action.
- `Send F13` should deliver `VK_F13` to the foreground window when Windows and the target application allow `SendInput`.
- `Inject Touch` should use `InitializeTouchInjection` and `InjectTouchInput` to target the center of `Test Action`. This is a synthetic-touch test, not proof of real touchscreen HID behavior.

## Log File

The panel writes `NoActivateTouchPanel.log.csv` next to the executable.

Fields:

- Timestamp
- Input message type
- Client X/Y coordinates
- Button selected
- Foreground HWND before
- Foreground HWND after
- Foreground window title before and after
- Foreground process executable before and after
- Whether the panel ever became active
- Whether the foreground HWND changed during the press
- Action result

## Relevant Win32 Behavior

The panel window is created with `WS_EX_NOACTIVATE` so it should not be activated when shown or clicked. It is also a `WS_EX_TOOLWINDOW`, which keeps it out of the normal Alt-Tab flow. `WS_EX_TOPMOST` is enabled by default so the panel remains visible during testing, but it can be disabled with `--notopmost`.

`WM_MOUSEACTIVATE` returns `MA_NOACTIVATE`, allowing mouse clicks to be delivered without activating the panel. `WM_POINTERACTIVATE` returns `PA_NOACTIVATE`. `WM_POINTERDOWN`, `WM_POINTERUPDATE`, and `WM_POINTERUP` are handled directly and return zero so pointer input is not passed through default processing that could undermine the activation test.

Before each button action, the panel records `GetForegroundWindow()`. After the action, it records `GetForegroundWindow()` again and logs whether the HWND changed. This is the main evidence for whether the panel interaction stole focus.

## Test Case Distinctions

- Normal mouse click: handled through `WM_LBUTTONDOWN` and `WM_LBUTTONUP`.
- Pointer message: handled through `WM_POINTERDOWN`, `WM_POINTERUPDATE`, and `WM_POINTERUP`.
- Synthetically injected touch: triggered by the `Inject Touch` button through `InitializeTouchInjection` and `InjectTouchInput`.
- Real hardware touch: not tested by this proof of concept until a touchscreen device is available.

## Limitations

- This proof of concept can establish whether a separate native no-activate window works. It does not prove that Elgato Virtual Stream Deck or any other existing application can be modified the same way.
- Exclusive fullscreen applications may minimize, hide, or obscure secondary desktop windows.
- Borderless fullscreen is the primary target.
- Games with anti-cheat may reject `SendInput`.
- Some games use raw input and may ignore synthetic keyboard events.
- Opening another normal application, such as Notepad, may cause that application to take focus.
- Real touchscreen HID behavior may differ from injected touch.
- Accessibility, dragging, scrolling, text entry, and multi-touch are not covered by this first proof of concept.
