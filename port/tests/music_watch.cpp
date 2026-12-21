#include "../src/platform/music_watch.hpp"
#include <atomic>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unistd.h>

using fm::platform::MusicWatch;
using namespace std::chrono_literals;
static void require(bool ok,const char* message) { if(!ok) { std::fprintf(stderr,"%s\n",message); std::exit(1); } }
static bool within(auto&& predicate,auto time) {
    const auto until = std::chrono::steady_clock::now() + time;
    while(std::chrono::steady_clock::now()<until) {
        if(predicate()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return predicate();
}
int main() {
    const auto root=std::filesystem::temp_directory_path() / ("custom-radio-watch-" + std::to_string(getpid()));
    std::filesystem::create_directories(root);
    std::ofstream(root / "first.mp3") << "first";
    std::atomic<int> calls=0;
    MusicWatch watch;
    bool started=watch.start(root.wstring(), [&](std::vector<std::wstring> files) {
        ++calls;
        require(files==watch.snapshot(),"callback and watch snapshot agree");
    });
    require(started,"watcher starts");
    require(within([&] { return watch.snapshot().size()==1; },5s),"initial file discovered");
    const int initial=calls;
    std::ofstream(root / "added.MP3") << "new file";
    require(within([&] { return watch.snapshot().size()==2; },5s),"new file joined active playlist");
    require(std::filesystem::create_directory(root / "child"),"nested directory created");
    std::ofstream(root / "child" / "nested.flac") << "nested";
    require(within([&] { return MusicWatch::scan(root.wstring()).size()==3; },5s),"nested files scanned");
    require(within([&] { return watch.snapshot().size()==3; },5s),"new nested directory monitored");
    require(std::filesystem::remove(root / "added.MP3"),"fixture removed");
    require(within([&] { return watch.snapshot().size()==2; },5s),"deleted file leaves active playlist");
    const auto linked=root / "linked.mp3";
    std::filesystem::create_symlink(root / "first.mp3", linked);
    require(within([&] { return watch.snapshot().size()==3; },5s),"native symlink target included");
    require(calls>initial,"real changes generate change callbacks");
    watch.stop();
    const int before=calls;
    std::ofstream(root / "after-stop.mp3") << "stopped";
    std::this_thread::sleep_for(2300ms);
    require(calls==before,"stopped watcher cannot update a freed engine");
    std::filesystem::remove_all(root);
    std::puts("live music watch: passed");
}
