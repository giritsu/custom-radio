// Offline regression fixture for the old desktop menu. No launch path.
static bool wasd(int vk) { return vk=='W' || vk=='A' || vk=='S' || vk=='D'; }
// A tap still uses the normal one-point D-pad edge. Hold only repeats on the
// focused numeric rows, never on the footer, other settings or destructive actions.
struct SliderPadRepeat {
    int dir=0;
    ULONGLONG start=0, next=0;
    int poll(bool slider, WORD buttons, WORD previous, ULONGLONG now) {
        constexpr WORD lr=XINPUT_GAMEPAD_DPAD_LEFT|XINPUT_GAMEPAD_DPAD_RIGHT;
        const WORD b=buttons&lr;
        int d=b==XINPUT_GAMEPAD_DPAD_LEFT ? -1 : b==XINPUT_GAMEPAD_DPAD_RIGHT ? 1 : 0;
        if(!slider || !d){dir=0;return 0;}
        if((previous&lr)!=b){dir=d;start=now;next=now+360;return 0;}
        if(dir!=d || now<next)return 0;
        next=now+80;
        return d*(now-start>=1000 ? 3 : 1);
    }
} g_slider_repeat;
// Repeat only vertical navigation. Never repeat an action or carry a held
// direction through a focus change, recording session, or a page transition.
struct ListPadRepeat {
    WORD held=0;
    ULONGLONG due=0;
    int poll(WORD now,WORD prev,ULONGLONG ms){
        constexpr WORD up=XINPUT_GAMEPAD_DPAD_UP, down=XINPUT_GAMEPAD_DPAD_DOWN;
        if(now!=up && now!=down){held=0;return 0;}
        if(now!=prev){held=now;due=ms+330;return 0;}
        if(now!=held || ms<due)return 0;
        due=ms+92;
        return now==up ? -1 : 1;
    }
};
struct DesktopInput {
    ListPadRepeat vertical;
    wchar_t high=0;
    bool ignoreChar=false, waitPad=false;
    WORD collected=0;
    LONG epoch=0;
    bool resume_pad=false;
    ULONGLONG next_grant=0;
    void sync_focus_epoch(LONG current) {
        if(epoch==current) return;
        epoch=current;
        g_menu.cancel_drag();
        high=0; ignoreChar=false; collected=0; waitPad=false;
        resume_pad=true; g_slider_repeat={};vertical={};
    }
    // Input from a fading/stalled frame may navigate, never commit an unseen action.
    void route(const fm::surface::Event& e,unsigned long long now,bool stale) {
        using namespace fm::surface;
        if (!g_menu.visible()) return;
        if (stale) {
            bool tab_point=(e.kind==PointerDown || e.kind==PointerUp) &&
                e.y/100000.f>=fm::menu::tabs_y && e.y/100000.f<fm::menu::tabs_y+fm::menu::tab_height;
            bool navkey=e.kind==Key && (e.value==VK_ESCAPE || e.value==VK_TAB || e.value==VK_PRIOR ||
                e.value==VK_NEXT || e.value=='W' || e.value=='S');
            if (!navkey && !tab_point && e.kind!=Wheel && e.kind!=Back) {
                if(e.kind==PointerDown || e.kind==PointerUp || e.kind==CancelDrag) g_menu.cancel_drag();
                return;
            }
            g_menu.reveal_tab(now);
        }
        if(stale && e.kind==Wheel){g_menu.wheel(e.value,0,0,now,false);return;}
        event(e,now);
    }
    void event(const fm::surface::Event& e, unsigned long long now = 0) {
        using namespace fm::surface;
        if(e.list_first>=0 && !g_menu.same_viewport(e.list_generation,e.list_first)){
            if(e.kind==Wheel)g_menu.wheel(e.value,0,0,now,false);
            else g_menu.cancel_drag();
            return;
        }
        if(e.kind==PointerDown){g_menu.pointer_down(e.x/100000.f,e.y/100000.f,now);return;}
        if(e.kind==PointerUp){g_menu.pointer_up(e.x/100000.f,e.y/100000.f,now);return;}
        if(e.kind==CancelDrag){g_menu.cancel_drag();return;}
        if(e.kind==Back){g_menu.back();return;}
        if(e.kind==Wheel){g_menu.wheel(e.value,e.x/100000.f,e.y/100000.f,now,!e.moving);return;}
        if(e.kind==Character){
            if(ignoreChar || g_menu.capturing() || !g_menu.editing())return;
            wchar_t u=(wchar_t)e.value;
            if(u>=0xd800 && u<=0xdbff){high=u;return;}
            std::wstring text;
            if(u>=0xdc00 && u<=0xdfff){if(!high)return;text+=high;}
            high=0;text+=u;g_menu.type_from_keyboard(narrow(text));return;
        }
        if(e.kind!=Key)return;
        int k=e.value;ignoreChar=false;high=0;
        if(g_menu.capturing()){
            ignoreChar=true;
            if(!e.repeat && k==VK_ESCAPE)g_menu.back();
            else if(!e.repeat && g_menu.capture_kind()=="key")g_menu.captured(key_label(k));
            return;
        }
        if(k=='R' && !e.ctrl && !e.repeat && g_menu.reset_selected_slider()){ignoreChar=true;return;}
        if(!g_menu.keyboard_text_entry() && wasd(k)){
            ignoreChar=true; // do not insert navigation letters from the corresponding WM_CHAR
            if(!e.ctrl){
                if(k=='W'||k=='S')g_menu.move(k=='W'?-1:1);
                else g_menu.change(k=='A'?-1:1);
            }
            return;
        }
        switch(k){
        case VK_ESCAPE:if(!e.repeat)g_menu.back();break;
        case VK_RETURN:if(!e.repeat)g_menu.choose();break;
        case VK_TAB:if(!e.repeat && !g_menu.switch_tab(e.shift?-1:1) && g_menu.keyboard_text_entry())g_menu.move(e.shift?-1:1);break;
        case VK_PRIOR:g_menu.move(-fm::menu::page_size);break;case VK_NEXT:g_menu.move(fm::menu::page_size);break;
        case VK_BACK:if(g_menu.editing())g_menu.erase();break;
        default:if(k=='V' && e.ctrl && g_menu.editing() && !e.repeat){g_menu.type_from_keyboard(clipboard_text());ignoreChar=true;}
        }
    }
    void pad(int repeat,bool stale=false){
        const auto step=vertical.poll(g_menu.capturing() || stale ? 0 : g_pad_now,g_pad_prev,GetTickCount64());
        if(!g_menu.capturing()){
            waitPad=false;collected=0;
            if (stale) {
                const WORD safe=XINPUT_GAMEPAD_B|XINPUT_GAMEPAD_LEFT_SHOULDER|XINPUT_GAMEPAD_RIGHT_SHOULDER|
                                XINPUT_GAMEPAD_DPAD_UP|XINPUT_GAMEPAD_DPAD_DOWN;
                if (!((g_pad_now & ~g_pad_prev) & safe)) return;
                g_menu.reveal_tab(GetTickCount64());
            }
            if(pad_combo(XINPUT_GAMEPAD_B))g_menu.back();
            else if(pad_combo(XINPUT_GAMEPAD_LEFT_SHOULDER) && g_menu.switch_tab(-1)){}
            else if(pad_combo(XINPUT_GAMEPAD_RIGHT_SHOULDER) && g_menu.switch_tab(1)){}
            else if(pad_combo(XINPUT_GAMEPAD_DPAD_UP))g_menu.move(-1);
            else if(pad_combo(XINPUT_GAMEPAD_DPAD_DOWN))g_menu.move(1);
            else if(stale)return;
            else if(step)g_menu.move(step);
            else if(pad_combo(XINPUT_GAMEPAD_X) && g_menu.reset_selected_slider()){}
            else if(pad_combo(XINPUT_GAMEPAD_DPAD_LEFT))g_menu.change(-1);
            else if(pad_combo(XINPUT_GAMEPAD_DPAD_RIGHT))g_menu.change(1);
            else if(pad_combo(XINPUT_GAMEPAD_A))g_menu.choose();
            else if(repeat && g_menu.adjusting_slider())g_menu.change(repeat);
            if(g_menu.capturing())waitPad=true;
            return;
        }
        if(waitPad){if(!g_pad_now)waitPad=false;return;}
        if(g_menu.capture_kind()=="key"){if(pad_combo(XINPUT_GAMEPAD_B))g_menu.back();return;}
        collected|=g_pad_now;
        if(!g_pad_now && collected){
            std::string result;
            for(auto name:{"L1","R1","CREATE","OPTIONS","L3","R3","UP","DOWN","LEFT","RIGHT","CROSS","CIRCLE","SQUARE","TRIANGLE"})
                if(collected & parse_pad(name))result+=(result.empty()?"":"+")+std::string(name);
            g_menu.captured(result);collected=0;
        }
    }
};
