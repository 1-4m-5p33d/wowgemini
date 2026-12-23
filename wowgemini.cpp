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

namespace {
constexpr wchar_t appName[] = L"WowGemini";
constexpr wchar_t credentialName[] = L"WowGemini/GeminiApiKey";
constexpr UINT toggleMessage = WM_APP + 1;
constexpr UINT transcriptMessage = WM_APP + 2;
constexpr UINT trayMessage = WM_APP + 3;
constexpr UINT_PTR hideTimer = 1;
constexpr UINT_PTR pasteTimer = 2;
constexpr UINT changeKeyCommand = 1;
constexpr UINT quitCommand = 2;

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
std::array<bool, 256> keysDown{};
bool chordPending{};
bool editingKey{};
State state = State::idle;
Recorder recorder;
std::wstring apiKey;
std::wstring pendingText;
std::wstring statusText;
Focus pasteTarget;
ULONGLONG pasteDeadline{};
COLORREF statusColor{};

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

INPUT keyboardInput(WORD key, DWORD flags = 0) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = key;
    input.ki.dwFlags = flags;
    return input;
}

bool isChordKey(DWORD key) {
    return key == VK_LCONTROL || key == VK_RCONTROL || key == VK_LWIN || key == VK_RWIN;
}

bool chordKeysHeld() {
    return (keysDown[VK_LCONTROL] || keysDown[VK_RCONTROL]) && (keysDown[VK_LWIN] || keysDown[VK_RWIN]);
}

LRESULT CALLBACK keyboardProc(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION) {
        const auto& event = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        if (!(event.flags & LLKHF_INJECTED) && event.vkCode < keysDown.size()) {
            const DWORD key = event.vkCode;
            const bool down = !(event.flags & LLKHF_UP);
            const bool chordWasHeld = chordKeysHeld();
            keysDown[key] = down;
            if (down && !isChordKey(key)) chordPending = false;
            if (down && isChordKey(key) && !chordWasHeld && chordKeysHeld()) {
                chordPending = !editingKey;
                for (DWORD other = 0; other < keysDown.size(); ++other) {
                    if (keysDown[other] && !isChordKey(other)) chordPending = false;
                }
            }
            if (!down && isChordKey(key) && chordPending && !chordKeysHeld()) {
                chordPending = false;
                // Mark Win as used so releasing it does not open the Start menu.
                INPUT mask[] = {keyboardInput(0xE8), keyboardInput(0xE8, KEYEVENTF_KEYUP)};
                SendInput(2, mask, sizeof(INPUT));
                PostMessageW(window, toggleMessage, 0, 0);
            }
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

void toggleRecording() {
    if (editingKey || state == State::processing) return;
    if (state == State::idle) {
        if (const MMRESULT result = recorder.start(window); result != MMSYSERR_NOERROR) {
            wchar_t message[MAXERRORLENGTH]{};
            waveInGetErrorTextW(result, message, MAXERRORLENGTH);
            idleStatus(L"Microphone: " + std::wstring(message));
            return;
        }
        state = State::recording;
        showStatus(L"\u25CF  Listening", RGB(156, 31, 51));
        return;
    }

    pasteTarget = foregroundFocus();
    auto wav = recorder.finish();
    if (wav.empty()) {
        idleStatus(L"No audio recorded.");
        return;
    }
    state = State::processing;
    showStatus(L"Transcribing\u2026");
    try {
        std::thread([wav = std::move(wav), key = apiKey, target = window] {
            auto result = std::make_unique<Transcript>(transcribe(key, wav));
            if (PostMessageW(target, transcriptMessage, 0, reinterpret_cast<LPARAM>(result.get())))
                result.release();
        }).detach();
    } catch (const std::exception&) {
        idleStatus(L"Could not start transcription.");
    }
}

bool writeClipboard(const std::wstring& text) {
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    auto* data = GlobalLock(memory);
    if (!data) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(data, text.c_str(), bytes);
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
    const bool expired = GetTickCount64() >= pasteDeadline;
    if (modifiersHeld() && !expired) return;
    const bool copied = writeClipboard(pendingText);
    if (!copied && !expired) return;

    KillTimer(window, pasteTimer);
    pendingText.clear();
    if (!copied) {
        idleStatus(L"Could not access the clipboard.");
        return;
    }
    if (pasteTarget.control && foregroundFocus() == pasteTarget && !modifiersHeld()) {
        INPUT paste[] = {keyboardInput(VK_CONTROL), keyboardInput('V'),
                         keyboardInput('V', KEYEVENTF_KEYUP), keyboardInput(VK_CONTROL, KEYEVENTF_KEYUP)};
        if (SendInput(4, paste, sizeof(INPUT)) == 4) {
            idleStatus(L"Done");
            return;
        }
    }
    idleStatus(L"Copied to clipboard");
}

bool addTrayIcon() {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = 1;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = trayMessage;
    icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    std::wcscpy(icon.szTip, L"WowGemini (Ctrl + Win)");
    return Shell_NotifyIconW(NIM_ADD, &icon);
}

void openTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (state == State::idle ? MF_ENABLED : MF_GRAYED),
                changeKeyCommand, L"Change Gemini API key\u2026");
    AppendMenuW(menu, MF_STRING, quitCommand, L"Quit");
    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(window);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                       cursor.x, cursor.y, 0, window, nullptr);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (command == changeKeyCommand) promptForKey();
    if (command == quitCommand) DestroyWindow(window);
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
        if (wParam == hideTimer) {
            KillTimer(hwnd, hideTimer);
            ShowWindow(hwnd, SW_HIDE);
        }
        return 0;
    case toggleMessage:
        toggleRecording();
        return 0;
    case MM_WIM_DATA: {
        const auto result = recorder.onData(reinterpret_cast<HWAVEIN>(wParam),
                                            reinterpret_cast<WAVEHDR*>(lParam));
        if (result != MMSYSERR_NOERROR) {
            recorder.finish();
            idleStatus(L"Microphone disconnected or stopped.");
        } else if (state == State::recording && !recorder.active()) {
            showStatus(L"Recording limit reached. Ctrl + Win to send.");
        }
        return 0;
    }
    case transcriptMessage: {
        std::unique_ptr<Transcript> result(reinterpret_cast<Transcript*>(lParam));
        if (!result->error.empty()) {
            idleStatus(std::move(result->error));
            return 0;
        }
        pendingText = std::move(result->text);
        pasteDeadline = GetTickCount64() + 1000;
        SetTimer(hwnd, pasteTimer, 30, nullptr);
        deliverTranscript();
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
        if (message == taskbarCreated) addTrayIcon();
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}
} // namespace

int WINAPI wWinMain(HINSTANCE appInstance, HINSTANCE, PWSTR, int) {
    HANDLE singleInstance = CreateMutexW(nullptr, FALSE, L"Local\\WowGemini.Singleton");
    if (!singleInstance) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleInstance);
        return 0;
    }
    instance = appInstance;
    SetProcessDPIAware();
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
    if (!keyboardHook || !addTrayIcon()) {
        MessageBoxW(nullptr, L"Could not start the keyboard shortcut or the tray icon.",
                    appName, MB_OK | MB_ICONERROR);
        if (window) DestroyWindow(window);
        CloseHandle(singleInstance);
        return 1;
    }
    showStatus(L"Ctrl + Win to start and stop", RGB(21, 29, 41), 3500);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    CloseHandle(singleInstance);
    return 0;
}
