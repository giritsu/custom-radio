// No launch API is exposed to gameplay. Only a sidebar event may open a page.
static int check_pause_entry(const wchar_t*) {
    using namespace fm::menu;
    REQUIRE(!field("key_menu") && !field("pad_menu"));
    REQUIRE(field("key_pause") && field("pad_pause") && field("key_next_track") && field("pad_next_track"));
    const auto config=values(kDefaultIni);
    REQUIRE(!config.count("key_menu") && !config.count("pad_menu"));
    const auto saved=g_pad_now;
    for(const auto buttons:{WORD(0),parse_pad("R1+R3"),WORD(0)}) {
        g_pad_now=buttons;
        REQUIRE(!fm::pause_row::service(native_panel,g_menu.act,false,true));
        REQUIRE(!native_panel.active() && !g_menu.visible());
    }
    g_pad_now=saved;
    for(auto& list:{controls_list(true),controls_list(false),controls_list(false,true)})
        for(const auto& row:list)REQUIRE(row.action!="Radio settings");
    std::cout<<"Pause only: no menu binds in catalog, defaults or HUD; gameplay button state cannot open Settings.\n";
    return 0;
}
