# WowGemini

**[Download WowGemini.exe for Windows](https://github.com/1-4m-5p33d/wowgemini/releases/latest/download/WowGemini.exe)**

Windows dictation with your own Gemini API key. Press **Ctrl + Win**, talk, press it again, and the text appears where you were typing. The whole thing is a native Windows executable that lives in the system tray.

## Why I made it

I opened Task Manager and saw OpenWhispr sitting at roughly **800 MB of RAM** on my machine. I could also see it using CPU during use. I tried AI Voice Dictator because it already did the Gemini-key workflow I wanted. That one was closer to **400 MB**. I was trying to dictate a sentence. Four hundred megabytes was still a hell of a lot to spend waiting for me to press two keys.

There are plenty of dictation apps, and some of them solve problems I didn't have. I already had a Gemini API key. I wanted the same three steps in every text field I use on Windows. Capture the mic when I ask. Send what I said to Gemini. Paste what comes back. I also wanted to be able to send my dad one file and explain how to use it in a single message.

That's why I used C++ and Win32. Windows already gives me a tray, a keyboard hook, an audio recorder, a clipboard, and an HTTPS client. I could let Windows handle the desktop part and let Gemini handle the speech. The most important implementation detail was figuring out how little the app needed to do between recordings.

## What it uses while idle

| Measurement | Result on my PC |
| --- | ---: |
| Executable size | 399.5 KiB |
| Idle working set | 11.48 MiB |
| Idle private memory | 1.74 MiB |
| CPU time during a 15-second idle sample | 0 ms recorded |

The working set includes memory pages shared with Windows. These are measurements from one machine with the app sitting in the tray after a startup-mode launch. Recording, sending audio, and opening dialogs all do additional work. The RAM figures that sent me down this road were personal observations from Task Manager.

## Run it

Use the **x64** build on **64-bit Windows 10 or 11**.

1. Double-click `WowGemini.exe`. If you built it yourself, it's in `dist`.
2. Enter your Gemini API key on first launch. [Google AI Studio API keys](https://aistudio.google.com/api-keys)
3. Click the field you want to type into. Press **Ctrl + Win** and release either key. Start speaking when **Listening** appears.
4. Press **Ctrl + Win** again. When Gemini replies, WowGemini puts the transcript on the clipboard and tries to paste it into the focused field.

Once the status disappears, look for WowGemini in the system tray. **Setup** changes preferences, **History** opens saved transcripts, and **Quit** exits the process. You can send someone just the executable. Their API key is entered separately on their Windows account, and PowerShell is only used to build the app.

The first successful launch adds WowGemini to **Windows Settings → Apps → Startup** for the current account. After that it opens directly in the tray when you sign in. Keep the executable where you first ran it so Windows can find it. To stop automatic launches, turn WowGemini off in Startup Apps. [Manage startup apps in Windows](https://support.microsoft.com/en-us/windows/experience/startup-boot/configure-startup-applications-in-windows)

## Shortcuts and modes

| Default shortcut | What it does |
| --- | --- |
| **Ctrl + Win** | Start or stop recording. Enable **Hold to talk** in **Setup** to record while the shortcut is held. |
| **Ctrl + Win + Space** | Start or stop hands-free dictation, including when the primary shortcut is in hold-to-talk mode. |
| **Ctrl + Win + T** | Start or stop a translation recording. The initial target language is English. |

**Setup** lets you pick a microphone, change the Gemini model, customize the three shortcuts, set a translation language, add a dictation prompt, and choose how long to keep local history.

- **Complete recording** is the default. It sends the whole WAV in one request after you stop, so Gemini gets the surrounding context. The recording limit is five minutes.
- **Live chunks** is experimental. It sends roughly six seconds of buffered speech at a time with one request in flight. If a request takes longer, the next chunk can be longer too. Completed chunks paste as they arrive when the target is still focused and the shortcut modifiers are released. The final clipboard contents contain the full transcript. A boundary can split a sentence or cut a word in half.
- **Translation** uses the complete recording. Pick the language you want back in **Setup**. Regular dictation can preserve different languages and scripts in a single clip. [Gemini audio transcription](https://aistudio.google.com/docs/transcribe)

## What happens when you press the shortcut

```mermaid
flowchart LR
    A[Keyboard shortcut] --> B[WinMM microphone capture]
    B --> C[WAV in memory]
    C --> D[HTTPS request to Gemini]
    D --> E[Unicode clipboard]
    E --> F[Paste into the focused Windows control]
```

1. **Windows wakes the app for a keyboard event.** The main thread waits in `GetMessageW`. A `WH_KEYBOARD_LL` hook checks shortcut combinations and posts commands to the window. It leaves the recording and network work to the app. While idle, the microphone is closed and there are no periodic requests to Gemini.
2. **WinMM opens the microphone on demand.** It fills four reusable 100 ms buffers with 16 kHz, 16-bit mono PCM. The recorder collects that at 32,000 bytes per second in memory. When you stop, it drains the last audio buffer, closes the device, and writes the WAV header.
3. **A worker sends the audio to Gemini.** The app encodes the WAV as Base64 inside a JSON request and sends it over HTTPS with WinHTTP. Regular dictation defaults to `gemini-transcribe-1`. If you select a dedicated transcription model and ask for translation or supply a custom dictation prompt, the request uses `gemini-3.5-flash-lite` to handle the text instructions. The worker returns the transcript to the main window so the UI can stay responsive during the request. [Gemini Transcribe 1](https://aistudio.google.com/docs/models/gemini-transcribe-1) · [Gemini 3.5 Flash-Lite](https://aistudio.google.com/docs/models/gemini-3.5-flash-lite)
4. **Windows does the paste.** WowGemini compares the foreground window and focused Windows control against the target it captured. For complete recordings it captures the target when you stop, and for live chunks it captures it when you start. If the target matches and the modifiers are up, the app writes Unicode text to the clipboard and sends **Ctrl + V**. If you moved to another window or Windows blocks the simulated keystrokes, you can paste the transcript manually.

The floating status window shows **Listening**, processing, and completion without taking focus from the text field. The build also verifies that the executable uses the Windows GUI subsystem. That check exists because the first build ran the tray icon from a console executable, and I got to stare at a terminal window while using my supposedly unobtrusive utility.

## What gets saved or sent

| Data | Where it goes |
| --- | --- |
| Gemini API key | Windows Credential Manager under `WowGemini/GeminiApiKey`. It authenticates requests to Gemini. |
| Microphone, model, shortcuts, and other preferences | `%LOCALAPPDATA%\WowGemini\settings.json`. |
| Recorded audio | Buffered in memory and sent to Google's Gemini API. WowGemini doesn't save WAV files to disk. |
| Final transcript | The Windows clipboard. If you enable local history, a copy also goes in `%LOCALAPPDATA%\WowGemini\history.json`. |

History starts **off**. Enable it for 1, 7, 30, or 90 days, up to 250 entries. Each entry includes the transcript and audio duration, with estimated words per minute for dictation. You can copy an entry or clear the saved history from the tray. Gemini requests use `store: false` for the interaction. Google still processes the audio and its API terms apply. [Gemini API data storage and retention](https://aistudio.google.com/docs/interactions-overview#data-storage-retention)

## Rough edges

- The current shortcut guard pauses dictation while **Setup**, **History**, or the API key dialog is open. Close the dialog before dictating.
- The focus check can distinguish Windows controls. Some browsers and editors expose several fields through the same control, so stay in the intended field while transcription finishes.
- Auto-paste uses **Ctrl + V**. Apps running as administrator or using a different paste shortcut may need a manual paste.
- Dictation needs an internet connection and a Gemini key with access to the selected model. In complete-recording mode, how soon text comes back depends on the audio upload and Gemini's response.

## Build from source

Install Zig and put it on your PATH. The build script downloads the pinned nlohmann JSON header, checks its SHA-256, compiles the native dialogs, and produces `dist/WowGemini.exe`. Both `dist` and the intermediate `.build` folder are generated locally. [Zig downloads](https://ziglang.org/download/)

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

If Zig lives somewhere else, pass `-Zig` with its full executable path.

| File | What to look for |
| --- | --- |
| [`wowgemini.cpp`](wowgemini.cpp) | Tray, status display, recording states, focus checks, and paste. |
| [`shortcuts.h`](shortcuts.h) | Shortcut parsing and key press/release behavior. |
| [`recorder.h`](recorder.h) | WinMM capture, buffer reuse, and WAV construction. |
| [`gemini.cpp`](gemini.cpp) | Model selection, request construction, HTTPS, and response parsing. |
| [`settings.cpp`](settings.cpp) | Local settings, transcript history, and retention. |
| [`wowgemini.rc`](wowgemini.rc) | Native dialog layouts. |
| [`build.ps1`](build.ps1) | Build flags, dependency verification, and the GUI subsystem check. |
