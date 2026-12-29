#pragma once

#include "config.hpp"
#include "menu_native.hpp"
#include "native_sources.hpp"
#include "menu_native_input.inc"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fm::native {
struct SnapshotRow {
    std::string id, tab, section, label, help, value;
    menu::NativeRow::Kind kind = menu::NativeRow::action;
    int current = 0, maximum = 1, minimum = 0, step = 1;
    bool enabled = false;
    std::uint32_t token = 0;
    unsigned flags = 0;
    std::size_t pane_index = 0;
};

// A deep value snapshot: no pointer or string_view references NativePane.
struct MenuSnapshot {
    bool active = false, typing = false;
    std::string recording;
    int tab = -1;
    std::vector<SnapshotRow> rows;
};

class MenuHost;
struct Tick {
    // A token is valid only for the begin_tick call that issued it. Snapshot,
    // drawing and menu commands therefore cannot accidentally cross worker threads.
    MenuHost* host = nullptr;
    std::uint64_t serial = 0;
};

struct MenuOptions {
    std::filesystem::path root;
    std::filesystem::path data_root;
    std::filesystem::path links_root;
    std::filesystem::path music_root;
    ConfigHooks config_hooks;
    SourceHooks source_hooks;
    std::function<std::string()> paste;
    std::function<bool()> paste_unavailable;
    std::function<menu::AudioPath()> audio;
    std::function<bool()> spotify_capture_failed, apple_capture_failed, xbox_prompts;
    std::function<std::vector<menu::StationInfo>()> stations;
    std::function<std::vector<std::string>()> station_groups;
    std::function<std::string(const std::string &, const std::string &, const std::string &)> station_set;
    std::function<std::string()> stations_folder;
};

class MenuHost {
public:
    explicit MenuHost(MenuOptions options);

    Tick begin_tick(std::uint64_t now_ms);
    bool open(const Tick&);
    void close(const Tick&);
    bool tab(const Tick&, unsigned tab);
    bool focus(const Tick&, unsigned pane_index);
    bool apply(const Tick&, unsigned row, int value, std::uint32_t token);
    bool command(const Tick&, unsigned event, unsigned row, std::uint32_t token);
    bool text(const Tick&, std::string utf8, bool erase = false);
    bool recorded_key(const Tick&, int vk);
    bool recorded_pad(const Tick&, std::uint16_t buttons);
    bool feed(const Tick&, const input::Frame& frame);
    MenuSnapshot snapshot(const Tick&) const;

    ConfigRepository& config() { return config_; }
    Sources& sources() { return sources_; }

private:
    bool valid(const Tick& tick) const { return tick.host == this && tick.serial == serial_; }
    void setup_actions();

    ConfigRepository config_;
    Sources sources_;
    MenuOptions options_;
    menu::NativePane pane_;
    menu::Actions actions_;
    std::uint64_t serial_ = 0;
    menu::NativeEditorInput editor_;
};
} // namespace fm::native
