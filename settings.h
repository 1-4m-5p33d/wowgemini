#pragma once

#include "shortcuts.h"

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

struct Settings {
    std::wstring microphone;
    std::wstring model = L"gemini-transcribe-1";
    std::wstring prompt;
    std::wstring language = L"English";
    Shortcut primary{ctrl | win, 0};
    Shortcut handsFree{ctrl | win, VK_SPACE};
    Shortcut translation{ctrl | win, 'T'};
    bool hold{};
    bool live{};
    int retentionDays{};
};

struct HistoryEntry {
    std::time_t timestamp;
    double duration;
    bool translated;
    std::wstring text;
};

std::string toUtf8(const std::wstring& text);
std::wstring toUtf16(const std::string& text);
Settings loadSettings();
bool saveSettings(const Settings& settings);
std::vector<HistoryEntry> loadHistory(int retentionDays);
bool saveHistory(const std::vector<HistoryEntry>& entries);
bool addHistory(const Settings& settings, HistoryEntry entry);
