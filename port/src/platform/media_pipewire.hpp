#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace fm::platform {

struct MediaCaptureStatus {
    bool ready = false;       // selected app is exclusively routed into the private capture sink
    bool failed = false;      // a real PipeWire/graph failure, not merely a player with no stream yet
    unsigned routed = 0;
    std::string message;
};

// A private PipeWire sink captures exactly the selected MPRIS process tree. Existing desktop routes are
// restored on suspension and destruction; a user's explicit route change suspends capture instead of
// fighting the audio policy manager.
class MediaPipeWire {
public:
    MediaPipeWire();
    ~MediaPipeWire();
    MediaPipeWire(const MediaPipeWire&) = delete;
    MediaPipeWire& operator=(const MediaPipeWire&) = delete;

    void start();             // throws std::runtime_error when the native graph cannot be opened
    MediaCaptureStatus service(uint32_t player_pid, bool active);
    size_t read(float* stereo, size_t frames);
    void discard();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fm::platform
