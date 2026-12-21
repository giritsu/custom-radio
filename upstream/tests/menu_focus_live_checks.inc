static int check_menu_focus_lifecycle() {
    // All input here is synthetic. No native window is shown or switched.
    const auto previous=g_menu.act;
    int saves=0;
    g_menu.act.load=[](auto&){return true;};
    g_menu.act.save=[&](auto&&...)->std::string{++saves;return {};};
    g_menu.open();
    REQUIRE(g_menu.switch_tab(-1)); // don't depend on the current tab order
    const auto tabs=g_menu.view().tabs;
    const auto i=std::find(tabs.begin(),tabs.end(),"Wheel & appearance")-tabs.begin();
    REQUIRE(i<(int)tabs.size());
    auto a=fm::menu::tab_area((int)i);
    g_menu.click(a.x+.01f,a.y+.01f);
    for(int j=0;j<16 && g_menu.view().rows[g_menu.view().selected-g_menu.view().first]!="Station name";++j)g_menu.scroll(1);
    g_menu.choose();REQUIRE(g_menu.keyboard_text_entry());
    g_menu.type_from_keyboard("Station draft");
    const auto before=g_menu.view();
    native_editor.tick(false);native_editor.tick(false);
    REQUIRE(g_menu.editing() && g_menu.view().value==before.value && saves==0);
    using namespace fm::surface;
    const HWND owner=(HWND)(uintptr_t)1, helper=(HWND)(uintptr_t)2, foreign=(HWND)(uintptr_t)3;
    REQUIRE(menu_focus(owner,owner,helper)==MenuFocus::owner_returned);
    REQUIRE(menu_focus(helper,owner,helper)==MenuFocus::active);
    REQUIRE(menu_focus(foreign,owner,helper)==MenuFocus::elsewhere && menu_focus(nullptr,owner,helper)==MenuFocus::elsewhere);
    Channel c{}; c.pointer=-1;
    REQUIRE(send(c,{Key,'W'}));
    InterlockedIncrement(&c.focus_epoch);
    REQUIRE(send(c,{Character,'z'}));
    Event e{};
    REQUIRE(pop(c,e) && e.epoch!=load(c.focus_epoch));
    REQUIRE(pop(c,e) && e.epoch==load(c.focus_epoch));
    DesktopInput input;input.collected=XINPUT_GAMEPAD_A;input.high=0xd800;
    input.sync_focus_epoch(load(c.focus_epoch));
    REQUIRE(input.resume_pad && input.collected==0 && input.high==0 && g_menu.view().value==before.value);
    // A real close is not a pause and does clear the model.
    g_menu.close(); REQUIRE(!g_menu.visible() && saves==0); g_menu.act=previous;
    std::cout<<"Menu focus: suspend/resume, stale input, foreign HWND, draft and explicit closure passed.\n";
    return 0;
}
