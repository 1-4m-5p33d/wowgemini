# WowGemini

A small native Windows dictation app. Double-click `dist/WowGemini.exe` to run it in the system tray. The executable uses the Windows GUI subsystem, so you can close PowerShell after building. Use **Quit** in the tray menu to exit.

1. Open `dist/WowGemini.exe` and enter a [Gemini API key](https://aistudio.google.com/api-keys).
2. Click the field you want to dictate into. Press **Ctrl + Win** and release either key. Speak when **Listening** appears.
3. Press **Ctrl + Win** again. The app sends the recording to Gemini, copies the transcript to the clipboard, and pastes it if the same Windows control is still focused.

If you switch windows while Gemini is working, paste manually with **Ctrl + V**. Apps running as administrator may also require a manual paste. Windows Credential Manager stores the API key.

## Shortcuts and setup

| Shortcut | Default behavior |
| --- | --- |
| **Ctrl + Win** | Toggle recording. Enable **Hold to talk** in **Setup** to start on key down and stop on release. |
| **Ctrl + Win + Space** | Start or stop hands-free dictation. |
| **Ctrl + Win + T** | Start or stop translation. The initial target language is English. |

Open **Setup** in the tray menu to choose a microphone, Gemini model, shortcuts, translation language, custom dictation prompt, and history retention. Dictation supports multiple spoken languages in the same clip. Translation and custom prompts use Gemini Flash-Lite when a dedicated transcription model is selected.

**Complete recording** sends the clip once you stop. **Live chunks** sends approximately six seconds of audio per request and pastes completed chunks while you record if the same control stays focused. During hold-to-talk, pasting waits until the modifiers are released. Translation uses a complete recording. Live chunks can lose context at chunk boundaries.

**History** shows saved transcripts, audio duration, and estimated speaking pace for dictation. It stores up to 250 transcripts in `%LOCALAPPDATA%\WowGemini`. History is off by default. You can enable it, change its retention period, or clear it from the tray.

## Build

Install [Zig](https://ziglang.org/download/) and put it on your PATH. From PowerShell in this folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

Pass `-Zig C:\path\to\zig.exe` if Zig is elsewhere. The build fetches a pinned copy of the JSON header and produces a single x64 executable in `dist`. The target PC only needs Windows 10 or 11.

`wowgemini.cpp` handles the Windows keyboard hook, status display, dialogs, and clipboard. `recorder.h` opens the selected microphone on demand and buffers 16 kHz mono WAV audio in memory. `gemini.cpp` sends the audio over HTTPS, using [Gemini Transcribe 1](https://aistudio.google.com/docs/transcribe) by default. The idle process waits in the Windows message loop.
