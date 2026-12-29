#include "native_sources.hpp"

#include "config.hpp"
#include "platform/base.hpp"
#include "youtube.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <system_error>

namespace fm::native {
namespace fs = std::filesystem;
namespace {
std::string lower(std::string text)
{
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string clean_link_name(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c < 32 || c == 127) continue;
        out += static_cast<char>(c);
    }
    const auto first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    const auto last = out.find_last_not_of(' ');
    out = out.substr(first, last - first + 1);
    while (!out.empty() && out.back() == '=') {
        out.pop_back();
        while (!out.empty() && out.back() == ' ') out.pop_back();
    }
    if (out.size() > 128) {
        size_t end = 128;
        while (end > 0 && end < out.size() && (static_cast<unsigned char>(out[end]) & 0xc0) == 0x80) --end;
        out.resize(end);
        while (!out.empty() && out.back() == ' ') out.pop_back();
    }
    return out;
}

// Rewrite the one youtube.txt line for this URL to carry (or clear) its name.
std::string rewrite_link_name(const std::string& text, const std::string& key, const std::string& name)
{
    std::string out;
    size_t pos = 0;
    if (text.rfind("\xef\xbb\xbf", 0) == 0) {
        out += "\xef\xbb\xbf";
        pos = 3;
    }
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        const size_t end = nl == std::string::npos ? text.size() : nl;
        std::string line = text.substr(pos, end - pos);
        std::string content = line;
        const bool cr = !content.empty() && content.back() == '\r';
        if (cr) content.pop_back();
        const std::string found = menu::link_url(content);
        if (!found.empty() && youtube_key(found) == key) {
            const size_t h = content.find(found);
            if (h == std::string::npos) {
                out += line;
            } else {
                const std::string prefix = content.substr(0, h);
                const auto ws = prefix.find_first_not_of(" \t");
                const std::string indent = ws == std::string::npos ? std::string{} : prefix.substr(0, ws);
                const std::string suffix = content.substr(h + found.size());
                out += indent;
                if (!name.empty()) out += name + " = ";
                out += found;
                out += suffix;
                if (cr) out += '\r';
            }
        } else {
            out += line;
        }
        if (nl == std::string::npos) break;
        out += '\n';
        pos = nl + 1;
    }
    return out;
}
} // namespace

std::string youtube_key(const std::string& url)
{
    const auto identity = menu::youtube_identity(url);
    return identity.empty() ? url : identity;
}

bool playable_music_name(const fs::path& path)
{
    auto extension = lower(path.extension().string());
    static const std::set<std::string> allowed = {
        ".mp3", ".flac", ".wav", ".ogg", ".mp4", ".m4a", ".aac", ".wma"
    };
    return path.has_filename() && allowed.count(extension) != 0;
}

Sources::Sources(fs::path root, fs::path data_root, SourceHooks hooks, fs::path links_root, fs::path music_root)
    : root_(std::move(root)), data_root_(data_root.empty() ? root_ : std::move(data_root)),
      links_root_(links_root.empty() ? data_root_ : std::move(links_root)),
      music_root_(music_root.empty() ? root_ : std::move(music_root)),
      hooks_(std::move(hooks)) {}

std::vector<fm::Station> Sources::load_links(bool* loaded) const
{
    std::vector<fm::Station> result;
    std::string text;
    const bool ok = menu::read_file(links_path(), text);
    if (loaded) *loaded = ok;
    if (!ok) return result;
    std::set<std::string> seen;
    for_each_config_line(text, [&](const std::string& raw) {
        const auto line = trim_config(raw);
        if (line.empty() || line.front() == '#' || line.front() == ';') return;
        const size_t h = line.find("http");
        if (h == std::string::npos) return;
        const auto url = menu::link_url(line.substr(h));
        if (url.empty() || !seen.insert(youtube_key(url)).second) return;
        std::string name = h ? trim_config(line.substr(0, h)) : std::string{};
        if (!name.empty() && name.back() == '=') name = trim_config(name.substr(0, name.size() - 1));
        fm::Station station;
        station.name = platform::widen(name);
        station.url = url;
        station.youtube = true;
        result.push_back(std::move(station));
    });
    return result;
}

std::vector<std::pair<std::string, std::string>> Sources::links() const
{
    std::vector<std::pair<std::string, std::string>> result;
    for (const auto& station : load_links()) {
        auto label = platform::narrow(station.name);
        if (label.empty()) label = station.url;
        result.emplace_back(station.url, std::move(label));
    }
    return result;
}

std::string Sources::add_link(const std::string& copied, const std::string& name)
{
    const auto url = menu::link_url(copied);
    if (url.size() > 2048 || menu::youtube_identity(url).empty())
        return "Copy a YouTube, YouTube Music or SoundCloud link first.";
    std::string before, error;
    if (!menu::read_file(links_path(), before)) return "Could not load your YouTube links.";
    if (menu::without_link(before, url) != before) return "That link is already saved.";
    if (hooks_.can_add_source && !hooks_.can_add_source())
        return "Source limit reached. Remove an unused source, restart the game and add the link again.";
    std::string next = before;
    const char* eol = before.find('\n') == std::string::npos || before.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    if (!next.empty() && next.back() != '\n') next += eol;
    const auto clean = clean_link_name(name);
    if (!clean.empty()) next += clean + " = ";
    next += url + eol;
    if (!menu::replace_file(links_path(), before, next, error)) return error;
    if (hooks_.links_changed) hooks_.links_changed();
    return "Link added. Checking it now.";
}

std::string Sources::rename_link(const std::string& url, const std::string& name)
{
    const auto normalized = menu::link_url(url);
    if (normalized.empty()) return "This entry can be edited directly in youtube.txt.";
    std::string before, error;
    if (!menu::read_file(links_path(), before)) return "Could not load your YouTube links.";
    const auto key = youtube_key(normalized);
    const auto clean = clean_link_name(name);
    const auto next = rewrite_link_name(before, key, clean);
    if (next == before) return "This link has changed or was removed. Refresh the list.";
    if (!menu::replace_file(links_path(), before, next, error)) return error;
    if (hooks_.links_changed) hooks_.links_changed();
    return clean.empty() ? "Link name cleared." : "Link name saved.";
}

std::string Sources::remove_link(const std::string& url)
{
    std::string before, error;
    if (!menu::read_file(links_path(), before)) return "Could not load your YouTube links.";
    const auto normalized = menu::link_url(url);
    if (normalized.empty()) return "This entry can be edited directly in youtube.txt.";
    auto next = menu::without_link(before, normalized);
    if (next == before) return "This link has changed or was removed. Refresh the list.";
    if (!menu::replace_file(links_path(), before, next, error)) return error;
    if (hooks_.links_changed) hooks_.links_changed();
    return "Link removed. Downloaded music was kept.";
}

std::string Sources::retry_link(const std::string& url)
{
    if (link_status(url) != "Failed") return "Only failed links need to be retried.";
    bool loaded = false;
    const auto list = load_links(&loaded);
    if (!loaded) return "Could not load your YouTube links.";
    const auto key = youtube_key(url);
    const auto found = std::find_if(list.begin(), list.end(), [&](const fm::Station& station) {
        return youtube_key(station.url) == key;
    });
    if (found == list.end()) return "This link is no longer in your list.";
    if (hooks_.retry_link) return hooks_.retry_link(*found);
    if (!yt_started()) return "The YouTube downloader is not running.";
    yt_add(found->url, [](std::vector<YtTrack>, std::string) {}, true);
    return "Checking the link again.";
}

std::string Sources::link_status(const std::string& url) const
{
    return hooks_.link_status ? hooks_.link_status(url) : std::string{};
}

std::vector<std::pair<std::string, std::string>> Sources::local_files() const
{
    std::vector<fs::path> files;
    std::error_code ec;
    fs::recursive_directory_iterator it(music_path(), fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec) || ec || !playable_music_name(it->path())) {
            ec.clear();
            continue;
        }
        files.push_back(it->path());
    }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        return a.generic_u8string() < b.generic_u8string();
    });
    std::vector<std::pair<std::string, std::string>> result;
    result.reserve(files.size());
    for (const auto& file : files) {
        auto key = fs::relative(file, music_path(), ec);
        if (ec) { ec.clear(); continue; }
        result.emplace_back(key.generic_string(), file.filename().string());
    }
    return result;
}

menu::LocalMove Sources::prepare_local_move(const std::string& relative)
{
    if (relative.empty() || relative.find('\0') != std::string::npos) return {};
    const fs::path key(relative);
    if (key.is_absolute() || key.has_root_name()) return {};
    int components = 0;
    for (const auto& part : key) {
        if (part.empty() || part == "." || part == ".." || ++components > 7) return {};
    }
    if (!playable_music_name(key)) return {};
    std::error_code ec;
    const auto root = fs::weakly_canonical(music_path(), ec);
    const auto original = fs::weakly_canonical(music_path() / key, ec);
    if (ec || original.native().starts_with(root.native() + fs::path::preferred_separator) == false ||
        !fs::is_regular_file(original, ec) || fs::is_symlink(music_path() / key, ec) || ec) return {};
    const auto size = fs::file_size(original, ec);
    const auto modified = fs::last_write_time(original, ec);
    if (ec) return {};
    auto hooks = hooks_;
    auto root_copy = root_;
    return [root = std::move(root_copy), key, original, size, modified, hooks = std::move(hooks)]() mutable -> std::string {
        std::error_code ec;
        if (!fs::is_regular_file(original, ec) || fs::file_size(original, ec) != size ||
            fs::last_write_time(original, ec) != modified || ec)
            return "This song changed after selection. Nothing was moved.";
        auto relative = key;
        auto destination = root / "removed-music" / relative;
        if (fs::exists(destination, ec)) {
            static std::atomic<unsigned> sequence{0};
            destination = root / "removed-music" /
                (std::to_string(platform::ticks()) + "-" + std::to_string(sequence++) ) / relative;
        }
        fs::create_directories(destination.parent_path(), ec);
        if (ec || fs::exists(destination, ec)) return "Could not prepare the removed-music folder.";
        // Recheck bytes and timestamp immediately before the same-filesystem rename.
        if (fs::file_size(original, ec) != size || fs::last_write_time(original, ec) != modified || ec)
            return "This song changed after selection. Nothing was moved.";
        fs::rename(original, destination, ec);
        if (ec) return "Could not move the song into removed-music. The file was left in place.";
        if (hooks.files_changed) hooks.files_changed();
        return {};
    };
}

std::string Sources::open_music_folder() const
{
    std::error_code ec;
    if (!fs::is_directory(music_path(), ec) || ec) return "Music folder not found.";
    if (hooks_.open_music_folder) return hooks_.open_music_folder(music_path());
    // No shell/VISE call is made by the model. The host can display this path.
    return "Music folder: " + music_path().string();
}

PlexSetup Sources::load_plex(const fs::path& path)
{
    PlexSetup setup;
    std::string text;
    if (!menu::read_file(path, text)) return setup;
    for_each_config_line(text, [&](const std::string& raw) {
        const auto line = trim_config(raw);
        if (line.empty() || line.front() == '#' || line.front() == ';') return;
        const size_t eq = line.find('=');
        auto key = eq == std::string::npos ? std::string{} : lower(trim_config(line.substr(0, eq)));
        const auto value = eq == std::string::npos ? std::string{} : trim_config(line.substr(eq + 1));
        if (key == "server") setup.config.server = value;
        else if (key == "token") setup.config.token = value;
        else if (key == "cache_mb") setup.config.cache_mb = std::atoi(value.c_str());
        else if (std::find(setup.sources.begin(), setup.sources.end(), line) == setup.sources.end())
            setup.sources.push_back(line);
    });
    if (setup.sources.empty()) setup.sources.push_back("*");
    return setup;
}

PlexSetup Sources::plex() const
{
    auto setup = load_plex(root_ / "plex.txt");
    setup.config.dir = platform::path_text(data_root_);
    return setup;
}

SubsonicConfig Sources::load_subsonic() const
{
    std::string text;
    auto config = menu::read_file(root_ / "subsonic.ini", text)
        ? fm::subsonic_parse(text) : SubsonicConfig{};
    config.dir = platform::path_text(data_root_);
    return config;
}
} // namespace fm::native
