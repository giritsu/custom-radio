#pragma once

#include "menu_ui.hpp"
#include "plex.hpp"
#include "subsonic.hpp"
#include "radio_engine.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace fm::native {
struct PlexSetup {
    PlexConfig config;
    std::vector<std::string> sources;
    bool on() const { return !config.server.empty() && !config.token.empty(); }
};

// File-backed source management only. Provider threads and engine source slots
// remain owned by the parent runtime; hooks reconcile them after each commit.
struct SourceHooks {
    std::function<bool()> can_add_source;
    std::function<void()> links_changed;
    std::function<void()> files_changed;
    std::function<std::string(const std::string&)> link_status;
    std::function<std::string(const fm::Station&)> retry_link;
    std::function<std::string(const std::filesystem::path&)> open_music_folder;
};

class Sources {
public:
    Sources(std::filesystem::path root, std::filesystem::path data_root = {}, SourceHooks hooks = {},
            std::filesystem::path links_root = {}, std::filesystem::path music_root = {});

    const std::filesystem::path& root() const { return root_; }
    const std::filesystem::path& data_root() const { return data_root_; }
    const std::filesystem::path& links_root() const { return links_root_; }
    const std::filesystem::path& music_root() const { return music_root_; }
    std::filesystem::path links_path() const { return links_root_ / "youtube.txt"; }
    std::filesystem::path music_path() const { return music_root_ / "music"; }

    std::vector<fm::Station> load_links(bool* loaded = nullptr) const;
    std::vector<std::pair<std::string, std::string>> links() const;
    std::string add_link(const std::string& copied, const std::string& name = {});
    std::string rename_link(const std::string& url, const std::string& name);
    std::string remove_link(const std::string& url);
    std::string retry_link(const std::string& url);
    std::string link_status(const std::string& url) const;

    std::vector<std::pair<std::string, std::string>> local_files() const;
    menu::LocalMove prepare_local_move(const std::string& relative);
    std::string open_music_folder() const;

    static PlexSetup load_plex(const std::filesystem::path& path);
    SubsonicConfig load_subsonic() const;
    PlexSetup plex() const;

private:
    std::filesystem::path root_, data_root_, links_root_, music_root_;
    SourceHooks hooks_;
};

bool playable_music_name(const std::filesystem::path& path);
std::string youtube_key(const std::string& url);
} // namespace fm::native
