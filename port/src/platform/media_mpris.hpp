#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct DBusConnection;

namespace fm::platform {

struct MediaTrack {
    std::string title, artist, album, status, id, artwork, url;
    int64_t length_us = 0, position_us = 0;
    bool control = false, next = false, previous = false, play = false, pause = false, seek = false;
    bool has_shuffle = false, shuffle = false;
    bool has_volume = false;
    double volume = 1.0;
};

// One controller thread owns a connection. Calls have short D-Bus timeouts so closing a player cannot
// strand the radio service thread indefinitely.
class MediaMpris {
public:
    MediaMpris();
    ~MediaMpris();
    MediaMpris(const MediaMpris&) = delete;
    MediaMpris& operator=(const MediaMpris&) = delete;

    std::vector<std::string> players();
    MediaTrack read(const std::string& player);
    bool command(const std::string& player, const std::string& method);
    bool seek_to(const std::string& player, const MediaTrack& track, int64_t position_us);
    bool set_shuffle(const std::string& player, bool on);
    bool set_volume(const std::string& player, double volume);
    uint32_t pid(const std::string& player);

private:
    DBusConnection* bus_ = nullptr;
};

// 0 = unrelated, 1 = native desktop application, 2 = positively identified target web player.
// Browser sessions without target-specific URL/artwork evidence are deliberately not claimed.
int media_player_kind(int target, const std::string& bus_name, const MediaTrack& track);
bool media_launch_app(int target, std::string& error);
bool media_app_installed(int target);
std::string media_target_name(int target);
void media_publish_selected_pid(int target, uint32_t pid);
uint32_t media_selected_pid(int target);

} // namespace fm::platform
