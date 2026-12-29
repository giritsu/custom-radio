#pragma once

#include "menu_ui.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace fm {
class RadioEngine;

// Complete radio.ini runtime settings. Keep member names aligned with the
// upstream integration so startup and menu commits share one configuration.
struct Config {
    bool radio_off_mode = false;
    bool wheel_mode = true;
    std::string station_name = "Custom";
    bool silence_clone = true;
    bool long_show = true;
    bool custom_text = true;
    int station_icon = -1;
    std::string custom_logo = "logo.png";
    bool mute_game_radio = true;
    bool shuffle = true;
    bool remember_position = false;
    bool double_tap_custom = true;   // double-tap D-pad Right in a vehicle: radio on and tuned to Custom (#117)
    std::string double_tap_station = "previous"; // previous or a station name/id
    int repeat_count = 1;
    bool radio_clock = true;
    int volume = 90;
    int start_station = 0;
    bool pause_unfocused = false;
    bool show_song = true;
    bool song_lines = true;
    std::string wheel_text = "{station}";
    int song_max_chars = 40;
    int key_toggle = 0, key_pause = VK_PAUSE, key_next = VK_NEXT, key_prev = VK_PRIOR;
    int key_next_track = VK_END, key_prev_track = VK_HOME;
    int key_vol_up = VK_OEM_PLUS, key_vol_down = VK_OEM_MINUS;
    std::uint16_t pad_toggle = 0;
    std::uint16_t pad_pause = 0;
    std::uint16_t pad_next_track = 0;
    std::uint16_t pad_prev_track = 0;
    std::uint16_t pad_next = 0;
    std::uint16_t pad_prev = 0;
    std::uint16_t pad_vol_up = 0, pad_vol_down = 0, pad_shuffle = 0, pad_repeat = 0;
    int scrub_step = 5;
    int key_scrub_fwd = 'O', key_scrub_back = 'U';
    int key_shuffle = 0, key_repeat = 0;
    bool song_bar = true;
    float bar_x = 0.4350f, bar_y = 0.2850f, bar_w = 0.1220f, bar_h = 0.0055f, bar_text = 0.0250f;
    float speaker_bar_x = 0.4350f, speaker_bar_y = 0.2800f;
    std::uint32_t bar_color = 0xFD8AB4FF;
    bool lyrics = false;
    float lyrics_x = 0.50f, lyrics_y = 0.94f, lyrics_size = 0.021f;
    std::uint32_t lyrics_color = 0xFFD9A0FF, lyrics_bg = 0x00000000;
    bool lyrics_shadow = true;
    bool lyrics_italic = true;
    int lyrics_weight = 400;
    bool lyrics_track = false;
    bool lyrics_note = true;
    int lyrics_title_chars = 20;
    int lyrics_artist_chars = 16;
    int lyrics_max_chars = 90;
    int lyrics_offset_ms = 0;
    std::string lyrics_font;
    bool cover_art = true;
    int wheel_cover = 1;   // song cover on the radio wheel: 0 off, 1 stations without a logo, 2 every station
    bool wheel_volume = true;
    bool show_controls = true;
    int button_names = 0;
    std::uint16_t pad_wheel_vol_up = XINPUT_GAMEPAD_Y, pad_wheel_vol_down = XINPUT_GAMEPAD_B;
    std::uint16_t pad_wheel_source = XINPUT_GAMEPAD_X;
    std::uint16_t pad_wheel_next_track = XINPUT_GAMEPAD_DPAD_UP;
    std::uint16_t pad_wheel_prev_track = XINPUT_GAMEPAD_DPAD_DOWN;
    std::uint16_t pad_wheel_pause = 0, pad_wheel_hold_next_source = 0, pad_wheel_hold_prev_source = 0;
    std::uint16_t pad_wheel_hold_repeat = XINPUT_GAMEPAD_RIGHT_THUMB;
    float pause_hold_seconds = 2.0f, repeat_hold_seconds = 2.0f, source_hold_seconds = 4.0f;
    int controls_device = 0;
    int volume_step = 5;
    int game_radio_volume = 100;
    float vol_bar_height = 0.085f;
    float vol_bar_seconds = 2.0f;
    int now_playing = 1;
    float now_playing_seconds = 4.0f, now_playing_x = 0.0165f, now_playing_y = 0.695f;
    int media_slider = 1;
    bool spotify_auto_car = false, spotify_keep_pause = false, spotify_exit_y = true;
    bool spotify_double_tap = true;
    int spotify_parked_seconds = 0;
    int spotify_door_muffle = 35;
    int spotify_dialogue_volume = 25;
    int spotify_call_volume = 15;
    int spotify_cutscene_volume = 20;
    int spotify_fade_ms = 120;
    int spotify_hold_ms = 600;
    int spotify_recovery_ms = 900;
    int speech_hold_ms = 3000;
    int ad_breaks = 0;   // % chance of a real game advert / news break after a song (#106)
    bool club_lights = true;   // club lights and dancers follow Custom's beat/parts (#146)
    bool play_outside = true;
    float outside_range = 35.0f;
    float outside_volume = 0.7f;
    bool play_from_radios = true;
    float radio_range = 15.0f;
    float radio_volume = 0.8f;
    bool spatial_sound = true;
    bool game_sound = true;
    float car_muffle = 0.5f;
    bool local_music = true;
    bool separate_stations = false;   // each source becomes its own station on the radio wheel (restart)
    bool show_custom = true;          // keep Custom on the radio wheel next to your stations
    int station_limit = 89;            // most of your stations on the wheel (0..89)
    bool youtube = true;
    bool yt_auto_download = true, yt_auto_update = true;
    int yt_cache_mb = 2048;
    int yt_preload = 0;
    int yt_preload_songs = 50, yt_preload_mb = 500;
    bool spotify = true;
    std::string spotify_player = "auto";
    bool spotify_launch = true;
    bool apple_music = false;
    std::string apple_music_player = "auto";
    bool apple_music_launch = true;
    bool tidal = true;
    bool tidal_launch = true;
    bool media_app = false;   // "Media app" source: any other MPRIS player or browser tab
    bool plex = true;
    bool subsonic = true;
    bool hide_uninstalled = true;
    bool logging = false;
    float spotify_boost = 0.0f;
    float apple_music_boost = 0.0f;
    float music_boost = 6.0f;
    bool level_songs = true;
    float level_target = -12.0f;
    bool level_album = false;
    int crossfade_ms = 0;
    int eq_preset = 0;
    std::string world_genre = "any";
    int world_share = 10;
    int car_share = -1, place_share = -1;
    bool place_music = true;         // clubs, bars and shops with fixed music can play Custom
    std::string place_keep;          // station hashes (hex) that stay in places all the same

    bool operator==(const Config&) const = default;
};

// Owned by the native runtime, never by the menu or input modules.
extern Config g_cfg;
extern RadioEngine g_engine;
extern std::atomic<bool> g_logging_enabled;

std::string trim_config(std::string value);
int parse_key(std::string value);
std::uint16_t parse_pad(std::string value);
std::string pad_name(std::uint16_t buttons, bool xbox = true);
std::string input_key_name(int vk);

Config parse_config(const std::string& text);
Config load_config(const std::filesystem::path& path);
const std::string& default_ini();
bool ensure_config_file(const std::filesystem::path& path, std::string& error);
bool add_missing_ini_keys(const std::filesystem::path& path, std::string& error);

struct ConfigHooks {
    // Provider/global systems owned by the parent can preflight and apply their
    // own live options. RadioEngine actions are always applied here directly.
    std::function<std::string(const menu::Field&, const std::string&)> preflight;
    std::function<void(const menu::Field&)> applied;
    std::function<void(int)> game_volume;
};

class ConfigRepository {
public:
    explicit ConfigRepository(std::filesystem::path path, ConfigHooks hooks = {})
        : path_(std::move(path)), hooks_(std::move(hooks)) {}

    const std::filesystem::path& path() const { return path_; }
    Config load() const;
    bool load_values(std::map<std::string, std::string>& values) const;
    std::string save_options(const std::vector<menu::SettingEdit>& edits);
    std::string save_option(const menu::Field& field, const std::string& expected,
                            const std::string& value);

private:
    std::filesystem::path path_;
    ConfigHooks hooks_;
};

// Split a settings line without treating a Windows-style drive or an arbitrary
// equals sign in a URL as syntax. Used by provider-file loaders as well.
template<class Fn>
void for_each_config_line(const std::string& text, Fn&& fn)
{
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + (end < text.size());
        if (!line.empty() && line.back() == '\r') line.pop_back();
        fn(line);
    }
}
} // namespace fm
