#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct Transcript {
    std::wstring text;
    std::wstring error;
    bool noSpeech{};
};

struct TranscriptionOptions {
    std::wstring model = L"gemini-transcribe-1";
    std::wstring prompt;
    std::wstring translationLanguage;
};

Transcript transcribe(const std::wstring& key, const std::vector<std::uint8_t>& wav,
                      const TranscriptionOptions& options = {});
