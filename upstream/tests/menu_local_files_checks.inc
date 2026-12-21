static int check_local_library(const fs::path& root)
{
    const auto base=fs::absolute(root)/L"library-io", music=base/L"music";
    const auto folder=music/L"Album A"/L"Disc 1", other=music/L"Album B";
    fs::create_directories(folder);
    fs::create_directories(other);
    const auto song=folder/L"track \u0416.FLAC", twin=other/song.filename();
    const auto key=narrow(L"Album A\\Disc 1\\track \u0416.FLAC");
    const auto twin_key=narrow(L"Album B\\track \u0416.FLAC");
    put(song,"original A"); put(twin,"original B");
    put(music/L"other.m4a","other song");
    put(music/L"notes.txt","non-audio");
    put(base/L"outside.mp3","never move");
    const auto dir=base.wstring();
    const auto items=menu_local_files(dir);
    REQUIRE(items.size()==3 && items[0].first==key && items[1].first==twin_key);
    for (const char* invalid : {"..\\outside.mp3","\\outside.mp3","notes.txt","Album\\missing.mp3"})
        REQUIRE(!prepare_local_move(dir,invalid));

    // Drive the real confirmation: swap two files with the same size, timestamps and name.
    const auto previous_dir=g_dir;
    g_dir=dir;
    put(base/"radio.ini","shuffle=0\n");
    fm::menu::Menu m;
    m.act=g_menu.act; m.open();
    REQUIRE(m.switch_tab(1)); m.choose(); m.scroll(2); m.choose();
    REQUIRE(m.view().title=="Delete local file?" && m.view().detail==key);
    const auto saved=base/L"saved-original", stamp_source=base/L"replacement.tmp";
    put(stamp_source,"replaced A");
    fs::last_write_time(stamp_source,fs::last_write_time(song));
    fs::rename(song,saved); fs::rename(stamp_source,song);
    m.move(1); m.choose();
    REQUIRE(m.view().title=="Local Files" && m.message.find("Nothing was moved")!=std::string::npos);
    REQUIRE(get(song)=="replaced A" && get(saved)=="original A" && !fs::exists(base/L"removed-music"));

    // An in-use file stays put; the user must select it again after the failed move.
    m.choose();
    HANDLE held=CreateFileW(song.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    REQUIRE(held!=INVALID_HANDLE_VALUE);
    m.move(1); m.choose(); CloseHandle(held);
    REQUIRE(m.view().title=="Local Files" && m.message.find("in use")!=std::string::npos && get(song)=="replaced A");
    m.choose(); m.move(1); m.choose();
    REQUIRE(m.view().title=="Local Files" && !fs::exists(song));
    m.close(); g_dir=previous_dir;
    auto remove_twin=prepare_local_move(dir,twin_key);
    REQUIRE(remove_twin && remove_twin().empty());
    remove_twin={};
    REQUIRE(!fs::exists(twin) && menu_local_files(dir).size()==1);
    REQUIRE(get(base/L"outside.mp3")=="never move" && get(music/L"other.m4a")=="other song");
    const auto bin=base/L"removed-music";
    size_t entries=0,restored=0;
    for (const auto& entry:fs::directory_iterator(bin)) {
        REQUIRE(entry.is_directory()); ++entries;
        for (const auto& f:fs::recursive_directory_iterator(entry.path())) {
            if (!f.is_regular_file()) continue;
            const auto back=music/f.path().lexically_relative(entry.path());
            REQUIRE((back==song && get(f.path())=="replaced A") || (back==twin && get(f.path())=="original B"));
            fs::copy_file(f.path(),back); ++restored;
        }
    }
    REQUIRE(entries==2 && restored==2 && get(song)=="replaced A" && get(twin)=="original B");
    std::cout<<"Local Files: stale confirmation canceled, same-name Unicode songs restored to both original albums.\n";

    const auto watch=base/L"startup";
    fs::create_directory(watch);
    std::vector<std::wstring> known; scan_music(watch.wstring(),known);
    REQUIRE(known.empty());
    put(watch/L"arrived.wav","new before subscription");
    g_watch_quit=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    REQUIRE(g_watch_quit);
    g_local_songs=false;
    std::thread watcher(watch_music,watch.wstring(),known);
    const auto deadline=GetTickCount64()+5000;
    while (!g_local_songs.load() && GetTickCount64()<deadline) Sleep(10);
    SetEvent(g_watch_quit); watcher.join(); CloseHandle(g_watch_quit); g_watch_quit=nullptr;
    REQUIRE(g_local_songs.exchange(false)); // no post-subscription filesystem event was needed
    std::cout<<"Local watcher: published a startup-gap song without any later folder change.\n";
    return 0;
}
