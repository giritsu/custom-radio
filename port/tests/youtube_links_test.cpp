#include "../src/native_sources.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fm {
bool yt_started() { return false; }
void yt_add(const std::string&, std::function<void(std::vector<YtTrack>, std::string)>, bool) {}
SubsonicConfig subsonic_parse(const std::string&) { return {}; }
std::string trim_config(std::string value)
{
    const size_t a = value.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = value.find_last_not_of(" \t\r\n");
    value = value.substr(a, b - a + 1);
    if (const size_t comment = value.find(" ;"); comment != std::string::npos)
        value = trim_config(value.substr(0, comment));
    return value;
}
} // namespace fm

namespace {
namespace fs = std::filesystem;
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL line " << __LINE__ << ": " #expr "\n"; ++failures; } } while (0)

std::string read(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
void write(const fs::path& path, const std::string& value)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
}
} // namespace

int main()
{
    const fs::path dir = fs::temp_directory_path() / "custom-radio-link-names-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const auto file = dir / "youtube.txt";
    write(file,
          "# keep this comment\n"
          "Old Mix = https://music.youtube.com/playlist?list=PL_abc-123 ; trailing note\n"
          "https://youtu.be/abc-_123xyz\n");

    fm::native::Sources sources(dir);
    auto links = sources.links();
    CHECK(links.size() == 2);
    CHECK(links[0].second == "Old Mix");
    CHECK(links[1].second == "https://youtu.be/abc-_123xyz");

    // New links can be saved with a name; tabs/newlines are cleaned and the line
    // stays in the same "Name = URL" form load_links already understood.
    auto msg = sources.add_link("Copy: https://www.youtube.com/watch?v=NewVideo  ", "  My\tPlaylist\n");
    CHECK(msg.find("Link added") != std::string::npos);
    auto text = read(file);
    CHECK(text.find("My Playlist = https://www.youtube.com/watch?v=NewVideo") != std::string::npos);
    CHECK(sources.links().size() == 3);
    CHECK(sources.links()[2].second == "My Playlist");
    CHECK(sources.add_link("https://www.youtube.com/watch?v=NewVideo", "Other").find("already saved") != std::string::npos);

    // An unnamed link stays a bare URL and shows its URL in the list.
    CHECK(sources.add_link("https://youtu.be/qwe-1234567", "").find("Link added") != std::string::npos);
    CHECK(sources.links().size() == 4);
    CHECK(sources.links()[3].second == "https://youtu.be/qwe-1234567");

    // Rename keeps the URL and suffix comment, and replacing with an alias works
    // even when the saved URL is a short form of the link identity.
    CHECK(sources.rename_link("https://music.youtube.com/playlist?list=PL_abc-123", "Renamed Mix").find("saved") != std::string::npos);
    text = read(file);
    CHECK(text.find("Renamed Mix = https://music.youtube.com/playlist?list=PL_abc-123 ; trailing note") != std::string::npos);
    CHECK(sources.links()[0].second == "Renamed Mix");
    CHECK(sources.rename_link("https://music.youtube.com/playlist?list=PL_abc-123", "").find("cleared") != std::string::npos);
    text = read(file);
    CHECK(text.find("https://music.youtube.com/playlist?list=PL_abc-123 ; trailing note") != std::string::npos);
    CHECK(text.find("Renamed Mix") == std::string::npos);
    CHECK(sources.links()[0].second == "https://music.youtube.com/playlist?list=PL_abc-123");
    CHECK(read(file).rfind("# keep this comment", 0) == 0);

    // Removing a named link still works and keeps the comment.
    CHECK(sources.remove_link("https://www.youtube.com/watch?v=NewVideo").find("removed") != std::string::npos);
    CHECK(sources.links().size() == 3);
    CHECK(read(file).rfind("# keep this comment", 0) == 0);

    fs::remove_all(dir, ec);
    std::puts("youtube_links_test: ok");
    return failures == 0 ? 0 : 1;
}
