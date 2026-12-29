// station.ini / group.ini helpers for the stations folder (#128).
// Header-only so the port's runtime can scan and edit stations without another build unit.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fm::stations {

inline std::string trim(std::string s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

inline std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string normalize_source(const std::string& s)
{
    std::string out;
    for (char c : s) if (c != ' ' && c != '\t') out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline std::map<std::string, std::string> read_ini(const std::filesystem::path& file)
{
    std::map<std::string, std::string> out;
    std::ifstream in(file, std::ios::binary);
    if (!in) return out;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        out[lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
    }
    return out;
}

inline std::string get(const std::map<std::string, std::string>& ini, const std::string& key,
                       const std::string& def = {})
{
    const auto it = ini.find(lower(key));
    return it == ini.end() ? def : it->second;
}

inline int get_int(const std::map<std::string, std::string>& ini, const std::string& key, int def)
{
    const auto it = ini.find(lower(key));
    if (it == ini.end() || it->second.empty()) return def;
    char* end = nullptr;
    const long v = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str()) return def;
    return static_cast<int>(v);
}

inline std::filesystem::path ini_path(const std::filesystem::path& dir, bool group = false)
{
    return dir / (group ? "group.ini" : "station.ini");
}

// Update or add one key in a simple [station] INI file, keeping comments and other keys.
inline bool write_key(const std::filesystem::path& file, const std::string& key, const std::string& value)
{
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    std::vector<std::string> lines;
    bool replaced = false;
    {
        std::ifstream in(file, std::ios::binary);
        std::string line;
        while (in && std::getline(in, line)) {
            std::string probe = trim(line);
            const size_t eq = probe.find('=');
            if (!probe.empty() && probe[0] != '#' && probe[0] != ';' && probe[0] != '[' &&
                eq != std::string::npos && lower(trim(probe.substr(0, eq))) == lower(key)) {
                lines.push_back(key + "=" + value);
                replaced = true;
            } else {
                lines.push_back(line);
            }
        }
    }
    if (lines.empty()) lines.push_back("[station]");
    if (!replaced) lines.push_back(key + "=" + value);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    for (size_t i = 0; i < lines.size(); ++i) out << lines[i] << '\n';
    return out.good();
}

inline std::string sanitize_folder(const std::string& name)
{
    std::string out;
    for (unsigned char c : name) {
        if (c < 32 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            out += '_';
        else
            out += static_cast<char>(c);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty() || out == "." || out == "..") out = "Station";
    return out;
}

struct Config {
    std::string dir;               // absolute path of the station/group folder
    std::string folder;            // folder name shown / editable (for a member: its leaf)
    std::string group;             // parent group folder lower-case, empty for wheel-level
    std::string name;
    int id = 0;
    bool is_auto = false;
    bool is_group = false;
    int shuffle = -1;
    int volume = -1;
    std::string world_genre;
    int world_share = -1;
    bool on_wheel = true;
    int position = 0;
    std::string source;
    std::string link;
    bool rename_folder = false;
    std::string move_to_group;
};

inline Config load_config(const std::filesystem::path& dir, const std::string& leaf, bool group)
{
    Config c;
    c.dir = dir.string();
    c.folder = leaf;
    c.is_group = group;
    const auto ini = read_ini(ini_path(dir, group));
    c.name = trim(get(ini, "name", leaf));
    if (c.name.empty()) c.name = leaf;
    c.id = get_int(ini, "id", 0);
    c.is_auto = get_int(ini, "auto", 0) != 0;
    c.shuffle = std::clamp(get_int(ini, "shuffle", -1), -1, 1);
    c.volume = std::clamp(get_int(ini, "volume", -1), -1, 100);
    c.world_genre = trim(get(ini, "world_genre"));
    c.world_share = std::clamp(get_int(ini, "world_share", -1), -1, 100);
    c.on_wheel = get_int(ini, "on_wheel", 1) != 0;
    c.position = std::clamp(get_int(ini, "position", 0), 0, 999);
    c.source = trim(get(ini, "source"));
    c.link = trim(get(ini, "link"));
    c.rename_folder = get_int(ini, "rename_folder", 0) != 0;
    c.move_to_group = trim(get(ini, "move_to_group"));
    return c;
}

// A source key as station.ini writes it (#128).
inline std::string source_key_for(int media, const std::string& url, bool live_ffmpeg, bool youtube)
{
    if (media == 1) return "spotify";
    if (media == 2) return "apple";
    if (media == 3) return "tidal";
    if (media == 4) return "mediaapp";
    if (live_ffmpeg) return "stream:" + url;
    if (youtube || !url.empty()) return url;
    return {};
}

} // namespace fm::stations
