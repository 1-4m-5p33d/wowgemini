#pragma once

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

class Recorder {
public:
    ~Recorder() { close(); }

    MMRESULT start(HWND window, const std::wstring& microphone = {}) {
        wav_.assign(sizeof(WavHeader), 0);
        window_ = window;
        next_ = 0;
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, sampleRate, bytesPerSecond, 2, 16, 0};
        MMRESULT result = waveInOpen(&device_, microphoneId(microphone), &format,
                                     reinterpret_cast<DWORD_PTR>(window), 0, CALLBACK_WINDOW);
        if (result != MMSYSERR_NOERROR) return result;

        for (auto& buffer : buffers_) buffer.header = {};
        for (auto& buffer : buffers_) {
            buffer.header.lpData = buffer.samples.data();
            buffer.header.dwBufferLength = static_cast<DWORD>(buffer.samples.size());
            result = waveInPrepareHeader(device_, &buffer.header, sizeof(WAVEHDR));
            if (result != MMSYSERR_NOERROR) break;
            result = waveInAddBuffer(device_, &buffer.header, sizeof(WAVEHDR));
            if (result != MMSYSERR_NOERROR) break;
        }
        if (result == MMSYSERR_NOERROR) result = waveInStart(device_);
        if (result != MMSYSERR_NOERROR) close();
        return result;
    }

    bool active() const { return device_ != nullptr; }

    std::size_t audioBytes() const {
        return wav_.empty() ? 0 : wav_.size() - sizeof(WavHeader);
    }

    static double duration(std::size_t wavBytes) {
        return wavBytes > sizeof(WavHeader) ? (wavBytes - sizeof(WavHeader)) / double(bytesPerSecond) : 0;
    }

    static std::vector<std::wstring> microphones() {
        std::vector<std::wstring> names;
        for (UINT id = 0; id < waveInGetNumDevs(); ++id) {
            WAVEINCAPSW device{};
            if (waveInGetDevCapsW(id, &device, sizeof(device)) == MMSYSERR_NOERROR)
                names.emplace_back(device.szPname);
        }
        return names;
    }

    MMRESULT onData(HWAVEIN device, WAVEHDR* header) {
        if (!device_ || device != device_ || header != &buffers_[next_].header)
            return MMSYSERR_NOERROR;

        append(*header);
        next_ = (next_ + 1) % buffers_.size();
        header->dwBytesRecorded = 0;
        if (wav_.size() == sizeof(WavHeader) + maxAudioBytes) {
            close();
            return MMSYSERR_NOERROR;
        }
        return waveInAddBuffer(device_, header, sizeof(WAVEHDR));
    }

    std::vector<std::uint8_t> finish() {
        close();
        return takeChunk();
    }

    std::vector<std::uint8_t> takeChunk() {
        if (wav_.size() <= sizeof(WavHeader)) return {};
        WavHeader header;
        header.dataSize = static_cast<std::uint32_t>(wav_.size() - sizeof(header));
        header.riffSize = header.dataSize + sizeof(header) - 8;
        std::memcpy(wav_.data(), &header, sizeof(header));
        auto chunk = std::exchange(wav_, {});
        if (device_) wav_.resize(sizeof(WavHeader));
        return chunk;
    }

private:
    static constexpr std::uint32_t sampleRate = 16'000;
    static constexpr std::uint32_t bytesPerSecond = sampleRate * 2;
    static constexpr std::size_t maxAudioBytes = bytesPerSecond * 60 * 5;

    static UINT microphoneId(const std::wstring& name) {
        if (!name.empty()) {
            for (UINT id = 0; id < waveInGetNumDevs(); ++id) {
                WAVEINCAPSW device{};
                if (waveInGetDevCapsW(id, &device, sizeof(device)) == MMSYSERR_NOERROR &&
                    name == device.szPname) return id;
            }
        }
        return WAVE_MAPPER;
    }

    struct WavHeader {
        char riff[4] = {'R', 'I', 'F', 'F'};
        std::uint32_t riffSize{};
        char waveFormat[8] = {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '};
        std::uint32_t formatSize = 16;
        std::uint16_t encoding = WAVE_FORMAT_PCM;
        std::uint16_t channels = 1;
        std::uint32_t rate = sampleRate;
        std::uint32_t byteRate = bytesPerSecond;
        std::uint16_t blockAlign = 2;
        std::uint16_t bitsPerSample = 16;
        char data[4] = {'d', 'a', 't', 'a'};
        std::uint32_t dataSize{};
    };
    static_assert(sizeof(WavHeader) == 44);

    struct Buffer {
        WAVEHDR header{};
        std::array<char, bytesPerSecond / 10> samples{};
    };

    void append(const WAVEHDR& header) {
        const auto remaining = sizeof(WavHeader) + maxAudioBytes - wav_.size();
        const auto bytes = std::min(remaining, static_cast<std::size_t>(header.dwBytesRecorded));
        wav_.insert(wav_.end(), header.lpData, header.lpData + (bytes & ~std::size_t{1}));
    }

    void close() {
        if (!device_) return;
        waveInStop(device_);
        waveInReset(device_);
        // Reset returns queued buffers. Read the final partial buffer in capture order.
        for (std::size_t i = 0; i < buffers_.size(); ++i) {
            auto& header = buffers_[(next_ + i) % buffers_.size()].header;
            if (header.dwFlags & WHDR_DONE) append(header);
            if (header.dwFlags & WHDR_PREPARED)
                waveInUnprepareHeader(device_, &header, sizeof(WAVEHDR));
        }
        waveInClose(device_);
        device_ = nullptr;
        // Window messages for the returned buffers can still be queued after the reset.
        MSG message{};
        while (PeekMessageW(&message, window_, MM_WIM_DATA, MM_WIM_DATA, PM_REMOVE)) {}
    }

    HWND window_{};
    HWAVEIN device_{};
    std::array<Buffer, 4> buffers_{};
    std::size_t next_{};
    std::vector<std::uint8_t> wav_;
};
