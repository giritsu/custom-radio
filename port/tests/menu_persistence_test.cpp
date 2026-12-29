#include "../src/config.hpp"
#include "../src/native_menu.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fm {
Config g_cfg;
RadioEngine g_engine;
}

namespace {
namespace fs = std::filesystem;
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL line " << __LINE__ << ": " #expr "\n"; ++failures; } } while (0)

struct Temp {
    fs::path path = fs::temp_directory_path() / ("custom-radio-menu-" + std::to_string(std::rand()));
    Temp() { fs::create_directories(path / "music"); }
    ~Temp() { std::error_code ignored; fs::remove_all(path, ignored); }
};

void text(const fs::path& path, const std::string& value)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
}

std::string text(const fs::path& path)
{
    std::string value;
    CHECK(fm::menu::read_file(path, value));
    return value;
}

const fm::native::SnapshotRow* row(const fm::native::MenuSnapshot& snapshot, const std::string& id)
{
    for (const auto& row : snapshot.rows) if (row.id == id) return &row;
    return nullptr;
}
unsigned row_index(const fm::native::MenuSnapshot& snapshot, const std::string& id)
{
    for (const auto& item : snapshot.rows) if (item.id == id) return static_cast<unsigned>(item.pane_index);
    return ~0u;
}
} // namespace

int main()
{
    using namespace fm;
    Temp temp;
    const auto ini = temp.path / "radio.ini";
    text(temp.path / "youtube.txt", "# test links\n");
    std::string error;
    CHECK(ensure_config_file(ini, error));
    CHECK(error.empty());
    CHECK(parse_config(default_ini()) == Config{});
    CHECK(parse_config("key_next=J\nkey_prev_source=L\nkey_skip=F7\npad_skip=L1+R3\n").key_next == 'J');
    CHECK(parse_config("key_next=J\nkey_prev_source=L\nkey_skip=F7\npad_skip=L1+R3\n").key_prev == 'L');
    CHECK(parse_config("key_skip=F7\n").key_next_track == VK_F1 + 6);
    CHECK(parse_pad("L1+R3") == (XI_LEFT_SHOULDER | XI_RIGHT_THUMB));

    {
        ConfigRepository repo(ini);
        fm::g_cfg = repo.load();
        CHECK(repo.save_option(*menu::field("station_name"), "Custom", "River").empty());
        CHECK(text(ini).find("station_name=River") != std::string::npos);
        CHECK(repo.load().station_name == "River");
        CHECK(repo.save_option(*menu::field("volume"), "90", "73").empty());
        CHECK(fm::g_engine.volume() == 73 && fm::g_cfg.volume == 73);
        const auto before = text(ini);
        CHECK(!repo.save_option(*menu::field("station_name"), "Custom", "Wrong").empty());
        CHECK(text(ini) == before);
        CHECK(repo.save_option(*menu::field("youtube_preload_mb"), "500", "700").empty());
        CHECK(repo.save_option(*menu::field("youtube_cache_mb"), "2048", "512").empty());
        CHECK(repo.load().yt_preload_mb == 512 && fm::g_cfg.yt_preload_mb == 512);

        // A preset is a saved, restart-only preview. Its bindings replace the
        // menu view, not the currently running router configuration.
        CHECK(repo.save_option(*menu::field("controls_preset"), "custom", "xbox").empty());
        CHECK(fm::g_cfg.key_pause == VK_PAUSE && fm::g_cfg.key_next == VK_NEXT);
        const auto preview = repo.load();
        CHECK(preview.key_pause == 0);
        std::map<std::string, std::string> view;
        CHECK(repo.load_values(view));
        CHECK(view["pad_wheel_next_track"] == "START");
        CHECK(!repo.save_option(*menu::field("key_pause"), "PAUSE", "J").empty());
        CHECK(repo.save_option(*menu::field("controls_preset"), "xbox", "custom").empty());
    }

    std::string paste = "Mix=https://music.youtube.com/playlist?list=PL_abc-123\n";
    fm::native::MenuOptions options;
    options.root = temp.path;
    options.audio = [] { return fm::menu::AudioPath::game; }; // explicit test fixture capability
    options.paste = [&] { return paste; };
    int link_changes = 0, file_changes = 0;
    options.source_hooks.links_changed = [&] { ++link_changes; };
    options.source_hooks.files_changed = [&] { ++file_changes; };
    fm::native::MenuHost host(options);
    auto tick = host.begin_tick(1000);
    CHECK(host.open(tick));
    auto snapshot = host.snapshot(tick);
    CHECK(snapshot.active && snapshot.tab == 0 && !snapshot.rows.empty());

    // One real operation from each root section.
    for (unsigned tab = 0; tab < 6; ++tab) {
        tick = host.begin_tick(1010 + tab);
        CHECK(host.tab(tick, tab));
        snapshot = host.snapshot(tick);
        CHECK(snapshot.tab == static_cast<int>(tab));
        const char* ids[] = {"radio_clock", "spotify", "world_genre", "song_bar", "key_pause", "music_boost"};
        auto selected = row(snapshot, ids[tab]);
        CHECK(selected != nullptr);
        if (!selected) continue;
        if (tab == 0 || tab == 1 || tab == 3) {
            CHECK(host.apply(tick, row_index(snapshot, ids[tab]), selected->kind == fm::menu::NativeRow::toggle ? 0 : 1,
                             selected->token));
        } else {
            if (tab == 5) CHECK(host.command(tick, 6, row_index(snapshot, ids[tab]), selected->token));
            else CHECK(host.apply(tick, row_index(snapshot, ids[tab]), 1, selected->token));
            if (tab >= 4) {
                tick = host.begin_tick(1100 + tab);
                const auto nested = host.snapshot(tick);
                if (!nested.rows.empty()) CHECK(host.command(tick, 7, 0, nested.rows.back().token));
            }
        }
    }

    // Tokens cannot be reused after navigation or forged by the renderer.
    tick = host.begin_tick(1200);
    CHECK(host.tab(tick, 0));
    snapshot = host.snapshot(tick);
    const auto stale_index = row_index(snapshot, "radio_clock");
    const auto stale_token = row(snapshot, "radio_clock")->token;
    CHECK(host.tab(tick, 1));
    CHECK(!host.apply(tick, stale_index, 1, stale_token));
    CHECK(!host.apply(tick, stale_index, 1, stale_token + 999));

    // Editor capture is local until Save; the exact key name comes from Config/WinVK.
    tick = host.begin_tick(1300);
    CHECK(host.tab(tick, 4));
    snapshot = host.snapshot(tick);
    auto pause = row(snapshot, "key_pause");
    CHECK(host.apply(tick, row_index(snapshot, "key_pause"), 1, pause->token));
    tick = host.begin_tick(1301);
    snapshot = host.snapshot(tick);
    auto record = row(snapshot, "record");
    CHECK(record && host.apply(tick, row_index(snapshot, "record"), 1, record->token));
    CHECK(host.snapshot(tick).recording == "key");
    fm::input::Frame capture;
    capture.now_ms = 1302;
    CHECK(!host.feed(tick, capture)); // release the key that armed the editor
    capture.keys['J'] = 0x80;
    CHECK(host.feed(tick, capture));
    CHECK(fm::g_cfg.key_pause == VK_PAUSE);
    snapshot = host.snapshot(tick);
    auto save = row(snapshot, "save");
    CHECK(save && host.apply(tick, row_index(snapshot, "save"), 1, save->token));
    CHECK(fm::g_cfg.key_pause == 'J');
    CHECK(host.config().load().key_pause == 'J');

    CHECK(host.tab(tick, 5));
    snapshot = host.snapshot(tick);
    auto meter = row(snapshot, "music_boost");
    CHECK(meter && host.command(tick, 6, row_index(snapshot, "music_boost"), meter->token));
    CHECK(host.snapshot(tick).typing);
    capture = {};
    CHECK(!host.feed(tick, capture));
    capture.text = "7.5";
    CHECK(host.feed(tick, capture));
    snapshot = host.snapshot(tick);
    save = row(snapshot, "save");
    CHECK(save && host.apply(tick, row_index(snapshot, "save"), 1, save->token));
    CHECK(fm::g_cfg.music_boost == 7.5f && host.config().load().music_boost == 7.5f);

    CHECK(host.tab(tick, 5));
    snapshot = host.snapshot(tick);
    auto pad_pause = row(snapshot, "pad_pause");
    CHECK(pad_pause && host.apply(tick, row_index(snapshot, "pad_pause"), 1, pad_pause->token));
    snapshot = host.snapshot(tick);
    record = row(snapshot, "record");
    CHECK(record && host.apply(tick, row_index(snapshot, "record"), 1, record->token));
    capture = {};
    host.feed(tick, capture);
    capture.pad = XI_A | XI_B;
    CHECK(!host.feed(tick, capture)); // collect the chord until every button is released
    capture.pad = 0;
    CHECK(host.feed(tick, capture));
    snapshot = host.snapshot(tick);
    save = row(snapshot, "save");
    CHECK(save && host.apply(tick, row_index(snapshot, "save"), 1, save->token));
    CHECK(fm::g_cfg.pad_pause == (XI_A | XI_B));

    auto owned = host.snapshot(tick);
    const std::string owned_text = owned.rows.empty() ? std::string{} : owned.rows[0].label;
    host.tab(tick, 2);
    tick = host.begin_tick(1350);
    CHECK(!host.snapshot(tick).rows.empty());
    CHECK(!owned.rows.empty() && owned.rows[0].label == owned_text);

    // Native YouTube and YouTube Music links are committed through replace_file.
    tick = host.begin_tick(1400);
    CHECK(host.tab(tick, 1));
    snapshot = host.snapshot(tick);
    auto links = row(snapshot, "links.open");
    CHECK(links && host.apply(tick, row_index(snapshot, "links.open"), 1, links->token));
    snapshot = host.snapshot(tick);
    auto add = row(snapshot, "links.add");
    CHECK(add && host.apply(tick, row_index(snapshot, "links.add"), 1, add->token));
    snapshot = host.snapshot(tick);
    CHECK(row(snapshot, "save") != nullptr);   // the add flow first asks for an optional name
    CHECK(host.text(tick, "Mix"));
    snapshot = host.snapshot(tick);
    save = row(snapshot, "save");
    CHECK(save && host.apply(tick, row_index(snapshot, "save"), 1, save->token));
    CHECK(link_changes == 1);
    CHECK(host.sources().links().size() == 1);
    CHECK(host.sources().links().front().second == "Mix");
    paste = "https://www.youtube.com/watch?v=abc-_123xyz";
    tick = host.begin_tick(1401);
    snapshot = host.snapshot(tick);
    add = row(snapshot, "links.add");
    CHECK(add && host.apply(tick, row_index(snapshot, "links.add"), 1, add->token));
    snapshot = host.snapshot(tick);
    save = row(snapshot, "save");   // empty name: add the link without one
    CHECK(save && host.apply(tick, row_index(snapshot, "save"), 1, save->token));
    CHECK(host.sources().links().size() == 2 && link_changes == 2);
    // Rename the first link from its item page.
    snapshot = host.snapshot(tick);
    auto entry = row(snapshot, "entry.0");
    CHECK(entry && host.apply(tick, row_index(snapshot, "entry.0"), 1, entry->token));
    snapshot = host.snapshot(tick);
    auto rename = row(snapshot, "links.rename");
    CHECK(rename && host.apply(tick, row_index(snapshot, "links.rename"), 1, rename->token));
    CHECK(host.text(tick, "Mix Renamed"));
    snapshot = host.snapshot(tick);
    save = row(snapshot, "save");
    CHECK(save && host.apply(tick, row_index(snapshot, "save"), 1, save->token));
    CHECK(link_changes == 3);
    CHECK(host.sources().links().front().second == "Mix Renamed");
    const auto removed = host.sources().remove_link("https://music.youtube.com/playlist?list=PL_abc-123");
    CHECK(removed.find("Link removed") != std::string::npos);
    CHECK(host.sources().links().size() == 1);

    // Local refresh and a safe reversible local-library move.
    text(temp.path / "music" / "one.wav", "wav");
    CHECK(host.sources().local_files().size() == 1);
    auto move = host.sources().prepare_local_move("one.wav");
    CHECK(static_cast<bool>(move));
    CHECK(move().empty() && file_changes == 1);
    CHECK(fs::exists(temp.path / "removed-music" / "one.wav"));

    // Provider setup preserves the secret fields in memory without putting them
    // in a rendered menu snapshot; no server URL or token is logged by this test.
    text(temp.path / "plex.txt", "server=http://127.0.0.1:32400\ntoken=private-token\ncache_mb=32\nlibrary\n");
    const auto plex = host.sources().plex();
    CHECK(plex.on() && plex.config.token == "private-token" && plex.config.cache_mb == 32);
    CHECK(plex.sources == std::vector<std::string>{"library"});
    snapshot = host.snapshot(host.begin_tick(1500));
    for (const auto& item : snapshot.rows) CHECK(item.help.find("private-token") == std::string::npos);

    if (!failures) std::puts("PASS: full config defaults/aliases/transactions, preset deferral, all native roots, YT/YTM/Plex and local source operations, token rejection, owned snapshots and exact key/pad/numeric editor saves.");
    return failures ? 1 : 0;
}
