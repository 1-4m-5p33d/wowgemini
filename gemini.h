#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct Transcript {
    std::wstring text;
    std::wstring error;
};

Transcript transcribe(const std::wstring& key, const std::vector<std::uint8_t>& wav);
