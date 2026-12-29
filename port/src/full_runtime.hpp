#pragma once
struct NativeBlock;
struct RadioSource;
struct sr_output;
struct sr_state;
struct sr_info;
#include "platform/audio_sink.hpp"
#include "input_keys.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fm::native {
struct Runtime;
struct InputPacket {
    uint8_t keys[256];
    uint16_t pad;
    uint8_t left_trigger;
    uint8_t right_trigger;
    uint64_t now_ms;
    const char* text;
    size_t text_len;
    uint8_t vendor;
};
struct PlaybackInfo {
    double position;
    double duration;
    uint32_t active, playing, paused, source_index, source_count;
    uint32_t show_now, show_skip, show_lyrics, show_song_bar, lyrics_track, wheel;
    float now_seconds, now_x, now_y;
    float lyrics_x, lyrics_y, lyrics_size;
    float bar_x, bar_y, bar_w, bar_h, bar_text;
    uint32_t bar_color, lyrics_color;
    int32_t world_mode, world_share, car_share, place_share;
    uint32_t place_music, wheel_cover, double_tap, club_lights, app_source, app_yours;
    char place_keep[128];
    char station[256];
    char active_station[256];
    char source[256];
    char lyric[1024];
    char custom_logo[128];
    char custom_logo_base[128];
    uint32_t extra_count;
    uint32_t extra_hashes[90];
    char extra_names[90][64];
    char extra_logos[90][24];
    uint32_t double_tap_hash;
    uint32_t double_tap_index;
    uint32_t show_custom;
    uint32_t separate_stations;
    uint64_t extra_objects[90];
    uint32_t extra_world_modes[90];
    int32_t extra_world_shares[90];
    uint32_t extra_world_ready[90];
    uint32_t active_station_index;
};
struct MenuHeader {
    uint32_t revision;
    int32_t tab;
    uint32_t row_count;
    bool active;
    bool typing;
};
struct MenuRow {
    uint32_t kind, current, maximum, minimum, step, flags, token;
    uint64_t index;
    bool enabled;
    char section[64];
    char label[128];
    char value[256];
    char help[256];
};
struct TrackListHeader {
    int32_t station;
    int32_t current_index;
    uint32_t total;
    uint32_t flags; // bit 0 = media_app, bit 1 = stream, bit 2 = loading
};
struct TrackRow {
    int32_t index;
    float duration;
    char title[192];
    char artist[128];
};

// C ABI for the existing native adapter. The opaque Runtime keeps ownership of
// the single upstream engine, providers, model and host output contracts.
extern "C" {
void* full_runtime_create(const char* data_dir, const sr_output* output,
                          const platform::AudioOps* audio, const NativeBlock* native,
                          char* error, uint32_t error_size, uint32_t wheel_room);
void full_runtime_destroy(void*);
void full_runtime_frame(void*, const sr_state*);
void full_runtime_vehicle(void*, const RadioSource*);
void full_runtime_set_controller(void*, void* controller);
void full_runtime_pause(void*, bool paused);
int32_t full_runtime_command(void*, uint32_t);
int32_t full_runtime_info(void*, sr_info*);
int32_t full_runtime_playback(void*, PlaybackInfo*);
size_t full_runtime_artwork(void*, uint64_t revision, unsigned char*, size_t);
size_t full_runtime_artwork_rgba(void*, uint64_t revision, unsigned char*, size_t, uint32_t* width, uint32_t* height);
const char* full_runtime_station_name(void*);
void full_runtime_input(void*, const InputPacket&, uint32_t flags);
MenuHeader full_runtime_menu_header(void*);
size_t full_runtime_menu_rows(void*, MenuRow*, size_t);
void full_runtime_menu_open(void*, bool);
void full_runtime_menu_tab(void*, int tab);
void full_runtime_menu_focus(void*, unsigned pane_index);
void full_runtime_menu_row_action(void*, unsigned row, int value, uint32_t token, int command);
void full_runtime_seek(void*, int delta_ms);
size_t full_runtime_tracks(void*, TrackRow* out, size_t capacity, TrackListHeader* header);
int32_t full_runtime_jump_track(void*, int32_t station, int32_t index);
}
}
