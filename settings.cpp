#include "settings.h"

#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <json.hpp>

namespace {
using Json = nlohmann::json;
using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
constexpr long fileLimit = 8 * 1024 * 1024;
constexpr wchar_t settingsFile[] = L"settings.json";
constexpr wchar_t historyFile[] = L"history.json";

std::wstring dataPath(const wchar_t* name) {
    wchar_t local[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local))) return {};
    const auto directory = std::wstring(local) + L"\\WowGemini";
    if (!CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    return directory + L"\\" + name;
}

Json readJson(const wchar_t* name) {
    const auto path = dataPath(name);
    if (path.empty()) return {};
    File file(_wfopen(path.c_str(), L"rb"), std::fclose);
    if (!file || std::fseek(file.get(), 0, SEEK_END) != 0) return {};
    const auto size = std::ftell(file.get());
    if (size <= 0 || size > fileLimit || std::fseek(file.get(), 0, SEEK_SET) != 0) return {};
    std::string contents(static_cast<std::size_t>(size), '\0');
    if (std::fread(contents.data(), 1, contents.size(), file.get()) != contents.size()) return {};
    return Json::parse(contents, nullptr, false);
}

bool writeJson(const wchar_t* name, const Json& json) {
    const auto path = dataPath(name);
    if (path.empty()) return false;
    const auto contents = json.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (contents.size() > fileLimit) return false;
    const auto temp = path + L".tmp";
    File file(_wfopen(temp.c_str(), L"wb"), std::fclose);
    if (!file) return false;
    const auto size = std::fwrite(contents.data(), 1, contents.size(), file.get());
    const int closed = std::fclose(file.release());
    if (size == contents.size() && closed == 0 &&
        MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temp.c_str());
    return false;
}
} // namespace

std::string toUtf8(const std::wstring& text) {
    const auto size = static_cast<int>(text.size());
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), size, nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0');
    if (length > 0)
        WideCharToMultiByte(CP_UTF8, 0, text.data(), size, result.data(), length, nullptr, nullptr);
    return result;
}

std::wstring toUtf16(const std::string& text) {
    const auto size = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    std::wstring result(length, L'\0');
    if (length > 0)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), length);
    return result;
}

Settings loadSettings() {
    try {
        Settings settings;
        const auto json = readJson(settingsFile);
        if (!json.is_object()) return settings;
        settings.microphone = toUtf16(json.value("microphone", ""));
        settings.model = toUtf16(json.value("model", "gemini-transcribe-1"));
        settings.prompt = toUtf16(json.value("prompt", ""));
        settings.language = toUtf16(json.value("language", "English"));
        const auto primary = parseShortcut(toUtf16(json.value("primary", "Ctrl+Win")));
        const auto handsFree = parseShortcut(toUtf16(json.value("hands_free", "Ctrl+Win+Space")));
        const auto translation = parseShortcut(toUtf16(json.value("translation", "Ctrl+Win+T")));
        if (primary.modifiers && handsFree.key && translation.key &&
            primary != handsFree && primary != translation && handsFree != translation) {
            settings.primary = primary;
            settings.handsFree = handsFree;
            settings.translation = translation;
        }
        settings.hold = json.value("hold", false);
        settings.live = json.value("live", false);
        settings.retentionDays = std::clamp(json.value("retention_days", 0), 0, 90);
        return settings;
    } catch (const Json::exception&) {
        return {};
    }
}

bool saveSettings(const Settings& settings) {
    return writeJson(settingsFile, {
        {"microphone", toUtf8(settings.microphone)}, {"model", toUtf8(settings.model)},
        {"prompt", toUtf8(settings.prompt)}, {"language", toUtf8(settings.language)},
        {"primary", toUtf8(shortcutLabel(settings.primary))}, {"hold", settings.hold},
        {"hands_free", toUtf8(shortcutLabel(settings.handsFree))},
        {"translation", toUtf8(shortcutLabel(settings.translation))},
        {"live", settings.live}, {"retention_days", settings.retentionDays}
    });
}

std::vector<HistoryEntry> loadHistory(int retentionDays) {
    std::vector<HistoryEntry> entries;
    if (!retentionDays) return entries;
    const auto json = readJson(historyFile);
    if (!json.is_array()) return entries;
    const auto cutoff = std::time(nullptr) - retentionDays * 86400;
    for (const auto& row : json) {
        try {
            const auto timestamp = row.at("time").get<std::time_t>();
            if (timestamp >= cutoff) {
                entries.push_back({timestamp, row.at("seconds").get<double>(),
                                   row.value("translated", false), toUtf16(row.at("text"))});
            }
        } catch (const Json::exception&) {
            continue;
        }
    }
    if (entries.size() != json.size()) saveHistory(entries);
    return entries;
}

bool saveHistory(const std::vector<HistoryEntry>& entries) {
    if (entries.empty()) {
        const auto path = dataPath(historyFile);
        return !path.empty() && (DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND);
    }
    auto json = Json::array();
    for (const auto& row : entries) {
        json.push_back({{"time", row.timestamp}, {"seconds", row.duration},
                        {"translated", row.translated}, {"text", toUtf8(row.text)}});
    }
    return writeJson(historyFile, json);
}

bool addHistory(const Settings& settings, HistoryEntry entry) {
    if (!settings.retentionDays) return true;
    auto entries = loadHistory(settings.retentionDays);
    entries.insert(entries.begin(), std::move(entry));
    if (entries.size() > 250) entries.resize(250);
    return saveHistory(entries);
}
