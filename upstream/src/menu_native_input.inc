// Only sample physical input while a native editor is explicitly armed.
// In a draft, keyboard input belongs to the editor, not the native navigation
// bindings. The native widgets still handle pointer and controller selection.
static fm::menu::NativePane native_panel;
struct NativeEditorInput {
    bool wait=true;
    ULONGLONG erase_at=0;
    WORD collected=0;
    std::array<BYTE,256> old{};
    void reset(){wait=true;erase_at=0;collected=0;old={};}
    bool erase_key(bool down,bool first,ULONGLONG now){
        if(!down){erase_at=0;return false;}
        if(!first && (!erase_at || now<erase_at))return false;
        erase_at=now+(first?410:55);
        return true;
    }
    void tick(bool focused){
        auto& p=native_panel;
        auto kind=p.recording();
        if(!focused || (!p.typing() && kind.empty())){
            if(!wait || !focused)fm::pause_row::editor_controls(false,false,false);
            reset();return;
        }
        std::array<BYTE,256> keys{};
        for(int v=8;v<255;++v)keys[v]=(GetAsyncKeyState(v)&0x8000)?0x80:0;
        sample(p,keys,GetTickCount64());
    }
    void sample(fm::menu::NativePane& p,std::array<BYTE,256> keys,ULONGLONG now){
        const auto kind=p.recording();
        const bool held=std::any_of(keys.begin(),keys.end(),[](BYTE b){return b!=0;});
        auto before=old;old=keys;
        fm::pause_row::editor_controls(p.typing(),held,g_pad_now!=0);
        if(wait){wait=held || g_pad_now!=0;return;}
        auto edge=[&](int vk){return keys[vk] && !before[vk];};
        if(keys[VK_MENU] || keys[VK_LWIN] || keys[VK_RWIN]){reset();return;}
        const bool cancel=edge(VK_ESCAPE) || (p.typing() && pad_combo(XINPUT_GAMEPAD_B));
        if(cancel || (p.typing() && edge(VK_RETURN))){
            fm::pause_row::editor_controls(false,false,false,true);
            const auto& items=p.items();
            if(!items.empty() && cancel)p.command(7,0,items.back().token);
            else for(unsigned i=0;i<items.size();++i)if(items[i].id=="save"){
                p.apply(i,1,items[i].token);
                break;
            }
            fm::pause_row::publish(p);
            reset();return;
        }
        bool changed=false;
        if(kind=="pad"){
            collected|=g_pad_now;
            if(!g_pad_now && collected){
                std::string s;
                for(auto name:{"L1","R1","CREATE","OPTIONS","L3","R3","UP","DOWN","LEFT","RIGHT","CROSS","CIRCLE","SQUARE","TRIANGLE"})
                    if(collected & parse_pad(name))s+=(s.empty()?"":"+")+std::string(name);
                changed=p.input(s,false,true);reset();
            }
        }else if(kind=="key"){
            for(int v=8;v<255;++v)if(edge(v)){changed=p.input(key_label(v),false,true);reset();break;}
        }else if(erase_key(keys[VK_BACK]!=0,edge(VK_BACK),now))changed=p.input("",true);
        else if(keys[VK_CONTROL] && edge('V'))changed=p.input(clipboard_text());
        else if(!keys[VK_CONTROL]){
            keys[VK_CAPITAL]|=GetKeyState(VK_CAPITAL)&1;
            for(int v=VK_SPACE;v<255;++v)if(edge(v)){
                wchar_t out[8]{};
                int n=ToUnicode(v,MapVirtualKeyW(v,MAPVK_VK_TO_VSC),keys.data(),out,8,4);
                if(n>0 && out[0]>=32)changed|=p.input(narrow(std::wstring(out,n)));
            }
        }
        if(changed)fm::pause_row::publish(p);
    }
} native_editor;
