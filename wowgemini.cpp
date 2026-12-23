#include <windows.h>
#include <shellapi.h>
#include <wincred.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <memory>
#include <string_view>
#include <thread>

#include "gemini.h"
#include "recorder.h"
#include "resource.h"
#include "settings.h"

namespace {
constexpr wchar_t appName[] = L"WowGemini";
constexpr wchar_t credentialName[] = L"WowGemini/GeminiApiKey";
constexpr UINT toggleMessage = WM_APP + 1;
constexpr UINT transcriptMessage = WM_APP + 2;
constexpr UINT trayMessage = WM_APP + 3;
constexpr UINT_PTR hideTimer = 1;
constexpr UINT_PTR pasteTimer = 2;
constexpr UINT_PTR trayRetryTimer = 3;
constexpr UINT setupCommand = 1;
constexpr UINT historyCommand = 2;
constexpr UINT quitCommand = 3;
constexpr std::size_t liveChunkBytes = 6 * 32000;

enum class State { idle, recording, processing };

struct Focus {
    HWND window{};
    HWND control{};

    bool operator==(const Focus&) const = default;
};

HWND window{};
HINSTANCE instance{};
HHOOK keyboardHook{};
UINT taskbarCreated{};
unsigned trayRetries{};
bool editingKey{};
State state = State::idle;
Recorder recorder;
std::wstring apiKey;
std::wstring statusText;
COLORREF statusColor{};
Settings settings;
ShortcutState shortcuts;

struct Dictation {
    bool translation{};
    bool held{};
    bool live{};
    bool inFlight{};
    bool skipPaste{};
    bool finalizing{};
    bool partialError{};
    double duration{};
    std::size_t pasted{};
    Focus target;
    std::wstring text;
    std::vector<std::uint8_t> tail;
    ULONGLONG deadline{};
    ULONGLONG clipboardReady{};
};

Dictation dictation;
UINT_PTR generation{};

void updateShortcuts() {
    shortcuts.primary = settings.primary;
    shortcuts.handsFree = settings.handsFree;
    shortcuts.translation = settings.translation;
    shortcuts.hold = settings.hold;
}

Focus foregroundFocus() {
    Focus focus;
    focus.window = GetForegroundWindow();
    if (focus.window) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        const auto thread = GetWindowThreadProcessId(focus.window, nullptr);
        if (thread && GetGUIThreadInfo(thread, &info)) focus.control = info.hwndFocus;
    }
    return focus;
}

void showStatus(std::wstring text, COLORREF color = RGB(21, 29, 41), UINT duration = 0) {
    KillTimer(window, hideTimer);
    statusText = std::move(text);
    statusColor = color;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY), &monitor);
    const auto& work = monitor.rcWork;
    const int dpi = static_cast<int>(GetDpiForWindow(window));
    HDC dc = GetDC(window);
    const auto oldFont = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SIZE label{};
    GetTextExtentPoint32W(dc, statusText.c_str(), static_cast<int>(statusText.size()), &label);
    SelectObject(dc, oldFont);
    ReleaseDC(window, dc);
    const int width = label.cx + MulDiv(38, dpi, 96);
    const int height = label.cy + MulDiv(20, dpi, 96);
    const int corner = MulDiv(16, dpi, 96);
    HRGN shape = CreateRoundRectRgn(0, 0, width + 1, height + 1, corner, corner);
    if (shape && !SetWindowRgn(window, shape, FALSE)) DeleteObject(shape);
    SetWindowPos(window, HWND_TOPMOST, work.left + (work.right - work.left - width) / 2,
                 work.bottom - height - MulDiv(20, dpi, 96), width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(window, nullptr, TRUE);
    if (duration) SetTimer(window, hideTimer, duration, nullptr);
}

void idleStatus(std::wstring text) {
    KillTimer(window, pasteTimer);
    dictation = {};
    state = State::idle;
    showStatus(std::move(text), RGB(21, 29, 41), 3500);
}

void readKey() {
    PCREDENTIALW credential{};
    if (!CredReadW(credentialName, CRED_TYPE_GENERIC, 0, &credential)) return;
    if (credential->CredentialBlobSize % sizeof(wchar_t) == 0 && credential->CredentialBlobSize)
        apiKey.assign(reinterpret_cast<const wchar_t*>(credential->CredentialBlob),
                      credential->CredentialBlobSize / sizeof(wchar_t));
    CredFree(credential);
}

INT_PTR CALLBACK keyDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM) {
    if (message == WM_INITDIALOG) {
        SendDlgItemMessageW(dialog, IDC_API_KEY, EM_SETLIMITTEXT, 512, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wParam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wParam) != IDOK) return FALSE;

    std::array<wchar_t, 513> input{};
    GetDlgItemTextW(dialog, IDC_API_KEY, input.data(), static_cast<int>(input.size()));
    auto key = std::wstring(input.data());
    SecureZeroMemory(input.data(), sizeof(input));
    const auto start = key.find_first_not_of(L" \t\r\n");
    if (start != std::wstring::npos)
        key = key.substr(start, key.find_last_not_of(L" \t\r\n") - start + 1);
    if (start == std::wstring::npos ||
        !std::all_of(key.begin(), key.end(), [](wchar_t c) { return c >= L'!' && c <= L'~'; })) {
        MessageBoxW(dialog, L"Enter a Gemini API key.", appName, MB_OK | MB_ICONWARNING);
        return TRUE;
    }

    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<wchar_t*>(credentialName);
    credential.CredentialBlobSize = static_cast<DWORD>(key.size() * sizeof(wchar_t));
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(key.data());
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    if (!CredWriteW(&credential, 0)) {
        MessageBoxW(dialog, L"Windows could not save the API key.", appName, MB_OK | MB_ICONERROR);
        return TRUE;
    }
    apiKey = std::move(key);
    EndDialog(dialog, IDOK);
    return TRUE;
}

void promptForKey() {
    editingKey = true;
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_API_KEY), nullptr, keyDialog, 0) == -1)
        MessageBoxW(nullptr, L"The API key dialog could not open.", appName, MB_OK | MB_ICONERROR);
    editingKey = false;
}

void registerStartupOnce() {
    constexpr wchar_t registrationKey[] = L"Software\\WowGemini";
    constexpr wchar_t registrationValue[] = L"StartupRegistered";
    constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    DWORD registered{};
    DWORD size = sizeof(registered);
    if (RegGetValueW(HKEY_CURRENT_USER, registrationKey, registrationValue, RRF_RT_REG_DWORD,
                     nullptr, &registered, &size) == ERROR_SUCCESS && registered) return;

    DWORD existingSize{};
    const LSTATUS existing = RegGetValueW(HKEY_CURRENT_USER, runKey, appName, RRF_RT_ANY,
                                          nullptr, nullptr, &existingSize);
    if (existing == ERROR_FILE_NOT_FOUND) {
        std::array<wchar_t, MAX_PATH> path{};
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length == path.size()) return;

        const std::wstring command = L"\"" + std::wstring(path.data(), length) + L"\" --startup";
        if (command.size() >= MAX_PATH) return;
        const auto bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
        if (RegSetKeyValueW(HKEY_CURRENT_USER, runKey, appName, REG_SZ,
                            command.c_str(), bytes) != ERROR_SUCCESS) return;
    } else if (existing != ERROR_SUCCESS) return;

    // Remember the initial registration even if the user later removes the Run value.
    registered = 1;
    RegSetKeyValueW(HKEY_CURRENT_USER, registrationKey, registrationValue,
                    REG_DWORD, &registered, sizeof(registered));
}

INPUT keyboardInput(WORD key, DWORD flags = 0) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = key;
    input.ki.dwFlags = flags;
    return input;
}

LRESULT CALLBACK keyboardProc(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION) {
        const auto& event = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        if (!(event.flags & LLKHF_INJECTED)) {
            const auto result = shortcuts.update(event.vkCode, !(event.flags & LLKHF_UP), !editingKey);
            if (result.maskWin) {
                INPUT mask[] = {keyboardInput(0xE8), keyboardInput(0xE8, KEYEVENTF_KEYUP)};
                SendInput(2, mask, sizeof(INPUT));
            }
            if (result.action != Action::none)
                PostMessageW(window, toggleMessage, static_cast<WPARAM>(result.action), 0);
            if (result.swallow) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

void beginRecording(bool held, bool translation) {
    if (const MMRESULT result = recorder.start(window, settings.microphone); result != MMSYSERR_NOERROR) {
        wchar_t message[MAXERRORLENGTH]{};
        waveInGetErrorTextW(result, message, MAXERRORLENGTH);
        idleStatus(L"Microphone: " + std::wstring(message));
        return;
    }
    ++generation;
    dictation = {};
    dictation.live = settings.live && !translation;
    dictation.translation = translation;
    dictation.held = held;
    dictation.target = foregroundFocus();
    state = State::recording;
    showStatus(translation ? L"\u25CF  Listening for translation" : L"\u25CF  Listening", RGB(156, 31, 51));
}

void deliverTranscript();

void finalizeDictation() {
    if (dictation.text.empty()) {
        idleStatus(dictation.duration ? L"No speech was transcribed." : L"No audio recorded.");
        return;
    }
    addHistory(settings, {std::time(nullptr), dictation.duration, dictation.translation, dictation.text});
    dictation.finalizing = true;
    dictation.deadline = GetTickCount64() + 1400;
    deliverTranscript();
}

void processNextChunk() {
    if (dictation.inFlight || dictation.finalizing) return;
    std::vector<std::uint8_t> wav;
    if (state == State::processing) {
        wav = std::move(dictation.tail);
        if (wav.empty()) {
            finalizeDictation();
            return;
        }
    } else if (state == State::recording && dictation.live && recorder.audioBytes() >= liveChunkBytes) {
        wav = recorder.takeChunk();
    } else return;
    dictation.duration += Recorder::duration(wav.size());
    const TranscriptionOptions options{settings.model, dictation.translation ? L"" : settings.prompt,
                                       dictation.translation ? settings.language : L""};
    dictation.inFlight = true;
    try {
        std::thread([wav = std::move(wav), key = apiKey, target = window, options, id = generation] {
            auto result = std::make_unique<Transcript>(transcribe(key, wav, options));
            if (PostMessageW(target, transcriptMessage, id, reinterpret_cast<LPARAM>(result.get())))
                result.release();
        }).detach();
    } catch (const std::exception&) {
        recorder.finish();
        dictation.inFlight = false;
        idleStatus(L"Could not start transcription.");
    }
}

void stopRecording() {
    if (!dictation.live) dictation.target = foregroundFocus();
    dictation.tail = recorder.finish();
    state = State::processing;
    showStatus(dictation.translation ? L"Translating\u2026" : L"Transcribing\u2026");
    processNextChunk();
}

void handleShortcut(Action action) {
    if (editingKey || state == State::processing) return;
    if (state == State::idle) {
        if (action == Action::startHold || action == Action::toggle || action == Action::translate)
            beginRecording(action == Action::startHold, action == Action::translate);
        return;
    }
    if (action == Action::cancelHold && dictation.held) {
        recorder.finish();
        ++generation;
        KillTimer(window, pasteTimer);
        ShowWindow(window, SW_HIDE);
        state = State::idle;
    } else if ((action == Action::finishHold && dictation.held) ||
               (action == Action::toggle && !dictation.translation) ||
               (action == Action::translate && dictation.translation)) {
        stopRecording();
    }
}

bool writeClipboard(const std::wstring& text) {
    std::wstring normalized;
    normalized.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\n' && (i == 0 || text[i - 1] != L'\r')) normalized += L'\r';
        normalized += text[i];
    }
    const auto bytes = (normalized.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    auto* data = GlobalLock(memory);
    if (!data) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(data, normalized.c_str(), bytes);
    GlobalUnlock(memory);
    bool copied = false;
    if (OpenClipboard(window)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        CloseClipboard();
    }
    if (!copied) GlobalFree(memory);
    return copied;
}

bool modifiersHeld() {
    for (int key : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN}) {
        if (GetAsyncKeyState(key) & 0x8000) return true;
    }
    return false;
}

void deliverTranscript() {
    KillTimer(window, pasteTimer);
    const auto now = GetTickCount64();
    const bool expired = dictation.finalizing && now >= dictation.deadline;
    if (!dictation.target.control || foregroundFocus() != dictation.target)
        dictation.skipPaste = true;
    if (now < dictation.clipboardReady) {
        SetTimer(window, pasteTimer, 50, nullptr);
        return;
    }
    if (!dictation.skipPaste && dictation.pasted < dictation.text.size()) {
        if (!modifiersHeld() && writeClipboard(dictation.text.substr(dictation.pasted))) {
            INPUT paste[] = {keyboardInput(VK_CONTROL), keyboardInput('V'),
                             keyboardInput('V', KEYEVENTF_KEYUP), keyboardInput(VK_CONTROL, KEYEVENTF_KEYUP)};
            if (SendInput(4, paste, sizeof(INPUT)) == 4) {
                const bool wholeTranscript = dictation.pasted == 0;
                dictation.pasted = dictation.text.size();
                if (dictation.finalizing && wholeTranscript) {
                    idleStatus(dictation.partialError ? L"Partial transcript pasted" : L"Done");
                    return;
                }
                dictation.clipboardReady = now + 250;
                if (dictation.finalizing) SetTimer(window, pasteTimer, 50, nullptr);
                return;
            } else dictation.skipPaste = true;
        }
        if (!dictation.skipPaste && !expired) {
            if (dictation.finalizing || !modifiersHeld()) SetTimer(window, pasteTimer, 50, nullptr);
            return;
        }
    }
    if (!dictation.finalizing) return;
    if (!writeClipboard(dictation.text)) {
        if (!expired) SetTimer(window, pasteTimer, 50, nullptr);
        else idleStatus(L"Could not access the clipboard.");
        return;
    }
    if (dictation.partialError) idleStatus(L"Partial transcript copied");
    else idleStatus(dictation.pasted == dictation.text.size() ? L"Done" : L"Copied to clipboard");
}

std::wstring fieldText(HWND dialog, int id) {
    const HWND field = GetDlgItem(dialog, id);
    std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(field)) + 1, L'\0');
    text.resize(GetWindowTextW(field, text.data(), static_cast<int>(text.size())));
    return text;
}

void addChoice(HWND dialog, int id, const wchar_t* text) {
    SendDlgItemMessageW(dialog, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
}

constexpr int retentionOptions[]{0, 1, 7, 30, 90};

INT_PTR CALLBACK setupDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM) {
    if (message == WM_INITDIALOG) {
        addChoice(dialog, IDC_MIC, L"Windows default");
        for (const auto& name : Recorder::microphones()) addChoice(dialog, IDC_MIC, name.c_str());
        LRESULT micIndex = 0;
        if (!settings.microphone.empty()) {
            micIndex = SendDlgItemMessageW(dialog, IDC_MIC, CB_FINDSTRINGEXACT, -1,
                                           reinterpret_cast<LPARAM>(settings.microphone.c_str()));
            if (micIndex == CB_ERR)
                micIndex = SendDlgItemMessageW(dialog, IDC_MIC, CB_ADDSTRING, 0,
                                               reinterpret_cast<LPARAM>(settings.microphone.c_str()));
        }
        SendDlgItemMessageW(dialog, IDC_MIC, CB_SETCURSEL, micIndex, 0);
        for (auto model : {L"gemini-transcribe-1", L"gemini-3.5-flash-lite", L"gemini-3.1-flash-lite"})
            addChoice(dialog, IDC_MODEL, model);
        SendDlgItemMessageW(dialog, IDC_MODEL, CB_LIMITTEXT, 100, 0);
        SetDlgItemTextW(dialog, IDC_MODEL, settings.model.c_str());
        addChoice(dialog, IDC_MODE, L"Complete recording");
        addChoice(dialog, IDC_MODE, L"Live chunks (experimental)");
        SendDlgItemMessageW(dialog, IDC_MODE, CB_SETCURSEL, settings.live, 0);
        SetDlgItemTextW(dialog, IDC_PRIMARY, shortcutLabel(settings.primary).c_str());
        SetDlgItemTextW(dialog, IDC_HANDSFREE, shortcutLabel(settings.handsFree).c_str());
        SetDlgItemTextW(dialog, IDC_TRANSLATE, shortcutLabel(settings.translation).c_str());
        for (int id : {IDC_PRIMARY, IDC_HANDSFREE, IDC_TRANSLATE, IDC_LANGUAGE})
            SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, 64, 0);
        SendDlgItemMessageW(dialog, IDC_PROMPT, EM_SETLIMITTEXT, 2048, 0);
        CheckDlgButton(dialog, IDC_HOLD, settings.hold ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextW(dialog, IDC_LANGUAGE, settings.language.c_str());
        SetDlgItemTextW(dialog, IDC_PROMPT, settings.prompt.c_str());
        int selection = 0;
        for (int i = 0; i < static_cast<int>(std::size(retentionOptions)); ++i) {
            const int days = retentionOptions[i];
            const auto label = days ? std::to_wstring(days) + (days == 1 ? L" day" : L" days") : L"Off";
            addChoice(dialog, IDC_RETENTION, label.c_str());
            if (days == settings.retentionDays) selection = i;
        }
        SendDlgItemMessageW(dialog, IDC_RETENTION, CB_SETCURSEL, selection, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    switch (LOWORD(wParam)) {
    case IDC_CHANGE_KEY:
        DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_API_KEY), dialog, keyDialog, 0);
        return TRUE;
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case IDOK: {
        Settings updated;
        if (SendDlgItemMessageW(dialog, IDC_MIC, CB_GETCURSEL, 0, 0) > 0)
            updated.microphone = fieldText(dialog, IDC_MIC);
        updated.model = fieldText(dialog, IDC_MODEL);
        updated.language = fieldText(dialog, IDC_LANGUAGE);
        updated.prompt = fieldText(dialog, IDC_PROMPT);
        updated.live = SendDlgItemMessageW(dialog, IDC_MODE, CB_GETCURSEL, 0, 0) == 1;
        updated.hold = IsDlgButtonChecked(dialog, IDC_HOLD) == BST_CHECKED;
        updated.primary = parseShortcut(fieldText(dialog, IDC_PRIMARY));
        updated.handsFree = parseShortcut(fieldText(dialog, IDC_HANDSFREE));
        updated.translation = parseShortcut(fieldText(dialog, IDC_TRANSLATE));
        const auto selection = SendDlgItemMessageW(dialog, IDC_RETENTION, CB_GETCURSEL, 0, 0);
        if (selection >= 0 && selection < static_cast<LRESULT>(std::size(retentionOptions)))
            updated.retentionDays = retentionOptions[selection];
        if (!updated.primary.modifiers || !updated.handsFree.key || !updated.translation.key ||
            updated.primary == updated.handsFree || updated.primary == updated.translation ||
            updated.handsFree == updated.translation) {
            MessageBoxW(dialog, L"Use three different shortcuts. Combine Ctrl, Win, Alt or Shift with a letter, "
                        L"number, Space or F1–F24. The primary shortcut can use two modifiers alone.",
                        appName, MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (updated.language.find_first_not_of(L" \r\n\t") == std::wstring::npos ||
            !updated.model.starts_with(L"gemini-") ||
            updated.model.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-.") != std::wstring::npos) {
            MessageBoxW(dialog, L"Enter a Gemini model ID and a target language.", appName, MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (!saveSettings(updated)) {
            MessageBoxW(dialog, L"Could not save WowGemini settings.", appName, MB_OK | MB_ICONERROR);
            return TRUE;
        }
        if (!updated.retentionDays && settings.retentionDays && !saveHistory({}))
            MessageBoxW(dialog, L"History is off. Windows could not remove the existing history file.",
                        appName, MB_OK | MB_ICONWARNING);
        if (updated.retentionDays && updated.retentionDays < settings.retentionDays)
            loadHistory(updated.retentionDays);
        settings = std::move(updated);
        updateShortcuts();
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    default: return FALSE;
    }
}

struct HistoryDialogData {
    std::vector<HistoryEntry> entries;
};

int wordCount(const std::wstring& text) {
    bool inWord = false;
    int words = 0;
    for (wchar_t ch : text) {
        const bool word = !std::iswspace(ch);
        if (word && !inWord) ++words;
        inWord = word;
    }
    return words;
}

void populateHistory(HWND dialog, const std::vector<HistoryEntry>& entries) {
    SendDlgItemMessageW(dialog, IDC_ENTRIES, LB_RESETCONTENT, 0, 0);
    double duration = 0;
    for (const auto& entry : entries) {
        std::tm local{};
        wchar_t time[32]{};
        if (localtime_s(&local, &entry.timestamp) == 0) std::wcsftime(time, std::size(time), L"%b %d, %H:%M", &local);
        std::wstring label(time);
        label += entry.translated ? L"   Translation   " : L"   Dictation   ";
        label += std::to_wstring(static_cast<int>(entry.duration + 0.5)) + L" s";
        SendDlgItemMessageW(dialog, IDC_ENTRIES, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        duration += entry.duration;
    }
    std::wstring info = settings.retentionDays ? L"No saved transcripts." : L"History is off. Enable it in Setup.";
    if (!entries.empty()) {
        info = std::to_wstring(entries.size()) + L" saved  \u00B7  " +
               std::to_wstring(static_cast<int>(duration + 0.5)) + L" s total audio";
        SendDlgItemMessageW(dialog, IDC_ENTRIES, LB_SETCURSEL, 0, 0);
        SetDlgItemTextW(dialog, IDC_PREVIEW, entries.front().text.c_str());
    } else SetDlgItemTextW(dialog, IDC_PREVIEW, L"");
    SetDlgItemTextW(dialog, IDC_INSIGHTS, info.c_str());
    EnableWindow(GetDlgItem(dialog, IDC_CLEAR), !entries.empty());
    EnableWindow(GetDlgItem(dialog, IDC_COPY), !entries.empty());
}

void selectHistoryEntry(HWND dialog, const std::vector<HistoryEntry>& entries) {
    const auto selection = SendDlgItemMessageW(dialog, IDC_ENTRIES, LB_GETCURSEL, 0, 0);
    if (selection < 0 || static_cast<std::size_t>(selection) >= entries.size()) return;
    const auto& entry = entries[selection];
    SetDlgItemTextW(dialog, IDC_PREVIEW, entry.text.c_str());
    std::wstring info = std::to_wstring(static_cast<int>(entry.duration + 0.5)) + L" s audio";
    if (!entry.translated && entry.duration >= 1)
        info += L"  \u00B7  " + std::to_wstring(static_cast<int>(60 * wordCount(entry.text) / entry.duration + 0.5))
                + L" words/min (estimated)";
    SetDlgItemTextW(dialog, IDC_INSIGHTS, info.c_str());
}

INT_PTR CALLBACK historyDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& history = *reinterpret_cast<HistoryDialogData*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        populateHistory(dialog, history.entries);
        if (history.entries.size() == 1) selectHistoryEntry(dialog, history.entries);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    auto& history = *reinterpret_cast<HistoryDialogData*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (LOWORD(wParam)) {
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case IDC_ENTRIES:
        if (HIWORD(wParam) == LBN_SELCHANGE) selectHistoryEntry(dialog, history.entries);
        return TRUE;
    case IDC_COPY: {
        const auto selected = SendDlgItemMessageW(dialog, IDC_ENTRIES, LB_GETCURSEL, 0, 0);
        if (selected >= 0 && static_cast<std::size_t>(selected) < history.entries.size() &&
            !writeClipboard(history.entries[selected].text))
            MessageBoxW(dialog, L"Could not access the clipboard.", appName, MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    case IDC_CLEAR:
        if (MessageBoxW(dialog, L"Delete all saved transcripts from this PC?", appName,
                        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
            if (saveHistory({})) {
                history.entries.clear();
                populateHistory(dialog, history.entries);
            } else MessageBoxW(dialog, L"Could not remove saved transcripts.", appName, MB_OK | MB_ICONERROR);
        }
        return TRUE;
    default: return FALSE;
    }
}

bool addTrayIcon() {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = 1;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = trayMessage;
    icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    const auto tooltip = std::wstring(appName) + L" (" + shortcutLabel(settings.primary) + L")";
    std::wcsncpy(icon.szTip, tooltip.c_str(), std::size(icon.szTip) - 1);
    return Shell_NotifyIconW(NIM_ADD, &icon);
}

void runTrayCommand(UINT command) {
    if (!editingKey && state == State::idle && (command == setupCommand || command == historyCommand)) {
        editingKey = true;
        if (command == setupCommand) {
            DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_SETUP), nullptr, setupDialog, 0);
            NOTIFYICONDATAW icon{};
            icon.cbSize = sizeof(icon);
            icon.hWnd = window;
            icon.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &icon);
            addTrayIcon();
        } else {
            HistoryDialogData data{loadHistory(settings.retentionDays)};
            DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_HISTORY), nullptr, historyDialog,
                            reinterpret_cast<LPARAM>(&data));
        }
        editingKey = false;
    }
    if (command == quitCommand) DestroyWindow(window);
}

void openTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto enabled = MF_STRING | (state == State::idle ? MF_ENABLED : MF_GRAYED);
    AppendMenuW(menu, enabled, setupCommand, L"Setup\u2026");
    AppendMenuW(menu, enabled, historyCommand, L"History\u2026");
    AppendMenuW(menu, MF_STRING, quitCommand, L"Quit");
    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(window);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                       cursor.x, cursor.y, 0, window, nullptr);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    runTrayCommand(command);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        RECT area{};
        GetClientRect(hwnd, &area);
        HBRUSH brush = CreateSolidBrush(statusColor);
        FillRect(dc, &area, brush);
        DeleteObject(brush);
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, statusText.c_str(), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_TIMER:
        if (wParam == pasteTimer) deliverTranscript();
        if (wParam == trayRetryTimer) {
            if (addTrayIcon()) KillTimer(hwnd, trayRetryTimer);
            else if (++trayRetries >= 30) {
                KillTimer(hwnd, trayRetryTimer);
                MessageBoxW(nullptr, L"Could not add WowGemini to the system tray.", appName,
                            MB_OK | MB_ICONERROR);
                DestroyWindow(hwnd);
            }
        }
        if (wParam == hideTimer) {
            KillTimer(hwnd, hideTimer);
            ShowWindow(hwnd, SW_HIDE);
        }
        return 0;
    case WM_COMMAND:
        runTrayCommand(LOWORD(wParam));
        return 0;
    case toggleMessage:
        handleShortcut(static_cast<Action>(wParam));
        return 0;
    case MM_WIM_DATA: {
        const auto result = recorder.onData(reinterpret_cast<HWAVEIN>(wParam),
                                            reinterpret_cast<WAVEHDR*>(lParam));
        if (result != MMSYSERR_NOERROR) {
            recorder.finish();
            ++generation;
            idleStatus(L"Microphone disconnected or stopped.");
        } else if (state == State::recording && !recorder.active()) {
            showStatus(L"Recording limit reached. Use your shortcut to send.");
        } else if (state == State::recording) processNextChunk();
        return 0;
    }
    case transcriptMessage: {
        std::unique_ptr<Transcript> result(reinterpret_cast<Transcript*>(lParam));
        if (wParam != generation || state == State::idle) return 0;
        dictation.inFlight = false;
        if (!result->error.empty()) {
            recorder.finish();
            if (dictation.text.empty()) idleStatus(std::move(result->error));
            else {
                state = State::processing;
                dictation.partialError = true;
                finalizeDictation();
            }
            return 0;
        }
        if (!result->text.empty()) {
            if (!dictation.text.empty()) dictation.text += L' ';
            dictation.text += result->text;
            if (state == State::recording) deliverTranscript();
        }
        processNextChunk();
        return 0;
    }
    case trayMessage:
        if (lParam == WM_RBUTTONUP || lParam == WM_LBUTTONUP) openTrayMenu();
        return 0;
    case WM_DESTROY: {
        if (keyboardHook) UnhookWindowsHookEx(keyboardHook);
        recorder.finish();
        NOTIFYICONDATAW icon{};
        icon.cbSize = sizeof(icon);
        icon.hWnd = hwnd;
        icon.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &icon);
        PostQuitMessage(0);
        return 0;
    }
    default:
        if (message == taskbarCreated && addTrayIcon()) KillTimer(hwnd, trayRetryTimer);
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}
} // namespace

int WINAPI wWinMain(HINSTANCE appInstance, HINSTANCE, PWSTR commandLine, int) {
    const bool launchedAtSignIn = std::wcscmp(commandLine, L"--startup") == 0;
    HANDLE singleInstance = CreateMutexW(nullptr, FALSE, L"Local\\WowGemini.Singleton");
    if (!singleInstance) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleInstance);
        return 0;
    }
    instance = appInstance;
    SetProcessDPIAware();
    settings = loadSettings();
    updateShortcuts();
    if (settings.retentionDays) loadHistory(settings.retentionDays);
    readKey();
    if (apiKey.empty()) promptForKey();
    if (apiKey.empty()) {
        CloseHandle(singleInstance);
        return 0;
    }

    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = appName;
    if (RegisterClassW(&wc)) {
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                appName, appName, WS_POPUP, 0, 0, 0, 0,
                                nullptr, nullptr, instance, nullptr);
    }
    if (window) keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, instance, 0);
    if (!keyboardHook ||
        (!addTrayIcon() && !(launchedAtSignIn && SetTimer(window, trayRetryTimer, 1000, nullptr)))) {
        MessageBoxW(nullptr, L"Could not start the keyboard shortcut or the tray icon.",
                    appName, MB_OK | MB_ICONERROR);
        if (window) DestroyWindow(window);
        CloseHandle(singleInstance);
        return 1;
    }
    if (!launchedAtSignIn) {
        registerStartupOnce();
        showStatus((settings.hold ? L"Hold " : L"Press ") + shortcutLabel(settings.primary) +
                   (settings.hold ? L" to talk" : L" to start and stop"), RGB(21, 29, 41), 3500);
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    CloseHandle(singleInstance);
    return 0;
}
