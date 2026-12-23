#include "gemini.h"

#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <array>
#include <memory>
#include <stdexcept>
#include <json.hpp>

namespace {
using Json = nlohmann::json;

struct CloseInternetHandle {
    void operator()(HINTERNET handle) const { WinHttpCloseHandle(handle); }
};
using InternetHandle = std::unique_ptr<void, CloseInternetHandle>;

std::wstring utf16(const std::string& text) {
    const auto size = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    std::wstring result(length, L'\0');
    if (length > 0)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), length);
    return result;
}

std::string requestBody(const std::vector<std::uint8_t>& wav) {
    DWORD length = 0;
    const auto size = static_cast<DWORD>(wav.size());
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(wav.data(), size, flags, nullptr, &length))
        throw std::runtime_error("Could not encode audio");
    std::string encoded(length, '\0');
    if (!CryptBinaryToStringA(wav.data(), size, flags, encoded.data(), &length))
        throw std::runtime_error("Could not encode audio");
    encoded.resize(length);
    const Json audio = {{"type", "audio"}, {"mime_type", "audio/wav"}, {"data", std::move(encoded)}};
    return Json{{"model", "gemini-transcribe-1"},
                {"input", Json::array({audio})},
                {"store", false}}.dump();
}

Transcript readTranscript(const std::string& response) {
    const auto interaction = Json::parse(response);
    if (interaction.value("status", "") != "completed")
        return {{}, L"Gemini did not complete the transcription."};

    std::string text;
    for (const auto& step : interaction.at("steps")) {
        if (step.value("type", "") != "model_output") continue;
        for (const auto& part : step.at("content")) {
            if (part.value("type", "") == "text") text += part.value("text", "");
        }
    }
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {{}, L"No speech was transcribed."};
    const auto end = text.find_last_not_of(" \t\r\n");
    auto wide = utf16(text.substr(start, end - start + 1));
    if (wide.empty() || wide.find(L'\0') != std::wstring::npos)
        return {{}, L"Gemini returned invalid text."};
    return {std::move(wide), {}};
}

std::wstring networkError() {
    const auto error = GetLastError();
    if (error == ERROR_WINHTTP_TIMEOUT) return L"The connection to Gemini timed out.";
    return L"Could not reach Gemini (Windows error " + std::to_wstring(error) + L").";
}

std::wstring httpError(DWORD status) {
    switch (status) {
    case 400: return L"Gemini rejected the request. Check your API key in the tray menu.";
    case 401:
    case 403: return L"Gemini denied access. Check your API key in the tray menu.";
    case 404: return L"The Gemini transcription model is unavailable for this key.";
    case 429: return L"Gemini rate or quota limit reached.";
    default: return L"Gemini returned HTTP " + std::to_wstring(status) + L".";
    }
}
} // namespace

Transcript transcribe(const std::wstring& key, const std::vector<std::uint8_t>& wav) {
    try {
        InternetHandle session(WinHttpOpen(L"WowGemini/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session) return {{}, networkError()};
        WinHttpSetTimeouts(session.get(), 10'000, 10'000, 60'000, 90'000);
        InternetHandle connection(WinHttpConnect(session.get(), L"generativelanguage.googleapis.com",
                                                 INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection) return {{}, networkError()};
        InternetHandle request(WinHttpOpenRequest(connection.get(), L"POST", L"/v1beta/interactions",
                                                 nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
        if (!request) return {{}, networkError()};
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)))
            return {{}, networkError()};

        const std::wstring headers = L"Content-Type: application/json\r\nx-goog-api-key: " + key;
        auto body = requestBody(wav);
        const auto size = static_cast<DWORD>(body.size());
        const bool sent = WinHttpSendRequest(request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                                             body.data(), size, size, 0);
        if (!sent || !WinHttpReceiveResponse(request.get(), nullptr)) return {{}, networkError()};

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX))
            return {{}, networkError()};
        if (status != 200) return {{}, httpError(status)};

        std::array<char, 8192> buffer{};
        std::string response;
        for (;;) {
            DWORD bytesRead = 0;
            if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead))
                return {{}, networkError()};
            if (!bytesRead) break;
            response.append(buffer.data(), bytesRead);
            if (response.size() > 2 * 1024 * 1024) return {{}, L"Gemini's response was too large."};
        }
        return readTranscript(response);
    } catch (const std::runtime_error&) {
        return {{}, L"Could not encode the recording."};
    } catch (const std::exception&) {
        return {{}, L"Could not read Gemini's response."};
    }
}
