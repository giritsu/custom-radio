static int check_delayed_pad_prompts() {
    constexpr WORD a=XINPUT_GAMEPAD_A, b=XINPUT_GAMEPAD_B;
    PadPromptFamily f{};
    f.update(a,0,true,true);
    f.update(a,a,true,true);
    REQUIRE(!f.xbox); // Native press arrives on its translated endpoint one poll later.
    f.update(a,a|b,true,true);
    REQUIRE(f.xbox); // A held mirror must not hide an independent Xbox press.
    f.update(0,0,true,true);
    f.update(b,0,true,true);
    f.update(0,b,true,true);
    REQUIRE(!f.xbox); // A quick tap can already be released on the native endpoint.
    f.update(0,0,true,true);
    f.update(0,b,true,true);
    REQUIRE(f.xbox); // Independent reuse of the same button on a later poll.
    f.update(0,0,true,true);
    f.update(a,0,true,true);
    f.update(a,a|b,true,true);
    REQUIRE(f.xbox); // Matching A cannot mask the independent B in the same report.
    f.update(0,0,true,true);
    f.update(a,0,true,true);
    f.update(a,0,true,true);
    f.update(a,a,true,true);
    REQUIRE(f.xbox); // Never blacklist that button just because the Sony pad still holds it.
    return 0;
}
static int check_sdl_empty_discovery() {
    static int scans, devices;
    static uint32_t first=7;
    scans=devices=0;
    SdlPads s; s.tried=s.ok=true;
    s.get_gamepads=[](int *n)->uint32_t* {++scans; *n=devices; return devices ? &first : nullptr;};
    s.sdl_free=[](void*){};
    s.from_id=[](uint32_t id)->void* {return id==first ? &first : nullptr;};
    s.button=[](void*,int i) {return i==0;};
    s.axis=[](void*,int)->int16_t {return 0;};
    auto poll=[&] {
        uint16_t a=0,b=0;uint8_t l=0,r=0;bool ps=false,xb=false;
        return s.read(a,b,&l,&r,ps,xb) && xb && b==XINPUT_GAMEPAD_A;
    };
    for(int i=0;i<120;++i) REQUIRE(!poll());
    REQUIRE(scans==1); // Empty results are cached just like populated results.
    devices=1;
    REQUIRE(!poll());
    s.ids_at-=501; // Advance the discovery deadline without sleeping.
    REQUIRE(poll() && scans==2);
    REQUIRE(poll() && scans==2);
    devices=0; s.ids_at-=501;
    REQUIRE(!poll() && scans==3);
    REQUIRE(!poll() && scans==3);
    return 0;
}
static int check_key_prompt_labels() {
    using namespace fm::menu;
    for (auto [vk,token]:{std::pair{VK_HOME,"HOME"}, {VK_END,"END"}, {VK_PAUSE,"PAUSE"}, {VK_PRIOR,"PGUP"},
         {VK_NEXT,"PGDN"}, {VK_ADD,"NUMPLUS"}, {VK_OEM_4,"["}, {VK_SPACE,"SPACE"}, {VK_RETURN,"ENTER"}}) {
        REQUIRE(key_label(vk)==token && parse_key(token)==vk && valid(*field("key_pause"),token));
    }
    REQUIRE(key_label(0xe8)=="0xE8" && parse_key(key_label(0xe8))==0xe8);
    Menu m; int saves=0;
    m.act.load=[](auto &v) {
        v["key_pause"]="0x24"; v["key_next_track"]="0X13"; v["key_prev_track"]="0x23";
        v["key_vol_up"]="0xE8"; v["key_vol_down"]="pageup"; return true;
    };
    m.act.save=[&](auto&,const auto &before,const auto &after) {
        ++saves;
        return before=="0x24" && after=="END" ? std::string{} : "Stale edit";
    };
    m.open(); REQUIRE(m.switch_tab(4));
    auto v=m.view(); REQUIRE(v.title=="Controls" && v.values.size()>=5);
    REQUIRE(v.values[0]=="HOME" && v.values[1]=="PAUSE" && v.values[2]=="END");
    REQUIRE(v.values[3]=="0xE8" && v.values[4]=="PGUP");
    REQUIRE(prompt_file(Face::prompt_key,v.values[0]) && prompt_file(Face::prompt_key,v.values[2]));
    m.choose(); REQUIRE(m.view().values[0]=="HOME"); // device picker
    m.choose(); m.back(); REQUIRE(m.view().value=="HOME"); m.choose();
    REQUIRE(saves==0); // Save with no edit preserves the original hex spelling.
    m.choose(); m.captured(key_label(VK_END)); m.choose();
    REQUIRE(saves==1 && !m.editing() && m.view().values[0]=="END"); // raw expected value used by save
    return 0;
}
