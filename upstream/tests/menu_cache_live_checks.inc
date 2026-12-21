// Actual cache worker and settings save, but no downloader, media or network.
static int check_cache_live(const fs::path& root) {
    const auto dir=root/L"cache";
    fs::create_directories(dir);
    const auto current=dir/L"ActiveSong1.m4a", stale=dir/L"UnusedSong1.webm",
               temp=dir/L"Staging0001.m4a.part", mine=dir/L"notes.txt", sentinel=dir/L"another.mp3";
    put(current,"a");fs::resize_file(current,2u<<20);
    put(stale,"b");fs::resize_file(stale,2u<<20);
    put(temp,"partial");put(mine,"preserve");put(sentinel,"preserve");
    fm::yt_cache_init(root.wstring(),2048);
    struct Stop { ~Stop(){fm::yt_stop();} } stop;
    fm::yt_pin_cache("ActiveSong1",true);
    auto save=[](const char *old,const char *v){return save_option(*fm::menu::field("youtube_cache_mb"),old,v);};
    REQUIRE(save("2048","0").empty() && g_cfg.yt_cache_mb==0);
    REQUIRE(fs::exists(stale) && !fm::yt_started() && !fm::yt_tools_ready());
    REQUIRE(save("0","1").empty() && g_cfg.yt_cache_mb==1);
    auto gone=[](const fs::path& p){for(int i=0;i<200 && fs::exists(p);++i) Sleep(10);return !fs::exists(p);};
    REQUIRE(gone(stale) && fs::exists(current) && get(temp)=="partial" && get(mine)=="preserve");
    fm::yt_pin_cache("ActiveSong1",false);
    REQUIRE(gone(current) && get(sentinel)=="preserve" && !fm::yt_tools_ready());
    std::cout<<"Cache: Off/on, background resizing, current song, partial downloads and unrelated files verified without network.\n";
    return 0;
}
