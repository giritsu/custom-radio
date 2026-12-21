// Decodes the MP4 and WMA test files with Media Foundation the way the mod does, and checks the results.
// Usage: gta6cr_tests <folder with the test files>
#include "../src/loudness.hpp"
#include "../src/mf_audio.hpp"
#include "../src/share_open.h"
#include "../src/shell_tags.hpp"
#include "../src/tags.hpp"

#include <windows.h>
#include <objbase.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); ++g_fail; } } while (0)

struct Want { const wchar_t* file; unsigned rate, ch; double seconds, lufs; };   // lufs 0 = don't check

static void test_file(const std::wstring& dir, const Want& w)
{
    const std::wstring path = dir + L"\\" + w.file;
    printf("%ls\n", w.file);
    fm::MfAudioFile f;
    CHECK(f.open(path), "open");
    printf("  rate %u, channels %u, length %.3f s\n", f.rate(), f.channels(), f.rate() ? (double)f.length() / f.rate() : 0.0);
    CHECK(f.rate() == w.rate, "rate %u, expected %u", f.rate(), w.rate);
    CHECK(f.channels() == w.ch, "channels %u, expected %u", f.channels(), w.ch);
    CHECK(std::fabs((double)f.length() / w.rate - w.seconds) < 0.1, "length");
    fm::LoudnessMeter m;
    m.reset(f.rate(), f.channels());
    std::vector<int16_t> buf(4096 * 2);
    uint64_t total = 0;
    for (size_t n; (n = f.read(buf.data(), 4096)) > 0;) { m.add(buf.data(), n); total += n; }
    printf("  decoded %.3f s, %.2f LUFS\n", (double)total / f.rate(), m.integrated());
    CHECK(std::fabs((double)total / w.rate - w.seconds) < 0.1, "decoded length");
    if (w.lufs != 0) CHECK(std::fabs(m.integrated() - w.lufs) < 0.3, "loudness %.2f, expected %.2f", m.integrated(), w.lufs);
    // Seek to the middle: what's left is half the song.
    const uint64_t mid = (uint64_t)(w.seconds / 2 * w.rate);
    CHECK(f.seek(mid), "seek");
    uint64_t rest = 0;
    for (size_t n; (n = f.read(buf.data(), 4096)) > 0;) rest += n;
    printf("  after seeking to %.2f s: %.3f s left\n", (double)mid / w.rate, (double)rest / w.rate);
    CHECK(std::fabs((double)rest / w.rate - w.seconds / 2) < 0.05, "seek position");
    // Seek back to the start and read again.
    CHECK(f.seek(0), "seek to start");
    uint64_t again = 0;
    for (size_t n; (n = f.read(buf.data(), 4096)) > 0;) again += n;
    CHECK(again + 2048 >= total && again <= total + 2048, "re-read after seek to 0: %llu vs %llu", (unsigned long long)again, (unsigned long long)total);
}

int main(int argc, char** argv)
{
    if (argc < 2) { printf("usage: gta6cr_tests <data folder>\n"); return 2; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    wchar_t wdir[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, wdir, MAX_PATH);
    const std::wstring dir = wdir;
    test_file(dir, {L"stereo-44k.m4a", 44100, 2, 4.0, -23.3});
    test_file(dir, {L"mono-video-48k.mp4", 48000, 1, 4.0, -32.2});
    test_file(dir, {L"surround-51.m4a", 48000, 2, 2.0, 0});   // 5.1 comes out as stereo
    {
        printf("replaygain.m4a tags\n");
        fm::TrackTags t;
        FILE* fp = _wfopen((dir + L"\\replaygain.m4a").c_str(), L"rb");
        CHECK(fp != nullptr, "open");
        if (fp) { fm::read_tags(fp, t); fclose(fp); }
        printf("  '%s' by '%s', track %.2f dB, album %.2f dB\n", t.title.c_str(), t.artist.c_str(), t.rg_track, t.rg_album);
        CHECK(t.title == "Mp4 Song" && t.artist == "Mp4 Band", "title / artist");
        CHECK(std::fabs(t.rg_track + 3.5f) < 0.01f && std::fabs(t.rg_album - 1.25f) < 0.01f, "replaygain");
    }
    test_file(dir, {L"stereo-44k.wma", 44100, 2, 4.0, -33.75});
    {
        printf("stereo-44k.wma tags (Windows' own)\n");
        std::string title, artist;
        double secs = 0;
        fm::shell_tags(dir + L"\\stereo-44k.wma", title, artist, secs);
        printf("  '%s' by '%s'\n", title.c_str(), artist.c_str());
        CHECK(title == "Wma Song" && artist == "Wma Band", "title / artist");
    }
    {
        // The song that plays can be deleted (or moved): a copy is opened the way the decoders open
        // files, deleted, and still read to its end.
        printf("deleting a file while it's open\n");
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring copy = std::wstring(tmp) + L"gta6cr-delete-test.m4a";
        CHECK(CopyFileW((dir + L"\\stereo-44k.m4a").c_str(), copy.c_str(), FALSE), "copy");
        FILE* fp = fm_wfopen_shared(copy.c_str());
        CHECK(fp != nullptr, "open shared");
        {
            fm::MfAudioFile f;
            CHECK(f.open(copy), "open with Media Foundation");
            CHECK(DeleteFileW(copy.c_str()), "delete while open (error %lu)", GetLastError());
            if (fp) {
                char b[4096];
                size_t n = 0;
                for (size_t r; (r = fread(b, 1, sizeof b, fp)) > 0;) n += r;
                fclose(fp);
                CHECK(n > 0, "read after delete");
            }
            std::vector<int16_t> buf(4096 * 2);
            uint64_t total = 0;
            for (size_t r; (r = f.read(buf.data(), 4096)) > 0;) total += r;
            CHECK(total > 0, "decode after delete");
        }
        CHECK(GetFileAttributesW(copy.c_str()) == INVALID_FILE_ATTRIBUTES, "gone once closed");
    }
    {
        fm::MfAudioFile f;
        CHECK(!f.open(dir + L"\\does-not-exist.m4a"), "a missing file must not open");
    }
    CoUninitialize();
    printf(g_fail ? "%d check(s) failed\n" : "all MP4 / WMA checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}
