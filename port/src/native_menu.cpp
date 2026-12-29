#include "native_menu.hpp"

#include <algorithm>

namespace fm::native {
MenuHost::MenuHost(MenuOptions options)
    : config_(options.root / "radio.ini", options.config_hooks),
      sources_(options.root, options.data_root, options.source_hooks, options.links_root, options.music_root),
      options_(std::move(options))
{
    setup_actions();
}

void MenuHost::setup_actions()
{
    actions_.load = [this](std::map<std::string, std::string>& values) { return config_.load_values(values); };
    actions_.save = [this](const menu::Field& field, const std::string& before, const std::string& after) {
        return config_.save_option(field, before, after);
    };
    actions_.save_batch = [this](const std::vector<menu::SettingEdit>& edits) {
        return config_.save_options(edits);
    };
    actions_.folder = [this] { return sources_.open_music_folder(); };
    actions_.add = [this] {
        const std::string copied = options_.paste ? options_.paste() : std::string{};
        if (copied.empty() && options_.paste_unavailable && options_.paste_unavailable())
            return std::string("Could not read clipboard. Install wl-clipboard or xclip, or edit youtube.txt.");
        return sources_.add_link(copied);
    };
    actions_.paste = [this] { return options_.paste ? options_.paste() : std::string{}; };
    actions_.add_link = [this](const std::string& copied, const std::string& name) {
        auto text = copied;
        if (text.empty() && options_.paste) text = options_.paste();
        if (text.empty() && options_.paste_unavailable && options_.paste_unavailable())
            return std::string("Could not read clipboard. Install wl-clipboard or xclip, or edit youtube.txt.");
        return sources_.add_link(text, name);
    };
    actions_.rename_link = [this](const std::string& url, const std::string& name) {
        return sources_.rename_link(url, name);
    };
    actions_.local_files = [this] { return sources_.local_files(); };
    actions_.prepare_local_move = [this](const std::string& path) { return sources_.prepare_local_move(path); };
    actions_.links = [this] { return sources_.links(); };
    actions_.remove = [this](const std::string& url) { return sources_.remove_link(url); };
    actions_.link_status = [this](const std::string& url) { return sources_.link_status(url); };
    actions_.retry = [this](const std::string& url) { return sources_.retry_link(url); };
    // Unknown game-audio capability is not game audio. PengVIn must report the
    // real path before game-only settings become editable.
    actions_.audio = [this] { return options_.audio ? options_.audio() : menu::AudioPath::compatibility; };
    actions_.spotify_capture_failed = [this] {
        return options_.spotify_capture_failed && options_.spotify_capture_failed();
    };
    actions_.apple_capture_failed = [this] {
        return options_.apple_capture_failed && options_.apple_capture_failed();
    };
    actions_.xbox_prompts = [this] { return options_.xbox_prompts && options_.xbox_prompts(); };
    actions_.pad_label = [this](const std::string& value, int xbox) {
        const bool xbox_names = xbox >= 0 ? xbox == 1 : options_.xbox_prompts && options_.xbox_prompts();
        return fm::pad_name(parse_pad(value), xbox_names);
    };
    actions_.stations = [this] { return options_.stations ? options_.stations() : std::vector<menu::StationInfo>{}; };
    actions_.station_groups = [this] { return options_.station_groups ? options_.station_groups() : std::vector<std::string>{}; };
    actions_.station_set = options_.station_set;
    actions_.stations_folder = options_.stations_folder;
}

Tick MenuHost::begin_tick(std::uint64_t now_ms)
{
    ++serial_;
    pane_.update(now_ms);
    return {this, serial_};
}

bool MenuHost::open(const Tick& tick)
{
    if (!valid(tick)) return false;
    editor_.reset();
    pane_.open(actions_);
    pane_.tab(0);
    return true;
}

void MenuHost::close(const Tick& tick)
{
    if (!valid(tick)) return;
    pane_.close();
    editor_.reset();
}

bool MenuHost::tab(const Tick& tick, unsigned tab)
{
    if (!valid(tick)) return false;
    pane_.tab(tab);
    return true;
}

bool MenuHost::focus(const Tick& tick, unsigned pane_index)
{
    return valid(tick) && pane_.focus_index(pane_index);
}

bool MenuHost::apply(const Tick& tick, unsigned row, int value, std::uint32_t token)
{
    return valid(tick) && pane_.apply(row, value, token);
}

bool MenuHost::command(const Tick& tick, unsigned event, unsigned row, std::uint32_t token)
{
    return valid(tick) && pane_.command(event, row, token);
}

bool MenuHost::text(const Tick& tick, std::string utf8, bool erase)
{
    return valid(tick) && pane_.input(std::move(utf8), erase);
}

bool MenuHost::recorded_key(const Tick& tick, int vk)
{
    if (!valid(tick) || vk <= 0 || vk > 255) return false;
    return pane_.input(input_key_name(vk), false, true);
}

bool MenuHost::recorded_pad(const Tick& tick, std::uint16_t buttons)
{
    if (!valid(tick)) return false;
    static const std::pair<std::uint16_t, const char*> names[] = {
        {XI_LEFT_SHOULDER, "LB"}, {XI_RIGHT_SHOULDER, "RB"}, {XI_BACK, "BACK"},
        {XI_START, "START"}, {XI_LEFT_THUMB, "LS"}, {XI_RIGHT_THUMB, "RS"},
        {XI_DPAD_UP, "UP"}, {XI_DPAD_DOWN, "DOWN"}, {XI_DPAD_LEFT, "LEFT"},
        {XI_DPAD_RIGHT, "RIGHT"}, {XI_A, "A"}, {XI_B, "B"}, {XI_X, "X"}, {XI_Y, "Y"},
    };
    std::string text;
    for (const auto& [bit, name] : names) if (buttons & bit) {
        if (!text.empty()) text += '+';
        text += name;
    }
    return pane_.input(std::move(text), false, true);
}

bool MenuHost::feed(const Tick& tick, const input::Frame& frame)
{
    return valid(tick) && editor_.feed(pane_, frame);
}

MenuSnapshot MenuHost::snapshot(const Tick& tick) const
{
    if (!valid(tick)) return {};
    MenuSnapshot result;
    result.active = pane_.active();
    result.typing = pane_.typing();
    result.recording = pane_.recording();
    const auto& items = pane_.items();
    const bool child_page = std::any_of(items.begin(), items.end(), [](const auto& row) {
        return (row.flags & menu::NativeRow::child) != 0;
    });
    const int tab = pane_.tab_index();
    const auto title = tab >= 0 && tab < static_cast<int>(std::size(menu::stock::tabs))
        ? menu::upper(std::string(menu::stock::tabs[tab].title)) : std::string{};
    result.rows.reserve(items.size());
    for (std::size_t idx = 0; idx < items.size(); ++idx) {
        const auto& row = items[idx];
        const bool child = (row.flags & menu::NativeRow::child) != 0;
        if (child != child_page || row.tab != title) continue;
        result.rows.push_back({row.id, row.tab, row.section, row.label, row.help, row.value, row.kind,
            row.current, row.maximum, row.minimum, row.step, row.enabled, row.token, row.flags, idx});
    }
    result.tab = pane_.tab_index();
    return result;
}
} // namespace fm::native
