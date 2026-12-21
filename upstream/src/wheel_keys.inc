// Same physical opener as the runner. Navigation mappings are read-only; no
// virtual inputs are generated. Only a confirmed pause-free car session uses it.
struct WheelKeys {
    std::vector<int> arrows{VK_LEFT},radio{'Q'},toggles;
    bool was_down=false;
    uint64_t pending=0;
    bool latched=false;

    static int code(std::string token){
        token=upper(trim(token));
        if(token.starts_with("VK_"))token.erase(0,3);
        for(const auto& [name,key]:{std::pair{"MOUSE1",VK_LBUTTON},{"MOUSE2",VK_RBUTTON},
             {"MOUSE3",VK_MBUTTON},{"MOUSE4",VK_XBUTTON1},{"MOUSE5",VK_XBUTTON2},
             {"LMB",VK_LBUTTON},{"RMB",VK_RBUTTON},{"MMB",VK_MBUTTON},{"LEFTARROW",VK_LEFT},
             {"ARROWLEFT",VK_LEFT},{"EQUALS",VK_OEM_PLUS},{"MINUS",VK_OEM_MINUS},
             {"COMMA",VK_OEM_COMMA},{"PERIOD",VK_OEM_PERIOD},{"RETURN",VK_RETURN}})
            if(token==name)return key;
        return fm::menu::key_code(token);
    }
    void parse(const std::string& text,bool truekeys=false){
        bool vehicle=false,has_vehicle=false;
        std::vector<int> toggle_keys,held_keys;
        for_each_line(text,[&](const std::string& raw){
            std::string line=trim(raw.substr(0,raw.find_first_of(";#")));
            if(line.empty())return;
            if(line.front()=='['){
                vehicle=upper(trim(line.substr(1,line.find_first_of(":]")-1)))=="VEHICLE";
                has_vehicle|=vehicle;
                return;
            }
            const auto eq=line.find('=');
            if(eq==std::string::npos)return;
            auto name=upper(trim(line.substr(0,eq)));
            auto list=upper(trim(line.substr(eq+1)));
            if(truekeys){
                if(!vehicle)return;
                int key=code(name);
                if(key)for(size_t i=0;i<list.size();){
                    const auto end=list.find_first_of(" \t",i);
                    const auto part=list.substr(i,end-i);
                    if(part=="TOGGLE:LAYER:RADIO")toggle_keys.push_back(key);
                    if(part=="LAYER:RADIO")held_keys.push_back(key);
                    if(end==std::string::npos)break;
                    i=end+1;
                }
                return;
            }
            if(name=="DPADLEFT")name="DPAD_LEFT";
            if(name!="DPAD_LEFT" && name!="RADIO_WHEEL")return;
            auto& keys=name=="DPAD_LEFT"?arrows:radio;
            keys.clear();
            for(size_t pos=0;pos<list.size();){
                const auto end=list.find(',',pos);
                const auto key=code(list.substr(pos,end-pos));
                if(key>0 && key<=255)keys.push_back(key);
                if(end==std::string::npos)break;
                pos=end+1;
            }
        });
        if(truekeys && has_vehicle){
            toggles=std::move(toggle_keys);
            radio=std::move(held_keys);
            arrows.clear();
        }
    }
    static bool down(int key){return key && (GetAsyncKeyState(key)&0x8000)!=0;}
    bool toggle(bool enabled,bool pressed,fm::WheelHud hud,uint64_t now){
        const bool edge=pressed && !was_down;
        was_down=pressed;
        if(!enabled){latched=false;pending=0;return false;}
        if(edge){
            if(latched || pending){latched=false;pending=0;return false;}
            pending=now+1000;
        }
        if(now>pending)pending=0;
        if(hud==fm::WheelHud::hidden)latched=false;
        if(pending && hud==fm::WheelHud::shown){latched=true;pending=0;}
        return latched && hud==fm::WheelHud::shown;
    }
    bool held() const {
        return (g_pad_now & XINPUT_GAMEPAD_DPAD_LEFT) ||
               std::any_of(arrows.begin(),arrows.end(),down) || std::any_of(radio.begin(),radio.end(),down);
    }
};

// Configs can change while playing. Check file metadata, not the contents,
// once per second; never carry state across remaps or open arbitrary devices.
struct WheelBindings {
    struct File {std::wstring path; bool native=false;};
    std::vector<File> paths;
    WheelKeys keys;
    std::string previous;
    uint64_t next=0;
    static std::wstring env(const wchar_t* name){
        wchar_t value[4096]{};
        const auto n=GetEnvironmentVariableW(name,value,DWORD(std::size(value)));
        return n && n<std::size(value)?value:L"";
    }
    static WheelBindings discover(){
        WheelBindings b;
        wchar_t exe[4096]{};
        const auto n=GetModuleFileNameW(nullptr,exe,DWORD(std::size(exe)));
        if(!n || n>=std::size(exe))return b;
        const std::wstring path(exe,n);
        const auto bin=path.substr(0,path.find_last_of(L"\\/"));
        const auto root=bin.substr(0,bin.find_last_of(L"\\/"));
        auto add=[&](std::wstring file,bool native=false){
            if(!file.empty() && !file.starts_with(L"\\\\"))b.paths.push_back({std::move(file),native});
        };
        const auto mnk=env(L"LARP_MNK_BINDINGS");
        if(!mnk.empty())add(mnk);
        else if(!_wcsicmp(path.c_str()+bin.size()+1,L"vodka.exe")){
            if(!_wcsicmp(bin.c_str()+root.size()+1,L"bin"))add(root+L"\\bindings.ini");
            add(bin+L"\\bindings.ini");
            if(auto local=env(L"LOCALAPPDATA");!local.empty())add(local+L"\\larp\\bindings.ini");
        }else{
            add(env(L"LARP_CONTROLS_INI"));
            if(GetFileAttributesW((bin+L"\\script-host\\profiles").c_str())!=INVALID_FILE_ATTRIBUTES)
                add(root+L"\\bindings.ini");
            add(root+L"\\controls.ini");
            add(root+L"\\data\\7952987A\\controls.ini");
            add(bin+L"\\controls.ini");
        }
        if(env(L"LARP_NATIVE_INPUT")==L"1")add(bin+L"\\native-truekeys\\truekeys.ini",true);
        return b;
    }
    void update(uint64_t now){
        if(now<next)return;
        next=now+1000;
        std::string stamp;
        const File *regular=nullptr,*native=nullptr;
        for(auto& p:paths){
            if(!p.native && regular)continue;
            WIN32_FILE_ATTRIBUTE_DATA a{};
            if(!GetFileAttributesExW(p.path.c_str(),GetFileExInfoStandard,&a) ||
               (a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_DEVICE)))continue;
            if(a.nFileSizeHigh || a.nFileSizeLow>1024*1024)return;
            if(!a.nFileSizeLow)continue;
            stamp+=std::to_string(&p-paths.data())+":"+std::to_string(a.ftLastWriteTime.dwHighDateTime)+
                   ":"+std::to_string(a.ftLastWriteTime.dwLowDateTime)+":"+std::to_string(a.nFileSizeLow)+";";
            (p.native?native:regular)=&p;
        }
        if(stamp==previous)return;
        WheelKeys loaded;
        for(auto p:{regular,native})if(p){
            std::string text;
            if(!read_text(p->path,text) || text.empty())return;
            loaded.parse(text,p->native);
        }
        keys=std::move(loaded);previous=std::move(stamp);
    }
};
