# WowGemini

A small native Windows dictation app. It runs from the system tray.

1. Open `dist/WowGemini.exe` and enter a [Gemini API key](https://aistudio.google.com/api-keys).
2. Click the field you want to dictate into. Press **Ctrl + Win** and release either key. Speak when **Listening** appears.
3. Press **Ctrl + Win** again. The app sends the recording to Gemini, copies the transcript to the clipboard, and pastes it if the same Windows control is still focused.

If you switch windows while Gemini is working, paste manually with **Ctrl + V**. Apps running as administrator may also require a manual paste. The tray menu lets you change the key or quit. Windows Credential Manager stores the key.

## Build

Install [Zig](https://ziglang.org/download/) and put it on your PATH. From PowerShell in this folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

Pass `-Zig C:\path\to\zig.exe` if Zig is elsewhere. The build fetches a pinned copy of the JSON header and produces a single x64 executable in `dist`. The target PC only needs Windows 10 or 11.

`wowgemini.cpp` handles the Windows keyboard hook, status display and clipboard. `recorder.h` opens the default microphone on demand and holds up to five minutes of 16 kHz mono WAV audio in memory. `gemini.cpp` sends that WAV to [Gemini Transcribe 1](https://aistudio.google.com/docs/transcribe) in one HTTPS request when you stop. The idle process waits in the Windows message loop.
