// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "pipewire_audio.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace radio {
struct LocalSettings {
    // source = local plays music_dir; source = spotify uses the MPRIS/PipeWire path.
    bool local{true};
    std::filesystem::path folder;
    bool shuffle{true};
    enum class Repeat { Off, All, One } repeat{Repeat::All};
    bool operator==(const LocalSettings&) const = default;
};

struct LocalResult {
    AudioStats stats;
    Track track;
    std::string status;
};

// Decodes music files through an ffmpeg child into the host's 48 kHz stereo
// stream. The worker thread drives pacing; decode runs in the child process.
// All methods are called from the desktop worker thread only.
class LocalAudio {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    LocalAudio(const AudioConfig&, sr_output, const std::atomic<bool> *emergencyMute = nullptr,
               const std::atomic<bool> *hostPaused = nullptr);
    ~LocalAudio();
    LocalAudio(const LocalAudio&) = delete;
    LocalAudio& operator=(const LocalAudio&) = delete;
    void configure(const LocalSettings&);
    void update(MixState);
    void command(uint32_t command);
    LocalResult service(bool selected, uint64_t now);
};

std::filesystem::path defaultMusicFolder();
void writeDefaultLocalConfig(const std::filesystem::path& file, const std::filesystem::path& folder);
bool readLocalConfig(const std::filesystem::path& file, const std::filesystem::path& dataDir, LocalSettings& out);
}
