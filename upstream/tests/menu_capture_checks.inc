// Exercise the production dispatcher with a recording VISE host, no game or physical input.
static int check_menu_capture() {
    {
        LarpSourceDrain drain;
        constexpr WORD l1=XINPUT_GAMEPAD_LEFT_SHOULDER;
        REQUIRE(!drain.frame(true,true,l1));
        REQUIRE(drain.frame(false,true,l1)); // transition to another app still holds back the shoulder
        REQUIRE(drain.frame(false,true,0)); // deliver neutral before restoring the raw channel
        REQUIRE(!drain.frame(false,true,l1)); // do not arm new input in the background
    }
    {
        LarpMenuPage slot{LarpMenuHold::magic,1,0,0,0};
        LarpMenuHold hold;
        REQUIRE(!hold.tick(false,&slot) && !slot.menu_open);
        REQUIRE(hold.tick(true,&slot) && slot.menu_open==1 && slot.heartbeat==1);
        // RC4 uses menu_open + fresh heartbeat to drop LB before forwarding physical pad state.
        REQUIRE(hold.tick(true,&slot) && slot.heartbeat==2);
        REQUIRE(!hold.tick(false,&slot) && slot.menu_open==0);
        slot.menu_open=1;slot.heartbeat=71; // a different trainer is already active
        REQUIRE(!hold.tick(true,&slot) && slot.heartbeat==71);
        REQUIRE(!hold.tick(false,&slot) && slot.menu_open==1);
        slot.menu_open=0;slot.version=2;
        REQUIRE(!hold.tick(true,&slot) && slot.menu_open==0);
        slot.version=1;
        REQUIRE(hold.tick(true,&slot));
        InterlockedIncrement(&slot.heartbeat); // another client took over; don't close it
        REQUIRE(!hold.tick(false,&slot) && slot.menu_open==1);
        std::cout<<"LarpCity input gate: inactive, active, heartbeat, release, foreign owner and ABI mismatch passed.\n";
    }
    struct Record {
        std::unordered_set<uint32_t> actions;
        bool bad_args = false;
        int32_t id = 3;
        std::map<int32_t,bool> enabled{{3,true},{4,false}};
        bool fail_set = false, fail_query = false;
        int locks = 0, restores = 0;
    } record;
    vise_host_api_v1 host{};
    host.size = sizeof(host);
    host.ctx = &record;
    host.query_capability = [](void*, vise_str_view_t, int32_t* present) { *present = 1; return VISE_OK; };
    host.invoke_native = [](void* p, uint64_t hash, vise_native_ctx_v1* c) {
        auto& r = *static_cast<Record*>(p);
        auto answer = [&](uint64_t v){c->return_count=1;c->returns[0]=v;return VISE_OK;};
        if(hash==N::PLAYER::PLAYER_ID){if(c->arg_count)r.bad_args=true;return answer(r.id);}
        if(hash==N::PLAYER::IS_PLAYER_CONTROL_ON){
            if(c->arg_count!=1 || !r.enabled.count((int32_t)c->args[0]))r.bad_args=true;
            return r.fail_query ? VISE_ERR_NOT_SUPPORTED : answer(r.enabled[(int32_t)c->args[0]]);
        }
        if(hash==N::PLAYER::SET_PLAYER_CONTROL){
            if(c->arg_count!=3 || !r.enabled.count((int32_t)c->args[0]) || c->args[1]>1 || c->args[2]!=0)r.bad_args=true;
            if(r.fail_set)return VISE_ERR_NOT_SUPPORTED;
            r.enabled[(int32_t)c->args[0]] = c->args[1]!=0;
            if(c->args[1])++r.restores;else ++r.locks;
            return VISE_OK;
        }
        if (hash != N::PAD::DISABLE_CONTROL_ACTION || c->arg_count != 3 || c->args[0] != 0 || c->args[2] != 1)
            r.bad_args = true;
        r.actions.insert(static_cast<uint32_t>(c->args[1]));
        return VISE_OK;
    };
    const vise::game::NativeInvoker inv(&host);
    auto capture = [&](bool focused, bool used) { return capture_menu_frame(focused, used, inv, [](int){ return false; }); };
    REQUIRE(!capture(true, false) && record.actions.empty());
    g_pad_now = parse_pad("R1+R3");
    REQUIRE(!capture(true, false) && record.actions.empty()); // former menu chord is no longer captured
    REQUIRE(record.enabled[3] && record.locks==0);
    g_menu.open();
    record.actions.clear();
    g_pad_now = parse_pad("DOWN+CROSS");
    REQUIRE(capture(true, true));
    REQUIRE(!record.enabled[3] && record.locks==1); // even an action absent from the PAD list cannot drive the player
    for (auto name : {"INPUT_FRONTEND_NAV_DOWN", "INPUT_GAME_MENU_ACCEPT", "INPUT_SPRINT", "INPUT_JUMP",
                      "INPUT_CELLPHONE_UP", "INPUT_OPEN_WHEEL_MENU", "INPUT_VEH_HANDBRAKE"})
        REQUIRE(record.actions.count(vise::game::joaat32(name)));
    REQUIRE(!record.bad_args);
    g_menu.close();
    REQUIRE(capture(true, true));
    g_pad_now = parse_pad("CROSS");
    REQUIRE(capture(true, false)); // closing press is still held
    g_pad_now = 0;
    REQUIRE(capture(true, false)); // swallow its release
    record.actions.clear();
    REQUIRE(!capture(true, false) && record.actions.empty());
    REQUIRE(record.enabled[3] && record.restores==1);
    g_menu.open();REQUIRE(capture(true,true));
    g_pad_now=XINPUT_GAMEPAD_LEFT_SHOULDER;g_menu.close();
    REQUIRE(capture(true,true) && capture(true,false) && !record.enabled[3]);
    g_pad_now=0;REQUIRE(capture(true,false) && !record.enabled[3]);
    REQUIRE(!capture(true,false) && record.enabled[3]);
    g_menu.open();
    record.actions.clear();
    REQUIRE(capture(false, true) && record.actions.empty()); // Explorer owns focus
    REQUIRE(capture(true, true) && !record.actions.empty());
    g_menu.close();
    record.fail_set=true;
    REQUIRE(!capture(true,false) && !record.enabled[3] && g_menu_player_control.owned==std::vector<int32_t>{record.id});
    record.fail_set=false;
    REQUIRE(!capture(true,false) && record.enabled[3] && g_menu_player_control.owned.empty());
    auto restores=record.restores;
    record.enabled[3]=false; // title/mission already owns control: never enable it on exit
    g_menu.open();REQUIRE(capture(true,true));
    g_menu.close();REQUIRE(!capture(true,false) && !record.enabled[3] && record.restores==restores);
    record.enabled[3]=true;record.fail_query=true;
    g_menu.open();REQUIRE(capture(true,true) && record.enabled[3] && g_menu_player_control.owned.empty());
    record.fail_query=false;
    REQUIRE(capture(true,true) && !record.enabled[3]);
    record.id=4; // switching players restores slot 3, not independently disabled slot 4
    REQUIRE(capture(true,true) && record.enabled[3] && !record.enabled[4]);
    g_menu.close();REQUIRE(!capture(true,false) && record.restores==restores+1 && g_menu_player_control.owned.empty());
    REQUIRE(!record.bad_args);
    std::cout<<"Modal player control: broad lock, release/retry, pre-disabled state and player switch passed.\n";

    MenuRelease release;
    std::bitset<256> held;
    auto tick = [&](bool focused, bool used) {
        return release.frame(focused, false, used, 0, [&](int vk) { return held.test(vk); });
    };
    held.set(VK_ESCAPE); held.set('G');
    REQUIRE(tick(true, true) && tick(true, false));
    held.reset(VK_ESCAPE);
    REQUIRE(tick(true, false) && !tick(true, false)); // an unrelated key must not prolong dismissal
    held.set('W');
    REQUIRE(tick(true, true) && tick(true, false)); // a held menu navigation key must not leak on close
    held.reset('W');
    REQUIRE(tick(true, false) && !tick(true, false));
    held.set(VK_F2);
    REQUIRE(tick(true, true) && !tick(false, false) && !tick(true, false));
    std::cout << "Menu input: former shortcut ignored, D-pad/Cross masks, focus handoff and release drain passed.\n";
    return 0;
}
